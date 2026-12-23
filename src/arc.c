/* arc.c: archive jobs through ConquerorArc.exe (arc.h). The host makes two anonymous pipes. The worker gets only
 * the two child ends (plat_worker.h). The command line has no path and no password:
 * "ConquerorArc.exe --pipe <in> <out>". The worker runs in a job that ends it when Conqueror ends or when it has an
 * unhandled exception. A reader thread fills the job state under a lock and calls wake without the lock. A watcher
 * thread stops the worker 10 seconds after a cancel that did not end it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arc.h"
#include "arc/proto.h"
#include "plat/plat.h"
#include "plat/plat_worker.h"

#define CANCEL_GRACE_MS 10000

struct ArcJob {
    PlatLock lock;
    PlatLock send_lock;
    void *owner;
    void (*wake)(void);
    uint32_t job_id;
    wchar_t *journal_dir;
    wchar_t command_line[64];
    PlatProc *process;               /* in its job: plat_proc_kill ends the job */
    PlatFile *to_worker, *from_worker;
    PlatThread *reader, *watcher;
    PlatEvent *cancel_event, *done_event;
    PlatAtomic cancelled;
    /* the state (under lock) */
    bool finished, got_done;
    ArcResult result;
    bool asking;
    ArcQuestion question;
    ArcProgress progress;
    bool has_info;
    ArcInfo info;
    ArcEntry *entries;
    int entry_count, entry_cap;
    ArcItemResult *items;
    int item_count, item_cap;
};

static void wake(ArcJob *j) {
    if (j->wake) j->wake();
}

static void finish(ArcJob *j, ArcStatus status) {
    plat_lock(&j->lock);
    if (!j->got_done) {
        memset(&j->result, 0, sizeof j->result);
        j->result.status = status;
    }
    j->asking = false;
    j->finished = true;
    plat_unlock(&j->lock);
    if (j->done_event) plat_event_set(j->done_event);
    wake(j);
}

static bool send(ArcJob *j, uint32_t type, PBuf *b) {
    if (b->bad || !j->to_worker) return false;
    plat_lock(&j->send_lock);
    bool ok = proto_send(j->to_worker, type, b->p, (uint32_t)b->n);
    plat_unlock(&j->send_lock);
    return ok;
}

/* ---- the reader thread --------------------------------------------------------------------------------- */

static void take_info(ArcJob *j, PRd *d) {
    ArcInfo info;
    memset(&info, 0, sizeof info);
    pr_str_to(d, info.format_name, sizeof info.format_name / sizeof info.format_name[0]);
    pr_str_to(d, info.method, sizeof info.method / sizeof info.method[0]);
    info.comment = pr_str(d);
    info.error_flags = pr_u32(d);
    info.warning_flags = pr_u32(d);
    info.volumes = pr_u32(d);
    uint32_t flags = pr_u32(d);
    info.has_error = (flags & 1) != 0;
    info.solid = (flags & 2) != 0;
    info.encrypted_headers = (flags & 4) != 0;
    info.is_volume = (flags & 8) != 0;
    info.split = (flags & 16) != 0;
    info.phy_size = pr_u64(d);
    info.headers_size = pr_u64(d);
    info.offset = pr_u64(d);
    if (d->bad) { free((void *)info.comment); return; }
    plat_lock(&j->lock);
    free((void *)j->info.comment);
    j->info = info;
    j->has_info = true;
    plat_unlock(&j->lock);
}

static void take_entries(ArcJob *j, PRd *d) {
    uint32_t n = pr_u32(d);
    plat_lock(&j->lock);
    for (uint32_t i = 0; i < n && !d->bad; i++) {
        if (j->entry_count == j->entry_cap) {
            int cap = j->entry_cap ? j->entry_cap * 2 : 256;
            ArcEntry *e = realloc(j->entries, (size_t)cap * sizeof *e);
            if (!e) { d->bad = true; break; }
            j->entries = e;
            j->entry_cap = cap;
        }
        ArcEntry *e = &j->entries[j->entry_count];
        memset(e, 0, sizeof *e);
        e->index = pr_u32(d);
        uint32_t flags = pr_u32(d);
        e->is_dir = (flags & 1) != 0;
        e->encrypted = (flags & 2) != 0;
        e->link = (flags & 4) != 0;
        e->has_crc = (flags & 8) != 0;
        e->has_block = (flags & 16) != 0;
        e->size = pr_u64(d);
        e->pack_size = pr_u64(d);
        e->mtime = pr_u64(d);
        e->ctime = pr_u64(d);
        e->atime = pr_u64(d);
        e->block = pr_u64(d);
        e->attrib = pr_u32(d);
        e->crc = pr_u32(d);
        e->check = (int)pr_u32(d);
        e->path = pr_str(d);
        pr_str_to(d, e->method, sizeof e->method / sizeof e->method[0]);
        e->comment = pr_str(d);
        e->link_target = pr_str(d);
        if (!d->bad) j->entry_count++;
        else { free((void *)e->path); free((void *)e->comment); free((void *)e->link_target); }
    }
    plat_unlock(&j->lock);
}

static void take_item(ArcJob *j, PRd *d) {
    ArcItemResult it;
    it.index = pr_u32(d);
    it.state = (ArcItemState)pr_u32(d);
    it.why = (ArcWhy)pr_u32(d);
    it.detail = pr_u32(d);
    it.path = pr_str(d);
    if (d->bad) { free((void *)it.path); return; }
    plat_lock(&j->lock);
    if (j->item_count == j->item_cap) {
        int cap = j->item_cap ? j->item_cap * 2 : 64;
        ArcItemResult *v = realloc(j->items, (size_t)cap * sizeof *v);
        if (v) { j->items = v; j->item_cap = cap; }
    }
    if (j->item_count < j->item_cap) j->items[j->item_count++] = it;
    else free((void *)it.path);
    plat_unlock(&j->lock);
}

static unsigned reader(void *arg) {
    ArcJob *j = arg;
    bool protocol = false;
    for (;;) {
        uint32_t type, len;
        uint8_t *p;
        int got = proto_read(j->from_worker, &type, &p, &len);
        if (got < 0) { protocol = true; plat_proc_kill(j->process, 1); break; }
        if (got == 0) break;
        PRd d = { p, p + len, false };
        bool changed = true;
        switch (type) {
        case P_INFO: take_info(j, &d); changed = false; break;
        case P_ENTRIES: take_entries(j, &d); changed = false; break;
        case P_ITEM: take_item(j, &d); changed = false; break;
        case P_PROGRESS: {
            ArcProgress pr;
            pr.phase = (ArcPhase)pr_u32(&d);
            pr.done = pr_u64(&d);
            pr.total = pr_u64(&d);
            plat_lock(&j->lock);
            if (!d.bad) j->progress = pr;
            plat_unlock(&j->lock);
            break;
        }
        case P_ASK_PASSWORD: {
            uint32_t wrong = pr_u32(&d);
            plat_lock(&j->lock);
            memset(&j->question, 0, sizeof j->question);
            j->question.kind = ARC_ASK_PASSWORD;
            j->question.wrong = wrong != 0;
            j->asking = !d.bad && !plat_atomic_get(&j->cancelled);
            plat_unlock(&j->lock);
            break;
        }
        case P_ASK_CONFLICT: {
            ArcQuestion q;
            memset(&q, 0, sizeof q);
            q.kind = ARC_ASK_CONFLICT;
            pr_str_to(&d, q.rel, sizeof q.rel / sizeof q.rel[0]);
            q.new_size = pr_u64(&d);
            q.new_mtime = pr_u64(&d);
            q.old_size = pr_u64(&d);
            q.old_mtime = pr_u64(&d);
            plat_lock(&j->lock);
            j->question = q;
            j->asking = !d.bad && !plat_atomic_get(&j->cancelled);
            plat_unlock(&j->lock);
            break;
        }
        case P_DONE: {
            ArcResult r;
            memset(&r, 0, sizeof r);
            r.status = (ArcStatus)pr_u32(&d);
            r.refusal = (ArcRefusal)pr_u32(&d);
            r.error = pr_u32(&d);
            r.done = pr_u32(&d);
            r.skipped = pr_u32(&d);
            r.refused = pr_u32(&d);
            r.failed = pr_u32(&d);
            r.bytes_in = pr_u64(&d);
            r.bytes_out = pr_u64(&d);
            r.comp_bps = pr_u64(&d);
            r.decomp_bps = pr_u64(&d);
            plat_lock(&j->lock);
            if (!d.bad) { j->result = r; j->got_done = true; }
            plat_unlock(&j->lock);
            changed = false;
            break;
        }
        default: d.bad = true; break;
        }
        free(p);
        if (d.bad) { protocol = true; plat_proc_kill(j->process, 1); break; }
        if (changed) wake(j);
    }
    /* the pipe closed: the worker ended (or was stopped) */
    plat_wait(j->process, CANCEL_GRACE_MS);
    plat_lock_shared(&j->lock);
    bool got_done = j->got_done;
    plat_unlock_shared(&j->lock);
    if (protocol) {
        plat_lock(&j->lock);
        j->got_done = false;
        plat_unlock(&j->lock);
        got_done = false;
    }
    if (!got_done) arc_recover_job(j->journal_dir, j->job_id);   /* only this job's temporary files */
    finish(j, protocol ? ARC_PROTOCOL : ARC_WORKER_STOPPED);
    return 0;
}

/* Stops the worker when a cancel did not end it in time. */
static unsigned watcher(void *arg) {
    ArcJob *j = arg;
    void *ev[2] = { j->done_event, j->cancel_event };
    if (plat_wait_any(ev, 2, PLAT_FOREVER) == 1 && plat_wait_any(ev, 1, CANCEL_GRACE_MS) == PLAT_WAIT_TIMEOUT)
        plat_proc_kill(j->process, 1);
    return 0;
}

/* ---- start --------------------------------------------------------------------------------------------- */

static uint32_t new_job_id(void) {
    uint32_t v = 0;
    while (!v)
        if (!plat_random(&v, sizeof v)) v = (uint32_t)plat_ticks_ms() ^ (plat_process_id() << 12);
    return v;
}

static bool start_worker(ArcJob *j, const wchar_t *exe) {
    PlatFile *child_in = NULL, *child_out = NULL;
    if (!plat_pipe(&child_in, &j->to_worker, 1 << 16, false, false)) return false;
    if (!plat_pipe(&j->from_worker, &child_out, 1 << 16, false, false)) {
        plat_file_close(child_in);
        return false;
    }
    swprintf(j->command_line, 64, L"ConquerorArc.exe --pipe %llu %llu",
             (unsigned long long)plat_worker_pipe_id(child_in), (unsigned long long)plat_worker_pipe_id(child_out));
    wchar_t cmd[64];
    proto_copy(cmd, 64, j->command_line);   /* the start can write to its command line */
    j->process = plat_worker_start(exe, cmd, child_in, child_out);
    plat_file_close(child_in);    /* the worker has its own copies now */
    plat_file_close(child_out);
    return j->process != NULL;
}

ArcJob *arc_start(const ArcRequest *r, void *owner, void (*wake_fn)(void)) {
    ArcJob *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    plat_lock_init(&j->lock);
    plat_lock_init(&j->send_lock);
    j->owner = owner;
    j->wake = wake_fn;
    j->job_id = r->job_id ? r->job_id : new_job_id();
    if (r->journal_dir) {
        size_t n = wcslen(r->journal_dir) + 1;
        j->journal_dir = malloc(n * sizeof(wchar_t));
        if (j->journal_dir) memcpy(j->journal_dir, r->journal_dir, n * sizeof(wchar_t));
    }
    /* ConquerorArc.exe next to this program; a build without the archive engine has none */
    wchar_t exe[PLAT_PATH_MAX];
    int n = plat_exe_path(exe, PLAT_PATH_MAX);
    wchar_t *cut = n ? wcsrchr(exe, PLAT_SEP) : NULL;
    if (cut && (size_t)(cut + 1 - exe) + 17 < PLAT_PATH_MAX) proto_copy(cut + 1, sizeof L"ConquerorArc" PLAT_EXE / sizeof(wchar_t), L"ConquerorArc" PLAT_EXE);
    else cut = NULL;
    if (!cut || plat_attrs(exe) == PLAT_ATTR_INVALID) {
        finish(j, ARC_NOT_AVAILABLE);
        return j;
    }
    j->cancel_event = plat_event_new(true, false);
    j->done_event = plat_event_new(true, false);
    if (!j->cancel_event || !j->done_event || !start_worker(j, exe)) {
        finish(j, ARC_NOT_AVAILABLE);
        return j;
    }
    /* the request, in frames of at most PROTO_MAX_FRAME */
    ArcRequest copy = *r;
    copy.job_id = j->job_id;
    PBuf b = { 0 };
    proto_put_request(&b, &copy);
    bool sent = !b.bad && b.n <= PROTO_MAX_REQUEST;
    for (size_t at = 0; sent && (at < b.n || at == 0);) {
        size_t part = b.n - at > PROTO_MAX_FRAME ? PROTO_MAX_FRAME : b.n - at;
        uint32_t type = at + part == b.n ? P_START : P_START_PART;
        plat_lock(&j->send_lock);
        sent = proto_send(j->to_worker, type, b.p + at, (uint32_t)part);
        plat_unlock(&j->send_lock);
        at += part;
        if (type == P_START) break;
    }
    pb_free(&b);
    j->reader = plat_thread_start(reader, j);
    j->watcher = plat_thread_start(watcher, j);
    if (!j->reader) {
        plat_proc_kill(j->process, 1);
        finish(j, ARC_WORKER_STOPPED);
    }
    (void)sent;   /* a failed send closes the pipe; the reader then ends the job */
    return j;
}

void *arc_owner(ArcJob *j) { return j->owner; }

/* ---- questions, cancel and state ----------------------------------------------------------------------- */

bool arc_question(ArcJob *j, ArcQuestion *q) {
    plat_lock_shared(&j->lock);
    bool asking = j->asking && !j->finished;
    if (asking) *q = j->question;
    plat_unlock_shared(&j->lock);
    return asking;
}

static bool take_question(ArcJob *j, ArcAsk kind) {
    plat_lock(&j->lock);
    bool ok = j->asking && j->question.kind == kind;
    if (ok) j->asking = false;
    plat_unlock(&j->lock);
    return ok;
}

void arc_answer_password(ArcJob *j, const wchar_t *password) {
    if (!take_question(j, ARC_ASK_PASSWORD)) return;
    PBuf b = { 0 };
    pb_u32(&b, password ? 1 : 0);
    pb_str(&b, password ? password : L"");
    send(j, P_PASSWORD, &b);
    pb_free(&b);   /* clears the copy of the password */
}

void arc_answer_conflict(ArcJob *j, ArcRule rule, bool all) {
    if (!take_question(j, ARC_ASK_CONFLICT)) return;
    if (rule == ARC_RULE_ASK) { arc_cancel(j); return; }
    PBuf b = { 0 };
    pb_u32(&b, (uint32_t)rule);
    pb_u32(&b, all ? 1 : 0);
    send(j, P_ANSWER, &b);
    pb_free(&b);
}

void arc_cancel(ArcJob *j) {
    if (plat_atomic_set(&j->cancelled, 1)) return;
    plat_lock(&j->lock);
    j->asking = false;
    bool finished = j->finished;
    plat_unlock(&j->lock);
    if (finished) return;
    PBuf b = { 0 };
    send(j, P_CANCEL, &b);
    pb_free(&b);
    if (j->cancel_event) plat_event_set(j->cancel_event);
}

void arc_progress(ArcJob *j, ArcProgress *p) {
    plat_lock_shared(&j->lock);
    *p = j->progress;
    plat_unlock_shared(&j->lock);
}

const ArcInfo *arc_info(ArcJob *j) {
    plat_lock_shared(&j->lock);
    bool have = j->finished && j->has_info;
    plat_unlock_shared(&j->lock);
    return have ? &j->info : NULL;
}

const ArcEntry *arc_items(ArcJob *j, int *count) {
    plat_lock_shared(&j->lock);
    bool done = j->finished;
    plat_unlock_shared(&j->lock);
    *count = done ? j->entry_count : 0;
    return done ? j->entries : NULL;
}

const ArcItemResult *arc_item_results(ArcJob *j, int *count) {
    plat_lock_shared(&j->lock);
    bool done = j->finished;
    plat_unlock_shared(&j->lock);
    *count = done ? j->item_count : 0;
    return done ? j->items : NULL;
}

bool arc_finished(ArcJob *j, ArcResult *r) {
    plat_lock_shared(&j->lock);
    bool done = j->finished;
    if (done && r) *r = j->result;
    plat_unlock_shared(&j->lock);
    return done;
}

void arc_free(ArcJob *j) {
    if (!j) return;
    if (!arc_finished(j, NULL)) arc_cancel(j);
    if (j->reader) { plat_thread_join(j->reader, PLAT_FOREVER); plat_thread_free(j->reader); }
    if (j->watcher) { plat_thread_join(j->watcher, PLAT_FOREVER); plat_thread_free(j->watcher); }
    plat_proc_free(j->process);   /* closes the job too */
    plat_file_close(j->to_worker);
    plat_file_close(j->from_worker);
    plat_event_free(j->cancel_event);
    plat_event_free(j->done_event);
    free((void *)j->info.comment);
    for (int i = 0; i < j->entry_count; i++) {
        free((void *)j->entries[i].path);
        free((void *)j->entries[i].comment);
        free((void *)j->entries[i].link_target);
    }
    for (int i = 0; i < j->item_count; i++) free((void *)j->items[i].path);
    free(j->entries);
    free(j->items);
    free(j->journal_dir);
    free(j);
}

/* ---- tests only ---------------------------------------------------------------------------------------- */

const wchar_t *arc_test_command_line(ArcJob *j) { return j->command_line; }
void *arc_test_process(ArcJob *j) { return j->process; }

bool arc_test_send_header(ArcJob *j, uint32_t length, uint32_t type) {
    uint8_t head[8];
    memcpy(head, &length, 4);
    memcpy(head + 4, &type, 4);
    plat_lock(&j->send_lock);
    bool ok = j->to_worker && proto_write_all(j->to_worker, head, 8);
    plat_unlock(&j->send_lock);
    return ok;
}
