/* watch.c: folder change watches on Windows (plat_watch.h). */
#include "win.h"
#include "../plat_watch.h"

#include <stdlib.h>
#include <string.h>

_Static_assert(PLAT_WATCH_FILE_NAME == FILE_NOTIFY_CHANGE_FILE_NAME && PLAT_WATCH_DIR_NAME == FILE_NOTIFY_CHANGE_DIR_NAME &&
               PLAT_WATCH_ATTRIBUTES == FILE_NOTIFY_CHANGE_ATTRIBUTES && PLAT_WATCH_SIZE == FILE_NOTIFY_CHANGE_SIZE &&
               PLAT_WATCH_WRITE == FILE_NOTIFY_CHANGE_LAST_WRITE && PLAT_WATCH_SECURITY == FILE_NOTIFY_CHANGE_SECURITY,
               "PLAT_WATCH_ values are the FILE_NOTIFY_CHANGE_ values");

struct PlatWatch {
    HANDLE h;                         /* waited for: the change notification, or ov's event for a watch of items */
    bool items;
    HANDLE dir;                       /* a watch of items: the folder, opened for overlapped reads */
    OVERLAPPED ov;
    void *buf;
    DWORD buf_size, bytes;
    DWORD what;
    BOOL subtree;
    bool armed;                       /* a read was started and not cancelled */
};

PlatWatch *plat_watch_start(const PlatChar *path, bool subtree, uint32_t what) {
    PlatWatch *w = calloc(1, sizeof *w);
    if (!w) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    w->h = FindFirstChangeNotificationW(path, subtree, what);
    if (w->h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        free(w);
        SetLastError(err);
        return NULL;
    }
    return w;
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

PlatWatch *plat_watch_items_start(const PlatChar *path, bool subtree, uint32_t what, uint32_t buffer_bytes) {
    PlatWatch *w = calloc(1, sizeof *w);
    if (!w) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    w->items = true;
    w->what = what;
    w->subtree = subtree;
    w->buf_size = buffer_bytes;
    w->dir = CreateFileW(path, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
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
    return w;
}

bool plat_watch_next(PlatWatch *w) {
    if (!w) return false;
    return w->items ? arm(w) : FindNextChangeNotification(w->h) != 0;
}

void plat_watch_close(PlatWatch *w) {
    if (!w) return;
    if (w->items) {
        if (w->armed) {
            CancelIoEx(w->dir, &w->ov);
            DWORD n;
            GetOverlappedResult(w->dir, &w->ov, &n, TRUE);
        }
        CloseHandle(w->dir);
        if (w->ov.hEvent) CloseHandle(w->ov.hEvent);
        free(w->buf);
    } else {
        FindCloseChangeNotification(w->h);
    }
    free(w);
}

PlatWatchResult plat_watch_result(PlatWatch *w) {
    if (!w || !w->items) return PLAT_WATCH_FAILED;
    DWORD bytes = 0;
    BOOL ok = GetOverlappedResult(w->dir, &w->ov, &bytes, FALSE);
    w->bytes = ok ? bytes : 0;
    if (ok) return bytes ? PLAT_WATCH_ITEMS : PLAT_WATCH_OVERFLOW;
    return GetLastError() == ERROR_NOTIFY_ENUM_DIR ? PLAT_WATCH_OVERFLOW : PLAT_WATCH_FAILED;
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
