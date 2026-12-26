/* fastcopy.c: the fast copy engine (fastcopy.h).
 *
 * 1. The scan makes one list of all files and folders. A folder comes before its contents, and the files of one folder come
 *    together. An item that the shell engine must do leaves the list again, before the first write.
 *    Then the entries of each item get an order: its folders first, and then one file from each folder in turn (put_in_order).
 *    Threads that make files in the same folder wait for each other, because NTFS locks the folder.
 * 2. Each thread takes the next entry. The thread that finds a folder makes it with the lock held, so a folder is always there
 *    before its files. A large file waits while a different large file is on its way, and the thread takes a small one. */
#include <stdlib.h>
#include <string.h>
#include "fastcopy.h"
#include "util.h"
#include "plat/plat_copy.h"
#include "plat/plat_instant.h"

#define NONE 0xFFFFFFFFu
#define PATH_CAP 32768

typedef struct Entry {
    uint64_t size;
    uint32_t parent;             /* its folder in the list. NONE: it is the item itself */
    uint32_t name;               /* in the pool. Not for the item itself */
    uint32_t attrs;
    uint32_t next;               /* the next large file that waits */
    int item;
    bool lost;                   /* a folder that is not there, so its contents cannot go */
} Entry;

typedef struct Item { uint32_t open; bool made, left, second; } Item;   /* open: entries without a result. second: see same_names */

typedef struct Run {
    FastItem *items;
    Item *it;
    const FastHost *host;
    Entry *e;
    uint32_t count, cap;
    wchar_t *pool;
    uint32_t used, pool_cap;
    wchar_t *path, *api;         /* for the scan, and for the folders with the lock held */
    /* with the lock held */
    PlatLock lock;
    uint32_t *order;             /* the entries in the order of the work. NULL: as in the list */
    uint32_t at, later, later_end;
    bool large;                  /* a large file is on its way */
    uint64_t work, work_total, item_work;
    PlatAtomic lane;
    PlatCopyNotes *notes;
} Run;

/* row: where the window shows the file, or -1. The last row is for the large file, because there is only one at a time. */
typedef struct Lane { int row; Run *r; int id; uint32_t e; uint64_t done; wchar_t *from, *to, *raw; } Lane;

int fastcopy_lanes(int from_seeks, int to_seeks) {
    /* Files that are next to each other on a hard disk must be read in their order. A write to one goes through the cache of
     * Windows, so there more threads help. Section 1 of the plan has the measurements. */
    return from_seeks != 0 || to_seeks < 0 ? 1 : to_seeks ? FASTCOPY_LANES : FASTCOPY_THREADS;
}

void fastcopy_rows(FastFile rows[FASTCOPY_LANES], const FastFile now[FASTCOPY_LANES]) {
    FastFile next[FASTCOPY_LANES] = { 0 };
    bool has_row[FASTCOPY_LANES] = { 0 };
    for (int r = 0; r < FASTCOPY_LANES; r++)
        for (int i = 0; rows[r].busy && !next[r].busy && i < FASTCOPY_LANES; i++)
            if (now[i].busy && !has_row[i] && now[i].size == rows[r].size && !wcscmp(now[i].name, rows[r].name)) { next[r] = now[i]; has_row[i] = true; }
    for (int i = 0, r = 0; i < FASTCOPY_LANES; i++) {
        if (!now[i].busy || has_row[i]) continue;
        while (next[r].busy) r++;
        next[r] = now[i];
    }
    memcpy(rows, next, sizeof next);
}

void fastcopy_stats(FastStats *s, FastFigures *out) {
    plat_lock(&s->lock);
    *out = s->f;
    plat_unlock(&s->lock);
}

static bool stopped(const Run *r) { return plat_atomic_get(r->host->cancel) != 0; }

/* ---- the list --------------------------------------------------------------------------------------------------- */

static bool grow(void **p, uint32_t need, uint32_t *cap, size_t size) {
    if (need <= *cap) return true;
    uint32_t c = *cap ? *cap : 256;
    while (c < need) { if (c > 0x7FFFFFFFu) return false; c *= 2; }
    void *q = realloc(*p, (size_t)c * size);
    if (!q) return false;
    *p = q;
    *cap = c;
    return true;
}

static bool add(Run *r, int item, uint32_t parent, const wchar_t *name, uint32_t attrs, uint64_t size) {
    uint32_t n = name ? (uint32_t)wcslen(name) + 1 : 0;
    if (!grow((void **)&r->e, r->count + 1, &r->cap, sizeof *r->e) || !grow((void **)&r->pool, r->used + n, &r->pool_cap, sizeof *r->pool))
        return false;
    if (n) wmemcpy(r->pool + r->used, name, n);
    r->e[r->count++] = (Entry){ .size = attrs & PLAT_ATTR_DIRECTORY ? 0 : size, .parent = parent, .name = r->used, .attrs = attrs,
                                .next = NONE, .item = item };
    r->used += n;
    return true;
}

/* The full path of an entry, in the source or in the target. */
static bool path_of(const Run *r, uint32_t e, bool to, wchar_t *out) {
    const FastItem *f = &r->items[r->e[e].item];
    const wchar_t *base = to ? f->to : f->from;
    size_t b = wcslen(base), n = b;
    for (uint32_t k = e; r->e[k].parent != NONE; k = r->e[k].parent) n += 1 + wcslen(r->pool + r->e[k].name);
    if (n + 8 >= PATH_CAP) return false;                           /* 8: the "\\?\UNC\" that path_for_api can add */
    out[n] = 0;
    for (uint32_t k = e; r->e[k].parent != NONE; k = r->e[k].parent) {
        const wchar_t *name = r->pool + r->e[k].name;
        size_t len = wcslen(name);
        wmemcpy(out + n - len, name, len);
        n -= len + 1;
        out[n] = PLAT_SEP;
    }
    wmemcpy(out, base, b);
    return true;
}

/* ---- the scan --------------------------------------------------------------------------------------------------- */

/* A link, an encrypted file, or a file whose bytes are not on this disk. */
static bool special(uint32_t attrs) {
    return (attrs & (PLAT_ATTR_REPARSE_POINT | PLAT_ATTR_ENCRYPTED | PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN |
                     PLAT_ATTR_RECALL_ON_DATA_ACCESS)) != 0;
}

/* Windows copies "page_files" together with "page.htm". Only the shell knows this pair. */
static bool web_page(const wchar_t *path) {
    static const wchar_t *const ext[] = { L".htm", L".html", L".mht", L".mhtml" };
    const wchar_t *dot = wcsrchr(path_leaf(path), L'.');
    for (int i = 0; dot && i < countof(ext); i++)
        if (!_wcsicmp(dot, ext[i])) return true;
    return false;
}

static bool scan_folder(Run *r, uint32_t e) {
    int item = r->e[e].item;
    if (!path_of(r, e, false, r->path) || plat_instant_covers(r->path)) return false;
    path_for_api(r->api, PATH_CAP, r->path);
    PlatDir *d = plat_dir_open(r->api, PLAT_DIR_LARGE_FETCH);
    if (!d) return false;
    PlatDirEntry x;
    bool ok = true, end = false;
    while (ok && !(end = !plat_dir_next(d, &x))) {
        if (!wcscmp(x.name, L".") || !wcscmp(x.name, L"..")) continue;
        ok = !stopped(r) && !special(x.attrs) && add(r, item, e, x.name, x.attrs, x.size);
    }
    if (end) ok = plat_last_error() == PLAT_ERR_NO_MORE_FILES;
    plat_dir_close(d);
    return ok;
}

/* Puts the item with all its contents in the list. false: the list is as before, and the shell engine does the item. */
static bool scan_item(Run *r, int i) {
    uint32_t first = r->count, used = r->used;
    PlatStat st = { 0 };
    path_for_api(r->api, PATH_CAP, r->items[i].to);
    bool ok = plat_attrs(r->api) == PLAT_ATTR_INVALID;             /* the name is free */
    path_for_api(r->api, PATH_CAP, r->items[i].from);
    ok = ok && plat_stat(r->api, &st) && !special(st.attrs) && ((st.attrs & PLAT_ATTR_DIRECTORY) || !web_page(r->items[i].from)) &&
         add(r, i, NONE, NULL, st.attrs, st.size);
    for (uint32_t k = first; ok && k < r->count; k++)              /* the list grows here: folder after folder */
        if (r->e[k].attrs & PLAT_ATTR_DIRECTORY) ok = scan_folder(r, k);
    if (!ok) { r->count = first; r->used = used; return false; }
    r->it[i].open = r->count - first;
    r->items[i].folder = (st.attrs & PLAT_ATTR_DIRECTORY) != 0;
    return true;
}

static int by_target(const void *a, const void *b) {
    const FastItem *x = *(const FastItem *const *)a, *y = *(const FastItem *const *)b;
    int c = plat_path_cmp(x->to, y->to);
    return c ? c : (x > y) - (x < y);
}

/* Two items can have one target name (search results). The first one must get it, and threads have no order, so the others are
 * for the shell engine. false: no memory. */
static bool same_names(Run *r, int n) {
    const FastItem **s = malloc((size_t)n * sizeof *s);
    if (!s) return false;
    for (int i = 0; i < n; i++) s[i] = &r->items[i];
    qsort(s, (size_t)n, sizeof *s, by_target);
    for (int i = 1; i < n; i++) if (!plat_path_cmp(s[i]->to, s[i - 1]->to)) r->it[s[i] - r->items].second = true;
    free(s);
    return true;
}

/* The disk of a path. The items of a job mostly come from one folder, so the last answer stays. */
typedef struct Disk { wchar_t *dir; size_t len; bool local, target; int seeks; } Disk;
static const Disk *disk_of(Disk *d, const wchar_t *path) {
    size_t n = (size_t)(path_leaf(path) - path);
    if (d->dir && d->len == n && !wcsncmp(d->dir, path, n)) return d;
    free(d->dir);
    *d = (Disk){ .dir = w_dup(path), .len = n, .seeks = -1 };
    wchar_t root[PLAT_PATH_MAX];
    if (!d->dir) return d;
    d->dir[n] = 0;
    if (!plat_volume_root(d->dir, root, countof(root))) return d;
    PlatDriveType t = plat_drive_type(root);
    d->local = t == PLAT_DRIVE_FIXED || t == PLAT_DRIVE_REMOVABLE;
    if (!d->local) return d;
    d->target = plat_copy_target_ok(root);
    d->seeks = plat_copy_seeks(root);
    return d;
}

/* ---- the results ------------------------------------------------------------------------------------------------ */

/* Adds work, with the lock held. */
static void worked(Run *r, uint64_t work) {
    r->work += work;
    if (r->host->progress) r->host->progress(r->host->user, r->work, r->work_total);
}

static void stat_name(wchar_t out[96], const wchar_t *name) {
    wcsncpy(out, name, 95);
    out[95] = 0;
}

static const wchar_t *name_of(const Run *r, uint32_t e) {
    return r->e[e].parent == NONE ? path_leaf(r->items[r->e[e].item].from) : r->pool + r->e[e].name;
}

/* The result of an entry, with the lock held. path: PATH_CAP characters to work in. Returns true when its item is now complete. */
static bool ended(Run *r, uint32_t k, uint32_t error, wchar_t *path) {
    Entry *e = &r->e[k];
    Item *it = &r->it[e->item];
    FastItem *f = &r->items[e->item];
    bool file = !(e->attrs & PLAT_ATTR_DIRECTORY), gone = e->parent != NONE && r->e[e->parent].lost;
    if (error == PLAT_ERR_CANCELLED && stopped(r)) return false;   /* the item stays open */
    e->lost = error != 0;
    if (error && e->parent == NONE) it->left = true;
    else if (error && !it->left && !gone) {                        /* one failure for a folder, not one for each thing in it */
        if (!f->missing++) {
            f->miss_path = path_of(r, k, false, path) ? w_dup(path) : NULL;
            f->miss_error = error;
        }
    }
    if (!error) it->made = true;
    if (r->host->stats) {
        FastStats *s = r->host->stats;
        plat_lock(&s->lock);
        if (file && !error) s->f.files++;
        if (file && error) { s->f.files_total--; s->f.bytes_total -= e->size; }
        if (error && !it->left && !gone && !s->f.failed++) stat_name(s->f.failed_name, name_of(r, k));
        plat_unlock(&s->lock);
    }
    return !--it->open && !it->left;
}

/* ---- the threads ------------------------------------------------------------------------------------------------ */

/* The next file, or NONE when this thread has no more work. It makes the folders on the way. The lock is held. */
static uint32_t take(Run *r) {
    while (!stopped(r)) {
        if (!r->large && r->later != NONE) {
            uint32_t k = r->later;
            r->later = r->e[k].next;
            r->large = true;
            return k;
        }
        if (r->at == r->count) return NONE;                        /* the thread with the large file takes the ones that wait */
        uint32_t k = r->order ? r->order[r->at++] : r->at++;
        Entry *e = &r->e[k];
        bool dir = (e->attrs & PLAT_ATTR_DIRECTORY) != 0;
        uint32_t error = 0;
        if (e->parent != NONE && r->e[e->parent].lost) error = PLAT_ERR_PATH_NOT_FOUND;
        else if (!dir && e->size >= FASTCOPY_LARGE) {
            if (r->later == NONE) r->later = k;
            else r->e[r->later_end].next = k;
            r->later_end = k;
            continue;
        } else if (!dir) return k;
        else if (e->parent == NONE && r->host->start && !r->host->start(r->host->user, e->item)) error = PLAT_ERR_NOT_SUPPORTED;
        else if (!path_of(r, k, true, r->path)) error = PLAT_ERR_FILENAME_EXCED_RANGE;
        else {
            path_for_api(r->api, PATH_CAP, r->path);
            error = plat_copy_folder(r->api, e->attrs);
        }
        bool complete = ended(r, k, error, r->path);
        worked(r, r->item_work + e->size);
        if (complete && r->host->finish) r->host->finish(r->host->user, e->item);
    }
    return NONE;
}

static void lane_stats(Lane *l, const Entry *e, bool busy) {       /* the lock is held */
    FastStats *s = l->r->host->stats;
    l->row = e->size >= FASTCOPY_LARGE ? FASTCOPY_LANES - 1 : l->id < FASTCOPY_LANES - 1 ? l->id : -1;
    if (!s || l->row < 0) return;
    plat_lock(&s->lock);
    FastFile *f = &s->f.now[l->row];
    f->busy = busy;
    if (busy) { stat_name(f->name, name_of(l->r, l->e)); f->size = e->size; f->done = 0; }
    plat_unlock(&s->lock);
}

static void moved(Lane *l, int64_t bytes) {                        /* the lock is held */
    FastStats *s = l->r->host->stats;
    if (!s) return;
    plat_lock(&s->lock);
    s->f.bytes += (uint64_t)bytes;
    if (l->row >= 0) s->f.now[l->row].done += (uint64_t)bytes;
    plat_unlock(&s->lock);
}

static bool on_step(void *user, uint64_t bytes) {
    Lane *l = user;
    Run *r = l->r;
    uint64_t room = r->e[l->e].size - l->done;                     /* streams count too, and a file can grow during the copy */
    if (bytes > room) bytes = room;
    l->done += bytes;
    plat_lock(&r->lock);
    moved(l, (int64_t)bytes);
    if (bytes) worked(r, bytes);
    plat_unlock(&r->lock);
    return !stopped(r);
}

static uint32_t copy_file(Lane *l) {
    Run *r = l->r;
    const Entry *e = &r->e[l->e];
    if (e->parent == NONE && r->host->start && !r->host->start(r->host->user, e->item)) return PLAT_ERR_NOT_SUPPORTED;
    if (!path_of(r, l->e, false, l->raw)) return PLAT_ERR_FILENAME_EXCED_RANGE;
    path_for_api(l->from, PATH_CAP, l->raw);
    if (!path_of(r, l->e, true, l->raw)) return PLAT_ERR_FILENAME_EXCED_RANGE;
    path_for_api(l->to, PATH_CAP, l->raw);
    plat_copy_note(r->notes, l->id, l->from, l->to);
    uint32_t error = plat_copy_file(l->from, l->to, on_step, l);
    plat_copy_note(r->notes, l->id, NULL, NULL);
    return error;
}

static unsigned lane_run(void *arg) {
    Run *r = arg;
    Lane l = { .r = r, .id = (int)plat_atomic_inc(&r->lane) - 1 };
    l.from = malloc(3 * PATH_CAP * sizeof *l.from);
    if (!l.from) return 0;                                         /* the other threads do the work */
    l.to = l.from + PATH_CAP;
    l.raw = l.to + PATH_CAP;
    plat_lock(&r->lock);
    while ((l.e = take(r)) != NONE) {
        const Entry *e = &r->e[l.e];
        lane_stats(&l, e, true);
        plat_unlock(&r->lock);
        l.done = 0;
        uint32_t error = copy_file(&l);
        plat_lock(&r->lock);
        moved(&l, error ? -(int64_t)l.done : (int64_t)(e->size - l.done));
        lane_stats(&l, e, false);
        bool complete = ended(r, l.e, error, l.raw);
        worked(r, r->item_work + e->size - l.done);
        if (e->size >= FASTCOPY_LARGE) r->large = false;
        plat_unlock(&r->lock);
        if (complete && r->host->finish) r->host->finish(r->host->user, e->item);
        plat_lock(&r->lock);
    }
    plat_unlock(&r->lock);
    free(l.from);
    return 0;
}

typedef struct Place { int item; uint32_t round, k; } Place;

static int by_place(const void *a, const void *b) {
    const Place *x = a, *y = b;
    if (x->item != y->item) return x->item < y->item ? -1 : 1;
    if (x->round != y->round) return x->round < y->round ? -1 : 1;
    return (x->k > y->k) - (x->k < y->k);
}

/* The items stay one after the other, so a stop leaves at most a few items that are not complete. Without memory for it, the
 * list stays as it is. */
static void put_in_order(Run *r) {
    Place *p = malloc((size_t)r->count * sizeof *p);
    uint32_t *order = malloc((size_t)r->count * sizeof *order);
    if (p && order) {
        uint32_t round = 0;
        for (uint32_t k = 0; k < r->count; k++) {
            const Entry *e = &r->e[k];
            if (!k || r->e[k - 1].parent != e->parent) round = 0;      /* the entries of one folder come together */
            p[k] = (Place){ e->item, e->attrs & PLAT_ATTR_DIRECTORY ? 0 : ++round, k };
        }
        qsort(p, r->count, sizeof *p, by_place);
        for (uint32_t k = 0; k < r->count; k++) order[k] = p[k].k;
        r->order = order;
        order = NULL;
    }
    free(p);
    free(order);
}

static wchar_t notes_dir[1024];     /* set one time, before the first copy */

static unsigned clean_notes(void *arg) { (void)arg; plat_copy_notes_clean(notes_dir); return 0; }

void fastcopy_notes_in(const wchar_t *dir) {
    if (!dir || !dir[0] || wcslen(dir) >= 1024) return;
    wcscpy(notes_dir, dir);
    plat_thread_detach(clean_notes, NULL);
}

void fastcopy_run(FastItem *items, int n, const FastHost *host) {
    for (int i = 0; i < n; i++) { items[i].end = FAST_LEFT; items[i].missing = 0; items[i].miss_path = NULL; items[i].miss_error = 0; }
    if (n <= 0 || !plat_copy_available()) return;
    Run r = { .items = items, .host = host, .later = NONE, .lock = PLAT_LOCK_INIT, .item_work = FASTCOPY_ITEM_WORK_SSD };
    r.it = calloc((size_t)n, sizeof *r.it);
    r.path = malloc(2 * PATH_CAP * sizeof *r.path);
    r.api = r.path ? r.path + PATH_CAP : NULL;
    int lanes = FASTCOPY_THREADS, taken = 0;
    Disk from = { 0 }, to = { 0 };
    bool ready = r.it && r.path && same_names(&r, n);
    for (int i = 0; ready && i < n && !stopped(&r); i++) {
        if (r.it[i].second) continue;
        const Disk *a = disk_of(&from, items[i].from), *b = disk_of(&to, items[i].to);
        if (!a->local || !b->local || !b->target || !scan_item(&r, i)) continue;
        int k = fastcopy_lanes(a->seeks, b->seeks);
        if (k < lanes) lanes = k;
        if (a->seeks || b->seeks) r.item_work = FASTCOPY_ITEM_WORK;
        taken++;
    }
    free(from.dir);
    free(to.dir);
    uint64_t bytes = 0;
    uint32_t files = 0;
    for (uint32_t k = 0; k < r.count; k++)
        if (!(r.e[k].attrs & PLAT_ATTR_DIRECTORY)) { files++; bytes += r.e[k].size; }
    r.work_total = bytes + r.count * r.item_work;
    /* Without the space for all of it, the shell engine does the job: it tells this before it fills the disk. */
    uint64_t avail = 0;
    if (r.count) {
        path_for_api(r.api, PATH_CAP, items[r.e[0].item].to);
        r.api[path_leaf(r.api) - r.api] = 0;
    }
    bool space = r.count && (!plat_disk_space(r.api, &avail, NULL, NULL) || avail > bytes);
    if (space && !stopped(&r)) {
        if (host->stats) {
            plat_lock(&host->stats->lock);
            host->stats->f = (FastFigures){ .counted = true, .items = taken, .bytes_total = bytes, .files_total = files };
            plat_unlock(&host->stats->lock);
        }
        r.notes = notes_dir[0] ? plat_copy_notes_open(notes_dir) : NULL;
        uint32_t quiet = plat_quiet_errors_begin();                /* a card that goes away: an error, not a message of the system */
        PlatThread *t[FASTCOPY_THREADS - 1] = { 0 };
        if (lanes > 1) put_in_order(&r);
        for (int i = 0; i < lanes - 1 && (uint32_t)i + 1 < files; i++) t[i] = plat_thread_start(lane_run, &r);
        lane_run(&r);
        for (int i = 0; i < FASTCOPY_THREADS - 1; i++)
            if (t[i]) { plat_thread_join(t[i], PLAT_FOREVER); plat_thread_free(t[i]); }
        plat_quiet_errors_end(quiet);
        plat_copy_notes_close(r.notes);
    }
    for (int i = 0; r.it && i < n; i++)
        items[i].end = !r.it[i].made ? FAST_LEFT : r.it[i].open ? FAST_STOPPED : FAST_DONE;
    free(r.it);
    free(r.path);
    free(r.e);
    free(r.pool);
    free(r.order);
}
