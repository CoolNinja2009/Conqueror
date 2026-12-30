/* sizes.c: folder sizes at a glance (Milestone 5). See sizes.h and docs/plans/m5-folder-sizes.md.
 *
 * One lock (S.lock) protects the entries, the two hash tables, the queue and the watch list. No code holds the
 * lock during a scan, a database call, a system call that can wait, or the wake callback. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sizes.h"
#include "dirsize.h"
#include "db.h"
#include "ops.h"
#include "util.h"
#include "words.h"
#include "plat/plat.h"
#include "plat/plat_watch.h"

#define MAX_ENTRIES   20000      /* rows kept in the database */
#define MAX_QUEUE     256
#define MAX_WATCH     32
#define WORKERS       2
#define DROP_WAIT_MS  2000       /* an automatic request not wanted for this long is removed before it starts */
#define DROP_RUN_MS   3000       /* an automatic scan not wanted for this long is cancelled */
#define QUIET_MS      2000       /* a stale folder is scanned again only after this long without a change */
#define MIN_AGAIN_MS  5000
#define AGAIN_TIMES   40         /* an automatic total rests this many times as long as its scan took, so big folders are not read again and again */
#define MAX_AGAIN_MS  3600000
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
    bool unwatched_during;      /* the watch ended during the scan: a later change is not seen */
    Prio prio;
    PlatAtomic cancel;
    PlatAtomic64 wanted_at;     /* now_ms() of the last sizes_want */
    uint64_t last_change, last_end;
    uint64_t began, resumed;    /* the scan that runs: its start, and the end of its last rest */
} Entry;

typedef struct Watch {
    wchar_t *dir, *norm;
    int refs;
    bool closing;
    PlatWatch *pw;              /* NULL: not started yet, or failed */
    bool failed;                /* could not be watched: not tried again */
} Watch;

static struct {
    bool loaded;
    PlatLock lock;
    PlatCond work;
    Entry **e;
    int count, cap;
    int *by_key, *by_norm;      /* open addressing, -1 = free; size is a power of two */
    int hcap;
    int queue[MAX_QUEUE];
    int queued;
    PlatAtomic64 revision;
    bool stopping;
    bool auto_on;
    void (*wake)(void);
    PlatThread *workers[WORKERS];
    PlatThread *watcher;
    PlatEvent *control;
    uint64_t due;               /* the watcher wakes the UI at this time: a total on the screen can be calculated again. 0: none */
    Watch watch[MAX_WATCH];
} S = { .lock = PLAT_LOCK_INIT, .work = PLAT_COND_INIT };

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
        plat_path_fold(r, (int)wcslen(r));
        size_t k = wcslen(r);
        while (k > 0 && plat_is_sep(r[k - 1])) r[--k] = 0;
        return r;
    }
    if (!wcsncmp(p, L"\\\\?\\", 4)) p += 4;
    wchar_t *r = _wcsdup(p);
    if (!r) return NULL;
    for (wchar_t *c = r; *c; c++) if (*c == L'/') *c = PLAT_SEP;
    plat_path_fold(r, (int)wcslen(r));
    size_t k = wcslen(r);
    while (k > 0 && r[k - 1] == PLAT_SEP) r[--k] = 0;
    return r;
}

/* Whether path (normalized) is inside dir (normalized), or the same when same_too. */
static bool norm_inside(const wchar_t *dir, const wchar_t *path, bool same_too) {
    size_t n = wcslen(dir);
    if (wcsncmp(dir, path, n)) return false;
    return path[n] == PLAT_SEP || (same_too && path[n] == 0);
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
    e->fail = SIZE_WHY_NONE;    /* the result was about the old path */
    e->link = false;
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
    int64_t wall = db_now();
    uint64_t now = now_ms();
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT volume, folder_id, path, bytes, files, folders, skipped, duration_ms, stale, calculated_at "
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
        int64_t age = wall - sqlite3_column_int64(st, 9);
        e->last_end = now - (uint64_t)(age < 0 ? MAX_AGAIN_MS : age);   /* can be before the start of the PC: only differences count */
        e->cached = true;
    }
    sqlite3_finalize(st);
    return true;
}

/* ---- queue ---- */

static void bump(void) {
    plat_atomic_inc64(&S.revision);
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
    plat_cond_wake(&S.work);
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

/* With the lock held: an automatic total that is not sure (stale or not verified) can be calculated again now. */
static uint64_t rest_left(const Entry *e, uint64_t now) {
    uint64_t rest = (uint64_t)e->duration_ms * AGAIN_TIMES;
    if (rest < MIN_AGAIN_MS) rest = MIN_AGAIN_MS;
    if (rest > MAX_AGAIN_MS) rest = MAX_AGAIN_MS;
    uint64_t gone = now - e->last_end;
    return gone < rest ? rest - gone : 0;
}
static bool rested(const Entry *e, uint64_t now) { return !rest_left(e, now); }

/* ---- workers ---- */

static void progress(const DirSize *d, void *ctx) {
    (void)d;
    Entry *e = ctx;
    if (e->forced) return;
    uint64_t now = now_ms();
    uint64_t idle = now - (uint64_t)e->wanted_at;
    if (idle > DROP_RUN_MS) plat_atomic_set(&e->cancel, 1);
    else if (idle > DROP_RUN_MS / 3 && S.wake) {
        /* Wake the UI: a frame that still shows the folder calls sizes_want again. Not more than once a second. */
        static volatile uint64_t last_wake;
        if (now - last_wake >= 1000) { last_wake = now; S.wake(); }
    }
    uint32_t rest = dirsize_rest(now - e->began, now - e->resumed, 4);
    if (rest && !plat_atomic_get(&e->cancel)) plat_sleep(rest);
    e->resumed = now_ms();
}

static SizeWhy why_of_error(uint32_t err) {
    switch (err) {
    case PLAT_ERR_ACCESS_DENIED: return SIZE_WHY_DENIED;
    case PLAT_ERR_FILE_NOT_FOUND: case PLAT_ERR_PATH_NOT_FOUND: case PLAT_ERR_INVALID_NAME: case PLAT_ERR_DIRECTORY:
        return SIZE_WHY_GONE;
    default: return SIZE_WHY_OFFLINE;   /* not ready, bad net path, network name deleted, device removed */
    }
}

/* The root of a path is there (the drive or the share answers). No call waits long for a local drive. */
static bool root_present(const wchar_t *path) {
    wchar_t root[PLAT_PATH_MAX];
    const wchar_t *p = path;
    if (!wcsncmp(p, L"\\\\?\\", 4) && wcsncmp(p, L"\\\\?\\UNC\\", 8)) p += 4;
    return !plat_drive_root(p, root, PLAT_PATH_MAX) || plat_attrs(root) != PLAT_ATTR_INVALID;
}

/* True when the folder leads to another name (junction, link). A OneDrive folder has the reparse attribute too,
 * but it holds its own files and is counted. */
static bool root_is_link(const wchar_t *path) {
    wchar_t *api = malloc(32768 * sizeof *api);
    if (!api) return true;
    path_for_api(api, 32768, path);
    PlatFileInfo fi;
    bool link = !plat_path_info(api, true, &fi) || plat_reparse_is_name_surrogate(fi.reparse_tag);
    free(api);
    return link;
}

static unsigned worker(void *arg) {
    (void)arg;
    for (;;) {
        plat_lock(&S.lock);
        Entry *e = NULL;
        while (!S.stopping && !(e = dequeue())) plat_cond_wait(&S.work, &S.lock, 1000);
        if (S.stopping) { plat_unlock(&S.lock); return 0; }
        e->running = true;
        e->changed_during = e->unwatched_during = false;
        plat_atomic_set(&e->cancel, 0);
        bool forced = e->forced;
        wchar_t *path = _wcsdup(e->path);
        uint32_t volume = e->volume;
        uint64_t id = e->id;
        plat_unlock(&S.lock);
        bump();
        if (S.wake) S.wake();

        DirSize d = { 0 };
        DirSizeStatus st = DIRSIZE_NOT_FOUND;
        SizeWhy fail = SIZE_WHY_NONE;
        bool link = false, persist = false;
        uint64_t t0 = now_ms();
        e->began = e->resumed = t0;
        if (!forced) plat_thread_priority(NULL, PLAT_PRIORITY_BACKGROUND_BEGIN);
        OpsId oid;
        uint32_t attrs = path ? plat_attrs(path) : PLAT_ATTR_INVALID;
        if (!path) fail = SIZE_WHY_GONE;
        else if (attrs == PLAT_ATTR_INVALID) {
            uint32_t err = plat_last_error();
            fail = root_present(path) ? why_of_error(err) : SIZE_WHY_OFFLINE;
        } else if (!(attrs & PLAT_ATTR_DIRECTORY)) fail = SIZE_WHY_GONE;
        else if ((attrs & PLAT_ATTR_REPARSE_POINT) && root_is_link(path)) link = true;
        else {
            persist = ops_identity(path, &oid) && (uint32_t)oid.volume == volume && oid.file == id;
            st = dirsize_scan(path, &e->cancel, progress, e, &d);
            switch (st) {
            case DIRSIZE_OK:
                /* Skipped folders can mean that the drive went away during the scan. */
                if (d.skipped && (!root_present(path) || plat_attrs(path) == PLAT_ATTR_INVALID))
                    fail = SIZE_WHY_OFFLINE;
                break;
            case DIRSIZE_CANCELLED: break;
            case DIRSIZE_DENIED: fail = SIZE_WHY_DENIED; break;
            case DIRSIZE_NOT_FOUND: case DIRSIZE_NOT_A_FOLDER:
                fail = root_present(path) ? SIZE_WHY_GONE : SIZE_WHY_OFFLINE;
                break;
            }
        }
        if (!forced) plat_thread_priority(NULL, PLAT_PRIORITY_BACKGROUND_END);
        uint64_t took = now_ms() - t0;

        plat_lock(&S.lock);
        bool moved = path && wcscmp(path, e->path) != 0;    /* renamed during the scan: a missing old path says nothing about the folder */
        e->running = false;
        e->forced = false;
        e->last_end = now_ms();
        if ((st == DIRSIZE_CANCELLED && !fail) || (moved && (link || fail || d.skipped))) {
            /* nothing is stored */
        } else if (link) {
            e->link = true;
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
            e->verified = !e->unwatched_during;
            e->stale = e->changed_during;
            if (persist) {
                post_row(e, 0);
                if (e->stale) post_row(e, 1);
            }
        }
        plat_unlock(&S.lock);
        free(path);
        bump();
        if (S.wake) S.wake();
    }
}

/* ---- invalidation ---- */

/* With the lock held. True: the window shows something different now. A folder in which a program writes all the time gives this once
 * for each calculation, not for each write, so the window does not draw all the time. */
static bool mark_stale(Entry *e, uint64_t now) {
    e->last_change = now;
    if (e->running) e->changed_during = true;
    if (e->has_total && !e->stale) {
        e->stale = true;
        post_row(e, 1);
        return true;
    }
    return false;
}

/* With the lock held: the entry at norm and the entries of all its ancestors. Gives the number of those that changed for the window. */
static int stale_up(const wchar_t *norm, uint64_t now) {
    int n = 0;
    wchar_t *p = _wcsdup(norm);
    if (!p) return 0;
    for (;;) {
        Entry *e = find_norm(p);
        if (e && mark_stale(e, now)) n++;
        wchar_t *cut = wcsrchr(p, PLAT_SEP);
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
    plat_lock(&S.lock);
    int k = stale_up(n, now_ms());
    plat_unlock(&S.lock);
    free(n);
    if (k) { bump(); if (S.wake) S.wake(); }
}

/* ---- watcher ---- */

static void watch_close(Watch *w) {
    plat_watch_close(w->pw);
    free(w->dir);
    free(w->norm);
    memset(w, 0, sizeof *w);
}

/* With the lock held: the records of one completed read. overflow: the list of changes was lost. True: the window shows something different. */
static bool watch_records(Watch *w, bool overflow) {
    uint64_t now = now_ms();
    int n = 0;
    if (overflow) {
        /* The buffer overflowed: anything below the folder can have changed. */
        for (int i = 0; i < S.count; i++)
            if (norm_inside(w->norm, S.e[i]->norm, false)) n += mark_stale(S.e[i], now);
        return n + stale_up(w->norm, now) > 0;
    }
    size_t pos = 0;
    const wchar_t *name;
    int len;
    while (plat_watch_item(w->pw, &pos, &name, &len)) {
        size_t dn = wcslen(w->norm);
        wchar_t *full = malloc((dn + (size_t)len + 2) * sizeof *full);
        if (full) {
            memcpy(full, w->norm, dn * sizeof *full);
            full[dn] = PLAT_SEP;
            memcpy(full + dn + 1, name, (size_t)len * sizeof *full);
            full[dn + 1 + (size_t)len] = 0;
            plat_path_fold(full + dn + 1, len);
            /* The parent of the item that changed, and every folder above it. */
            wchar_t *cut = wcsrchr(full, PLAT_SEP);
            if (cut) *cut = 0;
            n += stale_up(full, now);
            free(full);
        }
    }
    return n > 0;
}

static unsigned watcher(void *arg) {
    (void)arg;
    for (;;) {
        void *ev[MAX_WATCH + 1];
        int slot[MAX_WATCH + 1], n = 0;
        plat_lock(&S.lock);
        if (S.stopping) {
            for (int i = 0; i < MAX_WATCH; i++) if (S.watch[i].dir) watch_close(&S.watch[i]);
            plat_unlock(&S.lock);
            return 0;
        }
        for (int i = 0; i < MAX_WATCH; i++) {
            Watch *w = &S.watch[i];
            if (!w->dir) continue;
            if (w->closing) { watch_close(w); continue; }
            if (!w->pw && !w->failed) {
                wchar_t api[32768];
                path_for_api(api, countof(api), w->dir);
                w->pw = plat_watch_items_start(api, true, PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME |
                                                          PLAT_WATCH_SIZE | PLAT_WATCH_WRITE, WATCH_BUF);
                /* Not watched: the totals below it stay not verified. */
                if (!w->pw) w->failed = true;
            }
            if (!w->pw) continue;
            ev[n] = w->pw;
            slot[n++] = i;
        }
        ev[n] = S.control;
        uint64_t now = now_ms();
        bool due = S.due && now >= S.due;
        if (due) S.due = 0;
        uint32_t wait = S.due ? (uint32_t)(S.due - now) : PLAT_FOREVER;
        plat_unlock(&S.lock);
        if (due) { bump(); if (S.wake) S.wake(); }          /* a frame that shows the folder calls sizes_want */

        int r = plat_wait_any(ev, n + 1, wait);
        if (r == PLAT_WAIT_TIMEOUT) continue;
        if (r == n) continue;                                 /* control: the list changed or stopping */
        if (r < 0) { plat_sleep(50); continue; }
        plat_lock(&S.lock);
        Watch *w = &S.watch[slot[r]];
        bool changed = false;
        if (w->dir && !w->closing && w->pw) {
            PlatWatchResult res = plat_watch_result(w->pw);
            if (res != PLAT_WATCH_FAILED) changed = watch_records(w, res == PLAT_WATCH_OVERFLOW);
            if (!plat_watch_next(w->pw)) {
                /* The folder went away or the drive was removed. */
                plat_watch_close(w->pw);
                w->pw = NULL;
                w->failed = true;
                stale_up(w->norm, now_ms());
                for (int k = 0; k < S.count; k++)
                    if (norm_inside(w->norm, S.e[k]->norm, false)) S.e[k]->verified = false, S.e[k]->unwatched_during = true;
                changed = true;
            }
        }
        plat_unlock(&S.lock);
        if (changed) { bump(); if (S.wake) S.wake(); }
    }
}

void sizes_watch(const wchar_t *dir) {
    if (!S.loaded || !dir || sizes_place(dir) != SIZE_PLACE_LOCAL) return;
    wchar_t *n = norm_of(dir);
    if (!n) return;
    plat_lock(&S.lock);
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
    plat_unlock(&S.lock);
    free(n);
    if (free_slot >= 0) plat_event_set(S.control);
}

void sizes_unwatch(const wchar_t *dir) {
    if (!S.loaded || !dir) return;
    wchar_t *n = norm_of(dir);
    if (!n) return;
    bool signal = false;
    plat_lock(&S.lock);
    for (int i = 0; i < MAX_WATCH; i++) {
        Watch *w = &S.watch[i];
        if (!w->dir || w->closing || wcscmp(w->norm, n)) continue;
        if (--w->refs > 0) break;
        w->closing = true;
        signal = true;
        /* Changes below it can be missed from now on. */
        for (int k = 0; k < S.count; k++)
            if (norm_inside(n, S.e[k]->norm, false)) S.e[k]->verified = false, S.e[k]->unwatched_during = true;
        break;
    }
    plat_unlock(&S.lock);
    free(n);
    if (signal) plat_event_set(S.control);
}

/* ---- places ---- */

typedef struct Place { wchar_t *norm; SizePlace place; } Place;
static struct { Place *p; int count, cap; wchar_t **sync; int nsync; bool sync_read; } P;

#define SYNC_ROOTS L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\SyncRootManager"

/* One value of a sync root's UserSyncRoots key: the folder of the sync root. */
static bool sync_root_value(const wchar_t *name, const wchar_t *data, void *user) {
    (void)name;
    (void)user;
    wchar_t **a = realloc(P.sync, sizeof *a * (size_t)(P.nsync + 1));
    if (!a) return false;
    P.sync = a;
    if ((P.sync[P.nsync] = norm_of(data))) P.nsync++;
    return true;
}

static bool sync_root_key(const wchar_t *name, void *user) {
    (void)user;
    wchar_t sub[700];
    _snwprintf(sub, countof(sub), L"%ls\\%ls\\UserSyncRoots", SYNC_ROOTS, name);
    sub[countof(sub) - 1] = 0;
    plat_reg_values(PLAT_REG_MACHINE, sub, sync_root_value, NULL);
    return true;
}

static void read_sync_roots(void) {
    P.sync_read = true;
    plat_reg_subkeys(PLAT_REG_MACHINE, SYNC_ROOTS, sync_root_key, NULL);
}

SizePlace sizes_place(const wchar_t *dir) {
    if (!dir || !*dir) return SIZE_PLACE_ON_DEMAND;
    wchar_t *n = norm_of(dir);
    if (!n) return SIZE_PLACE_ON_DEMAND;
    plat_lock(&S.lock);
    for (int i = 0; i < P.count; i++)
        if (!wcscmp(P.p[i].norm, n)) { SizePlace r = P.p[i].place; plat_unlock(&S.lock); free(n); return r; }
    plat_unlock(&S.lock);

    SizePlace place = SIZE_PLACE_ON_DEMAND;
    wchar_t root[PLAT_PATH_MAX];
    if (plat_drive_root(dir, root, PLAT_PATH_MAX)) {
        PlatDriveType type = plat_drive_type(root);
        if (type == PLAT_DRIVE_NONE) { free(n); return place; }     /* the drive is away now: ask again when it is back */
        if (type == PLAT_DRIVE_FIXED) place = SIZE_PLACE_LOCAL;
        if (place == SIZE_PLACE_LOCAL) {
            plat_lock(&S.lock);
            if (!P.sync_read) read_sync_roots();
            for (int i = 0; i < P.nsync; i++)
                if (norm_inside(P.sync[i], n, true)) { place = SIZE_PLACE_ON_DEMAND; break; }
            plat_unlock(&S.lock);
        }
    }
    plat_lock(&S.lock);
    if (P.count == P.cap) {
        int cap = P.cap ? P.cap * 2 : 64;
        Place *a = realloc(P.p, sizeof *a * (size_t)cap);
        if (a) { P.p = a; P.cap = cap; }
    }
    if (P.count < P.cap && P.count < 4096) { P.p[P.count].norm = n; P.p[P.count++].place = place; n = NULL; }
    plat_unlock(&S.lock);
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
    S.control = plat_event_new(false, false);
    for (int i = 0; i < WORKERS; i++) S.workers[i] = plat_thread_start(worker, NULL);
    S.watcher = plat_thread_start(watcher, NULL);
    S.loaded = true;
    bump();
}

void sizes_free(void) {
    if (!S.loaded) return;
    plat_lock(&S.lock);
    S.stopping = true;
    for (int i = 0; i < S.count; i++) plat_atomic_set(&S.e[i]->cancel, 1);
    plat_unlock(&S.lock);
    plat_cond_wake_all(&S.work);
    plat_event_set(S.control);
    void *all[WORKERS + 1];
    int n = 0;
    for (int i = 0; i < WORKERS; i++) if (S.workers[i]) all[n++] = S.workers[i];
    if (S.watcher) all[n++] = S.watcher;
    bool done = plat_wait_all(all, n, 2000);
    for (int i = 0; i < n; i++) plat_thread_free(all[i]);
    memset(S.workers, 0, sizeof S.workers);
    S.watcher = NULL;
    S.loaded = false;
    if (!done) return;   /* a thread is still in a slow call: keep the shared state; the process exits now */
    plat_event_free(S.control);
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
    plat_lock(&S.lock);
    S.auto_on = on;
    plat_unlock(&S.lock);
    bump();
    if (S.wake) S.wake();
}

uint64_t sizes_revision(void) { return (uint64_t)S.revision; }

int sizes_pending(void) {
    plat_lock_shared(&S.lock);
    int n = S.queued;
    for (int i = 0; i < S.count; i++) if (S.e[i]->running) n++;
    plat_unlock_shared(&S.lock);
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
        bool unsure = e->stale || !e->verified;
        bool soon = (uint64_t)e->duration_ms * AGAIN_TIMES <= MIN_AGAIN_MS || rested(e, now_ms());   /* a small folder waits some seconds only */
        s.recalculating = busy || (automatic && unsure && soon);
        /* A total that rests is not from just now. A place that is calculated on demand has no watch. */
        s.cached = e->cached || unsure || (e->on_demand && now_ms() - e->last_end > 60000);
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
    plat_lock_shared(&S.lock);
    SizeInfo s = info_of(find_key(volume, id));
    plat_unlock_shared(&S.lock);
    return s;
}

bool sizes_get_path(const wchar_t *path, SizeInfo *out) {
    wchar_t *n = norm_of(path);
    if (!n) return false;
    plat_lock_shared(&S.lock);
    Entry *e = find_norm(n);
    if (e) *out = info_of(e);
    plat_unlock_shared(&S.lock);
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
    bool sooner = false;
    plat_lock(&S.lock);
    Entry *e = entry_for(volume, id, path);
    if (e) {
        e->wanted_at = (int64_t)now;
        e->on_demand = place == SIZE_PLACE_ON_DEMAND;
        if (S.auto_on && !e->on_demand && !e->link && !e->fail && !e->queued && !e->running) {
            if (!e->has_total) enqueue(e, PRIO_MISSING, false);
            else if (e->stale) {
                if (now - e->last_change >= QUIET_MS && rested(e, now)) enqueue(e, PRIO_STALE, false);
            } else if (!e->verified && rested(e, now)) enqueue(e, PRIO_UNVERIFIED, false);
            if (!e->queued && e->has_total && (e->stale || !e->verified)) {
                uint64_t left = rest_left(e, now), quiet = e->stale ? now - e->last_change : QUIET_MS;
                if (quiet < QUIET_MS && QUIET_MS - quiet > left) left = QUIET_MS - quiet;
                if (left && (!S.due || now + left < S.due)) { S.due = now + left + 10; sooner = true; }
            }
        }
    }
    plat_unlock(&S.lock);
    if (sooner) plat_event_set(S.control);
}

void sizes_calculate(uint32_t volume, uint64_t id, const wchar_t *path) {
    if (!S.loaded || !path || !*path) return;
    plat_lock(&S.lock);
    Entry *e = entry_for(volume, id, path);
    if (e) {
        e->wanted_at = (int64_t)now_ms();
        e->fail = SIZE_WHY_NONE;
        e->link = false;
        enqueue(e, PRIO_FORCED, true);
    }
    plat_unlock(&S.lock);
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
        wchar_t c = *p == PLAT_SEP ? 1 : *p, d = *q == PLAT_SEP ? 1 : *q;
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
        return "Sizes here are calculated only when you ask. Choose Calculate now to measure this folder.";
    case SIZE_WHY_CHANGED:
        return "This folder changed since its size was calculated. Choose Calculate now or Recalculate.";
    case SIZE_WHY_DENIED: return "You don't have permission to read this folder. Ask for access, then choose Calculate now.";
    case SIZE_WHY_OFFLINE: return "This location is offline or disconnected. Reconnect it, then choose Calculate now.";
    case SIZE_WHY_GONE: return "This folder is no longer available. Refresh to see what's there.";
    default: return "";
    }
}

void sizes_holds_text(const SizeInfo *s, char *out, int cap) {
    char files[32], folders[32];
    fmt_count(files, sizeof files, s->files);
    fmt_count(folders, sizeof folders, s->folders);
    int k = snprintf(out, (size_t)cap, "%s %s", files, s->files == 1 ? "file" : "files");
    if (s->folders && k > 0 && k < cap) snprintf(out + k, (size_t)(cap - k), ", %s %s", folders, s->folders == 1 ? "folder" : "folders");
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
                 "inside. A file with several hard links counts once for each name. " W_LINK_FOLDERS " "
                 "aren't followed or counted.",
                 folder, size, bytes, files, s->files == 1 ? "file" : "files", folders,
                 s->folders == 1 ? "folder" : "folders", took, state, off);
}
