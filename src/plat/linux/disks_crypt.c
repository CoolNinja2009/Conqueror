/* disks_crypt.c: unlock, lock and change of the password of an encrypted partition through UDisks2 (plat_crypt.h).
 *
 * The calls run as the user. polkit asks for a password when it is necessary, so Conqueror starts nothing with pkexec. Before each job, the
 * disks are read again and compared with the list that the user saw. A password is only in the copy of the job and in the D-Bus message. The
 * copy is wiped. No password goes into an error text. */
#include "disks_lx.h"

#include <pthread.h>

#include "../plat_crypt.h"
#include "../plat_time.h"

#define SECRET 256

struct PlatCrypt {
    pthread_mutex_t lock;
    int refs;                  /* the caller and the thread */
    bool done;
    PlatCryptStep step;
    DiskInfo disk;             /* a copy, with its partitions */
    int part;
    char pass[SECRET], next[SECRET];
    char code[16], message[300];
    void (*wake)(void);
};

static void wipe(void *p, size_t n) { volatile char *v = p; while (n--) *v++ = 0; }

static void release(PlatCrypt *c) {
    pthread_mutex_lock(&c->lock);
    bool last = --c->refs == 0;
    pthread_mutex_unlock(&c->lock);
    if (!last) return;
    pthread_mutex_destroy(&c->lock);
    lx_disk_clear(&c->disk);
    wipe(c, sizeof *c);
    free(c);
}

static void result(PlatCrypt *c, const char *code, const char *message) {
    snprintf(c->code, sizeof c->code, "%s", code);
    snprintf(c->message, sizeof c->message, "%s", message);
    /* a service that repeats the password in its error must not put it on the screen */
    if ((c->pass[0] && strstr(c->message, c->pass)) || (c->next[0] && strstr(c->message, c->next))) c->message[0] = 0;
}

/* The answer of a call that failed. UDisks2 has no error of its own for a wrong password, so the text of cryptsetup decides. */
static void failed(PlatCrypt *c, const char *name, const char *text) {
    const char *code = strstr(name, "NotAuthorizedDismissed") ? "cancelled"
        : strstr(name, "NotAuthorized") || strstr(name, "AccessDenied") || strstr(name, "AuthFailed") ? "denied"
        : strstr(name, "DeviceBusy") || strstr(name, "TargetBusy") || strcasestr(text, "busy") || strcasestr(text, "still in use") ? "in_use"
        : c->step != PLAT_CRYPT_LOCK && (strcasestr(text, "Operation not permitted") || strcasestr(text, "No key available") || strcasestr(text, "Incorrect passphrase") || strcasestr(text, "No keyslot with given passphrase")) ? "password"
        : strstr(name, "NotSupported") || strstr(name, "UnknownMethod") ? "unsupported" : "engine";
    result(c, code, text);
}

/* A call with up to two texts and an empty dictionary of options. NULL: failed() has the error. */
static LxVal *call(LxBus *bus, const char *path, const char *iface, const char *method, const char *a, const char *b, char *name, size_t name_cap, char *text, size_t text_cap) {
    LxMsg *m = lx_ud_msg(path, iface, method);
    LxIter it, d;
    if (m) {
        lx_dbus.message_iter_init_append(m, &it);
        if (a) lx_dbus.message_iter_append_basic(&it, 's', &a);
        if (b) lx_dbus.message_iter_append_basic(&it, 's', &b);
        lx_dbus.message_iter_open_container(&it, 'a', "{sv}", &d);
        lx_dbus.message_iter_close_container(&it, &d);
    }
    /* no time limit: polkit can wait for the user */
    return lx_ud_call(bus, m, -1, name, name_cap, text, text_cap);
}

/* The partition of the job in the disks of now. NULL: it is another one, and c has the result. */
static const LxPart *find(PlatCrypt *c, LxBus *bus, LxDisks *now, const DiskPartInfo **info) {
    uint32_t err;
    char why[200] = "The disk is not there.";
    const DiskPartInfo *want = &c->disk.parts[c->part];
    if (!lx_disks_read(bus, now, false, &err)) { result(c, "engine", "UDisks2 does not answer."); return NULL; }
    for (int i = 0; i < now->list->count; i++) {
        const DiskInfo *d = &now->list->disks[i];
        if (strcmp(d->path, c->disk.path)) continue;
        if (!lx_disk_same(&c->disk, d, why, sizeof why)) break;
        for (int k = 0; k < d->n_parts; k++) {
            const DiskPartInfo *p = &d->parts[k];
            if (p->start != want->start) continue;
            if (p->encrypted != want->encrypted || p->locked != want->locked || strcmp(p->crypt, want->crypt)) {
                result(c, "identity", "The partition changed since the list.");
                return NULL;
            }
            *info = p;
            return &now->x[i].parts[k];
        }
        break;
    }
    result(c, "identity", why);
    return NULL;
}

/* Mounts the open text. A container can hold something that is not a file system (LVM): then there is nothing to mount. */
static void mount_open(PlatCrypt *c, LxBus *bus, const char *clear) {
    char name[128], text[300];
    bool seen = false;
    for (int turn = 0; turn < 50; turn++) {
        uint32_t err;
        LxVal *all = lx_ud_objects(bus, &err);
        const LxVal *o = lx_get(lx_at(all, 0), clear), *fs = lx_get(o, UD_NAME ".Filesystem"), *block = lx_get(o, UD_NAME ".Block");
        bool mounted = lx_at(lx_get(fs, "MountPoints"), 0) != NULL, has = fs != NULL;
        const char *usage = lx_text(block, "IdUsage");
        bool other = usage[0] && strcmp(usage, "filesystem");
        lx_val_free(all);
        if (mounted || other) return;
        if (has) { seen = true; break; }
        plat_sleep(100);                              /* udev still reads the new device */
    }
    if (!seen) { result(c, "mount", "UDisks2 shows no file system in this drive."); return; }
    LxVal *v = call(bus, clear, "Filesystem", "Mount", NULL, NULL, name, sizeof name, text, sizeof text);
    if (!v && !strstr(name, "AlreadyMounted")) result(c, "mount", text);
    lx_val_free(v);
}

static void unlock(PlatCrypt *c, LxBus *bus, const LxPart *x) {
    char name[128], text[300];
    LxVal *v = call(bus, x->obj, "Encrypted", "Unlock", c->pass, NULL, name, sizeof name, text, sizeof text);
    if (!v) { failed(c, name, text); return; }
    char clear[200];
    snprintf(clear, sizeof clear, "%s", lx_at(v, 0) ? lx_at(v, 0)->s : "");
    lx_val_free(v);
    mount_open(c, bus, clear);
}

/* Unmounts without force, so an open file stops the job. Then locks. A lock that fails mounts the drive again. */
static void lock(PlatCrypt *c, LxBus *bus, const LxPart *x, const DiskPartInfo *p) {
    char name[128], text[300];
    bool was = false;
    for (int turn = 0; x->has_fs && p->mount[0] && turn < 16; turn++) {
        LxVal *v = call(bus, x->fs_obj, "Filesystem", "Unmount", NULL, NULL, name, sizeof name, text, sizeof text);
        if (!v) {
            if (strstr(name, "NotMounted")) break;
            failed(c, name, text);
            return;
        }
        was = true;
        lx_val_free(v);
    }
    LxVal *v = call(bus, x->obj, "Encrypted", "Lock", NULL, NULL, name, sizeof name, text, sizeof text);
    if (v) { lx_val_free(v); return; }
    failed(c, name, text);
    if (was) lx_val_free(call(bus, x->fs_obj, "Filesystem", "Mount", NULL, NULL, name, sizeof name, text, sizeof text));
}

static void work(PlatCrypt *c, LxBus *bus) {
    LxDisks now = { 0 };
    const DiskPartInfo *p = NULL;
    const LxPart *x = find(c, bus, &now, &p);
    if (!x) { lx_disks_free(&now); return; }
    char name[128], text[300];
    if (!p->encrypted) result(c, "identity", "The partition is not encrypted.");
    else if (c->step == PLAT_CRYPT_UNLOCK) {
        if (p->locked) unlock(c, bus, x);
        else result(c, "identity", "The drive is open already.");
    } else if (c->step == PLAT_CRYPT_LOCK) {
        if (p->system) result(c, "locked", "The running system uses this drive.");
        else if (p->locked) result(c, "identity", "The drive is locked already.");
        else lock(c, bus, x, p);
    } else if (strcmp(p->crypt, "LUKS")) result(c, "unsupported", "Only LUKS permits a new password here.");
    else {
        LxVal *v = call(bus, x->obj, "Encrypted", "ChangePassphrase", c->pass, c->next, name, sizeof name, text, sizeof text);
        if (!v) failed(c, name, text);
        lx_val_free(v);
    }
    lx_disks_free(&now);
}

static void *run(void *arg) {
    PlatCrypt *c = arg;
    LxBus *bus = lx_dbus_system();
    if (bus) work(c, bus);
    else result(c, "engine", "The system bus is not there.");
    lx_dbus_close(bus);
    wipe(c->pass, sizeof c->pass);
    wipe(c->next, sizeof c->next);
    void (*wake)(void) = c->wake;
    pthread_mutex_lock(&c->lock);
    c->done = true;
    pthread_mutex_unlock(&c->lock);
    release(c);
    if (wake) wake();
    return NULL;
}

PlatCrypt *plat_crypt_start(const DiskInfo *d, int part, PlatCryptStep step, const char *password, const char *new_password, void (*wake)(void)) {
    if (!d || part < 0 || part >= d->n_parts || (password && strlen(password) >= SECRET) || (new_password && strlen(new_password) >= SECRET)) return NULL;
    PlatCrypt *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    if (!lx_disk_copy(&c->disk, d)) { free(c); return NULL; }
    pthread_mutex_init(&c->lock, NULL);
    c->step = step;
    c->part = part;
    c->wake = wake;
    c->refs = 2;
    if (password) snprintf(c->pass, sizeof c->pass, "%s", password);
    if (new_password) snprintf(c->next, sizeof c->next, "%s", new_password);
    pthread_t t;
    const char *weak = step == PLAT_CRYPT_PASSWORD && strlen(c->next) < 8 ? "weak" : NULL;
    if (weak) {                                        /* no thread: nothing to ask the system */
        result(c, weak, "");
        wipe(c->pass, sizeof c->pass);
        wipe(c->next, sizeof c->next);
        c->done = true;
        c->refs = 1;
        return c;
    }
    if (pthread_create(&t, NULL, run, c)) {
        c->refs = 1;
        release(c);
        return NULL;
    }
    pthread_detach(t);
    return c;
}

bool plat_crypt_done(PlatCrypt *c, const char **code, const char **message) {
    if (!c) return false;
    pthread_mutex_lock(&c->lock);
    bool done = c->done;
    pthread_mutex_unlock(&c->lock);
    if (done && code) *code = c->code;
    if (done && message) *message = c->message;
    return done;
}

void plat_crypt_free(PlatCrypt *c) { if (c) release(c); }
