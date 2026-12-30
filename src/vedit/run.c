/* run.c: starts ffmpeg or ffprobe and reads its two pipes (docs/plans/m13-video-edit.md, section 2.6).
 *
 * The child gets three handles only (plat_launch_helper): NUL as stdin and two pipes. One loop reads the two pipes
 * with plat_pipe_available, so no pipe blocks: a full stderr pipe would stop ffmpeg. */
#include "vedit.h"
#include "util.h"
#include "plat_base.h"
#include "plat_file.h"
#include "plat_launch.h"
#include "plat_proc.h"
#include "plat_sync.h"
#include "plat_time.h"

#include <stdlib.h>
#include <string.h>

enum { PIPE_SIZE = 1 << 16, CHUNK = 1 << 16, KILL_WAIT_MS = 2000, POLL_MS = 30 };

/* Keeps the last bytes of stderr in tail (a C string of tail_cap - 1 bytes at most). */
static void tail_add(char *tail, int tail_cap, int *len, const char *b, int n) {
    if (!tail || tail_cap < 2) return;
    int room = tail_cap - 1;
    if (n >= room) {
        memcpy(tail, b + n - room, (size_t)room);
        *len = room;
    } else {
        int keep = *len + n > room ? room - n : *len;
        if (keep < *len) memmove(tail, tail + (*len - keep), (size_t)keep);
        memcpy(tail + keep, b, (size_t)n);
        *len = keep + n;
    }
    tail[*len] = 0;
}

/* Reads what the pipe has now (at most a few chunks, so the other pipe also gets a turn). Returns the bytes read. */
static uint32_t drain(PlatFile *pipe, char *buf, VeditOutFn out, void *user, char *tail, int tail_cap, int *tail_len) {
    uint32_t total = 0;
    for (int round = 0; round < 16; round++) {
        uint32_t avail = 0, got = 0;
        if (!plat_pipe_available(pipe, &avail) || avail == 0) break;
        if (!plat_file_read(pipe, buf, avail < CHUNK ? avail : CHUNK, &got) || got == 0) break;
        if (out) out(user, buf, (int)got);
        else tail_add(tail, tail_cap, tail_len, buf, (int)got);
        total += got;
    }
    return total;
}

static wchar_t *make_cmdline(const wchar_t *exe, const wchar_t *const *argv, int argc, int *cap_out) {
    size_t need = wcslen(exe) * 2 + 8;
    for (int i = 0; i < argc; i++) need += wcslen(argv[i] ? argv[i] : L"") * 2 + 4;
    /* The estimate is the worst case (each character escaped). The limit of a command line on Windows is 32767
     * characters: win_arg_append fails when the real line is longer than the buffer. */
    if (need > 32768) need = 32768;
    int cap = (int)need;
    wchar_t *cl = malloc(sizeof(wchar_t) * (size_t)cap);
    if (!cl) return NULL;
    int n = 0;
    cl[0] = 0;
    bool ok = win_arg_append(cl, cap, &n, exe);
    for (int i = 0; ok && i < argc; i++) ok = win_arg_append(cl, cap, &n, argv[i] ? argv[i] : L"");
    if (!ok) { free(cl); return NULL; }
    *cap_out = cap;
    return cl;
}

bool vedit_run_fits(const wchar_t *exe, const wchar_t *const *argv, int argc) {
    int cap;
    wchar_t *cl = make_cmdline(exe, argv, argc, &cap);
    free(cl);
    return cl != NULL;
}

static int run_core(const wchar_t *exe, const wchar_t *const *argv, int argc, const wchar_t *cwd, unsigned flags,
                    VeditOutFn out, VeditPidFn pid_fn, void *user, volatile long *stop, char *err_tail, int err_cap,
                    uint32_t timeout_ms) {
    int tail_len = 0;
    if (err_tail && err_cap > 0) err_tail[0] = 0;
    if (!exe || !exe[0]) return -1;
    if (stop && *stop) return -1;

    int cap = 0;
    wchar_t *cl = make_cmdline(exe, argv, argc, &cap);
    char *buf = malloc(CHUNK);
    PlatFile *out_r = NULL, *out_w = NULL, *err_r = NULL, *err_w = NULL, *nul = NULL;
    PlatProc *proc = NULL;
    bool ok = cl && buf;
    if (ok) ok = plat_pipe(&out_r, &out_w, PIPE_SIZE, false, true) && plat_pipe(&err_r, &err_w, PIPE_SIZE, false, true);
    if (ok) {
        nul = plat_file_open(PL("NUL"), PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT);
        ok = nul != NULL;
    }
    if (ok) {
        uint32_t pf = PLAT_PROC_NO_WINDOW | PLAT_PROC_KILL_ON_CLOSE | PLAT_PROC_INHERIT;
        if (flags & VEDIT_RUN_LOW_PRIORITY) pf |= PLAT_PROC_LOW_PRIORITY;
        wchar_t exe_api[VEDIT_PATH + 8];
        path_for_api(exe_api, (int)(sizeof exe_api / sizeof exe_api[0]), exe);
        /* Windows starts no program in a folder with a longer path. All paths in argv are full: only the text of a title
         * needs the folder. */
        if (cwd && PLAT_ROOT_LEN != 1 && wcslen(cwd) > 256) cwd = NULL;
        PlatProcSpec spec = { .exe = exe_api, .cmdline = cl, .cwd = cwd, .flags = pf,
                              .std_in = nul, .std_out = out_w, .std_err = err_w };
        bool create_failed = false;
        proc = plat_launch_helper(&spec, &create_failed);
        ok = proc != NULL;
        if (!ok) { const char *m = "The program didn't start."; tail_add(err_tail, err_cap, &tail_len, m, (int)strlen(m)); }
    }
    /* Only the child keeps the write ends now: the pipes break when it ends. */
    if (out_w) plat_file_close(out_w);
    if (err_w) plat_file_close(err_w);
    if (nul) plat_file_close(nul);
    free(cl);

    int result = -1;
    if (ok) {
        if (pid_fn) pid_fn(user, plat_proc_id(proc));
        bool stopped = false;
        uint64_t deadline = timeout_ms ? plat_ticks_ms() + timeout_ms : 0;
        for (;;) {
            uint32_t n = drain(out_r, buf, out, user, NULL, 0, NULL);
            n += drain(err_r, buf, NULL, NULL, err_tail, err_cap, &tail_len);
            if (stop && *stop) { stopped = true; break; }
            if (deadline && plat_ticks_ms() > deadline) { stopped = true; break; }
            uint32_t code = 0;
            if (plat_proc_exit_code(proc, &code)) {
                /* It ended: read the bytes that are still in the pipes. */
                while (!(stop && *stop) &&
                       drain(out_r, buf, out, user, NULL, 0, NULL) + drain(err_r, buf, NULL, NULL, err_tail, err_cap, &tail_len)) {}
                result = code > 0x7FFFFFFFu ? 0x7FFFFFFF : (int)code;
                break;
            }
            if (n == 0) {
                void *obj = proc;
                plat_wait_any(&obj, 1, POLL_MS);
            }
        }
        if (stopped) {
            /* ffmpeg can start other programs: end all of them, the deepest first */
            plat_proc_kill_tree(proc, 1);
            plat_wait(proc, KILL_WAIT_MS);
            result = -1;
        }
        if (pid_fn) pid_fn(user, 0);
    }
    if (out_r) plat_file_close(out_r);
    if (err_r) plat_file_close(err_r);
    if (proc) plat_proc_free(proc);   /* PLAT_PROC_KILL_ON_CLOSE: the process can not stay */
    free(buf);
    return result;
}

int vedit_run_pid(const wchar_t *exe, const wchar_t *const *argv, int argc, const wchar_t *cwd, unsigned flags,
                  VeditOutFn out, VeditPidFn pid_fn, void *user, volatile long *stop, char *err_tail, int err_cap) {
    return run_core(exe, argv, argc, cwd, flags, out, pid_fn, user, stop, err_tail, err_cap, 0);
}

int vedit_run_timed(const wchar_t *exe, const wchar_t *const *argv, int argc, uint32_t timeout_ms,
                    volatile long *stop, char *err_tail, int err_cap) {
    return run_core(exe, argv, argc, NULL, VEDIT_RUN_LOW_PRIORITY, NULL, NULL, NULL, stop, err_tail, err_cap,
                    timeout_ms ? timeout_ms : 1);
}

int vedit_run_ex(const wchar_t *exe, const wchar_t *const *argv, int argc, const wchar_t *cwd, unsigned flags,
                 VeditOutFn out, void *user, volatile long *stop, char *err_tail, int err_cap) {
    return vedit_run_pid(exe, argv, argc, cwd, flags, out, NULL, user, stop, err_tail, err_cap);
}

int vedit_run(const wchar_t *exe, const wchar_t *const *argv, int argc, const wchar_t *cwd,
              VeditOutFn out, void *user, volatile long *stop, char *err_tail, int err_cap) {
    return vedit_run_ex(exe, argv, argc, cwd, 0, out, user, stop, err_tail, err_cap);
}
