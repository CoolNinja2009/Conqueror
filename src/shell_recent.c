/* shell_recent.c: the files you opened lately, from Windows's Recent folder (the same list as Explorer's
 * Home and the Start menu), for Home's "Recent" column.
 *
 * Each entry there is a shortcut named after its target. Only the newest few are opened to read their
 * target; folders (names without an extension) are left out. The folder is read again at most every few
 * seconds, so Home can ask every frame. */
#define COBJMACROS
#include "app.h"

#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdlib.h>
#include <string.h>

typedef struct Lnk { wchar_t name[MAX_PATH]; uint64_t mtime; } Lnk;

static Recent cache[12];
static int cache_count;
static double cache_at = -100;

static int newest_first(const void *a, const void *b) {
    uint64_t x = ((const Lnk *)a)->mtime, y = ((const Lnk *)b)->mtime;
    return x < y ? 1 : x > y ? -1 : 0;
}

static bool link_target(const wchar_t *lnk, wchar_t *out, int cap) {
    IShellLinkW *sl = NULL;
    IPersistFile *pf = NULL;
    bool ok = false;
    out[0] = 0;
    if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl)))
        return false;
    if (SUCCEEDED(IShellLinkW_QueryInterface(sl, &IID_IPersistFile, (void **)&pf)) &&
        SUCCEEDED(IPersistFile_Load(pf, lnk, STGM_READ)) &&
        SUCCEEDED(IShellLinkW_GetPath(sl, out, cap, NULL, SLGP_RAWPATH)) && out[0])
        ok = true;
    if (pf) IPersistFile_Release(pf);
    IShellLinkW_Release(sl);
    return ok;
}

static void refresh(void) {
    cache_count = 0;
    PWSTR dir = NULL;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_Recent, 0, NULL, &dir)) || !dir) return;
    wchar_t pattern[MAX_PATH + 8];
    _snwprintf(pattern, MAX_PATH + 8, L"%ls\\*.lnk", dir);
    pattern[MAX_PATH + 7] = 0;
    int cap = 4096, n = 0;
    Lnk *all = malloc(sizeof *all * (size_t)cap);
    WIN32_FIND_DATAW fd = { 0 };
    HANDLE f = all ? FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0) : INVALID_HANDLE_VALUE;
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            size_t len = wcslen(fd.cFileName);
            if (len < 5 || len >= MAX_PATH) continue;
            /* "report.pdf.lnk": a file; "Projects.lnk": a folder, left out */
            wchar_t *dot = NULL;
            for (size_t i = 0; i + 4 < len; i++) if (fd.cFileName[i] == L'.') dot = &fd.cFileName[i];
            if (!dot) continue;
            wcscpy(all[n].name, fd.cFileName);
            all[n].mtime = (uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32 | fd.ftLastWriteTime.dwLowDateTime;
            if (++n == cap) break;
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    qsort(all, (size_t)n, sizeof *all, newest_first);
    for (int i = 0; i < n && cache_count < (int)countof(cache) && i < 40; i++) {
        Recent *r = &cache[cache_count];
        _snwprintf(r->lnk, MAX_PATH, L"%ls\\%ls", dir, all[i].name);
        r->lnk[MAX_PATH - 1] = 0;
        if (!link_target(r->lnk, r->target, MAX_PATH)) continue;
        /* a target without an extension is a folder (or a shell item); Home lists files */
        const wchar_t *base = wcsrchr(r->target, L'\\');
        base = base ? base + 1 : r->target;
        if (!wcschr(base, L'.')) continue;
        u8_from_w(r->name, sizeof r->name, base, -1);
        wchar_t parent[MAX_PATH];
        if (path_parent(r->target, parent, MAX_PATH)) u8_from_w(r->folder, sizeof r->folder, parent, -1);
        else r->folder[0] = 0;
        r->mtime = all[i].mtime;
        cache_count++;
    }
    free(all);
    CoTaskMemFree(dir);
}

int shell_recent(Recent *out, int max) {
    if (bare_time() - cache_at > 5.0) {
        cache_at = bare_time();
        refresh();
    }
    int n = cache_count < max ? cache_count : max;
    memcpy(out, cache, sizeof *out * (size_t)n);
    return n;
}
