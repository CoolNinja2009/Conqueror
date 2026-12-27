/* fastdelete.c: the fast engine of a permanent delete (fastdelete.h).
 *
 * 1. The scan makes a list of all files and folders. A folder comes before its contents. It never enters a link or a junction:
 *    only the link itself goes. An item that belongs to the shell engine is not in the list.
 * 2. Threads remove the files. Two neighbours in the list go at different times, because NTFS locks the folder of a file.
 * 3. One thread removes the folders from the end of the list, so each folder is empty when its turn comes. */
#include <stdlib.h>
#include <string.h>
#include "fastdelete.h"
#include "util.h"
#include "plat/plat_copy.h"
#include "plat/plat_instant.h"

#define NONE 0xFFFFFFFFu
#define PATH_CAP 32768
enum { THREADS = 16, THREADS_SEEK = 2 };                           /* an SSD, and all other disks */

typedef struct Entry { uint32_t parent, name, attrs; int item; } Entry;   /* parent NONE: the item itself */

typedef struct Run {
    const wchar_t *const *paths;
    const FastDeleteHost *host;
    Entry *e;
    uint32_t count, cap;
    wchar_t *pool;
    uint32_t used, pool_cap;
    uint32_t *files, file_count, step;
    PlatAtomic at;
    PlatLock lock;
    uint64_t done;
} Run;

static bool stopped(const Run *r) { return plat_atomic_get(r->host->cancel) != 0; }

static bool grow(void **p, uint32_t need, uint32_t *cap, size_t size) {
    if (need <= *cap) return true;
    uint32_t c = *cap ? *cap : 256;
    while (c < need) { if (c > 0x3FFFFFFFu) return false; c *= 2; }
    void *q = realloc(*p, (size_t)c * size);
    if (!q) return false;
    *p = q;
    *cap = c;
    return true;
}

static bool add(Run *r, int item, uint32_t parent, const wchar_t *name, uint32_t attrs) {
    uint32_t n = name ? (uint32_t)wcslen(name) + 1 : 0;
    if (!grow((void **)&r->e, r->count + 1, &r->cap, sizeof *r->e) || !grow((void **)&r->pool, r->used + n, &r->pool_cap, sizeof *r->pool))
        return false;
    if (n) wmemcpy(r->pool + r->used, name, n);
    r->e[r->count++] = (Entry){ parent, r->used, attrs, item };
    r->used += n;
    return true;
}

/* The path of an entry in the form for the system. */
static bool path_of(const Run *r, uint32_t e, wchar_t *raw, wchar_t *api) {
    const wchar_t *base = r->paths[r->e[e].item];
    size_t b = wcslen(base), n = b;
    for (uint32_t k = e; r->e[k].parent != NONE; k = r->e[k].parent) n += 1 + wcslen(r->pool + r->e[k].name);
    if (n + 8 >= PATH_CAP) return false;                           /* 8: the "\\?\UNC\" that path_for_api can add */
    raw[n] = 0;
    for (uint32_t k = e; r->e[k].parent != NONE; k = r->e[k].parent) {
        const wchar_t *name = r->pool + r->e[k].name;
        size_t len = wcslen(name);
        wmemcpy(raw + n - len, name, len);
        n -= len + 1;
        raw[n] = PLAT_SEP;
    }
    wmemcpy(raw, base, b);
    path_for_api(api, PATH_CAP, raw);
    return true;
}

static bool enters(uint32_t attrs) { return (attrs & PLAT_ATTR_DIRECTORY) && !(attrs & PLAT_ATTR_REPARSE_POINT); }

/* Windows removes "page_files" together with "page.htm". Only the shell knows this pair. */
static bool web_page(const wchar_t *path) {
    static const wchar_t *const end[] = { L".htm", L".html", L".mht", L".mhtml", L"_files", L".files" };
    size_t n = wcslen(path);
    for (int i = 0; i < countof(end); i++) {
        size_t k = wcslen(end[i]);
        if (n > k && !_wcsicmp(path + n - k, end[i])) return true;
    }
    return false;
}

bool fastdelete_leaves(const wchar_t *path, uint32_t a) {
    return a == PLAT_ATTR_INVALID || (a & PLAT_ATTR_SYSTEM) || ((a & PLAT_ATTR_DIRECTORY) && (a & PLAT_ATTR_READONLY)) ||
           path_is_root(path) || web_page(path);
}

static bool scan_folder(Run *r, uint32_t e, wchar_t *raw, wchar_t *api) {
    int item = r->e[e].item;
    if (!path_of(r, e, raw, api) || plat_instant_covers(raw)) return false;
    PlatDir *d = plat_dir_open(api, PLAT_DIR_LARGE_FETCH);
    if (!d) return false;
    PlatDirEntry x;
    bool ok = true, end = false;
    while (ok && !(end = !plat_dir_next(d, &x))) {
        if (!wcscmp(x.name, L".") || !wcscmp(x.name, L"..")) continue;
        ok = !stopped(r) && add(r, item, e, x.name, x.attrs);
    }
    if (end) ok = plat_last_error() == PLAT_ERR_NO_MORE_FILES;
    plat_dir_close(d);
    return ok;
}

/* false: the list is as before, and the shell engine does the item. */
static bool scan_item(Run *r, int i, wchar_t *raw, wchar_t *api) {
    const wchar_t *path = r->paths[i];
    uint32_t first = r->count, used = r->used;
    path_for_api(api, PATH_CAP, path);
    uint32_t a = plat_attrs(api);
    if (fastdelete_leaves(path, a)) return false;
    bool ok = add(r, i, NONE, NULL, a);
    for (uint32_t k = first; ok && k < r->count; k++)              /* the list grows here */
        if (enters(r->e[k].attrs)) ok = scan_folder(r, k, raw, api);
    if (!ok) { r->count = first; r->used = used; }
    return ok;
}

static void removed(Run *r, uint32_t n) {
    plat_lock(&r->lock);
    r->done += n;
    if (r->host->progress) r->host->progress(r->host->user, r->done, r->count);
    plat_unlock(&r->lock);
}

static void remove_one(const wchar_t *api, uint32_t attrs) {
    bool dir = (attrs & PLAT_ATTR_DIRECTORY) != 0;                 /* a link to a folder goes as a folder, and its target stays */
    if (dir ? plat_remove_dir(api) : plat_delete_file(api)) return;
    if (plat_last_error() != PLAT_ERR_ACCESS_DENIED || !(attrs & PLAT_ATTR_READONLY) || (attrs & PLAT_ATTR_REPARSE_POINT)) return;
    if (!plat_set_attrs(api, attrs & (PLAT_ATTR_HIDDEN | PLAT_ATTR_SYSTEM) ? attrs & (PLAT_ATTR_HIDDEN | PLAT_ATTR_SYSTEM) : PLAT_ATTR_NORMAL)) return;
    if (!(dir ? plat_remove_dir(api) : plat_delete_file(api))) plat_set_attrs(api, attrs);
}

static unsigned lane(void *arg) {
    Run *r = arg;
    wchar_t *raw = malloc(2 * PATH_CAP * sizeof *raw);
    if (!raw) return 0;                                            /* the other threads do the work */
    uint32_t n = 0;
    while (!stopped(r)) {
        uint32_t i = (uint32_t)plat_atomic_inc(&r->at) - 1;
        if (i >= r->file_count) break;
        uint32_t k = r->files[(uint64_t)i * r->step % r->file_count];
        if (path_of(r, k, raw, raw + PATH_CAP)) remove_one(raw + PATH_CAP, r->e[k].attrs);
        if (++n == 64) { removed(r, n); n = 0; }
    }
    if (n) removed(r, n);
    free(raw);
    return 0;
}

static uint32_t common(uint32_t a, uint32_t b) { while (b) { uint32_t t = a % b; a = b; b = t; } return a; }

void fastdelete_run(const wchar_t *const *paths, int n, const FastDeleteHost *host) {
    if (n <= 0 || !plat_copy_available()) return;
    Run r = { .paths = paths, .host = host, .lock = PLAT_LOCK_INIT };
    wchar_t *raw = malloc(2 * PATH_CAP * sizeof *raw), *api = raw ? raw + PATH_CAP : NULL;
    wchar_t root[PLAT_PATH_MAX], last[PLAT_PATH_MAX] = L"";
    bool local = false;
    int threads = THREADS;
    for (int i = 0; raw && i < n && !stopped(&r); i++) {
        if (!plat_volume_root(paths[i], root, countof(root))) continue;
        if (wcscmp(root, last)) {
            PlatDriveType t = plat_drive_type(root);
            local = t == PLAT_DRIVE_FIXED || t == PLAT_DRIVE_REMOVABLE;
            if (local && plat_copy_seeks(root) != 0) threads = THREADS_SEEK;
            wcscpy(last, root);
        }
        if (local) scan_item(&r, i, raw, api);
    }
    r.files = r.count ? malloc(r.count * sizeof *r.files) : NULL;
    if (r.files && !stopped(&r)) {
        for (uint32_t k = 0; k < r.count; k++) if (!(r.e[k].attrs & PLAT_ATTR_DIRECTORY)) r.files[r.file_count++] = k;
        /* A step without a common factor visits each file once, and never two of a folder one after the other. */
        r.step = r.file_count / 3 * 2 + 1;
        while (r.file_count > 1 && common(r.step, r.file_count) != 1) r.step++;
        PlatThread *t[THREADS - 1] = { 0 };
        for (int i = 0; i < threads - 1 && (uint32_t)i + 1 < r.file_count; i++) t[i] = plat_thread_start(lane, &r);
        if (r.file_count) lane(&r);
        for (int i = 0; i < THREADS - 1; i++) if (t[i]) { plat_thread_join(t[i], PLAT_FOREVER); plat_thread_free(t[i]); }
        for (uint32_t k = r.count; k-- > 0 && !stopped(&r);)
            if ((r.e[k].attrs & PLAT_ATTR_DIRECTORY) && path_of(&r, k, raw, api)) remove_one(api, r.e[k].attrs);
    }
    free(r.files);
    free(r.e);
    free(r.pool);
    free(raw);
}
