/* disks_job.c: part 2 of disks.h. One job is one worker thread that speaks the line protocol of docs/notes/disks-protocol.md with
 * the engine (plat_disks_session, or the program in CONQUEROR_DISKS_STUB). disks_left() reads the journal of an interrupted job.
 *
 * The job is the client of operations that can erase a disk. These rules hold:
 *   - `apply` goes out only from DISK_JOB_PLANNED with can_apply, with the plan number alone, and one time for each plan.
 *   - A line that the protocol does not permit never leads to an apply or to DISK_JOB_DONE. While a plan is in work or on the
 *     screen, it ends the job and the session. While the engine writes, the job does not stop it: the line marks the job, and the
 *     job ends in DISK_JOB_FAILED. */
#include "disks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "plat/plat_file.h"
#include "plat/plat_launch.h"
#include "plat/plat_proc.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"
#include "util.h"

enum {
    LINE_CAP = 65536,            /* one line of the protocol, with its end */
    POLL_MS = 20,
    IDLE_MS = 100,
    READY_MS = 60000,            /* the wait for `ready` after the start of the engine */
    WARNINGS_CAP = 16384,
    ITEMS_CAP = 512,             /* checks and steps of one plan */
    JOURNAL_CAP = 4 * 1024 * 1024,
};

/* ---- the session ------------------------------------------------------------------------------------------------ */

/* The other side: a session of the platform layer, or a test program on its standard input and output. */
typedef struct Sess {
    PlatDiskSession *plat;
    PlatProc *proc;
    PlatFile *in, *out;          /* to the program, from the program */
    char buf[LINE_CAP + 1];
    size_t len;
    bool skip;                   /* the rest of a line that was too long */
} Sess;

enum { RECV_LINE = 1, RECV_NONE = 0, RECV_END = -1, RECV_BROKEN = -2 };

static void sess_close(Sess *s) {
    if (!s) return;
    if (s->plat) plat_disks_close(s->plat);
    if (s->in) plat_file_close(s->in);      /* the program sees the end of its input and stops at a safe place */
    if (s->out) plat_file_close(s->out);
    if (s->proc) plat_proc_free(s->proc);   /* never a kill: it can be in a write */
    free(s);
}

static Sess *sess_stub(const wchar_t *exe, uint32_t *err) {
    Sess *s = calloc(1, sizeof *s);
    wchar_t *cl = malloc(sizeof(wchar_t) * 2048);
    PlatFile *in_r = NULL, *out_w = NULL, *nul = NULL;
    int n = 0;
    bool ok = s && cl;
    if (ok) {
        cl[0] = 0;
        ok = win_arg_append(cl, 2048, &n, exe) && plat_pipe(&in_r, &s->in, LINE_CAP, true, false) &&
             plat_pipe(&s->out, &out_w, LINE_CAP, false, true);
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
    sess_close(s);
    return NULL;
}

static Sess *sess_open(void *owner, uint32_t *err) {
#ifdef CONQUEROR_DEV_TOOLS
    wchar_t stub[1024];
    int len = plat_env_get(PL("CONQUEROR_DISKS_STUB"), stub, countof(stub));
    if (len > 0 && len < countof(stub)) return sess_stub(stub, err);
#else
    (void)sess_stub;
#endif
    Sess *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->plat = plat_disks_session(owner, err);
    if (s->plat) return s;
    free(s);
    return NULL;
}

static bool sess_send(Sess *s, const char *line) {
    if (s->plat) return plat_disks_send(s->plat, line);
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

/* The next line, without its end, in line[LINE_CAP + 1]. */
static int sess_receive(Sess *s, char *line, uint32_t ms) {
    if (s->plat) {
        int r = plat_disks_receive(s->plat, line, LINE_CAP, ms);
        if (r <= 0) return r < 0 ? RECV_END : RECV_NONE;
        line[LINE_CAP - 1] = 0;
        return strlen(line) >= LINE_CAP - 1 ? RECV_BROKEN : RECV_LINE;
    }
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
        if (s->len >= LINE_CAP) {
            bool told = s->skip;
            s->skip = true;
            s->len = 0;
            if (!told) return RECV_BROKEN;
        }
        uint32_t exit_code = 0, avail = 0, got = 0;
        bool ended = plat_proc_exit_code(s->proc, &exit_code);    /* before the read: then its last bytes are there */
        bool open = plat_pipe_available(s->out, &avail);
        if (open && avail) {
            uint32_t room = (uint32_t)(LINE_CAP - s->len);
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

/* ---- the job ---------------------------------------------------------------------------------------------------- */

struct DisksJob {
    PlatLock lock;
    PlatCond cond;
    PlatThread *thread;
    PlatAtomic rev;
    void (*wake)(void);
    void *owner;

    /* from the UI thread, under the lock */
    char *want_plan, *want_health;
    bool want_apply, want_stop, drop, quit, orphan, exited;

    /* the state, under the lock */
    DiskJobState state;
    DiskOp op;
    bool range_only;             /* a resize without a size: a plan that gives the range and nothing to apply */
    int plan;
    bool loses_data, can_apply, resumable;
    DiskCheck *checks; int n_checks;
    DiskStep *steps; int n_steps;
    uint64_t min, max, done, total, rate;
    char phase[24], code[24], check[24];
    int step;
    char *message, *warnings;

    int next_id;
    int plan_id;                 /* the id of the plan request, 0 when no plan is valid */
    int job_id;                  /* the id of the apply, 0 when no apply */
    int health_id;
    bool plan_sent, job_sent, stop_sent, tainted;
    DiskHealth health;
    bool health_new, has_session;

    /* the worker only */
    Sess *s;
    bool ready, dirty;
    uint64_t ready_until;
    char ops[16][16];
    int n_ops;
};

static void set_text(char **at, const char *text) {
    free(*at);
    *at = NULL;
    if (!text || !*text) return;
    size_t n = strlen(text) + 1;
    *at = malloc(n);
    if (*at) memcpy(*at, text, n);
}

static void touch(DisksJob *j) {
    plat_atomic_inc(&j->rev);
    j->dirty = true;
}

static void free_checks(DiskCheck *c, int n) {
    for (int i = 0; i < n; i++) {
        free(c[i].detail);
        free(c[i].fix);
    }
    free(c);
}

/* Removes the results of the plan and the run before. */
static void clear_results(DisksJob *j) {
    free_checks(j->checks, j->n_checks);
    free(j->steps);
    j->checks = NULL;
    j->steps = NULL;
    j->n_checks = j->n_steps = 0;
    j->plan = 0;
    j->plan_id = j->job_id = 0;
    j->plan_sent = j->job_sent = j->stop_sent = j->tainted = false;
    j->want_apply = j->want_stop = false;
    j->loses_data = j->can_apply = j->resumable = false;
    j->min = j->max = j->done = j->total = j->rate = 0;
    j->step = 0;
    j->phase[0] = j->code[0] = j->check[0] = 0;
    set_text(&j->message, NULL);
    set_text(&j->warnings, NULL);
}

static bool job_in_flight(const DisksJob *j) {
    return j->job_sent && (j->state == DISK_JOB_RUNNING || j->state == DISK_JOB_STOPPING);
}

/* The end of a plan or of a run that did not work. After it, nothing can be applied. */
static void fail(DisksJob *j, const char *code, const char *message) {
    j->state = DISK_JOB_FAILED;
    j->can_apply = false;
    j->plan = j->plan_id = j->job_id = 0;
    j->plan_sent = j->job_sent = j->want_apply = j->want_stop = false;
    free(j->want_plan);
    j->want_plan = NULL;
    snprintf(j->code, sizeof j->code, "%s", code && *code ? code : "engine");
    j->check[0] = 0;
    set_text(&j->message, message);
    touch(j);
}

static const char *str_or(const JsonNode *o, const char *key, const char *other);
/* The same for the event "error". */
static void fail_event(DisksJob *j, const JsonNode *e) {
    fail(j, str_or(e, "code", "engine"), str_or(e, "message", ""));
    snprintf(j->check, sizeof j->check, "%s", str_or(e, "check", ""));
}

static void health_done(DisksJob *j, const DiskHealth *h, const char *reason) {
    if (h) {
        j->health = *h;
    } else {
        memset(&j->health, 0, sizeof j->health);
        j->health.level = DISK_HEALTH_NONE;
        j->health.needs_admin = true;
        j->health.celsius = j->health.wear_percent = -1;
        j->health.hours = j->health.bad_sectors = j->health.media_errors = -1;
        j->health.unsafe_stops = j->health.bytes_written = -1;
        snprintf(j->health.reason, sizeof j->health.reason, "%s", reason ? reason : "");
    }
    j->health_new = true;
    j->health_id = 0;
    free(j->want_health);
    j->want_health = NULL;
    touch(j);
}

static bool plan_alive(const DisksJob *j) {
    return j->state == DISK_JOB_STARTING || j->state == DISK_JOB_PLANNING || j->state == DISK_JOB_PLANNED ||
           ((j->state == DISK_JOB_RUNNING || j->state == DISK_JOB_STOPPING) && !j->job_sent);
}

/* A line that the protocol does not permit. */
static void violation(DisksJob *j, const char *why) {
    if (job_in_flight(j)) {       /* the engine writes: do not stop it, but this job never ends as done */
        if (!j->tainted) {
            j->tainted = true;
            snprintf(j->code, sizeof j->code, "protocol");
            set_text(&j->message, why);
            touch(j);
        }
        return;
    }
    if (plan_alive(j)) fail(j, "protocol", why);
    if (j->health_id) health_done(j, NULL, why);
    j->drop = true;
}

/* ---- events ----------------------------------------------------------------------------------------------------- */

/* A whole number from 0 to 2^53. False when the member has another value. A missing or null member gives 0 and true. */
static bool get_u64(const JsonNode *o, const char *key, uint64_t *out) {
    const JsonNode *n = json_get(o, key);
    *out = 0;
    if (!n || n->type == JSON_NULL) return true;
    if (n->type != JSON_NUMBER || !(n->number >= 0 && n->number <= 9007199254740992.0)) return false;
    *out = (uint64_t)n->number;
    return (double)*out == n->number;
}

static const char *str_or(const JsonNode *o, const char *key, const char *def) {
    const char *s = json_get_str(o, key);
    return s ? s : def;
}

static bool is_true(const JsonNode *o, const char *key) {
    const JsonNode *n = json_get(o, key);
    return n && n->type == JSON_TRUE;
}

static void add_warning(DisksJob *j, const char *text) {
    size_t have = j->warnings ? strlen(j->warnings) : 0, n = strlen(text);
    if (!n || have + n + 2 > WARNINGS_CAP) return;
    char *w = realloc(j->warnings, have + n + 2);
    if (!w) return;
    if (have) w[have++] = '\n';
    for (size_t i = 0; i < n; i++) w[have + i] = text[i] == '\n' || text[i] == '\r' ? ' ' : text[i];
    w[have + n] = 0;
    j->warnings = w;
    touch(j);
}

static bool progress(DisksJob *j, const JsonNode *e) {
    uint64_t done, total, rate, step;
    if (!get_u64(e, "done", &done) || !get_u64(e, "total", &total) || !get_u64(e, "rate", &rate) || !get_u64(e, "step", &step))
        return false;
    snprintf(j->phase, sizeof j->phase, "%s", str_or(e, "phase", ""));
    j->done = done;
    j->total = total;
    j->rate = rate;
    j->step = (int)(step > 1000000 ? 0 : step);
    touch(j);
    return true;
}

static bool loses_data_op(DiskOp op) { return op == DISK_OP_FORMAT || op == DISK_OP_DELETE || op == DISK_OP_SETUP || op == DISK_OP_CLONE; }

/* The `plan` event. False: it is not complete or not correct, and nothing of it is kept. */
static bool take_plan(DisksJob *j, const JsonNode *e) {
    const JsonNode *checks = json_get(e, "checks"), *steps = json_get(e, "steps"), *can = json_get(e, "can_apply"),
                   *loses = json_get(e, "loses_data");
    const char *op = json_get_str(e, "op");
    uint64_t plan, min, max;
    if (!get_u64(e, "plan", &plan) || !plan || plan > 0x7FFFFFFF || !get_u64(e, "min", &min) || !get_u64(e, "max", &max))
        return false;
    if (!op || strcmp(op, disk_op_word(j->op))) return false;
    if (!can || (can->type != JSON_TRUE && can->type != JSON_FALSE)) return false;
    if (!loses || (loses->type != JSON_TRUE && loses->type != JSON_FALSE)) return false;
    if (!checks || checks->type != JSON_ARRAY || checks->count > ITEMS_CAP) return false;
    if (!steps || steps->type != JSON_ARRAY || steps->count > ITEMS_CAP) return false;

    DiskCheck *c = checks->count ? calloc((size_t)checks->count, sizeof *c) : NULL;
    DiskStep *s = steps->count ? calloc((size_t)steps->count, sizeof *s) : NULL;
    if ((checks->count && !c) || (steps->count && !s)) goto bad;
    bool failed = false;
    int n = 0;
    for (const JsonNode *i = checks->child; i; i = i->next, n++) {
        const char *id = json_get_str(i, "id"), *status = json_get_str(i, "status");
        if (!id || !status) goto bad;
        snprintf(c[n].id, sizeof c[n].id, "%s", id);
        /* a status that this version does not know stops the job, as `fail` does */
        c[n].status = !strcmp(status, "ok") ? DISK_CHECK_OK : !strcmp(status, "warn") ? DISK_CHECK_WARN : DISK_CHECK_FAIL;
        failed = failed || c[n].status == DISK_CHECK_FAIL;
        set_text(&c[n].detail, json_get_str(i, "detail"));
        set_text(&c[n].fix, json_get_str(i, "fix"));
    }
    n = 0;
    for (const JsonNode *i = steps->child; i; i = i->next, n++) {
        uint64_t part;
        if (i->type != JSON_OBJECT || !get_u64(i, "partition", &part) || part > 0x7FFFFFFF || !get_u64(i, "from", &s[n].from) ||
            !get_u64(i, "to", &s[n].to) || !get_u64(i, "length", &s[n].length))
            goto bad;
        snprintf(s[n].kind, sizeof s[n].kind, "%s", str_or(i, "kind", ""));
        s[n].partition = (int)part;
    }
    free_checks(j->checks, j->n_checks);
    free(j->steps);
    j->checks = c;
    j->n_checks = checks->count;
    j->steps = s;
    j->n_steps = steps->count;
    j->plan = (int)plan;
    j->min = min;
    j->max = max;
    j->loses_data = loses->type == JSON_TRUE || loses_data_op(j->op) || j->loses_data;
    j->can_apply = can->type == JSON_TRUE && !failed && !j->range_only;
    j->state = DISK_JOB_PLANNED;
    touch(j);
    return true;
bad:
    free_checks(c, c ? checks->count : 0);
    free(s);
    return false;
}

static int level_of(const char *s) {
    static const char *const words[] = { "none", "good", "watch", "failing" };
    for (int i = 0; s && i < 4; i++)
        if (!strcmp(s, words[i])) return i;
    return -1;
}

static int64_t value_or_unknown(const JsonNode *e, const char *key) {
    const JsonNode *n = json_get(e, key);
    uint64_t v;
    if (!n || n->type != JSON_NUMBER || !get_u64(e, key, &v)) return -1;
    return (int64_t)v;
}

static void take_health(DisksJob *j, const JsonNode *e) {
    int level = level_of(json_get_str(e, "level"));
    if (level < 0) { health_done(j, NULL, "The answer of the engine isn't valid."); return; }
    DiskHealth h = {0};
    h.level = (DiskLevel)level;
    h.detailed = is_true(e, "detailed");
    h.needs_admin = is_true(e, "needs_admin");
    int64_t c = value_or_unknown(e, "celsius"), w = value_or_unknown(e, "wear_percent");
    h.celsius = c > 1000 ? -1 : (int)c;
    h.wear_percent = w > 1000 ? -1 : (int)w;
    h.hours = value_or_unknown(e, "hours");
    h.bad_sectors = value_or_unknown(e, "bad_sectors");
    h.media_errors = value_or_unknown(e, "media_errors");
    h.unsafe_stops = value_or_unknown(e, "unsafe_stops");
    h.bytes_written = value_or_unknown(e, "bytes_written");
    snprintf(h.reason, sizeof h.reason, "%s", str_or(e, "reason", ""));
    health_done(j, &h, NULL);
}

/* An event of the plan request. */
static void plan_event(DisksJob *j, const char *name, const JsonNode *e) {
    if (!strcmp(name, "warning")) {
        add_warning(j, str_or(e, "message", ""));
    } else if (!strcmp(name, "error")) {
        /* also after a plan: the plan is not valid then */
        fail_event(j, e);
    } else if (j->state == DISK_JOB_PLANNING && !strcmp(name, "plan")) {
        if (!take_plan(j, e)) violation(j, "The plan of the engine isn't complete.");
    } else if (j->state == DISK_JOB_PLANNING && !strcmp(name, "progress")) {
        if (!progress(j, e)) violation(j, "The progress of the engine isn't valid.");
    } else {
        violation(j, "The engine sent an event that doesn't fit the plan.");
    }
}

/* An event of the apply. */
static void job_event(DisksJob *j, const char *name, const JsonNode *e) {
    if (!strcmp(name, "warning")) {
        add_warning(j, str_or(e, "message", ""));
    } else if (!strcmp(name, "progress")) {
        if (!progress(j, e)) violation(j, "The progress of the engine isn't valid.");
    } else if (!strcmp(name, "done")) {
        if (j->tainted) {
            char why[512];
            snprintf(why, sizeof why, "%s", j->message ? j->message : "");
            fail(j, "protocol", why);
        } else {
            j->state = DISK_JOB_DONE;
            j->can_apply = false;
            j->job_id = j->plan_id = j->plan = 0;
            j->job_sent = j->want_stop = false;
            touch(j);
        }
    } else if (!strcmp(name, "stopped")) {
        j->state = DISK_JOB_STOPPED;
        j->resumable = is_true(e, "resumable");
        j->can_apply = false;
        j->job_id = j->plan_id = j->plan = 0;
        j->job_sent = j->want_stop = false;
        touch(j);
    } else if (!strcmp(name, "error")) {
        fail_event(j, e);
    } else {
        violation(j, "The engine sent an event that doesn't fit the job.");
    }
}

static void on_line(DisksJob *j, const char *line) {
    JsonNode *e = json_parse(line, strlen(line));
    const char *name = e && e->type == JSON_OBJECT ? json_get_str(e, "event") : NULL;
    const JsonNode *v = e ? json_get(e, "v") : NULL;
    uint64_t id = 0;
    if (!name) {
        violation(j, "The engine sent a line that isn't an event.");
    } else if (v && (v->type != JSON_NUMBER || v->number != 1)) {
        violation(j, "The engine has another version of the protocol.");
    } else if (!strcmp(name, "ready")) {
        const JsonNode *ops = json_get(e, "ops");
        if (!v || !ops || ops->type != JSON_ARRAY) {
            violation(j, "The engine isn't ready for this version of the protocol.");
        } else if (!j->ready) {
            j->ready = true;
            j->n_ops = 0;
            for (const JsonNode *o = ops->child; o && j->n_ops < 16; o = o->next)
                if (json_str(o)) snprintf(j->ops[j->n_ops++], sizeof j->ops[0], "%s", json_str(o));
        }
    } else if (!get_u64(e, "id", &id) || !id) {
        if (!j->ready && !strcmp(name, "error")) {       /* the engine did not start */
            if (plan_alive(j)) fail_event(j, e);
            if (j->health_id) health_done(j, NULL, str_or(e, "message", ""));
            j->drop = true;
        } else {
            violation(j, "The engine sent an event without a number.");
        }
    } else if (!j->ready) {
        violation(j, "The engine sent an event before it was ready.");
    } else if (j->health_id && id == (uint64_t)j->health_id) {
        if (!strcmp(name, "health")) take_health(j, e);
        else if (!strcmp(name, "error")) health_done(j, NULL, str_or(e, "message", ""));
        else if (strcmp(name, "warning")) health_done(j, NULL, "The answer of the engine isn't valid.");
    } else if (j->job_sent && id == (uint64_t)j->job_id) {
        job_event(j, name, e);
    } else if (!j->job_sent && j->plan_sent && id == (uint64_t)j->plan_id) {
        plan_event(j, name, e);
    }
    /* else: an event of an old request. It has no effect. */
    json_free(e);
}

/* The session ended, or a send failed. */
static void session_ended(DisksJob *j) {
    const char *why = "The engine ended before it answered.";
    if (job_in_flight(j)) fail(j, "engine", "The engine ended before the job did.");
    else if (!j->ready) {
        if (plan_alive(j)) fail(j, "engine", why);
        if (j->health_id) health_done(j, NULL, why);
    } else {
        if (j->state == DISK_JOB_PLANNED || j->plan_sent || j->want_apply) {
            if (plan_alive(j)) fail(j, "engine", why);
        }
        if (j->health_id && !j->want_health) health_done(j, NULL, why);
        /* a request that did not go out yet opens a new session */
    }
    j->drop = true;
}

/* ---- the worker ------------------------------------------------------------------------------------------------- */

/* Closes the session. Called with the lock held. */
static void close_session(DisksJob *j, bool say_close) {
    Sess *s = j->s;
    j->s = NULL;
    j->has_session = false;
    j->ready = false;
    j->drop = false;
    if (!s) return;
    int id = ++j->next_id;
    plat_unlock(&j->lock);
    if (say_close) {
        char line[64];
        snprintf(line, sizeof line, "{\"v\":1,\"id\":%d,\"req\":\"close\"}", id);
        sess_send(s, line);
    }
    sess_close(s);
    plat_lock(&j->lock);
}

/* One receive, with the lock held on entry and exit. Returns the RECV value. */
static int pump(DisksJob *j, char *line, uint32_t ms) {
    Sess *s = j->s;
    plat_unlock(&j->lock);
    int r = sess_receive(s, line, ms);
    plat_lock(&j->lock);
    if (r == RECV_LINE) on_line(j, line);
    else if (r == RECV_BROKEN) violation(j, "The engine sent a broken line.");
    else if (r == RECV_END) session_ended(j);
    return r;
}

/* Reads the lines that are there now. False when the session is not usable after them, or when the lines do not end. */
static bool drain(DisksJob *j, char *line) {
    for (int i = 0; i < 1000 && j->s && !j->drop; i++)
        if (pump(j, line, 0) == RECV_NONE) return j->s && !j->drop;
    return false;
}

/* Sends one line, without the lock. A failure ends the session. */
static bool send_line(DisksJob *j, const char *text) {
    Sess *s = j->s;
    plat_unlock(&j->lock);
    bool ok = sess_send(s, text);
    plat_lock(&j->lock);
    if (!ok) session_ended(j);
    return ok;
}

static bool op_listed(const DisksJob *j, DiskOp op) {
    if (op == DISK_OP_RESUME) return true;      /* the request `resume`, not an op of the table */
    for (int i = 0; i < j->n_ops; i++)
        if (!strcmp(j->ops[i], disk_op_word(op))) return true;
    return false;
}

static void open_session(DisksJob *j) {
    void *owner = j->owner;
    plat_unlock(&j->lock);
    uint32_t err = 0;
    Sess *s = sess_open(owner, &err);
    plat_lock(&j->lock);
    if (!s) {
        const char *code = err == PLAT_ERR_CANCELLED ? "cancelled" : "engine";
        char why[256] = "";
        if (err != PLAT_ERR_CANCELLED) plat_error_text(err, why, (int)sizeof why);
        if (plan_alive(j)) fail(j, code, why);
        if (j->want_health) health_done(j, NULL, why);
        free(j->want_plan);
        j->want_plan = NULL;
        return;
    }
    j->s = s;
    j->has_session = true;
    j->ready = false;
    j->drop = false;
    j->ready_until = plat_ticks_ms() + READY_MS;
}

static void work(DisksJob *j, char *line) {
    if (j->drop) close_session(j, false);
    if (!j->s && (j->want_plan || j->want_health)) {
        open_session(j);
        return;
    }
    if (j->want_apply && !j->s) fail(j, "engine", "The engine ended before the job started.");
    if (!j->s) return;
    if (!j->ready) {
        pump(j, line, POLL_MS);
        if (j->s && !j->drop && !j->ready && plat_ticks_ms() >= j->ready_until) {
            if (plan_alive(j)) fail(j, "engine", "The engine didn't answer.");
            if (j->health_id) health_done(j, NULL, "The engine didn't answer.");
            j->drop = true;
        }
        return;
    }
    if (j->want_plan) {
        if (!drain(j, line) || !j->want_plan || j->quit) return;    /* a dead session: the next turn opens a new one */
        char *text = j->want_plan;
        j->want_plan = NULL;
        if (!op_listed(j, j->op)) {
            fail(j, "unsupported", "The engine can't do this here.");
        } else {
            j->state = DISK_JOB_PLANNING;
            j->plan_sent = true;
            touch(j);
            send_line(j, text);
        }
        free(text);
        return;
    }
    if (j->want_health) {
        char *text = j->want_health;
        j->want_health = NULL;
        send_line(j, text);
        free(text);
        return;
    }
    if (j->want_apply) {
        /* read all that the engine sent after the plan: an error there takes the plan back */
        bool clean = drain(j, line);
        if (j->quit) return;
        if (!j->want_apply || !clean) {
            if (j->want_apply) fail(j, "engine", "The plan isn't valid now.");
            return;
        }
        j->want_apply = false;
        if (j->want_stop) {                  /* a stop before the engine got the apply: it gets no apply */
            j->want_stop = false;
            j->state = DISK_JOB_STOPPED;
            j->can_apply = false;
            j->plan = j->plan_id = j->job_id = 0;
            touch(j);
            return;
        }
        char text[128];
        snprintf(text, sizeof text, "{\"v\":1,\"id\":%d,\"req\":\"%s\",\"plan\":%d}", j->job_id,
                 j->op == DISK_OP_RESUME ? "resume" : "apply", j->plan);
        j->job_sent = true;
        send_line(j, text);
        return;
    }
    if (j->want_stop && job_in_flight(j) && !j->stop_sent) {
        char text[96];
        snprintf(text, sizeof text, "{\"v\":1,\"id\":%d,\"req\":\"stop\"}", j->job_id);
        j->stop_sent = true;
        j->want_stop = false;
        send_line(j, text);
        return;
    }
    bool busy = plan_alive(j) ? j->state != DISK_JOB_PLANNED : job_in_flight(j) || j->health_id;
    pump(j, line, busy ? POLL_MS : IDLE_MS);
}

static void destroy(DisksJob *j) {
    free(j->want_plan);
    free(j->want_health);
    free_checks(j->checks, j->n_checks);
    free(j->steps);
    free(j->message);
    free(j->warnings);
    free(j);
}

static unsigned worker(void *arg) {
    DisksJob *j = arg;
    char *line = malloc(LINE_CAP + 1);
    plat_lock(&j->lock);
    while (line) {
        if (j->quit) {
            /* a job in work stops at a safe place first; a request that did not go out never does */
            if (!job_in_flight(j) || !j->s || j->drop) break;
            if (!j->stop_sent) j->want_stop = true;
        }
        work(j, line);
        bool wake = j->dirty && !j->quit;
        j->dirty = false;
        void (*fn)(void) = j->wake;
        if (wake && fn) {
            plat_unlock(&j->lock);
            fn();
            plat_lock(&j->lock);
        }
        if (!j->quit && !j->s && !j->want_plan && !j->want_health && !j->want_apply)
            plat_cond_wait(&j->cond, &j->lock, PLAT_FOREVER);
    }
    if (!line) fail(j, "engine", "Not enough memory.");
    close_session(j, !job_in_flight(j));
    j->exited = true;
    bool orphan = j->orphan;
    plat_unlock(&j->lock);
    free(line);
    if (orphan) destroy(j);
    return 0;
}

/* ---- the API for the UI thread ---------------------------------------------------------------------------------- */

DisksJob *disks_job_new(void (*wake)(void)) {
    DisksJob *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    plat_lock_init(&j->lock);
    plat_cond_init(&j->cond);
    j->wake = wake;
    return j;
}

/* With the lock held. */
static bool start_worker(DisksJob *j) {
    if (!j->thread) j->thread = plat_thread_start(worker, j);
    if (!j->thread) return false;
    plat_cond_wake(&j->cond);
    return true;
}

static bool job_busy_state(DiskJobState s) {
    return s == DISK_JOB_STARTING || s == DISK_JOB_PLANNING || s == DISK_JOB_RUNNING || s == DISK_JOB_STOPPING;
}

bool disks_job_plan(DisksJob *j, const DiskRequest *r, void *owner) {
    if (!j || !r) return false;
    plat_lock(&j->lock);
    bool ok = !j->quit && !job_busy_state(j->state);
    char *line = ok ? disk_request_json(r, j->next_id + 1) : NULL;
    ok = line != NULL && start_worker(j);
    if (ok) {
        clear_results(j);
        j->plan_id = ++j->next_id;
        j->op = r->op;
        j->range_only = r->op == DISK_OP_RESIZE && !r->size;
        j->loses_data = r->op == DISK_OP_RESTORE && r->part;
        j->owner = owner;
        free(j->want_plan);
        j->want_plan = line;
        j->state = j->has_session ? DISK_JOB_PLANNING : DISK_JOB_STARTING;
        plat_atomic_inc(&j->rev);
    } else {
        free(line);
    }
    plat_unlock(&j->lock);
    return ok;
}

bool disks_job_apply(DisksJob *j) {
    if (!j) return false;
    plat_lock(&j->lock);
    bool ok = !j->quit && j->state == DISK_JOB_PLANNED && j->can_apply && j->plan > 0 && !j->job_id;
    if (ok) {
        j->job_id = ++j->next_id;
        j->want_apply = true;
        j->can_apply = false;
        j->state = DISK_JOB_RUNNING;
        j->phase[0] = 0;
        j->done = j->total = j->rate = 0;
        j->step = 0;
        plat_cond_wake(&j->cond);
        plat_atomic_inc(&j->rev);
    }
    plat_unlock(&j->lock);
    return ok;
}

bool disks_job_stop(DisksJob *j) {
    if (!j) return false;
    plat_lock(&j->lock);
    bool ok = !j->quit;
    if (ok && (j->state == DISK_JOB_STARTING || j->state == DISK_JOB_PLANNING)) {
        /* nothing writes yet: forget the plan */
        free(j->want_plan);
        j->want_plan = NULL;
        if (j->plan_sent) j->drop = true;
        j->plan_sent = false;
        j->plan_id = 0;
        j->state = DISK_JOB_STOPPED;
    } else if (ok && j->state == DISK_JOB_RUNNING) {
        j->want_stop = true;
        j->state = DISK_JOB_STOPPING;
    } else {
        ok = false;
    }
    if (ok) {
        plat_cond_wake(&j->cond);
        plat_atomic_inc(&j->rev);
    }
    plat_unlock(&j->lock);
    return ok;
}

bool disks_job_health(DisksJob *j, const DiskInfo *d, void *owner) {
    if (!j || !d) return false;
    plat_lock(&j->lock);
    bool ok = !j->quit && !job_busy_state(j->state);
    char *line = ok ? disk_health_json(d, j->next_id + 1) : NULL;
    ok = line != NULL && start_worker(j);
    if (ok) {
        j->health_id = ++j->next_id;
        j->health_new = false;
        j->owner = owner;
        free(j->want_health);
        j->want_health = line;
    } else {
        free(line);
    }
    plat_unlock(&j->lock);
    return ok;
}

bool disks_job_health_result(DisksJob *j, DiskHealth *out) {
    if (!j || !out) return false;
    plat_lock(&j->lock);
    bool ok = j->health_new;
    if (ok) {
        *out = j->health;
        j->health_new = false;
    }
    plat_unlock(&j->lock);
    return ok;
}

uint32_t disks_job_revision(DisksJob *j) { return j ? (uint32_t)plat_atomic_get(&j->rev) : 0; }

static char *text_copy(const char *s) {
    char *c = NULL;
    set_text(&c, s);
    return c;
}

void disks_job_view(DisksJob *j, DiskJobView *out) {
    memset(out, 0, sizeof *out);
    if (!j) return;
    plat_lock(&j->lock);
    out->state = j->state;
    out->op = j->op;
    out->plan = j->plan;
    out->loses_data = j->loses_data;
    out->can_apply = j->can_apply;
    out->resumable = j->resumable;
    if (j->n_checks) out->checks = calloc((size_t)j->n_checks, sizeof *out->checks);
    for (int i = 0; out->checks && i < j->n_checks; i++) {
        out->checks[i] = j->checks[i];
        out->checks[i].detail = text_copy(j->checks[i].detail);
        out->checks[i].fix = text_copy(j->checks[i].fix);
        out->n_checks++;
    }
    if (j->n_steps) out->steps = malloc(sizeof *out->steps * (size_t)j->n_steps);
    if (out->steps) {
        memcpy(out->steps, j->steps, sizeof *out->steps * (size_t)j->n_steps);
        out->n_steps = j->n_steps;
    }
    /* a view that lost its checks must not offer the apply */
    if (out->n_checks != j->n_checks || out->n_steps != j->n_steps) out->can_apply = false;
    out->min = j->min;
    out->max = j->max;
    snprintf(out->phase, sizeof out->phase, "%s", j->phase);
    out->step = j->step;
    out->done = j->done;
    out->total = j->total;
    out->rate = j->rate;
    snprintf(out->code, sizeof out->code, "%s", j->code);
    snprintf(out->check, sizeof out->check, "%s", j->check);
    out->message = text_copy(j->message);
    out->warnings = text_copy(j->warnings);
    plat_unlock(&j->lock);
}

void disk_view_free(DiskJobView *v) {
    if (!v) return;
    free_checks(v->checks, v->n_checks);
    free(v->steps);
    free(v->message);
    free(v->warnings);
    memset(v, 0, sizeof *v);
}

bool disks_job_busy(DisksJob *j) {
    if (!j) return false;
    plat_lock(&j->lock);
    bool busy = j->state == DISK_JOB_RUNNING || j->state == DISK_JOB_STOPPING;
    plat_unlock(&j->lock);
    return busy;
}

void disks_job_free(DisksJob *j, uint32_t wait_ms) {
    if (!j) return;
    plat_lock(&j->lock);
    j->quit = true;
    j->wake = NULL;
    PlatThread *t = j->thread;
    plat_cond_wake(&j->cond);
    plat_unlock(&j->lock);
    if (!t) { destroy(j); return; }
    bool ended = wait_ms && plat_thread_join(t, wait_ms);
    if (!ended) {
        plat_lock(&j->lock);
        ended = j->exited;
        if (!ended) j->orphan = true;       /* the worker frees the job when the engine is at a safe place */
        plat_unlock(&j->lock);
        if (ended) plat_thread_join(t, PLAT_FOREVER);
    }
    plat_thread_free(t);
    if (ended) destroy(j);
}

/* ---- the journal of an interrupted job -------------------------------------------------------------------------- */

/* The journal of disk-manage (version 0.6.6) is text with one "key=value" on each line. engine.rs writes the journal of a move,
 * alloc.rs the journal of an allocate ("kind=alloc" first). Other kinds come from commands that Conqueror does not run. */
static bool journal_path(wchar_t *out, int cap) {
    int n = 0;
#ifdef CONQUEROR_DEV_TOOLS
    n = plat_env_get(PL("CONQUEROR_DISKS_JOURNAL"), out, cap);
    if (n > 0 && n < cap) return true;
#endif
    (void)n;
#ifdef _WIN32
    wchar_t base[600];
    n = plat_env_get(PL("ProgramData"), base, countof(base));
    if (n <= 0 || n >= countof(base)) wcscpy(base, L"C:\\ProgramData");
    return swprintf(out, (size_t)cap, L"%ls\\Conqueror\\disks\\partmove.journal", base) > 0;
#else
    return swprintf(out, (size_t)cap, L"/var/lib/conqueror/disks/partmove.journal") > 0;
#endif
}

/* The value of the first line "key=", or NULL. The text has '\n' at the end of each line. */
static const char *value(const char *text, const char *key, char *out, int cap) {
    size_t k = strlen(key);
    for (const char *p = text; p && *p;) {
        const char *end = strchr(p, '\n');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        if (n && p[n - 1] == '\r') n--;
        if (n > k && !memcmp(p, key, k) && p[k] == '=') {
            if (n - k - 1 >= (size_t)cap) return NULL;
            memcpy(out, p + k + 1, n - k - 1);
            out[n - k - 1] = 0;
            return out;
        }
        p = end ? end + 1 : NULL;
    }
    return NULL;
}

static bool number(const char *s, uint64_t *out) {
    uint64_t v = 0;
    if (!s || !*s) return false;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || v > (UINT64_MAX - 9) / 10) return false;
        v = v * 10 + (uint64_t)(*s - '0');
    }
    *out = v;
    return true;
}

static bool number_of(const char *text, const char *key, uint64_t *out) {
    char v[32];
    return number(value(text, key, v, sizeof v), out);
}

static bool guid_ok(const char *s) {
    if (!s || strlen(s) != 36) return false;
    for (int i = 0; i < 36; i++) {
        bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? s[i] != '-' : !strchr("0123456789abcdefABCDEF", s[i])) return false;
    }
    return true;
}

static bool guid_of(const char *text, const char *key, char *out) {
    char v[64];
    if (!value(text, key, v, sizeof v) || !guid_ok(v)) return false;
    if (out) snprintf(out, 40, "%s", v);
    return true;
}

/* "offset+length,offset+length": sorted, apart, inside the partition. *total gets the sum of the lengths. */
static bool extents(const char *s, uint64_t length, uint64_t *total) {
    uint64_t end = 0;
    *total = 0;
    while (*s) {
        char part[2][32];
        for (int k = 0; k < 2; k++) {
            int n = 0;
            while (*s >= '0' && *s <= '9' && n < 31) part[k][n++] = *s++;
            part[k][n] = 0;
            if (k == 0 && *s++ != '+') return false;
        }
        uint64_t o, l;
        if (!number(part[0], &o) || !number(part[1], &l) || !l || o < end || o > length || l > length - o) return false;
        end = o + l;
        *total += l;
        if (*s == ',') s++;
        else if (*s) return false;
    }
    return *total > 0;
}

static bool phase_ok(const char *s) { return !strcmp(s, "hide") || !strcmp(s, "copy") || !strcmp(s, "finish"); }

/* The last line of a whole journal is "end". */
static bool whole(const char *text) {
    size_t n = strlen(text);
    return n > 5 && !strcmp(text + n - 5, "\nend\n");
}

static bool parse_move(const char *text, DiskLeft *out) {
    uint64_t old_start, new_start, length, chunk, done, total;
    char phase[16];
    if (!whole(text) || !guid_of(text, "part_id", NULL) || !guid_of(text, "orig_type", NULL) || !number_of(text, "old_start", &old_start) ||
        !number_of(text, "new_start", &new_start) || !number_of(text, "length", &length) || !number_of(text, "chunk", &chunk) ||
        !number_of(text, "done", &done) || !value(text, "phase", phase, sizeof phase) || !phase_ok(phase))
        return false;
    /* whole sectors, and no end past the largest number */
    if (!length || (old_start | new_start | length | chunk | done) % 512 || length > INT64_MAX || old_start > INT64_MAX - length || new_start > INT64_MAX - length)
        return false;
    total = length;
    size_t cap = strlen(text) + 1;
    char *list = malloc(cap);
    if (!list) return false;
    bool ok = true;
    if (value(text, "extents", list, (int)cap)) ok = extents(list, length, &total);
    free(list);
    uint64_t distance = old_start > new_start ? old_start - new_start : new_start - old_start;
    if (!ok || !chunk || chunk > distance || done > total || (!strcmp(phase, "hide") && done)) return false;
    out->done = done;
    out->total = total;
    out->op = DISK_OP_RESUME;
    return true;
}

static bool parse_alloc(const char *text, DiskLeft *out) {
    uint64_t size, done, steps;
    if (!whole(text) || !number_of(text, "size", &size) || !guid_of(text, "target", NULL) || !guid_of(text, "donor", NULL) ||
        !number_of(text, "done", &done) || !number_of(text, "steps", &steps) || !steps || steps > 100000 || done > steps)
        return false;
    char *v = malloc(strlen(text) + 1);
    if (!v) return false;
    bool ok = true;
    for (uint64_t i = 0; ok && i < steps; i++) {
        char key[32];
        snprintf(key, sizeof key, "s%llu", (unsigned long long)i);
        ok = value(text, key, v, (int)strlen(text) + 1) && strchr(v, ':');
    }
    if (ok && value(text, "inner", v, (int)strlen(text) + 1)) {
        char *colon = strchr(v, ':');
        if (colon) *colon = 0;
        ok = colon && phase_ok(v) && done < steps;
    }
    free(v);
    out->done = done;
    out->total = steps;
    out->op = DISK_OP_ALLOCATE;
    return ok;
}

bool disks_left(DiskLeft *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    out->op = DISK_OP_RESUME;
    out->disk = -1;
    wchar_t path[1024];
    if (!journal_path(path, countof(path))) return false;
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);   /* the engine must be able to replace it */
    if (!f) {
        uint32_t e = plat_last_error();
        if (e == PLAT_ERR_FILE_NOT_FOUND || e == PLAT_ERR_PATH_NOT_FOUND) return false;
        out->unreadable = true;
        return true;
    }
    char *text = malloc(JOURNAL_CAP + 1);
    size_t len = 0;
    bool read_ok = text != NULL;
    while (read_ok && len < JOURNAL_CAP) {
        uint32_t got = 0;
        read_ok = plat_file_read(f, text + len, (uint32_t)(JOURNAL_CAP - len), &got);
        if (!got) break;
        len += got;
    }
    plat_file_close(f);
    bool ok = read_ok && len > 0 && len < JOURNAL_CAP && !memchr(text, 0, len);
    if (text) text[read_ok ? len : 0] = 0;
    if (text && read_ok) {
        uint64_t disk;
        if (number_of(text, "disk", &disk) && disk <= 1000) out->disk = (int)disk;
        guid_of(text, "disk_guid", out->disk_guid);
    }
    ok = ok && out->disk >= 0 && out->disk_guid[0];
    if (ok) {
        if (!strncmp(text, "kind=alloc\n", 11) || !strncmp(text, "kind=alloc\r\n", 12)) ok = parse_alloc(text, out);
        else if (!strncmp(text, "kind=", 5)) ok = false;       /* a job that Conqueror does not know */
        else ok = parse_move(text, out);
    }
    if (!ok) {
        out->unreadable = true;
        out->done = out->total = 0;
        out->op = DISK_OP_RESUME;
    }
    free(text);
    return true;
}
