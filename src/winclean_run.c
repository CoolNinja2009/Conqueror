/* winclean_run.c: the end of winclean.h in Conqueror. It starts ConquerorAdmin.exe (one prompt of Windows), and a worker reads its lines. */
#include "winclean.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "elevate.h"
#include "json.h"
#include "plat/plat.h"
#include "plat/plat_pipe_client.h"
#include "plat/plat_safety.h"
#include "util.h"

struct WcRun {
    void (*wake)(void);
    PlatLock lock;                         /* the fields below */
    WcPoll p;
    PlatFile *to;                          /* the input of the helper. NULL: no session */
    PlatThread *th;                        /* the worker of the last session */
    PlatAtomic quit;
    void *owner;
    wchar_t *exe;
    bool plain;
};

static void news(WcRun *r) { if (r->wake) r->wake(); }

static void fail(WcRun *r, const char *text) {
    plat_lock(&r->lock);
    if (!r->p.error[0]) snprintf(r->p.error, sizeof r->p.error, "%s", text);
    plat_unlock(&r->lock);
}

WcRun *wc_run_new(void (*wake)(void)) {
    WcRun *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->wake = wake;
    plat_lock_init(&r->lock);
    r->p.percent = -1;
    return r;
}

void wc_run_set_admin(WcRun *r, const wchar_t *exe, bool plain) {
    free(r->exe);
    r->exe = exe ? w_dup(exe) : NULL;
    r->plain = plain;
}

static bool send(WcRun *r, const char *line) {      /* with the lock */
    return r->to && plat_file_write_all(r->to, line, strlen(line));
}

static void result_text(const char *error, uint32_t code, bool cleaning, char *out, size_t cap) {
    if (error && !strcmp(error, "start")) snprintf(out, cap, "The tool of Windows didn't start.");
    else if (error && !strcmp(error, "still_there")) snprintf(out, cap, "Windows kept some of these files. Restart the PC, then try again.");
    else if (error && !strcmp(error, "answer")) snprintf(out, cap, "Couldn't read the answer of Windows.");
    else snprintf(out, cap, cleaning ? "Windows couldn't delete it (error %u)." : "Windows couldn't check it (error %u).", code);
}

static void take(WcRun *r, const char *line, size_t n) {
    JsonNode *o = json_parse(line, n);
    const char *type = o ? json_get_str(o, "type") : NULL;
    WcItem i = WC_PREVIOUS;
    bool item = o && wc_word_parse(json_get_str(o, "item"), &i);
    plat_lock(&r->lock);
    if (!type) {
    } else if (!strcmp(type, "hello")) {
        if (json_get_num(o, "v", 0) == 1 && send(r, "{\"op\":\"check\"}\n")) r->p.state = WC_CHECKING;
    } else if (!strcmp(type, "checked")) {
        r->p.state = WC_READY;
    } else if (item && !strcmp(type, "item")) {
        WcInfo *f = &r->p.info[i];
        const JsonNode *there = json_get(o, "present"), *rec = json_get(o, "recommended");
        double b = json_get_num(o, "bytes", -1);
        memset(f, 0, sizeof *f);
        f->checked = true;
        f->present = there && there->type == JSON_TRUE;
        f->recommended = rec && rec->type == JSON_TRUE;
        f->bytes_known = b >= 0;
        f->bytes = b >= 0 ? (uint64_t)b : 0;
        if (json_get_str(o, "error")) result_text(json_get_str(o, "error"), (uint32_t)json_get_num(o, "code", 0), false, f->error, sizeof f->error);
    } else if (item && !strcmp(type, "progress")) {
        if (r->p.state == WC_CLEANING) r->p.percent = json_get_num(o, "percent", -1);
    } else if (item && !strcmp(type, "result")) {
        WcInfo *f = &r->p.info[i];
        const JsonNode *ok = json_get(o, "ok"), *restart = json_get(o, "restart");
        f->cleaned = ok && ok->type == JSON_TRUE;
        f->failed = !f->cleaned;
        f->restart = restart && restart->type == JSON_TRUE;
        f->freed = (uint64_t)json_get_num(o, "freed", 0);
        f->present = false;                /* a new check has to find it again */
        f->error[0] = 0;
        if (f->failed) result_text(json_get_str(o, "error"), (uint32_t)json_get_num(o, "code", 0), true, f->error, sizeof f->error);
        r->p.state = WC_READY;
        r->p.percent = -1;
    } else if (!strcmp(type, "error") && (r->p.state == WC_CLEANING || r->p.state == WC_CHECKING)) {
        snprintf(r->p.error, sizeof r->p.error, "The administrator step couldn't do this. Nothing was deleted. Check again.");
        r->p.state = WC_READY;
        r->p.percent = -1;
    }
    plat_unlock(&r->lock);
    json_free(o);
    news(r);
}

/* Starts the helper and waits until it is the client of the two pipes. */
static PlatProc *start(WcRun *r, PlatFile **from, PlatFile **to) {
    wchar_t base[PLAT_PIPE_MAX], name[PLAT_PIPE_MAX], exe[PLAT_LONG_PATH_MAX];
    uint64_t rnd[2];
    wchar_t *params = NULL;
    exe[0] = 0;
    if (r->exe && wcslen(r->exe) < PLAT_LONG_PATH_MAX) wcscpy(exe, r->exe);
    else {
        int len = plat_exe_path(exe, PLAT_LONG_PATH_MAX - 24);
        wchar_t *slash = len ? wcsrchr(exe, PLAT_SEP) : NULL;
        if (slash) wcscpy(slash + 1, L"ConquerorAdmin" PLAT_EXE);
        else exe[0] = 0;
    }
    if (exe[0] && plat_random(rnd, sizeof rnd)) {
        swprintf(name, PLAT_PIPE_MAX, L"ConquerorWindows-%016llx%016llx", (unsigned long long)rnd[0], (unsigned long long)rnd[1]);
        if (plat_pipe_name(name, base, PLAT_PIPE_MAX - 4)) {
            ElevJob j = { .op = ELEV_WINDOWS, .target = base };
            params = elev_build(&j);
            swprintf(name, PLAT_PIPE_MAX, L"%ls-out", base);
            *from = plat_admin_pipe(name, true);
            swprintf(name, PLAT_PIPE_MAX, L"%ls-in", base);
            *to = plat_admin_pipe(name, false);
        }
    }
    if (!params || !*from || !*to) { free(params); fail(r, "Couldn't prepare the administrator step."); return NULL; }
    uint32_t e = 0;
    PlatProc *proc = plat_start_elevated(exe, params, r->owner, r->plain, &e);
    free(params);
    if (!proc) {
        plat_lock(&r->lock);
        r->p.cancelled = e == PLAT_ERR_CANCELLED;
        plat_unlock(&r->lock);
        fail(r, e == PLAT_ERR_CANCELLED ? "The administrator step was canceled. Nothing changed." : "The administrator step didn't start.");
        return NULL;
    }
    PlatFile *pipes[2] = { *from, *to };
    for (int i = 0; i < 2;) {
        uint32_t code = 0;
        int s = plat_admin_pipe_ready(pipes[i], plat_proc_id(proc));
        if (s > 0) { i++; continue; }
        if (s < 0 || plat_proc_exit_code(proc, &code)) {
            fail(r, code == PLAT_ERR_ACCESS_DENIED ? "Use the administrator rights of your own Windows account." : "The administrator step ended too early. Nothing changed.");
            plat_proc_free(proc);
            return NULL;
        }
        void *obj = proc;
        plat_wait_any(&obj, 1, 10);
    }
    return proc;
}

static unsigned worker(void *arg) {
    WcRun *r = arg;
    PlatFile *from = NULL, *to = NULL;
    PlatProc *proc = start(r, &from, &to);
    char *line = malloc(8192);
    size_t n = 0;
    if (proc && line) {
        plat_lock(&r->lock);
        if (!plat_atomic_get(&r->quit)) { r->to = to; to = NULL; }
        plat_unlock(&r->lock);
        char buf[4096];
        uint32_t got = 0;
        while (!plat_atomic_get(&r->quit) && plat_file_read(from, buf, sizeof buf, &got) && got)
            for (uint32_t i = 0; i < got; i++) {
                if (buf[i] == '\n') { take(r, line, n); n = 0; }
                else if (n < 8191) line[n++] = buf[i];
            }
        plat_lock(&r->lock);
        bool early = r->p.state != WC_READY && !plat_atomic_get(&r->quit);
        plat_unlock(&r->lock);
        if (early) fail(r, "The administrator step ended too early. Check again to see what changed.");
    }
    plat_lock(&r->lock);
    if (r->to) { to = r->to; r->to = NULL; }
    r->p.state = WC_OFF;
    r->p.percent = -1;
    plat_unlock(&r->lock);
    if (to) plat_file_close(to);
    if (from) plat_file_close(from);
    if (proc) plat_proc_free(proc);        /* never a kill: a tool of Windows can be in work */
    free(line);
    news(r);
    return 0;
}

bool wc_run_check(WcRun *r, void *owner) {
    plat_lock(&r->lock);
    WcState was = r->p.state;
    bool ok = was == WC_OFF || was == WC_READY;
    if (ok) {
        r->p.error[0] = 0;
        r->p.cancelled = false;
        if (was == WC_READY && send(r, "{\"op\":\"check\"}\n")) { r->p.state = WC_CHECKING; plat_unlock(&r->lock); return true; }
        r->p.state = WC_STARTING;
    }
    plat_unlock(&r->lock);
    if (!ok) return false;
    if (r->th) { plat_thread_join(r->th, PLAT_FOREVER); plat_thread_free(r->th); r->th = NULL; }
    r->owner = owner;
    r->th = plat_thread_start(worker, r);
    if (!r->th) { r->p.state = WC_OFF; fail(r, "Couldn't prepare the administrator step."); return false; }
    return true;
}

bool wc_run_clean(WcRun *r, WcItem i) {
    char line[80];
    if (i < 0 || i >= WC_ITEMS) return false;
    snprintf(line, sizeof line, "{\"op\":\"clean\",\"item\":\"%s\"}\n", wc_word(i));
    plat_lock(&r->lock);
    bool ok = r->p.state == WC_READY && r->p.info[i].present && send(r, line);
    if (ok) { r->p.state = WC_CLEANING; r->p.item = i; r->p.percent = -1; }
    plat_unlock(&r->lock);
    return ok;
}

void wc_run_poll(WcRun *r, WcPoll *out) {
    plat_lock(&r->lock);
    *out = r->p;
    plat_unlock(&r->lock);
}

void wc_run_free(WcRun *r) {
    if (!r) return;
    plat_atomic_set(&r->quit, 1);
    plat_lock(&r->lock);
    PlatFile *to = r->to;
    r->to = NULL;
    plat_unlock(&r->lock);
    if (to) plat_file_close(to);           /* the helper ends, after the tool in work */
    if (r->th && !plat_thread_join(r->th, 3000)) return;   /* a tool works on: the process of Conqueror ends anyway */
    if (r->th) plat_thread_free(r->th);
    free(r->exe);
    free(r);
}
