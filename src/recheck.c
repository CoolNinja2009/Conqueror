/* recheck.c: see recheck.h. */
#include "recheck.h"

#include <stdlib.h>
#include <string.h>

#include "rpath.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_fsinfo.h"

static struct {
    PlatLock lock;
    PlatCond changed;
    PlatThread *thread;
    void (*wake)(void);
    WatchKey saved[RECHECK_MAX];        /* what the history has */
    RecheckResult result[RECHECK_MAX];
    bool todo[RECHECK_MAX], late[RECHECK_MAX];   /* late: on a network drive */
    int count;
    uint32_t list, version;
    bool quit;
    struct One *one;                    /* the last recheck_one */
} C = { .lock = PLAT_LOCK_INIT, .changed = PLAT_COND_INIT };

/* ---- one file ---- */

static bool in_bin(const wchar_t *path) {
    for (const wchar_t *p = path; *p; p++)
        if (plat_is_sep(*p) && (!_wcsnicmp(p + 1, L"$Recycle.Bin", 12) || !wcsncmp(p + 1, L".Trash", 6))) return true;
    return false;
}

/* The present path of a file that is not at its saved path: by its ID, on the same volume. */
static bool moved(const WatchKey *saved, WatchKey *now) {
    wchar_t root[PLAT_PATH_MAX], path[WATCH_PATH + 8];
    if (!saved->has_id || !plat_volume_root(saved->path, root, PLAT_PATH_MAX)) return false;
    uint8_t id[16] = { 0 };
    for (int i = 0; i < 8; i++) id[i] = (uint8_t)(saved->file_id >> (8 * i));
    if (!plat_path_from_id(root, id, path, WATCH_PATH + 8)) return false;
    const wchar_t *p = !wcsncmp(path, L"\\\\?\\", 4) && wcsncmp(path + 4, L"UNC\\", 4) ? path + 4 : path;
    return !in_bin(p) && watch_identify(p, now) && now->volume == saved->volume && now->file_id == saved->file_id;
}

bool recheck_file(const WatchKey *saved, WatchKey *now, uint32_t *attrs) {
    if (!saved->path[0] || rpath_is_remote(saved->path)) return false;
    if (!watch_identify(saved->path, now) && !moved(saved, now)) return false;
    path_disk_case(now->path, WATCH_PATH);
    wchar_t api[WATCH_PATH + 16];
    PlatStat st;
    path_for_api(api, WATCH_PATH + 16, now->path);
    *attrs = plat_stat(api, &st) ? st.attrs : 0;
    return true;
}

/* ---- the list ---- */

static bool on_network(const wchar_t *path) {
    wchar_t root[PLAT_PATH_MAX];
    return path_is_unc(path) || (plat_drive_root(path, root, PLAT_PATH_MAX) && plat_drive_type(root) == PLAT_DRIVE_REMOTE);
}

static int next_item(void) {
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < C.count; i++)
            if (C.todo[i] && C.late[i] == (pass == 1)) return i;
    return -1;
}

static unsigned worker(void *arg) {
    (void)arg;
    plat_quiet_errors_begin();           /* no "insert a disk" window for an empty drive */
    plat_lock(&C.lock);
    while (!C.quit) {
        int i = next_item();
        if (i < 0) { plat_cond_wait(&C.changed, &C.lock, PLAT_FOREVER); continue; }
        C.todo[i] = false;
        WatchKey saved = C.saved[i];
        uint32_t list = C.list;
        plat_unlock(&C.lock);
        RecheckResult r = { 0 };
        r.state = recheck_file(&saved, &r.key, &r.attrs) ? RECHECK_THERE : RECHECK_GONE;
        plat_lock(&C.lock);
        if (C.quit || list != C.list) continue;   /* a new list came: it has the item again when it is still wanted */
        r.id = C.result[i].id;
        C.result[i] = r;
        C.version++;
        if (C.wake) C.wake();
    }
    plat_unlock(&C.lock);
    return 0;
}

void recheck_set_wake(void (*wake)(void)) { C.wake = wake; }

void recheck_ask(const WatchItem *items, int n) {
    static RecheckResult old[RECHECK_MAX];   /* only the UI thread asks */
    if (n > RECHECK_MAX) n = RECHECK_MAX;
    bool late[RECHECK_MAX];
    for (int i = 0; i < n; i++) late[i] = on_network(items[i].key.path);
    plat_lock(&C.lock);
    int was = C.count;
    memcpy(old, C.result, sizeof old);
    for (int i = 0; i < n; i++) {
        RecheckResult r = { .id = items[i].id };
        for (int k = 0; k < was; k++) if (old[k].id == r.id) r = old[k];
        C.result[i] = r;
        C.saved[i] = items[i].key;
        C.todo[i] = true;
        C.late[i] = late[i];
    }
    C.count = n;
    C.list++;
    C.version++;
    if (n && !C.thread && !C.quit) C.thread = plat_thread_start(worker, NULL);
    plat_cond_wake(&C.changed);
    plat_unlock(&C.lock);
}

int recheck_results(RecheckResult *out, int max) {
    plat_lock_shared(&C.lock);
    int n = C.count < max ? C.count : max;
    memcpy(out, C.result, sizeof *out * (size_t)n);
    plat_unlock_shared(&C.lock);
    return n;
}

uint32_t recheck_version(void) {
    plat_lock_shared(&C.lock);
    uint32_t v = C.version;
    plat_unlock_shared(&C.lock);
    return v;
}

/* ---- one file before it plays ---- */

typedef struct One {
    WatchKey saved, now;
    PlatAtomic refs, done;               /* the caller and the thread have one reference each */
    bool there;
} One;

static void one_drop(One *o) {
    if (o && plat_atomic_dec(&o->refs) == 0) free(o);
}

static unsigned one_main(void *arg) {
    One *o = arg;
    uint32_t attrs;
    plat_quiet_errors_begin();
    o->there = recheck_file(&o->saved, &o->now, &attrs);
    plat_atomic_set(&o->done, 1);
    if (C.wake) C.wake();
    one_drop(o);
    return 0;
}

bool recheck_one(const WatchKey *k) {
    One *o = calloc(1, sizeof *o);
    if (!o) return false;
    o->saved = *k;
    plat_atomic_set(&o->refs, 2);
    if (!plat_thread_detach(one_main, o)) { free(o); return false; }
    one_drop(C.one);
    C.one = o;
    return true;
}

bool recheck_one_done(WatchKey *k, bool *there) {
    One *o = C.one;
    if (!o || !plat_atomic_get(&o->done)) return false;
    *there = o->there;
    *k = o->there ? o->now : o->saved;
    C.one = NULL;
    one_drop(o);
    return true;
}

void recheck_stop(void) {
    plat_lock(&C.lock);
    C.quit = true;
    PlatThread *t = C.thread;
    C.thread = NULL;
    plat_cond_wake(&C.changed);
    plat_unlock(&C.lock);
    if (t) {
        plat_thread_join(t, 300);        /* a read that hangs keeps only static data */
        plat_thread_free(t);
    }
    one_drop(C.one);
    C.one = NULL;
}
