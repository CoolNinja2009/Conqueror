/* ui_images.c: the page Images of the Disks view and its sheets (docs/plans/m24-disk-suite.md, group E): a new image of a disk or a file, the
 * recent images, the partitions and the files of an image, the check, virtual disks and ISO files. ConquerorDisk does the work
 * (docs/notes/disks-image-protocol.md). A restore writes to a disk, so it has the sheet of a clone (ui_clone.c).
 *
 * An image of a disk that is in use comes from snapshots (disks_shadow.c), so the user can work on. */
#include "ui_disks_int.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "copy_jobs.h"
#include "db.h"
#include "disk_found.h"
#include "disk_images.h"
#include "ui_commands.h"
#include "ui_disks_sample.h"
#include "util.h"
#include "disk_trial.h"
#include "words.h"
#include "plat/plat_file.h"
#include "plat/plat_disks.h"
#include "plat/plat_sync.h"
#include "plat/plat_ui.h"
#include "plat/plat_vdisk.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

#define JOBS 6
#define PAGE 500
#define ROW_H 28.0f
#define IC_ARCHIVE 0xE7B8u

typedef enum Kind { K_NONE = 0, K_MAKE, K_IMAGE, K_NEW, K_GROW, K_ISO, K_TRIAL } Kind;
typedef enum Work { W_MAKE = 0, W_CHECK, W_ISO, W_COMPACT, W_GROW, W_NEW, W_EXTRACT, W_ATTACH, W_DETACH } Work;

typedef struct Local { PlatThread *thread; PlatAtomic done; bool attach; PlatVdiskEnd end; uint32_t err; char mount[600]; wchar_t *path; } Local;   /* an attach without more rights */

typedef struct Job {
    Work work;
    char title[260], file[2300];
    DiskRead *read, *shadow;
    Local *local;
    ImageAsk *ask;             /* waits for its snapshots */
    int volumes;
    DiskReadInfo i;
    bool paused, stop, keep;   /* keep: the sheet shows its end too */
    bool disk;                 /* the files come from a partition, not from an image */
    double started;
    DkImageDone done; void *ctx;       /* a backup job waits for the end */
    bool far;                          /* then it goes to a remote location */
} Job;

typedef struct File { char *name; uint64_t size; int64_t time; char kind, change; bool on; } File;      /* change: a place in changes[] */
static const char *const changes[] = { "new", "gone", "changed", "renamed" }, *const change_say[] = { "New", "Deleted", "Changed", "Renamed" };

static struct {
    Kind kind;
    char error[300];
    bool more, up;
    ImageAsk a;
    /* an image */
    ImageInfo info;
    char path[2300], password[128];
    bool known, files, wrong, diff;      /* diff: the files that changed since the image `old` */
    char old[2300];
    DiskRead *read, *guard;    /* image_info, image_list, image_diff; image_protect */
    int part;                  /* the place in info.part */
    char folder[2048];
    File *file; int n_file, total; bool listed;
    char result[300]; bool good;
    DiskInfo *disk; int at;    /* the files of a partition of a disk, not of an image. at: its place in disk->parts */
    char note[300];
    /* a new virtual disk, a new size, an ISO file */
    char name[200], dir[2048], size[24], from[2300];
    ImageFormat format;
    bool fixed, disc;
    TrialAsk trial; int memory;       /* memory: a place in trial_gb[] */
    bool far;                          /* a new image: then copy it to a remote location */
} S;
static struct {
    Job job[JOBS];
    int n;
    char *recent;
    bool loaded;
    DiskTrial *trial;          /* a virtual PC with an image */
    bool trial_seen;           /* the look for an earlier one was there */
} C;

/* ---- requests ------------------------------------------------------------------------------------------------------------- */

static DiskRead *ask(const char *op, const char *args) {
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) return disks_sample_read(op, NULL, NULL, args, app_wake);
#endif
    return disk_image_start(op, args, app_wake);
}
static DiskRead *ask_free(const char *op, char *args) {      /* args can have a password */
    DiskRead *r = args ? ask(op, args) : NULL;
    if (args) memset(args, 0, strlen(args));
    free(args);
    return r;
}
static void note(const char *s) { bare_text(s, .font = app.font, .size = 12, .color = L.muted); }
static const char *leaf_of(const char *path) {
    const char *l = path;
    for (const char *s = path; *s; s++) if (plat_is_sep((unsigned char)*s) && s[1]) l = s + 1;
    return l;
}
static void recent_load(void) {
    if (C.loaded) return;
    C.loaded = true;
    char *t = calloc(1, 70000);
    if (dk_sample()) C.recent = image_recent_add("D:\\Images\\Windows 2026-12.cqimg\nD:\\VMs\\Test PC.vhdx\nE:\\Downloads\\archlinux-2026.12.01-x86_64.iso", "");
    else if (t && db_get_text("images.recent", t, 70000)) C.recent = image_recent_add(t, "");
    free(t);
}
static void recent_put(const char *path, bool add) {
    recent_load();
    char *n = add ? image_recent_add(C.recent, path) : image_recent_drop(C.recent, path);
    if (!n) return;
    free(C.recent);
    C.recent = n;
    if (!dk_sample()) db_set_text("images.recent", n);
}

/* ---- the sheet -------------------------------------------------------------------------------------------------------------- */

static void files_free(void) {
    for (int i = 0; i < S.n_file; i++) free(S.file[i].name);
    free(S.file);
    S.file = NULL;
    S.n_file = S.total = 0;
    S.listed = false;
}
static void sheet_close(void) {
    disk_read_free(S.read);
    disk_read_free(S.guard);
    disk_info_free(S.disk);
    files_free();
    image_ask_free(&S.a);
    memset(&S, 0, sizeof S);
}
bool dk_image_open(void) { return S.kind != K_NONE; }
void dk_image_free(void) { if (S.kind) sheet_close(); }

static void info_ask(void) {
    disk_read_free(S.read);
    S.wrong = S.known = false;
    memset(&S.info, 0, sizeof S.info);
    char *r = image_ref_json(S.path, S.password, NULL);
    size_t n = r ? strlen(r) + 20 : 0;
    char *a = r ? malloc(n) : NULL;
    if (a) snprintf(a, n, "{\"image\":%s}", r);
    if (r) memset(r, 0, strlen(r));
    free(r);
    S.read = ask_free("image_info", a);
    if (!S.read) snprintf(S.error, sizeof S.error, "Couldn't start. Try again.");
}
static void image_show(const char *path) {
    char p[2300];
    snprintf(p, sizeof p, "%s", path);
    sheet_close();
    S.kind = K_IMAGE;
    snprintf(S.path, sizeof S.path, "%s", p);
    info_ask();
}
static void list_ask(void) {
    char more[64];
    if (S.read || S.diff || !S.known || S.part >= S.info.n_parts) return;
    if (S.disk) {
        char *f = image_quote(S.folder), *a = f ? malloc(strlen(f) + 80) : NULL;
        if (a) sprintf(a, "{\"folder\":%s,\"from\":%d,\"count\":%d}", f, S.n_file, PAGE);
        S.read = a ? dk_read("fs_list", S.disk, &S.disk->parts[S.at], a, true) : NULL;
        free(a);
        free(f);
        if (!S.read) snprintf(S.error, sizeof S.error, "Couldn't start. Try again.");
        return;
    }
    char *r = image_ref_json(S.path, S.password, NULL), *f = image_quote(S.folder);
    size_t n = (r ? strlen(r) : 0) + (f ? strlen(f) : 0) + 120;
    char *a = r && f ? malloc(n) : NULL;
    snprintf(more, sizeof more, "\"from\":%d,\"count\":%d", S.n_file, PAGE);
    if (a) snprintf(a, n, "{\"image\":%s,\"part\":%d,\"folder\":%s,%s}", r, S.info.part[S.part].number, f, more);
    if (r) memset(r, 0, strlen(r));
    free(r);
    free(f);
    S.read = ask_free("image_list", a);
}
static void folder_open(const char *path) {
    char p[2048];
    snprintf(p, sizeof p, "%s", path);
    disk_read_free(S.read);
    S.read = NULL;
    files_free();
    snprintf(S.folder, sizeof S.folder, "%s", p);
    S.error[0] = 0;
    list_ask();
}

/* The files that changed from another image to this one. */
static void diff_ask(void) {
    if (!S.known || S.part >= S.info.n_parts) return;
    disk_read_free(S.read);
    files_free();
    S.files = S.diff = true;
    S.error[0] = 0;
    S.read = ask_free("image_diff", image_diff_json(S.old, S.path, S.password, S.info.part[S.part].number));
    if (!S.read) snprintf(S.error, sizeof S.error, "Couldn't start. Try again.");
}
static char *u8(const wchar_t *w);
static void diff_open(void) {
    const char *leaf = leaf_of(S.path);
    if (S.info.before[0]) snprintf(S.old, sizeof S.old, "%.*s%.*s", (int)(leaf - S.path), S.path, 290, S.info.before);
    else {
        wchar_t **v = NULL;
        int n = dk_sample() ? 0 : shell_pick_files(NULL, L"Choose the older image", &v);
        char *p = n > 0 ? u8(v[0]) : NULL;
        for (int i = 0; i < n; i++) free(v[i]);
        free(v);
        if (!p) return;
        snprintf(S.old, sizeof S.old, "%s", p);
        free(p);
    }
    diff_ask();
}
static void protect_ask(bool on) {
    char *p = image_quote(S.path), *a = p ? malloc(strlen(p) + 40) : NULL;
    if (a) sprintf(a, "{\"path\":%s,\"on\":%s}", p, on ? "true" : "false");
    free(p);
    disk_read_free(S.guard);
    S.guard = ask_free("image_protect", a);
}
static void guard_step(void) {
    DiskReadInfo i;
    disk_read_info(S.guard, &i);
    if (i.state < DISK_READ_DONE) return;
    if (i.state == DISK_READ_DONE) { const JsonNode *x = json_get(disk_read_result(S.guard), "protected"); S.info.is_protected = x && x->type == JSON_TRUE; }
    else {
        S.info.is_protected = !S.info.is_protected;      /* the box showed the choice before the answer */
        snprintf(S.error, sizeof S.error, "%s", image_fail_text(i.code, i.message));
    }
    disk_read_free(S.guard);
    S.guard = NULL;
}

static const char *disk_fail_text(const char *code, const char *message) {
    if (!strcmp(code, "unsupported")) return "Conqueror can't read this file system. It reads NTFS, FAT, exFAT, ext4, XFS, Btrfs, HFS+ and APFS, but not encrypted drives and not drives over several disks.";
    if (!strcmp(code, "cancelled")) return "Conqueror needs your permission to read a drive that " W_OS " can't open.";
    if (!strcmp(code, "identity")) return "This isn't the disk that was in the list. Refresh the disks.";
    return image_fail_text(code, message);
}

static void read_step(void) {
    DiskReadInfo i;
    disk_read_info(S.read, &i);
    if (!S.known) {
        for (JsonNode *o; (o = disk_read_row(S.read)) != NULL; json_free(o)) image_info_part(&S.info, o);
        if (i.state < DISK_READ_DONE) return;
        if (i.state == DISK_READ_DONE && image_info_read(&S.info, disk_read_result(S.read))) {
            S.known = true;
            for (int k = 1; k < S.info.n_parts; k++) if (S.info.part[k].length > S.info.part[S.part].length) S.part = k;      /* the one with the files, mostly */
            S.error[0] = 0;
            snprintf(S.info.path, sizeof S.info.path, "%.2047s", S.path);
            recent_put(S.path, true);
#ifdef CONQUEROR_DEV_TOOLS
            if (dk_sample() && disks_sample_has("files")) { disk_read_free(S.read); S.read = NULL; S.files = true; folder_open(""); return; }
#endif
        } else if (!strcmp(i.code, "password")) {
            S.wrong = true;
            snprintf(S.error, sizeof S.error, "%s", S.password[0] ? image_fail_text("password", NULL) : "");
        } else snprintf(S.error, sizeof S.error, "%s", i.state == DISK_READ_DONE ? "Conqueror doesn't know this kind of file." : image_fail_text(i.code, i.message));
        disk_read_free(S.read);
        S.read = NULL;
        return;
    }
    for (JsonNode *o; (o = disk_read_row(S.read)) != NULL; json_free(o)) {
        const char *n = json_get_str(o, S.diff ? "path" : "name"), *k = json_get_str(o, "kind"), *c = S.diff ? json_get_str(o, "change") : NULL;
        if (!n) continue;
        if (!(S.n_file & (S.n_file - 1))) {
            File *v = realloc(S.file, (size_t)(S.n_file ? S.n_file * 2 : 1) * sizeof *v);
            if (!v) continue;
            S.file = v;
        }
        File *f = &S.file[S.n_file];
        memset(f, 0, sizeof *f);
        if (!(f->name = malloc(strlen(n) + 1))) continue;
        strcpy(f->name, n);
        f->size = (uint64_t)json_get_num(o, "size", 0);
        f->time = (int64_t)json_get_num(o, "time", 0);
        f->kind = k && !strcmp(k, "folder") ? 1 : k && !strcmp(k, "link") ? 2 : 0;
        for (int x = 0; c && x < countof(changes); x++) if (!strcmp(c, changes[x])) f->change = (char)(x + 1);
        S.n_file++;
    }
    if (i.state < DISK_READ_DONE) return;
    if (S.diff) S.total = S.n_file;
    else if (i.state == DISK_READ_DONE) {
        const char *n = json_get_str(disk_read_result(S.read), "note"), *fs = json_get_str(disk_read_result(S.read), "fs");
        S.total = (int)json_get_num(disk_read_result(S.read), "total", 0);
        snprintf(S.note, sizeof S.note, "%s", n ? n : "");
        if (S.disk && fs) snprintf(S.info.part[0].fs, sizeof S.info.part[0].fs, "%s", fs);
    }
    if (i.state != DISK_READ_DONE) snprintf(S.error, sizeof S.error, "%s", S.disk ? disk_fail_text(i.code, i.message) : image_fail_text(i.code, i.message));
    S.listed = true;
    disk_read_free(S.read);
    S.read = NULL;
}

/* ---- the work ----------------------------------------------------------------------------------------------------------------- */

static void page_show(void) { if (ui_disks_shown()) dk_page(DK_IMAGES); else ui_cmd(UC_DISKS_IMAGES, active_tab()); }

void dk_image_show(const char *path) { image_show(path); page_show(); }
static Job *job_new(Work w, const char *title, const char *file) {
    if (C.n == JOBS) { app_toast("%d jobs are running. Wait until one finishes.", JOBS); return NULL; }
    Job *j = &C.job[C.n++];
    memset(j, 0, sizeof *j);
    j->work = w;
    j->started = bare_time();
    snprintf(j->title, sizeof j->title, "%s", title);
    snprintf(j->file, sizeof j->file, "%s", file);
    return j;
}
static void local_free(Local *l) {
    if (!l) return;
    if (l->thread) { plat_thread_join(l->thread, PLAT_FOREVER); plat_thread_free(l->thread); }
    free(l->path);
    free(l);
}
static void job_free(Job *j) {
    local_free(j->local);
    disk_read_free(j->read);
    disk_read_free(j->shadow);
    if (j->ask) { image_ask_free(j->ask); free(j->ask); }
    *j = C.job[--C.n];
    memset(&C.job[C.n], 0, sizeof *j);
}
bool ui_images_busy(void) { return C.n > 0; }
static Job *job_of(const char *file) {
    for (int i = 0; i < C.n; i++) if (!strcmp(C.job[i].file, file)) return &C.job[i];
    return NULL;
}
static void job_run(Work w, const char *op, char *args, const char *title, const char *file) {
    Job *j = args ? job_new(w, title, file) : NULL;
    if (!j) { if (args) memset(args, 0, strlen(args)); free(args); return; }
    j->read = ask_free(op, args);
    if (!j->read) { job_free(j); app_toast("Couldn't start. Try again."); }
}

static bool make_begin(Job *j) {
    char *args = image_ask_json(j->ask);
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) { j->read = ask_free("image_make", args); return j->read != NULL; }
#endif
    if (!j->ask->disk) j->read = ask_free("image_make", args);
    else {
        j->read = args ? disk_read_start("image_make", j->ask->disk, NULL, args, true, plat_ui_owner(), app_wake) : NULL;
        if (args) memset(args, 0, strlen(args));
        free(args);
    }
    return j->read != NULL;
}
/* A mounted NTFS or ReFS volume gives its content from a snapshot. The other ones get a lock in ConquerorDisk. */
static bool snapshots(const ImageAsk *a, char *args, size_t cap, int *n) {
    size_t k = (size_t)snprintf(args, cap, "{\"volumes\":[");
    *n = 0;
#ifdef _WIN32
    for (int i = 0; a->disk && i < a->disk->n_parts && *n < 26; i++) {
        const DiskPartInfo *p = &a->disk->parts[i];
        if (!image_ask_uses(a, i) || p->mount[1] != ':' || p->mount[2] || (_stricmp(p->fs, "NTFS") && _stricmp(p->fs, "ReFS"))) continue;
        k += (size_t)snprintf(args + k, cap - k, "%s\"%c:\"", *n ? "," : "", p->mount[0]);
        ++*n;
    }
#else
    (void)a;
#endif
    snprintf(args + k, cap - k, "]}");
    return *n > 0;
}
static void make_start(void) {
    char why[300], file[2300], args[400], title[260];
    if (image_ask_wrong(&S.a, why, sizeof why)) { snprintf(S.error, sizeof S.error, "%s", why); return; }
    if (!image_ask_target(&S.a, file, sizeof file)) return;
    wchar_t *w = w_dup_u8(file);
    bool there = w && plat_attrs(w) != PLAT_ATTR_INVALID;
    free(w);
    if (there && !dk_sample()) { snprintf(S.error, sizeof S.error, "%s", image_fail_text("exists", NULL)); return; }
    snprintf(title, sizeof title, "%s%s", S.a.name, image_format_end[S.a.format]);
    Job *j = job_new(W_MAKE, title, file);
    if (!j) return;
    j->ask = malloc(sizeof *j->ask);
    if (!j->ask) { job_free(j); return; }
    *j->ask = S.a;
    j->far = S.far && (S.a.format != IMAGE_CQ || S.a.parts == IMAGE_ONE);
    memset(&S.a, 0, sizeof S.a);
    if (!dk_sample() && snapshots(j->ask, args, sizeof args, &j->volumes)) j->shadow = disk_read_start("shadow", NULL, NULL, args, true, plat_ui_owner(), app_wake);
    if (!j->shadow && !make_begin(j)) { job_free(j); app_toast("Couldn't start. Try again."); }
    if (!dk_sample()) { char dir[2048]; snprintf(dir, sizeof dir, "%.*s", (int)(leaf_of(file) - file), file); db_set_text("images.folder", dir); }
    sheet_close();
    page_show();
}
/* The end of an image for a backup job. The job of this page goes first, because done can start the next one. */
static void task_end_say(Job *j, bool good, const char *code, const char *say, const JsonNode *o) {
    DkImageDone done = j->done;
    void *ctx = j->ctx;
    DiskRead *r = j->read;
    char c[64], t[400];
    snprintf(c, sizeof c, "%s", code);
    snprintf(t, sizeof t, "%s", say);
    j->read = NULL;
    job_free(j);
    done(ctx, good, c, t, o);
    disk_read_free(r);                 /* o is a part of it */
}
static Job *task_job(void);
bool dk_image_task(const ImageAsk *a, DkImageDone done, void *ctx) {
    char file[2300], title[260], args[400];
    if (task_job() || !image_ask_target(a, file, sizeof file)) return false;     /* one at a time: its progress and its stop */
    snprintf(title, sizeof title, "%.200s%s", a->name, image_format_end[a->format]);
    Job *j = job_new(W_MAKE, title, file);
    if (!j) return false;
    j->ask = malloc(sizeof *j->ask);
    if (!j->ask) { job_free(j); return false; }
    *j->ask = *a;                      /* the caller frees its own disk */
    j->ask->file = NULL;
    j->ask->disk = disk_info_copy(a->disk);
    if (!j->ask->disk) { job_free(j); return false; }
    if (!dk_sample() && snapshots(j->ask, args, sizeof args, &j->volumes)) j->shadow = disk_read_start("shadow", NULL, NULL, args, true, plat_ui_owner(), app_wake);
    if (!j->shadow && !make_begin(j)) { job_free(j); return false; }
    j->done = done;
    j->ctx = ctx;
    return true;
}
static Job *task_job(void) { for (int i = 0; i < C.n; i++) if (C.job[i].done) return &C.job[i]; return NULL; }
void dk_image_task_stop(void) {
    Job *j = task_job();
    if (!j) return;
    j->stop = true;
    if (j->read) disk_read_stop(j->read);
}

static void shadow_step(Job *j) {
    DiskReadInfo i;
    for (JsonNode *o; (o = disk_read_row(j->shadow)) != NULL; json_free(o)) {
        const char *v = json_get_str(o, "volume"), *p = json_get_str(o, "path");
        for (int k = 0; v && p && k < j->ask->disk->n_parts && j->ask->n_snap < countof(j->ask->snap); k++)
            if (v[0] && j->ask->disk->parts[k].mount[0] == v[0] && j->ask->disk->parts[k].mount[1] == ':' && !j->ask->disk->parts[k].mount[2]) {      /* not a mount folder on v */
                ImageSnap *s = &j->ask->snap[j->ask->n_snap++];
                s->number = j->ask->disk->parts[k].number;
                snprintf(s->path, sizeof s->path, "%s", p);
                j->volumes--;
                break;
            }
    }
    disk_read_info(j->shadow, &i);
    if (j->read) return;
    if (j->stop) disk_read_stop(j->shadow);
    if (!j->stop && j->volumes <= 0 && i.state == DISK_READ_RUNNING) { if (!make_begin(j)) disk_read_stop(j->shadow); }
    else if (i.state >= DISK_READ_DONE) {
        if (j->done) { task_end_say(j, false, i.state == DISK_READ_FAILED ? "shadow" : "stopped", i.state == DISK_READ_FAILED ? "Windows couldn't make a snapshot of the disk. Close other backup programs, then try again." : "Stopped. The earlier backups are still there.", NULL); return; }
        if (i.state == DISK_READ_FAILED) app_toast("%s", !strcmp(i.code, "cancelled") ? image_fail_text("cancelled", NULL) : "Windows couldn't make a snapshot of the disk. Close other backup programs, then try again.");
        job_free(j);
    }
}

static void job_end(Job *j) {
    char t[400] = "";
    const JsonNode *o = disk_read_result(j->read);
    bool good = j->i.state == DISK_READ_DONE, show = j->work <= W_NEW;
    if (good) switch (j->work) {
        case W_MAKE: { ImageEnd e; image_end_read(&e, o); image_end_text(&e, t, sizeof t); good = !e.bad; break; }
        case W_CHECK: {
            good = json_get_str(o, "result") && !strcmp(json_get_str(o, "result"), "ok");
            if (good) snprintf(t, sizeof t, "The image is complete, and all its data is right.");
            else snprintf(t, sizeof t, "This image is damaged: %.0f of %.0f blocks are wrong.", json_get_num(o, "bad", 0), json_get_num(o, "blocks", 0));
            break;
        }
        case W_ISO: snprintf(t, sizeof t, "The ISO file is complete."); break;
        case W_NEW: snprintf(t, sizeof t, "The virtual disk is ready."); break;
        case W_GROW: snprintf(t, sizeof t, "The virtual disk is larger. Give the new space to a partition in Disks after you attach it."); break;
        case W_COMPACT: {
            char a[32], b[32];
            disk_size_text((uint64_t)json_get_num(o, "before", 0), a, sizeof a);
            disk_size_text((uint64_t)json_get_num(o, "after", 0), b, sizeof b);
            snprintf(t, sizeof t, "The new file has %s, before %s. The old file is still there.", b, a);
            break;
        }
        case W_EXTRACT: {
            int bad = (int)(json_get_num(o, "failed", 0) + json_get_num(o, "skipped", 0));
            good = !bad;
            snprintf(t, sizeof t, "%.0f files copied from the %s.", json_get_num(o, "files", 0), j->disk ? "drive" : "image");
            if (bad) { size_t k = strlen(t); snprintf(t + k, sizeof t - k, " %d couldn't be copied.", bad); }
            break;
        }
        case W_ATTACH: { const char *m = json_get_str(o, "mount"); if (m && *m) snprintf(t, sizeof t, "Attached as %s", m); else snprintf(t, sizeof t, "Attached. Its disk is in Disks."); break; }
        case W_DETACH: snprintf(t, sizeof t, "Detached"); break;
    } else if (j->i.state == DISK_READ_STOPPED) snprintf(t, sizeof t, j->work == W_EXTRACT ? "Stopped. The files copied so far stay in the folder." : "Stopped. No file is left.");
    else snprintf(t, sizeof t, "%s", j->disk ? disk_fail_text(j->i.code, j->i.message) : image_fail_text(j->i.code, j->i.message));
    if (j->done) {
        if (j->i.state == DISK_READ_DONE) recent_put(j->file, true);
        task_end_say(j, good, j->i.state == DISK_READ_FAILED ? j->i.code : j->i.state == DISK_READ_STOPPED ? "stopped" : "", t, j->i.state == DISK_READ_DONE ? o : NULL);
        return;
    }
    if (j->far && j->i.state == DISK_READ_DONE && good) dk_remote_show(j->file);
    if (S.kind == K_IMAGE && !strcmp(S.path, j->file)) {
        snprintf(S.result, sizeof S.result, "%s", t);
        S.good = good;
        if (j->work == W_GROW && good) info_ask();
    } else {
        app_toast(j->work <= W_COMPACT ? "%s: %s" : "%.0s%s", j->title, t);
        if (show) { app.toast_cmd = UC_DISKS_IMAGES; app.toast_cmd_label = "Show"; }
    }
    if (j->i.state == DISK_READ_DONE && j->work != W_EXTRACT && j->work != W_CHECK && j->work != W_DETACH) recent_put(j->file, true);
    if (j->work == W_ATTACH || j->work == W_DETACH) { shell_refresh_drives(); dk_refresh(); }      /* the disk is in the list */
    job_free(j);
}

static unsigned local_run(void *arg) {
    Local *l = arg;
    l->end = l->attach ? plat_vdisk_attach(l->path, l->mount, sizeof l->mount, &l->err) : plat_vdisk_detach(l->path, &l->err);
    plat_atomic_set(&l->done, 1);
    app_wake();
    return 0;
}
/* The end of the thread becomes a read, so all jobs end in one way. */
static void local_step(Job *j) {
    if (!plat_atomic_get(&j->local->done)) return;
    char *m = image_quote(j->local->mount);
    char line[3800];
    if (j->local->end) snprintf(line, sizeof line, "{\"event\":\"error\",\"code\":\"%s\",\"message\":\"Error %u.\"}", plat_vdisk_code(j->local->end), j->local->err);
    else snprintf(line, sizeof line, "{\"event\":\"done\",\"mount\":%s}", m ? m : "\"\"");
    free(m);
    const char *lines[1] = { line };
    j->read = disk_read_canned(lines, 1, 0, app_wake);
    local_free(j->local);
    j->local = NULL;
}
/* An ISO file on Windows, and each image on Linux, needs no more rights. ConquerorAdmin attaches a VHD. */
static void attach(bool on) {
    char title[260];
    snprintf(title, sizeof title, "%.200s", leaf_of(S.path));
    wchar_t *path = w_dup_u8(S.path);
    bool rights = false;
    if (!path || !plat_vdisk_can(path, &rights)) { free(path); return; }
    char *q = image_quote(S.path);
    char *a = q ? malloc(strlen(q) + 60) : NULL;
    if (a) sprintf(a, "{\"path\":%s,\"attach\":%s}", q, on ? "true" : "false");
    free(q);
    Job *j = a ? job_new(on ? W_ATTACH : W_DETACH, title, S.path) : NULL;
    if (j) {
#ifdef CONQUEROR_DEV_TOOLS
        if (dk_sample()) j->read = ask("vdisk_attach", a); else
#endif
        if (rights) j->read = disk_read_start("vdisk_attach", NULL, NULL, a, true, plat_ui_owner(), app_wake);
        else if ((j->local = calloc(1, sizeof *j->local)) != NULL) {
            j->local->attach = on;
            j->local->path = path;
            path = NULL;
            j->local->thread = plat_thread_start(local_run, j->local);
            if (!j->local->thread) { local_free(j->local); j->local = NULL; }
        }
        if (!j->read && !j->local) { job_free(j); app_toast("Couldn't start. Try again."); }
    }
    free(a);
    free(path);
    S.result[0] = 0;
}

static char *u8(const wchar_t *w) { return u8_dup_w(w); }
static bool folder_pick(char *out, size_t cap) {
    static wchar_t dir[ADDR_MAX], from[ADDR_MAX];
    from[0] = 0;
    if (out[0]) w_from_u8(from, ADDR_MAX, out, -1);
    if (!shell_pick_folder(from[0] ? from : NULL, dir, ADDR_MAX)) return false;
    char *s = u8(dir);
    if (s) snprintf(out, cap, "%s", s);
    free(s);
    return s != NULL;
}
static void extract(void) {
    char dir[2048] = "";
    size_t n = 200 + strlen(S.folder);
    int some = 0;
    for (int i = 0; i < S.n_file; i++) if (S.file[i].on) { n += (strlen(S.file[i].name) + strlen(S.folder)) * 6 + 8; some++; }
    if (!some || !folder_pick(dir, sizeof dir)) return;
    if (S.disk && disk_holds(S.disk, dir)) { snprintf(S.error, sizeof S.error, "Choose a folder on another disk."); return; }
    char *r = S.disk ? malloc(1) : image_ref_json(S.path, S.password, NULL), *d = image_quote(dir);
    if (S.disk && r) r[0] = 0;
    char *a = r && d ? malloc(n + strlen(r) + strlen(d)) : NULL;
    if (a) {
        size_t cap = n + strlen(r) + strlen(d), k = S.disk ? (size_t)snprintf(a, cap, "{\"conflict\":\"keep_both\",\"folder\":%s,\"items\":[", d)
                                    : (size_t)snprintf(a, cap, "{\"image\":%s,\"part\":%d,\"conflict\":\"keep_both\",\"folder\":%s,\"items\":[", r, S.info.part[S.part].number, d);
        for (int i = 0, first = 1; i < S.n_file; i++) if (S.file[i].on) {
            char p[2600];
            snprintf(p, sizeof p, "%s%s%s", S.folder, S.folder[0] ? "/" : "", S.file[i].name);
            char *q = image_quote(p);
            if (q) { k += (size_t)snprintf(a + k, cap - k, "%s%s", first ? "" : ",", q); first = 0; }
            free(q);
        }
        snprintf(a + k, cap - k, "]}");
    }
    if (r) memset(r, 0, strlen(r));
    free(r);
    free(d);
    if (S.disk && a) {
        Job *j = job_new(W_EXTRACT, S.path, S.path);
        if (j) j->disk = true;
        if (j && !(j->read = dk_read("fs_extract", S.disk, &S.disk->parts[S.at], a, true))) { job_free(j); app_toast("Couldn't start. Try again."); }
        free(a);
    } else job_run(W_EXTRACT, "image_extract", a, leaf_of(S.path), S.path);
    for (int i = 0; i < S.n_file; i++) S.file[i].on = false;
}

/* ---- the parts of the sheets ------------------------------------------------------------------------------------------------- */

static void head(uint32_t glyph, const char *s) {
    bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
        ui_icon(glyph, 18, L.accent);
        bare_row(.width = BARE_GROW, .clip = true) text(s, 17, L.text, true);
    }
}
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
static void place(char *name, size_t n_cap, char *dir, size_t d_cap, const char *end) {
    char t[2200];
    snprintf(t, sizeof t, "Name (%s)", end);
    field("im_name", t, name, n_cap, "", 0, false);
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
        ui_icon(IC_FOLDER, 14, L.muted);
        bare_row(.width = BARE_GROW, .clip = true) text(dir[0] ? dir : "No folder", L.font, dir[0] ? L.text : L.muted, false);
        if (ui_button(BARE_ID("im_dir"), 0, dir[0] ? "Change" ELL : "Choose a folder" ELL, true, false).clicked && folder_pick(dir, d_cap)) S.error[0] = 0;
    }
}
static const char *format_chip(int i, char *b, size_t cap) { (void)b; (void)cap; return image_format_name((ImageFormat)i); }
static const char *vdisk_chip(int i, char *b, size_t cap) { (void)b; (void)cap; return i ? "VHD" : "VHDX"; }
static const char *level_chip(int i, char *b, size_t cap) {
    static const char *const n[IMAGE_LEVELS] = { "Fast", "Normal", "Smallest", "No compression" };
    (void)b; (void)cap;
    return n[i];
}
static const char *parts_chip(int i, char *b, size_t cap) {
    static const char *const n[IMAGE_PARTS] = { "One file", "4 GB (FAT32)", "4.6 GB (DVD)", "24.9 GB (Blu-ray)" };
    (void)b; (void)cap;
    return n[i];
}
static const char *what_chip(int i, char *b, size_t cap) {
    if (!i) return "Full disk";
    disk_part_title(&S.a.disk->parts[i - 1], b, cap);
    return b;
}
static const char *disk_chip(int i, char *b, size_t cap) { disk_title(&dk_list()->disks[i], b, cap); return b; }

static const int trial_gb[] = { 2, 4, 8, 16 };
static const char *memory_chip(int i, char *b, size_t cap) { snprintf(b, cap, "%d GB", trial_gb[i]); return b; }
static const char *bus_chip(int i, char *b, size_t cap) { (void)b; (void)cap; return i ? "NVMe" : "SATA"; }

static void title_of(const char *s) { text(s, L.font, L.text, true); }

static void make_body(float w, float most) {
    ImageAsk *a = &S.a;
    const DiskList *l = dk_list();
    bare_column(.id = BARE_ID("im_form"), .width = BARE_GROW, .height = BARE_FIT, .max_height = most, .scroll = BARE_SCROLL_Y, .gap = 13, .pad = { 0, 8, 0, 0 }) {
        if (a->file) {
            bare_row(.width = BARE_GROW, .gap = 9, .align = BARE_CENTER) { ui_icon(IC_ARCHIVE, 14, L.muted); bare_row(.width = BARE_GROW, .clip = true) text(a->file, L.font, L.text, false); }
        } else if (l && a->disk) {
            bare_column(.width = BARE_GROW, .gap = 7) {
                title_of("From");
                int on = -1;
                for (int i = 0; i < l->count; i++) if (l->disks[i].number == a->disk->number && !strcmp(l->disks[i].path, a->disk->path)) on = i;
                int hit = dk_chips("im_disk", "Disk", w, l->count, disk_chip, on);
                if (hit >= 0 && hit != on) image_ask_disk(a, &l->disks[hit], NULL);
                on = 0;
                int some = 0;
                for (int i = 0; i < a->disk->n_parts && i < IMAGE_ASK_PARTS; i++) if (a->part[i]) { on = i + 1; some++; }
                hit = a->disk->n_parts ? dk_chips("im_part", "Partitions", w, a->disk->n_parts + 1 < IMAGE_ASK_PARTS ? a->disk->n_parts + 1 : IMAGE_ASK_PARTS, what_chip, some > 1 ? -1 : on) : -1;
                if (hit >= 0 && disk_find(l, a->disk) >= 0 && hit <= l->disks[disk_find(l, a->disk)].n_parts) image_ask_disk(a, &l->disks[disk_find(l, a->disk)], hit ? &l->disks[disk_find(l, a->disk)].parts[hit - 1] : NULL);
                char t[160], z[32];
                disk_size_text(image_ask_size(a), z, sizeof z);
                snprintf(t, sizeof t, "At most %s, less with compression.", z);
                note(t);
            }
        }
        bare_column(.width = BARE_GROW, .gap = 9) {
            title_of("To");
            place(a->name, sizeof a->name, a->folder, sizeof a->folder, image_format_end[a->format]);
        }
        bare_column(.width = BARE_GROW, .gap = 7) {
            static const char *const say[IMAGE_WRITES] = {
                "Small, with a check of each block. It can have a password. Only Conqueror opens it.",
                "A virtual disk for Hyper-V, VirtualBox and Windows.",
                "The older virtual disk, up to 2 TB. Most programs open it.",
                "Each byte of the disk, one to one. All programs open it, and it's as large as the disk." };
            title_of("Format");
            int m = dk_chips("im_format", "Format", w, IMAGE_WRITES, format_chip, (int)a->format);
            if (m >= 0) { a->format = (ImageFormat)m; S.error[0] = 0; }
            note(say[a->format]);
        }
        if (a->format == IMAGE_CQ) {
            bare_column(.width = BARE_GROW, .gap = 7) {
                title_of("Compression");
                int m = dk_chips("im_level", "Compression", w, IMAGE_LEVELS, level_chip, (int)a->level);
                if (m >= 0) a->level = (ImageLevel)m;
            }
            bare_row(.width = BARE_GROW, .gap = 12) {
                field("im_pass", "Password (optional)", a->password, sizeof a->password, "", 0, true);
                if (a->password[0]) field("im_again", "Password again", a->again, sizeof a->again, "", 0, true);
            }
            if (a->password[0]) note("Without this password, nobody can open the image. Conqueror can't recover it.");
        }
        if (ui_button(BARE_ID("im_more"), S.more ? IC_CHEVRON_U : IC_CHEVRON_D, S.more ? "Fewer options" : "More options", true, false).clicked) S.more = !S.more;
        if (S.more) {
            if (a->format == IMAGE_CQ) bare_column(.width = BARE_GROW, .gap = 7) {
                title_of("Size of each file");
                int m = dk_chips("im_parts", "Size of each file", w, IMAGE_PARTS, parts_chip, (int)a->parts);
                if (m >= 0) a->parts = (ImageParts)m;
            }
            bare_column(.width = BARE_GROW, .gap = 2) {
                if (a->format != IMAGE_CQ || a->parts == IMAGE_ONE) dk_check(BARE_ID("im_far"), "Then copy it to a remote location", &S.far);
                bool check = !a->no_check;
                dk_check(BARE_ID("im_check"), "Read the image again and check it at the end", &check);
                a->no_check = !check;
                if (a->format == IMAGE_VHD || a->format == IMAGE_VHDX) dk_check(BARE_ID("im_fixed"), "Use the full size at once (faster for a virtual PC)", &a->fixed);
                if (a->disk) {
                    dk_check(BARE_ID("im_all"), "Include empty space, for a later recovery of deleted files", &a->all);
                    dk_check(BARE_ID("im_bad"), "Go on when a part of the disk can't be read", &a->skip_bad);
                }
            }
        }
        if (a->disk && !disks_have_rights()) note(T_ASK_RIGHTS);
    }
}

/* The partitions of the image as one bar, as on the page Disks. */
static void info_bar(float w) {
    if (!S.info.n_parts || !S.info.size) return;
    float all = 0, room = w - 3.0f * (float)(S.info.n_parts - 1);
    for (int i = 0; i < S.info.n_parts; i++) { float x = (float)((double)S.info.part[i].length / (double)S.info.size); all += x < 0.03f ? 0.03f : x; }
    bare_row(.width = BARE_GROW, .height = 58, .gap = 3) for (int i = 0; i < S.info.n_parts; i++) {
        const ImagePart *p = &S.info.part[i];
        float share = (float)((double)p->length / (double)S.info.size), pw = (share < 0.03f ? 0.03f : share) / all * room;
        char name[200], z[32], t[260];
        if (p->label[0]) snprintf(name, sizeof name, "%s", p->label); else snprintf(name, sizeof name, "Partition %d", p->number);
        disk_size_text(p->length, z, sizeof z);
        snprintf(t, sizeof t, "%s%s%s", p->fs[0] ? p->fs : "Unknown", DOT, z);
        BareId id = BARE_IDI("im_seg", (uint32_t)i);
        bool on = S.part == i;
        bare_column(.id = id, .width = pw, .height = BARE_GROW, .pad = { 9, 8, 6, 10 }, .gap = 2, .radius = L.liquid ? 12.0f : 5.0f, .clip = true, .focusable = true, .cursor = BARE_CURSOR_HAND,
                    .color = L.field, .border = on ? 2.0f : 1.0f, .border_color = on ? L.accent : L.edge, .hover = { .color = L.hover }, .a11y = { .role = BARE_ROLE_BUTTON, .label = name }) {
            BareState s = bare_this();
            if (s.clicked && !on) { S.part = i; if (S.diff) diff_ask(); else if (S.files) folder_open(""); }
            if (pw > 70) { text(name, 12.5f, L.text, true); text(t, 11.5f, L.muted, false); }
            ui_arc_tip(id, s, pw > 70 ? NULL : name);
        }
    }
}
static void files_body(float h) {
    if (S.diff) {
        char t[400];
        snprintf(t, sizeof t, "Changes since %.300s", leaf_of(S.old));
        text(t, L.font, L.muted, false);
    } else bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
        if (ui_icon_button(BARE_ID("im_up"), IC_UP, S.folder[0] != 0, "Up").clicked) {
            char p[2048];
            snprintf(p, sizeof p, "%s", S.folder);
            char *s = strrchr(p, '/');
            if (s) *s = 0; else p[0] = 0;
            folder_open(p);
        }
        bare_row(.width = BARE_GROW, .clip = true) text(S.folder[0] ? S.folder : "Top folder", L.font, L.muted, false);
    }
    float all = (float)S.n_file * ROW_H;
    bare_column(.id = BARE_ID("im_files"), .width = BARE_GROW, .height = h, .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_LIST, .label = "Files" }) {
        BareState s = bare_this();
        if (!S.n_file) bare_row(.width = BARE_GROW, .height = h - 10, .justify = BARE_CENTER, .align = BARE_CENTER) text(S.error[0] ? "" : S.listed ? S.diff ? "Nothing changed." : "This folder is empty." : S.diff ? "Looking for changes" ELL : "Reading" ELL, L.font, L.muted, false);
        int from = (int)(s.scroll.y / ROW_H) - 3, to = from + (int)(h / ROW_H) + 8;
        if (from < 0) from = 0;
        if (to > S.n_file) to = S.n_file;
        if (from) bare_box(.width = 1, .height = (float)from * ROW_H);
        for (int i = from; i < to; i++) {
            File *f = &S.file[i];
            BareId id = BARE_IDI("im_file", (uint32_t)i);
            bool open = false;
            bare_row(.id = id, .width = BARE_GROW, .height = ROW_H, .gap = 10, .pad = { 0, 10, 0, 6 }, .align = BARE_CENTER, .radius = 5, .focusable = true, .color = f->on ? dk_alpha(L.accent, 46) : BARE_CLEAR,
                     .hover = { .color = f->on ? dk_alpha(L.accent, 60) : L.hover }, .a11y = { .role = BARE_ROLE_ROW, .label = f->name }) {
                BareState r = bare_this();
                char z[32] = "", when[60] = "";
                if (S.diff) ; else if (r.double_clicked && f->kind == 1) open = true; else if (r.clicked) f->on = !f->on;
                ui_icon(f->on ? IC_CHECK : f->kind == 1 ? IC_FOLDER : f->kind == 2 ? IC_LINK : IC_DOC, 13, f->on ? L.accent : L.muted);
                if (S.diff) bare_row(.width = 74) text(f->change ? change_say[f->change - 1] : "", L.font, L.muted, false);
                bare_row(.width = BARE_GROW, .clip = true) text(f->name, L.font, L.text, false);
                if (f->kind == 0) fmt_size(z, sizeof z, f->size);
                if (f->time) fmt_time(when, sizeof when, (uint64_t)f->time * 10000 + 116444736000000000ull);
                text(when, 12, L.muted, false);
                bare_row(.width = 76, .justify = BARE_END) text(z, 12, L.muted, false);
                if (f->kind == 1 && !S.diff) { if (ui_icon_button(BARE_IDI("im_in", (uint32_t)i), IC_CHEVRON_R, true, "Open").clicked) open = true; } else bare_box(.width = 30);
            }
            if (open) {
                char p[2048];
                snprintf(p, sizeof p, "%s%s%s", S.folder, S.folder[0] ? "/" : "", f->name);
                folder_open(p);
                break;
            }
        }
        if (to < S.n_file) bare_box(.width = 1, .height = (float)(S.n_file - to) * ROW_H);
        if (S.listed && S.n_file < S.total && s.scroll.y + h > all - 200) list_ask();
    }
}
static void bar(const DiskReadInfo *i, const char *name) {
    float p = i->total ? (float)((double)i->done / (double)i->total) : 0;
    bare_row(.width = BARE_GROW, .height = 6, .radius = 3, .color = L.edge, .clip = true, .a11y = { .role = BARE_ROLE_PROGRESS, .label = name })
        if (p > 0) bare_box(.width = BARE_PERCENT(p > 1 ? 100 : p * 100), .height = BARE_GROW, .radius = 3, .color = L.accent);
}
static void job_text(const Job *j, char *out, size_t cap) {
    char a[32], b[32], left[60];
    static const char *const say[] = { "Writing", "Checking", "Writing", "Writing", "Changing the size", "Writing", "Copying files", "Attaching", "Detaching" };
    if (j->shadow && !j->read) { snprintf(out, cap, "Making a snapshot of the disk" ELL); return; }
    if (j->i.state == DISK_READ_ASKING || !j->i.total) { snprintf(out, cap, "%s" ELL, j->work >= W_ATTACH ? say[j->work] : "Starting"); return; }
    fmt_size(a, sizeof a, j->i.done);
    fmt_size(b, sizeof b, j->i.total);
    snprintf(out, cap, "%s" DOT "%s of %s", j->paused ? "Paused" : !strcmp(j->i.phase, "check") ? "Checking" : say[j->work], a, b);
    if (j->paused) return;
    if (j->i.rate) { fmt_size(a, sizeof a, j->i.rate); snprintf(left, sizeof left, "%s/s", a); dk_join(out, cap, left); }
    copy_left_text(j->i.left_ms, left, sizeof left);
    if (left[0]) dk_join(out, cap, left);
}
void dk_image_task_info(DiskReadInfo *i, char *line, size_t cap) {
    Job *j = task_job();
    memset(i, 0, sizeof *i);
    if (j) { *i = j->i; job_text(j, line, cap); } else if (cap) line[0] = 0;
}
static void job_buttons(Job *j, int k) {
    if (j->work == W_MAKE && j->read && ui_button(BARE_IDI("im_pause", (uint32_t)k), j->paused ? IC_PLAY : 0xE769, j->paused ? "Continue" : "Pause", true, false).clicked) {
        j->paused = !j->paused;
        disk_read_say(j->read, j->paused ? "pause" : "resume", 0);
    }
    if (j->work < W_ATTACH && j->work != W_GROW && ui_button(BARE_IDI("im_stop", (uint32_t)k), 0, "Stop", true, false).clicked) { j->stop = true; if (j->read) disk_read_stop(j->read); }
}

static void fact(const char *name, const char *v) {
    bare_row(.width = BARE_GROW, .gap = 12) { bare_row(.width = 130) text(name, L.font, L.muted, false); bare_row(.width = BARE_GROW, .clip = true) text(v, L.font, L.text, false); }
}
static void image_body(float w, float most) {
    ImageInfo *i = &S.info;
    if (S.wrong) {
        para("This image has a password.", L.text);
        if (field("im_open", "Password", S.password, sizeof S.password, "", 320, true) && S.password[0]) info_ask();
        return;
    }
    if (!S.known) { if (!S.error[0]) text("Reading" ELL, L.font, L.muted, false); return; }
    if (S.disk) {
        char line[200], z[32];
        disk_size_text(i->part[0].length, z, sizeof z);
        snprintf(line, sizeof line, "%s%s%s, only to read", image_fs_name(i->part[0].fs), i->part[0].fs[0] ? DOT : "", z);
        text(line, 12.5f, L.muted, false);
        if (S.note[0]) para(S.note, L.muted);
        files_body(most - 130);
        return;
    }
    info_bar(w);
    if (S.files) { files_body(most - 150); return; }
    char t[400], a[32], b[32];
    disk_size_text(i->size, a, sizeof a);
    disk_size_text(i->file_size, b, sizeof b);
    bare_column(.width = BARE_GROW, .gap = 7) {
        snprintf(t, sizeof t, "%s%s%s", image_format_name(i->format), i->encrypted ? DOT "Password" : "", i->format == IMAGE_VHD || i->format == IMAGE_VHDX ? i->dynamic ? DOT "Grows with its content" : DOT "Full size" : "");
        fact("Format", t);
        fact("Size of the disk", a);
        if (i->files > 1) snprintf(t, sizeof t, "%s in %d files", b, i->files); else snprintf(t, sizeof t, "%s", b);
        fact("Size of the file", t);
        if (i->from[0]) fact("Made from", i->from);
        if (i->time > 0) { fmt_time(t, sizeof t, (uint64_t)i->time * 10000 + 116444736000000000ull); fact("Made", t); }
        fact("Place", S.path);
    }
    if (i->has_parent) {
        snprintf(t, sizeof t, i->chain > 2 ? "This image has only what changed. It needs the %d images before it, in the same folder." : "This image has only what changed. It needs the image before it, in the same folder.", i->chain - 1);
        note(t);
    }
    if (i->without[0]) { snprintf(t, sizeof t, "Conqueror can't read these partitions of the folder: %.300s", i->without); note(t); }
    if (i->format == IMAGE_CQ) {
        bool on = i->is_protected;
        dk_check(BARE_ID("im_protect"), "Keep this image, also when a rule removes old backups", &on);
        if (on != i->is_protected && !S.guard) { i->is_protected = on; protect_ask(on); }
    }
}
static void image_buttons_more(ImageInfo *i, bool busy) {
    wchar_t *wp = w_dup_u8(S.path);
    bool can = wp && plat_vdisk_can(wp, NULL);
    free(wp);
    if (can) {
        if (ui_button(BARE_ID("im_attach"), IC_DRIVE, "Attach", !busy, false).clicked) attach(true);
        if (ui_button(BARE_ID("im_detach"), 0, "Detach", !busy, false).clicked) attach(false);
    }
    if (!S.password[0] && i->n_parts > 0 && i->format < IMAGE_FOREIGN + 1 && i->format != IMAGE_ISO && ui_button(BARE_ID("im_trial"), 0, "Start in a virtual PC" ELL, !busy && !C.trial, false).clicked) {
        TrialAsk a = { .gpt = !strcmp(i->style, "gpt"), .memory_mb = 0 };
        for (int k = 0; k < i->n_parts; k++) a.windows |= !strcmp(i->part[k].fs, "NTFS");
        snprintf(a.image, sizeof a.image, "%s", S.path);
        TrialFormat f = trial_format(i);
        sheet_close();
        S.kind = K_TRIAL;
        S.trial = a;
        S.memory = 1;
        if (!dk_sample() && !trial_there()) snprintf(S.error, sizeof S.error, "This needs VirtualBox, a free program. Install it, then try again.");
        S.wrong = f != TRIAL_YES;
        return;
    }
    if (image_can_grow(i->format) && ui_button(BARE_ID("im_grow"), 0, "Larger" ELL, !busy, false).clicked) {
        char path[2300];
        uint64_t gb = i->size / 1000000000;
        snprintf(path, sizeof path, "%s", S.path);
        sheet_close();
        S.kind = K_GROW;
        snprintf(S.from, sizeof S.from, "%s", path);
        snprintf(S.size, sizeof S.size, "%" PRIu64, gb * 2);
        return;
    }
    if (image_can_grow(i->format) && i->dynamic && ui_button(BARE_ID("im_small"), 0, "Compact", !busy, false).clicked) {
        char out[2300], more[40] = "";
        const char *end = image_format_end[i->format];
        size_t k = strlen(S.path) - strlen(end);
        bool found = false;
        for (int n = 1; n < 50 && !found; n++) {
            if (n > 1) snprintf(more, sizeof more, " %d", n);
            snprintf(out, sizeof out, "%.*s (compact%s)%s", (int)k, S.path, more, end);
            wchar_t *w = w_dup_u8(out);
            found = w && plat_attrs(w) == PLAT_ATTR_INVALID;
            free(w);
        }
        char *r = image_ref_json(S.path, NULL, NULL), *o = image_quote(out), *a = r && o ? malloc(strlen(r) + strlen(o) + 60) : NULL;
        if (a) sprintf(a, "{\"image\":%s,\"target\":%s,\"check\":true}", r, o);
        free(r);
        free(o);
        job_run(W_COMPACT, "vdisk_compact", a, leaf_of(out), out);
        sheet_close();
        page_show();
    }
}
/* Two rows, because one is wider than the sheet. An image that is not read yet, and the list of files, have only the second row. */
static bool image_two_rows(void) { return S.known && !S.files; }
static void image_buttons(bool first) {
    ImageInfo *i = &S.info;
    bool busy = job_of(S.path) != NULL;
    if (!S.known) { if (S.wrong && ui_button(BARE_ID("im_ok"), 0, "Open", S.password[0] != 0, true).clicked) info_ask(); return; }
    if (S.files) {
        int n = 0;
        char t[60];
        if (S.diff) {
            if (ui_button(BARE_ID("im_back"), IC_BACK, "Image", true, false).clicked) { S.files = S.diff = false; S.error[0] = 0; disk_read_free(S.read); S.read = NULL; files_free(); }
            return;
        }
        for (int k = 0; k < S.n_file; k++) n += S.file[k].on;
        snprintf(t, sizeof t, n ? S.disk ? "Copy %d" ELL : "Extract %d" ELL : S.disk ? "Copy" ELL : "Extract" ELL, n);
        if (S.disk) { if (ui_button(BARE_ID("im_extract"), IC_COPY, t, n && !busy, true).clicked) extract(); return; }
        if (ui_button(BARE_ID("im_back"), IC_BACK, "Image", true, false).clicked) { S.files = false; S.error[0] = 0; }
        if (ui_button(BARE_ID("im_extract"), IC_OPEN, t, n && !busy, true).clicked) extract();
        if (i->format < IMAGE_ISO && ui_button(BARE_ID("im_lost"), IC_SEARCH, "Deleted files" ELL, !dk_recover_runs(), false).clicked) {
            char path[2300], pass[128];
            snprintf(path, sizeof path, "%s", S.path);
            snprintf(pass, sizeof pass, "%s", S.password);
            sheet_close();
            dk_recover_open(path, pass);
            memset(pass, 0, sizeof pass);
        }
        return;
    }
    if (!first) { image_buttons_more(i, busy); return; }
    if (ui_button(BARE_ID("im_browse"), IC_FOLDER, "Files", i->n_parts > 0, false).clicked) { S.files = true; folder_open(""); }
    if (ui_button(BARE_ID("im_diff"), 0, i->before[0] ? "What changed" : "What changed" ELL, i->n_parts > 0, false).clicked) diff_open();
    if (ui_button(BARE_ID("im_verify"), IC_CHECK, "Check", !busy, false).clicked) {
        char *r = image_ref_json(S.path, S.password, NULL), *a = r ? malloc(strlen(r) + 20) : NULL;
        if (a) sprintf(a, "{\"image\":%s}", r);
        if (r) memset(r, 0, strlen(r));
        free(r);
        S.result[0] = 0;
        job_run(W_CHECK, "image_verify", a, leaf_of(S.path), S.path);
    }
    if (i->format < IMAGE_ISO && ui_button(BARE_ID("im_restore"), 0, "Restore" ELL, !busy && i->size > 0 && !dk_clone_runs(), false).clicked) {
        ImageInfo *copy = malloc(sizeof *copy);
        char pass[128];
        if (!copy) return;
        *copy = *i;
        snprintf(copy->path, sizeof copy->path, "%s", S.path);
        snprintf(pass, sizeof pass, "%s", S.password);
        sheet_close();
        dk_clone_image(copy, pass, 0);
        memset(pass, 0, sizeof pass);
        free(copy);
        return;
    }
    if (ui_button(BARE_ID("im_convert"), IC_REFRESH, "Convert" ELL, !busy, false).clicked) {
        char path[2300], pass[128];
        snprintf(path, sizeof path, "%s", S.path);
        snprintf(pass, sizeof pass, "%s", S.password);
        ImageFormat f = i->format == IMAGE_VHDX ? IMAGE_CQ : IMAGE_VHDX;
        sheet_close();
        S.kind = K_MAKE;
        image_ask_init(&S.a);
        image_ask_file(&S.a, path);
        S.a.format = f;
        snprintf(S.a.file_password, sizeof S.a.file_password, "%s", pass);
        memset(pass, 0, sizeof pass);
        return;
    }
}

static bool path_of(char *out, size_t cap, const char *end) {
    size_t n = strlen(S.dir);
    if (!S.dir[0] || !S.name[0]) { snprintf(S.error, sizeof S.error, S.dir[0] ? "Give the file a name." : "Choose a folder."); return false; }
    if (strpbrk(S.name, "/:*?\"<>|") || strchr(S.name, 0x5C)) { snprintf(S.error, sizeof S.error, "The name has a character that a file name can't have."); return false; }
    snprintf(out, cap, "%s%s%s%s", S.dir, plat_is_sep((unsigned char)S.dir[n - 1]) ? "" : PLAT_SEPS, S.name, end);
    wchar_t *w = w_dup_u8(out);
    bool there = w && plat_attrs(w) != PLAT_ATTR_INVALID;
    free(w);
    if (there) snprintf(S.error, sizeof S.error, "%s", image_fail_text("exists", NULL));
    return !there;
}
static bool size_of(uint64_t *v) {
    char *e;
    double g = strtod(S.size, &e);
    while (*e == ' ') e++;
    if (e == S.size || *e || !(g >= 0.01) || g > 64000) { snprintf(S.error, sizeof S.error, "Enter a size in GB, for example 120."); return false; }
    *v = (uint64_t)(g * 1e9) / 1048576 * 1048576;
    return true;
}
static void small_go(void) {
    char out[2300], *q = NULL, *a = NULL, *f = NULL;
    uint64_t size = 0;
    if (S.kind == K_NEW) {
        if (!size_of(&size) || !path_of(out, sizeof out, image_format_end[S.format])) return;
        if (S.format == IMAGE_VHD && size > 2040ull << 30) { snprintf(S.error, sizeof S.error, "A VHD file holds at most 2 TB. Choose VHDX."); return; }
        q = image_quote(out);
        if (q && (a = malloc(strlen(q) + 160)) != NULL) sprintf(a, "{\"path\":%s,\"format\":\"%s\",\"kind\":\"%s\",\"size\":%" PRIu64 "}", q, image_format_word[S.format], S.fixed ? "fixed" : "dynamic", size);
        job_run(W_NEW, "vdisk_new", a, leaf_of(out), out);
    } else if (S.kind == K_GROW) {
        if (!size_of(&size)) return;
        q = image_ref_json(S.from, NULL, NULL);
        if (q && (a = malloc(strlen(q) + 60)) != NULL) sprintf(a, "{\"image\":%s,\"size\":%" PRIu64 "}", q, size);
        job_run(W_GROW, "vdisk_resize", a, leaf_of(S.from), S.from);
    } else {
        if (!path_of(out, sizeof out, ".iso")) return;
        q = image_quote(out);
        f = image_quote(S.from);
        char *n = image_quote(S.name);      /* ConquerorDisk keeps the first 32 characters */
        if (q && f && n && (a = malloc(strlen(q) + strlen(f) + strlen(n) + 80)) != NULL) {
            if (S.disc) sprintf(a, "{\"drive\":%s,\"path\":%s,\"check\":true}", f, q); else sprintf(a, "{\"folder\":%s,\"path\":%s,\"label\":%s}", f, q, n);
        }
        free(n);
        job_run(W_ISO, S.disc ? "iso_read" : "iso_make", a, leaf_of(out), out);
    }
    free(q);
    free(f);
    sheet_close();
    page_show();
}
static void small_body(float w) {
    if (S.kind == K_ISO) bare_row(.width = BARE_GROW, .gap = 9, .align = BARE_CENTER) {
        ui_icon(S.disc ? IC_DRIVE : IC_FOLDER, 14, L.muted);
        bare_row(.width = BARE_GROW, .clip = true) text(S.from, L.font, L.text, false);
    }
    if (S.kind == K_GROW) {
        para("Detach the virtual disk and turn off its virtual PC first. Its content stays.", L.text);
        field("im_size", "New size in GB", S.size, sizeof S.size, "", 160, false);
        return;
    }
    place(S.name, sizeof S.name, S.dir, sizeof S.dir, S.kind == K_ISO ? ".iso" : image_format_end[S.format]);
    if (S.kind == K_NEW) {
        bare_column(.width = BARE_GROW, .gap = 7) {
            title_of("Format");
            int m = dk_chips("im_kind", "Format", w, 2, vdisk_chip, S.format == IMAGE_VHD);
            if (m >= 0) S.format = m ? IMAGE_VHD : IMAGE_VHDX;
        }
        field("im_size", "Size in GB", S.size, sizeof S.size, "", 160, false);
        dk_check(BARE_ID("im_fixed"), "Use the full size at once (faster for a virtual PC)", &S.fixed);
        note("After you attach it, set it up in Disks as a new disk.");
    }
}

static void trial_body(float w) {
    if (S.wrong) { para("VirtualBox can't start this image without a change to it. Convert it to a VHD file first, then start that file.", L.text); return; }
    para("The image doesn't change. The virtual PC writes to a temporary file, and Conqueror deletes that file when you turn off the virtual PC.", L.text);
    bare_column(.width = BARE_GROW, .gap = 7) {
        title_of("Memory");
        int m = dk_chips("im_memory", "Memory", w, countof(trial_gb), memory_chip, S.memory);
        if (m >= 0) S.memory = m;
    }
    if (S.trial.gpt) bare_column(.width = BARE_GROW, .gap = 7) {
        title_of("The disk connects with");
        int m = dk_chips("im_bus", "The disk connects with", w, 2, bus_chip, S.trial.nvme);
        if (m >= 0) S.trial.nvme = m == 1;
        note("If Windows shows a blue screen at the start, try the other one.");
    }
    dk_check(BARE_ID("im_net"), "Connect it to the network", &S.trial.network);
    if (S.trial.network) note("The virtual PC can then sign in, sync and send mail as the PC of this image.");
}
static void trial_go(void) {
    if (S.wrong) {
        char path[2300];
        snprintf(path, sizeof path, "%s", S.trial.image);
        sheet_close();
        S.kind = K_MAKE;
        image_ask_init(&S.a);
        image_ask_file(&S.a, path);
        S.a.format = IMAGE_VHD;
        return;
    }
    if (C.trial || dk_sample()) return;
    S.trial.memory_mb = trial_gb[S.memory] * 1024;
    C.trial = trial_start(&S.trial, app_wake);
    if (!C.trial) { snprintf(S.error, sizeof S.error, "Couldn't start. Try again."); return; }
    sheet_close();
    page_show();
}
bool dk_image_trial(const TrialAsk *a, char *why, size_t cap) {
    if (C.trial || trial_left()) { snprintf(why, cap, "A virtual PC of an earlier trial is still there. Turn it off first."); return false; }
    C.trial = trial_start(a, app_wake);
    if (!C.trial) snprintf(why, cap, "Couldn't start the virtual PC.");
    return C.trial != NULL;
}
bool dk_image_trial_runs(void) { return C.trial != NULL; }
static void trial_step(void) {
    if (!C.trial_seen) {             /* a virtual PC that was there when Conqueror closed */
        C.trial_seen = true;
        if (!dk_sample() && trial_left()) C.trial = trial_start(NULL, app_wake);
    }
    if (!C.trial) return;
    TrialInfo i;
    trial_info(C.trial, &i);
    if (!i.ended) return;
    trial_free(C.trial);
    C.trial = NULL;
    char t[500];
    if (i.failed) snprintf(t, sizeof t, "%s", i.why);
    else snprintf(t, sizeof t, "The virtual PC is off. \"%.200s\" didn't change.", leaf_of(i.image));
    app_toast("%s", t);           /* a file name can have %% */
}

void dk_image_sheet(bool esc) {
    static const char *const heads[] = { "", "New image", "", "New virtual disk", "Make the virtual disk larger", "New ISO file", "Start in a virtual PC" };
    float room = app.win.y - 60, w = S.kind == K_MAKE || S.kind == K_IMAGE ? 760.0f : 560.0f;
    if (w > app.win.x - 24) w = app.win.x - 24;
    float most = room - 170;
    if (!bare_key_down(BARE_KEY_ENTER)) S.up = true;          /* the Enter that opened the sheet is no answer */
    bool go = S.up && !bare_focused() && bare_key_pressed(BARE_KEY_ENTER);
    const char *title = S.disk ? S.path : S.kind == K_IMAGE ? leaf_of(S.path) : S.kind == K_MAKE && S.a.file ? "Convert" : heads[S.kind];
    bool close = esc;
    SHEET("im_sheet", title, w) {
        head(S.disk ? IC_DRIVE : IC_ARCHIVE, title);
        if (S.kind == K_MAKE) make_body(w - 60, most);
        else if (S.kind == K_IMAGE) image_body(w - 44, most);
        else if (S.kind == K_TRIAL) trial_body(w - 60);
        else small_body(w - 60);
        Job *j = S.kind == K_IMAGE ? job_of(S.path) : NULL;
        if (j) {
            char t[300];
            job_text(j, t, sizeof t);
            bar(&j->i, t);
            text(t, 12.5f, L.muted, false);
        } else if (S.result[0]) bare_row(.width = BARE_GROW, .gap = 9, .align = BARE_CENTER) { ui_icon(S.good ? IC_CHECK : IC_WARN, 14, S.good ? L.accent : L.danger); para(S.result, S.good ? L.text : L.danger); }
        if (S.error[0]) para(S.error, L.danger);
        Kind was = S.kind;
        if (was == K_IMAGE && image_two_rows()) bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) image_buttons(true);
        if (S.kind == was) bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            if (was == K_IMAGE) image_buttons(false);
            if (S.kind == was) {
                bare_box(.width = BARE_GROW, .height = 1);
                if (ui_button(BARE_ID("im_cancel"), 0, was == K_IMAGE ? "Close" : "Cancel", true, was == K_IMAGE && !S.files && !S.wrong).clicked) close = true;
                if (was == K_MAKE) { if (ui_button(BARE_ID("im_go"), 0, S.a.file ? "Convert" : "Make image", true, true).clicked || go) { make_start(); go = false; } }
                else if (was == K_TRIAL) { if (ui_button(BARE_ID("im_go"), 0, S.wrong ? "Convert" ELL : "Start", S.wrong || !S.error[0], true).clicked || (go && (S.wrong || !S.error[0]))) trial_go(); }
                else if (was != K_IMAGE) { if (ui_button(BARE_ID("im_go"), 0, was == K_GROW ? "Make larger" : "Create", true, true).clicked || go) small_go(); }
            }
        }
    }
    if (close) sheet_close();
}

/* ---- the page --------------------------------------------------------------------------------------------------------------------- */

static void dir_default(char *out, size_t cap) {
    char t[2048];
    if (!out[0] && !dk_sample() && db_get_text("images.folder", t, sizeof t)) snprintf(out, cap, "%s", t);
    if (dk_sample()) snprintf(out, cap, "D:\\Images");
}
/* The files of a partition that the system can't open, for example ext4 on Windows. Conqueror reads the disk itself and never writes to it. */
bool dk_part_files(const DiskInfo *d, const DiskPartInfo *p) {
    char title[260];
    if (!d || !p) { app_toast("Select a partition first."); return false; }
    if (p->locked) { app_toast("This drive is locked. Unlock it first."); return false; }
    int at = (int)(p - d->parts);
    disk_part_title(p, title, sizeof title);
    sheet_close();
    S.disk = disk_info_copy(d);
    if (!S.disk) return false;
    S.kind = K_IMAGE;
    S.at = at;
    snprintf(S.path, sizeof S.path, "%s", title);
    S.known = S.files = true;
    S.info.n_parts = 1;
    S.info.part[0] = (ImagePart){ .number = p->number, .start = p->start, .length = p->length };
    list_ask();
    return true;
}

/* cmd: UC_DISKS_IMAGE, UC_DISKS_IMAGE_OPEN, UC_DISKS_VDISK, UC_DISKS_ISO. path: the image, or the folder of the ISO file. NULL: the user chooses. */
void ui_image_cmd(int cmd, const wchar_t *path) {
    char *p = path ? u8(path) : NULL;
    if (cmd == UC_DISKS_IMAGE_OPEN) {
        wchar_t **v = NULL;
        int n = p ? 0 : shell_pick_files(NULL, L"Choose an image", &v);
        if (n > 0) p = u8(v[0]);
        for (int i = 0; i < n; i++) free(v[i]);
        free(v);
        if (p) image_show(p);
    } else if (cmd == UC_DISKS_IMAGE) {
        const DiskInfo *d = dk_disk();
        if (!d) { app_toast("Disks isn't ready yet. Try again."); free(p); return; }
        sheet_close();
        S.kind = K_MAKE;
        image_ask_init(&S.a);
        image_ask_disk(&S.a, d, dk_page_now() == DK_IMAGES ? NULL : dk_part());      /* the menu of a partition is on the page Disks */
        dir_default(S.a.folder, sizeof S.a.folder);
        #ifdef CONQUEROR_DEV_TOOLS
        S.more = dk_sample() && disks_sample_has("more");
#endif
    } else if (cmd == UC_DISKS_VDISK) {
        sheet_close();
        S.kind = K_NEW;
        S.format = IMAGE_VHDX;
        snprintf(S.name, sizeof S.name, "Virtual disk");
        snprintf(S.size, sizeof S.size, "64");
        dir_default(S.dir, sizeof S.dir);
    } else {
        static wchar_t dir[ADDR_MAX];
        if (!p && shell_pick_folder(NULL, dir, ADDR_MAX)) p = u8(dir);
        if (p) {
            wchar_t *w = w_dup_u8(p);
            sheet_close();
            S.kind = K_ISO;
            snprintf(S.from, sizeof S.from, "%s", p);
            S.disc = w && shell_is_drive(w) && plat_drive_type(w) == PLAT_DRIVE_CDROM;
            snprintf(S.name, sizeof S.name, "%.150s", S.disc ? "Disc" : leaf_of(p));
            for (char *c = S.name; *c; c++) if (strchr("/:*?\"<>|", *c) || *c == 0x5C) *c = '_';
            dir_default(S.dir, sizeof S.dir);
            free(w);
        }
    }
    free(p);
}

bool ui_is_media(const wchar_t *path) {
    char *p = u8(path);
    size_t n = p ? strlen(p) : 0;
    bool is = n > 4 && (!_stricmp(p + n - 4, ".iso") || !_stricmp(p + n - 4, ".img"));
    free(p);
    return is;
}
bool ui_is_image(const wchar_t *path) {
    char *p = u8(path);
    bool is = p && image_is(p);
    free(p);
    return is;
}

#define CARD(idv, lbl) bare_column(.id = (idv), .width = BARE_GROW, .padding = 14, .gap = 8, .radius = L.liquid ? 16.0f : 6.0f, .color = L.field, .border = 1, \
    .border_color = app.high_contrast ? L.edge : BARE_CLEAR, .a11y = { .role = BARE_ROLE_GROUP, .label = (lbl) })

void dk_images_page(float w) {
    float side = L.liquid ? 14.0f : 12.0f;
    recent_load();
    bare_column(.id = BARE_ID("im_page"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 6, side, 14, side }, .gap = 10) {
        static const struct { uint32_t glyph; const char *name; int cmd; } b[] = {
            { IC_ARCHIVE, "New image", UC_DISKS_IMAGE }, { IC_OPEN, "Open image", UC_DISKS_IMAGE_OPEN }, { IC_DRIVE, "New virtual disk", UC_DISKS_VDISK }, { IC_FOLDER, "ISO from a folder", UC_DISKS_ISO }, { IC_OPEN, "Remote location", UC_DISKS_REMOTE_IMAGE } };
        for (int i = 0; i < countof(b);) bare_row(.width = BARE_GROW, .gap = 8) for (float x = 0; i < countof(b); i++) {
            float bw = bare_text_width(b[i].name, &(BareTextStyle){ .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD }) + 62;
            if (x > 0 && x + bw > w - 2 * side) break;
            x += bw + 8;
            if (ui_button(BARE_IDI("im_new", (uint32_t)i), b[i].glyph, b[i].name, true, !i).clicked) { int cmd = b[i].cmd; i = countof(b); ui_cmd(cmd, active_tab()); }
        }
        for (int i = 0; i < C.n; i++) {
            Job *j = &C.job[i];
            char t[300];
            job_text(j, t, sizeof t);
            CARD(BARE_IDI("im_job", (uint32_t)i), j->title) {
                bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) { ui_icon(IC_ARCHIVE, 15, L.accent); bare_row(.width = BARE_GROW, .clip = true) text(j->title, L.font + 0.5f, L.text, true); }
                bar(&j->i, j->title);
                bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) { bare_row(.width = BARE_GROW, .clip = true) text(t, 12.5f, L.text, false); job_buttons(j, i); }
            }
        }
        if (C.trial) {
            TrialInfo t;
            trial_info(C.trial, &t);
            CARD(BARE_ID("im_vpc"), "Virtual PC") bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) {
                ui_icon(IC_DRIVE, 15, L.accent);
                bare_column(.width = BARE_GROW, .gap = 3, .clip = true) {
                    text(leaf_of(t.image), L.font + 0.5f, L.text, true);
                    text(t.runs ? "Runs in a virtual PC. Turn it off there when you're done." : "The virtual PC starts or ends" ELL, 12, L.muted, false);
                }
            }
        }
        if (!C.n && !C.trial && (!C.recent || !C.recent[0])) bare_column(.width = BARE_GROW, .pad = { 54, 20, 0, 20 }, .gap = 8, .align = BARE_CENTER) {
            ui_icon(IC_ARCHIVE, 34, L.faint);
            text("No images yet.", 15, L.text, true);
            text("An image is one file with a full disk. You can restore it, or take single files from it.", L.font, L.muted, false);
        }
        int k = 0, act = 0;                /* after the loop: it reads C.recent, and a break would leave a box open */
        char picked[2300] = "";
        for (const char *s = C.recent ? C.recent : ""; *s; k++) {
            const char *e = strchr(s, '\n');
            char path[2300];
            snprintf(path, sizeof path, "%.*s", (int)(e ? e - s : (ptrdiff_t)strlen(s)), s);
            s += strlen(path);
            if (*s == '\n') s++;
            Job *running = job_of(path);
            if (running && running->work < W_EXTRACT && running->work != W_CHECK) continue;
            CARD(BARE_IDI("im_card", (uint32_t)k), leaf_of(path)) bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) {
                ui_icon(IC_ARCHIVE, 15, L.accent);
                bare_column(.width = BARE_GROW, .gap = 3, .clip = true) { text(leaf_of(path), L.font + 0.5f, L.text, true); text(path, 12, L.muted, false); }
                if (ui_button(BARE_IDI("im_show", (uint32_t)k), 0, "Open", true, false).clicked) { act = 1; snprintf(picked, sizeof picked, "%s", path); }
                if (ui_icon_button(BARE_IDI("im_gone", (uint32_t)k), IC_CLOSE, true, "Remove from this list").clicked) { act = 2; snprintf(picked, sizeof picked, "%s", path); }
            }
        }
        if (act == 1) image_show(picked); else if (act == 2) recent_put(picked, false);
    }
}

void ui_images_frame(void) {
    for (int i = C.n - 1; i >= 0; i--) {
        Job *j = &C.job[i];
        if (j->shadow) { shadow_step(j); if (i >= C.n || j != &C.job[i]) continue; }
        if (j->local) local_step(j);
        if (!j->read) continue;
        for (JsonNode *o; (o = disk_read_row(j->read)) != NULL;) json_free(o);
        disk_read_info(j->read, &j->i);
        if (j->i.state >= DISK_READ_DONE) job_end(j);
    }
    trial_step();
    if (S.guard) guard_step();
    if (S.read) read_step();
    if (C.n) bare_wake_in(0.25f);
}
void ui_images_quit(void) {
    sheet_close();
    while (C.n) job_free(&C.job[0]);
    trial_free(C.trial);
    C.trial = NULL;
    free(C.recent);
    C.recent = NULL;
}
