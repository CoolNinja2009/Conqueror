/* storescan.c: the scan, the samples and the saved state of the storage graph (see storescan.h). */
#include "storescan.h"
#include "db.h"
#include "dirsize.h"
#include "sizes.h"
#include "treecache.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_file.h"
#include "plat/plat_fsinfo.h"
#include "plat/plat_watch.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the scan of a folder ----------------------------------------------------------------------------------- */

#define PATH_CAP 32760
#define MAX_PARTS 65000
static int named_max = 200000;
void store_scan_limit(int named) { named_max = named; }

typedef struct Pool { wchar_t *s; size_t n, cap; } Pool;
typedef struct Cell { uint64_t key; uint64_t size; int64_t at; uint32_t count; } Cell;   /* count 0: free */
typedef struct Dir { wchar_t *path; uint32_t id; uint16_t part; } Dir;
typedef struct Build {
    StScan *s;
    int item_cap, dir_cap, part_cap;
    Pool dirs, files;                   /* the names of folders, and of files */
    uint32_t *part_dir;                 /* the folder of each part */
    Cell *cells;
    size_t cell_n, cell_cap;
    uint64_t small;                     /* files below this size go into cells */
    bool bad;                           /* no memory */
} Build;

static uint32_t pool_add(Build *b, Pool *p, const wchar_t *name) {
    size_t k = wcslen(name) + 1;
    if (p->n + k > p->cap) {
        size_t cap = (p->cap ? p->cap * 2 : 4096) + k;
        wchar_t *s = cap < ST_NONE ? realloc(p->s, cap * sizeof *s) : NULL;
        if (!s) { b->bad = true; return 0; }
        p->s = s;
        p->cap = cap;
    }
    wmemcpy(p->s + p->n, name, k);
    p->n += k;
    return (uint32_t)(p->n - k);
}

static uint32_t dir_add(Build *b, uint32_t parent, const wchar_t *name) {
    StScan *s = b->s;
    if (s->dir_n == b->dir_cap) {
        int cap = b->dir_cap ? b->dir_cap * 2 : 256;
        StDir *d = realloc(s->dirs, sizeof *d * (size_t)cap);
        if (!d) { b->bad = true; return 0; }
        s->dirs = d;
        b->dir_cap = cap;
    }
    s->dirs[s->dir_n] = (StDir){ parent, pool_add(b, &b->dirs, name) };
    return (uint32_t)s->dir_n++;
}

static uint16_t part_add(Build *b, uint32_t dir) {
    StScan *s = b->s;
    if (s->part_n >= MAX_PARTS) return MAX_PARTS - 1;
    if (s->part_n == b->part_cap) {
        int cap = b->part_cap ? b->part_cap * 2 : 64;
        StPart *p = realloc(s->parts, sizeof *p * (size_t)cap);
        if (p) s->parts = p;
        uint32_t *d = realloc(b->part_dir, sizeof *d * (size_t)cap);
        if (d) b->part_dir = d;
        if (!p || !d) { b->bad = true; return 0; }
        b->part_cap = cap;
    }
    s->parts[s->part_n] = (StPart){ .name = s->dirs[dir].name };
    b->part_dir[s->part_n] = dir;
    return (uint16_t)s->part_n++;
}

static void cell_add(Build *b, const StItem *it) {
    if (b->cell_n * 2 >= b->cell_cap) {
        size_t cap = b->cell_cap ? b->cell_cap * 2 : 4096;
        Cell *c = calloc(cap, sizeof *c);
        if (!c) { b->bad = true; return; }
        for (size_t i = 0; i < b->cell_cap; i++) {
            if (!b->cells[i].count) continue;
            size_t k = (size_t)((b->cells[i].key * 0x9E3779B97F4A7C15ull) >> 20) & (cap - 1);
            while (c[k].count) k = (k + 1) & (cap - 1);
            c[k] = b->cells[i];
        }
        free(b->cells);
        b->cells = c;
        b->cell_cap = cap;
    }
    int64_t hour = it->at > 0 ? it->at / 3600 : 0;
    uint64_t key = (uint64_t)hour << 24 | (uint64_t)it->part << 8 | it->type;
    size_t k = (size_t)((key * 0x9E3779B97F4A7C15ull) >> 20) & (b->cell_cap - 1);
    while (b->cells[k].count && b->cells[k].key != key) k = (k + 1) & (b->cell_cap - 1);
    Cell *c = &b->cells[k];
    if (!c->count) { b->cell_n++; c->key = key; c->at = it->at; }
    if (it->at > c->at) c->at = it->at;
    c->size += it->size;
    c->count += it->count;
}

/* Too many files with a name: the small ones go into cells until half of the room is free. */
static void fold(Build *b) {
    StScan *s = b->s;
    while (s->n > named_max / 2 && !b->bad) {
        b->small = b->small < 4096 ? 4096 : b->small * 2;
        int n = 0;
        for (int i = 0; i < s->n; i++) {
            if (s->items[i].size < b->small) cell_add(b, &s->items[i]);
            else s->items[n++] = s->items[i];
        }
        s->n = n;
    }
    Pool now = { 0 };
    for (int i = 0; i < s->n && !b->bad; i++) s->items[i].name = pool_add(b, &now, b->files.s + s->items[i].name);
    free(b->files.s);
    b->files = now;
}

static void item_add(Build *b, StItem it, const wchar_t *name) {
    StScan *s = b->s;
    if (name && it.size < b->small) { cell_add(b, &it); return; }
    if (name && s->n >= named_max) {
        fold(b);
        if (it.size < b->small) { cell_add(b, &it); return; }
    }
    if (s->n == b->item_cap) {
        int cap = b->item_cap ? b->item_cap * 2 : 1024;
        StItem *p = realloc(s->items, sizeof *p * (size_t)cap);
        if (!p) { b->bad = true; return; }
        s->items = p;
        b->item_cap = cap;
    }
    it.name = name ? pool_add(b, &b->files, name) : ST_NONE;
    s->items[s->n++] = it;
}

static int by_time(const void *a, const void *b) {
    const StItem *x = a, *y = b;
    if (x->at != y->at) return x->at < y->at ? -1 : 1;
    return x->size > y->size ? -1 : x->size < y->size;
}

static int64_t unix_of(uint64_t ft) {
    return ft > PLAT_FILETIME_UNIX_EPOCH ? (int64_t)((ft - PLAT_FILETIME_UNIX_EPOCH) / PLAT_FILETIME_PER_SECOND) : 0;
}

static int64_t unix_now(void) { return unix_of(plat_time_now()); }

StScan *store_scan(const wchar_t *root, bool cloud, PlatAtomic *cancel, void (*progress)(void *, uint64_t, uint64_t),
                   void *ctx, bool *denied) {
    if (denied) *denied = false;
    uint64_t t0 = now_ms(), told = t0;
    int64_t now = unix_now();
    Build b = { .s = calloc(1, sizeof(StScan)) };
    wchar_t *api = malloc(sizeof *api * (PATH_CAP + 16));
    Dir *stack = NULL;
    int sn = 0, scap = 0;
    bool stop = false, no_root = false;
    if (!b.s || !api) goto fail;
    StScan *s = b.s;
    s->refs = 1;
    s->root = w_dup(root);
    dir_add(&b, ST_NONE, L"");
    part_add(&b, 0);
    stack = malloc(sizeof *stack * 64);
    scap = stack ? 64 : 0;
    if (!s->root || !stack || b.bad) goto fail;
    stack[sn++] = (Dir){ w_dup(root), 0, 0 };
    uint32_t seen = 0;
    while (sn && !stop && !b.bad) {
        Dir d = stack[--sn];
        if (!d.path) { b.bad = true; break; }
        path_for_api(api, PATH_CAP + 16, d.path);
        PlatDir *h = plat_dir_open(api, PLAT_DIR_LARGE_FETCH);
        if (!h) {
            if (!d.id) no_root = true;
            else s->skipped++;
            free(d.path);
            continue;
        }
        if (d.id) s->folders++;
        size_t len = wcslen(d.path), api_len = wcslen(api);
        bool sep = len && d.path[len - 1] != PLAT_SEP;
        PlatDirEntry e;
        while (plat_dir_next(h, &e)) {
            if (e.name[0] == L'.' && (!e.name[1] || (e.name[1] == L'.' && !e.name[2]))) continue;
            if (!(++seen & 255)) {
                if (cancel && plat_atomic_get(cancel)) { stop = true; break; }
                uint64_t t = now_ms();
                if (progress && t - told >= 150) { progress(ctx, s->files, s->bytes); told = now_ms(); }
            }
            if (e.attrs & PLAT_ATTR_DIRECTORY) {
                if ((e.attrs & PLAT_ATTR_REPARSE_POINT) && plat_reparse_is_name_surrogate(e.reparse_tag)) continue;
                size_t k = wcslen(e.name);
                if (len + sep + k + 1 >= PATH_CAP) { s->skipped++; continue; }
                wchar_t *p = malloc((len + sep + k + 1) * sizeof *p);
                if (sn == scap) {
                    Dir *st = realloc(stack, sizeof *st * (size_t)scap * 2);
                    if (!st) { free(p); b.bad = true; break; }
                    stack = st;
                    scap *= 2;
                }
                if (!p) { b.bad = true; break; }
                wmemcpy(p, d.path, len);
                if (sep) p[len] = PLAT_SEP;
                wmemcpy(p + len + sep, e.name, k + 1);
                uint32_t id = dir_add(&b, d.id, e.name);
                uint16_t part = d.id ? d.part : part_add(&b, id);
                stack[sn++] = (Dir){ p, id, part };
                continue;
            }
            if (!cloud && (e.attrs & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_DATA_ACCESS))) continue;
            int64_t at = unix_of(e.created);
            if (at <= 0 || at > now) at = unix_of(e.written);
            if (at > now) at = now;
            /* Sparse and compressed files use less space than their size. Large files too: Linux has no mark for a sparse file. */
            uint64_t size = e.size;
            if (size && ((e.attrs & (PLAT_ATTR_SPARSE | PLAT_ATTR_COMPRESSED)) || size >= (64u << 20))) {
                size_t k = wcslen(e.name);
                if (api_len + sep + k + 1 < PATH_CAP + 16) {
                    if (sep) api[api_len] = PLAT_SEP;
                    wmemcpy(api + api_len + sep, e.name, k + 1);
                    size = plat_file_disk_size(api, size);
                }
            }
            s->bytes += size;
            s->files++;
            s->parts[d.part].bytes += size;
            s->parts[d.part].files++;
            item_add(&b, (StItem){ .at = at, .size = size, .count = 1, .dir = d.id, .part = d.part,
                                   .type = treecache_group_of(e.name) }, e.name);
            if (b.bad) break;
        }
        plat_dir_close(h);
        free(d.path);
    }
    if (stop || b.bad || no_root) goto fail;
    for (size_t i = 0; i < b.cell_cap && !b.bad; i++) {
        const Cell *c = &b.cells[i];
        if (!c->count) continue;
        uint16_t part = (uint16_t)(c->key >> 8);
        item_add(&b, (StItem){ .at = c->at, .size = c->size, .count = c->count, .dir = b.part_dir[part], .part = part,
                               .type = (uint8_t)c->key }, NULL);
    }
    /* one block of names: the folders, then the files */
    size_t all = b.dirs.n + b.files.n;
    s->names = all < ST_NONE ? malloc((all ? all : 1) * sizeof *s->names) : NULL;
    if (!s->names || b.bad) goto fail;
    wmemcpy(s->names, b.dirs.s, b.dirs.n);
    if (b.files.n) wmemcpy(s->names + b.dirs.n, b.files.s, b.files.n);
    s->name_n = all;
    for (int i = 0; i < s->n; i++) if (s->items[i].name != ST_NONE) s->items[i].name += (uint32_t)b.dirs.n;
    if (s->n) qsort(s->items, (size_t)s->n, sizeof *s->items, by_time);
    s->ms = (uint32_t)(now_ms() - t0);
    s->at = unix_now();
    goto done;
fail:
    if (denied) *denied = no_root;
    while (sn) free(stack[--sn].path);
    st_scan_free(b.s);
    b.s = NULL;
done:
    free(stack);
    free(api);
    free(b.dirs.s);
    free(b.files.s);
    free(b.part_dir);
    free(b.cells);
    return b.s;
}

StScan *store_scan_merge(StScan *const *in, int n) {
    StScan *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->refs = 1;
    size_t names = 1, items = 0, dirs = 1;
    for (int k = 0; k < n; k++) {
        names += in[k]->name_n + wcslen(in[k]->root) + 1;
        items += (size_t)in[k]->n;
        dirs += (size_t)in[k]->dir_n;
    }
    s->root = w_dup(L"");
    s->names = names < ST_NONE ? malloc(names * sizeof *s->names) : NULL;
    s->items = malloc((items ? items : 1) * sizeof *s->items);
    s->dirs = malloc(dirs * sizeof *s->dirs);
    s->parts = calloc((size_t)n + 1, sizeof *s->parts);
    if (!s->root || !s->names || !s->items || !s->dirs || !s->parts || items > INT32_MAX) { st_scan_free(s); return NULL; }
    s->names[0] = 0;
    s->name_n = 1;
    s->dirs[0] = (StDir){ ST_NONE, 0 };
    s->dir_n = 1;
    s->part_n = n + 1;
    for (int k = 0; k < n; k++) {
        const StScan *a = in[k];
        uint32_t root = (uint32_t)s->name_n, dir0 = (uint32_t)s->dir_n;
        size_t len = wcslen(a->root) + 1;
        wmemcpy(s->names + s->name_n, a->root, len);
        s->name_n += len;
        uint32_t name0 = (uint32_t)s->name_n;
        wmemcpy(s->names + s->name_n, a->names, a->name_n);
        s->name_n += a->name_n;
        for (int i = 0; i < a->dir_n; i++)
            s->dirs[s->dir_n++] = i ? (StDir){ a->dirs[i].parent + dir0, a->dirs[i].name + name0 } : (StDir){ 0, root };
        for (int i = 0; i < a->n; i++) {
            StItem it = a->items[i];
            it.dir += dir0;
            if (it.name != ST_NONE) it.name += name0;
            it.part = (uint16_t)(k + 1);
            s->items[s->n++] = it;
        }
        s->parts[k + 1] = (StPart){ root, (uint32_t)a->files, a->bytes };
        s->bytes += a->bytes;
        s->files += a->files;
        s->folders += a->folders;
        s->skipped += a->skipped;
        s->ms += a->ms;
        if (!s->at || a->at < s->at) s->at = a->at;
    }
    if (s->n) qsort(s->items, (size_t)s->n, sizeof *s->items, by_time);
    return s;
}

/* ---- the places --------------------------------------------------------------------------------------------- */

#define MAX_PLACES 64
#define KEPT_FOLDERS 24
#define KEPT_SCANS 3
#define DRIVES 26
#define SAMPLE_MS 300000u               /* the drives, always */
#define LIVE_MS 15000u                  /* a drive that the window shows */
#define NEW_DRIVE_MS 1000u              /* This PC waits this long for the first answer of a drive */
#define SETTLE_MS 150u                  /* a folder must stay this long before a scan */
#define PART_MIN 1000000u
#define MAX_KNOWN 400
#define COARSE 160                      /* the steps of the saved estimate, and of the one from a scan in memory */
#define FINE 1500

typedef struct Known { char *name; uint64_t bytes; } Known;

typedef struct Place {
    StoreKind kind;
    wchar_t *path;
    /* the state thread only */
    char key[64];
    bool loaded;
    bool away;                          /* the folder or the drive was not there at the load, so the key is only its path */
    StPoint *rec, *base;
    int rec_n, rec_cap, base_n;
    StChange *ch;
    int ch_n;
    StNote *notes;
    int note_n;
    Known *known;
    int known_n;
    uint64_t limit;
    bool told;                          /* the message of the limit came. A size near the limit gives one message only */
    StPoint now;
    bool has_now;
    StScan *scan;
    uint64_t sampled_ms;                /* the last answer of the drive */
    PlatWatch *watch;
    bool changed;                       /* the data must be made again */
    bool outside;                       /* a network drive or a disc: a window can show it, but it is not a part of This PC */
    bool tried;                         /* the past of the drive had its scan in this run */
    /* with the lock */
    StoreData *data;
    bool ready, manual, failed, tracked;
    bool cur, detail;
    uint64_t cur_ms, used_ms;
    bool queued, scanning, forced, again;   /* again: Calculate, so the estimate is made again */
    bool reading;                       /* a DriveRead of this drive runs */
    bool has_done, done_denied;
    StScan *done;
    uint64_t done_total, done_free;     /* the space of the drive after its scan. 0: no answer */
    uint64_t dirty0, dirty1;            /* the first and the last change since the last scan (ms) */
    uint64_t scan_end;
    uint32_t scan_ms;
    uint64_t scan_began;
    int64_t scan_at;                    /* the last complete scan, unix */
} Place;

typedef enum Op { OP_LIMIT, OP_TRACK, OP_NOTE, OP_CLEAR } Op;
typedef struct Order {
    struct Order *next;
    Op op;
    StoreKind kind;
    wchar_t *path;
    uint64_t n;
    char *text;
} Order;

/* The values of a drive, from a thread of its own. A disk that sleeps, or a volume that Windows mounts again, can hold a call for
 * 10 seconds or more. The state thread must not wait for it: the folders and the other drives would wait too. */
typedef struct DriveRead {
    struct DriveRead *next;             /* the state thread only */
    wchar_t *path;
    bool any;                           /* a window shows the drive, so its type does not matter */
    uint64_t start;
    PlatDriveType type;
    bool has_id;
    uint64_t volume, total, free_;      /* total 0: no answer */
    /* with the lock */
    bool done, orphan;                  /* orphan: store_free did not wait. The thread frees it */
} DriveRead;

typedef struct Alert { wchar_t *path; StoreKind kind; uint64_t used, limit; } Alert;

static PlatLock lock = PLAT_LOCK_INIT;
static struct {
    bool on;
    volatile long quit;
    void (*wake)(void);
    PlatThread *state, *scanner;
    PlatEvent *ev, *scan_ev;
    Place *p[MAX_PLACES];
    int n;
    struct { StoreKind kind; wchar_t *path; bool detail; } show[2];
    bool show_new;                      /* store_show was called, and the state thread did not see it yet */
    Order *orders, **orders_end;
    PlatAtomic cancel;
    Place *scanning;
    uint64_t prog_files, prog_bytes;
    volatile long rev;
    int count;
    Alert alerts[8];
    int alert_n;
    bool tick, busy;                    /* busy: the state thread works */
    bool again_all;                     /* a setting changed: all data must be made again */
    /* the state thread only */
    uint64_t sampled, daily;
    bool first;                         /* the drives were asked one time */
    DriveRead *reads;
    Order *held;                        /* the orders for a drive that did not answer yet, in their order */
    StScan *pc_from[DRIVES], *pc_scan;  /* the scans that pc_scan came from (references) */
    int pc_from_n;
} S;

static volatile long slow_ms;
void store_slow_drives(uint32_t ms) { plat_atomic_set((PlatAtomic *)&slow_ms, (long)ms); }

static void changed(void) {
    plat_atomic_inc((PlatAtomic *)&S.rev);
    if (S.wake) S.wake();
}

uint64_t store_revision(void) { return (uint64_t)plat_atomic_get((PlatAtomic *)&S.rev); }
bool store_past_on(void) { return db_get_bool("storage.past", true); }
void store_past_set(bool on) {
    db_set_bool("storage.past", on);
    if (!S.on) return;
    plat_lock(&lock);
    S.again_all = true;
    plat_unlock(&lock);
    plat_event_set(S.ev);
}

void store_data_free(StoreData *d) {
    if (!d || plat_atomic_dec(&d->refs) > 0) return;
    free(d->path);
    free(d->pts);
    st_scan_free(d->scan);
    for (int i = 0; i < d->change_n; i++) free(d->changes[i].name);
    free(d->changes);
    for (int i = 0; i < d->note_n; i++) free(d->notes[i].text);
    free(d->notes);
    free(d);
}

static char *dup8(const char *s) {
    size_t k = strlen(s) + 1;
    char *d = malloc(k);
    if (d) memcpy(d, s, k);
    return d;
}

/* with the lock */
static Place *find(StoreKind kind, const wchar_t *path) {
    for (int i = 0; i < S.n; i++)
        if (S.p[i]->kind == kind && (kind == STORE_PC || !plat_path_cmp(S.p[i]->path, path))) return S.p[i];
    return NULL;
}

static void clear_saved(Place *p) {     /* what comes from the database */
    free(p->rec);
    free(p->base);
    p->rec = p->base = NULL;
    p->rec_n = p->rec_cap = p->base_n = 0;
    for (int i = 0; i < p->ch_n; i++) free(p->ch[i].name);
    free(p->ch);
    p->ch = NULL;
    p->ch_n = 0;
    for (int i = 0; i < p->note_n; i++) free(p->notes[i].text);
    free(p->notes);
    p->notes = NULL;
    p->note_n = 0;
    for (int i = 0; i < p->known_n; i++) free(p->known[i].name);
    free(p->known);
    p->known = NULL;
    p->known_n = 0;
}

static void place_free(Place *p) {
    clear_saved(p);
    if (p->watch) plat_watch_close(p->watch);
    st_scan_free(p->scan);
    st_scan_free(p->done);
    store_data_free(p->data);
    free(p->path);
    free(p);
}

/* State thread, without the lock. A folder that nobody looked at goes when there are many. One with a daily record stays. */
static Place *place(StoreKind kind, const wchar_t *path) {
    Place *old = NULL;
    plat_lock(&lock);
    Place *p = find(kind, path);
    if (!p) {
        int folders = 0, at = -1;
        for (int i = 0; i < S.n; i++) {
            Place *q = S.p[i];
            if (q->kind != STORE_FOLDER || q->tracked) continue;
            folders++;
            if (q->cur || q->queued || q->scanning || q->has_done) continue;
            if (at < 0 || q->used_ms < S.p[at]->used_ms) at = i;
        }
        if ((folders >= KEPT_FOLDERS || S.n == MAX_PLACES) && at >= 0) {
            old = S.p[at];
            S.p[at] = S.p[--S.n];
        }
        if (S.n < MAX_PLACES && (p = calloc(1, sizeof *p)) != NULL) {
            p->kind = kind;
            p->path = w_dup(path);
            p->used_ms = now_ms();
            if (p->path) S.p[S.n++] = p;
            else { free(p); p = NULL; }
        }
    }
    plat_unlock(&lock);
    if (old) place_free(old);
    return p;
}

/* ---- the database ------------------------------------------------------------------------------------------- */

static void bind_key(sqlite3_stmt *st, const char *key) { sqlite3_bind_text(st, 1, key, -1, SQLITE_TRANSIENT); }

static bool load_job(sqlite3 *db, void *ctx) {
    Place *p = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT at, used, total, files, source FROM storage_points WHERE key=? ORDER BY at", -1, &st,
                           NULL) != SQLITE_OK) return false;
    bind_key(st, p->key);
    int cap[2] = { 0 };
    while (sqlite3_step(st) == SQLITE_ROW) {
        StPoint q = { sqlite3_column_int64(st, 0), (uint64_t)sqlite3_column_int64(st, 1), (uint64_t)sqlite3_column_int64(st, 2),
                      (uint64_t)sqlite3_column_int64(st, 3), (uint8_t)(sqlite3_column_int(st, 4) != 0) };
        StPoint **a = q.src ? &p->rec : &p->base;
        int *n = q.src ? &p->rec_n : &p->base_n;
        if (*n == cap[q.src]) {
            int c = cap[q.src] ? cap[q.src] * 2 : 256;
            StPoint *g = realloc(*a, sizeof *g * (size_t)c);
            if (!g) break;
            *a = g;
            cap[q.src] = c;
        }
        (*a)[(*n)++] = q;
    }
    p->rec_cap = cap[1];
    sqlite3_finalize(st);
    if (sqlite3_prepare_v2(db, "SELECT at, delta, bytes, name FROM storage_parts WHERE key=? ORDER BY at", -1, &st, NULL) ==
        SQLITE_OK) {
        bind_key(st, p->key);
        int c = 0;
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *name = (const char *)sqlite3_column_text(st, 3);
            char *d = name ? dup8(name) : NULL;
            if (!d) continue;
            if (p->ch_n == c) {
                StChange *g = realloc(p->ch, sizeof *g * (size_t)(c = c ? c * 2 : 64));
                if (!g) { free(d); break; }
                p->ch = g;
            }
            p->ch[p->ch_n++] = (StChange){ sqlite3_column_int64(st, 0), sqlite3_column_int64(st, 1),
                                           (uint64_t)sqlite3_column_int64(st, 2), d };
        }
        sqlite3_finalize(st);
    }
    if (sqlite3_prepare_v2(db, "SELECT at, text FROM storage_notes WHERE key=? ORDER BY at", -1, &st, NULL) == SQLITE_OK) {
        bind_key(st, p->key);
        while (sqlite3_step(st) == SQLITE_ROW) {
            StNote *g = realloc(p->notes, sizeof *g * (size_t)(p->note_n + 1));
            if (!g) break;
            p->notes = g;
            const char *t = (const char *)sqlite3_column_text(st, 1);
            char *d = dup8(t ? t : "");
            if (d) p->notes[p->note_n++] = (StNote){ sqlite3_column_int64(st, 0), d };
        }
        sqlite3_finalize(st);
    }
    if (sqlite3_prepare_v2(db, "SELECT tracked, size_limit, scanned_at FROM storage_places WHERE key=?", -1, &st, NULL) ==
        SQLITE_OK) {
        bind_key(st, p->key);
        if (sqlite3_step(st) == SQLITE_ROW) {
            p->tracked = sqlite3_column_int(st, 0) != 0;
            p->limit = (uint64_t)sqlite3_column_int64(st, 1);
            p->scan_at = sqlite3_column_int64(st, 2);
        }
        sqlite3_finalize(st);
    }
    return true;
}

typedef struct Save {                   /* one write. NULL and 0 parts are not written */
    char key[64];
    char *path;
    bool place;                         /* the row of storage_places */
    bool tracked;
    uint64_t limit;
    int64_t scan_at;
    bool new_base;                      /* the old estimate goes first */
    StPoint *pts;
    int n;
    StChange *ch;
    int ch_n;
    bool note;
    int64_t note_at;
    char *text;
} Save;

static bool save_job(sqlite3 *db, void *ctx) {
    Save *s = ctx;
    sqlite3_stmt *st;
    bool ok = true;
    if (s->place && sqlite3_prepare_v2(db, "INSERT INTO storage_places(key,path,tracked,size_limit,scanned_at,seen_at) "
                                       "VALUES(?,?,?,?,?,?) ON CONFLICT(key) DO UPDATE SET path=excluded.path, "
                                       "tracked=excluded.tracked, size_limit=excluded.size_limit, scanned_at=excluded.scanned_at, "
                                       "seen_at=excluded.seen_at", -1, &st, NULL) == SQLITE_OK) {
        bind_key(st, s->key);
        sqlite3_bind_text(st, 2, s->path ? s->path : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 3, s->tracked);
        sqlite3_bind_int64(st, 4, (sqlite3_int64)s->limit);
        sqlite3_bind_int64(st, 5, s->scan_at);
        sqlite3_bind_int64(st, 6, unix_now());
        ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_finalize(st);
    }
    if (s->new_base && sqlite3_prepare_v2(db, "DELETE FROM storage_points WHERE key=? AND source=0", -1, &st, NULL) == SQLITE_OK) {
        bind_key(st, s->key);
        ok = sqlite3_step(st) == SQLITE_DONE && ok;
        sqlite3_finalize(st);
    }
    if (s->n && sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO storage_points(key,at,used,total,files,source) VALUES(?,?,?,?,?,?)",
                                   -1, &st, NULL) == SQLITE_OK) {
        for (int i = 0; i < s->n; i++) {
            bind_key(st, s->key);
            sqlite3_bind_int64(st, 2, s->pts[i].at);
            sqlite3_bind_int64(st, 3, (sqlite3_int64)s->pts[i].used);
            sqlite3_bind_int64(st, 4, (sqlite3_int64)s->pts[i].total);
            sqlite3_bind_int64(st, 5, (sqlite3_int64)s->pts[i].files);
            sqlite3_bind_int(st, 6, s->pts[i].src);
            ok = sqlite3_step(st) == SQLITE_DONE && ok;
            sqlite3_reset(st);
        }
        sqlite3_finalize(st);
    }
    if (s->ch_n && sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO storage_parts(key,at,name,bytes,delta) VALUES(?,?,?,?,?)", -1, &st,
                                      NULL) == SQLITE_OK) {
        for (int i = 0; i < s->ch_n; i++) {
            bind_key(st, s->key);
            sqlite3_bind_int64(st, 2, s->ch[i].at);
            sqlite3_bind_text(st, 3, s->ch[i].name, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 4, (sqlite3_int64)s->ch[i].bytes);
            sqlite3_bind_int64(st, 5, s->ch[i].delta);
            ok = sqlite3_step(st) == SQLITE_DONE && ok;
            sqlite3_reset(st);
        }
        sqlite3_finalize(st);
    }
    if (s->note && sqlite3_prepare_v2(db, s->text && *s->text ? "INSERT OR REPLACE INTO storage_notes(key,at,text) VALUES(?,?,?)" :
                                      "DELETE FROM storage_notes WHERE key=? AND at=?", -1, &st, NULL) == SQLITE_OK) {
        bind_key(st, s->key);
        sqlite3_bind_int64(st, 2, s->note_at);
        if (s->text && *s->text) sqlite3_bind_text(st, 3, s->text, -1, SQLITE_TRANSIENT);
        ok = sqlite3_step(st) == SQLITE_DONE && ok;
        sqlite3_finalize(st);
    }
    return ok;
}

static void save_free(void *ctx) {
    Save *s = ctx;
    for (int i = 0; i < s->ch_n; i++) free(s->ch[i].name);
    free(s->ch);
    free(s->pts);
    free(s->path);
    free(s->text);
    free(s);
}

static Save *save_new(const Place *p) {
    Save *s = calloc(1, sizeof *s);
    if (s) memcpy(s->key, p->key, sizeof s->key);
    return s;
}

static void save_place(const Place *p) {
    Save *s = save_new(p);
    if (!s) return;
    s->path = u8_dup_w(p->path);
    s->place = true;
    s->tracked = p->tracked;
    s->limit = p->limit;
    s->scan_at = p->scan_at;
    db_post(save_job, s, save_free);
}

/* Old recorded points become fewer: one for each hour after 7 days, one for each day after 90 days. */
static bool thin_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    long long now = unix_now();
    static const struct { int days, bucket; } rule[2] = { { 7, 3600 }, { 90, 86400 } };
    char sql[640];
    for (int i = 0; i < 2; i++) {
        snprintf(sql, sizeof sql,
                 "DELETE FROM storage_points WHERE source=1 AND at < %lld AND EXISTS (SELECT 1 FROM storage_points q WHERE "
                 "q.key = storage_points.key AND q.source=1 AND q.at > storage_points.at AND q.at < %lld AND "
                 "q.at / %d = storage_points.at / %d) AND EXISTS (SELECT 1 FROM storage_points r WHERE "
                 "r.key = storage_points.key AND r.source=1 AND r.at < storage_points.at)",
                 now - rule[i].days * 86400ll, now - rule[i].days * 86400ll, rule[i].bucket, rule[i].bucket);
        if (sqlite3_exec(db, sql, NULL, NULL, NULL) != SQLITE_OK) return false;
    }
    /* folders that nobody opened for a year */
    snprintf(sql, sizeof sql,
             "DELETE FROM storage_places WHERE seen_at < %lld AND tracked=0 AND size_limit=0 AND key LIKE 'dir:%%' "
             "AND NOT EXISTS (SELECT 1 FROM storage_notes n WHERE n.key = storage_places.key)", now - 365 * 86400ll);
    if (sqlite3_exec(db, sql, NULL, NULL, NULL) != SQLITE_OK) return false;
    return sqlite3_exec(db, "DELETE FROM storage_points WHERE key NOT IN (SELECT key FROM storage_places);"
                            "DELETE FROM storage_parts WHERE key NOT IN (SELECT key FROM storage_places);", NULL, NULL,
                        NULL) == SQLITE_OK;
}

static bool clear_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    return sqlite3_exec(db, "DELETE FROM storage_points; DELETE FROM storage_parts; DELETE FROM storage_places WHERE tracked=0 AND "
                            "size_limit=0; UPDATE storage_places SET scanned_at=0;", NULL, NULL, NULL) == SQLITE_OK;
}

static bool count_job(sqlite3 *db, void *ctx) {
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT COUNT(DISTINCT key) FROM storage_points", -1, &st, NULL) != SQLITE_OK) return false;
    if (sqlite3_step(st) == SQLITE_ROW) *(int *)ctx = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    return true;
}

typedef struct Tracked { wchar_t *path[16]; bool drive[16]; int n; } Tracked;
static bool tracked_job(sqlite3 *db, void *ctx) {
    Tracked *t = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT path, key FROM storage_places WHERE tracked=1 AND key<>'pc' LIMIT 16", -1, &st, NULL) != SQLITE_OK) return false;
    while (sqlite3_step(st) == SQLITE_ROW && t->n < 16) {
        const char *k = (const char *)sqlite3_column_text(st, 1);
        t->drive[t->n] = k && !strncmp(k, "vol:", 4);
        t->path[t->n] = w_dup_u8((const char *)sqlite3_column_text(st, 0));
        if (t->path[t->n]) t->n++;
    }
    sqlite3_finalize(st);
    return true;
}

/* ---- the data of a place ------------------------------------------------------------------------------------ */

static StoreData *data_new(const Place *p) {
    StoreData *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->refs = 1;
    d->kind = p->kind;
    d->path = w_dup(p->path);
    d->limit = p->limit;
    d->tracked = p->tracked;
    d->changes = p->ch_n ? calloc((size_t)p->ch_n, sizeof *d->changes) : NULL;
    for (int i = 0; d->changes && i < p->ch_n; i++) {
        if (!p->ch[i].delta) continue;      /* the first scan: nothing changed yet */
        StChange c = p->ch[i];
        if ((c.name = dup8(c.name)) != NULL) d->changes[d->change_n++] = c;
    }
    d->notes = p->note_n ? calloc((size_t)p->note_n, sizeof *d->notes) : NULL;
    for (int i = 0; d->notes && i < p->note_n; i++) {
        StNote c = p->notes[i];
        if ((c.text = dup8(c.text)) != NULL) d->notes[d->note_n++] = c;
    }
    return d;
}

static void publish(Place *p, StoreData *d) {
    plat_lock(&lock);
    StoreData *old = p->data;
    p->data = d;
    p->ready = true;
    p->changed = false;
    plat_unlock(&lock);
    store_data_free(old);
    changed();
}

static void rebuild(Place *p) {
    StoreData *d = data_new(p);
    if (!d) return;
    if (p->has_now) {
        d->used = p->now.used;
        d->total = p->now.total;
    } else if (p->rec_n) {
        d->used = p->rec[p->rec_n - 1].used;
        d->total = p->rec[p->rec_n - 1].total;
    }
    d->scan = st_scan_ref(p->scan);
    d->recorded_from = p->rec_n ? p->rec[0].at : p->has_now ? p->now.at : 0;
    const StPoint *now = p->has_now ? &p->now : p->rec_n ? &p->rec[p->rec_n - 1] : NULL;
    if (now) {
        bool past = store_past_on();
        StPoint *fine = NULL;
        int n = st_build(p->rec, p->rec_n, past ? p->scan : NULL, now, FINE, &fine);
        /* The saved estimate knows files that went away later. It wins when the two are not nearly the same. */
        if (past && p->base_n && p->rec_n && !(p->scan && st_close(p->base, p->base_n, fine, n, 0.01))) {
            int from = 0;
            while (from < n && fine[from].at < p->rec[0].at) from++;
            StPoint *both = malloc(sizeof *both * (size_t)(p->base_n + n - from + 1));
            if (both) {
                int c = 0;
                for (int i = 0; i < p->base_n; i++) if (p->base[i].at < p->rec[0].at) both[c++] = p->base[i];
                for (int i = from; i < n; i++) both[c++] = fine[i];
                free(fine);
                fine = both;
                n = c;
            }
        }
        d->pts = fine;
        d->n = n;
    }
    publish(p, d);
}

/* The message of the limit: when the size goes over it, and again only after the size was clearly below it. */
static void check_limit(Place *p, uint64_t before, uint64_t used) {
    if (!p->limit || used < p->limit - p->limit / 50) p->told = false;
    if (!p->limit || p->told || before >= p->limit || used < p->limit) return;
    p->told = true;
    plat_lock(&lock);
    if (S.alert_n < countof(S.alerts))
        S.alerts[S.alert_n++] = (Alert){ w_dup(p->kind == STORE_PC ? L"" : p->path), p->kind, used, p->limit };
    plat_unlock(&lock);
}

static void rebuild_pc(Place *pc) {
    StoreData *d = data_new(pc);
    if (!d) return;
    const StPoint *in[DRIVES];
    int n[DRIVES], c = 0;
    StScan *scans[DRIVES];
    int sn = 0;
    StoreData *hold[DRIVES];
    int hn = 0;
    plat_lock(&lock);
    for (int i = 0; i < S.n; i++) {
        Place *q = S.p[i];
        if (q->kind != STORE_DRIVE || q->outside || !q->has_now || !q->data || hn == DRIVES) continue;
        hold[hn] = q->data;
        plat_atomic_inc(&q->data->refs);
        hn++;
    }
    plat_unlock(&lock);
    for (int i = 0; i < hn; i++) {
        in[c] = hold[i]->pts;
        n[c++] = hold[i]->n;
        d->used += hold[i]->used;
        d->total += hold[i]->total;
        if (hold[i]->scan) scans[sn++] = hold[i]->scan;
        if (hold[i]->recorded_from && (!d->recorded_from || hold[i]->recorded_from < d->recorded_from))
            d->recorded_from = hold[i]->recorded_from;
    }
    d->n = st_combine(in, n, c, &d->pts);
    bool same = sn == S.pc_from_n && !memcmp(scans, S.pc_from, sizeof *scans * (size_t)sn);
    if (!pc->detail || !same) {         /* the files of all drives only for the large view */
        for (int i = 0; i < S.pc_from_n; i++) st_scan_free(S.pc_from[i]);
        S.pc_from_n = 0;
        st_scan_free(S.pc_scan);
        S.pc_scan = NULL;
        if (pc->detail && sn && (S.pc_scan = store_scan_merge(scans, sn)) != NULL)
            for (int i = 0; i < sn; i++) S.pc_from[S.pc_from_n++] = st_scan_ref(scans[i]);
    }
    d->scan = st_scan_ref(S.pc_scan);
    for (int i = 0; i < hn; i++) store_data_free(hold[i]);
    /* A drive that came or went is not a change of the used space. */
    uint64_t before = pc->has_now && pc->now.total == d->total ? pc->now.used : d->used;
    check_limit(pc, before, d->used);
    pc->now = (StPoint){ .at = unix_now(), .used = d->used, .total = d->total, .src = ST_RECORDED };
    pc->has_now = d->n > 0;
    publish(pc, d);
}

/* A new value of a folder or a drive. */
static void sample(Place *p, StPoint now) {
    /* The clock was ahead for some time: points from the future would stop the record until that time. The database keeps
     * them. When all points are newer than now, the clock is wrong now. */
    if (p->rec_n && p->rec[0].at <= now.at)
        while (p->rec[p->rec_n - 1].at > now.at + 3600) p->rec_n--, p->changed = true;
    const StPoint *last = p->rec_n ? &p->rec[p->rec_n - 1] : NULL;
    uint64_t before = p->has_now ? p->now.used : last ? last->used : now.used;
    check_limit(p, before, now.used);
    if (!p->has_now || p->now.used != now.used || p->now.total != now.total) p->changed = true;
    p->now = now;
    p->has_now = true;
    if (!st_keep(last, &now)) return;
    if (p->rec_n == p->rec_cap) {
        int cap = p->rec_cap ? p->rec_cap * 2 : 64;
        StPoint *g = realloc(p->rec, sizeof *g * (size_t)cap);
        if (!g) return;
        p->rec = g;
        p->rec_cap = cap;
    }
    p->rec[p->rec_n++] = now;
    p->changed = true;
    if (p->rec_n == 1) save_place(p);
    Save *s = save_new(p);
    if (!s) return;
    s->pts = malloc(sizeof *s->pts);
    if (s->pts) { s->pts[0] = now; s->n = 1; }
    db_post(save_job, s, save_free);
}

static bool drive_value(Place *p, uint64_t total, uint64_t free_) {     /* total 0: the drive gave no answer */
    p->sampled_ms = now_ms();
    if (!total) {
        if (p->has_now) p->changed = true;
        p->has_now = false;
        return false;
    }
    sample(p, (StPoint){ .at = unix_now(), .used = total - free_, .total = total, .src = ST_RECORDED });
    return true;
}

static void parts_changed(Place *p, const StScan *s, int64_t at) {
    bool first = p->known_n == 0 && !p->scan_at;       /* small subfolders have no row: a later scan is not the first */
    Save *w = save_new(p);
    if (!w) return;
    w->ch = calloc((size_t)MAX_KNOWN * 2, sizeof *w->ch);
    bool *seen = calloc(MAX_KNOWN + 1, sizeof *seen);
    if (!w->ch || !seen) { free(seen); save_free(w); return; }
    int had = p->known_n;
    /* The time is a part of the key of a row: two scans of one second get different times. */
    if (p->ch_n && at <= p->ch[p->ch_n - 1].at) at = p->ch[p->ch_n - 1].at + 1;
    for (int i = 0; i < s->part_n && w->ch_n < MAX_KNOWN; i++) {
        char name[1024];
        u8_from_w(name, sizeof name, i ? s->names + s->parts[i].name : L"", -1);   /* "": the files directly in the folder */
        int k = 0;
        while (k < had && strcmp(p->known[k].name, name)) k++;
        uint64_t was = 0, is = s->parts[i].bytes;
        if (k < had) { seen[k] = true; was = p->known[k].bytes; }
        uint64_t d = is > was ? is - was : was - is;
        if (d < PART_MIN) continue;
        if (k == had) {
            if (p->known_n == MAX_KNOWN) continue;
            Known *g = realloc(p->known, sizeof *g * (size_t)(p->known_n + 1));
            char *nm = g ? dup8(name) : NULL;
            if (g) p->known = g;
            if (!nm) continue;
            k = p->known_n++;
            p->known[k].name = nm;
            seen[k] = true;
        }
        p->known[k].bytes = is;
        char *nm = dup8(name);
        if (nm) w->ch[w->ch_n++] = (StChange){ at, first ? 0 : (int64_t)(is - was), is, nm };
    }
    for (int k = 0; k < had && w->ch_n < MAX_KNOWN * 2; k++) {        /* the folders that are gone */
        if (seen[k] || !p->known[k].bytes) continue;
        char *nm = dup8(p->known[k].name);
        if (nm) w->ch[w->ch_n++] = (StChange){ at, -(int64_t)p->known[k].bytes, 0, nm };
        p->known[k].bytes = 0;
    }
    free(seen);
    if (!w->ch_n) { save_free(w); return; }
    StChange *g = realloc(p->ch, sizeof *g * (size_t)(p->ch_n + w->ch_n));
    if (g) {
        p->ch = g;
        for (int i = 0; i < w->ch_n; i++) {
            StChange c = w->ch[i];
            if ((c.name = dup8(c.name)) != NULL) p->ch[p->ch_n++] = c;
        }
    }
    db_post(save_job, w, save_free);
}

static void known_from_changes(Place *p) {      /* the last size of each subfolder, after a load */
    for (int i = 0; i < p->ch_n; i++) {
        int k = 0;
        while (k < p->known_n && strcmp(p->known[k].name, p->ch[i].name)) k++;
        if (k == p->known_n) {
            if (p->known_n == MAX_KNOWN) continue;
            Known *g = realloc(p->known, sizeof *g * (size_t)(p->known_n + 1));
            if (!g) return;
            p->known = g;
            if (!(p->known[k].name = dup8(p->ch[i].name))) return;
            p->known_n++;
        }
        p->known[k].bytes = p->ch[i].bytes;
    }
}

/* A scan ended: the new value, the estimate of the past, the subfolders that changed. */
static void absorb(Place *p, StScan *s, bool again, uint64_t total, uint64_t free_) {
    st_scan_free(p->scan);
    p->scan = s;
    p->tried = true;
    if (p->kind == STORE_DRIVE) { if (!drive_value(p, total, free_)) return; }
    else sample(p, (StPoint){ .at = s->at, .used = s->bytes, .files = s->files, .src = ST_RECORDED });
    if ((!p->base_n || again) && p->rec_n) {
        StPoint *b = NULL;
        int n = st_build(p->rec, 1, s, &p->rec[0], COARSE, &b);
        /* The time is the key of a row: a point of the estimate at the same second would replace the recorded one. */
        while (n && (b[n - 1].src == ST_RECORDED || b[n - 1].at >= p->rec[0].at)) n--;
        Save *w = n ? save_new(p) : NULL;
        StPoint *copy = w ? malloc(sizeof *copy * (size_t)n) : NULL;
        if (copy) {
            /* The times are the key of a row: two points of one second would replace each other. */
            int c = 0;
            for (int i = 0; i < n; i++) {
                if (c && b[i].at <= copy[c - 1].at) copy[c - 1] = b[i];
                else copy[c++] = b[i];
            }
            memcpy(b, copy, sizeof *b * (size_t)c);
            free(p->base);
            p->base = b;
            p->base_n = c;
            w->pts = copy;
            w->n = c;
            w->new_base = true;
            db_post(save_job, w, save_free);
        } else {
            free(b);
            if (w) save_free(w);
        }
    }
    parts_changed(p, s, s->at);
    p->scan_at = s->at;
    save_place(p);
    p->changed = true;
}

/* ---- the state thread --------------------------------------------------------------------------------------- */

static void load_saved(Place *p, bool manual) {
    db_call(load_job, p);
    known_from_changes(p);
    p->loaded = true;
    plat_lock(&lock);
    p->manual = manual;
    plat_unlock(&lock);
    p->changed = true;
}

static void path_key(Place *p) {        /* a disk without identities: the path is the key */
    uint64_t h = 1469598103934665603ull;
    for (const wchar_t *c = p->path; *c; c++) h = (h ^ (uint64_t)*c) * 1099511628211ull;
    snprintf(p->key, sizeof p->key, "%s:path:%llx", p->kind == STORE_DRIVE ? "vol" : "dir", (unsigned long long)h);
}

static void load(Place *p) {            /* a folder or This PC. A drive gets its values from drive_main */
    PlatFileInfo f;
    bool manual = false;
    if (p->kind == STORE_PC) snprintf(p->key, sizeof p->key, "pc");
    else {
        wchar_t *api = malloc(sizeof *api * (PATH_CAP + 16));
        if (!api) return;
        path_for_api(api, PATH_CAP + 16, p->path);
        p->away = !plat_path_info(api, false, &f);
        if (!p->away) {
            int n = snprintf(p->key, sizeof p->key, "dir:%llx:", (unsigned long long)f.volume);
            bool wide = false;
            for (int i = 8; i < 16; i++) wide |= f.id[i] != 0;
            for (int i = 0; i < (wide ? 16 : 8); i++) n += snprintf(p->key + n, sizeof p->key - (size_t)n, "%02x", f.id[i]);
        } else path_key(p);
        free(api);
        manual = sizes_place(p->path) != SIZE_PLACE_LOCAL;
    }
    load_saved(p, manual);
}

/* The disk was away at the load: the saved state has another key. Read it when the disk can be there again. */
static void load_again(Place *p) {
    if (!p->away || !p->loaded) return;
    clear_saved(p);
    p->loaded = p->away = p->has_now = false;
    p->scan_at = 0;
}

static bool counted(PlatDriveType t) { return t == PLAT_DRIVE_FIXED || t == PLAT_DRIVE_REMOVABLE || t == PLAT_DRIVE_RAMDISK; }

static void read_free(DriveRead *r) {
    free(r->path);
    free(r);
}

static unsigned drive_main(void *arg) { /* one read of one drive. It uses no place, because store_free does not wait for it */
    DriveRead *r = arg;
    long ms = plat_atomic_get((PlatAtomic *)&slow_ms);
    if (ms) plat_sleep((uint32_t)ms);
    r->type = plat_drive_type(r->path);
    if (r->any || counted(r->type)) {
        PlatFileInfo f;
        wchar_t *api = malloc(sizeof *api * (PATH_CAP + 16));
        if (api) {
            path_for_api(api, PATH_CAP + 16, r->path);
            r->has_id = plat_path_info(api, false, &f);
            if (r->has_id) r->volume = f.volume;
        }
        free(api);
        if (!plat_disk_space(r->path, NULL, &r->total, &r->free_)) r->total = 0;
    }
    plat_lock(&lock);
    bool orphan = r->orphan;
    r->done = true;
    if (!orphan) plat_event_set(S.ev);
    plat_unlock(&lock);
    if (orphan) read_free(r);
    return 0;
}

/* Asks a drive for its values. A drive that did not answer yet is not asked again. */
static void drive_read(const wchar_t *path) {
    for (DriveRead *r = S.reads; r; r = r->next) if (!plat_path_cmp(r->path, path)) return;
    DriveRead *r = calloc(1, sizeof *r);
    if (!r) return;
    r->path = w_dup(path);
    r->start = now_ms();
    plat_lock(&lock);
    Place *p = find(STORE_DRIVE, path);
    r->any = p != NULL;
    if (p) p->reading = true;
    plat_unlock(&lock);
    if (r->path && plat_thread_detach(drive_main, r)) {
        r->next = S.reads;
        S.reads = r;
        return;
    }
    plat_lock(&lock);
    if (p) p->reading = false;
    plat_unlock(&lock);
    read_free(r);
}

/* The drives that answered. True while a new drive has a moment to answer, so that This PC does not grow drive by drive. */
static bool drives_take(void) {
    bool soon = false;
    uint64_t t = now_ms();
    for (DriveRead **at = &S.reads; *at;) {
        DriveRead *r = *at;
        plat_lock(&lock);
        bool done = r->done;
        Place *p = find(STORE_DRIVE, r->path);
        if (done && p) p->reading = false;
        plat_unlock(&lock);
        if (!done) {
            soon = soon || ((!p || !p->loaded) && t - r->start < NEW_DRIVE_MS);
            at = &r->next;
            continue;
        }
        *at = r->next;
        bool skipped = !r->any && !counted(r->type);    /* only its type was read */
        if (!p && !skipped) p = place(STORE_DRIVE, r->path);
        if (p && !skipped) {            /* a window can show a skipped drive since then: state_main asks again */
            p->outside = !counted(r->type);
            if (r->has_id) load_again(p);
            if (!p->loaded) {
                p->away = !r->has_id && !r->total;
                if (r->has_id) snprintf(p->key, sizeof p->key, "vol:%llx", (unsigned long long)r->volume);
                else path_key(p);
                load_saved(p, r->type != PLAT_DRIVE_FIXED);
            }
            drive_value(p, r->total, r->free_);
        }
        read_free(r);
    }
    return soon;
}

static void drives_update(void) {
    static wchar_t roots[DRIVES][PLAT_PATH_MAX];
    int n = plat_drive_roots(roots[0], PLAT_PATH_MAX, DRIVES);
    for (int i = 0; i < n; i++) drive_read(roots[i]);
    for (int i = 0; i < S.n; i++) {     /* a drive that went away */
        Place *p = S.p[i];
        if (p->kind == STORE_DRIVE && p->has_now && p->sampled_ms + SAMPLE_MS / 2 <= now_ms()) drive_read(p->path);
    }
}

static bool order_run(Order *o) {       /* false: the drive did not answer yet, so the order must wait */
    if (o->op == OP_CLEAR) {
        db_call(clear_job, NULL);
        for (int i = 0; i < S.n; i++) {
            Place *p = S.p[i];
            clear_saved(p);
            p->loaded = p->has_now = p->tried = false;
            st_scan_free(p->scan);
            p->scan = NULL;
            plat_lock(&lock);
            p->scan_end = 0;
            p->scan_at = 0;
            plat_unlock(&lock);
        }
        db_call(count_job, &S.count);
        return true;
    }
    Place *p = place(o->kind, o->path);
    if (!p) return true;
    if (!p->loaded && p->kind == STORE_DRIVE) return false;
    if (!p->loaded) load(p);
    if (o->op == OP_LIMIT) p->limit = o->n, p->told = false;
    else if (o->op == OP_TRACK) p->tracked = o->n != 0;
    else {
        int64_t at = (int64_t)o->n;
        int k = 0;
        while (k < p->note_n && p->notes[k].at < at) k++;
        bool same = k < p->note_n && p->notes[k].at == at;
        if (same) {
            free(p->notes[k].text);
            memmove(&p->notes[k], &p->notes[k + 1], sizeof *p->notes * (size_t)(p->note_n - k - 1));
            p->note_n--;
        }
        if (o->text && *o->text) {
            StNote *g = realloc(p->notes, sizeof *g * (size_t)(p->note_n + 1));
            char *t = g ? dup8(o->text) : NULL;
            if (g) p->notes = g;
            if (t) {
                memmove(&p->notes[k + 1], &p->notes[k], sizeof *p->notes * (size_t)(p->note_n - k));
                p->notes[k] = (StNote){ at, t };
                p->note_n++;
            }
        }
        Save *s = save_new(p);
        if (s) {
            s->note = true;
            s->note_at = at;
            s->text = dup8(o->text ? o->text : "");
            db_post(save_job, s, save_free);
        }
    }
    save_place(p);
    p->changed = true;
    return true;
}

static bool any_scan;                   /* a scan was asked for since the start */

static void queue(Place *p) {           /* with the lock */
    any_scan = true;
    p->queued = true;
    plat_event_set(S.scan_ev);
}

/* Which places need a scan. Gives the time until the next look, in ms. */
static uint32_t plan(void) {
    uint64_t now = now_ms();
    int64_t wall = unix_now();
    uint32_t next = 60000;
    bool past = store_past_on(), new_scan = false;
    plat_lock(&lock);
    Place *pc = find(STORE_PC, L"");
    bool pc_cur = pc && pc->cur, pc_detail = pc_cur && pc->detail;
    for (int i = 0; i < S.n; i++) {
        Place *p = S.p[i];
        if (p->kind == STORE_PC || p->queued || p->scanning || p->has_done || !p->loaded || p->failed) continue;
        bool cur = p->cur || (p->kind == STORE_DRIVE && pc_cur && p->has_now);
        uint64_t since = p->cur ? p->cur_ms : pc_cur ? pc->cur_ms : 0;
        bool detail = p->detail || pc_detail;
        int64_t age = p->scan_at > wall + 60 ? INT32_MAX : wall - p->scan_at;      /* a scan from the future: the clock was wrong */
        if (p->tracked && age > 20 * 3600 && !p->manual) { p->forced = true; queue(p); new_scan = true; continue; }
        if (!cur || p->manual) continue;
        bool want = false;
        uint32_t settle = p->kind == STORE_DRIVE && !detail ? 2500 : any_scan ? SETTLE_MS : 0;      /* the folder of a start is not one on the way to another */
        if (p->kind == STORE_DRIVE) want = !p->scan && !p->tried && (detail || (past && !p->base_n));
        else if (!p->scan) want = detail || !p->rec_n || age > 600;
        else {
            uint32_t rest = p->scan_ms > 750 ? p->scan_ms * 20 : 15000;     /* a scan takes 5% of the time at most */
            if (p->dirty0) {
                uint64_t due = p->dirty1 + 2000 < p->dirty0 + 60000 ? p->dirty1 + 2000 : p->dirty0 + 60000;
                if (due < p->scan_end + rest) due = p->scan_end + rest;
                if (now >= due) want = true;
                else if (due - now < next) next = (uint32_t)(due - now);
            } else if (since > p->scan_end) want = age > (p->scan_ms > 5000 ? 1800 : 300);
        }
        if (!want) continue;
        if (now < since + settle) {
            if (since + settle - now < next) next = (uint32_t)(since + settle - now);
            continue;
        }
        queue(p);
        new_scan = true;
    }
    bool live = pc_cur;
    for (int i = 0; i < S.n; i++) live = live || (S.p[i]->kind == STORE_DRIVE && S.p[i]->cur);
    plat_unlock(&lock);
    if (live && next > LIVE_MS) next = LIVE_MS;
    if (new_scan) changed();
    return next;
}

static void show_update(void) {
    for (int k = 0; k < 2; k++) {
        plat_lock(&lock);
        StoreKind kind = S.show[k].kind;
        wchar_t *path = kind != STORE_NONE ? w_dup(S.show[k].path ? S.show[k].path : L"") : NULL;
        plat_unlock(&lock);
        if (path) place(kind, path);
        free(path);
    }
    plat_lock(&lock);
    for (int i = 0; i < S.n; i++) {
        Place *p = S.p[i];
        bool cur = false, detail = false;
        for (int k = 0; k < 2; k++) {
            if (S.show[k].kind != p->kind || (p->kind != STORE_PC && plat_path_cmp(S.show[k].path, p->path))) continue;
            cur = true;
            detail = detail || S.show[k].detail;
        }
        if (cur && !p->cur) { p->cur_ms = now_ms(); p->failed = false; load_again(p); }
        if (cur) p->used_ms = now_ms();
        if (p->kind == STORE_PC && detail != p->detail) p->changed = true;
        p->cur = cur;
        p->detail = detail;
    }
    plat_unlock(&lock);
    /* The scans of the folders that the window does not show take memory: the last ones stay. */
    for (;;) {
        int held = 0;
        Place *old = NULL;
        Place *pc = NULL;
        for (int i = 0; i < S.n; i++) if (S.p[i]->kind == STORE_PC) pc = S.p[i];
        for (int i = 0; i < S.n; i++) {
            Place *p = S.p[i];
            if (!p->scan || p->cur || (p->kind == STORE_DRIVE && pc && pc->detail)) continue;
            held++;
            if (!old || p->used_ms < old->used_ms) old = p;
        }
        if (held <= KEPT_SCANS) break;
        st_scan_free(old->scan);
        old->scan = NULL;
        old->tried = false;             /* the large view can ask for it again */
        old->changed = true;
    }
}

static unsigned state_main(void *arg) {
    (void)arg;
    db_post(thin_job, NULL, NULL);
    db_call(count_job, &S.count);
    S.daily = now_ms();
    Tracked tr = { 0 };
    db_call(tracked_job, &tr);
    for (int i = 0; i < tr.n; i++) {
        place(tr.drive[i] ? STORE_DRIVE : STORE_FOLDER, tr.path[i]);
        free(tr.path[i]);
    }
    uint32_t wait = 0;
    while (!plat_atomic_get((PlatAtomic *)&S.quit)) {
        void *ev[1 + MAX_PLACES] = { S.ev };
        Place *of[1 + MAX_PLACES];
        int n = 1;
        for (int i = 0; i < S.n && n < 60; i++) if (S.p[i]->watch) { of[n] = S.p[i]; ev[n++] = S.p[i]->watch; }
        int r = wait ? plat_wait_any(ev, n, wait) : 0;
        if (r == PLAT_WAIT_FAILED) plat_sleep(50);
        if (plat_atomic_get((PlatAtomic *)&S.quit)) break;
        if (r > 0) {
            Place *p = of[r];
            uint64_t t = now_ms();
            plat_lock(&lock);
            if (!p->dirty0) p->dirty0 = t;
            p->dirty1 = t;
            plat_unlock(&lock);
            if (!plat_watch_next(p->watch)) { plat_watch_close(p->watch); p->watch = NULL; }
        }
        plat_lock(&lock);
        S.busy = true;
        if (S.held) {                   /* the orders that waited are older */
            Order **end = &S.held;
            while (*end) end = &(*end)->next;
            *end = S.orders;
            S.orders = S.held;
            S.held = NULL;
        }
        Order *o = S.orders, **held = &S.held;
        S.orders = NULL;
        S.orders_end = &S.orders;
        S.show_new = false;
        bool tick = S.tick;
        S.tick = false;
        if (S.again_all) for (int i = 0; i < S.n; i++) S.p[i]->changed = true;
        S.again_all = false;
        plat_unlock(&lock);
        show_update();
        bool soon = drives_take();
        while (o) {
            Order *next = o->next;
            if (order_run(o)) {
                free(o->path);
                free(o->text);
                free(o);
            } else {
                o->next = NULL;
                *held = o;
                held = &o->next;
            }
            o = next;
        }
        uint64_t t = now_ms();
        if (tick || !S.sampled || t - S.sampled >= SAMPLE_MS) {
            S.sampled = t;
            drives_update();
            soon = soon || !S.first;
            S.first = true;
            db_call(count_job, &S.count);
        }
        if (t - S.daily > 86400000u) { S.daily = t; db_post(thin_job, NULL, NULL); }
        bool pc_live = false;
        for (int i = 0; i < S.n; i++) pc_live = pc_live || (S.p[i]->kind == STORE_PC && S.p[i]->cur);
        for (int i = 0; i < S.n; i++) {
            Place *p = S.p[i];
            if (!p->loaded && p->kind == STORE_DRIVE) { drive_read(p->path); continue; }
            if (!p->loaded) load(p);
            plat_lock(&lock);
            bool done = p->has_done, denied = p->done_denied, again = p->again;
            uint64_t total = p->done_total, free_ = p->done_free;
            StScan *s = p->done;
            if (done) {
                p->done = NULL;
                p->has_done = p->forced = p->again = false;
                p->failed = denied;
            }
            plat_unlock(&lock);
            if (s && p->away && p->kind == STORE_FOLDER) {             /* the folder is there now */
                load_again(p);
                load(p);
            }
            if (s) absorb(p, s, again, total, free_);
            else if (done) p->changed = p->tried = true;
            if (p->kind == STORE_DRIVE && (p->cur || pc_live) && t - p->sampled_ms >= LIVE_MS) drive_read(p->path);
            bool watch = p->kind == STORE_FOLDER && p->cur && !p->manual && !p->failed;
            if (watch && !p->watch) {
                wchar_t *api = malloc(sizeof *api * (PATH_CAP + 16));
                if (api) {
                    path_for_api(api, PATH_CAP + 16, p->path);
                    p->watch = plat_watch_start(api, true, PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME | PLAT_WATCH_SIZE);
                }
                free(api);
            } else if (!watch && p->watch) {
                plat_watch_close(p->watch);
                p->watch = NULL;
            }
        }
        bool drives = false;
        Place *pc = NULL;
        for (int i = 0; i < S.n; i++) {
            Place *p = S.p[i];
            if (p->kind == STORE_PC) { pc = p; continue; }
            if (!p->changed || !p->loaded) continue;
            drives = drives || p->kind == STORE_DRIVE;
            rebuild(p);
        }
        if (pc && (drives || pc->changed || !pc->data)) {
            if (soon) pc->changed = true;
            else rebuild_pc(pc);
        }
        wait = plan();
        if (pc && soon && wait > NEW_DRIVE_MS / 4) wait = NEW_DRIVE_MS / 4;
        uint64_t left = S.sampled + SAMPLE_MS - now_ms();
        if (left < wait) wait = (uint32_t)left;
        if (wait < 20) wait = 20;
        plat_lock(&lock);
        S.busy = false;
        plat_unlock(&lock);
    }
    return 0;
}

/* ---- the scan thread ---------------------------------------------------------------------------------------- */

/* With the lock: the user waits for this scan, so it does not run in the background mode of Windows. That mode can take
 * minutes on a busy disk. */
static bool waits(const Place *p) {
    Place *pc = p->kind == STORE_DRIVE ? find(STORE_PC, L"") : NULL;
    return p->again || p->cur || (pc && pc->cur && pc->detail);
}

static void background(bool *is, bool want) {       /* the scan thread only */
    if (*is == want) return;
    plat_thread_priority(NULL, want ? PLAT_PRIORITY_BACKGROUND_BEGIN : PLAT_PRIORITY_BACKGROUND_END);
    *is = want;
}

static uint64_t resumed;                /* the end of the last rest of the scan */

static void progress(void *ctx, uint64_t files, uint64_t bytes) {
    bool front = false, large = false;
    uint64_t now = now_ms(), began = now;
    plat_lock(&lock);
    if (S.scanning) {
        front = waits(S.scanning);
        large = front && (S.scanning->again || S.scanning->detail || !S.scanning->cur);
        began = S.scanning->scan_began;
    }
    S.prog_files = files;
    S.prog_bytes = bytes;
    plat_unlock(&lock);
    background(ctx, !front);            /* the large view can open or close during the scan */
    changed();
    /* The strip is only an extra: its scan stays quiet. The large view and "Calculate again" get full speed. */
    uint32_t rest = large ? 0 : dirsize_rest(now - began, now - resumed, 8);
    if (rest && !plat_atomic_get(&S.cancel)) plat_sleep(rest);
    resumed = now_ms();
}

static unsigned scan_main(void *arg) {
    (void)arg;
    plat_thread_priority(NULL, PLAT_PRIORITY_LOW);
    while (!plat_atomic_get((PlatAtomic *)&S.quit)) {
        plat_lock(&lock);
        Place *p = NULL;
        int best = -1;
        for (int i = 0; i < S.n; i++) {
            Place *q = S.p[i];
            if (!q->queued) continue;
            int rank = q->cur ? 4 : 0;
            if (q->again) rank += 2;
            if (q->kind == STORE_FOLDER) rank++;
            if (rank > best) { best = rank; p = q; }
        }
        bool front = p && waits(p), back = false;
        wchar_t *path = NULL;
        bool cloud = false;
        if (p) {
            p->queued = false;
            p->scanning = true;
            p->scan_began = now_ms();
            S.scanning = p;
            S.prog_files = S.prog_bytes = 0;
            plat_atomic_set(&S.cancel, 0);
            p->dirty0 = p->dirty1 = 0;      /* a change during the scan counts for the next one */
            path = w_dup(p->path);
            cloud = p->kind == STORE_FOLDER;
        }
        plat_unlock(&lock);
        if (!p) { plat_wait(S.scan_ev, PLAT_FOREVER); continue; }
        changed();
        bool denied = false;
        background(&back, !front);
        uint64_t t = resumed = now_ms();
        StScan *s = path ? store_scan(path, cloud, &S.cancel, progress, &back, &denied) : NULL;
        background(&back, false);
        PlatFileInfo f;
        wchar_t *api = s ? malloc(sizeof *api * (PATH_CAP + 16)) : NULL;
        if (api) path_for_api(api, PATH_CAP + 16, path);
        if (api && !plat_path_info(api, false, &f)) {   /* the disk or the folder went away during the scan: the sum is not complete */
            st_scan_free(s);
            s = NULL;
            denied = true;
        }
        free(api);
        uint64_t total = 0, free_ = 0;
        if (s && !cloud && !plat_disk_space(path, NULL, &total, &free_)) total = 0;
        free(path);
        plat_lock(&lock);
        p->scanning = false;
        S.scanning = NULL;
        bool canceled = !s && !denied && plat_atomic_get(&S.cancel);
        if (canceled) p->forced = p->again = false;
        else {
            st_scan_free(p->done);
            p->done = s;
            p->done_total = total;
            p->done_free = free_;
            p->done_denied = !s;
            p->has_done = true;
            p->scan_end = now_ms();
            p->scan_ms = (uint32_t)(now_ms() - t);
        }
        plat_unlock(&lock);
        plat_event_set(S.ev);
        changed();
    }
    return 0;
}

/* ---- the calls ---------------------------------------------------------------------------------------------- */

void store_load(void (*wake)(void)) {
    if (S.on) return;
    memset(&S, 0, sizeof S);
    S.wake = wake;
    S.orders_end = &S.orders;
    S.ev = plat_event_new(false, true);
    S.scan_ev = plat_event_new(false, false);
    if (!S.ev || !S.scan_ev) return;
    S.on = true;
    S.busy = true;
    S.state = plat_thread_start(state_main, NULL);
    S.scanner = plat_thread_start(scan_main, NULL);
}

void store_free(void) {
    if (!S.on) return;
    plat_atomic_set((PlatAtomic *)&S.quit, 1);
    plat_atomic_set(&S.cancel, 1);
    plat_event_set(S.ev);
    plat_event_set(S.scan_ev);
    bool a = !S.state || plat_thread_join(S.state, 3000), b = !S.scanner || plat_thread_join(S.scanner, 3000);
    plat_thread_free(S.state);
    plat_thread_free(S.scanner);
    S.on = false;
    if (!a || !b) return;               /* a thread waits for a slow disk: the process ends soon */
    for (int i = 0; i < S.n; i++) place_free(S.p[i]);
    S.n = 0;
    while (S.reads) {
        DriveRead *r = S.reads;
        S.reads = r->next;
        plat_lock(&lock);
        bool done = r->done;
        r->orphan = true;
        plat_unlock(&lock);
        if (done) read_free(r);
    }
    for (int i = 0; i < S.pc_from_n; i++) st_scan_free(S.pc_from[i]);
    st_scan_free(S.pc_scan);
    for (int k = 0; k < 2; k++) {
        for (Order *o = k ? S.held : S.orders; o;) {
            Order *next = o->next;
            free(o->path);
            free(o->text);
            free(o);
            o = next;
        }
    }
    for (int i = 0; i < S.alert_n; i++) free(S.alerts[i].path);
    free(S.show[0].path);
    free(S.show[1].path);
    plat_event_free(S.ev);
    plat_event_free(S.scan_ev);
    memset(&S, 0, sizeof S);
}

void store_show(int slot, StoreKind kind, const wchar_t *path, bool detail) {
    if (!S.on) return;
    if (!path || kind == STORE_PC) path = L"";
    plat_lock(&lock);
    bool same = S.show[slot].kind == kind && S.show[slot].detail == detail && S.show[slot].path && !wcscmp(S.show[slot].path, path);
    if (!same && !(kind == STORE_NONE && S.show[slot].kind == STORE_NONE)) {
        wchar_t *copy = w_dup(path);
        if (copy) {
            free(S.show[slot].path);
            S.show[slot].path = copy;
            S.show[slot].kind = kind;
            S.show[slot].detail = detail;
        }
        /* only the folder on the screen is calculated */
        Place *p = S.scanning;
        if (p && p->kind == STORE_FOLDER && !p->forced && !p->again) {
            bool shown = false;
            for (int k = 0; k < 2; k++) shown = shown || (S.show[k].kind == STORE_FOLDER && !plat_path_cmp(S.show[k].path, p->path));
            if (!shown) plat_atomic_set(&S.cancel, 1);
        }
        for (int i = 0; i < S.n; i++) {
            Place *q = S.p[i];
            if (!q->queued || q->kind != STORE_FOLDER || q->forced || q->again) continue;
            bool shown = false;
            for (int k = 0; k < 2; k++) shown = shown || (S.show[k].kind == STORE_FOLDER && !plat_path_cmp(S.show[k].path, q->path));
            if (!shown) q->queued = false;
        }
        S.show_new = true;
        plat_event_set(S.ev);
    }
    plat_unlock(&lock);
}

bool store_get(StoreKind kind, const wchar_t *path, StoreInfo *out) {
    memset(out, 0, sizeof *out);
    out->loading = true;
    if (!S.on) return false;
    plat_lock(&lock);
    Place *p = find(kind, path ? path : L"");
    if (p) {
        if (p->data) {
            out->data = p->data;
            plat_atomic_inc(&p->data->refs);
        }
        out->loading = !p->ready;
        out->scanning = p->scanning;
        out->queued = p->queued;
        out->manual = p->manual;
        out->failed = p->failed;
        out->slow = p->scanning && now_ms() - p->scan_began > 1000;
        if (p->scanning) { out->files = S.prog_files; out->bytes = S.prog_bytes; }
        if (kind == STORE_PC) {
            for (int i = 0; i < S.n; i++) {
                Place *q = S.p[i];
                if (q->kind != STORE_DRIVE) continue;
                if (q->scanning) { out->scanning = true; out->files = S.prog_files; out->bytes = S.prog_bytes; }
                out->queued = out->queued || q->queued;
            }
        }
    }
    plat_unlock(&lock);
    return p != NULL;
}

void store_calculate(StoreKind kind, const wchar_t *path) {
    if (!S.on) return;
    plat_lock(&lock);
    for (int i = 0; i < S.n; i++) {
        Place *p = S.p[i];
        bool hit = kind == STORE_PC ? p->kind == STORE_DRIVE && p->has_now && !p->manual :
                   p->kind == kind && !plat_path_cmp(p->path, path);
        if (!hit || p->scanning) continue;
        p->again = true;
        p->failed = false;
        queue(p);
    }
    plat_unlock(&lock);
    changed();
}

void store_stop(void) {
    if (!S.on) return;
    plat_lock(&lock);
    plat_atomic_set(&S.cancel, 1);
    for (int i = 0; i < S.n; i++) {
        Place *p = S.p[i];
        if (!p->queued && !p->scanning) continue;
        p->queued = p->again = p->forced = false;
        p->tried = true;                /* not again by itself in this run */
        if (p->kind == STORE_FOLDER) p->manual = true;
    }
    plat_unlock(&lock);
    changed();
}

static void order(Op op, StoreKind kind, const wchar_t *path, uint64_t n, const char *text) {
    if (!S.on) return;
    Order *o = calloc(1, sizeof *o);
    if (!o) return;
    *o = (Order){ NULL, op, kind, w_dup(path ? path : L""), n, text ? dup8(text) : NULL };
    if (!o->path) { free(o->text); free(o); return; }
    plat_lock(&lock);
    *S.orders_end = o;
    S.orders_end = &o->next;
    plat_unlock(&lock);
    plat_event_set(S.ev);
}

void store_set_limit(StoreKind kind, const wchar_t *path, uint64_t limit) { order(OP_LIMIT, kind, path, limit, NULL); }
void store_set_tracked(StoreKind kind, const wchar_t *path, bool on) { order(OP_TRACK, kind, path, on, NULL); }
void store_note(StoreKind kind, const wchar_t *path, int64_t at, const char *text) { order(OP_NOTE, kind, path, (uint64_t)at, text); }
void store_clear(void) { order(OP_CLEAR, STORE_PC, L"", 0, NULL); S.count = 0; }
int store_count(void) { return S.count; }

bool store_alert(wchar_t *path, int cap, StoreKind *kind, uint64_t *used, uint64_t *limit) {
    if (!S.on || !S.alert_n) return false;
    plat_lock(&lock);
    bool ok = S.alert_n > 0;
    if (ok) {
        Alert a = S.alerts[0];
        memmove(&S.alerts[0], &S.alerts[1], sizeof *S.alerts * (size_t)--S.alert_n);
        ok = a.path && wcslen(a.path) < (size_t)cap;
        if (ok) wcscpy(path, a.path);
        *kind = a.kind;
        *used = a.used;
        *limit = a.limit;
        free(a.path);
    }
    plat_unlock(&lock);
    return ok;
}

void store_tick_now(void) {
    if (!S.on) return;
    plat_lock(&lock);
    S.tick = true;
    plat_unlock(&lock);
    plat_event_set(S.ev);
}

bool store_idle(uint32_t ms) {
    uint64_t end = now_ms() + ms;
    int quiet = 0;
    while (now_ms() < end) {
        plat_lock(&lock);
        bool busy = S.busy || S.orders || S.held || S.show_new || S.tick || S.again_all;
        for (int i = 0; i < S.n; i++) {
            const Place *p = S.p[i];
            busy = busy || p->queued || p->scanning || p->has_done;
            if (p->kind != STORE_DRIVE || p->cur) busy = busy || !p->ready || p->reading;
        }
        plat_unlock(&lock);
        quiet = busy ? 0 : quiet + 1;
        if (quiet >= 4) { db_flush(); return true; }
        plat_sleep(20);
    }
    return false;
}
