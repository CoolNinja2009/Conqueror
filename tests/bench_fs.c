/* bench_fs <folder> [runs]: time to the first published rows and to a
 * complete, sorted listing (PRODUCT_SPEC: first useful rows within 200 ms warm
 * for 100,000 entries). The first run is cold-ish (whatever the cache holds);
 * the rest are warm. Make a fixture with tools\make_fixture.ps1. */
#include "fs.h"
#include "util.h"

#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>

static void wake(void) {}

int main(void) {
    int argc;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc < 2) {
        printf("usage: bench_fs <folder> [runs]\n");
        return 2;
    }
    int runs = argc > 2 ? _wtoi(argv[2]) : 5;
    wchar_t dir[32768];
    if (!path_normalize(dir, countof(dir), argv[1])) return 2;
    for (int r = 0; r < runs; r++) {
        FsOptions o = { .sort = FS_SORT_NAME, .wake = wake };
        FsListing *l = fs_open(dir, &o);
        FsSnap s;
        do { Sleep(1); s = fs_snap(l); } while (s.status == FS_LOADING || (s.status == FS_READY && !s.sorted));
        double first, done;
        fs_timing(l, &first, &done);
        printf("run %d: %d entries, first rows %.1f ms, complete and sorted %.1f ms%s\n", r + 1, s.count, first,
               done, s.status == FS_READY ? "" : " (failed)");
        fs_release(l);
    }
    return 0;
}
