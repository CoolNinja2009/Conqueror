/* fs.c: folder listings on a worker thread (see fs.h).
 *
 * Reading: GetFileInformationByHandleEx(FileIdBothDirectoryInfo) returns a
 * buffer of entries with their file IDs in one call, much faster than
 * FindNextFile and with identity for free. File systems that don't support it
 * fall back to FindFirstFileEx (large fetch), with a name hash as identity.
 *
 * Sorting: each entry gets a locale sort key (LCMapStringEx, digits as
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
#include "catalog.h"
#include "util.h"

#include <windows.h>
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
    volatile LONG refs;
    volatile LONG stop;
    volatile LONG count;                  /* published entries */
    volatile LONG status;                 /* FsStatus */
    volatile LONG error;
    volatile LONG version;
    Order *volatile order;
    volatile LONG want_sort;              /* (sort | desc << 8 | 1 << 16) when a re-sort is asked for */
    volatile LONG volume;
    HANDLE wake_event;                    /* a re-sort was asked for, or stop */
    HANDLE thread;
    FsOptions opt;
    wchar_t *dir;
    LARGE_INTEGER t0, freq;
    double first_ms, done_ms;

    FsEntry *blocks[MAX_BLOCKS];
    int total;                            /* worker only: entries read (published or not) */
    Chunk *chunks;
    Order *old;                           /* retired orders */
    SRWLOCK lock;                         /* guards order / old swaps */

    Query *query;                         /* searches only */
    volatile LONG folders, skipped, truncated;
    wchar_t **roots;                      /* a search of several folders (Ctrl+Shift+F); NULL: dir alone */
    int root_count;
    wchar_t **skip;                       /* ... folders never walked into: the other roots, and any excluded */
    int skip_count;
    char *pattern;                        /* content searches */
    wchar_t *rg;
    bool regex;
    HANDLE volatile job;                  /* rg's job: terminated on release */
    volatile LONG cloud;
    char message[200];             /* content searches: why it failed */
    GozConn *goz;                         /* indexed searches: the connection in use (guarded by lock) */
    volatile LONG indexed, index_incomplete;
};

static double elapsed_ms(FsListing *l) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - l->t0.QuadPart) * 1000.0 / (double)l->freq.QuadPart;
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

/* Adds one entry (worker). False when out of memory or room. */
static bool add_entry(FsListing *l, const wchar_t *name, int len, uint32_t attrs, uint64_t size, uint64_t mtime,
                      uint64_t id, const char *dir, int rank) {
    if (len == 1 && name[0] == L'.') return true;
    if (len == 2 && name[0] == L'.' && name[1] == L'.') return true;
    if (!l->opt.hidden && (attrs & FILE_ATTRIBUTE_HIDDEN)) return true;
    int i = l->total;
    int b = i >> BLOCK_SHIFT;
    if (b >= MAX_BLOCKS) return false;
    if (!l->blocks[b]) {
        l->blocks[b] = malloc(sizeof(FsEntry) * BLOCK_SIZE);
        if (!l->blocks[b]) return false;
    }
    FsEntry *e = entry_at(l, i);
    int u8n = WideCharToMultiByte(CP_UTF8, 0, name, len, NULL, 0, NULL, NULL);
    if (u8n <= 0 || u8n > 65000) return true;
    char *s = arena(l, (size_t)u8n + 1);
    if (!s) return false;
    WideCharToMultiByte(CP_UTF8, 0, name, len, s, u8n, NULL, NULL);
    s[u8n] = 0;
    int kn = LCMapStringEx(LOCALE_NAME_USER_DEFAULT, LCMAP_SORTKEY | SORT_DIGITSASNUMBERS | NORM_IGNORECASE, name,
                           len, NULL, 0, NULL, NULL, 0);
    uint8_t *key = arena(l, kn > 0 ? (size_t)kn + 1 : 1);
    if (!key) return false;
    if (kn > 0) LCMapStringEx(LOCALE_NAME_USER_DEFAULT, LCMAP_SORTKEY | SORT_DIGITSASNUMBERS | NORM_IGNORECASE,
                              name, len, (LPWSTR)key, kn, NULL, NULL, 0);
    key[kn > 0 ? kn : 0] = 0;
    e->name = s;
    e->key = key;
    e->size = (attrs & FILE_ATTRIBUTE_DIRECTORY) ? 0 : size;
    e->mtime = mtime;
    e->id = id ? id : hash_name(name, len);
    e->attrs = attrs;
    e->dir = dir;
    e->rank = (uint8_t)rank;
    e->name_len = (uint16_t)u8n;
    e->ext = (uint16_t)u8n;
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY))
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

static Order *make_order(FsListing *l, int count, FsSort sort, bool desc) {
    Order *o = malloc(sizeof(Order) + sizeof(int32_t) * (size_t)(count ? count : 1));
    int32_t *tmp = malloc(sizeof(int32_t) * (size_t)(count ? count : 1));
    if (!o || !tmp) { free(o); free(tmp); return NULL; }
    o->retired = NULL;
    o->idx = (int32_t *)(o + 1);
    o->count = count;
    o->sort = sort;
    o->desc = desc;
    for (int i = 0; i < count; i++) o->idx[i] = i;
    SortCtx c = { l, sort, desc };
    /* bottom-up merge sort that ping-pongs between the two arrays */
    int32_t *a = o->idx, *b = tmp;
    for (int w = 1; w < count; w *= 2) {
        for (int lo = 0; lo < count; lo += 2 * w) {
            int mid = lo + w < count ? lo + w : count, hi = lo + 2 * w < count ? lo + 2 * w : count;
            int i = lo, j = mid, k = lo;
            if (mid >= hi || cmp(&c, a[mid - 1], a[mid]) <= 0) {
                memcpy(b + lo, a + lo, (size_t)(hi - lo) * sizeof(int32_t));
                continue;
            }
            while (i < mid && j < hi) b[k++] = cmp(&c, a[i], a[j]) <= 0 ? a[i++] : a[j++];
            while (i < mid) b[k++] = a[i++];
            while (j < hi) b[k++] = a[j++];
        }
        int32_t *t = a; a = b; b = t;
        if (l->stop) break;
    }
    if (a != o->idx) memcpy(o->idx, a, sizeof(int32_t) * (size_t)count);
    free(tmp);
    return o;
}

static void publish_order(FsListing *l, Order *o) {
    AcquireSRWLockExclusive(&l->lock);
    Order *prev = l->order;
    if (prev) { prev->retired = l->old; l->old = prev; }
    InterlockedExchangePointer((void *volatile *)&l->order, o);
    InterlockedIncrement(&l->version);
    ReleaseSRWLockExclusive(&l->lock);
}

static void publish(FsListing *l) {
    InterlockedExchange(&l->count, l->total);
    InterlockedIncrement(&l->version);
    if (l->first_ms < 0 && l->total > 0) l->first_ms = elapsed_ms(l);
    if (l->opt.wake) l->opt.wake();
}

/* ---- reading ------------------------------------------------------------------- */

static FsStatus status_of(DWORD err) {
    switch (err) {
    case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: case ERROR_PRIVILEGE_NOT_HELD: return FS_DENIED;
    case ERROR_NOT_READY: case ERROR_UNRECOGNIZED_VOLUME: case ERROR_DEVICE_NOT_CONNECTED:
    case ERROR_BAD_NETPATH: case ERROR_NETNAME_DELETED: case ERROR_BAD_NET_NAME: case ERROR_NO_NET_OR_BAD_PATH:
    case ERROR_NO_MEDIA_IN_DRIVE: case ERROR_UNEXP_NET_ERR: case ERROR_NETWORK_UNREACHABLE:
        return FS_NOT_READY;
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME: case ERROR_DIRECTORY:
    case ERROR_BAD_PATHNAME: case ERROR_INVALID_DRIVE:
        return FS_NOT_FOUND;
    default: return FS_FAILED;
    }
}

static void fail(FsListing *l, DWORD err) {
    InterlockedExchange(&l->error, (LONG)err);
    InterlockedExchange(&l->status, status_of(err));
    InterlockedIncrement(&l->version);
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

static bool read_by_handle(FsListing *l, HANDLE h, DWORD *err) {
    enum { BUF = 256 * 1024 };
    void *buf = malloc(BUF);
    if (!buf) { *err = ERROR_NOT_ENOUGH_MEMORY; return false; }
    double last = 0;
    FILE_INFO_BY_HANDLE_CLASS cls = FileIdBothDirectoryRestartInfo;
    bool ok = true;
    while (!l->stop) {
        if (!GetFileInformationByHandleEx(h, cls, buf, BUF)) {
            DWORD e = GetLastError();
            if (e == ERROR_NO_MORE_FILES) break;
            *err = e;
            ok = false;
            break;
        }
        cls = FileIdBothDirectoryInfo;
        const FILE_ID_BOTH_DIR_INFO *d = buf;
        for (;;) {
            uint64_t id = (uint64_t)d->FileId.QuadPart;
            if (!add(l, d->FileName, (int)(d->FileNameLength / sizeof(WCHAR)), d->FileAttributes,
                     (uint64_t)d->EndOfFile.QuadPart, (uint64_t)d->LastWriteTime.QuadPart, id)) {
                *err = ERROR_NOT_ENOUGH_MEMORY;
                free(buf);
                return false;
            }
            if (!d->NextEntryOffset) break;
            d = (const FILE_ID_BOTH_DIR_INFO *)((const char *)d + d->NextEntryOffset);
        }
        maybe_publish(l, &last);
    }
    free(buf);
    return ok;
}

static bool read_by_find(FsListing *l, const wchar_t *api_dir, DWORD *err) {
    wchar_t pattern[32768];
    if (!path_join(pattern, countof(pattern), api_dir, L"*")) { *err = ERROR_FILENAME_EXCED_RANGE; return false; }
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (f == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_NO_MORE_FILES) return true;   /* empty (a bare root) */
        *err = e;
        return false;
    }
    double last = 0;
    do {
        uint64_t size = (uint64_t)fd.nFileSizeHigh << 32 | fd.nFileSizeLow;
        uint64_t mt = (uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32 | fd.ftLastWriteTime.dwLowDateTime;
        if (!add(l, fd.cFileName, (int)wcslen(fd.cFileName), fd.dwFileAttributes, size, mt, 0)) break;
        maybe_publish(l, &last);
    } while (!l->stop && FindNextFileW(f, &fd));
    FindClose(f);
    return true;
}

static void release(FsListing *l) {
    if (InterlockedDecrement(&l->refs) != 0) return;
    for (int b = 0; b < MAX_BLOCKS && l->blocks[b]; b++) free(l->blocks[b]);
    for (Chunk *c = l->chunks; c;) { Chunk *n = c->next; free(c); c = n; }
    for (Order *o = l->old; o;) { Order *n = o->retired; free(o); o = n; }
    free(l->order);
    query_free(l->query);
    for (int i = 0; i < l->root_count; i++) free(l->roots[i]);
    free(l->roots);
    for (int i = 0; i < l->skip_count; i++) free(l->skip[i]);
    free(l->skip);
    free(l->pattern);
    free(l->rg);
    if (l->job) CloseHandle(l->job);
    if (l->wake_event) CloseHandle(l->wake_event);
    if (l->thread) CloseHandle(l->thread);
    free(l->dir);
    free(l);
}

static void finish(FsListing *l);

static DWORD WINAPI worker(void *arg) {
    FsListing *l = arg;
    wchar_t api[32768];
    path_for_api(api, countof(api), l->dir);
    /* A root like "C:\" must keep its backslash; everything else opens as given. */
    HANDLE h = CreateFileW(api, FILE_LIST_DIRECTORY | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    DWORD err = 0;
    bool ok;
    if (h == INVALID_HANDLE_VALUE) {
        err = GetLastError();
        ok = false;
    } else {
        BY_HANDLE_FILE_INFORMATION info;
        if (GetFileInformationByHandle(h, &info)) {
            InterlockedExchange(&l->volume, (LONG)info.dwVolumeSerialNumber);
            if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                CloseHandle(h);
                fail(l, ERROR_DIRECTORY);
                release(l);
                return 0;
            }
        }
        ok = read_by_handle(l, h, &err);
        CloseHandle(h);
        if (!ok && (err == ERROR_INVALID_PARAMETER || err == ERROR_NOT_SUPPORTED || err == ERROR_INVALID_FUNCTION ||
                    err == ERROR_INVALID_LEVEL)) {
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
        InterlockedExchange(&l->count, l->total);
        if (o) publish_order(l, o);
        InterlockedExchange(&l->status, FS_READY);
        l->done_ms = elapsed_ms(l);
        if (l->first_ms < 0) l->first_ms = l->done_ms;
        publish(l);
    }
    while (!l->stop) {
        WaitForSingleObject(l->wake_event, INFINITE);
        LONG want = InterlockedExchange(&l->want_sort, 0);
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
static void search_publish(FsListing *l, double *last) {
    double t = elapsed_ms(l);
    bool sorted = l->total <= SORTED_PUBLISH_MAX;
    if (t < FIRST_PUBLISH_MS || t - *last < (sorted ? SORTED_BATCH_MS : BATCH_MS)) return;
    *last = t;
    if (l->total == (int)InterlockedCompareExchange(&l->count, 0, 0)) return;   /* nothing new */
    if (sorted) {
        Order *o = make_order(l, l->total, l->opt.sort, l->opt.desc);
        if (o) { InterlockedExchange(&l->count, l->total); publish_order(l, o); }
    }
    publish(l);
}

/* The UTF-8 form of a folder's relative path, stored once and shared by its results. */
static const char *intern_dir(FsListing *l, const wchar_t *rel, int len) {
    int n = len ? WideCharToMultiByte(CP_UTF8, 0, rel, len, NULL, 0, NULL, NULL) : 0;
    char *s = arena(l, (size_t)n + 1);
    if (!s) return NULL;
    if (n) WideCharToMultiByte(CP_UTF8, 0, rel, len, s, n, NULL, NULL);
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
    while (n && p[n - 1] == L'\\') n--;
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
    buf[bl] = L'\\';
    memcpy(buf + bl + 1, rel, sizeof(wchar_t) * (size_t)rl);
    buf[n] = 0;
    for (int i = 0; i < l->skip_count; i++) {
        int sl = trimmed_len(l->skip[i]);
        if (sl == n && _wcsnicmp(buf, l->skip[i], (size_t)n) == 0) return true;
    }
    return false;
}

/* One root's breadth-first walk, resumable: a search of several roots takes turns between them, so a big
 * drive doesn't keep the others waiting and shallow matches on every drive arrive first. */
typedef struct Walk {
    const wchar_t *base;
    int base_len;
    bool absolute;                  /* results carry full folder paths (several roots) */
    DirQueue q;
    bool root;                      /* the next folder read is the root itself */
    DWORD err;                      /* the root couldn't be read at all */
} Walk;

static void walk_begin(Walk *w, const wchar_t *base, bool absolute, WalkBufs *b) {
    memset(w, 0, sizeof *w);
    w->base = base;
    w->base_len = (int)wcslen(base);
    w->absolute = absolute;
    w->root = true;
    if (!queue_push(&w->q, L"", 0)) { w->err = ERROR_NOT_ENOUGH_MEMORY; return; }
    path_for_api(b->api, WALK_CAP, base);
    DWORD a = GetFileAttributesW(b->api);
    if (a == INVALID_FILE_ATTRIBUTES) w->err = GetLastError();
    else if (!(a & FILE_ATTRIBUTE_DIRECTORY)) w->err = ERROR_DIRECTORY;
}

static bool walk_done(const Walk *w) { return w->err || w->q.head >= w->q.count; }

static void walk_end(Walk *w) {
    for (int i = w->q.head; i < w->q.count; i++) free(w->q.items[i]);
    free(w->q.items);
    w->q = (DirQueue){ 0 };
}

/* Reads up to max_dirs folders of the walk, adding what the query matches. Results keep their folder relative
 * to the root, or (absolute) as a full path. *full_stop is set when the results are full or memory ran out. */
static void walk_step(FsListing *l, Walk *w, int max_dirs, WalkBufs *b, double *last, bool *full_stop) {
    const wchar_t *base = w->base;
    const int base_len = w->base_len;
    const bool absolute = w->absolute;
    DirQueue *q = &w->q;
    int dirs = 0;
    while (!w->err && !*full_stop && q->head < q->count && !l->stop && dirs++ < max_dirs) {
        wchar_t *dir_rel = q->items[q->head];
        q->items[q->head++] = NULL;
        int drl = (int)wcslen(dir_rel);
        bool ok = drl ? path_join(b->full, WALK_CAP, base, dir_rel)
                      : (wcsncpy(b->full, base, WALK_CAP - 1), b->full[WALK_CAP - 1] = 0, true);
        if (ok) {
            path_for_api(b->api, WALK_CAP, b->full);
            ok = path_join(b->pattern, WALK_CAP, b->api, L"*");
        }
        WIN32_FIND_DATAW fd;
        HANDLE f = ok ? FindFirstFileExW(b->pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL,
                                         FIND_FIRST_EX_LARGE_FETCH)
                      : INVALID_HANDLE_VALUE;
        if (f == INVALID_HANDLE_VALUE) {
            DWORD e = ok ? GetLastError() : ERROR_FILENAME_EXCED_RANGE;
            if (e != ERROR_FILE_NOT_FOUND && e != ERROR_NO_MORE_FILES) {
                if (w->root) w->err = e;
                else InterlockedIncrement(&l->skipped);
            }
            free(dir_rel);
            w->root = false;
            continue;
        }
        const char *dir_u8 = NULL;
        int n = 0;
        do {
            const wchar_t *name = fd.cFileName;
            int nl = (int)wcslen(name);
            if ((nl == 1 && name[0] == L'.') || (nl == 2 && name[0] == L'.' && name[1] == L'.')) continue;
            uint32_t attrs = fd.dwFileAttributes;
            if (!l->opt.hidden && (attrs & FILE_ATTRIBUTE_HIDDEN)) continue;
            int rl = drl + (drl ? 1 : 0) + nl;
            if (rl >= WALK_CAP) { InterlockedIncrement(&l->skipped); continue; }
            if (drl) { memcpy(b->rel, dir_rel, sizeof(wchar_t) * (size_t)drl); b->rel[drl] = L'\\'; }
            memcpy(b->rel + rl - nl, name, sizeof(wchar_t) * (size_t)(nl + 1));
            uint64_t size = (uint64_t)fd.nFileSizeHigh << 32 | fd.nFileSizeLow;
            uint64_t mt = (uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32 | fd.ftLastWriteTime.dwLowDateTime;
            QueryItem it = { name, nl, b->rel, rl, attrs, (attrs & FILE_ATTRIBUTE_DIRECTORY) ? 0 : size, mt };
            int rank = QUERY_RANK_OTHER;
            if (query_match(l->query, &it, &rank)) {
                if (l->total >= FS_SEARCH_MAX) { InterlockedExchange(&l->truncated, 1); *full_stop = true; break; }
                if (!dir_u8) {
                    if (absolute) {   /* the folder's full path: the results come from several roots */
                        int dl = (int)wcslen(b->full);
                        dir_u8 = dl < WALK_CAP ? intern_dir(l, b->full, dl) : NULL;
                    } else {
                        dir_u8 = intern_dir(l, dir_rel, drl);
                    }
                }
                /* identities hash the path from the root; with several roots, from the root's own path */
                uint64_t id = hash_name(b->rel, rl);
                if (absolute) id ^= hash_name(base, base_len) * 0x9E3779B97F4A7C15ull;
                if (!dir_u8 || !add_entry(l, name, nl, attrs, size, mt, id, dir_u8, rank)) {
                    *full_stop = true;
                    break;
                }
            }
            if ((attrs & FILE_ATTRIBUTE_DIRECTORY) && !(attrs & FILE_ATTRIBUTE_REPARSE_POINT) &&
                !(absolute && skipped_dir(l, base, b->rel, rl, b->dir_abs)) && !queue_push(q, b->rel, rl)) {
                *full_stop = true;
                break;
            }
            if ((++n & 1023) == 0) search_publish(l, last);
        } while (!l->stop && FindNextFileW(f, &fd));
        FindClose(f);
        free(dir_rel);
        InterlockedIncrement(&l->folders);
        w->root = false;
        search_publish(l, last);
    }
}

/* Walks one root to the end. Returns the root's own error, if it couldn't be read at all. */
static DWORD walk_root(FsListing *l, const wchar_t *base, bool absolute, WalkBufs *b, double *last, bool *full_stop) {
    Walk w;
    walk_begin(&w, base, absolute, b);
    while (!walk_done(&w) && !*full_stop && !l->stop) walk_step(l, &w, 1 << 30, b, last, full_stop);
    DWORD err = w.err;
    walk_end(&w);
    return err;
}

static DWORD WINAPI search_worker(void *arg) {
    FsListing *l = arg;
    WalkBufs b = { malloc(sizeof(wchar_t) * WALK_CAP), malloc(sizeof(wchar_t) * WALK_CAP),
                   malloc(sizeof(wchar_t) * WALK_CAP), malloc(sizeof(wchar_t) * WALK_CAP),
                   malloc(sizeof(wchar_t) * WALK_CAP) };
    DWORD err = 0;
    double last = 0;
    bool full_stop = false;
    if (!b.full || !b.api || !b.pattern || !b.rel || !b.dir_abs) {
        err = ERROR_NOT_ENOUGH_MEMORY;
    } else if (!l->roots) {
        err = walk_root(l, l->dir, false, &b, &last, &full_stop);
    } else {
        /* several roots: they take turns, 64 folders each, so every drive's shallow matches come early. One
         * that's missing or unreadable is skipped, not the whole search. */
        int failed = 0;
        Walk *walks = calloc((size_t)l->root_count, sizeof *walks);
        if (!walks) err = ERROR_NOT_ENOUGH_MEMORY;
        for (int i = 0; walks && i < l->root_count; i++) walk_begin(&walks[i], l->roots[i], true, &b);
        for (bool more = walks != NULL; more && !full_stop && !l->stop;) {
            more = false;
            for (int i = 0; i < l->root_count && !full_stop && !l->stop; i++) {
                if (walk_done(&walks[i])) continue;
                walk_step(l, &walks[i], 64, &b, &last, &full_stop);
                more = true;
            }
        }
        for (int i = 0; walks && i < l->root_count; i++) {
            if (walks[i].err) { failed++; InterlockedIncrement(&l->skipped); if (!err) err = walks[i].err; }
            walk_end(&walks[i]);
        }
        if (walks && failed < l->root_count) err = 0;
        free(walks);
    }
    free(b.full);
    free(b.api);
    free(b.pattern);
    free(b.rel);
    free(b.dir_abs);
    if (err && !l->stop) {
        fail(l, err);
        release(l);
        return 0;
    }
    finish(l);
    return 0;
}

static FsListing *start(const wchar_t *dir, const FsOptions *options, Query *query, LPTHREAD_START_ROUTINE fn);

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

static bool listable(const wchar_t *api, DWORD *attrs) {
    HANDLE h = CreateFileW(api, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    FILE_ATTRIBUTE_TAG_INFO info;
    bool ok = GetFileInformationByHandleEx(h, FileAttributeTagInfo, &info, sizeof info) &&
              (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
    if (ok) *attrs = info.FileAttributes;
    CloseHandle(h);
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
        if (end < len && rel[end] != L'\\') continue;
        DirSeen *d = dir_slot(m, rel, end);
        if (!d) return false;
        if (d->excluded < 0) {
            wchar_t saved = rel[end];
            rel[end] = 0;
            path_for_api(api, WALK_CAP, path);
            rel[end] = saved;
            DWORD attrs;
            bool allowed = listable(api, &attrs);
            if (!allowed) InterlockedIncrement(&l->skipped);
            d->excluded = !allowed || (!l->opt.hidden && (attrs & FILE_ATTRIBUTE_HIDDEN));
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
        if (end < len && (c < L' ' || wcschr(L"/:*?\"<>|", c))) return false;
        if (end < len && c != L'\\') continue;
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
    if (n <= root_len + 1 || path[root_len] != L'\\' ||
        CompareStringOrdinal(path, root_len, root, root_len, TRUE) != CSTR_EQUAL) return true;
    const wchar_t *rel = path + root_len + 1;
    int rl = n - root_len - 1;
    if (!indexed_relative_path(rel, rl)) return true;
    const wchar_t *name = wcsrchr(rel, L'\\');
    name = name ? name + 1 : rel;
    int nl = (int)(rel + rl - name);
    int dl = (int)(name - rel) - (name > rel ? 1 : 0);
    if (absolute && dl > 0) {
        for (int i = 0; i < l->skip_count; i++) {
            int prefix = trimmed_len(l->skip[i]);
            if (prefix > root_len && prefix <= n - nl - 1 && path[prefix] == L'\\' &&
                CompareStringOrdinal(path, prefix, l->skip[i], prefix, TRUE) == CSTR_EQUAL) return true;
        }
    }
    if (!indexed_dir_allowed(l, m, path, root_len, dl, full)) return true;
    path_for_api(full, WALK_CAP, path);
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (!GetFileAttributesExW(full, GetFileExInfoStandard, &info)) return true;
    uint32_t attrs = info.dwFileAttributes;
    if (!l->opt.hidden && (attrs & FILE_ATTRIBUTE_HIDDEN)) return true;
    uint64_t size = (attrs & FILE_ATTRIBUTE_DIRECTORY) ? 0 : (uint64_t)info.nFileSizeHigh << 32 | info.nFileSizeLow;
    uint64_t mtime = (uint64_t)info.ftLastWriteTime.dwHighDateTime << 32 | info.ftLastWriteTime.dwLowDateTime;
    QueryItem qi = { name, nl, rel, rl, attrs, size, mtime };
    int rank = QUERY_RANK_OTHER;
    if (!query_match(l->query, &qi, &rank)) return true;
    if (l->total >= FS_SEARCH_MAX) { InterlockedExchange(&l->truncated, 1); return false; }
    int full_parent = dl ? root_len + 1 + dl : root_len + (root_len == 2 && root[1] == L':');
    const char *du = absolute ? dir_u8(l, m, path, full_parent) : dir_u8(l, m, rel, dl);
    uint64_t id = absolute ? hash_name(path, n) : hash_name(rel, rl);
    return du && add_entry(l, name, nl, attrs, size, mtime, id, du, rank);
}

/* One page of goz's rows into the listing. False when the listing is full or out of memory. */
static bool goz_rows(FsListing *l, const GozPage *pg, DirMap *m, int root_len, wchar_t *path, wchar_t *full,
                     double *last) {
    for (int i = 0; i < pg->count && !l->stop; i++) {
        const GozItem *it = &pg->items[i];
        int n = goz_path(it->path, it->path_len, path, WALK_CAP);
        if (!indexed_result(l, l->dir, root_len, m, false, path, n, full)) return false;
        if ((i & 255) == 0) search_publish(l, last);
    }
    search_publish(l, last);
    return true;
}

static bool cache_candidate(FsListing *l, const wchar_t *path, int n, int root_len) {
    if (n <= root_len + 1) return false;
    const wchar_t *rel = path + root_len + 1;
    const wchar_t *name = wcsrchr(rel, L'\\');
    name = name ? name + 1 : rel;
    QueryItem candidate = { .name = name, .name_len = (int)wcslen(name), .rel = rel, .rel_len = n - root_len - 1 };
    return query_path_candidate(l->query, &candidate);
}

static DWORD WINAPI local_index_worker(void *arg) {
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
        InterlockedExchange(&l->skipped, skipped);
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
            if (step != SQLITE_DONE && room && !l->stop) InterlockedExchange(&l->index_incomplete, 1);
            for (int k = 0; k < map.cap; k++) free(map.slots[k].rel);
            free(map.slots);
        }
        InterlockedExchange(&l->indexed, 1);
    }
    if (rows) for (int i = 0; i < l->root_count; i++) sqlite3_finalize(rows[i]);
    free(rows);
    sqlite3_close(db);
    if (!usable && !l->stop) return search_worker(arg);
    finish(l);
    return 0;
}

/* One query to its last page. True when it ended normally, so the connection can serve another; false when it
 * failed, was cancelled, or the listing filled up and the rest was left unread. */
static bool goz_run(FsListing *l, GozConn *c, const char *text, uint32_t offset, uint32_t limit, DirMap *m,
                    int root_len, wchar_t *path, wchar_t *full, double *last, bool *any, bool *room, uint64_t *total) {
    if (!goz_query(c, text, l->dir, offset, limit)) return false;
    GozPage pg;
    char err[200];
    bool more = true;
    while (more && !l->stop) {
        if (goz_next(c, &pg, err, sizeof err) != 1) return false;
        *any = true;
        more = pg.more;
        *total = pg.total;
        if (pg.incomplete) InterlockedExchange(&l->index_incomplete, 1);
        if (!goz_rows(l, &pg, m, root_len, path, full, last)) { *room = false; return false; }
    }
    return !more;
}

/* Runs the search on goz. Returns false, having added nothing, when goz can't answer (not running, not ready,
 * refused the query): the walk takes over. */
static bool goz_search(FsListing *l, double *last) {
    char text[4096];
    if (!query_goz_text(l->query, text, sizeof text)) return false;
    wchar_t root[WALK_CAP];
    path_for_api(root, WALK_CAP, l->dir);
    DWORD attrs;
    if (!listable(root, &attrs)) return false;
    GozConn *c = goz_take(NULL);
    if (!c) return false;
    if (!goz_hello(c)->ready) { goz_give(c, true); return false; }
    AcquireSRWLockExclusive(&l->lock);
    l->goz = c;
    ReleaseSRWLockExclusive(&l->lock);
    if (l->stop) goz_cancel(c);

    wchar_t *path = malloc(sizeof(wchar_t) * 32768), *full = malloc(sizeof(wchar_t) * 32768);
    DirMap m = { 0 };
    int root_len = trimmed_len(l->dir);
    bool any = false, room = path && full;
    uint64_t total = 0;
    /* the first page alone, so the first rows show quickly; then everything after it, in goz's own pages */
    bool finished = room && goz_run(l, c, text, 0, GOZ_FIRST_PAGE, &m, root_len, path, full, last, &any, &room, &total);
    if (finished && room && total > GOZ_FIRST_PAGE)
        finished = goz_run(l, c, text, GOZ_FIRST_PAGE, 0, &m, root_len, path, full, last, &any, &room, &total);
    AcquireSRWLockExclusive(&l->lock);
    l->goz = NULL;
    ReleaseSRWLockExclusive(&l->lock);
    goz_give(c, finished);
    free(path);
    free(full);
    for (int i = 0; i < m.cap; i++) free(m.slots[i].rel);
    free(m.slots);
    if (!any) return false;
    if (!finished && !l->stop && !l->truncated) InterlockedExchange(&l->index_incomplete, 1);
    InterlockedExchange(&l->indexed, 1);
    return true;
}

static DWORD WINAPI indexed_worker(void *arg) {
    FsListing *l = arg;
    double last = 0;
    if (goz_search(l, &last) || l->stop) { finish(l); return 0; }
    return search_worker(arg);   /* goz couldn't answer: walk the folders */
}

FsListing *fs_search_indexed(const wchar_t *root, Query *q, const FsOptions *options) {
    return start(root, options, q, indexed_worker);
}

/* ---- content searches (ripgrep) ------------------------------------------------------------------ */

#define CLOUD_ATTRS (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)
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

/* One ignore-file line that matches exactly rel (below rg's working folder, the root): anchored, with
 * forward slashes and every glob character escaped. */
static void ignore_line(Buf *b, const wchar_t *rel, int len, bool dir) {
    char u8[32768 * 3];
    int n = WideCharToMultiByte(CP_UTF8, 0, rel, len, u8, (int)sizeof u8, NULL, NULL);
    if (n <= 0) return;
    buf_putc(b, '/');
    for (int i = 0; i < n; i++) {
        char c = u8[i];
        if (c == '\\') { buf_putc(b, '/'); continue; }
        if (strchr("*?[]{}!#\\", c) || (c == ' ' && i == n - 1)) buf_putc(b, '\\');
        buf_putc(b, c);
    }
    if (dir) buf_putc(b, '/');
    buf_putc(b, '\n');
}

/* The metadata-only walk: what rg must not read. False when the root can't be read (err says why). */
static bool content_prewalk(FsListing *l, Buf *ignore, DWORD *err) {
    enum { CAP = 32768 };
    wchar_t *full = malloc(sizeof(wchar_t) * CAP), *api = malloc(sizeof(wchar_t) * CAP);
    wchar_t *pattern = malloc(sizeof(wchar_t) * CAP), *rel = malloc(sizeof(wchar_t) * CAP);
    DirQueue q = { 0 };
    *err = 0;
    if (!full || !api || !pattern || !rel || !queue_push(&q, L"", 0)) *err = ERROR_NOT_ENOUGH_MEMORY;
    if (!*err) {
        path_for_api(api, CAP, l->dir);
        DWORD a = GetFileAttributesW(api);
        if (a == INVALID_FILE_ATTRIBUTES) *err = GetLastError();
        else if (!(a & FILE_ATTRIBUTE_DIRECTORY)) *err = ERROR_DIRECTORY;
    }
    bool root = true;
    while (!*err && q.head < q.count && !l->stop) {
        wchar_t *dir_rel = q.items[q.head];
        q.items[q.head++] = NULL;
        int drl = (int)wcslen(dir_rel);
        bool ok = drl ? path_join(full, CAP, l->dir, dir_rel) : (wcsncpy(full, l->dir, CAP - 1), full[CAP - 1] = 0, true);
        if (ok) { path_for_api(api, CAP, full); ok = path_join(pattern, CAP, api, L"*"); }
        WIN32_FIND_DATAW fd;
        HANDLE f = ok ? FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH)
                      : INVALID_HANDLE_VALUE;
        if (f == INVALID_HANDLE_VALUE) {
            DWORD e = ok ? GetLastError() : ERROR_FILENAME_EXCED_RANGE;
            if (e != ERROR_FILE_NOT_FOUND && e != ERROR_NO_MORE_FILES) {
                if (root) *err = e;
                else InterlockedIncrement(&l->skipped);
            }
            free(dir_rel);
            root = false;
            continue;
        }
        do {
            const wchar_t *name = fd.cFileName;
            int nl = (int)wcslen(name);
            if ((nl == 1 && name[0] == L'.') || (nl == 2 && name[0] == L'.' && name[1] == L'.')) continue;
            int rl = drl + (drl ? 1 : 0) + nl;
            if (rl >= CAP) continue;
            if (drl) { memcpy(rel, dir_rel, sizeof(wchar_t) * (size_t)drl); rel[drl] = L'\\'; }
            memcpy(rel + rl - nl, name, sizeof(wchar_t) * (size_t)(nl + 1));
            uint32_t a = fd.dwFileAttributes;
            bool dir = (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if ((!l->opt.hidden && (a & FILE_ATTRIBUTE_HIDDEN)) || (dir && (a & FILE_ATTRIBUTE_REPARSE_POINT))) {
                ignore_line(ignore, rel, rl, dir);
                continue;
            }
            if (!dir && (a & CLOUD_ATTRS) && !l->opt.include_cloud) {
                ignore_line(ignore, rel, rl, false);
                InterlockedIncrement(&l->cloud);
                continue;
            }
            if (dir && !queue_push(&q, rel, rl)) { *err = ERROR_NOT_ENOUGH_MEMORY; break; }
        } while (!l->stop && FindNextFileW(f, &fd));
        FindClose(f);
        free(dir_rel);
        InterlockedIncrement(&l->folders);
        root = false;
    }
    for (int i = q.head; i < q.count; i++) free(q.items[i]);
    free(q.items);
    free(full);
    free(api);
    free(pattern);
    free(rel);
    if (ignore->failed && !*err) *err = ERROR_NOT_ENOUGH_MEMORY;
    return *err == 0;
}

/* Reads a JSON string at p (its opening quote) into out as UTF-8. Returns the position after it, or NULL. */
static const char *json_string(const char *p, const char *end, char *out, int cap, int *len) {
    int n = 0;
    if (p >= end || *p != '"') return NULL;
    for (p++; p < end && *p != '"'; p++) {
        unsigned c = (unsigned char)*p;
        if (c == '\\' && p + 1 < end) {
            c = (unsigned char)*++p;
            switch (c) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'u': {
                if (end - p < 5) return NULL;
                unsigned u = (unsigned)strtoul((char[5]){ p[1], p[2], p[3], p[4], 0 }, NULL, 16);
                p += 4;
                if (u >= 0xD800 && u < 0xDC00 && end - p >= 7 && p[1] == '\\' && p[2] == 'u') {
                    unsigned lo = (unsigned)strtoul((char[5]){ p[3], p[4], p[5], p[6], 0 }, NULL, 16);
                    if (lo >= 0xDC00 && lo < 0xE000) { u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00); p += 6; }
                }
                char e[4];
                int k = u < 0x80 ? (e[0] = (char)u, 1)
                      : u < 0x800 ? (e[0] = (char)(0xC0 | u >> 6), e[1] = (char)(0x80 | (u & 63)), 2)
                      : u < 0x10000 ? (e[0] = (char)(0xE0 | u >> 12), e[1] = (char)(0x80 | ((u >> 6) & 63)),
                                       e[2] = (char)(0x80 | (u & 63)), 3)
                      : (e[0] = (char)(0xF0 | u >> 18), e[1] = (char)(0x80 | ((u >> 12) & 63)),
                         e[2] = (char)(0x80 | ((u >> 6) & 63)), e[3] = (char)(0x80 | (u & 63)), 4);
                for (int i = 0; i < k; i++) if (n < cap - 1) out[n++] = e[i];
                continue;
            }
            default: break;   /* \" \\ \/ */
            }
        }
        if (n < cap - 1) out[n++] = (char)c;
    }
    if (p >= end) return NULL;
    out[n] = 0;
    if (len) *len = n;
    return p + 1;
}

/* Base64 (rg's "bytes", for text that isn't valid UTF-8) into out, then made valid UTF-8. */
static int from_base64(const char *s, int n, char *out, int cap) {
    static const char *abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char *raw = malloc((size_t)n + 1);
    wchar_t *w = malloc(sizeof(wchar_t) * ((size_t)n + 1));
    int k = 0, r = 0;
    unsigned acc = 0;
    int bits = 0;
    for (int i = 0; raw && i < n; i++) {
        const char *c = strchr(abc, s[i]);
        if (!c || !s[i]) continue;
        acc = acc << 6 | (unsigned)(c - abc);
        if ((bits += 6) >= 8) { bits -= 8; raw[k++] = (char)(acc >> bits & 0xFF); }
    }
    int wn = raw && w && k ? MultiByteToWideChar(CP_UTF8, 0, raw, k, w, n + 1) : 0;   /* bad bytes: U+FFFD */
    r = wn > 0 ? WideCharToMultiByte(CP_UTF8, 0, w, wn, out, cap - 1, NULL, NULL) : 0;
    free(raw);
    free(w);
    out[r > 0 ? r : 0] = 0;
    return r > 0 ? r : 0;
}

/* The value of {"text": ...} or {"bytes": ...} after key in [p, end). */
static const char *json_text_field(const char *p, const char *end, const char *key, char *out, int cap, int *len) {
    const char *k = strstr(p, key);
    if (!k || k >= end) return NULL;
    k += strlen(key);
    if (!strncmp(k, "{\"text\":", 8)) return json_string(k + 8, end, out, cap, len);
    if (!strncmp(k, "{\"bytes\":", 9)) {
        char *tmp = malloc((size_t)cap);
        int tn = 0;
        const char *r = tmp ? json_string(k + 9, end, tmp, cap, &tn) : NULL;
        if (r) *len = from_base64(tmp, tn, out, cap);
        free(tmp);
        return r;
    }
    return NULL;
}

static long json_number(const char *p, const char *end, const char *key) {
    const char *k = strstr(p, key);
    return k && k < end ? strtol(k + strlen(key), NULL, 10) : -1;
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
    char *line;                           /* the first matching line */
    int line_len, start, stop;
    long line_no;
    int hits;
} Hit;

/* A file rg finished: a result with the file's metadata and its first match. */
static void add_hit(FsListing *l, Hit *h, const char **dir_cache, wchar_t *dir_w, int *dir_wn) {
    wchar_t rel[32768], full[32768], api[32768];
    const char *p = h->path;
    int pn = h->path_len;
    if (pn >= 2 && p[0] == '.' && (p[1] == '\\' || p[1] == '/')) { p += 2; pn -= 2; }
    int rn = MultiByteToWideChar(CP_UTF8, 0, p, pn, rel, countof(rel) - 1);
    if (rn <= 0) return;
    rel[rn] = 0;
    for (int i = 0; i < rn; i++) if (rel[i] == L'/') rel[i] = L'\\';
    if (!path_join(full, countof(full), l->dir, rel)) return;
    path_for_api(api, countof(api), full);
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(api, GetFileExInfoStandard, &fa)) return;   /* gone since */
    const wchar_t *slash = wcsrchr(rel, L'\\');
    int dn = slash ? (int)(slash - rel) : 0;
    const wchar_t *name = slash ? slash + 1 : rel;
    if (!*dir_cache || dn != *dir_wn || wcsncmp(dir_w, rel, (size_t)dn) != 0) {
        *dir_cache = intern_dir(l, rel, dn);
        memcpy(dir_w, rel, sizeof(wchar_t) * (size_t)dn);
        *dir_wn = dn;
    }
    if (!*dir_cache || l->total >= FS_SEARCH_MAX) { if (*dir_cache) InterlockedExchange(&l->truncated, 1); return; }
    uint64_t size = (uint64_t)fa.nFileSizeHigh << 32 | fa.nFileSizeLow;
    uint64_t mt = (uint64_t)fa.ftLastWriteTime.dwHighDateTime << 32 | fa.ftLastWriteTime.dwLowDateTime;
    if (!add_entry(l, name, (int)wcslen(name), fa.dwFileAttributes, size, mt, hash_name(rel, rn), *dir_cache, 0))
        return;
    FsEntry *e = entry_at(l, l->total - 1);
    e->line = (uint32_t)(h->line_no > 0 ? h->line_no : 0);
    e->hits = (uint16_t)h->hits;
    if (h->line) make_snippet(l, e, h->line, h->line_len, h->start, h->stop);
}

/* One line of rg --json output. */
static void content_line(FsListing *l, const char *s, int n, Hit *h, const char **dir_cache, wchar_t *dir_w,
                         int *dir_wn) {
    const char *end = s + n;
    if (!strncmp(s, "{\"type\":\"begin\"", 15)) {
        h->hits = 0;
        free(h->line);
        h->line = NULL;
        h->path_len = 0;
        json_text_field(s, end, "\"path\":", h->path, sizeof h->path, &h->path_len);
    } else if (!strncmp(s, "{\"type\":\"match\"", 15)) {
        if (h->hits++ > 0) return;
        const char *after_path = json_text_field(s, end, "\"path\":", h->path, sizeof h->path, &h->path_len);
        if (!after_path) return;
        /* the whole line (never longer than its JSON), so offsets past the snippet's length still land */
        h->line = malloc((size_t)n + 1);
        if (!h->line) return;
        const char *after_lines = json_text_field(after_path, end, "\"lines\":", h->line, n + 1, &h->line_len);
        if (!after_lines) { free(h->line); h->line = NULL; return; }
        h->line_no = json_number(after_lines, end, "\"line_number\":");
        const char *sub = strstr(after_lines, "\"submatches\":[");
        if (sub && sub < end) {
            /* skip the match's own text, then its offsets */
            const char *m = strstr(sub, "\"match\":");
            const char *after_match = NULL;
            if (m && m < end) {
                char tmp[8];
                const char *t = strstr(m, ":\"");
                after_match = t && t < end ? json_string(t + 1, end, tmp, sizeof tmp, NULL) : NULL;
            }
            long a = after_match ? json_number(after_match, end, "\"start\":") : -1;
            long b = after_match ? json_number(after_match, end, "\"end\":") : -1;
            h->start = a < 0 ? 0 : (int)a;
            h->stop = b < 0 ? h->start : (int)b;
        }
    } else if (!strncmp(s, "{\"type\":\"end\"", 13)) {
        if (h->hits > 0 && h->path_len > 0) add_hit(l, h, dir_cache, dir_w, dir_wn);
        free(h->line);
        h->line = NULL;
        h->hits = 0;
    }
}

static DWORD WINAPI content_worker(void *arg) {
    FsListing *l = arg;
    Buf ignore = { 0 };
    DWORD err = 0;
    if (!content_prewalk(l, &ignore, &err)) {
        free(ignore.p);
        if (!l->stop) fail(l, err);
        release(l);
        return 0;
    }

    /* the ignore list in a temporary file that goes when its handle closes, even if we crash */
    wchar_t tmp[MAX_PATH + 64] = L"";
    HANDLE ign = INVALID_HANDLE_VALUE;
    if (ignore.n) {
        wchar_t dir[MAX_PATH];
        GetTempPathW(MAX_PATH, dir);
        _snwprintf(tmp, countof(tmp), L"%lsConqueror-rg-%lu-%p.ignore", dir, GetCurrentProcessId(), (void *)l);
        ign = CreateFileW(tmp, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, CREATE_ALWAYS,
                          FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
        DWORD w = 0;
        if (ign == INVALID_HANDLE_VALUE || !WriteFile(ign, ignore.p, (DWORD)ignore.n, &w, NULL) || w != ignore.n) {
            if (ign != INVALID_HANDLE_VALUE) CloseHandle(ign);
            free(ignore.p);
            snprintf(l->message, sizeof l->message, "Couldn't write the list of files to leave out");
            finish(l);
            return 0;
        }
    }
    free(ignore.p);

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
    if (ok && ign != INVALID_HANDLE_VALUE)
        ok = win_arg_append(cl, 32768, &n, L"--ignore-file") && win_arg_append(cl, 32768, &n, tmp) &&
             win_arg_append(cl, 32768, &n, L"--ignore-file-case-insensitive");
    if (ok) ok = win_arg_append(cl, 32768, &n, L"--regexp") && win_arg_append(cl, 32768, &n, pat) &&
                 win_arg_append(cl, 32768, &n, L"--") && win_arg_append(cl, 32768, &n, L".");

    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE out_r = NULL, out_w = NULL, err_r = NULL, err_w = NULL, nul = INVALID_HANDLE_VALUE;
    PROCESS_INFORMATION pi = { 0 };
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
    if (ok) ok = CreatePipe(&out_r, &out_w, &sa, 1 << 16) && CreatePipe(&err_r, &err_w, &sa, 1 << 16);
    if (ok) {
        SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);
        nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
        ok = nul != INVALID_HANDLE_VALUE;
    }
    /* only these three handles reach rg, so a search in another tab never holds our pipe open */
    HANDLE inherit[3] = { nul, out_w, err_w };
    SIZE_T asz = 0;
    if (ok) {
        InitializeProcThreadAttributeList(NULL, 1, 0, &asz);
        attrs = malloc(asz);
        ok = attrs && InitializeProcThreadAttributeList(attrs, 1, 0, &asz) &&
             UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit, NULL, NULL);
    }
    HANDLE job = ok ? CreateJobObjectW(NULL, NULL) : NULL;
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = { 0 };
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    }
    ok = ok && job;
    if (ok) {
        STARTUPINFOEXW si = { 0 };
        si.StartupInfo.cb = sizeof si;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = nul;
        si.StartupInfo.hStdOutput = out_w;
        si.StartupInfo.hStdError = err_w;
        si.lpAttributeList = attrs;
        ok = CreateProcessW(l->rg, cl, NULL, NULL, TRUE,
                            CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, NULL, l->dir,
                            &si.StartupInfo, &pi) != 0;
        if (!ok) snprintf(l->message, sizeof l->message, "Couldn't start ripgrep (error %lu)", GetLastError());
    } else if (!l->message[0]) {
        snprintf(l->message, sizeof l->message, "Couldn't prepare ripgrep");
    }
    if (ok) {
        AssignProcessToJobObject(job, pi.hProcess);
        InterlockedExchangePointer((void *volatile *)&l->job, job);
        job = NULL;   /* the listing owns it now; fs_release terminates it */
        ResumeThread(pi.hThread);
        if (l->stop) TerminateJobObject(l->job, 1);
    }
    if (out_w) CloseHandle(out_w);
    if (err_w) CloseHandle(err_w);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (attrs) { DeleteProcThreadAttributeList(attrs); free(attrs); }
    if (job) CloseHandle(job);
    free(cl);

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
        double last = 0;
        DWORD got;
        while (h && line && dir_w && !l->stop && ReadFile(out_r, chunk, sizeof chunk, &got, NULL) && got) {
            for (DWORD i = 0; i < got; i++) {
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
            search_publish(l, &last);
        }
        if (h) free(h->line);
        free(h);
        free(line);
        free(dir_w);
        if (l->stop) TerminateJobObject(l->job, 1);
        WaitForSingleObject(pi.hProcess, 5000);
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        if (!l->stop && code == 2 && l->total == 0) {
            /* rg refused the pattern: its last line says why ("error: unclosed group") */
            char e[4096];
            DWORD en = 0;
            if (ReadFile(err_r, e, sizeof e - 1, &en, NULL)) {
                e[en] = 0;
                while (en && (e[en - 1] == '\n' || e[en - 1] == '\r' || e[en - 1] == ' ')) e[--en] = 0;
                char *lastl = strrchr(e, '\n');
                lastl = lastl ? lastl + 1 : e;
                if (!strncmp(lastl, "error: ", 7)) lastl += 7;
                /* exit 2 with nothing said is an unreadable file (--no-messages): not an error */
                if (*lastl) snprintf(l->message, sizeof l->message, "%s", lastl);
            }
        }
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    if (out_r) CloseHandle(out_r);
    if (err_r) CloseHandle(err_r);
    if (ign != INVALID_HANDLE_VALUE) CloseHandle(ign);   /* deletes the ignore list */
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
    l->thread = CreateThread(NULL, 0, content_worker, l, 0, NULL);
    if (!l->thread) { l->refs = 1; release(l); return NULL; }
    return l;
}

bool fs_is_content(const FsListing *l) { return l && l->pattern; }

static bool is_file(const wchar_t *p) {
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool fs_find_tool(const wchar_t *setting, const wchar_t *name, wchar_t *out, int cap) {
    wchar_t p[32768];
    if (cap < 1) return false;
    DWORD n = GetEnvironmentVariableW(setting, p, countof(p));
    if (n && n < (DWORD)cap && n < countof(p) && is_file(p)) { wcscpy(out, p); return true; }
    n = GetModuleFileNameW(NULL, p, countof(p));
    if (n && n < countof(p)) {
        wchar_t *slash = wcsrchr(p, L'\\');
        if (slash && (size_t)(slash - p) + 1 + wcslen(name) < countof(p)) {
            wcscpy(slash + 1, name);
            if (wcslen(p) < (size_t)cap && is_file(p)) { wcscpy(out, p); return true; }
        }
    }
    enum { PATH_CAP = 32768 };
    wchar_t *path = malloc(sizeof(wchar_t) * PATH_CAP);
    n = path ? GetEnvironmentVariableW(L"PATH", path, PATH_CAP) : 0;
    if (!n || n >= PATH_CAP) { free(path); return false; }
    for (wchar_t *ctx = NULL, *d = wcstok(path, L";", &ctx); d; d = wcstok(NULL, L";", &ctx)) {
        size_t dl = wcslen(d);
        if (dl >= 2 && d[0] == L'"' && d[dl - 1] == L'"') { d[dl - 1] = 0; d++; }
        bool absolute = (d[0] && d[1] == L':' && (d[2] == L'\\' || d[2] == L'/')) || (d[0] == L'\\' && d[1] == L'\\');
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

bool fs_find_rg(wchar_t *out, int cap) { return fs_find_tool(L"CONQUEROR_RG", L"rg.exe", out, cap); }

static FsListing *start(const wchar_t *dir, const FsOptions *options, Query *query, LPTHREAD_START_ROUTINE fn) {
    FsListing *l = calloc(1, sizeof *l);
    if (!l) { query_free(query); return NULL; }
    l->refs = 2;   /* the caller and the worker */
    l->opt = *options;
    l->query = query;
    l->dir = w_dup(dir);
    l->first_ms = l->done_ms = -1;
    InitializeSRWLock(&l->lock);
    QueryPerformanceFrequency(&l->freq);
    QueryPerformanceCounter(&l->t0);
    l->wake_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!l->dir || !l->wake_event) {
        l->refs = 1;
        release(l);
        return NULL;
    }
    if (!fn) return l;   /* the caller starts the worker */
    l->thread = CreateThread(NULL, 0, fn, l, 0, NULL);
    if (!l->thread) {
        l->refs = 1;
        release(l);
        return NULL;
    }
    return l;
}

static DWORD WINAPI items_worker(void *arg) {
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
    l->thread = CreateThread(NULL, 0, items_worker, l, 0, NULL);
    if (!l->thread) {   /* shown in the order given */
        InterlockedExchange(&l->status, FS_READY);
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
    l->thread = CreateThread(NULL, 0, options->local_index ? local_index_worker : search_worker, l, 0, NULL);
    if (!l->thread) { l->refs = 1; release(l); return NULL; }
    return l;
}

FsSearchProgress fs_search_progress(FsListing *l) {
    FsSearchProgress p = { 0 };
    if (!l) return p;
    p.folders = (int)InterlockedCompareExchange(&l->folders, 0, 0);
    p.skipped = (int)InterlockedCompareExchange(&l->skipped, 0, 0);
    p.cloud = (int)InterlockedCompareExchange(&l->cloud, 0, 0);
    p.truncated = InterlockedCompareExchange(&l->truncated, 0, 0) != 0;
    p.indexed = InterlockedCompareExchange(&l->indexed, 0, 0) != 0;
    p.index_incomplete = InterlockedCompareExchange(&l->index_incomplete, 0, 0) != 0;
    if (InterlockedCompareExchange(&l->status, 0, 0) != FS_LOADING) memcpy(p.error, l->message, sizeof p.error);
    return p;
}

FsListing *fs_open(const wchar_t *dir, const FsOptions *options) {
    return start(dir, options, NULL, worker);
}

void fs_release(FsListing *l) {
    if (!l) return;
    InterlockedExchange(&l->stop, 1);
    AcquireSRWLockExclusive(&l->lock);
    if (l->goz) goz_cancel(l->goz);   /* an indexed search: closing the query is how goz cancels it */
    ReleaseSRWLockExclusive(&l->lock);
    HANDLE job = InterlockedCompareExchangePointer((void *volatile *)&l->job, NULL, NULL);
    if (job) TerminateJobObject(job, 1);   /* a content search: stop rg now */
    SetEvent(l->wake_event);
    release(l);
}

FsSnap fs_snap(FsListing *l) {
    FsSnap s = { 0 };
    if (!l) { s.status = FS_NOT_FOUND; return s; }
    AcquireSRWLockShared(&l->lock);
    s.version = (uint64_t)InterlockedCompareExchange(&l->version, 0, 0);
    s.count = (int)InterlockedCompareExchange(&l->count, 0, 0);
    s.status = (FsStatus)InterlockedCompareExchange(&l->status, 0, 0);
    s.error = (uint32_t)InterlockedCompareExchange(&l->error, 0, 0);
    Order *o = l->order;
    ReleaseSRWLockShared(&l->lock);
    if (o && o->count == s.count) {
        s.order = o->idx;
        LONG want = InterlockedCompareExchange(&l->want_sort, 0, 0);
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
    InterlockedExchange(&l->want_sort, (LONG)(sort | (desc ? 1 << 8 : 0) | 1 << 16));
    SetEvent(l->wake_event);
}

uint32_t fs_volume(FsListing *l) { return l ? (uint32_t)InterlockedCompareExchange(&l->volume, 0, 0) : 0; }

void fs_timing(FsListing *l, double *first_ms, double *done_ms) {
    if (first_ms) *first_ms = l ? l->first_ms : -1;
    if (done_ms) *done_ms = l ? l->done_ms : -1;
}

/* ---- watching ------------------------------------------------------------------- */

struct FsWatch {
    HANDLE thread, stop;
    volatile LONG changed;
    void (*wake)(void);
    wchar_t *dir;
};

static DWORD WINAPI watch_thread(void *arg) {
    FsWatch *w = arg;
    wchar_t api[32768];
    path_for_api(api, countof(api), w->dir);
    HANDLE n = FindFirstChangeNotificationW(api, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                                            FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE |
                                                            FILE_NOTIFY_CHANGE_ATTRIBUTES);
    if (n == INVALID_HANDLE_VALUE) return 0;
    HANDLE hs[2] = { w->stop, n };
    for (;;) {
        DWORD r = WaitForMultipleObjects(2, hs, FALSE, INFINITE);
        if (r != WAIT_OBJECT_0 + 1) break;
        InterlockedExchange(&w->changed, 1);
        if (w->wake) w->wake();
        if (!FindNextChangeNotification(n)) break;
    }
    FindCloseChangeNotification(n);
    return 0;
}

FsWatch *fs_watch_start(const wchar_t *dir, void (*wake)(void)) {
    FsWatch *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->wake = wake;
    w->dir = w_dup(dir);
    w->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    w->thread = w->stop && w->dir ? CreateThread(NULL, 0, watch_thread, w, 0, NULL) : NULL;
    if (!w->thread) {
        if (w->stop) CloseHandle(w->stop);
        free(w->dir);
        free(w);
        return NULL;
    }
    return w;
}

bool fs_watch_changed(FsWatch *w) { return w && InterlockedExchange(&w->changed, 0) != 0; }

void fs_watch_stop(FsWatch *w) {
    if (!w) return;
    SetEvent(w->stop);
    WaitForSingleObject(w->thread, INFINITE);
    CloseHandle(w->thread);
    CloseHandle(w->stop);
    free(w->dir);
    free(w);
}

FsKind fs_kind(const wchar_t *path, uint32_t *error) {
    wchar_t api[32768];
    path_for_api(api, countof(api), path);
    DWORD a = GetFileAttributesW(api);
    if (a == INVALID_FILE_ATTRIBUTES) {
        if (error) *error = GetLastError();
        return FS_KIND_NONE;
    }
    if (error) *error = 0;
    return (a & FILE_ATTRIBUTE_DIRECTORY) ? FS_KIND_DIR : FS_KIND_FILE;
}
