/* sync.c: locks, events, waits and threads on POSIX systems (plat_sync.h).
 *
 * A lock is one 32-bit state word and one count of waiting threads, in the pointer of PlatLock, so a zeroed lock is
 * ready. An object that can be waited for has a file descriptor (PxWait), and the waits use poll. */
#include "posix.h"

#include <errno.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/syscall.h>

typedef struct Word2 { uint32_t state, waiters; } Word2;
_Static_assert(sizeof(Word2) <= sizeof(void *), "a lock is in the pointer of PlatLock");
#define WRITER 0x80000000u
#define L(l) ((Word2 *)(void *)&(l)->opaque)

void plat_lock_init(PlatLock *l) { l->opaque = NULL; }

static bool take(Word2 *w, bool shared) {
    uint32_t s = __atomic_load_n(&w->state, __ATOMIC_RELAXED);
    while (shared ? !(s & WRITER) : s == 0)
        if (__atomic_compare_exchange_n(&w->state, &s, shared ? s + 1 : WRITER, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return true;
    return false;
}

static void lock(Word2 *w, bool shared) {
    for (int i = 0; i < 60; i++) if (take(w, shared)) return;
    __atomic_add_fetch(&w->waiters, 1, __ATOMIC_SEQ_CST);
    while (!take(w, shared)) {
        uint32_t s = __atomic_load_n(&w->state, __ATOMIC_SEQ_CST);
        if (shared ? (s & WRITER) != 0 : s != 0) px_word_wait(&w->state, s, PLAT_FOREVER);
    }
    __atomic_sub_fetch(&w->waiters, 1, __ATOMIC_SEQ_CST);
}

static void unlock(Word2 *w, bool shared) {
    uint32_t left = shared ? __atomic_sub_fetch(&w->state, 1, __ATOMIC_SEQ_CST)
                           : (__atomic_store_n(&w->state, 0, __ATOMIC_SEQ_CST), 0);
    if (!left && __atomic_load_n(&w->waiters, __ATOMIC_SEQ_CST)) px_word_wake(&w->state, INT_MAX);
}

void plat_lock(PlatLock *l) { lock(L(l), false); }
void plat_unlock(PlatLock *l) { unlock(L(l), false); }
bool plat_trylock(PlatLock *l) { return take(L(l), false); }
void plat_lock_shared(PlatLock *l) { lock(L(l), true); }
void plat_unlock_shared(PlatLock *l) { unlock(L(l), true); }

void plat_cond_init(PlatCond *c) { c->opaque = NULL; }

static bool cond_wait(PlatCond *c, PlatLock *l, uint32_t ms, bool shared) {
    uint32_t *seq = &L(c)->state, before = __atomic_load_n(seq, __ATOMIC_SEQ_CST);
    unlock(L(l), shared);
    bool ok = px_word_wait(seq, before, ms);
    lock(L(l), shared);
    return ok;
}
bool plat_cond_wait(PlatCond *c, PlatLock *l, uint32_t ms) { return cond_wait(c, l, ms, false); }
bool plat_cond_wait_shared(PlatCond *c, PlatLock *l, uint32_t ms) { return cond_wait(c, l, ms, true); }
void plat_cond_wake(PlatCond *c) {
    __atomic_add_fetch(&L(c)->state, 1, __ATOMIC_SEQ_CST);
    px_word_wake(&L(c)->state, 1);
}
void plat_cond_wake_all(PlatCond *c) {
    __atomic_add_fetch(&L(c)->state, 1, __ATOMIC_SEQ_CST);
    px_word_wake(&L(c)->state, INT_MAX);
}

/* ---- events ------------------------------------------------------------------------------------------------------- */

PlatEvent *plat_event_new(bool manual_reset, bool initially_set) {
    PlatEvent *e = calloc(1, sizeof *e);
    if (!e) { px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    e->w.fd = px_signal_new();
    e->w.automatic = !manual_reset;
    if (e->w.fd < 0) { px_errno(); free(e); return NULL; }
    if (initially_set) px_signal_set(e->w.fd);
    return e;
}

/* A named event is a FIFO in the runtime folder. A byte in it means "set". */
static char *event_path(const PlatChar *name) {
    char *n = px_u8(name), dir[PATH_MAX];
    char *p = n ? malloc(PATH_MAX) : NULL;
    if (p && px_runtime_dir(dir, sizeof dir)) {
        for (char *c = n; *c; c++) if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '-')) *c = '_';
        snprintf(p, PATH_MAX, "%s/event-%.180s", dir, n);
    } else {
        free(p);
        p = NULL;
    }
    free(n);
    return p;
}

PlatEvent *plat_event_new_named(const PlatChar *name, bool manual_reset, bool initially_set) {
    PlatEvent *e = calloc(1, sizeof *e);
    char *p = event_path(name);
    if (!e || !p) { free(e); free(p); px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    unlink(p);
    e->w.fd = mkfifo(p, 0600) ? -1 : open(p, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    e->w.automatic = !manual_reset;
    e->name = p;
    if (e->w.fd < 0) { px_errno(); free(p); free(e); return NULL; }
    if (initially_set) plat_event_set(e);
    return e;
}

PlatEvent *plat_event_open_named(const PlatChar *name) {
    char *p = event_path(name);
    int fd = p ? open(p, O_WRONLY | O_NONBLOCK | O_CLOEXEC) : -1;   /* ENXIO when its owner is gone */
    free(p);
    if (fd < 0) { px_fail(PLAT_ERR_FILE_NOT_FOUND); return NULL; }
    PlatEvent *e = calloc(1, sizeof *e);
    if (!e) { close(fd); px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    e->w.fd = fd;
    e->fifo = true;
    return e;
}

void plat_event_set(PlatEvent *e) {
    if (!e) return;
    if (e->name || e->fifo) { ssize_t k = write(e->w.fd, "x", 1); (void)k; }
    else px_signal_set(e->w.fd);
}
void plat_event_reset(PlatEvent *e) { if (e && !e->fifo) px_signal_clear(e->w.fd); }
void plat_event_free(PlatEvent *e) {
    if (!e) return;
    if (e->name) unlink(e->name);
    px_signal_close(e->w.fd);
    free(e->name);
    free(e);
}

/* ---- waits -------------------------------------------------------------------------------------------------------- */

/* Milliseconds from now to the end of the wait, for poll: -1 for no limit. */
static int left(uint64_t end, uint32_t ms) {
    if (ms == PLAT_FOREVER) return -1;
    uint64_t now = plat_ticks_ms();
    return now >= end ? 0 : end - now > INT_MAX ? INT_MAX : (int)(end - now);
}

/* An automatic event goes back to "not set" for one wait only. False: another thread was first. */
static bool claim(PxWait *w) {
    if (!w->automatic) return true;
    char b[64];
    return read(w->fd, b, sizeof b) > 0;
}

int plat_wait_any(void *const *objects, int n, uint32_t ms) {
    struct pollfd p[64];
    if (n <= 0 || n > 64) { px_fail(PLAT_ERR_INVALID_PARAMETER); return PLAT_WAIT_FAILED; }
    uint64_t end = plat_ticks_ms() + ms;
    for (int i = 0; i < n; i++) {
        if (!objects[i]) { px_fail(PLAT_ERR_INVALID_HANDLE); return PLAT_WAIT_FAILED; }
        p[i].fd = ((PxWait *)objects[i])->fd;
        p[i].events = POLLIN;
    }
    for (;;) {
        for (int i = 0; i < n; i++) p[i].revents = 0;
        int r = poll(p, (nfds_t)n, left(end, ms));
        if (r < 0 && errno != EINTR) { px_errno(); return PLAT_WAIT_FAILED; }
        if (r > 0) {
            for (int i = 0; i < n; i++) {
                if (!p[i].revents) continue;
                if (p[i].revents & POLLNVAL) { px_fail(PLAT_ERR_INVALID_HANDLE); return PLAT_WAIT_FAILED; }
                if (claim(objects[i])) return i;
            }
        }
        if (ms != PLAT_FOREVER && plat_ticks_ms() >= end) return PLAT_WAIT_TIMEOUT;
    }
}

bool plat_wait_all(void *const *objects, int n, uint32_t ms) {
    if (n <= 0 || n > 64) return false;
    uint64_t end = plat_ticks_ms() + ms;
    for (int i = 0; i < n; i++) {
        int t = left(end, ms);
        if (plat_wait_any(&objects[i], 1, t < 0 ? PLAT_FOREVER : (uint32_t)t) != 0) return false;
    }
    return true;
}

bool plat_wait(void *object, uint32_t ms) { return object && plat_wait_any(&object, 1, ms) == 0; }

/* The window loop of Linux does not use this wait: SDL has its own. */
int plat_wait_any_or_message(void *const *objects, int n, uint32_t ms) {
    if (n) return plat_wait_any(objects, n, ms);
    plat_sleep(ms);
    return PLAT_WAIT_TIMEOUT;
}

/* ---- threads ------------------------------------------------------------------------------------------------------ */

struct PxThread { PlatThreadFn fn; void *arg; int done, refs; pid_t tid; };

static void drop(struct PxThread *t) {
    if (__atomic_sub_fetch(&t->refs, 1, __ATOMIC_ACQ_REL)) return;
    if (t->done >= 0) px_signal_close(t->done);
    free(t);
}

static void *trampoline(void *p) {
    struct PxThread *t = p;
#ifdef __linux__
    __atomic_store_n(&t->tid, (pid_t)syscall(SYS_gettid), __ATOMIC_RELEASE);
#endif
    t->fn(t->arg);
    if (t->done >= 0) px_signal_set(t->done);
    drop(t);
    return NULL;
}

static struct PxThread *start(PlatThreadFn fn, void *arg, bool keep) {
    struct PxThread *t = calloc(1, sizeof *t);
    if (!t) { px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    t->fn = fn;
    t->arg = arg;
    t->refs = keep ? 2 : 1;
    t->done = keep ? px_signal_new() : -1;
    if (keep && t->done < 0) { px_errno(); free(t); return NULL; }
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 4u << 20);        /* the default of musl is 128 KB */
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_t id;
    int e = pthread_create(&id, &a, trampoline, t);
    pthread_attr_destroy(&a);
    if (e) {
        if (t->done >= 0) px_signal_close(t->done);
        free(t);
        px_fail(px_err_of(e));
        return NULL;
    }
    return t;
}

PlatThread *plat_thread_start(PlatThreadFn fn, void *arg) {
    PlatThread *t = calloc(1, sizeof *t);
    if (!t) { px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    t->t = start(fn, arg, true);
    if (!t->t) { free(t); return NULL; }
    t->w.fd = t->t->done;
    return t;
}
bool plat_thread_join(PlatThread *t, uint32_t ms) { return !t || plat_wait(t, ms); }
void plat_thread_free(PlatThread *t) {
    if (!t) return;
    drop(t->t);
    free(t);
}
bool plat_thread_detach(PlatThreadFn fn, void *arg) { return start(fn, arg, false) != NULL; }

void plat_thread_priority(PlatThread *t, PlatPriority p) {
#ifdef __linux__
    /* A normal user can lower a priority but not raise it again. So a thread that goes to the background and comes
     * back changes only its disk priority. */
    pid_t tid = t ? __atomic_load_n(&t->t->tid, __ATOMIC_ACQUIRE) : (pid_t)syscall(SYS_gettid);
    if (!tid) return;
    enum { WHO_PROCESS = 1, CLASS_BEST = 2 << 13, CLASS_IDLE = 3 << 13 };
    switch (p) {
    case PLAT_PRIORITY_IDLE: setpriority(PRIO_PROCESS, (id_t)tid, 19); break;
    case PLAT_PRIORITY_LOW: setpriority(PRIO_PROCESS, (id_t)tid, 10); break;
    case PLAT_PRIORITY_BELOW_NORMAL: setpriority(PRIO_PROCESS, (id_t)tid, 5); break;
    case PLAT_PRIORITY_NORMAL: setpriority(PRIO_PROCESS, (id_t)tid, 0); break;
    case PLAT_PRIORITY_BACKGROUND_BEGIN: syscall(SYS_ioprio_set, WHO_PROCESS, tid, CLASS_IDLE); break;
    case PLAT_PRIORITY_BACKGROUND_END: syscall(SYS_ioprio_set, WHO_PROCESS, tid, CLASS_BEST | 4); break;
    }
#else
    (void)t; (void)p;
#endif
}

/* The reads that can wait for a long time (pipes, terminals) have their own cancel: plat_file_cancel_io, plat_pty_close. */
void plat_thread_cancel_io(PlatThread *t) { (void)t; }

uint32_t plat_thread_id(void) {
#ifdef __linux__
    static _Thread_local uint32_t id;
    if (!id) id = (uint32_t)syscall(SYS_gettid);
    return id;
#else
    return (uint32_t)(uintptr_t)pthread_self();
#endif
}
uint32_t plat_process_id(void) { return (uint32_t)getpid(); }
bool plat_process_alive(uint32_t pid) { return pid > 0 && pid <= 0x7FFFFFFFu && (!kill((pid_t)pid, 0) || errno == EPERM); }

bool plat_thread_os_begin(PlatApartment a) { (void)a; return true; }
void plat_thread_os_end(void) {}

void plat_sleep(uint32_t ms) {
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000 };
    if (!ms) { sched_yield(); return; }
    while (nanosleep(&t, &t) && errno == EINTR) {}
}
