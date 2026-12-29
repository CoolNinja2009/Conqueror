/* fastbin.c: the fast engine of a delete to the Recycle Bin (fastbin.h).
 *
 * 1. The size of each item comes from the listings of its folders. Several threads read them, one level of folders after the other.
 *    No file opens, so a virus scanner has no work.
 * 2. All items of a drive must fit into its bin together. If not, the shell engine gets all of them, because it can ask.
 * 3. The renames go one at a time: all of them change the folder of the bin, and NTFS locks it. Two threads are slower than one. */
#include <stdlib.h>
#include <string.h>
#include "fastbin.h"
#include "fastdelete.h"
#include "util.h"
#include "plat/plat_copy.h"
#include "plat/plat_fileop.h"

enum { THREADS = 8, FEW = 24 };                                    /* fewer folders than FEW: a thread costs more than it gives */
#define CLOUD (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_PINNED | PLAT_ATTR_UNPINNED | PLAT_ATTR_RECALL_ON_DATA_ACCESS)

typedef struct Dirs { wchar_t **v; int n, cap; } Dirs;
typedef struct Level { const Dirs *in; PlatAtomic at, bad, *cancel; } Level;
typedef struct Lane { Level *l; Dirs out; uint64_t bytes; } Lane;

static PlatAtomic count;
long fastbin_count(void) { return plat_atomic_get(&count); }

static bool push(Dirs *d, wchar_t *path) {
    if (path && d->n == d->cap) {
        int cap = d->cap ? d->cap * 2 : 64;
        wchar_t **v = realloc(d->v, (size_t)cap * sizeof *v);
        if (!v) { free(path); return false; }
        d->v = v;
        d->cap = cap;
    }
    if (path) d->v[d->n++] = path;
    return path != NULL;
}

static void clear(Dirs *d) {
    for (int i = 0; i < d->n; i++) free(d->v[i]);
    free(d->v);
    *d = (Dirs){ 0 };
}

static bool read_folder(Lane *a, const wchar_t *dir) {
    PlatDir *d = plat_dir_open(dir, PLAT_DIR_LARGE_FETCH);
    if (!d) return false;
    size_t n = wcslen(dir);
    PlatDirEntry e;
    bool ok = true, end = false;
    while (ok && !(end = !plat_dir_next(d, &e))) {
        if (e.attrs & CLOUD) ok = false;
        else if (!(e.attrs & PLAT_ATTR_DIRECTORY)) a->bytes += e.size;
        else if (!(e.attrs & PLAT_ATTR_REPARSE_POINT) && wcscmp(e.name, L".") && wcscmp(e.name, L"..")) {
            size_t k = wcslen(e.name);
            wchar_t *p = malloc((n + k + 2) * sizeof *p);
            if (p) { wmemcpy(p, dir, n); p[n] = PLAT_SEP; wmemcpy(p + n + 1, e.name, k + 1); }
            if (p && path_dotted(p)) {                              /* not yet the form that keeps the name */
                wchar_t *q = malloc((n + k + 10) * sizeof *q);
                if (q) path_for_api(q, (int)(n + k + 10), p);
                free(p);
                p = q;
            }
            ok = push(&a->out, p);
        }
    }
    if (end) ok = plat_last_error() == PLAT_ERR_NO_MORE_FILES;
    plat_dir_close(d);
    return ok;
}

static unsigned lane(void *arg) {
    Lane *a = arg;
    Level *l = a->l;
    for (int i; !plat_atomic_get(&l->bad) && !plat_atomic_get(l->cancel) && (i = (int)plat_atomic_inc(&l->at) - 1) < l->in->n;)
        if (!read_folder(a, l->in->v[i])) plat_atomic_set(&l->bad, 1);
    return 0;
}

/* The sum of the files below a folder. false: a part can't be read, or a cloud program has a part of it. */
static bool tree_size(const wchar_t *api, PlatAtomic *cancel, uint64_t *bytes) {
    Dirs in = { 0 };
    bool ok = push(&in, w_dup(api));
    while (ok && in.n) {
        Level l = { .in = &in, .cancel = cancel };
        Lane a[THREADS];
        PlatThread *t[THREADS] = { 0 };
        Dirs next = { 0 };
        int lanes = in.n < FEW ? 1 : THREADS;
        for (int i = 0; i < lanes; i++) a[i] = (Lane){ .l = &l };
        for (int i = 1; i < lanes; i++) t[i] = plat_thread_start(lane, &a[i]);
        lane(&a[0]);
        for (int i = 0; i < lanes; i++) {
            if (t[i]) { plat_thread_join(t[i], PLAT_FOREVER); plat_thread_free(t[i]); }
            *bytes += a[i].bytes;
            for (int k = 0; k < a[i].out.n; k++) ok &= push(&next, a[i].out.v[k]);
            a[i].out.n = 0;
            clear(&a[i].out);
        }
        ok &= !plat_atomic_get(&l.bad) && !plat_atomic_get(cancel);
        clear(&in);
        in = next;
    }
    clear(&in);
    return ok;
}

typedef struct Item { uint64_t bytes; bool take, folder; } Item;

/* The items paths[index[0..n-1]] are on one drive. */
static void run_drive(const wchar_t *const *paths, const int *index, int n, const wchar_t *root, const FastBinHost *host, wchar_t *api) {
    PlatBin *b = plat_bin_open(root);
    Item *it = b ? calloc((size_t)n, sizeof *it) : NULL;
    wchar_t *parent = b ? calloc(32768, sizeof *parent) : NULL;
    uint64_t all = 0;
    bool cloud = false;
    for (int k = 0; it && parent && k < n && !plat_atomic_get(host->cancel); k++) {
        const wchar_t *path = paths[index[k]];
        size_t dir = (size_t)(path_leaf(path) - path);
        PlatStat s;
        if (dir >= 32768) continue;
        if (wcslen(parent) != dir || wmemcmp(parent, path, dir)) {   /* the question about the cloud is slow: once for a folder */
            wmemcpy(parent, path, dir);
            parent[dir] = 0;
            cloud = plat_bin_leaves(parent, false);
        }
        path_for_api(api, 32768, path);
        if (cloud || !plat_stat(api, &s) || (s.attrs & (CLOUD | PLAT_ATTR_REPARSE_POINT)) || fastdelete_leaves(path, s.attrs)) continue;
        it[k].folder = (s.attrs & PLAT_ATTR_DIRECTORY) != 0;
        it[k].bytes = it[k].folder ? 0 : s.size;
        it[k].take = !it[k].folder || (!plat_bin_leaves(path, true) && tree_size(api, host->cancel, &it[k].bytes));
        if (it[k].take) all += it[k].bytes;
    }
    if (it && parent && plat_bin_fits(b, all)) {
        wchar_t now[PLAT_PATH_MAX];
        for (int k = 0; k < n && !plat_atomic_get(host->cancel); k++)
            if (it[k].take && !plat_bin_put(b, paths[index[k]], it[k].bytes, it[k].folder, now, countof(now))) {
                plat_atomic_inc(&count);
                host->done(host->user, index[k], now);
            }
    }
    free(parent);
    free(it);
    plat_bin_close(b);
}

void fastbin_run(const wchar_t *const *paths, int n, const FastBinHost *host) {
    if (n <= 0 || !plat_copy_available()) return;
    int *index = malloc((size_t)n * sizeof *index);
    bool *seen = calloc((size_t)n, sizeof *seen);
    wchar_t *api = malloc(32768 * sizeof *api), root[PLAT_PATH_MAX], other[PLAT_PATH_MAX];
    for (int i = 0; index && seen && api && i < n; i++) {
        if (seen[i] || !plat_drive_root(paths[i], root, countof(root))) continue;
        int k = 0;                                                 /* all items on the drive of this one */
        for (int m = i; m < n; m++)
            if (!seen[m] && plat_drive_root(paths[m], other, countof(other)) && !plat_path_cmp(root, other)) { seen[m] = true; index[k++] = m; }
        run_drive(paths, index, k, root, host, api);
    }
    free(index);
    free(seen);
    free(api);
}
