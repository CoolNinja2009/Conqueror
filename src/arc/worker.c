/* worker.c: ConquerorArc.exe, one archive job in its own process. The command line is only
 * "ConquerorArc.exe --pipe <in> <out>" (two inherited pipe handles). The request, the passwords and the answers come
 * as frames (proto.h). The engine runs on the main thread; a reader thread takes CANCEL, PASSWORD and ANSWER frames
 * and gives them to the engine through one slot and an event. 7z.dll is loaded by full path from this folder. */
#include <windows.h>
#include <shellapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "engine.h"
#include "proto.h"

#define PROGRESS_MS 100
#define ENTRY_BATCH (256u << 10)
#define MAX_PASSWORD_TRIES 20

typedef struct Worker {
    HANDLE in, out;
    CRITICAL_SECTION send_lock;
    volatile LONG cancel, broken, protocol, declined;
    HANDLE answer;           /* auto-reset: a PASSWORD or ANSWER frame, or a cancel */
    /* the slot, written by the reader thread before it sets answer */
    wchar_t pw[512];
    LONG pw_given;
    LONG rule, all;
    /* progress and list batches (engine thread only) */
    ULONGLONG last_progress;
    ArcPhase last_phase;
    PBuf entries;
    uint32_t entry_count;
} Worker;

static Worker w;

static void send_frame(uint32_t type, PBuf *b) {
    if (b->bad) { InterlockedExchange(&w.protocol, 1); return; }
    EnterCriticalSection(&w.send_lock);
    if (!w.broken && !proto_send(w.out, type, b->p, (uint32_t)b->n)) {
        InterlockedExchange(&w.broken, 1);
        InterlockedExchange(&w.cancel, 1);
    }
    LeaveCriticalSection(&w.send_lock);
}

/* ---- the reader thread --------------------------------------------------------------------------------- */

static DWORD WINAPI reader(void *arg) {
    (void)arg;
    for (;;) {
        uint32_t type, len;
        uint8_t *p;
        int got = proto_read(w.in, &type, &p, &len);
        if (got <= 0) {
            if (got < 0) InterlockedExchange(&w.protocol, 1);
            else InterlockedExchange(&w.broken, 1);
            InterlockedExchange(&w.cancel, 1);
            SetEvent(w.answer);
            return 0;
        }
        PRd d = { p, p + len, false };
        if (type == P_CANCEL) {
            InterlockedExchange(&w.cancel, 1);
            SetEvent(w.answer);
        } else if (type == P_PASSWORD) {
            uint32_t given = pr_u32(&d);
            pr_str_to(&d, w.pw, sizeof w.pw / sizeof w.pw[0]);
            InterlockedExchange(&w.pw_given, given && !d.bad);
            SetEvent(w.answer);
        } else if (type == P_ANSWER) {
            InterlockedExchange(&w.rule, (LONG)pr_u32(&d));
            InterlockedExchange(&w.all, (LONG)pr_u32(&d));
            SetEvent(w.answer);
        } else {
            InterlockedExchange(&w.protocol, 1);   /* a second START, or an unknown frame */
            InterlockedExchange(&w.cancel, 1);
            SetEvent(w.answer);
        }
        SecureZeroMemory(p, len);
        free(p);
    }
}

/* ---- the engine's callbacks ---------------------------------------------------------------------------- */

static void flush_entries(void) {
    if (!w.entry_count) return;
    PBuf b = { 0 };
    pb_u32(&b, w.entry_count);
    pb_raw(&b, w.entries.p, w.entries.n);
    send_frame(P_ENTRIES, &b);
    pb_free(&b);
    w.entries.n = 0;
    w.entry_count = 0;
}

static bool on_password(void *u, bool wrong, wchar_t *buf, int cap) {
    (void)u;
    if (w.cancel) return false;
    flush_entries();
    InterlockedExchange(&w.pw_given, 0);
    ResetEvent(w.answer);
    PBuf b = { 0 };
    pb_u32(&b, wrong ? 1 : 0);
    send_frame(P_ASK_PASSWORD, &b);
    pb_free(&b);
    WaitForSingleObject(w.answer, INFINITE);
    bool ok = !w.cancel && w.pw_given;
    if (ok) wcsncpy_s(buf, (size_t)cap, w.pw, _TRUNCATE);
    else if (!w.cancel) {
        InterlockedExchange(&w.declined, 1);   /* no password: the job is cancelled */
        InterlockedExchange(&w.cancel, 1);
    }
    SecureZeroMemory(w.pw, sizeof w.pw);
    return ok;
}

static ArcRule on_conflict(void *u, const wchar_t *rel, uint64_t new_size, uint64_t new_mtime, uint64_t old_size,
                           uint64_t old_mtime, bool *for_all) {
    (void)u;
    if (w.cancel) return ARC_RULE_ASK;
    ResetEvent(w.answer);
    PBuf b = { 0 };
    pb_str(&b, rel);
    pb_u64(&b, new_size);
    pb_u64(&b, new_mtime);
    pb_u64(&b, old_size);
    pb_u64(&b, old_mtime);
    send_frame(P_ASK_CONFLICT, &b);
    pb_free(&b);
    WaitForSingleObject(w.answer, INFINITE);
    if (w.cancel) return ARC_RULE_ASK;
    ArcRule rule = (ArcRule)w.rule;
    if (rule != ARC_RULE_REPLACE && rule != ARC_RULE_SKIP && rule != ARC_RULE_KEEP_BOTH) rule = ARC_RULE_ASK;
    *for_all = w.all != 0;
    return rule;
}

static void on_progress(void *u, ArcPhase phase, uint64_t done, uint64_t total) {
    (void)u;
    ULONGLONG now = GetTickCount64();
    if (phase == w.last_phase && now - w.last_progress < PROGRESS_MS) return;
    w.last_phase = phase;
    w.last_progress = now;
    PBuf b = { 0 };
    pb_u32(&b, (uint32_t)phase);
    pb_u64(&b, done);
    pb_u64(&b, total);
    send_frame(P_PROGRESS, &b);
    pb_free(&b);
}

static void on_entry(void *u, const ArcEntry *e) {
    (void)u;
    PBuf *b = &w.entries;
    pb_u32(b, e->index);
    pb_u32(b, (e->is_dir ? 1u : 0u) | (e->encrypted ? 2u : 0u) | (e->link ? 4u : 0u));
    pb_u64(b, e->size);
    pb_u64(b, e->pack_size);
    pb_u64(b, e->mtime);
    pb_u32(b, e->attrib);
    pb_u32(b, (uint32_t)e->check);
    pb_str(b, e->path);
    w.entry_count++;
    if (b->n >= ENTRY_BATCH) flush_entries();
}

static void on_item(void *u, uint32_t index, const wchar_t *path, ArcItemState st, ArcWhy why, uint32_t detail) {
    (void)u;
    if (st == ARC_ITEM_DONE) return;   /* DONE has the counts; only the exceptions travel */
    PBuf b = { 0 };
    pb_u32(&b, index);
    pb_u32(&b, (uint32_t)st);
    pb_u32(&b, (uint32_t)why);
    pb_u32(&b, detail);
    pb_str(&b, path);
    send_frame(P_ITEM, &b);
    pb_free(&b);
}

static bool on_cancelled(void *u) {
    (void)u;
    return w.cancel != 0;
}

static void send_done(const ArcResult *r) {
    PBuf b = { 0 };
    pb_u32(&b, (uint32_t)r->status);
    pb_u32(&b, (uint32_t)r->refusal);
    pb_u32(&b, r->error);
    pb_u32(&b, r->done);
    pb_u32(&b, r->skipped);
    pb_u32(&b, r->refused);
    pb_u32(&b, r->failed);
    pb_u64(&b, r->bytes_in);
    pb_u64(&b, r->bytes_out);
    send_frame(P_DONE, &b);
    pb_free(&b);
}

static void done_with(ArcStatus st) {
    ArcResult r;
    memset(&r, 0, sizeof r);
    r.status = st;
    send_done(&r);
}

/* ---- main ---------------------------------------------------------------------------------------------- */

/* Reads the START frames into one request. false: a protocol error or a closed pipe. */
static bool read_request(PBuf *req) {
    for (;;) {
        uint32_t type, len;
        uint8_t *p;
        int got = proto_read(w.in, &type, &p, &len);
        if (got <= 0) return false;
        bool ok = (type == P_START || type == P_START_PART) && req->n + len <= PROTO_MAX_REQUEST;
        if (ok) pb_raw(req, p, len);
        SecureZeroMemory(p, len);
        free(p);
        if (!ok || req->bad) return false;
        if (type == P_START) return true;
    }
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show) {
    (void)inst; (void)prev; (void)cmd; (void)show;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc != 4 || wcscmp(argv[1], L"--pipe")) return 2;
    w.in = (HANDLE)(uintptr_t)_wcstoui64(argv[2], NULL, 10);
    w.out = (HANDLE)(uintptr_t)_wcstoui64(argv[3], NULL, 10);
    LocalFree(argv);
    InitializeCriticalSection(&w.send_lock);
    w.answer = CreateEventW(NULL, FALSE, FALSE, NULL);

    PBuf raw = { 0 };
    if (!read_request(&raw)) {
        done_with(ARC_PROTOCOL);
        pb_free(&raw);
        return 3;
    }
    ArcRequest r;
    PRd d = { raw.p, raw.p + raw.n, false };
    bool parsed = proto_get_request(&d, &r);
    pb_free(&raw);
    if (!parsed) { done_with(ARC_PROTOCOL); return 3; }

    wchar_t dll[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, dll, MAX_PATH);
    wchar_t *cut = n && n < MAX_PATH ? wcsrchr(dll, L'\\') : NULL;
    if (!cut || wcscpy_s(cut + 1, MAX_PATH - (size_t)(cut + 1 - dll), L"7z.dll") != 0 || !arc_engine_load(dll)) {
        proto_free_request(&r);
        done_with(ARC_NOT_AVAILABLE);
        return 4;
    }

    HANDLE th = CreateThread(NULL, 0, reader, NULL, 0, NULL);
    if (!th) { proto_free_request(&r); done_with(ARC_IO); return 5; }
    ArcIO io;
    memset(&io, 0, sizeof io);
    io.password = on_password;
    io.conflict = on_conflict;
    io.progress = on_progress;
    io.entry = on_entry;
    io.item = on_item;
    io.cancelled = on_cancelled;
    ArcResult res;
    bool wrong = false;
    for (int tries = 0;; tries++) {
        arc_engine_run(&r, &io, wrong, &res);
        if (res.status != ARC_WRONG_PASSWORD || w.cancel || tries >= MAX_PASSWORD_TRIES) break;
        wrong = true;   /* ask again, and say the last one was wrong */
        w.entries.n = 0;
        w.entry_count = 0;
    }
    flush_entries();
    if (w.protocol) res.status = ARC_PROTOCOL;
    else if (w.declined && (res.status == ARC_NO_PASSWORD || res.status == ARC_CANCELLED)) res.status = ARC_CANCELLED;
    send_done(&res);
    SecureZeroMemory(w.pw, sizeof w.pw);
    pb_free(&w.entries);
    proto_free_request(&r);
    return 0;   /* the reader thread ends with the process */
}
