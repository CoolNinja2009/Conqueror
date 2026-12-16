/* media.c: video durations (media.h). Known durations live in an array found through a small hash map of the
 * lower-cased path; requests wait in a stack, newest on top, for one reader thread. A reader that hangs in a
 * property handler is left behind: a generation number tells it, when it returns, that its answer is no longer
 * wanted, and a new reader takes the queue. */
#define COBJMACROS
#include <windows.h>
#include <objbase.h>
#include <propidl.h>
#include <propsys.h>
#include <shobjidl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "media.h"
#include "util.h"

#define PATH_CAP 1024
#define MAX_STUCK 4   /* readers left hanging before reading stops for this run */
#define CLOUD_ATTRS (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)

/* System.Media.Duration: {64440490-4C8B-11D1-8B70-080036B11A03}, 3; 100 ns units */
static const PROPERTYKEY key_duration = { { 0x64440490, 0x4C8B, 0x11D1, { 0x8B, 0x70, 0x08, 0x00, 0x36, 0xB1, 0x1A, 0x03 } }, 3 };

typedef struct Known {
    wchar_t *norm;              /* lower-cased path */
    uint64_t hash, size, mtime;
    int64_t ms;                 /* -1: none */
} Known;

typedef struct Req {
    wchar_t *path, *norm;
    uint64_t hash, size, mtime;
    bool online;
    uint32_t asked;             /* the frame it was last asked for in */
} Req;

static struct {
    SRWLOCK lock;
    CONDITION_VARIABLE cond;
    Known *known;
    int count, cap;
    int *map;                   /* open addressing into known, -1 empty */
    int map_cap;
    Req queue[MEDIA_QUEUE];     /* newest last */
    int queued;
    uint32_t frame;
    HANDLE thread;
    uint32_t gen;               /* the current reader's; an older one's answer is dropped */
    bool reading, quit, gave_up;
    Req busy;                   /* what the reader has now (valid while reading) */
    uint64_t busy_since;
    uint64_t cache_epoch;
    uint64_t busy_epoch;
    int stuck;
    void (*wake)(void);
} M = { .lock = SRWLOCK_INIT, .cond = CONDITION_VARIABLE_INIT };

/* ---- keys and the map ---- */

/* Lower-cased, backslashes, into out. False if too long. */
static bool norm_into(wchar_t *out, const wchar_t *p) {
    size_t n = wcslen(p);
    if (n == 0 || n >= PATH_CAP) return false;
    for (size_t i = 0; i < n; i++) out[i] = p[i] == L'/' ? L'\\' : p[i];
    out[n] = 0;
    CharLowerBuffW(out, (DWORD)n);
    return true;
}

static uint64_t hash_w(const wchar_t *s) {
    uint64_t h = 1469598103934665603ull;
    for (; *s; s++) h = (h ^ (uint16_t)*s) * 1099511628211ull;
    return h;
}

static void map_put(int i) {
    int m = M.map_cap - 1;
    for (int at = (int)(M.known[i].hash & (uint64_t)m);; at = (at + 1) & m)
        if (M.map[at] < 0) { M.map[at] = i; return; }
}

static bool map_grow(void) {
    int cap = M.map_cap ? M.map_cap : 256;
    while (cap < (M.count + 1) * 2) cap *= 2;
    if (cap == M.map_cap) return true;
    int *a = malloc(sizeof(int) * (size_t)cap);
    if (!a) return false;
    free(M.map);
    M.map = a;
    M.map_cap = cap;
    memset(M.map, 0xff, sizeof(int) * (size_t)cap);
    for (int i = 0; i < M.count; i++) map_put(i);
    return true;
}

static int find(const wchar_t *norm, uint64_t h) {
    if (!M.map_cap) return -1;
    int m = M.map_cap - 1;
    for (int at = (int)(h & (uint64_t)m);; at = (at + 1) & m) {
        int i = M.map[at];
        if (i < 0) return -1;
        if (M.known[i].hash == h && !wcscmp(M.known[i].norm, norm)) return i;
    }
}

/* Adds or replaces; takes norm. */
static void remember(wchar_t *norm, uint64_t h, uint64_t size, uint64_t mtime, int64_t ms) {
    int i = find(norm, h);
    if (i >= 0) {
        free(norm);
        M.known[i].size = size, M.known[i].mtime = mtime, M.known[i].ms = ms;
        return;
    }
    if (M.count == M.cap) {
        int cap = M.cap ? M.cap * 2 : 256;
        Known *a = realloc(M.known, sizeof *a * (size_t)cap);
        if (!a) { free(norm); return; }
        M.known = a;
        M.cap = cap;
    }
    if (!map_grow()) { free(norm); return; }
    M.known[M.count] = (Known){ norm, h, size, mtime, ms };
    map_put(M.count++);
}

static void forget_all(void) {
    for (int i = 0; i < M.count; i++) free(M.known[i].norm);
    M.count = 0;
    if (M.map) memset(M.map, 0xff, sizeof(int) * (size_t)M.map_cap);
}

static void req_free(Req *r) {
    free(r->path);
    free(r->norm);
    r->path = r->norm = NULL;
}

/* ---- the database ---- */

typedef struct Put {
    char *norm;                 /* NULL: delete every row */
    uint64_t size, mtime;
    int64_t ms;
} Put;

static bool put_job(sqlite3 *db, void *ctx) {
    Put *p = ctx;
    if (!p->norm) return sqlite3_exec(db, "DELETE FROM media_cache", NULL, NULL, NULL) == SQLITE_OK;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO media_cache (norm_path, file_size, mtime_utc, duration_ms, "
                               "read_at) VALUES (?, ?, ?, ?, ?)", -1, &st, NULL) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, p->norm, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)p->size);
    sqlite3_bind_int64(st, 3, (sqlite3_int64)p->mtime);
    if (p->ms >= 0) sqlite3_bind_int64(st, 4, p->ms);
    else sqlite3_bind_null(st, 4);
    sqlite3_bind_int64(st, 5, db_now());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

static void put_done(void *ctx) {
    Put *p = ctx;
    free(p->norm);
    free(p);
}

static void save(const wchar_t *norm, uint64_t size, uint64_t mtime, int64_t ms) {
    Put *p = calloc(1, sizeof *p);
    if (!p) return;
    p->norm = u8_dup_w(norm);
    if (!p->norm) { free(p); return; }
    p->size = size, p->mtime = mtime, p->ms = ms;
    db_post(put_job, p, put_done);
}

static bool load_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    char sql[160];
    snprintf(sql, sizeof sql, "DELETE FROM media_cache WHERE norm_path NOT IN "
                              "(SELECT norm_path FROM media_cache ORDER BY read_at DESC LIMIT %d)", MEDIA_KEEP);
    sqlite3_exec(db, sql, NULL, NULL, NULL);
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT norm_path, file_size, mtime_utc, duration_ms FROM media_cache", -1, &st,
                           NULL) != SQLITE_OK)
        return false;
    while (sqlite3_step(st) == SQLITE_ROW) {
        const char *n = (const char *)sqlite3_column_text(st, 0);
        wchar_t *norm = n ? w_dup_u8(n) : NULL;
        if (!norm) continue;
        int64_t ms = sqlite3_column_type(st, 3) == SQLITE_NULL ? -1 : sqlite3_column_int64(st, 3);
        remember(norm, hash_w(norm), (uint64_t)sqlite3_column_int64(st, 1), (uint64_t)sqlite3_column_int64(st, 2), ms);
    }
    sqlite3_finalize(st);
    return true;
}

/* ---- reading ---- */

int64_t media_read_duration(const wchar_t *path, bool online_only) {
    IPropertyStore *ps = NULL;
    int64_t ms = -1;
    /* GPS_DEFAULT opens the file through its property handler but never a slow (offline) one; fast properties
     * only come from what the system holds without opening it */
    GETPROPERTYSTOREFLAGS f = online_only ? GPS_FASTPROPERTIESONLY : GPS_DEFAULT;
    if (SUCCEEDED(SHGetPropertyStoreFromParsingName(path, NULL, f, &IID_IPropertyStore, (void **)&ps))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(IPropertyStore_GetValue(ps, &key_duration, &v)) && v.vt == VT_UI8 && v.uhVal.QuadPart > 0)
            ms = (int64_t)(v.uhVal.QuadPart / 10000);
        PropVariantClear(&v);
        IPropertyStore_Release(ps);
    }
    return ms;
}

static DWORD WINAPI reader(void *arg) {
    uint32_t gen = (uint32_t)(uintptr_t)arg;
    HRESULT co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    AcquireSRWLockExclusive(&M.lock);
    for (;;) {
        while (!M.quit && gen == M.gen && !M.queued) SleepConditionVariableSRW(&M.cond, &M.lock, INFINITE, 0);
        if (M.quit || gen != M.gen) break;
        Req r = M.queue[--M.queued];
        if (r.asked + 1 < M.frame) { req_free(&r); continue; }   /* not drawn since the last frame: scrolled away */
        M.busy = r;
        M.reading = true;
        M.busy_since = GetTickCount64();
        uint64_t epoch = M.busy_epoch = M.cache_epoch;
        ReleaseSRWLockExclusive(&M.lock);
        int64_t ms = media_read_duration(r.path, r.online);
        AcquireSRWLockExclusive(&M.lock);
        if (gen != M.gen) { req_free(&r); break; }
        M.reading = false;
        M.busy = (Req){ 0 };
        bool keep = ms >= 0 || !r.online;   /* an online-only file's none may change once it's downloaded */
        if (epoch == M.cache_epoch) {
            if (keep) save(r.norm, r.size, r.mtime, ms);
            remember(r.norm, r.hash, r.size, r.mtime, ms);   /* this run, either way */
            r.norm = NULL;
        }
        req_free(&r);
        void (*wake)(void) = M.wake;
        ReleaseSRWLockExclusive(&M.lock);
        if (wake) wake();
        AcquireSRWLockExclusive(&M.lock);
    }
    ReleaseSRWLockExclusive(&M.lock);
    if (SUCCEEDED(co)) CoUninitialize();
    return 0;
}

/* Under the lock. */
static void start_reader(void) {
    if (M.thread || M.gave_up || M.quit) return;
    M.thread = CreateThread(NULL, 0, reader, (void *)(uintptr_t)M.gen, 0, NULL);
    if (M.thread) SetThreadPriority(M.thread, THREAD_PRIORITY_BELOW_NORMAL);
    else M.gave_up = true;
}

/* ---- the list's side ---- */

void media_set_wake(void (*wake)(void)) { M.wake = wake; }

void media_load(void) {
    AcquireSRWLockExclusive(&M.lock);
    forget_all();
    M.quit = false;
    ReleaseSRWLockExclusive(&M.lock);
    /* the writer thread fills the map; the reader isn't running yet and the list hasn't asked */
    db_call(load_job, NULL);
}

void media_frame(void) {
    AcquireSRWLockExclusive(&M.lock);
    M.frame++;
    int k = 0;
    for (int i = 0; i < M.queued; i++) {
        if (M.queue[i].asked + 2 <= M.frame) req_free(&M.queue[i]);
        else M.queue[k++] = M.queue[i];
    }
    M.queued = k;
    if (M.reading && GetTickCount64() - M.busy_since > MEDIA_TIMEOUT_MS) {
        /* a property handler that doesn't come back: the file counts as having none, and a new reader goes on */
        Req r = M.busy;
        M.busy = (Req){ 0 };
        M.reading = false;
        wchar_t *norm = M.busy_epoch == M.cache_epoch ? w_dup(r.norm) : NULL;
        if (norm) {
            if (!r.online) save(norm, r.size, r.mtime, -1);
            remember(norm, r.hash, r.size, r.mtime, -1);
        }
        M.gen++;
        CloseHandle(M.thread);
        M.thread = NULL;
        if (++M.stuck >= MAX_STUCK) M.gave_up = true;
        if (M.queued) start_reader();
    }
    ReleaseSRWLockExclusive(&M.lock);
}

bool media_duration(const wchar_t *path, uint64_t size, uint64_t mtime, uint32_t attrs, int64_t *ms) {
    wchar_t norm[PATH_CAP];
    if (!path || !norm_into(norm, path)) return false;
    uint64_t h = hash_w(norm);
    AcquireSRWLockExclusive(&M.lock);
    int i = find(norm, h);
    if (i >= 0 && M.known[i].size == size && M.known[i].mtime == mtime) {
        bool ok = M.known[i].ms >= 0;
        if (ok && ms) *ms = M.known[i].ms;
        ReleaseSRWLockExclusive(&M.lock);
        return ok;
    }
    if (M.quit || M.gave_up) { ReleaseSRWLockExclusive(&M.lock); return false; }
    if (M.reading && M.busy.hash == h && !wcscmp(M.busy.norm, norm)) { ReleaseSRWLockExclusive(&M.lock); return false; }
    for (int q = 0; q < M.queued; q++)
        if (M.queue[q].hash == h && !wcscmp(M.queue[q].norm, norm)) {
            M.queue[q].asked = M.frame;
            M.queue[q].size = size, M.queue[q].mtime = mtime;
            ReleaseSRWLockExclusive(&M.lock);
            return false;
        }
    Req r = { w_dup(path), w_dup(norm), h, size, mtime, (attrs & CLOUD_ATTRS) != 0, M.frame };
    if (!r.path || !r.norm) { req_free(&r); ReleaseSRWLockExclusive(&M.lock); return false; }
    if (M.queued == MEDIA_QUEUE) {   /* full: the oldest request goes; it comes back if it's still drawn */
        req_free(&M.queue[0]);
        memmove(&M.queue[0], &M.queue[1], sizeof(Req) * (MEDIA_QUEUE - 1));
        M.queued--;
    }
    M.queue[M.queued++] = r;
    start_reader();
    WakeConditionVariable(&M.cond);
    ReleaseSRWLockExclusive(&M.lock);
    return false;
}

int media_count(void) {
    AcquireSRWLockShared(&M.lock);
    int n = M.count;
    ReleaseSRWLockShared(&M.lock);
    return n;
}

int media_waiting(void) {
    AcquireSRWLockShared(&M.lock);
    int n = M.queued + (M.reading ? 1 : 0);
    ReleaseSRWLockShared(&M.lock);
    return n;
}

void media_clear(void) {
    AcquireSRWLockExclusive(&M.lock);
    M.cache_epoch++;
    for (int i = 0; i < M.queued; i++) req_free(&M.queue[i]);
    M.queued = 0;
    forget_all();
    Put *p = calloc(1, sizeof *p);
    if (p) db_post(put_job, p, put_done);
    ReleaseSRWLockExclusive(&M.lock);
}

void media_free(void) {
    AcquireSRWLockExclusive(&M.lock);
    M.quit = true;
    M.gen++;   /* a reader still inside a handler drops its answer */
    WakeAllConditionVariable(&M.cond);
    HANDLE t = M.thread;
    M.thread = NULL;
    bool stuck = M.reading;
    M.reading = false;
    M.busy = (Req){ 0 };
    for (int i = 0; i < M.queued; i++) req_free(&M.queue[i]);
    M.queued = 0;
    forget_all();
    ReleaseSRWLockExclusive(&M.lock);
    if (t) {
        /* a reader inside a property handler may not come back soon: wait a little, then leave it */
        WaitForSingleObject(t, stuck ? 500 : 2000);
        CloseHandle(t);
    }
}
