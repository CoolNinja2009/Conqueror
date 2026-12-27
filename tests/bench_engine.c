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
 *   bench_engine names <folder for the index> <root;root or *> <text>...   makes the name index of the roots (*: of all
 *                                           drives), or uses the one that is there. It searches them, and with BENCH_WALK=1 also compares with walks
 *
 * It prints the time in ms from the call to the end of the job, as a user waits for it, and the number of items. */
#include <windows.h>
#include <objbase.h>
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arc.h"
#include "fs.h"
#include "nameindex.h"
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

typedef struct Row { char *text; } Row;
static int by_text(const void *a, const void *b) { return strcmp(((const Row *)a)->text, ((const Row *)b)->text); }

/* One search of the roots. ms: until it is complete. */
static Row *rows_of(const wchar_t *const *roots, int count, const char *text, bool index, int *n, double *ms, FsSearchProgress *p) {
    double t0 = now();
    FsListing *l = fs_search_roots(roots, count, query_parse(text, plat_time_now(), NULL, 0), &(FsOptions){ .wake = wake, .name_index = index });
    FsSnap s;
    while ((s = fs_snap(l)).status == FS_LOADING) WaitForSingleObject(changed, 1);
    *ms = now() - t0;
    *p = fs_search_progress(l);
    Row *r = calloc((size_t)s.count + 1, sizeof *r);
    for (int i = 0; i < s.count; i++) {
        const FsEntry *e = fs_at(l, &s, i);
        size_t cap = strlen(e->name) + strlen(e->dir) + 2;
        r[i].text = malloc(cap);
        snprintf(r[i].text, cap, "%s|%s", e->dir, e->name);
    }
    qsort(r, (size_t)s.count, sizeof *r, by_text);
    *n = s.count;
    fs_release(l);
    return r;
}

static int names(int argc, wchar_t **argv) {
    static wchar_t top[26][4];
    const wchar_t *roots[26];
    int count = 0, bad = 0;
    if (argv[3][0] == L'*') {
        for (int i = 0; i < 26; i++) {
            swprintf(top[count], 4, L"%lc:\\", (wchar_t)(L'A' + i));
            if (GetDriveTypeW(top[count]) == DRIVE_FIXED) { roots[count] = top[count]; count++; }
        }
    } else {
        for (wchar_t *next = NULL, *r = wcstok_s(argv[3], L";", &next); r && count < 26; r = wcstok_s(NULL, L";", &next)) roots[count++] = r;
    }
    nameindex_start(argv[2], roots, argv[3][0] == L'*' ? 0 : count, wake);
    nameindex_enable(true);
    double t0 = now();
    NameIndexState s;
    wchar_t last = 0;
    double began = t0;
    for (;; Sleep(5)) {
        s = nameindex_state();
        if (s.reading != last) {
            if (last) printf("%lc: read in %.0f ms\n", last, now() - began);
            last = s.reading;
            began = now();
        }
        if (s.drives && s.ready == s.drives && !s.reading) { Sleep(100); if (nameindex_state().drives == s.drives) break; }
    }
    printf("ready after %.0f ms: %lld names on %d drives\n", now() - t0, (long long)s.names, s.drives);
    for (int i = 4; i < argc; i++) {
        char text[300];
        u8_from_w(text, sizeof text, argv[i], -1);
        for (int run = 0; run < 4; run++) {
            int n;
            double ms;
            FsSearchProgress p;
            Row *a = rows_of(roots, count, text, true, &n, &ms, &p);
            printf("%-24s index %8.1f ms %7d results %6d folders read%s\n", text, ms, n, p.folders, p.indexed ? "" : " (walked a part)");
            if (run == 3 && _wgetenv(L"BENCH_WALK")) {
                int m, only_a = 0, only_b = 0;
                Row *b = rows_of(roots, count, text, false, &m, &ms, &p);
                for (int x = 0, y = 0; x < n || y < m;) {
                    int c = x >= n ? 1 : y >= m ? -1 : by_text(&a[x], &b[y]);
                    if (c < 0) { if (only_a++ < 5) printf("  only index: %s\n", a[x].text); x++; }
                    else if (c > 0) { if (only_b++ < 5) printf("  only walk:  %s\n", b[y].text); y++; }
                    else x++, y++;
                }
                printf("%-24s walk  %8.1f ms %7d results, %d only in the index, %d only in the walk\n", text, ms, m, only_a, only_b);
                bad |= only_a || only_b;
            }
            fflush(stdout);
        }
    }
    PROCESS_MEMORY_COUNTERS_EX mem = { .cb = sizeof mem };
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&mem, sizeof mem);
    printf("private memory with the used indexes: %.0f MB\n", (double)mem.PrivateUsage / 1048576.0);
    fflush(stdout);
    nameindex_stop();
    return bad;
}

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
    if (!wcscmp(argv[1], L"names") && argc > 3) return names(argc, argv);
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
