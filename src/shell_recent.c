/* shell_recent.c: the files you opened lately, from Windows's Recent folder (the same list as Explorer's
 * Home and the Start menu), for Home's "Recent" column.
 *
 * On Linux the list comes from the desktop (plat_shell_recent). On Windows, each entry is a shortcut named after
 * its target. Only the newest few are opened to read their target. Folders (names without an extension) are left
 * out. The list is read again at most every few seconds, so Home can ask every frame. */
#include "app.h"

#include "plat/plat.h"
#include "plat/plat_shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Recent cache[12];
static int cache_count;
static double cache_at = -100;

#ifdef _WIN32
typedef struct Lnk { wchar_t name[PLAT_PATH_MAX]; uint64_t mtime; } Lnk;

static int newest_first(const void *a, const void *b) {
    uint64_t x = ((const Lnk *)a)->mtime, y = ((const Lnk *)b)->mtime;
    return x < y ? 1 : x > y ? -1 : 0;
}

static void refresh(void) {
    cache_count = 0;
    wchar_t *dir = plat_known_folder(PLAT_FOLDER_RECENT, 0);
    if (!dir) return;
    wchar_t pattern[PLAT_PATH_MAX + 8];
    _snwprintf(pattern, PLAT_PATH_MAX + 8, L"%ls" PLAT_SEPW L"*.lnk", dir);
    pattern[PLAT_PATH_MAX + 7] = 0;
    int cap = 4096, n = 0;
    Lnk *all = malloc(sizeof *all * (size_t)cap);
    PlatDir *f = all ? plat_dir_open(pattern, PLAT_DIR_PATTERN) : NULL;
    if (f) {
        PlatDirEntry fd;
        while (plat_dir_next(f, &fd)) {
            if (fd.attrs & PLAT_ATTR_DIRECTORY) continue;
            size_t len = wcslen(fd.name);
            if (len < 5 || len >= PLAT_PATH_MAX) continue;
            /* "report.pdf.lnk": a file; "Projects.lnk": a folder, left out */
            const wchar_t *dot = NULL;
            for (size_t i = 0; i + 4 < len; i++) if (fd.name[i] == L'.') dot = &fd.name[i];
            if (!dot) continue;
            wcscpy(all[n].name, fd.name);
            all[n].mtime = fd.written;
            if (++n == cap) break;
        }
        plat_dir_close(f);
    }
    if (all) qsort(all, (size_t)n, sizeof *all, newest_first);
    for (int i = 0; i < n && cache_count < (int)countof(cache) && i < 40; i++) {
        Recent *r = &cache[cache_count];
        _snwprintf(r->lnk, countof(r->lnk), L"%ls" PLAT_SEPW L"%ls", dir, all[i].name);
        r->lnk[countof(r->lnk) - 1] = 0;
        if (!plat_shell_link_target(r->lnk, r->target, countof(r->target))) continue;
        /* a target without an extension is a folder (or a shell item); Home lists files */
        const wchar_t *base = wcsrchr(r->target, PLAT_SEP);
        base = base ? base + 1 : r->target;
        if (!wcschr(base, L'.')) continue;
        u8_from_w(r->name, sizeof r->name, base, -1);
        wchar_t parent[PLAT_PATH_MAX];
        if (path_parent(r->target, parent, PLAT_PATH_MAX)) u8_from_w(r->folder, sizeof r->folder, parent, -1);
        else r->folder[0] = 0;
        r->mtime = all[i].mtime;
        cache_count++;
    }
    free(all);
    free(dir);
}
#else
static void add(void *ctx, const wchar_t *path, uint64_t at) {
    (void)ctx;
    Recent *r = &cache[cache_count];
    wchar_t parent[PLAT_PATH_MAX];
    if (cache_count == (int)countof(cache) || wcslen(path) >= countof(r->target)) return;
    wcscpy(r->target, path);
    u8_from_w(r->name, sizeof r->name, path_leaf(path), -1);
    r->folder[0] = 0;
    if (path_parent(path, parent, PLAT_PATH_MAX)) u8_from_w(r->folder, sizeof r->folder, parent, -1);
    r->mtime = at;
    cache_count++;
}
static void refresh(void) {
    cache_count = 0;
    plat_shell_recent((int)countof(cache), add, NULL);
}
#endif

int shell_recent(Recent *out, int max) {
    if (bare_time() - cache_at > 5.0) {
        cache_at = bare_time();
        refresh();
    }
    int n = cache_count < max ? cache_count : max;
    memcpy(out, cache, sizeof *out * (size_t)n);
    return n;
}
