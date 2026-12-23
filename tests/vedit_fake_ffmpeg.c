/* vedit_fake_ffmpeg.c: a small program that acts as ffmpeg for the failure tests of the export
 * (tests/test_vedit_export.c, docs/plans/m13-export.md, section 2.8). It is built only for the tests.
 *
 * It takes the arguments of one export step. The last argument is the output. The variable VEDIT_FAKE_MODE gives
 * the mode:
 *   nospace  Writes 1 MB to the output and progress lines, prints "No space left on device" to stderr, ends with
 *            code 1.
 *   hang     Writes progress lines and a part of the output, starts one copy of itself in mode "child", and waits
 *            for ever.
 *   child    Writes its process id to the file in VEDIT_FAKE_PIDS and waits for ever.
 *   crash    Writes 1 MB, then ends at once with code 3 (as a kill from outside).
 *   noout    Ends with code 0 and makes no output.
 * Each mode adds its process id to the file in VEDIT_FAKE_PIDS (one number on each line), when the variable is set.
 * The hang mode also adds the process id of its child before it writes progress lines. */
#ifdef _WIN32
#include <windows.h>
#else
#include "posix/win.h"
#endif
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

/* Adds a process id to the file in VEDIT_FAKE_PIDS. */
static void add_pid(DWORD pid) {
    wchar_t path[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"VEDIT_FAKE_PIDS", path, MAX_PATH * 2);
    if (n == 0 || n >= MAX_PATH * 2) return;
    for (int i = 0; i < 100; i++) {   /* the parent and the child can write at the same time */
        HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            char line[32];
            int len = snprintf(line, sizeof line, "%lu\n", (unsigned long)pid);
            DWORD w;
            WriteFile(h, line, (DWORD)len, &w, NULL);
            CloseHandle(h);
            return;
        }
        Sleep(10);
    }
}

/* Writes bytes of zeros to a new file (it fails when the name is there, as ffmpeg -n does). */
static bool write_out(const wchar_t *path, DWORD bytes) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    static char zeros[1 << 16];
    bool ok = true;
    while (ok && bytes > 0) {
        DWORD n = bytes < sizeof zeros ? bytes : (DWORD)sizeof zeros, w = 0;
        ok = WriteFile(h, zeros, n, &w, NULL) && w == n;
        bytes -= n;
    }
    CloseHandle(h);
    return ok;
}

static void progress(long long out_us, bool end) {
    printf("out_time_us=%lld\nout_time_ms=%lld\nspeed=1.00x\nprogress=%s\n", out_us, out_us,
           end ? "end" : "continue");
    fflush(stdout);
}

static void wait_for_ever(void) {
    for (;;) Sleep(INFINITE);
}

/* Starts a copy of this program in mode "child", without handles. Returns its process id, or 0. */
static DWORD start_child(void) {
    wchar_t self[MAX_PATH * 2], cmd[MAX_PATH * 2 + 16];
    DWORD n = GetModuleFileNameW(NULL, self, MAX_PATH * 2);
    if (n == 0 || n >= MAX_PATH * 2) return 0;
    _snwprintf(cmd, MAX_PATH * 2 + 16, L"\"%ls\" child", self);
    cmd[MAX_PATH * 2 + 15] = 0;
    if (!SetEnvironmentVariableW(L"VEDIT_FAKE_MODE", L"child")) return 0;
    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(self, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return 0;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return pi.dwProcessId;
}

int wmain(int argc, wchar_t **argv) {
    wchar_t mode[32];
    DWORD n = GetEnvironmentVariableW(L"VEDIT_FAKE_MODE", mode, 32);
    if (n == 0 || n >= 32) {
        fprintf(stderr, "vedit_fake_ffmpeg: VEDIT_FAKE_MODE is not set\n");
        return 2;
    }
    add_pid(GetCurrentProcessId());
    if (!wcscmp(mode, L"child")) wait_for_ever();

    const wchar_t *out = argc > 1 ? argv[argc - 1] : NULL;
    if (!wcscmp(mode, L"noout")) {
        progress(0, true);
        return 0;
    }
    if (!out) {
        fprintf(stderr, "vedit_fake_ffmpeg: no output argument\n");
        return 2;
    }
    if (!wcscmp(mode, L"nospace")) {
        write_out(out, 1u << 20);
        progress(500000, false);
        progress(1000000, false);
        fprintf(stderr, "[out#0/mp4 @ 0000000000000000] Error writing trailer: No space left on device\n");
        fflush(stderr);
        return 1;
    }
    if (!wcscmp(mode, L"hang")) {
        write_out(out, 64u * 1024);
        DWORD child = start_child();
        if (child) add_pid(child);
        progress(500000, false);
        progress(1000000, false);
        wait_for_ever();
    }
    if (!wcscmp(mode, L"crash")) {
        write_out(out, 1u << 20);
        progress(1000000, false);
        TerminateProcess(GetCurrentProcess(), 3);
        return 3;
    }
    fprintf(stderr, "vedit_fake_ffmpeg: unknown mode\n");
    return 2;
}

#ifndef _WIN32
int main(int argc, char **argv) { return wmain(argc, wx_args(argc, argv)); }
#endif
