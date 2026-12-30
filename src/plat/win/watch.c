/* watch.c: folder change watches on Windows (plat_watch.h). */
#include "win.h"
#include "../plat_watch.h"

#include <winioctl.h>

#include <stdlib.h>
#include <string.h>

_Static_assert(PLAT_WATCH_FILE_NAME == FILE_NOTIFY_CHANGE_FILE_NAME && PLAT_WATCH_DIR_NAME == FILE_NOTIFY_CHANGE_DIR_NAME &&
               PLAT_WATCH_ATTRIBUTES == FILE_NOTIFY_CHANGE_ATTRIBUTES && PLAT_WATCH_SIZE == FILE_NOTIFY_CHANGE_SIZE &&
               PLAT_WATCH_WRITE == FILE_NOTIFY_CHANGE_LAST_WRITE && PLAT_WATCH_SECURITY == FILE_NOTIFY_CHANGE_SECURITY,
               "PLAT_WATCH_ values are the FILE_NOTIFY_CHANGE_ values");

/* An open handle in a folder blocks a rename of each folder above it, for all programs. So one thread (the guard) holds an
 * oplock on each watched local folder. The system breaks it before such a rename, waits until the watch closes its handle,
 * and then does the rename. The guard then opens the path again: the watch continues, or it ends when the folder went away. */
typedef enum GuardState {
    GUARD_NEW,                        /* the guard thread must ask for the oplock (only its own thread can: a thread that ends cancels it) */
    GUARD_HELD,                       /* the system has the request: ov is in use */
    GUARD_CHANGED,                    /* a change in the folder ended the oplock: ask again at `at` */
    GUARD_AWAY,                       /* the folder is closed for a rename or a delete: open it again at `at` */
    GUARD_OFF,                        /* no oplock here */
} GuardState;
typedef struct Guard {
    struct Guard *next;
    PlatWatch *w;                     /* NULL: the watch closed, and the guard thread frees this */
    GuardState state;
    ULONGLONG at;
    int tries;
    OVERLAPPED ov;
    REQUEST_OPLOCK_OUTPUT_BUFFER out;
    wchar_t path[1];                  /* as long as it must be */
} Guard;

struct PlatWatch {
    HANDLE h;                         /* waited for: ov's event. The first field */
    bool items;                       /* the caller reads the names of the items */
    HANDLE dir;                       /* the folder, opened for overlapped reads. INVALID_HANDLE_VALUE while the guard has it closed */
    OVERLAPPED ov;
    void *buf;
    DWORD buf_size, bytes;
    DWORD what;
    BOOL subtree;
    bool armed;                       /* a read was started and not cancelled */
    bool ending;                      /* the folder closed with a read in work: the system uses ov and buf until ov's event is set */
    bool lost;                        /* the guard closed the folder: changes can be missing */
    bool dead;                        /* the folder went away */
    Guard *g;                         /* NULL: not guarded. With it, guard_lock protects all fields */
};

#define GUARDS_MAX (MAXIMUM_WAIT_OBJECTS - 1)   /* more watches than this have no guard */
#define GUARD_CHANGED_MS 50
#define GUARD_AWAY_MS 100
#define GUARD_TRIES 40
#define GUARD_TRIES_GONE 3                      /* a program that puts a new folder in place of this one needs a moment */

static SRWLOCK guard_lock = SRWLOCK_INIT;
static Guard *guards;
static int guard_count;
static HANDLE guard_kick;

static void watch_lock(PlatWatch *w) { if (w->g) AcquireSRWLockExclusive(&guard_lock); }
static void watch_unlock(PlatWatch *w) { if (w->g) ReleaseSRWLockExclusive(&guard_lock); }

static HANDLE open_dir(const wchar_t *path) {
    return CreateFileW(path, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                       OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
}

/* Starts one read of changes. The event stays the same for the life of the watch. */
static bool arm(PlatWatch *w) {
    HANDLE ev = w->ov.hEvent;
    memset(&w->ov, 0, sizeof w->ov);
    w->ov.hEvent = ev ? ev : CreateEventW(NULL, TRUE, FALSE, NULL);
    w->h = w->ov.hEvent;
    w->armed = false;
    if (!w->ov.hEvent) return false;
    ResetEvent(w->ov.hEvent);
    w->armed = ReadDirectoryChangesW(w->dir, w->buf, w->buf_size, w->subtree, w->what, NULL, &w->ov, NULL) != 0;
    return w->armed;
}

/* Does not wait for the end of the read: it ends in the thread that started it, and that thread can wait in a rename for this close.
 * CancelIoEx waits too, so a folder with an oplock (NTFS, ReFS) only closes, and this ends the read. */
static void close_dir(PlatWatch *w) {
    if (w->dir == INVALID_HANDLE_VALUE) return;
    if (w->armed) {
        if (!w->g || w->g->state == GUARD_NEW || w->g->state == GUARD_OFF) CancelIoEx(w->dir, &w->ov);
        w->armed = false;
        w->ending = true;
    }
    CloseHandle(w->dir);
    w->dir = INVALID_HANDLE_VALUE;
}

/* Asks for the oplock, or (ack) answers a break and asks again in one call. */
static void guard_ask(Guard *g, bool ack) {
    REQUEST_OPLOCK_INPUT_BUFFER in = { REQUEST_OPLOCK_CURRENT_VERSION, sizeof in,
                                       OPLOCK_LEVEL_CACHE_READ | OPLOCK_LEVEL_CACHE_HANDLE,
                                       ack ? REQUEST_OPLOCK_INPUT_FLAG_ACK : REQUEST_OPLOCK_INPUT_FLAG_REQUEST };
    HANDLE ev = g->ov.hEvent;
    memset(&g->ov, 0, sizeof g->ov);
    g->ov.hEvent = ev;
    ResetEvent(ev);
    memset(&g->out, 0, sizeof g->out);
    g->out.StructureVersion = REQUEST_OPLOCK_CURRENT_VERSION;
    g->out.StructureLength = sizeof g->out;
    g->state = !DeviceIoControl(g->w->dir, FSCTL_REQUEST_OPLOCK, &in, sizeof in, &g->out, sizeof g->out, NULL, &g->ov) &&
               GetLastError() == ERROR_IO_PENDING ? GUARD_HELD : GUARD_OFF;
}

static void guard_close(Guard *g) {
    g->w->lost = true;
    g->state = GUARD_AWAY;
    close_dir(g->w);
    g->at = GetTickCount64() + GUARD_AWAY_MS;
    g->tries = 0;
}

/* The oplock of g ended: a change in the folder (no program waits), or a rename or delete that waits for this handle. */
static void guard_break(Guard *g) {
    DWORD n;
    if (!GetOverlappedResult(g->w->dir, &g->ov, &n, FALSE)) { g->state = GUARD_OFF; return; }
    if (g->out.NewOplockLevel) { guard_close(g); return; }
    g->state = GUARD_CHANGED;
    g->at = GetTickCount64() + GUARD_CHANGED_MS;
}

static void guard_reopen(Guard *g) {
    PlatWatch *w = g->w;
    if (w->ending) {
        if (WaitForSingleObject(w->h, 0) != WAIT_OBJECT_0) { g->at = GetTickCount64() + GUARD_AWAY_MS; return; }
        w->ending = false;
    }
    w->dir = open_dir(g->path);
    if (w->dir == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        bool gone = e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
        if (++g->tries < (gone ? GUARD_TRIES_GONE : GUARD_TRIES)) {   /* not gone: the other program still has it */
            g->at = GetTickCount64() + GUARD_AWAY_MS;
            return;
        }
        w->dead = true;
        g->state = GUARD_OFF;
    } else {
        guard_ask(g, false);
    }
    SetEvent(w->h);
}

static DWORD WINAPI guard_thread(void *arg) {
    (void)arg;
    for (;;) {
        HANDLE h[MAXIMUM_WAIT_OBJECTS] = { guard_kick };
        Guard *of[MAXIMUM_WAIT_OBJECTS] = { NULL };
        DWORD n = 1, wait = INFINITE;
        AcquireSRWLockExclusive(&guard_lock);
        ULONGLONG now = GetTickCount64();
        for (Guard *g = guards; g; g = g->next) {
            if (g->w && g->state == GUARD_NEW) guard_ask(g, false);
            if (g->w && g->state == GUARD_CHANGED && now >= g->at) {
                guard_ask(g, true);
                if (g->state == GUARD_OFF) guard_close(g);   /* a delete waits for the answer */
            }
            if (g->w && g->state == GUARD_AWAY && now >= g->at) guard_reopen(g);
            if (g->state == GUARD_HELD) of[n] = g, h[n++] = g->ov.hEvent;
            else if (g->state == GUARD_CHANGED || g->state == GUARD_AWAY) {
                DWORD left = g->at > now ? (DWORD)(g->at - now) : 1;
                if (left < wait) wait = left;
            }
        }
        ReleaseSRWLockExclusive(&guard_lock);
        WaitForMultipleObjects(n, h, FALSE, wait);
        AcquireSRWLockExclusive(&guard_lock);
        for (DWORD i = 1; i < n; i++) {   /* only this thread ends GUARD_HELD, so each of[i] is still there */
            if (WaitForSingleObject(h[i], 0) != WAIT_OBJECT_0) continue;
            Guard *g = of[i];
            if (g->w) { guard_break(g); continue; }
            Guard **at = &guards;
            while (*at != g) at = &(*at)->next;
            *at = g->next;
            guard_count--;
            CloseHandle(g->ov.hEvent);
            free(g);
        }
        ReleaseSRWLockExclusive(&guard_lock);
    }
}

/* Gives w a guard when its folder is on a local drive. Without a guard the watch works, and it blocks a rename above it. */
static void guard_add(PlatWatch *w, const wchar_t *path) {
    size_t n = wcslen(path);
    if (n < 4 || path[n - 1] == L':' || (path[n - 1] == L'\\' && path[n - 2] == L':')) return;   /* the root of a drive has no folder above it */
    FILE_REMOTE_PROTOCOL_INFO remote;
    if (GetFileInformationByHandleEx(w->dir, FileRemoteProtocolInfo, &remote, sizeof remote)) return;
    DWORD full = GetFullPathNameW(path, 0, NULL, NULL);
    Guard *g = full ? calloc(1, sizeof *g + full * sizeof(wchar_t)) : NULL;
    if (!g) return;
    DWORD got = GetFullPathNameW(path, full, g->path, NULL);
    g->ov.hEvent = got && got < full ? CreateEventW(NULL, TRUE, FALSE, NULL) : NULL;
    bool ok = false;
    AcquireSRWLockExclusive(&guard_lock);
    if (g->ov.hEvent && guard_count < GUARDS_MAX) {
        if (!guard_kick) {
            guard_kick = CreateEventW(NULL, FALSE, FALSE, NULL);
            HANDLE t = guard_kick ? CreateThread(NULL, 0, guard_thread, NULL, 0, NULL) : NULL;
            if (t) CloseHandle(t);
            else if (guard_kick) { CloseHandle(guard_kick); guard_kick = NULL; }
        }
        if (guard_kick) {
            g->w = w;
            g->next = guards;
            guards = g;
            guard_count++;
            w->g = g;
            ok = true;
            SetEvent(guard_kick);
        }
    }
    ReleaseSRWLockExclusive(&guard_lock);
    if (ok) return;
    if (g->ov.hEvent) CloseHandle(g->ov.hEvent);
    free(g);
}

static PlatWatch *start(const PlatChar *path, bool subtree, uint32_t what, uint32_t buffer_bytes, bool items) {
    PlatWatch *w = calloc(1, sizeof *w);
    if (!w) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    w->items = items;
    w->what = what;
    w->subtree = subtree;
    w->buf_size = buffer_bytes;
    w->dir = open_dir(path);
    w->buf = w->dir != INVALID_HANDLE_VALUE ? malloc(buffer_bytes) : NULL;
    if (!w->buf || !arm(w)) {
        DWORD err = w->dir == INVALID_HANDLE_VALUE ? GetLastError() : w->buf ? GetLastError() : ERROR_NOT_ENOUGH_MEMORY;
        if (w->dir != INVALID_HANDLE_VALUE) CloseHandle(w->dir);
        if (w->ov.hEvent) CloseHandle(w->ov.hEvent);
        free(w->buf);
        free(w);
        SetLastError(err);
        return NULL;
    }
    guard_add(w, path);
    return w;
}

/* Not FindFirstChangeNotificationW: the guard cannot close its handle while a caller waits for it. A buffer that is too small
 * for the changes is no problem here, because the wait ends then too. */
PlatWatch *plat_watch_start(const PlatChar *path, bool subtree, uint32_t what) { return start(path, subtree, what, 1024, false); }

PlatWatch *plat_watch_items_start(const PlatChar *path, bool subtree, uint32_t what, uint32_t buffer_bytes) {
    return start(path, subtree, what, buffer_bytes, true);
}

bool plat_watch_next(PlatWatch *w) {
    if (!w) return false;
    watch_lock(w);
    bool ok = !w->dead;
    w->bytes = 0;
    if (ok && w->dir == INVALID_HANDLE_VALUE) {   /* the guard sets the event after it opened the folder again */
        if (w->ending && WaitForSingleObject(w->h, 0) == WAIT_OBJECT_0) w->ending = false;
        if (!w->ending) ResetEvent(w->h);
    } else if (ok) {
        ok = arm(w);
        w->lost = false;
    }
    watch_unlock(w);
    return ok;
}

void plat_watch_close(PlatWatch *w) {
    if (!w) return;
    Guard *g = w->g;
    watch_lock(w);
    close_dir(w);                     /* this also ends the oplock, and then the guard thread frees g */
    if (g) {
        g->w = NULL;
        if (g->state != GUARD_HELD) {
            Guard **at = &guards;
            while (*at != g) at = &(*at)->next;
            *at = g->next;
            guard_count--;
            CloseHandle(g->ov.hEvent);
            free(g);
        }
        ReleaseSRWLockExclusive(&guard_lock);
    }
    if (w->ending) WaitForSingleObject(w->h, INFINITE);
    if (w->ov.hEvent) CloseHandle(w->ov.hEvent);
    free(w->buf);
    free(w);
}

PlatWatchResult plat_watch_result(PlatWatch *w) {
    if (!w || !w->items) return PLAT_WATCH_FAILED;
    PlatWatchResult r = PLAT_WATCH_OVERFLOW;
    watch_lock(w);
    w->bytes = 0;
    if (w->dead) r = PLAT_WATCH_FAILED;
    else if (!w->lost) {
        DWORD bytes = 0;
        BOOL ok = GetOverlappedResult(w->dir, &w->ov, &bytes, FALSE);
        w->bytes = ok ? bytes : 0;
        if (ok) r = bytes ? PLAT_WATCH_ITEMS : PLAT_WATCH_OVERFLOW;
        else r = GetLastError() == ERROR_NOTIFY_ENUM_DIR ? PLAT_WATCH_OVERFLOW : PLAT_WATCH_FAILED;
    }
    watch_unlock(w);
    return r;
}

bool plat_watch_item(PlatWatch *w, size_t *pos, const PlatChar **name, int *len) {
    return plat_watch_item_ex(w, pos, name, len, NULL);
}

_Static_assert(PLAT_WATCH_ADDED == FILE_ACTION_ADDED && PLAT_WATCH_REMOVED == FILE_ACTION_REMOVED &&
               PLAT_WATCH_MODIFIED == FILE_ACTION_MODIFIED && PLAT_WATCH_RENAMED_OLD == FILE_ACTION_RENAMED_OLD_NAME &&
               PLAT_WATCH_RENAMED_NEW == FILE_ACTION_RENAMED_NEW_NAME,
               "PLAT_WATCH_ actions are the FILE_ACTION_ values");

bool plat_watch_item_ex(PlatWatch *w, size_t *pos, const PlatChar **name, int *len, PlatWatchAction *action) {
    if (!w || !w->bytes || *pos == SIZE_MAX || *pos >= w->bytes) return false;
    const FILE_NOTIFY_INFORMATION *r = (const FILE_NOTIFY_INFORMATION *)((const char *)w->buf + *pos);
    *name = r->FileName;
    *len = (int)(r->FileNameLength / sizeof(WCHAR));
    if (action) {
        DWORD a = r->Action;
        *action = a >= FILE_ACTION_ADDED && a <= FILE_ACTION_RENAMED_NEW_NAME ? (PlatWatchAction)a : PLAT_WATCH_MODIFIED;
    }
    *pos = r->NextEntryOffset ? *pos + r->NextEntryOffset : SIZE_MAX;
    return true;
}
