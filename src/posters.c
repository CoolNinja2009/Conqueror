#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "fs.h"
#include "posters.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_media.h"

enum { POSTER_PATH = 2048, POSTER_QUEUE = 16, POSTER_CACHE = 256, POSTER_LIMIT = 256 };

typedef struct PosterRequest {
    wchar_t video[POSTER_PATH];
    uint64_t key, size, mtime;
    uint32_t frame;
} PosterRequest;

typedef struct PosterResult { uint64_t key; bool ready; } PosterResult;

static struct {
    PlatLock lock;
    PlatCond changed;
    PlatThread *thread;
    wchar_t folder[POSTER_PATH];
    wchar_t ffmpeg[POSTER_PATH];
    bool quit, clearing, tried;
    uint32_t frame, generation;
    PosterRequest waiting[POSTER_QUEUE], busy;
    int queued;
    PosterResult recent[POSTER_CACHE];
    unsigned next;
    void (*wake)(void);
} P = { .lock = PLAT_LOCK_INIT, .changed = PLAT_COND_INIT };

static uint64_t poster_key(const wchar_t *path, uint64_t size, uint64_t mtime) {
    uint64_t h = 1469598103934665603ull;
    for (; *path; path++) h = (h ^ (uint16_t)*path) * 1099511628211ull;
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

static void prune(bool all) {
    wchar_t pattern[POSTER_PATH], file[POSTER_PATH];
    if (!path_join(pattern, countof(pattern), P.folder, L"poster-*.png")) return;
    int count;
    do {
        count = 0;
        wchar_t oldest[36] = L"";
        uint64_t first = UINT64_MAX;
        PlatDirEntry info;
        PlatDir *scan = plat_dir_open(pattern, PLAT_DIR_PATTERN);
        if (!scan) return;
        while (plat_dir_next(scan, &info)) {
            if ((info.attrs & (PLAT_ATTR_DIRECTORY | PLAT_ATTR_REPARSE_POINT)) || !cache_name(info.name)) continue;
            count++;
            if (all && path_join(file, countof(file), P.folder, info.name)) plat_delete_file(file);
            else if (info.written < first) {
                first = info.written;
                wcscpy(oldest, info.name);
            }
        }
        plat_dir_close(scan);
        if (all || count <= POSTER_LIMIT || !oldest[0] || !path_join(file, countof(file), P.folder, oldest) ||
            !plat_delete_file(file)) return;
    } while (count > POSTER_LIMIT + 1);
}

static bool request_current(uint32_t generation) {
    plat_lock_shared(&P.lock);
    bool current = !P.quit && generation == P.generation && P.frame - P.busy.frame <= 2;
    plat_unlock_shared(&P.lock);
    return current;
}

static bool regular_video(const PosterRequest *r, const wchar_t *video) {
    PlatStat info;
    if (!plat_stat(video, &info) ||
        (info.attrs & (PLAT_ATTR_DIRECTORY | PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN |
                       PLAT_ATTR_RECALL_ON_DATA_ACCESS))) return false;
    return info.size == r->size && info.written == r->mtime;
}

static bool decode(const PosterRequest *r, const wchar_t *dest, uint32_t generation) {
    if (!P.tried) {
        P.tried = true;
        fs_find_tool(L"CONQUEROR_FFMPEG", L"ffmpeg" PLAT_EXE, P.ffmpeg, countof(P.ffmpeg));
    }
    if (!P.ffmpeg[0]) return false;
    wchar_t video[POSTER_PATH + 16];
    path_for_api(video, countof(video), r->video);
    if (!regular_video(r, video) || !request_current(generation)) return false;

    wchar_t id[40], leaf[64], temp[POSTER_PATH], cmd[POSTER_PATH * 3 + 240];
    if (!plat_guid_text(id)) return false;
    swprintf(leaf, countof(leaf), L".poster-%ls.png", id);
    if (!path_join(temp, countof(temp), P.folder, leaf)) return false;
    if (swprintf(cmd, countof(cmd), L"\"%ls\" -nostdin -v error -n -threads 1 -filter_threads 1 "
                 L"-protocol_whitelist file -i \"%ls\" -map 0:v:0 -vf scale=384:384:force_original_aspect_ratio=decrease "
                 L"-pix_fmt rgb24 -frames:v 1 -update 1 \"%ls\"", P.ffmpeg, video, temp) < 0) return false;
    PlatProcSpec spec = { .exe = P.ffmpeg, .cmdline = cmd, .cwd = P.folder,
                          .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_LOW_PRIORITY };
    PlatProc *process = plat_proc_start(&spec);
    if (!process) return false;
    uint64_t start = plat_ticks_ms();
    void *wait_on[1] = { process };
    int wait;
    do {
        wait = plat_wait_any(wait_on, 1, 30);
        if (wait == PLAT_WAIT_TIMEOUT && (!request_current(generation) || plat_ticks_ms() - start > 5000)) {
            plat_proc_kill(process, PLAT_ERR_CANCELLED);
            plat_wait(process, 500);
            break;
        }
    } while (wait == PLAT_WAIT_TIMEOUT);
    uint32_t code;
    bool ok = wait == 0 && plat_proc_exit_code(process, &code) && code == 0 &&
              request_current(generation) && regular_video(r, video) && plat_move(temp, dest, PLAT_MOVE_WRITE_THROUGH);
    plat_proc_free(process);
    if (!ok) plat_delete_file(temp);
    return ok;
}

static unsigned worker(void *arg) {
    (void)arg;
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
        PosterRequest request = P.waiting[--P.queued];
        if (P.frame - request.frame > 1) continue;
        P.busy = request;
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
                    ready = decode(&request, dest, generation);
                    if (ready) prune(false);
                }
            }
        }
        plat_lock(&P.lock);
        bool wanted = !P.quit && generation == P.generation && P.frame - P.busy.frame <= 2;
        P.busy.key = 0;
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
    if (!P.thread) P.thread = plat_thread_start(worker, NULL);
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
    PlatThread *thread = P.thread;
    P.thread = NULL;
    plat_cond_wake(&P.changed);
    plat_unlock(&P.lock);
    if (thread) { plat_thread_join(thread, 6000); plat_thread_free(thread); }
}

bool posters_request(const wchar_t *video, uint64_t size, uint64_t mtime, uint32_t attrs, wchar_t *out, int cap) {
    if (!P.folder[0] || !video[0] || wcslen(video) >= POSTER_PATH ||
        (attrs & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS))) return false;
    uint64_t key = poster_key(video, size, mtime);
    plat_lock(&P.lock);
    for (int i = 0; i < POSTER_CACHE; i++) {
        if (P.recent[i].key == key) {
            bool ready = P.recent[i].ready;
            plat_unlock(&P.lock);
            return ready && poster_path(key, out, cap);
        }
    }
    if (P.busy.key == key) P.busy.frame = P.frame;
    else {
        int at = 0;
        while (at < P.queued && P.waiting[at].key != key) at++;
        if (at == P.queued && at == POSTER_QUEUE) {
            memmove(P.waiting, P.waiting + 1, sizeof P.waiting[0] * (POSTER_QUEUE - 1));
            at = --P.queued;
        }
        if (at == P.queued) {
            P.waiting[at] = (PosterRequest){ .key = key, .size = size, .mtime = mtime, .frame = P.frame };
            wcscpy(P.waiting[at].video, video);
            P.queued++;
        } else P.waiting[at].frame = P.frame;
        wake_worker();
    }
    plat_unlock(&P.lock);
    return false;
}
