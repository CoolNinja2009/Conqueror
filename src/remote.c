/* remote.c: the client of ConquerorRemote.exe (remote.h). Protocol: docs/notes/remote-protocol.md.
 *
 * One reader thread reads each frame and gives it to the call with the frame's id. A call waits on the condition
 * variable for its frames. Writes take the write lock, so the frames of two calls do not mix. A broken pipe ends
 * every waiting call with REMOTE_E_GONE; the next call starts a new process. */
#include "remote.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat.h"
#include "plat/plat_pipe_client.h"
#include "plat/plat_paths.h"
#include "util.h"

#define PROTO_VERSION 1
#define MAX_FRAME (4u << 20)
#define MAX_QUEUED 8           /* frames that wait for one call before the reader waits too (back pressure) */
#define START_TIMEOUT_MS 10000

/* Request and reply kinds (proto.rs). */
enum {
    K_HELLO = 1, K_PING = 2, K_CANCEL = 3, K_OPEN = 10, K_CLOSE = 11, K_LIST = 12, K_STAT = 13, K_READ = 14,
    K_WRITE = 15, K_MKDIR = 16, K_DELETE = 17, K_RENAME = 18, K_SET_CREDENTIAL = 19, K_FORGET_CREDENTIAL = 20,
    K_TRUST_HOST_KEY = 21, K_DEVICES = 22, K_NETBOOT = 80,
    K_NET_STATUS = 40, K_NET_SETUP = 41, K_NET_UNLOCK = 42, K_NET_LOCK = 43, K_NET_CONFIRM = 44, K_NET_SET = 45,
    K_NET_RECOVERY = 46, K_NET_RESTORE = 47, K_NET_RESET = 48, K_NET_WATCH = 50, K_NET_PAIR = 51,
    K_NET_PAIR_ANSWER = 52, K_NET_SEND = 53, K_NET_OFFER_ANSWER = 54, K_NET_FORGET = 55, K_NET_TRANSFER_CANCEL = 56,
    K_NET_SHARES = 57, K_NET_SHARE_SET = 58, K_NET_SHARE_ALLOW = 59, K_NET_GUEST_CODE = 60, K_NET_GUEST_JOIN = 61,
    K_NET_SYNC_SET = 62, K_NET_PROGRESS_PUT = 63, K_NET_COMMAND = 64, K_NET_NOTICE = 68, K_NET_STREAM = 65, K_NET_ADD_ADDRESS = 66,
    K_NET_LOCALSEND = 67,
    K_DL_ADD = 70, K_DL_WATCH = 71, K_DL_CTRL = 72, K_DL_DETAIL = 73, K_DL_SET = 74, K_DL_CHOOSE = 75, K_DL_OPTIONS = 76,
    R_HELLO_OK = 101, R_OK = 102, R_ERROR = 103, R_OPENED = 104, R_ENTRIES = 105, R_DATA = 106, R_STAT_OK = 107,
    R_AUTH_NEEDED = 108, R_HOST_KEY = 109, R_WRITTEN = 110, R_NET_STATE = 120, R_NET_RECOVERY_CODE = 121,
    R_NET_EVENT = 122, R_NET_STARTED = 123, R_NET_TEXT = 124, R_NET_SHARE_LIST = 125, R_DL_EVENT = 130
};

typedef struct Frame {
    struct Frame *next;
    uint32_t n;
    uint8_t *body;             /* n bytes, in the same allocation, after the struct */
} Frame;

typedef struct Call {
    struct Call *next;
    uint32_t id;
    Frame *head, *tail;
    int queued;
    bool gone;                 /* the process ended while the call waited */
} Call;

static struct {
    PlatLock lock;             /* everything below except the pipe's I/O */
    PlatCond cond;
    PlatLock write_lock;
    PlatProc *proc;
    PlatPipeClient *pipe;
    PlatThread *reader;
    bool broken;               /* the pipe failed: no more I/O on it */
    bool starting;
    bool quitting;
    uint64_t epoch;
    uint32_t next_id;
    uint64_t last_start_ms;
    Call *calls;
    wchar_t exe[PLAT_PATH_MAX];
    wchar_t test_root[PLAT_PATH_MAX];
} R;

/* ---- writing messages -------------------------------------------------------------------------------------------- */

typedef struct Buf {
    uint8_t *p;
    uint32_t n, cap;
    bool failed;
} Buf;

static void put(Buf *b, const void *data, uint32_t n) {
    if (b->failed) return;
    if (b->n + n > b->cap) {
        uint32_t cap = b->cap ? b->cap : 256;
        while (cap < b->n + n) cap *= 2;
        uint8_t *p = cap <= MAX_FRAME + 4 ? realloc(b->p, cap) : NULL;
        if (!p) { b->failed = true; return; }
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, data, n);
    b->n += n;
}
static void put_u8(Buf *b, uint8_t v) { put(b, &v, 1); }
static void put_u16(Buf *b, uint16_t v) { uint8_t a[2] = { (uint8_t)v, (uint8_t)(v >> 8) }; put(b, a, 2); }
static void put_u32(Buf *b, uint32_t v) {
    uint8_t a[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    put(b, a, 4);
}
static void put_u64(Buf *b, uint64_t v) { put_u32(b, (uint32_t)v); put_u32(b, (uint32_t)(v >> 32)); }
static void put_bytes(Buf *b, const void *p, uint32_t n) { put_u32(b, n); put(b, p, n); }
static void put_str(Buf *b, const char *s) { put_bytes(b, s, (uint32_t)strlen(s)); }

/* A new message: the length (filled in by send), the kind and the id. */
static void begin(Buf *b, uint16_t kind, uint32_t id) {
    put_u32(b, 0);
    put_u16(b, kind);
    put_u32(b, id);
}

/* ---- reading messages -------------------------------------------------------------------------------------------- */

typedef struct Rd {
    const uint8_t *p;
    uint32_t n, at;
    bool bad;
} Rd;

static const uint8_t *take(Rd *r, uint32_t n) {
    if (r->bad || n > r->n - r->at) { r->bad = true; return NULL; }
    const uint8_t *p = r->p + r->at;
    r->at += n;
    return p;
}
static uint8_t get_u8(Rd *r) { const uint8_t *p = take(r, 1); return p ? p[0] : 0; }
static uint16_t get_u16(Rd *r) { const uint8_t *p = take(r, 2); return p ? (uint16_t)(p[0] | p[1] << 8) : 0; }
static uint32_t get_u32(Rd *r) {
    const uint8_t *p = take(r, 4);
    return p ? (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24 : 0;
}
static uint64_t get_u64(Rd *r) { uint64_t lo = get_u32(r); return lo | (uint64_t)get_u32(r) << 32; }
static bool get_bool(Rd *r) {
    uint8_t v = get_u8(r);
    if (v > 1) r->bad = true;
    return v == 1;
}
/* A string: points into the frame (not NUL-terminated), *len gets its length. A string with a NUL is bad. */
static const char *get_str(Rd *r, uint32_t *len) {
    uint32_t n = get_u32(r);
    const uint8_t *p = take(r, n);
    if (p && memchr(p, 0, n)) { r->bad = true; return NULL; }
    *len = p ? n : 0;
    return (const char *)p;
}
/* Copies a string into out (cut to cap - 1 bytes at a character boundary). */
static void get_str_to(Rd *r, char *out, int cap) {
    uint32_t n;
    const char *s = get_str(r, &n);
    if (!s) { if (cap) out[0] = 0; return; }
    if (n > (uint32_t)cap - 1) {
        n = (uint32_t)cap - 1;
        while (n && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    }
    memcpy(out, s, n);
    out[n] = 0;
}

/* ---- the process --------------------------------------------------------------------------------------------- */

/* Called with R.lock: every waiting call fails, and no new I/O starts on the pipe. */
static void mark_gone(void) {
    R.broken = true;
    for (Call *c = R.calls; c; c = c->next) c->gone = true;
    plat_cond_wake_all(&R.cond);
}

static unsigned reader_main(void *arg) {
    PlatPipeClient *pipe = arg;
    bool broken = false;
    for (;;) {
        uint8_t len[4];
        if (!plat_pipe_client_io(pipe, len, 4, false, &broken)) break;
        uint32_t n = (uint32_t)len[0] | (uint32_t)len[1] << 8 | (uint32_t)len[2] << 16 | (uint32_t)len[3] << 24;
        if (n < 6 || n > MAX_FRAME) break;   /* a frame that the protocol does not allow: stop trusting the pipe */
        Frame *f = malloc(sizeof *f + n);
        if (!f) break;
        f->next = NULL;
        f->n = n;
        f->body = (uint8_t *)(f + 1);
        if (!plat_pipe_client_io(pipe, f->body, n, false, &broken)) { free(f); break; }
        uint32_t id = (uint32_t)f->body[2] | (uint32_t)f->body[3] << 8 | (uint32_t)f->body[4] << 16 |
                      (uint32_t)f->body[5] << 24;
        plat_lock(&R.lock);
        Call *c = R.calls;
        while (c && c->id != id) c = c->next;
        while (c && c->queued >= MAX_QUEUED && !R.broken) {
            plat_cond_wait(&R.cond, &R.lock, PLAT_FOREVER);
            for (c = R.calls; c && c->id != id; c = c->next) {}   /* the call may have ended meanwhile */
        }
        if (c) {
            if (c->tail) c->tail->next = f; else c->head = f;
            c->tail = f;
            c->queued++;
            plat_cond_wake_all(&R.cond);
            f = NULL;
        }
        plat_unlock(&R.lock);
        free(f);   /* a frame for a call that gave up (a cancelled read): dropped */
    }
    plat_lock(&R.lock);
    if (R.pipe == pipe) mark_gone();
    plat_unlock(&R.lock);
    return 0;
}

static bool write_frame(Buf *b) {
    if (b->failed) return false;
    uint32_t n = b->n - 4;
    b->p[0] = (uint8_t)n; b->p[1] = (uint8_t)(n >> 8); b->p[2] = (uint8_t)(n >> 16); b->p[3] = (uint8_t)(n >> 24);
    plat_lock(&R.write_lock);
    plat_lock(&R.lock);
    PlatPipeClient *pipe = R.broken ? NULL : R.pipe;
    plat_unlock(&R.lock);
    bool broken = false;
    bool ok = pipe && plat_pipe_client_io(pipe, b->p, b->n, true, &broken);
    plat_unlock(&R.write_lock);
    if (!ok && pipe) {
        plat_lock(&R.lock);
        if (R.pipe == pipe) mark_gone();
        plat_unlock(&R.lock);
    }
    return ok;
}

/* Ends the old process and its reader. Called with R.lock held and R.starting set; drops the lock meanwhile. */
static void stop_old(void) {
    PlatPipeClient *pipe = R.pipe;
    PlatThread *reader = R.reader;
    PlatProc *proc = R.proc;
    R.pipe = NULL;
    R.reader = NULL;
    R.proc = NULL;
    plat_unlock(&R.lock);
    if (pipe) plat_pipe_client_cancel(pipe);
    if (reader) { plat_thread_join(reader, PLAT_FOREVER); plat_thread_free(reader); }
    plat_lock(&R.write_lock);   /* no writer still uses the pipe */
    plat_pipe_client_close(pipe);
    plat_unlock(&R.write_lock);
    if (proc) { plat_proc_kill(proc, 1); plat_proc_free(proc); }
    plat_lock(&R.lock);
}

/* Starts the process and says HELLO. Called with R.lock held and R.starting set; drops the lock meanwhile. */
static bool start(void) {
    wchar_t exe[PLAT_PATH_MAX], root[PLAT_PATH_MAX];
    wcscpy(exe, R.exe);
    wcscpy(root, R.test_root);
    plat_unlock(&R.lock);

    if (!exe[0]) {   /* ConquerorRemote.exe beside this program */
        wchar_t self[PLAT_PATH_MAX];
        int n = plat_exe_path(self, PLAT_PATH_MAX);
        while (n > 0 && self[n - 1] != PLAT_SEP) n--;
        self[n] = 0;
        if (!n || !path_join(exe, PLAT_PATH_MAX, self, L"ConquerorRemote" PLAT_EXE)) { plat_lock(&R.lock); return false; }
    }
    /* A name that nobody can guess: a process that wants to pretend to be the remote process must make the pipe
       before it, and the check of the server's process id below refuses that too. */
    uint8_t rnd[12];
    wchar_t pipe_name[PLAT_PIPE_MAX], arg[64];
    if (!plat_random(rnd, sizeof rnd)) { plat_lock(&R.lock); return false; }
    wchar_t leaf[80];
    int pn = swprintf(leaf, 80, L"ConquerorRemote-%u-", plat_process_id());
    for (int i = 0; i < (int)sizeof rnd; i++) pn += swprintf(leaf + pn, 80 - (size_t)pn, L"%02x", rnd[i]);
    if (!plat_pipe_name(leaf, pipe_name, countof(pipe_name))) { plat_lock(&R.lock); return false; }

    wchar_t cmd[PLAT_PATH_MAX * 2 + 512];
    int cn = 0;
    cmd[0] = 0;
    bool ok = win_arg_append(cmd, countof(cmd), &cn, exe) && win_arg_append(cmd, countof(cmd), &cn, L"--pipe") &&
              win_arg_append(cmd, countof(cmd), &cn, pipe_name) && win_arg_append(cmd, countof(cmd), &cn, L"--parent");
    swprintf(arg, countof(arg), L"%u", plat_process_id());
    ok = ok && win_arg_append(cmd, countof(cmd), &cn, arg);
    if (root[0]) ok = ok && win_arg_append(cmd, countof(cmd), &cn, L"--test-root") &&
                      win_arg_append(cmd, countof(cmd), &cn, root);
    PlatProc *proc = NULL;
    PlatPipeClient *pipe = NULL;
    if (ok) {
        PlatProcSpec spec = { .exe = exe, .cmdline = cmd, .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_KILL_ON_CLOSE };
        proc = plat_proc_start(&spec);
    }
    if (proc) {
        uint64_t t0 = now_ms();
        uint32_t err = 0, code;
        while (!(pipe = plat_pipe_client_open(pipe_name, 200, true, &err))) {
            if (plat_proc_exit_code(proc, &code) || now_ms() - t0 > START_TIMEOUT_MS) break;
            plat_sleep(10);
        }
    }
    uint32_t server_pid = 0;
    if (pipe && (!plat_pipe_client_server_pid(pipe, &server_pid) || server_pid != plat_proc_id(proc))) {
        plat_pipe_client_close(pipe);
        pipe = NULL;
    }
    /* HELLO, before the reader starts: the reply is read here. */
    if (pipe) {
        Buf b = { 0 };
        begin(&b, K_HELLO, 0);
        put_u16(&b, PROTO_VERSION);
        put_u16(&b, PROTO_VERSION);
        put_str(&b, "Conqueror");
        uint32_t n = b.n - 4;
        b.p[0] = (uint8_t)n; b.p[1] = (uint8_t)(n >> 8); b.p[2] = (uint8_t)(n >> 16); b.p[3] = (uint8_t)(n >> 24);
        bool broken = false;
        uint8_t len[4], body[512];
        bool good = !b.failed && plat_pipe_client_io(pipe, b.p, b.n, true, &broken) &&
                    plat_pipe_client_io(pipe, len, 4, false, &broken);
        free(b.p);
        uint32_t m = (uint32_t)len[0] | (uint32_t)len[1] << 8 | (uint32_t)len[2] << 16 | (uint32_t)len[3] << 24;
        good = good && m >= 6 && m <= sizeof body && plat_pipe_client_io(pipe, body, m, false, &broken);
        Rd r = { body, good ? m : 0, 0, false };
        good = good && get_u16(&r) == R_HELLO_OK && get_u32(&r) == 0 && get_u16(&r) == PROTO_VERSION;
        if (!good) { plat_pipe_client_close(pipe); pipe = NULL; }
    }
    PlatThread *reader = pipe ? plat_thread_start(reader_main, pipe) : NULL;
    if (!reader) {
        plat_pipe_client_close(pipe);
        if (proc) { plat_proc_kill(proc, 1); plat_proc_free(proc); }
        plat_lock(&R.lock);
        return false;
    }
    plat_lock(&R.lock);
    R.proc = proc;
    R.pipe = pipe;
    R.reader = reader;
    R.broken = false;
    R.epoch++;
    return true;
}

/* Makes sure that a live connection exists. Called with R.lock held. */
static bool ensure(void) {
    for (;;) {
        if (R.quitting) return false;
        if (R.pipe && !R.broken) return true;
        if (!R.starting) break;
        plat_cond_wait(&R.cond, &R.lock, PLAT_FOREVER);
    }
    /* After a crash, wait a moment before the next start, so a process that crashes at once does not loop. */
    if (R.last_start_ms && now_ms() - R.last_start_ms < 1000) return false;
    R.starting = true;
    R.last_start_ms = now_ms();
    stop_old();
    bool ok = !R.quitting && start();
    R.starting = false;
    plat_cond_wake_all(&R.cond);
    return ok;
}

void remote_configure(const wchar_t *exe, const wchar_t *test_root) {
    plat_lock(&R.lock);
    swprintf(R.exe, PLAT_PATH_MAX, L"%ls", exe ? exe : L"");
    swprintf(R.test_root, PLAT_PATH_MAX, L"%ls", test_root ? test_root : L"");
    plat_unlock(&R.lock);
}

void remote_quit(void) {
    plat_lock(&R.lock);
    R.quitting = true;
    while (R.starting) plat_cond_wait(&R.cond, &R.lock, PLAT_FOREVER);
    R.starting = true;
    mark_gone();
    stop_old();
    R.starting = false;
    R.quitting = false;   /* a later call (tests) may start it again */
    R.last_start_ms = 0;
    plat_cond_wake_all(&R.cond);
    plat_unlock(&R.lock);
}

uint64_t remote_epoch(void) {
    plat_lock(&R.lock);
    uint64_t e = R.epoch;
    plat_unlock(&R.lock);
    return e;
}

uint32_t remote_pid(void) {
    plat_lock(&R.lock);
    uint32_t pid = R.proc && !R.broken ? plat_proc_id(R.proc) : 0;
    plat_unlock(&R.lock);
    return pid;
}

/* ---- calls --------------------------------------------------------------------------------------------------- */

/* Registers a call and sends its request (b begun with id 0: the id is filled in here). */
static int call_begin(Call *c, Buf *b) {
    memset(c, 0, sizeof *c);
    plat_lock(&R.lock);
    if (!ensure()) { plat_unlock(&R.lock); return REMOTE_E_GONE; }
    c->id = ++R.next_id ? R.next_id : ++R.next_id;
    c->next = R.calls;
    R.calls = c;
    plat_unlock(&R.lock);
    b->p[6] = (uint8_t)c->id; b->p[7] = (uint8_t)(c->id >> 8); b->p[8] = (uint8_t)(c->id >> 16);
    b->p[9] = (uint8_t)(c->id >> 24);
    return write_frame(b) ? REMOTE_OK : REMOTE_E_GONE;
}

/* The next frame of the call, or NULL when the process is gone. Free it with free. */
static Frame *call_next(Call *c) {
    plat_lock(&R.lock);
    while (!c->head && !c->gone) plat_cond_wait(&R.cond, &R.lock, PLAT_FOREVER);
    Frame *f = c->head;
    if (f) {
        c->head = f->next;
        if (!c->head) c->tail = NULL;
        c->queued--;
        plat_cond_wake_all(&R.cond);   /* the reader may wait for room */
    }
    plat_unlock(&R.lock);
    return f;
}

static void call_end(Call *c) {
    plat_lock(&R.lock);
    for (Call **p = &R.calls; *p; p = &(*p)->next)
        if (*p == c) { *p = c->next; break; }
    Frame *f = c->head;
    c->head = c->tail = NULL;
    plat_cond_wake_all(&R.cond);
    plat_unlock(&R.lock);
    while (f) { Frame *next = f->next; free(f); f = next; }
}

static void set_err(RemoteError *err, int code, const char *msg) {
    if (!err) return;
    err->code = code;
    snprintf(err->message, sizeof err->message, "%s", msg && msg[0] ? msg : remote_error_text(code));
}

/* A reply's reader past the header; kind gets the reply's kind. An ERROR reply sets the error and returns its code;
 * a body that does not parse gives REMOTE_E_PROTOCOL. */
static int reply(Frame *f, Rd *r, uint16_t *kind, RemoteError *err) {
    *r = (Rd){ f->body, f->n, 0, false };
    *kind = get_u16(r);
    get_u32(r);
    if (*kind != R_ERROR) return REMOTE_OK;
    int code = get_u16(r);
    char msg[256];
    get_str_to(r, msg, sizeof msg);
    if (r->bad || code == REMOTE_OK) code = REMOTE_E_PROTOCOL;
    set_err(err, code, msg);
    return code;
}

/* A request with one reply that is OK. */
static int simple(Buf *b, RemoteError *err) {
    Call c;
    int rc = call_begin(&c, b);
    plat_secure_zero(b->p, b->cap);   /* a password can be in it */
    free(b->p);
    if (rc == REMOTE_OK) {
        Frame *f = call_next(&c);
        if (!f) rc = REMOTE_E_GONE;
        else {
            Rd r;
            uint16_t kind;
            rc = reply(f, &r, &kind, err);
            if (rc == REMOTE_OK && kind != R_OK) rc = REMOTE_E_PROTOCOL;
            plat_secure_zero(f->body, f->n);
            free(f);
        }
    }
    call_end(&c);
    if (rc != REMOTE_OK && (!err || err->code != rc)) set_err(err, rc, NULL);
    return rc;
}

int remote_open(const char *url, RemoteOpened *out, RemoteError *err) {
    memset(out, 0, sizeof *out);
    Buf b = { 0 };
    begin(&b, K_OPEN, 0);
    put_str(&b, url);
    Call c;
    int rc = call_begin(&c, &b);
    free(b.p);
    if (rc == REMOTE_OK) {
        Frame *f = call_next(&c);
        if (!f) rc = REMOTE_E_GONE;
        else {
            Rd r;
            uint16_t kind;
            rc = reply(f, &r, &kind, err);
            if (rc == REMOTE_OK) {
                if (kind == R_OPENED) {
                    out->loc = get_u32(&r);
                    out->caps = get_u32(&r);
                    get_str_to(&r, out->home, sizeof out->home);
                    get_str_to(&r, out->display, sizeof out->display);
                } else if (kind == R_AUTH_NEEDED) {
                    get_str_to(&r, out->user, sizeof out->user);
                    get_str_to(&r, out->display, sizeof out->display);
                    rc = REMOTE_E_NEEDS_AUTH;
                } else if (kind == R_HOST_KEY) {
                    get_str_to(&r, out->fingerprint, sizeof out->fingerprint);
                    out->changed = get_bool(&r);
                    rc = REMOTE_E_NEEDS_TRUST;
                } else {
                    rc = REMOTE_E_PROTOCOL;
                }
                if (r.bad || r.at != r.n) rc = REMOTE_E_PROTOCOL;
            }
            free(f);
        }
    }
    call_end(&c);
    if (rc != REMOTE_OK && (!err || err->code != rc)) set_err(err, rc, NULL);
    return rc;
}

int remote_close(uint32_t loc) {
    Buf b = { 0 };
    begin(&b, K_CLOSE, 0);
    put_u32(&b, loc);
    return simple(&b, NULL);
}

void remote_listing_free(RemoteListing *l) {
    if (!l) return;
    free(l->items);
    free(l->names);
    memset(l, 0, sizeof *l);
}

/* Reads one entry: the name into the listing's name storage at *names_n (grows it). */
static bool get_entry(Rd *r, RemoteEntry *e, char **names, size_t *names_n, size_t *names_cap, size_t *name_at) {
    uint32_t n;
    const char *s = get_str(r, &n);
    e->kind = get_u8(r);
    e->size = get_u64(r);
    e->mtime_ms = (int64_t)get_u64(r);
    e->flags = get_u32(r);
    if (r->bad || !s || n == 0 || e->kind > REMOTE_LINK) return false;
    /* A name is one path part: the process checks this already, and the app checks it again. */
    if (memchr(s, '/', n) || memchr(s, '\\', n) || (n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.'))
        return false;
    if (*names_n + n + 1 > *names_cap) {
        size_t cap = *names_cap ? *names_cap * 2 : 4096;
        while (cap < *names_n + n + 1) cap *= 2;
        char *p = realloc(*names, cap);
        if (!p) return false;
        *names = p;
        *names_cap = cap;
    }
    memcpy(*names + *names_n, s, n);
    (*names)[*names_n + n] = 0;
    *name_at = *names_n;
    *names_n += n + 1;
    return true;
}

int remote_list(uint32_t loc, const char *path, RemoteListing *out, RemoteError *err) {
    memset(out, 0, sizeof *out);
    Buf b = { 0 };
    begin(&b, K_LIST, 0);
    put_u32(&b, loc);
    put_str(&b, path);
    Call c;
    int rc = call_begin(&c, &b);
    free(b.p);
    size_t names_n = 0, names_cap = 0, *at = NULL;
    int cap = 0;
    while (rc == REMOTE_OK) {
        Frame *f = call_next(&c);
        if (!f) { rc = REMOTE_E_GONE; break; }
        Rd r;
        uint16_t kind;
        rc = reply(f, &r, &kind, err);
        bool more = false;
        if (rc == REMOTE_OK && kind != R_ENTRIES) rc = REMOTE_E_PROTOCOL;
        if (rc == REMOTE_OK) {
            more = get_bool(&r);
            out->offline = get_bool(&r);
            uint32_t n = get_u32(&r);
            if (n > 2000 || r.bad) rc = REMOTE_E_PROTOCOL;
            if (rc == REMOTE_OK && out->count + (int)n > cap) {
                int ncap = cap ? cap : 256;
                while (ncap < out->count + (int)n) ncap *= 2;
                RemoteEntry *items = realloc(out->items, sizeof *items * (size_t)ncap);
                size_t *nat = realloc(at, sizeof *nat * (size_t)ncap);
                if (items) out->items = items;
                if (nat) at = nat;
                if (!items || !nat) rc = REMOTE_E_NO_MEMORY;
                else cap = ncap;
            }
            for (uint32_t i = 0; rc == REMOTE_OK && i < n; i++) {
                if (!get_entry(&r, &out->items[out->count], &out->names, &names_n, &names_cap, &at[out->count]))
                    rc = REMOTE_E_PROTOCOL;
                else out->count++;
            }
            if (rc == REMOTE_OK && r.at != r.n) rc = REMOTE_E_PROTOCOL;
        }
        free(f);
        if (!more) break;
    }
    call_end(&c);
    if (rc == REMOTE_OK)
        for (int i = 0; i < out->count; i++) out->items[i].name = out->names + at[i];   /* names may have moved */
    free(at);
    if (rc != REMOTE_OK) {
        remote_listing_free(out);
        if (!err || err->code != rc) set_err(err, rc, NULL);
    }
    return rc;
}

int remote_stat(uint32_t loc, const char *path, RemoteEntry *out, char *name, int name_cap, RemoteError *err) {
    memset(out, 0, sizeof *out);
    Buf b = { 0 };
    begin(&b, K_STAT, 0);
    put_u32(&b, loc);
    put_str(&b, path);
    Call c;
    int rc = call_begin(&c, &b);
    free(b.p);
    if (rc == REMOTE_OK) {
        Frame *f = call_next(&c);
        if (!f) rc = REMOTE_E_GONE;
        else {
            Rd r;
            uint16_t kind;
            rc = reply(f, &r, &kind, err);
            if (rc == REMOTE_OK && kind != R_STAT_OK) rc = REMOTE_E_PROTOCOL;
            if (rc == REMOTE_OK) {
                get_str_to(&r, name, name_cap);
                out->name = name;
                out->kind = get_u8(&r);
                out->size = get_u64(&r);
                out->mtime_ms = (int64_t)get_u64(&r);
                out->flags = get_u32(&r);
                if (r.bad || r.at != r.n || out->kind > REMOTE_LINK) rc = REMOTE_E_PROTOCOL;
            }
            free(f);
        }
    }
    call_end(&c);
    if (rc != REMOTE_OK && (!err || err->code != rc)) set_err(err, rc, NULL);
    return rc;
}

int remote_read(uint32_t loc, const char *path, uint64_t offset, uint64_t len, RemoteSink sink, void *user,
                RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_READ, 0);
    put_u32(&b, loc);
    put_str(&b, path);
    put_u64(&b, offset);
    put_u64(&b, len);
    Call c;
    int rc = call_begin(&c, &b);
    free(b.p);
    uint64_t at = offset;
    while (rc == REMOTE_OK) {
        Frame *f = call_next(&c);
        if (!f) { rc = REMOTE_E_GONE; break; }
        Rd r;
        uint16_t kind;
        rc = reply(f, &r, &kind, err);
        bool eof = false;
        if (rc == REMOTE_OK && kind != R_DATA) rc = REMOTE_E_PROTOCOL;
        if (rc == REMOTE_OK) {
            uint64_t off = get_u64(&r);
            eof = get_bool(&r);
            uint32_t n = get_u32(&r);
            const uint8_t *data = take(&r, n);
            if (r.bad || r.at != r.n || off != at || n > REMOTE_CHUNK) rc = REMOTE_E_PROTOCOL;
            else if (n && !sink(data, n, off, user)) {
                /* The caller stops: tell the process, and drop the frames that still come. */
                Buf cb = { 0 };
                begin(&cb, K_CANCEL, 0);
                put_u32(&cb, c.id);
                write_frame(&cb);
                free(cb.p);
                rc = REMOTE_E_CANCELLED;
            }
            at += n;
        }
        free(f);
        if (eof) break;
    }
    call_end(&c);
    if (rc != REMOTE_OK && (!err || err->code != rc)) set_err(err, rc, NULL);
    return rc;
}

int remote_write(uint32_t loc, const char *path, uint64_t offset, uint8_t flags, const void *data, uint32_t n,
                 uint64_t *size, RemoteError *err) {
    if (n > REMOTE_CHUNK) { set_err(err, REMOTE_E_PROTOCOL, NULL); return REMOTE_E_PROTOCOL; }
    Buf b = { 0 };
    begin(&b, K_WRITE, 0);
    put_u32(&b, loc);
    put_str(&b, path);
    put_u64(&b, offset);
    put_u8(&b, flags);
    put_bytes(&b, data, n);
    Call c;
    int rc = call_begin(&c, &b);
    free(b.p);
    if (rc == REMOTE_OK) {
        Frame *f = call_next(&c);
        if (!f) rc = REMOTE_E_GONE;
        else {
            Rd r;
            uint16_t kind;
            rc = reply(f, &r, &kind, err);
            if (rc == REMOTE_OK && kind != R_WRITTEN) rc = REMOTE_E_PROTOCOL;
            if (rc == REMOTE_OK) {
                *size = get_u64(&r);
                if (r.bad || r.at != r.n) rc = REMOTE_E_PROTOCOL;
            }
            free(f);
        }
    }
    call_end(&c);
    if (rc != REMOTE_OK && (!err || err->code != rc)) set_err(err, rc, NULL);
    return rc;
}

int remote_mkdir(uint32_t loc, const char *path, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_MKDIR, 0);
    put_u32(&b, loc);
    put_str(&b, path);
    return simple(&b, err);
}

int remote_delete(uint32_t loc, const char *path, bool recursive, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_DELETE, 0);
    put_u32(&b, loc);
    put_str(&b, path);
    put_u8(&b, recursive);
    return simple(&b, err);
}

int remote_rename(uint32_t loc, const char *from, const char *to, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_RENAME, 0);
    put_u32(&b, loc);
    put_str(&b, from);
    put_str(&b, to);
    return simple(&b, err);
}

int remote_set_credential(const char *url, const char *user, const char *secret, bool save, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_SET_CREDENTIAL, 0);
    put_str(&b, url);
    put_str(&b, user);
    put_str(&b, secret);
    put_u8(&b, save);
    int rc = simple(&b, err);   /* simple frees b.p; the secret was in it */
    return rc;
}

int remote_forget_credential(const char *url, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_FORGET_CREDENTIAL, 0);
    put_str(&b, url);
    return simple(&b, err);
}

int remote_trust_host_key(const char *url, const char *fingerprint, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_TRUST_HOST_KEY, 0);
    put_str(&b, url);
    put_str(&b, fingerprint);
    return simple(&b, err);
}

/* ---- the Conqueror network ------------------------------------------------------------------------------------- */

bool remote_net_identity_exists(void) {
    wchar_t path[PLAT_PATH_MAX];
    const wchar_t *dir = _wgetenv(L"CONQUEROR_NET_DIR");
    if (dir && dir[0]) {
        if (!path_join(path, PLAT_PATH_MAX, dir, L"identity.cnid")) return false;
    } else {
        wchar_t *local = plat_known_folder(PLAT_FOLDER_LOCAL_APPDATA, PLAT_KNOWN_DONT_VERIFY);
        if (!local) return false;
        int n = swprintf(path, PLAT_PATH_MAX, L"%ls" PLAT_SEPW PLAT_APP_FOLDER PLAT_SEPW L"net" PLAT_SEPW L"identity.cnid", local);
        free(local);
        if (n <= 0) return false;
    }
    return plat_attrs(path) != PLAT_ATTR_INVALID;
}

/* A request whose reply is NET_STATE (out may be NULL), OK, or NET_RECOVERY_CODE or NET_TEXT (code). */
static int net_call(Buf *b, RemoteNetState *out, char *code, int code_cap, RemoteError *err) {
    if (out) memset(out, 0, sizeof *out);
    Call c;
    int rc = call_begin(&c, b);
    plat_secure_zero(b->p, b->cap);   /* passwords */
    free(b->p);
    if (rc == REMOTE_OK) {
        Frame *f = call_next(&c);
        if (!f) rc = REMOTE_E_GONE;
        else {
            Rd r;
            uint16_t kind;
            rc = reply(f, &r, &kind, err);
            if (rc == REMOTE_OK) {
                if (kind == R_NET_STATE) {
                    RemoteNetState st = { 0 };
                    st.setup = get_bool(&r);
                    st.unlocked = get_bool(&r);
                    st.hello = get_bool(&r);
                    st.hello_available = get_bool(&r);
                    st.listening = get_bool(&r);
                    st.visibility = get_u8(&r);
                    st.private_only = get_bool(&r);
                    get_str_to(&r, st.user, sizeof st.user);
                    get_str_to(&r, st.fingerprint, sizeof st.fingerprint);
                    get_str_to(&r, st.avatar, sizeof st.avatar);
                    st.color = get_u32(&r);
                    if (st.visibility > REMOTE_VIS_HIDDEN) r.bad = true;
                    if (out) *out = st;
                } else if ((kind == R_NET_RECOVERY_CODE || kind == R_NET_TEXT) && code) {
                    get_str_to(&r, code, code_cap);
                } else if (kind != R_OK) {
                    rc = REMOTE_E_PROTOCOL;
                }
                if (r.bad || r.at != r.n) rc = REMOTE_E_PROTOCOL;
            }
            plat_secure_zero(f->body, f->n);
            free(f);
        }
    }
    call_end(&c);
    if (rc != REMOTE_OK && (!err || err->code != rc)) set_err(err, rc, NULL);
    return rc;
}

int remote_net_status(RemoteNetState *out, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_STATUS, 0);
    return net_call(&b, out, NULL, 0, err);
}

int remote_net_setup(const char *user, const char *password, int visibility, bool private_only, bool hello,
                     RemoteNetState *out, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_SETUP, 0);
    put_str(&b, user);
    put_str(&b, password);
    put_u8(&b, (uint8_t)visibility);
    put_u8(&b, private_only);
    put_u8(&b, hello);
    return net_call(&b, out, NULL, 0, err);
}

int remote_net_unlock(const char *password, RemoteNetState *out, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_UNLOCK, 0);
    put_str(&b, password ? password : "");
    return net_call(&b, out, NULL, 0, err);
}

int remote_net_lock(RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_LOCK, 0);
    return net_call(&b, NULL, NULL, 0, err);
}

int remote_net_confirm(const char *password, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_CONFIRM, 0);
    put_str(&b, password);
    return net_call(&b, NULL, NULL, 0, err);
}

int remote_net_set(int visibility, bool private_only, bool hello, RemoteNetState *out, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_SET, 0);
    put_u8(&b, (uint8_t)visibility);
    put_u8(&b, private_only);
    put_u8(&b, hello);
    return net_call(&b, out, NULL, 0, err);
}

int remote_net_recovery(const char *path, char *code, int code_cap, RemoteError *err) {
    if (code_cap) code[0] = 0;
    Buf b = { 0 };
    begin(&b, K_NET_RECOVERY, 0);
    put_str(&b, path);
    int rc = net_call(&b, NULL, code, code_cap, err);
    if (rc == REMOTE_OK && (!code_cap || !code[0])) {
        rc = REMOTE_E_PROTOCOL;
        set_err(err, rc, NULL);
    }
    return rc;
}

int remote_net_restore(const char *path, const char *code, const char *password, RemoteNetState *out,
                       RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_RESTORE, 0);
    put_str(&b, path);
    put_str(&b, code);
    put_str(&b, password);
    return net_call(&b, out, NULL, 0, err);
}

int remote_net_reset(RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_RESET, 0);
    return net_call(&b, NULL, NULL, 0, err);
}

int remote_net_watch(RemoteNetEventFn fn, void *user, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_WATCH, 0);
    Call c;
    int rc = call_begin(&c, &b);
    free(b.p);
    while (rc == REMOTE_OK) {
        Frame *f = call_next(&c);
        if (!f) { rc = REMOTE_E_GONE; break; }
        Rd r;
        uint16_t kind;
        rc = reply(f, &r, &kind, err);
        if (rc == REMOTE_OK && kind != R_NET_EVENT) rc = REMOTE_E_PROTOCOL;
        bool go = true;
        if (rc == REMOTE_OK) {
            RemoteNetEvent e;
            memset(&e, 0, sizeof e);
            e.kind = get_u8(&r);
            e.id = get_u32(&r);
            get_str_to(&r, e.device, sizeof e.device);
            get_str_to(&r, e.name, sizeof e.name);
            get_str_to(&r, e.text, sizeof e.text);
            get_str_to(&r, e.extra, sizeof e.extra);
            e.flags = get_u32(&r);
            e.a = get_u64(&r);
            e.b = get_u64(&r);
            if (r.bad || r.at != r.n) rc = REMOTE_E_PROTOCOL;
            else go = fn(&e, user);
        }
        free(f);
        if (rc == REMOTE_OK && !go) {
            Buf cb = { 0 };
            begin(&cb, K_CANCEL, 0);
            put_u32(&cb, c.id);
            write_frame(&cb);
            free(cb.p);
            rc = REMOTE_E_CANCELLED;
        }
    }
    call_end(&c);
    if (rc != REMOTE_OK && (!err || err->code != rc)) set_err(err, rc, NULL);
    return rc;
}

int remote_net_pair(const char *device, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_PAIR, 0);
    put_str(&b, device);
    return net_call(&b, NULL, NULL, 0, err);
}

int remote_net_pair_answer(uint32_t id, bool ok, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_PAIR_ANSWER, 0);
    put_u32(&b, id);
    put_u8(&b, ok);
    return net_call(&b, NULL, NULL, 0, err);
}

int remote_net_send(const char *device, const char *const *paths, int count, uint32_t *id, RemoteError *err) {
    *id = 0;
    Buf b = { 0 };
    begin(&b, K_NET_SEND, 0);
    put_str(&b, device);
    put_u32(&b, (uint32_t)count);
    for (int i = 0; i < count; i++) put_str(&b, paths[i]);
    Call c;
    int rc = call_begin(&c, &b);
    free(b.p);
    if (rc == REMOTE_OK) {
        Frame *f = call_next(&c);
        if (!f) rc = REMOTE_E_GONE;
        else {
            Rd r;
            uint16_t kind;
            rc = reply(f, &r, &kind, err);
            if (rc == REMOTE_OK && kind != R_NET_STARTED) rc = REMOTE_E_PROTOCOL;
            if (rc == REMOTE_OK) {
                *id = get_u32(&r);
                if (r.bad || r.at != r.n) rc = REMOTE_E_PROTOCOL;
            }
            free(f);
        }
    }
    call_end(&c);
    if (rc != REMOTE_OK && (!err || err->code != rc)) set_err(err, rc, NULL);
    return rc;
}

int remote_net_offer_answer(uint32_t id, bool ok, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_OFFER_ANSWER, 0);
    put_u32(&b, id);
    put_u8(&b, ok);
    return net_call(&b, NULL, NULL, 0, err);
}

int remote_net_forget(const char *device, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_FORGET, 0);
    put_str(&b, device);
    return net_call(&b, NULL, NULL, 0, err);
}

int remote_net_transfer_cancel(uint32_t id, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_TRANSFER_CANCEL, 0);
    put_u32(&b, id);
    return net_call(&b, NULL, NULL, 0, err);
}

/* ---- shares, guest codes, sync, streams ---- */

int remote_net_shares(RemoteShareList *out, RemoteError *err) {
    memset(out, 0, sizeof *out);
    Buf b = { 0 };
    begin(&b, K_NET_SHARES, 0);
    Call c;
    int rc = call_begin(&c, &b);
    free(b.p);
    if (rc == REMOTE_OK) {
        Frame *f = call_next(&c);
        if (!f) rc = REMOTE_E_GONE;
        else {
            Rd r;
            uint16_t kind;
            rc = reply(f, &r, &kind, err);
            if (rc == REMOTE_OK && kind != R_NET_SHARE_LIST) rc = REMOTE_E_PROTOCOL;
            if (rc == REMOTE_OK) {
                out->localsend = get_bool(&r);
                uint32_t n = get_u32(&r);
                if (n > REMOTE_MAX_SHARES) r.bad = true;
                for (uint32_t i = 0; i < n && !r.bad; i++) {
                    RemoteShare *s = &out->shares[out->count++];
                    get_str_to(&r, s->name, sizeof s->name);
                    get_str_to(&r, s->root, sizeof s->root);
                }
                n = get_u32(&r);
                if (n > 100000) r.bad = true;
                if (!r.bad && n) {
                    out->grants = calloc(n, sizeof *out->grants);
                    if (!out->grants) r.bad = true;
                }
                for (uint32_t i = 0; i < n && !r.bad; i++) {
                    RemoteGrant *g = &out->grants[out->grant_count++];
                    get_str_to(&r, g->share, sizeof g->share);
                    get_str_to(&r, g->who, sizeof g->who);
                    get_str_to(&r, g->name, sizeof g->name);
                    g->perm = get_u8(&r);
                }
                if (r.bad || r.at != r.n) rc = REMOTE_E_PROTOCOL;
            }
            free(f);
        }
    }
    call_end(&c);
    if (rc != REMOTE_OK) remote_net_shares_free(out);
    if (rc != REMOTE_OK && (!err || err->code != rc)) set_err(err, rc, NULL);
    return rc;
}

void remote_net_shares_free(RemoteShareList *l) {
    free(l->grants);
    l->grants = NULL;
    l->grant_count = 0;
}

int remote_net_share_set(const char *name, const char *root, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_SHARE_SET, 0);
    put_str(&b, name);
    put_str(&b, root ? root : "");
    return net_call(&b, NULL, NULL, 0, err);
}

int remote_net_share_allow(const char *share, const char *who, const char *name, int perm, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_SHARE_ALLOW, 0);
    put_str(&b, share);
    put_str(&b, who);
    put_str(&b, name);
    put_u8(&b, (uint8_t)perm);
    return net_call(&b, NULL, NULL, 0, err);
}

/* A request whose reply is NET_TEXT. */
static int net_text(Buf *b, char *out, int cap, RemoteError *err) {
    if (cap) out[0] = 0;
    int rc = net_call(b, NULL, out, cap, err);
    if (rc == REMOTE_OK && (!cap || !out[0])) {
        rc = REMOTE_E_PROTOCOL;
        set_err(err, rc, NULL);
    }
    return rc;
}

int remote_devices(char *out, int cap, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_DEVICES, 0);
    return net_call(&b, NULL, out, cap, err);
}

int remote_netboot(int op, const char *a, const char *b, const char *c, char *out, int cap, RemoteError *err) {
    Buf buf = { 0 };
    begin(&buf, K_NETBOOT, 0);
    put_u8(&buf, (uint8_t)op);
    put_str(&buf, a);
    put_str(&buf, b);
    put_str(&buf, c);
    return net_text(&buf, out, cap, err);
}

int remote_net_guest_code(const char *share, int perm, char *code, int cap, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_GUEST_CODE, 0);
    put_str(&b, share);
    put_u8(&b, (uint8_t)perm);
    return net_text(&b, code, cap, err);
}

int remote_net_guest_join(const char *device, const char *code, char *name, int cap, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_GUEST_JOIN, 0);
    put_str(&b, device);
    put_str(&b, code);
    return net_text(&b, name, cap, err);
}

int remote_net_sync_set(const char *device, uint32_t opts, const char *allow, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_SYNC_SET, 0);
    put_str(&b, device);
    put_u32(&b, opts);
    put_str(&b, allow ? allow : "");
    return net_call(&b, NULL, NULL, 0, err);
}

int remote_net_progress_put(const char *key, uint64_t pos_ms, uint64_t dur_ms, uint64_t at_ms, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_PROGRESS_PUT, 0);
    put_str(&b, key);
    put_u64(&b, pos_ms);
    put_u64(&b, dur_ms);
    put_u64(&b, at_ms);
    return net_call(&b, NULL, NULL, 0, err);
}

int remote_net_command(const char *device, const char *line, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_COMMAND, 0);
    put_str(&b, device);
    put_str(&b, line);
    return net_call(&b, NULL, NULL, 0, err);
}

int remote_net_notice(const char *text, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_NOTICE, 0);
    put_str(&b, text);
    return net_call(&b, NULL, NULL, 0, err);
}

int remote_net_stream(const char *device, const char *path, char *url, int cap, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_STREAM, 0);
    put_str(&b, device);
    put_str(&b, path);
    return net_text(&b, url, cap, err);
}

int remote_net_add_address(const char *address, char *name, int cap, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_ADD_ADDRESS, 0);
    put_str(&b, address);
    return net_text(&b, name, cap, err);
}

int remote_net_localsend(bool on, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_NET_LOCALSEND, 0);
    put_u8(&b, on);
    return net_call(&b, NULL, NULL, 0, err);
}

const char *remote_error_text(int code) {
    switch (code) {
    case REMOTE_E_NOT_FOUND: return "The item doesn't exist.";
    case REMOTE_E_DENIED: return "Access to the item is denied.";
    case REMOTE_E_AUTH: return "The server refused the user name or the password.";
    case REMOTE_E_OFFLINE: return "The location is offline.";
    case REMOTE_E_UNSUPPORTED: return "This location doesn't support this operation.";
    case REMOTE_E_EXISTS: return "An item with this name already exists.";
    case REMOTE_E_CANCELLED: return "Canceled.";
    case REMOTE_E_BAD_URL: return "The address isn't valid.";
    case REMOTE_E_NO_LOCATION: return "The location isn't open.";
    case REMOTE_E_HOST_KEY: return "The server's key isn't the trusted key.";
    case REMOTE_E_NEEDS_PASSWORD: return "Enter your password again to make this change.";
    case REMOTE_E_LOCKED: return "The Conqueror network is locked.";
    case REMOTE_E_INVALID: return "The value isn't valid.";
    case REMOTE_E_GONE: return "Remote locations stopped working.";
    case REMOTE_E_NO_MEMORY: return "There isn't enough memory.";
    case REMOTE_E_NEEDS_AUTH: return "The location asks for a user name and a password.";
    case REMOTE_E_NEEDS_TRUST: return "The server's key isn't known.";
    default: return "The remote operation failed.";
    }
}

/* ---- downloads ----------------------------------------------------------------------------------------------- */

bool remote_dl_pending(void) {
    wchar_t path[PLAT_PATH_MAX];
    const wchar_t *dir = _wgetenv(L"CONQUEROR_DL_DIR");
    const wchar_t *state = _wgetenv(L"CONQUEROR_STATE_DIR");
    if (dir && dir[0]) {
        if (!path_join(path, PLAT_PATH_MAX, dir, L"active")) return false;
    } else if (state && state[0]) {
        if (swprintf(path, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"downloads" PLAT_SEPW L"active", state) <= 0) return false;
    } else {
        wchar_t *local = plat_known_folder(PLAT_FOLDER_LOCAL_APPDATA, PLAT_KNOWN_DONT_VERIFY);
        if (!local) return false;
        int n = swprintf(path, PLAT_PATH_MAX, L"%ls" PLAT_SEPW PLAT_APP_FOLDER PLAT_SEPW L"downloads" PLAT_SEPW L"active", local);
        free(local);
        if (n <= 0) return false;
    }
    return plat_attrs(path) != PLAT_ATTR_INVALID;
}

int remote_dl_add(const char *url, const char *folder, const char *send_to, uint32_t flags, uint64_t start_at,
                  uint64_t limit, const char *referrer, const char *options, uint32_t *id, RemoteError *err) {
    *id = 0;
    Buf b = { 0 };
    begin(&b, K_DL_ADD, 0);
    put_str(&b, url);
    put_str(&b, folder);
    put_str(&b, send_to ? send_to : "");
    put_u32(&b, flags);
    put_u64(&b, start_at);
    put_u64(&b, limit);
    put_str(&b, referrer ? referrer : "");
    put_str(&b, options ? options : "");
    Call c;
    int rc = call_begin(&c, &b);
    free(b.p);
    if (rc == REMOTE_OK) {
        Frame *f = call_next(&c);
        if (!f) rc = REMOTE_E_GONE;
        else {
            Rd r;
            uint16_t kind;
            rc = reply(f, &r, &kind, err);
            if (rc == REMOTE_OK && kind != R_NET_STARTED) rc = REMOTE_E_PROTOCOL;
            if (rc == REMOTE_OK) {
                *id = get_u32(&r);
                if (r.bad || r.at != r.n) rc = REMOTE_E_PROTOCOL;
            }
            free(f);
        }
    }
    call_end(&c);
    if (rc != REMOTE_OK && (!err || err->code != rc)) set_err(err, rc, NULL);
    return rc;
}

int remote_dl_watch(RemoteDlEventFn fn, void *user, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_DL_WATCH, 0);
    Call c;
    int rc = call_begin(&c, &b);
    free(b.p);
    RemoteDlEvent *e = malloc(sizeof *e);
    if (!e && rc == REMOTE_OK) rc = REMOTE_E_INTERNAL;
    while (rc == REMOTE_OK) {
        Frame *f = call_next(&c);
        if (!f) { rc = REMOTE_E_GONE; break; }
        Rd r;
        uint16_t kind;
        rc = reply(f, &r, &kind, err);
        if (rc == REMOTE_OK && kind != R_DL_EVENT) rc = REMOTE_E_PROTOCOL;
        bool go = true;
        if (rc == REMOTE_OK) {
            memset(e, 0, sizeof *e);
            e->id = get_u32(&r);
            e->state = get_u8(&r);
            e->kind = get_u8(&r);
            e->flags = get_u32(&r);
            get_str_to(&r, e->name, sizeof e->name);
            get_str_to(&r, e->folder, sizeof e->folder);
            get_str_to(&r, e->url, sizeof e->url);
            get_str_to(&r, e->error, sizeof e->error);
            get_str_to(&r, e->path, sizeof e->path);
            get_str_to(&r, e->send_to, sizeof e->send_to);
            e->done = get_u64(&r);
            e->total = get_u64(&r);
            e->down = get_u64(&r);
            e->up = get_u64(&r);
            e->peers = get_u32(&r);
            e->seeds = get_u32(&r);
            e->added = get_u64(&r);
            e->start_at = get_u64(&r);
            e->limit = get_u64(&r);
            e->position = get_u32(&r);
            if (r.bad || r.at != r.n) rc = REMOTE_E_PROTOCOL;
            else go = fn(e, user);
        }
        free(f);
        if (rc == REMOTE_OK && !go) {
            Buf cb = { 0 };
            begin(&cb, K_CANCEL, 0);
            put_u32(&cb, c.id);
            write_frame(&cb);
            free(cb.p);
            rc = REMOTE_E_CANCELLED;
        }
    }
    free(e);
    call_end(&c);
    if (rc != REMOTE_OK && (!err || err->code != rc)) set_err(err, rc, NULL);
    return rc;
}

int remote_dl_ctrl(uint32_t id, int op, uint64_t value, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_DL_CTRL, 0);
    put_u32(&b, id);
    put_u8(&b, (uint8_t)op);
    put_u64(&b, value);
    return net_call(&b, NULL, NULL, 0, err);
}

int remote_dl_detail(uint32_t id, int what, char **text, RemoteError *err) {
    enum { CAP = (32 << 10) + 1 };
    *text = malloc(CAP);
    if (!*text) { set_err(err, REMOTE_E_INTERNAL, NULL); return REMOTE_E_INTERNAL; }
    (*text)[0] = 0;
    Buf b = { 0 };
    begin(&b, K_DL_DETAIL, 0);
    put_u32(&b, id);
    put_u8(&b, (uint8_t)what);
    int rc = net_call(&b, NULL, *text, CAP, err);
    if (rc != REMOTE_OK) { free(*text); *text = NULL; }
    return rc;
}

int remote_dl_set(uint64_t down, uint64_t up, uint32_t active, const char *ffmpeg, const char *options, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_DL_SET, 0);
    put_u64(&b, down);
    put_u64(&b, up);
    put_u32(&b, active);
    put_str(&b, ffmpeg ? ffmpeg : "");
    put_str(&b, options ? options : "");
    return net_call(&b, NULL, NULL, 0, err);
}

bool remote_dl_keep(void) {
    wchar_t exe[PLAT_PATH_MAX], self[PLAT_PATH_MAX], cmd[PLAT_PATH_MAX + 64];
    int n = plat_exe_path(self, PLAT_PATH_MAX), cn = 0;
    while (n > 0 && self[n - 1] != PLAT_SEP) n--;
    self[n] = 0;
    cmd[0] = 0;
    if (!n || !path_join(exe, PLAT_PATH_MAX, self, L"ConquerorRemote" PLAT_EXE) || !win_arg_append(cmd, countof(cmd), &cn, exe) ||
        !win_arg_append(cmd, countof(cmd), &cn, L"--downloads")) return false;
    PlatProcSpec spec = { .exe = exe, .cmdline = cmd, .cwd = self, .flags = PLAT_PROC_NO_WINDOW };
    PlatProc *p = plat_proc_start(&spec);
    if (p) plat_proc_free(p);
    return p != NULL;
}

int remote_dl_options(uint32_t id, const char *options, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_DL_OPTIONS, 0);
    put_u32(&b, id);
    put_str(&b, options);
    return net_call(&b, NULL, NULL, 0, err);
}

int remote_dl_choose(uint32_t id, const char *const *urls, int count, RemoteError *err) {
    Buf b = { 0 };
    begin(&b, K_DL_CHOOSE, 0);
    put_u32(&b, id);
    put_u32(&b, (uint32_t)count);
    for (int i = 0; i < count; i++) put_str(&b, urls[i]);
    return net_call(&b, NULL, NULL, 0, err);
}
