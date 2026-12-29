/* winclean_admin.c: the real Windows for wc_serve (src/winclean.h). ConquerorAdmin.exe only.
 *
 * It starts only the programs of wc_command, each with its full path in the system folder. It never deletes a file itself. The tests use
 * a false WcHost: this file has not run on a real PC with administrator rights (docs/notes/testing.md has the steps). */
#include "win.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../winclean.h"
#include "../plat_file.h"
#include "../plat_launch.h"
#include "../plat_proc.h"
#include "../plat_safety.h"
#include "../plat_sync.h"
#include "disks_engine.h"
#include "winclean_admin.h"

typedef struct Real { PlatFile *in, *out; char buf[2048]; size_t n; } Real;

static bool read_line(void *user, char *out, size_t cap) {
    Real *r = user;
    for (;;) {
        char *e = memchr(r->buf, '\n', r->n);
        if (e) {
            size_t l = (size_t)(e - r->buf);
            bool fits = l < cap;
            if (fits) { memcpy(out, r->buf, l); out[l] = 0; }
            r->n -= l + 1;
            memmove(r->buf, e + 1, r->n);
            if (fits) return true;
            continue;
        }
        uint32_t got = 0;
        if (r->n == sizeof r->buf || !plat_file_read(r->in, r->buf + r->n, (uint32_t)(sizeof r->buf - r->n), &got) || !got) return false;
        r->n += got;
    }
}

static bool write_line(void *user, const char *line) {
    Real *r = user;
    return plat_file_write_all(r->out, line, strlen(line)) && plat_file_write_all(r->out, "\n", 1);
}

static bool run(void *user, const wchar_t *exe, const wchar_t *args, WcLineFn line, void *line_user, uint32_t *exit_code) {
    (void)user;
    wchar_t sys[MAX_PATH], full[MAX_PATH * 2], cmd[MAX_PATH * 2 + 1024];
    UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    if (swprintf_s(full, MAX_PATH * 2, L"%ls\\%ls", sys, exe) < 0 || swprintf_s(cmd, MAX_PATH * 2 + 1024, L"\"%ls\" %ls", full, args) < 0) return false;
    PlatFile *from = NULL, *to = NULL;
    if (!plat_pipe(&from, &to, 1 << 16, false, true)) return false;
    PlatFile *nul = plat_file_open(L"NUL", PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT);
    /* The user can change the environment of this process, also with the setting COR_PROFILER, which puts a DLL into PowerShell. So the tools
     * get a fixed one, and PSModulePath names only the modules of Windows. */
    wchar_t *env = wd_engine_env();
    PlatProcSpec spec = { .exe = full, .cmdline = cmd, .cwd = sys, .env = env, .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_INHERIT | PLAT_PROC_UNICODE_ENV,
                          .std_in = nul, .std_out = to, .std_err = to };
    PlatProc *p = nul && env ? plat_proc_start(&spec) : NULL;
    free(env);
    plat_file_close(to);
    if (nul) plat_file_close(nul);
    if (p) {
        char buf[1024], text[1024];
        size_t len = 0;
        uint32_t got = 0;
        while (plat_file_read(from, buf, sizeof buf, &got) && got)
            for (uint32_t i = 0; i < got; i++) {      /* DISM ends a line of its progress with \r only */
                if (buf[i] == '\n' || buf[i] == '\r') { text[len] = 0; if (len) line(text, line_user); len = 0; }
                else if (len + 1 < sizeof text) text[len++] = buf[i];
            }
        text[len] = 0;
        if (len) line(text, line_user);
        plat_wait(p, PLAT_FOREVER);
        if (!plat_proc_exit_code(p, exit_code)) *exit_code = ERROR_GEN_FAILURE;
        plat_proc_free(p);
    }
    plat_file_close(from);
    return p != NULL;
}

static bool system_root(wchar_t root[8]) {
    wchar_t w[MAX_PATH];
    UINT n = GetSystemWindowsDirectoryW(w, MAX_PATH);
    if (n < 3 || n >= MAX_PATH || w[1] != L':') return false;
    root[0] = w[0]; root[1] = L':'; root[2] = L'\\'; root[3] = 0;
    return true;
}

static bool previous_path(wchar_t *out) {
    wchar_t root[8];
    return system_root(root) && swprintf_s(out, MAX_PATH, L"%lsWindows.old", root) > 0;
}

static bool previous_there(void *user) {
    (void)user;
    wchar_t p[MAX_PATH];
    DWORD a = previous_path(p) ? GetFileAttributesW(p) : INVALID_FILE_ATTRIBUTES;
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT);
}

/* The bytes of all files below dir. It reads names only, and it never goes into a link. */
static uint64_t bytes_below(const wchar_t *dir, int depth) {
    size_t cap = wcslen(dir) + 300;
    wchar_t *p = malloc(cap * sizeof *p);
    uint64_t sum = 0;
    WIN32_FIND_DATAW d;
    if (!p) return 0;
    swprintf_s(p, cap, L"%ls\\*", dir);
    HANDLE h = FindFirstFileExW(p, FindExInfoBasic, &d, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L"..") || (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) sum += (uint64_t)d.nFileSizeHigh << 32 | d.nFileSizeLow;
            else if (depth < 128) { swprintf_s(p, cap, L"%ls\\%ls", dir, d.cFileName); sum += bytes_below(p, depth + 1); }
        } while (FindNextFileW(h, &d));
        FindClose(h);
    }
    free(p);
    return sum;
}

static uint64_t previous_bytes(void *user) {
    (void)user;
    wchar_t p[MAX_PATH], longp[MAX_PATH + 8];
    if (!previous_path(p)) return 0;
    swprintf_s(longp, MAX_PATH + 8, L"\\\\?\\%ls", p);
    return bytes_below(longp, 0);
}

static uint64_t free_bytes(void *user) {
    (void)user;
    wchar_t root[8];
    ULARGE_INTEGER f;
    return system_root(root) && GetDiskFreeSpaceExW(root, NULL, NULL, &f) ? f.QuadPart : 0;
}

uint32_t windows_session(const wchar_t *pipe) {
    wchar_t name[256];
    if (!plat_is_elevated()) return ERROR_ELEVATION_REQUIRED;
    if (wcslen(pipe) + 5 >= 256) return ERROR_INVALID_NAME;
    Real *r = calloc(1, sizeof *r);
    if (!r) return ERROR_NOT_ENOUGH_MEMORY;
    swprintf_s(name, 256, L"%ls-out", pipe);
    r->out = plat_admin_pipe_open(name, true);
    uint32_t e = r->out ? 0 : GetLastError();
    if (!e) {
        swprintf_s(name, 256, L"%ls-in", pipe);
        r->in = plat_admin_pipe_open(name, false);
        e = r->in ? 0 : GetLastError();
    }
    if (!e) {
        WcHost h = { r, read_line, write_line, run, previous_there, previous_bytes, free_bytes };
        wc_serve(&h);
    }
    if (r->in) plat_file_close(r->in);
    if (r->out) plat_file_close(r->out);
    free(r);
    return e;
}
