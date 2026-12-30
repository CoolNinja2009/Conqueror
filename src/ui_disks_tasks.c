/* ui_disks_tasks.c: the page Backup of the Disks view: saved backup jobs, their schedule, their runs, and the versions of a backup with the
 * restore of single files (docs/plans/m24-disk-suite.md, stage 7). The model is disk_tasks.c. ConquerorDisk does the work: `backup_...` for
 * files, and the page Images (ui_images.c) for an image.
 *
 * The jobs are in the file `backups.json` of the state folder. More than one window can be open, so each change reads the file first, and
 * only the window that has `backups.lock` starts jobs by itself. A job never raises the question for administrator rights by itself. It
 * waits, and a message tells about it. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>
#include <ctype.h>

#include "copy_jobs.h"
#include "db.h"
#include "disk_tasks.h"
#include "plat/plat_session.h"
#include "ui_commands.h"
#include "ui_disks_sample.h"
#include "ui_net.h"
#include "util.h"
#include "words.h"
#include "plat/plat_file.h"
#include "plat/plat_http.h"
#include "plat/plat_launch.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)
#define ROW_H 28.0f
#define PAGE 500
#define IC_ARCHIVE 0xE7B8u
#define IC_CLOCK 0xE823u

typedef enum Kind { K_NONE = 0, K_EDIT, K_PASS, K_DELETE, K_OPEN } Kind;
typedef enum Phase { R_NONE = 0, R_MAKE, R_CHECK, R_PLAN, R_RULES } Phase;

typedef struct Version { char id[80]; int64_t made; uint64_t files, bytes, fresh, failed; bool complete, damaged; } Version;
typedef struct Item { char *name, *path; uint64_t size; int64_t time; char kind; bool on; } Item;    /* kind: 0 file, 1 folder, 2 link */
typedef enum View { V_VERSIONS = 0, V_FILES, V_HISTORY, V_CHANGES } View;

/* What a worker knows about the folders of the jobs: a drive that is away can block a call for a long time. */
typedef struct Seek { PlatThread *thread; PlatAtomic done; int n; char id[TASK_MOST][17]; wchar_t *path[TASK_MOST]; bool there[TASK_MOST]; } Seek;
typedef struct Post { PlatThread *thread; PlatAtomic done; char url[500]; char *json; bool ok; } Post;

static struct {
    DiskTasks l;
    bool loaded;
    PlatFile *lock;                    /* this window starts the jobs */
    double next;
    Seek *look;
    char seen[TASK_MOST][17]; bool there[TASK_MOST], came[TASK_MOST]; int n_seen;     /* came: the drive connected, and the job did not look at it yet */
    char told[TASK_MOST][17]; int n_told;      /* a message told that this job waits */
    Post *post;
    double off_at;                     /* the PC turns off at this time */
    DiskRead *close;                    /* the program lets go of a store */
} T;
/* The one job in work. */
static struct {
    char id[17];
    Phase phase;
    DiskRead *read;
    bool image, full, paused, by_hand, off, flow;
    DiskReadInfo i;
    char password[128], bad[300], file[2300];
    JsonNode *done;
} R;
static struct {
    Kind kind;
    DiskTask t;
    bool fresh, more, up, stick;
    char error[300], password[128], again[128];
    bool confirmed;                    /* the program */
    int disk;
} S;
static struct {
    char store[2300], name[100], title[260], password[128];
    bool locked, listed, restoring, good;
    View view;
    DiskRead *read;
    DiskReadInfo i;
    Version *v; int n_v, at;
    Item *f; int n_f, total;
    char folder[4096], file[4096];     /* the open folder, and the file of V_HISTORY */
    char error[300], result[300];
    bool ask_back;
} B;

/* ---- the file of the jobs -------------------------------------------------------------------------------------------------------- */

static int64_t clock_ms(void) { return db_now(); }
static void new_id(char out[17]) {
    uint8_t b[8] = { 0 };
    plat_random(b, sizeof b);
    for (int i = 0; i < 8; i++) snprintf(out + i * 2, 3, "%02x", b[i]);
}
static bool state_file(const wchar_t *leaf, wchar_t *out, int cap) {
    static wchar_t dir[ADDR_MAX];
    dir[0] = 0;
    db_state_dir(dir, ADDR_MAX);
    return dir[0] && path_join(out, cap, dir, leaf);
}
static char *read_text(const wchar_t *path, uint64_t most) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    uint64_t n = 0;
    char *s = f && plat_file_size(f, &n) && n <= most ? malloc((size_t)n + 1) : NULL;
    if (s && !plat_file_read_all(f, s, (size_t)n)) { free(s); s = NULL; }
    if (s) s[n] = 0;
    if (f) plat_file_close(f);
    return s;
}
#ifdef CONQUEROR_DEV_TOOLS
static void sample_fill(void) {
    static const char json[] = "{\"conqueror_jobs\":1,\"jobs\":["
        "{\"id\":\"00000000000000a1\",\"kind\":\"files\",\"name\":\"Documents\",\"sources\":[\"C:\\\\Users\\\\Alex\\\\Documents\",\"C:\\\\Users\\\\Alex\\\\Pictures\"],\"to\":\"E:\\\\Backup\",\"keep\":[5,14,8,12,0],\"when\":\"daily\",\"hour\":20,\"made\":1797000000000,\"last\":1798050000000,\"result\":1,\"note\":\"18,204 files are backed up. 212 MB were new.\"},"
        "{\"id\":\"00000000000000a2\",\"kind\":\"image\",\"name\":\"Windows\",\"disk\":\"Samsung SSD 980 PRO 1TB\",\"serial\":\"S5GXNX0T\",\"size\":\"1000204886016\",\"to\":\"E:\\\\Images\",\"full_every\":8,\"keep\":[3,0,4,3,0],\"when\":\"weekly\",\"days\":1,\"hour\":11,\"connect\":true,\"made\":1797000000000,\"last\":1797600000000,\"result\":2,\"note\":\"Some sectors can't be read.\"},"
        "{\"id\":\"00000000000000a3\",\"kind\":\"files\",\"name\":\"Photos to the NAS\",\"sources\":[\"D:\\\\Photos\"],\"to\":\"N:\\\\Backup\",\"keep\":[0,0,0,0,0],\"when\":\"hand\",\"locked\":true,\"made\":1797000000000}]}";
    if (!disks_sample_has("empty")) tasks_read(&T.l, json);
    if (disks_sample_has("shutdown") && T.l.n) T.l.v[0].when = TASK_SHUTDOWN;
}
#endif
static void load(void) {
    static wchar_t path[ADDR_MAX];
    T.loaded = true;
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) { if (!T.l.n) sample_fill(); return; }
#endif
    if (!state_file(L"backups.json", path, ADDR_MAX)) return;
    char *s = read_text(path, 8u << 20);
    if (s) {
        DiskTasks n = { 0 };
        if (tasks_read(&n, s)) { tasks_free(&T.l); T.l = n; } else tasks_free(&n);
    }
    free(s);
}
static bool save(void) {
    static wchar_t path[ADDR_MAX], part[ADDR_MAX];
    if (dk_sample()) return true;
    char *s = tasks_write(&T.l, false);
    bool ok = s && state_file(L"backups.json", path, ADDR_MAX) && state_file(L"backups.json.new", part, ADDR_MAX);
    if (ok) {
        PlatFile *f = plat_file_open(part, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
        ok = f && plat_file_write_all(f, s, strlen(s)) && plat_file_flush(f);
        if (f) plat_file_close(f);
        ok = ok && plat_move(part, path, PLAT_MOVE_REPLACE | PLAT_MOVE_WRITE_THROUGH);
    }
    free(s);
    if (!ok) app_toast("Couldn't save the backup jobs. Check the free space.");
    return ok;
}
static DiskTask *task_of(const char *id) { return id[0] ? tasks_of(&T.l, id) : NULL; }
static DiskTask *task_fresh(const char *id) { load(); return task_of(id); }      /* also the changes of another window */

/* ---- after a job ---------------------------------------------------------------------------------------------------------------------- */

static unsigned post_run(void *arg) {
    Post *p = arg;
    int status;
    p->ok = plat_http_post_json(p->url, "Conqueror", p->json, 15000, &status);
    plat_atomic_set(&p->done, 1);
    app_wake();
    return 0;
}
static void post_free(void) {
    if (!T.post) return;
    if (T.post->thread) { plat_thread_join(T.post->thread, PLAT_FOREVER); plat_thread_free(T.post->thread); }
    free(T.post->json);
    free(T.post);
    T.post = NULL;
}
static void post_start(const DiskTask *t) {
    if (!t->web[0] || dk_sample()) return;
    post_free();
    Post *p = calloc(1, sizeof *p);
    if (!p) return;
    snprintf(p->url, sizeof p->url, "%s", t->web);
    p->json = task_web_text(t, "");           /* the name of the PC stays here */
    p->thread = p->json ? plat_thread_start(post_run, p) : NULL;
    if (!p->thread) { free(p->json); free(p); return; }
    T.post = p;
}
/* The same end, for the paired computers: only the name of the job and its result. */
static void notice_send(const DiskTask *t) {
    char text[TASK_NOTICE_MAX + 1];
    if (!dk_sample() && task_notice_text(NOTICE_BACKUP, t->name, t->result, text, sizeof text)) ui_net_notice(text);
}
/* What the user confirmed: the size and the time of the program. Another program at the same path does not start. */
static bool program_mark(const char *path, char *out, size_t cap) {
    wchar_t *w = w_dup_u8(path);
    PlatStat s = { 0 };
    bool ok = w && plat_stat(w, &s) && !(s.attrs & PLAT_ATTR_DIRECTORY);
    if (ok) snprintf(out, cap, "%llu-%llu", (unsigned long long)s.size, (unsigned long long)s.written);
    free(w);
    return ok;
}
static void program_start(const DiskTask *t) {
    char mark[80];
    if (!t->program[0] || dk_sample()) return;
    if (!program_mark(t->program, mark, sizeof mark) || strcmp(mark, t->program_mark)) { app_toast("%s changed, so it didn't start. Confirm it again in the job.", t->program); return; }
    wchar_t *w = w_dup_u8(t->program);
    if (w && !plat_launch_open(w, NULL)) app_toast("Couldn't start %s.", t->program);
    free(w);
}
static void told_drop(const char *id) {
    for (int i = 0; i < T.n_told; i++) if (!strcmp(T.told[i], id)) { memmove(&T.told[i], &T.told[i + 1], (size_t)(--T.n_told - i) * sizeof *T.told); return; }
}
static bool tell_once(const char *id) {
    for (int i = 0; i < T.n_told; i++) if (!strcmp(T.told[i], id)) return false;
    if (T.n_told < TASK_MOST) snprintf(T.told[T.n_told++], sizeof *T.told, "%s", id);
    return true;
}
static void show_button(void) { app.toast_cmd = UC_DISKS_BACKUPS; app.toast_cmd_label = "Show"; }

static void store_release(void);
static void run_drop(void) {
    disk_read_free(R.read);
    json_free(R.done);
    memset(&R, 0, sizeof R);
}
/* The end of the full job: the backup, and the rules for the old ones. */
static void run_over(void) {
    DiskTask *t = task_of(R.id);
    bool off = R.off;
    if (t) {
        bool good = t->result == TASK_GOOD;
        if (R.phase != R_CHECK) {
            if (good) program_start(t);
            post_start(t);
            notice_send(t);
        }
        if (R.flow) off = false;
        else if (!(ui_disks_shown() && dk_page_now() == DK_BACKUP)) { app_toast("%s: %s", t->name, t->note); show_button(); }
        if (off && good && t->off) { T.off_at = bare_time() + 60; ui_cmd(UC_DISKS_BACKUPS, active_tab()); }
    }
    run_drop();
    if (S.kind != K_OPEN) store_release();
}
static void run_failed(const char *why) {
    DiskTask *t = task_fresh(R.id);
    if (t) { task_failed(t, why, clock_ms()); save(); }
    run_over();
}

/* ---- a run ------------------------------------------------------------------------------------------------------------------------------ */

static DiskRead *ask(const char *op, char *args) {           /* args can have a password */
    DiskRead *r = NULL;
    if (!args) return NULL;
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) r = disks_sample_read(op, NULL, NULL, args, app_wake); else
#endif
    r = !strncmp(op, "backup_", 7) ? disk_copy_start(op, args, app_wake) : disk_image_start(op, args, app_wake);
    memset(args, 0, strlen(args));
    free(args);
    return r;
}
static const char *fail_text(const DiskReadInfo *i) {
    if (!strcmp(i->code, "busy")) return "Another Conqueror window uses the copies. Close it, then try again.";
    if (!strcmp(i->code, "engine")) return disks_can_read(false) ? "The backup program stopped. Try again." : "The program that makes backups isn't here. Install Conqueror again.";
    if (!strcmp(i->code, "other_store")) return "This drive has another backup. Connect the drive of this job.";
    if (!strcmp(i->code, "gone") || !strcmp(i->code, "not_store")) return "The backup isn't on this drive any more. Select Back up to start a new one.";
    if (!strcmp(i->code, "password")) return "That's not the password of this backup.";
    return i->message[0] ? i->message : "That didn't work.";
}
static int utc_offset(void) {
    PlatDate a, b;
    uint64_t now = plat_time_now(), x = 0, y = 0;
    if (!plat_time_to_local(now, &a) || !plat_time_to_utc(now, &b) || !plat_time_from_utc(&a, &x) || !plat_time_from_utc(&b, &y)) return 0;
    return (int)(((int64_t)x - (int64_t)y) / 600000000);
}
static const char *pass(void) { return R.password[0] ? R.password : NULL; }

static void rules_start(void) {
    DiskTask *t = task_of(R.id);
    char *a = t ? task_prune_args(t, pass(), NULL, utc_offset()) : NULL;
    if (!a) { run_over(); return; }
    R.phase = t->kind == TASK_FILES ? R_RULES : R_PLAN;
    disk_read_free(R.read);
    R.read = ask(t->kind == TASK_FILES ? "backup_prune" : "image_prune_plan", a);
    if (!R.read) run_over();
}
static void image_done(void *ctx, bool good, const char *code, const char *text, const JsonNode *done);
/* False: it can't start, and `why` tells the reason. */
static bool image_start(DiskTask *t, char *why, size_t cap) {
    bool part[TASK_PARTS * 4];
    char dir[2300];
    const DiskList *l = dk_list();
    int at = task_find(t, l, part);
    if (!l) { snprintf(why, cap, "Disks isn't ready yet. Try again."); return false; }
    if (at == -1) { snprintf(why, cap, "The disk isn't connected."); return false; }
    if (at == -2) { snprintf(why, cap, "The partitions of the disk changed. Choose them again in the job."); return false; }
    ImageAsk *a = calloc(1, sizeof *a);
    if (!a || !task_folder(t, dir, sizeof dir)) { free(a); snprintf(why, cap, "Couldn't start. Try again."); return false; }
    image_ask_init(a);
    image_ask_disk(a, &l->disks[at], NULL);
    for (int i = 0; t->disk.n && i < IMAGE_ASK_PARTS && i < (int)countof(part); i++) a->part[i] = part[i];
    snprintf(a->folder, sizeof a->folder, "%.2047s", dir);
    task_image_name(t, clock_ms(), a->name, sizeof a->name);
    a->format = IMAGE_CQ;
    snprintf(a->password, sizeof a->password, "%s", R.password);
    snprintf(a->again, sizeof a->again, "%s", R.password);
    R.full = R.full || task_image_full(t);
    if (!R.full) snprintf(a->base, sizeof a->base, "%s", t->base);
    image_ask_target(a, R.file, sizeof R.file);
    if (!dk_sample()) { wchar_t *w = w_dup_u8(dir); if (w) plat_make_dirs(w); free(w); }
    R.image = true;
    bool ok = dk_image_task(a, image_done, NULL);
    image_ask_free(a);
    free(a);
    if (!ok) { R.image = false; snprintf(why, cap, "Couldn't start. Try again."); }
    return ok;
}
static void image_done(void *ctx, bool good, const char *code, const char *say, const JsonNode *done) {
    (void)ctx;
    char why[300];
    DiskTask *t = task_fresh(R.id);
    R.image = false;
    if (!t) { run_drop(); return; }
    /* No increment is possible, for example after a change of the partitions or when the earlier image is gone: a full image. */
    if (!good && !R.full && (!strcmp(code, "base") || !strcmp(code, "parent_gone") || !strcmp(code, "parent_changed") || !strcmp(code, "gone") || !strcmp(code, "not_found"))) {
        R.full = true;
        if (image_start(t, why, sizeof why)) return;
        run_failed(why);
        return;
    }
    if (!good && !done) { run_failed(say); return; }
    const JsonNode *c = json_get(done, "checked");
    t->last = clock_ms();
    t->result = good ? TASK_GOOD : TASK_PART;
    snprintf(t->note, sizeof t->note, "%s", say);
    snprintf(t->base, sizeof t->base, "%s", R.file);
    t->small = R.full ? 0 : t->small + 1;
    if (good && c && c->type == JSON_TRUE) task_checked(t, json_get_str(done, "uuid"));
    save();
    if (good) rules_start(); else run_over();          /* after a bad image, all old ones stay */
}

static bool run_begin(DiskTask *t, Phase p, const char *password, bool by_hand, char *why, size_t cap) {
    if (R.phase) { snprintf(why, cap, "Another backup is running. Wait until it finishes."); return false; }
    memset(&R, 0, sizeof R);
    snprintf(R.id, sizeof R.id, "%s", t->id);
    snprintf(R.password, sizeof R.password, "%s", password ? password : "");
    R.phase = p;
    R.by_hand = by_hand;
    R.off = p == R_MAKE;
    told_drop(t->id);
    if (p == R_MAKE && t->kind == TASK_IMAGE) {
        if (image_start(t, why, cap)) return true;
        run_drop();
        return false;
    }
    char *a = NULL;
    if (p == R_MAKE) a = task_args(t, pass(), !by_hand);
    else {
        char dir[2300];
        char *q = task_folder(t, dir, sizeof dir) ? image_quote(dir) : NULL, *w = R.password[0] ? image_quote(R.password) : NULL;
        size_t n = (q ? strlen(q) : 0) + (w ? strlen(w) : 0) + 80;
        if (q && (a = malloc(n)) != NULL) snprintf(a, n, "{\"store\":%s%s%s,\"read\":\"all\"}", q, w ? ",\"password\":" : "", w ? w : "");
        if (w) memset(w, 0, strlen(w));
        free(q);
        free(w);
    }
    R.read = ask(p == R_MAKE ? "backup_run" : "backup_check", a);
    if (!R.read) { run_drop(); snprintf(why, cap, "Couldn't start. Try again."); return false; }
    return true;
}
static void run_stop(void) {
    if (R.image) dk_image_task_stop(); else if (R.read) disk_read_stop(R.read);
}
static void run_step(void) {
    if (!R.phase || !R.read) return;
    DiskReadInfo i;
    for (JsonNode *o; (o = disk_read_row(R.read)) != NULL; json_free(o)) {
        const char *s = json_get_str(o, "text"), *p = json_get_str(o, "path"), *act = json_get_str(o, "action");
        DiskTask *j = R.phase == R_RULES && act && !strcmp(act, "joined") ? task_fresh(R.id) : NULL;
        if (j) { task_checked(j, json_get_str(o, "uuid")); save(); }      /* the engine checked the joined image, and it has a new UUID */
        if (s && !R.bad[0] && R.phase != R_PLAN) snprintf(R.bad, sizeof R.bad, "%s%s%s", p ? p : "", p && *p ? ": " : "", s);
    }
    disk_read_info(R.read, &i);
    R.i = i;
    if (i.state < DISK_READ_DONE) return;
    DiskTask *t = task_fresh(R.id);
    const JsonNode *o = i.state == DISK_READ_DONE ? disk_read_result(R.read) : NULL;
    if (!t) { run_drop(); return; }
    switch (R.phase) {
    case R_MAKE:
        if (o) {
            task_end(t, o, clock_ms());
            if (t->result == TASK_PART && R.bad[0]) { size_t n = strlen(t->note); snprintf(t->note + n, sizeof t->note - n, " %s", R.bad); }
            save();
            if (t->result == TASK_GOOD) rules_start(); else run_over();       /* after an incomplete backup, all old ones stay */
        } else if (i.state == DISK_READ_STOPPED) run_failed("Stopped. The earlier backups are still there.");
        else if (!strcmp(i.code, "busy") && !R.by_hand) run_drop();      /* another window works. The job stays due */
        else run_failed(fail_text(&i));
        break;
    case R_CHECK: {
        const char *r = json_get_str(o, "result");
        char n[40];
        if (i.state == DISK_READ_STOPPED) { run_drop(); break; }
        disk_number_text(n, sizeof n, (uint64_t)json_get_num(o, "versions", 0));
        if (!o) snprintf(t->note, sizeof t->note, "%s", fail_text(&i));
        else if (r && !strcmp(r, "ok")) snprintf(t->note, sizeof t->note, "All files of all %s backups are right.", n);
        else snprintf(t->note, sizeof t->note, "This backup is damaged. %s", R.bad);
        t->result = r && !strcmp(r, "ok") ? TASK_GOOD : TASK_PART;
        save();
        run_over();
        break;
    }
    case R_PLAN: {
        const char *p = json_get_str(o, "plan");
        char *a = p && json_get_num(o, "remove", 0) + json_get_num(o, "joins", 0) > 0 ? task_prune_args(t, pass(), p, utc_offset()) : NULL;
        disk_read_free(R.read);
        R.phase = R_RULES;
        R.read = a ? ask("image_prune", a) : NULL;
        if (!R.read) run_over();
        break;
    }
    case R_RULES:                      /* the new backup is good, whatever happened to the old ones */
        if (!o && i.state != DISK_READ_STOPPED) {
            size_t n = strlen(t->note);
            snprintf(t->note + n, sizeof t->note - n, " Old backups couldn't be removed: %s", fail_text(&i));
            save();
        }
        run_over();
        break;
    default: run_drop();
    }
}

/* ---- the schedule --------------------------------------------------------------------------------------------------------------------------- */

static unsigned look_run(void *arg) {
    Seek *k = arg;
    uint32_t was = plat_quiet_errors_begin();
    for (int i = 0; i < k->n; i++) k->there[i] = k->path[i] && plat_attrs(k->path[i]) != PLAT_ATTR_INVALID;
    plat_quiet_errors_end(was);
    plat_atomic_set(&k->done, 1);
    app_wake();
    return 0;
}
static void look_free(Seek *k) {
    for (int i = 0; i < k->n; i++) free(k->path[i]);
    free(k);
}
static void look_start(void) {
    if (T.look || !T.l.n || dk_sample()) return;
    Seek *k = calloc(1, sizeof *k);
    if (!k) return;
    for (int i = 0; i < T.l.n && i < TASK_MOST; i++) {
        snprintf(k->id[k->n], sizeof *k->id, "%s", T.l.v[i].id);
        k->path[k->n++] = w_dup_u8(T.l.v[i].to);
    }
    k->thread = plat_thread_start(look_run, k);
    if (k->thread) T.look = k; else look_free(k);
}
static int seen_of(const char *id) {
    for (int i = 0; i < T.n_seen; i++) if (!strcmp(T.seen[i], id)) return i;
    return -1;
}
static bool is_there(const DiskTask *t) {
    if (dk_sample()) return t->to[0] != 'N';
    int i = seen_of(t->id);
    return i < 0 || T.there[i];
}
/* Starts a job without the user. A job that needs an answer waits, and one message tells about it. */
static void auto_start(DiskTask *t) {
    char why[300];
    bool rights = t->kind == TASK_IMAGE && !dk_rights();
    if (t->locked || rights) {
        if (tell_once(t->id)) { app_toast(t->locked ? "The backup \"%s\" is due. It needs its password." : "The backup \"%s\" is due. It needs administrator rights.", t->name); show_button(); }
        return;
    }
    if (t->kind == TASK_IMAGE && !dk_list()) return;       /* later */
    if (!run_begin(t, R_MAKE, NULL, false, why, sizeof why) && tell_once(t->id)) { app_toast("%s: %s", t->name, why); show_button(); }
}
static void schedule_step(void) {
    if (dk_sample()) return;
    if (T.look) {
        if (!plat_atomic_get(&T.look->done)) return;
        Seek *k = T.look;
        T.look = NULL;
        plat_thread_join(k->thread, PLAT_FOREVER);
        plat_thread_free(k->thread);
        bool came[TASK_MOST] = { 0 };
        for (int i = 0; i < k->n; i++) { int s = seen_of(k->id[i]); came[i] = k->there[i] && (s < 0 || !T.there[s] || T.came[s]); }
        memcpy(T.came, came, sizeof T.came);
        for (int i = 0; i < k->n; i++) { snprintf(T.seen[i], sizeof *T.seen, "%s", k->id[i]); T.there[i] = k->there[i]; }
        T.n_seen = k->n;
        look_free(k);
    } else {
        double now = bare_time();
        if (T.next > now) return;
        T.next = now + 30;
        load();
        look_start();
        if (T.l.n) bare_wake_in(31);
        return;
    }
    if (R.phase || S.kind || dk_off_active()) return;
    if (!T.lock) {
        static wchar_t path[ADDR_MAX];
        if (state_file(L"backups.lock", path, ADDR_MAX)) T.lock = plat_file_open(path, PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_OPEN_ALWAYS);
        if (!T.lock) return;           /* another window does it */
    }
    int64_t now = clock_ms();
    for (int i = 0; i < T.l.n; i++) {
        DiskTask *t = &T.l.v[i];
        int s = seen_of(t->id);
        bool arrived = s >= 0 && T.came[s];
        bool due = task_due(t, now), waits = due && !is_there(t);
        if (waits) { if (tell_once(t->id)) { app_toast("The backup \"%s\" is due. It starts when you connect its drive.", t->name); show_button(); } continue; }
        if (!due && !(arrived && task_due_connect(t, now))) { if (s >= 0) T.came[s] = false; continue; }
        auto_start(t);
        if (s >= 0 && (t->kind != TASK_IMAGE || dk_list())) T.came[s] = false;
        if (R.phase) return;           /* one after the other */
    }
}

/* ---- "Back up, then turn off" (ui_disks_off.c) ------------------------------------------------------------------------------------------- */

static struct { char id[17]; int64_t last; } Off;
const DiskTasks *dk_backup_jobs(void) {
    static double at;
    if (!T.loaded || bare_time() - at > 2) { at = bare_time(); load(); }
    return &T.l;
}
void dk_backup_off_forget(void) { T.off_at = 0; if (R.phase) R.off = false; }
bool dk_backup_off_runs(void) {
    DiskTask *t = R.phase ? task_of(R.id) : NULL;
    return t && t->when == TASK_SHUTDOWN;
}
int dk_backup_off_start(const char *id, char *why, size_t cap) {
    DiskTask *t = task_fresh(id);
    if (!t) { snprintf(why, cap, "The job isn't there any more."); return -1; }
    if (R.phase && (strcmp(R.id, id) || R.phase == R_CHECK)) return 0;      /* another backup runs, or a check: after it */
    if (!R.phase) {
        if (t->locked) { snprintf(why, cap, "It needs its password. Start it in Disks first."); return -1; }
        if (t->kind == TASK_IMAGE && !dk_rights()) { snprintf(why, cap, "It needs administrator rights. Start it in Disks first."); return -1; }
        if (t->kind == TASK_IMAGE && !dk_list()) return 0;      /* later */
        Off.last = t->last;
        if (!run_begin(t, R_MAKE, NULL, false, why, cap)) return -1;
    } else Off.last = R.phase == R_MAKE ? t->last : -1;      /* -1: its backup is made, only the old ones go */
    snprintf(Off.id, sizeof Off.id, "%s", id);
    R.flow = true;
    R.off = false;
    return 1;
}
int dk_backup_off_state(char *why, size_t cap) {
    if (R.phase && !strcmp(R.id, Off.id)) return 0;
    DiskTask *t = task_of(Off.id);
    if (!t) { snprintf(why, cap, "The job isn't there any more."); return -1; }
    if (t->last == Off.last) { snprintf(why, cap, "Another Conqueror window does backups. Try again."); return -1; }
    if (t->result == TASK_GOOD) return 1;
    snprintf(why, cap, "%s", t->note);
    return -1;
}
void dk_backup_off_progress(char *out, size_t cap) {
    out[0] = 0;
    if (R.phase && R.i.files) {
        char n[40];
        disk_number_text(n, sizeof n, R.i.files);
        snprintf(out, cap, "%s files so far.", n);
    }
}

/* ---- the sheet of a job ------------------------------------------------------------------------------------------------------------------------- */

static void sheet_close(void) {
    task_free(&S.t);
    volatile char *p = S.password;
    for (size_t i = 0; i < sizeof S.password; i++) p[i] = 0;
    memset(&S, 0, sizeof S);
}
static void items_free(void) {
    for (int i = 0; i < B.n_f; i++) { free(B.f[i].name); free(B.f[i].path); }
    free(B.f);
    B.f = NULL;
    B.n_f = B.total = 0;
    B.listed = false;
}
static void close_step(void) {
    DiskReadInfo i;
    if (!T.close) return;
    for (JsonNode *o; (o = disk_read_row(T.close)) != NULL;) json_free(o);
    disk_read_info(T.close, &i);
    if (i.state >= DISK_READ_DONE) { disk_read_free(T.close); T.close = NULL; }
}
/* The program keeps a store open after a read, so an eject would fail. */
static void store_release(void) {
    if (dk_sample() || T.close) return;
    char *a = malloc(3);
    if (a) { memcpy(a, "{}", 3); T.close = ask("backup_close", a); }
}
static void backup_close(void) {
    disk_read_free(B.read);
    store_release();
    items_free();
    free(B.v);
    volatile char *p = B.password;
    for (size_t i = 0; i < sizeof B.password; i++) p[i] = 0;
    memset(&B, 0, sizeof B);
    S.kind = K_NONE;
}
bool dk_backup_open(void) { return S.kind != K_NONE; }
void dk_backup_free(void) { if (S.kind == K_OPEN) backup_close(); else if (S.kind) sheet_close(); }

static void edit_open(const DiskTask *t, TaskKind kind) {
    char id[17];
    sheet_close();
    S.kind = K_EDIT;
    if (t) { task_copy(&S.t, t); S.confirmed = t->program[0] != 0; return; }
    new_id(id);
    task_init(&S.t, kind, id, clock_ms());
    S.fresh = true;
    snprintf(S.t.name, sizeof S.t.name, "%s", kind == TASK_FILES ? "Documents" : "Windows");
    if (kind == TASK_IMAGE && dk_disk()) task_disk(&S.t, dk_disk(), NULL);
    char last[2048];
    if (!dk_sample() && db_get_text("backups.folder", last, sizeof last)) snprintf(S.t.to, sizeof S.t.to, "%s", last);
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) {
        S.more = disks_sample_has("more");
        snprintf(S.t.to, sizeof S.t.to, "E:\\Backup");
        if (kind == TASK_FILES) task_source(&S.t, "C:\\Users\\Alex\\Documents");
    }
#endif
}
static bool folder_pick(char *out, size_t cap) {
    static wchar_t dir[ADDR_MAX], from[ADDR_MAX];
    from[0] = 0;
    if (out[0]) w_from_u8(from, ADDR_MAX, out, -1);
    if (!shell_pick_folder(from[0] ? from : NULL, dir, ADDR_MAX)) return false;
    char *s = u8_dup_w(dir);
    bool ok = s && strlen(s) < cap;
    if (ok) snprintf(out, cap, "%s", s);
    free(s);
    return ok;
}
static void edit_save(void) {
    load();
    if (task_wrong(&S.t, &T.l, S.error, sizeof S.error)) return;
    if (S.t.program[0]) {
        if (!S.confirmed) { snprintf(S.error, sizeof S.error, "Confirm the program that starts after the backup."); return; }
        if (!program_mark(S.t.program, S.t.program_mark, sizeof S.t.program_mark)) { snprintf(S.error, sizeof S.error, "The program isn't there."); return; }
    } else S.t.program_mark[0] = 0;
    DiskTask *t = task_of(S.t.id), n;
    if (!task_copy(&n, &S.t)) { snprintf(S.error, sizeof S.error, "Couldn't save the job. Close some apps, then try again."); return; }
    if (t) {
        /* an image of another disk or in another folder starts with a full one. The state is the newest one of the file */
        bool same = !strcmp(t->to, n.to) && !strcmp(t->name, n.name) && t->disk.size == n.disk.size && !strcmp(t->disk.serial, n.disk.serial) && t->disk.n == n.disk.n && !memcmp(t->disk.start, n.disk.start, sizeof n.disk.start) && t->locked == n.locked;
        n.last = t->last; n.result = t->result;
        snprintf(n.note, sizeof n.note, "%s", t->note);
        snprintf(n.base, sizeof n.base, "%s", same ? t->base : "");
        n.small = same ? t->small : 0;
        snprintf(n.store, sizeof n.store, "%s", same ? t->store : "");
        memcpy(n.checked, t->checked, sizeof n.checked);
        n.n_checked = t->n_checked;
        if (t->when != n.when || t->hour != n.hour || t->minute != n.minute || t->days != n.days || t->day != n.day) n.made = clock_ms();     /* no run for a time that is over */
        task_free(t);
        *t = n;
    } else {
        if (T.l.n == TASK_MOST) { snprintf(S.error, sizeof S.error, "There are %d jobs. Remove one first.", TASK_MOST); task_free(&n); return; }
        DiskTask *v = realloc(T.l.v, (size_t)(T.l.n + 1) * sizeof *v);
        if (!v) { task_free(&n); return; }
        T.l.v = v;
        v[T.l.n++] = n;
    }
    if (!dk_sample()) db_set_text("backups.folder", S.t.to);
    if (save()) sheet_close();
}

static void note(const char *s) { bare_text(s, .font = app.font, .size = 12, .color = L.muted); }
static bool field(const char *id, const char *name, char *buf, size_t cap, const char *hint, float w, bool secret) {
    BareBox b = dk_field_box();
    bool sent = false;
    bare_column(.width = w > 0 ? w : BARE_GROW, .gap = 5) {
        text(name, 12, L.muted, false);
        BareState f = bare_input(buf, cap, .id = bare_id(id), .style = &b, .width = BARE_GROW, .caret = L.accent, .placeholder = hint, .label = name, .password = secret);
        sent = f.submitted;
    }
    return sent;
}
static const char *disk_chip(int i, char *b, size_t cap) { disk_title(&dk_list()->disks[i], b, cap); return b; }
static const char *when_chip(int i, char *b, size_t cap) { static const char *const s[] = { "By hand", "Each day", "Each week", "Each month", "Before turn-off" }; (void)b; (void)cap; return s[i]; }
static const char *full_chip(int i, char *b, size_t cap) { static const char *const s[] = { "Each time", "After 4", "After 8", "After 30" }; (void)b; (void)cap; return s[i]; }
static const char *part_chip(int i, char *b, size_t cap) { if (!i) return "Full disk"; disk_part_title(&dk_list()->disks[S.disk].parts[i - 1], b, cap); return b[0] ? b : "Partition"; }
static const char *const day_name[] = { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };

static void number(const char *id, const char *name, int *v, int lo, int hi) {
    char t[24];
    bare_row(.gap = 4, .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_GROUP, .label = name }) {
        if (ui_icon_button(BARE_IDI(id, 0), 0xE738, *v > lo, "Less").clicked) --*v;
        snprintf(t, sizeof t, "%d", *v);
        bare_row(.width = 30, .justify = BARE_CENTER) text(t, L.font, L.text, true);
        if (ui_icon_button(BARE_IDI(id, 1), IC_ADD, *v < hi, "More").clicked) ++*v;
        text(name, L.font, L.muted, false);
    }
}
static void edit_from(float w) {
    DiskTask *t = &S.t;
    text(t->kind == TASK_FILES ? "Back up" : "Disk", L.font, L.text, true);
    if (t->kind == TASK_FILES) {
        int gone = -1;
        for (int i = 0; i < t->n_sources && i < 40; i++) bare_row(.width = BARE_GROW, .height = 28, .gap = 9, .align = BARE_CENTER) {
            ui_icon(IC_FOLDER, 13, L.muted);
            bare_row(.width = BARE_GROW, .clip = true) text(t->source[i], L.font, L.text, false);
            if (ui_icon_button(BARE_IDI("bk_drop", (uint32_t)i), IC_CLOSE, true, "Remove from the list").clicked) gone = i;
        }
        if (gone >= 0) task_no_source(t, gone);
        bare_row(.gap = 8) {
            if (ui_button(BARE_ID("bk_dir"), IC_FOLDER, "Add folder", true, false).clicked) { char d[4096] = ""; if (folder_pick(d, sizeof d)) task_source(t, d); }
            if (ui_button(BARE_ID("bk_file"), IC_DOC, "Add files", true, false).clicked) {
                wchar_t **v = NULL;
                int n = shell_pick_files(NULL, L"Choose the files to back up", &v);
                for (int i = 0; i < n; i++) { char *s = u8_dup_w(v[i]); if (s) task_source(t, s); free(s); free(v[i]); }
                free(v);
            }
        }
        return;
    }
    const DiskList *l = dk_list();
    if (!l) { text("Reading the disks" ELL, L.font, L.muted, false); return; }
    bool part[TASK_PARTS * 4];
    int on = task_find(t, l, part), hit = dk_chips("bk_disk", "Disk", w, l->count, disk_chip, on < 0 ? -1 : on);
    if (hit >= 0) { task_disk(t, &l->disks[hit], NULL); on = hit; memset(part, 0, sizeof part); }
    if (on == -1 && t->disk.size) { char s[200]; snprintf(s, sizeof s, "%s isn't connected.", t->disk.name); note(s); }
    if (on < 0 || !l->disks[on].n_parts) return;
    S.disk = on;
    int p = 0;
    for (int i = 0; i < l->disks[on].n_parts && i < TASK_PARTS; i++) if (part[i]) p = i + 1;
    hit = dk_chips("bk_part", "Partition", w, (l->disks[on].n_parts < TASK_PARTS ? l->disks[on].n_parts : TASK_PARTS) + 1, part_chip, t->disk.n > 1 ? -1 : p);
    if (hit >= 0) task_disk(t, &l->disks[on], hit ? &l->disks[on].parts[hit - 1] : NULL);
}
static void edit_when(float w) {
    DiskTask *t = &S.t;
    text("When", L.font, L.text, true);
    int m = dk_chips("bk_when", "When", w, TASK_WHENS, when_chip, (int)t->when);
    if (m >= 0) t->when = (TaskWhen)m;
    if (t->when == TASK_WEEKLY) bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Days" })
        for (int i = 0; i < 7; i++) if (dk_chip(BARE_IDI("bk_day", (uint32_t)i), day_name[i], day_name[i], t->days >> ((i + 1) % 7) & 1, true, 0)) t->days ^= 1u << ((i + 1) % 7);
    if (t->when != TASK_BY_HAND && t->when != TASK_SHUTDOWN) bare_row(.gap = 16, .align = BARE_CENTER) {
        if (t->when == TASK_MONTHLY) number("bk_mday", "day", &t->day, 1, 28);
        number("bk_hour", "hour", &t->hour, 0, 23);
        int five = t->minute / 5;
        number("bk_min", "x 5 minutes", &five, 0, 11);
        if (five != t->minute / 5) t->minute = five * 5;
    }
    dk_check(BARE_ID("bk_connect"), "Also when its drive connects, once a day at most", &t->connect);
    char s[300];
    task_when_text(t, s, sizeof s);
    if (t->when == TASK_SHUTDOWN) note("It runs when you select Back up, then turn off. While Conqueror is open, the system also asks you before it turns off the PC.");
    else if (t->when != TASK_BY_HAND || t->connect) { size_t n = strlen(s); snprintf(s + n, sizeof s - n, ". It runs while Conqueror is open. A backup that was missed starts the next time."); note(s); }
}
static void edit_body(float w, float most) {
    DiskTask *t = &S.t;
    bare_column(.id = BARE_ID("bk_form"), .width = BARE_GROW, .height = BARE_FIT, .max_height = most, .scroll = BARE_SCROLL_Y, .gap = 14, .pad = { 0, 8, 0, 0 }) {
        bare_column(.width = BARE_GROW, .gap = 7) edit_from(w);
        bare_column(.width = BARE_GROW, .gap = 7) {
            text("Save to", L.font, L.text, true);
            bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
                ui_icon(IC_FOLDER, 14, L.muted);
                bare_row(.width = BARE_GROW, .clip = true) text(t->to[0] ? t->to : "No folder", L.font, t->to[0] ? L.text : L.muted, false);
                if (ui_button(BARE_ID("bk_to"), 0, "Choose" ELL, true, false).clicked) folder_pick(t->to, sizeof t->to);
            }
            field("bk_name", "Name", t->name, sizeof t->name, "", 0, false);
            char dir[2300], s[2500];
            if (task_folder(t, dir, sizeof dir)) { snprintf(s, sizeof s, "The backups go to %s.", dir); note(s); }
        }
        bare_column(.width = BARE_GROW, .gap = 7) edit_when(w);
        bare_column(.width = BARE_GROW, .gap = 7) {
            text("Old backups", L.font, L.text, true);
            bare_row(.gap = 14, .align = BARE_CENTER) { number("bk_last", "newest", &t->keep.last, 0, 99); number("bk_days", "days", &t->keep.days, 0, 99); if (w > 560) number("bk_weeks", "weeks", &t->keep.weeks, 0, 99); }
            bare_row(.gap = 14, .align = BARE_CENTER) { if (w <= 560) number("bk_weeks", "weeks", &t->keep.weeks, 0, 99); number("bk_months", "months", &t->keep.months, 0, 99); if (t->kind == TASK_FILES) number("bk_years", "years", &t->keep.years, 0, 99); }
            char s[300];
            task_keep_text(t, s, sizeof s);
            size_t n = strlen(s);
            snprintf(s + n, sizeof s - n, ". The last good one always stays.%s", t->kind == TASK_FILES ? " Backups of other PCs stay." : "");
            note(s);
        }
        if (ui_button(BARE_ID("bk_more"), S.more ? IC_CHEVRON_U : IC_CHEVRON_D, S.more ? "Fewer options" : "More options", true, false).clicked) S.more = !S.more;
        if (S.more) {
            if (t->kind == TASK_IMAGE) bare_column(.width = BARE_GROW, .gap = 7) {
                static const int every[] = { 0, 4, 8, 30 };
                text("Full image", L.font, L.text, true);
                int on = 0;
                for (int i = 0; i < 4; i++) if (t->full_every == every[i]) on = i;
                int m = dk_chips("bk_full", "Full image", w, 4, full_chip, on);
                if (m >= 0) t->full_every = every[m];
                note(t->full_every ? "Between two full images, each image has only what changed. It needs the ones before it." : "Each image is complete, and takes the most space.");
            } else bare_row(.width = BARE_GROW, .gap = 10) {
                field("bk_only", "Only these files", t->only, sizeof t->only, "*.jpg; *.docx", 0, false);
                field("bk_leave", "Leave out", t->leave, sizeof t->leave, "*.tmp; cache/", 0, false);
            }
            bare_column(.width = BARE_GROW, .gap = 2) {
                if (S.fresh) dk_check(BARE_ID("bk_locked"), "Protect the backup with a password", &t->locked);
                if (t->locked) note("Conqueror asks for the password at each backup, and doesn't save it. Nobody can open the backup without it.");
                dk_check(BARE_ID("bk_off"), "Turn off this PC after a good backup", &t->off);
            }
            bare_column(.width = BARE_GROW, .gap = 5) {
                char was[1024];
                snprintf(was, sizeof was, "%s", t->program);
                field("bk_program", "Start a program after a good backup", t->program, sizeof t->program, "C:\\Tools\\after.bat", 0, false);
                if (strcmp(was, t->program)) S.confirmed = false;
                if (t->program[0]) dk_check(BARE_ID("bk_confirm"), "I trust this program, and it can start by itself", &S.confirmed);
            }
            bare_column(.width = BARE_GROW, .gap = 5) {
                field("bk_web", "Send the result to a web address", t->web, sizeof t->web, "https://", 0, false);
                if (t->web[0]) note("It gets the name of the job, the result and the time as JSON. Chat services show it as a message.");
            }
        }
    }
}

/* ---- the backups of a job ----------------------------------------------------------------------------------------------------------------------------- */

static void backup_ask(const char *op, const char *more) {           /* more: "" or members that start with a comma */
    char *q = image_quote(B.store), *p = B.password[0] ? image_quote(B.password) : NULL;
    size_t n = (q ? strlen(q) : 0) + (p ? strlen(p) : 0) + strlen(more) + 40;
    char *a = q ? malloc(n) : NULL;
    if (a) snprintf(a, n, "{\"store\":%s%s%s%s}", q, p ? ",\"password\":" : "", p ? p : "", more);
    if (p) memset(p, 0, strlen(p));
    free(p);
    free(q);
    disk_read_free(B.read);
    B.read = ask(op, a);
    memset(&B.i, 0, sizeof B.i);
    if (!B.read) snprintf(B.error, sizeof B.error, "Couldn't start. Try again.");
}
static char *more_text(const char *fmt, const char *a, const char *b, int from) {      /* two quoted values */
    char *x = a ? image_quote(a) : NULL, *y = b ? image_quote(b) : NULL;
    size_t n = strlen(fmt) + (x ? strlen(x) : 0) + (y ? strlen(y) : 0) + 40;
    char *s = malloc(n);
    if (s && !strcmp(fmt, "browse")) snprintf(s, n, ",\"version\":%s,\"path\":%s,\"from\":%d,\"count\":%d", x, B.folder[0] ? y : "null", from, PAGE);
    else if (s && !strcmp(fmt, "diff")) snprintf(s, n, ",\"a\":%s,\"b\":%s,\"from\":%d,\"count\":%d", x, y, from, PAGE);
    else if (s) snprintf(s, n, ",\"path\":%s", x);
    free(x);
    free(y);
    return s;
}
static void view_ask(int from) {
    char *m = NULL;
    if (B.view == V_FILES) m = more_text("browse", B.v[B.at].id, B.folder, from);
    else if (B.view == V_CHANGES) m = more_text("diff", B.v[B.at + 1].id, B.v[B.at].id, from);
    else if (B.view == V_HISTORY) m = more_text("history", B.file, NULL, 0);
    B.error[0] = 0;
    if (m) backup_ask(B.view == V_FILES ? "backup_browse" : B.view == V_CHANGES ? "backup_diff" : "backup_versions", m);
    free(m);
}
static void view_open(View v) {
    B.view = v;
    B.ask_back = false;
    items_free();
    view_ask(0);
}
static void folder_open(const char *path) {
    char p[4096];
    if (B.restoring) return;      /* a new request would end the restore */
    snprintf(p, sizeof p, "%s", path);
    snprintf(B.folder, sizeof B.folder, "%s", p);
    view_open(V_FILES);
}
static void backup_show(const char *store, const char *title, bool locked) {
    dk_backup_free();
    memset(&B, 0, sizeof B);
    S.kind = K_OPEN;
    B.locked = locked;
    snprintf(B.store, sizeof B.store, "%s", store);
    snprintf(B.title, sizeof B.title, "%s", title);
    if (!locked) backup_ask("backup_list", "");
}
static char *dup_of(const char *s) { size_t n = strlen(s ? s : "") + 1; char *c = malloc(n); if (c) memcpy(c, s ? s : "", n); return c; }
static void backup_row(const JsonNode *o) {
    if (B.restoring) { const char *s = json_get_str(o, "text"), *p = json_get_str(o, "path"); if (s && !B.error[0]) snprintf(B.error, sizeof B.error, "%s%s%s", p ? p : "", p && *p ? ": " : "", s); return; }
    if (B.view == V_VERSIONS) {
        const JsonNode *c = json_get(o, "complete"), *d = json_get(o, "damaged");
        Version *v = realloc(B.v, (size_t)(B.n_v + 1) * sizeof *v);
        if (!v) return;
        B.v = v;
        v += B.n_v++;
        memset(v, 0, sizeof *v);
        const char *id = json_get_str(o, "version");
        snprintf(v->id, sizeof v->id, "%s", id ? id : "");
        v->made = (int64_t)json_get_num(o, "made", 0);
        v->files = (uint64_t)json_get_num(o, "files", 0);
        v->bytes = (uint64_t)json_get_num(o, "bytes", 0);
        v->fresh = (uint64_t)json_get_num(o, "new_bytes", 0);
        v->failed = (uint64_t)json_get_num(o, "failed", 0);
        v->complete = c && c->type == JSON_TRUE;
        v->damaged = d && d->type == JSON_TRUE;
        return;
    }
    if (!(B.n_f & (B.n_f - 1))) {
        Item *v = realloc(B.f, (size_t)(B.n_f ? B.n_f * 2 : 1) * sizeof *v);
        if (!v) return;
        B.f = v;
    }
    Item *f = &B.f[B.n_f];
    const char *k = json_get_str(o, "kind"), *st = json_get_str(o, "state");
    char t[80] = "";
    memset(f, 0, sizeof *f);
    f->kind = k && !strcmp(k, "folder") ? 1 : k && !strcmp(k, "link") ? 2 : 0;
    f->size = (uint64_t)json_get_num(o, "size", 0);
    f->time = (int64_t)json_get_num(o, B.view == V_HISTORY ? "made" : "time", 0);
    if (B.view == V_FILES) { f->name = dup_of(json_get_str(o, "name")); f->path = dup_of(json_get_str(o, "path")); }
    else {
        const char *say = !st ? "" : !strcmp(st, "new") ? "New" : !strcmp(st, "deleted") ? "Deleted" : !strcmp(st, "attributes") ? "Only its details" : "Changed";
        snprintf(t, sizeof t, "%s", say);
        if (B.view == V_HISTORY) { f->name = dup_of(t); f->path = dup_of(json_get_str(o, "version")); if (st && !strcmp(st, "deleted")) f->kind = 3; }
        else { f->path = dup_of(t); f->name = dup_of(json_get_str(o, "path")); }
    }
    if (f->name && f->path) B.n_f++; else { free(f->name); free(f->path); }
}
static void backup_step(void) {
    if (!B.read) return;
    for (JsonNode *o; (o = disk_read_row(B.read)) != NULL; json_free(o)) backup_row(o);
    disk_read_info(B.read, &B.i);
    if (B.i.state < DISK_READ_DONE) return;
    const JsonNode *o = B.i.state == DISK_READ_DONE ? disk_read_result(B.read) : NULL;
    if (B.restoring) {
        char n[40], m[40], first[300];
        uint64_t bad = (uint64_t)json_get_num(o, "failed", 0);
        disk_number_text(n, sizeof n, (uint64_t)json_get_num(o, "files", 0));
        disk_number_text(m, sizeof m, bad);
        B.good = o && !bad;
        snprintf(first, sizeof first, "%s", B.error);
        B.error[0] = 0;
        if (!o) snprintf(B.result, sizeof B.result, "%s", B.i.state == DISK_READ_STOPPED ? "Stopped. The files that are complete stay." : fail_text(&B.i));
        else if (bad) snprintf(B.result, sizeof B.result, "%s files are restored, but %s couldn't be. %s", n, m, first);
        else snprintf(B.result, sizeof B.result, "%s files are restored and checked.", n);
        B.restoring = false;
    } else if (!o) {
        if (!strcmp(B.i.code, "password")) { B.locked = true; B.password[0] = 0; }
        if (!B.locked || strcmp(B.i.code, "password")) snprintf(B.error, sizeof B.error, "%s", fail_text(&B.i));
        else snprintf(B.error, sizeof B.error, "%s", B.n_v || B.i.message[0] ? "That's not the password of this backup." : "");
    } else if (B.view == V_VERSIONS) B.locked = false;
    else B.total = (int)json_get_num(o, "total", B.n_f);
    B.listed = true;
    disk_read_free(B.read);
    B.read = NULL;
}
/* to NULL: the old place. A file that is there now keeps its name, and the restored one gets another. */
static void restore(const char *to) {
    size_t n = 400;
    int some = 0;
    bool history = B.view == V_HISTORY;
    const char *version = NULL;
    for (int i = 0; i < B.n_f; i++) if (B.f[i].on) { some++; n += strlen(B.f[i].path) * 6 + 8; if (history) version = B.f[i].path; }
    if (!history) version = B.v[B.at].id;
    if (!version || (history && some != 1)) return;
    n += strlen(B.file) * 6 + (to ? strlen(to) * 6 : 0);
    char *m = malloc(n), *v = image_quote(version), *d = to ? image_quote(to) : NULL;
    if (m && v) {
        size_t k = (size_t)snprintf(m, n, ",\"version\":%s,\"to\":%s,\"conflict\":\"keep_both\",\"paths\":", v, d ? d : "null");
        if (history) { char *q = image_quote(B.file); k += (size_t)snprintf(m + k, n - k, "[%s]", q ? q : "\"\""); free(q); }
        else if (!some && !B.folder[0]) k += (size_t)snprintf(m + k, n - k, "null");
        else if (!some) { char *q = image_quote(B.folder); k += (size_t)snprintf(m + k, n - k, "[%s]", q ? q : "\"\""); free(q); }
        else {
            const char *sep = "[";
            for (int i = 0; i < B.n_f; i++) if (B.f[i].on) { char *q = image_quote(B.f[i].path); if (q) { k += (size_t)snprintf(m + k, n - k, "%s%s", sep, q); sep = ","; } free(q); }
            k += (size_t)snprintf(m + k, n - k, "]");
        }
        B.result[0] = B.error[0] = 0;
        B.restoring = true;
        B.ask_back = false;
        backup_ask("backup_restore", m);
        if (!B.read) B.restoring = false;
        for (int i = 0; i < B.n_f; i++) B.f[i].on = false;
    }
    free(m);
    free(v);
    free(d);
}

static void time_text(char *out, size_t cap, int64_t ms) { if (ms > 0) fmt_time(out, (int)cap, (uint64_t)ms * 10000 + 116444736000000000ull); else if (cap) out[0] = 0; }
static void bar(const DiskReadInfo *i, const char *name) {
    float p = i->total ? (float)((double)i->done / (double)i->total) : 0;
    bare_row(.width = BARE_GROW, .height = 6, .radius = 3, .color = L.edge, .clip = true, .a11y = { .role = BARE_ROLE_PROGRESS, .label = name })
        if (p > 0) bare_box(.width = BARE_PERCENT(p > 1 ? 100 : p * 100), .height = BARE_GROW, .radius = 3, .color = L.accent);
}
static void work_text(const DiskReadInfo *i, const char *what, char *out, size_t cap) {
    char a[32], b[32], left[60];
    if (!strcmp(i->phase, "scan") || !i->total) { snprintf(out, cap, "%s" ELL, !strcmp(i->phase, "scan") ? "Looking for changes" : what); return; }
    fmt_size(a, sizeof a, i->done);
    fmt_size(b, sizeof b, i->total);
    snprintf(out, cap, "%s" DOT "%s of %s", !strcmp(i->phase, "check") ? "Checking" : what, a, b);
    if (i->rate) { fmt_size(a, sizeof a, i->rate); snprintf(left, sizeof left, "%s/s", a); dk_join(out, cap, left); }
    copy_left_text(i->left_ms, left, sizeof left);
    if (left[0]) dk_join(out, cap, left);
}
static void versions_body(float most) {
    bare_column(.id = BARE_ID("bk_versions"), .width = BARE_GROW, .height = BARE_FIT, .max_height = most, .scroll = BARE_SCROLL_Y, .gap = 4, .a11y = { .role = BARE_ROLE_LIST, .label = "Backups" })
        for (int i = 0; i < B.n_v; i++) {
            const Version *v = &B.v[i];
            char when[60], s[200], n[40], a[32], b[32];
            bool hit = false, diff = false;
            time_text(when, sizeof when, v->made);
            disk_number_text(n, sizeof n, v->files);
            disk_size_text(v->bytes, a, sizeof a);
            disk_size_text(v->fresh, b, sizeof b);
            snprintf(s, sizeof s, "%s files" DOT "%s" DOT "%s new", n, a, b);
            if (v->damaged) snprintf(s, sizeof s, "Damaged");
            else if (!v->complete) { disk_number_text(n, sizeof n, v->failed); snprintf(a, sizeof a, "%.20s missing", n); dk_join(s, sizeof s, a); }
            bare_row(.id = BARE_IDI("bk_v", (uint32_t)i), .width = BARE_GROW, .height = 44, .gap = 11, .pad = { 0, 6, 0, 10 }, .align = BARE_CENTER, .radius = 6, .focusable = !v->damaged, .hover = { .color = L.hover },
                     .focus = { .border_color = L.accent }, .border = 1, .border_color = BARE_CLEAR, .a11y = { .role = BARE_ROLE_BUTTON, .label = when }) {
                BareState r = bare_this();
                hit = !v->damaged && (r.clicked || (r.focused && bare_key_pressed(BARE_KEY_ENTER)));
                ui_icon(v->damaged || !v->complete ? IC_WARN : IC_CLOCK, 14, v->damaged ? L.danger : v->complete ? L.accent : L.warn);
                bare_column(.width = BARE_GROW, .gap = 2, .clip = true) { text(when, L.font, L.text, true); text(s, 12, L.muted, false); }
                if (i + 1 < B.n_v && !v->damaged && !B.v[i + 1].damaged && ui_button(BARE_IDI("bk_diff", (uint32_t)i), 0, "What changed", true, false).clicked) diff = true;
                if (v->damaged) bare_box(.width = 11); else ui_icon(IC_CHEVRON_R, 11, L.faint);
            }
            if (diff) { B.at = i; view_open(V_CHANGES); break; }       /* the row under the button got the click too */
            if (hit) { B.at = i; folder_open(""); break; }
        }
    if (B.listed && !B.n_v && !B.error[0]) text("No backups yet.", L.font, L.muted, false);
}
static void items_body(float most) {
    bare_column(.id = BARE_ID("bk_files"), .width = BARE_GROW, .height = most, .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_LIST, .label = "Files" }) {
        BareState s = bare_this();
        float h = s.rect.h, all = (float)B.n_f * ROW_H;
        int from = (int)(s.scroll.y / ROW_H) - 3, to = from + (int)(h / ROW_H) + 8;
        if (from < 0) from = 0;
        if (to > B.n_f) to = B.n_f;
        if (from) bare_box(.width = 1, .height = (float)from * ROW_H);
        for (int i = from; i < to; i++) {
            Item *f = &B.f[i];
            char z[32] = "", when[60];
            bool open = false;
            time_text(when, sizeof when, f->time);
            if (f->kind == 0) fmt_size(z, sizeof z, f->size);
            bare_row(.id = BARE_IDI("bk_f", (uint32_t)i), .width = BARE_GROW, .height = ROW_H, .gap = 10, .pad = { 0, 8, 0, 6 }, .align = BARE_CENTER, .radius = 5, .focusable = true, .color = f->on ? dk_alpha(L.accent, 46) : BARE_CLEAR,
                     .hover = { .color = f->on ? dk_alpha(L.accent, 60) : L.hover }, .a11y = { .role = BARE_ROLE_ROW, .label = f->name }) {
                BareState r = bare_this();
                if (B.view == V_FILES && r.double_clicked && f->kind == 1) open = true;
                else if ((r.clicked || (r.focused && bare_key_pressed(BARE_KEY_SPACE))) && B.view != V_CHANGES && f->kind != 3) {
                    if (B.view == V_HISTORY) for (int k = 0; k < B.n_f; k++) if (k != i) B.f[k].on = false;
                    f->on = !f->on;
                }
                ui_icon(f->on ? IC_CHECK : B.view == V_HISTORY ? IC_CLOCK : f->kind == 1 ? IC_FOLDER : f->kind == 2 ? IC_LINK : IC_DOC, 13, f->on ? L.accent : L.muted);
                if (B.view == V_CHANGES) bare_row(.width = 106) text(f->path, L.font, L.muted, false);
                bare_row(.width = BARE_GROW, .clip = true) text(f->name, L.font, L.text, false);
                text(when, 12, L.muted, false);
                bare_row(.width = 76, .justify = BARE_END) text(z, 12, L.muted, false);
                if (B.view == V_FILES && f->kind == 1) { if (ui_icon_button(BARE_IDI("bk_in", (uint32_t)i), IC_CHEVRON_R, true, "Open").clicked) open = true; } else bare_box(.width = 30);
            }
            if (open) { folder_open(f->path); break; }
        }
        if (to < B.n_f) bare_box(.width = 1, .height = (float)(B.n_f - to) * ROW_H);
        if (B.listed && !B.read && !B.restoring && B.view != V_HISTORY && B.n_f < B.total && s.scroll.y + h > all - 200) { B.listed = false; view_ask(B.n_f); }
        if (B.listed && !B.n_f && !B.error[0]) text(B.view == V_CHANGES ? "Nothing changed." : "This folder is empty.", L.font, L.muted, false);
    }
}
static void folder_up(void) {
    size_t n = strlen(B.folder);
    while (n && B.folder[n - 1] != '/' && B.folder[n - 1] != 0x5C) n--;
    while (n && (B.folder[n - 1] == '/' || B.folder[n - 1] == 0x5C)) n--;
    B.folder[n] = 0;
    folder_open(B.folder);
}
static void open_body(float most) {
    char t[4400], when[60];
    if (B.locked) {
        para("This backup has a password.", L.text);
        if (field("bk_open", "Password", B.password, sizeof B.password, "", 320, true) && B.password[0]) { B.error[0] = 0; B.n_v = 0; backup_ask("backup_list", ""); }
        return;
    }
    if (B.view == V_VERSIONS) { if (!B.listed && !B.n_v) text("Reading" ELL, L.font, L.muted, false); else versions_body(most); return; }
    time_text(when, sizeof when, B.v[B.at].made);
    if (B.view == V_HISTORY) snprintf(t, sizeof t, "%s", B.file);
    else if (B.view == V_CHANGES) snprintf(t, sizeof t, "Changes from the backup before to %s", when);
    else snprintf(t, sizeof t, "%s%s%s", when, B.folder[0] ? DOT : "", B.folder);
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
        if (B.view == V_FILES && B.folder[0] && ui_icon_button(BARE_ID("bk_up"), IC_BACK, true, "Up").clicked) folder_up();
        bare_row(.width = BARE_GROW, .clip = true) text(t, L.font, L.text, true);
    }
    items_body(most - 40);
}
static bool open_buttons(void) {
    int some = 0, one = -1;
    for (int i = 0; i < B.n_f; i++) if (B.f[i].on) { some++; one = i; }
    if (B.locked) {
        if (ui_button(BARE_ID("bk_ok"), 0, "Open", B.password[0] != 0 && !B.read, true).clicked) { B.error[0] = 0; B.n_v = 0; backup_ask("backup_list", ""); }
        return false;
    }
    if (B.restoring) { if (ui_button(BARE_ID("bk_stop"), 0, "Stop", true, false).clicked) disk_read_stop(B.read); return false; }
    if (B.view == V_VERSIONS) return true;
    if (ui_button(BARE_ID("bk_back"), IC_BACK, B.view == V_HISTORY ? "Files" : "Backups", true, false).clicked) {
        B.result[0] = B.error[0] = 0;
        if (B.view == V_HISTORY) view_open(V_FILES); else { disk_read_free(B.read); B.read = NULL; B.view = V_VERSIONS; items_free(); B.listed = true; }
        return false;
    }
    if (B.view == V_CHANGES) return true;
    if (B.view == V_FILES && ui_button(BARE_ID("bk_history"), IC_CLOCK, "Other versions", some == 1 && B.f[one].kind == 0, false).clicked) {
        snprintf(B.file, sizeof B.file, "%s", B.f[one].path);
        view_open(V_HISTORY);
        return false;
    }
    bool can = !B.read && (some || B.view == V_FILES);
    if (ui_button(BARE_ID("bk_put"), 0, "Put back", can, false).clicked) B.ask_back = true;
    if (ui_button(BARE_ID("bk_restore"), IC_FOLDER, some || B.view == V_HISTORY ? "Copy to" ELL : "Copy all to" ELL, can, true).clicked) { char d[4096] = ""; if (folder_pick(d, sizeof d)) restore(d); }
    return true;
}

/* ---- the sheets --------------------------------------------------------------------------------------------------------------------------------- */

static void start_by_hand(DiskTask *t, Phase p, const char *password) {
    char why[300];
    if (t->locked && !password) {
        char id[17];
        snprintf(id, sizeof id, "%s", t->id);
        sheet_close();
        S.kind = K_PASS;
        S.stick = p == R_CHECK;        /* the password is for a check */
        task_copy(&S.t, task_of(id));
        return;
    }
    if (!run_begin(t, p, password, true, why, sizeof why)) app_toast("%s", why);
}
static void pass_go(void) {
    bool first = !S.t.last && !S.stick;
    if (!S.password[0]) return;
    if (first && strcmp(S.password, S.again)) { snprintf(S.error, sizeof S.error, "The passwords aren't the same."); return; }
    DiskTask *t = task_fresh(S.t.id);
    char p[128];
    Phase ph = S.stick ? R_CHECK : R_MAKE;
    snprintf(p, sizeof p, "%s", S.password);
    sheet_close();
    if (t) start_by_hand(t, ph, p);
    memset(p, 0, sizeof p);
}
void dk_backup_sheet(bool esc) {
    float room = app.win.y - 60, w = S.kind == K_EDIT || S.kind == K_OPEN ? 760.0f : 480.0f, most = room - 170;
    if (w > app.win.x - 24) w = app.win.x - 24;
    if (!bare_key_down(BARE_KEY_ENTER)) S.up = true;
    bool go = S.up && !bare_focused() && bare_key_pressed(BARE_KEY_ENTER), close = esc;
    const char *title = S.kind == K_OPEN ? B.title : S.kind == K_PASS ? S.t.name : S.kind == K_DELETE ? "Remove this job?" : S.fresh ? S.t.kind == TASK_FILES ? "New backup of files" : "New backup of a disk" : S.t.name;
    SHEET("bk_sheet", title, w) {
        bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
            ui_icon(S.kind == K_DELETE ? IC_DELETE : IC_CLOCK, 18, L.accent);
            bare_row(.width = BARE_GROW, .clip = true) text(title, 17, L.text, true);
        }
        if (S.kind == K_EDIT) edit_body(w - 60, most);
        else if (S.kind == K_OPEN) {
            open_body(most);
            if (B.restoring) { char t[300]; work_text(&B.i, "Restoring", t, sizeof t); bar(&B.i, t); text(t, 12.5f, L.muted, false); }
            else if (B.ask_back) para("The files go back to their old folders. A file that's there now stays, and the restored one gets a new name.", L.text);
            else if (B.result[0]) bare_row(.width = BARE_GROW, .gap = 9, .align = BARE_CENTER) { ui_icon(B.good ? IC_CHECK : IC_WARN, 14, B.good ? L.accent : L.danger); para(B.result, B.good ? L.text : L.danger); }
            if (B.error[0]) para(B.error, L.danger);
        } else if (S.kind == K_PASS) {
            bool sent = field("bk_pass", "Password", S.password, sizeof S.password, "", 0, true);
            if (!S.t.last && !S.stick) { sent |= field("bk_again", "Password again", S.again, sizeof S.again, "", 0, true); note("Write it down. Conqueror doesn't save it, and nobody can open the backup without it."); }
            if (sent) go = true;
        } else para("Its schedule stops. The backups that it made stay in their folder.", L.text);
        if (S.error[0]) para(S.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            Kind was = S.kind;
            if (was == K_OPEN) {
                if (B.ask_back) {
                    bare_box(.width = BARE_GROW, .height = 1);
                    if (ui_button(BARE_ID("bk_no"), 0, "Cancel", true, false).clicked) B.ask_back = false;
                    if (ui_button(BARE_ID("bk_yes"), 0, "Put back", true, true).clicked) restore(NULL);
                } else {
                    open_buttons();
                    bare_box(.width = BARE_GROW, .height = 1);
                    if (ui_button(BARE_ID("bk_close"), 0, "Close", !B.restoring, false).clicked) close = true;
                }
            } else {
                bare_box(.width = BARE_GROW, .height = 1);
                if (ui_button(BARE_ID("bk_cancel"), 0, "Cancel", true, false).clicked) close = true;
                const char *ok = was == K_EDIT ? "Save" : was == K_PASS ? "Start" : "Remove";
                if ((ui_button(BARE_ID("bk_go"), 0, ok, was != K_PASS || S.password[0], true).clicked || go) && !close) {
                    if (was == K_EDIT) edit_save();
                    else if (was == K_PASS) pass_go();
                    else {
                        load();
                        for (int i = 0; i < T.l.n; i++) if (!strcmp(T.l.v[i].id, S.t.id)) { tasks_drop(&T.l, i); save(); break; }
                        sheet_close();
                    }
                }
            }
        }
    }
    if (close && !(S.kind == K_OPEN && B.restoring)) dk_backup_free();
}

/* ---- the page ------------------------------------------------------------------------------------------------------------------------------------- */

static void export_all(void) {
    static wchar_t dir[ADDR_MAX], path[ADDR_MAX];
    load();
    char *s = tasks_write(&T.l, true);
    PlatFile *f = NULL;
    if (!s || !shell_pick_folder(NULL, dir, ADDR_MAX)) { free(s); return; }
    for (int i = 1; !f && i < 100; i++) {
        wchar_t leaf[60];
        if (i == 1) swprintf(leaf, 60, L"Backup jobs.json"); else swprintf(leaf, 60, L"Backup jobs (%d).json", i);
        if (!path_join(path, ADDR_MAX, dir, leaf)) break;
        f = plat_file_open(path, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
    }
    bool ok = f && plat_file_write_all(f, s, strlen(s));
    if (f) plat_file_close(f);
    free(s);
    app_toast(ok ? "The jobs are saved as a file. It has no passwords." : "Couldn't save the file. Check the permissions and free space.");
}
static void import_file(void) {
    wchar_t **v = NULL;
    int n = shell_pick_files(NULL, L"Choose a file with backup jobs", &v), added = -1;
    if (n > 0) {
        char *s = read_text(v[0], 8u << 20);
        load();
        added = s ? tasks_import(&T.l, s, new_id, clock_ms()) : -1;
        free(s);
        if (added > 0) save();
        if (added < 0) app_toast("This file has no backup jobs.");
        else app_toast(added == 1 ? "%d job added. Check its folders, then set when it runs." : "%d jobs added. Check their folders, then set when they run.", added);
    }
    for (int i = 0; i < n; i++) free(v[i]);
    free(v);
}
static void open_folder(void) {
    char d[4096] = "";
    if (!folder_pick(d, sizeof d)) return;
    const char *leaf = d;
    for (const char *s = d; *s; s++) if ((*s == '/' || *s == 0x5C) && s[1]) leaf = s + 1;
    backup_show(d, leaf, false);
}

#define CARD(idv, lbl) bare_column(.id = (idv), .width = BARE_GROW, .padding = 14, .gap = 9, .radius = L.liquid ? 16.0f : 6.0f, .color = L.field, .border = 1, \
    .border_color = app.high_contrast ? L.edge : BARE_CLEAR, .a11y = { .role = BARE_ROLE_GROUP, .label = (lbl) })

static bool task_card(int k) {          /* false: the list changed */
    DiskTask *t = &T.l.v[k];
    char what[700], when[300], last[400] = "", s[80];
    bool runs = R.phase && !strcmp(R.id, t->id), there = is_there(t), due = !runs && task_due(t, clock_ms()), going = true;
    task_what_text(t, what, sizeof what);
    task_when_text(t, when, sizeof when);
    if (t->last) { time_text(s, sizeof s, t->last); snprintf(last, sizeof last, "%s" DOT "%s", s, t->note); }
    CARD(BARE_IDI("bk_card", (uint32_t)k), t->name) {
        bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) {
            ui_icon(t->kind == TASK_FILES ? IC_FOLDER : IC_ARCHIVE, 16, L.accent);
            bare_column(.width = BARE_GROW, .gap = 3, .clip = true) {
                text(t->name, L.font + 0.5f, L.text, true);
                char line[3000];
                snprintf(line, sizeof line, "%s  \xE2\x86\x92  %s", what, t->to);
                text(line, 12, L.muted, false);
            }
            if (!runs) {
                if (t->kind == TASK_FILES && ui_button(BARE_IDI("bk_open_b", (uint32_t)k), 0, "Backups", there && t->last, false).clicked) { char d[2300]; if (task_folder(t, d, sizeof d)) backup_show(d, t->name, t->locked); }
                if (ui_button(BARE_IDI("bk_run", (uint32_t)k), t->kind == TASK_IMAGE && !dk_rights() ? IC_SHIELD : IC_PLAY, "Back up", there && !R.phase, due || !t->last).clicked) start_by_hand(t, R_MAKE, NULL);
            }
        }
        if (runs) {
            DiskReadInfo i = R.i;
            char w[300];
            if (R.image) dk_image_task_info(&i, w, sizeof w);
            else work_text(&i, R.paused ? "Paused" : R.phase == R_CHECK ? "Checking" : R.phase == R_MAKE ? "Backing up" : "Removing old backups", w, sizeof w);
            bar(&i, t->name);
            bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
                bare_row(.width = BARE_GROW, .clip = true) text(w, 12.5f, L.text, false);
                if (!R.image && R.phase == R_MAKE && ui_button(BARE_ID("bk_pause"), R.paused ? IC_PLAY : 0xE769, R.paused ? "Continue" : "Pause", true, false).clicked) { R.paused = !R.paused; disk_read_say(R.read, R.paused ? "pause" : "resume", 0); }
                if (ui_button(BARE_ID("bk_stop_run"), 0, "Stop", true, false).clicked) run_stop();
            }
        } else {
            if (last[0]) bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                bool good = t->result == TASK_GOOD;
                ui_icon(good ? IC_CHECK : IC_WARN, 12, good ? L.accent : t->result == TASK_PART ? L.warn : L.danger);
                bare_row(.width = BARE_GROW, .clip = true) text(last, 12.5f, L.text, false);
            }
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                ui_icon(IC_CLOCK, 12, due ? L.warn : L.muted);
                snprintf(what, sizeof what, "%s%s", when, !there ? DOT "Its drive isn't connected" : due ? DOT "Due" : "");
                bare_row(.width = BARE_GROW, .clip = true) text(what, 12.5f, due || !there ? L.text : L.muted, false);
                if (t->kind == TASK_FILES && t->last && ui_button(BARE_IDI("bk_check", (uint32_t)k), 0, "Check", there && !R.phase, false).clicked) start_by_hand(t, R_CHECK, NULL);
                if (ui_button(BARE_IDI("bk_edit", (uint32_t)k), 0, "Change", true, false).clicked) edit_open(t, t->kind);
                if (ui_icon_button(BARE_IDI("bk_gone", (uint32_t)k), IC_DELETE, true, "Remove this job").clicked) { sheet_close(); S.kind = K_DELETE; task_copy(&S.t, t); going = true; }
            }
        }
    }
    return going;
}
void dk_backup_page(float w) {
    float side = L.liquid ? 14.0f : 12.0f;
    if (!T.loaded) load();
    bare_column(.id = BARE_ID("bk_page"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 6, side, 14, side }, .gap = 10) {
        static const struct { uint32_t glyph; const char *name; } b[] = { { IC_FOLDER, "Back up files" }, { IC_DRIVE, "Back up a disk" }, { IC_OPEN, "Open a backup" }, { 0, "Import" }, { 0, "Export" } };
        for (int i = 0; i < countof(b);) bare_row(.width = BARE_GROW, .gap = 8) for (float x = 0; i < countof(b); i++) {
            float bw = bare_text_width(b[i].name, &(BareTextStyle){ .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD }) + 62;
            if (x > 0 && x + bw > w - 2 * side) break;
            x += bw + 8;
            if (!ui_button(BARE_IDI("bk_new", (uint32_t)i), b[i].glyph, b[i].name, i != 4 || T.l.n, !i).clicked) continue;
            if (i < 2) edit_open(NULL, i ? TASK_IMAGE : TASK_FILES); else if (i == 2) open_folder(); else if (i == 3) import_file(); else export_all();
        }
        if (T.off_at > 0) {
            char s[120];
            int left = (int)(T.off_at - bare_time());
            snprintf(s, sizeof s, "This PC turns off in %d seconds.", left > 0 ? left : 0);
            if (dk_notice(BARE_ID("bk_off_n"), IC_WARN, L.warn, s, "Cancel")) T.off_at = 0;
        }
        for (int i = 0; i < T.l.n; i++) if (T.l.v[i].when == TASK_SHUTDOWN) {
            if (ui_button(BARE_ID("bk_off_go"), IC_CLOCK, "Back up, then turn off", true, false).clicked) ui_backup_shutdown(NULL);
            break;
        }
        if (!T.l.n) bare_column(.width = BARE_GROW, .pad = { 54, 20, 0, 20 }, .gap = 8, .align = BARE_CENTER) {
            ui_icon(IC_CLOCK, 34, L.faint);
            text("No backup jobs yet.", 15, L.text, true);
            text("A job saves your files or a disk again and again. You can go back to each day.", L.font, L.muted, false);
        }
        for (int i = 0; i < T.l.n; i++) if (!task_card(i)) break;
    }
}

/* ---- the commands ----------------------------------------------------------------------------------------------------------------------------------- */

/* `:disks run "<name>"`, also from a rule and from the command line. A job erases nothing, so a rule can start it. */
bool ui_backup_run(const char *name) {
    char why[300];
    load();
    DiskTask *t = name && name[0] ? tasks_of(&T.l, name) : NULL;
    if (!t) { app_toast("There's no backup job with the name %s.", name ? name : ""); return false; }
    if (t->locked || (t->kind == TASK_IMAGE && (!dk_rights() || !dk_list()))) {     /* it needs the user */
        app_toast(t->locked ? "The backup \"%s\" needs its password. Start it in Disks." : "The backup \"%s\" needs administrator rights. Start it in Disks.", t->name);
        show_button();
        return false;
    }
    if (run_begin(t, R_MAKE, NULL, true, why, sizeof why)) return true;
    app_toast("%s: %s", t->name, why);
    return false;
}
bool dk_backup_runs(void) { return R.phase != R_NONE || B.restoring; }

void ui_backup_let_go(const wchar_t *drive) {
    /* A restore keeps the store open, so the eject fails and the restore goes on. */
    if (S.kind == K_OPEN && !B.restoring && towupper(drive[0]) == toupper((unsigned char)B.store[0])) backup_close();
    for (int i = 0; T.close && i < 40; i++) {                /* less than one second: the end of a read, and the close of some files */
        close_step();
        if (T.close) plat_sleep(20);
    }
}
void dk_backup_frame(void) {
    run_step();
    close_step();
    if (S.kind == K_OPEN) backup_step();
    schedule_step();
    if (T.post && plat_atomic_get(&T.post->done)) {
        if (!T.post->ok) app_toast("Couldn't send the result to the web address of the job.");
        post_free();
    }
    if (T.off_at > 0) {
        if (bare_time() < T.off_at) bare_wake_in(0.5f);
        else {
            const char *why = dk_off_blocked();
            T.off_at = 0;
            if (why) app_toast("%s", why);
            else if (!dk_sample() && !plat_session_end(PLAT_END_OFF)) app_toast("Couldn't turn off this PC.");
        }
    }
    if (R.phase || B.read || T.close) bare_wake_in(0.25f);
}
void dk_backup_quit(void) {
    dk_backup_free();
    disk_read_free(T.close);
    T.close = NULL;
    if (R.read) disk_read_stop(R.read);
    run_drop();
    if (T.look) {                      /* a drive that does not answer must not hold the end of the program */
        if (plat_thread_join(T.look->thread, 500)) { plat_thread_free(T.look->thread); look_free(T.look); }
        T.look = NULL;
    }
    if (T.post && plat_thread_join(T.post->thread, 3000)) post_free();
    if (T.lock) plat_file_close(T.lock);
    tasks_free(&T.l);
    memset(&T, 0, sizeof T);
}
