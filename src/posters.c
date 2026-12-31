/* posters.c: pictures of files that Bare and the system cannot show (posters.h). Each worker runs one program for one file. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "fs.h"
#include "pics.h"
#include "posters.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_media.h"

enum { POSTER_PATH = 2048, POSTER_QUEUE = 64, POSTER_CACHE = 1024, POSTER_LIMIT = 2000, POSTER_WORKERS = 3 };
#define POSTER_BYTES (400ull << 20)    /* the most space of all the pictures */

typedef struct PosterRequest {
    wchar_t path[POSTER_PATH];
    uint64_t key, size, mtime;
    uint32_t frame;
} PosterRequest;

typedef struct PosterResult { uint64_t key; bool ready; } PosterResult;

static struct {
    PlatLock lock;
    PlatCond changed;
    PlatThread *thread[POSTER_WORKERS];
    wchar_t folder[POSTER_PATH];
    wchar_t ffmpeg[POSTER_PATH], doc[POSTER_PATH];
    bool quit, clearing, tried;
    uint32_t frame, generation;
    PosterRequest waiting[POSTER_QUEUE], busy[POSTER_WORKERS];
    int queued;
    PosterResult recent[POSTER_CACHE];
    unsigned next;
    void (*wake)(void);
} P = { .lock = PLAT_LOCK_INIT, .changed = PLAT_COND_INIT };
static PlatLock prune_lock = PLAT_LOCK_INIT;

static uint64_t poster_key(const wchar_t *path, uint64_t size, uint64_t mtime) {
    uint64_t h = 1469598103934665603ull;
    for (const wchar_t *p = path; *p; p++) h = (h ^ (uint32_t)*p) * 1099511628211ull;
    h = (h ^ size) * 1099511628211ull;
    h = (h ^ mtime) * 1099511628211ull;
    return h ? h : 1;
}

static bool poster_path(uint64_t key, wchar_t *out, int cap) {
    wchar_t name[36];
    swprintf(name, countof(name), L"poster-%016llx.png", (unsigned long long)key);
    return path_join(out, cap, P.folder, name);
}

static bool cache_name(const wchar_t *name) {
    if (wcslen(name) != 27 || wcsncmp(name, L"poster-", 7) || wcscmp(name + 23, L".png")) return false;
    for (int i = 7; i < 23; i++)
        if (!wcschr(L"0123456789abcdef", name[i])) return false;
    return true;
}

/* The picture with this name is gone: the next look at its file makes it again. */
static void forget(const wchar_t *name) {
    uint64_t key = wcstoull(name + 7, NULL, 16);
    plat_lock(&P.lock);
    for (int i = 0; i < POSTER_CACHE; i++) if (P.recent[i].key == key) P.recent[i] = (PosterResult){ 0 };
    plat_unlock(&P.lock);
}

/* Removes the oldest pictures until the rest is small enough. */
static void prune(bool all) {
    wchar_t pattern[POSTER_PATH], file[POSTER_PATH];
    if (!path_join(pattern, countof(pattern), P.folder, L"poster-*.png")) return;
    plat_lock(&prune_lock);
    int count;
    uint64_t bytes;
    do {
        count = 0, bytes = 0;
        wchar_t oldest[36] = L"";
        uint64_t first = UINT64_MAX, first_size = 0;
        PlatDirEntry info;
        PlatDir *scan = plat_dir_open(pattern, PLAT_DIR_PATTERN);
        if (!scan) break;
        while (plat_dir_next(scan, &info)) {
            if ((info.attrs & (PLAT_ATTR_DIRECTORY | PLAT_ATTR_REPARSE_POINT)) || !cache_name(info.name)) continue;
            count++;
            bytes += info.size;
            if (all && path_join(file, countof(file), P.folder, info.name)) plat_delete_file(file);
            else if (info.written < first) {
                first = info.written;
                first_size = info.size;
                wcscpy(oldest, info.name);
            }
        }
        plat_dir_close(scan);
        if (all || (count <= POSTER_LIMIT && bytes <= POSTER_BYTES) || !oldest[0] ||
            !path_join(file, countof(file), P.folder, oldest) || !plat_delete_file(file)) break;
        forget(oldest);
        count--, bytes -= first_size;
    } while (count > POSTER_LIMIT || bytes > POSTER_BYTES);
    plat_unlock(&prune_lock);
}

static bool request_current(int me, uint32_t generation) {
    plat_lock_shared(&P.lock);
    bool current = !P.quit && generation == P.generation && P.frame - P.busy[me].frame <= 2;
    plat_unlock_shared(&P.lock);
    return current;
}

static bool regular_file(const PosterRequest *r, const wchar_t *path) {
    PlatStat info;
    if (!plat_stat(path, &info) ||
        (info.attrs & (PLAT_ATTR_DIRECTORY | PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN |
                       PLAT_ATTR_RECALL_ON_DATA_ACCESS))) return false;
    return info.size == r->size && info.written == r->mtime;
}

/* Runs one program. True when it ended without an error. low: for a video, which can take all of a processor for seconds. A still picture
 * has the usual priority, because the user looks at its place, and a busy computer can hold a low one back for seconds. */
static bool run(int me, uint32_t generation, const wchar_t *exe, wchar_t *cmd, uint64_t limit, bool low) {
    PlatProcSpec spec = { .exe = exe, .cmdline = cmd, .cwd = P.folder, .flags = PLAT_PROC_NO_WINDOW | (low ? PLAT_PROC_LOW_PRIORITY : 0) };
    PlatProc *process = plat_proc_start(&spec);
    if (!process) return false;
    uint64_t start = plat_ticks_ms();
    void *wait_on[1] = { process };
    int wait;
    do {
        wait = plat_wait_any(wait_on, 1, 30);
        if (wait == PLAT_WAIT_TIMEOUT && (!request_current(me, generation) || plat_ticks_ms() - start > limit)) {
            plat_proc_kill(process, PLAT_ERR_CANCELLED);
            plat_wait(process, 500);
            break;
        }
    } while (wait == PLAT_WAIT_TIMEOUT);
    uint32_t code;
    bool ok = wait == 0 && plat_proc_exit_code(process, &code) && code == 0;
    plat_proc_free(process);
    return ok;
}

static bool decode(int me, const PosterRequest *r, const wchar_t *dest, uint32_t generation) {
    plat_lock(&P.lock);
    if (!P.tried) {
        P.tried = true;
        wchar_t self[POSTER_PATH], dir[POSTER_PATH];
        fs_find_tool(L"CONQUEROR_FFMPEG", L"ffmpeg" PLAT_EXE, P.ffmpeg, countof(P.ffmpeg));
        if (!plat_exe_path(self, countof(self)) || !path_parent(self, dir, countof(dir)) ||
            !path_join(P.doc, countof(P.doc), dir, L"ConquerorDoc" PLAT_EXE) || plat_attrs(P.doc) == PLAT_ATTR_INVALID) P.doc[0] = 0;
    }
    plat_unlock(&P.lock);
    wchar_t file[POSTER_PATH + 16], id[40], leaf[64], temp[POSTER_PATH], cmd[POSTER_PATH * 3 + 400];
    path_for_api(file, countof(file), r->path);
    if (!regular_file(r, file) || !request_current(me, generation) || !plat_guid_text(id)) return false;
    swprintf(leaf, countof(leaf), L".poster-%ls.png", id);
    if (!path_join(temp, countof(temp), P.folder, leaf)) return false;

    char ext[16];
    pics_ext(r->path, ext, sizeof ext);
    PicClass class = pics_class(ext);
    bool ok = false, own = class == PIC_RAW || class == PIC_DOC || (class == PIC_MADE && !pics_by_ffmpeg(ext));
    if (own && P.doc[0] && swprintf(cmd, countof(cmd), L"\"%ls\" picture \"%ls\" \"%ls\"", P.doc, file, temp) > 0)
        ok = run(me, generation, P.doc, cmd, 15000, false);
    /* a photo that ffmpeg reads from the RAW data has wrong colours, so there it is not the second choice */
    if (!ok && (class == PIC_NONE || class == PIC_PLAIN || class == PIC_MADE) && P.ffmpeg[0] && request_current(me, generation)) {
        plat_delete_file(temp);
        bool still = class != PIC_NONE, svg = !strcmp(ext, "svg") || !strcmp(ext, "svgz");
        const wchar_t *before = svg ? L"-f svg_pipe -width 1200 -height 1200 -keep_ar 1 " : !strcmp(ext, "exr") ? L"-apply_trc iec61966_2_1 " : L"";
        const wchar_t *size = still ? L"scale=w='min(2560,iw)':h='min(2560,ih)':force_original_aspect_ratio=decrease,format=rgba"
                                    : L"scale=384:384:force_original_aspect_ratio=decrease,format=rgb24";
        if (swprintf(cmd, countof(cmd), L"\"%ls\" -nostdin -v error -n -threads 1 -filter_threads 1 -protocol_whitelist file %ls-i \"%ls\" "
                     L"-map 0:v:0 -vf \"%ls\" -frames:v 1 -update 1 \"%ls\"", P.ffmpeg, before, file, size, temp) > 0)
            ok = run(me, generation, P.ffmpeg, cmd, still ? 12000 : 5000, !still);
    }
    ok = ok && request_current(me, generation) && regular_file(r, file) && plat_move(temp, dest, PLAT_MOVE_WRITE_THROUGH);
    if (!ok) plat_delete_file(temp);
    return ok;
}

static unsigned worker(void *arg) {
    int me = (int)(intptr_t)arg;
    plat_lock(&P.lock);
    for (;;) {
        while (!P.quit && !P.clearing && !P.queued) plat_cond_wait(&P.changed, &P.lock, PLAT_FOREVER);
        if (P.quit) break;
        if (P.clearing) {
            P.clearing = false;
            plat_unlock(&P.lock);
            prune(true);
            plat_lock(&P.lock);
            continue;
        }
        PosterRequest request = P.waiting[0];       /* the first item on the screen is the first request */
        memmove(P.waiting, P.waiting + 1, sizeof P.waiting[0] * (size_t)--P.queued);
        if (P.frame - request.frame > 1) continue;
        P.busy[me] = request;
        uint32_t generation = P.generation;
        plat_unlock(&P.lock);
        wchar_t dest[POSTER_PATH];
        bool ready = false;
        if (poster_path(request.key, dest, countof(dest))) {
            uint32_t attrs = plat_attrs(dest);
            ready = attrs != PLAT_ATTR_INVALID && !(attrs & (PLAT_ATTR_DIRECTORY | PLAT_ATTR_REPARSE_POINT));
            if (!ready) {
                PlatErr error = plat_make_dirs(P.folder);
                if (error == PLAT_ERR_SUCCESS || error == PLAT_ERR_ALREADY_EXISTS || error == PLAT_ERR_FILE_EXISTS) {
                    ready = decode(me, &request, dest, generation);
                    if (ready) prune(false);
                }
            }
        }
        plat_lock(&P.lock);
        bool wanted = !P.quit && generation == P.generation && P.frame - P.busy[me].frame <= 2;
        P.busy[me].key = 0;
        if (wanted) P.recent[P.next++ % POSTER_CACHE] = (PosterResult){ request.key, ready };
        if (wanted && P.wake) P.wake();
    }
    plat_unlock(&P.lock);
    return 0;
}

void posters_start(void (*wake)(void)) {
    wchar_t base[POSTER_PATH];
    const wchar_t *state_file = db_file();
    if (db_status() == DB_NOT_SAVED || !state_file[0] || !path_parent(state_file, base, countof(base))) return;
    path_join(P.folder, countof(P.folder), base, L"posters");
    P.wake = wake;
    P.quit = false;
}

void posters_frame(void) {
    plat_lock(&P.lock);
    P.frame++;
    plat_unlock(&P.lock);
}

static void wake_worker(void) {
    int i = 0;
    while (i < POSTER_WORKERS && P.thread[i]) i++;
    if (i < POSTER_WORKERS && (i == 0 || P.queued > 1)) P.thread[i] = plat_thread_start(worker, (void *)(intptr_t)i);
    plat_cond_wake(&P.changed);
}

void posters_clear(void) {
    if (!P.folder[0]) return;
    plat_lock(&P.lock);
    memset(P.recent, 0, sizeof P.recent);
    P.queued = 0;
    P.generation++;
    P.clearing = true;
    wake_worker();
    plat_unlock(&P.lock);
}

void posters_stop(void) {
    plat_lock(&P.lock);
    P.quit = true;
    PlatThread *thread[POSTER_WORKERS];
    memcpy(thread, P.thread, sizeof thread);
    memset(P.thread, 0, sizeof P.thread);
    for (int i = 0; i < POSTER_WORKERS; i++) plat_cond_wake(&P.changed);
    plat_unlock(&P.lock);
    for (int i = 0; i < POSTER_WORKERS; i++)
        if (thread[i]) { plat_thread_join(thread[i], 6000); plat_thread_free(thread[i]); }
}

bool posters_failed(const wchar_t *path, uint64_t size, uint64_t mtime) {
    if (!P.folder[0] || wcslen(path) >= POSTER_PATH) return true;
    uint64_t key = poster_key(path, size, mtime);
    bool failed = false;
    plat_lock_shared(&P.lock);
    for (int i = 0; i < POSTER_CACHE; i++) if (P.recent[i].key == key) { failed = !P.recent[i].ready; break; }
    plat_unlock_shared(&P.lock);
    return failed;
}

void posters_new_tools(void) {
    plat_lock(&P.lock);
    P.tried = false;
    for (int i = 0; i < POSTER_CACHE; i++) if (!P.recent[i].ready) P.recent[i] = (PosterResult){ 0 };
    plat_unlock(&P.lock);
}

PosterState posters_get(const wchar_t *path, uint64_t size, uint64_t mtime, uint32_t attrs, wchar_t *out, int cap) {
    if (!P.folder[0] || !path[0] || wcslen(path) >= POSTER_PATH ||
        (attrs & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS))) return POSTER_NONE;
    uint64_t key = poster_key(path, size, mtime);
    plat_lock(&P.lock);
    for (int i = 0; i < POSTER_CACHE; i++) {
        if (P.recent[i].key == key) {
            bool ready = P.recent[i].ready;
            plat_unlock(&P.lock);
            return ready && poster_path(key, out, cap) ? POSTER_READY : POSTER_NONE;
        }
    }
    int b = 0;
    while (b < POSTER_WORKERS && P.busy[b].key != key) b++;
    if (b < POSTER_WORKERS) P.busy[b].frame = P.frame;
    else {
        int at = 0;
        while (at < P.queued && P.waiting[at].key != key) at++;
        if (at == P.queued && at == POSTER_QUEUE) {
            memmove(P.waiting, P.waiting + 1, sizeof P.waiting[0] * (POSTER_QUEUE - 1));
            at = --P.queued;
        }
        if (at == P.queued) {
            P.waiting[at] = (PosterRequest){ .key = key, .size = size, .mtime = mtime, .frame = P.frame };
            wcscpy(P.waiting[at].path, path);
            P.queued++;
        } else P.waiting[at].frame = P.frame;
        wake_worker();
    }
    plat_unlock(&P.lock);
    return POSTER_WAIT;
}
