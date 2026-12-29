/* plat_sync.h: threads, locks, events, waits and atomic operations (see plat_base.h). */
#ifndef CONQUEROR_PLAT_SYNC_H
#define CONQUEROR_PLAT_SYNC_H

#include "plat_base.h"

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>   /* compiler intrinsics, not a Windows SDK header */
#endif

/* ---- locks ----------------------------------------------------------------------------------------------------- */

/* A reader-writer lock (SRWLOCK on Windows). It is not recursive. A zeroed lock is ready: PLAT_LOCK_INIT. */
typedef struct PlatLock { void *opaque; } PlatLock;
#define PLAT_LOCK_INIT {0}
void plat_lock_init(PlatLock *l);
void plat_lock(PlatLock *l);
void plat_unlock(PlatLock *l);
bool plat_trylock(PlatLock *l);
void plat_lock_shared(PlatLock *l);
void plat_unlock_shared(PlatLock *l);

/* A condition variable for a PlatLock. A zeroed one is ready: PLAT_COND_INIT. The waits return false after ms
 * milliseconds (PLAT_FOREVER: no limit). */
typedef struct PlatCond { void *opaque; } PlatCond;
#define PLAT_COND_INIT {0}
void plat_cond_init(PlatCond *c);
bool plat_cond_wait(PlatCond *c, PlatLock *l, uint32_t ms);          /* l held exclusive */
bool plat_cond_wait_shared(PlatCond *c, PlatLock *l, uint32_t ms);   /* l held shared */
void plat_cond_wake(PlatCond *c);
void plat_cond_wake_all(PlatCond *c);

/* ---- events and waits ------------------------------------------------------------------------------------------ */

/* An event: set or not set. A manual-reset event stays set until plat_event_reset; an automatic one goes back
 * to not set when one wait returns for it. */
typedef struct PlatEvent PlatEvent;
PlatEvent *plat_event_new(bool manual_reset, bool initially_set);
/* A named event that other processes can open (Windows: CreateEventW with a name). */
PlatEvent *plat_event_new_named(const PlatChar *name, bool manual_reset, bool initially_set);
/* A named event that another process made (Windows: OpenEventW with EVENT_MODIFY_STATE), so this process can
 * set it. NULL if it does not exist. */
PlatEvent *plat_event_open_named(const PlatChar *name);
void       plat_event_set(PlatEvent *e);
void       plat_event_reset(PlatEvent *e);
void       plat_event_free(PlatEvent *e);

/* Waits on any object that can be waited for: a PlatEvent, a PlatThread (it ended), a PlatProc (it ended), or an
 * object that a subsystem of the platform layer documents as one. */
#define PLAT_WAIT_TIMEOUT (-1)
#define PLAT_WAIT_FAILED (-2)
/* Returns the index of the first object that is ready, PLAT_WAIT_TIMEOUT or PLAT_WAIT_FAILED. n <= 64. */
int  plat_wait_any(void *const *objects, int n, uint32_t ms);
/* True when all objects are ready within ms. */
bool plat_wait_all(void *const *objects, int n, uint32_t ms);
/* True when the object is ready within ms. */
bool plat_wait(void *object, uint32_t ms);
/* Waits for any object as plat_wait_any, and also returns n when the calling thread has a window message to
 * process (Windows: MsgWaitForMultipleObjects with QS_ALLINPUT). */
int  plat_wait_any_or_message(void *const *objects, int n, uint32_t ms);

/* ---- threads --------------------------------------------------------------------------------------------------- */

typedef struct PlatThread PlatThread;
typedef unsigned (*PlatThreadFn)(void *arg);
/* Starts fn(arg) on a new thread. Free the result with plat_thread_free (that does not stop the thread). */
PlatThread *plat_thread_start(PlatThreadFn fn, void *arg);
/* Waits up to ms for the thread to end. True when it ended. */
bool        plat_thread_join(PlatThread *t, uint32_t ms);
void        plat_thread_free(PlatThread *t);
/* Starts fn(arg) and forgets the thread (it frees itself when it ends). */
bool        plat_thread_detach(PlatThreadFn fn, void *arg);

typedef enum PlatPriority { PLAT_PRIORITY_IDLE, PLAT_PRIORITY_LOW, PLAT_PRIORITY_BELOW_NORMAL, PLAT_PRIORITY_NORMAL,
                            PLAT_PRIORITY_BACKGROUND_BEGIN, PLAT_PRIORITY_BACKGROUND_END } PlatPriority;
/* t NULL: the calling thread. BACKGROUND_BEGIN/END: the calling thread's background mode (low I/O priority). */
void     plat_thread_priority(PlatThread *t, PlatPriority p);
/* Ends a blocking read or write that thread t does now (Windows: CancelSynchronousIo). */
void     plat_thread_cancel_io(PlatThread *t);
uint32_t plat_thread_id(void);
uint32_t plat_process_id(void);
/* True while a process with this id runs, also when it can not be opened. */
bool     plat_process_alive(uint32_t pid);

/* The calling thread's use of COM and the shell. PLAT_APARTMENT_UI: a single-threaded apartment for a window's
 * thread (and no OLE1 DDE). Returns true when the thread must call plat_thread_os_end later. */
typedef enum PlatApartment { PLAT_APARTMENT_UI, PLAT_APARTMENT_SINGLE, PLAT_APARTMENT_MULTI } PlatApartment;
bool plat_thread_os_begin(PlatApartment a);
void plat_thread_os_end(void);

void plat_sleep(uint32_t ms);

/* ---- atomic operations (full barriers) ------------------------------------------------------------------------- */

typedef volatile long PlatAtomic;           /* 32 bits on Windows */
typedef volatile int64_t PlatAtomic64;

#if defined(_MSC_VER) && !defined(__clang__)
static inline long plat_atomic_get(PlatAtomic *p) { return _InterlockedCompareExchange(p, 0, 0); }
static inline long plat_atomic_set(PlatAtomic *p, long v) { return _InterlockedExchange(p, v); }   /* returns the old value */
static inline long plat_atomic_cas(PlatAtomic *p, long v, long expected) { return _InterlockedCompareExchange(p, v, expected); }   /* returns the old value */
static inline long plat_atomic_inc(PlatAtomic *p) { return _InterlockedIncrement(p); }   /* returns the new value */
static inline long plat_atomic_dec(PlatAtomic *p) { return _InterlockedDecrement(p); }   /* returns the new value */
static inline long plat_atomic_add(PlatAtomic *p, long v) { return _InterlockedExchangeAdd(p, v) + v; }   /* the new value */
static inline int64_t plat_atomic_get64(PlatAtomic64 *p) { return _InterlockedCompareExchange64(p, 0, 0); }
static inline int64_t plat_atomic_set64(PlatAtomic64 *p, int64_t v) { return _InterlockedExchange64(p, v); }
static inline int64_t plat_atomic_inc64(PlatAtomic64 *p) { return _InterlockedIncrement64(p); }
static inline int64_t plat_atomic_add64(PlatAtomic64 *p, int64_t v) { return _InterlockedExchangeAdd64(p, v) + v; }
static inline void *plat_atomic_set_ptr(void *volatile *p, void *v) { return _InterlockedExchangePointer(p, v); }
static inline void *plat_atomic_cas_ptr(void *volatile *p, void *v, void *expected) { return _InterlockedCompareExchangePointer(p, v, expected); }
static inline void *plat_atomic_get_ptr(void *volatile *p) { return _InterlockedCompareExchangePointer(p, NULL, NULL); }
#else
static inline long plat_atomic_get(PlatAtomic *p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
static inline long plat_atomic_set(PlatAtomic *p, long v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
static inline long plat_atomic_cas(PlatAtomic *p, long v, long expected) {
    __atomic_compare_exchange_n(p, &expected, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return expected;
}
static inline long plat_atomic_inc(PlatAtomic *p) { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
static inline long plat_atomic_dec(PlatAtomic *p) { return __atomic_sub_fetch(p, 1, __ATOMIC_SEQ_CST); }
static inline long plat_atomic_add(PlatAtomic *p, long v) { return __atomic_add_fetch(p, v, __ATOMIC_SEQ_CST); }
static inline int64_t plat_atomic_get64(PlatAtomic64 *p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
static inline int64_t plat_atomic_set64(PlatAtomic64 *p, int64_t v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
static inline int64_t plat_atomic_inc64(PlatAtomic64 *p) { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
static inline int64_t plat_atomic_add64(PlatAtomic64 *p, int64_t v) { return __atomic_add_fetch(p, v, __ATOMIC_SEQ_CST); }
static inline void *plat_atomic_set_ptr(void *volatile *p, void *v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
static inline void *plat_atomic_cas_ptr(void *volatile *p, void *v, void *expected) {
    __atomic_compare_exchange_n(p, &expected, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return expected;
}
static inline void *plat_atomic_get_ptr(void *volatile *p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
#endif

#endif
