/* runout.c: see runout.h. */
#include "runout.h"

#include <stdlib.h>
#include <string.h>

#include "play/vis_feed.h"
#include "plat/plat_file.h"
#include "plat/plat_launch.h"
#include "plat/plat_proc.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"

#define STEP 15   /* ms between two looks at the pipes */

/* Reads what is there now. False when the pipe ended. *got: something came. */
static bool take(PlatFile *f, char *chunk, uint32_t room, uint32_t *got) {
    uint32_t there = 0;
    *got = 0;
    if (!plat_pipe_available(f, &there)) return false;
    return !there || plat_file_read(f, chunk, there < room ? there : room, got);
}

static RunEnd run(const wchar_t *const *args, int n, bool soon, size_t max, uint32_t timeout_ms, bool (*stop)(void *ctx), void *ctx, RunOut *out) {
    *out = (RunOut){ 0 };
    int cap = 64, len = 0;
    for (int i = 0; i < n; i++) cap += (int)wcslen(args[i]) * 2 + 4;
    wchar_t *line = malloc(sizeof *line * (size_t)cap);
    char *chunk = malloc(65536);
    bool ok = line && chunk && n > 0;
    for (int i = 0; ok && i < n; i++) ok = vis_arg_append(line, cap, &len, args[i]);
    PlatFile *rd = NULL, *wr = NULL, *erd = NULL, *ewr = NULL, *in = NULL;
    ok = ok && plat_pipe(&rd, &wr, 1 << 16, false, true) && plat_pipe(&erd, &ewr, 1 << 14, false, true) &&
         (in = plat_file_open(PL("NUL"), PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT)) != NULL;
    PlatProc *proc = NULL;
    if (ok) {
        PlatProcSpec spec = { .exe = args[0], .cmdline = line, .flags = PLAT_PROC_NO_WINDOW | (soon ? 0 : PLAT_PROC_LOW_PRIORITY) | PLAT_PROC_KILL_ON_CLOSE | PLAT_PROC_INHERIT,
                              .std_in = in, .std_out = wr, .std_err = ewr };
        bool failed = false;
        proc = plat_launch_helper(&spec, &failed);
    }
    if (wr) plat_file_close(wr);
    if (ewr) plat_file_close(ewr);
    if (in) plat_file_close(in);
    free(line);

    RunEnd end = proc ? RUN_ENDED : RUN_NOT_STARTED;
    bool open = proc != NULL, eopen = open, ended = false;
    size_t room = 0, errors = 0;
    for (uint64_t start = plat_ticks_ms(); proc && end == RUN_ENDED;) {
        uint32_t got = 0, egot = 0;
        ended = ended || plat_proc_exit_code(proc, &out->code);   /* before the look at the pipes: the last bytes are there then */
        if (open) open = take(rd, chunk, 65536, &got);
        if (got) {
            if (out->size + got > max) { end = RUN_TOO_LONG; break; }
            if (out->size + got + 1 > room) {
                room = (out->size + got) * 2 + 1;
                char *more = realloc(out->text, room);
                if (!more) { end = RUN_TOO_LONG; break; }
                out->text = more;
            }
            memcpy(out->text + out->size, chunk, got);
            out->size += got;
        }
        if (eopen) eopen = take(erd, chunk, 1024, &egot);
        if (egot) {
            size_t cut = errors + egot > sizeof out->errors - 1 ? errors + egot - (sizeof out->errors - 1) : 0;
            memmove(out->errors, out->errors + cut, errors - cut);
            memcpy(out->errors + errors - cut, chunk, egot);
            errors += egot - cut;
        }
        if (got || egot) continue;
        if (ended) break;   /* a program that it started can keep the pipes open */
        if (stop && stop(ctx)) end = RUN_STOPPED;
        else if (plat_ticks_ms() - start > timeout_ms) end = RUN_TOO_LONG;
        else plat_sleep(STEP);
    }
    if (proc) {
        if (end != RUN_ENDED) plat_proc_kill_tree(proc, 1);
        plat_proc_free(proc);
    }
    if (rd) plat_file_close(rd);
    if (erd) plat_file_close(erd);
    free(chunk);
    if (out->text) out->text[out->size] = 0;
    return end;
}

RunEnd run_output(const wchar_t *const *args, int n, size_t max, uint32_t timeout_ms, bool (*stop)(void *ctx), void *ctx, RunOut *out) {
    return run(args, n, false, max, timeout_ms, stop, ctx, out);
}
RunEnd run_output_soon(const wchar_t *const *args, int n, size_t max, uint32_t timeout_ms, bool (*stop)(void *ctx), void *ctx, RunOut *out) {
    return run(args, n, true, max, timeout_ms, stop, ctx, out);
}
