/* lyricmany.c: see lyricmany.h. */
#include "lyricmany.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bare.h"
#include "covers.h"
#include "details.h"
#include "kit.h"
#include "lyricjob.h"
#include "pages.h"
#include "panel.h"
#include "queue.h"
#include "store.h"
#include "../plat/plat_file.h"
#include "../plat/plat_paths.h"
#include "../plat/plat_quick.h"
#include "../plat/plat_sync.h"
#include "../plat/plat_text.h"

#define OFFLINE_ENDS 3          /* so many songs without an answer, one after the other, end the search */
#define FEED 200                /* songs in one frame */

typedef struct Saved { wchar_t *path; char *song, *text; } Saved;

static struct {
    PlatLock lock;
    PlatCond more;
    PlatThread *thread;
    PlatAtomic quit;
    bool on, shows;             /* shows: the user did not close the result */
    /* of the window */
    int64_t *ids;
    int nids, at;
    bool again;
    /* under the lock. The worker takes v[c.done], and the window adds at v[fed] */
    LyricAsk **v;
    bool *found;                /* its words are in the cache */
    int fed;
    bool all, ended;
    LyricCount c;
    const wchar_t *folder;
} L;

static struct {
    PlatLock lock;
    PlatThread *thread;
    bool undo, ended, many;
    LyricAsk **v;               /* the songs to save. own: they belong to this job */
    int n;
    LyricAsk *own;
    Saved *saved;               /* of the last save */
    int nsaved;
    int done, failed, there;
} F;

/* ---- the search ---- */

static bool halt(void *ctx) { (void)ctx; return plat_atomic_get(&L.quit) || !covers_enabled(); }

/* The words in the tags of a file, for free(). */
static char *tag_words(const char *path) {
    enum { ROOM = 1 << 16 };
    wchar_t *w = malloc(sizeof *w * PLAT_LONG_PATH_MAX);
    char *text = malloc(ROOM);
    PlatStat st;
    PlatProps *p = NULL;
    if (w && text && plat_utf8_to_utf16(path, -1, w, PLAT_LONG_PATH_MAX) > 0 && plat_stat(w, &st) &&
        !(st.attrs & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS))) p = plat_props_open(w, false);
    if (text) text[0] = 0;
    if (p) { plat_props_get(p, "System.Music.Lyrics", text, ROOM); plat_props_close(p); }
    free(w);
    if (text && text[0]) return text;
    free(text);
    return NULL;
}

static unsigned search(void *arg) {
    (void)arg;
    bool os = plat_thread_os_begin(PLAT_APARTMENT_MULTI);
    int silent = 0;
    plat_lock(&L.lock);
    while (!plat_atomic_get(&L.quit)) {
        int i = L.c.done;
        if (i == L.fed) {
            if (L.all) break;
            plat_cond_wait(&L.more, &L.lock, 500);
            continue;
        }
        LyricAsk *a = L.v[i];
        plat_unlock(&L.lock);
        if (!covers_enabled()) { plat_atomic_set(&L.quit, 1); plat_lock(&L.lock); break; }   /* the user turned the search off */
        a->tag = tag_words(a->path);
        a->online = covers_enabled();
        a->youtube = covers_youtube_enabled();
        LyricAnswer r = lyricfind(a, halt, NULL);
        plat_lock(&L.lock);
        if (!halt(NULL)) {   /* an answer after a stop is not complete */
            LyricCount *c = &L.c;
            silent = r.state == LYRIC_OFFLINE ? silent + 1 : 0;
            bool web = r.from == LYRIC_FROM_WEB || r.from == LYRIC_FROM_YOUTUBE;
            if (r.state == LYRIC_FOUND) ++*(!web ? &c->had : r.l.synced ? &c->timed : &c->plain);
            else ++*(r.state == LYRIC_INSTRUMENTAL ? &c->silent : r.state == LYRIC_OFFLINE ? &c->offline : &c->missing);
            L.found[i] = r.state == LYRIC_FOUND && web;
            c->done++;
            if (silent == OFFLINE_ENDS) { c->offline += c->total - c->done; c->done = c->total; plat_atomic_set(&L.quit, 1); }
        }
        lyricfind_free(&r);
        bare_wake();
    }
    L.ended = true;
    plat_unlock(&L.lock);
    if (os) plat_thread_os_end();
    bare_wake();
    return 0;
}

static void forget(void) {
    for (int i = 0; i < L.fed; i++) lyricjob_drop(L.v[i]);
    free(L.v);
    free(L.found);
    free(L.ids);
    L.v = NULL;
    L.found = NULL;
    L.ids = NULL;
    L.fed = L.nids = L.at = 0;
    L.c = (LyricCount){ 0 };
    L.shows = false;
}

bool lyricmany_can(void) { return !L.on && !F.thread && covers_enabled() && !store_is_private(); }

bool lyricmany_start(const int64_t *ids, int n) {
    if (n <= 0 || !lyricmany_can()) return false;
    forget();
    L.ids = malloc(sizeof *ids * (size_t)n);
    L.v = calloc((size_t)n, sizeof *L.v);
    L.found = calloc((size_t)n, sizeof *L.found);
    L.folder = lyricjob_folder();
    if (!L.ids || !L.v || !L.found || !L.folder) { forget(); return false; }
    for (int i = 0; i < n; i++) {
        int at = queue_find(ids[i]);
        if (at >= 0 && Q.l.v[at].kind == PLIST_SONG && !strstr(Q.l.v[at].path, "://")) L.ids[L.nids++] = ids[i];
    }
    if (!L.nids) { forget(); return false; }
    L.again = n == 1;           /* the user asks for this song: also when it was not found some days ago */
    F.many = false;             /* the result of this search shows "Save as .lrc", not the Undo of an earlier save */
    L.c.total = L.nids;
    L.c.runs = L.on = L.shows = true;
    L.all = L.ended = false;
    plat_atomic_set(&L.quit, 0);
    L.thread = plat_thread_start(search, NULL);
    if (!L.thread) { L.on = false; forget(); return false; }
    bare_wake();
    return true;
}

bool lyricmany_start_items(const PlistItem *items, int n) {
    int64_t *ids = n > 0 ? malloc(sizeof *ids * (size_t)n) : NULL;
    for (int i = 0; ids && i < n; i++) ids[i] = items[i].id;
    bool ok = ids && lyricmany_start(ids, n);
    free(ids);
    return ok;
}

void lyricmany_cancel(void) {
    if (!L.on) return;
    plat_atomic_set(&L.quit, 1);
    plat_lock(&L.lock);
    plat_cond_wake(&L.more);
    plat_unlock(&L.lock);
}

bool lyricmany_count(LyricCount *c) {
    plat_lock(&L.lock);
    *c = L.c;
    plat_unlock(&L.lock);
    return L.shows;
}

/* Gives the songs to the worker as soon as their tags are read. */
static void feed(void) {
    bool wait = false;
    plat_lock(&L.lock);
    for (int k = 0; k < FEED && L.at < L.nids; k++) {
        int i = queue_find(L.ids[L.at]);
        if (i >= 0 && !Q.l.v[i].read) { wait = true; break; }
        L.at++;
        LyricAsk *a = i >= 0 ? lyricjob_new(&Q.l.v[i]) : NULL;
        if (!a) { L.c.total--; continue; }   /* it left the queue */
        a->any = true;
        a->again = L.again;
        a->folder = L.folder;
        L.v[L.fed++] = a;
    }
    L.all = L.at == L.nids;
    plat_cond_wake(&L.more);
    bool more = !L.all;
    plat_unlock(&L.lock);
    if (more) bare_wake_in(wait ? 0.1f : 0);
}

/* ---- the .lrc files ---- */

/* True: it is a new file. A file that is there stays as it is. */
static bool write_new(const wchar_t *path, const char *text) {
    size_t n = wcslen(path) + 32;
    wchar_t *tmp = malloc(sizeof *tmp * n);
    if (!tmp) return false;
    swprintf(tmp, n, L"%ls.%u.tmp", path, (unsigned)plat_process_id());
    PlatFile *f = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
    bool ok = f && plat_file_write_all(f, text, strlen(text)), made = f != NULL;
    if (f) plat_file_close(f);
    ok = ok && plat_move(tmp, path, 0);      /* it fails when the file is there */
    if (made && !ok) plat_delete_file(tmp);
    free(tmp);
    return ok;
}

static void save(const LyricAsk *a) {
    LyricAsk ask = *a;
    ask.online = ask.again = false;          /* the words are in the cache */
    ask.any = true;
    ask.tag = NULL;
    LyricAnswer r = lyricfind(&ask, NULL, NULL);
    wchar_t *path = malloc(sizeof *path * PLAT_LONG_PATH_MAX);
    PlatStat st;
    bool beside = path && lyricfind_beside(a->path, path, PLAT_LONG_PATH_MAX);
    if (beside && plat_stat(path, &st)) F.there++;
    else if (!beside || !r.text || !write_new(path, r.text)) F.failed++;
    else {
        F.done++;
        Saved s = { _wcsdup(path), _strdup(a->path), r.text };
        r.text = NULL;
        if (s.path && s.song) F.saved[F.nsaved++] = s;
        else { free(s.path); free(s.song); free(s.text); }
    }
    free(path);
    lyricfind_free(&r);
}

static void take_back(const Saved *s) {
    size_t n = 0;
    char *now = store_read(s->path, 1 << 21, &n);
    PlatStat st;
    if (now && n == strlen(s->text) && !memcmp(now, s->text, n) && plat_delete_file(s->path)) F.done++;
    else if (plat_stat(s->path, &st)) F.failed++;     /* the user changed it since, or it is read-only */
    free(now);
}

static void drop_saved(void) {
    for (int i = 0; i < F.nsaved; i++) { free(F.saved[i].path); free(F.saved[i].song); free(F.saved[i].text); }
    free(F.saved);
    F.saved = NULL;
    F.nsaved = 0;
}

static unsigned files(void *arg) {
    (void)arg;
    if (F.undo) for (int i = 0; i < F.nsaved; i++) take_back(&F.saved[i]);
    else for (int i = 0; i < F.n; i++) save(F.v[i]);
    plat_lock(&F.lock);
    F.ended = true;
    plat_unlock(&F.lock);
    bare_wake();
    return 0;
}

static void start_files(bool undo) {
    F.undo = undo;
    F.ended = false;
    F.done = F.failed = F.there = 0;
    F.thread = plat_thread_start(files, NULL);
}

static void save_these(LyricAsk **v, int n, LyricAsk *own) {
    drop_saved();
    F.saved = calloc((size_t)n, sizeof *F.saved);
    F.v = F.saved ? v : NULL;
    F.n = F.v ? n : 0;
    F.own = own;
    F.many = !own;
    if (F.n) start_files(false);
    if (!F.thread) { free(v); lyricjob_drop(own); F.v = NULL; F.own = NULL; }
}

static void save_found(void) {
    LyricAsk **v = L.on || F.thread || !L.fed ? NULL : malloc(sizeof *v * (size_t)L.fed);
    int n = 0;
    for (int i = 0; v && i < L.fed; i++) if (L.found[i]) v[n++] = L.v[i];
    if (n) save_these(v, n, NULL);
    else free(v);
}

void lyricmany_save_one(const PlistItem *it) {
    if (F.thread) return;
    LyricAsk *a = lyricjob_new(it), **v = malloc(sizeof *v);
    if (!a || !v) { lyricjob_drop(a); free(v); return; }
    a->folder = lyricjob_folder();
    v[0] = a;
    save_these(v, 1, a);
}

bool lyricmany_saved(const char *path) {
    for (int i = 0; !F.thread && i < F.nsaved; i++) if (!strcmp(F.saved[i].song, path)) return true;
    return false;
}

void lyricmany_undo(void) { if (!F.thread && F.nsaved) start_files(true); }

static void files_end(void) {
    char text[200], count[48];
    kit_count(count, sizeof count, F.done, ".lrc file", ".lrc files");
    if (F.undo) {
        if (F.failed) snprintf(text, sizeof text, "Removed %s. %d changed since the save, so %s.", count, F.failed, F.failed == 1 ? "it stays" : "they stay");
        else snprintf(text, sizeof text, "Removed %s.", count);
        drop_saved();
    } else if (F.failed) snprintf(text, sizeof text, "Saved %s. %d couldn't be saved.", count, F.failed);
    else if (F.there) snprintf(text, sizeof text, "Saved %s. %d %s there before.", count, F.there, F.there == 1 ? "was" : "were");
    else snprintf(text, sizeof text, "Saved %s.", count);
    kit_say(text);
    free(F.v);
    lyricjob_drop(F.own);
    F.v = NULL;
    F.own = NULL;
    pages_ask_words();
}

/* ---- each frame ---- */

static void summary(const LyricCount *c, char *out, size_t cap) {
    char songs[48];
    kit_count(songs, sizeof songs, c->total, "song", "songs");
    snprintf(out, cap, "Lyrics for %d of %s.", c->timed + c->plain + c->had, songs);
}

void lyricmany_frame(void) {
    if (L.on) {
        feed();
        plat_lock(&L.lock);
        bool ended = L.ended;
        plat_unlock(&L.lock);
        if (ended) {
            plat_thread_join(L.thread, PLAT_FOREVER);
            plat_thread_free(L.thread);
            L.thread = NULL;
            L.on = L.c.runs = false;
            L.c.total = L.c.done;            /* a stop: only the songs that have an answer count */
            char text[120];
            summary(&L.c, text, sizeof text);
            if (!L.c.total) L.shows = false;
            else if (side_open() != SIDE_QUEUE && !details_is_open()) kit_say(text);
            if (L.c.timed + L.c.plain) pages_ask_words();
        }
    }
    if (F.thread) {
        plat_lock(&F.lock);
        bool ended = F.ended;
        plat_unlock(&F.lock);
        if (!ended) return;
        plat_thread_join(F.thread, PLAT_FOREVER);
        plat_thread_free(F.thread);
        F.thread = NULL;
        files_end();
    }
}

static void part(char *out, size_t cap, int n, const char *text) {
    size_t at = strlen(out);
    if (n && at < cap) snprintf(out + at, cap - at, "%s%d %s", at ? "  \xC2\xB7  " : "", n, text);
}

void lyricmany_row(int place) {
    LyricCount c;
    char text[120], more[240] = "";
    if (!lyricmany_count(&c)) return;
    if (c.runs) snprintf(text, sizeof text, "Looking for lyrics: %d of %d\xE2\x80\xA6", c.done + (c.done < c.total), c.total);
    else {
        summary(&c, text, sizeof text);
        part(more, sizeof more, c.timed, "with times");
        part(more, sizeof more, c.plain, "without times");
        part(more, sizeof more, c.had, "had them before");
        part(more, sizeof more, c.silent, c.silent == 1 ? "has no words" : "have no words");
        part(more, sizeof more, c.missing, "not found");
        part(more, sizeof more, c.offline, "without an answer");
    }
    bare_row(.width = BARE_GROW, .align = BARE_CENTER, .gap = 6, .pad = { 0, 0, 0, 6 }, .a11y = { .role = BARE_ROLE_GROUP, .label = "Lyrics search" }) {
        bare_column(.width = BARE_GROW, .gap = 1) {
            bare_text(text, .size = 12, .color = DIM, .nowrap = true, .ellipsis = true, .max_lines = 1);
            if (more[0]) bare_text(more, .size = 11.5f, .color = FAINT, .max_lines = 3);
        }
        if (c.runs) { if (kit_button(BARE_IDI("lm_stop", place), "Stop", false, plat_atomic_get(&L.quit) != 0)) lyricmany_cancel(); }
        else {
            if (F.nsaved && F.many) { if (kit_button(BARE_IDI("lm_undo", place), "Undo", false, F.thread != NULL)) lyricmany_undo(); }
            else if (c.timed + c.plain && kit_button(BARE_IDI("lm_save", place), "Save as .lrc", false, F.thread != NULL)) save_found();
            if (kit_icon_button(BARE_IDI("lm_close", place), "Close the result", IC_CLOSE, 10, 26, false)) L.shows = false;
        }
    }
}

void lyricmany_stop(void) {
    lyricmany_cancel();
    if (L.thread && plat_thread_join(L.thread, 200)) { plat_thread_free(L.thread); L.thread = NULL; L.on = false; forget(); }
    if (F.thread && plat_thread_join(F.thread, 5000)) { plat_thread_free(F.thread); F.thread = NULL; }
}
