/* ui_clone.c: the sheet of a clone, a restore and a comparison (docs/plans/m24-disk-suite.md, groups D and E). The model is disk_write.c. The
 * elevated helper starts the disk writer (docs/notes/disks-write-protocol.md), which examines all of it again. On Linux, the writer has
 * its own session.
 *
 * Steps: Choose, a snapshot of the volumes in use (Windows), Plan, Confirm with a word for each target, Run, End. There is one job at a
 * time. The clone of the disk that the system runs from stays in ui_disks.c, with its own engine. */
#include "ui_disks_int.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "copy_jobs.h"
#include "disk_tasks.h"
#include "disk_write.h"
#include "ui_commands.h"
#include "ui_disks_sample.h"
#include "ui_net.h"
#include "ui_seeds.h"
#include "util.h"
#include "plat/plat_launch.h"
#include "plat/plat_ui.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)
#define IC_IMAGE 0xE7B8u
#define IC_PAUSE 0xE769u
#define LAYOUT_H 62.0f

typedef enum Step { C_NONE = 0, C_CHOOSE, C_SNAPSHOT, C_PLAN, C_CONFIRM, C_RUN, C_END } Step;

static struct {
    Step step;
    WriteAsk a;
    WritePlan p;
    DiskRead *shadow, *read;
    DiskReadInfo i;
    int volumes;                         /* the snapshots that are not here yet */
    DiskInfo *after;
    char typed[WRITE_TARGETS][160];
    char error[400], end[900], message[300], warning[300];      /* warning: the last one of a job */
    wchar_t **root; int n_root, seeds;   /* the drives that are erased, and the seeds that need them */
    double at;
    int part;                            /* the chip of the source: 0 the full disk, else a place in a.part + 1 */
    bool up, more, details, hidden, ask, quit_after, paused, stopping, good, again;
    int64_t log;                         /* the row of the log, or 0 */
    bool off;                            /* the PC turns off at the end */
    double off_at;
    DiskDoc cert;                        /* the certificate of an erase */
    int cert_format;
} S;

static const char *const titles[] = { "Clone a disk", "Clone a partition", "Restore an image", "Restore a partition", "Compare disks", "Restore the partition table",
    "Partition values", "Serial number", "Remove all partitions", "New layout", "Format with FAT32", "Erase", "Start stick", "Repair damage", "Primary or logical", "Stick with several systems", "Windows on a USB disk" };
_Static_assert(countof(titles) == WRITE_OPS, "each operation has a title");
static const char *title_of(const WriteAsk *a) { return a->op == WRITE_FIX && a->fix.what == FIX_BASIC ? "Dynamic to basic" : titles[a->op]; }

static void check_go(void);
static void note(const char *s) { bare_text(s, .font = app.font, .size = 12, .color = L.muted); }
static void head_of(const char *s) { text(s, L.font, L.text, true); }
static bool restores(void) { return S.a.op == WRITE_RESTORE || S.a.op == WRITE_RESTORE_PART; }
static bool one_part(void) { return write_one_part(&S.a); }
static bool erases(void) { return S.a.op == WRITE_ERASE; }
static bool media(void) { return S.a.op == WRITE_MEDIA; }
static bool multi(void) { return S.a.op == WRITE_STICKS || S.a.op == WRITE_USB_WINDOWS; }      /* ui_disks_multi.c */
static bool edits(void) { return write_is_edit(S.a.op); }
static void step_set(Step s) { S.step = s; S.at = bare_time(); S.up = false; S.details = false; }

static void roots_free(void) {
    for (int i = 0; i < S.n_root; i++) free(S.root[i]);
    free(S.root);
    S.root = NULL;
    S.n_root = S.seeds = 0;
}
/* The writer tells in words for the user which setting of a first start can't work. */
static const char *fail_text(void) { return write_fail_text((media() || multi()) && !strcmp(S.i.code, "protocol") ? "check" : S.i.code, S.i.message); }
static void reads_free(void) {
    disk_read_free(S.read);
    disk_read_free(S.shadow);
    S.read = S.shadow = NULL;
    S.a.n_snap = 0;
}
static void close_all(void) {
    reads_free();
    roots_free();
    disk_info_free(S.after);
    write_ask_free(&S.a);
    doc_clear(&S.cert);
    memset(&S, 0, sizeof S);
}
bool dk_clone_open(void) { return S.step != C_NONE && (!S.hidden || S.ask); }
bool dk_clone_runs(void) { return S.step == C_RUN; }
void dk_clone_ask(void) { S.ask = true; }

static void end_with(bool good, const char *s) {
    snprintf(S.end, sizeof S.end, "%s", s);
    S.good = good;
    if (S.log) disks_hist_job_end(S.log, good ? "done" : S.i.state == DISK_READ_STOPPED ? "stopped" : "failed", s);
    S.log = 0;
    reads_free();
    memset(S.typed, 0, sizeof S.typed);
    step_set(C_END);
    bare_announce(s, false);
}

/* ---- the start of each step ------------------------------------------------------------------------------------------------------- */

static void open_for(WriteOp op) {
    close_all();
    write_ask_init(&S.a, op);
    step_set(C_CHOOSE);
}

/* The values that a partition has now come from its partition table, which only an administrator can read. */
static void values_go(void) {
    disk_read_free(S.read);
    S.error[0] = 0;
    S.read = dk_read("table", S.a.target[0], NULL, NULL, true);
    if (!S.read) snprintf(S.error, sizeof S.error, "The disk couldn't be read.");
}
/* The files of a stick with several systems, one after the other. */
static void multi_step(void) {
    if (S.read) {
        for (JsonNode *o; (o = disk_read_row(S.read)) != NULL;) json_free(o);
        disk_read_info(S.read, &S.i);
        if (S.i.state < DISK_READ_DONE) return;
        dk_multi_info(&S.a, S.i.state == DISK_READ_DONE ? disk_read_result(S.read) : NULL);
        disk_read_free(S.read);
        S.read = NULL;
    }
    char *args = dk_multi_args(&S.a);
    if (!args) return;
    S.read = dk_read("media_info", NULL, NULL, args, false);
    if (!S.read) dk_multi_info(&S.a, NULL);
    free(args);
    app_wake();
}
static void values_step(void) {
    if (media()) {
        for (JsonNode *o; (o = disk_read_row(S.read)) != NULL;) json_free(o);
        disk_read_info(S.read, &S.i);
        if (S.i.state < DISK_READ_DONE) return;
        if (S.i.state != DISK_READ_DONE || !write_media_info(&S.a.media, disk_read_result(S.read))) snprintf(S.error, sizeof S.error, "%s", write_fail_text("format", NULL));
        disk_read_free(S.read);
        S.read = NULL;
        return;
    }
    for (JsonNode *o; (o = disk_read_row(S.read)) != NULL; json_free(o)) write_values_row(&S.a, o);
    disk_read_info(S.read, &S.i);
    if (S.i.state < DISK_READ_DONE) return;
    if (S.i.state != DISK_READ_DONE || !S.a.edit.known) snprintf(S.error, sizeof S.error, "%s", S.i.state == DISK_READ_FAILED ? dk_fail_text(S.i.code, S.a.target[0]) : "The disk couldn't be read.");
    disk_read_free(S.read);
    S.read = NULL;
}
static void edit_open(int op, const DiskInfo *d, const DiskPartInfo *p) {
    char why[300];
    if (dk_edit_part(op) && !p) { app_toast("Select a partition first."); return; }
    if (!dk_can_write(d, why, sizeof why) && dk_edit_part(op)) { app_toast("%s", why); return; }
    open_for((WriteOp)op);
    int number = p && (dk_edit_part(op) || (op == WRITE_ERASE && p->kind == DISK_PART_DATA)) ? p->number : 0;      /* an erase starts with the smaller choice */
    write_ask_edit(&S.a, (WriteOp)op, d, number);
    if (op == WRITE_ERASE && number && !S.a.n_targets) write_ask_edit(&S.a, WRITE_ERASE, d, 0);
    if (!S.a.n_targets && dk_edit_part(op)) {
        const char *no = write_target_no(&S.a, d);
        snprintf(why, sizeof why, "Conqueror can't write to this disk. %s.", no ? no : "Try again");
        close_all();
        app_toast("%s", why);
        return;
    }
    if (op == WRITE_EDIT && dk_rights()) values_go();
}

static void fix_open(const DiskInfo *d, const DiskPartInfo *p, bool basic) {
    char why[300];
    if (!dk_can_write(d, why, sizeof why)) { app_toast("%s", why); return; }
    open_for(WRITE_FIX);
    if (basic ? dk_fix_basic(&S.a, d) : dk_fix_start(&S.a, d, p)) return;
    const char *no = write_target_no(&S.a, d);
    snprintf(why, sizeof why, "Conqueror can't write to this disk. %s.", no ? no : "Try again");
    close_all();
    app_toast("%s", why);
}
void dk_clone_lost(const DiskInfo *d, uint64_t start, uint64_t length, const char *fs, const char *label) {
    if (S.step == C_RUN || dk_change_open()) { app_toast("Another disk job is running. Wait until it finishes."); return; }
    fix_open(d, NULL, false);
    if (S.step == C_NONE) return;
    write_ask_lost(&S.a, d, start, length, fs, label);
    dk_fix_undo_file(&S.a);
}

/* The file of a stick: what is in it decides what the sheet asks. */
void dk_media_file(const char *file) {
    DiskInfo *keep[WRITE_TARGETS];
    int n = S.a.n_targets;
    char *q = image_quote(file), *args = q ? malloc(strlen(q) + 16) : NULL;
    for (int i = 0; i < n; i++) { keep[i] = S.a.target[i]; S.a.target[i] = NULL; }
    S.a.n_targets = 0;
    write_ask_media(&S.a, file);
    for (int i = 0; i < n; i++) { write_target(&S.a, keep[i], true); disk_info_free(keep[i]); }
    disk_read_free(S.read);
    S.read = NULL;
    S.error[0] = 0;
    if (args) { sprintf(args, "{\"file\":%s}", q); S.read = dk_read("media_info", NULL, NULL, args, false); }
    if (!S.read) snprintf(S.error, sizeof S.error, "Conqueror can't read this file.");
    free(args);
    free(q);
}

bool dk_clone_cmd(int cmd, const char *arg) {
    const DiskInfo *d = dk_disk();
    int op = dk_edit_op(cmd);
    if (op < 0) op = dk_media_op(cmd);
    if (cmd == UC_DISKS_FIX || cmd == UC_DISKS_BASIC) op = WRITE_FIX;
    if (op < 0 && cmd != UC_DISKS_CLONE && cmd != UC_DISKS_CLONE_PART && cmd != UC_DISKS_COMPARE) return false;
    if (!d) { app_toast("Disks isn't ready yet. Try again."); return true; }
    if (cmd == UC_DISKS_CLONE && d->system) return false;
    if (S.step == C_RUN) { S.hidden = false; return true; }
    if (dk_change_open()) { app_toast("Another disk job is running. Wait until it finishes."); return true; }
    const DiskPartInfo *p = dk_part();
    if (op == WRITE_MEDIA) {
        open_for(WRITE_MEDIA);
        if (arg && arg[0]) dk_media_file(arg);
        return true;
    }
    if (op == WRITE_STICKS || op == WRITE_USB_WINDOWS) {
        open_for((WriteOp)op);
        if (arg && arg[0]) dk_multi_file(&S.a, arg);
#ifdef CONQUEROR_DEV_TOOLS
        if (dk_sample()) {               /* a capture has no mouse: the files and the target are chosen */
            const DiskList *l = dk_list();
            dk_multi_file(&S.a, "D:/ISO/Win11_25H2_English_x64.iso");
            if (op == WRITE_STICKS) dk_multi_file(&S.a, "D:/ISO/ubuntu-26.04-desktop-amd64.iso");
            for (int i = 0; i < l->count; i++) if (l->disks[i].bus == DISK_BUS_USB && !S.a.n_targets) write_target(&S.a, &l->disks[i], true);
        }
#endif
        return true;
    }
    if (op == WRITE_FIX) { fix_open(d, p, cmd == UC_DISKS_BASIC); return true; }
    if (op >= 0) { edit_open(op, d, p); return true; }
    if (cmd == UC_DISKS_CLONE_PART && !p) { app_toast("Select a partition first."); return true; }
    open_for(cmd == UC_DISKS_COMPARE ? WRITE_COMPARE : cmd == UC_DISKS_CLONE_PART ? WRITE_CLONE_PART : WRITE_CLONE);
    write_ask_disk(&S.a, d, cmd == UC_DISKS_CLONE_PART ? p->number : 0);
    if (cmd == UC_DISKS_CLONE_PART && S.a.n) S.part = (int)(p - d->parts) + 1;
    else if (cmd == UC_DISKS_CLONE_PART) S.a.op = WRITE_CLONE;      /* a disk without a table goes over as it is */
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) {                   /* a capture has no mouse: the target is chosen */
        const DiskList *l = dk_list();
        for (int i = 0; i < l->count && S.a.n_targets < (disks_sample_has("two") ? 2 : 1); i++) write_target(&S.a, &l->disks[i], true);
        S.more = disks_sample_has("more");
    }
#endif
    return true;
}
bool dk_clone_table(const DiskInfo *d, const char *file) {
    if (S.step == C_RUN || dk_change_open()) { app_toast("Another disk job is running. Wait until it finishes."); return false; }
    char why[400];
    open_for(WRITE_TABLE);
    write_ask_table(&S.a, file, d);
    if (!S.a.n_targets) {
        const char *no = write_target_no(&S.a, d);
        snprintf(why, sizeof why, "Conqueror can't write to this disk. %s.", no ? no : "Try again");
        close_all();
        app_toast("%s", why);
        return false;
    }
    check_go();
    return true;
}
void dk_clone_image(const ImageInfo *i, const char *password, int part) {
    if (S.step == C_RUN || dk_change_open()) { app_toast("Another disk job is running. Wait until it finishes."); return; }
    open_for(part ? WRITE_RESTORE_PART : WRITE_RESTORE);
    if (!write_ask_image(&S.a, i, password, part)) { close_all(); app_toast("Conqueror can't read this file."); return; }
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) for (int k = 0; k < dk_list()->count && !S.a.n_targets; k++) write_target(&S.a, &dk_list()->disks[k], true);
#endif
}

static DiskRead *ask(const char *op, char *args) {      /* args can have a password */
    DiskRead *r = NULL;
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) r = args ? disks_sample_read(op, NULL, NULL, args, app_wake) : NULL;
    else
#endif
    r = args ? disk_read_start(op, NULL, NULL, args, true, plat_ui_owner(), app_wake) : NULL;
    if (args) memset(args, 0, strlen(args));
    free(args);
    return r;
}
static void plan_go(void) {
    S.read = ask("write_plan", write_ask_json(&S.a));
    if (S.read) step_set(C_PLAN);
    else end_with(false, "Couldn't start. Nothing changed.");
}

/* The mounted NTFS and ReFS volumes of the source give their content from snapshots, so the user can work on. The writer locks the others. */
static bool snapshots_go(void) {
    char *args = malloc(400);
    size_t k = args ? (size_t)snprintf(args, 400, "{\"volumes\":[") : 0;
    S.volumes = 0;
    if (!args) return false;
#ifdef _WIN32
    for (int i = 0; S.a.disk && !dk_sample() && i < S.a.disk->n_parts && S.volumes < 26; i++) {
        const DiskPartInfo *p = &S.a.disk->parts[i];
        bool on = S.a.op == WRITE_COMPARE;
        for (int m = 0; m < S.a.n; m++) on = on || (S.a.part[m].on && S.a.part[m].number == p->number);
        if (!on || p->mount[0] == 0 || p->mount[1] != ':' || p->mount[2] || (_stricmp(p->fs, "NTFS") && _stricmp(p->fs, "ReFS"))) continue;
        k += (size_t)snprintf(args + k, 400 - k, "%s\"%c:\"", S.volumes ? "," : "", p->mount[0]);
        S.volumes++;
    }
#endif
    snprintf(args + k, 400 - k, "]}");
    if (!S.volumes) { free(args); return false; }
    S.shadow = ask("shadow", args);
    return S.shadow != NULL;
}

/* The request must name the disks as they are now: after a stop, the target has another table and another ID. */
static bool disks_fresh(void) {
    const DiskList *l = dk_list();
    if (!l) return false;
    for (int k = -1; k < S.a.n_targets; k++) {
        DiskInfo **d = k < 0 ? &S.a.disk : &S.a.target[k];
        const DiskInfo *now = NULL;
        if (!*d) continue;
#ifdef _WIN32
        for (int i = 0; i < l->count; i++) {
            const DiskInfo *x = &l->disks[i];
            if (x->number == (*d)->number && x->size == (*d)->size && !strcmp(x->serial, (*d)->serial) && !strcmp(x->model, (*d)->model)) now = x;
        }
#else
        /* the number is only a place in the list there */
        for (int i = 0; i < l->count; i++) {
            const DiskInfo *x = &l->disks[i];
            if (!strcmp(x->path, (*d)->path) && x->size == (*d)->size && !strcmp(x->serial, (*d)->serial) && !strcmp(x->model, (*d)->model)) now = x;
        }
#endif
        DiskInfo *copy = now ? disk_info_copy(now) : NULL;
        if (!copy) return false;
        disk_info_free(*d);
        *d = copy;
    }
    return true;
}

static void check_go(void) {
    char why[400];
    reads_free();
    S.error[0] = 0;
    memset(S.typed, 0, sizeof S.typed);
    if (!disks_fresh()) { snprintf(S.error, sizeof S.error, "One of these disks isn't here. Connect it, then try again."); step_set(C_CHOOSE); return; }
    for (int i = 0; i < S.a.n_targets && S.a.op != WRITE_COMPARE; i++)
        if (!dk_can_write(S.a.target[i], S.error, sizeof S.error)) { step_set(C_CHOOSE); return; }
    /* the view shows such a disk as it will be, so the question would not name all that goes away */
    for (int i = 0; i < S.a.n_targets && S.a.op != WRITE_COMPARE; i++)
        if (disk_queue_is(dk_planned(), S.a.target[i])) { snprintf(S.error, sizeof S.error, "The target has planned changes. Run them or clear the list first."); step_set(C_CHOOSE); return; }
    if (!write_place_here(&S.a)) {
        bool again = S.a.op == WRITE_CLONE_PART || S.a.op == WRITE_RESTORE_PART;
        if (again) { S.a.into = 0; S.a.place = S.a.room = 0; }
        snprintf(S.error, sizeof S.error, again ? "The partitions of the target changed. Choose the place again." : "The partitions of this disk changed. Close this, then start again.");
        step_set(C_CHOOSE);
        return;
    }
    if (write_ask_wrong(&S.a, why, sizeof why)) { snprintf(S.error, sizeof S.error, "%s", why); step_set(C_CHOOSE); return; }
    write_layout(&S.a);
    if (snapshots_go()) step_set(C_SNAPSHOT); else plan_go();
}

static void roots_find(void) {
    roots_free();
    if (S.a.op == WRITE_COMPARE) return;
    int n = 1;
    for (int i = 0; i < S.a.n_targets; i++) n += S.a.target[i]->n_parts;
    S.root = calloc((size_t)n, sizeof *S.root);
    for (int i = 0; S.root && i < S.a.n_targets; i++) for (int k = 0; k < S.a.target[i]->n_parts; k++) {
        const DiskPartInfo *p = &S.a.target[i]->parts[k];
        wchar_t w[300];
        if (one_part() && p->number != S.a.into) continue;
        if (dk_root_of(p->mount, w) && (S.root[S.n_root] = w_dup(w)) != NULL) S.n_root++;
    }
    if (S.n_root && !dk_sample()) S.seeds = ui_seeds_lost((const wchar_t *const *)S.root, S.n_root);
}

/* The row of the log, with the copies of the partition tables. A comparison changes nothing, so it has none. */
static void log_begin(void) {
    char disks[1400] = "", line[1800];
    S.log = 0;
    if (dk_sample() || S.a.op == WRITE_COMPARE) return;
    if (S.a.disk) disk_title(S.a.disk, disks, 200);
    else if (S.a.op == WRITE_RESTORE || S.a.op == WRITE_RESTORE_PART) snprintf(disks, sizeof disks, "An image");
    for (int i = 0; i < S.a.n_targets; i++) {
        char t[200];
        size_t n = strlen(disks);
        disk_title(S.a.target[i], t, sizeof t);
        snprintf(disks + n, sizeof disks - n, "%s%s", !n ? "" : i ? ", " : " to ", t);
    }
    int n = snprintf(line, sizeof line, "%s", title_of(&S.a));
    if (n > 0) dk_table_write(line + n, sizeof line - (size_t)n);
    S.log = disks_hist_job_begin(disks, title_of(&S.a), line);
}

static void apply_go(void) {
    char *args = malloc(40);
    if (args) snprintf(args, 40, "{\"write\":%d}", S.p.number);
    if (!dk_sample() && S.n_root) ui_seeds_let_go((const wchar_t *const *)S.root, S.n_root);
    S.read = ask("write_apply", args);
    memset(&S.i, 0, sizeof S.i);
    S.paused = S.stopping = false;
    S.warning[0] = 0;
    if (S.read) step_set(C_RUN); else end_with(false, "Couldn't start. Nothing changed.");
    if (S.read) log_begin();
}
static void stop_go(void) {
    if (S.paused) disk_read_say(S.read, "resume", 0);
    S.paused = false;
    S.stopping = true;
    disk_read_stop(S.read);
}

/* ---- each frame --------------------------------------------------------------------------------------------------------------------- */

static void shadow_step(void) {
    DiskReadInfo i;
    for (JsonNode *o; (o = disk_read_row(S.shadow)) != NULL; json_free(o)) {
        const char *v = json_get_str(o, "volume"), *p = json_get_str(o, "path");
        for (int k = 0; v && p && v[0] && k < S.a.disk->n_parts && S.a.n_snap < countof(S.a.snap); k++) if (S.a.disk->parts[k].mount[0] == v[0] && S.a.disk->parts[k].mount[1] == ':' && !S.a.disk->parts[k].mount[2]) {
            ImageSnap *s = &S.a.snap[S.a.n_snap++];
            s->number = S.a.disk->parts[k].number;
            snprintf(s->path, sizeof s->path, "%s", p);
            S.volumes--;
            break;
        }
    }
    disk_read_info(S.shadow, &i);
    if (S.step != C_SNAPSHOT) return;
    if (i.state >= DISK_READ_DONE) {
        end_with(false, !strcmp(i.code, "cancelled") ? write_fail_text("cancelled", NULL) : "Windows couldn't make a snapshot of the disk. Nothing changed. Close other backup programs, then try again.");
    } else if (S.volumes <= 0) plan_go();
}

static void plan_done(void) {
    const JsonNode *o = disk_read_result(S.read);
    if (S.i.state != DISK_READ_DONE || !write_plan_read(&S.p, &S.a, o)) {
        snprintf(S.message, sizeof S.message, "%s", S.i.message);
        end_with(false, S.i.state == DISK_READ_FAILED ? fail_text() : "Couldn't check the disks. Nothing changed.");
        return;
    }
    disk_read_free(S.read);
    S.read = NULL;
    disk_info_free(S.after);
    S.after = write_after(&S.a);
    roots_find();
    if (S.a.op == WRITE_COMPARE && S.p.can_apply && !S.p.loses_data) { apply_go(); return; }      /* a comparison changes nothing */
    dk_table_forget();
    for (int i = 0; i < S.a.n_targets; i++) dk_table_read(S.a.target[i]);
    step_set(C_CONFIRM);
    bare_announce(S.p.can_apply ? "Check the plan, then confirm." : "This can't start.", false);
}

/* The end of a real run of a clone, a restore or an erase, for the paired computers. */
static void notice_send(TaskResult result) {
    char text[TASK_NOTICE_MAX + 1];
    TaskNotice kind = erases() ? NOTICE_ERASE : restores() ? NOTICE_RESTORE : S.a.op == WRITE_CLONE || S.a.op == WRITE_CLONE_PART ? NOTICE_CLONE : NOTICE_KINDS;
    if (!dk_sample() && task_notice_text(kind, NULL, result, text, sizeof text)) ui_net_notice(text);
}

static void run_done(void) {
    char t[900];
    bool quit = S.quit_after, good = false;
    TaskResult result = TASK_FAILED;
    snprintf(S.message, sizeof S.message, "%s", S.i.message);
    if (S.i.state == DISK_READ_DONE) {
        WriteEnd e;
        write_end_read(&e, &S.a, disk_read_result(S.read));
        write_end_text(&e, &S.a, t, sizeof t);
#ifndef _WIN32
        if (!e.failed && S.warning[0]) { size_t n = strlen(t); snprintf(t + n, sizeof t - n, " %s", S.warning); }
#endif
        good = S.a.op == WRITE_COMPARE ? e.same : !e.failed && !e.bad;
        result = good ? TASK_GOOD : TASK_PART;
        S.again = e.failed > 0 && !edits();
        if (erases()) { doc_clear(&S.cert); doc_erase(&S.cert, json_get(disk_read_result(S.read), "result")); }
    } else {
        bool stopped = S.i.state == DISK_READ_STOPPED;
        S.again = S.a.op != WRITE_COMPARE && !edits() && !one_part() && (stopped || (strcmp(S.i.code, "identity") && strcmp(S.i.code, "changed") && strcmp(S.i.code, "cancelled")));
        if (stopped) snprintf(t, sizeof t, S.a.op == WRITE_COMPARE ? "Stopped." : erases() ? "Stopped. Only a part is erased. Start again to erase all of it." : edits() ? "Stopped. Look at the disk, then start again." : "Stopped. The target isn't complete.");
        else snprintf(t, sizeof t, "%s", fail_text());
    }
    if (!dk_sample() && S.n_root) ui_seeds_changed((const wchar_t *const *)S.root, S.n_root, true);
    bool hidden = S.hidden;
    bool off = S.off && good && !quit;
    S.ask = S.quit_after = S.hidden = S.off = false;
    end_with(good, t);
    notice_send(result);
    if (off) { S.off_at = bare_time() + 60; hidden = false; bare_announce("This PC turns off in 60 seconds.", false); }
    dk_refresh();
    shell_refresh_drives();
    if (quit) { close_all(); ui_vedit_window_close(); }       /* the close of the window that waited for this */
    else if (hidden && !ui_disks_shown()) {
        app_toast("%s", t);
        app.toast_cmd = UC_DISKS;
        app.toast_cmd_label = "Show";
        if (good) close_all();
    }
}

/* The first drive of a target that a user can take away. NULL: none has a drive letter. */
static const char *drive_to_eject(void) {
    const DiskList *l = dk_list();
    for (int i = 0; l && i < S.a.n_targets; i++) for (int k = 0; k < l->count; k++) {
        const DiskInfo *d = &l->disks[k], *t = S.a.target[i];
        if (d->bus != DISK_BUS_USB || d->number != t->number || d->size != t->size || strcmp(d->serial, t->serial)) continue;
        for (int m = 0; m < d->n_parts; m++) if (d->parts[m].mount[0]) return d->parts[m].mount;
    }
    return NULL;
}
static void eject_go(const char *mount) {
    wchar_t w[300];
    int n = w_from_u8(w, 296, mount, -1);
    if (n < 1) return;
    if (!plat_is_sep(w[n - 1])) { w[n] = PLAT_SEPC; w[n + 1] = 0; }
    const wchar_t *one[1] = { w };
    ui_cmd_on(UC_DRIVE_EJECT, active_tab(), one, 1);
}
static void power_step(void) {
    if (S.off_at <= 0) return;
    if (bare_time() < S.off_at) { bare_wake_in(0.5f); return; }
    S.off_at = 0;
    const char *why = dk_off_blocked();
    if (why) app_toast("%s", why);
    else if (!dk_sample() && !plat_power_off()) app_toast("Couldn't turn off this PC.");
}

void dk_clone_frame(void) {
    if (S.step == C_NONE) return;
    power_step();
    if (S.shadow) shadow_step();
    if (multi() && S.step == C_CHOOSE) multi_step();
    else if (S.read && S.step == C_CHOOSE) values_step();
    else if (S.read) {
        for (JsonNode *o; (o = disk_read_row(S.read)) != NULL; json_free(o)) {
            const char *w = json_get_str(o, "warning");
            if (w) snprintf(S.warning, sizeof S.warning, "%s", w);
        }
        disk_read_info(S.read, &S.i);
        if (S.i.state >= DISK_READ_DONE) { if (S.step == C_PLAN) plan_done(); else if (S.step == C_RUN) run_done(); }
    }
    if (S.step == C_RUN) bare_wake_in(0.25f);
}
void dk_clone_quit(void) { close_all(); }

/* ---- Choose ------------------------------------------------------------------------------------------------------------------------- */

static const char *disk_chip(int i, char *b, size_t cap) { disk_title(&dk_list()->disks[i], b, cap); return b; }
static const char *part_chip(int i, char *b, size_t cap) {
    if (!i) return "Full disk";
    snprintf(b, cap, "%s", S.a.part[i - 1].label);
    return b;
}
static void from_body(float w) {
    const DiskList *l = dk_list();
    int part = S.part, hit;
    bare_column(.width = BARE_GROW, .gap = 7) {
        head_of("From");
        if (S.a.disk && l) {
            int on = disk_find(l, S.a.disk);
            hit = dk_chips("cl_from", "Disk", w, l->count, disk_chip, on);
            if (hit >= 0 && hit != on) {
                if (l->disks[hit].system && S.a.op != WRITE_COMPARE) {      /* the running system has its own sheet */
                    close_all();
                    dk_pick(hit, 0);
                    ui_cmd(UC_DISKS_CLONE, active_tab());
                    return;
                }
                write_ask_disk(&S.a, &l->disks[hit], 0);
                S.part = 0;
                if (S.a.op == WRITE_CLONE_PART) S.a.op = WRITE_CLONE;
                return;
            }
        } else bare_row(.width = BARE_GROW, .gap = 9, .align = BARE_CENTER) { ui_icon(IC_IMAGE, 14, L.muted); bare_row(.width = BARE_GROW, .clip = true) text(S.a.file, L.font, L.text, false); }
        if (S.a.op == WRITE_COMPARE || S.a.n < 1) return;
        hit = dk_chips("cl_part", "Partition", w, S.a.n + 1, part_chip, part);
        if (hit < 0 || hit == part) return;
        S.part = hit;
        S.a.op = restores() ? hit ? WRITE_RESTORE_PART : WRITE_RESTORE : hit ? WRITE_CLONE_PART : WRITE_CLONE;
        for (int i = 0; i < S.a.n; i++) S.a.part[i].on = !hit || i == hit - 1;
        while (S.a.n_targets) { DiskInfo *d = disk_info_copy(S.a.target[0]); if (!d) break; write_target(&S.a, d, false); disk_info_free(d); }
    }
}

/* A place for one partition: free space or a partition that goes away. */
static void place_body(void) {
    const DiskInfo *d = S.a.n_targets ? S.a.target[0] : NULL;
    const WritePart *p = S.part > 0 && S.part <= S.a.n ? &S.a.part[S.part - 1] : NULL;
    int n = 0, shown = 0;
    if (!d || !p) return;
    DiskSeg *v = disk_segments(d, 400, 4, 2, &n);
    bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Place" }) {
        head_of("Place");
        for (int i = 0; i < n; i++) {
            const DiskPartInfo *q = v[i].part;
            char name[400], z[32], line[80];
            if (q && (q->kind != DISK_PART_DATA || q->system || (disk_find(dk_list(), S.a.disk) >= 0 && S.a.disk->number == d->number && q->number == p->number))) continue;
            if (!q && v[i].length < 2 * 1048576ull) continue;
            if (q) disk_part_title(q, name, sizeof name); else snprintf(name, sizeof name, "Unallocated");
            bool room = v[i].length >= p->min;
            disk_size_text(v[i].length, z, sizeof z);
            snprintf(line, sizeof line, "%s%s", z, !room ? ", too small" : q ? ", will be erased" : "");
            if (dk_choice(BARE_IDI("cl_place", (uint32_t)i), q ? IC_DRIVE : IC_ADD, name, line, S.a.room && S.a.into == (q ? q->number : 0) && S.a.place >= v[i].start && S.a.place < v[i].start + v[i].length, room))
                write_place(&S.a, v[i].start, v[i].length, q ? q->number : 0);
            shown++;
        }
        if (!shown) note("This disk has no place for a partition.");
    }
    free(v);
}

static void to_body(void) {
    const DiskList *l = dk_list();
    bool many = !one_part() && S.a.op != WRITE_COMPARE;
    bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "To" }) {
        head_of(S.a.op == WRITE_COMPARE ? "With" : "To");
        for (int i = 0; l && i < l->count; i++) {
            const DiskInfo *d = &l->disks[i];
            const char *no = write_target_no(&S.a, d);
            char name[160], z[32], line[200];
            bool on = write_has_target(&S.a, d);
            if (S.a.disk && !one_part() && disk_find(l, S.a.disk) == i) continue;
            disk_title(d, name, sizeof name);
            disk_size_text(d->size, z, sizeof z);
            snprintf(line, sizeof line, "%s%s%s", no ? no : z, no ? "" : ", ", no ? "" : disk_bus_name(d->bus));
            if (dk_choice(BARE_IDI("cl_to", (uint32_t)i), d->bus == DISK_BUS_USB ? IC_USB : IC_DRIVE, name, line, on, on || !no)) {
                write_target(&S.a, d, many ? !on : true);
                S.error[0] = 0;
            }
        }
        if (many && S.a.n_targets < 2) note("Select more than one disk to write to all of them at the same time.");
    }
}

/* The target after the job. The user drags the right edge of a partition. */
static void layout_bar(void) {
    static float w = 600;
    static int held = -1;
    static float from_x;
    static uint64_t from;
    DiskInfo *d = write_after(&S.a);
    int n = 0;
    uint64_t room = write_room(&S.a);
    if (!d || !room) { disk_info_free(d); return; }
    DiskSeg *v = disk_segments(d, w - 8, 20, 4, &n);
    bool any = false;
    bare_stack(.id = BARE_ID("cl_layout"), .width = BARE_GROW, .height = LAYOUT_H + 8, .radius = L.liquid ? 15.0f : 6.0f, .color = dk_well(), .clip = true,
               .a11y = { .role = BARE_ROLE_GROUP, .label = "Partitions on the target" }) {
        BareState st = bare_this();
        if (st.rect.w > 60 && fabsf(st.rect.w - w) > 0.5f) { w = st.rect.w; bare_wake(); }
        for (int i = 0; i < n; i++) dk_segment(d, &v[i], 0, LAYOUT_H, false, v[i].part ? 0 : 3, i + 1, n, 77);
        for (int i = 0; i < n; i++) {
            int k = -1;
            for (int m = 0; v[i].part && m < S.a.n; m++) if (S.a.part[m].on && S.a.part[m].number == v[i].part->number) k = m;
            if (k < 0 || !write_can_resize(&S.a, k)) continue;
            WritePart *p = &S.a.part[k];
            char label[300], value[32];
            float to;
            uint64_t most = write_most(&S.a, k), step = room / 200 > 1048576 ? room / 200 : 1048576;
            any = true;
            disk_size_text(p->size, value, sizeof value);
            snprintf(label, sizeof label, "Size of %s", p->label);
            BareId id = BARE_IDI("cl_edge", (uint32_t)k);
            bare_stack(.id = id, .position = BARE_ABSOLUTE, .x = v[i].x + v[i].w - 3, .y = 4, .width = 13, .height = LAYOUT_H, .align = BARE_CENTER, .justify = BARE_CENTER, .focusable = true,
                       .cursor = BARE_CURSOR_RESIZE_EW, .radius = 5, .border = 1, .border_color = BARE_CLEAR, .focus = { .border_color = L.accent },
                       .a11y = { .role = BARE_ROLE_SLIDER, .label = label, .value = value, .now = (float)((double)p->size / 1e9), .min = (float)((double)p->min / 1e9), .max = (float)((double)most / 1e9),
                                 .help = "Left and Right change the size." }) {
                BareState e = bare_this();
                bare_box(.width = 5, .height = LAYOUT_H * 0.5f, .radius = 2.5f, .color = e.hovered || e.pressed ? L.accent : L.muted, .passthrough = true);
                if (e.pressed) {
                    if (held != k) { held = k; from_x = bare_mouse().x; from = p->size; }
                    double by = (double)(bare_mouse().x - from_x) / (double)(w - 8) * (double)room, at = (double)from + by;
                    if (fabsf(bare_mouse().x - from_x) > 1) write_resize(&S.a, k, at < 0 ? 0 : (uint64_t)at);
                } else if (held == k) held = -1;
                if (e.focused) {
                    if (bare_key_pressed(BARE_KEY_RIGHT)) write_resize(&S.a, k, p->size + step);
                    if (bare_key_pressed(BARE_KEY_LEFT)) write_resize(&S.a, k, p->size > step ? p->size - step : 0);
                    if (bare_key_pressed(BARE_KEY_HOME)) write_resize(&S.a, k, 0);
                    if (bare_key_pressed(BARE_KEY_END)) write_resize(&S.a, k, most);
                }
                if (bare_a11y_value(id, &to)) write_resize(&S.a, k, to < 0 ? 0 : (uint64_t)((double)to * 1e9));
            }
        }
    }
    free(v);
    disk_info_free(d);
    if (any) note("Drag the edge of a partition to change its size.");
}

static void parts_body(void) {
    if (S.a.n < 1) return;
    bare_column(.width = BARE_GROW, .gap = 8) {
        head_of("Partitions");
        if (S.a.n_targets && write_layout(&S.a)) layout_bar();
        if (write_fixed(&S.a)) { note("This disk has logical partitions, so all partitions keep their place and size."); return; }
        bare_column(.width = BARE_GROW, .gap = 0) for (int i = 0; i < S.a.n; i++) {
            WritePart *p = &S.a.part[i];
            char line[400], z[32], to[32];
            bool on = p->on;
            disk_size_text(p->length, z, sizeof z);
            snprintf(line, sizeof line, "%s", p->label[0] ? p->label : "Partition");
            if (p->fs[0]) dk_join(line, sizeof line, p->fs);
            dk_join(line, sizeof line, z);
            if (on && S.a.n_targets && p->size && p->size != p->length) {
                disk_size_text(p->size, to, sizeof to);
                if (strcmp(to, z)) { size_t n = strlen(line); snprintf(line + n, sizeof line - n, " \xE2\x86\x92 %s", to); }
            }
            dk_check(BARE_IDI("cl_on", (uint32_t)i), line, &on);
            if (on != p->on) { p->on = on; S.error[0] = 0; for (int k = 0; k < S.a.n; k++) S.a.part[k].want = 0; write_layout(&S.a); }
        }
    }
}

/* The kind of the table on the target. Only an MBR disk has a choice: Conqueror has no safe way for a GPT disk to an MBR copy. */
static void style_body(void) {
    if (!write_can_gpt(&S.a)) return;
    bool was = S.a.gpt, efi = S.a.efi;
    bare_column(.width = BARE_GROW, .gap = 7) {
        head_of("Partition table of the copy");
        bare_row(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Partition table of the copy" }) {
            if (dk_chip(BARE_ID("cl_same"), "MBR, as it is", "MBR, as it is", !S.a.gpt, true, 0)) S.a.gpt = S.a.efi = false;
            if (dk_chip(BARE_ID("cl_gpt"), "GPT", "GPT", S.a.gpt, true, 0)) S.a.gpt = true;
        }
        if (S.a.gpt) note("For disks above 2 TB and new PCs. A PC starts from the copy only with UEFI, and Windows or Linux on it can need new start files.");
        if (S.a.gpt && write_can_efi(&S.a)) dk_check(BARE_ID("cl_efi"), "Add an empty partition for start files (260 MB)", &S.a.efi);
    }
    if (was == S.a.gpt && efi == S.a.efi) return;
    S.error[0] = 0;
    for (int k = 0; k < S.a.n; k++) { S.a.part[k].want = 0; if (write_fixed(&S.a)) S.a.part[k].on = true; }
    write_layout(&S.a);
}

static void options_body(void) {
    if (ui_button(BARE_ID("cl_more"), S.more ? IC_CHEVRON_U : IC_CHEVRON_D, S.more ? "Fewer options" : "More options", true, false).clicked) S.more = !S.more;
    if (!S.more) return;
    style_body();
    bare_column(.width = BARE_GROW, .gap = 2) {
        bool check = !S.a.no_check;
        dk_check(BARE_ID("cl_check"), "Read the target again and check it at the end", &check);
        S.a.no_check = !check;
        if (!one_part()) dk_check(BARE_ID("cl_ids"), "New IDs, so both disks can stay connected", &S.a.new_ids);
        dk_check(BARE_ID("cl_delta"), "Write only what changed, for a target that has an older copy", &S.a.delta);
        dk_check(BARE_ID("cl_all"), "Include empty space, for a later recovery of deleted files", &S.a.all);
        if (!S.a.all) dk_check(BARE_ID("cl_clean"), "Erase the empty space of the target, so no old files stay there", &S.a.clean);
        if (S.a.disk) dk_check(BARE_ID("cl_bad"), "Go on when a part can't be read", &S.a.skip_bad);
    }
}

/* ---- Confirm, Run and End ------------------------------------------------------------------------------------------------------------- */

static void confirm_body(void) {
    char line[900], name[200];
    int tone = S.p.loses_data || !S.p.can_apply ? 1 : 0;
    if (S.a.op == WRITE_FIX) dk_fix_confirm(&S.a);
    for (int i = 0; i < S.a.n_targets; i++) {
        const DiskInfo *d = S.a.target[i];
        uint64_t start = 0;
        for (int k = 0; k < d->n_parts; k++) if (d->parts[k].number == S.a.into) start = d->parts[k].start;
        disk_title(d, name, sizeof name);
        if (S.a.n_targets > 1) head_of(name);
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) { bare_row(.width = 36) dk_label("Now"); dk_bar(d, one_part() ? start ? start : ~0ull : 0, tone, !one_part(), (uint32_t)i * 2); }
    }
    if (S.after) bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) { bare_row(.width = 36) dk_label("After"); dk_bar(S.after, S.a.place, 2, !one_part(), WRITE_TARGETS * 2 + 1); }
    if (S.p.can_apply && S.p.bytes) {
        char z[32];
        disk_size_text(S.p.bytes, z, sizeof z);
        snprintf(line, sizeof line, S.a.delta ? "At most %s to write. Conqueror compares first, and writes only what is different." : "%s to write.", z);
        para(line, L.text);
    }
    if (!S.p.can_apply) para("This can't start. Correct what is below, then check again.", L.text);
    int passed = 0;
    for (int i = 0; i < S.p.n_checks; i++) {
        const WriteCheck *c = &S.p.check[i];
        if (c->status == DISK_CHECK_OK) { passed++; continue; }
        write_check_text(c, line, sizeof line);
        bare_row(.width = BARE_GROW, .gap = 9, .align = BARE_START) {
            bare_row(.pad = { 3, 0, 0, 0 }) ui_icon(IC_WARN, 13, c->status == DISK_CHECK_FAIL ? L.danger : L.warn);
            bare_row(.width = BARE_GROW) para(line, L.text);
        }
    }
    if (passed) {
        snprintf(line, sizeof line, passed == 1 ? "1 check passed" : "%d checks passed", passed);
        bare_row(.gap = 8, .align = BARE_CENTER) { ui_icon(IC_CHECK, 12, L.good); dk_label(line); }
    }
}
static const DiskPartInfo *part_lost(const DiskInfo *d) {
    for (int k = 0; one_part() && k < d->n_parts; k++) if (S.a.into && d->parts[k].number == S.a.into) return &d->parts[k];
    return NULL;
}
static bool words_ok(void) {
    if (!S.p.loses_data) return true;
    for (int i = 0; i < S.a.n_targets; i++) if (!disk_confirm_ok(S.a.target[i], S.typed[i])) return false;
    return S.a.n_targets > 0;
}
static void words_body(void) {
    char line[900], more[400] = "";
    if (S.seeds == 1) snprintf(more, sizeof more, "A seed on another drive needs a file here. Its content will be lost too. Bring the seed back first to keep it.");
    else if (S.seeds) snprintf(more, sizeof more, "%d seeds on other drives need files here. Their content will be lost too. Bring the seeds back first to keep them.", S.seeds);
    for (int i = 0; i < S.a.n_targets; i++) {
        const DiskInfo *d = S.a.target[i];
        const DiskPartInfo *p = part_lost(d);
        char name[160];
        disk_title(d, name, sizeof name);
        if (S.a.op == WRITE_CLEAR && !d->n_parts) snprintf(line, sizeof line, "%s gets a new, empty partition table.", name);
        else if (S.a.op == WRITE_TABLE) snprintf(line, sizeof line, "The saved table takes the place of the partition table of %s. You can't open files on partitions that the saved table doesn't have.", name);
        else if (erases() && S.a.erase.what == ERASE_GAPS) snprintf(line, sizeof line, "Conqueror overwrites the unallocated space of %s. Its partitions stay as they are. Nobody can recover deleted partitions from there after it.", name);
        else if (one_part() && !p) snprintf(line, sizeof line, "A new partition goes to the empty space of %s. Its other partitions stay as they are.", name);
        else dk_loss_text(d, p, line, sizeof line);
        dk_loss_box(line, i ? "" : more);
        dk_word_field(BARE_IDI("cl_word", (uint32_t)i), d, S.typed[i], sizeof S.typed[i]);
    }
}

static const char *start_word(void) {
    static const char *const t[] = { "Change", "Change", "Remove all", "Make partitions", "Format", "Erase", "Write", "Repair", "Change", "Write", "Write" };
    if (S.a.op == WRITE_FIX && S.a.fix.what == FIX_BASIC) return "Convert";
    return edits() ? t[S.a.op - WRITE_EDIT] : restores() || S.a.op == WRITE_TABLE ? "Restore" : "Clone";
}
static const char *phase_word(void) {
    if (S.stopping) return "Stopping";
    if (S.paused) return "Paused";
    if (S.a.op == WRITE_COMPARE) return "Comparing";
    if (!strcmp(S.i.phase, "check") || !strcmp(S.i.phase, "test_read") || !strcmp(S.i.phase, "before")) return "Checking";
    if (erases()) return "Erasing";
    if (S.a.op == WRITE_FIX) return S.a.fix.what == FIX_BASIC ? "Writing" : "Repairing";
    if (edits()) return "Writing";
    return S.i.total ? restores() || S.a.op == WRITE_TABLE ? "Restoring" : "Cloning" : "Starting";
}
static float run_part(void) { return S.i.total ? (float)((double)S.i.done / (double)S.i.total) : 0; }
static void run_text(char *out, size_t cap) {
    char a[32], b[32];
    out[0] = 0;
    if (!S.i.total) return;
    if (S.a.op == WRITE_USB_WINDOWS) { snprintf(out, cap, "%d%%", (int)(run_part() * 100)); return; }      /* dism tells only its part */
    fmt_size(a, sizeof a, S.i.done);
    fmt_size(b, sizeof b, S.i.total);
    snprintf(out, cap, "%s of %s", a, b);
    if (S.paused || S.stopping) return;
    char more[60];
    if (S.i.rate) { fmt_size(a, sizeof a, S.i.rate); snprintf(more, sizeof more, "%s/s", a); dk_join(out, cap, more); }
    copy_left_text(S.i.left_ms, more, sizeof more);
    if (more[0]) dk_join(out, cap, more);
}
static void run_buttons(uint32_t key) {
    /* "Paused" while dism writes: the user can take the disk out then */
    if (write_can_pause(&S.a) && ui_button(BARE_IDI("cl_pause", key), S.paused ? IC_PLAY : IC_PAUSE, S.paused ? "Continue" : "Pause", !S.stopping, false).clicked) {
        S.paused = !S.paused;
        disk_read_say(S.read, S.paused ? "pause" : "resume", 0);
    }
    if (ui_button(BARE_IDI("cl_stop", key), 0, "Stop", !S.stopping, false).clicked) stop_go();
}

void dk_clone_card(void) {
    char t[300];
    if (S.step != C_RUN || !S.hidden) return;
    run_text(t, sizeof t);
    bare_column(.id = BARE_ID("cl_card"), .width = BARE_GROW, .padding = 14, .gap = 8, .radius = L.liquid ? 16.0f : 6.0f, .color = L.field, .border = 1, .border_color = app.high_contrast ? L.edge : BARE_CLEAR,
                .a11y = { .role = BARE_ROLE_GROUP, .label = phase_word() }) {
        dk_tank(run_part(), phase_word(), t, "");
        bare_row(.width = BARE_GROW, .gap = 8) {
            bare_box(.width = BARE_GROW, .height = 1);
            run_buttons(1);
            if (ui_button(BARE_ID("cl_show"), 0, "Show", true, false).clicked) S.hidden = false;
        }
    }
}

static void ask_sheet(void) {
    bool later = S.a.op != WRITE_COMPARE;
    SHEET("cl_ask", "A disk job is running", 480) {
        text("A disk job is running", 17, L.text, true);
        para(later && (edits() || one_part()) ? "If it stops, the disk isn't ready. You can start it again from the beginning." : later ? "If it stops, the target isn't complete. You can start it again later, and it writes only what is missing." : "You can stop it. It changes nothing.", L.text);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_box(.width = BARE_GROW, .height = 1);
            if (ui_button(BARE_ID("cl_ask_stop"), 0, "Stop and close", true, false).clicked) { S.quit_after = true; S.ask = false; stop_go(); }
            if (ui_button(BARE_ID("cl_ask_keep"), 0, "Keep working", true, true).clicked) S.ask = false;
        }
    }
}

void dk_clone_sheet(bool esc) {
    const DiskInfo *trial = NULL;
    if (S.ask) { if (esc) S.ask = false; else ask_sheet(); return; }
    const char *title = title_of(&S.a);
    if (!bare_key_down(BARE_KEY_ENTER) && !bare_key_down(BARE_KEY_SPACE)) S.up = true;      /* the key of the last step is no answer for this one */
    bool armed = S.up && bare_time() - S.at > 0.45, close = false, back = false, check = false, start = false, newpc = false;
    bool go = armed && !bare_focused() && bare_key_pressed(BARE_KEY_ENTER);
    if (!armed) bare_wake_in(0.1f);
    if (esc) { if (S.step == C_RUN) S.hidden = true; else close_all(); return; }
    float w = S.step == C_CHOOSE && !edits() ? 760.0f : 640.0f;
    if (w > app.win.x - 24) w = app.win.x - 24;
    char t[400], why[400] = "";
    bool wrong = S.step == C_CHOOSE && write_ask_wrong(&S.a, why, sizeof why);
    bool words = S.step == C_CONFIRM && S.p.can_apply && S.p.loses_data;
    SHEET("cl_sheet", title, w) {
        bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) {
            ui_icon(erases() ? IC_DELETE : edits() ? IC_DRIVE : restores() || S.a.op == WRITE_TABLE ? IC_HISTORY : IC_COPY, 18, L.accent);
            bare_row(.width = BARE_GROW, .clip = true) text(title, 17, L.text, true);
            if (S.a.op != WRITE_COMPARE) bare_row(.pad = { 4, 10, 4, 10 }, .radius = L.liquid ? 11.0f : 4.0f, .color = dk_alpha(L.warn, L.dark ? 40 : 50), .border = app.high_contrast ? 1.0f : 0, .border_color = L.warn)
                text("Experimental", 11.5f, L.text, true);
        }
        float most = app.win.y - 190 - (S.error[0] || why[0] ? 40 : 0);
        bare_column(.id = BARE_IDI("cl_body", (uint32_t)S.step), .width = BARE_GROW, .max_height = most < 90 ? 90 : most, .pad = { 3, 8, 4, 3 }, .gap = S.step == C_CHOOSE ? 15.0f : 10.0f, .scroll = BARE_SCROLL_Y) switch (S.step) {
            case C_CHOOSE:
                if (edits()) {
                    if (multi()) dk_multi_body(&S.a, S.read != NULL, &S.more); else if (erases() || media()) dk_media_body(&S.a, w - 60, S.read != NULL, &S.more); else if (S.a.op == WRITE_FIX) dk_fix_body(&S.a); else dk_edit_body(&S.a, w - 60);
                    if (!dk_rights()) note(T_ASK_RIGHTS);
                    break;
                }
                from_body(w - 60);
                if (S.step != C_CHOOSE) break;
                to_body();
                if (one_part()) place_body(); else if (S.a.op != WRITE_COMPARE) parts_body();
                if (S.a.op != WRITE_COMPARE) options_body();
                if (!dk_write_rights()) note(T_ASK_RIGHTS);
                break;
            case C_SNAPSHOT: case C_PLAN:
                bare_row(.gap = 12, .align = BARE_CENTER, .pad = { 10, 0, 10, 0 }) {
                    ui_icon(IC_REFRESH, 16, L.accent);
                    bare_column(.gap = 4) { text(S.step == C_PLAN ? "Checking the disks" ELL : "Making a snapshot of the disk" ELL, L.font, L.text, true); dk_label("Nothing changes yet."); }
                }
                break;
            case C_CONFIRM: confirm_body(); if (words) words_body(); break;
            case C_RUN:
                run_text(t, sizeof t);
                dk_tank(run_part(), phase_word(), t, "");
                dk_label(erases() ? "You can stop it. What is erased by then stays erased." : S.a.op == WRITE_USB_WINDOWS ? "This takes 10 to 60 minutes. The disk doesn't start a PC until the end." : media() || multi() ? "You can stop it. The stick doesn't start a PC until the end." : edits() ? "Conqueror checks each write." : S.a.op == WRITE_COMPARE ? "This changes nothing." : "You can stop it. The target isn't complete until the end.");
                dk_label("Keep this PC on and the disks connected.");
                if (!edits() || erases()) dk_check(BARE_ID("cl_off"), "Turn off this PC at the end", &S.off);
                break;
            default:
                bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_START, .pad = { 6, 0, 6, 0 }) {
                    ui_icon(S.good ? IC_CHECK : IC_WARN, 18, S.good ? L.good : L.warn);
                    bare_row(.width = BARE_GROW) para(S.end, L.text);
                }
                if (S.details) dk_label(S.message);
                if (S.cert.n) bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER) {
                    static const char *const f[] = { "HTML", "Text", "JSON" };
                    static const DocFormat as[] = { DOC_HTML, DOC_TEXT, DOC_JSON };
                    if (ui_button(BARE_ID("cl_cert"), 0xE74E, "Save certificate" ELL, true, false).clicked) dk_save_doc(&S.cert, S.a.n_targets > 1 ? "Certificate of the erase of disks" : "Certificate of the erase", as[S.cert_format]);
                    for (int i = 0; i < 3; i++) if (dk_chip(BARE_IDI("cl_cert_fmt", (uint32_t)i), f[i], f[i], S.cert_format == i, true, 0)) S.cert_format = i;
                }
                if (S.off_at > 0) bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                    int left = (int)(S.off_at - bare_time()) + 1;
                    snprintf(t, sizeof t, left == 1 ? "This PC turns off in 1 second." : "This PC turns off in %d seconds.", left);
                    bare_row(.width = BARE_GROW) para(t, L.text);
                    if (ui_button(BARE_ID("cl_stay"), 0, "Keep it on", true, false).clicked) S.off_at = 0;
                }
                break;
        }
        if (S.step == C_NONE) return;
        if (S.error[0]) para(S.error, L.danger);
        else if (wrong && S.a.n_targets && !(edits() && !S.a.edit.known && S.a.op == WRITE_EDIT)) para(why, edits() ? L.muted : L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            if (S.step == C_CONFIRM && S.a.op != WRITE_TABLE && ui_button(BARE_ID("cl_back"), 0, "Back", true, false).clicked) back = true;
            if (S.step == C_END && !S.good && S.message[0] && ui_button(BARE_ID("cl_details"), 0, S.details ? "Less details" : "More details", true, false).clicked) S.details = !S.details;
            bare_box(.width = BARE_GROW, .height = 1);
            if (S.step < C_RUN && ui_button(BARE_ID("cl_cancel"), 0, "Cancel", true, false).clicked) close = true;
            switch (S.step) {
            case C_CHOOSE:
                if (S.a.op == WRITE_EDIT && !S.a.edit.known) {
                    if ((ui_button(BARE_ID("cl_read"), dk_rights() ? 0 : IC_SHIELD, S.read ? "Reading" ELL : "Read values", !S.read, true).clicked && armed) || (go && !S.read)) values_go();
                    break;
                }
                if (ui_button(BARE_ID("cl_next"), 0, S.a.op == WRITE_COMPARE ? "Compare" : "Continue", !wrong, true).clicked && armed) check = true; check = check || (go && !wrong); break;
            case C_CONFIRM:
                if (!S.p.can_apply) check = ui_button(BARE_ID("cl_again"), IC_REFRESH, "Check again", true, true).clicked && armed;
                else start = dk_start_button(BARE_ID("cl_start"), start_word(), S.p.loses_data, armed && !dk_table_waits() && words_ok());
                break;
            case C_RUN: run_buttons(0); if (ui_button(BARE_ID("cl_hide"), 0, "Hide", true, false).clicked) S.hidden = true; break;
            case C_END:
                if (S.again && ui_button(BARE_ID("cl_go_on"), 0, "Continue", true, false).clicked && armed) { S.a.delta = true; check = true; }
                if (S.good && S.a.op != WRITE_COMPARE && drive_to_eject() && ui_button(BARE_ID("cl_eject"), IC_DRIVE, "Eject", true, false).clicked) eject_go(drive_to_eject());
                if (S.good && S.a.op == WRITE_CLONE && S.a.n_targets && ui_button(BARE_ID("cl_trial"), 0, "Try it in a virtual PC" ELL, true, false).clicked && armed) trial = S.a.target[0];
                if (S.good && restores() && ui_button(BARE_ID("cl_newpc"), 0, "For a new PC" ELL, true, false).clicked) close = newpc = true;
                if (ui_button(BARE_ID("cl_done"), 0, "Done", true, true).clicked || go) close = true;
                break;
            default: break;
            }
        }
    }
    if (trial) { DiskInfo *d = disk_info_copy(trial); close_all(); if (d) dk_trial_show(d); disk_info_free(d); }
    else if (close) { close_all(); if (newpc) ui_cmd(UC_DISKS_NEWPC, active_tab()); }
    else if (back) { reads_free(); step_set(C_CHOOSE); }
    else if (check) check_go();
    else if (start && S.p.can_apply && words_ok()) apply_go();
}
