/* Measures the two copy engines of ops.c against each other (docs/plans/m29-fast-copy.md). Windows only, and not a ctest.
 *
 *   bench_copy <source folder> <target folder> [small files] [files of 4 MB] [MB of the large file]
 *   bench_copy --tree <a real folder> <target folder>        copies that folder. It only reads the source
 *
 * It makes a folder "conqueror-bench-<process>" in the source and in the target, and at the end it removes only these. The engines
 * take turns (shell, fast, fast, shell, shell, fast), so that other work on the PC has the same effect on both. The first line has the
 * time that a user waits for: from the start to the end of the job. The second line also has the write of all bytes to the disk, with
 * one flush for each file. That part is the same for both engines, and with small files it can be longer than the copy. The Windows cache has no pages of the source files at the start of a run. */
#include <windows.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include "ops.h"
#include "plat/plat.h"

#define RUNS 3
#define MB (1u << 20)

typedef struct Count { int files, errors; double bytes; } Count;

static double now(void) {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)t.QuadPart / (double)f.QuadPart;
}

/* Calls each for all files below a folder. A link is not followed. */
static void walk(const wchar_t *dir, void (*each)(const wchar_t *path, bool folder, void *user), void *user) {
    wchar_t p[2048];
    WIN32_FIND_DATAW d;
    swprintf(p, 2048, L"%ls\\*", dir);
    HANDLE h = FindFirstFileW(p, &d);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L"..")) continue;
        bool folder = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        swprintf(p, 2048, L"%ls\\%ls", dir, d.cFileName);
        if (folder && !(d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) walk(p, each, user);
        each(p, folder, user);
    } while (FindNextFileW(h, &d));
    FindClose(h);
}

static void flush_one(const wchar_t *path, bool folder, void *user) {
    Count *c = user;
    LARGE_INTEGER size;
    if (folder) return;
    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) { c->errors++; return; }        /* a read-only file: counted, and left */
    if (GetFileSizeEx(h, &size)) c->bytes += (double)size.QuadPart;
    c->files++;
    FlushFileBuffers(h);
    CloseHandle(h);
}
/* An open without buffers removes the pages of a file from the cache. */
static void drop_one(const wchar_t *path, bool folder, void *user) {
    (void)user;
    if (folder) return;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, NULL);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}
static void remove_one(const wchar_t *path, bool folder, void *user) {
    (void)user;
    SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
    if (folder) RemoveDirectoryW(path);
    else DeleteFileW(path);
}
static void wipe(const wchar_t *dir) {
    walk(dir, remove_one, NULL);
    RemoveDirectoryW(dir);
}

static void make(const wchar_t *dir, int files, uint64_t size) {
    static uint32_t b[MB / 4];
    uint32_t x = 12345;
    CreateDirectoryW(dir, NULL);
    for (int i = 0; i < MB / 4; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; b[i] = x; }
    for (int i = 0; i < files; i++) {
        wchar_t p[1024];
        if (files > 1 && i % 200 == 0) { swprintf(p, 1024, L"%ls\\%d", dir, i / 200); CreateDirectoryW(p, NULL); }
        if (files > 1) swprintf(p, 1024, L"%ls\\%d\\file %d.bin", dir, i / 200, i);
        else swprintf(p, 1024, L"%ls\\file.bin", dir);
        HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
        for (uint64_t left = size; left;) {
            DWORD w = left < MB ? (DWORD)left : MB;
            b[0] = (uint32_t)i;
            b[1] = (uint32_t)(left / MB);                          /* no two blocks are the same */
            if (!WriteFile(h, b, w, &w, NULL) || !w) { printf("The source can't be written: error %lu\n", GetLastError()); exit(1); }
            left -= w;
        }
        FlushFileBuffers(h);
        CloseHandle(h);
    }
}

static int by_value(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }

/* Prints the times of the shell [1] and the fast engine [0], and gives how many times faster the fast engine is. */
static double print_times(const char *what, double t[2][RUNS], Count c) {
    printf("  %-20s shell", what);
    for (int i = 0; i < RUNS; i++) printf(" %6.2f", t[1][i]);
    printf(" s   fast");
    for (int i = 0; i < RUNS; i++) printf(" %6.2f", t[0][i]);
    qsort(t[0], RUNS, sizeof(double), by_value);
    qsort(t[1], RUNS, sizeof(double), by_value);
    double times = t[1][RUNS / 2] / t[0][RUNS / 2];
    printf(" s   %.2f times, %.0f and %.0f MB/s\n", times, c.bytes / MB / t[1][RUNS / 2], c.bytes / MB / t[0][RUNS / 2]);
    return times;
}

/* Copies a folder with each engine and prints the times. The value is how many times faster the fast engine is. */
static double compare(const char *name, const wchar_t *from, const wchar_t *to) {
    static const int order[RUNS * 2] = { 1, 0, 0, 1, 1, 0 };
    double t[2][RUNS], w[2][RUNS];                                  /* with the flush, and only the job */
    int n[2] = { 0 };
    Count c = { 0 };
    for (int i = 0; i < RUNS * 2; i++) {
        int shell = order[i];
        OpsResult r = { 0 };
        const wchar_t *paths[1] = { from }, *dirs[1] = { to }, *names[1] = { L"copy" };
        wchar_t made[1024];
        swprintf(made, 1024, L"%ls\\copy", to);
        walk(from, drop_one, NULL);
        Sleep(300);
        ops_use_shell(shell != 0);
        double a = now();
        OpsJob *j = ops_transfer(paths, dirs, names, 1, false, OPS_KEEP_BOTH, NULL, NULL);
        while (!ops_finished(j, &r)) Sleep(1);
        w[shell][n[shell]] = now() - a;
        Count k = { 0 };
        walk(made, flush_one, &k);
        t[shell][n[shell]++] = now() - a;
        ops_free(j);
        if (r.done != 1 || r.missing) printf("  %s engine: done %d, missing %d, error 0x%08x\n", shell ? "shell" : "fast", r.done, r.missing, r.error);
        if (i && (k.files != c.files || k.bytes != c.bytes)) printf("  the engines made different copies: %d and %d files\n", c.files, k.files);
        c = k;
        wipe(made);
    }
    printf("%-22s %6d files %8.0f MB\n", name, c.files, c.bytes / MB);
    print_times("the job", w, c);
    double times = print_times("with the flush", t, c);
    fflush(stdout);
    return times;
}

int wmain(int argc, wchar_t **argv) {
    bool tree = argc == 4 && !wcscmp(argv[1], L"--tree");
    wchar_t from[1024], to[1024], p[1100];
    if (!tree && argc < 3) { printf("bench_copy <source folder> <target folder> [small] [medium] [large MB]\nbench_copy --tree <folder> <target folder>\n"); return 1; }
    swprintf(to, 1024, L"%ls\\conqueror-bench-%lu", argv[tree ? 3 : 2], GetCurrentProcessId());
    swprintf(from, 1024, L"%ls\\conqueror-bench-%lu-from", argv[1], GetCurrentProcessId());
    if (!CreateDirectoryW(to, NULL) || (!tree && !CreateDirectoryW(from, NULL))) { printf("The folder can't be made: error %lu\n", GetLastError()); return 1; }
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (tree) compare("tree", argv[2], to);
    else {
        int little = argc > 3 ? _wtoi(argv[3]) : 1000, medium = argc > 4 ? _wtoi(argv[4]) : 100, large = argc > 5 ? _wtoi(argv[5]) : 1024;
        struct { const char *name; const wchar_t *dir; int files; uint64_t size; } set[] = {
            { "small, 24 KB", L"small", little, 24 << 10 }, { "medium, 4 MB", L"medium", medium, 4 * MB }, { "one large file", L"large", 1, (uint64_t)large * MB } };
        for (int i = 0; i < 3; i++) {
            if (!set[i].files || !set[i].size) continue;
            swprintf(p, 1100, L"%ls\\%ls", from, set[i].dir);
            make(p, set[i].files, set[i].size);
            compare(set[i].name, p, to);
            wipe(p);
        }
        wipe(from);
    }
    wipe(to);
    return 0;
}
