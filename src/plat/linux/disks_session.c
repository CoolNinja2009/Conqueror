/* disks_session.c: one session that changes disks (plat_disks.h, docs/notes/disks-protocol.md) through UDisks2.
 *
 * A thread reads the request lines, makes the plans and does the work. UDisks2 has no dry run and no identity check, so both are here:
 *   - A plan compares the disk with what the user saw, makes the same checks as the Windows engine (the ids of disk-manage), and keeps a copy
 *     of the disk with all its partitions.
 *   - Before each call that writes, guard() reads the disk again and compares it with that copy. A difference ends the job with "identity".
 *   - After each call, settle() waits until UDisks2 shows the change, compares all other partitions, and makes the new copy.
 * UDisks2 asks for the password itself (polkit). Clones and images need root for a copy: ConquerorAdmin does it (disks_admin.c). */
#include "disks_lx.h"

#include <dirent.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>

#include "../../json.h"
#include "../plat_pipe_client.h"
#include "../plat_proc.h"
#include "../plat_safety.h"

typedef struct Line { struct Line *next; char text[]; } Line;
typedef struct Queue { Line *first, **last; } Queue;

typedef enum Op { OP_FORMAT, OP_LABEL, OP_LETTER, OP_CREATE, OP_DELETE, OP_RESIZE, OP_SETUP, OP_CLONE, OP_BACKUP, OP_RESTORE, OP_REPAIR, OP_NONE } Op;
static const char *const op_words[] = { "format", "label", "letter", "create", "delete", "resize", "setup", "clone", "backup", "restore", "repair" };
_Static_assert(sizeof op_words / sizeof *op_words == OP_NONE, "one word for each op");

typedef enum Status { ST_OK, ST_WARN, ST_FAIL } Status;
typedef struct Check { char id[24]; Status status; char *detail, *fix; } Check;
typedef struct Step { char kind[16]; int part; uint64_t from, to, length; } Step;

/* A disk as it was when the plan was made, or after the last change of the job. */
typedef struct Kept { DiskInfo d; LxDisk x; } Kept;            /* x.parts is not used */

typedef struct Plan {
    int number;                /* 0: no plan */
    Op op;
    bool can_apply, loses_data;
    Kept disk, target;
    int part;                  /* the index in disk.d.parts, -1: the full disk or free space */
    LxPart px;                 /* that partition */
    char fs[16], label[256], style[8], file[1024];            /* fs: the word of UDisks2 ("vfat"), "" for no file system */
    char password[256];        /* format: not "": the partition gets LUKS2 with it. plan_clear wipes it */
    bool full, mount, grow, was_mounted, take_off, put_on;     /* take_off: unmount for the work. put_on: mount for the work */
    uint64_t offset, size, min, max;
    LxImage image;
    uint64_t copy_bytes;
    Check checks[40];
    int n_checks;
    Step steps[160];
    int n_steps;
} Plan;

struct PlatDiskSession {
    pthread_mutex_t lock;
    pthread_cond_t in_cond, out_cond;
    Queue in, out;
    bool closing, ended;
    int refs;
    void *owner;
    /* only the thread uses the members below */
    LxBus *bus;
    LxDisks now;
    Plan plan;
    int plans;                 /* the number of the newest plan */
    int id;                    /* the id of the request in work */
    bool stop;
    char job[200];             /* the object of the UDisks2 job in work */
    bool job_can_stop;         /* the job can stop without a half written file system */
    char want[3][200];         /* the objects that its job names */
    int step;                  /* from 1 */
    uint64_t step_total, sent_at, step_began;
    bool said_error, quiet;    /* quiet: no progress events */
    char name[160], text[600]; /* the last error of UDisks2 */
    char fail_code[16], fail_text[1000];       /* the error of the request, when said_error is set */
};
typedef PlatDiskSession S;

typedef enum End { DONE, STOPPED, FAILED } End;                /* the end of a step or a job. FAILED: the error is already sent */

#define CRYPT_HEAD (16ull * MIB)                       /* the space that the head of LUKS2 takes */

/* A request line or a plan can have the password of a new encryption. */
static void wipe(void *p, size_t n) { volatile char *v = p; while (n--) *v++ = 0; }
static void drop_line(Line *l) {
    wipe(l->text, strlen(l->text));
    free(l);
}
/* 8 characters or more, and no control character. disk_password_ok of disks.c, which this library does not have. */
static bool password_ok(const char *s) {
    int n = 0;
    for (; *s; s++) {
        if ((unsigned char)*s < 0x20 || *s == 0x7f) return false;
        n += ((unsigned char)*s & 0xc0) != 0x80;
    }
    return n >= 8;
}

/* ---- lines ---- */

static bool push(Queue *q, const char *s) {
    size_t n = strlen(s);
    Line *l = malloc(sizeof *l + n + 1);
    if (!l) return false;
    l->next = NULL;
    memcpy(l->text, s, n + 1);
    if (!q->first) q->last = &q->first;
    *q->last = l;
    q->last = &l->next;
    return true;
}
static Line *pop(Queue *q) {
    Line *l = q->first;
    if (l) q->first = l->next;
    return l;
}
static void emit(S *s, LxText *t) {
    if (t->s && !t->failed) {
        pthread_mutex_lock(&s->lock);
        push(&s->out, t->s);
        pthread_cond_signal(&s->out_cond);
        pthread_mutex_unlock(&s->lock);
    }
    free(t->s);
}
static void error_for(S *s, int id, const char *code, const char *message) {
    LxText t = { 0 };
    lx_put(&t, "{\"id\":%d,\"event\":\"error\",\"code\":\"%s\",\"message\":", id, code);
    lx_put_json(&t, message);
    lx_put(&t, "}");
    emit(s, &t);
}
/* The first error counts. It goes out when the request is complete, because it is the last event: a partition can go back to its folder first. */
static End fail(S *s, const char *code, const char *message) {
    if (!s->said_error) { snprintf(s->fail_code, sizeof s->fail_code, "%s", code); snprintf(s->fail_text, sizeof s->fail_text, "%s", message); }
    s->said_error = true;
    return FAILED;
}
static void warning(S *s, const char *message) {
    LxText t = { 0 };
    lx_put(&t, "{\"id\":%d,\"event\":\"warning\",\"message\":", s->id);
    lx_put_json(&t, message);
    lx_put(&t, "}");
    emit(s, &t);
}
static void progress(S *s, uint64_t done, uint64_t total, uint64_t rate, bool now) {
    uint64_t t0 = plat_ticks_ms();
    if (s->quiet || (!now && t0 - s->sent_at < 200)) return;
    s->sent_at = t0;
    const Step *k = &s->plan.steps[s->step ? s->step - 1 : 0];
    LxText t = { 0 };
    lx_put(&t, "{\"id\":%d,\"event\":\"progress\",\"phase\":\"%s\",\"step\":%d,\"steps\":%d,\"done\":%llu,\"total\":%llu,\"rate\":%llu}", s->id, k->kind, s->step,
           s->plan.n_steps, (unsigned long long)done, (unsigned long long)total, (unsigned long long)rate);
    emit(s, &t);
}

/* The requests that arrive during a job: only stop and close have an effect. */
static void hear(S *s) {
    for (;;) {
        pthread_mutex_lock(&s->lock);
        Line *l = pop(&s->in);
        if (s->closing) s->stop = true;
        pthread_mutex_unlock(&s->lock);
        if (!l) return;
        JsonNode *j = json_parse(l->text, strlen(l->text));
        const char *req = json_get_str(j, "req");
        int id = (int)json_get_num(j, "id", 0);
        if (req && !strcmp(req, "stop")) s->stop = true;
        else if (req && !strcmp(req, "close")) {
            pthread_mutex_lock(&s->lock);
            s->closing = true;
            pthread_mutex_unlock(&s->lock);
            s->stop = true;
        } else error_for(s, id, "busy", "A job is in work.");
        json_free(j);
        drop_line(l);
    }
}

/* ---- UDisks2 ---- */

static const char *code_of(const char *name) {
    if (strstr(name, "NotAuthorized") || strstr(name, "AccessDenied") || strstr(name, "AuthFailed") || strstr(name, "PolicyKit")) return "denied";
    if (strstr(name, "DeviceBusy") || strstr(name, "TargetBusy")) return "busy";
    if (strstr(name, "NotSupported") || strstr(name, "OptionNotPermitted") || strstr(name, "UnknownMethod")) return "unsupported";
    if (strstr(name, "NoReply") || strstr(name, "Disconnected") || strstr(name, "ServiceUnknown") || strstr(name, "UnknownObject") || strstr(name, "TimedOut")) return "io";
    return "engine";
}
static End fail_call(S *s, const char *what) {
    char b[900];
    if (s->plan.password[0] && strstr(s->text, s->plan.password)) s->text[0] = 0;
    snprintf(b, sizeof b, "%s: %.600s", what, s->text[0] ? s->text : s->name);
    return fail(s, code_of(s->name), b);
}

static void hear_signal(S *s, LxMsg *m) {
    const char *path = lx_dbus.message_get_path(m), *member = lx_dbus.message_get_member(m);
    if (!path || !member) return;
    bool added = !strcmp(member, "InterfacesAdded"), changed = !strcmp(member, "PropertiesChanged") && s->job[0] && !strcmp(path, s->job);
    if (!added && !changed) return;
    LxVal *v = lx_val_read(m);
    const LxVal *props = NULL;
    if (added && lx_at(v, 0) && !strncmp(lx_at(v, 0)->s, UD_PATH "/jobs/", sizeof UD_PATH "/jobs/" - 1)) {
        props = lx_get(lx_at(v, 1), UD_NAME ".Job");
        const LxVal *o = lx_get(props, "Objects");
        bool ours = false;
        for (const LxVal *p = o ? o->child : NULL; p; p = p->next)
            for (int i = 0; i < 3; i++) if (s->want[i][0] && !strcmp(s->want[i], p->s)) ours = true;
        if (ours && lx_num(props, "StartedByUID", (uint64_t)-1) == getuid()) snprintf(s->job, sizeof s->job, "%s", lx_at(v, 0)->s);
        else props = NULL;
    } else if (changed) props = lx_at(v, 1);
    if (lx_get(props, "Progress")) {
        double p = lx_real(props, "Progress", 0);
        if (p >= 0 && p <= 1) progress(s, (uint64_t)(p * (double)s->step_total), s->step_total, lx_num(props, "Rate", 0), false);
    }
    lx_val_free(v);
}
/* Sends a call and waits for its end, while the job gives progress and the user can stop. There is no time limit, because polkit can wait
 * for a password and a file system can need hours. NULL: s->name and s->text have the error. */
static LxVal *call(S *s, LxMsg *m) {
    uint32_t serial = 0;
    bool asked = false;
    s->job[0] = s->name[0] = s->text[0] = 0;
    if (!m || !lx_dbus.connection_send(s->bus, m, &serial)) {
        if (m) lx_dbus.message_unref(m);
        snprintf(s->name, sizeof s->name, "NoReply");
        snprintf(s->text, sizeof s->text, "The message was not sent.");
        return NULL;
    }
    lx_dbus.connection_flush(s->bus);
    lx_dbus.message_unref(m);
    for (;;) {
        bool alive = lx_dbus.connection_read_write(s->bus, 100) != 0;
        for (LxMsg *r; (r = lx_dbus.connection_pop_message(s->bus)) != NULL; lx_dbus.message_unref(r)) {
            int type = lx_dbus.message_get_type(r);
            if ((type == 2 || type == 3) && lx_dbus.message_get_reply_serial(r) == serial) {
                LxVal *v = lx_val_read(r);
                if (type == 3) {
                    const char *name = lx_dbus.message_get_error_name(r);
                    snprintf(s->name, sizeof s->name, "%s", name ? name : "Failed");
                    snprintf(s->text, sizeof s->text, "%s", lx_at(v, 0) ? lx_at(v, 0)->s : "");
                    lx_val_free(v);
                    v = NULL;
                } else if (!v) snprintf(s->name, sizeof s->name, "Failed");
                lx_dbus.message_unref(r);
                s->job[0] = 0;
                return v;
            }
            if (type == 4) hear_signal(s, r);
        }
        hear(s);
        if (s->stop && s->job_can_stop && s->job[0] && !asked) {
            LxMsg *c = lx_ud_msg(s->job, "Job", "Cancel");
            LxIter it, d;
            if (c) {
                lx_dbus.message_iter_init_append(c, &it);
                lx_dbus.message_iter_open_container(&it, 'a', "{sv}", &d);
                lx_dbus.message_iter_close_container(&it, &d);
                lx_dbus.connection_send(s->bus, c, NULL);
                lx_dbus.connection_flush(s->bus);
                lx_dbus.message_unref(c);
            }
            asked = true;
        }
        if (!alive) {
            snprintf(s->name, sizeof s->name, "Disconnected");
            snprintf(s->text, sizeof s->text, "The connection to UDisks2 ended.");
            return NULL;
        }
    }
}

/* A message whose last argument is a{sv}: open_args, the arguments, open_opts, lx_opt..., close_opts. */
typedef struct Msg { LxMsg *m; LxIter it, opt; } Msg;
static Msg msg(const char *path, const char *iface, const char *method) {
    Msg q = { .m = lx_ud_msg(path, iface, method) };
    if (q.m) lx_dbus.message_iter_init_append(q.m, &q.it);
    return q;
}
static void arg_text(Msg *q, const char *v) { if (q->m) lx_dbus.message_iter_append_basic(&q->it, 's', &v); }
static void arg_size(Msg *q, uint64_t v) { if (q->m) lx_dbus.message_iter_append_basic(&q->it, 't', &v); }
static void opts(Msg *q) { if (q->m) lx_dbus.message_iter_open_container(&q->it, 'a', "{sv}", &q->opt); }
static void opts_end(Msg *q) { if (q->m) lx_dbus.message_iter_close_container(&q->it, &q->opt); }
static void opt_text(Msg *q, const char *key, const char *v) { if (q->m) lx_opt(&q->opt, key, 's', &v); }
static void opt_bool(Msg *q, const char *key, bool v) { unsigned b = v; if (q->m) lx_opt(&q->opt, key, 'b', &b); }

static LxVal *plain_call(S *s, const char *path, const char *iface, const char *method) {
    Msg q = msg(path, iface, method);
    opts(&q);
    opts_end(&q);
    return call(s, q.m);
}
/* CanFormat, CanResize, CanCheck, CanRepair. The answer is a struct; free it. NULL: not supported. */
static LxVal *can(S *s, const char *method, const char *fs) {
    Msg q = msg(UD_PATH "/Manager", "Manager", method);
    arg_text(&q, fs);
    return call(s, q.m);
}
static bool can_yes(S *s, const char *method, const char *fs) {
    LxVal *v = can(s, method, fs);
    const LxVal *a = lx_at(lx_at(v, 0), 0);
    bool yes = a && a->u;
    lx_val_free(v);
    return yes;
}

/* ---- the disk of the plan and the disk of now ---- */

static bool refresh(S *s) {
    uint32_t err;
    lx_disks_free(&s->now);
    return lx_disks_read(s->bus, &s->now, false, &err);
}
static int find_path(const S *s, const char *path) {
    for (int i = 0; s->now.list && i < s->now.list->count; i++) if (!strcmp(s->now.list->disks[i].path, path)) return i;
    return -1;
}
static bool keep_disk(Kept *k, const DiskInfo *d, const LxDisk *x) {
    lx_disk_clear(&k->d);
    k->x = *x;
    k->x.parts = NULL;
    return lx_disk_copy(&k->d, d);
}
/* The same device: also its object, its number and the number that the kernel gives to each disk that arrives. */
static bool same_device(const Kept *k, const DiskInfo *d, const LxDisk *x, char *why, size_t cap) {
    if (strcmp(k->x.obj, x->obj) || k->x.dev != x->dev || k->x.seq != x->seq) {
        snprintf(why, cap, "The disk was removed or replaced after the plan.");
        return false;
    }
    return lx_disk_same_head(&k->d, d, why, cap);
}
static int part_at(const DiskInfo *d, uint64_t start) {
    for (int i = 0; i < d->n_parts; i++) if (d->parts[i].start == start) return i;
    return -1;
}
/* The disk of now, when it is still the disk of k. Else -1, and the error is sent. */
static int guard_disk(S *s, const Kept *k) {
    char why[200];
    if (!refresh(s)) { fail(s, "io", "UDisks2 does not answer."); return -1; }
    int i = find_path(s, k->d.path);
    if (i < 0) { fail(s, "identity", "The disk is not there."); return -1; }
    const DiskInfo *d = &s->now.list->disks[i];
    if (!same_device(k, d, &s->now.x[i], why, sizeof why) || !lx_disk_same(&k->d, d, why, sizeof why)) { fail(s, "identity", why); return -1; }
    if (d->system && !k->d.system) { fail(s, "locked", "The running system started to use this disk."); return -1; }
    return i;
}
/* Before each call that writes. *part gets the index of the partition of the plan, which must have the same file system as in the plan. */
static int guard(S *s, int *part) {
    Plan *p = &s->plan;
    int i = guard_disk(s, &p->disk);
    if (i < 0 || !part) return i;
    int k = part_at(&s->now.list->disks[i], p->disk.d.parts[p->part].start);
    if (k < 0) { fail(s, "identity", "The partition is not there."); return -1; }
    const LxPart *x = &s->now.x[i].parts[k];
    if (strcmp(x->obj, p->px.obj) || x->dev != p->px.dev || strcmp(x->uuid, p->px.uuid) || strcmp(x->id, p->px.id)) {
        fail(s, "identity", "The partition has another file system than in the plan.");
        return -1;
    }
    *part = k;
    return i;
}

/* Waits until seen() finds the change, with all other partitions as before. "Other": all but those that start in from..to. The disk of now
 * becomes the disk of the plan. */
typedef bool (*Seen)(const DiskInfo *d, const LxDisk *x, int part, const Plan *p);
static End settle(S *s, Kept *k, uint64_t from, uint64_t to, bool new_table, Seen seen, const char *what) {
    char why[300] = "";
    for (uint64_t until = plat_ticks_ms() + 20000; ; plat_sleep(100)) {
        if (!refresh(s)) return fail(s, "io", "UDisks2 does not answer.");
        int i = find_path(s, k->d.path);
        if (i < 0) snprintf(why, sizeof why, "The disk went away after this step: %s.", what);
        else {
            const DiskInfo *d = &s->now.list->disks[i];
            const LxDisk *x = &s->now.x[i];
            bool same = !strcmp(k->x.obj, x->obj) && k->x.dev == x->dev && k->d.size == d->size && !strcmp(k->d.serial, d->serial)
                     && (new_table || (k->x.seq == x->seq && k->d.style == d->style && !strcmp(k->d.guid, d->guid)));
            if (!same) snprintf(why, sizeof why, "The disk is another one after this step: %s.", what);
            int a = 0, b = 0;
            while (same && !new_table) {
                while (a < k->d.n_parts && k->d.parts[a].start >= from && k->d.parts[a].start < to) a++;
                while (b < d->n_parts && d->parts[b].start >= from && d->parts[b].start < to) b++;
                if (a >= k->d.n_parts || b >= d->n_parts) break;
                if (k->d.parts[a].start != d->parts[b].start || k->d.parts[a].length != d->parts[b].length || strcmp(k->d.parts[a].guid, d->parts[b].guid)) break;
                a++;
                b++;
            }
            if (same && !new_table && (a < k->d.n_parts || b < d->n_parts)) {
                same = false;
                snprintf(why, sizeof why, "Another partition changed during this step: %s.", what);
            }
            if (same) {
                int part = part_at(d, from);
                /* udev reads a new partition in steps. Its GUID and its type must be there before they go into the plan */
                bool all = true;
                for (int n = 0; d->style == DISK_GPT && n < d->n_parts; n++) all = all && d->parts[n].guid[0] && d->parts[n].type[0];
                if (all && seen(d, x, part, &s->plan)) return keep_disk(k, d, x) ? DONE : fail(s, "engine", "There is not sufficient memory.");
                snprintf(why, sizeof why, "UDisks2 does not show the result of this step: %s.", what);
            }
        }
        if (plat_ticks_ms() > until) return fail(s, "engine", why);
    }
}

/* ---- a plan ---- */

static void plan_clear(Plan *p) {
    lx_disk_clear(&p->disk.d);
    lx_disk_clear(&p->target.d);
    for (int i = 0; i < p->n_checks; i++) { free(p->checks[i].detail); free(p->checks[i].fix); }
    memset(p, 0, sizeof *p);
    p->part = -1;
}
static void check(Plan *p, const char *id, Status st, const char *detail, const char *fix) {
    if (p->n_checks >= (int)(sizeof p->checks / sizeof *p->checks)) { p->checks[0].status = ST_FAIL; return; }
    Check *c = &p->checks[p->n_checks++];
    snprintf(c->id, sizeof c->id, "%s", id);
    c->status = st;
    c->detail = strdup(detail);
    c->fix = strdup(fix ? fix : "");
}
static bool failed(const Plan *p) {
    for (int i = 0; i < p->n_checks; i++) if (p->checks[i].status == ST_FAIL) return true;
    return false;
}
static void step(Plan *p, const char *kind, int part, uint64_t from, uint64_t to, uint64_t length) {
    if (p->n_steps >= (int)(sizeof p->steps / sizeof *p->steps)) { check(p, "engine", ST_FAIL, "The plan has too many steps.", NULL); return; }
    Step *k = &p->steps[p->n_steps++];
    *k = (Step){ .part = part, .from = from, .to = to, .length = length };
    snprintf(k->kind, sizeof k->kind, "%s", kind);
}

static const char *style_word(DiskStyle s) { return s == DISK_GPT ? "gpt" : s == DISK_MBR ? "mbr" : s == DISK_BLANK ? "blank" : "other"; }
static bool number(const JsonNode *o, const char *key, uint64_t *out) {
    const JsonNode *n = json_get(o, key);
    double v = json_num(n, -1);
    if (!n || v < 0 || v > 9007199254740992.0 || v != floor(v)) return false;
    *out = (uint64_t)v;
    return true;
}
/* The disk of a request in the list of now. NULL: the reason is in why. */
static const DiskInfo *asked_disk(S *s, const JsonNode *j, int *index, char *why, size_t cap) {
    const char *path = json_get_str(j, "path"), *serial = json_get_str(j, "serial"), *guid = json_get_str(j, "guid"), *style = json_get_str(j, "style"), *model = json_get_str(j, "model");
    uint64_t size;
    if (!path || !number(j, "size", &size) || !json_get(j, "serial")) { snprintf(why, cap, "The request does not name the disk."); return NULL; }
    int i = find_path(s, path);
    const DiskInfo *d = i < 0 ? NULL : &s->now.list->disks[i];
    const char *what = !d ? "it is not there" : strcmp(d->serial, serial ? serial : "") ? "its serial number is different" : d->size != size ? "its size is different"
                     : strcasecmp(d->guid, guid ? guid : "") ? "its GUID is different" : model && strcmp(model, d->model) ? "its model is different" : style && strcasecmp(style, style_word(d->style)) ? "its partition table is different" : NULL;
    if (what) { snprintf(why, cap, "The disk is not the disk of the request: %s.", what); return NULL; }
    *index = i;
    return d;
}

static bool linux_fs(const char *fs) { return !strncmp(fs, "ext", 3) || !strcmp(fs, "btrfs") || !strcmp(fs, "xfs") || !strcmp(fs, "f2fs"); }
/* The word of a request ("NTFS", "fat32") as UDisks2 names it. NULL: not known. */
static const char *fs_id(const char *word) {
    static const char *const N[][2] = { { "ntfs", "ntfs" }, { "exfat", "exfat" }, { "fat32", "vfat" }, { "vfat", "vfat" }, { "fat", "vfat" }, { "ext4", "ext4" }, { "btrfs", "btrfs" },
                                        { "xfs", "xfs" }, { "f2fs", "f2fs" }, { "swap", "swap" }, { "none", "" } };
    for (size_t i = 0; i < sizeof N / sizeof *N; i++) if (!strcasecmp(word, N[i][0])) return N[i][1];
    return NULL;
}
static int units16(const char *s) {
    int n = 0;
    for (; *s; s++) if (((unsigned char)*s & 0xc0) != 0x80) n += (unsigned char)*s >= 0xf0 ? 2 : 1;
    return n;
}
static void check_label(Plan *p, const char *fs, const char *label) {
    int bytes = (int)strlen(label), most, have = bytes;
    bool bad = false;
    for (const char *c = label; *c; c++) bad = bad || (unsigned char)*c < 0x20 || *c == 0x7f;
    if (!strcmp(fs, "vfat")) {
        most = 11;
        for (const char *c = label; *c; c++) bad = bad || (unsigned char)*c >= 0x80 || strchr("*?.,;:/\\|+=<>[]\"", *c);
    } else if (!strcmp(fs, "ntfs")) { most = 128; have = units16(label); }
    else if (!strcmp(fs, "exfat")) { most = 11; have = units16(label); }
    else if (!strcmp(fs, "btrfs")) { most = 255; bad = bad || strchr(label, '/') || strchr(label, '\\'); }
    else if (!strcmp(fs, "xfs")) { most = 12; bad = bad || strchr(label, ' '); }
    else if (!strcmp(fs, "f2fs")) most = 255;
    else if (!strcmp(fs, "swap")) most = 15;
    else most = 16;                                                             /* ext */
    char b[160];
    snprintf(b, sizeof b, "This file system permits a label of %d characters.", most);
    if (have > most) check(p, "label", ST_FAIL, b, "Use a shorter label.");
    else if (bad) check(p, "label", ST_FAIL, "The label has a character that this file system does not permit.", "Remove the special characters.");
}
/* A file system on this number of bytes. */
static void check_fits(Plan *p, const char *fs, uint64_t size) {
    static const struct { const char *fs; uint64_t min, max; } R[] = {
        { "vfat", 33ull * MIB, 2048ull * GIB }, { "ntfs", 8ull * MIB, 256ull * 1024 * GIB }, { "exfat", 8ull * MIB, 131072ull * GIB }, { "ext4", 8ull * MIB, 1048576ull * GIB },
        { "btrfs", 128ull * MIB, 16777216ull * GIB }, { "xfs", 300ull * MIB, 8388608ull * GIB }, { "f2fs", 100ull * MIB, 16384ull * GIB }, { "swap", MIB, 16384ull * GIB } };
    for (size_t i = 0; i < sizeof R / sizeof *R; i++)
        if (!strcmp(fs, R[i].fs)) {
            if (size < R[i].min) check(p, "size", ST_FAIL, "The partition is too small for this file system.", "Use a larger partition or another file system.");
            else if (size > R[i].max) check(p, "size", ST_FAIL, "The partition is too large for this file system.", "Use another file system.");
            else return;
        }
}
static void check_format(S *s, Plan *p, uint64_t size) {
    if (!p->fs[0]) return;
    LxVal *v = can(s, "CanFormat", p->fs);
    const LxVal *a = lx_at(v, 0);
    char b[200];
    if (!v) check(p, "fs", ST_FAIL, "UDisks2 on this PC cannot make this file system.", "Use another file system.");
    else if (!lx_at(a, 0) || !lx_at(a, 0)->u) {
        snprintf(b, sizeof b, "The program %.100s is missing.", lx_at(a, 1) ? lx_at(a, 1)->s : "for this file system");
        check(p, "tool", ST_FAIL, b, "Install the package with this program.");
    } else check(p, "fs", ST_OK, "This PC can make the file system.", NULL);
    lx_val_free(v);
    check_label(p, p->fs, p->label);
    check_fits(p, p->fs, size);
}

/* The rules for the full disk. loses: the op destroys data. */
static void check_disk(Plan *p, const DiskInfo *d, const LxDisk *x, bool loses, bool setup, bool reads) {
    if (d->error || !d->size) check(p, "read", ST_FAIL, "The disk cannot be read.", NULL);
    if (d->read_only && !reads) check(p, "readonly", ST_FAIL, "The disk is read-only.", "Move the write switch of the card or the stick, or use another disk.");
    if (loses && !setup && !d->serial[0] && !d->guid[0])
        check(p, "identity", ST_FAIL, "The disk has no serial number and no GUID, so Conqueror cannot be sure that it is the same disk.", "Set up the disk first.");
    if (x->why[0] && !reads) check(p, "raid", ST_FAIL, x->why, "Use the program of that storage.");
}
static bool has_items(const char *dir) {
    DIR *d = opendir(dir);
    bool any = false;
    for (struct dirent *e; d && !any && (e = readdir(d)) != NULL; ) any = e->d_name[0] != '.';
    if (d) closedir(d);
    return any;
}
/* The rules for one partition. destroys: format, delete, restore. */
static void check_part(Plan *p, const DiskInfo *d, const DiskPartInfo *q, const LxPart *x, bool destroys) {
    if (d->system) {
        if (q && q->system && q->kind == DISK_PART_EFI) check(p, "boot_esp", ST_FAIL, "The running system starts from this partition.", NULL);
        else check(p, "windows", ST_FAIL, q && q->system ? "The running system uses this partition." : "The running system is on this disk.", "Start another system, for example from a USB stick.");
    }
    if (!q) return;
    if (q->kind == DISK_PART_MOVING) check(p, "moving", ST_FAIL, "A move of this partition did not finish.", "Finish the move on Windows first.");
    if (destroys && q->kind == DISK_PART_EFI && !q->system) check(p, "esp", ST_FAIL, "This is an EFI partition. Another system can start from it.", NULL);
    if (destroys && q->kind == DISK_PART_MSR) check(p, "msr", ST_FAIL, "Windows reserves this partition.", NULL);
    if (destroys && q->kind == DISK_PART_RECOVERY) check(p, "recovery", ST_FAIL, "This is a recovery partition.", NULL);
    if (x->why[0]) check(p, "raid", ST_FAIL, x->why, "Use the program of that storage.");
    if (q->locked) check(p, "bitlocker", ST_FAIL, "The partition is encrypted and locked.", "Unlock it first.");
    else if (q->encrypted && destroys) check(p, "bitlocker", ST_WARN, "The partition is encrypted. It is locked first, and all its data goes away.", NULL);
    /* something that UDisks2 does not know, for example a device mapper of another program */
    char dir[PATH_MAX], hold[PATH_MAX + 16];
    if (!q->encrypted && lx_sys_dir(x->dev, dir, sizeof dir)) {
        snprintf(hold, sizeof hold, "%s/holders", dir);
        if (has_items(hold)) check(p, "volume", ST_FAIL, "Another device of the system uses this partition.", NULL);
    }
    if (x->fstab && destroys) check(p, "fstab", ST_WARN, "/etc/fstab or /etc/crypttab has a line for this partition. The line is removed too.", NULL);
    if (destroys && q->mount[0]) check(p, "volume", ST_OK, "The partition is unmounted first.", NULL);
}

/* The end of the free space that starts at pos: the next partition, the end of the disk or of the extended partition. */
static uint64_t gap_end(const DiskInfo *d, const LxDisk *x, uint64_t pos, bool logical) {
    uint64_t end = d->usable_end;
    if (x->ext_end && logical && x->ext_end < end) end = x->ext_end;
    if (x->ext_end && !logical && x->ext_start >= pos && x->ext_start < end) end = x->ext_start;
    for (int i = 0; i < d->n_parts; i++) if (d->parts[i].start >= pos && d->parts[i].start < end) end = d->parts[i].start;
    return end;
}
static void check_table(Plan *p, const DiskInfo *d, const LxDisk *x) {
    if (x->whole) check(p, "part", ST_FAIL, "The disk has a file system but no partition table.", "Set up the disk first.");
    else if (d->style != DISK_GPT && d->style != DISK_MBR) check(p, "part", ST_FAIL, "The disk has no partition table that Conqueror can change.", "Set up the disk first.");
}
/* A new partition at p->offset with p->size bytes: the place, the number of partitions and the largest size of a table. */
static void check_place(Plan *p, const DiskInfo *d, const LxDisk *x) {
    uint64_t end = p->offset + p->size;
    bool logical = x->ext_end && p->offset >= x->ext_start && p->offset < x->ext_end, taken = false;
    if (p->size < MIB) check(p, "size", ST_FAIL, "The size must be 1 MB or more.", NULL);
    for (int i = 0; i < d->n_parts; i++) if (d->parts[i].start < end && d->parts[i].start + d->parts[i].length > p->offset) taken = true;
    if (taken || end < p->offset || p->offset < (d->usable_start < MIB ? d->usable_start : MIB) || end > gap_end(d, x, p->offset, logical))
        check(p, "fit", ST_FAIL, "The free space at this place is too small.", "Use a smaller size.");
    else check(p, "fit", ST_OK, "The free space is sufficient.", NULL);
    int primaries = x->ext_end ? 1 : 0;
    for (int i = 0; i < d->n_parts; i++) primaries += !d->parts[i].logical;
    if (d->style == DISK_MBR && !logical && primaries >= 4) check(p, "slot", ST_FAIL, "An MBR disk can have four partitions, and it has them.", "Delete a partition first.");
    if (d->style == DISK_GPT && d->n_parts >= 128) check(p, "slot", ST_FAIL, "The disk has 128 partitions.", "Delete a partition first.");
}

static bool runs(const char *program) { char b[PATH_MAX]; return lx_tool(program, b, sizeof b); }
static bool admin_path(wchar_t *exe, int cap) {
    int n = plat_exe_path(exe, cap - 24);
    wchar_t *slash = n ? wcsrchr(exe, L'/') : NULL;
    if (!slash) return false;
    wcscpy(slash + 1, L"ConquerorAdmin");
    return plat_attrs(exe) != PLAT_ATTR_INVALID;
}
static void check_copy_tools(Plan *p, const char *program) {
    char b[160];
    wchar_t exe[PATH_MAX];
    bool there = runs(program);
    snprintf(b, sizeof b, "The program %s is missing.", program);
    if (!there) check(p, "tool", ST_FAIL, b, "Install the package partclone.");
    if (geteuid() && !runs("pkexec")) check(p, "tool", ST_FAIL, "The program pkexec is missing.", "Install the package polkit.");
    if (!admin_path(exe, PATH_MAX)) check(p, "tool", ST_FAIL, "ConquerorAdmin is missing.", "Install Conqueror again.");
}

static void plan_format(S *s, Plan *p, const DiskPartInfo *q) {
    check_format(s, p, p->password[0] && q->length > CRYPT_HEAD ? q->length - CRYPT_HEAD : q->length);
    if (p->password[0]) check(p, "encrypt", ST_WARN, "The drive gets encryption. A lost password cannot be replaced, so nobody can open the drive again.", NULL);
    p->loses_data = true;
    if (p->was_mounted) step(p, "unmount", q->number, 0, 0, 0);
    step(p, "format", q->number, 0, 0, q->length);
    p->put_on = p->was_mounted && p->fs[0] && strcmp(p->fs, "swap");
    if (p->put_on) step(p, "mount", q->number, 0, 0, 0);
}
static void plan_label(Plan *p, const DiskPartInfo *q, const LxPart *x) {
    if (!x->has_fs || !x->id[0]) check(p, "fs", ST_FAIL, "The partition has no file system with a label.", "Format the partition first.");
    else check_label(p, x->id, p->label);
    /* these programs refuse a mounted file system */
    p->take_off = p->was_mounted && strncmp(x->id, "ext", 3) && strcmp(x->id, "btrfs");
    if (p->take_off && q->system) check(p, "volume", ST_FAIL, "The running system uses this partition, and its file system permits a new label only when it is unmounted.", NULL);
    if (x->fstab) check(p, "fstab", ST_WARN, "/etc/fstab has a line for this partition. When that line uses the label, change it too.", NULL);
    if (p->take_off) step(p, "unmount", q->number, 0, 0, 0);
    step(p, "label", q->number, 0, 0, 0);
    if (p->take_off) step(p, "mount", q->number, 0, 0, 0);
}
/* ntfsresize sets this mark, and ntfs3 does not mount a volume that has it. Conqueror does not remove the mark, because it protects the files. */
#define NTFS_FIRST "Windows must examine this partition first. Start Windows one time."
#define NTFS_NOTE "Windows examines this partition at its next start. Linux possibly cannot mount it before that."
static void plan_resize(S *s, Plan *p, const DiskInfo *d, const LxDisk *dx, const DiskPartInfo *q, const LxPart *x, bool range_only) {
    check_table(p, d, dx);
    if (q->encrypted && !q->locked) check(p, "bitlocker", ST_FAIL, "Conqueror cannot change the size of an encrypted partition.", NULL);
    if (q->kind == DISK_PART_EFI || q->kind == DISK_PART_MSR) check(p, "part", ST_FAIL, "This type of partition keeps its size.", NULL);
    LxVal *v = x->has_fs && x->id[0] ? can(s, "CanResize", x->id) : NULL;
    const LxVal *a = lx_at(v, 0);
    uint64_t mode = lx_at(a, 1) ? lx_at(a, 1)->u : 0;
    char b[200];
    if (!v) check(p, "fs", ST_FAIL, "UDisks2 cannot change the size of this file system.", NULL);
    else if (!lx_at(a, 0) || !lx_at(a, 0)->u) {
        snprintf(b, sizeof b, "The program %.100s is missing.", lx_at(a, 2) ? lx_at(a, 2)->s : "for this file system");
        check(p, "tool", ST_FAIL, b, "Install the package with this program.");
    }
    lx_val_free(v);
    enum { OFF_SHRINK = 2, OFF_GROW = 4, ON_SHRINK = 8, ON_GROW = 16 };
    uint64_t end = gap_end(d, dx, q->start + q->length, q->logical);
    p->min = p->max = q->length;
    if (mode & (OFF_GROW | ON_GROW)) {
        uint64_t most = end > q->start ? (end - q->start) / MIB * MIB : 0;
        if (most > p->max) p->max = most;
    }
    if (mode & (OFF_SHRINK | ON_SHRINK)) {
        p->min = 0;
        if (q->has_space) {
            p->min = (q->used + q->used / 10 + 32ull * MIB + MIB - 1) / MIB * MIB;
            if (p->min > q->length) p->min = q->length;
        }
    }
    if (range_only) return;
    bool shrink = p->size < q->length, only_fs = p->size == q->length && x->fs_size && x->fs_size + 2ull * MIB <= q->length;
    if (p->size % MIB && p->size != q->length) check(p, "size", ST_FAIL, "The size must be a whole number of MB.", NULL);
    else if (p->size == q->length && !only_fs) check(p, "size", ST_FAIL, "The partition has this size already.", NULL);
    if (p->size > p->max) check(p, "room", ST_FAIL, "The free space after the partition is too small.", "Use a smaller size.");
    if (shrink && p->min && p->size < p->min) check(p, "shrink", ST_FAIL, "The files need more space than this.", "Use a larger size.");
    if (shrink && !p->min) check(p, "shrink", ST_WARN, "The space that the files need is not known. When it is too much, the partition keeps its size.", "Mount the partition to see it.");
    uint64_t on = shrink ? ON_SHRINK : ON_GROW, off = shrink ? OFF_SHRINK : OFF_GROW;
    p->take_off = p->was_mounted && !(mode & on) && (mode & off);
    p->put_on = !p->was_mounted && !(mode & off) && (mode & on);
    if (v && !(mode & (on | off))) check(p, "fs", ST_FAIL, shrink ? "This file system cannot become smaller." : "This file system cannot become larger.", NULL);
    if (!strcmp(x->id, "ntfs")) check(p, "chkdsk", ST_WARN, NTFS_NOTE, NULL);
    if (p->take_off) step(p, "unmount", q->number, 0, 0, 0);
    if (p->put_on) step(p, "mount", q->number, 0, 0, 0);
    if (shrink) {
        step(p, "resize_fs", q->number, q->length, p->size, 0);
        step(p, "resize", q->number, q->length, p->size, 0);
    } else {
        if (!only_fs) step(p, "resize", q->number, q->length, p->size, 0);
        step(p, "resize_fs", q->number, q->length, p->size, 0);
    }
    if (p->put_on) step(p, "unmount", q->number, 0, 0, 0);
    if (p->take_off) step(p, "mount", q->number, 0, 0, 0);
}
/* All partitions of a disk that goes away as one: setup, and the target of a clone. */
/* UDisks2 starts e2fsck, fsck.fat, fsck.exfat or xfs_repair. ntfsfix only removes the mark for Windows, and `btrfs check --repair` can make
 * the damage larger, so these two have no repair here. */
static bool repairs(const char *fs) { return !strncmp(fs, "ext", 3) || !strcmp(fs, "vfat") || !strcmp(fs, "exfat") || !strcmp(fs, "xfs"); }
static void plan_repair(S *s, Plan *p, const DiskPartInfo *q, const LxPart *x) {
    LxVal *v = NULL;
    char b[200];
    if (!x->has_fs || !repairs(x->id))
        check(p, "fs", ST_FAIL, !strcmp(x->id, "ntfs") ? "Only Windows can repair this file system." : "Conqueror cannot repair this file system on Linux.", NULL);
    else if (!(v = can(s, "CanRepair", x->id))) check(p, "fs", ST_FAIL, "UDisks2 on this PC cannot repair this file system.", NULL);
    else if (!lx_at(lx_at(v, 0), 0) || !lx_at(lx_at(v, 0), 0)->u) {
        snprintf(b, sizeof b, "The program %.100s is missing.", lx_at(lx_at(v, 0), 1) ? lx_at(lx_at(v, 0), 1)->s : "for this file system");
        check(p, "tool", ST_FAIL, b, "Install the package with this program.");
    } else check(p, "fs", ST_OK, "This PC can repair the file system.", NULL);
    lx_val_free(v);
    p->take_off = p->was_mounted;
    if (p->take_off) step(p, "unmount", q->number, 0, 0, 0);
    step(p, "repair", q->number, 0, 0, q->length);
    if (p->take_off) step(p, "mount", q->number, 0, 0, 0);
}
static void check_wipe(Plan *p, const DiskInfo *d, const LxDisk *x) {
    if (d->system) check(p, "windows", ST_FAIL, "The running system is on this disk.", NULL);
    for (int i = 0; i < d->n_parts; i++) {
        if (d->parts[i].kind == DISK_PART_MOVING) check(p, "moving", ST_FAIL, "A move of a partition did not finish.", "Finish the move on Windows first.");
        if (x->parts[i].why[0] && !x->why[0]) check(p, "raid", ST_FAIL, x->parts[i].why, "Use the program of that storage.");
        if (d->parts[i].locked) check(p, "bitlocker", ST_FAIL, "A partition is encrypted and locked.", "Unlock it first.");
        if (x->parts[i].fstab) check(p, "fstab", ST_WARN, "/etc/fstab or /etc/crypttab has a line for a partition of this disk.", "Remove that line, because the next start can wait for the partition.");
    }
}
static void plan_setup(S *s, Plan *p, const DiskInfo *d, const LxDisk *x) {
    uint64_t end = d->size > 2ull * MIB ? (d->size - 33ull * d->sector) / MIB * MIB : 0;
    check_wipe(p, d, x);
    p->loses_data = d->style != DISK_BLANK;
    if (!strcmp(p->style, "mbr") && d->size > 0xffffffffull * d->sector) check(p, "style", ST_FAIL, "An MBR disk can use only 2 TB.", "Use GPT.");
    p->offset = MIB;
    p->size = end > MIB ? end - MIB : 0;
    check_format(s, p, p->size);
    if (p->size < MIB) check(p, "size", ST_FAIL, "The disk is too small.", NULL);
    for (int i = 0; i < d->n_parts; i++) if (d->parts[i].mount[0]) step(p, "unmount", d->parts[i].number, 0, 0, 0);
    step(p, "table", 0, 0, 0, d->size);
    step(p, "create", 1, 0, p->offset, p->size);
}
static void plan_restore(S *s, Plan *p, const DiskInfo *d, const LxDisk *dx, const DiskPartInfo *q) {
    int fd = open(p->file, O_RDONLY | O_CLOEXEC);
    bool ok = fd >= 0 && lx_image_head(fd, &p->image);
    if (fd >= 0) close(fd);
    if (!ok) { check(p, "image", ST_FAIL, "The file is not an image that Conqueror can read.", NULL); return; }
    check_copy_tools(p, "partclone.restore");
    if (!strcasecmp(p->image.fs, "BTRFS")) {
        /* the kernel cannot keep two btrfs with the same UUID apart, and a write to one can damage the other */
        for (int i = 0; i < s->now.list->count; i++)
            for (int k = 0; k < s->now.list->disks[i].n_parts; k++)
                if (!strcmp(s->now.x[i].parts[k].id, "btrfs") && !(q && &s->now.list->disks[i].parts[k] == q)) {
                    check(p, "guid", ST_FAIL, "The image has btrfs, and another btrfs is on this PC. Linux cannot keep two copies apart.", "Remove the other disk first.");
                    i = s->now.list->count - 1;
                    break;
                }
    } else check(p, "guid", ST_WARN, "The restored file system has the same ID as the original. Do not mount both at the same time.", NULL);
    p->copy_bytes = p->image.used_blocks * p->image.block;
    p->loses_data = q != NULL;
    if (q) {
        if (q->length < p->image.device_size) check(p, "size", ST_FAIL, "The partition is smaller than the one in the image.", "Use a larger partition.");
        else check(p, "size", ST_OK, "The image fits.", NULL);
    } else {
        p->size = (p->image.device_size + MIB - 1) / MIB * MIB;
        check_table(p, d, dx);
        check_place(p, d, dx);
    }
    step(p, "verify", q ? q->number : 0, 0, 0, p->copy_bytes);
    if (p->was_mounted) step(p, "unmount", q->number, 0, 0, 0);
    if (!q) step(p, "create", 0, 0, p->offset, p->size);
    step(p, "restore", q ? q->number : 0, 0, 0, p->copy_bytes);
}
static void plan_backup(Plan *p, const DiskPartInfo *q, const LxPart *x) {
    char dir[sizeof p->file + 2], b[200];
    struct stat st;
    struct statvfs v;
    const char *tool = lx_partclone_for(q->locked ? "" : x->id, true);
    if (q->encrypted && !q->locked) check(p, "bitlocker", ST_FAIL, "The partition is encrypted and open.", "Lock it first. The image is then encrypted too.");
    if (q->locked) check(p, "bitlocker", ST_WARN, "The partition is encrypted. The image has all its blocks, and it is encrypted too.", NULL);
    if (x->why[0]) check(p, "raid", ST_FAIL, x->why, NULL);
    if (q->system) check(p, "windows", ST_FAIL, "The running system uses this partition. Linux cannot copy it at the same time.", "Start another system, for example from a USB stick.");
    if (q->kind == DISK_PART_MOVING) check(p, "moving", ST_FAIL, "A move of this partition did not finish.", "Finish the move on Windows first.");
    check_copy_tools(p, tool);
    p->copy_bytes = q->has_space ? q->used : q->length;
    if (!strcmp(tool, "partclone.imager")) {
        p->copy_bytes = q->length;
        check(p, "fs", ST_WARN, "The file system is not known, so the image has all blocks.", NULL);
    }
    snprintf(dir, sizeof dir, "%s", p->file);
    char *slash = strrchr(dir, '/');
    if (slash) slash[slash == dir] = 0;
    if (stat(dir, &st) || !S_ISDIR(st.st_mode) || statvfs(dir, &v)) check(p, "dest_space", ST_FAIL, "The folder of the image is not there.", "Choose another folder.");
    else {
        const DiskPartInfo *on = NULL;
        size_t n = strlen(q->mount);
        if (st.st_dev == x->fs_dev || (n && !strncmp(dir, q->mount, n) && (!dir[n] || dir[n] == '/' || n == 1))) on = q;
        if (on) check(p, "out_on_source", ST_FAIL, "The image would be on the partition that it copies.", "Choose a folder on another disk.");
        uint64_t room = (uint64_t)v.f_bavail * v.f_frsize;
        snprintf(b, sizeof b, "The image needs up to %llu MB, and the disk has %llu MB.", (unsigned long long)(p->copy_bytes / MIB + 1), (unsigned long long)(room / MIB));
        if (room < p->copy_bytes) check(p, "dest_space", q->has_space ? ST_FAIL : ST_WARN, b, "Use another disk.");
        else check(p, "dest_space", ST_OK, b, NULL);
    }
    if (lstat(p->file, &st) == 0) check(p, "image", S_ISREG(st.st_mode) ? ST_WARN : ST_FAIL, "A file with this name is there. The new image takes its place.", NULL);
    if (p->was_mounted) step(p, "unmount", q->number, 0, 0, 0);
    step(p, "copy", q->number, 0, 0, p->copy_bytes);
    if (p->was_mounted) step(p, "mount", q->number, 0, 0, 0);
    step(p, "verify", q->number, 0, 0, p->copy_bytes);
}
static void plan_clone(Plan *p, const DiskInfo *d, const LxDisk *x, const DiskInfo *to, const LxDisk *tx) {
    p->loses_data = true;
    if (!strcmp(d->path, to->path)) { check(p, "same_disk", ST_FAIL, "The source and the target are the same disk.", "Choose another disk."); return; }
    check_disk(p, to, tx, true, true, false);
    if (!to->serial[0] && !to->guid[0]) check(p, "identity", ST_FAIL, "The target has no serial number and no GUID.", "Set up the target first.");
    check_wipe(p, to, tx);
    check_table(p, d, x);
    if (d->sector != to->sector) check(p, "sector_size", ST_FAIL, "The disks have different sector sizes.", "Use a disk with the same sector size.");
    uint64_t last = 0;
    for (int i = 0; i < to->n_parts; i++) if (to->parts[i].mount[0]) step(p, "unmount", to->parts[i].number, 0, 0, 0);
    for (int i = 0; i < d->n_parts; i++) if (d->parts[i].mount[0] && !d->parts[i].system) step(p, "unmount", d->parts[i].number, 0, 0, 0);
    step(p, "table", 0, 0, 0, d->size);
    check_copy_tools(p, "partclone.dd");
    if (!runs("sfdisk")) check(p, "tool", ST_FAIL, "The program sfdisk is missing.", "Install the package util-linux or fdisk.");
    if (x->ext_end > last) last = x->ext_end;
    bool sys = false, btrfs = false, open_luks = false;
    for (int i = 0; i < d->n_parts; i++) {
        const DiskPartInfo *q = &d->parts[i];
        const LxPart *y = &x->parts[i];
        if (q->start + q->length > last) last = q->start + q->length;
        sys = sys || q->system;
        btrfs = btrfs || !strcmp(y->id, "btrfs");
        open_luks = open_luks || (q->encrypted && !q->locked);
        if (y->why[0]) check(p, "raid", ST_FAIL, y->why, "Use the program of that storage.");
        if (q->kind == DISK_PART_MOVING) check(p, "moving", ST_FAIL, "A move of a partition did not finish.", "Finish the move on Windows first.");
        uint64_t n = q->has_space ? q->used : q->length;
        p->copy_bytes += n;
        step(p, "copy", q->number, 0, 0, n);
    }
    if (sys || d->system) check(p, "windows", ST_FAIL, "The running system uses this disk. Linux cannot copy it at the same time.", "Start another system, for example from a USB stick.");
    if (open_luks) check(p, "bitlocker", ST_FAIL, "An encrypted partition is open.", "Lock it first.");
    if (btrfs) check(p, "guid", ST_FAIL, "The disk has btrfs. Linux cannot keep two copies of a btrfs apart, and a write to one can damage the other.", NULL);
    else check(p, "guid", ST_WARN, "The two disks have the same IDs after this. Remove one of them before the next start.", NULL);
    if (!d->n_parts) check(p, "source", ST_FAIL, "The disk has no partitions.", NULL);
    if (last + (d->style == DISK_GPT ? 33ull * d->sector : 0) > to->size) check(p, "fit", ST_FAIL, "The target is too small.", "Use a larger disk.");
    else check(p, "fit", ST_OK, "The partitions fit on the target.", NULL);
    if (p->grow && d->n_parts && !x->ext_end) {
        const DiskPartInfo *q = &d->parts[d->n_parts - 1];
        uint64_t end = (to->size - 33ull * d->sector) / MIB * MIB;
        const char *id = x->parts[d->n_parts - 1].id;
        p->grow = (!strncmp(id, "ext", 3) || !strcmp(id, "ntfs") || !strcmp(id, "vfat")) && end > q->start + q->length + MIB && !q->encrypted;
        if (p->grow) step(p, "grow", q->number, q->length, end - q->start, 0);
        if (p->grow && !strcmp(id, "ntfs")) check(p, "chkdsk", ST_WARN, NTFS_NOTE, NULL);
        else if (!p->grow) check(p, "grow", ST_WARN, "The last partition keeps its size.", NULL);
    } else p->grow = false;
}

/* ---- the request of a plan ---- */

/* The members that args can have for each op. */
static const char *const arg_names[] = { "fs label full cluster password", "label", "letter mount", "offset size fs label letter", "", "size", "style fs label", "target grow", "file", "file offset", "" };
static bool args_known(Op op, const JsonNode *a, char *why, size_t cap) {
    for (const JsonNode *n = a ? a->child : NULL; n; n = n->next) {
        const char *k = n->key ? n->key : "", *at = strstr(arg_names[op], k);
        size_t len = strlen(k);
        while (at && len && !((at == arg_names[op] || at[-1] == ' ') && (!at[len] || at[len] == ' '))) at = strstr(at + 1, k);
        if (!at || !len) { snprintf(why, cap, "The value \"%.60s\" is not known for this request.", k); return false; }
    }
    return true;
}
/* A value of args: 1 it is there, 0 it is not there or null, -1 it has the wrong type. */
static int a_text(const JsonNode *a, const char *key, char *out, size_t cap) {
    const JsonNode *n = json_get(a, key);
    if (!n || n->type == JSON_NULL) return 0;
    if (n->type != JSON_STRING || n->length >= cap || strlen(n->string) != n->length) return -1;
    strcpy(out, n->string);
    return 1;
}
static int a_bool(const JsonNode *a, const char *key, bool *out) {
    const JsonNode *n = json_get(a, key);
    if (!n || n->type == JSON_NULL) return 0;
    if (n->type != JSON_TRUE && n->type != JSON_FALSE) return -1;
    *out = n->type == JSON_TRUE;
    return 1;
}
static int a_size(const JsonNode *a, const char *key, uint64_t *out) {
    const JsonNode *n = json_get(a, key);
    if (!n || n->type == JSON_NULL) return 0;
    return number(a, key, out) ? 1 : -1;
}

static void send_plan(S *s, const Plan *p) {
    static const char *const W[] = { "ok", "warn", "fail" };
    LxText t = { 0 };
    lx_put(&t, "{\"id\":%d,\"event\":\"plan\",\"plan\":%d,\"op\":\"%s\",\"loses_data\":%s,\"can_apply\":%s,\"min\":%llu,\"max\":%llu,\"steps\":[", s->id, p->number, op_words[p->op],
           p->loses_data ? "true" : "false", p->can_apply ? "true" : "false", (unsigned long long)p->min, (unsigned long long)p->max);
    for (int i = 0; i < p->n_steps; i++) {
        const Step *k = &p->steps[i];
        lx_put(&t, "%s{\"n\":%d,\"kind\":\"%s\",\"partition\":%d,\"from\":%llu,\"to\":%llu,\"length\":%llu}", i ? "," : "", i + 1, k->kind, k->part, (unsigned long long)k->from,
               (unsigned long long)k->to, (unsigned long long)k->length);
    }
    lx_put(&t, "],\"checks\":[");
    for (int i = 0; i < p->n_checks; i++) {
        const Check *c = &p->checks[i];
        lx_put(&t, "%s{\"id\":\"%s\",\"status\":\"%s\",\"detail\":", i ? "," : "", c->id, W[c->status]);
        lx_put_json(&t, c->detail);
        lx_put(&t, ",\"fix\":");
        lx_put_json(&t, c->fix);
        lx_put(&t, "}");
    }
    lx_put(&t, "]}");
    emit(s, &t);
}

static void do_plan(S *s, const JsonNode *j) {
    Plan *p = &s->plan;
    char why[300];
    const char *name = json_get_str(j, "op");
    const JsonNode *a = json_get(j, "args"), *dj = json_get(j, "disk"), *pj = json_get(j, "part");
    Op op = OP_FORMAT;
    plan_clear(p);
    while (op < OP_NONE && strcmp(op_words[op], name ? name : "")) op++;
    if (op == OP_NONE) {
        static const char *const not_here[] = { "allocate", "resume", "move", "split", "merge", "cluster", "convert", "convert_fs" };
        bool known = false;
        for (size_t i = 0; i < sizeof not_here / sizeof *not_here; i++) known = known || (name && !strcmp(name, not_here[i]));
        fail(s, known ? "unsupported" : "protocol", known ? "Conqueror does not have this operation on Linux." : "The operation is not known.");
        return;
    }
    if (a && a->type != JSON_OBJECT && a->type != JSON_NULL) { fail(s, "protocol", "args is not an object."); return; }
    if (!args_known(op, a, why, sizeof why)) { fail(s, "protocol", why); return; }
    if (pj && pj->type == JSON_NULL) pj = NULL;
    p->op = op;
    /* the values first, so that a request with an error reads no disk */
    char fs[32] = "", letter[16] = "", style[16] = "";
    int has_fs = a_text(a, "fs", fs, sizeof fs), has_label = a_text(a, "label", p->label, sizeof p->label), has_letter = a_text(a, "letter", letter, sizeof letter);
    int has_style = a_text(a, "style", style, sizeof style), has_file = a_text(a, "file", p->file, sizeof p->file), has_size = a_size(a, "size", &p->size);
    int has_offset = a_size(a, "offset", &p->offset), has_mount = a_bool(a, "mount", &p->mount);
    if (has_fs < 0 || has_label < 0 || has_letter < 0 || has_style < 0 || has_file < 0 || has_size < 0 || has_offset < 0 || has_mount < 0 || a_bool(a, "full", &p->full) < 0
        || a_bool(a, "grow", &p->grow) < 0) { fail(s, "protocol", "A value of args has the wrong type."); return; }
    uint64_t cluster = 0;
    if (a_size(a, "cluster", &cluster) < 0) { fail(s, "protocol", "A value of args has the wrong type."); return; }
    if (cluster) { fail(s, "unsupported", "Conqueror does not set the cluster size on Linux."); return; }
    int has_password = a_text(a, "password", p->password, sizeof p->password);
    const JsonNode *secret = json_get(a, "password");      /* the copy of the parser is not needed now */
    if (secret && secret->type == JSON_STRING) wipe(secret->string, secret->length);
    if (has_password < 0) { fail(s, "protocol", "A value of args has the wrong type."); return; }
    const char *id = has_fs > 0 ? fs_id(fs) : "";
    const char *bad = NULL;
    bool needs_part = op == OP_FORMAT || op == OP_LABEL || op == OP_LETTER || op == OP_DELETE || op == OP_RESIZE || op == OP_BACKUP || op == OP_REPAIR;
    if (needs_part && !pj) bad = "The request does not name the partition.";
    else if (!needs_part && op != OP_RESTORE && pj) bad = "This operation has no partition.";
    else if (op == OP_FORMAT && (!has_fs || !id || !id[0])) bad = "The file system is not known.";
    else if (has_password > 0 && (!password_ok(p->password) || !strcmp(id, "swap"))) bad = "A drive with encryption needs a password of 8 characters or more, and a file system.";
    else if ((op == OP_CREATE || op == OP_SETUP) && has_fs && !id) bad = "The file system is not known.";
    else if (op == OP_SETUP && !strcmp(id, "swap")) bad = "A disk that Conqueror sets up gets a file system.";
    else if (op == OP_LABEL && !has_label) bad = "The label is missing.";
    else if (op == OP_LETTER && (!has_mount || has_letter)) bad = "Linux has no drive letters. Use mount.";
    else if (op == OP_CREATE && (!has_offset || !has_size)) bad = "The place or the size is missing.";
    else if (op == OP_CREATE && has_letter && strcmp(letter, "auto") && strcmp(letter, "none")) bad = "Linux has no drive letters. Use \"auto\" or \"none\".";
    else if (op == OP_SETUP && strcmp(style, "gpt") && strcmp(style, "mbr")) bad = "The style must be \"gpt\" or \"mbr\".";
    else if ((op == OP_BACKUP || op == OP_RESTORE) && (!has_file || p->file[0] != '/')) bad = "The file must have a full path.";
    else if (op == OP_RESTORE && !pj && !has_offset) bad = "The place is missing.";
    if (bad) { fail(s, "protocol", bad); return; }
    snprintf(p->fs, sizeof p->fs, "%s", id);
    snprintf(p->style, sizeof p->style, "%s", style);
    if (op == OP_CREATE) p->mount = !strcmp(letter, "auto") && strcmp(p->fs, "swap");
    if (op == OP_SETUP) p->mount = p->fs[0] != 0;

    if (!refresh(s)) { fail(s, "io", "UDisks2 does not answer."); return; }
    int di = -1, ti = -1;
    const DiskInfo *d = asked_disk(s, dj, &di, why, sizeof why);
    if (!d) { fail(s, "identity", why); return; }
    const LxDisk *x = &s->now.x[di];
    const DiskPartInfo *q = NULL;
    const LxPart *y = NULL;
    if (pj) {
        uint64_t n, start, length;
        const char *guid = json_get_str(pj, "guid");
        if (!number(pj, "number", &n) || !number(pj, "start", &start) || !number(pj, "length", &length)) { fail(s, "protocol", "The request does not name the partition."); return; }
        int k = part_at(d, start);
        if (k >= 0 && (uint64_t)d->parts[k].number == n && d->parts[k].length == length && !strcasecmp(d->parts[k].guid, guid ? guid : "")) { q = &d->parts[k]; y = &x->parts[k]; p->part = k; }
        if (!q) { fail(s, "identity", "The partition is not the partition of the request."); return; }
        if (op == OP_RESTORE && has_offset && p->offset != start) { fail(s, "protocol", "The place is not the start of the partition."); return; }
        p->px = *y;
        p->was_mounted = q->mount[0] != 0;
    }
    const DiskInfo *to = NULL;
    if (op == OP_CLONE) {
        to = asked_disk(s, json_get(a, "target"), &ti, why, sizeof why);
        if (!to) { fail(s, "identity", why); return; }
        if (!keep_disk(&p->target, to, &s->now.x[ti])) { fail(s, "engine", "There is not sufficient memory."); return; }
    }
    if (!keep_disk(&p->disk, d, x)) { fail(s, "engine", "There is not sufficient memory."); return; }

    bool destroys = op == OP_FORMAT || op == OP_DELETE || (op == OP_RESTORE && q), reads = op == OP_BACKUP || op == OP_CLONE;
    check_disk(p, d, x, destroys, op == OP_SETUP, reads);
    if (op == OP_FORMAT || op == OP_DELETE || op == OP_RESIZE || op == OP_CREATE || op == OP_LETTER || op == OP_RESTORE || op == OP_REPAIR) check_part(p, d, q, y, destroys);
    if (op == OP_LABEL && y->why[0]) check(p, "raid", ST_FAIL, y->why, "Use the program of that storage.");
    if (op == OP_LABEL && q->locked) check(p, "bitlocker", ST_FAIL, "The partition is encrypted and locked.", "Unlock it first.");
    if (op == OP_LABEL && q->kind == DISK_PART_MOVING) check(p, "moving", ST_FAIL, "A move of this partition did not finish.", "Finish the move on Windows first.");
    switch (op) {
    case OP_FORMAT: plan_format(s, p, q); break;
    case OP_LABEL: plan_label(p, q, y); break;
    case OP_LETTER:
        if (!y->has_fs) check(p, "fs", ST_FAIL, "The partition has no file system that Linux can mount.", NULL);
        step(p, p->mount ? "mount" : "unmount", q->number, 0, 0, 0);
        break;
    case OP_CREATE:
        /* whole MB: the start up, the end down */
        p->size += p->offset;
        p->offset = (p->offset + MIB - 1) / MIB * MIB;
        p->size = p->size / MIB * MIB;
        p->size = p->size > p->offset ? p->size - p->offset : 0;
        check_table(p, d, x);
        check_place(p, d, x);
        check_format(s, p, p->size);
        step(p, "create", 0, 0, p->offset, p->size);
        if (p->mount && p->fs[0]) step(p, "mount", 0, 0, 0, 0);
        break;
    case OP_DELETE:
        check_table(p, d, x);
        p->loses_data = true;
        if (p->was_mounted) step(p, "unmount", q->number, 0, 0, 0);
        step(p, "delete", q->number, q->start, 0, q->length);
        break;
    case OP_RESIZE: plan_resize(s, p, d, x, q, y, !has_size); break;
    case OP_SETUP: plan_setup(s, p, d, x); break;
    case OP_CLONE: plan_clone(p, d, x, to, &s->now.x[ti]); break;
    case OP_BACKUP: plan_backup(p, q, y); break;
    case OP_RESTORE: plan_restore(s, p, d, x, q); break;
    case OP_REPAIR: plan_repair(s, p, q, y); break;
    case OP_NONE: break;
    }
    p->number = ++s->plans;
    p->can_apply = !failed(p) && p->n_steps > 0;
    send_plan(s, p);
}

/* ---- the work ---- */

static End begin(S *s, uint64_t total) {
    hear(s);
    if (s->stop) return STOPPED;
    s->step++;
    s->step_total = total ? total : 1;
    s->job_can_stop = false;
    progress(s, 0, s->step_total, 0, true);
    return DONE;
}
static void end_step(S *s) { progress(s, s->step_total, s->step_total, 0, true); }
static void job_names(S *s, const char *a, const char *b, const char *c) {
    snprintf(s->want[0], sizeof s->want[0], "%s", a ? a : "");
    snprintf(s->want[1], sizeof s->want[1], "%s", b ? b : "");
    snprintf(s->want[2], sizeof s->want[2], "%s", c ? c : "");
}

/* Unmounts all mounts of partition k of the disk of now, and locks it when it is encrypted and lock is true. */
static End take_off(S *s, const Kept *disk, uint64_t start, bool lock) {
    for (int turn = 0; ; turn++) {
        int i = guard_disk(s, disk);
        if (i < 0) return FAILED;
        int k = part_at(&s->now.list->disks[i], start);
        if (k < 0) return fail(s, "identity", "The partition is not there.");
        const DiskPartInfo *q = &s->now.list->disks[i].parts[k];
        const LxPart *x = &s->now.x[i].parts[k];
        if (q->system) return fail(s, "locked", "The running system uses this partition.");
        if (turn > 64) return fail(s, "busy", "The partition was mounted again and again.");
        if (q->mount[0]) {
            job_names(s, x->fs_obj, NULL, NULL);
            LxVal *v = plain_call(s, x->fs_obj, "Filesystem", "Unmount");
            if (!v && !strstr(s->name, "NotMounted")) return fail_call(s, "Unmount");
            lx_val_free(v);
            continue;
        }
        if (lock && q->encrypted && !q->locked) {
            job_names(s, x->obj, NULL, NULL);
            LxVal *v = plain_call(s, x->obj, "Encrypted", "Lock");
            if (!v) return fail_call(s, "Lock");
            lx_val_free(v);
            continue;
        }
        return DONE;
    }
}
/* Takes the partition of the plan off, and remembers that LUKS is locked now. */
static End take_off_part(S *s, bool lock) {
    Plan *p = &s->plan;
    int k;
    if (guard(s, &k) < 0) return FAILED;
    End e = take_off(s, &p->disk, p->disk.d.parts[p->part].start, lock);
    if (e == DONE && lock && p->disk.d.parts[p->part].encrypted) {
        int i = find_path(s, p->disk.d.path);
        p->px = s->now.x[i].parts[part_at(&s->now.list->disks[i], p->disk.d.parts[p->part].start)];
    }
    return e;
}
static End mount_at(S *s, uint64_t start, bool only_warn) {
    int i = guard_disk(s, &s->plan.disk);
    int k = i < 0 ? -1 : part_at(&s->now.list->disks[i], start);
    if (i < 0) return FAILED;
    if (k < 0) return fail(s, "identity", "The partition is not there.");
    if (s->now.list->disks[i].parts[k].mount[0]) return DONE;          /* the desktop did it */
    const char *obj = s->now.x[i].parts[k].fs_obj;
    job_names(s, obj, NULL, NULL);
    LxVal *v = plain_call(s, obj, "Filesystem", "Mount");
    bool ok = v || strstr(s->name, "AlreadyMounted");
    lx_val_free(v);
    if (ok) return DONE;
    if (!only_warn) return fail_call(s, "Mount");
    char b[900];
    snprintf(b, sizeof b, "The partition was not mounted: %.600s", s->text);
    warning(s, b);
    return DONE;
}
static void format_opts(Msg *q, const Plan *p, uint64_t size, bool new_part) {
    if (p->label[0]) opt_text(q, "label", p->label);
    if (linux_fs(p->fs)) opt_bool(q, "take-ownership", true);
    if (!new_part) { opt_bool(q, "tear-down", true); opt_bool(q, "update-partition-type", true); }
    if (p->full) opt_text(q, "erase", "zero");
    if (p->password[0]) {                              /* UDisks2 makes LUKS2, opens it and puts the file system in it */
        opt_text(q, "encrypt.passphrase", p->password);
        opt_text(q, "encrypt.type", "luks2");
    }
    if (!strcmp(p->fs, "vfat") && size >= 33ull * MIB && size < 1024ull * MIB && q->m) {      /* mkfs.fat makes FAT16 on a small partition */
        LxIter e, v, list;
        const char *key = "mkfs-args", *w[] = { "-F", "32" };
        lx_dbus.message_iter_open_container(&q->opt, 'e', NULL, &e);
        lx_dbus.message_iter_append_basic(&e, 's', &key);
        lx_dbus.message_iter_open_container(&e, 'v', "as", &v);
        lx_dbus.message_iter_open_container(&v, 'a', "s", &list);
        for (int i = 0; i < 2; i++) lx_dbus.message_iter_append_basic(&list, 's', &w[i]);
        lx_dbus.message_iter_close_container(&v, &list);
        lx_dbus.message_iter_close_container(&e, &v);
        lx_dbus.message_iter_close_container(&q->opt, &e);
    }
}
static bool seen_format(const DiskInfo *d, const LxDisk *x, int part, const Plan *p) {
    return part >= 0 && !strcmp(x->parts[part].id, p->fs) && strcmp(x->parts[part].uuid, p->px.uuid) && (!x->parts[part].fs_dev || x->parts[part].has_fs || !strcmp(p->fs, "swap"))
        && d->parts[part].encrypted == (p->password[0] != 0) && !d->parts[part].locked;
}

static End run_format(S *s) {
    Plan *p = &s->plan;
    uint64_t start = p->disk.d.parts[p->part].start, length = p->disk.d.parts[p->part].length;
    End e;
    int k;
    if (p->was_mounted && (e = begin(s, 0)) != DONE) return e;
    if ((e = take_off_part(s, true)) != DONE) return e;
    if (p->was_mounted) end_step(s);
    if ((e = begin(s, length)) != DONE) return e;
    if (guard(s, &k) < 0) return FAILED;
    Msg q = msg(p->px.obj, "Block", "Format");
    arg_text(&q, p->fs);
    opts(&q);
    format_opts(&q, p, length, false);
    opts_end(&q);
    job_names(s, p->px.obj, NULL, NULL);
    s->job_can_stop = p->full;                         /* the zeros can stop. A file system is one step */
    LxVal *v = call(s, q.m);
    if (!v && strstr(s->name, "Cancelled")) return STOPPED;
    if (!v) return fail_call(s, "Format");
    lx_val_free(v);
    if ((e = settle(s, &p->disk, start, start + 1, p->disk.x.whole, seen_format, "format")) != DONE) return e;
    end_step(s);
    if (p->put_on) {
        if (begin(s, 0) != DONE) return DONE;          /* the format is complete */
        if ((e = mount_at(s, start, true)) != DONE) return e;
        end_step(s);
    }
    return DONE;
}

static bool seen_label(const DiskInfo *d, const LxDisk *x, int part, const Plan *p) { (void)x; return part >= 0 && !strcasecmp(d->parts[part].label, p->label); }
static End run_label(S *s) {
    Plan *p = &s->plan;
    uint64_t start = p->disk.d.parts[p->part].start;
    End e;
    int k;
    if (p->take_off) {
        if ((e = begin(s, 0)) != DONE || (e = take_off_part(s, false)) != DONE) return e;
        end_step(s);
    }
    if ((e = begin(s, 0)) != DONE) return e;
    int i = guard(s, &k);
    if (i < 0) return FAILED;
    Msg q = msg(p->px.fs_obj, "Filesystem", "SetLabel");
    arg_text(&q, p->label);
    opts(&q);
    opts_end(&q);
    job_names(s, p->px.fs_obj, p->px.obj, NULL);
    LxVal *v = call(s, q.m);
    if (v) { lx_val_free(v); e = settle(s, &p->disk, start, start + 1, p->disk.x.whole, seen_label, "label"); }
    else e = fail_call(s, "SetLabel");
    if (e == DONE) end_step(s);
    /* mount it again also after an error */
    if (p->take_off) {
        if (e == DONE) begin(s, 0);
        s->stop = false;
        mount_at(s, start, true);
        if (e == DONE) end_step(s);
    }
    return e;
}

static End run_letter(S *s) {
    Plan *p = &s->plan;
    int k;
    End e = begin(s, 0);
    if (e != DONE) return e;
    if (guard(s, &k) < 0) return FAILED;
    e = p->mount ? mount_at(s, p->disk.d.parts[p->part].start, false) : take_off(s, &p->disk, p->disk.d.parts[p->part].start, false);
    if (e == DONE) end_step(s);
    return e;
}

static bool seen_create(const DiskInfo *d, const LxDisk *x, int part, const Plan *p) {
    (void)part;
    int n = 0, k = -1;
    for (int i = 0; i < d->n_parts; i++) if (d->parts[i].start >= p->offset && d->parts[i].start < p->offset + p->size) { n++; k = i; }
    /* UDisks2 can move the end up to the next MB */
    return n == 1 && d->parts[k].length + 2ull * MIB > p->size && d->parts[k].length <= p->size + MIB && (!p->fs[0] || p->op == OP_RESTORE || !strcmp(x->parts[k].id, p->fs));
}
static const char *type_for(const Plan *p, DiskStyle style, const char *fs) {
    (void)p;
    bool lin = linux_fs(fs);
    if (!strcmp(fs, "swap")) return style == DISK_GPT ? "0657fd6d-a4ab-43c4-84e5-0933c84b4f4f" : "0x82";
    if (style == DISK_GPT) return lin ? "0fc63daf-8483-4772-8e79-3d69d8477de4" : "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7";
    return lin ? "0x83" : !strcmp(fs, "vfat") ? "0x0c" : "0x07";
}
/* The step "create": a new partition at p->offset, with the file system fs ("" for none). *start gets its place. */
static End make_part(S *s, const char *fs, const char *type_fs, uint64_t *start) {
    Plan *p = &s->plan;
    End e;
    if (guard_disk(s, &p->disk) < 0) return FAILED;
    const Kept *k = &p->disk;
    Msg q = msg(k->x.obj, "PartitionTable", fs[0] ? "CreatePartitionAndFormat" : "CreatePartition");
    arg_size(&q, p->offset);
    arg_size(&q, p->size);
    arg_text(&q, type_for(p, k->d.style, type_fs));
    arg_text(&q, "");
    opts(&q);
    if (k->d.style == DISK_MBR) opt_text(&q, "partition-type", k->x.ext_end && p->offset >= k->x.ext_start && p->offset < k->x.ext_end ? "logical" : "primary");
    opts_end(&q);
    if (fs[0]) {
        arg_text(&q, fs);
        opts(&q);
        format_opts(&q, p, p->size, true);
        opts_end(&q);
    }
    job_names(s, k->x.obj, NULL, NULL);
    LxVal *v = call(s, q.m);
    if (!v) return fail_call(s, "CreatePartition");
    lx_val_free(v);
    /* the start of a logical partition is after its own small table */
    if ((e = settle(s, &p->disk, p->offset, p->offset + p->size, false, seen_create, "create")) != DONE) return e;
    for (int i = 0; i < p->disk.d.n_parts; i++) if (p->disk.d.parts[i].start >= p->offset && p->disk.d.parts[i].start < p->offset + p->size) *start = p->disk.d.parts[i].start;
    return DONE;
}
static End run_create(S *s) {
    Plan *p = &s->plan;
    uint64_t start = 0;
    End e = begin(s, p->size);
    if (e != DONE || (e = make_part(s, p->fs, p->fs, &start)) != DONE) return e;
    end_step(s);
    if (p->mount && p->fs[0] && begin(s, 0) == DONE) {
        if ((e = mount_at(s, start, true)) != DONE) return e;
        end_step(s);
    }
    return DONE;
}

static bool seen_gone(const DiskInfo *d, const LxDisk *x, int part, const Plan *p) { (void)d; (void)x; (void)p; return part < 0; }
static End run_delete(S *s) {
    Plan *p = &s->plan;
    uint64_t start = p->disk.d.parts[p->part].start;
    End e;
    int k;
    if (p->was_mounted && (e = begin(s, 0)) != DONE) return e;
    if ((e = take_off_part(s, true)) != DONE) return e;
    if (p->was_mounted) end_step(s);
    if ((e = begin(s, 0)) != DONE) return e;
    if (guard(s, &k) < 0) return FAILED;
    Msg q = msg(p->px.obj, "Partition", "Delete");
    opts(&q);
    opt_bool(&q, "tear-down", true);
    opts_end(&q);
    job_names(s, p->px.obj, p->disk.x.obj, NULL);
    LxVal *v = call(s, q.m);
    if (!v) return fail_call(s, "Delete");
    lx_val_free(v);
    if ((e = settle(s, &p->disk, start, start + 1, false, seen_gone, "delete")) != DONE) return e;
    end_step(s);
    return DONE;
}

static bool seen_size(const DiskInfo *d, const LxDisk *x, int part, const Plan *p) {
    (void)x;
    return part >= 0 && d->parts[part].length >= p->size && d->parts[part].length <= p->size + MIB;
}
/* The file systems whose programs want a check before a new size. */
static End check_fs(S *s) {
    Plan *p = &s->plan;
    int k;
    bool ext = !strncmp(p->px.id, "ext", 3);
    const char *method = ext ? "Repair" : "Check", *able = ext ? "CanRepair" : "CanCheck";
    if (!can_yes(s, able, p->px.id)) return DONE;
    int i = guard(s, &k);
    if (i < 0) return FAILED;
    if (s->now.list->disks[i].parts[k].mount[0]) return fail(s, "busy", "The partition was mounted again.");
    job_names(s, p->px.obj, NULL, NULL);
    LxVal *v = plain_call(s, p->px.obj, "Filesystem", method);
    if (!v) return fail_call(s, method);
    const LxVal *a = lx_at(v, 0);
    bool good = a && a->u;
    lx_val_free(v);
    return good ? DONE : fail(s, "check", !strcmp(p->px.id, "ntfs") ? NTFS_FIRST : "The file system has errors. Repair it first.");
}
static bool seen_part(const DiskInfo *d, const LxDisk *x, int part, const Plan *p) { (void)d; (void)x; (void)p; return part >= 0; }
static End run_repair(S *s) {
    Plan *p = &s->plan;
    const uint64_t start = p->disk.d.parts[p->part].start;
    bool good = false;
    int k, i;
    End e;
    if (p->take_off) {
        if ((e = begin(s, 0)) != DONE || (e = take_off_part(s, false)) != DONE) return e;
        end_step(s);
    }
    if ((e = begin(s, 0)) == DONE) {
        if ((i = guard(s, &k)) < 0) e = FAILED;
        else if (s->now.list->disks[i].parts[k].mount[0]) e = fail(s, "busy", "The partition was mounted again.");
        else {
            job_names(s, p->px.fs_obj, p->px.obj, NULL);
            LxVal *v = plain_call(s, p->px.fs_obj, "Filesystem", "Repair");
            good = v && lx_at(v, 0) && lx_at(v, 0)->u;
            if (!v) e = fail_call(s, "Repair");
            else e = settle(s, &p->disk, start, start + 1, p->disk.x.whole, seen_part, "repair");
            lx_val_free(v);
            if (e == DONE && !good) e = fail(s, "engine", "The file system still has errors. Copy your files to another disk.");
        }
    }
    if (e == DONE) end_step(s);
    /* mount it again also after an error */
    if (p->take_off) {
        if (e == DONE) begin(s, 0);
        s->stop = false;
        mount_at(s, start, true);
        if (e == DONE) end_step(s);
    }
    return e;
}
static End size_fs(S *s, uint64_t to) {
    Plan *p = &s->plan;
    int k;
    int i = guard(s, &k);
    if (i < 0) return FAILED;
    bool mounted = s->now.list->disks[i].parts[k].mount[0] != 0;
    if (mounted != ((p->was_mounted && !p->take_off) || p->put_on)) return fail(s, "busy", "Another program mounted or unmounted the partition.");
    Msg q = msg(p->px.fs_obj, "Filesystem", "Resize");
    arg_size(&q, to);
    opts(&q);
    opts_end(&q);
    job_names(s, p->px.fs_obj, p->px.obj, NULL);
    LxVal *v = call(s, q.m);
    if (!v && !strcmp(p->px.id, "ntfs") && strstr(s->text, "scheduled for check")) return fail(s, "check", NTFS_FIRST);     /* nothing was written */
    if (!v) return fail_call(s, "Resize of the file system");
    lx_val_free(v);
    const char *label = p->disk.d.parts[p->part].label;
    if (!strcmp(p->px.id, "vfat") && label[0] && !mounted) {
        /* the new size removes the label from the boot sector, and the next check calls that an error. Write the same label again */
        if (guard(s, &k) < 0) return FAILED;
        q = msg(p->px.fs_obj, "Filesystem", "SetLabel");
        arg_text(&q, label);
        opts(&q);
        opts_end(&q);
        job_names(s, p->px.fs_obj, p->px.obj, NULL);
        if (!(v = call(s, q.m))) return fail_call(s, "SetLabel");
        lx_val_free(v);
    }
    return DONE;
}
static End size_part(S *s) {
    Plan *p = &s->plan;
    uint64_t start = p->disk.d.parts[p->part].start;
    int k;
    int i = guard(s, &k);
    if (i < 0) return FAILED;
    /* never cut into a file system: its new size must be visible where the system tells it */
    uint64_t fs = s->now.x[i].parts[k].fs_size;
    const char *mount = s->now.list->disks[i].parts[k].mount;
    struct statvfs v;
    if (p->size < p->disk.d.parts[p->part].length) {
        if (fs > p->size) return fail(s, "check", "The file system did not become smaller. The partition keeps its size.");
        if (mount[0] && !lx_disks_root[0] && statvfs(mount, &v) == 0 && (uint64_t)v.f_blocks * v.f_frsize > p->size)
            return fail(s, "check", "The file system did not become smaller. The partition keeps its size.");
    }
    Msg q = msg(p->px.obj, "Partition", "Resize");
    arg_size(&q, p->size);
    opts(&q);
    opts_end(&q);
    job_names(s, p->px.obj, p->disk.x.obj, NULL);
    LxVal *r = call(s, q.m);
    if (!r) return fail_call(s, "Resize of the partition");
    lx_val_free(r);
    return settle(s, &p->disk, start, start + 1, false, seen_size, "resize");
}
static End run_resize(S *s) {
    Plan *p = &s->plan;
    const uint64_t start = p->disk.d.parts[p->part].start, length = p->disk.d.parts[p->part].length;
    bool shrink = p->size < length, offline = !p->put_on && (!p->was_mounted || p->take_off), changed = false;
    End e = DONE;
    if (p->take_off) {
        if ((e = begin(s, 0)) != DONE) return e;
        if ((e = take_off_part(s, false)) == DONE) end_step(s);
    }
    if (p->put_on && e == DONE) {
        if ((e = begin(s, 0)) != DONE) return e;
        if ((e = mount_at(s, start, false)) == DONE) end_step(s);
    }
    if (shrink) {
        if (e == DONE) e = begin(s, length - p->size);
        if (e == DONE && offline) e = check_fs(s);
        if (e == DONE) e = size_fs(s, p->size);
        if (e == DONE) { end_step(s); changed = true; e = begin(s, 0); }
        if (e == DONE) e = size_part(s);
        if (e == DONE) end_step(s);
        else if (changed) warning(s, "The file system is smaller than its partition now. This is safe. A new change of the size completes it.");
    } else {
        bool checked = false;
        if (p->size != length) {
            if (e == DONE) e = begin(s, 0);
            if (e == DONE && offline) { e = check_fs(s); checked = true; }     /* before the first write */
            if (e == DONE) e = size_part(s);
            if (e == DONE) { end_step(s); changed = true; }
        }
        if (e == DONE) e = begin(s, p->size - length);
        if (e == DONE && offline && !checked) e = check_fs(s);
        if (e == DONE) e = size_fs(s, 0);
        if (e == DONE) end_step(s);
        else if (changed) warning(s, "The partition is larger than its file system now. This is safe. A new change of the size completes it.");
    }
    if (p->put_on || p->take_off) {
        /* the mount state of before, also after an error or a stop. The end of the job stays the same */
        bool mounted = true, said = s->said_error, stop = s->stop;
        s->stop = false;
        if (e == DONE) begin(s, 0);
        s->said_error = true;                          /* no second error */
        if (p->put_on) take_off(s, &p->disk, start, false);
        else mounted = mount_at(s, start, true) == DONE;
        s->said_error = said;
        s->stop = stop;
        if (!mounted) warning(s, "The partition was not mounted again.");
        if (e == DONE) end_step(s);
    }
    return e;
}

/* The disk without the partitions that were mounted, each one with its step. */
static End clear_disk(S *s, Kept *k, bool lock) {
    for (int i = 0; i < k->d.n_parts; i++) {
        bool mounted = k->d.parts[i].mount[0] != 0;
        End e;
        if (mounted && (e = begin(s, 0)) != DONE) return e;
        if ((mounted || (lock && k->d.parts[i].encrypted)) && (e = take_off(s, k, k->d.parts[i].start, lock)) != DONE) return e;
        if (mounted) end_step(s);
    }
    return DONE;
}
static bool seen_table(const DiskInfo *d, const LxDisk *x, int part, const Plan *p) {
    (void)part;
    return !d->n_parts && !x->whole && (!strcmp(p->style, "gpt") ? d->style == DISK_GPT && d->guid[0] && strcmp(d->guid, p->disk.d.guid) : d->style == DISK_MBR);
}
static End run_setup(S *s) {
    Plan *p = &s->plan;
    uint64_t start = 0;
    End e = clear_disk(s, &p->disk, true);
    if (e != DONE || (e = begin(s, 0)) != DONE) return e;
    if (guard_disk(s, &p->disk) < 0) return FAILED;
    Msg q = msg(p->disk.x.obj, "Block", "Format");
    arg_text(&q, !strcmp(p->style, "mbr") ? "dos" : "gpt");
    opts(&q);
    opt_bool(&q, "tear-down", true);
    opts_end(&q);
    job_names(s, p->disk.x.obj, NULL, NULL);
    LxVal *v = call(s, q.m);
    if (!v) return fail_call(s, "Format");
    lx_val_free(v);
    if ((e = settle(s, &p->disk, 0, UINT64_MAX, true, seen_table, "table")) != DONE) return e;
    end_step(s);
    if ((e = begin(s, p->size)) != DONE || (e = make_part(s, p->fs, p->fs, &start)) != DONE) return e;
    if (p->mount && (e = mount_at(s, start, true)) != DONE) return e;
    end_step(s);
    return DONE;
}

/* ---- the copy as root ---- */

/* Starts ConquerorAdmin with this job and gives it fd (-1: none). Reads its lines to the end. base: the first step of its counts. */
static End run_admin(S *s, const LxAdminJob *j, int fd) {
    wchar_t exe[PATH_MAX], leaf[64], name[PLAT_PIPE_MAX], params[PLAT_PIPE_MAX + 32];
    uint64_t rnd[2];
    uint32_t err = 0, code = 0;
    End e = FAILED;
    char *line = lx_admin_job_write(j);
    if (!line || !admin_path(exe, PATH_MAX) || !plat_random(rnd, sizeof rnd)) { free(line); return fail(s, "engine", "The administrator step did not start."); }
    swprintf(leaf, 64, L"disks-%016llx", (unsigned long long)rnd[0]);
    PlatFile *pipe = plat_pipe_name(leaf, name, PLAT_PIPE_MAX) ? plat_admin_pipe(name, true) : NULL;
    PlatProc *proc = NULL;
    if (pipe) {
        swprintf(params, PLAT_PIPE_MAX + 32, L"disks \"%ls\"", name);
        proc = plat_start_elevated(exe, params, s->owner, false, &err);
    }
    if (!proc) { free(line); plat_file_close(pipe); return fail(s, "denied", "The administrator step did not start."); }
    bool ready = false, ended = false;
    while (!ready && !ended) {
        int r = plat_admin_pipe_ready(pipe, plat_proc_id(proc));
        ready = r > 0;
        ended = !ready && (r < 0 || plat_proc_exit_code(proc, &code));
        hear(s);
        if (!ready && !ended) plat_sleep(20);
    }
    if (!ready) {
        fail(s, code == 126 || code == 127 ? "denied" : "engine", code == 126 ? "The user said no." : "The administrator step ended before the copy.");
        plat_proc_free(proc);
        plat_file_close(pipe);
        free(line);
        return FAILED;
    }
    /* the job, with the open file. The helper runs as root, so it never opens a path that a user gave */
    size_t n = strlen(line);
    struct iovec io = { line, n };
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } ctl = { 0 };
    struct msghdr mh = { .msg_iov = &io, .msg_iovlen = 1 };
    if (fd >= 0) {
        mh.msg_control = ctl.b;
        mh.msg_controllen = sizeof ctl.b;
        struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof fd);
    }
    ssize_t sent = sendmsg(pipe->fd, &mh, MSG_NOSIGNAL);
    while (sent > 0 && (size_t)sent < n) {
        ssize_t k = send(pipe->fd, line + sent, n - (size_t)sent, MSG_NOSIGNAL);
        if (k <= 0) break;
        sent += k;
    }
    free(line);
    char buf[8192];
    size_t have = 0;
    bool told = false, inside = false, over = sent < (ssize_t)n;
    while (!over) {
        struct pollfd p = { pipe->fd, POLLIN, 0 };
        int r = poll(&p, 1, 100);
        hear(s);
        if (s->stop && !told) { told = true; send(pipe->fd, "stop\n", 5, MSG_NOSIGNAL); }
        if (r <= 0) continue;
        ssize_t k = recv(pipe->fd, buf + have, sizeof buf - 1 - have, 0);
        if (k <= 0) break;
        have += (size_t)k;
        buf[have] = 0;
        for (char *nl; (nl = strchr(buf, '\n')) != NULL; ) {
            *nl = 0;
            JsonNode *o = json_parse(buf, strlen(buf));
            const char *ev = json_get_str(o, "event");
            if (ev && !strcmp(ev, "step")) {
                if (inside) end_step(s);
                inside = true;
                if (s->step < s->plan.n_steps) s->step++;
                s->step_total = (uint64_t)json_get_num(o, "total", 1);
                progress(s, 0, s->step_total, 0, true);
            } else if (ev && !strcmp(ev, "progress")) {
                double pct = json_get_num(o, "percent", 0);
                uint64_t total = s->step_total;
                progress(s, (uint64_t)(pct / 100 * (double)total), total, (uint64_t)json_get_num(o, "rate", 0), false);
            } else if (ev && !strcmp(ev, "done")) { e = DONE; over = true; }
            else if (ev && !strcmp(ev, "stopped")) { e = STOPPED; over = true; }
            else if (ev && !strcmp(ev, "error")) {
                const char *c = json_get_str(o, "code"), *m = json_get_str(o, "message");
                fail(s, c ? c : "engine", m ? m : "The copy failed.");
                over = true;
            }
            json_free(o);
            have -= (size_t)(nl + 1 - buf);
            memmove(buf, nl + 1, have + 1);
            if (over) break;
        }
        if (have == sizeof buf - 1) break;
    }
    plat_file_close(pipe);                             /* the helper ends when its socket closes */
    plat_wait(proc, 10000);
    plat_proc_free(proc);
    return e == FAILED ? fail(s, "engine", "The administrator step ended without a result.") : e;
}
static bool admin_disk(S *s, LxAdminDisk *out, const Kept *k) {
    int i = guard_disk(s, k);
    return i >= 0 && (lx_admin_disk_of(out, &s->now.list->disks[i], &s->now.x[i]) || (fail(s, "engine", "There is not sufficient memory."), false));
}

/* partclone.chkimg reads all blocks of an image and compares their checksums. It needs no rights. */
static End verify_image(S *s, const char *file) {
    char tool[PATH_MAX], in[PATH_MAX];
    if (!lx_tool("partclone.chkimg", tool, sizeof tool)) { warning(s, "The image was not examined, because partclone.chkimg is missing."); return DONE; }
    snprintf(in, sizeof in, "%s", file);
    char *argv[] = { tool, "-s", in, "-L", "/dev/null", NULL };
    PxSpawn sp = { .exe = tool, .argv = argv, .in = -1, .out = -1, .err = -1, .keep = { -1, -1, -1, -1 }, .with_us = true, .tty = -1 };
    pid_t pid = px_spawn(&sp);
    if (pid < 0) return fail(s, "engine", "partclone.chkimg did not start.");
    for (int st; ; plat_sleep(50)) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) return WIFEXITED(st) && !WEXITSTATUS(st) ? DONE : fail(s, "check", "The image is damaged.");
        if (r < 0) return fail(s, "engine", "partclone.chkimg gave no result.");
        hear(s);
        if (s->stop) { kill(pid, SIGKILL); waitpid(pid, &st, 0); return STOPPED; }
    }
}

static End run_backup(S *s) {
    Plan *p = &s->plan;
    char part[sizeof p->file + 8];
    uint64_t start = p->disk.d.parts[p->part].start;
    End e;
    int k;
    if (p->was_mounted) {
        if ((e = begin(s, 0)) != DONE || (e = take_off_part(s, false)) != DONE) return e;
        end_step(s);
    }
    if (guard(s, &k) < 0) return FAILED;
    snprintf(part, sizeof part, "%s.part", p->file);
    int fd = open(part, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        End why = fail(s, "io", errno == EEXIST ? "A file with this name and \".part\" is there already. Move it away or use another name." : "The image file cannot be made.");
        if (p->was_mounted) mount_at(s, start, true);
        return why;
    }
    LxAdminJob j = { .op = "backup", .part = p->disk.d.parts[p->part].number };
    e = admin_disk(s, &j.disk, &p->disk) ? run_admin(s, &j, fd) : FAILED;
    lx_admin_job_free(&j);
    if (e == DONE && fsync(fd)) e = fail(s, "io", "The image file cannot be written.");
    close(fd);
    if (e == DONE) end_step(s);
    if (p->was_mounted) {
        bool said = s->said_error, stop = s->stop;
        s->stop = false;
        if (e == DONE) begin(s, 0);
        s->said_error = true;
        bool mounted = mount_at(s, start, true) == DONE;
        s->said_error = said;
        s->stop = stop;
        if (!mounted) warning(s, "The partition was not mounted again.");
        if (e == DONE) end_step(s);
    }
    if (e == DONE) e = begin(s, p->copy_bytes);
    if (e == DONE) e = verify_image(s, part);
    if (e == DONE && rename(part, p->file)) e = fail(s, "io", "The image file cannot get its name.");
    if (e == DONE) end_step(s);
    else unlink(part);
    return e;
}
static End run_restore(S *s) {
    Plan *p = &s->plan;
    End e;
    int k;
    LxImage head;
    uint64_t start = p->part >= 0 ? p->disk.d.parts[p->part].start : 0;
    if ((e = begin(s, p->copy_bytes)) != DONE || (e = verify_image(s, p->file)) != DONE) return e;
    end_step(s);
    int fd = open(p->file, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || !lx_image_head(fd, &head) || memcmp(&head, &p->image, sizeof head) || lseek(fd, 0, SEEK_SET)) {
        if (fd >= 0) close(fd);
        return fail(s, "check", "The image is not the image of the plan.");
    }
    if (p->part >= 0) {
        if (p->was_mounted && (e = begin(s, 0)) != DONE) { close(fd); return e; }
        if ((e = take_off_part(s, true)) != DONE) { close(fd); return e; }
        if (p->was_mounted) end_step(s);
        if (guard(s, &k) < 0) { close(fd); return FAILED; }
    } else {
        if ((e = begin(s, 0)) != DONE || (e = make_part(s, "", !strncasecmp(p->image.fs, "EXT", 3) || !strcasecmp(p->image.fs, "BTRFS") || !strcasecmp(p->image.fs, "XFS") ? "ext4" : "ntfs", &start)) != DONE) {
            close(fd);
            return e;
        }
        end_step(s);
    }
    int at = part_at(&p->disk.d, start);
    LxAdminJob j = { .op = "restore", .part = p->disk.d.parts[at].number };
    e = admin_disk(s, &j.disk, &p->disk) ? run_admin(s, &j, fd) : FAILED;
    lx_admin_job_free(&j);
    close(fd);
    if (e == STOPPED) warning(s, "The partition has only a part of the image. Format it or restore the image again.");
    if (e != DONE) return e;
    end_step(s);
    /* so that the list shows the new file system. Only the partition: a rescan of the disk makes the kernel add all partitions again */
    int i = refresh(s) ? find_path(s, p->disk.d.path) : -1, n = i < 0 ? -1 : part_at(&s->now.list->disks[i], start);
    if (n >= 0) lx_val_free(plain_call(s, s->now.x[i].parts[n].obj, "Block", "Rescan"));
    return DONE;
}
static End run_clone(S *s) {
    Plan *p = &s->plan;
    End e = clear_disk(s, &p->target, true);
    if (e != DONE || (e = clear_disk(s, &p->disk, false)) != DONE) return e;
    int src = guard_disk(s, &p->disk);
    if (src < 0) return FAILED;
    LxPart from = { 0 };                               /* the last partition of the source: the target must show the same file system */
    if (p->disk.d.n_parts) from = s->now.x[src].parts[p->disk.d.n_parts - 1];
    if (guard_disk(s, &p->target) < 0) return FAILED;
    LxAdminJob j = { .op = "clone" };
    e = admin_disk(s, &j.disk, &p->disk) && admin_disk(s, &j.target, &p->target) ? run_admin(s, &j, -1) : FAILED;
    lx_admin_job_free(&j);
    if (e == STOPPED) warning(s, "The target has only a part of the copy. Set it up or clone again.");
    if (e != DONE) return e;
    end_step(s);
    LxVal *v = plain_call(s, p->target.x.obj, "Block", "Rescan");
    lx_val_free(v);
    if (!p->grow) return DONE;
    /* from here it is a normal resize of the last partition of the target */
    Step grow = p->steps[p->n_steps - 1];
    DiskPartInfo last = p->disk.d.parts[p->disk.d.n_parts - 1];
    if (begin(s, 0) != DONE) return DONE;
    bool asked = false;
    for (uint64_t until = plat_ticks_ms() + 30000, since = 0; ; plat_sleep(200)) {
        int i = refresh(s) ? find_path(s, p->target.d.path) : -1, k = i < 0 ? -1 : part_at(&s->now.list->disks[i], last.start);
        const DiskInfo *d = i < 0 ? NULL : &s->now.list->disks[i];
        /* udev reads the new table in steps, so an early list has no GUIDs or old ones. Wait for exactly the table of the source */
        bool same = k >= 0 && d->n_parts == p->disk.d.n_parts && d->style == p->disk.d.style && !strcmp(d->guid, p->disk.d.guid)
                 && s->now.x[i].seq == p->target.x.seq && !strcmp(d->serial, p->target.d.serial) && d->size == p->target.d.size
                 && s->now.x[i].parts[k].has_fs && !strcmp(s->now.x[i].parts[k].id, from.id) && !strcmp(s->now.x[i].parts[k].uuid, from.uuid);
        for (int n = 0; same && n < d->n_parts; n++) {
            const DiskPartInfo *a = &d->parts[n], *b = &p->disk.d.parts[n];
            same = a->start == b->start && a->length == b->length && !strcasecmp(a->guid, b->guid) && !strcmp(a->type, b->type);
        }
        /* the kernel can still remove all partitions and add them again, so the table must stay for a time. A guard comes before each write */
        if (same && !asked) { asked = true; lx_val_free(plain_call(s, s->now.x[i].parts[k].obj, "Block", "Rescan")); same = false; }
        if (!same) since = 0;
        else if (!since) since = plat_ticks_ms();
        if (same && plat_ticks_ms() - since > 2000) {
            if (!keep_disk(&p->disk, d, &s->now.x[i])) return fail(s, "engine", "There is not sufficient memory.");
            p->part = k;
            p->px = s->now.x[i].parts[k];
            break;
        }
        if (plat_ticks_ms() > until) { warning(s, "The copy is complete, but the last partition keeps its size."); return DONE; }
    }
    p->was_mounted = p->put_on = p->take_off = false;
    p->size = grow.to;
    if (p->disk.d.parts[p->part].mount[0] && (e = take_off(s, &p->disk, last.start, false)) != DONE) return e;
    if ((e = check_fs(s)) != DONE || (e = size_part(s)) != DONE || (e = size_fs(s, 0)) != DONE) return e;
    end_step(s);
    return DONE;
}

static void do_apply(S *s, const JsonNode *j) {
    static End (*const RUN[])(S *) = { run_format, run_label, run_letter, run_create, run_delete, run_resize, run_setup, run_clone, run_backup, run_restore, run_repair };
    _Static_assert(sizeof RUN / sizeof *RUN == OP_NONE, "one function for each op");
    uint64_t n = 0;
    Plan *p = &s->plan;
    if (!number(j, "plan", &n) || !p->number || n != (uint64_t)p->number) { fail(s, "protocol", "This is not the newest plan, or it was used before."); return; }
    p->number = 0;                                     /* one time only */
    if (!p->can_apply) { fail(s, "check", "A check of this plan failed."); return; }
    uint64_t t0 = plat_ticks_ms();
    s->step = 0;
    s->sent_at = 0;
    End e = RUN[p->op](s);
    LxText t = { 0 };
    if (e == DONE) lx_put(&t, "{\"id\":%d,\"event\":\"done\",\"seconds\":%.1f}", s->id, (double)(plat_ticks_ms() - t0) / 1000);
    else if (e == STOPPED) lx_put(&t, "{\"id\":%d,\"event\":\"stopped\",\"resumable\":false}", s->id);
    if (e != FAILED) emit(s, &t);
    plan_clear(p);
}

static void do_health(S *s, const JsonNode *j) {
    static const char *const W[] = { "none", "good", "watch", "failing" };
    char why[300];
    int i = -1;
    uint32_t err;
    if (!refresh(s)) { fail(s, "io", "UDisks2 does not answer."); return; }
    if (!asked_disk(s, json_get(j, "disk"), &i, why, sizeof why)) { fail(s, "identity", why); return; }
    char drive[200];
    snprintf(drive, sizeof drive, "%s", s->now.x[i].drive);
    if (drive[0]) {                                    /* new values from the disk. An error leaves the old ones */
        job_names(s, drive, NULL, NULL);
        s->quiet = true;                               /* a plan can be on the screen: its values stay as they are */
        LxVal *v = plain_call(s, drive, !strncmp(s->now.list->disks[i].path, "/dev/nvme", 9) ? "NVMe.Controller" : "Drive.Ata", "SmartUpdate");
        s->quiet = false;
        lx_val_free(v);
    }
    LxVal *r = lx_ud_objects(s->bus, &err);
    DiskHealth h;
    lx_disk_health(s->bus, lx_at(r, 0), drive, &h);
    lx_val_free(r);
    LxText t = { 0 };
    lx_put(&t, "{\"id\":%d,\"event\":\"health\",\"level\":\"%s\",\"detailed\":%s,\"needs_admin\":false,\"celsius\":%d,\"wear_percent\":%d,\"hours\":%lld,\"bad_sectors\":%lld,"
           "\"media_errors\":%lld,\"unsafe_stops\":%lld,\"bytes_written\":%lld,\"reason\":", s->id, W[h.level], h.detailed ? "true" : "false", h.celsius, h.wear_percent, (long long)h.hours,
           (long long)h.bad_sectors, (long long)h.media_errors, (long long)h.unsafe_stops, (long long)h.bytes_written);
    lx_put_json(&t, h.reason);
    lx_put(&t, "}");
    emit(s, &t);
}

static void handle(S *s, const char *line) {
    JsonNode *j = json_parse(line, strlen(line));
    const char *req = json_get_str(j, "req");
    double id = json_get_num(j, "id", 0);
    s->id = id >= -2147483647.0 && id <= 2147483647.0 ? (int)id : 0;
    s->said_error = false;
    s->stop = false;
    if (!j || j->type != JSON_OBJECT || !req) fail(s, "protocol", "The line is not a request.");
    else if (json_get_num(j, "v", 0) != 1) fail(s, "protocol", "The version of the protocol is not known.");
    else if (!strcmp(req, "plan")) do_plan(s, j);
    else if (!strcmp(req, "apply")) do_apply(s, j);
    else if (!strcmp(req, "resume")) fail(s, "unsupported", "Linux has no jobs that continue later.");
    else if (!strcmp(req, "stop")) fail(s, "protocol", "No job is in work.");
    else if (!strcmp(req, "status")) {
        LxText t = { 0 };
        lx_put(&t, "{\"id\":%d,\"event\":\"status\",\"job\":null}", s->id);
        emit(s, &t);
    } else if (!strcmp(req, "health")) do_health(s, j);
    else if (!strcmp(req, "close")) {
        pthread_mutex_lock(&s->lock);
        s->closing = true;
        pthread_mutex_unlock(&s->lock);
    } else fail(s, "protocol", "The request is not known.");
    if (s->said_error) error_for(s, s->id, s->fail_code, s->fail_text);
    json_free(j);
}

/* ---- the thread and the interface ---- */

static void release(S *s) {
    pthread_mutex_lock(&s->lock);
    bool last = --s->refs == 0;
    pthread_mutex_unlock(&s->lock);
    if (!last) return;
    for (Line *l; (l = pop(&s->in)) != NULL; ) drop_line(l);
    for (Line *l; (l = pop(&s->out)) != NULL; ) free(l);
    pthread_mutex_destroy(&s->lock);
    pthread_cond_destroy(&s->in_cond);
    pthread_cond_destroy(&s->out_cond);
    free(s);
}
static void *run(void *arg) {
    S *s = arg;
    LxText t = { 0 };
    LxVal *r = NULL;
    char version[64] = "";
    uint32_t err;
    s->plan.part = -1;
    r = lx_ud_objects(s->bus, &err);
    if (r) snprintf(version, sizeof version, "%.40s", lx_text(lx_get(lx_get(lx_at(r, 0), UD_PATH "/Manager"), UD_NAME ".Manager"), "Version"));
    lx_val_free(r);
    lx_put(&t, "{\"v\":1,\"event\":\"ready\",\"engine\":");
    LxText e = { 0 };
    lx_put(&e, "UDisks2 %s", version);
    lx_put_json(&t, e.s ? e.s : "UDisks2");
    free(e.s);
    lx_put(&t, ",\"ops\":[");
    for (int i = 0; i < OP_NONE; i++) lx_put(&t, "%s\"%s\"", i ? "," : "", op_words[i]);
    lx_put(&t, "]}");
    emit(s, &t);
    for (;;) {
        struct timespec at;
        clock_gettime(CLOCK_REALTIME, &at);
        at.tv_sec++;
        pthread_mutex_lock(&s->lock);
        if (!s->in.first && !s->closing) pthread_cond_timedwait(&s->in_cond, &s->lock, &at);
        bool end = s->closing;
        Line *l = end ? NULL : pop(&s->in);
        pthread_mutex_unlock(&s->lock);
        if (end) break;
        if (l) { handle(s, l->text); drop_line(l); continue; }
        /* old signals would fill the memory */
        if (!lx_dbus.connection_read_write(s->bus, 0)) { error_for(s, 0, "io", "The connection to UDisks2 ended."); break; }
        for (LxMsg *m; (m = lx_dbus.connection_pop_message(s->bus)) != NULL; ) lx_dbus.message_unref(m);
    }
    plan_clear(&s->plan);
    lx_disks_free(&s->now);
    lx_dbus_close(s->bus);
    pthread_mutex_lock(&s->lock);
    s->ended = true;
    pthread_cond_broadcast(&s->out_cond);
    pthread_mutex_unlock(&s->lock);
    release(s);
    return NULL;
}

PlatDiskSession *plat_disks_session(void *owner, uint32_t *err) {
    uint32_t none;
    if (!err) err = &none;
    *err = 0;
    LxBus *bus = lx_dbus_system();
    LxVal *r = bus ? lx_ud_objects(bus, err) : NULL;
    if (!r) { if (!*err) *err = PLAT_ERR_NOT_SUPPORTED; lx_dbus_close(bus); return NULL; }
    lx_val_free(r);
    S *s = calloc(1, sizeof *s);
    pthread_t t;
    if (!s) { *err = PLAT_ERR_NOT_ENOUGH_MEMORY; lx_dbus_close(bus); return NULL; }
    LxBusError e;
    lx_dbus.error_init(&e);
    lx_dbus.bus_add_match(bus, "type='signal',sender='" UD_NAME "',path_namespace='" UD_PATH "'", &e);
    lx_dbus.error_free(&e);
    pthread_mutex_init(&s->lock, NULL);
    pthread_cond_init(&s->in_cond, NULL);
    pthread_cond_init(&s->out_cond, NULL);
    s->refs = 2;
    s->owner = owner;
    s->bus = bus;
    if (pthread_create(&t, NULL, run, s)) {
        *err = PLAT_ERR_NOT_ENOUGH_MEMORY;
        lx_dbus_close(bus);
        s->refs = 1;
        release(s);
        return NULL;
    }
    pthread_detach(t);
    return s;
}
bool plat_disks_send(PlatDiskSession *s, const char *line) {
    if (!s || !line || strlen(line) > 65536 || strchr(line, '\n')) return false;
    pthread_mutex_lock(&s->lock);
    bool ok = !s->ended && !s->closing && push(&s->in, line);
    pthread_cond_signal(&s->in_cond);
    pthread_mutex_unlock(&s->lock);
    return ok;
}
int plat_disks_receive(PlatDiskSession *s, char *buf, int cap, uint32_t ms) {
    struct timespec at;
    if (!s || cap <= 0) return -1;
    clock_gettime(CLOCK_REALTIME, &at);
    at.tv_sec += ms / 1000;
    at.tv_nsec += (long)(ms % 1000) * 1000000;
    if (at.tv_nsec >= 1000000000) { at.tv_sec++; at.tv_nsec -= 1000000000; }
    pthread_mutex_lock(&s->lock);
    while (!s->out.first && !s->ended)
        if (pthread_cond_timedwait(&s->out_cond, &s->lock, &at)) break;
    Line *l = pop(&s->out);
    bool ended = s->ended;
    pthread_mutex_unlock(&s->lock);
    if (!l) return ended ? -1 : 0;
    snprintf(buf, (size_t)cap, "%s", l->text);         /* a longer line is not valid JSON then, and the reader refuses it */
    free(l);
    return 1;
}
void plat_disks_close(PlatDiskSession *s) {
    if (!s) return;
    pthread_mutex_lock(&s->lock);
    s->closing = true;
    pthread_cond_signal(&s->in_cond);
    pthread_mutex_unlock(&s->lock);
    release(s);
}
