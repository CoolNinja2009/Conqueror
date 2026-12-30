/* library.c: see library.h. docs/plans/m23-media-library.md has the design. */
#include "library.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "player.h"
#include "rpath.h"
#include "util.h"
#include "watch.h"
#include "plat/plat.h"
#include "plat/plat_media.h"
#include "plat/plat_quick.h"
#include "plat/plat_watch.h"

#define DEPTH_MAX   24
#define FILES_MAX   400000              /* more files than a person has: a drive root by mistake */
#define READ_MS     10000               /* a file whose reader does not come back in this time has no tags */
#define CHANGES_MAX 2000                /* more changes than this: read the folder again */
#define WATCH_BYTES (64 * 1024)

/* ---- shared with the UI thread ---- */

static struct {
    PlatLock    lock;
    PlatEvent  *go;                     /* the worker has something to do */
    PlatThread *thread;
    void      (*wake)(void);
    wchar_t     folder[LIB_FOLDERS_MAX][LIB_PATH];
    bool        away[LIB_FOLDERS_MAX];
    int         folders;
    uint32_t    folders_seq;            /* a change of the list */
    bool        look, rescan, quit;     /* for the worker */
    LibSnap    *snap;
    LibStatus   status;
    PlatAtomic  version, reads;
    uint32_t    quiet_ms;
} S = { .lock = PLAT_LOCK_INIT, .quiet_ms = 2000 };

static void changed(void) {
    plat_atomic_inc(&S.version);
    if (S.wake) S.wake();
}

/* ---- the worker's own data ---- */

typedef struct Root {
    wchar_t    path[LIB_PATH];
    LibItem  **items;                   /* by path_cmp */
    int        count, cap;
    bool       there, fresh;            /* fresh: the folder was read in this run */
    PlatWatch *watch;
    wchar_t   *dirty;                   /* changed paths below the folder, each with a NUL */
    size_t     dirty_len, dirty_cap;
    int        dirty_count;
    bool       dirty_all;
    uint64_t   first_change, last_change;
} Root;

static struct { Root *root[LIB_FOLDERS_MAX]; int count; uint32_t seq; bool unsaved; } W;

/* Paths with the same start stay together, so a folder is one range. */
static int path_cmp(const wchar_t *a, const wchar_t *b) {
    for (;; a++, b++) {
        if (*a == *b) { if (!*a) return 0; continue; }
        wchar_t x = plat_path_fold_char(*a), y = plat_path_fold_char(*b);
        if (x != y) return x < y ? -1 : 1;
    }
}
static int cmp_item(const void *a, const void *b) { return path_cmp((*(LibItem *const *)a)->path, (*(LibItem *const *)b)->path); }

static int lower_bound(const Root *r, const wchar_t *path) {
    int lo = 0, hi = r->count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (path_cmp(r->items[mid]->path, path) < 0) lo = mid + 1; else hi = mid;
    }
    return lo;
}

static LibItem *find(const Root *r, const wchar_t *path) {
    int i = lower_bound(r, path);
    return i < r->count && !path_cmp(r->items[i]->path, path) ? r->items[i] : NULL;
}

static bool grow(Root *r, int more) {
    if (r->count + more <= r->cap) return true;
    int cap = r->cap ? r->cap * 2 : 256;
    while (cap < r->count + more) cap *= 2;
    LibItem **p = realloc(r->items, (size_t)cap * sizeof *p);
    if (!p) return false;
    r->items = p, r->cap = cap;
    return true;
}

static void put_item(Root *r, LibItem *it) {      /* takes the reference */
    int i = lower_bound(r, it->path);
    if (i < r->count && !path_cmp(r->items[i]->path, it->path)) {
        lib_item_drop(r->items[i]);
        r->items[i] = it;
    } else if (r->count < FILES_MAX && grow(r, 1)) {
        memmove(r->items + i + 1, r->items + i, (size_t)(r->count - i) * sizeof *r->items);
        r->items[i] = it;
        r->count++;
    } else {
        lib_item_drop(it);
    }
}

/* Removes the item at path, and all items below it. */
static void drop_below(Root *r, const wchar_t *path) {
    wchar_t dir[LIB_PATH + 2];
    LibItem *one = find(r, path);
    int from = one ? lower_bound(r, path) : -1, to = from + 1;
    if (!one) {
        size_t n = wcslen(path);
        if (n >= LIB_PATH) return;
        wcscpy(dir, path);
        dir[n] = PLAT_SEP, dir[n + 1] = 0;
        from = to = lower_bound(r, dir);
        while (to < r->count && !_wcsnicmp(r->items[to]->path, dir, n + 1)) to++;
    }
    for (int i = from; i < to; i++) lib_item_drop(r->items[i]);
    memmove(r->items + from, r->items + to, (size_t)(r->count - to) * sizeof *r->items);
    r->count -= to - from;
}

static void root_free(Root *r) {
    if (!r) return;
    if (r->watch) plat_watch_close(r->watch);
    for (int i = 0; i < r->count; i++) lib_item_drop(r->items[i]);
    free(r->items);
    free(r->dirty);
    free(r);
}

/* ---- the read of tags and length ----
 * It runs on its own thread, because the reader of a damaged file can hang. The worker then leaves that thread behind. */

typedef struct Reader {
    PlatAtomic refs;
    PlatEvent *ask, *answer;
    wchar_t    path[LIB_PATH + 16];
    bool       song, online, stop;
    LibTags    tags;
    int64_t    length_ms;
} Reader;

static Reader *reader_now;

static void reader_drop(Reader *r) {
    if (plat_atomic_dec(&r->refs)) return;
    plat_event_free(r->ask);
    plat_event_free(r->answer);
    free(r);
}

static void text_prop(PlatProps *p, const char *name, char *out, int cap) {
    char v[LIBNAME_MAX * 2] = "";
    plat_props_get(p, name, v, sizeof v);                /* false also for a value that was cut: its start is good here */
    if (!v[0]) return;
    size_t a = strspn(v, " \t\r\n"), n = strlen(v);
    while (n > a && strchr(" \t\r\n", v[n - 1])) n--;
    if (n - a >= (size_t)cap) {
        n = a + (size_t)cap - 1;
        while (n > a && ((unsigned char)v[n] & 0xC0) == 0x80) n--;   /* not in the middle of a character */
    }
    memcpy(out, v + a, n - a);
    out[n - a] = 0;
}

static int number_prop(PlatProps *p, const char *name) {
    char v[64];
    return plat_props_get(p, name, v, sizeof v) ? libname_number(v) : 0;
}

static unsigned reader_main(void *arg) {
    Reader *r = arg;
    plat_quiet_errors_begin();
    bool os = plat_thread_os_begin(PLAT_APARTMENT_MULTI);
    plat_thread_priority(NULL, PLAT_PRIORITY_LOW);
    while (plat_wait(r->ask, PLAT_FOREVER) && !r->stop) {
        memset(&r->tags, 0, sizeof r->tags);
        r->length_ms = plat_media_duration_ms(r->path, r->online);
        PlatProps *p = r->song && !r->online ? plat_props_open(r->path, false) : NULL;
        if (p) {
            text_prop(p, "System.Title", r->tags.title, LIBNAME_MAX);
            text_prop(p, "System.Music.Artist", r->tags.artist, LIBNAME_MAX);
            text_prop(p, "System.Music.AlbumArtist", r->tags.album_artist, LIBNAME_MAX);
            text_prop(p, "System.Music.AlbumTitle", r->tags.album, LIBNAME_MAX);
            r->tags.year = number_prop(p, "System.Media.Year");
            r->tags.track = number_prop(p, "System.Music.TrackNumber");
            r->tags.disc = number_prop(p, "System.Music.PartOfSet");
            plat_props_close(p);
        }
        plat_event_set(r->answer);
    }
    if (os) plat_thread_os_end();
    reader_drop(r);
    return 0;
}

static void reader_leave(void) {
    Reader *r = reader_now;
    reader_now = NULL;
    if (!r) return;
    r->stop = true;
    plat_event_set(r->ask);
    reader_drop(r);
}

/* The item with its tags and its length. The caller has the reference. */
static LibItem *read_item(const LibItem *it) {
    LibTags none = { 0 };
    if (!reader_now) {
        Reader *r = calloc(1, sizeof *r);
        if (r) {
            r->refs = 2;
            r->ask = plat_event_new(false, false);
            r->answer = plat_event_new(false, false);
            if (r->ask && r->answer && plat_thread_detach(reader_main, r)) reader_now = r;
            else { r->refs = 1; reader_drop(r); }
        }
    }
    Reader *r = reader_now;
    bool ok = false;
    if (r) {
        path_for_api(r->path, countof(r->path), it->path);
        r->song = it->song;
        r->online = (it->attrs & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)) != 0;
        plat_event_set(r->ask);
        ok = plat_wait(r->answer, READ_MS);
    }
    plat_atomic_inc(&S.reads);
    LibItem *now = lib_item_new(it->path, it->root, it->song, it->size, it->mtime, it->attrs, ok ? &r->tags : &none,
                                ok ? r->length_ms : -1, true);
    if (!ok) reader_leave();
    return now;
}

/* ---- the read of folders ---- */

static bool must_stop(void) {
    plat_lock_shared(&S.lock);
    bool stop = S.quit || S.folders_seq != W.seq;
    plat_unlock_shared(&S.lock);
    return stop;
}

typedef struct Walk { Root *root; LibItem **out; int count, cap, turns; bool failed; } Walk;

static bool wanted(const wchar_t *name, uint64_t size, bool *song) {
    const wchar_t *dot = wcsrchr(name, L'.');
    if (!dot || dot == name) return false;
    char ext[8];
    int n = u8_from_w(ext, sizeof ext, dot + 1, -1);
    if (n <= 0 || wcslen(dot + 1) > 5) return false;
    *song = false;
    if (watch_is_video(ext, (int)strlen(ext))) return _wcsicmp(dot, L".ts") || size == 0 || size >= 1u << 20;   /* TypeScript */
    return *song = player_is_audio(name);
}

/* An item of the disk: the item that the library has already, or a new one. */
static LibItem *item_for(Root *r, const wchar_t *path, bool song, uint64_t size, uint64_t mtime, uint32_t attrs) {
    LibItem *old = find(r, path);
    /* an online-only file that is on this computer now: its tags and length were never read */
    const uint32_t cloud = PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS;
    if (old && (old->attrs & cloud) && !(attrs & cloud)) old = NULL;
    bool gone_online = old && !(old->attrs & cloud) && (attrs & cloud);     /* the new attributes stop each read of the file */
    if (old && old->size == size && old->mtime == mtime && !gone_online && !wcscmp(old->path, path)) return lib_item_keep(old);
    if (old && old->size == size && old->mtime == mtime) {      /* only the case of the name or the place of the bytes changed */
        LibTags t;
        lib_item_tags(old, &t);
        return lib_item_new(path, (int)wcslen(r->path), song, size, mtime, attrs, &t, old->length_ms, old->read);
    }
    return lib_item_new(path, (int)wcslen(r->path), song, size, mtime, attrs, NULL, -1, false);
}

static bool skip_dir(uint32_t attrs, uint32_t tag, const wchar_t *name) {
    if (!wcscmp(name, L".") || !wcscmp(name, L"..")) return true;
    if (attrs & (PLAT_ATTR_HIDDEN | PLAT_ATTR_SYSTEM)) return true;
    return (attrs & PLAT_ATTR_REPARSE_POINT) && plat_reparse_is_name_surrogate(tag);   /* links can make a circle */
}

static bool walk_dir(Walk *w, wchar_t *path, int depth) {
    wchar_t api[LIB_PATH + 16];
    if ((++w->turns & 63) == 0 && must_stop()) { w->failed = true; return false; }
    path_for_api(api, countof(api), path);
    PlatDir *d = plat_dir_open(api, PLAT_DIR_LARGE_FETCH);
    if (!d) return false;
    size_t n = wcslen(path);
    PlatDirEntry e;
    while (!w->failed && plat_dir_next(d, &e)) {
        size_t m = wcslen(e.name);
        bool song = false, dir = (e.attrs & PLAT_ATTR_DIRECTORY) != 0;
        if (n + 1 + m >= LIB_PATH) continue;
        if (skip_dir(e.attrs, e.reparse_tag, e.name) || (!dir && !wanted(e.name, e.size, &song))) continue;
        size_t at = n;
        if (n && !plat_is_sep(path[n - 1])) path[at++] = PLAT_SEP;
        wcscpy(path + at, e.name);
        if (dir) {
            if (depth < DEPTH_MAX) walk_dir(w, path, depth + 1);
        } else if (w->count < FILES_MAX) {
            LibItem *it = item_for(w->root, path, song, e.size, e.written, e.attrs);
            if (it && w->count == w->cap) {
                int cap = w->cap ? w->cap * 2 : 256;
                LibItem **p = realloc(w->out, (size_t)cap * sizeof *p);
                if (p) w->out = p, w->cap = cap;
                else { lib_item_drop(it); it = NULL; }
            }
            if (it) w->out[w->count++] = it;
        }
        path[n] = 0;
    }
    plat_dir_close(d);
    return true;
}

static void start_watch(Root *r) {
    wchar_t api[LIB_PATH + 16];
    if (r->watch) plat_watch_close(r->watch);
    path_for_api(api, countof(api), r->path);
    r->watch = plat_watch_items_start(api, true, PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME | PLAT_WATCH_SIZE | PLAT_WATCH_WRITE, WATCH_BYTES);
    r->dirty_len = 0, r->dirty_count = 0, r->dirty_all = false;
}

/* Reads a folder of the library. The watch starts first, so a change during the read is not lost. */
static void read_root(Root *r) {
    wchar_t path[LIB_PATH];
    start_watch(r);
    Walk w = { .root = r };
    wcscpy(path, r->path);
    bool there = walk_dir(&w, path, 0);
    if (there && !w.failed) {
        qsort(w.out, (size_t)w.count, sizeof *w.out, cmp_item);
        W.unsaved |= w.count != r->count || (w.count && memcmp(w.out, r->items, (size_t)w.count * sizeof *w.out));
        for (int i = 0; i < r->count; i++) lib_item_drop(r->items[i]);
        free(r->items);
        r->items = w.out, r->count = w.count, r->cap = w.cap;
    } else {
        for (int i = 0; i < w.count; i++) lib_item_drop(w.out[i]);
        free(w.out);
    }
    if (w.failed) { r->fresh = false; return; } /* the worker stops, or gets a new list: it reads the folder again */
    r->there = there, r->fresh = true;
    if (!there && r->watch) { plat_watch_close(r->watch); r->watch = NULL; }
}

/* A folder between the root and the path is hidden. The walk does not go into it. */
static bool in_hidden(const Root *r, const wchar_t *path) {
    wchar_t up[LIB_PATH], next[LIB_PATH], api[LIB_PATH + 16];
    PlatStat st;
    size_t top = wcslen(r->path);
    if (!path_parent(path, up, LIB_PATH)) return false;
    while (wcslen(up) > top) {
        path_for_api(api, countof(api), up);
        if (plat_stat(api, &st) && (st.attrs & (PLAT_ATTR_HIDDEN | PLAT_ATTR_SYSTEM))) return true;
        if (!path_parent(up, next, LIB_PATH)) break;
        wcscpy(up, next);
    }
    return false;
}

/* One changed path: a file, a folder that is new or has a new name, or something that is gone. */
static void read_change(Root *r, const wchar_t *path) {
    wchar_t api[LIB_PATH + 16];
    PlatStat st;
    path_for_api(api, countof(api), path);
    if (!plat_stat(api, &st)) { drop_below(r, path); return; }
    if ((st.attrs & (PLAT_ATTR_HIDDEN | PLAT_ATTR_SYSTEM)) || in_hidden(r, path)) { drop_below(r, path); return; }
    if (st.attrs & PLAT_ATTR_DIRECTORY) {
        if (st.attrs & PLAT_ATTR_REPARSE_POINT) { r->dirty_all = true; return; }
        Walk w = { .root = r };
        wchar_t buf[LIB_PATH];
        wcscpy(buf, path);
        bool ok = walk_dir(&w, buf, 1) && !w.failed;
        if (w.failed) r->fresh = false;             /* the change is not lost: the worker reads the whole folder */
        if (ok) drop_below(r, path);
        for (int i = 0; i < w.count; i++) if (ok) put_item(r, w.out[i]); else lib_item_drop(w.out[i]);
        free(w.out);
        return;
    }
    bool song = false;
    LibItem *it = wanted(path_leaf(path), st.size, &song) ? item_for(r, path, song, st.size, st.written, st.attrs) : NULL;
    if (it) put_item(r, it);
}

/* ---- results ---- */

static void set_status(bool reading, int done, int total) {
    plat_lock(&S.lock);
    bool other = S.status.reading != reading || S.status.done != done || S.status.total != total;
    S.status.reading = reading, S.status.done = done, S.status.total = total;
    plat_unlock(&S.lock);
    if (other) changed();
}

/* A folder that is away keeps its items in the cache, and the result does not have them. */
static void publish(void) {
    int n = 0;
    for (int i = 0; i < W.count; i++) if (W.root[i]->there || !W.root[i]->fresh) n += W.root[i]->count;
    LibItem **all = malloc(((size_t)n + 1) * sizeof *all);
    if (!all) return;
    n = 0;
    for (int i = 0; i < W.count; i++)
        if (W.root[i]->there || !W.root[i]->fresh) {
            memcpy(all + n, W.root[i]->items, (size_t)W.root[i]->count * sizeof *all);
            n += W.root[i]->count;
        }
    LibSnap *s = lib_snap_new(all, n);
    free(all);
    if (!s) return;
    plat_lock(&S.lock);
    LibSnap *old = S.snap;
    if (S.folders_seq == W.seq) {
        S.snap = s, s = NULL;
        S.status.loading = false;
        for (int i = 0; i < W.count; i++) S.away[i] = W.root[i]->fresh && !W.root[i]->there;
    } else old = NULL;
    plat_unlock(&S.lock);
    lib_snap_drop(old);
    lib_snap_drop(s);
    changed();
}

/* ---- the cache ----
 * "CQLIB" version, then for each folder its path and its items, then a checksum of all bytes before it. Texts have their
 * length first. The names are not in it: a better parser reads them again. */

#define CACHE_MAGIC 0x31424C51u         /* "QLB1" */
#define CACHE_MAX   (512u << 20)

typedef struct Bytes { uint8_t *p; size_t n, cap; bool bad; } Bytes;

static void w_raw(Bytes *b, const void *p, size_t n) {
    if (b->bad) return;
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 1 << 16;
        while (cap < b->n + n) cap *= 2;
        uint8_t *q = realloc(b->p, cap);
        if (!q) { b->bad = true; return; }
        b->p = q, b->cap = cap;
    }
    memcpy(b->p + b->n, p, n);
    b->n += n;
}
static void w_u32(Bytes *b, uint32_t v) { w_raw(b, &v, sizeof v); }
static void w_text(Bytes *b, const char *s) { uint32_t n = (uint32_t)strlen(s); w_u32(b, n); w_raw(b, s, n); }
static void w_path(Bytes *b, const wchar_t *s) { uint32_t n = (uint32_t)wcslen(s); w_u32(b, n); w_raw(b, s, n * sizeof *s); }

static void r_raw(Bytes *b, void *p, size_t n) {       /* n: the position, cap: the end */
    if (b->bad || n > b->cap - b->n) { b->bad = true; memset(p, 0, n); return; }
    memcpy(p, b->p + b->n, n);
    b->n += n;
}
static uint32_t r_u32(Bytes *b) { uint32_t v; r_raw(b, &v, sizeof v); return v; }
static void r_text(Bytes *b, char *out) {
    uint32_t n = r_u32(b);
    if (n >= LIBNAME_MAX) b->bad = true;
    if (!b->bad) r_raw(b, out, n);
    out[b->bad ? 0 : n] = 0;
}
static void r_path(Bytes *b, wchar_t *out) {
    uint32_t n = r_u32(b);
    if (n >= LIB_PATH) b->bad = true;
    if (!b->bad) r_raw(b, out, n * sizeof *out);
    out[b->bad ? 0 : n] = 0;
}

static uint64_t sum(const uint8_t *p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

static void cache_path(wchar_t *out, const wchar_t *end) {
    wchar_t dir[LIB_PATH];
    db_cache_dir(dir, countof(dir));
    path_join(out, LIB_PATH + 16, dir, end);
}

typedef struct Head { uint64_t size, mtime; int64_t length_ms; uint32_t attrs, tagged; int32_t year, disc, track; uint8_t song, read, pad[2]; } Head;

static void save_cache(void) {
    if (!W.unsaved) return;
    Bytes b = { 0 };
    w_u32(&b, CACHE_MAGIC);
    w_u32(&b, (uint32_t)sizeof(wchar_t));
    w_u32(&b, (uint32_t)W.count);
    for (int i = 0; i < W.count; i++) {
        const Root *r = W.root[i];
        w_path(&b, r->path);
        w_u32(&b, (uint32_t)r->count);
        for (int k = 0; k < r->count; k++) {
            const LibItem *it = r->items[k];
            LibTags t;
            lib_item_tags(it, &t);
            Head h = { it->size, it->mtime, it->length_ms, it->attrs, it->tagged, t.year, t.disc, t.track, it->song, it->read, { 0 } };
            w_raw(&b, &h, sizeof h);
            w_path(&b, it->path + it->root);
            if (it->tagged & LIB_T_TITLE) w_text(&b, t.title);
            if (it->tagged & LIB_T_ARTIST) w_text(&b, t.artist);
            if (it->tagged & LIB_T_ALBUM_ARTIST) w_text(&b, t.album_artist);
            if (it->tagged & LIB_T_ALBUM) w_text(&b, t.album);
        }
    }
    uint64_t h = sum(b.p, b.n);
    w_raw(&b, &h, sizeof h);
    wchar_t to[LIB_PATH + 16], tmp[LIB_PATH + 16], dir[LIB_PATH];
    db_cache_dir(dir, countof(dir));
    plat_make_dirs(dir);
    cache_path(to, L"library.cache");
    cache_path(tmp, L"library.cache.tmp");
    PlatFile *f = b.bad ? NULL : plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    if (f) {
        bool ok = plat_file_write_all(f, b.p, b.n);
        plat_file_close(f);
        if (ok && plat_move(tmp, to, PLAT_MOVE_REPLACE)) W.unsaved = false;
        else plat_delete_file(tmp);
    }
    free(b.p);
}

static void load_cache(void) {
    wchar_t from[LIB_PATH + 16], path[LIB_PATH], rel[LIB_PATH];
    cache_path(from, L"library.cache");
    PlatFile *f = plat_file_open(from, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_OPEN_SEQUENTIAL);
    if (!f) return;
    uint64_t size = 0, h = 0;
    Bytes b = { 0 };
    if (plat_file_size(f, &size) && size > 20 && size < CACHE_MAX && (b.p = malloc((size_t)size)) != NULL && plat_file_read_all(f, b.p, (size_t)size))
        b.cap = (size_t)size - sizeof h;
    plat_file_close(f);
    if (b.cap) memcpy(&h, b.p + b.cap, sizeof h);
    if (!b.cap || h != sum(b.p, b.cap) || r_u32(&b) != CACHE_MAGIC || r_u32(&b) != sizeof(wchar_t)) { free(b.p); return; }
    uint32_t roots = r_u32(&b);
    for (uint32_t i = 0; i < roots && !b.bad; i++) {
        r_path(&b, path);
        uint32_t n = r_u32(&b);
        Root *r = NULL;
        for (int k = 0; k < W.count; k++) if (!W.root[k]->count && !path_cmp(W.root[k]->path, path)) r = W.root[k];
        for (uint32_t k = 0; k < n && !b.bad; k++) {
            Head e;
            LibTags t = { 0 };
            r_raw(&b, &e, sizeof e);
            r_path(&b, rel);
            if (e.tagged & LIB_T_TITLE) r_text(&b, t.title);
            if (e.tagged & LIB_T_ARTIST) r_text(&b, t.artist);
            if (e.tagged & LIB_T_ALBUM_ARTIST) r_text(&b, t.album_artist);
            if (e.tagged & LIB_T_ALBUM) r_text(&b, t.album);
            t.year = e.year, t.disc = e.disc, t.track = e.track;
            size_t len = r ? wcslen(r->path) : 0;
            if (b.bad || !r || len + wcslen(rel) >= LIB_PATH || !grow(r, 1)) continue;
            wcscpy(path, r->path);
            wcscpy(path + len, rel);
            LibItem *it = lib_item_new(path, (int)len, e.song != 0, e.size, e.mtime, e.attrs, &t, e.length_ms, e.read != 0);
            if (it) r->items[r->count++] = it;
        }
        if (r) qsort(r->items, (size_t)r->count, sizeof *r->items, cmp_item);
    }
    free(b.p);
}

/* ---- the worker ---- */

static bool on_network(const wchar_t *path) {
    wchar_t root[PLAT_PATH_MAX];
    return path_is_unc(path) || (plat_drive_root(path, root, PLAT_PATH_MAX) && plat_drive_type(root) == PLAT_DRIVE_REMOTE);
}

/* The folders of the settings: a folder that stays keeps its items and its watch. */
static void take_folders(void) {
    static wchar_t list[LIB_FOLDERS_MAX][LIB_PATH];     /* only the worker */
    plat_lock(&S.lock);
    int n = S.folders;
    W.seq = S.folders_seq;
    memcpy(list, S.folder, sizeof list);
    plat_unlock(&S.lock);
    Root *old[LIB_FOLDERS_MAX];
    int was = W.count;
    memcpy(old, W.root, sizeof old);
    for (int i = 0; i < n; i++) {
        W.root[i] = NULL;
        for (int k = 0; k < was; k++)
            if (old[k] && !wcscmp(old[k]->path, list[i])) { W.root[i] = old[k]; old[k] = NULL; break; }
        if (!W.root[i] && (W.root[i] = calloc(1, sizeof(Root))) != NULL) wcscpy(W.root[i]->path, list[i]);
        if (!W.root[i]) { n = i; break; }
    }
    W.count = n;
    for (int k = 0; k < was; k++) if (old[k]) { root_free(old[k]); W.unsaved = true; }
}

static void add_dirty(Root *r, const wchar_t *name, int len) {
    size_t root = wcslen(r->path), need = root + 1 + (size_t)len + 1;
    if (r->dirty_all) return;
    if (r->dirty_count >= CHANGES_MAX) { r->dirty_all = true; return; }
    if (need > LIB_PATH) return;
    if (r->dirty_len + need > r->dirty_cap) {
        size_t cap = (r->dirty_cap ? r->dirty_cap * 2 : 4096) + need;
        wchar_t *p = realloc(r->dirty, cap * sizeof *p);
        if (!p) { r->dirty_all = true; return; }
        r->dirty = p, r->dirty_cap = cap;
    }
    wchar_t *at = r->dirty + r->dirty_len;
    memcpy(at, r->path, root * sizeof *at);
    if (!plat_is_sep(at[root - 1])) at[root++] = PLAT_SEP;
    memcpy(at + root, name, (size_t)len * sizeof *at);
    at[root + (size_t)len] = 0;
    for (const wchar_t *p = r->dirty; p < at; p += wcslen(p) + 1)
        if (!wcscmp(p, at)) return;                     /* a file that grows sends many */
    r->dirty_len += root + (size_t)len + 1;
    r->dirty_count++;
}

/* Something changed below a folder. */
static void take_changes(Root *r) {
    PlatWatchResult res = plat_watch_result(r->watch);
    uint64_t now = plat_ticks_ms();
    size_t pos = 0;
    const wchar_t *name;
    int len;
    PlatWatchAction what;
    if (res == PLAT_WATCH_ITEMS) {
        int before = r->dirty_count;
        while (plat_watch_item_ex(r->watch, &pos, &name, &len, &what)) {
            /* a folder is "modified" when an item in it changed: the item sends its own change */
            bool song = false, media = false;
            wchar_t leaf[LIB_PATH];
            int from = len;
            while (from > 0 && !plat_is_sep(name[from - 1])) from--;
            if (len - from < LIB_PATH) {
                memcpy(leaf, name + from, (size_t)(len - from) * sizeof *leaf);
                leaf[len - from] = 0;
                media = wanted(leaf, 0, &song);
            }
            if (what != PLAT_WATCH_MODIFIED || media) add_dirty(r, name, len);
        }
        if (r->dirty_count == before && !r->dirty_all) { if (!plat_watch_next(r->watch)) goto lost; return; }
    } else {
        r->dirty_all = true;
    }
    if (!r->first_change) r->first_change = now;
    r->last_change = now;
    if (res != PLAT_WATCH_FAILED && plat_watch_next(r->watch)) return;
lost:                                                    /* the drive is away, or the folder is gone */
    plat_watch_close(r->watch);
    r->watch = NULL;
    r->dirty_all = true;
    if (!r->first_change) r->first_change = now;
    r->last_change = now;
}

/* Waits for ms, or until something needs the worker. Returns false when it must stop or take a new list. */
static bool wait_for_work(uint32_t ms) {
    void *on[LIB_FOLDERS_MAX + 1] = { S.go };
    Root *of[LIB_FOLDERS_MAX + 1] = { 0 };
    int n = 1;
    for (int i = 0; i < W.count; i++) if (W.root[i]->watch) of[n] = W.root[i], on[n++] = W.root[i]->watch;
    int got = plat_wait_any(on, n, ms);
    if (got > 0 && got < n) take_changes(of[got]);
    return !must_stop();
}

/* The changes that are old enough. Returns how many ms the next ones need (PLAT_FOREVER: none). */
static uint32_t settle(bool *any) {
    uint32_t next = PLAT_FOREVER;
    uint64_t now = plat_ticks_ms();
    for (int i = 0; i < W.count; i++) {
        Root *r = W.root[i];
        if (!r->first_change) continue;
        uint64_t due = r->last_change + S.quiet_ms, last = r->first_change + S.quiet_ms * 10ull;
        if (last < due) due = last;
        if (due > now) { if (due - now < next) next = (uint32_t)(due - now); continue; }
        r->first_change = 0;
        *any = true;
        if (r->dirty_all) { read_root(r); continue; }
        const wchar_t *p = r->dirty, *end = r->dirty + r->dirty_len;
        r->dirty_len = 0, r->dirty_count = 0;
        for (; p < end && !r->dirty_all; p += wcslen(p) + 1) read_change(r, p);
        W.unsaved = true;
        if (r->dirty_all) read_root(r);
    }
    return next;
}

/* Reads the tags and lengths that are missing. Folders on this computer come first. */
static bool read_files(void) {
    int total = 0, done = 0;
    for (int i = 0; i < W.count; i++)
        for (int k = 0; W.root[i]->there && k < W.root[i]->count; k++) total += !W.root[i]->items[k]->read;
    if (!total) return true;
    uint64_t shown = plat_ticks_ms(), saved = shown, step = 1000;
    set_status(true, 0, total);
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < W.count; i++) {
            Root *r = W.root[i];
            if (!r->there || on_network(r->path) != (pass == 1)) continue;
            for (int k = 0; k < r->count; k++) {
                if (r->items[k]->read) continue;
                LibItem *it = read_item(r->items[k]);
                wchar_t api[LIB_PATH + 16];
                PlatStat st;
                path_for_api(api, countof(api), r->items[k]->path);
                if (it && !plat_stat(api, &st)) {       /* not "read": the drive can be away, and a later pass reads it */
                    lib_item_drop(it);
                    path_for_api(api, countof(api), r->path);
                    if (!plat_stat(api, &st)) break;
                }
                else if (it) { lib_item_drop(r->items[k]); r->items[k] = it; W.unsaved = true; }
                else { drop_below(r, r->items[k]->path); k--; }
                done++;
                if (must_stop()) return false;
                uint64_t now = plat_ticks_ms();
                if (now - shown >= step) {              /* a result costs more in a large library, so they become less frequent */
                    publish();
                    set_status(true, done, total);
                    shown = plat_ticks_ms();
                    step = 1000 + (shown - now) * 20;
                }
                if (now - saved >= 60000) { save_cache(); saved = plat_ticks_ms(); }
            }
        }
    return true;
}

static unsigned worker(void *arg) {
    (void)arg;
    plat_quiet_errors_begin();
    plat_thread_priority(NULL, PLAT_PRIORITY_LOW);
    bool first = true;
    for (;;) {
        plat_lock(&S.lock);
        bool quit = S.quit, look = S.look, rescan = S.rescan, list = first || S.folders_seq != W.seq;
        S.look = S.rescan = false;
        plat_unlock(&S.lock);
        if (quit) break;
        if (list) {
            take_folders();
            if (first) load_cache();
            first = false;
            publish();
        }
        bool any = list;
        set_status(true, 0, 0);
        for (int i = 0; rescan && i < W.count; i++) if (W.root[i]->there) W.root[i]->fresh = false;    /* a stop does not lose the rest */
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < W.count && !must_stop(); i++) {
                Root *r = W.root[i];
                if (on_network(r->path) != (pass == 1)) continue;
                if (!r->fresh || rescan || (look && (!r->there || !r->watch))) { read_root(r); any = true; publish(); }
            }
        uint32_t wait = PLAT_FOREVER;
        if (!must_stop()) {
            wait = settle(&any);
            if (any && read_files()) publish();
        }
        if (!must_stop()) {
            save_cache();
            set_status(false, 0, 0);
            wait_for_work(wait);
        }
    }
    save_cache();
    reader_leave();
    for (int i = 0; i < W.count; i++) root_free(W.root[i]);
    W.count = 0;
    return 0;
}

/* ---- the UI thread ---- */

static void save_folders(void) {
    char *text = malloc(LIB_FOLDERS_MAX * LIB_PATH * 3), *p = text;
    if (!text) return;
    *p = 0;
    for (int i = 0; i < S.folders; i++) {
        int n = u8_from_w(p, LIB_PATH * 3 - 1, S.folder[i], -1);
        p += n > 0 ? strlen(p) : 0;
        *p++ = '\n';
        *p = 0;
    }
    if (S.folders) db_set_text("library.folders", text);
    else db_unset("library.folders");
    free(text);
}

static bool same_or_below(const wchar_t *path, const wchar_t *dir) {
    size_t n = wcslen(dir);
    while (n && plat_is_sep(dir[n - 1])) n--;
    wchar_t a[LIB_PATH], b[LIB_PATH];
    if (wcslen(path) < n) return false;
    wcsncpy_s(a, LIB_PATH, path, n);
    wcsncpy_s(b, LIB_PATH, dir, n);
    return !path_cmp(a, b) && (!path[n] || plat_is_sep(path[n]));
}

static LibAdd add(const wchar_t *path) {
    if (!path[0] || rpath_is_remote(path) || wcslen(path) >= LIB_PATH - 32) return LIB_ADD_BAD;
    for (int i = 0; i < S.folders; i++) if (same_or_below(path, S.folder[i])) return LIB_ADD_THERE;
    int n = 0;                                          /* the new folder contains some of the others */
    for (int i = 0; i < S.folders; i++) {
        if (same_or_below(S.folder[i], path)) continue;
        if (n != i) wcscpy(S.folder[n], S.folder[i]), S.away[n] = S.away[i];
        n++;
    }
    S.folders = n;
    if (n == LIB_FOLDERS_MAX) return LIB_ADD_FULL;
    wcscpy(S.folder[n], path);
    S.away[n] = false;
    S.folders = n + 1;
    return LIB_ADD_OK;
}

void library_load(void (*wake)(void)) {
    S.wake = wake;
    S.go = plat_event_new(false, false);
    S.folders = 0, S.quit = false, S.look = S.rescan = false;
    S.status = (LibStatus){ .loading = true };
    size_t cap = LIB_FOLDERS_MAX * LIB_PATH * 3;
    char *text = malloc(cap);
    if (text && db_get_text("library.folders", text, cap))
        for (char *p = text, *end; *p; p = end) {
            end = strchr(p, '\n');
            if (end) *end++ = 0; else end = p + strlen(p);
            wchar_t w[LIB_PATH];
            if (w_from_u8(w, LIB_PATH, p, -1) > 0) add(w);
        }
    free(text);
}

void library_open(void) {
    plat_lock(&S.lock);
    S.look = true;
    if (!S.thread && S.folders && S.go && !S.quit) S.thread = plat_thread_start(worker, NULL);
    if (!S.folders) S.status.loading = false;
    plat_unlock(&S.lock);
    if (S.go) plat_event_set(S.go);
}

void library_rescan(void) {
    plat_lock(&S.lock);
    S.rescan = true;
    plat_unlock(&S.lock);
    library_open();
}

LibAdd library_add_folder(const wchar_t *path) {
    wchar_t p[LIB_PATH];
    if (wcslen(path) >= LIB_PATH) return LIB_ADD_BAD;
    wcscpy(p, path);
    for (size_t n = wcslen(p); n > 1 && plat_is_sep(p[n - 1]) && !path_is_root(p); n--) p[n - 1] = 0;
    plat_lock(&S.lock);
    LibAdd res = add(p);
    if (res == LIB_ADD_OK) S.folders_seq++;
    plat_unlock(&S.lock);
    if (res != LIB_ADD_OK) return res;
    save_folders();
    changed();
    library_open();
    return res;
}

void library_remove_folder(int i) {
    plat_lock(&S.lock);
    if (i < 0 || i >= S.folders) { plat_unlock(&S.lock); return; }
    for (int k = i; k + 1 < S.folders; k++) wcscpy(S.folder[k], S.folder[k + 1]), S.away[k] = S.away[k + 1];
    S.folders--;
    S.folders_seq++;
    plat_unlock(&S.lock);
    save_folders();
    changed();
    library_open();
}

int library_folders(void) { return S.folders; }        /* only the UI thread changes the list */

bool library_folder(int i, wchar_t out[LIB_PATH], bool *away) {
    if (i < 0 || i >= S.folders) return false;
    plat_lock_shared(&S.lock);
    wcscpy(out, S.folder[i]);
    if (away) *away = S.away[i];
    plat_unlock_shared(&S.lock);
    return true;
}

LibSnap *library_take(void) {
    plat_lock_shared(&S.lock);
    LibSnap *s = lib_snap_keep(S.snap);
    plat_unlock_shared(&S.lock);
    return s;
}

uint32_t library_version(void) { return (uint32_t)plat_atomic_get(&S.version); }

LibStatus library_status(void) {
    plat_lock_shared(&S.lock);
    LibStatus s = S.status;
    plat_unlock_shared(&S.lock);
    return s;
}

void library_free(void) {
    plat_lock(&S.lock);
    S.quit = true;
    PlatThread *t = S.thread;
    S.thread = NULL;
    plat_unlock(&S.lock);
    bool ended = true;
    if (S.go) plat_event_set(S.go);
    if (t) {
        ended = plat_thread_join(t, 1500);
        plat_thread_free(t);
    }
    if (!ended) return;                                 /* a read that hangs keeps its data until the process ends */
    lib_snap_drop(S.snap);
    S.snap = NULL;
    if (S.go) plat_event_free(S.go);
    S.go = NULL;
}

void library_test_quiet_ms(uint32_t ms) { S.quiet_ms = ms; }
int  library_test_reads(void) { return (int)plat_atomic_get(&S.reads); }
