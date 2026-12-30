#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "catalog.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_fsinfo.h"
#include "plat/plat_watch.h"

enum { DISK_PATH = 32768, RETRY_MS = 30000 };

static struct {
    PlatLock lock;
    PlatEvent *wake;
    PlatThread *worker;
    wchar_t *roots[CATALOG_ROOT_MAX];
    bool ready[CATALOG_ROOT_MAX];
    int count;
    PlatAtomic revision;
    PlatAtomic completed;
    bool paused, remove, quit;
    char *filename;
    void (*wake_ui)(void);
} C = { .lock = PLAT_LOCK_INIT };

/* A volume serial and directory file ID guard against reusing an indexed path on a different mounted disk. */
static bool root_identity(const wchar_t *root, char out[96]) {
    wchar_t disk[DISK_PATH];
    path_for_api(disk, countof(disk), root);
    PlatFile *h = plat_file_open(disk, PLAT_OPEN_LIST | PLAT_OPEN_ATTRS | PLAT_SHARE_ALL | PLAT_OPEN_DIR);
    if (!h) return false;
    uint64_t volume;
    uint8_t id[16];
    bool ok = plat_file_id128(h, &volume, id);
    if (ok) {
        snprintf(out, 96, "%016llx", (unsigned long long)volume);
        for (int i = 0; i < 16; i++) snprintf(out + 16 + i * 2, 3, "%02x", (unsigned)id[i]);
    } else {
        PlatFileIndex basic;
        if (plat_file_index(h, &basic)) {
            snprintf(out, 96, "serial-%08lx-%08lx-%08lx", (unsigned long)basic.volume, (unsigned long)(basic.index >> 32),
                     (unsigned long)(basic.index & 0xFFFFFFFFu));
            ok = true;
        }
    }
    plat_file_close(h);
    return ok;
}

static sqlite3 *open_index(bool readonly, bool *damaged) {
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
        int rc = sqlite3_errcode(db);
        if (damaged) *damaged = rc == SQLITE_NOTADB || rc == SQLITE_CORRUPT;
        sqlite3_close(db);
        return NULL;
    }
    return db;
}

sqlite3 *catalog_reader(void) { return open_index(true, NULL); }

/* The index has nothing that the folders do not have, so a damaged file goes away and a new one starts. */
static sqlite3 *open_or_start_again(void) {
    bool damaged = false;
    sqlite3 *db = open_index(false, &damaged);
    if (db || !damaged) return db;
    static const char *const ending[] = { "", "-wal", "-shm" };
    char name[DISK_PATH];
    for (int i = 0; i < countof(ending); i++) {
        snprintf(name, sizeof name, "%s%s", C.filename, ending[i]);
        wchar_t *path = w_dup_u8(name);
        if (path) plat_delete_file(path);
        free(path);
    }
    return open_index(false, NULL);
}

sqlite3_stmt *catalog_paths(sqlite3 *db, const wchar_t *root, int *skipped) {
    bool available = false;
    plat_lock_shared(&C.lock);
    for (int i = 0; i < C.count; i++)
        if (C.ready[i] && !wcscmp(C.roots[i], root)) { available = true; break; }
    plat_unlock_shared(&C.lock);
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

typedef struct PendingDir { struct PendingDir *next; wchar_t *path; } PendingDir;   /* path follows the struct */

static bool queue_dir(PendingDir **head, const wchar_t *path) {
    size_t chars = wcslen(path) + 1;
    PendingDir *entry = malloc(sizeof *entry + chars * sizeof(wchar_t));
    if (!entry) return false;
    entry->next = *head;
    entry->path = (wchar_t *)(entry + 1);
    memcpy(entry->path, path, chars * sizeof(wchar_t));
    *head = entry;
    return true;
}

static bool current(long revision) { return plat_atomic_get(&C.revision) == revision; }

static bool scan_paths(sqlite3_stmt *put, const wchar_t *root, long revision, int *skipped) {
    PendingDir *pending = NULL;
    bool ok = queue_dir(&pending, root);
    wchar_t search[DISK_PATH], api[DISK_PATH], full[DISK_PATH];
    while (ok && pending && current(revision)) {
        PendingDir *dir = pending;
        pending = dir->next;
        path_for_api(api, countof(api), dir->path);
        PlatDirEntry row;
        PlatDir *find = path_join(search, countof(search), api, L"*")
            ? plat_dir_open(search, PLAT_DIR_PATTERN | PLAT_DIR_LARGE_FETCH)
            : NULL;
        if (find) {
            plat_dir_next(find, &row);   /* the first item, which plat_dir_open read */
            uint32_t error = PLAT_ERR_NO_MORE_FILES;
            while (ok && current(revision)) {
                if (wcscmp(row.name, L".") && wcscmp(row.name, L"..")) {
                    ok = path_join(full, countof(full), dir->path, row.name);
                    char *u8 = ok ? u8_dup_w(full) : NULL;
                    if (u8) {
                        sqlite3_bind_text(put, 2, u8, -1, SQLITE_TRANSIENT);
                        ok = sqlite3_step(put) == SQLITE_DONE;
                        sqlite3_reset(put);
                        free(u8);
                        /* a cloud folder (OneDrive) is a reparse point, but not a link: read it */
                        if (ok && (row.attrs & PLAT_ATTR_DIRECTORY) &&
                            !((row.attrs & PLAT_ATTR_REPARSE_POINT) && plat_reparse_is_name_surrogate(row.reparse_tag)))
                            ok = queue_dir(&pending, full);
                    } else ok = false;
                }
                if (!plat_dir_next(find, &row)) { error = plat_last_error(); break; }
            }
            if (error != PLAT_ERR_NO_MORE_FILES) ok = false;
            plat_dir_close(find);
        } else if (plat_last_error() != PLAT_ERR_FILE_NOT_FOUND) {
            if (!wcscmp(dir->path, root)) ok = false;
            else (*skipped)++;
        }
        free(dir);
    }
    while (pending) { PendingDir *next = pending->next; free(pending); pending = next; }
    return ok && current(revision);
}

static bool record_root(sqlite3 *db, const wchar_t *root, long revision) {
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

static void set_ready(int i, long revision, bool ready) {
    plat_lock(&C.lock);
    if (current(revision)) {
        if (ready && !C.ready[i]) {
            plat_atomic_inc(&C.completed);
            if (C.wake_ui) C.wake_ui();
        }
        C.ready[i] = ready;
    }
    plat_unlock(&C.lock);
}

/* True while no change came to watch w since it was armed. */
static bool unchanged(PlatWatch *w) {
    void *o[1] = { w };
    return plat_wait_any(o, 1, 0) == PLAT_WAIT_TIMEOUT;
}

static PlatWatch *watch_root(const wchar_t *root) {
    wchar_t api[DISK_PATH];
    path_for_api(api, countof(api), root);
    return plat_watch_start(api, true, PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME | PLAT_WATCH_SECURITY);
}

/* Reads one root into the index. rest: until then it stays as it is. A root where files come and go all the time (AppData) would else
 * be read again and again without an end. A search walks the folders while the index is not ready. */
static bool index_root(sqlite3 *db, int i, const wchar_t *root, long revision, PlatWatch *change, uint64_t *rest) {
    uint64_t from = plat_ticks_ms();
    bool ok = record_root(db, root, revision) && change;
    uint64_t now = plat_ticks_ms();
    *rest = now + (now - from) * 4;
    set_ready(i, revision, ok && unchanged(change));
    return ok;
}

static unsigned maintain(void *arg) {
    (void)arg;
    sqlite3 *db = open_or_start_again();
    if (!db) return 0;
    for (;;) {
        wchar_t *roots[CATALOG_ROOT_MAX] = { 0 };
        plat_lock(&C.lock);
        bool quit = C.quit, paused = C.paused, remove = C.remove;
        C.remove = false;
        long revision = C.revision;
        int count = paused ? 0 : C.count;
        memset(C.ready, 0, sizeof C.ready);
        for (int i = 0; i < count; i++) roots[i] = w_dup(C.roots[i]);
        plat_event_reset(C.wake);
        plat_unlock(&C.lock);
        if (remove) sqlite3_exec(db, "DELETE FROM roots; DELETE FROM paths; VACUUM", NULL, NULL, NULL);
        if (quit) break;

        PlatWatch *change[CATALOG_ROOT_MAX] = { 0 };
        bool retry[CATALOG_ROOT_MAX] = { 0 };
        uint64_t due[CATALOG_ROOT_MAX] = { 0 }, rest[CATALOG_ROOT_MAX] = { 0 };   /* due: read it again at this time, 0: no change */
        for (int i = 0; i < count && current(revision); i++) {
            if (!roots[i]) continue;
            change[i] = watch_root(roots[i]);
            retry[i] = !index_root(db, i, roots[i], revision, change[i], &rest[i]);
        }
        uint64_t retry_at = plat_ticks_ms() + RETRY_MS;
        while (current(revision)) {
            void *signal[CATALOG_ROOT_MAX + 1] = { C.wake };
            int watched = 1, watching[CATALOG_ROOT_MAX];
            uint64_t now = plat_ticks_ms(), next = retry_at;
            for (int i = 0; i < count; i++) {
                if (due[i]) { if (due[i] < next) next = due[i]; continue; }
                if (change[i]) { watching[watched - 1] = i; signal[watched++] = change[i]; }
            }
            int which = plat_wait_any(signal, watched, !count ? PLAT_FOREVER : next > now ? (uint32_t)(next - now) : 0);
            now = plat_ticks_ms();
            if (which == PLAT_WAIT_TIMEOUT) {
                int k = 0;
                while (k < count && !(due[k] && due[k] <= now)) k++;
                if (k < count) {
                    due[k] = 0;
                    if (!plat_watch_next(change[k])) {   /* the drive went away */
                        plat_watch_close(change[k]);
                        change[k] = NULL;
                        retry[k] = true;
                    } else retry[k] = !index_root(db, k, roots[k], revision, change[k], &rest[k]);
                    continue;
                }
                if (now < retry_at) continue;
                /* Only the roots that failed: the others keep their index. A USB device or share may have reconnected
                 * under the same path, so the notification opens again too. */
                for (int i = 0; i < count && current(revision); i++) {
                    char id[96];
                    if (!retry[i] || !roots[i] || due[i] || now < rest[i]) continue;
                    if (change[i]) { plat_watch_close(change[i]); change[i] = NULL; }
                    if (!root_identity(roots[i], id)) continue;   /* still away */
                    change[i] = watch_root(roots[i]);
                    retry[i] = !index_root(db, i, roots[i], revision, change[i], &rest[i]);
                }
                retry_at = plat_ticks_ms() + RETRY_MS;
            } else if (which > 0 && which < watched) {
                int i = watching[which - 1];
                set_ready(i, revision, false);
                due[i] = now + 300 > rest[i] ? now + 300 : rest[i];
            } else break;
        }
        for (int i = 0; i < count; i++) {
            if (change[i]) plat_watch_close(change[i]);
            free(roots[i]);
        }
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

uint32_t catalog_revision(void) { return (uint32_t)plat_atomic_get(&C.completed); }

static void schedule(void) {
    if (!C.filename) return;
    memset(C.ready, 0, sizeof C.ready);
    if (!C.wake) C.wake = plat_event_new(true, false);
    plat_atomic_inc(&C.revision);
    if (C.wake && !C.worker && ((!C.paused && C.count) || C.remove)) C.worker = plat_thread_start(maintain, NULL);
    if (C.wake) plat_event_set(C.wake);
}

void catalog_roots(const wchar_t *const *roots, int count, bool paused) {
    plat_lock(&C.lock);
    for (int i = 0; i < C.count; i++) free(C.roots[i]);
    C.count = 0;
    for (int i = 0; i < count && i < CATALOG_ROOT_MAX; i++) {
        wchar_t *root = w_dup(roots[i]);
        if (root) C.roots[C.count++] = root;
    }
    C.paused = paused;
    schedule();
    plat_unlock(&C.lock);
}

void catalog_reset(bool remove) {
    plat_lock(&C.lock);
    C.remove = remove;
    schedule();
    plat_unlock(&C.lock);
}

void catalog_stop(void) {
    plat_lock(&C.lock);
    C.quit = true;
    C.wake_ui = NULL;
    plat_atomic_inc(&C.revision);
    if (C.wake) plat_event_set(C.wake);
    PlatThread *thread = C.worker;
    for (int i = 0; i < C.count; i++) free(C.roots[i]);
    C.count = 0;
    plat_unlock(&C.lock);
    if (thread) { plat_thread_join(thread, 2000); plat_thread_free(thread); }
    /* A blocked share may keep its worker and filename alive until the process exits. */
}
