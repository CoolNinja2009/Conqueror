/* sizes.c: folder sizes at a glance (Milestone 5). See sizes.h and docs/plans/m5-folder-sizes.md.
 *
 * One lock (S.lock) protects the entries, the two hash tables, the queue and the watch list. No code holds the
 * lock during a scan, a database call, a Win32 call that can wait, or the wake callback. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sizes.h"
#include "dirsize.h"
#include "db.h"
#include "ops.h"
#include "util.h"

#define MAX_ENTRIES   20000      /* rows kept in the database */
#define MAX_QUEUE     256
#define MAX_WATCH     32
#define WORKERS       2
#define DROP_WAIT_MS  2000       /* an automatic request not wanted for this long is removed before it starts */
#define DROP_RUN_MS   10000      /* an automatic scan not wanted for this long is cancelled */
#define QUIET_MS      2000       /* a stale folder is scanned again only after this long without a change */
#define MIN_AGAIN_MS  5000
#define WATCH_BUF     (64 * 1024)

typedef enum Prio { PRIO_UNVERIFIED, PRIO_STALE, PRIO_MISSING, PRIO_FORCED } Prio;

typedef struct Entry {
    int index;                  /* in S.e */
    uint32_t volume;
    uint64_t id;
    wchar_t *path;              /* as last given */
    wchar_t *norm;              /* lower case, no \\?\ prefix, no trailing separator */
    bool on_demand;
    bool has_total, complete;
    uint64_t bytes, files, folders, skipped;
    uint32_t duration_ms;
    bool stale, verified, cached, link;
    SizeWhy fail;               /* not SIZE_WHY_NONE: the last calculation in this run failed */
    bool queued, running, forced, changed_during;
    Prio prio;
    volatile LONG cancel;
    volatile LONG64 wanted_at;  /* now_ms() of the last sizes_want */
    uint64_t last_change, last_end;
} Entry;

typedef struct Watch {
    wchar_t *dir, *norm;
    int refs;
    bool closing;
    HANDLE h;
    OVERLAPPED ov;
    void *buf;
} Watch;

static struct {
    bool loaded;
    SRWLOCK lock;
    CONDITION_VARIABLE work;
    Entry **e;
    int count, cap;
    int *by_key, *by_norm;      /* open addressing, -1 = free; size is a power of two */
    int hcap;
    int queue[MAX_QUEUE];
    int queued;
    volatile LONG64 revision;
    bool stopping;
    bool auto_on;
    void (*wake)(void);
    HANDLE workers[WORKERS];
    HANDLE watcher, control;
    Watch watch[MAX_WATCH];
} S = { .lock = SRWLOCK_INIT, .work = CONDITION_VARIABLE_INIT };

/* ---- paths ---- */

static wchar_t *norm_of(const wchar_t *p) {
    if (!p) return NULL;
    if (!wcsncmp(p, L"\\\\?\\UNC\\", 8)) {
        size_t n = wcslen(p + 8);
        wchar_t *r = malloc((n + 3) * sizeof *r);
        if (!r) return NULL;
        r[0] = r[1] = L'\\';
        memcpy(r + 2, p + 8, (n + 1) * sizeof *r);
        p = r;
        CharLowerBuffW(r, (DWORD)wcslen(r));
        size_t k = wcslen(r);
        while (k > 0 && (r[k - 1] == L'\\' || r[k - 1] == L'/')) r[--k] = 0;
        return r;
    }
    if (!wcsncmp(p, L"\\\\?\\", 4)) p += 4;
    wchar_t *r = _wcsdup(p);
    if (!r) return NULL;
    for (wchar_t *c = r; *c; c++) if (*c == L'/') *c = L'\\';
    CharLowerBuffW(r, (DWORD)wcslen(r));
    size_t k = wcslen(r);
    while (k > 0 && r[k - 1] == L'\\') r[--k] = 0;
    return r;
}

/* Whether path (normalized) is inside dir (normalized), or the same when same_too. */
static bool norm_inside(const wchar_t *dir, const wchar_t *path, bool same_too) {
    size_t n = wcslen(dir);
    if (wcsncmp(dir, path, n)) return false;
    return path[n] == L'\\' || (same_too && path[n] == 0);
}

/* ---- hash tables ---- */

static uint32_t hash_key(uint32_t volume, uint64_t id) {
    uint64_t h = (id ^ ((uint64_t)volume << 29)) * 0x9E3779B97F4A7C15ull;
    return (uint32_t)(h >> 32);
}
static uint32_t hash_norm(const wchar_t *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) { h ^= (uint32_t)*s; h *= 16777619u; }
    return h;
}

static void rehash(int cap) {
    int *k = malloc(sizeof *k * (size_t)cap), *n = malloc(sizeof *n * (size_t)cap);
    if (!k || !n) { free(k); free(n); return; }
    for (int i = 0; i < cap; i++) k[i] = n[i] = -1;
    for (int i = 0; i < S.count; i++) {
        Entry *e = S.e[i];
        uint32_t m = (uint32_t)cap - 1, h = hash_key(e->volume, e->id) & m;
        while (k[h] >= 0) h = (h + 1) & m;
        k[h] = i;
        h = hash_norm(e->norm) & m;
        while (n[h] >= 0) h = (h + 1) & m;
        n[h] = i;
    }
    free(S.by_key);
    free(S.by_norm);
    S.by_key = k;
    S.by_norm = n;
    S.hcap = cap;
}

static Entry *find_key(uint32_t volume, uint64_t id) {
    if (!S.hcap) return NULL;
    uint32_t m = (uint32_t)S.hcap - 1;
    for (uint32_t h = hash_key(volume, id) & m; S.by_key[h] >= 0; h = (h + 1) & m) {
        Entry *e = S.e[S.by_key[h]];
        if (e->volume == volume && e->id == id) return e;
    }
    return NULL;
}

/* The newest entry with this normalized path (an older one can keep the path of a folder that was replaced). */
static Entry *find_norm(const wchar_t *norm) {
    if (!S.hcap || !norm) return NULL;
    uint32_t m = (uint32_t)S.hcap - 1;
    int best = -1;
    for (uint32_t h = hash_norm(norm) & m; S.by_norm[h] >= 0; h = (h + 1) & m)
        if (S.by_norm[h] > best && !wcscmp(S.e[S.by_norm[h]]->norm, norm)) best = S.by_norm[h];
    return best >= 0 ? S.e[best] : NULL;
}

static Entry *add_entry(uint32_t volume, uint64_t id, const wchar_t *path) {
    if (S.count == S.cap) {
        int cap = S.cap ? S.cap * 2 : 256;
        Entry **a = realloc(S.e, sizeof *a * (size_t)cap);
        if (!a) return NULL;
        S.e = a;
        S.cap = cap;
    }
    Entry *e = calloc(1, sizeof *e);
    if (!e) return NULL;
    e->index = S.count;
    e->volume = volume;
    e->id = id;
    e->path = _wcsdup(path);
    e->norm = norm_of(path);
    if (!e->path || !e->norm) { free(e->path); free(e->norm); free(e); return NULL; }
    S.e[S.count++] = e;
    if (S.count * 2 > S.hcap) rehash(S.hcap ? S.hcap * 2 : 1024);
    else {
        uint32_t m = (uint32_t)S.hcap - 1, h = hash_key(volume, id) & m;
        while (S.by_key[h] >= 0) h = (h + 1) & m;
        S.by_key[h] = S.count - 1;
        h = hash_norm(e->norm) & m;
        while (S.by_norm[h] >= 0) h = (h + 1) & m;
        S.by_norm[h] = S.count - 1;
    }
    return e;
}

/* A rename or a move on the same volume: the key stays, the path changes. */
static bool set_path(Entry *e, const wchar_t *path) {
    if (!wcscmp(e->path, path)) return false;
    wchar_t *p = _wcsdup(path), *n = norm_of(path);
    if (!p || !n) { free(p); free(n); return false; }
    free(e->path);
    free(e->norm);
    e->path = p;
    e->norm = n;
    rehash(S.hcap);
    return true;
}

/* ---- database ---- */

typedef struct Row {
    uint32_t volume;
    uint64_t id;
    char *path;
    uint64_t bytes, files, folders, skipped;
    uint32_t duration_ms;
    int kind;                   /* 0 store, 1 stale, 2 delete, 3 path */
} Row;

static bool row_job(sqlite3 *db, void *ctx) {
    Row *r = ctx;
    static const char *sql[] = {
        "INSERT INTO folder_sizes (volume, folder_id, path, bytes, files, folders, skipped, duration_ms, "
        "calculated_at, stale) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, 0) ON CONFLICT (volume, folder_id) DO "
        "UPDATE SET path = ?3, bytes = ?4, files = ?5, folders = ?6, skipped = ?7, duration_ms = ?8, "
        "calculated_at = ?9, stale = 0",
        "UPDATE folder_sizes SET stale = 1 WHERE volume = ?1 AND folder_id = ?2",
        "DELETE FROM folder_sizes WHERE volume = ?1 AND folder_id = ?2",
        "UPDATE folder_sizes SET path = ?3 WHERE volume = ?1 AND folder_id = ?2",
    };
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, sql[r->kind], -1, &st, NULL) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, (sqlite3_int64)r->volume);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)r->id);
    if (r->kind == 0 || r->kind == 3) sqlite3_bind_text(st, 3, r->path ? r->path : "", -1, SQLITE_STATIC);
    if (r->kind == 0) {
        sqlite3_bind_int64(st, 4, (sqlite3_int64)r->bytes);
        sqlite3_bind_int64(st, 5, (sqlite3_int64)r->files);
        sqlite3_bind_int64(st, 6, (sqlite3_int64)r->folders);
        sqlite3_bind_int64(st, 7, (sqlite3_int64)r->skipped);
        sqlite3_bind_int64(st, 8, r->duration_ms);
        sqlite3_bind_int64(st, 9, db_now());
    }
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}
static void row_free(void *ctx) { Row *r = ctx; free(r->path); free(r); }

/* Called with the lock held; posts without waiting. */
static void post_row(const Entry *e, int kind) {
    if (db_status() == DB_CLOSED || db_status() == DB_NOT_SAVED) return;
    Row *r = calloc(1, sizeof *r);
    if (!r) return;
    r->volume = e->volume;
    r->id = e->id;
    r->kind = kind;
    if (kind == 0 || kind == 3) r->path = u8_dup_w(e->path);
    r->bytes = e->bytes;
    r->files = e->files;
    r->folders = e->folders;
    r->skipped = e->skipped;
    r->duration_ms = e->duration_ms;
    db_post(row_job, r, row_free);
}

static bool load_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    /* Keep the newest rows only. */
    char sql[256];
    snprintf(sql, sizeof sql, "DELETE FROM folder_sizes WHERE (volume, folder_id) NOT IN (SELECT volume, folder_id "
             "FROM folder_sizes ORDER BY calculated_at DESC LIMIT %d)", MAX_ENTRIES);
    sqlite3_exec(db, sql, NULL, NULL, NULL);
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT volume, folder_id, path, bytes, files, folders, skipped, duration_ms, stale "
                               "FROM folder_sizes ORDER BY calculated_at", -1, &st, NULL) != SQLITE_OK)
        return false;
    while (sqlite3_step(st) == SQLITE_ROW) {
        const char *p = (const char *)sqlite3_column_text(st, 2);
        if (!p) continue;
        wchar_t *w = w_dup_u8(p);
        if (!w) continue;
        uint32_t vol = (uint32_t)sqlite3_column_int64(st, 0);
        uint64_t id = (uint64_t)sqlite3_column_int64(st, 1);
        Entry *e = find_key(vol, id);
        if (!e) e = add_entry(vol, id, w);
        free(w);
        if (!e) break;
        e->has_total = true;
        e->bytes = (uint64_t)sqlite3_column_int64(st, 3);
        e->files = (uint64_t)sqlite3_column_int64(st, 4);
        e->folders = (uint64_t)sqlite3_column_int64(st, 5);
        e->skipped = (uint64_t)sqlite3_column_int64(st, 6);
        e->complete = e->skipped == 0;
        e->duration_ms = (uint32_t)sqlite3_column_int64(st, 7);
        e->stale = sqlite3_column_int(st, 8) != 0;
        e->cached = true;
    }
    sqlite3_finalize(st);
    return true;
}

/* ---- queue ---- */

static void bump(void) {
    InterlockedIncrement64(&S.revision);
}

/* With the lock held. */
static void enqueue(Entry *e, Prio prio, bool forced) {
    if (e->running) {
        if (forced && !e->forced) e->forced = true;     /* a forced request is not cancelled when not wanted */
        return;
    }
    if (e->queued) {
        if (prio > e->prio) e->prio = prio;
        if (forced) e->forced = true;
        return;
    }
    if (S.queued == MAX_QUEUE) {
        if (!forced) return;
        /* A forced request takes the place of the automatic request that was wanted first. */
        int worst = -1;
        for (int i = 0; i < S.queued; i++) {
            Entry *q = S.e[S.queue[i]];
            if (q->forced) continue;
            if (worst < 0 || q->wanted_at < S.e[S.queue[worst]]->wanted_at) worst = i;
        }
        if (worst < 0) return;
        S.e[S.queue[worst]]->queued = false;
        S.queue[worst] = S.queue[--S.queued];
    }
    int index = e->index;
    e->queued = true;
    e->forced = forced;
    e->prio = prio;
    S.queue[S.queued++] = index;
    WakeConditionVariable(&S.work);
}

/* With the lock held: the next request, or NULL. Removes automatic requests that were not wanted lately. */
static Entry *dequeue(void) {
    uint64_t now = now_ms();
    int best = -1;
    for (int i = 0; i < S.queued;) {
        Entry *e = S.e[S.queue[i]];
        if (!e->forced && now - (uint64_t)e->wanted_at > DROP_WAIT_MS) {
            e->queued = false;
            S.queue[i] = S.queue[--S.queued];
            bump();
            continue;
        }
        if (best < 0) best = i;
        else {
            Entry *b = S.e[S.queue[best]];
            Prio pe = e->forced ? PRIO_FORCED : e->prio, pb = b->forced ? PRIO_FORCED : b->prio;
            if (pe > pb || (pe == pb && e->wanted_at > b->wanted_at)) best = i;
        }
        i++;
    }
    if (best < 0) return NULL;
    Entry *e = S.e[S.queue[best]];
    S.queue[best] = S.queue[--S.queued];
    e->queued = false;
    return e;
}

/* ---- workers ---- */

static void progress(const DirSize *d, void *ctx) {
    (void)d;
    Entry *e = ctx;
    if (!e->forced && now_ms() - (uint64_t)e->wanted_at > DROP_RUN_MS) InterlockedExchange(&e->cancel, 1);
}

static SizeWhy why_of_error(DWORD err) {
    switch (err) {
    case ERROR_ACCESS_DENIED: return SIZE_WHY_DENIED;
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME: case ERROR_DIRECTORY:
        return SIZE_WHY_GONE;
    default: return SIZE_WHY_OFFLINE;   /* not ready, bad net path, network name deleted, device removed */
    }
}

/* The root of a path is there (the drive or the share answers). No call waits long for a local drive. */
static bool root_present(const wchar_t *path) {
    wchar_t root[MAX_PATH];
    const wchar_t *p = path;
    if (!wcsncmp(p, L"\\\\?\\", 4) && wcsncmp(p, L"\\\\?\\UNC\\", 8)) p += 4;
    if (p[0] && p[1] == L':') {
        _snwprintf(root, MAX_PATH, L"%lc:\\", p[0]);
        return GetFileAttributesW(root) != INVALID_FILE_ATTRIBUTES;
    }
    return true;
}

static DWORD WINAPI worker(void *arg) {
    (void)arg;
    for (;;) {
        AcquireSRWLockExclusive(&S.lock);
        Entry *e = NULL;
        while (!S.stopping && !(e = dequeue())) SleepConditionVariableSRW(&S.work, &S.lock, 1000, 0);
        if (S.stopping) { ReleaseSRWLockExclusive(&S.lock); return 0; }
        e->running = true;
        e->changed_during = false;
        InterlockedExchange(&e->cancel, 0);
        bool forced = e->forced;
        wchar_t *path = _wcsdup(e->path);
        uint32_t volume = e->volume;
        uint64_t id = e->id;
        ReleaseSRWLockExclusive(&S.lock);
        bump();
        if (S.wake) S.wake();

        DirSize d = { 0 };
        DirSizeStatus st = DIRSIZE_NOT_FOUND;
        SizeWhy fail = SIZE_WHY_NONE;
        bool link = false, persist = false;
        uint64_t t0 = now_ms();
        if (!forced) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
        OpsId oid;
        DWORD attrs = path ? GetFileAttributesW(path) : INVALID_FILE_ATTRIBUTES;
        if (!path) fail = SIZE_WHY_GONE;
        else if (attrs == INVALID_FILE_ATTRIBUTES) {
            DWORD err = GetLastError();
            fail = root_present(path) ? why_of_error(err) : SIZE_WHY_OFFLINE;
        } else if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) fail = SIZE_WHY_GONE;
        else if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) link = true;
        else {
            persist = ops_identity(path, &oid) && (uint32_t)oid.volume == volume && oid.file == id;
            st = dirsize_scan(path, &e->cancel, progress, e, &d);
            switch (st) {
            case DIRSIZE_OK:
                /* Skipped folders can mean that the drive went away during the scan. */
                if (d.skipped && (!root_present(path) || GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES))
                    fail = SIZE_WHY_OFFLINE;
                break;
            case DIRSIZE_CANCELLED: break;
            case DIRSIZE_DENIED: fail = SIZE_WHY_DENIED; break;
            case DIRSIZE_NOT_FOUND: case DIRSIZE_NOT_A_FOLDER:
                fail = root_present(path) ? SIZE_WHY_GONE : SIZE_WHY_OFFLINE;
                break;
            }
        }
        if (!forced) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
        uint64_t took = now_ms() - t0;
        free(path);

        AcquireSRWLockExclusive(&S.lock);
        e->running = false;
        e->forced = false;
        e->last_end = now_ms();
        if (link) {
            e->link = true;
        } else if (st == DIRSIZE_CANCELLED && !fail) {
            /* nothing is stored */
        } else if (fail) {
            e->fail = fail;
            if (fail == SIZE_WHY_GONE && e->has_total) post_row(e, 2);
            if (fail == SIZE_WHY_GONE) e->has_total = false;
        } else {
            e->fail = SIZE_WHY_NONE;
            e->has_total = true;
            e->complete = d.complete;
            e->bytes = d.bytes;
            e->files = d.files;
            e->folders = d.folders;
            e->skipped = d.skipped;
            e->duration_ms = (uint32_t)(took > UINT32_MAX ? UINT32_MAX : took);
            e->cached = false;
            e->verified = true;
            e->stale = e->changed_during;
            if (persist) {
                post_row(e, 0);
                if (e->stale) post_row(e, 1);
            }
        }
        ReleaseSRWLockExclusive(&S.lock);
        bump();
        if (S.wake) S.wake();
    }
}

/* ---- invalidation ---- */

/* With the lock held. */
static void mark_stale(Entry *e, uint64_t now) {
    e->last_change = now;
    if (e->running) e->changed_during = true;
    if (e->has_total && !e->stale) {
        e->stale = true;
        post_row(e, 1);
    }
}

/* With the lock held: the entry at norm and the entries of all its ancestors. */
static int stale_up(const wchar_t *norm, uint64_t now) {
    int n = 0;
    wchar_t *p = _wcsdup(norm);
    if (!p) return 0;
    for (;;) {
        Entry *e = find_norm(p);
        if (e) { mark_stale(e, now); n++; }
        wchar_t *cut = wcsrchr(p, L'\\');
        if (!cut) break;
        *cut = 0;
        if (!*p) break;
    }
    free(p);
    return n;
}

void sizes_invalidate_path(const wchar_t *path) {
    if (!S.loaded || !path) return;
    wchar_t *n = norm_of(path);
    if (!n) return;
    AcquireSRWLockExclusive(&S.lock);
    int k = stale_up(n, now_ms());
    ReleaseSRWLockExclusive(&S.lock);
    free(n);
    if (k) { bump(); if (S.wake) S.wake(); }
}

/* ---- watcher ---- */

static bool watch_arm(Watch *w) {
    memset(&w->ov, 0, sizeof w->ov);
    w->ov.hEvent = w->ov.hEvent ? w->ov.hEvent : CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!w->ov.hEvent) return false;
    ResetEvent(w->ov.hEvent);
    return ReadDirectoryChangesW(w->h, w->buf, WATCH_BUF, TRUE,
                                 FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                 FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE,
                                 NULL, &w->ov, NULL) != 0;
}

static void watch_close(Watch *w) {
    if (w->h && w->h != INVALID_HANDLE_VALUE) {
        CancelIoEx(w->h, &w->ov);
        DWORD n;
        GetOverlappedResult(w->h, &w->ov, &n, TRUE);
        CloseHandle(w->h);
    }
    if (w->ov.hEvent) CloseHandle(w->ov.hEvent);
    free(w->buf);
    free(w->dir);
    free(w->norm);
    memset(w, 0, sizeof *w);
}

/* With the lock held: the records of one completed read. */
static void watch_records(Watch *w, DWORD bytes) {
    uint64_t now = now_ms();
    if (!bytes) {
        /* The buffer overflowed: anything below the folder can have changed. */
        for (int i = 0; i < S.count; i++)
            if (norm_inside(w->norm, S.e[i]->norm, false)) mark_stale(S.e[i], now);
        stale_up(w->norm, now);
        return;
    }
    const FILE_NOTIFY_INFORMATION *r = w->buf;
    for (;;) {
        int len = (int)(r->FileNameLength / sizeof(WCHAR));
        size_t dn = wcslen(w->norm);
        wchar_t *full = malloc((dn + (size_t)len + 2) * sizeof *full);
        if (full) {
            memcpy(full, w->norm, dn * sizeof *full);
            full[dn] = L'\\';
            memcpy(full + dn + 1, r->FileName, (size_t)len * sizeof *full);
            full[dn + 1 + (size_t)len] = 0;
            CharLowerBuffW(full + dn + 1, (DWORD)len);
            /* The parent of the item that changed, and every folder above it. */
            wchar_t *cut = wcsrchr(full, L'\\');
            if (cut) *cut = 0;
            stale_up(full, now);
            free(full);
        }
        if (!r->NextEntryOffset) break;
        r = (const FILE_NOTIFY_INFORMATION *)((const char *)r + r->NextEntryOffset);
    }
}

static DWORD WINAPI watcher(void *arg) {
    (void)arg;
    for (;;) {
        HANDLE ev[MAX_WATCH + 1];
        int slot[MAX_WATCH + 1], n = 0;
        AcquireSRWLockExclusive(&S.lock);
        if (S.stopping) {
            for (int i = 0; i < MAX_WATCH; i++) if (S.watch[i].dir) watch_close(&S.watch[i]);
            ReleaseSRWLockExclusive(&S.lock);
            return 0;
        }
        for (int i = 0; i < MAX_WATCH; i++) {
            Watch *w = &S.watch[i];
            if (!w->dir) continue;
            if (w->closing) { watch_close(w); continue; }
            if (!w->h) {
                wchar_t api[32768];
                path_for_api(api, countof(api), w->dir);
                w->h = CreateFileW(api, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
                w->buf = w->h != INVALID_HANDLE_VALUE ? malloc(WATCH_BUF) : NULL;
                if (!w->buf || !watch_arm(w)) {
                    /* Not watched: the totals below it stay not verified. */
                    if (w->h != INVALID_HANDLE_VALUE && w->h) { CloseHandle(w->h); }
                    free(w->buf);
                    w->buf = NULL;
                    w->h = INVALID_HANDLE_VALUE;
                    continue;
                }
            }
            if (w->h == INVALID_HANDLE_VALUE) continue;
            ev[n] = w->ov.hEvent;
            slot[n++] = i;
        }
        ev[n] = S.control;
        ReleaseSRWLockExclusive(&S.lock);

        DWORD r = WaitForMultipleObjects((DWORD)n + 1, ev, FALSE, INFINITE);
        if (r == WAIT_OBJECT_0 + (DWORD)n) continue;          /* control: the list changed or stopping */
        if (r >= WAIT_OBJECT_0 + (DWORD)n) { Sleep(50); continue; }
        AcquireSRWLockExclusive(&S.lock);
        Watch *w = &S.watch[slot[r - WAIT_OBJECT_0]];
        bool changed = false;
        if (w->dir && !w->closing && w->h != INVALID_HANDLE_VALUE) {
            DWORD bytes = 0;
            BOOL ok = GetOverlappedResult(w->h, &w->ov, &bytes, FALSE);
            if (ok || GetLastError() == ERROR_NOTIFY_ENUM_DIR) { watch_records(w, ok ? bytes : 0); changed = true; }
            if (!watch_arm(w)) {
                /* The folder went away or the drive was removed. */
                CloseHandle(w->h);
                w->h = INVALID_HANDLE_VALUE;
                stale_up(w->norm, now_ms());
                changed = true;
            }
        }
        ReleaseSRWLockExclusive(&S.lock);
        if (changed) { bump(); if (S.wake) S.wake(); }
    }
}

void sizes_watch(const wchar_t *dir) {
    if (!S.loaded || !dir || sizes_place(dir) != SIZE_PLACE_LOCAL) return;
    wchar_t *n = norm_of(dir);
    if (!n) return;
    AcquireSRWLockExclusive(&S.lock);
    int free_slot = -1;
    for (int i = 0; i < MAX_WATCH; i++) {
        Watch *w = &S.watch[i];
        if (w->dir && !w->closing && !wcscmp(w->norm, n)) { w->refs++; free_slot = -2; break; }
        if (!w->dir && free_slot == -1) free_slot = i;
    }
    if (free_slot >= 0) {
        Watch *w = &S.watch[free_slot];
        w->dir = _wcsdup(dir);
        w->norm = n;
        n = NULL;
        w->refs = 1;
        if (!w->dir) { free(w->norm); w->norm = NULL; }
    }
    ReleaseSRWLockExclusive(&S.lock);
    free(n);
    if (free_slot >= 0) SetEvent(S.control);
}

void sizes_unwatch(const wchar_t *dir) {
    if (!S.loaded || !dir) return;
    wchar_t *n = norm_of(dir);
    if (!n) return;
    bool signal = false;
    AcquireSRWLockExclusive(&S.lock);
    for (int i = 0; i < MAX_WATCH; i++) {
        Watch *w = &S.watch[i];
        if (!w->dir || w->closing || wcscmp(w->norm, n)) continue;
        if (--w->refs > 0) break;
        w->closing = true;
        signal = true;
        /* Changes below it can be missed from now on. */
        for (int k = 0; k < S.count; k++)
            if (norm_inside(n, S.e[k]->norm, false)) S.e[k]->verified = false;
        break;
    }
    ReleaseSRWLockExclusive(&S.lock);
    free(n);
    if (signal) SetEvent(S.control);
}

/* ---- places ---- */

typedef struct Place { wchar_t *norm; SizePlace place; } Place;
static struct { Place *p; int count, cap; wchar_t **sync; int nsync; bool sync_read; } P;

static void read_sync_roots(void) {
    P.sync_read = true;
    HKEY key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\SyncRootManager",
                      0, KEY_READ, &key) != ERROR_SUCCESS) return;
    wchar_t name[512];
    for (DWORD i = 0;; i++) {
        DWORD nl = countof(name);
        if (RegEnumKeyExW(key, i, name, &nl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        HKEY roots;
        wchar_t sub[600];
        _snwprintf(sub, countof(sub), L"%ls\\UserSyncRoots", name);
        if (RegOpenKeyExW(key, sub, 0, KEY_READ, &roots) != ERROR_SUCCESS) continue;
        for (DWORD k = 0;; k++) {
            wchar_t vn[256], data[1024];
            DWORD vl = countof(vn), dl = sizeof data - sizeof(wchar_t), type;
            if (RegEnumValueW(roots, k, vn, &vl, NULL, &type, (BYTE *)data, &dl) != ERROR_SUCCESS) break;
            if (type != REG_SZ && type != REG_EXPAND_SZ) continue;
            data[dl / sizeof(wchar_t)] = 0;
            wchar_t **a = realloc(P.sync, sizeof *a * (size_t)(P.nsync + 1));
            if (!a) break;
            P.sync = a;
            if ((P.sync[P.nsync] = norm_of(data))) P.nsync++;
        }
        RegCloseKey(roots);
    }
    RegCloseKey(key);
}

SizePlace sizes_place(const wchar_t *dir) {
    if (!dir || !*dir) return SIZE_PLACE_ON_DEMAND;
    wchar_t *n = norm_of(dir);
    if (!n) return SIZE_PLACE_ON_DEMAND;
    AcquireSRWLockExclusive(&S.lock);
    for (int i = 0; i < P.count; i++)
        if (!wcscmp(P.p[i].norm, n)) { SizePlace r = P.p[i].place; ReleaseSRWLockExclusive(&S.lock); free(n); return r; }
    ReleaseSRWLockExclusive(&S.lock);

    SizePlace place = SIZE_PLACE_ON_DEMAND;
    if (n[0] && n[1] == L':' && (n[2] == 0 || n[2] == L'\\')) {
        wchar_t root[4] = { n[0], L':', L'\\', 0 };
        if (GetDriveTypeW(root) == DRIVE_FIXED) place = SIZE_PLACE_LOCAL;
        if (place == SIZE_PLACE_LOCAL) {
            AcquireSRWLockExclusive(&S.lock);
            if (!P.sync_read) read_sync_roots();
            for (int i = 0; i < P.nsync; i++)
                if (norm_inside(P.sync[i], n, true)) { place = SIZE_PLACE_ON_DEMAND; break; }
            ReleaseSRWLockExclusive(&S.lock);
        }
    }
    AcquireSRWLockExclusive(&S.lock);
    if (P.count == P.cap) {
        int cap = P.cap ? P.cap * 2 : 64;
        Place *a = realloc(P.p, sizeof *a * (size_t)cap);
        if (a) { P.p = a; P.cap = cap; }
    }
    if (P.count < P.cap && P.count < 4096) { P.p[P.count].norm = n; P.p[P.count++].place = place; n = NULL; }
    ReleaseSRWLockExclusive(&S.lock);
    free(n);
    return place;
}

/* ---- public ---- */

void sizes_load(void (*wake)(void)) {
    if (S.loaded) return;
    S.wake = wake;
    S.auto_on = db_get_bool("sizes.auto", true);
    S.stopping = false;
    if (db_status() != DB_CLOSED) db_call(load_job, NULL);   /* the writer thread fills the entries */
    S.control = CreateEventW(NULL, FALSE, FALSE, NULL);
    for (int i = 0; i < WORKERS; i++) S.workers[i] = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    S.watcher = CreateThread(NULL, 0, watcher, NULL, 0, NULL);
    S.loaded = true;
    bump();
}

void sizes_free(void) {
    if (!S.loaded) return;
    AcquireSRWLockExclusive(&S.lock);
    S.stopping = true;
    for (int i = 0; i < S.count; i++) InterlockedExchange(&S.e[i]->cancel, 1);
    ReleaseSRWLockExclusive(&S.lock);
    WakeAllConditionVariable(&S.work);
    SetEvent(S.control);
    HANDLE all[WORKERS + 1];
    int n = 0;
    for (int i = 0; i < WORKERS; i++) if (S.workers[i]) all[n++] = S.workers[i];
    if (S.watcher) all[n++] = S.watcher;
    bool done = WaitForMultipleObjects((DWORD)n, all, TRUE, 2000) == WAIT_OBJECT_0;
    for (int i = 0; i < n; i++) CloseHandle(all[i]);
    memset(S.workers, 0, sizeof S.workers);
    S.watcher = NULL;
    S.loaded = false;
    if (!done) return;   /* a thread is still in a slow call: keep the shared state; the process exits now */
    CloseHandle(S.control);
    S.control = NULL;
    for (int i = 0; i < S.count; i++) { free(S.e[i]->path); free(S.e[i]->norm); free(S.e[i]); }
    free(S.e);
    free(S.by_key);
    free(S.by_norm);
    S.e = NULL;
    S.by_key = S.by_norm = NULL;
    S.count = S.cap = S.hcap = S.queued = 0;
    for (int i = 0; i < P.count; i++) free(P.p[i].norm);
    for (int i = 0; i < P.nsync; i++) free(P.sync[i]);
    free(P.p);
    free(P.sync);
    memset(&P, 0, sizeof P);
}

bool sizes_auto(void) { return S.loaded ? S.auto_on : db_get_bool("sizes.auto", true); }

void sizes_set_auto(bool on) {
    db_set_bool("sizes.auto", on);
    AcquireSRWLockExclusive(&S.lock);
    S.auto_on = on;
    ReleaseSRWLockExclusive(&S.lock);
    bump();
    if (S.wake) S.wake();
}

uint64_t sizes_revision(void) { return (uint64_t)S.revision; }

int sizes_pending(void) {
    AcquireSRWLockShared(&S.lock);
    int n = S.queued;
    for (int i = 0; i < S.count; i++) if (S.e[i]->running) n++;
    ReleaseSRWLockShared(&S.lock);
    return n;
}

static SizeInfo info_of(const Entry *e) {
    SizeInfo s = { 0 };
    s.auto_off = !S.auto_on;
    if (!e) {
        s.state = SIZE_NONE;
        s.why = S.auto_on ? SIZE_WHY_NONE : SIZE_WHY_AUTO_OFF;
        return s;
    }
    bool busy = e->queued || e->running;
    bool automatic = S.auto_on && !e->on_demand;
    if (e->link) { s.state = SIZE_NONE; return s; }
    if (e->has_total) {
        if (e->stale && !automatic && !busy) { s.state = SIZE_NONE; s.why = SIZE_WHY_CHANGED; return s; }
        s.state = e->complete ? SIZE_COMPLETE : SIZE_PARTIAL;
        s.has_total = true;
        s.cached = e->cached;
        s.recalculating = busy || (automatic && (e->stale || !e->verified));
        s.bytes = e->bytes;
        s.files = e->files;
        s.folders = e->folders;
        s.skipped = e->skipped;
        s.duration_ms = e->duration_ms;
        return s;
    }
    if (busy) { s.state = SIZE_CALCULATING; return s; }
    if (e->fail) { s.state = SIZE_UNAVAILABLE; s.why = e->fail; return s; }
    if (e->on_demand) { s.state = SIZE_NONE; s.why = SIZE_WHY_ON_DEMAND; return s; }
    if (!S.auto_on) { s.state = SIZE_NONE; s.why = SIZE_WHY_AUTO_OFF; return s; }
    s.state = SIZE_CALCULATING;
    return s;
}

SizeInfo sizes_get(uint32_t volume, uint64_t id) {
    AcquireSRWLockShared(&S.lock);
    SizeInfo s = info_of(find_key(volume, id));
    ReleaseSRWLockShared(&S.lock);
    return s;
}

bool sizes_get_path(const wchar_t *path, SizeInfo *out) {
    wchar_t *n = norm_of(path);
    if (!n) return false;
    AcquireSRWLockShared(&S.lock);
    Entry *e = find_norm(n);
    if (e) *out = info_of(e);
    ReleaseSRWLockShared(&S.lock);
    free(n);
    return e != NULL;
}

static Entry *entry_for(uint32_t volume, uint64_t id, const wchar_t *path) {
    Entry *e = find_key(volume, id);
    if (!e) return add_entry(volume, id, path);
    if (set_path(e, path) && e->has_total) post_row(e, 3);
    return e;
}

void sizes_want(uint32_t volume, uint64_t id, const wchar_t *path, SizePlace place) {
    if (!S.loaded || !path || !*path) return;
    uint64_t now = now_ms();
    AcquireSRWLockExclusive(&S.lock);
    Entry *e = entry_for(volume, id, path);
    if (e) {
        e->wanted_at = (LONG64)now;
        e->on_demand = place == SIZE_PLACE_ON_DEMAND;
        if (S.auto_on && !e->on_demand && !e->link && !e->fail && !e->queued && !e->running) {
            if (!e->has_total) enqueue(e, PRIO_MISSING, false);
            else if (e->stale) {
                uint64_t again = e->duration_ms * 10ull;
                if (again < MIN_AGAIN_MS) again = MIN_AGAIN_MS;
                if (now - e->last_change >= QUIET_MS && now - e->last_end >= again) enqueue(e, PRIO_STALE, false);
            } else if (!e->verified && !e->last_end) enqueue(e, PRIO_UNVERIFIED, false);
        }
    }
    ReleaseSRWLockExclusive(&S.lock);
}

void sizes_calculate(uint32_t volume, uint64_t id, const wchar_t *path) {
    if (!S.loaded || !path || !*path) return;
    AcquireSRWLockExclusive(&S.lock);
    Entry *e = entry_for(volume, id, path);
    if (e) {
        e->wanted_at = (LONG64)now_ms();
        e->fail = SIZE_WHY_NONE;
        e->link = false;
        enqueue(e, PRIO_FORCED, true);
    }
    ReleaseSRWLockExclusive(&S.lock);
    bump();
    if (S.wake) S.wake();
}

/* Comparison key for distinct roots: separators sort before every other character, so a folder's children
 * follow it directly. */
typedef struct Root { wchar_t *norm; int index; } Root;
static int root_cmp(const void *a, const void *b) {
    const Root *x = a, *y = b;
    const wchar_t *p = x->norm, *q = y->norm;
    for (;; p++, q++) {
        wchar_t c = *p == L'\\' ? 1 : *p, d = *q == L'\\' ? 1 : *q;
        if (c != d) return c < d ? -1 : 1;
        if (!c) break;
    }
    return x->index - y->index;
}

int sizes_distinct_roots(const wchar_t *const *paths, int n, bool *keep) {
    if (n <= 0) return 0;
    Root *r = malloc(sizeof *r * (size_t)n);
    if (!r) { for (int i = 0; i < n; i++) keep[i] = true; return n; }
    for (int i = 0; i < n; i++) { r[i].norm = norm_of(paths[i]); r[i].index = i; keep[i] = false; }
    qsort(r, (size_t)n, sizeof *r, root_cmp);
    int kept = 0;
    const wchar_t *last = NULL;
    for (int i = 0; i < n; i++) {
        if (!r[i].norm) { keep[r[i].index] = true; kept++; continue; }
        if (last && norm_inside(last, r[i].norm, true)) continue;
        keep[r[i].index] = true;
        kept++;
        last = r[i].norm;
    }
    for (int i = 0; i < n; i++) free(r[i].norm);
    free(r);
    return kept;
}

/* ---- text (docs/notes/m5-wording.md, "Folder sizes at a glance") ---- */

static void fmt_count(char *out, int cap, uint64_t v) {
    char raw[32];
    int n = snprintf(raw, sizeof raw, "%llu", (unsigned long long)v), o = 0;
    for (int i = 0; i < n && o < cap - 1; i++) {
        if (i && (n - i) % 3 == 0 && o < cap - 2) out[o++] = ',';
        out[o++] = raw[i];
    }
    out[o] = 0;
}

static void fmt_duration(char *out, int cap, uint32_t ms) {
    snprintf(out, (size_t)cap, "%.1f s", ms / 1000.0);
}

static const char *skipped_word(uint64_t n) { return n == 1 ? "folder" : "folders"; }

void sizes_cell_text(const SizeInfo *s, char *out, int cap) {
    char size[32];
    out[0] = 0;
    switch (s->state) {
    case SIZE_NONE: break;
    case SIZE_CALCULATING: snprintf(out, (size_t)cap, "Calculating\xE2\x80\xA6"); break;
    case SIZE_COMPLETE: fmt_size(out, cap, s->bytes); break;
    case SIZE_PARTIAL:
        fmt_size(size, sizeof size, s->bytes);
        snprintf(out, (size_t)cap, "At least %s (%llu %s skipped)", size, (unsigned long long)s->skipped,
                 skipped_word(s->skipped));
        break;
    case SIZE_UNAVAILABLE: snprintf(out, (size_t)cap, "Unavailable"); break;
    }
}

void sizes_spoken_text(const SizeInfo *s, char *out, int cap) {
    char size[32];
    switch (s->state) {
    case SIZE_NONE: snprintf(out, (size_t)cap, "size not calculated"); break;
    case SIZE_CALCULATING: snprintf(out, (size_t)cap, "calculating size"); break;
    case SIZE_COMPLETE:
        fmt_size(size, sizeof size, s->bytes);
        snprintf(out, (size_t)cap, "size %s%s", size, s->recalculating ? ", recalculating" : "");
        break;
    case SIZE_PARTIAL:
        fmt_size(size, sizeof size, s->bytes);
        snprintf(out, (size_t)cap, "at least %s, %llu %s skipped", size, (unsigned long long)s->skipped,
                 skipped_word(s->skipped));
        break;
    case SIZE_UNAVAILABLE: snprintf(out, (size_t)cap, "size unavailable"); break;
    }
}

static const char *reason_of(SizeWhy why) {
    switch (why) {
    case SIZE_WHY_AUTO_OFF: return "Automatic size calculation is off. Choose Calculate now to measure this folder.";
    case SIZE_WHY_ON_DEMAND:
        return "This location is calculated only when you ask. Choose Calculate now to measure this folder.";
    case SIZE_WHY_CHANGED:
        return "This folder changed since its size was calculated. Choose Calculate now or Recalculate.";
    case SIZE_WHY_DENIED: return "You don't have permission to read this folder. Ask for access, then choose Calculate now.";
    case SIZE_WHY_OFFLINE: return "This location is offline or disconnected. Reconnect it, then choose Calculate now.";
    case SIZE_WHY_GONE: return "This folder is no longer available. Refresh the folder to see what is there now.";
    default: return "";
    }
}

void sizes_tooltip_text(const char *folder, const SizeInfo *s, char *out, int cap) {
    char size[32], bytes[32], files[32], folders[32], skipped[32], took[32];
    if (!s->has_total) {
        const char *head = s->state == SIZE_UNAVAILABLE ? "Size unavailable"
                         : s->state == SIZE_CALCULATING ? "Calculating\xE2\x80\xA6" : "Size not calculated";
        const char *reason = reason_of(s->why);
        snprintf(out, (size_t)cap, "%s\n%s%s%s", folder, head, *reason ? "\n" : "", reason);
        return;
    }
    fmt_size(size, sizeof size, s->bytes);
    fmt_count(bytes, sizeof bytes, s->bytes);
    fmt_count(files, sizeof files, s->files);
    fmt_count(folders, sizeof folders, s->folders);
    fmt_count(skipped, sizeof skipped, s->skipped);
    fmt_duration(took, sizeof took, s->duration_ms);
    const char *state = s->recalculating ? "Recalculating\xE2\x80\xA6"
                      : s->cached ? "Cached result. Choose Recalculate to update it." : "Calculated just now.";
    const char *off = s->auto_off ? "\nAutomatic size calculation is off." : "";
    if (s->state == SIZE_PARTIAL)
        snprintf(out, (size_t)cap,
                 "%s\nAt least %s\nExact bytes counted: %s bytes\n%s %s, %s %s\n%s %s skipped\nCalculation time: %s\n"
                 "%s%s\nIncludes every folder that could be read. Skipped folders and junction or symlink folders "
                 "aren't included.",
                 folder, size, bytes, files, s->files == 1 ? "file" : "files", folders,
                 s->folders == 1 ? "folder" : "folders", skipped, skipped_word(s->skipped), took, state, off);
    else
        snprintf(out, (size_t)cap,
                 "%s\n%s\nExact size: %s bytes\n%s %s, %s %s\nCalculation time: %s\n%s%s\nCounts every listed file "
                 "inside; a file with several hard links counts once for each name. Junction and symlink folders "
                 "aren't followed or counted.",
                 folder, size, bytes, files, s->files == 1 ? "file" : "files", folders,
                 s->folders == 1 ? "folder" : "folders", took, state, off);
}
