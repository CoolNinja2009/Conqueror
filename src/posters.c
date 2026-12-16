#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "fs.h"
#include "posters.h"
#include "util.h"

enum { POSTER_PATH = 2048, POSTER_QUEUE = 16, POSTER_CACHE = 256, POSTER_LIMIT = 256 };

typedef struct PosterRequest {
    wchar_t video[POSTER_PATH];
    uint64_t key, size, mtime;
    uint32_t frame;
} PosterRequest;

typedef struct PosterResult { uint64_t key; bool ready; } PosterResult;

static struct {
    SRWLOCK lock;
    CONDITION_VARIABLE changed;
    HANDLE thread;
    wchar_t folder[POSTER_PATH];
    wchar_t ffmpeg[POSTER_PATH];
    bool quit, clearing, tried;
    uint32_t frame, generation;
    PosterRequest waiting[POSTER_QUEUE], busy;
    int queued;
    PosterResult recent[POSTER_CACHE];
    unsigned next;
    void (*wake)(void);
} P = { .lock = SRWLOCK_INIT, .changed = CONDITION_VARIABLE_INIT };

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
        FILETIME first = { MAXDWORD, MAXDWORD };
        WIN32_FIND_DATAW info;
        HANDLE scan = FindFirstFileW(pattern, &info);
        if (scan == INVALID_HANDLE_VALUE) return;
        do {
            if ((info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
                !cache_name(info.cFileName)) continue;
            count++;
            if (all && path_join(file, countof(file), P.folder, info.cFileName)) DeleteFileW(file);
            else if (CompareFileTime(&info.ftLastWriteTime, &first) < 0) {
                first = info.ftLastWriteTime;
                wcscpy(oldest, info.cFileName);
            }
        } while (FindNextFileW(scan, &info));
        FindClose(scan);
        if (all || count <= POSTER_LIMIT || !oldest[0] || !path_join(file, countof(file), P.folder, oldest) ||
            !DeleteFileW(file)) return;
    } while (count > POSTER_LIMIT + 1);
}

static bool request_current(uint32_t generation) {
    AcquireSRWLockShared(&P.lock);
    bool current = !P.quit && generation == P.generation && P.frame - P.busy.frame <= 2;
    ReleaseSRWLockShared(&P.lock);
    return current;
}

static bool regular_video(const PosterRequest *r, const wchar_t *video) {
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (!GetFileAttributesExW(video, GetFileExInfoStandard, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN |
                                  FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS))) return false;
    uint64_t size = (uint64_t)info.nFileSizeHigh << 32 | info.nFileSizeLow;
    uint64_t time = (uint64_t)info.ftLastWriteTime.dwHighDateTime << 32 | info.ftLastWriteTime.dwLowDateTime;
    return size == r->size && time == r->mtime;
}

static bool decode(const PosterRequest *r, const wchar_t *dest, uint32_t generation) {
    if (!P.tried) {
        P.tried = true;
        fs_find_tool(L"CONQUEROR_FFMPEG", L"ffmpeg.exe", P.ffmpeg, countof(P.ffmpeg));
    }
    if (!P.ffmpeg[0]) return false;
    wchar_t video[POSTER_PATH + 16];
    path_for_api(video, countof(video), r->video);
    if (!regular_video(r, video) || !request_current(generation)) return false;

    GUID guid;
    wchar_t id[40], leaf[64], temp[POSTER_PATH], cmd[POSTER_PATH * 3 + 240];
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(&guid, id, countof(id))) return false;
    swprintf(leaf, countof(leaf), L".poster-%ls.png", id);
    if (!path_join(temp, countof(temp), P.folder, leaf)) return false;
    if (swprintf(cmd, countof(cmd), L"\"%ls\" -nostdin -v error -n -threads 1 -filter_threads 1 "
                 L"-protocol_whitelist file -i \"%ls\" -map 0:v:0 -vf scale=384:384:force_original_aspect_ratio=decrease "
                 L"-pix_fmt rgb24 -frames:v 1 -update 1 \"%ls\"", P.ffmpeg, video, temp) < 0) return false;
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION process;
    if (!CreateProcessW(P.ffmpeg, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                        NULL, P.folder, &si, &process)) return false;
    CloseHandle(process.hThread);
    uint64_t start = GetTickCount64();
    DWORD wait;
    do {
        wait = WaitForSingleObject(process.hProcess, 30);
        if (wait == WAIT_TIMEOUT && (!request_current(generation) || GetTickCount64() - start > 5000)) {
            TerminateProcess(process.hProcess, ERROR_CANCELLED);
            WaitForSingleObject(process.hProcess, 500);
            break;
        }
    } while (wait == WAIT_TIMEOUT);
    DWORD code;
    bool ok = wait == WAIT_OBJECT_0 && GetExitCodeProcess(process.hProcess, &code) && code == 0 &&
              request_current(generation) && regular_video(r, video) && MoveFileExW(temp, dest, MOVEFILE_WRITE_THROUGH);
    CloseHandle(process.hProcess);
    if (!ok) DeleteFileW(temp);
    return ok;
}

static DWORD WINAPI worker(void *arg) {
    (void)arg;
    AcquireSRWLockExclusive(&P.lock);
    for (;;) {
        while (!P.quit && !P.clearing && !P.queued) SleepConditionVariableSRW(&P.changed, &P.lock, INFINITE, 0);
        if (P.quit) break;
        if (P.clearing) {
            P.clearing = false;
            ReleaseSRWLockExclusive(&P.lock);
            prune(true);
            AcquireSRWLockExclusive(&P.lock);
            continue;
        }
        PosterRequest request = P.waiting[--P.queued];
        if (P.frame - request.frame > 1) continue;
        P.busy = request;
        uint32_t generation = P.generation;
        ReleaseSRWLockExclusive(&P.lock);
        wchar_t dest[POSTER_PATH];
        bool ready = false;
        if (poster_path(request.key, dest, countof(dest))) {
            DWORD attrs = GetFileAttributesW(dest);
            ready = attrs != INVALID_FILE_ATTRIBUTES && !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
            if (!ready) {
                int error = SHCreateDirectoryExW(NULL, P.folder, NULL);
                if (error == ERROR_SUCCESS || error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS) {
                    ready = decode(&request, dest, generation);
                    if (ready) prune(false);
                }
            }
        }
        AcquireSRWLockExclusive(&P.lock);
        bool wanted = !P.quit && generation == P.generation && P.frame - P.busy.frame <= 2;
        P.busy.key = 0;
        if (wanted) P.recent[P.next++ % POSTER_CACHE] = (PosterResult){ request.key, ready };
        if (wanted && P.wake) P.wake();
    }
    ReleaseSRWLockExclusive(&P.lock);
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
    AcquireSRWLockExclusive(&P.lock);
    P.frame++;
    ReleaseSRWLockExclusive(&P.lock);
}

static void wake_worker(void) {
    if (!P.thread) P.thread = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    WakeConditionVariable(&P.changed);
}

void posters_clear(void) {
    if (!P.folder[0]) return;
    AcquireSRWLockExclusive(&P.lock);
    memset(P.recent, 0, sizeof P.recent);
    P.queued = 0;
    P.generation++;
    P.clearing = true;
    wake_worker();
    ReleaseSRWLockExclusive(&P.lock);
}

void posters_stop(void) {
    AcquireSRWLockExclusive(&P.lock);
    P.quit = true;
    HANDLE thread = P.thread;
    P.thread = NULL;
    WakeConditionVariable(&P.changed);
    ReleaseSRWLockExclusive(&P.lock);
    if (thread) { WaitForSingleObject(thread, 6000); CloseHandle(thread); }
}

bool posters_request(const wchar_t *video, uint64_t size, uint64_t mtime, uint32_t attrs, wchar_t *out, int cap) {
    if (!P.folder[0] || !video[0] || wcslen(video) >= POSTER_PATH ||
        (attrs & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS))) return false;
    uint64_t key = poster_key(video, size, mtime);
    AcquireSRWLockExclusive(&P.lock);
    for (int i = 0; i < POSTER_CACHE; i++) {
        if (P.recent[i].key == key) {
            bool ready = P.recent[i].ready;
            ReleaseSRWLockExclusive(&P.lock);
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
    ReleaseSRWLockExclusive(&P.lock);
    return false;
}
