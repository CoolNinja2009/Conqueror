/* Measures one job of an engine, for a comparison with another program (docs/plans/m30-fast-start.md). Windows only, not a ctest.
 *
 *   bench_engine copy <folder or file> <target folder>
 *   bench_engine delete <folder>            for good, without the Recycle Bin: only for a folder that the measurement made
 *   bench_engine extract <archive> <target folder>
 *   bench_engine search <folder> <text>
 *
 * It prints the time in ms from the call to the end of the job, as a user waits for it, and the number of items. */
#include <windows.h>
#include <objbase.h>
#include <stdio.h>
#include <string.h>

#include "arc.h"
#include "fs.h"
#include "ops.h"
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

int wmain(int argc, wchar_t **argv) {
    if (argc < 3) { puts("bench_engine copy|delete|extract|search <path> [<target or text>]"); return 2; }
    changed = CreateEventW(NULL, FALSE, FALSE, NULL);
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    double t0 = now();
    int items = 0, bad = 0;
    if (!wcscmp(argv[1], L"copy") || !wcscmp(argv[1], L"delete")) {
        const wchar_t *paths[1] = { argv[2] }, *dirs[1] = { argc > 3 ? argv[3] : NULL };
        const wchar_t *name = wcsrchr(argv[2], L'\\'), *names[1] = { name ? name + 1 : argv[2] };
        OpsResult r = { 0 };
        OpsJob *j = argv[1][0] == L'c' ? ops_transfer(paths, dirs, names, 1, false, OPS_KEEP_BOTH, NULL, wake) : ops_delete(paths, 1, false, NULL, wake);
        while (!ops_finished(j, &r)) WaitForSingleObject(changed, 1);
        items = r.done, bad = r.error != 0;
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
    return bad;
}
