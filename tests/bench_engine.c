/* Measures one job of an engine, for a comparison with another program (docs/plans/m30-fast-start.md). Windows only, not a ctest.
 *
 *   bench_engine copy <folder or file> <target folder>
 *   bench_engine delete <folder>            for good, without the Recycle Bin: only for a folder that the measurement made
 *   bench_engine extract <archive> <target folder>
 *   bench_engine search <folder> <text>
 *   bench_engine move <folder or file> <target folder>
 *   bench_engine recycle <folder>           to the Recycle Bin. After the measurement it removes its own items from the bin, but not with BENCH_KEEP=1
 *   bench_engine copy-in|move-in|delete-in|recycle-in <folder> [<target folder>]     each item of the folder, as after Ctrl+A
 *   bench_engine list <folder>              opens the folder 7 times: complete and sorted
 *
 * It prints the time in ms from the call to the end of the job, as a user waits for it, and the number of items. */
#include <windows.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arc.h"
#include "fs.h"
#include "ops.h"
#include "plat/plat_fileop.h"
#include "plat/plat_time.h"
#include "query.h"
#include "util.h"

static double now(void) {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}

static HANDLE changed;
static void wake(void) { SetEvent(changed); }

/* The path itself, or each item in it. */
static const wchar_t **names_of(const wchar_t *path, bool inside, int *n) {
    int cap = 16;
    const wchar_t **list = malloc((size_t)cap * sizeof *list);
    if (!inside) { list[(*n)++] = path; return list; }
    wchar_t at[1024];
    swprintf(at, 1024, L"%ls\\*", path);
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW(at, &f);
    if (h == INVALID_HANDLE_VALUE) return list;
    do {
        if (!wcscmp(f.cFileName, L".") || !wcscmp(f.cFileName, L"..")) continue;
        if (*n == cap) list = realloc((void *)list, (size_t)(cap *= 2) * sizeof *list);
        swprintf(at, 1024, L"%ls\\%ls", path, f.cFileName);
        list[(*n)++] = _wcsdup(at);
    } while (FindNextFileW(h, &f));
    FindClose(h);
    return list;
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 3) { puts("bench_engine copy|delete|extract|search <path> [<target or text>]"); return 2; }
    changed = CreateEventW(NULL, FALSE, FALSE, NULL);
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    double t0 = now();
    int items = 0, bad = 0;
    wchar_t verb[32];
    wcsncpy_s(verb, 32, argv[1], _TRUNCATE);
    wchar_t *in = wcsstr(verb, L"-in");
    if (in) *in = 0;
    bool copy = !wcscmp(verb, L"copy"), move = !wcscmp(verb, L"move"), recycle = !wcscmp(verb, L"recycle");
    if (copy || move || recycle || !wcscmp(verb, L"delete")) {
        if ((copy || move) && argc < 4) return 2;
        int n = 0;
        const wchar_t **paths = names_of(argv[2], in != NULL, &n), **dirs = calloc((size_t)n + 1, sizeof *dirs);
        if (!n || !dirs) return 2;
        for (int i = 0; i < n; i++) dirs[i] = argc > 3 ? argv[3] : NULL;
        OpsResult r = { 0 };
        t0 = now();
        OpsJob *j = copy || move ? ops_transfer(paths, dirs, NULL, n, move, OPS_KEEP_BOTH, NULL, wake) : ops_delete(paths, n, recycle, NULL, wake);
        while (!ops_finished(j, &r)) WaitForSingleObject(changed, 1);
        double t1 = now();
        items = r.done, bad = r.error != 0 || r.done != n;
        for (int i = 0; recycle && !_wgetenv(L"BENCH_KEEP") && i < n; i++) {   /* only what this run put there */
            const wchar_t *at = NULL;
            if (ops_item(j, i, &at, NULL, NULL) == OPS_ITEM_DONE && at) plat_recycle_purge(at);
        }
        t0 += now() - t1;
    } else if (!wcscmp(verb, L"list")) {
        for (int run = 0; run < 7; run++) {
            t0 = now();
            FsListing *l = fs_open(argv[2], &(FsOptions){ .sort = FS_SORT_NAME, .wake = wake });
            FsSnap p;
            while ((p = fs_snap(l)).status == FS_LOADING || (p.status == FS_READY && !p.sorted)) WaitForSingleObject(changed, 1);
            printf("%.2f %d\n", now() - t0, p.count);
            fs_release(l);
        }
        return 0;
    } else if (!wcscmp(argv[1], L"extract")) {
        ArcRequest r = { .op = ARC_OP_EXTRACT, .archive = argv[2], .dest = argv[3], .rule = ARC_RULE_REPLACE };
        ArcJob *j = arc_start(&r, NULL, wake);
        ArcResult res = { 0 };
        while (!arc_finished(j, &res)) WaitForSingleObject(changed, 1);
        items = 1, bad = res.status != 0;
    } else if (!wcscmp(argv[1], L"search")) {
        char text[300];
        u8_from_w(text, sizeof text, argv[3], -1);
        FsListing *l = fs_search(argv[2], query_parse(text, plat_time_now(), NULL, 0), &(FsOptions){ .wake = wake });
        FsSnap p;
        while ((p = fs_snap(l)).status == FS_LOADING) WaitForSingleObject(changed, 1);
        items = p.count;
    }
    printf("%.2f %d%s\n", now() - t0, items, bad ? " failed" : "");
    fflush(stdout);   /* the threads of the shell can end the process before the C library writes it */
    return bad;
}
