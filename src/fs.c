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
 * published with a full barrier on the count; the UI reads without locks. */
#include "fs.h"
#include "util.h"

#include <windows.h>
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
static bool add(FsListing *l, const wchar_t *name, int len, uint32_t attrs, uint64_t size, uint64_t mtime,
                uint64_t id) {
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
    e->name_len = (uint16_t)u8n;
    e->ext = (uint16_t)u8n;
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY))
        for (int k = u8n - 1; k > 0; k--)
            if (s[k] == '.') { e->ext = (uint16_t)(k + 1); break; }
    l->total++;
    return true;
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
    int da = fs_is_dir(a), db = fs_is_dir(b);
    if (da != db) return db - da;   /* folders first, whichever way (as Explorer) */
    int r = 0;
    switch (c->sort) {
    case FS_SORT_DATE: r = a->mtime < b->mtime ? -1 : a->mtime > b->mtime; break;
    case FS_SORT_SIZE: r = a->size < b->size ? -1 : a->size > b->size; break;
    case FS_SORT_TYPE: r = ext_cmp(a, b); break;
    default: break;
    }
    if (r == 0) r = strcmp((const char *)a->key, (const char *)b->key);
    if (r == 0) r = strcmp(a->name, b->name);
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
    if (l->wake_event) CloseHandle(l->wake_event);
    if (l->thread) CloseHandle(l->thread);
    free(l->dir);
    free(l);
}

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
    if (!l->stop) {
        Order *o = make_order(l, l->total, l->opt.sort, l->opt.desc);
        InterlockedExchange(&l->count, l->total);
        if (o) publish_order(l, o);
        InterlockedExchange(&l->status, FS_READY);
        l->done_ms = elapsed_ms(l);
        if (l->first_ms < 0) l->first_ms = l->done_ms;
        publish(l);
    }
    /* Re-sorts on request until released. */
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
    return 0;
}

FsListing *fs_open(const wchar_t *dir, const FsOptions *options) {
    FsListing *l = calloc(1, sizeof *l);
    if (!l) return NULL;
    l->refs = 2;   /* the caller and the worker */
    l->opt = *options;
    l->dir = w_dup(dir);
    l->first_ms = l->done_ms = -1;
    InitializeSRWLock(&l->lock);
    QueryPerformanceFrequency(&l->freq);
    QueryPerformanceCounter(&l->t0);
    l->wake_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    l->thread = CreateThread(NULL, 0, worker, l, 0, NULL);
    if (!l->thread || !l->dir || !l->wake_event) {
        if (l->thread) { l->stop = 1; SetEvent(l->wake_event); }
        else l->refs = 1;
        release(l);
        return NULL;
    }
    return l;
}

void fs_release(FsListing *l) {
    if (!l) return;
    InterlockedExchange(&l->stop, 1);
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
