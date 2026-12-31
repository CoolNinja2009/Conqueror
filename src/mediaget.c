/* mediaget.c: see mediaget.h.
 *
 * The change of one package, for example ffmpeg. The folders are <app>\ffmpeg, <app>\ffmpeg.new and <app>\ffmpeg.old.
 *   1. The package is in the download folder, and its SHA-256 is right.
 *   2. Its files are in ffmpeg.new.
 *   3. Their SHA-256 are right, and ffmpeg.new has its package.txt. From here on, the change needs no server.
 *   4. ffmpeg became ffmpeg.old.
 *   5. ffmpeg.new became ffmpeg.
 *   6. The files of the user moved from ffmpeg.old to ffmpeg, and ffmpeg.old is gone.
 * recover() completes a change that stopped at one of these places. */
#include "mediaget.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arc.h"
#include "plat/plat.h"
#include "plat/plat_file.h"
#include "plat/plat_http.h"
#include "plat/plat_sync.h"
#include "update.h"
#include "util.h"

#define TIMEOUT 20000
#define UNPACKED 6              /* a package needs at most this many times its size on the disk */
#define MAX_PACKAGES 4
#define MARKER L"package.txt"
#define LICENSES L"licenses"

void (*mediaget_test_step)(int step);
static void step(int n) { if (mediaget_test_step) mediaget_test_step(n); }

static PlatLock lock = PLAT_LOCK_INIT;
static struct {
    wchar_t app[PLAT_PATH_MAX], folder[PLAT_PATH_MAX], file[PLAT_PATH_MAX];
    char agent[80];
    const MediaPackage *list;
    int count;
    bool (*metered)(void);
    void (*wake)(void);
    MediaInfo info;             /* under lock */
    bool asked;
    PlatAtomic cancel;
    PlatThread *thread;
} G;

static void set_state(MediaState s, const char *name) {
    plat_lock(&lock);
    bool same = G.info.state == s && G.info.name == name;
    if (!same) G.info = (MediaInfo){ .state = s, .name = name };
    plat_unlock(&lock);
    if (!same && G.wake) G.wake();
}
static void set_progress(uint64_t done, uint64_t total) {
    plat_lock(&lock);
    G.info.done = done;
    G.info.total = total;
    plat_unlock(&lock);
}
static bool stopped(void) { return plat_atomic_get(&G.cancel) != 0; }

/* ---- files -------------------------------------------------------------------------------------------------- */

typedef wchar_t Path[PLAT_PATH_MAX];

static bool is_dir(const wchar_t *p) { uint32_t a = plat_attrs(p); return a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY); }
static bool is_file(const wchar_t *p) { uint32_t a = plat_attrs(p); return a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY); }

/* dir\name with an end, for example ".new". The parts of a package are short; a path that is too long gives "". */
static void path_of(Path out, const wchar_t *dir, const char *name, const wchar_t *end) {
    wchar_t w[120];
    size_t n = w_from_u8(w, countof(w), name, -1) > 0 ? wcslen(w) : 0;
    if (!n || n + wcslen(end) >= countof(w) || !path_join(out, PLAT_PATH_MAX, dir, wcscat(w, end))) out[0] = 0;
}

static bool has_files(const wchar_t *dir, const MediaPackage *p) {
    for (int i = 0; i < p->count; i++) {
        Path f;
        path_of(f, dir, p->files[i].name, L"");
        if (!is_file(f)) return false;
    }
    return true;
}
static bool right_files(const wchar_t *dir, const MediaPackage *p) {
    if (!has_files(dir, p)) return false;
    for (int i = 0; i < p->count; i++) {
        Path f;
        path_of(f, dir, p->files[i].name, L"");
        if (stopped() || !update_file_ok(f, p->files[i].sum)) return false;
    }
    return true;
}

static void sum_text(const uint8_t sum[32], char out[65]) { for (int i = 0; i < 32; i++) snprintf(out + i * 2, 3, "%02x", sum[i]); }

/* The text of package.txt: the SHA-256 of the package, then a file in each line. "" when it is not there. */
static void marker_read(const wchar_t *dir, char *out, uint32_t cap) {
    Path path;
    uint32_t n = 0;
    out[0] = 0;
    if (!path_join(path, countof(path), dir, MARKER)) return;
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_READ);
    if (!f) return;
    if (!plat_file_read(f, out, cap - 1, &n)) n = 0;
    out[n] = 0;
    plat_file_close(f);
}
static bool marker_write(const wchar_t *dir, const MediaPackage *p) {
    Path path;
    char text[2048], sum[65];
    sum_text(p->sum, sum);
    int n = snprintf(text, sizeof text, "%s\r\n", sum);
    for (int i = 0; i < p->count && n < (int)sizeof text; i++) n += snprintf(text + n, sizeof text - (size_t)n, "%s\r\n", p->files[i].name);
    if (n >= (int)sizeof text || !path_join(path, countof(path), dir, MARKER)) return false;
    PlatFile *f = plat_file_open(path, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS | PLAT_OPEN_WRITE_THROUGH);
    if (!f) return false;
    bool ok = plat_file_write_all(f, text, (size_t)n) && plat_file_flush(f);
    plat_file_close(f);
    if (!ok) plat_delete_file(path);
    return ok;
}
static bool marker_lists(const char *text, const char *name) {
    size_t want = strlen(name);
    for (const char *s = text; *s;) {
        size_t n = strcspn(s, "\r\n");
        if (n == want && !memcmp(s, name, n)) return true;
        s += n;
        s += strspn(s, "\r\n");
    }
    return false;
}

/* The unpacked bytes go to the disk before the list of names. Without this, a power loss could leave a list that says "complete" and empty files. */
static bool flush_files(const wchar_t *dir, const MediaPackage *p) {
    for (int i = 0; i < p->count; i++) {
        Path path;
        path_of(path, dir, p->files[i].name, L"");
        PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_SHARE_READ);
        bool ok = f && plat_file_flush(f);
        if (f) plat_file_close(f);
        if (!ok) return false;
    }
    return true;
}

/* dir is this package, complete. */
static bool is_current(const wchar_t *dir, const MediaPackage *p) {
    char text[2048], sum[65];
    marker_read(dir, text, sizeof text);
    sum_text(p->sum, sum);
    return !strncmp(text, sum, 64) && has_files(dir, p);
}

/* ---- the change of the folders ------------------------------------------------------------------------------- */

static bool move_soon(const wchar_t *from, const wchar_t *to) {      /* a virus scanner can hold a new file for a moment */
    for (int i = 0; i < 10; i++) {
        if (plat_move(from, to, 0)) return true;
        if (stopped()) return false;
        plat_sleep(100);
    }
    return false;
}

/* Removes the files of the old package. What the user put into the folder goes to the new one. */
static void finish_old(const MediaPackage *p, const wchar_t *old, const wchar_t *dir) {
    char text[2048];
    marker_read(old, text, sizeof text);
    PlatDir *d = plat_dir_open(old, 0);
    PlatDirEntry e;
    Path from, to;
    bool all = true;
    while (d && plat_dir_next(d, &e)) {
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..") || !wcscmp(e.name, MARKER)) continue;
        if (!path_join(from, countof(from), old, e.name) || !path_join(to, countof(to), dir, e.name)) { all = false; continue; }
        if (e.attrs & PLAT_ATTR_DIRECTORY) {
            if (!wcscmp(e.name, LICENSES)) plat_delete_tree_quiet(from);
            else if (!plat_move(from, to, 0)) all = false;
            continue;
        }
        char name[300];
        bool own = u8_from_w(name, sizeof name, e.name, -1) > 0 && marker_lists(text, name);
        for (int i = 0; i < p->count && !own; i++) own = !strcmp(name, p->files[i].name);
        if (own ? !plat_delete_file(from) : !plat_move(from, to, 0)) all = false;
    }
    if (d) plat_dir_close(d);
    if (!all) return;                           /* the next start tries again, and needs the list of names */
    if (path_join(from, countof(from), old, MARKER)) plat_delete_file(from);
    plat_remove_dir(old);
}

typedef struct Folders { Path dir, fresh, old; } Folders;

static void recover(const MediaPackage *p, const Folders *f) {
    bool good = is_current(f->fresh, p);
    if (is_dir(f->old)) {
        if (!is_dir(f->dir) && !(good && move_soon(f->fresh, f->dir))) move_soon(f->old, f->dir);
        if (is_dir(f->old) && is_dir(f->dir)) finish_old(p, f->old, f->dir);
    }
    if (is_dir(f->fresh) && !is_current(f->fresh, p)) plat_delete_tree_quiet(f->fresh);
}

static MediaState exchange(const MediaPackage *p, const Folders *f) {
    if (is_dir(f->dir)) {
        if (is_dir(f->old) || !move_soon(f->dir, f->old)) return MEDIA_IN_USE;
        step(4);
    }
    if (!move_soon(f->fresh, f->dir)) {
        if (is_dir(f->old)) plat_move(f->old, f->dir, 0);
        return MEDIA_IN_USE;
    }
    step(5);
    if (is_dir(f->old)) finish_old(p, f->old, f->dir);
    step(6);
    return MEDIA_READY;
}

/* ---- the download ------------------------------------------------------------------------------------------- */

static bool disk_full(uint32_t e) { return e == PLAT_ERR_DISK_FULL || e == PLAT_ERR_HANDLE_DISK_FULL; }

typedef struct Take { PlatFile *f; PlatHttpHead head; bool placed, full, too_long; uint64_t at, told, size; } Take;

static bool take(void *user, const void *bytes, uint32_t n) {
    Take *t = user;
    if (stopped()) return false;
    if (!t->placed) {
        if (!plat_file_seek(t->f, (int64_t)t->head.from, PLAT_SEEK_SET, NULL)) return false;
        t->at = t->head.from;
        t->placed = true;
    }
    if (n > t->size - t->at) { t->too_long = true; return false; }
    if (!plat_file_write_all(t->f, bytes, n)) { t->full = disk_full(plat_last_error()); return false; }
    t->at += n;
    set_progress(t->at, t->size);
    if (t->at - t->told > (1u << 20)) { t->told = t->at; if (G.wake) G.wake(); }
    return true;
}

/* Gets the package into file. A part of an earlier run continues. MEDIA_READY: file has the right SHA-256. */
static MediaState load(const MediaPackage *p, const wchar_t *file, const wchar_t *part) {
    if (is_file(file)) {                        /* from an earlier run */
        if (update_file_ok(file, p->sum)) return MEDIA_READY;
        plat_delete_file(file);
    }
    Take t = { .f = plat_file_open(part, PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_OPEN_ALWAYS | PLAT_SHARE_READ), .size = p->size };
    if (!t.f) return disk_full(plat_last_error()) ? MEDIA_NO_SPACE : MEDIA_NO_RIGHTS;
    uint64_t have = 0;
    plat_file_size(t.f, &have);
    set_state(MEDIA_LOADING, p->name);
    set_progress(have, p->size);
    bool whole = have >= p->size;               /* its SHA-256 decides */
    if (!whole) {
        whole = plat_http_stream(p->url, G.agent, TIMEOUT, have, NULL, take, &t, &G.cancel, &t.head) && (t.head.status == 200 || t.head.status == 206) && t.at == p->size;
        plat_file_flush(t.f);
    }
    plat_file_close(t.f);
    if (stopped()) return MEDIA_NO_ANSWER;
    if (t.full) return MEDIA_NO_SPACE;
    if (!whole && !t.too_long) return MEDIA_NO_ANSWER;      /* the part stays */
    if (t.too_long || !update_file_ok(part, p->sum)) { plat_delete_file(part); return MEDIA_BAD_FILE; }
    return plat_move(part, file, PLAT_MOVE_REPLACE | PLAT_MOVE_WRITE_THROUGH) ? MEDIA_READY : MEDIA_NO_RIGHTS;
}

static MediaState unpack(const MediaPackage *p, const wchar_t *file, const wchar_t *dest) {
    set_state(MEDIA_UNPACKING, p->name);
    ArcRequest r = { .op = ARC_OP_EXTRACT, .archive = file, .dest = dest, .rule = ARC_RULE_REPLACE };
    ArcJob *j = arc_start(&r, NULL, NULL);
    ArcResult end = { .status = ARC_WORKER_STOPPED };
    while (j && !arc_finished(j, &end)) {
        ArcQuestion q;
        if (stopped() || arc_question(j, &q)) arc_cancel(j);        /* our packages ask nothing */
        plat_sleep(20);
    }
    if (j) arc_free(j);
    if (end.status == ARC_DISK_FULL) return MEDIA_NO_SPACE;
    if (end.status == ARC_IO || end.status == ARC_PARTIAL) return MEDIA_NO_RIGHTS;
    if (stopped()) return MEDIA_NO_ANSWER;
    if (end.status == ARC_BROKEN || end.status == ARC_NOT_ARCHIVE) return MEDIA_BAD_FILE;
    if (end.status != ARC_OK) return MEDIA_NOT_UNPACKED;
    step(2);
    if (!has_files(dest, p)) return MEDIA_NOT_UNPACKED;         /* a virus scanner took one */
    if (!right_files(dest, p)) return stopped() ? MEDIA_NO_ANSWER : MEDIA_BAD_FILE;
    if (!flush_files(dest, p)) return MEDIA_NOT_UNPACKED;
    return marker_write(dest, p) ? MEDIA_READY : MEDIA_NO_SPACE;
}

/* ---- one package ---------------------------------------------------------------------------------------------- */

static bool wanted(const MediaPackage *p) {     /* libmpv is only for the player, which is an option of setup */
    Path player;
    return strcmp(p->name, "mpv") || (path_join(player, countof(player), G.app, L"ConquerorPlayer" PLAT_EXE) && is_file(player));
}

static bool folders(const MediaPackage *p, Folders *f) {
    path_of(f->dir, G.app, p->name, L"");
    path_of(f->fresh, G.app, p->name, L".new");
    path_of(f->old, G.app, p->name, L".old");
    return f->dir[0] && f->fresh[0] && f->old[0];
}

/* Nothing to do for this package, also no change that stopped. It writes nothing, so it needs no lock. */
static bool settled(const MediaPackage *p) {
    Folders f;
    return !wanted(p) || (folders(p, &f) && is_current(f.dir, p) && !is_dir(f.fresh) && !is_dir(f.old));
}

static MediaState get_one(const MediaPackage *p, const wchar_t *own) {
    Folders f;
    if (!folders(p, &f)) return MEDIA_NO_RIGHTS;
    recover(p, &f);
    if (is_current(f.fresh, p)) return exchange(p, &f);                          /* a program used the old one the last time */
    if (is_current(f.dir, p) && (!G.asked || right_files(f.dir, p))) return MEDIA_READY;     /* the user asked: also the bytes */
    if (right_files(f.dir, p) && marker_write(f.dir, p)) return MEDIA_READY;      /* setup or an older version put them there */
    if (stopped()) return MEDIA_NO_ANSWER;

    if (!plat_make_dir(f.fresh)) return disk_full(plat_last_error()) ? MEDIA_NO_SPACE : MEDIA_NO_RIGHTS;
    MediaState end = MEDIA_READY;
    uint64_t room = 0, here = 0;
    Path file, part;
    wchar_t version[60];
    swprintf(version, countof(version), L"-%hs.7z", p->version);
    path_of(file, G.folder, p->name, version);
    path_of(part, G.folder, p->name, wcscat(version, L".part"));
    if ((plat_disk_space(G.app, &room, NULL, NULL) && room / UNPACKED < p->size) || (!own && plat_disk_space(G.folder, &here, NULL, NULL) && here < p->size)) end = MEDIA_NO_SPACE;
    else if (!own && !G.asked && !is_file(file) && G.metered()) end = MEDIA_METERED;
    else if (!own) end = load(p, file, part);
    if (end == MEDIA_READY) {
        if (!own) step(1);
        end = unpack(p, own ? own : file, f.fresh);
        if (end == MEDIA_READY) { step(3); plat_delete_file(file); }
        else if (end == MEDIA_BAD_FILE) plat_delete_file(file);
    }
    if (end != MEDIA_READY) { plat_delete_tree_quiet(f.fresh); return end; }
    return exchange(p, &f);
}

/* ---- the worker ----------------------------------------------------------------------------------------------- */

static bool all_settled(void) {
    for (int i = 0; i < G.count; i++) if (!settled(&G.list[i])) return false;
    return true;
}

/* What the process with the lock has now. */
static void look_at_other(void) {
    for (int i = 0; i < G.count; i++) {
        Path part;
        wchar_t end[60];
        swprintf(end, countof(end), L"-%hs.7z.part", G.list[i].version);
        path_of(part, G.folder, G.list[i].name, end);
        PlatFile *f = plat_file_open(part, PLAT_OPEN_READ | PLAT_SHARE_ALL);
        if (!f) continue;
        uint64_t size = 0;
        plat_file_size(f, &size);
        plat_file_close(f);
        set_state(MEDIA_LOADING, G.list[i].name);
        set_progress(size, G.list[i].size);
        if (G.wake) G.wake();
        return;
    }
    set_state(MEDIA_CHECKING, NULL);
}

static void clear_downloads(void) {             /* also those of other versions */
    PlatDir *d = plat_dir_open(G.folder, 0);
    PlatDirEntry e;
    Path path;
    while (d && plat_dir_next(d, &e)) {
        size_t n = wcslen(e.name);
        bool ours = (n > 3 && !wcscmp(e.name + n - 3, L".7z")) || (n > 8 && !wcscmp(e.name + n - 8, L".7z.part"));
        if (ours && !(e.attrs & PLAT_ATTR_DIRECTORY) && path_join(path, countof(path), G.folder, e.name)) plat_delete_file(path);
    }
    if (d) plat_dir_close(d);
}

static MediaState all(const char **name) {
    MediaState end = MEDIA_READY;
    const MediaPackage *own = NULL;
    *name = NULL;
    if (G.file[0]) {
        for (int i = 0; i < G.count && !own; i++) if (update_file_ok(G.file, G.list[i].sum)) own = &G.list[i];
        if (!own) return MEDIA_BAD_FILE;
    }
    for (int k = own ? -1 : 0; k < G.count; k++) {          /* the file of the user first, then the others from the server */
        const MediaPackage *p = k < 0 ? own : &G.list[k];
        if (k >= 0 && (p == own || !wanted(p))) continue;
        MediaState s = get_one(p, k < 0 ? G.file : NULL);
        if (stopped()) return MEDIA_NO_ANSWER;
        if (s == MEDIA_READY) continue;
        if (end == MEDIA_READY || (end == MEDIA_IN_USE && s != MEDIA_IN_USE)) { end = s; *name = p->name; }   /* a failure is more important than a wait */
        if (s != MEDIA_IN_USE && s != MEDIA_BAD_FILE) break;        /* the next package would have the same problem */
    }
    if (end == MEDIA_READY) clear_downloads();
    return end;
}

static unsigned work(void *arg) {
    (void)arg;
    if (!G.file[0] && !G.asked && all_settled()) { set_state(MEDIA_READY, NULL); return 0; }
    plat_thread_priority(NULL, PLAT_PRIORITY_BACKGROUND_BEGIN);
    Path path;
    PlatFile *one = NULL;
    plat_make_dirs(G.folder);
    if (!path_join(path, countof(path), G.folder, L"media.lock")) { set_state(MEDIA_NO_RIGHTS, NULL); return 0; }
    while (!(one = plat_file_open(path, PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_OPEN_ALWAYS))) {     /* no share: one process does the work */
        if (stopped() || plat_last_error() != PLAT_ERR_SHARING_VIOLATION) { set_state(stopped() ? MEDIA_NO_ANSWER : MEDIA_NO_RIGHTS, NULL); return 0; }
        look_at_other();
        plat_sleep(200);
    }
    set_state(MEDIA_CHECKING, NULL);
    const char *name;
    MediaState end = all(&name);
    plat_file_close(one);
    set_state(end, name);
    return 0;
}

bool mediaget_ended(MediaState s) { return s >= MEDIA_READY; }

void mediaget_init(const MediaConfig *c) {
    memset(&G, 0, sizeof G);
    wcsncpy(G.app, c->app, countof(G.app) - 1);
    wcsncpy(G.folder, c->folder, countof(G.folder) - 1);
    snprintf(G.agent, sizeof G.agent, "%s", c->agent);
    G.list = c->list;
    G.count = c->count < MAX_PACKAGES ? c->count : MAX_PACKAGES;
    G.metered = c->metered ? c->metered : plat_http_metered;
    G.wake = c->wake;
}

static void begin(bool asked, const wchar_t *file) {
    if (!G.list) return;
    MediaInfo i;
    mediaget_get(&i);
    if (i.state != MEDIA_IDLE && !mediaget_ended(i.state)) return;
    if (G.thread) {
        plat_thread_join(G.thread, PLAT_FOREVER);           /* it set its last state: it ends now */
        plat_thread_free(G.thread);
    }
    G.asked = asked;
    G.file[0] = 0;
    if (file) wcsncpy(G.file, file, countof(G.file) - 1);
    set_state(MEDIA_CHECKING, NULL);
    G.thread = plat_thread_start(work, NULL);
    if (!G.thread) set_state(MEDIA_NO_ANSWER, NULL);
}
void mediaget_start(bool asked) { begin(asked, NULL); }
void mediaget_use_file(const wchar_t *path) { begin(false, path); }

void mediaget_get(MediaInfo *out) {
    plat_lock(&lock);
    *out = G.info;
    plat_unlock(&lock);
}

void mediaget_quit(void) {
    plat_atomic_set(&G.cancel, 1);
    if (!G.thread) return;
    if (plat_thread_join(G.thread, 1500)) plat_thread_free(G.thread);   /* else the end of the process ends it */
    G.thread = NULL;
}
