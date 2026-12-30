/* ui_copies.c: the page Copy of the Disks view and its sheets (docs/plans/m24-disk-suite.md, group C): a new copy with its choices, the list of
 * what will happen, the running copies, the files of a copy, and hash files. ConquerorDisk does the work (docs/notes/disks-copy-protocol.md), and
 * this file shows it. The copies go on when the view closes: ui_copies_frame runs in each frame.
 *
 * A mirror removes files here, not in ConquerorDisk: they go to the Recycle Bin after a copy without failures, with Undo. */
#include "ui_disks_int.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "copy_jobs.h"
#include "db.h"
#include "ops.h"
#include "ui_commands.h"
#include "ui_disks_sample.h"
#include "ui_seeds.h"
#include "util.h"
#include "words.h"
#include "plat/plat_file.h"
#include "plat/plat_ui.h"

#define alpha(...) dk_alpha(__VA_ARGS__)
#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)
#define label(...) dk_label(__VA_ARGS__)
#define chip(...) dk_chip(__VA_ARGS__)

#define IC_CAMERA 0xE722u
#define RUNS 16
#define PAGE 500                /* the items of one request */
#define PAGES 400               /* the sheet shows at most 200,000 items */
#define LINE_H 26.0f
#define PROBLEMS 200

typedef enum Kind { K_NONE = 0, K_FORM, K_PLAN, K_FILES, K_HASH } Kind;
typedef enum Show { SHOW_ALL = 0, SHOW_FAILED, SHOW_CLASH, SHOW_SAME, SHOW_DELETE, SHOWS } Show;
static const char *const show_word[SHOWS] = { "all", "failed", "conflict", "same", "delete" };

typedef struct Item { char *path; uint64_t size; int64_t time; int n; char kind, action, state; bool folder; char code[14]; } Item;
typedef struct Page { Item *v; int n; bool asked; } Page;
typedef struct Items { char job[24]; Show show; int total; Page page[PAGES]; DiskRead *read; int read_page; bool failed; } Items;

typedef struct Run {
    char id[24], title[200], to[400];
    CopyMode mode;
    CopyCheck check;
    DiskRead *read;            /* the copy */
    DiskRead *shadow;          /* Windows: the shadow copies, while this copy uses them */
    char *shadows;             /* their list as JSON */
    int volumes;
    DiskReadInfo i;
    uint64_t limit;
    bool paused, eject, retry;
    bool stopped;              /* Stop, before the copy began */
    char **roots;              /* sources and targets: nobody may eject their drives */
    int n_roots, targets_at;
    double started;
} Run;

/* What a mirror removes, on its way to the Recycle Bin: the files first, then the folders that are empty then. */
typedef struct Away { wchar_t *path; int item; } Away;
typedef struct Aways { Away *v; int n, cap; } Aways;
typedef struct Bin {
    char id[24], title[200];
    DiskRead *read;
    int total, from;
    Aways files, dirs;         /* from the list of the engine; `item` is the number in the plan */
    Aways now;                 /* what `job` removes */
    OpsJob *job;
    wchar_t **was, **at;       /* what is gone: its path, and its place in the Recycle Bin (NULL: deleted for good) */
    int gone, gone_cap;
    uint64_t listed;           /* all that the mirror had to remove */
    char *told;                /* the members of copy_deleted */
    size_t told_len, told_cap;
    char **roots;              /* of the run: the removes still use the targets */
    int n_roots, targets_at;
    bool eject;                /* the targets, after the removes */
} Bin;

static struct {
    Kind kind;
    CopyAsk a;
    bool more, focus;
    DiskRead *read;            /* the plan, or the work with a hash file */
    CopyPlan plan;
    bool planned;
    struct { char *text; bool error; } bad[PROBLEMS];
    int n_bad;
    char error[300];
    char job[24], title[200];  /* FILES */
    Items items;
    bool make;                 /* HASH: makes a file, or checks one */
    DiskDoc doc;
    DiskReadInfo i;
    bool up;                   /* Enter was up since the sheet opened */
} S;
static struct {
    Run run[RUNS];
    int n;
    CopyJobs jobs;
    DiskRead *list;
    bool again, read, no_program;
    DiskRead *small;           /* a request without an answer that matters */
    DiskRead *deleted;         /* copy_deleted. Its own place, so another request does not drop it */
    char gone[24];             /* the job that it removes */
    Bin bin;
} C;

/* ---- requests ------------------------------------------------------------------------------------------------------------- */

static DiskRead *ask(const char *op, const char *args) {
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) return disks_sample_read(op, NULL, NULL, args, app_wake);
#endif
    return disk_copy_start(op, args, app_wake);
}
static DiskRead *ask_job(const char *op, const char *id, const char *more) {
    char a[400];
    if (!copy_id_ok(id)) return NULL;
    snprintf(a, sizeof a, "{\"job\":\"%s\"%s}", id, more ? more : "");
    return ask(op, a);
}
static char *quote(const char *s) {   /* a path as a JSON string. malloc */
    size_t n = strlen(s), k = 0;
    char *o = malloc(n * 6 + 3);
    if (!o) return NULL;
    o[k++] = '"';
    for (; *s; s++) {
        if ((uint8_t)*s < 32) k += (size_t)snprintf(o + k, 8, "\\u%04x", (uint8_t)*s);
        else { if (*s == '"' || *s == 0x5C) o[k++] = 0x5C; o[k++] = *s; }
    }
    o[k++] = '"';
    o[k] = 0;
    return o;
}
static char *u8(const wchar_t *w) { return u8_dup_w(w); }

static const char *fail_text(const DiskReadInfo *i) {
    if (!strcmp(i->code, "busy")) return "Another Conqueror window uses the copies. Close it, then try again.";
    if (!strcmp(i->code, "engine")) return disks_can_read(false) ? "The copy program stopped. Try again." : "The program that copies files isn't here. Install Conqueror again.";
    return i->message[0] ? i->message : "That didn't work.";
}

static Run *run_of(const char *id) {
    for (int i = 0; i < C.n; i++) if (!strcmp(C.run[i].id, id)) return &C.run[i];
    return NULL;
}
bool ui_copies_busy(void) { return C.n > 0 || C.bin.id[0]; }

static void list_read(void) {
    if (C.list) { C.again = true; return; }
    C.again = false;
    C.list = ask("copy_jobs", NULL);
}

/* ---- the drives of a copy ----------------------------------------------------------------------------------------------- */

static bool drive_of(const char *path, wchar_t *out) {
    wchar_t *w = w_dup_u8(path), up[ADDR_MAX];
    bool ok = false;
    if (w && wcslen(w) < ADDR_MAX) {
        wcscpy(out, w);
        for (int i = 0; !(ok = shell_is_drive(out)) && i < 400 && path_parent(out, up, ADDR_MAX); i++) wcscpy(out, up);
    }
    free(w);
    return ok;
}
const char *ui_copies_use_drive(const wchar_t *drive) {
    wchar_t r[ADDR_MAX];
    for (int i = 0; i < C.n; i++)
        for (int k = 0; k < C.run[i].n_roots; k++)
            if (drive_of(C.run[i].roots[k], r) && !plat_path_cmp(r, drive)) return C.run[i].title;
    for (int k = 0; k < C.bin.n_roots; k++)
        if (drive_of(C.bin.roots[k], r) && !plat_path_cmp(r, drive)) return C.bin.title;
    return NULL;
}
/* The targets of a copy that is over. Its roots are out of the run, so UC_DRIVE_EJECT sees no copy on them. */
static void eject(char *const *roots, int first, int n_roots) {
    wchar_t d[ADDR_MAX], seen[COPY_TARGETS][8];
    int n = 0;
    for (int i = first; i < n_roots && n < COPY_TARGETS; i++) {
        if (!drive_of(roots[i], d) || plat_drive_type(d) == PLAT_DRIVE_FIXED || plat_drive_type(d) == PLAT_DRIVE_REMOTE) continue;
        bool old = false;
        for (int k = 0; k < n; k++) old |= !wcsncmp(seen[k], d, 7);
        if (old && d[1] == L':') continue;
        wcsncpy(seen[n], d, 7);
        seen[n++][7] = 0;
        const wchar_t *one[1] = { d };
        ui_cmd_on(UC_DRIVE_EJECT, active_tab(), one, 1);
    }
}

/* ---- the running copies -------------------------------------------------------------------------------------------------- */

static void roots_free(char **roots, int n) {
    for (int i = 0; i < n; i++) free(roots[i]);
    free(roots);
}
static void run_free(Run *r) {
    disk_read_free(r->read);
    disk_read_free(r->shadow);
    free(r->shadows);
    roots_free(r->roots, r->n_roots);
    *r = C.run[--C.n];
    memset(&C.run[C.n], 0, sizeof *r);
    db_set_bool("copies.open", C.n > 0);
}
static bool run_begin(Run *r) {
    char *more = malloc((r->shadows ? strlen(r->shadows) : 0) + 120), *a = NULL;
    if (more) {
        snprintf(more, (r->shadows ? strlen(r->shadows) : 0) + 120, ",\"limit\":%" PRIu64 "%s%s%s", r->limit, r->retry ? ",\"retry\":true" : "", r->shadows ? ",\"shadow\":" : "",
                 r->shadows ? r->shadows : "");
        size_t n = strlen(more) + 60;
        a = malloc(n);
        if (a) snprintf(a, n, "{\"job\":\"%s\"%s}", r->id, more);
    }
    r->read = a ? ask("copy_run", a) : NULL;
    free(more);
    free(a);
    return r->read != NULL;
}

/* retry: only the files that failed. shadow: from a shadow copy of their drives, so programs can go on with them. */
static bool run_start(const char *id, const char *title, CopyMode mode, CopyCheck check, uint64_t limit, bool ej, bool retry, bool shadow, char *const *from, int n_from, char *const *to, int n_to) {
    if (!copy_id_ok(id) || run_of(id)) return false;
    if (C.n == RUNS) { app_toast("%d copies are running. Wait until one finishes.", RUNS); return false; }
    Run *r = &C.run[C.n];
    memset(r, 0, sizeof *r);
    snprintf(r->id, sizeof r->id, "%s", id);
    snprintf(r->title, sizeof r->title, "%s", title);
    r->mode = mode;
    r->check = check;
    r->limit = limit;
    r->eject = ej;
    r->retry = retry;
    r->started = bare_time();
    r->roots = calloc((size_t)(n_from + n_to) + 1, sizeof *r->roots);
    for (int i = 0; r->roots && i < n_from + n_to; i++) {
        const char *s = i < n_from ? from[i] : to[i - n_from];
        size_t k = strlen(s) + 1;
        char *c = malloc(k);
        if (!c) continue;
        memcpy(c, s, k);
        if (i == n_from) r->targets_at = r->n_roots;
        r->roots[r->n_roots++] = c;
    }
    for (int i = 0; i < n_to; i++) { size_t k = strlen(r->to); snprintf(r->to + k, sizeof r->to - k, "%s%s", k ? ", " : "", to[i]); }
    C.n++;
    bool ok = true;
    if (shadow) {
        char args[4096] = "{\"volumes\":[";
        size_t k = strlen(args);
        wchar_t d[ADDR_MAX];
        uint32_t seen = 0;
        for (int i = 0; i < r->targets_at; i++) {
            if (!drive_of(r->roots[i], d) || d[1] != L':' || (d[0] | 32) < L'a' || (d[0] | 32) > L'z' || (seen & 1u << ((d[0] | 32) - L'a'))) continue;
            seen |= 1u << ((d[0] | 32) - L'a');
            k += (size_t)snprintf(args + k, sizeof args - k, "%s\"%c:\"", r->volumes ? "," : "", (char)d[0]);
            r->volumes++;
        }
        snprintf(args + k, sizeof args - k, "]}");
        r->shadow = r->volumes ? disk_read_start("shadow", NULL, NULL, args, true, plat_ui_owner(), app_wake) : NULL;
        ok = r->shadow != NULL;
    } else ok = run_begin(r);
    if (!ok) { run_free(r); app_toast("Couldn't start the copy."); return false; }
    db_set_bool("copies.open", true);
    app_wake();
    return true;
}

static bool away_add(Aways *a, wchar_t *path, int item) {
    if (a->n == a->cap) {
        int cap = a->cap ? a->cap * 2 : 256;
        Away *v = realloc(a->v, (size_t)cap * sizeof *v);
        if (!v) { free(path); return false; }
        a->v = v;
        a->cap = cap;
    }
    a->v[a->n++] = (Away){ path, item };
    return true;
}
static void away_free(Aways *a) {
    for (int i = 0; i < a->n; i++) free(a->v[i].path);
    free(a->v);
    memset(a, 0, sizeof *a);
}
static void bin_free(void) {
    disk_read_free(C.bin.read);
    if (C.bin.job) ops_free(C.bin.job);
    away_free(&C.bin.files);
    away_free(&C.bin.dirs);
    away_free(&C.bin.now);
    for (int i = 0; i < C.bin.gone; i++) { free(C.bin.was[i]); free(C.bin.at[i]); }
    free(C.bin.was);
    free(C.bin.at);
    free(C.bin.told);
    roots_free(C.bin.roots, C.bin.n_roots);
    memset(&C.bin, 0, sizeof C.bin);
}
static void bin_page(void) {
    char more[80];
    /* only what the end of the run examined again */
    snprintf(more, sizeof more, ",\"from\":%d,\"count\":%d,\"show\":\"remove\"", C.bin.from, PAGE);
    C.bin.read = ask_job("copy_items", C.bin.id, more);
}

static void shadow_step(Run *r) {
    DiskReadInfo i;
    for (JsonNode *o; (o = disk_read_row(r->shadow)) != NULL; json_free(o)) {
        const char *v = json_get_str(o, "volume"), *p = json_get_str(o, "path");
        char *a = v ? quote(v) : NULL, *b = p ? quote(p) : NULL;
        size_t old = r->shadows ? strlen(r->shadows) : 0, n = old + (a ? strlen(a) : 0) + (b ? strlen(b) : 0) + 40;
        char *s = a && b ? realloc(r->shadows, n) : NULL;
        if (s) {
            if (old) s[old - 1] = ','; else { s[0] = '['; old = 1; }
            snprintf(s + old, n - old, "{\"volume\":%s,\"path\":%s}]", a, b);
            r->shadows = s;
            r->volumes--;
        }
        free(a);
        free(b);
    }
    disk_read_info(r->shadow, &i);
    if (!r->read && !r->stopped && r->volumes <= 0 && i.state == DISK_READ_RUNNING) { if (!run_begin(r)) disk_read_stop(r->shadow); }
    else if (!r->read && i.state >= DISK_READ_DONE) {
        if (!r->stopped && strcmp(i.code, "cancelled")) app_toast("Windows couldn't make a snapshot of the drive. Close the programs that use the files, then try again.");
        run_free(r);
        list_read();
    }
}

static void run_end(Run *r) {
    char t[300], s[700];
    CopyEnd e = { 0 };
    bool done = r->i.state == DISK_READ_DONE, out = false, removes = false;
    if (done) {
        copy_end_read(&e, disk_read_result(r->read));
        copy_end_text(&e, r->mode, r->check, t, sizeof t);
        snprintf(s, sizeof s, "%s: %s", r->title, t);
        app_toast("%s", s);
        app.toast_cmd = UC_DISKS_COPIES;
        app.toast_cmd_label = "Show";
        if (e.seconds > 5 && e.bytes) db_set_int("copies.rate", (int64_t)((double)e.bytes / e.seconds));   /* for the next estimate */
        if (e.deletes && !e.failed && !C.bin.id[0]) {
            snprintf(C.bin.id, sizeof C.bin.id, "%s", r->id);
            snprintf(C.bin.title, sizeof C.bin.title, "%s", r->title);
            C.bin.listed = e.deletes + e.kept;
            C.bin.eject = r->eject;
            removes = true;
            bin_page();
        } else if ((e.deletes || e.kept) && e.failed) app_toast("%s: %s Because of that, no files were removed from the mirror.", r->title, t);
        else if (e.deletes || e.kept) {
            copy_bin_text(0, 0, e.deletes + e.kept, t, sizeof t);
            app_toast("%s: %s", r->title, t);
            out = r->eject && !e.failed;
        } else out = r->eject && !e.failed;
    } else if (r->i.state == DISK_READ_FAILED) {
        app_toast("%s: %s", r->title, fail_text(&r->i));
        app.toast_cmd = UC_DISKS_COPIES;
        app.toast_cmd_label = "Show";
    }
    if (r->n_roots) {   /* seeds can use the files that a copy replaced or moved */
        int n = 0;
        wchar_t **w = calloc((size_t)r->n_roots, sizeof *w);
        for (int i = 0; w && i < r->n_roots; i++) if ((w[n] = w_dup_u8(r->roots[i])) != NULL) n++;
        if (n) ui_seeds_changed((const wchar_t *const *)w, n, false);
        for (int i = 0; i < n; i++) free(w[i]);
        free(w);
    }
    char **roots = r->roots;
    int n_roots = r->n_roots, targets_at = r->targets_at;
    r->roots = NULL;
    r->n_roots = 0;
    run_free(r);
    if (removes) { C.bin.roots = roots; C.bin.n_roots = n_roots; C.bin.targets_at = targets_at; }
    else {
        if (out) eject(roots, targets_at, n_roots);
        roots_free(roots, n_roots);
    }
    list_read();
}

/* A file of the plan goes only when it is still the same: its size and its time. */
static bool still_same(const wchar_t *path, uint64_t size, int64_t time) {
    PlatStat f;
    if (!plat_stat(path, &f)) return false;
    int64_t ms = ((int64_t)f.written - 116444736000000000ll) / 10000;
    return !(f.attrs & PLAT_ATTR_DIRECTORY) && f.size == size && ms - time < 2001 && time - ms < 2001;      /* FAT counts in steps of 2 seconds */
}
/* A real folder, not a link, that holds nothing. */
static bool empty_folder(const wchar_t *path) {
    PlatStat f;
    if (!plat_stat(path, &f) || !(f.attrs & PLAT_ATTR_DIRECTORY) || (f.attrs & PLAT_ATTR_REPARSE_POINT)) return false;
    PlatDir *d = plat_dir_open(path, 0);
    if (!d) return false;
    PlatDirEntry e;
    bool empty = true;
    while (empty && plat_dir_next(d, &e)) empty = !wcscmp(e.name, L".") || !wcscmp(e.name, L"..");
    plat_dir_close(d);
    return empty;
}
static void bin_tell(const char *more) {
    size_t n = strlen(more);
    if (C.bin.told_len + n + 1 > C.bin.told_cap) {
        size_t cap = (C.bin.told_cap + n) * 2 + 256;
        char *v = realloc(C.bin.told, cap);
        if (!v) return;
        C.bin.told = v;
        C.bin.told_cap = cap;
    }
    memcpy(C.bin.told + C.bin.told_len, more, n + 1);
    C.bin.told_len += n;
}
/* Takes what the job removed. */
static void bin_take(void) {
    for (int x = 0; x < C.bin.now.n; x++) {
        const wchar_t *at = NULL;
        bool ok = ops_item(C.bin.job, x, &at, NULL, NULL) == OPS_ITEM_DONE;
        char one[64];
        snprintf(one, sizeof one, "%s{\"n\":%d,\"ok\":%s}", C.bin.told_len ? "," : "", C.bin.now.v[x].item, ok ? "true" : "false");
        bin_tell(one);
        if (!ok) continue;
        if (C.bin.gone == C.bin.gone_cap) {
            int cap = C.bin.gone_cap ? C.bin.gone_cap * 2 : 256;
            wchar_t **w = realloc(C.bin.was, (size_t)cap * sizeof *w);
            if (w) C.bin.was = w;
            wchar_t **t = realloc(C.bin.at, (size_t)cap * sizeof *t);
            if (t) C.bin.at = t;
            if (!w || !t) continue;
            C.bin.gone_cap = cap;
        }
        C.bin.was[C.bin.gone] = C.bin.now.v[x].path;
        C.bin.at[C.bin.gone++] = at ? w_dup(at) : NULL;
        C.bin.now.v[x].path = NULL;
    }
    ops_free(C.bin.job);
    C.bin.job = NULL;
    away_free(&C.bin.now);
}
static void bin_end(void) {
    int n = C.bin.gone, binned = 0;
    /* the folders that went last were the outer ones: Undo restores them first */
    for (int i = 0; i < n / 2; i++) {
        wchar_t *w = C.bin.was[i], *t = C.bin.at[i];
        C.bin.was[i] = C.bin.was[n - 1 - i];
        C.bin.at[i] = C.bin.at[n - 1 - i];
        C.bin.was[n - 1 - i] = w;
        C.bin.at[n - 1 - i] = t;
    }
    for (int i = 0; i < n; i++) binned += C.bin.at[i] != NULL;
    size_t cap = C.bin.told_len + 80;
    char *a = malloc(cap);
    if (a) {
        snprintf(a, cap, "{\"job\":\"%s\",\"items\":[%s]}", C.bin.id, C.bin.told ? C.bin.told : "");
        disk_read_free(C.deleted);
        C.deleted = ask("copy_deleted", a);
        free(a);
    }
    char what[260], text_[500];
    snprintf(what, sizeof what, binned == 1 ? "%d item from %s" : "%d items from %s", binned, C.bin.title);
    bool undo = binned && ui_undo_recycle((const wchar_t *const *)C.bin.was, (const wchar_t *const *)C.bin.at, n, what);
    if (n) ui_seeds_changed((const wchar_t *const *)C.bin.was, n, false);
    copy_bin_text((uint64_t)binned, (uint64_t)(n - binned), C.bin.listed > (uint64_t)n ? C.bin.listed - (uint64_t)n : 0, text_, sizeof text_);
    if (text_[0]) app_toast("%s: %s", C.bin.title, text_);
    if (undo) ui_undo_toast();
    bool out = C.bin.eject;
    char **roots = C.bin.roots;
    int n_roots = C.bin.n_roots, targets_at = C.bin.targets_at;
    C.bin.roots = NULL;
    C.bin.n_roots = 0;
    bin_free();
    if (out) eject(roots, targets_at, n_roots);
    roots_free(roots, n_roots);
}
/* Removes the next part: all files, then, one level after the other, the folders that are empty now. */
static void bin_next(void) {
    if (C.bin.files.n) {
        C.bin.now = C.bin.files;
        memset(&C.bin.files, 0, sizeof C.bin.files);
    } else {
        int left = 0;
        for (int i = 0; i < C.bin.dirs.n; i++) {
            Away d = C.bin.dirs.v[i];
            if (empty_folder(d.path)) away_add(&C.bin.now, d.path, d.item);
            else C.bin.dirs.v[left++] = d;
        }
        C.bin.dirs.n = left;
    }
    if (!C.bin.now.n) { bin_end(); return; }
    const wchar_t **p = calloc((size_t)C.bin.now.n, sizeof *p);
    for (int i = 0; p && i < C.bin.now.n; i++) p[i] = C.bin.now.v[i].path;
    C.bin.job = p ? ops_delete(p, C.bin.now.n, true, plat_ui_owner(), app_wake) : NULL;
    free(p);
    if (!C.bin.job) bin_end();
}
static void bin_step(void) {
    DiskReadInfo i;
    if (C.bin.read) {
        disk_read_info(C.bin.read, &i);
        if (i.state < DISK_READ_DONE) return;
        for (JsonNode *o; (o = disk_read_row(C.bin.read)) != NULL; json_free(o)) {
            const char *to = json_get_str(o, "to");
            const JsonNode *folder = json_get(o, "folder");
            wchar_t *w = to ? w_dup_u8(to) : NULL;
            int n = (int)json_get_num(o, "n", 0);
            if (w && folder && folder->type == JSON_TRUE) away_add(&C.bin.dirs, w, n);
            else if (w && still_same(w, (uint64_t)json_get_num(o, "size", 0), (int64_t)json_get_num(o, "time", 0))) away_add(&C.bin.files, w, n);
            else free(w);
        }
        C.bin.total = i.state == DISK_READ_DONE ? (int)json_get_num(disk_read_result(C.bin.read), "total", 0) : 0;
        disk_read_free(C.bin.read);
        C.bin.read = NULL;
        C.bin.from += PAGE;
        if (C.bin.from < C.bin.total) { bin_page(); return; }
        const wchar_t **p = C.bin.files.n ? calloc((size_t)C.bin.files.n, sizeof *p) : NULL;
        for (int k = 0; p && k < C.bin.files.n; k++) p[k] = C.bin.files.v[k].path;
        bool needed = p && ui_seeds_needs(p, C.bin.files.n);
        free(p);
        if (needed) { app_toast("Seeds need some of the files, so nothing was removed from the mirror."); bin_free(); return; }
        bin_next();
        return;
    }
    if (C.bin.id[0] && !C.bin.job) { bin_free(); return; }    /* the list could not be asked for: no file goes */
    OpsResult r;
    if (!C.bin.job || !ops_finished(C.bin.job, &r)) return;
    bin_take();
    bin_next();
}

/* ---- the items of a copy -------------------------------------------------------------------------------------------------- */

static void items_free(void) {
    for (int p = 0; p < PAGES; p++) {
        for (int i = 0; i < S.items.page[p].n; i++) free(S.items.page[p].v[i].path);
        free(S.items.page[p].v);
    }
    disk_read_free(S.items.read);
    memset(&S.items, 0, sizeof S.items);
}
static void items_show(const char *job, Show show) {
    char id[24];
    snprintf(id, sizeof id, "%s", job);
    items_free();
    snprintf(S.items.job, sizeof S.items.job, "%s", id);
    S.items.show = show;
    S.items.total = -1;
}
static void items_page(int p) {
    char more[90];
    if (S.items.read || S.items.failed || p < 0 || p >= PAGES || S.items.page[p].asked) return;
    snprintf(more, sizeof more, ",\"from\":%d,\"count\":%d,\"show\":\"%s\"", p * PAGE, PAGE, show_word[S.items.show]);
    S.items.read = ask_job("copy_items", S.items.job, more);
    S.items.read_page = p;
    S.items.page[p].asked = true;
}
static char letter(const char *s, const char *const *v, int n) {
    for (int i = 0; s && i < n; i++) if (!strcmp(s, v[i])) return (char)i;
    return 0;
}
static const char *const kinds[] = { "file", "folder", "link", "delete" };
static const char *const actions[] = { "copy", "replace", "keep_both", "skip", "same", "delete", "link" };
static const char *const action_text[] = { "Copy", "Replace", "Keep both", "Skip", "Already there", "Remove", "Link" };
static const char *const states[] = { "", "copied", "checked", "failed", "deleted" };
static const char *const state_text[] = { "", "Copied", "Copied and checked", "Failed", "Removed" };

static void items_step(void) {
    if (!S.items.read) return;
    DiskReadInfo i;
    disk_read_info(S.items.read, &i);
    if (i.state < DISK_READ_DONE) return;
    Page *p = &S.items.page[S.items.read_page];
    if (i.state == DISK_READ_DONE) {
        p->v = calloc(PAGE, sizeof *p->v);
        for (JsonNode *o; (o = disk_read_row(S.items.read)) != NULL; json_free(o)) {
            const char *s = json_get_str(o, "path"), *c = json_get_str(o, "code");
            if (!p->v || p->n == PAGE || !s) continue;
            Item *x = &p->v[p->n];
            x->path = malloc(strlen(s) + 1);
            if (!x->path) continue;
            strcpy(x->path, s);
            x->n = (int)json_get_num(o, "n", 0);
            x->size = (uint64_t)json_get_num(o, "size", 0);
            x->kind = letter(json_get_str(o, "kind"), kinds, countof(kinds));
            x->action = letter(json_get_str(o, "action"), actions, countof(actions));
            x->state = letter(json_get_str(o, "state"), states, countof(states));
            const JsonNode *folder = json_get(o, "folder");
            x->folder = folder && folder->type == JSON_TRUE;
            snprintf(x->code, sizeof x->code, "%s", c ? c : "");
            p->n++;
        }
        S.items.total = (int)json_get_num(disk_read_result(S.items.read), "total", 0);
    } else S.items.failed = true;
    disk_read_free(S.items.read);
    S.items.read = NULL;
}

/* What is after the last separator. A path that ends with one stays whole. */
static const char *path_name(const char *path) {
    const char *name = path;
    for (const char *s = path; *s; s++) if ((*s == '/' || *s == 0x5C) && s[1]) name = s + 1;
    return name;
}

static void items_list(float h) {
    int total = S.items.total;
    if (total < 0) {
        items_page(0);
        bare_row(.width = BARE_GROW, .height = h, .justify = BARE_CENTER, .align = BARE_CENTER) text(S.items.failed ? "The list couldn't be read." : "Reading" ELL, L.font, L.muted, false);
        return;
    }
    if (!total) {
        static const char *const none[SHOWS] = { "No files.", "No files failed.", "No files with the same name.", "No files are there yet.", "No files to remove." };
        bare_row(.width = BARE_GROW, .height = h, .justify = BARE_CENTER, .align = BARE_CENTER) text(none[S.items.show], L.font, L.muted, false);
        return;
    }
    if (total > PAGE * PAGES) total = PAGE * PAGES;
    float all = (float)total * LINE_H;
    bare_column(.id = BARE_ID("cp_items"), .width = BARE_GROW, .height = all < h ? all : h, .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_LIST, .label = "Files" }) {
        BareState s = bare_this();
        float w = s.rect.w > 60 ? s.rect.w : 700;
        int from = (int)(s.scroll.y / LINE_H) - 4, to = from + (int)(h / LINE_H) + 10;
        if (from < 0) from = 0;
        if (to > total) to = total;
        if (from) bare_box(.width = 1, .height = (float)from * LINE_H);
        for (int i = from; i < to; i++) {
            Page *p = &S.items.page[i / PAGE];
            if (!p->asked) items_page(i / PAGE);
            const Item *x = i % PAGE < p->n ? &p->v[i % PAGE] : NULL;
            bare_row(.id = BARE_IDI("cp_item", (uint32_t)i), .width = BARE_GROW, .height = LINE_H, .gap = 10, .pad = { 0, 10, 0, 4 }, .align = BARE_CENTER, .radius = 4, .hover = { .color = L.hover },
                     .a11y = { .role = BARE_ROLE_ROW, .label = x ? x->path : "" }) {
                if (!x) continue;
                char z[32] = "";
                bool bad = x->state == 3 || (x->code[0] && x->action == 3);
                const char *what = bad ? copy_code_text(x->code) : x->state ? state_text[(int)x->state] : action_text[(int)x->action];
                if (!x->folder && (x->kind == 0 || x->kind == 3)) fmt_size(z, sizeof z, x->size);
                ui_icon(bad ? IC_WARN : x->folder || x->kind == 1 ? IC_FOLDER : x->kind == 2 ? IC_LINK : x->kind == 3 ? IC_DELETE : IC_DOC, 12, bad ? L.danger : L.muted);
                /* the name first: the end of a long path is what a person looks for */
                const char *name = path_name(x->path);
                char in[600];
                snprintf(in, sizeof in, "%.*s", (int)(name - x->path), x->path);
                bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .clip = true) {
                    bare_row(.max_width = w * 0.45f, .clip = true) text(name, L.font, L.text, false);
                    bare_row(.width = BARE_GROW, .clip = true) text(in, 12, L.muted, false);
                }
                if (w > 460) bare_row(.width = 74, .justify = BARE_END) text(z, 12, L.muted, false);
                bare_row(.width = bad ? w * 0.4f : 130, .clip = true) text(what, 12, bad ? L.danger : x->action == 1 || x->action == 5 ? L.warn : L.muted, false);
            }
        }
        if (to < total) bare_box(.width = 1, .height = (float)(total - to) * LINE_H);
    }
}

/* ---- the sheets ------------------------------------------------------------------------------------------------------------- */

static void problems_free(void) {
    for (int i = 0; i < S.n_bad; i++) free(S.bad[i].text);
    S.n_bad = 0;
}
static void small_job(const char *op, const char *id) {   /* copy_forget of a plan that did not start, or of a job of the list */
    if (C.small) return;
    C.small = ask_job(op, id, NULL);
    snprintf(C.gone, sizeof C.gone, "%s", id);
}
static void plan_drop(bool forget) {
    if (S.planned && forget) small_job("copy_forget", S.plan.job);
    copy_plan_free(&S.plan);
    S.planned = false;
    problems_free();
    items_free();
}
static void sheet_close(void) {
    disk_read_free(S.read);
    S.read = NULL;
    plan_drop(true);
    copy_ask_free(&S.a);
    doc_clear(&S.doc);
    dk_doc_forget();
    memset(&S, 0, sizeof S);
}
bool dk_copy_open(void) { return S.kind != K_NONE; }
void dk_copy_free(void) { if (S.kind) sheet_close(); }

static void form_open(CopyMode m) {
    sheet_close();
    S.kind = K_FORM;
    copy_ask_init(&S.a);
    S.a.mode = m;
}

/* The files that the user selected go into a new copy. */
void ui_copy_new(int cmd, const wchar_t *const *paths, int n, const wchar_t *to) {
    form_open(cmd == UC_DISKS_CARD ? COPY_CARD : cmd == UC_DISKS_MIRROR ? COPY_MIRROR : COPY_COPY);
    for (int i = 0; i < n; i++) {
        char *s = u8(paths[i]);
        if (s) copy_ask_source(&S.a, s);
        free(s);
    }
    char *target = to ? u8(to) : NULL;
    if (target) copy_ask_target(&S.a, target);
    free(target);
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample() && !n) { copy_ask_source(&S.a, "D:\\Photos"); copy_ask_source(&S.a, "D:\\Letters"); copy_ask_target(&S.a, "E:\\Backup"); S.more = disks_sample_has("more"); }
#endif
}

static void plan_start(void) {
    char why[300];
    if (copy_ask_wrong(&S.a, why, sizeof why)) { snprintf(S.error, sizeof S.error, "%s", why); return; }
    S.error[0] = 0;
    /* a job of Conqueror can use the same files: instant files and seeds */
    wchar_t **w = calloc((size_t)S.a.n_sources, sizeof *w);
    int n = 0;
    for (int i = 0; w && i < S.a.n_sources; i++) if ((w[n] = w_dup_u8(S.a.source[i])) != NULL) n++;
    bool stop = n && S.a.mode == COPY_MOVE && ui_instant_needs((const wchar_t *const *)w, n);
    if (stop) snprintf(S.error, sizeof S.error, "Another copy still needs these files. Wait until it finishes.");
    else if (n && S.a.mode == COPY_MOVE && ui_seeds_needs((const wchar_t *const *)w, n)) {
        snprintf(S.error, sizeof S.error, "Seeds need some of these files, so they can't be moved. Copy them.");
        stop = true;
    }
    for (int i = 0; i < n; i++) free(w[i]);
    free(w);
    if (stop) return;
    char *args = copy_ask_json(&S.a);
    plan_drop(true);
    S.read = args ? ask("copy_plan", args) : NULL;
    free(args);
    if (!S.read) { snprintf(S.error, sizeof S.error, "Couldn't start. Try again."); return; }
    S.kind = K_PLAN;
    memset(&S.i, 0, sizeof S.i);
}

static void plan_step(void) {
    for (JsonNode *o; (o = disk_read_row(S.read)) != NULL; json_free(o)) {
        const char *t = json_get_str(o, "text"), *p = json_get_str(o, "path"), *l = json_get_str(o, "level");
        if (S.n_bad == PROBLEMS || !t) continue;
        size_t n = strlen(t) + (p ? strlen(p) : 0) + 8;
        char *s = malloc(n);
        if (!s) continue;
        if (p && *p) snprintf(s, n, "%s: %s", p, t); else snprintf(s, n, "%s", t);
        S.bad[S.n_bad].text = s;
        S.bad[S.n_bad++].error = l && !strcmp(l, "error");
    }
    disk_read_info(S.read, &S.i);
    if (S.i.state < DISK_READ_DONE) return;
    if (S.i.state == DISK_READ_DONE) S.planned = copy_plan_read(&S.plan, disk_read_result(S.read));
    else if (S.i.state == DISK_READ_FAILED) snprintf(S.error, sizeof S.error, "%s", fail_text(&S.i));
    else S.kind = K_FORM;
    disk_read_free(S.read);
    S.read = NULL;
    if (S.planned) items_show(S.plan.job, S.plan.deletes || S.plan.delete_folders ? SHOW_DELETE : S.plan.clashes ? SHOW_CLASH : SHOW_ALL);
}

static void run_plan(void) {
    uint64_t limit = 0;
    char title[240];
    copy_ask_title(&S.a, title, sizeof title);
    if (S.a.limit[0]) copy_size(S.a.limit, &limit);
    bool ok = run_start(S.plan.job, title, S.a.mode, S.a.mode == COPY_MOVE ? COPY_READ_BACK : S.a.check, limit, S.a.eject, false, false, S.a.source, S.a.n_sources, S.a.target, S.a.n_targets);
    if (!ok) return;
    char last[2048];
    snprintf(last, sizeof last, "%s", S.a.target[0]);
    db_set_text("copies.target", last);
    db_set_int("copies.check", S.a.check);
    db_set_int("copies.hash", S.a.hash);
    plan_drop(false);
    sheet_close();
    list_read();
}

static void paths_field(const char *id, const char *name, char *const *v, int n, void (*drop)(CopyAsk *, int), float most) {
    int gone = -1;
    if (!n) return;
    float all = (float)n * 30;
    bare_column(.id = bare_id(id), .width = BARE_GROW, .height = all < most ? BARE_FIT : most, .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_LIST, .label = name }) {
        float y = bare_this().scroll.y;
        int from = (int)(y / 30) - 2, to = from + (int)(most / 30) + 5;
        if (from < 0 || all < most) from = 0;
        if (to > n || all < most) to = n;
        if (from) bare_box(.width = 1, .height = (float)from * 30);
        for (int i = from; i < to; i++)
            bare_row(.width = BARE_GROW, .height = 30, .gap = 9, .pad = { 0, 4, 0, 4 }, .align = BARE_CENTER) {
                ui_icon(IC_FOLDER, 13, L.muted);
                bare_row(.width = BARE_GROW, .clip = true) text(v[i], L.font, L.text, false);
                if (ui_icon_button(BARE_IDI(id, (uint32_t)i), IC_CLOSE, true, "Remove from the list").clicked) gone = i;
            }
        if (to < n) bare_box(.width = 1, .height = (float)(n - to) * 30);
    }
    if (gone >= 0) drop(&S.a, gone);
}
static void note(const char *s) { bare_text(s, .font = app.font, .size = 12, .color = L.muted); }
static void small_field(const char *id, const char *name, char *buf, size_t cap, const char *hint, float w) {
    BareBox b = dk_field_box();
    bare_column(.width = w > 0 ? w : BARE_GROW, .gap = 4) {
        label(name);
        bare_input(buf, cap, .id = bare_id(id), .style = &b, .width = BARE_GROW, .caret = L.accent, .placeholder = hint, .label = name);
    }
}
static const char *mode_chip(int i, char *b, size_t cap) {
    static const char *const m[COPY_MODES] = { "Copy", "Move", "Only changes", "Mirror", "Camera card" };
    (void)b; (void)cap;
    return m[i];
}
static const char *check_chip(int i, char *b, size_t cap) {
    static const char *const m[COPY_CHECKS] = { "Read the copy again", "During the copy", "No check" };
    (void)b; (void)cap;
    return S.a.mode == COPY_MOVE && i ? NULL : m[i];
}
static const char *clash_chip(int i, char *b, size_t cap) {
    static const char *const m[CLASHES] = { "Skip", "Keep the newer one", "Replace if different", "Replace", "Keep both" };
    (void)b; (void)cap;
    return m[i];
}
static const char *hash_chip(int i, char *b, size_t cap) {
    static const char *const m[HASHES] = { "SHA-256", "xxHash", "SHA-1", "MD5" };
    (void)b; (void)cap;
    return m[i];
}

static void add_sources(bool folder) {
    if (folder) {
        static wchar_t dir[ADDR_MAX];
        if (!shell_pick_folder(NULL, dir, ADDR_MAX)) return;
        char *s = u8(dir);
        if (s) copy_ask_source(&S.a, s);
        free(s);
    } else {
        wchar_t **v = NULL;
        int n = shell_pick_files(NULL, L"Choose files", &v);
        for (int i = 0; i < n; i++) { char *s = u8(v[i]); if (s) copy_ask_source(&S.a, s); free(s); free(v[i]); }
        free(v);
    }
}

static void form(float w, float most) {
    static const char *const mode_note[COPY_MODES] = {
        "Copies everything. The originals stay.",
        "Removes each original only after its copy is checked.",
        "Copies only new and changed files.",
        "Keeps the copy the same as the source. Files that aren't in the source any more go to the " W_BIN ", after you see their list.",
        "Copies photos and videos into a folder for each date." };
    static const char *const check_note[COPY_CHECKS] = {
        "Reads each copy from the disk and compares it with the original. This takes about twice as long.",
        "Keeps a hash of each original. The copy isn't read again.",
        "The fastest way. Damage during the copy stays hidden." };
    CopyAsk *a = &S.a;
    bare_column(.id = BARE_ID("cp_form"), .width = BARE_GROW, .height = BARE_FIT, .max_height = most, .scroll = BARE_SCROLL_Y, .gap = 12, .pad = { 0, 8, 0, 0 }) {
        bare_column(.width = BARE_GROW, .gap = 6) {
            int m = dk_chips("cp_mode", "What to do", w, COPY_MODES, mode_chip, (int)a->mode);
            if (m >= 0) { a->mode = (CopyMode)m; S.error[0] = 0; }
            note(mode_note[a->mode]);
        }
        bare_column(.width = BARE_GROW, .gap = 6) {
            char t[60];
            snprintf(t, sizeof t, a->n_sources > 1 ? "From" DOT "%d items" : "From", a->n_sources);
            text(t, L.font, L.text, true);
            paths_field("cp_from", "From", a->source, a->n_sources, copy_ask_no_source, 120);
            bare_row(.gap = 8) {
                if (ui_button(BARE_ID("cp_add_dir"), IC_FOLDER, a->mode == COPY_CARD ? "Choose the card" : "Add folder", true, false).clicked) add_sources(true);
                if (a->mode != COPY_CARD && ui_button(BARE_ID("cp_add"), IC_DOC, "Add files", true, false).clicked) add_sources(false);
            }
        }
        bare_column(.width = BARE_GROW, .gap = 6) {
            text("To", L.font, L.text, true);
            paths_field("cp_to", "To", (char *const *)a->target, a->n_targets, copy_ask_no_target, 120);
            bare_row(.gap = 8, .align = BARE_CENTER) {
                if (ui_button(BARE_ID("cp_add_to"), IC_FOLDER, a->n_targets ? "Add another target" : "Choose a folder", a->n_targets < COPY_TARGETS, false).clicked) {
                    static wchar_t dir[ADDR_MAX];
                    char last[2048];
                    dir[0] = 0;
                    if (db_get_text("copies.target", last, sizeof last)) w_from_u8(dir, ADDR_MAX, last, -1);
                    static wchar_t got[ADDR_MAX];
                    if (shell_pick_folder(dir[0] ? dir : NULL, got, ADDR_MAX)) { char *s = u8(got); if (s) copy_ask_target(a, s); free(s); }
                }
                if (a->n_targets > 1) label("The source is read once for all of them.");
            }
            if (a->n_targets == 1 && a->n_sources == 1 && a->mode != COPY_CARD) {      /* the engine keeps the name of the source in the target */
                const char *name = path_name(a->source[0]), *to = a->target[0];
                size_t n = strlen(name), m = strlen(to);
                char line[900];
                bool sep = m && (to[m - 1] == '/' || to[m - 1] == 0x5C);
                if (n && name != a->source[0] && name[n - 1] != 0x5C && name[n - 1] != '/') {
                    snprintf(line, sizeof line, "The copy goes to %s%s%s.", to, sep ? "" : strchr(to, 0x5C) ? "\\" : "/", name);
                    label(line);
                }
            }
        }
        if (a->mode == COPY_CARD) small_field("cp_folders", "Folder for each date", a->folders, sizeof a->folders, "{yyyy}-{mm}-{dd}", 0);
        bare_column(.width = BARE_GROW, .gap = 6) {
            text("Check", L.font, L.text, true);
            int on = a->mode == COPY_MOVE ? COPY_READ_BACK : (int)a->check, m = dk_chips("cp_check", "Check", w, COPY_CHECKS, check_chip, on);
            if (m >= 0) a->check = (CopyCheck)m;
            note(check_note[a->mode == COPY_MOVE ? COPY_READ_BACK : a->check]);
        }
        bare_column(.width = BARE_GROW, .gap = 6) {
            text("Files with the same name", L.font, L.text, true);
            if (a->mode == COPY_MIRROR || a->mode == COPY_CHANGES) label("A file with another size or date replaces the one in the target.");
            else {
                int m = dk_chips("cp_clash", "Files with the same name", w, CLASHES, clash_chip, (int)copy_ask_clash(a));
                if (m >= 0) { a->clash = (CopyClash)m; a->clash_chosen = true; }
            }
        }
        if (ui_button(BARE_ID("cp_more"), S.more ? IC_CHEVRON_U : IC_CHEVRON_D, S.more ? "Fewer options" : "More options", true, false).clicked) S.more = !S.more;
        if (S.more) {
            bool card = a->mode == COPY_CARD;
            bare_column(.width = BARE_GROW, .gap = 2) {
                bool sums = a->check != COPY_NONE || a->mode == COPY_MOVE;
                if (sums) dk_check(BARE_ID("cp_sums"), "Save a file with all hashes next to the copy", &a->hash_file);
                if (a->mode != COPY_MOVE) dk_check(BARE_ID("cp_fill"), "Keep damaged files, with zeros in the parts that can't be read", &a->fill);
                if (!card) dk_check(BARE_ID("cp_rights"), "Copy the owner and the permissions too", &a->rights);
                dk_check(BARE_ID("cp_eject"), "Eject the target drive when the copy finishes", &a->eject);
            }
            bare_column(.width = BARE_GROW, .gap = 6) {
                label("Hash");
                int m = dk_chips("cp_hash", "Hash", w, HASHES, hash_chip, (int)a->hash);
                if (m >= 0) a->hash = (CopyHash)m;
            }
            bare_row(.width = BARE_GROW, .gap = 10) {
                small_field("cp_only", "Only these files", a->only, sizeof a->only, "*.jpg; *.mp4", 0);
                small_field("cp_leave", "Leave out", a->leave, sizeof a->leave, "*.tmp; cache/", 0);
            }
            bare_row(.width = BARE_GROW, .gap = 10) {
                small_field("cp_least", "Smallest size", a->least, sizeof a->least, "10 KB", 0);
                small_field("cp_largest", "Largest size", a->most, sizeof a->most, "4 GB", 0);
                small_field("cp_limit", "Speed limit per second", a->limit, sizeof a->limit, "No limit", 0);
            }
            bare_row(.width = BARE_GROW, .gap = 10) {
                small_field("cp_after", "Changed on or after", a->after, sizeof a->after, "2026-01-01", 0);
                small_field("cp_before", "Changed on or before", a->before, sizeof a->before, "2026-12-31", 0);
            }
        }
    }
}

static void filter_chips(bool plan) {
    static const char *const t[SHOWS] = { "All files", "Failed", "Same name", "Already there", "To remove" };
    bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Files" }) for (int i = 0; i < SHOWS; i++) {
        if (plan && i == SHOW_FAILED ? !S.plan.errors : plan && i == SHOW_CLASH ? !S.plan.clashes : plan && i == SHOW_SAME ? !S.plan.same : plan && i == SHOW_DELETE ? !S.plan.deletes && !S.plan.delete_folders : !plan && i > SHOW_FAILED) continue;
        if (chip(BARE_IDI("cp_show", (uint32_t)i), t[i], t[i], (int)S.items.show == i, true, 0) && (int)S.items.show != i) items_show(plan ? S.plan.job : S.job, (Show)i);
    }
}

static void plan_view(float most) {
    char t[700], z[40], n[40];
    if (S.read) {
        uint64_t f = S.i.files;
        disk_number_text(n, sizeof n, f);
        if (f) snprintf(t, sizeof t, "Looking at the files" DOT "%s", n); else snprintf(t, sizeof t, "Looking at the files" ELL);
        bare_row(.width = BARE_GROW, .height = 90, .gap = 10, .align = BARE_CENTER) { ui_icon(IC_REFRESH, 15, L.accent); text(t, L.font, L.text, false); }
        bare_wake_in(0.2f);
        return;
    }
    if (S.planned) {
        copy_plan_text(&S.plan, S.a.mode, t, sizeof t);
        para(t, L.text);
        bare_column(.width = BARE_GROW, .gap = 4) for (int i = 0; i < S.plan.n_targets; i++) {
            fmt_size(z, sizeof z, S.plan.target[i].needs);
            fmt_size(n, sizeof n, S.plan.target[i].space);
            snprintf(t, sizeof t, "%s needed, %s free", z, n);
            bare_row(.width = BARE_GROW, .gap = 9, .align = BARE_CENTER) {
                ui_icon(IC_DRIVE, 13, L.muted);
                bare_row(.width = BARE_GROW, .clip = true) text(S.plan.target[i].path, L.font, L.text, false);
                text(t, 12, L.muted, false);
            }
        }
        int64_t rate = db_get_int("copies.rate", 0);
        if (rate > 0 && S.plan.bytes > (uint64_t)rate * 20) {
            uint64_t work = S.plan.bytes * (S.a.mode == COPY_MOVE || S.a.check == COPY_READ_BACK ? 2 : 1);
            uint64_t min = (work / (uint64_t)rate + 59) / 60;
            if (min < 90) snprintf(t, sizeof t, "This takes about %" PRIu64 " min at the speed of the last copy.", min);
            else snprintf(t, sizeof t, "This takes about %" PRIu64 " h at the speed of the last copy.", (min + 30) / 60);
            label(t);
        }
    }
    if (S.n_bad) {
        float h = (float)S.n_bad * 24;
        bare_column(.id = BARE_ID("cp_bad"), .width = BARE_GROW, .height = h < most * 0.3f ? BARE_FIT : most * 0.3f, .scroll = BARE_SCROLL_Y, .gap = 5) for (int i = 0; i < S.n_bad; i++)
            bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_WARN, 13, S.bad[i].error ? L.danger : L.warn); bare_row(.width = BARE_GROW) para(S.bad[i].text, S.bad[i].error ? L.danger : L.text); }
    }
    if (S.planned) { filter_chips(true); items_list(most * (S.n_bad ? 0.42f : 0.6f)); }
}

static const char *start_word(void) {
    switch (S.a.mode) {
    case COPY_MOVE: return "Start move";
    case COPY_MIRROR: return S.plan.deletes || S.plan.delete_folders ? "Start mirror" : "Start copy";
    default: return "Start copy";
    }
}

static bool save_place(char *out, size_t cap, const char *name, const char *ext) {   /* a free name in a folder that the user chooses */
    static wchar_t dir[ADDR_MAX], file[ADDR_MAX];
    char leaf[260];
    if (!shell_pick_folder(NULL, dir, ADDR_MAX)) return false;
    for (int i = 1; i < 100; i++) {
        wchar_t w[300];
        if (i == 1) snprintf(leaf, sizeof leaf, "%.150s%s", name, ext); else snprintf(leaf, sizeof leaf, "%.150s (%d)%s", name, i, ext);
        for (char *c = leaf; *c; c++) if (strchr("/:*?\"<>|", *c) || *c == 0x5C || (uint8_t)*c < 32) *c = '_';
        w_from_u8(w, countof(w), leaf, -1);
        if (path_join(file, ADDR_MAX, dir, w) && plat_attrs(file) == PLAT_ATTR_INVALID) { u8_from_w(out, (int)cap, file, -1); return true; }
    }
    return false;
}
static void report_save(const char *id, const char *title, bool html) {
    char file[4096], name[260], more[8400];
    snprintf(name, sizeof name, "Copy of %.200s", title);
    if (C.small || !save_place(file, sizeof file, name, html ? ".html" : ".csv")) return;
    char *q = quote(file);
    if (q && strlen(q) < 8000) {
        snprintf(more, sizeof more, "{\"job\":\"%s\",\"format\":\"%s\",\"file\":%s}", id, html ? "html" : "csv", q);
        C.small = ask("copy_report", more);
        C.gone[0] = 0;
    }
    free(q);
}

/* ---- hash files -------------------------------------------------------------------------------------------------------------- */

static void hash_start(bool make, const char *folder, const char *file) {
    char *a = folder ? quote(folder) : NULL, *b = quote(file);
    size_t n = (a ? strlen(a) : 0) + (b ? strlen(b) : 0) + 100;
    char *s = malloc(n);
    sheet_close();
    S.kind = K_HASH;
    S.make = make;
    snprintf(S.title, sizeof S.title, "%.190s", make && folder ? folder : file);
    if (s && b) {
        if (make) snprintf(s, n, "{\"folder\":%s,\"file\":%s,\"algorithm\":\"%s\"}", a ? a : "\"\"", b, copy_hash_word[db_get_int("copies.hash", 0) & 3]);
        else if (a) snprintf(s, n, "{\"file\":%s,\"folder\":%s}", b, a);
        else snprintf(s, n, "{\"file\":%s}", b);
        S.read = ask(make ? "hash_make" : "hash_check", s);
    }
    if (!S.read) snprintf(S.error, sizeof S.error, "Couldn't start. Try again.");
    free(a);
    free(b);
    free(s);
}
/* A folder gets a hash file next to its files, or the user picks a hash file that then gets its check. */
bool ui_copy_hashes(bool make, const wchar_t *path) {
    static wchar_t dir[ADDR_MAX], file[ADDR_MAX];
    if (make) {
        if (path) { if (wcslen(path) >= ADDR_MAX) return false; wcscpy(dir, path); }
        else if (!shell_pick_folder(NULL, dir, ADDR_MAX)) return true;
        wchar_t name[80], ext[16];
        w_from_u8(ext, countof(ext), copy_hash_word[db_get_int("copies.hash", 0) & 3], -1);
        for (int i = 1; i < 100; i++) {
            if (i == 1) swprintf(name, countof(name), L"Hashes.%ls", ext); else swprintf(name, countof(name), L"Hashes (%d).%ls", i, ext);
            if (path_join(file, ADDR_MAX, dir, name) && plat_attrs(file) == PLAT_ATTR_INVALID) break;
            file[0] = 0;
        }
        char *a = u8(dir), *b = file[0] ? u8(file) : NULL;
        if (a && b) hash_start(true, a, b);
        free(a);
        free(b);
        return true;
    }
    wchar_t **v = NULL;
    int n = path ? 0 : shell_pick_files(NULL, L"Choose a hash file", &v);
    char *s = path ? u8(path) : n > 0 ? u8(v[0]) : NULL;
    if (s) hash_start(false, NULL, s);
    free(s);
    for (int i = 0; i < n; i++) free(v[i]);
    free(v);
    return true;
}
static void hash_step(void) {
    static const char *const word[] = { "different", "missing", "failed", "new" };
    static const char *const say[] = { "Different", "Missing", "Can't be read", "Not in the hash file" };
    disk_read_info(S.read, &S.i);
    for (JsonNode *o; (o = disk_read_row(S.read)) != NULL; json_free(o)) {
        const char *p = json_get_str(o, "path"), *s = json_get_str(o, "state");
        int k = 2;
        for (int i = 0; s && i < 4; i++) if (!strcmp(s, word[i])) k = i;
        if (!p || S.doc.n > 5000) continue;
        if (!S.doc.n) doc_cols(&S.doc, 2, "State", "File");
        doc_row(&S.doc, k == 3 ? DOC_PLAIN : DOC_BAD, 2, say[k], p);
        dk_doc_forget();
    }
    if (S.i.state < DISK_READ_DONE) return;
    if (S.i.state == DISK_READ_DONE) {
        const JsonNode *o = disk_read_result(S.read);
        char n[32], f[32], t[300];
        DiskDoc d = { 0 };
        disk_number_text(n, sizeof n, (uint64_t)json_get_num(o, S.make ? "files" : "same", 0));
        uint64_t bad = S.make ? (uint64_t)json_get_num(o, "failed", 0) : (uint64_t)(json_get_num(o, "different", 0) + json_get_num(o, "missing", 0) + json_get_num(o, "failed", 0));
        disk_number_text(f, sizeof f, bad);
        if (S.make) snprintf(t, sizeof t, bad ? "The hash file has %s files. %s couldn't be read." : "The hash file has %s files.", n, f);
        else if (bad) snprintf(t, sizeof t, "%s files are the same. %s aren't.", n, f);
        else snprintf(t, sizeof t, "All %s files are the same as before.", n);
        doc_note(&d, bad ? DOC_BAD : DOC_GOOD, "%s", t);
        doc_add(&d, &S.doc);
        doc_clear(&S.doc);
        S.doc = d;
        dk_doc_forget();
    } else if (S.i.state == DISK_READ_FAILED) snprintf(S.error, sizeof S.error, "%s", fail_text(&S.i));
    else snprintf(S.error, sizeof S.error, "Stopped.");
    disk_read_free(S.read);
    S.read = NULL;
}

static void bar(const DiskReadInfo *i, const char *name) {
    float part = i->total ? (float)((double)i->done / (double)i->total) : 0;
    char pct[16];
    if (part > 1) part = 1;
    snprintf(pct, sizeof pct, "%d%%", (int)(part * 100));
    bare_row(.width = BARE_GROW, .height = 4, .radius = 2, .color = L.hairline, .a11y = { .role = BARE_ROLE_PROGRESS, .label = name, .value = pct, .now = part * 100, .max = 100 }) {
        float w = bare_this().rect.w;
        bare_box(.width = w * part, .height = 4, .radius = 2, .color = L.accent, .animate = L.fast);
    }
}

void dk_copy_sheet(bool esc) {
    if (esc) {
        if (S.kind == K_PLAN) { disk_read_free(S.read); S.read = NULL; plan_drop(true); S.error[0] = 0; S.kind = K_FORM; return; }
        sheet_close();
        return;
    }
    char title[300];
    bool close = false;
    float most = app.win.y - 230, w = app.win.x < 784 ? app.win.x - 24 : 760;
    if (most < 180) most = 180;
    if (most > 620) most = 620;
    if (S.kind == K_FORM) snprintf(title, sizeof title, "New copy");
    else if (S.kind == K_PLAN) snprintf(title, sizeof title, "Before the copy starts");
    else if (S.kind == K_FILES) snprintf(title, sizeof title, "Files of %s", S.title);
    else snprintf(title, sizeof title, S.make ? "Make a hash file" : "Check with a hash file");
    if (!bare_key_down(BARE_KEY_ENTER)) S.up = true;
    bool enter = S.up && !bare_focused() && bare_key_pressed(BARE_KEY_ENTER);
    SHEET("cp_sheet", title, 760.0f) {
        bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) {
            ui_icon(IC_COPY, 18, L.accent);
            bare_row(.width = BARE_GROW, .clip = true) text(title, 17, L.text, true);
        }
        if (S.kind == K_FORM) form(w - 60, most);
        else if (S.kind == K_PLAN) plan_view(most);
        else if (S.kind == K_FILES) { filter_chips(false); items_list(most * 0.8f); }
        else {
            if (S.read) {
                char t[700], a[32], b[32];
                fmt_size(a, sizeof a, S.i.done);
                fmt_size(b, sizeof b, S.i.total);
                snprintf(t, sizeof t, "%s of %s", a, b);
                bar(&S.i, title);
                bare_row(.width = BARE_GROW, .gap = 12) { text(t, 12, L.muted, false); bare_row(.width = BARE_GROW, .clip = true) text(S.i.file, 12, L.muted, false); }
                bare_wake_in(0.2f);
            }
            if (S.doc.n) bare_column(.id = BARE_ID("cp_doc"), .width = BARE_GROW, .height = (float)S.doc.n * LINE_H + 30 < most * 0.8f ? BARE_FIT : most * 0.8f, .scroll = BARE_SCROLL_Y) {
                BareState s = bare_this();
                dk_doc(&S.doc, "cp_row", s.rect.w - 12, s.scroll.y, s.rect.h > 0 ? s.rect.h : most);
            }
        }
        if (S.error[0]) bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_WARN, 14, L.danger); bare_row(.width = BARE_GROW) para(S.error, L.danger); }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            if (S.kind == K_FILES) {
                if (ui_button(BARE_ID("cp_html"), 0xE74E, "Save report" ELL, !C.small, false).clicked) report_save(S.job, S.title, true);
                if (ui_button(BARE_ID("cp_csv"), 0, "Save CSV" ELL, !C.small, false).clicked) report_save(S.job, S.title, false);
            }
            bare_box(.width = BARE_GROW);
            if (S.kind == K_FORM) {
                if (ui_button(BARE_ID("cp_cancel"), 0, "Cancel", true, false).clicked) close = true;
                if (ui_button(BARE_ID("cp_next"), 0, "Continue", true, true).clicked || enter) plan_start();
            } else if (S.kind == K_PLAN) {
                if (ui_button(BARE_ID("cp_back"), 0, S.read ? "Stop" : "Back", true, false).clicked) { disk_read_free(S.read); S.read = NULL; plan_drop(true); S.error[0] = 0; S.kind = K_FORM; }
                else if (S.planned && (S.plan.files || S.plan.deletes || S.plan.delete_folders || S.plan.folders)) { if (ui_button(BARE_ID("cp_start"), 0, start_word(), true, true).clicked || enter) run_plan(); }
                else if (!S.read && ui_button(BARE_ID("cp_done"), 0, "Close", true, true).clicked) close = true;
            } else if (S.read) { if (ui_button(BARE_ID("cp_stop"), 0, "Stop", true, false).clicked) disk_read_stop(S.read); }
            else if (ui_button(BARE_ID("cp_close"), 0, "Close", true, true).clicked || enter) close = true;
        }
    }
    if (close) sheet_close();
}

/* ---- the page ------------------------------------------------------------------------------------------------------------------ */

static void run_text(const Run *r, char *out, size_t cap) {
    char a[32], b[32], v[32], left[60];
    const DiskReadInfo *i = &r->i;
    if (r->shadow && !r->read) { snprintf(out, cap, "Making a snapshot of the drive" ELL); return; }
    if (i->state == DISK_READ_ASKING) { snprintf(out, cap, "Starting" ELL); return; }
    if (!strcmp(i->phase, "waiting")) { snprintf(out, cap, "Waiting for another copy on the same disk"); return; }
    fmt_size(a, sizeof a, i->done);
    fmt_size(b, sizeof b, i->total);
    snprintf(out, cap, "%s" DOT "%s of %s", r->paused ? "Paused" : !strcmp(i->phase, "check") ? "Checking" : r->mode == COPY_MOVE ? "Moving" : "Copying", a, b);
    if (r->paused) return;
    if (i->rate) { fmt_size(v, sizeof v, i->rate); snprintf(left, sizeof left, "%s/s", v); dk_join(out, cap, left); }
    copy_left_text(i->left_ms, left, sizeof left);
    if (left[0]) dk_join(out, cap, left);
}

static void run_buttons(Run *r, int k) {
    bool waits = !strcmp(r->i.phase, "waiting");
    if (waits && r->read) { if (ui_button(BARE_IDI("cp_first", (uint32_t)k), 0, "Start next", true, false).clicked) { disk_read_say(r->read, "first", 0); app_toast("%s is next.", r->title); } }
    else if (r->read && ui_button(BARE_IDI("cp_pause", (uint32_t)k), r->paused ? IC_PLAY : 0xE769, r->paused ? "Continue" : "Pause", true, false).clicked) {
        r->paused = !r->paused;
        disk_read_say(r->read, r->paused ? "pause" : "resume", 0);
    }
    if (ui_button(BARE_IDI("cp_halt", (uint32_t)k), 0, "Stop", true, false).clicked) { r->stopped = true; disk_read_stop(r->read ? r->read : r->shadow); }
}

#define CARD(idv, lbl) bare_column(.id = (idv), .width = BARE_GROW, .padding = 14, .gap = 8, .radius = L.liquid ? 16.0f : 6.0f, .color = L.field, .border = 1, \
    .border_color = app.high_contrast ? L.edge : BARE_CLEAR, .a11y = { .role = BARE_ROLE_GROUP, .label = (lbl) })

static uint32_t mode_glyph(CopyMode m) { return m == COPY_MOVE ? IC_CUT : m == COPY_MIRROR || m == COPY_CHANGES ? IC_REFRESH : m == COPY_CARD ? IC_CAMERA : IC_COPY; }

static void line_of(const char *from, int more, const char *to) {
    char t[1200];
    if (more > 0) snprintf(t, sizeof t, "%.500s and %d more \xE2\x86\x92 %.500s", from, more, to); else snprintf(t, sizeof t, "%.500s \xE2\x86\x92 %.500s", from, to);
    bare_row(.width = BARE_GROW, .clip = true) text(t, 12, L.muted, false);
}

static void job_card(CopyJob *j, int k) {
    Run *r = run_of(j->id);
    char t[500], when[60];
    CARD(BARE_IDI("cp_card", (uint32_t)k), j->title) {
        bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) {
            ui_icon(mode_glyph(j->mode), 15, L.accent);
            bare_row(.width = BARE_GROW, .clip = true) text(j->title, L.font + 0.5f, L.text, true);
            int64_t ms = j->ended ? j->ended : j->made;
            if (!r && ms > 0) { fmt_time(when, sizeof when, (uint64_t)ms * 10000 + 116444736000000000ull); text(when, 12, L.muted, false); }
        }
        line_of(j->source[0], j->sources - 1, j->to);
        if (r) {
            run_text(r, t, sizeof t);
            bar(&r->i, j->title);
            bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
                bare_column(.width = BARE_GROW, .gap = 2, .clip = true) { text(t, 12.5f, L.text, false); if (r->i.file[0] && !r->paused) text(r->i.file, 12, L.muted, false); }
                run_buttons(r, k);
            }
        } else {
            copy_job_text(j, t, sizeof t);
            bool open = j->state == CJ_INTERRUPTED || j->state == CJ_STOPPED;
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                if (j->failed || open) ui_icon(IC_WARN, 13, j->failed ? L.danger : L.warn);
                bare_row(.width = BARE_GROW, .clip = true) text(t, 12.5f, j->failed ? L.danger : L.text, false);
                bool go = false, retry = false, shadow = false;
                if (open) go = ui_button(BARE_IDI("cp_go", (uint32_t)k), 0, "Continue", true, true).clicked;
                else if (j->failed) {
                    go = retry = ui_button(BARE_IDI("cp_again", (uint32_t)k), IC_REFRESH, "Try failed files", true, true).clicked;
#ifdef _WIN32
                    BareState s = j->in_use ? ui_button(BARE_IDI("cp_shadow", (uint32_t)k), IC_SHIELD, "Files in use", true, false) : (BareState){ 0 };
                    if (j->in_use) ui_arc_tip(BARE_IDI("cp_shadow", (uint32_t)k), s, "Copies files that programs use, from a snapshot of the drive. Windows asks for administrator rights.");
                    if (s.clicked) go = retry = shadow = true;
#endif
                } else if (ui_button(BARE_IDI("cp_repeat", (uint32_t)k), IC_REFRESH, "Copy again" ELL, true, false).clicked) {
                    form_open(j->mode);
                    copy_ask_free(&S.a);
                    S.a = j->ask;       /* the choices only: it has no lists */
                    for (int i = 0; i < j->sources; i++) copy_ask_source(&S.a, j->source[i]);
                    for (int i = 0; i < j->targets; i++) copy_ask_target(&S.a, j->target[i]);
                    /* a filter must not hide behind "More options" */
                    S.more = S.a.only[0] || S.a.leave[0] || S.a.least[0] || S.a.most[0] || S.a.after[0] || S.a.before[0] || S.a.fill || S.a.rights || S.a.hash_file;
                }
                if (go) { run_start(j->id, j->title, j->mode, j->mode == COPY_MOVE ? COPY_READ_BACK : j->ask.check, 0, j->eject, retry, shadow, j->source, j->sources, j->target, j->targets); app_wake(); }
                if (ui_button(BARE_IDI("cp_files", (uint32_t)k), 0, "Files", true, false).clicked) {
                    sheet_close();
                    S.kind = K_FILES;
                    snprintf(S.job, sizeof S.job, "%s", j->id);
                    snprintf(S.title, sizeof S.title, "%s", j->title);
                    items_show(S.job, j->failed ? SHOW_FAILED : SHOW_ALL);
                }
                if (ui_icon_button(BARE_IDI("cp_gone", (uint32_t)k), IC_CLOSE, !C.small, "Remove from this list").clicked) small_job("copy_forget", j->id);
            }
        }
    }
}

void dk_copy_page(float w) {
    float side = L.liquid ? 14.0f : 12.0f;
    if (!C.read && !C.list) list_read();
    bare_column(.id = BARE_ID("cp_page"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 6, side, 14, side }, .gap = 10) {
        static const struct { uint32_t glyph; const char *name; int cmd; } b[] = {
            { IC_COPY, "New copy", UC_DISKS_COPY }, { IC_CAMERA, "Camera card", UC_DISKS_CARD }, { IC_CHECK, "Check with a hash file", UC_DISKS_VERIFY }, { IC_DOC, "Make a hash file", UC_DISKS_HASHES } };
        for (int i = 0; i < countof(b);) bare_row(.width = BARE_GROW, .gap = 8) for (float x = 0; i < countof(b); i++) {
            float bw = bare_text_width(b[i].name, &(BareTextStyle){ .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD }) + 62;
            if (x > 0 && x + bw > w - 2 * side) break;
            x += bw + 8;
            if (ui_button(BARE_IDI("cp_new", (uint32_t)i), b[i].glyph, b[i].name, true, !i).clicked) { int cmd = b[i].cmd; i = countof(b); ui_cmd(cmd, active_tab()); }
        }
        if (C.no_program) para("The program that copies files isn't here. Install Conqueror again.", L.danger);
        else if (C.read && !C.jobs.n) {
            bare_column(.width = BARE_GROW, .pad = { 54, 20, 0, 20 }, .gap = 8, .align = BARE_CENTER) {
                ui_icon(IC_COPY, 34, L.faint);
                text("No copies yet.", 15, L.text, true);
                text("Conqueror can check each file after it copies it, and continue after a restart.", L.font, L.muted, false);
            }
        }
        for (int i = 0; i < C.jobs.n; i++) job_card(&C.jobs.v[i], i);
    }
}

/* ---- the transfer panel ---------------------------------------------------------------------------------------------------------- */

bool ui_copies_panel_wanted(void) {
    if (ui_disks_shown() && dk_page_now() == DK_COPY) return false;      /* the page shows them */
    for (int i = 0; i < C.n; i++) if (bare_time() - C.run[i].started > 0.5) return true;
    return false;
}
int ui_copies_panel_cards(void) { return !ui_copies_panel_wanted() ? 0 : C.n < 3 ? C.n : 3; }
void ui_copies_panel(void) {
    if (!ui_copies_panel_wanted()) return;
    for (int i = 0; i < C.n && i < 3; i++) {
        Run *r = &C.run[i];
        char t[500], name[260];
        snprintf(name, sizeof name, r->mode == COPY_MOVE ? "Moving %s" : "Copying %s", r->title);
        run_text(r, t, sizeof t);
        bare_column(.id = BARE_IDI("copy_card", (uint32_t)i), .width = 380, .padding = 16, .gap = 9, .radius = L.liquid ? 20.0f : 8.0f, .a11y = { .role = BARE_ROLE_GROUP, .label = name },
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            text(name, L.font, L.text, true);
            text(t, 12.5f, L.muted, false);
            bar(&r->i, name);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) run_buttons(r, 1000 + i);
        }
    }
}

/* ---- each frame --------------------------------------------------------------------------------------------------------------------- */

void ui_copies_frame(void) {
    static bool started;
    if (!started) {
        started = true;
        if (db_get_bool("copies.open", false) || dk_sample()) { db_set_bool("copies.open", false); C.again = true; }     /* a copy did not finish */
    }
    bool first = !C.read;
    for (int i = C.n - 1; i >= 0; i--) {
        Run *r = &C.run[i];
        if (r->shadow) { shadow_step(r); if (i >= C.n || r != &C.run[i]) continue; }
        if (!r->read) continue;
        while (true) { JsonNode *o = disk_read_row(r->read); if (!o) break; json_free(o); }     /* the list of the files has the failures */
        disk_read_info(r->read, &r->i);
        if (r->i.state >= DISK_READ_DONE) run_end(r);
    }
    bin_step();
    if (C.small) {
        DiskReadInfo i;
        disk_read_info(C.small, &i);
        if (i.state >= DISK_READ_DONE) {
            const char *f = i.state == DISK_READ_DONE ? json_get_str(disk_read_result(C.small), "file") : NULL;
            if (f) app_toast("Saved the report");
            else if (i.state == DISK_READ_FAILED) app_toast("%s", fail_text(&i));
            disk_read_free(C.small);
            C.small = NULL;
            C.gone[0] = 0;
            C.again = true;
        }
    }
    if (C.deleted) {
        DiskReadInfo i;
        disk_read_info(C.deleted, &i);
        if (i.state >= DISK_READ_DONE) { disk_read_free(C.deleted); C.deleted = NULL; C.again = true; }
    }
    if (C.again && !C.list) list_read();
    if (C.list) {
        DiskReadInfo i;
        disk_read_info(C.list, &i);
        if (i.state >= DISK_READ_DONE) {
            CopyJobs l = { 0 };
            for (JsonNode *o; (o = disk_read_row(C.list)) != NULL; json_free(o)) copy_job_row(&l, o);
            C.no_program = i.state == DISK_READ_FAILED && !strcmp(i.code, "engine") && !disks_can_read(false);
            copy_jobs_free(&C.jobs);
            for (int k = 0; k < l.n;) {   /* a plan that nobody started is no copy */
                if (l.v[k].state != CJ_PLANNED || run_of(l.v[k].id)) { k++; continue; }
                copy_job_drop(&l, k);
            }
            C.jobs = l;
            C.read = true;
            disk_read_free(C.list);
            C.list = NULL;
            for (int k = 0; first && k < l.n && !dk_sample(); k++) if (l.v[k].state == CJ_INTERRUPTED) {
                app_toast("The copy of %s didn't finish.", l.v[k].title);
                app.toast_cmd = UC_DISKS_COPIES;
                app.toast_cmd_label = "Show";
                break;
            }
        }
    }
    if (S.kind == K_PLAN && S.read) plan_step();
    if (S.kind == K_HASH && S.read) hash_step();
    items_step();
    if (C.n) bare_wake_in(0.25f);
}

void ui_copies_quit(void) {
    sheet_close();
    while (C.n) run_free(&C.run[0]);
    if (C.jobs.n) copy_jobs_free(&C.jobs);
    disk_read_free(C.list);
    disk_read_free(C.small);
    disk_read_free(C.deleted);
    C.list = C.small = C.deleted = NULL;
    bin_free();
}
