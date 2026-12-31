/* fs.c: folder listings on a worker thread (see fs.h).
 *
 * Reading: plat_dir_read_ids (FileIdExtdDirectoryInfo on Windows) returns a
 * buffer of entries with their file IDs in one call, much faster than
 * FindNextFile and with identity for free. File systems that don't support it
 * fall back to plat_dir_open (large fetch), with a name hash as identity.
 *
 * Sorting: each entry gets a locale sort key (plat_sort_key, digits as
 * numbers, like Explorer's logical order) while it's read, so sorting is a
 * merge sort of memcmp's, fast enough for 100,000 entries in tens of ms.
 *
 * Memory: entries live in fixed blocks and strings in chunks that never move,
 * published with a full barrier on the count; the UI reads without locks.
 *
 * Searches are listings too: a breadth-first walk below a root that adds only
 * matching entries, each with its parent folder, so the UI shows, sorts and
 * selects results exactly as it does a folder's. */
#include "fs.h"
#include "query.h"
#include "goz.h"
#include "nameindex.h"
#include "catalog.h"
#include "docsearch.h"
#include "doc_text.h"
#include "rgline.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_copy.h"
#include "plat/plat_fsinfo.h"
#include "plat/plat_launch.h"
#include "plat/plat_watch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOCK_SHIFT 12
#define BLOCK_SIZE  (1 << BLOCK_SHIFT)
#define MAX_BLOCKS  4096                  /* 16.7 million entries */
#define CHUNK_SIZE  (256 * 1024)
#define FIRST_PUBLISH_MS 90.0             /* small folders appear once, already sorted */
#define BATCH_MS 30.0                     /* then batches at most this often */

typedef struct Order {
    struct Order *retired;                /* older orders, freed with the listing */
    int count;
    FsSort sort;
    bool desc;
    int32_t *idx;                         /* count entries, right after the struct */
} Order;

typedef struct Chunk { struct Chunk *next; size_t used; } Chunk;   /* the data follows the header */
static char *chunk_data(Chunk *c) { return (char *)(c + 1); }

struct FsListing {
    PlatAtomic refs;
    PlatAtomic stop;
    PlatAtomic count;                     /* published entries */
    PlatAtomic status;                    /* FsStatus */
    PlatAtomic error;
    PlatAtomic version;
    Order *volatile order;
    PlatAtomic want_sort;                 /* (sort | desc << 8 | 1 << 16) when a re-sort is asked for */
    PlatAtomic volume;
    PlatAtomic ids_stable;                /* plat_file_ids_stable, set before volume */
    PlatEvent *wake_event;                /* a re-sort was asked for, or stop */
    PlatThread *thread;
    FsOptions opt;
    wchar_t *dir;
    uint64_t t0, freq;
    double first_ms, done_ms;

    FsEntry *blocks[MAX_BLOCKS];
    int total;                            /* worker only: entries read (published or not) */
    uint64_t *ids;                        /* worker only: the file IDs read so far, a hash set (own_id) */
    int id_count, id_cap;
    Chunk *chunks;
    Order *old;                           /* retired orders */
    PlatLock lock;                        /* guards order / old swaps */

    Query *query;                         /* searches only */
    PlatAtomic folders, skipped, truncated;
    wchar_t **roots;                      /* a search of several folders (Ctrl+Shift+F); NULL: dir alone */
    int root_count;
    bool *answered;                       /* ... the roots that goz has answered: the walk leaves them out */
    wchar_t **skip;                       /* ... folders never walked into: the other roots, and any excluded */
    int skip_count;
    char *pattern;                        /* content searches */
    wchar_t *rg;
    FsWalkFn walk_fn;                     /* fs_search_walk: the caller's walk */
    void *walk_ctx;
    void (*walk_free)(void *ctx);
    const char *walk_dir;                 /* ... the folder that fs_walk_item adds to (UTF-8, interned) */
    wchar_t *walk_rel;                    /* ... the path below the root: the folder, then the item (WALK_CAP) */
    int walk_drl;
    double walk_last;
    bool regex;
    PlatProc *volatile proc;              /* rg, in a job: terminated on release */
    PlatAtomic cloud;
    PlatLock add_lock;                    /* content searches: rg and the documents add results on two threads */
    double added;                         /* ... the time of the last publish */
    int rg_root_len;                      /* ... rg got the full root: the characters to remove from its paths */
    DocSearch *volatile docs;
    PlatAtomic doc_count;
    char message[200];             /* content searches: why it failed */
    GozConn *goz;                         /* indexed searches: the connection in use (guarded by lock) */
    PlatAtomic indexed, index_incomplete;
};

static double elapsed_ms(FsListing *l) {
    uint64_t t = plat_perf_counter();
    return (double)(int64_t)(t - l->t0) * 1000.0 / (double)l->freq;
}

static void *arena(FsListing *l, size_t n) {
    n = (n + 7) & ~(size_t)7;
    if (!l->chunks || l->chunks->used + n > CHUNK_SIZE) {
        size_t size = n > CHUNK_SIZE ? n : CHUNK_SIZE;
        Chunk *c = malloc(sizeof(Chunk) + size);
        if (!c) return NULL;
        c->next = l->chunks;
        c->used = 0;
        l->chunks = c;
    }
    void *p = chunk_data(l->chunks) + l->chunks->used;
    l->chunks->used += n;
    return p;
}

static FsEntry *entry_at(FsListing *l, int i) { return &l->blocks[i >> BLOCK_SHIFT][i & (BLOCK_SIZE - 1)]; }

static uint64_t hash_name(const wchar_t *s, int n) {
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < n; i++) { h ^= (uint64_t)towlower(s[i]); h *= 1099511628211ull; }
    return h | 1ull << 63;   /* never collides with a real NTFS ID's usual range */
}

/* A folder that a search must not enter: a junction or a link. A cloud folder (OneDrive) is a reparse point too, but it is
 * not a link. */
static bool is_link_dir(uint32_t attrs, uint32_t tag) {
    return (attrs & PLAT_ATTR_REPARSE_POINT) && plat_reparse_is_name_surrogate(tag);
}

/* Adds one entry (worker). False when out of memory or room. */
static bool add_entry(FsListing *l, const wchar_t *name, int len, uint32_t attrs, uint64_t size, uint64_t mtime,
                      uint64_t id, const char *dir, int rank) {
    if (len == 1 && name[0] == L'.') return true;
    if (len == 2 && name[0] == L'.' && name[1] == L'.') return true;
    if (!l->opt.hidden && (attrs & PLAT_ATTR_HIDDEN)) return true;
    int i = l->total;
    int b = i >> BLOCK_SHIFT;
    if (b >= MAX_BLOCKS) return false;
    if (!l->blocks[b]) {
        l->blocks[b] = malloc(sizeof(FsEntry) * BLOCK_SIZE);
        if (!l->blocks[b]) return false;
    }
    FsEntry *e = entry_at(l, i);
    /* Into a buffer first: that is one conversion for almost all names, and the arena gets the exact size. */
    char su[768];
    int u8n = 0;
    while (u8n < len && u8n < (int)sizeof su && name[u8n] > 0 && name[u8n] < 128) su[u8n] = (char)name[u8n], u8n++;
    bool fits = u8n == len;                 /* plain ASCII needs no call */
    if (!fits) {
        u8n = plat_utf16_to_utf8(name, len, su, sizeof su);
        fits = u8n > 0;
        if (!fits) u8n = plat_utf16_to_utf8(name, len, NULL, 0);
    }
    if (u8n <= 0 || u8n > 65000) return true;
    char *s = arena(l, (size_t)u8n + 1);
    if (!s) return false;
    if (fits) memcpy(s, su, (size_t)u8n);
    else plat_utf16_to_utf8(name, len, s, u8n);
    s[u8n] = 0;
    uint8_t ku[1024];
    int kn = plat_sort_key(name, len, ku, sizeof ku);
    bool whole = kn > 0;
    if (!whole) kn = plat_sort_key(name, len, NULL, 0);
    uint8_t *key = arena(l, kn > 0 ? (size_t)kn + 1 : 1);
    if (!key) return false;
    if (whole) memcpy(key, ku, (size_t)kn);
    else if (kn > 0) plat_sort_key(name, len, key, kn);
    key[kn > 0 ? kn : 0] = 0;
    e->name = s;
    e->key = key;
    e->size = (attrs & PLAT_ATTR_DIRECTORY) ? 0 : size;
    e->mtime = mtime;
    e->file = e->id = id ? id : hash_name(name, len);
    e->attrs = attrs;
    e->dir = dir;
    e->rank = (uint8_t)rank;
    e->name_len = (uint16_t)u8n;
    e->ext = (uint16_t)u8n;
    if (!(attrs & PLAT_ATTR_DIRECTORY))
        for (int k = u8n - 1; k > 0; k--)
            if (s[k] == '.') { e->ext = (uint16_t)(k + 1); break; }
    l->total++;
    return true;
}

static bool add(FsListing *l, const wchar_t *name, int len, uint32_t attrs, uint64_t size, uint64_t mtime,
                uint64_t id) {
    return add_entry(l, name, len, attrs, size, mtime, id, NULL, 0);
}

/* ---- sorting ------------------------------------------------------------------ */

typedef struct SortCtx { FsListing *l; FsSort sort; bool desc; } SortCtx;

static int ext_cmp(const FsEntry *a, const FsEntry *b) {
    const char *x = a->name + a->ext, *y = b->name + b->ext;
    for (;; x++, y++) {
        char p = *x, q = *y;
        if (p >= 'A' && p <= 'Z') p = (char)(p + 32);
        if (q >= 'A' && q <= 'Z') q = (char)(q + 32);
        if (p != q || !p) return (unsigned char)p - (unsigned char)q;
    }
}

static int cmp(const SortCtx *c, int32_t i, int32_t j) {
    const FsEntry *a = entry_at(c->l, i), *b = entry_at(c->l, j);
    if (c->sort == FS_SORT_RELEVANCE && a->rank != b->rank) {   /* better matches first, then as by name */
        int r = a->rank < b->rank ? -1 : 1;
        return c->desc ? -r : r;
    }
    int da = fs_is_dir(a), db = fs_is_dir(b);
    if (da != db) return db - da;   /* folders first, whichever way (as Explorer) */
    int r = 0;
    switch (c->sort) {
    case FS_SORT_DATE: r = a->mtime < b->mtime ? -1 : a->mtime > b->mtime; break;
    case FS_SORT_SIZE: r = a->size < b->size ? -1 : a->size > b->size; break;
    case FS_SORT_TYPE: r = ext_cmp(a, b); break;
    case FS_SORT_FOLDER: r = a->dir && b->dir ? _stricmp(a->dir, b->dir) : 0; break;
    default: break;
    }
    if (r == 0) r = strcmp((const char *)a->key, (const char *)b->key);
    if (r == 0) r = strcmp(a->name, b->name);
    if (r == 0 && a->dir && b->dir) r = _stricmp(a->dir, b->dir);   /* search results with the same name */
    if (r == 0) r = i < j ? -1 : i > j;   /* deterministic */
    return c->desc ? -r : r;
}

/* An item to sort. lead and next have the start of what decides, as numbers: most comparisons end there and never touch the entries.
 * lead is the value of the sort order, next is the start of the name (many files have the same type, size or time). */
typedef struct SortItem { uint64_t lead, next; int32_t i; } SortItem;

/* n bytes of a sort key from byte `from`, as a number. 0 after its end. */
static uint64_t key_part(const uint8_t *key, int from, int n) {
    uint64_t v = 0;
    int k = 0;
    while (k < from && key[k]) k++;
    for (int i = 0; i < n; i++) v = v << 8 | (key[k] ? key[k++] : 0);
    return v;
}

static SortItem item_of(FsListing *l, int32_t i, FsSort sort, bool desc) {
    const FsEntry *e = entry_at(l, i);
    const uint64_t low = UINT64_MAX >> 1;       /* the top bit: folders first, whichever way */
    uint64_t v = 0, next = 0;
    switch (sort) {
    case FS_SORT_FOLDER: break;                 /* cmp decides alone */
    case FS_SORT_DATE: v = e->mtime & low, next = key_part(e->key, 0, 8); break;
    case FS_SORT_SIZE: v = e->size & low, next = key_part(e->key, 0, 8); break;
    case FS_SORT_TYPE: {                        /* the extension in lower case, as ext_cmp reads it */
        bool end = false;
        for (int k = 0; k < 7; k++) {
            uint8_t c = end ? 0 : (uint8_t)e->name[e->ext + k];
            if (!c) end = true;
            if (c >= 'A' && c <= 'Z') c = (uint8_t)(c + 32);
            v = v << 8 | c;
        }
        if (end) next = key_part(e->key, 0, 8); /* a longer extension: cmp must see the rest of it first */
        break;
    }
    case FS_SORT_RELEVANCE:                     /* the rank goes before "folders first" */
        v = key_part(e->key, 0, 6), next = key_part(e->key, 6, 8);
        if (desc) v ^= UINT64_MAX >> 16, next = ~next;
        return (SortItem){ (uint64_t)(uint8_t)(desc ? 255 - e->rank : e->rank) << 56 | (uint64_t)!fs_is_dir(e) << 55 | v, next, i };
    default: v = key_part(e->key, 0, 7), next = key_part(e->key, 7, 8); break;      /* by name */
    }
    if (desc) v ^= low, next = ~next;
    return (SortItem){ fs_is_dir(e) ? v : v | 1ull << 63, next, i };
}

static bool in_order(const SortCtx *c, const SortItem *a, const SortItem *b) {
    if (a->lead != b->lead) return a->lead < b->lead;
    return a->next != b->next ? a->next < b->next : cmp(c, a->i, b->i) <= 0;
}

static Order *make_order(FsListing *l, int count, FsSort sort, bool desc) {
    size_t n = (size_t)(count ? count : 1);
    Order *o = malloc(sizeof(Order) + sizeof(int32_t) * n);
    SortItem *items = malloc(sizeof(SortItem) * n * 2);
    if (!o || !items) { free(o); free(items); return NULL; }
    o->retired = NULL;
    o->idx = (int32_t *)(o + 1);
    o->count = count;
    o->sort = sort;
    o->desc = desc;
    for (int i = 0; i < count; i++) items[i] = item_of(l, i, sort, desc);
    SortCtx c = { l, sort, desc };
    /* bottom-up merge sort that ping-pongs between the two halves of items */
    SortItem *a = items, *b = items + n;
    for (int w = 1; w < count; w *= 2) {
        for (int lo = 0; lo < count; lo += 2 * w) {
            int mid = lo + w < count ? lo + w : count, hi = lo + 2 * w < count ? lo + 2 * w : count;
            int i = lo, j = mid, k = lo;
            if (mid >= hi || in_order(&c, &a[mid - 1], &a[mid])) {
                memcpy(b + lo, a + lo, (size_t)(hi - lo) * sizeof *a);
                continue;
            }
            while (i < mid && j < hi) b[k++] = in_order(&c, &a[i], &a[j]) ? a[i++] : a[j++];
            while (i < mid) b[k++] = a[i++];
            while (j < hi) b[k++] = a[j++];
        }
        SortItem *t = a; a = b; b = t;
        if (l->stop) break;
    }
    for (int i = 0; i < count; i++) o->idx[i] = a[i].i;
    free(items);
    return o;
}

static void publish_order(FsListing *l, Order *o) {
    plat_lock(&l->lock);
    Order *prev = l->order;
    if (prev) { prev->retired = l->old; l->old = prev; }
    plat_atomic_set_ptr((void *volatile *)&l->order, o);
    plat_atomic_inc(&l->version);
    plat_unlock(&l->lock);
}

static void publish_to(FsListing *l, int total) {
    plat_atomic_set(&l->count, total);
    plat_atomic_inc(&l->version);
    if (l->first_ms < 0 && total > 0) l->first_ms = elapsed_ms(l);
    if (l->opt.wake) l->opt.wake();
}

static void publish(FsListing *l) { publish_to(l, l->total); }

/* ---- reading ------------------------------------------------------------------- */

static FsStatus status_of(uint32_t err) {
    switch (err) {
    case PLAT_ERR_ACCESS_DENIED: case PLAT_ERR_SHARING_VIOLATION: case PLAT_ERR_PRIVILEGE_NOT_HELD: return FS_DENIED;
    case PLAT_ERR_NOT_READY: case PLAT_ERR_UNRECOGNIZED_VOLUME: case PLAT_ERR_DEVICE_NOT_CONNECTED:
    case PLAT_ERR_BAD_NETPATH: case PLAT_ERR_NETNAME_DELETED: case PLAT_ERR_BAD_NET_NAME:
    case PLAT_ERR_NO_NET_OR_BAD_PATH: case PLAT_ERR_NO_MEDIA_IN_DRIVE: case PLAT_ERR_UNEXP_NET_ERR:
    case PLAT_ERR_NETWORK_UNREACHABLE:
        return FS_NOT_READY;
    case PLAT_ERR_FILE_NOT_FOUND: case PLAT_ERR_PATH_NOT_FOUND: case PLAT_ERR_INVALID_NAME: case PLAT_ERR_DIRECTORY:
    case PLAT_ERR_BAD_PATHNAME: case PLAT_ERR_INVALID_DRIVE:
        return FS_NOT_FOUND;
    default: return FS_FAILED;
    }
}

static void fail(FsListing *l, uint32_t err) {
    plat_atomic_set(&l->error, (long)err);
    plat_atomic_set(&l->status, status_of(err));
    plat_atomic_inc(&l->version);
    if (l->opt.wake) l->opt.wake();
}

/* Publishes what's been read when it's time: not before FIRST_PUBLISH_MS (so
 * small folders appear whole and sorted), then every BATCH_MS. */
static void maybe_publish(FsListing *l, double *last) {
    double t = elapsed_ms(l);
    if (t < FIRST_PUBLISH_MS || t - *last < BATCH_MS) return;
    *last = t;
    publish(l);
}

/* A large folder is read by two threads: read_ahead asks the system for the next buffer while the worker makes entries of the last
 * one. Each buffer goes round: the reader fills buffer put % READ_BUFS, the worker empties take % READ_BUFS. */
enum { READ_BUFS = 6, READ_SIZE = 64 * 1024 + PLAT_DIR_HEAD };   /* NTFS gives at most 64 KB for each call */

typedef struct ReadAhead {
    FsListing *l;
    PlatFile *h;
    char *buf[READ_BUFS];
    PlatAtomic put, take, end;            /* end: 1 when the reader ended; error is valid then (0: the folder is complete) */
    PlatEvent *filled, *emptied;
    uint32_t error;
} ReadAhead;

static unsigned read_ahead(void *arg) {
    ReadAhead *r = arg;
    for (long n = plat_atomic_get(&r->put);; n++) {
        while (!r->l->stop && !plat_atomic_get(&r->end) && n - plat_atomic_get(&r->take) >= READ_BUFS) plat_wait(r->emptied, 100);
        if (r->l->stop || plat_atomic_get(&r->end)) break;
        char *b = r->buf[n % READ_BUFS];
        memcpy(b, r->buf[(n - 1) % READ_BUFS], PLAT_DIR_HEAD);
        if (!plat_dir_read_ids(r->h, b, READ_SIZE, false)) {
            uint32_t e = plat_last_error();
            r->error = e == PLAT_ERR_NO_MORE_FILES ? 0 : e;
            break;
        }
        plat_atomic_set(&r->put, n + 1);
        plat_event_set(r->filled);
    }
    plat_atomic_set(&r->end, 1);
    plat_event_set(r->filled);
    return 0;
}

/* The names of one file (hard links) have the same file ID. In one folder (git-core, .cargo/bin) a click on one of them selected
 * all, and Delete removed all. So only the first name has the file ID. The others get an ID from the file ID and the name. */
static uint64_t own_id(FsListing *l, const PlatDirIdEntry *d) {
    if (!d->id || (d->attrs & PLAT_ATTR_DIRECTORY)) return d->id;
    if ((l->id_count + 1) * 2 > l->id_cap) {
        int cap = l->id_cap ? l->id_cap * 2 : 1024;
        uint64_t *s = calloc((size_t)cap, sizeof *s);
        if (!s) return d->id;
        for (int i = 0; i < l->id_cap; i++) {
            if (!l->ids[i]) continue;
            int j = (int)(l->ids[i] * 0x9E3779B97F4A7C15ull >> 32 & (uint64_t)(cap - 1));
            while (s[j]) j = (j + 1) & (cap - 1);
            s[j] = l->ids[i];
        }
        free(l->ids);
        l->ids = s;
        l->id_cap = cap;
    }
    int j = (int)(d->id * 0x9E3779B97F4A7C15ull >> 32 & (uint64_t)(l->id_cap - 1));
    for (; l->ids[j]; j = (j + 1) & (l->id_cap - 1))
        if (l->ids[j] == d->id) return (hash_name(d->name, d->name_len) ^ d->id * 0x9E3779B97F4A7C15ull) | 1ull << 63;
    l->ids[j] = d->id;
    l->id_count++;
    return d->id;
}

static bool add_buffer(FsListing *l, const void *buf) {
    size_t pos = 0;
    PlatDirIdEntry d;
    while (plat_dir_next_id(buf, &pos, &d)) {
        int before = l->total;
        if (!add(l, d.name, d.name_len, d.attrs, d.size, d.written, own_id(l, &d))) return false;
        if (d.id && l->total > before) entry_at(l, before)->file = d.id;
    }
    return true;
}

static bool read_by_handle(FsListing *l, PlatFile *h, uint32_t *err) {
    char *all = malloc((size_t)READ_SIZE * READ_BUFS);
    if (!all) { *err = PLAT_ERR_NOT_ENOUGH_MEMORY; return false; }
    ReadAhead r = { .l = l, .h = h };
    for (int i = 0; i < READ_BUFS; i++) r.buf[i] = all + (size_t)READ_SIZE * (size_t)i;
    double last = 0;
    bool ok = true;
    PlatThread *thread = NULL;
    for (long n = 0; ok && !l->stop; n++) {
        char *b = r.buf[n % READ_BUFS];
        if (n == 2) {                       /* two buffers are about 1,000 items: from here a second thread is worth its start */
            r.filled = plat_event_new(false, false);
            r.emptied = plat_event_new(false, false);
            plat_atomic_set(&r.put, n);
            plat_atomic_set(&r.take, n);
            if (r.filled && r.emptied) thread = plat_thread_start(read_ahead, &r);
        }
        if (thread) {
            /* end first: the reader sets put before it */
            for (;;) {
                bool end = plat_atomic_get(&r.end) != 0;
                if (plat_atomic_get(&r.put) > n) break;
                if (end) { b = NULL; break; }
                plat_wait(r.filled, PLAT_FOREVER);
            }
            if (!b) {
                if (r.error) *err = r.error, ok = false;
                break;
            }
        } else {
            if (n) memmove(b, r.buf[(n - 1) % READ_BUFS], PLAT_DIR_HEAD);
            if (!plat_dir_read_ids(h, b, READ_SIZE, n == 0)) {
                uint32_t e = plat_last_error();
                if (e != PLAT_ERR_NO_MORE_FILES) *err = e, ok = false;
                break;
            }
        }
        if (!add_buffer(l, b)) { *err = PLAT_ERR_NOT_ENOUGH_MEMORY; ok = false; break; }
        if (thread) {
            plat_atomic_set(&r.take, n + 1);
            plat_event_set(r.emptied);
        }
        maybe_publish(l, &last);
    }
    if (thread) {
        plat_atomic_set(&r.end, 1);
        plat_event_set(r.emptied);
        plat_thread_join(thread, PLAT_FOREVER);
        plat_thread_free(thread);
    }
    if (r.filled) plat_event_free(r.filled);
    if (r.emptied) plat_event_free(r.emptied);
    free(all);
    return ok;
}

static bool read_by_find(FsListing *l, const wchar_t *api_dir, uint32_t *err) {
    wchar_t pattern[32768];
    if (!path_join(pattern, countof(pattern), api_dir, L"*")) { *err = PLAT_ERR_FILENAME_EXCED_RANGE; return false; }
    PlatDir *f = plat_dir_open(pattern, PLAT_DIR_PATTERN | PLAT_DIR_LARGE_FETCH);
    if (!f) {
        uint32_t e = plat_last_error();
        if (e == PLAT_ERR_FILE_NOT_FOUND || e == PLAT_ERR_NO_MORE_FILES) return true;   /* empty (a bare root) */
        *err = e;
        return false;
    }
    double last = 0;
    PlatDirEntry fd;
    for (bool more = plat_dir_next(f, &fd); more; more = !l->stop && plat_dir_next(f, &fd)) {
        if (!add(l, fd.name, (int)wcslen(fd.name), fd.attrs, fd.size, fd.written, 0)) break;
        maybe_publish(l, &last);
    }
    plat_dir_close(f);
    return true;
}

static void release(FsListing *l) {
    if (plat_atomic_dec(&l->refs) != 0) return;
    for (int b = 0; b < MAX_BLOCKS && l->blocks[b]; b++) free(l->blocks[b]);
    for (Chunk *c = l->chunks; c;) { Chunk *n = c->next; free(c); c = n; }
    for (Order *o = l->old; o;) { Order *n = o->retired; free(o); o = n; }
    free(l->order);
    query_free(l->query);
    free(l->answered);
    for (int i = 0; i < l->root_count; i++) free(l->roots[i]);
    free(l->roots);
    for (int i = 0; i < l->skip_count; i++) free(l->skip[i]);
    free(l->skip);
    free(l->pattern);
    free(l->rg);
    if (l->walk_free) l->walk_free(l->walk_ctx);
    free(l->walk_rel);
    if (l->proc) plat_proc_free(l->proc);   /* kill on close: this ends rg if it still runs */
    docsearch_free(l->docs);
    if (l->wake_event) plat_event_free(l->wake_event);
    if (l->thread) plat_thread_free(l->thread);
    free(l->dir);
    free(l);
}

static void finish(FsListing *l);

static unsigned worker(void *arg) {
    FsListing *l = arg;
    wchar_t api[32768];
    path_for_api(api, countof(api), l->dir);
    /* A root like "C:\" must keep its backslash; everything else opens as given. */
    PlatFile *h = plat_file_open(api, PLAT_OPEN_LIST | PLAT_OPEN_SYNC | PLAT_SHARE_ALL | PLAT_OPEN_DIR);
    uint32_t err = 0;
    bool ok;
    if (!h) {
        err = plat_last_error();
        ok = false;
    } else {
        PlatFileIndex info;
        if (plat_file_index(h, &info)) {
            plat_atomic_set(&l->ids_stable, plat_file_ids_stable(h));
            plat_atomic_set(&l->volume, (long)info.volume);
            if (!(info.attrs & PLAT_ATTR_DIRECTORY)) {
                plat_file_close(h);
                fail(l, PLAT_ERR_DIRECTORY);
                release(l);
                return 0;
            }
        }
        ok = read_by_handle(l, h, &err);
        free(l->ids);
        l->ids = NULL;
        l->id_count = l->id_cap = 0;
        plat_file_close(h);
        if (!ok && (err == PLAT_ERR_INVALID_PARAMETER || err == PLAT_ERR_NOT_SUPPORTED ||
                    err == PLAT_ERR_INVALID_FUNCTION || err == PLAT_ERR_INVALID_LEVEL)) {
            l->total = 0;   /* nothing was published yet: the call failed on the first buffer */
            err = 0;
            ok = read_by_find(l, api, &err);
        }
    }
    if (!ok && !l->stop) {
        fail(l, err);
        release(l);
        return 0;
    }
    finish(l);
    return 0;
}

/* Publishes the complete, sorted listing, then re-sorts on request until released (worker). */
static void finish(FsListing *l) {
    if (!l->stop) {
        Order *o = make_order(l, l->total, l->opt.sort, l->opt.desc);
        plat_atomic_set(&l->count, l->total);
        if (o) publish_order(l, o);
        plat_atomic_set(&l->status, FS_READY);
        l->done_ms = elapsed_ms(l);
        if (l->first_ms < 0) l->first_ms = l->done_ms;
        publish(l);
    }
    while (!l->stop) {
        plat_wait(l->wake_event, PLAT_FOREVER);
        long want = plat_atomic_set(&l->want_sort, 0);
        if (l->stop) break;
        if (!want) continue;
        Order *o = make_order(l, l->total, (FsSort)(want & 0xFF), (want >> 8) & 1);
        if (o && !l->stop) publish_order(l, o);
        else free(o);
        if (l->opt.wake) l->opt.wake();
    }
    release(l);
}

/* ---- searching ----------------------------------------------------------------------------------- */

#define SORTED_PUBLISH_MAX 50000          /* up to this many results, every batch arrives sorted */
#define SORTED_BATCH_MS 150.0

/* Publishes the results found so far. While there are few enough, they're sorted first, so the list
 * grows in order instead of reshuffling when the walk ends. */
static void search_publish_to(FsListing *l, int total, double *last) {
    double t = elapsed_ms(l);
    bool sorted = total <= SORTED_PUBLISH_MAX;
    if (t < FIRST_PUBLISH_MS || t - *last < (sorted ? SORTED_BATCH_MS : BATCH_MS)) return;
    *last = t;
    if (total == (int)plat_atomic_get(&l->count)) return;   /* nothing new */
    if (sorted) {
        Order *o = make_order(l, total, l->opt.sort, l->opt.desc);
        if (o) { plat_atomic_set(&l->count, total); publish_order(l, o); }
    }
    publish_to(l, total);
}

static void search_publish(FsListing *l, double *last) { search_publish_to(l, l->total, last); }

/* The UTF-8 form of a folder's relative path, stored once and shared by its results. */
static const char *intern_dir(FsListing *l, const wchar_t *rel, int len) {
    int n = len ? plat_utf16_to_utf8(rel, len, NULL, 0) : 0;
    char *s = arena(l, (size_t)n + 1);
    if (!s) return NULL;
    if (n) plat_utf16_to_utf8(rel, len, s, n);
    s[n] = 0;
    return s;
}

typedef struct DirQueue { wchar_t **items; int head, count, cap; } DirQueue;

static bool queue_push(DirQueue *q, const wchar_t *rel, int len) {
    if (q->count == q->cap) {
        if (q->head > 0) {   /* reuse the consumed front before growing */
            memmove(q->items, q->items + q->head, sizeof(wchar_t *) * (size_t)(q->count - q->head));
            q->count -= q->head;
            q->head = 0;
        }
        if (q->count == q->cap) {
            int cap = q->cap ? q->cap * 2 : 256;
            wchar_t **items = realloc(q->items, sizeof(wchar_t *) * (size_t)cap);
            if (!items) return false;
            q->items = items;
            q->cap = cap;
        }
    }
    wchar_t *d = malloc(sizeof(wchar_t) * (size_t)(len + 1));
    if (!d) return false;
    memcpy(d, rel, sizeof(wchar_t) * (size_t)len);
    d[len] = 0;
    q->items[q->count++] = d;
    return true;
}

typedef struct WalkBufs { wchar_t *full, *api, *pattern, *rel, *dir_abs; } WalkBufs;
enum { WALK_CAP = 32768 };

/* Length without trailing backslashes. */
static int trimmed_len(const wchar_t *p) {
    int n = (int)wcslen(p);
    while (n && p[n - 1] == PLAT_SEP) n--;
    return n;
}

/* A search of several roots doesn't walk into a folder that is one of the other roots (it is walked as its
 * own root, so nothing is listed twice) or that the caller excluded. The folder is base\rel. */
static bool skipped_dir(const FsListing *l, const wchar_t *base, const wchar_t *rel, int rl, wchar_t *buf) {
    if (!l->skip_count) return false;
    int bl = trimmed_len(base);
    int n = bl + 1 + rl;
    if (n >= WALK_CAP) return false;
    memcpy(buf, base, sizeof(wchar_t) * (size_t)bl);
    buf[bl] = PLAT_SEP;
    memcpy(buf + bl + 1, rel, sizeof(wchar_t) * (size_t)rl);
    buf[n] = 0;
    for (int i = 0; i < l->skip_count; i++) {
        int sl = trimmed_len(l->skip[i]);
        if (sl == n && plat_path_ncmp(buf, l->skip[i], (size_t)n) == 0) return true;
    }
    return false;
}

/* One root's walk, breadth-first as far as several threads allow. A search of several roots takes turns between them, so a
 * big drive doesn't keep the others waiting and shallow matches on every drive arrive first. */
typedef struct Walk {
    const wchar_t *base;
    int base_len;
    DirQueue q;
    int active, limit;              /* folders that threads read now, and at most */
    uint32_t err;                   /* the root couldn't be read at all */
    bool flat;                      /* q has all folders to read (nameindex.h): nothing below them */
} Walk;

/* A search reads several folders at once: on an SSD almost all of the time goes to the opening of folders, which Windows does
 * for each thread at the same time. lock guards the walks, the listing's entries and arena, and the fields here. */
enum { WALK_THREADS = 16, WALK_THREADS_SEEK = 2, WALK_TURN = 64, WALK_FLUSH = 256 };

typedef struct WalkPool {
    FsListing *l;
    Walk *walks;
    int count, active;
    int turn, turn_left;            /* the root whose turn it is, and its folders until the next one */
    bool absolute;                  /* results carry full folder paths (several roots) */
    bool full;                      /* the results are full, or memory ran out */
    int running;                    /* threads that did not end */
    PlatLock lock;
    PlatCond more;                  /* new folders, or the end */
    PlatEvent *done;
} WalkPool;

typedef struct Hit1 { wchar_t *name; int len; uint32_t attrs; uint64_t size, mtime, id; int rank; } Hit1;

/* What one thread owns. */
typedef struct WalkThread {
    WalkPool *p;
    PlatThread *thread;
    WalkBufs b;
    Query *query;                   /* query_match writes into its query, so each thread has a copy */
    Hit1 hits[WALK_FLUSH];
    int hit_count;
    DirQueue dirs;                  /* folders found in the one that it reads */
    const char *dir_u8;
} WalkThread;

static void walk_begin(Walk *w, const wchar_t *base) {
    memset(w, 0, sizeof *w);
    w->base = base;
    w->base_len = (int)wcslen(base);
    wchar_t volume[PLAT_PATH_MAX];
    bool seeks = plat_volume_root(base, volume, countof(volume)) && plat_copy_seeks(volume) == 1;
    w->limit = seeks ? WALK_THREADS_SEEK : WALK_THREADS;   /* more only moves the head of a hard disk */
    wchar_t *api = malloc(sizeof *api * WALK_CAP);
    if (!api || !queue_push(&w->q, L"", 0)) { free(api); w->err = PLAT_ERR_NOT_ENOUGH_MEMORY; return; }
    path_for_api(api, WALK_CAP, base);
    uint32_t a = plat_attrs(api);
    if (a == PLAT_ATTR_INVALID) w->err = plat_last_error();
    else if (!(a & PLAT_ATTR_DIRECTORY)) w->err = PLAT_ERR_DIRECTORY;
    free(api);
}

static void queue_free(DirQueue *q) {
    for (int i = q->head; i < q->count; i++) free(q->items[i]);
    free(q->items);
    *q = (DirQueue){ 0 };
}

/* Moves what the thread found to the listing and to the queue of its root. */
static void walk_flush(WalkThread *t, Walk *w, const wchar_t *dir_rel, int drl) {
    WalkPool *p = t->p;
    FsListing *l = p->l;
    if (!t->hit_count && t->dirs.head == t->dirs.count) return;
    plat_lock(&p->lock);
    for (int i = 0; i < t->hit_count && !p->full; i++) {
        const Hit1 *h = &t->hits[i];
        if (l->total >= FS_SEARCH_MAX) { plat_atomic_set(&l->truncated, 1); p->full = true; break; }
        if (!t->dir_u8)   /* with several roots: the folder's full path */
            t->dir_u8 = p->absolute ? intern_dir(l, t->b.full, (int)wcslen(t->b.full)) : intern_dir(l, dir_rel, drl);
        if (!t->dir_u8 || !add_entry(l, h->name, h->len, h->attrs, h->size, h->mtime, h->id, t->dir_u8, h->rank)) p->full = true;
    }
    bool any = t->dirs.head < t->dirs.count;
    while (t->dirs.head < t->dirs.count && !p->full) {
        wchar_t *d = t->dirs.items[t->dirs.head];
        if (!queue_push(&w->q, d, (int)wcslen(d))) { p->full = true; break; }
        free(d);
        t->dirs.head++;
    }
    plat_unlock(&p->lock);
    if (any) plat_cond_wake_all(&p->more);
    for (int i = 0; i < t->hit_count; i++) free(t->hits[i].name);
    t->hit_count = 0;
    for (; t->dirs.head < t->dirs.count; t->dirs.head++) free(t->dirs.items[t->dirs.head]);
    t->dirs.head = t->dirs.count = 0;
}

/* Reads one folder of the walk and keeps what the query matches. Results keep their folder relative to the root, or as a full
 * path. Without the lock. Returns the error of a root that can't be read. */
static uint32_t walk_folder(WalkThread *t, Walk *w, const wchar_t *dir_rel) {
    FsListing *l = t->p->l;
    WalkBufs *b = &t->b;
    const bool absolute = t->p->absolute;
    int drl = (int)wcslen(dir_rel);
    bool ok = drl ? path_join(b->full, WALK_CAP, w->base, dir_rel)
                  : (wcsncpy(b->full, w->base, WALK_CAP - 1), b->full[WALK_CAP - 1] = 0, true);
    int full_len = ok ? (int)wcslen(b->full) : 0;   /* the folder: tag: and label: look items up by path */
    if (ok) {
        path_for_api(b->api, WALK_CAP, b->full);
        ok = path_join(b->pattern, WALK_CAP, b->api, L"*");
    }
    PlatDir *f = ok ? plat_dir_open(b->pattern, PLAT_DIR_PATTERN | PLAT_DIR_LARGE_FETCH) : NULL;
    if (!f) {
        uint32_t e = ok ? plat_last_error() : PLAT_ERR_FILENAME_EXCED_RANGE;
        if (e == PLAT_ERR_FILE_NOT_FOUND || e == PLAT_ERR_NO_MORE_FILES) return 0;
        if (!drl) return e;
        if (w->flat && e == PLAT_ERR_PATH_NOT_FOUND) return 0;   /* it went since the index gave it */
        plat_atomic_inc(&l->skipped);
        return 0;
    }
    t->dir_u8 = NULL;
    PlatDirEntry fd;
    for (bool more = plat_dir_next(f, &fd); more; more = !l->stop && !t->p->full && plat_dir_next(f, &fd)) {
        const wchar_t *name = fd.name;
        int nl = (int)wcslen(name);
        if ((nl == 1 && name[0] == L'.') || (nl == 2 && name[0] == L'.' && name[1] == L'.')) continue;
        uint32_t attrs = fd.attrs;
        if (!l->opt.hidden && (attrs & PLAT_ATTR_HIDDEN)) continue;
        int rl = drl + (drl ? 1 : 0) + nl;
        if (rl >= WALK_CAP) { plat_atomic_inc(&l->skipped); continue; }
        if (drl) { memcpy(b->rel, dir_rel, sizeof(wchar_t) * (size_t)drl); b->rel[drl] = PLAT_SEP; }
        memcpy(b->rel + rl - nl, name, sizeof(wchar_t) * (size_t)(nl + 1));
        bool dir = (attrs & PLAT_ATTR_DIRECTORY) != 0, bad = false;
        QueryItem it = { name, nl, b->rel, rl, attrs, dir ? 0 : fd.size, fd.written, b->full, full_len };
        int rank = QUERY_RANK_OTHER;
        if (query_match(t->query, &it, &rank)) {
            /* identities hash the path from the root; with several roots, from the root's own path */
            uint64_t id = hash_name(b->rel, rl);
            if (absolute) id ^= hash_name(w->base, w->base_len) * 0x9E3779B97F4A7C15ull;
            wchar_t *copy = malloc(sizeof *copy * (size_t)(nl + 1));
            if (copy) {
                memcpy(copy, name, sizeof *copy * (size_t)(nl + 1));
                t->hits[t->hit_count++] = (Hit1){ copy, nl, attrs, fd.size, fd.written, id, rank };
            } else {
                bad = true;
            }
        }
        if (dir && !w->flat && !is_link_dir(attrs, fd.reparse_tag) &&
            !(absolute && skipped_dir(l, w->base, b->rel, rl, b->dir_abs)) && !queue_push(&t->dirs, b->rel, rl)) bad = true;
        if (bad) {
            plat_lock(&t->p->lock);
            t->p->full = true;
            plat_unlock(&t->p->lock);
        }
        if (t->hit_count == WALK_FLUSH) walk_flush(t, w, dir_rel, drl);
    }
    plat_dir_close(f);
    walk_flush(t, w, dir_rel, drl);
    plat_atomic_inc(&l->folders);
    return 0;
}

/* The next root that has a folder to read and room for one more thread, or NULL (lock held). */
static Walk *walk_next(WalkPool *p) {
    if (p->turn_left <= 0) { p->turn = (p->turn + 1) % p->count; p->turn_left = WALK_TURN; }
    for (int k = 0; k < p->count; k++) {
        Walk *w = &p->walks[p->turn];
        if (!w->err && w->q.head < w->q.count && w->active < w->limit) { p->turn_left--; return w; }
        p->turn = (p->turn + 1) % p->count;
        p->turn_left = WALK_TURN;
    }
    return NULL;
}

static unsigned walk_thread(void *arg) {
    WalkThread *t = arg;
    WalkPool *p = t->p;
    plat_thread_priority(NULL, PLAT_PRIORITY_BELOW_NORMAL);   /* the window stays smooth */
    plat_lock(&p->lock);
    while (!p->full && !p->l->stop) {
        Walk *w = walk_next(p);
        if (!w) {
            if (!p->active) break;
            plat_cond_wait(&p->more, &p->lock, 100);
            continue;
        }
        wchar_t *dir = w->q.items[w->q.head];
        w->q.items[w->q.head++] = NULL;
        w->active++, p->active++;
        plat_unlock(&p->lock);
        uint32_t err = walk_folder(t, w, dir);
        free(dir);
        plat_lock(&p->lock);
        if (err) w->err = err;
        bool waits = w->active-- == w->limit;
        if (!--p->active || waits) plat_cond_wake_all(&p->more);
    }
    bool last = --p->running == 0;
    plat_unlock(&p->lock);
    plat_cond_wake_all(&p->more);
    if (last) plat_event_set(p->done);
    return 0;
}

static void walk_thread_free(WalkThread *t) {
    if (t->thread) { plat_thread_join(t->thread, PLAT_FOREVER); plat_thread_free(t->thread); }
    queue_free(&t->dirs);
    free(t->b.full);
    free(t->b.api);
    free(t->b.pattern);
    free(t->b.rel);
    free(t->b.dir_abs);
    free(t->query);
    free(t);
}

static WalkThread *walk_thread_new(WalkPool *p) {
    WalkThread *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    size_t n = sizeof(wchar_t) * WALK_CAP;
    t->p = p;
    t->b = (WalkBufs){ malloc(n), malloc(n), malloc(n), malloc(n), malloc(n) };
    t->query = query_share(p->l->query);
    if (t->b.full && t->b.api && t->b.pattern && t->b.rel && t->b.dir_abs && t->query) return t;
    walk_thread_free(t);
    return NULL;
}

/* Reads all walks to their end on several threads. This thread publishes what they find. False: no thread could start. */
static bool walk_run(FsListing *l, Walk *walks, int count, bool absolute) {
    WalkPool p = { .l = l, .walks = walks, .count = count, .absolute = absolute, .turn_left = WALK_TURN };
    WalkThread *threads[WALK_THREADS] = { 0 };
    int want = plat_cpu_count(), n = 0, room = 0;
    for (int i = 0; i < count; i++) room += walks[i].limit;
    if (want < 4) want = 4;         /* they mostly wait for the disk and the virus scanner, not for a processor */
    if (want > WALK_THREADS) want = WALK_THREADS;
    if (want > room) want = room;
    plat_lock_init(&p.lock);
    plat_cond_init(&p.more);
    p.done = plat_event_new(false, false);
    plat_lock(&p.lock);             /* no thread begins before running is right */
    for (int i = 0; p.done && i < want; i++) {
        WalkThread *t = walk_thread_new(&p);
        if (t && !(t->thread = plat_thread_start(walk_thread, t))) { walk_thread_free(t); t = NULL; }
        if (!t) break;
        threads[n++] = t;
        p.running++;
    }
    plat_unlock(&p.lock);
    double last = 0;
    while (n && !plat_wait(p.done, 15)) {
        plat_lock(&p.lock);
        int total = l->total;       /* entries before it do not change any more */
        plat_unlock(&p.lock);
        if (!l->stop) search_publish_to(l, total, &last);
    }
    for (int i = 0; i < n; i++) walk_thread_free(threads[i]);
    if (p.done) plat_event_free(p.done);
    return n > 0;
}

/* ---- searches that the caller walks (remote locations) ---- */

static FsListing *start(const wchar_t *dir, const FsOptions *options, Query *query, PlatThreadFn fn);

static unsigned walk_worker(void *arg) {
    FsListing *l = arg;
    uint32_t err = l->walk_rel ? l->walk_fn(l, l->walk_ctx) : PLAT_ERR_NOT_ENOUGH_MEMORY;
    if (l->walk_dir) plat_atomic_inc(&l->folders);   /* the last folder: no fs_walk_folder comes after it */
    if (err && !l->stop) {
        fail(l, err);
        release(l);
        return 0;
    }
    finish(l);
    return 0;
}

bool fs_walk_stopped(FsListing *l) { return l->stop || plat_atomic_get(&l->truncated); }
void fs_walk_skipped(FsListing *l) { plat_atomic_inc(&l->skipped); }

bool fs_walk_folder(FsListing *l, const wchar_t *rel) {
    if (fs_walk_stopped(l)) return false;
    if (l->walk_dir) {   /* the folder before this one is complete */
        plat_atomic_inc(&l->folders);
        search_publish(l, &l->walk_last);
    }
    int n = (int)wcslen(rel);
    if (n >= WALK_CAP - 2) { plat_atomic_inc(&l->skipped); l->walk_dir = NULL; l->walk_drl = -1; return true; }
    l->walk_dir = intern_dir(l, rel, n);
    if (!l->walk_dir) return false;
    wmemcpy(l->walk_rel, rel, (size_t)n + 1);
    l->walk_drl = n;
    return true;
}

bool fs_walk_item(FsListing *l, const wchar_t *name, uint32_t attrs, uint64_t size, uint64_t mtime) {
    if (fs_walk_stopped(l)) return false;
    if (!l->walk_dir || l->walk_drl < 0) return true;   /* no folder, or a path too long */
    int nl = (int)wcslen(name), drl = l->walk_drl;
    if (!l->opt.hidden && (attrs & PLAT_ATTR_HIDDEN)) return true;
    int rl = drl + (drl ? 1 : 0) + nl;
    if (rl >= WALK_CAP) { plat_atomic_inc(&l->skipped); return true; }
    if (drl) l->walk_rel[drl] = PLAT_SEP;
    wmemcpy(l->walk_rel + rl - nl, name, (size_t)nl + 1);
    QueryItem it = { name, nl, l->walk_rel, rl, attrs, (attrs & PLAT_ATTR_DIRECTORY) ? 0 : size, mtime };
    int rank = QUERY_RANK_OTHER;
    bool ok = true;
    if (query_match(l->query, &it, &rank)) {
        if (l->total >= FS_SEARCH_MAX) { plat_atomic_set(&l->truncated, 1); ok = false; }
        else ok = add_entry(l, name, nl, attrs, size, mtime, hash_name(l->walk_rel, rl), l->walk_dir, rank);
    }
    l->walk_rel[drl] = 0;   /* the folder again, for the next item */
    return ok;
}

FsListing *fs_search_walk(const wchar_t *root, Query *q, const FsOptions *options, FsWalkFn fn, void *ctx,
                          void (*ctx_free)(void *ctx)) {
    FsListing *l = start(root, options, q, NULL);
    if (!l) { if (ctx_free) ctx_free(ctx); return NULL; }
    l->walk_fn = fn;
    l->walk_ctx = ctx;
    l->walk_free = ctx_free;
    l->walk_rel = malloc(sizeof(wchar_t) * WALK_CAP);
    l->walk_drl = -1;
    l->thread = plat_thread_start(walk_worker, l);
    if (!l->thread) { l->refs = 1; release(l); return NULL; }
    return l;
}

/* Gives the walk only the folders that can have a result. False: the index has no answer, so it walks all folders. */
static bool walk_indexed(FsListing *l, Walk *w) {
    NameIndexFolders f;
    if (w->err || !nameindex_find(w->base, l->query, l->opt.hidden, l->skip, l->skip_count, &l->stop, &f)) return false;
    DirQueue q = { 0 };
    bool ok = true;
    for (int i = 0; i < f.count && ok; i++) ok = queue_push(&q, f.rel[i], (int)wcslen(f.rel[i]));
    if (ok) {
        queue_free(&w->q);
        w->q = q;
        w->flat = true;
        if (f.unread) plat_atomic_add(&l->skipped, f.unread);
    } else {
        queue_free(&q);
    }
    nameindex_folders_free(&f);
    return ok;
}

static unsigned search_worker(void *arg) {
    FsListing *l = arg;
    int count = l->roots ? l->root_count : 1, failed = 0, walked = 0;
    uint32_t err = 0;
    Walk *walks = calloc((size_t)count, sizeof *walks);
    if (!walks) err = PLAT_ERR_NOT_ENOUGH_MEMORY;
    for (int i = 0; walks && i < count; i++)   /* a walk that never began is a done one */
        if (!l->answered || !l->answered[i]) {
            walk_begin(&walks[i], l->roots ? l->roots[i] : l->dir);
            if (!l->opt.name_index || !walk_indexed(l, &walks[i])) walked++;
        }
    if (walks && !walked) plat_atomic_set(&l->indexed, 1);
    if (walks && !walk_run(l, walks, count, l->roots != NULL)) {
        bool any = false;
        for (int i = 0; i < count; i++) any |= walks[i].q.count > 0 && !walks[i].err;
        if (any) err = PLAT_ERR_NOT_ENOUGH_MEMORY;
    }
    /* A root that's missing or unreadable is skipped, not the whole search, unless there is no other. */
    for (int i = 0; walks && i < count; i++) {
        if (walks[i].err) {
            failed++;
            if (l->roots) plat_atomic_inc(&l->skipped);
            if (failed == count) err = walks[i].err;
        }
        queue_free(&walks[i].q);
    }
    free(walks);
    if (err && !l->stop) {
        fail(l, err);
        release(l);
        return 0;
    }
    finish(l);
    return 0;
}

static FsListing *start(const wchar_t *dir, const FsOptions *options, Query *query, PlatThreadFn fn);

/* ---- indexed searches (goz) ------------------------------------------------------------------------------ */

#define GOZ_FIRST_PAGE 100                /* the first rows come in a page of their own, to show quickly */

/* Cache directory access checks per query. The exact path is part of the key, including on case-sensitive NTFS. */
typedef struct DirSeen { uint64_t hash; wchar_t *rel; int len; const char *u8; int8_t excluded; } DirSeen;
typedef struct DirMap { DirSeen *slots; int cap, used; } DirMap;

static DirSeen *dir_slot(DirMap *m, const wchar_t *rel, int len) {
    if (m->used * 2 >= m->cap) {
        int cap = m->cap ? m->cap * 2 : 1024;
        DirSeen *s = calloc((size_t)cap, sizeof *s);
        if (!s) return NULL;
        for (int i = 0; i < m->cap; i++) {
            if (!m->slots[i].hash) continue;
            int j = (int)(m->slots[i].hash & (uint64_t)(cap - 1));
            while (s[j].hash) j = (j + 1) & (cap - 1);
            s[j] = m->slots[i];
        }
        free(m->slots);
        m->slots = s;
        m->cap = cap;
    }
    uint64_t h = len ? hash_name(rel, len) : 1;
    int j = (int)(h & (uint64_t)(m->cap - 1));
    while (m->slots[j].hash) {
        DirSeen *d = &m->slots[j];
        if (d->hash == h && d->len == len && wmemcmp(d->rel, rel, (size_t)len) == 0) return d;
        j = (j + 1) & (m->cap - 1);
    }
    wchar_t *key = malloc(sizeof *key * (size_t)(len + 1));
    if (!key) return NULL;
    wmemcpy(key, rel, (size_t)len);
    key[len] = 0;
    m->slots[j] = (DirSeen){ .hash = h, .rel = key, .len = len, .excluded = -1 };
    m->used++;
    return &m->slots[j];
}

static bool listable(const wchar_t *api, uint32_t *attrs) {
    PlatFile *h = plat_file_open(api, PLAT_OPEN_LIST | PLAT_OPEN_ATTRS | PLAT_SHARE_ALL | PLAT_OPEN_DIR |
                                      PLAT_OPEN_NO_FOLLOW);
    if (!h) return false;
    uint32_t a = 0, tag = 0;
    bool ok = plat_file_attr_tag(h, &a, &tag) && (a & PLAT_ATTR_DIRECTORY) && !is_link_dir(a, tag);
    if (ok) *attrs = a;
    plat_file_close(h);
    return ok;
}

/* Check every ancestor using the same user token as the folder walk. A stale or inaccessible directory and
 * a descendant reached through a reparse point cannot authorize publishing an elevated index result. */
static bool indexed_dir_allowed(FsListing *l, DirMap *m, wchar_t *path, int root_len, int len, wchar_t *api) {
    wchar_t *rel = path + root_len + 1;
    if (len == 0) return true;
    DirSeen *parent = dir_slot(m, rel, len);
    if (!parent) return false;
    if (parent->excluded >= 0) return !parent->excluded;
    for (int end = 1; end <= len; end++) {
        if (end < len && rel[end] != PLAT_SEP) continue;
        DirSeen *d = dir_slot(m, rel, end);
        if (!d) return false;
        if (d->excluded < 0) {
            wchar_t saved = rel[end];
            rel[end] = 0;
            path_for_api(api, WALK_CAP, path);
            rel[end] = saved;
            uint32_t attrs;
            bool allowed = listable(api, &attrs);
            if (!allowed) plat_atomic_inc(&l->skipped);
            d->excluded = !allowed || (!l->opt.hidden && (attrs & PLAT_ATTR_HIDDEN));
        }
        if (d->excluded) {
            parent = dir_slot(m, rel, len);
            if (parent) parent->excluded = 1;
            return false;
        }
    }
    return true;
}

static const char *dir_u8(FsListing *l, DirMap *m, const wchar_t *rel, int len) {
    DirSeen *d = dir_slot(m, rel, len);
    if (!d) return NULL;
    if (!d->u8) d->u8 = intern_dir(l, rel, len);
    return d->u8;
}

static bool indexed_relative_path(const wchar_t *rel, int len) {
    int component = 0;
    for (int end = 0; end <= len; end++) {
        wchar_t c = rel[end];
        if (end < len && (PLAT_ROOT_LEN > 1 && (c < L' ' || wcschr(L"/:*?\"<>|", c)))) return false;
        if (end < len && c != PLAT_SEP) continue;
        int n = end - component;
        if (!n || (n == 1 && rel[component] == L'.') ||
            (n == 2 && rel[component] == L'.' && rel[component + 1] == L'.')) return false;
        component = end + 1;
    }
    return true;
}

/* The index supplies candidates. Publish only a current entry the user could see in a normal walk. */
static bool indexed_result(FsListing *l, const wchar_t *root, int root_len, DirMap *m, bool absolute,
                           wchar_t *path, int n, wchar_t *full) {
    if (n <= root_len + 1 || path[root_len] != PLAT_SEP ||
        !plat_path_equal(path, root_len, root, root_len)) return true;
    const wchar_t *rel = path + root_len + 1;
    int rl = n - root_len - 1;
    if (!indexed_relative_path(rel, rl)) return true;
    const wchar_t *name = wcsrchr(rel, PLAT_SEP);
    name = name ? name + 1 : rel;
    int nl = (int)(rel + rl - name);
    int dl = (int)(name - rel) - (name > rel ? 1 : 0);
    if (absolute && dl > 0) {
        for (int i = 0; i < l->skip_count; i++) {
            int prefix = trimmed_len(l->skip[i]);
            if (prefix > root_len && prefix <= n - nl - 1 && path[prefix] == PLAT_SEP &&
                plat_path_equal(path, prefix, l->skip[i], prefix)) return true;
        }
    }
    if (!indexed_dir_allowed(l, m, path, root_len, dl, full)) return true;
    path_for_api(full, WALK_CAP, path);
    PlatStat info;
    if (!plat_stat(full, &info)) return true;
    uint32_t attrs = info.attrs;
    if (!l->opt.hidden && (attrs & PLAT_ATTR_HIDDEN)) return true;
    uint64_t size = (attrs & PLAT_ATTR_DIRECTORY) ? 0 : info.size;
    uint64_t mtime = info.written;
    QueryItem qi = { name, nl, rel, rl, attrs, size, mtime, path, n - nl - 1 };
    int rank = QUERY_RANK_OTHER;
    if (!query_match(l->query, &qi, &rank)) return true;
    if (l->total >= FS_SEARCH_MAX) { plat_atomic_set(&l->truncated, 1); return false; }
    int full_parent = dl ? root_len + 1 + dl : root_len + ((root_len == 2 && root[1] == L':') || !root_len);
    const char *du = absolute ? dir_u8(l, m, path, full_parent) : dir_u8(l, m, rel, dl);
    uint64_t id = absolute ? hash_name(path, n) : hash_name(rel, rl);
    return du && add_entry(l, name, nl, attrs, size, mtime, id, du, rank);
}

/* One folder or drive that a search asks goz about. */
typedef struct GozRoot {
    const wchar_t *dir;
    int len;                              /* without trailing separators */
    DirMap dirs;
    uint64_t total;
    bool any;                             /* goz answered: its rows may be in the listing, so it isn't walked */
    bool finished;                        /* ... to the end of the last query */
} GozRoot;

/* One page of goz's rows into the listing. False when the listing is full or out of memory. */
static bool goz_rows(FsListing *l, const GozPage *pg, GozRoot *r, wchar_t *path, wchar_t *full, double *last) {
    for (int i = 0; i < pg->count && !l->stop; i++) {
        const GozItem *it = &pg->items[i];
        int n = goz_path(it->path, it->path_len, path, WALK_CAP);
        if (!indexed_result(l, r->dir, r->len, &r->dirs, l->roots != NULL, path, n, full)) return false;
        if ((i & 255) == 0) search_publish(l, last);
    }
    search_publish(l, last);
    return true;
}

static bool cache_candidate(FsListing *l, const wchar_t *path, int n, int root_len) {
    if (n <= root_len + 1) return false;
    const wchar_t *rel = path + root_len + 1;
    const wchar_t *name = wcsrchr(rel, PLAT_SEP);
    name = name ? name + 1 : rel;
    QueryItem candidate = { .name = name, .name_len = (int)wcslen(name), .rel = rel, .rel_len = n - root_len - 1 };
    return query_path_candidate(l->query, &candidate);
}

static unsigned local_index_worker(void *arg) {
    FsListing *l = arg;
    sqlite3 *db = catalog_reader();
    sqlite3_stmt **rows = db ? calloc((size_t)l->root_count, sizeof *rows) : NULL;
    bool usable = rows && sqlite3_exec(db, "BEGIN", NULL, NULL, NULL) == SQLITE_OK;
    int skipped = 0;
    for (int i = 0; i < l->root_count && usable && !l->stop; i++) {
        rows[i] = catalog_paths(db, l->roots[i], &skipped);
        usable = rows[i] != NULL;
    }
    if (usable && !l->stop) {
        plat_atomic_set(&l->skipped, skipped);
        wchar_t full[WALK_CAP], path[WALK_CAP];
        double last = 0;
        bool room = true;
        for (int i = 0; i < l->root_count && room && !l->stop; i++) {
            DirMap map = { 0 };
            int root_len = trimmed_len(l->roots[i]);
            int step = SQLITE_DONE, visited = 0;
            while (!l->stop && (step = sqlite3_step(rows[i])) == SQLITE_ROW) {
                const char *text = (const char *)sqlite3_column_text(rows[i], 0);
                if (!text) continue;
                int n = w_from_u8(path, WALK_CAP, text, -1);
                if (cache_candidate(l, path, n, root_len) &&
                    !indexed_result(l, l->roots[i], root_len, &map, true, path, n, full)) { room = false; break; }
                if ((++visited & 255) == 0) search_publish(l, &last);
            }
            if (step != SQLITE_DONE && room && !l->stop) plat_atomic_set(&l->index_incomplete, 1);
            for (int k = 0; k < map.cap; k++) free(map.slots[k].rel);
            free(map.slots);
        }
        plat_atomic_set(&l->indexed, 1);
    }
    if (rows) for (int i = 0; i < l->root_count; i++) sqlite3_finalize(rows[i]);
    free(rows);
    sqlite3_close(db);
    if (!usable && !l->stop) return search_worker(arg);
    finish(l);
    return 0;
}

/* One query to its last page. True when it ended normally, so the connection can serve another; false when it
 * failed, was cancelled, or the listing filled up (*room) and the rest was left unread. */
static bool goz_run(FsListing *l, GozConn *c, const char *text, uint32_t offset, uint32_t limit, GozRoot *r,
                    wchar_t *path, wchar_t *full, double *last, bool *room) {
    if (!goz_query(c, text, r->dir, offset, limit)) return false;
    GozPage pg;
    char err[200];
    bool more = true;
    while (more && !l->stop) {
        if (goz_next(c, &pg, err, sizeof err) != 1) return false;
        r->any = true;
        more = pg.more;
        r->total = pg.total;
        if (pg.incomplete) plat_atomic_set(&l->index_incomplete, 1);
        if (!goz_rows(l, &pg, r, path, full, last)) { *room = false; return false; }
    }
    return !more;
}

/* False when goz has no item at all below the root: a drive that it doesn't index (FAT32, exFAT, left out in its
 * settings) gets "no matches" from it, with nothing that says so. Such a root is walked. */
static bool goz_knows(GozConn *c, GozRoot *r) {
    GozPage pg = { .more = true };
    char err[200];
    uint64_t total = 0;
    if (!goz_query(c, "", r->dir, 0, 1)) { r->finished = false; return false; }
    while (pg.more) {
        if (goz_next(c, &pg, err, sizeof err) != 1) { r->finished = false; return false; }
        total = pg.total;
    }
    return total > 0;
}

/* The connection that fs_release closes to cancel the search. */
static void goz_in_use(FsListing *l, GozConn *c) {
    plat_lock(&l->lock);
    l->goz = c;
    plat_unlock(&l->lock);
    if (c && l->stop) goz_cancel(c);
}

/* Runs the search on goz, for the folder or for each of the roots. Returns false when goz can't answer (not
 * running, not ready, refused the query): the walk takes over, for the roots that l->answered doesn't have. */
static bool goz_search(FsListing *l, double *last) {
    char text[4096];
    if (!query_goz_text(l->query, text, sizeof text)) return false;
    int count = l->roots ? l->root_count : 1, answered = 0;
    GozRoot *roots = calloc((size_t)count, sizeof *roots);
    if (l->roots) l->answered = calloc((size_t)count, sizeof *l->answered);
    wchar_t *path = malloc(sizeof(wchar_t) * WALK_CAP), *full = malloc(sizeof(wchar_t) * WALK_CAP);
    bool room = true, usable = roots && path && full && (!l->roots || l->answered);
    GozConn *c = NULL;
    /* The first page of each root alone, so the first rows of every drive show quickly; then everything after it,
     * in goz's own pages. A query that failed ends its connection: the next root gets a new one. */
    for (int pass = 0; usable && pass < 2; pass++) {
        for (int i = 0; i < count && room && usable && !l->stop; i++) {
            GozRoot *r = &roots[i];
            if (pass == 0) {
                r->dir = l->roots ? l->roots[i] : l->dir;
                r->len = trimmed_len(r->dir);
                uint32_t attrs;
                path_for_api(full, WALK_CAP, r->dir);
                if (!listable(full, &attrs)) continue;
            } else if (!r->finished || r->total <= GOZ_FIRST_PAGE) {
                continue;
            }
            if (!c) {
                c = goz_take(NULL);
                if (!c || !goz_hello(c)->ready) {
                    if (c) goz_give(c, true);
                    c = NULL;
                    usable = false;
                    if (pass == 1) plat_atomic_set(&l->index_incomplete, 1);
                    break;
                }
                goz_in_use(l, c);
            }
            r->finished = goz_run(l, c, text, pass ? GOZ_FIRST_PAGE : 0, pass ? 0 : GOZ_FIRST_PAGE, r, path, full,
                                  last, &room);
            if (pass == 0 && r->finished && !r->total && !l->stop) r->any = goz_knows(c, r);
            if (!r->finished) {
                goz_in_use(l, NULL);
                goz_give(c, false);
                c = NULL;
            }
        }
    }
    if (c) {
        goz_in_use(l, NULL);
        goz_give(c, !l->stop);
    }
    for (int i = 0; roots && i < count; i++) {
        if (roots[i].any) {
            answered++;
            if (l->answered) l->answered[i] = true;
            if (!roots[i].finished && !l->stop && !l->truncated) plat_atomic_set(&l->index_incomplete, 1);
        }
        for (int k = 0; k < roots[i].dirs.cap; k++) free(roots[i].dirs.slots[k].rel);
        free(roots[i].dirs.slots);
    }
    free(roots);
    free(path);
    free(full);
    if (answered < count && (room || !answered)) return false;   /* a full listing leaves nothing to walk for */
    plat_atomic_set(&l->indexed, 1);
    return true;
}

static unsigned indexed_worker(void *arg) {
    FsListing *l = arg;
    double last = 0;
    if (goz_search(l, &last) || l->stop) { finish(l); return 0; }
    return search_worker(arg);   /* goz couldn't answer: walk the folders */
}

FsListing *fs_search_indexed(const wchar_t *root, Query *q, const FsOptions *options) {
    return start(root, options, q, indexed_worker);
}

/* ---- content searches (ripgrep) ------------------------------------------------------------------ */

#define CLOUD_ATTRS (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)
#define SNIPPET_LEAD 40                   /* bytes kept before a match that starts far into its line */
#define SNIPPET_MAX 400
#define JSON_LINE_MAX (8 << 20)           /* longer rg output lines (huge minified files) are dropped */

typedef struct Buf { char *p; size_t n, cap; bool failed; } Buf;

static void buf_put(Buf *b, const char *s, size_t n) {
    if (b->failed) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 4096;
        while (cap < b->n + n + 1) cap *= 2;
        char *p = realloc(b->p, cap);
        if (!p) { b->failed = true; return; }
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void buf_putc(Buf *b, char c) { buf_put(b, &c, 1); }

/* A path as part of an ignore-file line: forward slashes and every glob character escaped. last: the line ends here. */
static void ignore_path(Buf *b, const wchar_t *path, int len, bool last) {
    char u8[32768 * 3];
    int n = plat_utf16_to_utf8(path, len, u8, (int)sizeof u8);
    for (int i = 0; i < n; i++) {
        char c = u8[i];
        if (c == PLAT_SEPC) { buf_putc(b, '/'); continue; }
        if (strchr("*?[]{}!#\\", c) || (c == ' ' && last && i == n - 1)) buf_putc(b, '\\');
        buf_putc(b, c);
    }
}

/* One ignore-file line that matches exactly rel below the root, anchored. top: the full root when rg searches it by that
 * path; NULL when the root is rg's working folder. */
static void ignore_line(Buf *b, const wchar_t *top, const wchar_t *rel, int len, bool dir) {
    buf_putc(b, '/');
    if (top) {
        ignore_path(b, top, (int)wcslen(top), false);
        buf_putc(b, '/');
    }
    ignore_path(b, rel, len, true);
    if (dir) buf_putc(b, '/');
    buf_putc(b, '\n');
}

/* The metadata-only walk: what rg must not read. False when the root can't be read (err says why). */
static bool content_prewalk(FsListing *l, const wchar_t *top, Buf *ignore, DocItems *docs, uint32_t *err) {
    enum { CAP = 32768 };
    wchar_t *full = malloc(sizeof(wchar_t) * CAP), *api = malloc(sizeof(wchar_t) * CAP);
    wchar_t *pattern = malloc(sizeof(wchar_t) * CAP), *rel = malloc(sizeof(wchar_t) * CAP);
    DirQueue q = { 0 };
    *err = 0;
    if (!full || !api || !pattern || !rel || !queue_push(&q, L"", 0)) *err = PLAT_ERR_NOT_ENOUGH_MEMORY;
    if (!*err) {
        path_for_api(api, CAP, l->dir);
        uint32_t a = plat_attrs(api);
        if (a == PLAT_ATTR_INVALID) *err = plat_last_error();
        else if (!(a & PLAT_ATTR_DIRECTORY)) *err = PLAT_ERR_DIRECTORY;
    }
    bool root = true;
    while (!*err && q.head < q.count && !l->stop) {
        wchar_t *dir_rel = q.items[q.head];
        q.items[q.head++] = NULL;
        int drl = (int)wcslen(dir_rel);
        bool ok = drl ? path_join(full, CAP, l->dir, dir_rel) : (wcsncpy(full, l->dir, CAP - 1), full[CAP - 1] = 0, true);
        if (ok) { path_for_api(api, CAP, full); ok = path_join(pattern, CAP, api, L"*"); }
        PlatDir *f = ok ? plat_dir_open(pattern, PLAT_DIR_PATTERN | PLAT_DIR_LARGE_FETCH) : NULL;
        if (!f) {
            uint32_t e = ok ? plat_last_error() : PLAT_ERR_FILENAME_EXCED_RANGE;
            if (e != PLAT_ERR_FILE_NOT_FOUND && e != PLAT_ERR_NO_MORE_FILES) {
                if (root) *err = e;
                else plat_atomic_inc(&l->skipped);
            }
            free(dir_rel);
            root = false;
            continue;
        }
        PlatDirEntry fd;
        for (bool more = plat_dir_next(f, &fd); more; more = !l->stop && plat_dir_next(f, &fd)) {
            const wchar_t *name = fd.name;
            int nl = (int)wcslen(name);
            if ((nl == 1 && name[0] == L'.') || (nl == 2 && name[0] == L'.' && name[1] == L'.')) continue;
            int rl = drl + (drl ? 1 : 0) + nl;
            if (rl >= CAP) continue;
            if (drl) { memcpy(rel, dir_rel, sizeof(wchar_t) * (size_t)drl); rel[drl] = PLAT_SEP; }
            memcpy(rel + rl - nl, name, sizeof(wchar_t) * (size_t)(nl + 1));
            uint32_t a = fd.attrs;
            bool dir = (a & PLAT_ATTR_DIRECTORY) != 0;
            if ((!l->opt.hidden && (a & PLAT_ATTR_HIDDEN)) || (dir && is_link_dir(a, fd.reparse_tag))) {
                ignore_line(ignore, top, rel, rl, dir);
                continue;
            }
            if (!dir && (a & CLOUD_ATTRS) && !l->opt.include_cloud) {
                ignore_line(ignore, top, rel, rl, false);
                plat_atomic_inc(&l->cloud);
                continue;
            }
            if (dir && !queue_push(&q, rel, rl)) { *err = PLAT_ERR_NOT_ENOUGH_MEMORY; break; }
            if (!dir && l->opt.documents && docsearch_is_document(name) &&
                !docitems_add(docs, rel, rl, fd.size, fd.written, a)) { *err = PLAT_ERR_NOT_ENOUGH_MEMORY; break; }
        }
        plat_dir_close(f);
        free(dir_rel);
        plat_atomic_inc(&l->folders);
        root = false;
    }
    for (int i = q.head; i < q.count; i++) free(q.items[i]);
    free(q.items);
    free(full);
    free(api);
    free(pattern);
    free(rel);
    if (ignore->failed && !*err) *err = PLAT_ERR_NOT_ENOUGH_MEMORY;
    return *err == 0;
}

/* A trimmed, single-line snippet around the match at [start, stop) of line. */
static void make_snippet(FsListing *l, FsEntry *e, const char *line, int n, int start, int stop) {
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) n--;
    if (start > n) start = n;
    if (stop > n) stop = n;
    if (stop < start) stop = start;
    int from = 0;
    while (from < start && (line[from] == ' ' || line[from] == '\t')) from++;
    bool cut = false;
    if (start - from > SNIPPET_LEAD + 20) {
        from = start - SNIPPET_LEAD;
        while (from < start && ((unsigned char)line[from] & 0xC0) == 0x80) from++;
        cut = true;
    }
    int to = n;
    if (to - from > SNIPPET_MAX) {
        to = from + SNIPPET_MAX;
        while (to > from && ((unsigned char)line[to] & 0xC0) == 0x80) to--;
    }
    int lead = cut ? 3 : 0;
    char *s = arena(l, (size_t)(to - from + lead + 1));
    if (!s) return;
    if (cut) memcpy(s, "\xE2\x80\xA6", 3);   /* … */
    for (int i = from; i < to; i++) {
        char c = line[i];
        s[lead + i - from] = (unsigned char)c < 32 ? ' ' : c;
    }
    s[lead + to - from] = 0;
    e->snippet = s;
    e->hit = (uint16_t)(start - from + lead);
    e->hit_len = (uint16_t)((stop < to ? stop : to) - start);
}

typedef struct Hit {
    char path[32768];                     /* rg's path, below the root ("sub\\a.txt") */
    int path_len;
    RgMatch m;                            /* the first matching line */
    int hits;
} Hit;

/* A file with matches: a result with the file's metadata and its first match (l->add_lock is held). */
static void add_match(FsListing *l, const wchar_t *rel, const RgMatch *m, int hits, const char *place, const char **dir_cache,
                      wchar_t *dir_w, int *dir_wn) {
    wchar_t full[32768], api[32768];
    int rn = (int)wcslen(rel);
    if (!path_join(full, countof(full), l->dir, rel)) return;
    path_for_api(api, countof(api), full);
    PlatStat fa;
    if (!plat_stat(api, &fa)) return;   /* gone since */
    const wchar_t *slash = wcsrchr(rel, PLAT_SEP);
    int dn = slash ? (int)(slash - rel) : 0;
    const wchar_t *name = slash ? slash + 1 : rel;
    if (!*dir_cache || dn != *dir_wn || wcsncmp(dir_w, rel, (size_t)dn) != 0) {
        *dir_cache = intern_dir(l, rel, dn);
        memcpy(dir_w, rel, sizeof(wchar_t) * (size_t)dn);
        *dir_wn = dn;
    }
    if (!*dir_cache || l->total >= FS_SEARCH_MAX) { if (*dir_cache) plat_atomic_set(&l->truncated, 1); return; }
    uint64_t size = fa.size;
    uint64_t mt = fa.written;
    int before = l->total;
    if (!add_entry(l, name, (int)wcslen(name), fa.attrs, size, mt, hash_name(rel, rn), *dir_cache, 0) || l->total == before)
        return;   /* no memory, or a file that became hidden after the walk: it has no entry */
    FsEntry *e = entry_at(l, l->total - 1);
    e->snippet = e->place = NULL;
    e->line = (uint32_t)(!place && m->line_no > 0 ? m->line_no : 0);
    e->hits = (uint16_t)(hits < FS_CONTENT_HITS ? hits : FS_CONTENT_HITS);
    if (place) {
        size_t n = strlen(place) + 1;
        char *s = arena(l, n);
        if (s) memcpy(s, place, n);
        e->place = s ? s : "";
    }
    if (m->line) make_snippet(l, e, m->line, m->line_len, m->start, m->stop);
}

/* A file rg finished. */
static void add_hit(FsListing *l, Hit *h, const char **dir_cache, wchar_t *dir_w, int *dir_wn) {
    wchar_t rel[32768];
    const char *p = h->path;
    int pn = h->path_len;
    if (pn >= 2 && p[0] == '.' && plat_is_sep(p[1])) { p += 2; pn -= 2; }
    int rn = plat_utf8_to_utf16(p, pn, rel, countof(rel) - 1);
    if (rn <= 0) return;
    rel[rn] = 0;
    for (int i = 0; i < rn; i++) if (rel[i] == L'/') rel[i] = PLAT_SEP;
    if (l->rg_root_len && rn > l->rg_root_len) {   /* rg got the full root: keep the path below it */
        int from = l->rg_root_len;
        while (rel[from] == PLAT_SEP) from++;
        wmemmove(rel, rel + from, (size_t)(rn - from) + 1);
    }
    plat_lock(&l->add_lock);
    add_match(l, rel, &h->m, h->hits, NULL, dir_cache, dir_w, dir_wn);
    plat_unlock(&l->add_lock);
}

/* ---- the documents of a content search (docsearch.h) ---- */

/* A document with matches, on the thread of docsearch.c that reads them. */
static void add_document(void *ctx, const DocHit *h) {
    FsListing *l = ctx;
    char place[300] = "";
    if (h->kind == DOC_MARK_PAGE) snprintf(place, sizeof place, "Page %s", h->place);
    else if (h->kind == DOC_MARK_SLIDE) snprintf(place, sizeof place, "Slide %s", h->place);
    else if (h->kind == DOC_MARK_SHEET) snprintf(place, sizeof place, "Sheet \"%s\"", h->place);
    const char *dir = NULL;
    wchar_t *dir_w = malloc(sizeof(wchar_t) * 32768);
    int dir_wn = -1;
    if (!dir_w) return;
    plat_lock(&l->add_lock);
    add_match(l, h->item->rel, h->first, h->hits, place, &dir, dir_w, &dir_wn);
    search_publish(l, &l->added);
    plat_unlock(&l->add_lock);
    free(dir_w);
}

static unsigned documents_worker(void *arg) {
    docsearch_run(((FsListing *)arg)->docs);
    return 0;
}

/* Starts the search in the documents. NULL when there is nothing to do. */
static PlatThread *start_documents(FsListing *l, DocItems *docs) {
    DocSearchSpec spec = { .root = l->dir, .rg = l->rg, .pattern = l->pattern, .regex = l->regex,
                           .cache = l->opt.document_cache, .online = l->opt.include_cloud,
                           .all = !plat_atomic_get(&l->skipped), .hit = add_document, .ctx = l };
    plat_atomic_set(&l->doc_count, docs->n);
    DocSearch *d = docsearch_new(&spec, docs);
    if (!d) return NULL;
    plat_atomic_set_ptr((void *volatile *)&l->docs, d);   /* the listing owns it now; fs_release stops it */
    if (plat_atomic_get(&l->stop)) docsearch_stop(d);
    return plat_thread_start(documents_worker, l);
}

/* One line of rg --json output. */
static void content_line(FsListing *l, const char *s, int n, Hit *h, const char **dir_cache, wchar_t *dir_w,
                         int *dir_wn) {
    const char *end = s + n;
    if (!strncmp(s, "{\"type\":\"begin\"", 15)) {
        h->hits = 0;
        free(h->m.line);
        h->m.line = NULL;
        h->path_len = 0;
        rg_text_field(s, end, "\"path\":", h->path, sizeof h->path, &h->path_len);
    } else if (!strncmp(s, "{\"type\":\"match\"", 15)) {
        if (h->hits++ > 0) return;
        rg_line_match(s, n, h->path, sizeof h->path, &h->path_len, &h->m);
    } else if (!strncmp(s, "{\"type\":\"end\"", 13)) {
        if (h->hits > 0 && h->path_len > 0) add_hit(l, h, dir_cache, dir_w, dir_wn);
        free(h->m.line);
        h->m.line = NULL;
        h->hits = 0;
    }
}

static unsigned content_worker(void *arg) {
    FsListing *l = arg;
    Buf ignore = { 0 };
    DocItems docs = { 0 };
    uint32_t err = 0;
    if (l->opt.documents)                 /* rg reads only the bytes of a document */
        for (int i = 0; docsearch_extensions[i]; i++) {
            char line[40];                /* files with this extension, and not a folder with such a name */
            int k = snprintf(line, sizeof line, "*.%s\n!*.%s/\n", docsearch_extensions[i], docsearch_extensions[i]);
            buf_put(&ignore, line, (size_t)k);
        }
    /* Windows takes no working folder longer than MAX_PATH. Then rg starts in the temporary folder and gets the full root
     * (with \\?\) as its search path. The ignore lines and the result paths have that prefix too. */
    wchar_t *top = PLAT_ROOT_LEN != 1 && wcslen(l->dir) >= 258 ? malloc(sizeof(wchar_t) * 32768) : NULL;
    if (top) {
        path_for_api(top, 32768, l->dir);
        size_t len = wcslen(top);
        while (len && top[len - 1] == PLAT_SEP) top[--len] = 0;
        l->rg_root_len = (int)len;
    }
    if (!content_prewalk(l, top, &ignore, &docs, &err)) {
        free(top);
        docitems_free(&docs);
        free(ignore.p);
        if (!l->stop) fail(l, err);
        release(l);
        return 0;
    }

    /* the ignore list in a temporary file that goes when its handle closes, even if we crash */
    wchar_t tmp[PLAT_PATH_MAX + 64] = L"";
    PlatFile *ign = NULL;
    if (ignore.n) {
        wchar_t dir[PLAT_PATH_MAX];
        plat_temp_dir(dir, PLAT_PATH_MAX);
        _snwprintf(tmp, countof(tmp), L"%lsConqueror-rg-%lu-%p.ignore", dir, (unsigned long)plat_process_id(), (void *)l);
        ign = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_SHARE_READ | PLAT_SHARE_DELETE | PLAT_CREATE_ALWAYS |
                                  PLAT_NEW_TEMPORARY | PLAT_OPEN_DELETE_ON_CLOSE);
        uint32_t w = 0;
        if (!ign || !plat_file_write(ign, ignore.p, (uint32_t)ignore.n, &w) || w != ignore.n) {
            if (ign) plat_file_close(ign);
            free(top);
            free(ignore.p);
            docitems_free(&docs);
            snprintf(l->message, sizeof l->message, "Couldn't write the list of files to leave out");
            finish(l);
            return 0;
        }
    }
    free(ignore.p);
    PlatThread *doc_thread = l->opt.documents ? start_documents(l, &docs) : NULL;

    /* rg, started suspended in a job that kills it when we close the job (cancel, exit or crash) */
    wchar_t *cl = malloc(sizeof(wchar_t) * 32768);
    int n = 0;
    bool ok = cl != NULL;
    wchar_t pat[4096];
    w_from_u8(pat, countof(pat), l->pattern, -1);
    const wchar_t *base[] = { L"--json", L"--no-config", L"--no-messages", L"--no-ignore", L"--hidden", L"--ignore-case",
                              L"--max-count", L"100" };
    if (ok) ok = win_arg_append(cl, 32768, &n, l->rg);
    for (int i = 0; ok && i < countof(base); i++) ok = win_arg_append(cl, 32768, &n, base[i]);
    if (ok && !l->regex) ok = win_arg_append(cl, 32768, &n, L"--fixed-strings");
    /* With --crlf, $ also matches before \r\n. rg then refuses a pattern that looks for \r itself. */
    if (ok && l->regex && !strstr(l->pattern, "\\r")) ok = win_arg_append(cl, 32768, &n, L"--crlf");
    if (ok && ign)
        ok = win_arg_append(cl, 32768, &n, L"--ignore-file") && win_arg_append(cl, 32768, &n, tmp) &&
             win_arg_append(cl, 32768, &n, L"--ignore-file-case-insensitive");
    if (ok) ok = win_arg_append(cl, 32768, &n, L"--regexp") && win_arg_append(cl, 32768, &n, pat) &&
                 win_arg_append(cl, 32768, &n, L"--") && win_arg_append(cl, 32768, &n, top ? top : L".");
    wchar_t short_cwd[PLAT_PATH_MAX] = L"";
    if (top) plat_temp_dir(short_cwd, PLAT_PATH_MAX);

    PlatFile *out_r = NULL, *out_w = NULL, *err_r = NULL, *err_w = NULL, *nul = NULL;
    PlatProc *proc = NULL;
    if (ok) ok = plat_pipe(&out_r, &out_w, 1 << 16, false, true) && plat_pipe(&err_r, &err_w, 1 << 16, false, true);
    if (ok) {
        nul = plat_file_open(L"NUL", PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT);
        ok = nul != NULL;
    }
    if (ok) {
        /* only these three handles reach rg, so a search in another tab never holds our pipe open */
        PlatProcSpec spec = { .exe = l->rg, .cmdline = cl, .cwd = top ? short_cwd : l->dir,
                              .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_KILL_ON_CLOSE | PLAT_PROC_INHERIT,
                              .std_in = nul, .std_out = out_w, .std_err = err_w };
        bool create_failed = false;
        proc = plat_launch_helper(&spec, &create_failed);
        ok = proc != NULL;
        if (!ok && create_failed)
            snprintf(l->message, sizeof l->message, "Couldn't start ripgrep (error %lu)", (unsigned long)plat_last_error());
        else if (!ok)
            snprintf(l->message, sizeof l->message, "Couldn't prepare ripgrep");
    } else if (!l->message[0]) {
        snprintf(l->message, sizeof l->message, "Couldn't prepare ripgrep");
    }
    if (ok) {
        plat_atomic_set_ptr((void *volatile *)&l->proc, proc);   /* the listing owns it now; fs_release ends it */
        if (l->stop) plat_proc_kill(proc, 1);
    }
    plat_file_close(out_w);
    plat_file_close(err_w);
    plat_file_close(nul);
    free(cl);
    free(top);

    /* rg's output, a line at a time */
    if (ok) {
        Hit *h = calloc(1, sizeof *h);
        size_t cap = 1 << 16, len = 0;
        char *line = malloc(cap);
        const char *dir_cache = NULL;
        wchar_t *dir_w = malloc(sizeof(wchar_t) * 32768);
        int dir_wn = -1;
        bool skipping = false;
        char chunk[1 << 16];
        uint32_t got;
        while (h && line && dir_w && !l->stop && plat_file_read(out_r, chunk, sizeof chunk, &got) && got) {
            for (uint32_t i = 0; i < got; i++) {
                char c = chunk[i];
                if (c == '\n') {
                    if (!skipping && len) { line[len] = 0; content_line(l, line, (int)len, h, &dir_cache, dir_w, &dir_wn); }
                    len = 0;
                    skipping = false;
                    continue;
                }
                if (skipping) continue;
                if (len + 2 > cap) {
                    if (cap >= JSON_LINE_MAX) { skipping = true; continue; }
                    char *bigger = realloc(line, cap * 2);
                    if (!bigger) { skipping = true; continue; }
                    line = bigger;
                    cap *= 2;
                }
                line[len++] = c;
            }
            plat_lock(&l->add_lock);
            search_publish(l, &l->added);
            plat_unlock(&l->add_lock);
        }
        if (h) free(h->m.line);
        free(h);
        free(line);
        free(dir_w);
        if (l->stop) plat_proc_kill(proc, 1);
        plat_wait(proc, 5000);
        uint32_t code = 0;
        plat_proc_exit_code(proc, &code);
        plat_lock(&l->add_lock);
        bool none = l->total == 0;
        plat_unlock(&l->add_lock);
        if (!l->stop && code == 2 && none) {
            /* rg refused the pattern: its last line says why ("error: unclosed group") */
            char e[4096];
            uint32_t en = 0;
            if (plat_file_read(err_r, e, sizeof e - 1, &en)) {
                e[en] = 0;
                while (en && (e[en - 1] == '\n' || e[en - 1] == '\r' || e[en - 1] == ' ')) e[--en] = 0;
                char *lastl = strrchr(e, '\n');
                lastl = lastl ? lastl + 1 : e;
                if (!strncmp(lastl, "error: ", 7)) lastl += 7;
                /* exit 2 with nothing said is an unreadable file (--no-messages): not an error */
                if (*lastl) snprintf(l->message, sizeof l->message, "%s", lastl);
            }
        }
    }
    plat_file_close(out_r);
    plat_file_close(err_r);
    if (ign) plat_file_close(ign);   /* deletes the ignore list */
    if (doc_thread) {
        plat_thread_join(doc_thread, PLAT_FOREVER);
        plat_thread_free(doc_thread);
    }
    finish(l);
    return 0;
}

FsListing *fs_content_search(const wchar_t *root, const char *pattern, bool regex, const wchar_t *rg,
                             const FsOptions *options) {
    char *pat = _strdup(pattern ? pattern : "");
    wchar_t *rgd = rg ? w_dup(rg) : NULL;
    if (!pat || !rgd) { free(pat); free(rgd); return NULL; }
    FsOptions o = *options;
    FsListing *l = start(root, &o, NULL, NULL);   /* not started yet: the worker needs the pattern first */
    if (!l) { free(pat); free(rgd); return NULL; }
    l->pattern = pat;
    l->rg = rgd;
    l->regex = regex;
    l->thread = plat_thread_start(content_worker, l);
    if (!l->thread) { l->refs = 1; release(l); return NULL; }
    return l;
}

bool fs_is_content(const FsListing *l) { return l && l->pattern; }

static bool is_file(const wchar_t *p) {
    uint32_t a = plat_attrs(p);
    return a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY);
}

bool fs_tool_beside(const wchar_t *dir, const wchar_t *name, wchar_t *out, int cap) {
    bool media = !wcscmp(name, L"ffmpeg" PLAT_EXE) || !wcscmp(name, L"ffprobe" PLAT_EXE);
    return (media && path_join(out, cap, dir, L"ffmpeg" PLAT_SEPW) && wcslen(out) + wcslen(name) < (size_t)cap && is_file(wcscat(out, name))) ||
           (path_join(out, cap, dir, name) && is_file(out));
}

void fs_tools_on_path(void) {
    enum { PATH_CAP = 32767 };      /* the limit of Windows for one variable */
    wchar_t exe[PLAT_PATH_MAX], dir[PLAT_PATH_MAX], tools[PLAT_PATH_MAX];
    int n = plat_exe_path(exe, countof(exe));
    if (n <= 0 || n >= countof(exe) || !path_parent(exe, dir, countof(dir)) || !path_join(tools, countof(tools), dir, L"ffmpeg")) return;
    uint32_t a = plat_attrs(tools);
    if (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY)) return;
    wchar_t *path = malloc(sizeof(wchar_t) * PATH_CAP);
    n = path ? plat_env_get(L"PATH", path, PATH_CAP) : 0;
    if (path && n >= 0 && (size_t)n + wcslen(tools) + 2 < PATH_CAP) {
        if (n <= 0) path[0] = 0;
        size_t t = wcslen(tools), len = wcslen(path);
        bool there = len >= t && !wcscmp(path + len - t, tools);        /* a new window gets the PATH of this one */
        if (!there) {
            if (len) wcscat(path, PLAT_PATH_LIST);
            plat_env_set(L"PATH", wcscat(path, tools));
        }
    }
    free(path);
}

bool fs_find_tool(const wchar_t *setting, const wchar_t *name, wchar_t *out, int cap) {
    wchar_t p[32768];
    if (cap < 1) return false;
    int n = plat_env_get(setting, p, countof(p));
    if (n && n < cap && n < countof(p) && is_file(p)) { wcscpy(out, p); return true; }
    n = plat_exe_path(p, countof(p));
    if (n && n < countof(p)) {
        wchar_t *slash = wcsrchr(p, PLAT_SEP);
        if (slash) {
            *slash = 0;
            if (fs_tool_beside(p, name, out, cap)) return true;
        }
    }
    enum { PATH_CAP = 32768 };
    wchar_t *path = malloc(sizeof(wchar_t) * PATH_CAP);
    n = path ? plat_env_get(L"PATH", path, PATH_CAP) : 0;
    if (!n || n >= PATH_CAP) { free(path); return false; }
    for (wchar_t *ctx = NULL, *d = wcstok(path, PLAT_PATH_LIST, &ctx); d; d = wcstok(NULL, PLAT_PATH_LIST, &ctx)) {
        size_t dl = wcslen(d);
        if (dl >= 2 && d[0] == L'"' && d[dl - 1] == L'"') { d[dl - 1] = 0; d++; }
        bool absolute = plat_is_abs(d);
        if (!absolute) continue;   /* never the current folder, or one relative to it */
        if (path_join(p, countof(p), d, name) && wcslen(p) < (size_t)cap && is_file(p)) {
            wcscpy(out, p);
            free(path);
            return true;
        }
    }
    free(path);
    return false;
}

bool fs_find_rg(wchar_t *out, int cap) { return fs_find_tool(L"CONQUEROR_RG", L"rg" PLAT_EXE, out, cap); }

static FsListing *start(const wchar_t *dir, const FsOptions *options, Query *query, PlatThreadFn fn) {
    FsListing *l = calloc(1, sizeof *l);
    if (!l) { query_free(query); return NULL; }
    l->refs = 2;   /* the caller and the worker */
    l->opt = *options;
    l->query = query;
    l->dir = w_dup(dir);
    l->first_ms = l->done_ms = -1;
    plat_lock_init(&l->lock);
    l->freq = plat_perf_frequency();
    l->t0 = plat_perf_counter();
    l->wake_event = plat_event_new(false, false);
    if (!l->dir || !l->wake_event) {
        l->refs = 1;
        release(l);
        return NULL;
    }
    if (!fn) return l;   /* the caller starts the worker */
    l->thread = plat_thread_start(fn, l);
    if (!l->thread) {
        l->refs = 1;
        release(l);
        return NULL;
    }
    return l;
}

static unsigned items_worker(void *arg) {
    finish(arg);
    return 0;
}

FsListing *fs_items(const wchar_t *dir, const FsItem *items, int n, uint32_t error, const FsOptions *options) {
    FsListing *l = start(dir, options, NULL, NULL);
    if (!l) return NULL;
    if (error || n < 0) {
        if (error) fail(l, error);
        release(l);   /* the worker's reference: this listing has no worker */
        return l;
    }
    for (int i = 0; i < n; i++)
        if (!add(l, items[i].name, items[i].len, items[i].attrs, items[i].size, items[i].mtime, items[i].id)) break;
    l->thread = plat_thread_start(items_worker, l);
    if (!l->thread) {   /* shown in the order given */
        plat_atomic_set(&l->status, FS_READY);
        publish(l);
        release(l);
    }
    return l;
}

FsListing *fs_search(const wchar_t *root, Query *q, const FsOptions *options) {
    return start(root, options, q, search_worker);
}

FsListing *fs_search_roots(const wchar_t *const *roots, int count, Query *q, const FsOptions *options) {
    return fs_search_roots_except(roots, count, NULL, 0, q, options);
}

FsListing *fs_search_roots_except(const wchar_t *const *roots, int count, const wchar_t *const *exclude,
                                  int exclude_count, Query *q, const FsOptions *options) {
    if (count <= 0) { query_free(q); return NULL; }
    FsListing *l = start(roots[0], options, q, NULL);   /* the roots go in before the worker starts */
    if (!l) return NULL;
    l->roots = calloc((size_t)count, sizeof *l->roots);
    for (int i = 0; l->roots && i < count; i++) {
        l->roots[i] = w_dup(roots[i]);
        if (!l->roots[i]) break;
        l->root_count = i + 1;
    }
    if (!l->roots || l->root_count < count) { l->refs = 1; release(l); return NULL; }
    if (exclude_count < 0) exclude_count = 0;
    l->skip = calloc((size_t)(count + exclude_count), sizeof *l->skip);
    if (!l->skip) { l->refs = 1; release(l); return NULL; }
    for (int i = 0; i < count + exclude_count; i++) {
        l->skip[i] = w_dup(i < count ? roots[i] : exclude[i - count]);
        if (!l->skip[i]) { l->refs = 1; release(l); return NULL; }
        l->skip_count = i + 1;
    }
    l->thread = plat_thread_start(options->local_index ? local_index_worker : options->goz ? indexed_worker
                                                                                           : search_worker, l);
    if (!l->thread) { l->refs = 1; release(l); return NULL; }
    return l;
}

FsSearchProgress fs_search_progress(FsListing *l) {
    FsSearchProgress p = { 0 };
    if (!l) return p;
    p.folders = (int)plat_atomic_get(&l->folders);
    p.skipped = (int)plat_atomic_get(&l->skipped);
    p.cloud = (int)plat_atomic_get(&l->cloud);
    p.documents = (int)plat_atomic_get(&l->doc_count);
    DocSearch *docs = plat_atomic_get_ptr((void *volatile *)&l->docs);
    if (docs) docsearch_progress(docs, &p.documents_read, &p.documents_unread, &p.documents_cached);
    p.truncated = plat_atomic_get(&l->truncated) != 0;
    p.indexed = plat_atomic_get(&l->indexed) != 0;
    p.index_incomplete = plat_atomic_get(&l->index_incomplete) != 0;
    if (plat_atomic_get(&l->status) != FS_LOADING) memcpy(p.error, l->message, sizeof p.error);
    return p;
}

FsListing *fs_open(const wchar_t *dir, const FsOptions *options) {
    return start(dir, options, NULL, worker);
}

void fs_release(FsListing *l) {
    if (!l) return;
    plat_atomic_set(&l->stop, 1);
    plat_lock(&l->lock);
    if (l->goz) goz_cancel(l->goz);   /* an indexed search: closing the query is how goz cancels it */
    plat_unlock(&l->lock);
    PlatProc *proc = plat_atomic_get_ptr((void *volatile *)&l->proc);
    if (proc) plat_proc_kill(proc, 1);   /* a content search: stop rg now */
    docsearch_stop(plat_atomic_get_ptr((void *volatile *)&l->docs));
    plat_event_set(l->wake_event);
    release(l);
}

FsSnap fs_snap(FsListing *l) {
    FsSnap s = { 0 };
    if (!l) { s.status = FS_NOT_FOUND; return s; }
    plat_lock_shared(&l->lock);
    s.version = (uint64_t)plat_atomic_get(&l->version);
    s.count = (int)plat_atomic_get(&l->count);
    s.status = (FsStatus)plat_atomic_get(&l->status);
    s.error = (uint32_t)plat_atomic_get(&l->error);
    Order *o = l->order;
    plat_unlock_shared(&l->lock);
    if (o && o->count == s.count) {
        s.order = o->idx;
        long want = plat_atomic_get(&l->want_sort);
        s.sorted = !want && o->sort == l->opt.sort && o->desc == l->opt.desc;
    }
    return s;
}

const FsEntry *fs_at(FsListing *l, const FsSnap *s, int i) {
    if (i < 0 || i >= s->count) return NULL;
    return entry_at(l, s->order ? s->order[i] : i);
}

void fs_sort(FsListing *l, FsSort sort, bool desc) {
    if (!l || (l->opt.sort == sort && l->opt.desc == desc)) return;
    l->opt.sort = sort;   /* read by the worker only after the first order, through want_sort */
    l->opt.desc = desc;
    plat_atomic_set(&l->want_sort, (long)(sort | (desc ? 1 << 8 : 0) | 1 << 16));
    plat_event_set(l->wake_event);
}

uint32_t fs_volume(FsListing *l) { return l ? (uint32_t)plat_atomic_get(&l->volume) : 0; }
bool fs_ids_stable(FsListing *l) { return l && plat_atomic_get(&l->ids_stable) != 0; }

void fs_timing(FsListing *l, double *first_ms, double *done_ms) {
    if (first_ms) *first_ms = l ? l->first_ms : -1;
    if (done_ms) *done_ms = l ? l->done_ms : -1;
}

/* ---- watching ------------------------------------------------------------------- */

struct FsWatch {
    PlatAtomic refs;                      /* the tab and the thread */
    PlatThread *thread;
    PlatEvent *stop;
    PlatAtomic changed;
    void (*wake)(void);
    wchar_t *dir;
};

static void watch_release(FsWatch *w) {
    if (plat_atomic_dec(&w->refs) != 0) return;
    plat_event_free(w->stop);
    free(w->dir);
    free(w);
}

static unsigned watch_thread(void *arg) {
    FsWatch *w = arg;
    wchar_t api[32768];
    path_for_api(api, countof(api), w->dir);
    PlatWatch *n = plat_watch_start(api, false, PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME | PLAT_WATCH_SIZE |
                                                PLAT_WATCH_WRITE | PLAT_WATCH_ATTRIBUTES);
    if (!n) { watch_release(w); return 0; }
    void *hs[2] = { w->stop, n };
    for (;;) {
        int r = plat_wait_any(hs, 2, PLAT_FOREVER);
        if (r != 1) break;
        plat_atomic_set(&w->changed, 1);
        if (w->wake) w->wake();
        if (!plat_watch_next(n)) break;
    }
    plat_watch_close(n);
    watch_release(w);
    return 0;
}

FsWatch *fs_watch_start(const wchar_t *dir, void (*wake)(void)) {
    FsWatch *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->refs = 2;
    w->wake = wake;
    w->dir = w_dup(dir);
    w->stop = plat_event_new(true, false);
    w->thread = w->stop && w->dir ? plat_thread_start(watch_thread, w) : NULL;
    if (!w->thread) {
        if (w->stop) plat_event_free(w->stop);
        free(w->dir);
        free(w);
        return NULL;
    }
    return w;
}

bool fs_watch_changed(FsWatch *w) { return w && plat_atomic_set(&w->changed, 0) != 0; }

void fs_watch_stop(FsWatch *w) {
    if (!w) return;
    plat_event_set(w->stop);
    /* It ends at once, and then the folder has no open handle. But the start of a watch on a share that does not answer waits for
     * many seconds, and this is the UI thread: such a thread ends alone. */
    plat_thread_join(w->thread, 100);
    plat_thread_free(w->thread);
    watch_release(w);
}

FsKind fs_kind(const wchar_t *path, uint32_t *error) {
    wchar_t api[32768];
    path_for_api(api, countof(api), path);
    uint32_t a = plat_attrs(api);
    if (a == PLAT_ATTR_INVALID) {
        if (error) *error = plat_last_error();
        return FS_KIND_NONE;
    }
    if (error) *error = 0;
    return (a & PLAT_ATTR_DIRECTORY) ? FS_KIND_DIR : FS_KIND_FILE;
}
