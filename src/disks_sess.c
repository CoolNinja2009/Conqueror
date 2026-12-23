/* disks_sess.c: the line transport of the Disks view (disks_sess.h). */
#include "disks_sess.h"

#include <stdlib.h>
#include <string.h>

#include "plat/plat_disks.h"
#include "plat/plat_file.h"
#include "plat/plat_launch.h"
#include "plat/plat_proc.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"
#include "util.h"

struct DiskSess {
    PlatDiskSession *plat;
    DiskChannel *channel;
    PlatProc *proc;
    PlatFile *in, *out;          /* to the program, from the program */
    char buf[DISK_LINE_CAP + 1];
    size_t len;
    bool skip;                   /* the rest of a line that was too long */
};

void disk_sess_close(DiskSess *s) {
    if (!s) return;
    if (s->plat) plat_disks_close(s->plat);
    if (s->channel) disk_channel_close(s->channel);
    if (s->in) plat_file_close(s->in);      /* the program sees the end of its input and stops at a safe place */
    if (s->out) plat_file_close(s->out);
    if (s->proc) plat_proc_free(s->proc);   /* never a kill: it can be in a write */
    free(s);
}

DiskSess *disk_sess_program(const wchar_t *exe, const wchar_t *args, uint32_t *err) {
    DiskSess *s = calloc(1, sizeof *s);
    wchar_t *cl = malloc(sizeof(wchar_t) * 4096);
    PlatFile *in_r = NULL, *out_w = NULL, *nul = NULL;
    int n = 0;
    bool ok = s && cl;
    if (ok) {
        cl[0] = 0;
        ok = win_arg_append(cl, 4096, &n, exe) && (!args || (n + wcslen(args) + 2 < 4096 && (wcscat(wcscat(cl, PL(" ")), args), true))) &&
             plat_pipe(&in_r, &s->in, DISK_LINE_CAP, true, false) && plat_pipe(&s->out, &out_w, DISK_LINE_CAP, false, true);
    }
    if (ok) {
        nul = plat_file_open(PL("NUL"), PLAT_OPEN_WRITE | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT);
        ok = nul != NULL;
    }
    if (ok) {
        PlatProcSpec spec = { .exe = exe, .cmdline = cl, .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_INHERIT,
                              .std_in = in_r, .std_out = out_w, .std_err = nul };
        bool create_failed = false;
        s->proc = plat_launch_helper(&spec, &create_failed);
        ok = s->proc != NULL;
    }
    if (!ok && err) *err = plat_last_error();
    if (in_r) plat_file_close(in_r);
    if (out_w) plat_file_close(out_w);
    if (nul) plat_file_close(nul);
    free(cl);
    if (ok) return s;
    disk_sess_close(s);
    return NULL;
}

DiskSess *disk_sess_plat(void *owner, uint32_t *err) {
    DiskSess *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->plat = plat_disks_session(owner, err);
    if (s->plat) return s;
    free(s);
    return NULL;
}

uint32_t disk_sess_exit(DiskSess *s) {
    uint32_t code = 0;
    return s->proc && plat_wait(s->proc, 1000) && plat_proc_exit_code(s->proc, &code) ? code : 0;
}

DiskSess *disk_sess_changes(void *owner, int ids, uint32_t *err) {
#ifdef CONQUEROR_DEV_TOOLS
    wchar_t stub[1024];
    int len = plat_env_get(PL("CONQUEROR_DISKS_STUB"), stub, countof(stub));
    if (len > 0 && len < countof(stub)) return disk_sess_program(stub, NULL, err);
#endif
    if (!disk_shared()) return disk_sess_plat(owner, err);
    DiskSess *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->channel = disk_channel_open(owner, ids, err);
    if (s->channel) return s;
    free(s);
    return NULL;
}

bool disk_sess_send(DiskSess *s, const char *line) {
    if (s->plat) return plat_disks_send(s->plat, line);
    if (s->channel) return disk_channel_send(s->channel, line);
    size_t n = strlen(line);
    char *all = malloc(n + 1);
    if (!all) return false;
    memcpy(all, line, n);
    all[n] = '\n';
    size_t at = 0;
    while (at <= n) {
        uint32_t put = 0;
        if (!plat_file_write(s->in, all + at, (uint32_t)(n + 1 - at), &put) || !put) break;
        at += put;
    }
    free(all);
    return at == n + 1;
}

int disk_sess_receive(DiskSess *s, char *line, uint32_t ms) {
    if (s->plat) {
        int r = plat_disks_receive(s->plat, line, DISK_LINE_CAP, ms);
        if (r <= 0) return r < 0 ? RECV_END : RECV_NONE;
        line[DISK_LINE_CAP - 1] = 0;
        return strlen(line) >= DISK_LINE_CAP - 1 ? RECV_BROKEN : RECV_LINE;
    }
    if (s->channel) return disk_channel_receive(s->channel, line, ms);
    uint64_t until = plat_ticks_ms() + ms;
    for (;;) {
        char *nl = memchr(s->buf, '\n', s->len);
        if (nl) {
            size_t n = (size_t)(nl - s->buf), rest = s->len - n - 1;
            bool skipped = s->skip;
            s->skip = false;
            if (!skipped) {
                memcpy(line, s->buf, n);
                if (n && line[n - 1] == '\r') n--;
                line[n] = 0;
            }
            memmove(s->buf, nl + 1, rest);
            s->len = rest;
            if (skipped) continue;
            return memchr(line, 0, n) ? RECV_BROKEN : RECV_LINE;
        }
        if (s->len >= DISK_LINE_CAP) {
            bool told = s->skip;
            s->skip = true;
            s->len = 0;
            if (!told) return RECV_BROKEN;
        }
        uint32_t exit_code = 0, avail = 0, got = 0;
        bool ended = plat_proc_exit_code(s->proc, &exit_code);    /* before the read: then its last bytes are there */
        bool open = plat_pipe_available(s->out, &avail);
        if (open && avail) {
            uint32_t room = (uint32_t)(DISK_LINE_CAP - s->len);
            if (plat_file_read(s->out, s->buf + s->len, avail < room ? avail : room, &got) && got) {
                s->len += got;
                continue;
            }
            open = false;
        }
        if (ended || !open) {
            if (s->len && !s->skip) { s->len = 0; return RECV_BROKEN; }   /* a part of a line */
            return RECV_END;
        }
        if (plat_ticks_ms() >= until) return RECV_NONE;
        plat_sleep(2);
    }
}
