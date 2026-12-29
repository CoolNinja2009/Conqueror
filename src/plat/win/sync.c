/* sync.c: threads, locks, events and waits on Windows (plat_sync.h). */
#include "win.h"

#include <stdlib.h>

_Static_assert(sizeof(PlatLock) == sizeof(SRWLOCK), "PlatLock is an SRWLOCK");
_Static_assert(sizeof(PlatCond) == sizeof(CONDITION_VARIABLE), "PlatCond is a CONDITION_VARIABLE");

void plat_lock_init(PlatLock *l) { InitializeSRWLock((SRWLOCK *)l); }
void plat_lock(PlatLock *l) { AcquireSRWLockExclusive((SRWLOCK *)l); }
void plat_unlock(PlatLock *l) { ReleaseSRWLockExclusive((SRWLOCK *)l); }
bool plat_trylock(PlatLock *l) { return TryAcquireSRWLockExclusive((SRWLOCK *)l) != 0; }
void plat_lock_shared(PlatLock *l) { AcquireSRWLockShared((SRWLOCK *)l); }
void plat_unlock_shared(PlatLock *l) { ReleaseSRWLockShared((SRWLOCK *)l); }

void plat_cond_init(PlatCond *c) { InitializeConditionVariable((CONDITION_VARIABLE *)c); }
bool plat_cond_wait(PlatCond *c, PlatLock *l, uint32_t ms) {
    return SleepConditionVariableSRW((CONDITION_VARIABLE *)c, (SRWLOCK *)l, ms, 0) != 0;
}
bool plat_cond_wait_shared(PlatCond *c, PlatLock *l, uint32_t ms) {
    return SleepConditionVariableSRW((CONDITION_VARIABLE *)c, (SRWLOCK *)l, ms, CONDITION_VARIABLE_LOCKMODE_SHARED) != 0;
}
void plat_cond_wake(PlatCond *c) { WakeConditionVariable((CONDITION_VARIABLE *)c); }
void plat_cond_wake_all(PlatCond *c) { WakeAllConditionVariable((CONDITION_VARIABLE *)c); }

/* ---- events and waits ---------------------------------------------------------------------------------------- */

PlatEvent *win_event(HANDLE h) {
    if (!h || h == INVALID_HANDLE_VALUE) return NULL;
    PlatEvent *e = malloc(sizeof *e);
    if (!e) { CloseHandle(h); SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    e->h = h;
    return e;
}

PlatEvent *plat_event_new(bool manual_reset, bool initially_set) {
    return win_event(CreateEventW(NULL, manual_reset, initially_set, NULL));
}
PlatEvent *plat_event_new_named(const PlatChar *name, bool manual_reset, bool initially_set) {
    return win_event(CreateEventW(NULL, manual_reset, initially_set, name));
}
PlatEvent *plat_event_open_named(const PlatChar *name) { return win_event(OpenEventW(EVENT_MODIFY_STATE, FALSE, name)); }
void plat_event_set(PlatEvent *e) { if (e) SetEvent(e->h); }
void plat_event_reset(PlatEvent *e) { if (e) ResetEvent(e->h); }
void plat_event_free(PlatEvent *e) {
    if (!e) return;
    CloseHandle(e->h);
    free(e);
}

static int wait_result(DWORD r, int n) {
    if (r < WAIT_OBJECT_0 + (DWORD)n) return (int)(r - WAIT_OBJECT_0);
    if (r >= WAIT_ABANDONED_0 && r < WAIT_ABANDONED_0 + (DWORD)n) return (int)(r - WAIT_ABANDONED_0);
    return r == WAIT_TIMEOUT ? PLAT_WAIT_TIMEOUT : PLAT_WAIT_FAILED;
}

int plat_wait_any(void *const *objects, int n, uint32_t ms) {
    HANDLE h[MAXIMUM_WAIT_OBJECTS];
    if (n <= 0 || n > MAXIMUM_WAIT_OBJECTS) return PLAT_WAIT_FAILED;
    for (int i = 0; i < n; i++) h[i] = win_handle(objects[i]);
    return wait_result(WaitForMultipleObjects((DWORD)n, h, FALSE, ms), n);
}

bool plat_wait_all(void *const *objects, int n, uint32_t ms) {
    HANDLE h[MAXIMUM_WAIT_OBJECTS];
    if (n <= 0 || n > MAXIMUM_WAIT_OBJECTS) return false;
    for (int i = 0; i < n; i++) h[i] = win_handle(objects[i]);
    DWORD r = WaitForMultipleObjects((DWORD)n, h, TRUE, ms);
    return r < WAIT_OBJECT_0 + (DWORD)n || (r >= WAIT_ABANDONED_0 && r < WAIT_ABANDONED_0 + (DWORD)n);
}

bool plat_wait(void *object, uint32_t ms) { return object && WaitForSingleObject(win_handle(object), ms) == WAIT_OBJECT_0; }

int plat_wait_any_or_message(void *const *objects, int n, uint32_t ms) {
    HANDLE h[MAXIMUM_WAIT_OBJECTS];
    if (n < 0 || n >= MAXIMUM_WAIT_OBJECTS) return PLAT_WAIT_FAILED;
    for (int i = 0; i < n; i++) h[i] = win_handle(objects[i]);
    DWORD r = MsgWaitForMultipleObjects((DWORD)n, h, FALSE, ms, QS_ALLINPUT);
    if (r == WAIT_OBJECT_0 + (DWORD)n) return n;
    return wait_result(r, n);
}

/* ---- threads ------------------------------------------------------------------------------------------------- */

typedef struct Start { PlatThreadFn fn; void *arg; } Start;

static DWORD WINAPI trampoline(void *p) {
    Start s = *(Start *)p;
    free(p);
    return (DWORD)s.fn(s.arg);
}

static HANDLE start(PlatThreadFn fn, void *arg) {
    Start *s = malloc(sizeof *s);
    if (!s) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    s->fn = fn;
    s->arg = arg;
    HANDLE h = CreateThread(NULL, 0, trampoline, s, 0, NULL);
    if (!h) free(s);
    return h;
}

PlatThread *plat_thread_start(PlatThreadFn fn, void *arg) {
    PlatThread *t = malloc(sizeof *t);
    if (!t) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    t->h = start(fn, arg);
    if (!t->h) { free(t); return NULL; }
    return t;
}

bool plat_thread_join(PlatThread *t, uint32_t ms) { return !t || WaitForSingleObject(t->h, ms) == WAIT_OBJECT_0; }

void plat_thread_free(PlatThread *t) {
    if (!t) return;
    CloseHandle(t->h);
    free(t);
}

bool plat_thread_detach(PlatThreadFn fn, void *arg) {
    HANDLE h = start(fn, arg);
    if (h) CloseHandle(h);
    return h != NULL;
}

void plat_thread_priority(PlatThread *t, PlatPriority p) {
    HANDLE h = t ? t->h : GetCurrentThread();
    switch (p) {
    case PLAT_PRIORITY_IDLE: SetThreadPriority(h, THREAD_PRIORITY_IDLE); break;
    case PLAT_PRIORITY_LOW: SetThreadPriority(h, THREAD_PRIORITY_LOWEST); break;
    case PLAT_PRIORITY_BELOW_NORMAL: SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL); break;
    case PLAT_PRIORITY_NORMAL: SetThreadPriority(h, THREAD_PRIORITY_NORMAL); break;
    case PLAT_PRIORITY_BACKGROUND_BEGIN: SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN); break;
    case PLAT_PRIORITY_BACKGROUND_END: SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END); break;
    }
}

void plat_thread_cancel_io(PlatThread *t) { if (t) CancelSynchronousIo(t->h); }
uint32_t plat_thread_id(void) { return GetCurrentThreadId(); }
uint32_t plat_process_id(void) { return GetCurrentProcessId(); }

bool plat_process_alive(uint32_t pid) {
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;
    bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return alive;
}

bool plat_thread_os_begin(PlatApartment a) {
    DWORD mode = a == PLAT_APARTMENT_MULTI ? COINIT_MULTITHREADED
               : a == PLAT_APARTMENT_UI ? COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE
               : COINIT_APARTMENTTHREADED;
    return SUCCEEDED(CoInitializeEx(NULL, mode));
}
void plat_thread_os_end(void) { CoUninitialize(); }

void plat_sleep(uint32_t ms) { Sleep(ms); }
