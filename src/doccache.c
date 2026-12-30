/* doccache.c: the text cache of the document search. See doccache.h. */
#include "doccache.h"
#include "db.h"
#include "doc_text.h"
#include "util.h"
#include "plat/plat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VERSION 2                          /* change it when the text of doc_text.c changes */
#define KEEP_DAYS 90                       /* text without use */
#define BATCH_ROWS 64                      /* writes in one transaction */
#define BATCH_MS 500

static struct {
    PlatLock lock;
    PlatAtomic generation;
    sqlite3 *db;
    sqlite3_stmt *get, *del, *put, *touch;
    bool failed;                           /* no more tries in this run, until a clear */
    bool open_txn;
    int rows;                              /* in the transaction */
    uint64_t began;
    uint64_t limit;
    int count;
    int64_t bytes;
} C;

static int64_t today(void) { return (int64_t)(plat_time_now() / 864000000000ull); }

static void file_path(wchar_t *out, int cap) {
    wchar_t dir[PLAT_PATH_MAX];
    db_cache_dir(dir, countof(dir));
    if (!dir[0] || !path_join(out, cap, dir, L"doctext.db")) out[0] = 0;
}

bool doccache_path(const wchar_t *path, char *out, int cap) {
#ifdef _WIN32
    wchar_t low[32768];
    size_t n = wcslen(path);
    if (n >= countof(low)) return false;
    for (size_t i = 0; i <= n; i++) low[i] = path[i] == L'/' ? PLAT_SEP : (wchar_t)towlower(path[i]);
    path = low;
#endif
    int k = plat_utf16_to_utf8(path, -1, out, cap);
    return k > 0 && k < cap;
}

static void totals(void);

static void end_txn(void) {
    /* A second window that reads can stop the COMMIT. Without the ROLLBACK the transaction stays open, and no text goes in any more. */
    bool lost = C.open_txn && sqlite3_exec(C.db, "COMMIT", NULL, NULL, NULL) != SQLITE_OK;
    if (lost) sqlite3_exec(C.db, "ROLLBACK", NULL, NULL, NULL);
    C.open_txn = false;
    C.rows = 0;
    if (lost) totals();
}

static void close_db(void) {
    if (!C.db) return;
    end_txn();
    sqlite3_finalize(C.get);
    sqlite3_finalize(C.del);
    sqlite3_finalize(C.put);
    sqlite3_finalize(C.touch);
    C.get = C.del = C.put = C.touch = NULL;
    sqlite3_close(C.db);
    C.db = NULL;
    C.count = 0;
    C.bytes = 0;
}

static bool delete_files(void) {
    wchar_t f[PLAT_PATH_MAX], j[PLAT_PATH_MAX + 16];
    file_path(f, countof(f));
    if (!f[0]) return false;
    _snwprintf(j, countof(j), L"%ls-journal", f);
    plat_delete_file(j);
    plat_delete_file(f);
    return plat_attrs(f) == PLAT_ATTR_INVALID;
}

static int64_t number(const char *sql) {
    sqlite3_stmt *s = NULL;
    int64_t v = 0;
    if (sqlite3_prepare_v2(C.db, sql, -1, &s, NULL) == SQLITE_OK && sqlite3_step(s) == SQLITE_ROW) v = sqlite3_column_int64(s, 0);
    sqlite3_finalize(s);
    return v;
}

static void totals(void) {
    C.count = (int)number("SELECT count(*) FROM doc");
    C.bytes = number("SELECT total(bytes) FROM doc");
}

static bool try_open(const wchar_t *file) {
    char u8[PLAT_PATH_MAX * 3], sql[160];
    u8_from_w(u8, sizeof u8, file, -1);
    if (sqlite3_open_v2(u8, &C.db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) != SQLITE_OK) return false;
    sqlite3_busy_timeout(C.db, 250);       /* a second window that writes: this text is then not kept */
    /* A stop of Conqueror can not damage the file. A power failure can, and then the cache starts again. */
    if (sqlite3_exec(C.db, "PRAGMA page_size=8192; PRAGMA auto_vacuum=INCREMENTAL; PRAGMA secure_delete=ON;"
                           "PRAGMA synchronous=OFF; PRAGMA temp_store=MEMORY", NULL, NULL, NULL) != SQLITE_OK) return false;
    int64_t v = number("PRAGMA user_version");
    if (v && v != VERSION) return false;
    snprintf(sql, sizeof sql, "PRAGMA user_version=%d", VERSION);
    if (sqlite3_exec(C.db, "CREATE TABLE IF NOT EXISTS doc(id INTEGER PRIMARY KEY, path TEXT NOT NULL UNIQUE, size INTEGER NOT NULL,"
                           " written INTEGER NOT NULL, status INTEGER NOT NULL, made INTEGER NOT NULL, used INTEGER NOT NULL,"
                           " bytes INTEGER NOT NULL, text BLOB)", NULL, NULL, NULL) != SQLITE_OK) return false;
    if (!v && sqlite3_exec(C.db, sql, NULL, NULL, NULL) != SQLITE_OK) return false;
    return sqlite3_prepare_v2(C.db, "SELECT id, status, made, used, text FROM doc WHERE path=?1 AND size=?2 AND written=?3",
                              -1, &C.get, NULL) == SQLITE_OK &&
           sqlite3_prepare_v2(C.db, "DELETE FROM doc WHERE path=?1 RETURNING bytes", -1, &C.del, NULL) == SQLITE_OK &&
           sqlite3_prepare_v2(C.db, "INSERT INTO doc(path,size,written,status,made,used,bytes,text) VALUES(?1,?2,?3,?4,?5,?5,?6,?7)",
                              -1, &C.put, NULL) == SQLITE_OK &&
           sqlite3_prepare_v2(C.db, "UPDATE doc SET used=?2 WHERE id=?1", -1, &C.touch, NULL) == SQLITE_OK;
}

/* create false: only a file that is there. */
static bool ready(bool create) {
    if (C.db) return true;
    if (C.failed) return false;
    wchar_t file[PLAT_PATH_MAX], dir[PLAT_PATH_MAX];
    file_path(file, countof(file));
    if (!file[0]) return false;
    bool there = plat_attrs(file) != PLAT_ATTR_INVALID;
    if (!there && !create) return false;
    if (!there && path_parent(file, dir, countof(dir))) plat_make_dirs(dir);
    if (!try_open(file)) {                 /* damaged, or of another version: start again, one time */
        close_db();
        if (!delete_files() || !try_open(file)) { close_db(); C.failed = true; return false; }
    }
    char sql[96];
    snprintf(sql, sizeof sql, "DELETE FROM doc WHERE used<%lld", (long long)(today() - KEEP_DAYS));
    sqlite3_exec(C.db, sql, NULL, NULL, NULL);
    if (sqlite3_changes(C.db)) sqlite3_exec(C.db, "PRAGMA incremental_vacuum", NULL, NULL, NULL);
    totals();
    return true;
}

/* A damaged file goes away. The next search makes a new one. */
static void check(int rc) {
    if (rc != SQLITE_CORRUPT && rc != SQLITE_NOTADB) return;
    close_db();
    C.failed = !delete_files();
}

static bool begin(void) {
    if (!C.open_txn) {
        if (sqlite3_exec(C.db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) return false;
        C.open_txn = true;
        C.rows = 0;
        C.began = plat_ticks_ms();
    }
    return true;
}

static void wrote(void) {
    if (++C.rows >= BATCH_ROWS || plat_ticks_ms() - C.began >= BATCH_MS) end_txn();
}

static void bind_key(sqlite3_stmt *s, const DocKey *k) {
    sqlite3_bind_text(s, 1, k->path, -1, SQLITE_STATIC);
    sqlite3_bind_int64(s, 2, (sqlite3_int64)k->size);
    sqlite3_bind_int64(s, 3, (sqlite3_int64)k->written);
}

bool doccache_get(const DocKey *k, uint32_t *status, char **text, uint32_t *len) {
    bool found = false;
    *text = NULL;
    *len = 0;
    plat_lock(&C.lock);
    if (ready(false)) {
        bind_key(C.get, k);
        int rc = sqlite3_step(C.get);
        int64_t id = 0, now = today();
        bool old = false;
        if (rc == SQLITE_ROW) {
            *status = (uint32_t)sqlite3_column_int(C.get, 1);
            /* a document that needed too much time gets a new try on the next day */
            bool again = (*status == DOC_TEXT_SLOW || *status == DOC_TEXT_STOPPED) && sqlite3_column_int64(C.get, 2) < now;
            int n = sqlite3_column_bytes(C.get, 4);
            found = !again;
            if (found && n > 0) {
                *text = malloc((size_t)n + 1);
                if (*text) { memcpy(*text, sqlite3_column_blob(C.get, 4), (size_t)n); (*text)[n] = 0; *len = (uint32_t)n; }
                else found = false;
            }
            id = sqlite3_column_int64(C.get, 0);
            old = sqlite3_column_int64(C.get, 3) < now;
        }
        sqlite3_reset(C.get);
        if (found && old && begin()) {
            sqlite3_bind_int64(C.touch, 1, id);
            sqlite3_bind_int64(C.touch, 2, now);
            sqlite3_step(C.touch);
            sqlite3_reset(C.touch);
            wrote();
        }
        check(rc);
    }
    plat_unlock(&C.lock);
    return found;
}

long doccache_generation(void) { return plat_atomic_get(&C.generation); }

/* Makes space for n bytes. Text that a search used today stays: a set of documents that is larger than the limit
 * would else remove itself in each search. */
static bool make_space(uint32_t n) {
    int64_t limit = (int64_t)(C.limit ? C.limit : DOCCACHE_LIMIT);
    if (C.bytes + n <= limit) return true;
    sqlite3_stmt *s = NULL;
    if (sqlite3_prepare_v2(C.db, "DELETE FROM doc WHERE id IN (SELECT id FROM doc WHERE used<?1 ORDER BY used, id LIMIT 32) RETURNING bytes",
                           -1, &s, NULL) != SQLITE_OK) return false;
    bool any = true;
    while (any && C.bytes + n > limit * 8 / 10) {
        any = false;
        sqlite3_bind_int64(s, 1, today());
        while (sqlite3_step(s) == SQLITE_ROW) { C.bytes -= sqlite3_column_int64(s, 0); C.count--; any = true; }
        sqlite3_reset(s);
    }
    sqlite3_finalize(s);
    return C.bytes + n <= limit;
}

void doccache_put(long generation, const DocKey *k, uint32_t status, const char *text, uint32_t len) {
    plat_lock(&C.lock);
    if (generation == plat_atomic_get(&C.generation) && ready(true) && begin()) {
        sqlite3_bind_text(C.del, 1, k->path, -1, SQLITE_STATIC);
        while (sqlite3_step(C.del) == SQLITE_ROW) { C.bytes -= sqlite3_column_int64(C.del, 0); C.count--; }
        sqlite3_reset(C.del);
        int rc = SQLITE_DONE;
        if (make_space(len)) {
            bind_key(C.put, k);
            sqlite3_bind_int(C.put, 4, (int)status);
            sqlite3_bind_int64(C.put, 5, today());
            sqlite3_bind_int64(C.put, 6, len);
            if (len) sqlite3_bind_blob(C.put, 7, text, (int)len, SQLITE_STATIC);
            else sqlite3_bind_null(C.put, 7);
            rc = sqlite3_step(C.put);
            sqlite3_reset(C.put);
            sqlite3_clear_bindings(C.put);
            if (rc == SQLITE_DONE) { C.count++; C.bytes += len; }
        }
        wrote();
        check(rc);
    }
    plat_unlock(&C.lock);
}

void doccache_flush(void) {
    plat_lock(&C.lock);
    if (C.db) {
        end_txn();
        sqlite3_exec(C.db, "PRAGMA incremental_vacuum", NULL, NULL, NULL);
        totals();                          /* another window can have changed the file */
    }
    plat_unlock(&C.lock);
}

void doccache_prune(const char *folder, bool (*keep)(void *ctx, const char *path), void *ctx) {
    size_t n = strlen(folder);
    char *lo = malloc(n + 2), *hi = malloc(n + 2);
    plat_lock(&C.lock);
    if (lo && hi && ready(false)) {
        memcpy(lo, folder, n);
        if (!n || lo[n - 1] != (char)PLAT_SEP) lo[n++] = (char)PLAT_SEP;
        lo[n] = 0;
        memcpy(hi, lo, n + 1);
        hi[n - 1]++;                       /* the first text after all paths below the folder */
        sqlite3_stmt *s = NULL, *del = NULL;
        int64_t *gone = NULL;
        int count = 0, cap = 0;
        if (sqlite3_prepare_v2(C.db, "SELECT id, path FROM doc WHERE path>=?1 AND path<?2", -1, &s, NULL) == SQLITE_OK) {
            sqlite3_bind_text(s, 1, lo, -1, SQLITE_STATIC);
            sqlite3_bind_text(s, 2, hi, -1, SQLITE_STATIC);
            while (sqlite3_step(s) == SQLITE_ROW) {
                if (keep(ctx, (const char *)sqlite3_column_text(s, 1))) continue;
                if (count == cap) {
                    int64_t *p = realloc(gone, sizeof *p * (size_t)(cap = cap ? cap * 2 : 256));
                    if (!p) break;
                    gone = p;
                }
                gone[count++] = sqlite3_column_int64(s, 0);
            }
        }
        sqlite3_finalize(s);
        if (count && begin() && sqlite3_prepare_v2(C.db, "DELETE FROM doc WHERE id=?1", -1, &del, NULL) == SQLITE_OK)
            for (int i = 0; i < count; i++) {
                sqlite3_bind_int64(del, 1, gone[i]);
                sqlite3_step(del);
                sqlite3_reset(del);
            }
        sqlite3_finalize(del);
        free(gone);
        end_txn();
        if (count) totals();
    }
    plat_unlock(&C.lock);
    free(lo);
    free(hi);
}

int doccache_count(void) {
    if (!plat_trylock(&C.lock)) return C.count;   /* the UI asks in each frame and must not wait for a search */
    int n = ready(false) ? C.count : 0;
    plat_unlock(&C.lock);
    return n;
}

void doccache_clear(void) {
    plat_lock(&C.lock);
    plat_atomic_inc(&C.generation);        /* a search that runs now keeps nothing more */
    close_db();
    C.failed = false;
    if (!delete_files() && ready(false)) { /* a second window has the file open */
        sqlite3_exec(C.db, "DELETE FROM doc; PRAGMA incremental_vacuum", NULL, NULL, NULL);
        totals();
    }
    plat_unlock(&C.lock);
}

void doccache_close(void) {
    plat_lock(&C.lock);
    close_db();
    plat_unlock(&C.lock);
}

void doccache_set_limit(uint64_t bytes) {
    plat_lock(&C.lock);
    C.limit = bytes;
    plat_unlock(&C.lock);
}
