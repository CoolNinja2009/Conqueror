/* disks_session.c: Conqueror's end of a disk session on Windows (plat_disks.h). It starts ConquerorAdmin.exe with `disks <pipe name>`,
 * which shows the UAC prompt, and moves the lines of docs/notes/disks-protocol.md through two named pipes. Conqueror is the server of the
 * pipes. Each pipe accepts only the process that this file started. The other end is disks_admin.c.
 *
 * Tests: with CONQUEROR_DISKS_PLAIN=1 the helper starts without a prompt and without new rights. Only then CONQUEROR_DISKS_ADMIN can
 * name the program. */
#include "win.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_disks.h"
#include "../plat_file.h"
#include "../plat_paths.h"
#include "../plat_pipe_client.h"
#include "../plat_proc.h"
#include "../plat_safety.h"
#include "../plat_sync.h"
#include "../plat_time.h"

enum { LINE_CAP = 1 << 20, ASK_CAP = 65536 };       /* DISK_LINE_CAP and DISK_ASK_CAP of disks_sess.h */

struct PlatDiskSession {
    PlatProc *proc;
    PlatFile *out, *in;           /* of the helper: this side reads out and writes in */
    size_t len;
    bool ended;
    char buf[LINE_CAP + 1];
};

/* A file in the folder of this program. */
static bool beside(const wchar_t *name, wchar_t *out, int cap) {
    DWORD n = GetModuleFileNameW(NULL, out, (DWORD)cap);
    wchar_t *slash = n && n < (DWORD)cap ? wcsrchr(out, L'\\') : NULL;
    if (!slash || (size_t)(slash - out) + wcslen(name) + 2 > (size_t)cap) return false;
    wcscpy(slash + 1, name);
    return true;
}

bool plat_disks_can_change(char *missing, int cap) {
    static const wchar_t *const names[] = { L"ConquerorAdmin.exe", L"partmove.exe", L"ssdclone.exe" };
    wchar_t path[1024];
    if (missing && cap > 0) missing[0] = 0;
    for (int i = 0; i < 3; i++) {
        DWORD a = beside(names[i], path, 1024) ? GetFileAttributesW(path) : INVALID_FILE_ATTRIBUTES;
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (missing && cap > 0) snprintf(missing, (size_t)cap, "%ls isn't in the folder of Conqueror.", names[i]);
        return false;
    }
    return true;
}

PlatDiskSession *plat_disks_session(void *owner, uint32_t *err) {
    uint32_t e = 0;
    wchar_t exe[1024], base[200], name[220], params[260];
    uint64_t rnd[2];
    bool plain = false;
    DWORD n = 0;
#ifdef CONQUEROR_DEV_TOOLS
    wchar_t flag[8];
    plain = GetEnvironmentVariableW(L"CONQUEROR_DISKS_PLAIN", flag, 8) == 1 && flag[0] == L'1';
    if (plain) n = GetEnvironmentVariableW(L"CONQUEROR_DISKS_ADMIN", exe, 1024);
#endif
    PlatDiskSession *s = calloc(1, sizeof *s);
    if (!s) e = ERROR_NOT_ENOUGH_MEMORY;
    else if ((!n || n >= 1024) && !beside(L"ConquerorAdmin.exe", exe, 1024)) e = ERROR_FILE_NOT_FOUND;
    else if (!plat_random(rnd, sizeof rnd)) e = ERROR_GEN_FAILURE;
    if (!e) {
        swprintf(name, 220, L"ConquerorDisks-%016llx%016llx", (unsigned long long)rnd[0], (unsigned long long)rnd[1]);
        if (!plat_pipe_name(name, base, 200)) e = ERROR_INVALID_NAME;
    }
    if (!e) {
        swprintf(name, 220, L"%ls-out", base);
        s->out = plat_admin_pipe(name, true);
        swprintf(name, 220, L"%ls-in", base);
        s->in = s->out ? plat_admin_pipe(name, false) : NULL;
        if (!s->in) e = GetLastError() ? GetLastError() : ERROR_GEN_FAILURE;
    }
    if (!e) {
        swprintf(params, 260, L"disks %ls", base);        /* the name has no space and no quote */
        s->proc = plat_start_elevated(exe, params, owner, plain, &e);
        if (!s->proc && !e) e = ERROR_GEN_FAILURE;
    }
    if (!e) {
        /* the helper connects at once, and it does nothing before both pipes are open */
        PlatFile *pipes[2] = { s->out, s->in };
        uint32_t pid = plat_proc_id(s->proc), code = 0;
        for (int i = 0; i < 2 && !e;) {
            int r = plat_admin_pipe_ready(pipes[i], pid);
            if (r > 0) { i++; continue; }
            bool ended = plat_proc_exit_code(s->proc, &code);
            if (ended) e = code ? code : ERROR_GEN_FAILURE;
            else if (r < 0) e = ERROR_PIPE_NOT_CONNECTED;
            else plat_wait(s->proc, 10);
        }
    }
    if (err) *err = e;
    if (!e) return s;
    plat_disks_close(s);
    return NULL;
}

bool plat_disks_send(PlatDiskSession *s, const char *line) {
    size_t n = line ? strlen(line) : 0;
    if (!s || !n || n >= ASK_CAP - 1 || strpbrk(line, "\r\n")) return false;
    char *b = malloc(n + 1);
    if (!b) return false;
    memcpy(b, line, n);
    b[n++] = '\n';
    size_t at = 0;
    while (at < n) {
        uint32_t done = 0;
        if (!plat_file_write(s->in, b + at, (uint32_t)(n - at), &done) || !done) break;
        at += done;
    }
    SecureZeroMemory(b, n);                     /* a request can have a password, and an answer a recovery key */
    free(b);
    return at == n;
}

int plat_disks_receive(PlatDiskSession *s, char *buf, int cap, uint32_t ms) {
    if (!s || !buf || cap < 2) return -1;
    uint64_t until = plat_ticks_ms() + ms;
    for (;;) {
        char *end = memchr(s->buf, '\n', s->len);
        if (end || s->len == LINE_CAP) {
            /* a line that is too long, or that has a NUL, gives a text that is not valid JSON: the caller ends the job */
            size_t n = end ? (size_t)(end - s->buf) : s->len, take = n < (size_t)cap - 1 ? n : (size_t)cap - 1;
            memcpy(buf, s->buf, take);
            if (take && buf[take - 1] == '\r') take--;
            buf[take] = 0;
            size_t used = end ? n + 1 : n;
            s->len -= used;
            memmove(s->buf, s->buf + used, s->len);
            SecureZeroMemory(s->buf + s->len, used);
            return 1;
        }
        if (s->ended) return -1;
        uint32_t there = 0, got = 0;
        if (!plat_pipe_available(s->out, &there)) { s->ended = true; continue; }
        if (there) {
            uint32_t want = (uint32_t)(LINE_CAP - s->len);
            if (!plat_file_read(s->out, s->buf + s->len, there < want ? there : want, &got) || !got) s->ended = true;
            else s->len += got;
            continue;
        }
        uint64_t now = plat_ticks_ms();
        if (now >= until) return 0;
        plat_wait(s->proc, until - now < 10 ? (uint32_t)(until - now) : 10);
        if (plat_proc_exit_code(s->proc, NULL) && !(plat_pipe_available(s->out, &there) && there)) s->ended = true;
    }
}

void plat_disks_close(PlatDiskSession *s) {
    if (!s) return;
    if (s->in) plat_file_close(s->in);          /* its end is the stop of a job. The helper waits for the safe place itself */
    if (s->out) plat_file_close(s->out);
    if (s->proc) plat_proc_free(s->proc);       /* no kill */
    SecureZeroMemory(s, sizeof *s);
    free(s);
}
