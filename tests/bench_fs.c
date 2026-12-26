/* bench_fs <folder> [runs] [query | sort:type | sort:date | sort:size]: time to the first published rows and to a
 * complete, sorted listing (PRODUCT_SPEC: first useful rows within 200 ms warm
 * for 100,000 entries), or with a query, of a search of the folder and
 * everything below it. The first run is cold-ish (whatever the cache holds);
 * the rest are warm. Make a fixture with tools\make_fixture.ps1. */
#include "fs.h"
#include "query.h"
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
        printf("usage: bench_fs <folder> [runs] [query]\n");
        return 2;
    }
    int runs = argc > 2 ? _wtoi(argv[2]) : 5;
    wchar_t dir[32768];
    if (!path_normalize(dir, countof(dir), argv[1])) return 2;
    for (int r = 0; r < runs; r++) {
        bool sorted = argc > 3 && !wcsncmp(argv[3], L"sort:", 5), search = argc > 3 && !sorted;
        FsOptions o = { .sort = sorted ? (argv[3][5] == L't' ? FS_SORT_TYPE : argv[3][5] == L'd' ? FS_SORT_DATE : FS_SORT_SIZE) : search ? FS_SORT_RELEVANCE : FS_SORT_NAME, .wake = wake };
        FsListing *l;
        if (search) {   /* a search of the folder and everything below it */
            char q8[1024], err[200];
            u8_from_w(q8, sizeof q8, argv[3], -1);
            FILETIME now;
            GetSystemTimeAsFileTime(&now);
            Query *q = query_parse(q8, (uint64_t)now.dwHighDateTime << 32 | now.dwLowDateTime, err, sizeof err);
            if (!q) { printf("query: %s\n", err); return 2; }
            l = fs_search(dir, q, &o);
        } else {
            l = fs_open(dir, &o);
        }
        FsSnap s;
        do { Sleep(1); s = fs_snap(l); } while (s.status == FS_LOADING || (s.status == FS_READY && !s.sorted));
        double first, done;
        fs_timing(l, &first, &done);
        printf("run %d: %d entries, first rows %.1f ms, complete and sorted %.1f ms%s", r + 1, s.count, first,
               done, s.status == FS_READY ? "" : " (failed)");
        if (search) printf(" (%d folders read, %d skipped)", fs_search_progress(l).folders, fs_search_progress(l).skipped);
        printf("\n");
        fflush(stdout);   /* the workers of the listings still run at the end of main, and then a pipe can lose the text */
        fs_release(l);
    }
    return 0;
}
