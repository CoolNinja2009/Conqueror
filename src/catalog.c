#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "catalog.h"
#include "util.h"

enum { DISK_PATH = 32768 };

static struct {
    SRWLOCK lock;
    HANDLE wake, worker;
    wchar_t *roots[CATALOG_ROOT_MAX];
    bool ready[CATALOG_ROOT_MAX];
    int count;
    volatile LONG revision;
    volatile LONG completed;
    bool paused, remove, quit;
    char *filename;
    void (*wake_ui)(void);
} C = { .lock = SRWLOCK_INIT };

/* A volume serial and directory file ID guard against reusing an indexed path on a different mounted disk. */
static bool root_identity(const wchar_t *root, char out[96]) {
    wchar_t disk[DISK_PATH];
    path_for_api(disk, countof(disk), root);
    HANDLE h = CreateFileW(disk, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    FILE_ID_INFO id;
    bool ok = GetFileInformationByHandleEx(h, FileIdInfo, &id, sizeof id) != FALSE;
    if (ok) {
        snprintf(out, 96, "%016llx", (unsigned long long)id.VolumeSerialNumber);
        for (int i = 0; i < 16; i++) snprintf(out + 16 + i * 2, 3, "%02x", (unsigned)id.FileId.Identifier[i]);
    } else {
        BY_HANDLE_FILE_INFORMATION basic;
        if (GetFileInformationByHandle(h, &basic)) {
            snprintf(out, 96, "serial-%08lx-%08lx-%08lx", basic.dwVolumeSerialNumber, basic.nFileIndexHigh, basic.nFileIndexLow);
            ok = true;
        }
    }
    CloseHandle(h);
    return ok;
}

static sqlite3 *open_index(bool readonly) {
    sqlite3 *db = NULL;
    if (!C.filename || sqlite3_open_v2(C.filename, &db, readonly ? SQLITE_OPEN_READONLY :
                                      SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) != SQLITE_OK) {
        sqlite3_close(db);
        return NULL;
    }
    sqlite3_busy_timeout(db, 1000);
    if (!readonly && sqlite3_exec(db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;"
                                      "CREATE TABLE IF NOT EXISTS roots (path TEXT PRIMARY KEY, identity TEXT NOT NULL,"
                                      "skipped INTEGER NOT NULL) WITHOUT ROWID;"
                                      "CREATE TABLE IF NOT EXISTS paths (root TEXT, path TEXT, PRIMARY KEY(root,path)) WITHOUT ROWID;",
                                  NULL, NULL, NULL) != SQLITE_OK) {
        sqlite3_close(db);
        return NULL;
    }
    return db;
}

sqlite3 *catalog_reader(void) { return open_index(true); }

sqlite3_stmt *catalog_paths(sqlite3 *db, const wchar_t *root, int *skipped) {
    bool available = false;
    AcquireSRWLockShared(&C.lock);
    for (int i = 0; i < C.count; i++)
        if (C.ready[i] && !wcscmp(C.roots[i], root)) { available = true; break; }
    ReleaseSRWLockShared(&C.lock);
    if (!available) return NULL;
    char id[96];
    if (!root_identity(root, id)) return NULL;
    char *path = u8_dup_w(root);
    sqlite3_stmt *st = NULL;
    if (!path) return NULL;
    bool ready = sqlite3_prepare_v2(db, "SELECT skipped FROM roots WHERE path = ? AND identity = ?", -1, &st, NULL) == SQLITE_OK;
    if (ready) {
        sqlite3_bind_text(st, 1, path, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, id, -1, SQLITE_STATIC);
        ready = sqlite3_step(st) == SQLITE_ROW;
        if (ready) *skipped += sqlite3_column_int(st, 0);
    }
    sqlite3_finalize(st);
    st = NULL;
    if (ready && sqlite3_prepare_v2(db, "SELECT path FROM paths WHERE root = ?", -1, &st, NULL) == SQLITE_OK)
        sqlite3_bind_text(st, 1, path, -1, SQLITE_TRANSIENT);
    free(path);
    return st;
}

typedef struct PendingDir { struct PendingDir *next; wchar_t path[]; } PendingDir;

static bool queue_dir(PendingDir **head, const wchar_t *path) {
    size_t chars = wcslen(path) + 1;
    PendingDir *entry = malloc(sizeof *entry + chars * sizeof(wchar_t));
    if (!entry) return false;
    entry->next = *head;
    memcpy(entry->path, path, chars * sizeof(wchar_t));
    *head = entry;
    return true;
}

static bool current(LONG revision) { return InterlockedCompareExchange(&C.revision, 0, 0) == revision; }

static bool scan_paths(sqlite3_stmt *put, const wchar_t *root, LONG revision, int *skipped) {
    PendingDir *pending = NULL;
    bool ok = queue_dir(&pending, root);
    wchar_t search[DISK_PATH], api[DISK_PATH], full[DISK_PATH];
    while (ok && pending && current(revision)) {
        PendingDir *dir = pending;
        pending = dir->next;
        path_for_api(api, countof(api), dir->path);
        WIN32_FIND_DATAW row;
        HANDLE find = path_join(search, countof(search), api, L"*")
            ? FindFirstFileExW(search, FindExInfoBasic, &row, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH)
            : INVALID_HANDLE_VALUE;
        if (find != INVALID_HANDLE_VALUE) {
            DWORD error = ERROR_NO_MORE_FILES;
            while (ok && current(revision)) {
                if (wcscmp(row.cFileName, L".") && wcscmp(row.cFileName, L"..")) {
                    ok = path_join(full, countof(full), dir->path, row.cFileName);
                    char *u8 = ok ? u8_dup_w(full) : NULL;
                    if (u8) {
                        sqlite3_bind_text(put, 2, u8, -1, SQLITE_TRANSIENT);
                        ok = sqlite3_step(put) == SQLITE_DONE;
                        sqlite3_reset(put);
                        free(u8);
                        if (ok && (row.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                            !(row.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) ok = queue_dir(&pending, full);
                    } else ok = false;
                }
                if (!FindNextFileW(find, &row)) { error = GetLastError(); break; }
            }
            if (error != ERROR_NO_MORE_FILES) ok = false;
            FindClose(find);
        } else if (GetLastError() != ERROR_FILE_NOT_FOUND) {
            if (!wcscmp(dir->path, root)) ok = false;
            else (*skipped)++;
        }
        free(dir);
    }
    while (pending) { PendingDir *next = pending->next; free(pending); pending = next; }
    return ok && current(revision);
}

static bool record_root(sqlite3 *db, const wchar_t *root, LONG revision) {
    char id[96], verified[96];
    if (!current(revision) || !root_identity(root, id)) return false;
    char *path = u8_dup_w(root);
    if (!path) return false;
    sqlite3_stmt *st = NULL;
    bool ok = sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK;
    if (ok) ok = sqlite3_prepare_v2(db, "DELETE FROM paths WHERE root = ?", -1, &st, NULL) == SQLITE_OK;
    if (ok) {
        sqlite3_bind_text(st, 1, path, -1, SQLITE_STATIC);
        ok = sqlite3_step(st) == SQLITE_DONE;
    }
    sqlite3_finalize(st);
    st = NULL;
    int skipped = 0;
    if (ok) ok = sqlite3_prepare_v2(db, "INSERT OR IGNORE INTO paths VALUES (?, ?)", -1, &st, NULL) == SQLITE_OK;
    if (ok) {
        sqlite3_bind_text(st, 1, path, -1, SQLITE_STATIC);
        ok = scan_paths(st, root, revision, &skipped) && root_identity(root, verified) && !strcmp(id, verified);
    }
    sqlite3_finalize(st);
    st = NULL;
    if (ok) ok = sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO roots VALUES (?, ?, ?)", -1, &st, NULL) == SQLITE_OK;
    if (ok) {
        sqlite3_bind_text(st, 1, path, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, id, -1, SQLITE_STATIC);
        sqlite3_bind_int(st, 3, skipped);
        ok = sqlite3_step(st) == SQLITE_DONE;
    }
    sqlite3_finalize(st);
    free(path);
    if (ok && current(revision) && sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK) return true;
    sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
    return false;
}

static void set_ready(int i, LONG revision, bool ready) {
    AcquireSRWLockExclusive(&C.lock);
    if (current(revision)) {
        if (ready && !C.ready[i]) {
            InterlockedIncrement(&C.completed);
            if (C.wake_ui) C.wake_ui();
        }
        C.ready[i] = ready;
    }
    ReleaseSRWLockExclusive(&C.lock);
}

static DWORD WINAPI maintain(void *arg) {
    (void)arg;
    sqlite3 *db = open_index(false);
    if (!db) return 0;
    for (;;) {
        wchar_t *roots[CATALOG_ROOT_MAX] = { 0 };
        AcquireSRWLockExclusive(&C.lock);
        bool quit = C.quit, paused = C.paused, remove = C.remove;
        C.remove = false;
        LONG revision = C.revision;
        int count = paused ? 0 : C.count;
        memset(C.ready, 0, sizeof C.ready);
        for (int i = 0; i < count; i++) roots[i] = w_dup(C.roots[i]);
        ResetEvent(C.wake);
        ReleaseSRWLockExclusive(&C.lock);
        if (remove) sqlite3_exec(db, "DELETE FROM roots; DELETE FROM paths; VACUUM", NULL, NULL, NULL);
        if (quit) break;

        HANDLE signal[CATALOG_ROOT_MAX + 1] = { C.wake };
        int watched = 1, watching[CATALOG_ROOT_MAX];
        bool retry[CATALOG_ROOT_MAX] = { 0 };
        for (int i = 0; i < count && current(revision); i++) {
            if (!roots[i]) continue;
            wchar_t api[DISK_PATH];
            path_for_api(api, countof(api), roots[i]);
            HANDLE change = FindFirstChangeNotificationW(api, TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                                         FILE_NOTIFY_CHANGE_SECURITY);
            if (change != INVALID_HANDLE_VALUE) { watching[watched - 1] = i; signal[watched++] = change; }
            retry[i] = !record_root(db, roots[i], revision) || change == INVALID_HANDLE_VALUE;
            set_ready(i, revision, !retry[i] && WaitForSingleObject(change, 0) == WAIT_TIMEOUT);
        }
        while (current(revision)) {
            DWORD which = WaitForMultipleObjects((DWORD)watched, signal, FALSE, count ? 30000 : INFINITE);
            if (which == WAIT_TIMEOUT) {
                /* Reopen notifications too. A USB device or share may have reconnected under the same path. */
                bool reconnect = false;
                for (int i = 0; i < count; i++) reconnect |= retry[i];
                if (reconnect) break;
            } else if (which > WAIT_OBJECT_0 && which < WAIT_OBJECT_0 + (DWORD)watched) {
                unsigned slot = which - WAIT_OBJECT_0;
                int i = watching[slot - 1];
                set_ready(i, revision, false);
                if (!FindNextChangeNotification(signal[slot])) break;
                if (WaitForSingleObject(C.wake, 300) == WAIT_OBJECT_0) break;
                retry[i] = !record_root(db, roots[i], revision);
                set_ready(i, revision, !retry[i] && WaitForSingleObject(signal[slot], 0) == WAIT_TIMEOUT);
            } else break;
        }
        for (int i = 1; i < watched; i++) FindCloseChangeNotification(signal[i]);
        for (int i = 0; i < count; i++) free(roots[i]);
    }
    sqlite3_close(db);
    return 0;
}

void catalog_start(const wchar_t *state_file, void (*wake)(void)) {
    wchar_t path[DISK_PATH], folder[DISK_PATH];
    if (!state_file || !path_parent(state_file, folder, countof(folder)) ||
        !path_join(path, countof(path), folder, L"filename-index.db")) return;
    C.filename = u8_dup_w(path);
    C.wake_ui = wake;
}

uint32_t catalog_revision(void) { return (uint32_t)InterlockedCompareExchange(&C.completed, 0, 0); }

static void schedule(void) {
    if (!C.filename) return;
    memset(C.ready, 0, sizeof C.ready);
    if (!C.wake) C.wake = CreateEventW(NULL, TRUE, FALSE, NULL);
    InterlockedIncrement(&C.revision);
    if (C.wake && !C.worker && ((!C.paused && C.count) || C.remove)) C.worker = CreateThread(NULL, 0, maintain, NULL, 0, NULL);
    if (C.wake) SetEvent(C.wake);
}

void catalog_roots(const wchar_t *const *roots, int count, bool paused) {
    AcquireSRWLockExclusive(&C.lock);
    for (int i = 0; i < C.count; i++) free(C.roots[i]);
    C.count = 0;
    for (int i = 0; i < count && i < CATALOG_ROOT_MAX; i++) {
        wchar_t *root = w_dup(roots[i]);
        if (root) C.roots[C.count++] = root;
    }
    C.paused = paused;
    schedule();
    ReleaseSRWLockExclusive(&C.lock);
}

void catalog_reset(bool remove) {
    AcquireSRWLockExclusive(&C.lock);
    C.remove = remove;
    schedule();
    ReleaseSRWLockExclusive(&C.lock);
}

void catalog_stop(void) {
    AcquireSRWLockExclusive(&C.lock);
    C.quit = true;
    C.wake_ui = NULL;
    InterlockedIncrement(&C.revision);
    if (C.wake) SetEvent(C.wake);
    HANDLE thread = C.worker;
    for (int i = 0; i < C.count; i++) free(C.roots[i]);
    C.count = 0;
    ReleaseSRWLockExclusive(&C.lock);
    if (thread) { WaitForSingleObject(thread, 2000); CloseHandle(thread); }
    /* A blocked share may keep its worker and filename alive until the process exits. */
}
