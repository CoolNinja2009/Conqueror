/* nameindex.c: the name index of all drives (see nameindex.h).
 *
 * A drive is a table of folders. Each folder has one block with the names in it: a length, flags, then the letters (one byte
 * each for ASCII, two for others). So a change of a folder replaces one block, and a search for a text reads the blocks as plain
 * bytes. The name of a folder is in the block of its parent.
 *
 * Changes: the journal gives ids of folders. Each of them is read again. A child that no folder has any more is gone, with all
 * below it. A child that is new, or that was gone and came back, is read with all below it. The folders open by their id, so
 * the order of the changes does not matter.
 *
 * The index of a drive is in memory only during searches and two minutes after them. */
#include "nameindex.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_copy.h"
#include "plat/plat_fsinfo.h"
#include "plat/plat_journal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#define HAVE_SSE2 1
#endif
#if defined(_MSC_VER)
#include <intrin.h>
#endif

enum {
    VOLS_MAX = 26, PATH_CAP = 32768, READ_THREADS = 16, READ_THREADS_SEEK = 2, FIND_THREADS = 8, READ_BYTES = 64 * 1024,
    IDLE_MS = 2 * 60 * 1000,             /* how long an index stays in memory after a search */
    CHECK_MS = 30 * 60 * 1000,           /* how often the worker looks how old the saved indexes are */
    SEARCH_FOLDERS = 20000,              /* more changed folders than this: the worker reads them, and the search walks */
    DEPTH_MAX = 8192,
};
#define SAVE_LAG (8ll << 20)             /* bytes of journal after which the saved index is brought up to date */
#define MAGIC 0x32584449454D414Eull      /* "NAMEIDX2": version 1 did not read cloud folders */
#define CHUNK ((size_t)1 << 20)
#define FILE_MAX_BYTES (3ull << 30)
#define NONE UINT32_MAX

enum { E_DIR = 1, E_WIDE = 2 };          /* flags of a name */
enum { D_HIDDEN = 1, D_UNREAD = 2, D_WIDE = 4, D_RETRY = 8, D_SAVED = 15,
       D_DEAD = 16, D_OWNED = 32, D_ORPHAN = 64, D_DIRTY = 128 };

typedef struct Dir {
    uint64_t id;
    uint8_t *block;
    uint32_t size, items;                /* of the block, in bytes and names */
    uint32_t parent, name;               /* the folder above it, and the place of its name in the block of that folder */
    uint32_t flags;
} Dir;

typedef struct Tree {                    /* the index of a drive in memory */
    Dir *dirs;
    uint32_t count, cap;
    uint32_t *map;                       /* id -> folder, open addressing, NONE: free */
    uint32_t map_cap;
    uint8_t *base;                       /* the file: blocks without D_OWNED point into it */
    int64_t at;                          /* the position in the journal */
} Tree;

typedef enum VolState { VOL_NEW, VOL_NONE, VOL_READY } VolState;   /* not looked at yet; needs a build; usable */

typedef struct Vol {
    PlatLock lock;                       /* guards all below, except root and file */
    wchar_t *root;
    wchar_t file[64];
    VolState state;
    uint64_t journal, root_id;
    uint32_t serial;
    int64_t saved_at;
    int64_t names;
    bool loaded, behind;                 /* behind: a search found too many changes */
    uint64_t used;                       /* the time of the last search */
    Tree tree;
} Vol;

static struct {
    PlatLock lock;
    Vol vols[VOLS_MAX];
    PlatAtomic vol_count;
    wchar_t *folder;
    wchar_t **roots;
    int root_count;
    void (*wake_ui)(void);
    PlatEvent *wake;
    PlatThread *worker;
    PlatAtomic on, quit, revision;       /* a new revision ends the work in progress */
    PlatAtomic rebuild, reading, read_names;
} N = { .lock = PLAT_LOCK_INIT };

static void tell(void) { if (N.wake_ui && !N.quit) N.wake_ui(); }

/* ---- names ------------------------------------------------------------------------------------------------------- */

static uint32_t entry_bytes(const uint8_t *e) { return 2u + e[0] * (e[1] & E_WIDE ? 2u : 1u); }

static int entry_name(const uint8_t *e, wchar_t *out) {
    int n = e[0];
    if (e[1] & E_WIDE) for (int i = 0; i < n; i++) out[i] = (wchar_t)(e[2 + i * 2] | e[3 + i * 2] << 8);
    else for (int i = 0; i < n; i++) out[i] = e[2 + i];
    out[n] = 0;
    return n;
}

#ifdef HAVE_SSE2
static int lowest_bit(unsigned m) {
#if defined(_MSC_VER)
    unsigned long i;
    _BitScanForward(&i, m);
    return (int)i;
#else
    return __builtin_ctz(m);
#endif
}
#endif

static uint8_t low(uint8_t c) { return c >= 'A' && c <= 'Z' ? (uint8_t)(c + 32) : c; }

static bool has_at(const uint8_t *s, const char *needle, int n) {
    for (int i = 0; i < n; i++) if (low(s[i]) != (uint8_t)needle[i]) return false;
    return true;
}

/* True when the bytes hold the needle (lower case ASCII), in any case. */
static bool has_text(const uint8_t *s, uint32_t size, const char *needle, int n) {
    if (size < (uint32_t)n) return false;
    uint32_t i = 0, end = size - (uint32_t)n + 1;
#ifdef HAVE_SSE2
    /* the first and the last letter at 16 places at once. | 0x20 makes letters lower case; what else it changes, has_at sees */
    const __m128i first = _mm_set1_epi8((char)(needle[0] | 0x20)), last = _mm_set1_epi8((char)(needle[n - 1] | 0x20));
    const __m128i bit = _mm_set1_epi8(0x20);
    for (; i + 16 <= end; i += 16) {
        __m128i a = _mm_or_si128(_mm_loadu_si128((const __m128i *)(s + i)), bit);
        __m128i b = _mm_or_si128(_mm_loadu_si128((const __m128i *)(s + i + n - 1)), bit);
        unsigned m = (unsigned)_mm_movemask_epi8(_mm_and_si128(_mm_cmpeq_epi8(a, first), _mm_cmpeq_epi8(b, last)));
        for (; m; m &= m - 1) if (has_at(s + i + lowest_bit(m), needle, n)) return true;
    }
#endif
    for (; i < end; i++) if (has_at(s + i, needle, n)) return true;
    return false;
}

/* ---- the table of folders ------------------------------------------------------------------------------------------ */

static uint32_t slot_of(uint64_t id, uint32_t cap) { return (uint32_t)((id * 0x9E3779B97F4A7C15ull) >> 32) & (cap - 1); }

static uint32_t tree_find(const Tree *t, uint64_t id) {
    if (!t->map_cap) return NONE;
    for (uint32_t i = slot_of(id, t->map_cap); t->map[i] != NONE; i = (i + 1) & (t->map_cap - 1))
        if (t->dirs[t->map[i]].id == id) return t->map[i];
    return NONE;
}

static void map_put(Tree *t, uint32_t dir) {
    uint32_t i = slot_of(t->dirs[dir].id, t->map_cap);
    while (t->map[i] != NONE) i = (i + 1) & (t->map_cap - 1);
    t->map[i] = dir;
}

static bool map_size(Tree *t, uint32_t count) {
    uint32_t cap = t->map_cap ? t->map_cap : 1024;
    while (cap / 2 < count) cap *= 2;
    if (cap == t->map_cap) return true;
    uint32_t *map = malloc(sizeof *map * cap);
    if (!map) return false;
    memset(map, 0xFF, sizeof *map * cap);
    free(t->map);
    t->map = map;
    t->map_cap = cap;
    for (uint32_t i = 0; i < t->count; i++) map_put(t, i);
    return true;
}

static uint32_t tree_add(Tree *t, uint64_t id, uint32_t parent) {
    if (t->count == t->cap) {
        uint32_t cap = t->cap ? t->cap * 2 : 1024;
        Dir *dirs = realloc(t->dirs, sizeof *dirs * cap);
        if (!dirs) return NONE;
        t->dirs = dirs;
        t->cap = cap;
    }
    if (!map_size(t, t->count + 1)) return NONE;
    t->dirs[t->count] = (Dir){ .id = id, .parent = parent };
    map_put(t, t->count);
    return t->count++;
}

static void tree_free(Tree *t) {
    for (uint32_t i = 0; i < t->count; i++) if (t->dirs[i].flags & D_OWNED) free(t->dirs[i].block);
    free(t->dirs);
    free(t->map);
    free(t->base);
    *t = (Tree){ 0 };
}

/* ---- reading of folders --------------------------------------------------------------------------------------------- */

typedef struct Reader {
    Tree *t;
    PlatJournal *j;
    PlatLock lock;                       /* guards the tree and all below */
    PlatCond more;
    uint32_t *list;                      /* folders to read */
    uint32_t head, count, cap;
    int active, running;
    bool failed;                         /* out of memory */
    bool build;                          /* the first read of a drive: Settings shows its count */
    long revision;
    PlatEvent *done;
} Reader;

typedef struct Child { uint64_t id; uint32_t name; bool hidden; } Child;

typedef struct ReadBuf {
    void *raw;
    uint8_t *block;
    size_t size, cap;
    Child *kids;
    size_t kid_count, kid_cap;
} ReadBuf;

static bool list_add(Reader *r, uint32_t dir) {
    if (r->count == r->cap) {
        uint32_t cap = r->cap ? r->cap * 2 : 1024;
        uint32_t *list = realloc(r->list, sizeof *list * cap);
        if (!list) return false;
        r->list = list;
        r->cap = cap;
    }
    r->list[r->count++] = dir;
    return true;
}

static bool buf_name(ReadBuf *b, const PlatDirIdEntry *e) {
    if (b->size + 2 + 2 * 255 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 64 * 1024;
        uint8_t *block = realloc(b->block, cap);
        if (!block) return false;
        b->block = block;
        b->cap = cap;
    }
    bool dir = (e->attrs & PLAT_ATTR_DIRECTORY) != 0, wide = false;
    /* a cloud folder (OneDrive) is a reparse point, but not a link: read it */
    if (dir && !((e->attrs & PLAT_ATTR_REPARSE_POINT) && plat_reparse_is_name_surrogate(e->reparse_tag))) {
        if (b->kid_count == b->kid_cap) {
            size_t cap = b->kid_cap ? b->kid_cap * 2 : 256;
            Child *kids = realloc(b->kids, sizeof *kids * cap);
            if (!kids) return false;
            b->kids = kids;
            b->kid_cap = cap;
        }
        b->kids[b->kid_count++] = (Child){ e->id, (uint32_t)b->size, (e->attrs & PLAT_ATTR_HIDDEN) != 0 };
    }
    for (int i = 0; i < e->name_len; i++) wide |= e->name[i] >= 128;
    uint8_t *p = b->block + b->size;
    *p++ = (uint8_t)e->name_len;
    *p++ = (uint8_t)((dir ? E_DIR : 0) | (wide ? E_WIDE : 0));
    for (int i = 0; i < e->name_len; i++) {
        *p++ = (uint8_t)e->name[i];
        if (wide) *p++ = (uint8_t)(e->name[i] >> 8);
    }
    b->size = (size_t)(p - b->block);
    return true;
}

/* Reads one folder and puts its block and its subfolders into the tree. Without the lock. False: out of memory. */
static bool read_folder(Reader *r, uint32_t dir, uint64_t id, ReadBuf *b) {
    b->size = b->kid_count = 0;
    uint32_t items = 0, flags = 0;
    PlatFile *f = plat_journal_folder(r->j, id);
    uint32_t err = f ? 0 : plat_last_error();
    for (bool first = true; f; first = false) {
        if (!plat_dir_read_ids(f, b->raw, READ_BYTES, first)) {
            err = plat_last_error();
            if (err == PLAT_ERR_NO_MORE_FILES || (first && err == PLAT_ERR_FILE_NOT_FOUND)) err = 0;
            break;
        }
        size_t pos = 0;
        PlatDirIdEntry e;
        while (plat_dir_next_id(b->raw, &pos, &e)) {
            if (e.name_len < 1 || e.name_len > 255 || (e.name[0] == L'.' && (e.name_len == 1 || (e.name_len == 2 && e.name[1] == L'.')))) continue;
            if (b->size > UINT32_MAX - 1024 || !buf_name(b, &e)) { plat_file_close(f); return false; }
            items++;
        }
    }
    plat_file_close(f);
    for (size_t pos = 0; pos < b->size; pos += entry_bytes(b->block + pos)) if (b->block[pos + 1] & E_WIDE) { flags |= D_WIDE; break; }
    if (err) flags |= D_UNREAD | (err == PLAT_ERR_ACCESS_DENIED ? 0 : D_RETRY);
    uint8_t *block = b->size ? malloc(b->size) : NULL;
    if (b->size && !block) return false;
    if (block) memcpy(block, b->block, b->size);

    plat_lock(&r->lock);
    Tree *t = r->t;
    Dir *d = &t->dirs[dir];
    if (d->flags & D_OWNED) free(d->block);
    d->flags = (d->flags & (D_HIDDEN | D_ORPHAN | D_DEAD | D_DIRTY)) | flags | (block ? D_OWNED : 0);
    d->block = block;
    d->size = (uint32_t)b->size;
    d->items = items;
    bool ok = true;
    for (size_t i = 0; i < b->kid_count && ok; i++) {
        const Child *c = &b->kids[i];
        uint32_t k = tree_find(t, c->id);
        bool fresh = k == NONE || (t->dirs[k].flags & D_DEAD);
        if (k == NONE) k = tree_add(t, c->id, dir);
        if (k == NONE) { ok = false; break; }
        if (k == 0 || k == dir) continue;
        Dir *kid = &t->dirs[k];
        kid->parent = dir;
        kid->name = c->name;
        kid->flags = (kid->flags & ~(uint32_t)(D_DEAD | D_ORPHAN | D_HIDDEN)) | (c->hidden ? D_HIDDEN : 0);
        if (fresh && !(kid->flags & D_DIRTY)) {
            kid->flags |= D_DIRTY;           /* in the list one time only */
            ok = list_add(r, k);
        }
    }
    plat_unlock(&r->lock);
    if (r->build) plat_atomic_add(&N.read_names, (long)items);
    return ok;
}

static unsigned read_thread(void *arg) {
    Reader *r = arg;
    ReadBuf b = { .raw = malloc(READ_BYTES) };
    plat_lock(&r->lock);
    if (!b.raw) r->failed = true;
    while (!r->failed && N.revision == r->revision) {
        if (r->head == r->count) {
            if (!r->active) break;
            plat_cond_wait(&r->more, &r->lock, 100);
            continue;
        }
        uint32_t dir = r->list[r->head++];
        uint64_t id = r->t->dirs[dir].id;
        r->active++;
        plat_unlock(&r->lock);
        bool ok = read_folder(r, dir, id, &b);
        plat_lock(&r->lock);
        if (!ok) r->failed = true;
        r->active--;
        if (r->running > 1 && (!r->active || r->head < r->count)) plat_cond_wake_all(&r->more);
    }
    bool last = --r->running == 0;
    plat_unlock(&r->lock);
    plat_cond_wake_all(&r->more);
    free(b.raw);
    free(b.block);
    free(b.kids);
    if (last && r->done) plat_event_set(r->done);
    return 0;
}

static unsigned read_thread_low(void *arg) {
    plat_thread_priority(NULL, PLAT_PRIORITY_BELOW_NORMAL);
    return read_thread(arg);
}

/* Reads the folders in the list, and those that they add to it. Takes the list. */
static bool read_all(Reader *r, const wchar_t *root, bool low_priority) {
    PlatThread *threads[READ_THREADS];
    int want = 1, n = 0;
    if (low_priority || r->count > 4) {
        wchar_t volume[PLAT_PATH_MAX];
        bool seeks = plat_volume_root(root, volume, countof(volume)) && plat_copy_seeks(volume) == 1;
        want = seeks ? READ_THREADS_SEEK : READ_THREADS;
    }
    plat_lock_init(&r->lock);
    plat_cond_init(&r->more);
    r->revision = N.revision;
    if (want > 1 && (r->done = plat_event_new(true, false)) != NULL) {
        plat_lock(&r->lock);
        for (; n < want; n++) {
            threads[n] = plat_thread_start(low_priority ? read_thread_low : read_thread, r);
            if (!threads[n]) break;
            r->running++;
        }
        plat_unlock(&r->lock);
    }
    if (n) {
        while (!plat_wait(r->done, 500)) if (low_priority) tell();
        for (int i = 0; i < n; i++) { plat_thread_join(threads[i], PLAT_FOREVER); plat_thread_free(threads[i]); }
    } else {
        r->running = 1;
        read_thread(r);
    }
    if (r->done) plat_event_free(r->done);
    free(r->list);
    return !r->failed && N.revision == r->revision;
}

/* ---- changes -------------------------------------------------------------------------------------------------------- */

typedef struct Changes { Tree *t; Reader *r; uint32_t limit; bool failed, many; } Changes;

static bool changed(Changes *c, uint64_t id) {
    uint32_t dir = tree_find(c->t, id);
    if (dir == NONE || (c->t->dirs[dir].flags & (D_DEAD | D_DIRTY))) return true;
    if (c->r->count >= c->limit) { c->many = true; return false; }
    c->t->dirs[dir].flags |= D_DIRTY;
    if (!list_add(c->r, dir)) c->failed = true;
    return !c->failed;
}

static bool on_change(void *ctx, const PlatJournalChange *j) {
    Changes *c = ctx;
    if ((j->names || (j->is_dir && j->attrs)) && !changed(c, j->folder)) return false;
    return !(j->is_dir && j->access) || changed(c, j->id);
}

/* A folder below a dead one is dead. A chain that has no end (a folder moved while it was read) is dead too. */
static bool settle_dead(Tree *t) {
    uint8_t *known = calloc(t->count ? t->count : 1, 1);   /* 1: alive, 2: dead */
    if (!known) return false;
    known[0] = 1;
    for (uint32_t i = 1; i < t->count; i++) {
        uint32_t k = i, steps = 0;
        while (!known[k] && !(t->dirs[k].flags & D_DEAD) && steps++ < DEPTH_MAX) k = t->dirs[k].parent;
        uint8_t v = known[k] == 1 ? 1 : 2;
        for (k = i; !known[k] && steps-- > 0; k = t->dirs[k].parent) {
            known[k] = v;
            if (v == 2) t->dirs[k].flags |= D_DEAD;
        }
        if (!known[k] && (t->dirs[k].flags & D_DEAD)) known[k] = 2;
    }
    free(known);
    return true;
}

typedef enum Update { UPDATE_OK, UPDATE_MANY, UPDATE_LOST } Update;

/* Brings the tree up to date with the journal. On UPDATE_LOST the tree is of no use. */
static Update tree_update(Tree *t, PlatJournal *j, uint64_t journal, const wchar_t *root, uint32_t limit, bool low_priority) {
    Reader r = { .t = t, .j = j };
    Changes c = { .t = t, .r = &r, .limit = limit };
    int64_t at = t->at;
    PlatJournalResult got = plat_journal_read(j, journal, &at, on_change, &c);
    if (got != PLAT_JOURNAL_OK || c.failed) { free(r.list); return UPDATE_LOST; }
    if (c.many) {
        for (uint32_t i = 0; i < r.count; i++) t->dirs[r.list[i]].flags &= ~(uint32_t)D_DIRTY;
        free(r.list);
        return UPDATE_MANY;
    }
    for (uint32_t i = 0; i < t->count; i++) {
        Dir *d = &t->dirs[i];
        if ((d->flags & (D_RETRY | D_DIRTY | D_DEAD)) != D_RETRY) continue;
        d->flags |= D_DIRTY;
        if (!list_add(&r, i)) { free(r.list); return UPDATE_LOST; }
    }
    if (!r.count) { t->at = at; free(r.list); return UPDATE_OK; }
    for (uint32_t i = 1; i < t->count; i++)
        if (!(t->dirs[i].flags & D_DEAD) && (t->dirs[t->dirs[i].parent].flags & D_DIRTY)) t->dirs[i].flags |= D_ORPHAN;
    if (!read_all(&r, root, low_priority)) return UPDATE_LOST;
    bool gone = false;
    for (uint32_t i = 0; i < t->count; i++) {
        Dir *d = &t->dirs[i];
        if (d->flags & D_ORPHAN) { d->flags |= D_DEAD; gone = true; }
        d->flags &= ~(uint32_t)(D_ORPHAN | D_DIRTY);
    }
    if (gone && !settle_dead(t)) return UPDATE_LOST;
    t->at = at;
    return UPDATE_OK;
}

/* ---- the file --------------------------------------------------------------------------------------------------------- */

typedef struct Head {
    uint64_t magic, journal, root_id;
    int64_t at;
    uint64_t bytes;                      /* of all blocks */
    int64_t names;
    uint32_t serial, count;
} Head;
typedef struct DirRow { uint64_t id; uint32_t size, items, parent, name, flags, zero; } DirRow;

static uint64_t mix(uint64_t h, const uint8_t *p, size_t n) {
    uint64_t v;
    for (; n >= 8; p += 8, n -= 8) { memcpy(&v, p, 8); h = (h ^ v) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    for (v = n; n; n--) v = v << 8 | *p++;
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ h >> 32;
}

typedef struct Out { PlatFile *f; uint8_t *buf; size_t n; uint64_t hash; bool ok; } Out;

static void out_flush(Out *o) {
    if (o->ok && o->n) {
        o->hash = mix(o->hash, o->buf, o->n);
        o->ok = plat_file_write_all(o->f, o->buf, o->n);
    }
    o->n = 0;
}

static void out_put(Out *o, const void *data, size_t n) {
    const uint8_t *p = data;
    while (n) {
        size_t k = CHUNK - o->n < n ? CHUNK - o->n : n;
        memcpy(o->buf + o->n, p, k);
        o->n += k, p += k, n -= k;
        if (o->n == CHUNK) out_flush(o);
    }
}

static bool vol_path(const Vol *v, wchar_t *out, const wchar_t *ending) {
    wchar_t plain[PATH_CAP], name[80];
    if (swprintf(name, countof(name), L"%ls%ls", v->file, ending) < 0) return false;
    if (!N.folder || !path_join(plain, countof(plain), N.folder, name)) return false;
    path_for_api(out, PATH_CAP, plain);
    return true;
}

/* Writes the tree without its dead folders. The old file stays when something fails. */
static bool vol_save(Vol *v, const Tree *t, Head h) {
    wchar_t path[PATH_CAP], temp[PATH_CAP], ending[32];
    swprintf(ending, countof(ending), L".%lu.tmp", (unsigned long)plat_process_id());
    if (!vol_path(v, path, L".idx") || !vol_path(v, temp, ending)) return false;
    uint32_t *now = malloc(sizeof *now * (t->count ? t->count : 1));
    Out o = { .buf = malloc(CHUNK), .ok = true };
    h.magic = MAGIC;
    h.at = t->at;
    h.bytes = h.count = 0;
    h.names = 0;
    for (uint32_t i = 0; now && i < t->count; i++) {
        const Dir *d = &t->dirs[i];
        now[i] = d->flags & D_DEAD ? NONE : h.count++;
        if (now[i] != NONE) { h.bytes += d->size; h.names += d->items; }
    }
    if (now && o.buf) o.f = plat_file_open(temp, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS | PLAT_OPEN_SEQUENTIAL);
    bool ok = o.f != NULL;
    if (ok) {
        out_put(&o, &h, sizeof h);
        for (uint32_t i = 0; i < t->count; i++) {
            const Dir *d = &t->dirs[i];
            if (now[i] == NONE) continue;
            DirRow row = { d->id, d->size, d->items, now[d->parent], d->name, d->flags & D_SAVED, 0 };
            out_put(&o, &row, sizeof row);
        }
        for (uint32_t i = 0; i < t->count; i++) if (now[i] != NONE && t->dirs[i].size) out_put(&o, t->dirs[i].block, t->dirs[i].size);
        out_flush(&o);
        ok = o.ok && plat_file_write_all(o.f, &o.hash, sizeof o.hash);
        plat_file_close(o.f);
        /* no flush to the disk: after a power cut the checksum of a half file is wrong, and the drive is read again */
        ok = ok && N.on && plat_move(temp, path, PLAT_MOVE_REPLACE);
        if (!ok) plat_delete_file(temp);
    }
    free(now);
    free(o.buf);
    if (ok) { v->saved_at = t->at; v->names = h.names; }
    return ok;
}

/* The head of the file, when it belongs to this drive as it is now. */
static bool vol_head(const Vol *v, const PlatJournalInfo *info, Head *h) {
    wchar_t path[PATH_CAP];
    if (!vol_path(v, path, L".idx")) return false;
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return false;
    bool ok = plat_file_read_all(f, h, sizeof *h) && h->magic == MAGIC && h->journal == info->journal && h->root_id == info->root &&
              h->serial == info->volume && h->at >= info->first && h->at <= info->next && h->count > 0;
    plat_file_close(f);
    return ok;
}

/* Every place in the file is checked, because the search trusts the tree. */
static bool tree_check(const Tree *t) {
    for (uint32_t i = 0; i < t->count; i++) {
        const Dir *d = &t->dirs[i];
        uint32_t pos = 0, items = 0;
        while (pos < d->size) {
            if (d->size - pos < 2 || entry_bytes(d->block + pos) > d->size - pos) return false;
            pos += entry_bytes(d->block + pos);
            items++;
        }
        if (items != d->items) return false;
        if (!i) continue;
        if (d->parent >= t->count) return false;
        const Dir *p = &t->dirs[d->parent];
        if (p->size < 2 || d->name > p->size - 2 || entry_bytes(p->block + d->name) > p->size - d->name) return false;
    }
    return true;
}

static bool vol_load(const Vol *v, const PlatJournalInfo *info, Tree *t) {
    wchar_t path[PATH_CAP];
    *t = (Tree){ 0 };
    if (!vol_path(v, path, L".idx")) return false;
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL | PLAT_OPEN_SEQUENTIAL);
    uint64_t size = 0, hash;
    bool ok = f && plat_file_size(f, &size) && size > sizeof(Head) + sizeof hash && size < FILE_MAX_BYTES && size <= SIZE_MAX;
    if (ok) ok = (t->base = malloc((size_t)size)) != NULL && plat_file_read_all(f, t->base, (size_t)size);
    plat_file_close(f);
    if (ok) {
        size_t body = (size_t)size - sizeof hash;
        uint64_t sum = 0;
        for (size_t at = 0; at < body; at += CHUNK) sum = mix(sum, t->base + at, body - at < CHUNK ? body - at : CHUNK);
        memcpy(&hash, t->base + body, sizeof hash);
        Head h;
        memcpy(&h, t->base, sizeof h);
        ok = sum == hash && h.magic == MAGIC && h.journal == info->journal && h.root_id == info->root && h.serial == info->volume &&
             h.count > 0 && h.bytes <= body && sizeof h + (uint64_t)h.count * sizeof(DirRow) + h.bytes == body;
        if (ok) ok = (t->dirs = malloc(sizeof *t->dirs * ((size_t)h.count + 1024))) != NULL;
        size_t block = sizeof h + (size_t)h.count * sizeof(DirRow);
        t->cap = ok ? h.count + 1024 : 0;
        for (uint32_t i = 0; ok && i < h.count; i++) {
            DirRow row;
            memcpy(&row, t->base + sizeof h + (size_t)i * sizeof row, sizeof row);
            if (row.size > body - block) { ok = false; break; }
            t->dirs[i] = (Dir){ row.id, t->base + block, row.size, row.items, row.parent, row.name, row.flags & D_SAVED };
            block += row.size;
            t->count = i + 1;
        }
        t->at = h.at;
        ok = ok && tree_check(t) && map_size(t, t->count);
    }
    if (!ok) tree_free(t);
    return ok;
}

/* ---- searches ----------------------------------------------------------------------------------------------------------- */

typedef struct Finder {
    const Tree *t;
    const Query *q;
    const uint8_t *scope;                /* 1: below the root of the search */
    uint32_t top;
    char needle[256];
    int needle_len;
    bool path;
    PlatAtomic next, failed, *stop;
} Finder;

typedef struct Found { Finder *f; PlatThread *thread; uint32_t *dirs; uint32_t count, cap; } Found;

/* The path of a folder below top, at the end of buf. Returns its first letter, or NULL when it is too long. */
static wchar_t *rel_path(const Tree *t, uint32_t dir, uint32_t top, wchar_t *buf, int cap) {
    int at = cap - 1;
    buf[at] = 0;
    for (uint32_t d = dir; d != top; d = t->dirs[d].parent) {
        wchar_t name[256];
        int n = entry_name(t->dirs[t->dirs[d].parent].block + t->dirs[d].name, name);
        if (at < n + 1) return NULL;
        if (d != dir) buf[--at] = PLAT_SEP;
        at -= n;
        memcpy(buf + at, name, sizeof *buf * (size_t)n);
    }
    return buf + at;
}

static bool dir_has(const Finder *f, uint32_t dir, Query *q, wchar_t *rel) {
    const Dir *d = &f->t->dirs[dir];
    if (f->needle_len && !(d->flags & D_WIDE) && !has_text(d->block, d->size, f->needle, f->needle_len)) return false;
    int base = 0;
    if (f->path) {
        wchar_t *p = rel_path(f->t, dir, f->top, rel, PATH_CAP);
        if (!p) return false;
        base = (int)wcslen(p);
        memmove(rel, p, sizeof *rel * (size_t)base);
        if (base) rel[base++] = PLAT_SEP;
    }
    wchar_t name[256];
    for (uint32_t pos = 0; pos < d->size; pos += entry_bytes(d->block + pos)) {
        const uint8_t *e = d->block + pos;
        QueryItem it = { .name = name, .name_len = entry_name(e, name), .rel = name,
                         .attrs = e[1] & E_DIR ? PLAT_ATTR_DIRECTORY : PLAT_ATTR_NORMAL };
        it.rel_len = it.name_len;
        if (f->path) {
            if (base + it.name_len >= PATH_CAP) continue;
            memcpy(rel + base, name, sizeof *rel * (size_t)(it.name_len + 1));
            it.rel = rel;
            it.rel_len = base + it.name_len;
        }
        if (query_name_candidate(q, &it)) return true;
    }
    return false;
}

static unsigned find_thread(void *arg) {
    Found *me = arg;
    Finder *f = me->f;
    enum { STEP = 2048 };
    Query *q = query_share(f->q);
    wchar_t *rel = f->path ? malloc(sizeof *rel * PATH_CAP) : NULL;
    if (!q || (f->path && !rel)) plat_atomic_set(&f->failed, 1);
    while (!f->failed && !*f->stop) {
        uint32_t from = (uint32_t)plat_atomic_add(&f->next, STEP) - STEP;
        if (from >= f->t->count) break;
        uint32_t end = f->t->count - from < STEP ? f->t->count : from + STEP;
        for (uint32_t i = from; i < end; i++) {
            if (f->scope[i] != 1 || !dir_has(f, i, q, rel)) continue;
            if (me->count == me->cap) {
                uint32_t cap = me->cap ? me->cap * 2 : 256;
                uint32_t *dirs = realloc(me->dirs, sizeof *dirs * cap);
                if (!dirs) { plat_atomic_set(&f->failed, 1); break; }
                me->dirs = dirs;
                me->cap = cap;
            }
            me->dirs[me->count++] = i;
        }
    }
    free(q);
    free(rel);
    return 0;
}

/* The folder at path on this drive, or NONE. */
static uint32_t dir_at(const Vol *v, const wchar_t *path) {
    wchar_t *api = malloc(sizeof *api * PATH_CAP);
    if (!api) return NONE;
    path_for_api(api, PATH_CAP, path);
    PlatFile *f = plat_file_open(api, PLAT_OPEN_ATTRS | PLAT_OPEN_DIR | PLAT_SHARE_ALL);
    free(api);
    PlatFileIndex id = { 0 };
    bool ok = f && plat_file_index(f, &id) && id.volume == v->serial;
    plat_file_close(f);
    uint32_t dir = ok ? tree_find(&v->tree, id.index) : NONE;
    return dir == NONE || (v->tree.dirs[dir].flags & D_DEAD) ? NONE : dir;
}

static int by_place(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static bool vol_find(Vol *v, uint32_t top, const Query *q, bool hidden, wchar_t *const *skip, int skip_count, PlatAtomic *stop,
                     NameIndexFolders *out) {
    Tree *t = &v->tree;
    uint8_t *scope = calloc(t->count, 1);       /* 1: in, 2: out */
    wchar_t *buf = malloc(sizeof *buf * PATH_CAP);
    if (!scope || !buf) { free(scope); free(buf); return false; }
    scope[0] = 2;
    for (int i = 0; i < skip_count; i++) {
        if (!skip[i][0] || plat_path_ncmp(skip[i], v->root, 1) != 0) continue;
        uint32_t d = dir_at(v, skip[i]);
        if (d != NONE) scope[d] = 2;
    }
    scope[top] = 1;
    uint32_t in = 0;
    for (uint32_t i = 0; i < t->count; i++) {
        uint32_t k = i, steps = 0;
        while (!scope[k] && !(t->dirs[k].flags & (uint32_t)(D_DEAD | (hidden ? 0 : D_HIDDEN))) && steps++ < DEPTH_MAX) k = t->dirs[k].parent;
        uint8_t is = scope[k] == 1 ? 1 : 2;
        for (k = i; !scope[k]; k = t->dirs[k].parent) { scope[k] = is; if (!steps--) break; }
        if (scope[i] == 1) { in++; if (i != top && (t->dirs[i].flags & D_UNREAD)) out->unread++; }
    }
    Finder f = { .t = t, .q = q, .scope = scope, .top = top, .path = query_needs_path(q), .stop = stop };
    f.needle_len = query_needle(q, f.needle, sizeof f.needle);
    Found found[FIND_THREADS] = { 0 };
    int want = in < 4000 ? 1 : plat_cpu_count();
    if (want > FIND_THREADS) want = FIND_THREADS;
    for (int i = 0; i < want; i++) found[i].f = &f;
    for (int i = 1; i < want; i++) found[i].thread = plat_thread_start(find_thread, &found[i]);
    find_thread(&found[0]);
    uint32_t total = 0;
    for (int i = 0; i < want; i++) {
        if (found[i].thread) { plat_thread_join(found[i].thread, PLAT_FOREVER); plat_thread_free(found[i].thread); }
        total += found[i].count;
    }
    /* most folders have a match: the walk does the same work and shows its first results sooner */
    bool ok = !f.failed && !*stop && (total < 2000 || total < in / 2);
    uint32_t *all = ok ? malloc(sizeof *all * (total + 1)) : NULL;
    ok = ok && all && (out->rel = calloc((size_t)total + 1, sizeof *out->rel)) != NULL;
    uint32_t n = 0;
    for (int i = 0; i < want; i++) {
        if (ok && found[i].count) { memcpy(all + n, found[i].dirs, sizeof *all * found[i].count); n += found[i].count; }
        free(found[i].dirs);
    }
    if (ok) qsort(all, n, sizeof *all, by_place);   /* about the order of the walk: the folders near the root first */
    for (uint32_t i = 0; ok && i < n; i++) {
        const wchar_t *p = rel_path(t, all[i], top, buf, PATH_CAP);
        if (!p) { out->unread++; continue; }
        ok = (out->rel[out->count] = w_dup(p)) != NULL;
        if (ok) out->count++;
    }
    free(all);
    free(scope);
    free(buf);
    return ok;
}

static bool below(const wchar_t *path, const wchar_t *root) {
    int n = (int)wcslen(root);
    while (n && root[n - 1] == PLAT_SEP) n--;
    return (int)wcslen(path) >= n && plat_path_ncmp(path, root, (size_t)n) == 0 && (!path[n] || path[n] == PLAT_SEP);
}

void nameindex_folders_free(NameIndexFolders *f) {
    for (int i = 0; i < f->count; i++) free(f->rel[i]);
    free(f->rel);
    *f = (NameIndexFolders){ 0 };
}

static void vol_drop(Vol *v, VolState state) {
    tree_free(&v->tree);
    v->loaded = false;
    v->state = state;
}

bool nameindex_find(const wchar_t *root, const Query *q, bool hidden, wchar_t *const *skip, int skip_count, PlatAtomic *stop,
                    NameIndexFolders *out) {
    *out = (NameIndexFolders){ 0 };
    if (!N.on || !query_names(q)) return false;
    Vol *v = NULL;
    for (int i = 0; i < N.vol_count && !v; i++) if (below(root, N.vols[i].root)) v = &N.vols[i];
    if (!v) return false;
    /* the worker can hold it for a time, for example after a day without Conqueror: walk then */
    for (int i = 0; !plat_trylock(&v->lock); i++) {
        if (*stop || i >= 60) return false;
        plat_sleep(5);
    }
    PlatJournalInfo info = { 0 };
    PlatJournal *j = v->state == VOL_READY ? plat_journal_open(v->root, &info) : NULL;
    bool ok = j && info.journal == v->journal && info.root == v->root_id && info.volume == v->serial, kick = j && !ok;
    if (kick) vol_drop(v, VOL_NONE);
    if (ok && !v->loaded) {
        v->loaded = ok = vol_load(v, &info, &v->tree);
        if (!ok) { vol_drop(v, VOL_NONE); kick = true; }
    }
    if (ok) {
        v->used = plat_ticks_ms();
        Update u = tree_update(&v->tree, j, v->journal, v->root, SEARCH_FOLDERS, false);
        ok = u == UPDATE_OK;
        if (u == UPDATE_MANY) v->behind = kick = true;
        if (u == UPDATE_LOST) { vol_drop(v, VOL_NONE); kick = true; }
    }
    plat_journal_close(j);
    if (ok) {
        uint32_t top = dir_at(v, root);
        ok = top != NONE && vol_find(v, top, q, hidden, skip, skip_count, stop, out);
    }
    plat_unlock(&v->lock);
    if (!ok) nameindex_folders_free(out);
    if (kick) plat_event_set(N.wake);
    return ok;
}

/* ---- the worker ------------------------------------------------------------------------------------------------------------ */

static void vol_build(Vol *v) {
    PlatJournalInfo info = { 0 };
    PlatJournal *j = plat_journal_open(v->root, &info);
    if (!j) return;
    plat_atomic_set(&N.read_names, 0);
    plat_atomic_set(&N.reading, v->root[0]);
    tell();
    Tree t = { .at = info.next };        /* changes during the read come from the journal after it */
    Reader r = { .t = &t, .j = j, .build = true };
    uint32_t root = tree_add(&t, info.root, 0);
    bool ok = root == 0 && list_add(&r, root);
    if (ok) t.dirs[0].flags = D_DIRTY;
    if (ok) ok = read_all(&r, v->root, true);
    else free(r.list);
    for (uint32_t i = 0; i < t.count; i++) t.dirs[i].flags &= ~(uint32_t)D_DIRTY;
    if (ok) ok = !(t.dirs[0].flags & D_UNREAD) && tree_update(&t, j, info.journal, v->root, NONE, true) == UPDATE_OK;
    plat_journal_close(j);
    plat_lock(&v->lock);
    if (ok) {
        Head h = { .journal = info.journal, .root_id = info.root, .serial = info.volume };
        vol_drop(v, VOL_NONE);
        v->journal = info.journal;
        v->root_id = info.root;
        v->serial = info.volume;
        /* without a file (a full disk) it works until it leaves the memory */
        vol_save(v, &t, h);
        v->tree = t;
        v->loaded = true;
        v->behind = false;
        v->state = VOL_READY;
        v->used = plat_ticks_ms();
    } else {
        tree_free(&t);
    }
    plat_unlock(&v->lock);
    plat_atomic_set(&N.reading, 0);
    plat_atomic_set(&N.read_names, 0);
    tell();
}

/* Looks at the head of the saved index, one time. True when the drive has no usable index. */
static bool vol_look(Vol *v) {
    PlatJournalInfo info = { 0 };
    Head h;
    plat_lock(&v->lock);
    PlatJournal *j = v->state == VOL_NEW ? plat_journal_open(v->root, &info) : NULL;
    if (j && vol_head(v, &info, &h)) {
        v->journal = h.journal;
        v->root_id = h.root_id;
        v->serial = h.serial;
        v->saved_at = h.at;
        v->names = h.names;
        v->state = VOL_READY;
    } else if (j) {
        v->state = VOL_NONE;
    }
    bool none = v->state == VOL_NONE;
    plat_unlock(&v->lock);
    plat_journal_close(j);
    return none;
}

/* Loads the index when it is too old, reads what changed and saves it. The lock is held. */
static void vol_refresh(Vol *v) {
    if (v->state != VOL_READY) return;
    PlatJournalInfo info = { 0 };
    PlatJournal *j = plat_journal_open(v->root, &info);
    if (!j) return;                      /* the drive is away: its index stays */
    if (v->behind || info.next - v->saved_at > SAVE_LAG || info.journal != v->journal) {
        bool ok = info.journal == v->journal && info.root == v->root_id && info.volume == v->serial;
        if (ok && !v->loaded) v->loaded = ok = vol_load(v, &info, &v->tree);
        if (ok) ok = tree_update(&v->tree, j, v->journal, v->root, NONE, true) == UPDATE_OK;
        if (ok) vol_save(v, &v->tree, (Head){ .journal = v->journal, .root_id = v->root_id, .serial = v->serial });
        else if (!N.quit) vol_drop(v, N.on ? VOL_NONE : VOL_NEW);
        v->behind = false;
    }
    plat_journal_close(j);
}

static void files_remove(void) {
    for (int i = 0; i < N.vol_count; i++) {
        Vol *v = &N.vols[i];
        wchar_t path[PATH_CAP];
        plat_lock(&v->lock);
        vol_drop(v, VOL_NEW);
        v->names = v->saved_at = 0;
        if (vol_path(v, path, L".idx")) plat_delete_file(path);
        plat_unlock(&v->lock);
    }
    /* the files of drives that are not connected now, and those that a killed process did not complete */
    wchar_t plain[PATH_CAP], folder[PATH_CAP];
    path_for_api(folder, countof(folder), N.folder);
    PlatDir *d = plat_dir_open(folder, 0);
    PlatDirEntry e;
    while (d && plat_dir_next(d, &e))
        if (!wcsncmp(e.name, L"names-", 6) && path_join(plain, countof(plain), folder, e.name)) plat_delete_file(plain);
    if (d) plat_dir_close(d);
}

static void vols_find(void) {
    wchar_t top[4] = L"A:\\";
    int n = N.root_count ? N.root_count : 26;
    for (int i = 0; i < n && N.vol_count < VOLS_MAX && !N.quit; i++) {
        const wchar_t *root = N.root_count ? N.roots[i] : top;
        if (!N.root_count) top[0] = (wchar_t)(L'A' + i);
        bool known = false;
        for (int k = 0; k < N.vol_count; k++) known |= plat_path_equal(N.vols[k].root, -1, root, -1);
        PlatJournalInfo info;
        PlatJournal *j = known ? NULL : plat_journal_open(root, &info);
        plat_journal_close(j);
        if (!j) continue;
        Vol *v = &N.vols[N.vol_count];
        plat_lock_init(&v->lock);
        v->root = w_dup(root);
        if (!v->root) return;
        uint64_t h = 1469598103934665603ull;
        for (const wchar_t *p = root; *p; p++) h = (h ^ (uint64_t)*p) * 1099511628211ull;
        swprintf(v->file, countof(v->file), L"names-%016llx", (unsigned long long)h);
        plat_atomic_inc(&N.vol_count);   /* from here on the searches see it */
    }
}

static unsigned work(void *arg) {
    (void)arg;
    plat_thread_priority(NULL, PLAT_PRIORITY_BELOW_NORMAL);
    uint32_t quiet = plat_quiet_errors_begin();
    bool first = true;
    while (!N.quit) {
        uint32_t wait = CHECK_MS;
        vols_find();
        if (!N.on) {
            files_remove();
            wait = PLAT_FOREVER;
        } else {
            wchar_t folder[PATH_CAP];
            path_for_api(folder, countof(folder), N.folder);
            plat_make_dirs(folder);
            bool again = plat_atomic_set(&N.rebuild, 0) != 0, none = again;
            for (int i = 0; i < N.vol_count && !N.quit; i++) none |= vol_look(&N.vols[i]);
            bool start = first && !none;
            first = false;
            if (start && plat_wait(N.wake, 5000)) continue;   /* the start of the app comes first. A signal: look at all again */
            for (int i = 0; i < N.vol_count && N.on && !N.quit; i++) {
                Vol *v = &N.vols[i];
                plat_lock(&v->lock);
                if (again) vol_drop(v, VOL_NONE);
                vol_refresh(v);
                bool build = v->state == VOL_NONE && N.on && !N.quit;
                plat_unlock(&v->lock);
                if (build) vol_build(v);
                plat_lock(&v->lock);
                if (v->loaded) {
                    uint64_t idle = plat_ticks_ms() - v->used;
                    if (idle >= IDLE_MS) { tree_free(&v->tree); v->loaded = false; }
                    else if (IDLE_MS - idle + 100 < wait) wait = (uint32_t)(IDLE_MS - idle + 100);
                }
                plat_unlock(&v->lock);
            }
            tell();
        }
        if (!N.quit) plat_wait(N.wake, wait);
    }
    plat_quiet_errors_end(quiet);
    return 0;
}

void nameindex_start(const wchar_t *folder, const wchar_t *const *roots, int count, void (*wake)(void)) {
    if (N.folder) return;
    N.folder = w_dup(folder);
    N.wake_ui = wake;
    N.roots = count ? calloc((size_t)count, sizeof *N.roots) : NULL;
    for (int i = 0; N.roots && i < count; i++) if ((N.roots[N.root_count] = w_dup(roots[i])) != NULL) N.root_count++;
    N.wake = plat_event_new(false, false);
}

void nameindex_enable(bool on) {
    plat_lock(&N.lock);
    if (N.folder && N.wake && on != (N.on != 0)) {
        plat_atomic_set(&N.on, on);
        plat_atomic_inc(&N.revision);
        if (N.worker) plat_event_set(N.wake);
        else N.worker = plat_thread_start(work, NULL);     /* without a signal, which would end its first wait */
    }
    plat_unlock(&N.lock);
}

void nameindex_rebuild(void) {
    if (!N.on) return;
    plat_atomic_set(&N.rebuild, 1);
    plat_atomic_inc(&N.revision);
    plat_event_set(N.wake);
}

void nameindex_stop(void) {
    plat_atomic_set(&N.quit, 1);
    plat_atomic_inc(&N.revision);
    if (N.wake) plat_event_set(N.wake);
    if (N.worker) { plat_thread_join(N.worker, 2000); plat_thread_free(N.worker); N.worker = NULL; }
    /* The saved indexes can be older than the drives: the journal has the rest at the next start. A drive that does not
     * answer can keep the worker, so nothing is freed. */
}

bool nameindex_available(void) { return PLAT_ROOT_LEN > 1; }

NameIndexState nameindex_state(void) {
    NameIndexState s = { .on = N.on != 0, .drives = (int)N.vol_count, .reading = (wchar_t)N.reading, .names = N.read_names };
    for (int i = 0; i < s.drives; i++) {
        if (N.vols[i].state != VOL_READY) continue;   /* only for the eye: no lock, because the worker can hold it for long */
        s.ready++;
        s.names += N.vols[i].names;
    }
    return s;
}
