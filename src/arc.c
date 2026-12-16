/* arc.c: archive jobs through ConquerorArc.exe (arc.h). The host makes two anonymous pipes. Only the two child
 * ends are inheritable, and PROC_THREAD_ATTRIBUTE_HANDLE_LIST gives the worker only those two. The command line has
 * no path and no password: "ConquerorArc.exe --pipe <in> <out>". The worker runs in a job object with
 * KILL_ON_JOB_CLOSE and DIE_ON_UNHANDLED_EXCEPTION. A reader thread fills the job state under an SRWLOCK and calls
 * wake without the lock. A watcher thread stops the worker 10 seconds after a cancel that did not end it. */
#include <windows.h>
#include <bcrypt.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arc.h"
#include "arc/proto.h"

#define CANCEL_GRACE_MS 10000

struct ArcJob {
    SRWLOCK lock;
    CRITICAL_SECTION send_lock;
    void *owner;
    void (*wake)(void);
    uint32_t job_id;
    wchar_t *journal_dir;
    wchar_t command_line[64];
    HANDLE process, job_object, to_worker, from_worker, reader, watcher, cancel_event, done_event;
    volatile LONG cancelled;
    /* the state (under lock) */
    bool finished, got_done;
    ArcResult result;
    bool asking;
    ArcQuestion question;
    ArcProgress progress;
    ArcEntry *entries;
    int entry_count, entry_cap;
    ArcItemResult *items;
    int item_count, item_cap;
};

static void wake(ArcJob *j) {
    if (j->wake) j->wake();
}

static void finish(ArcJob *j, ArcStatus status) {
    AcquireSRWLockExclusive(&j->lock);
    if (!j->got_done) {
        memset(&j->result, 0, sizeof j->result);
        j->result.status = status;
    }
    j->asking = false;
    j->finished = true;
    ReleaseSRWLockExclusive(&j->lock);
    if (j->done_event) SetEvent(j->done_event);
    wake(j);
}

static bool send(ArcJob *j, uint32_t type, PBuf *b) {
    if (b->bad || !j->to_worker) return false;
    EnterCriticalSection(&j->send_lock);
    bool ok = proto_send(j->to_worker, type, b->p, (uint32_t)b->n);
    LeaveCriticalSection(&j->send_lock);
    return ok;
}

/* ---- the reader thread --------------------------------------------------------------------------------- */

static void take_entries(ArcJob *j, PRd *d) {
    uint32_t n = pr_u32(d);
    AcquireSRWLockExclusive(&j->lock);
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
        e->size = pr_u64(d);
        e->pack_size = pr_u64(d);
        e->mtime = pr_u64(d);
        e->attrib = pr_u32(d);
        e->check = (int)pr_u32(d);
        e->path = pr_str(d);
        if (!d->bad) j->entry_count++;
        else free((void *)e->path);
    }
    ReleaseSRWLockExclusive(&j->lock);
}

static void take_item(ArcJob *j, PRd *d) {
    ArcItemResult it;
    it.index = pr_u32(d);
    it.state = (ArcItemState)pr_u32(d);
    it.why = (ArcWhy)pr_u32(d);
    it.detail = pr_u32(d);
    it.path = pr_str(d);
    if (d->bad) { free((void *)it.path); return; }
    AcquireSRWLockExclusive(&j->lock);
    if (j->item_count == j->item_cap) {
        int cap = j->item_cap ? j->item_cap * 2 : 64;
        ArcItemResult *v = realloc(j->items, (size_t)cap * sizeof *v);
        if (v) { j->items = v; j->item_cap = cap; }
    }
    if (j->item_count < j->item_cap) j->items[j->item_count++] = it;
    else free((void *)it.path);
    ReleaseSRWLockExclusive(&j->lock);
}

static DWORD WINAPI reader(void *arg) {
    ArcJob *j = arg;
    bool protocol = false;
    for (;;) {
        uint32_t type, len;
        uint8_t *p;
        int got = proto_read(j->from_worker, &type, &p, &len);
        if (got < 0) { protocol = true; TerminateJobObject(j->job_object, 1); break; }
        if (got == 0) break;
        PRd d = { p, p + len, false };
        bool changed = true;
        switch (type) {
        case P_ENTRIES: take_entries(j, &d); changed = false; break;
        case P_ITEM: take_item(j, &d); changed = false; break;
        case P_PROGRESS: {
            ArcProgress pr;
            pr.phase = (ArcPhase)pr_u32(&d);
            pr.done = pr_u64(&d);
            pr.total = pr_u64(&d);
            AcquireSRWLockExclusive(&j->lock);
            if (!d.bad) j->progress = pr;
            ReleaseSRWLockExclusive(&j->lock);
            break;
        }
        case P_ASK_PASSWORD: {
            uint32_t wrong = pr_u32(&d);
            AcquireSRWLockExclusive(&j->lock);
            memset(&j->question, 0, sizeof j->question);
            j->question.kind = ARC_ASK_PASSWORD;
            j->question.wrong = wrong != 0;
            j->asking = !d.bad && !j->cancelled;
            ReleaseSRWLockExclusive(&j->lock);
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
            AcquireSRWLockExclusive(&j->lock);
            j->question = q;
            j->asking = !d.bad && !j->cancelled;
            ReleaseSRWLockExclusive(&j->lock);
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
            AcquireSRWLockExclusive(&j->lock);
            if (!d.bad) { j->result = r; j->got_done = true; }
            ReleaseSRWLockExclusive(&j->lock);
            changed = false;
            break;
        }
        default: d.bad = true; break;
        }
        free(p);
        if (d.bad) { protocol = true; TerminateJobObject(j->job_object, 1); break; }
        if (changed) wake(j);
    }
    /* the pipe closed: the worker ended (or was stopped) */
    WaitForSingleObject(j->process, CANCEL_GRACE_MS);
    AcquireSRWLockShared(&j->lock);
    bool got_done = j->got_done;
    ReleaseSRWLockShared(&j->lock);
    if (protocol) {
        AcquireSRWLockExclusive(&j->lock);
        j->got_done = false;
        ReleaseSRWLockExclusive(&j->lock);
        got_done = false;
    }
    if (!got_done) arc_recover_job(j->journal_dir, j->job_id);   /* only this job's temporary files */
    finish(j, protocol ? ARC_PROTOCOL : ARC_WORKER_STOPPED);
    return 0;
}

/* Stops the worker when a cancel did not end it in time. */
static DWORD WINAPI watcher(void *arg) {
    ArcJob *j = arg;
    HANDLE ev[2] = { j->done_event, j->cancel_event };
    if (WaitForMultipleObjects(2, ev, FALSE, INFINITE) == WAIT_OBJECT_0 + 1 &&
        WaitForSingleObject(j->done_event, CANCEL_GRACE_MS) == WAIT_TIMEOUT)
        TerminateJobObject(j->job_object, 1);
    return 0;
}

/* ---- start --------------------------------------------------------------------------------------------- */

static uint32_t new_job_id(void) {
    uint32_t v = 0;
    while (!v)
        if (BCryptGenRandom(NULL, (PUCHAR)&v, sizeof v, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
            v = GetTickCount() ^ (GetCurrentProcessId() << 12);
    return v;
}

static bool start_worker(ArcJob *j, const wchar_t *exe) {
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, FALSE };
    HANDLE child_in = NULL, child_out = NULL;
    if (!CreatePipe(&child_in, &j->to_worker, &sa, 1 << 16)) return false;
    if (!CreatePipe(&j->from_worker, &child_out, &sa, 1 << 16)) {
        CloseHandle(child_in);
        return false;
    }
    bool ok = SetHandleInformation(child_in, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) &&
              SetHandleInformation(child_out, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    HANDLE list[2] = { child_in, child_out };
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = ok ? malloc(size) : NULL;
    ok = attrs && InitializeProcThreadAttributeList(attrs, 1, 0, &size) &&
         UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list, sizeof list, NULL, NULL);
    j->job_object = ok ? CreateJobObjectW(NULL, NULL) : NULL;
    if (j->job_object) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
        memset(&li, 0, sizeof li);
        li.BasicLimitInformation.LimitFlags =
            JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
        ok = SetInformationJobObject(j->job_object, JobObjectExtendedLimitInformation, &li, sizeof li) != 0;
    } else ok = false;
    if (ok) {
        swprintf(j->command_line, 64, L"ConquerorArc.exe --pipe %llu %llu", (unsigned long long)(uintptr_t)child_in,
                 (unsigned long long)(uintptr_t)child_out);
        wchar_t cmd[64];
        proto_copy(cmd, 64, j->command_line);   /* CreateProcessW can write to its command line */
        STARTUPINFOEXW si;
        memset(&si, 0, sizeof si);
        si.StartupInfo.cb = sizeof si;
        si.lpAttributeList = attrs;
        PROCESS_INFORMATION pi;
        ok = CreateProcessW(exe, cmd, NULL, NULL, TRUE,
                            EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_NO_WINDOW, NULL, NULL,
                            &si.StartupInfo, &pi) != 0;
        if (ok) {
            if (!AssignProcessToJobObject(j->job_object, pi.hProcess)) {
                TerminateProcess(pi.hProcess, 1);
                ok = false;
            } else ResumeThread(pi.hThread);
            CloseHandle(pi.hThread);
            if (ok) j->process = pi.hProcess;
            else CloseHandle(pi.hProcess);
        }
    }
    if (attrs) {
        DeleteProcThreadAttributeList(attrs);
        free(attrs);
    }
    CloseHandle(child_in);    /* the worker has its own copies now */
    CloseHandle(child_out);
    return ok;
}

ArcJob *arc_start(const ArcRequest *r, void *owner, void (*wake_fn)(void)) {
    ArcJob *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    InitializeSRWLock(&j->lock);
    InitializeCriticalSection(&j->send_lock);
    j->owner = owner;
    j->wake = wake_fn;
    j->job_id = r->job_id ? r->job_id : new_job_id();
    if (r->journal_dir) {
        size_t n = wcslen(r->journal_dir) + 1;
        j->journal_dir = malloc(n * sizeof(wchar_t));
        if (j->journal_dir) memcpy(j->journal_dir, r->journal_dir, n * sizeof(wchar_t));
    }
    /* ConquerorArc.exe next to this program; a build without the archive engine has none */
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    wchar_t *cut = n && n < MAX_PATH ? wcsrchr(exe, L'\\') : NULL;
    if (cut && (size_t)(cut + 1 - exe) + 17 < MAX_PATH) proto_copy(cut + 1, 17, L"ConquerorArc.exe");
    else cut = NULL;
    if (!cut || GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) {
        finish(j, ARC_NOT_AVAILABLE);
        return j;
    }
    j->cancel_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    j->done_event = CreateEventW(NULL, TRUE, FALSE, NULL);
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
        EnterCriticalSection(&j->send_lock);
        sent = proto_send(j->to_worker, type, b.p + at, (uint32_t)part);
        LeaveCriticalSection(&j->send_lock);
        at += part;
        if (type == P_START) break;
    }
    pb_free(&b);
    j->reader = CreateThread(NULL, 0, reader, j, 0, NULL);
    j->watcher = CreateThread(NULL, 0, watcher, j, 0, NULL);
    if (!j->reader) {
        TerminateJobObject(j->job_object, 1);
        finish(j, ARC_WORKER_STOPPED);
    }
    (void)sent;   /* a failed send closes the pipe; the reader then ends the job */
    return j;
}

void *arc_owner(ArcJob *j) { return j->owner; }

/* ---- questions, cancel and state ----------------------------------------------------------------------- */

bool arc_question(ArcJob *j, ArcQuestion *q) {
    AcquireSRWLockShared(&j->lock);
    bool asking = j->asking && !j->finished;
    if (asking) *q = j->question;
    ReleaseSRWLockShared(&j->lock);
    return asking;
}

static bool take_question(ArcJob *j, ArcAsk kind) {
    AcquireSRWLockExclusive(&j->lock);
    bool ok = j->asking && j->question.kind == kind;
    if (ok) j->asking = false;
    ReleaseSRWLockExclusive(&j->lock);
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
    if (InterlockedExchange(&j->cancelled, 1)) return;
    AcquireSRWLockExclusive(&j->lock);
    j->asking = false;
    bool finished = j->finished;
    ReleaseSRWLockExclusive(&j->lock);
    if (finished) return;
    PBuf b = { 0 };
    send(j, P_CANCEL, &b);
    pb_free(&b);
    if (j->cancel_event) SetEvent(j->cancel_event);
}

void arc_progress(ArcJob *j, ArcProgress *p) {
    AcquireSRWLockShared(&j->lock);
    *p = j->progress;
    ReleaseSRWLockShared(&j->lock);
}

const ArcEntry *arc_items(ArcJob *j, int *count) {
    AcquireSRWLockShared(&j->lock);
    bool done = j->finished;
    ReleaseSRWLockShared(&j->lock);
    *count = done ? j->entry_count : 0;
    return done ? j->entries : NULL;
}

const ArcItemResult *arc_item_results(ArcJob *j, int *count) {
    AcquireSRWLockShared(&j->lock);
    bool done = j->finished;
    ReleaseSRWLockShared(&j->lock);
    *count = done ? j->item_count : 0;
    return done ? j->items : NULL;
}

bool arc_finished(ArcJob *j, ArcResult *r) {
    AcquireSRWLockShared(&j->lock);
    bool done = j->finished;
    if (done && r) *r = j->result;
    ReleaseSRWLockShared(&j->lock);
    return done;
}

void arc_free(ArcJob *j) {
    if (!j) return;
    if (!arc_finished(j, NULL)) arc_cancel(j);
    if (j->reader) { WaitForSingleObject(j->reader, INFINITE); CloseHandle(j->reader); }
    if (j->watcher) { WaitForSingleObject(j->watcher, INFINITE); CloseHandle(j->watcher); }
    HANDLE hs[] = { j->process, j->job_object, j->to_worker, j->from_worker, j->cancel_event, j->done_event };
    for (int i = 0; i < (int)(sizeof hs / sizeof hs[0]); i++)
        if (hs[i]) CloseHandle(hs[i]);
    for (int i = 0; i < j->entry_count; i++) free((void *)j->entries[i].path);
    for (int i = 0; i < j->item_count; i++) free((void *)j->items[i].path);
    free(j->entries);
    free(j->items);
    free(j->journal_dir);
    DeleteCriticalSection(&j->send_lock);
    free(j);
}

/* ---- tests only ---------------------------------------------------------------------------------------- */

const wchar_t *arc_test_command_line(ArcJob *j) { return j->command_line; }
void *arc_test_process(ArcJob *j) { return j->process; }

bool arc_test_send_header(ArcJob *j, uint32_t length, uint32_t type) {
    uint8_t head[8];
    memcpy(head, &length, 4);
    memcpy(head + 4, &type, 4);
    EnterCriticalSection(&j->send_lock);
    bool ok = j->to_worker && proto_write_all(j->to_worker, head, 8);
    LeaveCriticalSection(&j->send_lock);
    return ok;
}
