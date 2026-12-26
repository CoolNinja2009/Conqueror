/* Measures how long a file manager needs from its start until the picture of an open folder is complete. Windows only, and not a ctest.
 *
 *   bench_open <runs> <folder> [<folder>...] -- <program> [<program>...]
 *
 * The programs take turns, so other work on the PC has the same effect on all. The time starts before CreateProcess and ends at the last
 * change of the window, after 500 ms without a change (RustyFiles has the same rule in its speed test). "window" is the first moment
 * with a visible window, "files" and "ready" are the first
 * moment from which the middle of the file list, and the whole window, look like the end: no colour is more than 4 of 255 away. An
 * exact comparison ("settled") also sees the change from one renderer to another, which nobody can see.  The first run of each pair only warms the file cache and does not count. All programs get the environment of the
 * caller, so set CONQUEROR_STATE_DIR or RUSTYFILES_CONFIG_DIR first. The memory is the private working set of the window's process.
 * Liquid takes its window out of screen captures while it reads the desktop behind it. A capture is black then, but the screen is not. The
 * tool skips these moments, and "hidden" is their total time: a change of the picture in that time gets the time of its end.
 * BENCH_RESET is a command that runs before each start, to put the state folders back: without it, each start adds a tab.
 * A program can stay in the background after the close of its window. The tool ends such a process that it started, so each start is
 * cold. With BENCH_KEEP=1 the process stays, and the next starts are warm (the line says "warm"). End it by hand after that. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <windows.h>
#include <psapi.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define WIDE 1200
#define HIGH 800
#define QUIET 500.0
#define LIMIT 30000.0

typedef struct Find { const wchar_t *exe; HWND before[512]; int n; HWND found; } Find;
typedef struct Result { double window, files, ready, settled, mb, hidden; bool warm; } Result;

#define SHOTS 96
static struct { double t; uint32_t *px; } shots[SHOTS];     /* each changed picture of one start */
static int shot_count;

static bool alike(const uint32_t *a, const uint32_t *b, int x0, int y0, int x1, int y1) {
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            uint32_t p = a[y * WIDE + x], q = b[y * WIDE + x];
            if (((p ^ q) & 0xFFFFFF) == 0) continue;
            for (int s = 0; s < 24; s += 8) if (abs((int)(p >> s & 255) - (int)(q >> s & 255)) > 4) return false;
        }
    return true;
}

static double from_when(int x0, int y0, int x1, int y1) {
    int i = shot_count - 1;
    while (i > 0 && alike(shots[i - 1].px, shots[shot_count - 1].px, x0, y0, x1, y1)) i--;
    return shot_count ? shots[i].t : 0;
}

static double now(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return 1000.0 * (double)t.QuadPart / (double)f.QuadPart;
}

static bool runs_exe(HWND h, const wchar_t *exe) {
    DWORD pid = 0, n = MAX_PATH * 2;
    wchar_t path[MAX_PATH * 2];
    GetWindowThreadProcessId(h, &pid);
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return false;
    bool same = QueryFullProcessImageNameW(p, 0, path, &n) && !_wcsicmp(path, exe);
    CloseHandle(p);
    return same;
}

static BOOL CALLBACK each_window(HWND h, LPARAM lp) {
    Find *f = (Find *)lp;
    RECT r;
    if (!IsWindowVisible(h) || !GetWindowRect(h, &r) || r.right - r.left < 400 || r.bottom - r.top < 300) return TRUE;
    for (int i = 0; i < f->n; i++) if (f->before[i] == h) return TRUE;
    if (!runs_exe(h, f->exe)) return TRUE;
    f->found = h;
    return FALSE;
}

static BOOL CALLBACK count_window(HWND h, LPARAM lp) {
    Find *f = (Find *)lp;
    if (IsWindowVisible(h) && f->n < 512) f->before[f->n++] = h;
    return TRUE;
}

static double private_mb(DWORD pid) {
    HANDLE p = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    PROCESS_MEMORY_COUNTERS_EX2 m = { .cb = sizeof m };
    if (!p) return 0;
    BOOL ok = GetProcessMemoryInfo(p, (PROCESS_MEMORY_COUNTERS *)&m, sizeof m);
    CloseHandle(p);
    return ok ? (double)m.PrivateWorkingSetSize / 1048576.0 : 0;
}

/* BENCH_TRACE=<folder>: each changed picture as <folder>\\<milliseconds>.bmp */
static void trace(const uint64_t *bits, double t) {
    char path[600];
    BITMAPINFOHEADER h = { sizeof h, WIDE, -HIGH, 1, 32, BI_RGB };
    BITMAPFILEHEADER f = { .bfType = 0x4D42, .bfSize = sizeof f + sizeof h + WIDE * HIGH * 4, .bfOffBits = sizeof f + sizeof h };
    snprintf(path, sizeof path, "%s\\%05.0f.bmp", getenv("BENCH_TRACE"), t);
    FILE *o = fopen(path, "wb");
    if (!o) return;
    fwrite(&f, sizeof f, 1, o); fwrite(&h, sizeof h, 1, o); fwrite(bits, WIDE * HIGH * 4, 1, o);
    fclose(o);
}

static bool measure(const wchar_t *exe, const wchar_t *folder, Result *out) {
    static uint64_t *bits;
    static HDC dc;
    if (!dc) {
        BITMAPINFO bi = { .bmiHeader = { sizeof(BITMAPINFOHEADER), WIDE, -HIGH, 1, 32, BI_RGB } };
        dc = CreateCompatibleDC(NULL);
        SelectObject(dc, CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0));
    }
    Find f = { .exe = exe };
    EnumWindows(count_window, (LPARAM)&f);
    wchar_t cmd[4096];
    swprintf(cmd, 4096, L"\"%ls\" \"%ls\"", exe, folder);
    if (getenv("BENCH_RESET")) system(getenv("BENCH_RESET"));
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    double t0 = now();
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return false;
    while (!f.found && now() - t0 < LIMIT) { EnumWindows(each_window, (LPARAM)&f); if (!f.found) Sleep(1); }
    bool ok = false;
    if (f.found) {
        DWORD pid = 0;
        GetWindowThreadProcessId(f.found, &pid);
        out->warm = pid != pi.dwProcessId;
        out->window = now() - t0;
        SetWindowPos(f.found, HWND_TOPMOST, 40, 40, WIDE, HIGH, SWP_NOACTIVATE);
        uint64_t last = 0;
        double change = out->window;
        shot_count = 0;
        for (;;) {
            double t = now() - t0;
            DWORD out_of_captures = 0;
            GetWindowDisplayAffinity(f.found, &out_of_captures);
            bool taken = !out_of_captures && PrintWindow(f.found, dc, 2 /* PW_RENDERFULLCONTENT */);
            if (taken) {        /* it can start while the picture is taken */
                GetWindowDisplayAffinity(f.found, &out_of_captures);
                taken = !out_of_captures;
            }
            if (out_of_captures) {
                Sleep(4);
                out->hidden += now() - t0 - t;
                if (t < LIMIT) continue;
            }
            if (taken) {
                uint64_t x = 0xcbf29ce484222325u;
                for (int i = 0; i < WIDE * HIGH / 2; i++) x = (x ^ bits[i]) * 0x100000001b3u;
                if (x != last) {
                    last = x, change = t;
                    if (shot_count == SHOTS) {      /* the oldest goes */
                        uint32_t *p = shots[0].px;
                        memmove(shots, shots + 1, (SHOTS - 1) * sizeof *shots);
                        shots[--shot_count].px = p;
                    }
                    if (!shots[shot_count].px) shots[shot_count].px = malloc(WIDE * HIGH * 4);
                    if (shots[shot_count].px) memcpy(shots[shot_count].px, bits, WIDE * HIGH * 4), shots[shot_count++].t = t;
                    if (getenv("BENCH_TRACE")) trace(bits, t);
                }
            }
            if (t - change >= QUIET || t > LIMIT) break;
            Sleep(4);
        }
        out->settled = change;
        out->files = from_when(250, 260, 850, 740);
        out->ready = from_when(0, 0, WIDE, HIGH);
        out->mb = private_mb(pid);
        ok = change < LIMIT;
        PostMessageW(f.found, WM_CLOSE, 0, 0);
        for (int i = 0; i < 200 && IsWindowVisible(f.found); i++) Sleep(10);
    }
    if (WaitForSingleObject(pi.hProcess, 3000) == WAIT_TIMEOUT && !getenv("BENCH_KEEP")) {
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 3000);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    Sleep(getenv("BENCH_KEEP") ? 1500 : 150);   /* a process for the next start gets ready */
    return ok;
}

static int up(const void *a, const void *b) { double d = *(const double *)a - *(const double *)b; return (d > 0) - (d < 0); }

int wmain(int argc, wchar_t **argv) {
    int runs = argc > 1 ? _wtoi(argv[1]) : 0, dash = 2;
    while (dash < argc && wcscmp(argv[dash], L"--")) dash++;
    if (runs < 1 || runs > 100 || dash >= argc - 1) { puts("bench_open <runs> <folder>... -- <program>..."); return 2; }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    setvbuf(stdout, NULL, _IONBF, 0);
    int apps = argc - dash - 1;
    double (*v)[6][100] = calloc((size_t)apps, sizeof *v);
    for (int d = 2; d < dash; d++) {
        int *n = calloc((size_t)apps, sizeof *n);
        bool *warm = calloc((size_t)apps, sizeof *warm);
        for (int r = 0; r <= runs; r++)
            for (int k = 0; k < apps; k++) {
                int a = r % 2 ? apps - 1 - k : k;
                Result x = { 0 };
                if (!measure(argv[dash + 1 + a], argv[d], &x)) { printf("  failed: %ls\n", argv[dash + 1 + a]); continue; }
                if (!r) continue;
                v[a][0][n[a]] = x.window; v[a][1][n[a]] = x.settled; v[a][3][n[a]] = x.files; v[a][4][n[a]] = x.ready; v[a][5][n[a]] = x.hidden; v[a][2][n[a]++] = x.mb;
                warm[a] = x.warm;
            }
        const wchar_t *leaf = wcsrchr(argv[d], L'\\');
        for (int a = 0; a < apps; a++) {
            const wchar_t *name = wcsrchr(argv[dash + 1 + a], L'\\');
            if (!n[a]) continue;
            for (int i = 0; i < 6; i++) qsort(v[a][i], (size_t)n[a], sizeof(double), up);
            printf("%-14ls %-16ls %-4s window %5.0f  files %5.0f  ready %5.0f  settled %6.0f (min %.0f, max %.0f) ms  %5.0f MB  hidden %.0f\n", leaf ? leaf + 1 : argv[d], name ? name + 1 : L"?",
                   warm[a] ? "warm" : "cold", v[a][0][n[a] / 2], v[a][3][n[a] / 2], v[a][4][n[a] / 2], v[a][1][n[a] / 2], v[a][1][0], v[a][1][n[a] - 1], v[a][2][n[a] / 2], v[a][5][n[a] / 2]);
        }
        free(n); free(warm);
    }
    return 0;
}
