/* photo.c: ratings, picture sizes and photo dates (see photo.h).
 *
 * All records are in one array, found through a hash map of the key. A record keeps its place until photo_clear, so the
 * queues hold the number of the record. PHOTO_READERS threads take the newest visible request, then the oldest bulk
 * request. A thread that hangs in a property handler is left behind, as in media.c. */
#include "photo.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "jpeghead.h"
#include "query.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_fsinfo.h"
#include "plat/plat_media.h"
#include "plat/plat_time.h"

#define PATH_CAP 32768
#define PATH_VOL (1ull << 40)      /* the volume of a path key: no real volume has this number */
#define MAX_STUCK 6
#define OWNERS 8
#define CLOUD_ATTRS (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)

enum { HAVE = 1, SHOWN = 2, BULK = 4, READING = 8 };   /* SHOWN and BULK: the record is in that queue */

typedef struct Rec {
    uint64_t vol, id;
    uint64_t size, mtime;          /* the file that info belongs to (HAVE) */
    PhotoInfo info;
    uint32_t asked;                /* the frame of the last photo_show */
    uint16_t waiters;              /* threads in photo_wait */
    uint8_t flags;
} Rec;

typedef struct Req {
    int rec;
    uint64_t size, mtime;
    wchar_t *path;
    uint32_t owner;
    bool online;
} Req;

typedef struct List { Req *v; int n, cap, head; } List;   /* head: the first request of the bulk queue */

typedef struct Reader {
    PlatThread *thread;
    uint32_t gen;
    bool reading;
    int rec;
    uint64_t since, size, mtime, epoch;
} Reader;

static struct {
    PlatLock lock;
    PlatCond work, done;
    Rec *rec;
    int count, cap;
    int *map;                      /* open addressing into rec, -1 empty */
    int map_cap;
    List shown, bulk;
    struct { uint32_t id, frame; } owner[OWNERS];
    Reader reader[PHOTO_READERS];
    int idle;
    uint32_t frame;
    uint64_t revision, epoch;
    int have, reads, stuck;
    bool started, loaded, quit;
    void (*wake)(void);
} P = { .lock = PLAT_LOCK_INIT, .work = PLAT_COND_INIT, .done = PLAT_COND_INIT };

/* ---- what a file can have ---- */

static const char *const pictures[] = { "jpg", "jpeg", "jpe", "jfif", "png", "gif", "webp", "bmp", "dib", "heic", "heif", "hif",
                                        "avif", "tif", "tiff", "jxr", "wdp", "jxl", NULL };
static const char *const raws[] = { "cr2", "cr3", "crw", "nef", "nrw", "arw", "srf", "sr2", "dng", "orf", "rw2", "raf", "pef",
                                    "srw", "3fr", "erf", "kdc", "mrw", "raw", "rwl", "x3f", "iiq", "mos", "mef", "dcr", NULL };
static const char *const videos[] = { "mp4", "m4v", "mkv", "mov", "webm", "avi", "wmv", "mpg", "mpeg", "m2ts", "mts", "3gp", NULL };
static const char *const sounds[] = { "mp3", "flac", "m4a", "wma", NULL };

static bool in(const char *x, const char *const *list) {
    for (; *list; list++)
        if (_stricmp(x, *list) == 0) return true;
    return false;
}

PhotoKind photo_kind_u8(const char *ext) {
    if (!ext || !ext[0]) return PHOTO_NO;
    return in(ext, pictures) ? PHOTO_PICTURE : in(ext, raws) ? PHOTO_RAW : in(ext, videos) ? PHOTO_VIDEO
         : in(ext, sounds) ? PHOTO_AUDIO : PHOTO_NO;
}

PhotoKind photo_kind(const wchar_t *name) {
    const wchar_t *dot = NULL;
    for (const wchar_t *p = name ? name : L""; *p; p++) {
        if (plat_is_sep(*p)) dot = NULL;
        else if (*p == L'.') dot = p;
    }
    char ext[8];
    int n = 0;
    if (!dot) return PHOTO_NO;
    for (dot++; dot[n]; n++) {
        if (n == (int)sizeof ext - 1 || dot[n] > 127) return PHOTO_NO;
        ext[n] = (char)dot[n];
    }
    ext[n] = 0;
    return photo_kind_u8(ext);
}

int photo_stars(int v) { return v <= 0 ? 0 : v <= 12 ? 1 : v <= 37 ? 2 : v <= 62 ? 3 : v <= 87 ? 4 : 5; }

void photo_stars_text(int stars, char *out, int cap) {
    if (cap < 1) return;
    out[0] = 0;
    if (stars > 0) snprintf(out, (size_t)cap, stars == 1 ? "1 star" : "%d stars", stars);
}

void photo_dims_text(const PhotoInfo *p, char *out, int cap) {
    if (cap < 1) return;
    out[0] = 0;
    if (p->w > 0 && p->h > 0) snprintf(out, (size_t)cap, "%d \xC3\x97 %d", p->w, p->h);
}

/* ---- the records ---- */

static uint64_t mix(uint64_t vol, uint64_t id) {
    uint64_t h = (id ^ vol * 0x9E3779B97F4A7C15ull) * 0xBF58476D1CE4E5B9ull;
    return h ^ h >> 31;
}

static int find(uint64_t vol, uint64_t id) {
    if (!P.map_cap) return -1;
    int m = P.map_cap - 1;
    for (int at = (int)(mix(vol, id) & (uint64_t)m);; at = (at + 1) & m) {
        int i = P.map[at];
        if (i < 0 || (P.rec[i].id == id && P.rec[i].vol == vol)) return i;
    }
}

static void map_put(int i) {
    int m = P.map_cap - 1, at = (int)(mix(P.rec[i].vol, P.rec[i].id) & (uint64_t)m);
    while (P.map[at] >= 0) at = (at + 1) & m;
    P.map[at] = i;
}

/* The record of the key, made when it is not there. -1: no memory. */
static int record(uint64_t vol, uint64_t id) {
    int i = find(vol, id);
    if (i >= 0) return i;
    if (P.count == P.cap) {
        int cap = P.cap ? P.cap * 2 : 1024;
        Rec *v = realloc(P.rec, sizeof *v * (size_t)cap);
        if (!v) return -1;
        P.rec = v;
        P.cap = cap;
    }
    if (P.map_cap < (P.count + 1) * 2) {
        int cap = P.map_cap ? P.map_cap * 2 : 4096;
        int *map = malloc(sizeof *map * (size_t)cap);
        if (!map) return -1;
        free(P.map);
        P.map = map;
        P.map_cap = cap;
        memset(map, 0xff, sizeof *map * (size_t)cap);
        for (int k = 0; k < P.count; k++) map_put(k);
    }
    P.rec[P.count] = (Rec){ .vol = vol, .id = id };
    map_put(P.count);
    return P.count++;
}

static bool fits(const Rec *r, uint64_t size, uint64_t mtime) {
    return (r->flags & HAVE) && r->size == size && r->mtime == mtime;
}

static void put(Rec *r, uint64_t size, uint64_t mtime, const PhotoInfo *info) {
    if (!(r->flags & HAVE)) P.have++;
    r->flags |= HAVE;
    r->size = size;
    r->mtime = mtime;
    r->info = *info;
    P.revision++;
}

bool photo_key_path(const wchar_t *path, uint64_t size, uint64_t mtime, PhotoKey *k) {
    wchar_t norm[1024];
    size_t n = path ? wcslen(path) : 0;
    if (!n || n >= countof(norm)) return false;
    for (size_t i = 0; i < n; i++) norm[i] = plat_is_sep(path[i]) ? PLAT_SEP : path[i];
    norm[n] = 0;
    plat_path_fold(norm, (int)n);
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) h = (h ^ (uint64_t)norm[i]) * 1099511628211ull;
    *k = (PhotoKey){ PATH_VOL, h, size, mtime };
    return true;
}

/* ---- the database ---- */

typedef struct Put { uint64_t vol, id, size, mtime; PhotoInfo info; } Put;

static bool put_job(sqlite3 *db, void *ctx) {
    const Put *p = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO photo_cache (volume, file_id, file_size, mtime_utc, stars, width, height, "
                               "taken_utc, read_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)", -1, &st, NULL) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, (sqlite3_int64)p->vol);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)p->id);
    sqlite3_bind_int64(st, 3, (sqlite3_int64)p->size);
    sqlite3_bind_int64(st, 4, (sqlite3_int64)p->mtime);
    sqlite3_bind_int(st, 5, p->info.stars);
    sqlite3_bind_int(st, 6, p->info.w);
    sqlite3_bind_int(st, 7, p->info.h);
    sqlite3_bind_int64(st, 8, (sqlite3_int64)p->info.taken);
    sqlite3_bind_int64(st, 9, db_now());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

static void save(const Rec *r) {
    if (r->vol == PATH_VOL) return;
    Put *p = malloc(sizeof *p);
    if (!p) return;
    *p = (Put){ r->vol, r->id, r->size, r->mtime, r->info };
    db_post(put_job, p, free);
}

static bool drop_job(sqlite3 *db, void *ctx) {
    const Put *p = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "DELETE FROM photo_cache WHERE volume = ? AND file_id = ?", -1, &st, NULL) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, (sqlite3_int64)p->vol);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)p->id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

static bool clear_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    return sqlite3_exec(db, "DELETE FROM photo_cache", NULL, NULL, NULL) == SQLITE_OK;
}

static bool load_job(sqlite3 *db, void *ctx) {
    uint64_t epoch = *(uint64_t *)ctx;
    char sql[200];
    snprintf(sql, sizeof sql, "DELETE FROM photo_cache WHERE read_at < (SELECT read_at FROM photo_cache ORDER BY read_at DESC "
                              "LIMIT 1 OFFSET %d)", PHOTO_KEEP);
    sqlite3_exec(db, sql, NULL, NULL, NULL);
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT volume, file_id, file_size, mtime_utc, stars, width, height, taken_utc FROM photo_cache",
                           -1, &st, NULL) != SQLITE_OK)
        return false;
    for (bool more = true; more;) {
        Put row[128];
        int n = 0;
        while (n < countof(row) && (more = sqlite3_step(st) == SQLITE_ROW)) {
            Put *p = &row[n++];
            p->vol = (uint64_t)sqlite3_column_int64(st, 0);
            p->id = (uint64_t)sqlite3_column_int64(st, 1);
            p->size = (uint64_t)sqlite3_column_int64(st, 2);
            p->mtime = (uint64_t)sqlite3_column_int64(st, 3);
            int stars = sqlite3_column_int(st, 4);
            p->info = (PhotoInfo){ stars < 0 || stars > 5 ? 0 : stars, sqlite3_column_int(st, 5), sqlite3_column_int(st, 6),
                                   (uint64_t)sqlite3_column_int64(st, 7) };
        }
        plat_lock(&P.lock);
        if (P.epoch != epoch || P.quit) more = false;   /* Clear thumbnails, or the end */
        else
            for (int k = 0; k < n; k++) {
                int i = record(row[k].vol, row[k].id);
                if (i >= 0 && !(P.rec[i].flags & HAVE)) put(&P.rec[i], row[k].size, row[k].mtime, &row[k].info);
            }
        plat_unlock(&P.lock);
    }
    sqlite3_finalize(st);
    return true;
}

static void load_done(void *ctx) {
    free(ctx);
    plat_lock(&P.lock);
    P.loaded = true;
    plat_cond_wake_all(&P.work);
    void (*wake)(void) = P.quit ? NULL : P.wake;
    plat_unlock(&P.lock);
    if (wake) wake();
}

/* ---- the queues (all under the lock) ---- */

static bool list_add(List *l, Req r) {
    if (l->n == l->cap && l->head > l->cap / 2) {
        memmove(l->v, l->v + l->head, sizeof *l->v * (size_t)(l->n - l->head));
        l->n -= l->head;
        l->head = 0;
    }
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 256;
        Req *v = realloc(l->v, sizeof *v * (size_t)cap);
        if (!v) return false;
        l->v = v;
        l->cap = cap;
    }
    l->v[l->n++] = r;
    return true;
}

static void list_free(List *l, bool all) {
    for (int i = l->head; i < l->n; i++) free(l->v[i].path);
    l->n = l->head = 0;
    if (all) { free(l->v); *l = (List){ 0 }; }
}

static int owner_slot(uint32_t owner) {
    for (int i = 0; i < OWNERS; i++)
        if (P.owner[i].id == owner && owner) return i;
    return -1;
}

static bool owner_alive(uint32_t owner) {
    int i = owner_slot(owner);
    return i >= 0 && P.owner[i].frame + 1 >= P.frame;
}

/* The next file to read. False when there is nothing to do. */
static bool take(Req *out) {
    while (P.shown.n > P.shown.head) {   /* the newest visible row first */
        Req q = P.shown.v[--P.shown.n];
        Rec *r = &P.rec[q.rec];
        r->flags &= (uint8_t)~SHOWN;
        if (fits(r, q.size, q.mtime) || (r->flags & READING) || (!r->waiters && r->asked + 1 < P.frame)) { free(q.path); continue; }
        *out = q;
        return true;
    }
    while (P.bulk.n > P.bulk.head) {
        Req q = P.bulk.v[P.bulk.head++];
        Rec *r = &P.rec[q.rec];
        r->flags &= (uint8_t)~BULK;
        if (fits(r, q.size, q.mtime) || (r->flags & READING) || !owner_alive(q.owner)) { free(q.path); continue; }
        *out = q;
        return true;
    }
    P.bulk.n = P.bulk.head = 0;
    return false;
}

/* The volume and the file ID of a path. False when the file system gives none. */
static bool real_key(const wchar_t *path, uint64_t *vol, uint64_t *id) {
    static const uint32_t how = PLAT_OPEN_ATTRS | PLAT_SHARE_ALL;
    wchar_t *api = malloc(sizeof *api * PATH_CAP);
    if (!api) return false;
    path_for_api(api, PATH_CAP, path);
    PlatFile *f = plat_file_open(api, how);
    free(api);
    PlatFileIndex x = { 0 };
    bool ok = f && plat_file_index(f, &x) && x.volume && x.index;
    if (f) plat_file_close(f);
    if (ok) *vol = x.volume, *id = x.index;
    return ok;
}

#define HEAD_FIRST (64u << 10)
#define HEAD_MOST  (1u << 20)

/* The values from the header of a JPEG file: the fast way. False: the system must read it. */
static bool read_jpeg(const wchar_t *path, PhotoInfo *info) {
    PhotoKind kind = photo_kind(path);
    const wchar_t *x = kind == PHOTO_PICTURE ? wcsrchr(path, L'.') : NULL;
    if (!x || (_wcsicmp(x, L".jpg") && _wcsicmp(x, L".jpeg") && _wcsicmp(x, L".jpe") && _wcsicmp(x, L".jfif"))) return false;
    wchar_t *api = malloc(sizeof *api * PATH_CAP);
    uint8_t *b = malloc(HEAD_FIRST);
    PlatFile *f = NULL;
    if (api && b) {
        path_for_api(api, PATH_CAP, path);
        f = plat_file_open(api, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    }
    free(api);
    JpegHead h = { 0 };
    JpegAnswer a = JPEG_ASK;
    uint32_t got = 0, more = 0;
    if (f && plat_file_read(f, b, HEAD_FIRST, &got)) a = jpeg_head(b, got, &h);
    if (a == JPEG_MORE && got == HEAD_FIRST) {   /* a large thumbnail or color profile is before the size */
        uint8_t *all = realloc(b, HEAD_MOST);
        if (all) {
            b = all;
            if (plat_file_read(f, b + got, HEAD_MOST - got, &more)) a = jpeg_head(b, (size_t)got + more, &h);
        }
    }
    if (f) plat_file_close(f);
    free(b);
    if (a != JPEG_KNOWN) return false;
    *info = (PhotoInfo){ photo_stars(h.rating), h.w, h.h, 0 };
    PlatDate d = { h.year, h.month, h.day, 0, h.hour, h.minute, h.second, 0 };
    return !h.year || plat_time_from_local(&d, &info->taken);
}

static void read_one(const Req *q, PhotoInfo *info, bool *ok) {
    PlatPhoto p;
    memset(info, 0, sizeof *info);
    *ok = !q->online && read_jpeg(q->path, info);
    if (*ok) return;
    memset(info, 0, sizeof *info);
    *ok = plat_photo_read(q->path, photo_kind(q->path) <= PHOTO_RAW, q->online, &p);
    if (!*ok) return;
    info->stars = photo_stars(p.rating);
    if (p.w > 0 && p.h > 0) info->w = p.w, info->h = p.h;
    info->taken = p.taken;
}

static unsigned reader(void *arg) {
    uint32_t code = (uint32_t)(uintptr_t)arg, gen = code >> 4;
    Reader *me = &P.reader[code & 15];
    bool os = plat_thread_os_begin(PLAT_APARTMENT_MULTI);
    plat_lock(&P.lock);
    for (;;) {
        Req q = { 0 };
        while (!P.quit && gen == me->gen && (!P.loaded || !take(&q))) {
            P.idle++;
            plat_cond_wait(&P.work, &P.lock, PLAT_FOREVER);
            P.idle--;
        }
        if (P.quit || gen != me->gen) break;
        Rec *r = &P.rec[q.rec];
        r->flags |= READING;
        me->reading = true;
        me->rec = q.rec;
        me->size = q.size, me->mtime = q.mtime;
        me->since = plat_ticks_ms();
        me->epoch = P.epoch;
        uint64_t vol = r->vol, id = r->id;
        plat_unlock(&P.lock);

        PhotoInfo info = { 0 };
        bool ok = false, known = false, real = vol != PATH_VOL;
        if (!real && !q.online && real_key(q.path, &vol, &id)) {   /* a search result: perhaps a folder read it before */
            real = true;
            plat_lock(&P.lock);
            int i = P.epoch == me->epoch && gen == me->gen ? find(vol, id) : -1;
            if (i >= 0 && fits(&P.rec[i], q.size, q.mtime)) { info = P.rec[i].info; known = true; }
            plat_unlock(&P.lock);
        }
        if (!known) read_one(&q, &info, &ok);

        plat_lock(&P.lock);
        if (gen != me->gen) { free(q.path); break; }   /* photo_frame gave this thread up */
        me->reading = false;
        if (me->epoch == P.epoch) {
            r = &P.rec[q.rec];
            r->flags &= (uint8_t)~READING;
            if (!known) P.reads++;
            put(r, q.size, q.mtime, &info);
            if (ok && !q.online && real) {   /* a failed read (a locked file) is for this run only */
                int i = r->vol == PATH_VOL ? record(vol, id) : q.rec;
                if (i >= 0) {
                    if (i != q.rec) put(&P.rec[i], q.size, q.mtime, &info);
                    save(&P.rec[i]);
                }
            }
        }
        free(q.path);
        plat_cond_wake_all(&P.done);
        void (*wake)(void) = P.wake;
        plat_unlock(&P.lock);
        if (wake) wake();
        plat_lock(&P.lock);
    }
    plat_unlock(&P.lock);
    if (os) plat_thread_os_end();
    return 0;
}

/* Starts the load of the table and the threads that are missing. */
static void start(void) {
    if (P.quit) return;
    if (!P.started) {
        P.started = true;
        uint64_t *epoch = malloc(sizeof *epoch);
        if (epoch) *epoch = P.epoch;
        plat_unlock(&P.lock);   /* load_done takes the lock, also when the database is closed */
        if (epoch) db_post(load_job, epoch, load_done);
        else load_done(NULL);
        plat_lock(&P.lock);
        if (P.quit) return;
    }
    for (int i = 0; i < PHOTO_READERS && P.stuck < MAX_STUCK; i++) {
        Reader *d = &P.reader[i];
        if (d->thread) continue;
        d->thread = plat_thread_start(reader, (void *)(uintptr_t)(d->gen << 4 | (uint32_t)i));
        if (d->thread) plat_thread_priority(d->thread, PLAT_PRIORITY_BELOW_NORMAL);
    }
}

static bool ask(List *l, uint8_t flag, int rec, uint64_t size, uint64_t mtime, const wchar_t *path, uint32_t attrs, uint32_t owner) {
    Req q = { rec, size, mtime, w_dup(path), owner, (attrs & CLOUD_ATTRS) != 0 };
    if (!q.path || !list_add(l, q)) { free(q.path); return false; }
    P.rec[rec].flags |= flag;
    start();
    if (P.idle) plat_cond_wake(&P.work);
    return true;
}

/* ---- the side of the list ---- */

void photo_set_wake(void (*wake)(void)) { P.wake = wake; }

void photo_frame(void) {
    plat_lock(&P.lock);
    P.frame++;
    for (int i = 0; i < PHOTO_READERS; i++) {
        Reader *d = &P.reader[i];
        if (!d->reading || plat_ticks_ms() - d->since <= PHOTO_TIMEOUT_MS) continue;
        /* a property handler that does not come back: the file has no values in this run, and a new thread goes on */
        if (d->epoch == P.epoch) {
            Rec *r = &P.rec[d->rec];
            PhotoInfo none = { 0 };
            r->flags &= (uint8_t)~READING;
            put(r, d->size, d->mtime, &none);
        }
        d->gen++;
        d->reading = false;
        plat_thread_free(d->thread);
        d->thread = NULL;
        P.stuck++;
        start();
        plat_cond_wake_all(&P.done);
    }
    plat_unlock(&P.lock);
}

bool photo_see(const PhotoKey *k, PhotoInfo *out, bool *wait) {
    plat_lock_shared(&P.lock);
    int i = find(k->vol, k->id);
    bool have = i >= 0 && (P.rec[i].flags & HAVE);
    if (have) *out = P.rec[i].info;
    if (wait) *wait = i < 0 || !fits(&P.rec[i], k->size, k->mtime);
    plat_unlock_shared(&P.lock);
    if (!have) memset(out, 0, sizeof *out);
    return have;
}

bool photo_queued(const PhotoKey *k) {
    plat_lock_shared(&P.lock);
    int i = find(k->vol, k->id);
    bool q = i >= 0 && (P.rec[i].flags & (BULK | READING));
    plat_unlock_shared(&P.lock);
    return q;
}

bool photo_show(const PhotoKey *k, const wchar_t *path, uint32_t attrs, PhotoInfo *out) {
    bool wait;
    if (photo_see(k, out, &wait) && !wait) return true;
    plat_lock(&P.lock);
    int i = P.quit ? -1 : record(k->vol, k->id);
    bool have = false;
    if (i >= 0) {
        P.rec[i].asked = P.frame;
        if (!fits(&P.rec[i], k->size, k->mtime) && !(P.rec[i].flags & (SHOWN | READING)))
            ask(&P.shown, SHOWN, i, k->size, k->mtime, path, attrs, 0);
        have = (P.rec[i].flags & HAVE) != 0;
        if (have) *out = P.rec[i].info;
    }
    plat_unlock(&P.lock);
    return have;
}

void photo_bulk(uint32_t owner, const PhotoKey *k, const wchar_t *path, uint32_t attrs) {
    plat_lock(&P.lock);
    int i = P.quit ? -1 : record(k->vol, k->id);
    if (i >= 0 && !fits(&P.rec[i], k->size, k->mtime) && !(P.rec[i].flags & (BULK | READING)))
        ask(&P.bulk, BULK, i, k->size, k->mtime, path, attrs, owner);
    plat_unlock(&P.lock);
}

bool photo_keep(uint32_t owner) {
    plat_lock(&P.lock);
    bool alive = owner_alive(owner);
    int i = owner_slot(owner);
    if (i < 0) {   /* a new owner takes the place of the one that asked last */
        i = 0;
        for (int k = 1; k < OWNERS; k++)
            if (P.owner[k].frame < P.owner[i].frame) i = k;
        P.owner[i].id = owner;
    }
    P.owner[i].frame = P.frame;
    plat_unlock(&P.lock);
    return alive;
}

bool photo_wait(const wchar_t *path, uint64_t size, uint64_t mtime, uint32_t attrs, PhotoInfo *out) {
    PhotoKey k;
    memset(out, 0, sizeof *out);
    if (!photo_key_path(path, size, mtime, &k)) return false;
    uint64_t end = plat_ticks_ms() + PHOTO_TIMEOUT_MS + 2000;
    plat_lock(&P.lock);
    int i = P.quit ? -1 : record(k.vol, k.id);
    uint64_t epoch = P.epoch;
    bool ok = false;
    if (i >= 0) {
        P.rec[i].waiters++;
        while (!P.quit && P.epoch == epoch) {
            if (fits(&P.rec[i], size, mtime)) { *out = P.rec[i].info; ok = true; break; }
            uint64_t now = plat_ticks_ms();
            if (now >= end) break;
            if (!(P.rec[i].flags & (SHOWN | READING)) && !ask(&P.shown, SHOWN, i, size, mtime, path, attrs, 0)) break;
            plat_cond_wait(&P.done, &P.lock, 500);
        }
        if (P.epoch == epoch && i < P.count) P.rec[i].waiters--;
    }
    plat_unlock(&P.lock);
    return ok;
}

int photo_query_stars(const QueryItem *it) {
    if (!it->dir || (it->attrs & PLAT_ATTR_DIRECTORY) || photo_kind(it->name) == PHOTO_NO) return -1;
    wchar_t *path = malloc(sizeof *path * (size_t)(it->dir_len + it->name_len + 2));
    if (!path) return -1;
    int n = it->dir_len;
    wmemcpy(path, it->dir, (size_t)n);
    if (n && !plat_is_sep(path[n - 1])) path[n++] = PLAT_SEP;
    wmemcpy(path + n, it->name, (size_t)it->name_len);
    path[n + it->name_len] = 0;
    PhotoInfo p;
    bool ok = photo_wait(path, it->size, it->mtime, it->attrs, &p);
    free(path);
    return ok ? p.stars : -1;
}

static void changed(uint64_t vol, uint64_t id, int stars) {
    int i = find(vol, id);
    if (i < 0 || !(P.rec[i].flags & HAVE)) return;
    if (stars >= 0) P.rec[i].info.stars = stars;
    P.rec[i].size = UINT64_MAX;   /* shown until the next read */
    P.revision++;
}

PhotoKey photo_identity(const wchar_t *path) {
    PhotoKey k = { 0 };
    if (!real_key(path, &k.vol, &k.id)) k = (PhotoKey){ 0 };
    return k;
}

void photo_changed(const wchar_t *path, PhotoKey before, int stars) {
    uint64_t vol = 0, id = 0;
    PhotoKey k;
    bool real = real_key(path, &vol, &id), by_path = photo_key_path(path, 0, 0, &k);
    plat_lock(&P.lock);
    if (real) changed(vol, id, stars);
    if (before.id && (!real || before.vol != vol || before.id != id)) changed(before.vol, before.id, stars);
    if (by_path) changed(k.vol, k.id, stars);
    plat_unlock(&P.lock);
    Put *p = real ? calloc(1, sizeof *p) : NULL;   /* a write can keep the size and the time of the file */
    if (p) { p->vol = vol; p->id = id; db_post(drop_job, p, free); }
}

uint64_t photo_revision(void) {
    plat_lock_shared(&P.lock);
    uint64_t v = P.revision;
    plat_unlock_shared(&P.lock);
    return v;
}

int photo_waiting(void) {
    plat_lock_shared(&P.lock);
    int n = P.shown.n - P.shown.head + P.bulk.n - P.bulk.head;
    for (int i = 0; i < PHOTO_READERS; i++) n += P.reader[i].reading;
    if (P.started && !P.loaded) n++;
    plat_unlock_shared(&P.lock);
    return n;
}

int photo_count(void) {
    plat_lock_shared(&P.lock);
    int n = P.have;
    plat_unlock_shared(&P.lock);
    return n;
}

int photo_reads(void) {
    plat_lock_shared(&P.lock);
    int n = P.reads;
    plat_unlock_shared(&P.lock);
    return n;
}

static void forget(void) {
    P.epoch++;
    P.revision++;
    list_free(&P.shown, false);
    list_free(&P.bulk, false);
    P.count = P.have = 0;
    if (P.map) memset(P.map, 0xff, sizeof *P.map * (size_t)P.map_cap);
    memset(P.owner, 0, sizeof P.owner);
    plat_cond_wake_all(&P.done);
}

void photo_clear(void) {
    plat_lock(&P.lock);
    forget();
    plat_unlock(&P.lock);
    db_post(clear_job, NULL, NULL);
}

void photo_free(void) {
    PlatThread *t[PHOTO_READERS];
    bool stuck[PHOTO_READERS];
    plat_lock(&P.lock);
    P.quit = true;
    forget();
    plat_cond_wake_all(&P.work);
    for (int i = 0; i < PHOTO_READERS; i++) {
        Reader *d = &P.reader[i];
        t[i] = d->thread;
        stuck[i] = d->reading;
        d->thread = NULL;
        d->reading = false;
        d->gen++;   /* a thread that is still in a handler drops its answer */
    }
    plat_unlock(&P.lock);
    for (int i = 0; i < PHOTO_READERS; i++)
        if (t[i]) { plat_thread_join(t[i], stuck[i] ? 500 : 2000); plat_thread_free(t[i]); }
    db_flush();   /* a load that still runs */
    plat_lock(&P.lock);
    list_free(&P.shown, true);
    list_free(&P.bulk, true);
    free(P.rec);
    free(P.map);
    P.rec = NULL;
    P.map = NULL;
    P.count = P.cap = P.map_cap = P.have = P.reads = P.stuck = 0;
    P.started = P.loaded = P.quit = false;   /* a new start is possible (tests) */
    plat_unlock(&P.lock);
}
