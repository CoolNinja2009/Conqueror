/* ui_disks_list.c: the list of planned changes of a disk (docs/plans/m24-disk-suite.md, features 131 and 132): the sheet, the state of the
 * disk after each change, and the run of all changes, one after another. The model is disks_queue.c.
 *
 * The list is for one disk. While it has changes, the page Disks shows this disk as it is after the last one (ui_disks.c), so a change
 * can use what an earlier one makes. The run reads the disks before each change, compares the real disk with the planned one, asks the
 * engine for a plan, and starts it only when all of its checks pass. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disks_queue.h"
#include "ui_commands.h"
#include "ui_disks_sample.h"
#include "ui_seeds.h"
#include "util.h"
#include "plat/plat_ui.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

typedef enum RunStep { RUN_NO = 0, RUN_READ, RUN_PLAN, RUN_WORK, RUN_END } RunStep;

static struct {
    DiskQueue q;
    bool open, ask, hidden;
    int sel;                   /* the change whose state shows */
    char word[160], error[300], end[600];
    char warn[6][400]; int n_warn;     /* what the checks of the run said without a stop: the end shows it */
    double at;
    bool up, focus;
    /* the run */
    RunStep run;
    int done, all;             /* the first change of q is always the next one */
    uint32_t serial;           /* the list of disks of this number or higher is new enough */
    DisksJob *job;
    DiskJobView v;
    uint32_t rev;
    int64_t log;
    bool good, stop, quit, table;
    wchar_t **root;            /* the drives of the disk, for the seeds. The first `erased` ones lose their files */
    int n_root, erased;
    DiskInfo *fake;            /* captures: the disk after the changes that are done */
} P;

/* ---- the job of one change ---------------------------------------------------------------------------------------- */

static bool j_plan(const DiskRequest *r) {
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) { disks_sample_plan(r, bare_time()); return true; }
#endif
    if (!P.job) P.job = disks_job_new(app_wake);
    return P.job && disks_job_plan(P.job, r, plat_ui_owner());
}
static bool j_apply(void) {
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) { disks_sample_apply(bare_time()); return true; }
#endif
    return P.job && disks_job_apply(P.job);
}
static void j_stop(void) {
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) { disks_sample_stop(bare_time()); return; }
#endif
    if (P.job) disks_job_stop(P.job);
}
static uint32_t j_revision(void) {
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) { bare_wake_in(0.1f); return disks_sample_revision(bare_time()); }
#endif
    return P.job ? disks_job_revision(P.job) : 0;
}
static void j_view(void) {
    disk_view_free(&P.v);
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) { disks_sample_view(&P.v, bare_time()); return; }
#endif
    if (P.job) disks_job_view(P.job, &P.v);
}

/* ---- the list ------------------------------------------------------------------------------------------------------- */

const DiskQueue *dk_planned(void) { return &P.q; }
bool dk_planned_open(void) { return P.open && (!P.hidden || P.ask); }
bool dk_planned_runs(void) { return P.run != RUN_NO && P.run != RUN_END; }
bool dk_planned_writes(void) { return P.run == RUN_PLAN || P.run == RUN_WORK; }

static void show(void) {
    P.open = true;
    P.hidden = false;
    P.at = bare_time();
    P.up = false;
    P.focus = true;
    P.word[0] = P.error[0] = 0;
    if (P.sel < 0 || P.sel >= P.q.n) P.sel = P.q.n - 1;
}

bool dk_planned_show(void) {
    if (dk_planned_runs()) { P.hidden = false; P.open = true; return true; }
    if (!P.q.n) { app_toast("No changes are planned. Choose \"Add to list\" in the sheet of a change."); return false; }
    show();
    return true;
}

bool dk_planned_add(const DiskRequest *r) {
    if (dk_planned_runs() || !disk_queue_add(&P.q, r)) return false;
    P.sel = P.q.n - 1;
    dk_planned_changed();
    bare_announce("Added to the list. Nothing changed yet.", false);      /* the strip of the view shows it */
    return true;
}

/* The view read the disks: a disk that changed outside of the list makes the list wrong. */
void dk_planned_check(const DiskList *l) {
    if (!P.q.n || dk_planned_runs()) return;
    for (int i = 0; l && i < l->count; i++) {
        char name[160];
        if (!disk_queue_is(&P.q, &l->disks[i]) || disk_queue_fits(&P.q, 0, &l->disks[i])) continue;
        disk_title(&l->disks[i], name, sizeof name);
        disk_queue_clear(&P.q);
        P.open = false;
        app_toast("%s changed, so its planned changes are gone.", name);
        return;
    }
}

static void clear(void) {
    disk_queue_clear(&P.q);
    P.open = false;
    dk_planned_changed();
}

static void edit(int i, int to) {      /* to -1: remove */
    int bad = i;
    char s[400];
    P.error[0] = P.word[0] = 0;
    if (to < 0 ? disk_queue_remove(&P.q, i, &bad) : disk_queue_move(&P.q, i, to, &bad)) {
        P.sel = to >= 0 ? to : P.sel >= P.q.n ? P.q.n - 1 : P.sel;
        if (!P.q.n) P.open = false;
        dk_planned_changed();
        return;
    }
    disk_planned_text(&P.q.v[bad], s, sizeof s);
    snprintf(P.error, sizeof P.error, to < 0 ? "Remove \"%.200s\" first. It needs this change." : "\"%.200s\" isn't possible in that order.", s);
}

/* ---- the run --------------------------------------------------------------------------------------------------------- */

static void roots_free(void) {
    for (int i = 0; i < P.n_root; i++) free(P.root[i]);
    free(P.root);
    P.root = NULL;
    P.n_root = P.erased = 0;
}
static void roots_find(void) {
    const DiskInfo *d = P.q.v[0].before;
    roots_free();
    P.root = calloc((size_t)d->n_parts + 1, sizeof *P.root);
    for (int pass = 0; P.root && pass < 2; pass++) for (int i = 0; i < d->n_parts; i++) {
        wchar_t w[300];
        bool gone = disk_queue_erases(&P.q, &d->parts[i]);
        if (gone != (pass == 0) || !d->parts[i].mount[0] || !dk_root_of(d->parts[i].mount, w)) continue;
        if ((P.root[P.n_root] = w_dup(w)) != NULL) { P.n_root++; P.erased += gone; }
    }
}

static void read_again(void) {
    P.serial = dk_list_serial() + (dk_reading() ? 2 : 1);      /* a read that is in work can have the disk as it was before the change */
    P.run = RUN_READ;
    dk_refresh();
}

static void finish(bool good, const char *line) {
    if (P.job) disks_job_free(P.job, 0);
    P.job = NULL;
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) disks_sample_end();
#endif
    if (P.log) disks_hist_job_end(P.log, good ? "done" : "failed", line);
    P.log = 0;
    P.good = good;
    P.run = RUN_END;
    P.hidden = P.ask = false;
    P.at = bare_time();
    P.up = false;
    snprintf(P.end, sizeof P.end, "%s", line);
    if (!dk_sample() && P.done && P.erased) ui_seeds_changed((const wchar_t *const *)P.root, P.erased, true);
    roots_free();
    shell_refresh_drives();
    bare_announce(line, false);
    dk_planned_changed();
    dk_refresh();
    if (P.quit) { P.quit = false; ui_vedit_window_close(); return; }       /* the close of the window waited for this */
    if (!ui_disks_shown()) { app_toast("%s", line); P.open = false; P.run = RUN_NO; }
}

/* "2 changes are done. The other 3 stay in the list." */
static void finish_with(const char *why) {
    char line[600], what[240] = "";
    int rest = P.q.n;
    if (rest) disk_planned_text(&P.q.v[0], what, sizeof what);
    size_t n = (size_t)snprintf(line, sizeof line, "The list stopped at \"%.200s\". %s ", what, why);
    if (n < sizeof line) {
        if (!P.done) snprintf(line + n, sizeof line - n, rest == 1 ? "The change stays in the list." : "All changes stay in the list.");
        else if (P.done == 1) snprintf(line + n, sizeof line - n, "1 change is done. The rest stays in the list.");
        else snprintf(line + n, sizeof line - n, "%d changes are done. The rest stays in the list.", P.done);
    }
    finish(false, line);
}

static void run_start(void) {
    char why[260];
    const DiskInfo *d = P.q.v[0].before;
    if (disk_queue_loses(&P.q) && !disk_confirm_ok(d, P.word)) return;
    if (!dk_can_write(d, why, sizeof why)) { snprintf(P.error, sizeof P.error, "%s", why); return; }
    disk_view_free(&P.v);
    memset(&P.v, 0, sizeof P.v);
    P.done = 0;
    P.all = P.q.n;
    P.stop = P.quit = P.table = false;
    P.n_warn = 0;
    roots_find();
    if (!dk_sample() && P.n_root) ui_seeds_let_go((const wchar_t *const *)P.root, P.n_root);
    disk_info_free(P.fake);
    P.fake = disk_info_copy(d);
    P.run = RUN_READ;                  /* before the read: the list does not cover the real disk during the run */
    dk_planned_changed();
    read_again();
}

static const DiskInfo *real_disk(void) {
    const DiskList *l = dk_list();
    if (dk_sample()) return P.fake;
    int found = -1;
    for (int i = 0; l && i < l->count; i++) if (disk_queue_is(&P.q, &l->disks[i])) { if (found >= 0) return NULL; found = i; }
    return found < 0 ? NULL : &l->disks[found];
}

static void step_read(void) {
    if (dk_list_serial() < P.serial) return;
    const DiskInfo *d = real_disk();
    DiskRequest r;
    if (P.v.state == DISK_JOB_DONE) {              /* the change before this read is done */
        disk_view_free(&P.v);
        memset(&P.v, 0, sizeof P.v);
        P.done++;
        if (P.log) disks_hist_job_end(P.log, "done", "");
        P.log = 0;
        if (P.q.n == 1) {
            disk_queue_clear(&P.q);
            char line[120];
            snprintf(line, sizeof line, P.done == 1 ? "The change is done." : "All %d changes are done.", P.done);
            finish(true, line);
            return;
        }
        if (!d || !disk_queue_done(&P.q, 1, d)) {
            disk_queue_clear(&P.q);
            finish(false, "The disk isn't as the list expected after the last change, so the list stopped. The changes before it are done. Look at the disk, then plan the rest again.");
            return;
        }
    }
    if (P.stop) { finish_with("You stopped it."); return; }
    if (!d) { finish_with("Conqueror can't find the disk."); return; }
    if (!disk_queue_bind(&P.q, 0, d, &r)) { finish_with("The disk changed."); return; }
    if (!j_plan(&r)) { finish_with("Conqueror couldn't check the disk."); return; }
    P.run = RUN_PLAN;
    P.rev = j_revision() - 1;
}

static void log_begin(void) {
    char title[400], disk[160];
    if (dk_sample()) return;
    disk_planned_text(&P.q.v[0], title, sizeof title);
    disk_title(P.q.v[0].before, disk, sizeof disk);
    char steps[1800];
    int n = snprintf(steps, sizeof steps, "%s", title);
    if (n >= 0 && n < (int)sizeof steps) dk_table_write(steps + n, sizeof steps - (size_t)n);
    P.log = disks_hist_job_begin(disk, title, steps);
}

static void step_job(void) {
    uint32_t rev = j_revision();
    if (rev == P.rev) return;
    P.rev = rev;
    j_view();
    DiskJobState st = P.v.state;
    if (st == DISK_JOB_FAILED) {
        char why[400];
        snprintf(why, sizeof why, "%s", dk_code_text(P.v.code, P.v.check, P.run == RUN_WORK));
        finish_with(why);
    } else if (P.run == RUN_PLAN && st == DISK_JOB_PLANNED) {
        DiskOp op = P.q.v[0].r.op;
        const char *why = NULL;
        for (int i = 0; i < P.v.n_checks && !why; i++) if (P.v.checks[i].status == DISK_CHECK_FAIL) dk_check_text(&P.v.checks[i], &why);
        if (P.stop) finish_with("You stopped it.");
        else if (!P.v.can_apply) finish_with(why ? why : "A check failed.");
        else if (P.v.loses_data && op != DISK_OP_FORMAT && op != DISK_OP_DELETE && op != DISK_OP_SETUP) finish_with("It would erase files.");
        else {
            if (!P.table) { P.table = true; dk_table_forget(); dk_table_read(P.q.v[0].before); }
            if (dk_table_waits()) { P.rev = rev - 1; return; }      /* the copy of the partition table first */
            P.table = false;
            for (int i = 0; i < P.v.n_checks; i++) if (P.v.checks[i].status == DISK_CHECK_WARN) {
                const char *s;
                bool known = false;
                dk_check_text(&P.v.checks[i], &s);
                for (int k = 0; k < P.n_warn; k++) known = known || !strcmp(P.warn[k], s);
                if (!known && P.n_warn < countof(P.warn)) snprintf(P.warn[P.n_warn++], sizeof P.warn[0], "%s", s);
            }
            log_begin();
            P.run = RUN_WORK;
            if (!j_apply()) finish_with("The disk job didn't start.");
        }
    } else if (P.run == RUN_PLAN && st == DISK_JOB_STOPPED) finish_with("You stopped it.");
    else if (P.run == RUN_WORK && st == DISK_JOB_STOPPED) {
        finish_with(P.v.resumable ? "It stopped at a safe place. Continue it in Disks before you change the disk." : "It stopped before it was complete.");
    } else if (P.run == RUN_WORK && st == DISK_JOB_DONE) {
        if (dk_sample()) { disk_info_free(P.fake); P.fake = disk_info_copy(P.q.v[0].after); }
        read_again();
    }
}

void dk_planned_frame(void) {
    if (P.run == RUN_READ) step_read();
    if (dk_planned_writes()) step_job();
}

void dk_planned_quit(void) {
    if (P.job) disks_job_free(P.job, 30000);      /* a job in work stops at a safe place first */
    P.job = NULL;
    roots_free();
    disk_view_free(&P.v);
    disk_info_free(P.fake);
    disk_queue_clear(&P.q);
    memset(&P, 0, sizeof P);
}

void dk_planned_ask(void) { P.ask = P.open = true; }

/* ---- the sheet ------------------------------------------------------------------------------------------------------- */

static void ask_sheet(void) {
    SHEET("dq_ask", "The planned changes are running", 480) {
        text("The planned changes are running", 17, L.text, true);
        para("Conqueror can finish the change that is in work and close then. The changes after it don't start.", L.text);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_box(.width = BARE_GROW);
            if (ui_button(BARE_ID("dq_ask_stop"), 0, "Close after this change", true, false).clicked) { P.quit = P.stop = true; P.ask = false; }
            if (ui_button(BARE_ID("dq_ask_keep"), 0, "Keep working", true, true).clicked) P.ask = false;
        }
    }
}

static float part_done(void) {
    float f = P.v.total ? (float)((double)P.v.done / (double)P.v.total) : 0;
    return P.run != RUN_WORK || f < 0 ? 0 : f > 1 ? 1 : f;
}

void dk_planned_card(void) {
    char s[400], what[300] = "";
    if (P.q.n) disk_planned_text(&P.q.v[0], what, sizeof what);
    snprintf(s, sizeof s, "Change %d of %d" DOT "%s", P.done + 1, P.all, what);
    if (dk_notice(BARE_ID("dq_strip"), IC_REFRESH, L.accent, s, "Show")) P.hidden = false, P.open = true;
}

static void loss_lines(char *line, size_t cap) {
    const DiskInfo *d = P.q.v[0].before;
    int n = 0, all = 0;
    char names[500] = "", one[300], used[32];
    uint64_t files = 0;
    for (int i = 0; i < d->n_parts; i++) {
        if (!disk_queue_erases(&P.q, &d->parts[i])) continue;
        n++;
        files += d->parts[i].used;
        disk_part_title(&d->parts[i], one, sizeof one);
        size_t k = strlen(names);
        if (k + strlen(one) + 8 < sizeof names) snprintf(names + k, sizeof names - k, "%s%s", k ? ", " : "", one);
        else all++;
    }
    size_t k = strlen(names);
    if (all) snprintf(names + k, sizeof names - k, " and %d more", all);
    if (!n) snprintf(names, sizeof names, "this disk");      /* Set up of a disk on which the system sees no partition */
    disk_size_text(files, used, sizeof used);
    snprintf(line, cap, "Everything on %s will be erased%s%s%s. There is no undo.", names, files ? ", with " : "", files ? used : "", files ? " of files" : "");
}

/* The place that a change is about, in the disk after it. */
static uint64_t place_of(const DiskPlanned *p, int *tone) {
    *tone = p->r.op == DISK_OP_DELETE ? 0 : 2;
    if (!p->r.part) return p->r.offset;
    for (int i = 0; i < p->after->n_parts; i++) if (p->after->parts[i].number == p->r.part->number) return p->after->parts[i].start;
    return p->r.part->start;
}

static void rows(int *go, int *to) {
    bare_column(.width = BARE_GROW, .gap = 4, .a11y = { .role = BARE_ROLE_LIST, .label = "Planned changes" }) for (int i = 0; i < P.q.n; i++) {
        char s[400], num[16];
        const DiskPlanned *p = &P.q.v[i];
        disk_planned_text(p, s, sizeof s);
        snprintf(num, sizeof num, "%d", i + 1);
        bool on = i == P.sel;
        BareState st = { 0 };
        bare_row(.id = BARE_IDI("dq_row", (uint32_t)i), .width = BARE_GROW, .height = L.compact ? 32.0f : 38.0f, .pad = { 0, 5, 0, 12 }, .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? 12.0f : 4.0f,
                 .color = on ? L.sel : BARE_CLEAR, .hover = { .color = on ? L.sel : L.hover }, .focusable = true, .focus = { .border_color = L.accent }, .border = 1, .border_color = BARE_CLEAR,
                 .animate = L.fast, .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = s, .selected = on, .index = i + 1, .count = P.q.n }) {
            st = bare_this();
            bare_row(.width = 18) text(num, L.font, L.muted, false);
            bare_row(.width = BARE_GROW, .clip = true) text(s, L.font, L.text, on);
            if (ui_icon_button(BARE_IDI("dq_up", (uint32_t)i), IC_CHEVRON_U, i > 0, "Earlier").clicked) { *go = i; *to = i - 1; }
            if (ui_icon_button(BARE_IDI("dq_down", (uint32_t)i), IC_CHEVRON_D, i + 1 < P.q.n, "Later").clicked) { *go = i; *to = i + 1; }
            if (ui_icon_button(BARE_IDI("dq_remove", (uint32_t)i), IC_CLOSE, true, "Remove from the list").clicked) { *go = i; *to = -1; }
        }
        if (st.clicked && *go < 0) P.sel = i;
    }
}

static void plan_sheet(bool esc) {
    char line[700], disk[160];
    bool lose = disk_queue_loses(&P.q), start = false, close = esc, wipe = false, armed;
    int go = -1, to = -1;
    const DiskInfo *d = P.q.v[0].before;
    if (!bare_key_down(BARE_KEY_ENTER) && !bare_key_down(BARE_KEY_SPACE)) P.up = true;
    armed = P.up && bare_time() - P.at > 0.45;
    if (!armed) bare_wake_in(0.1f);
    disk_title(d, disk, sizeof disk);
    SHEET("dq_sheet", "Planned changes", 680) {
        bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) {
            ui_icon(IC_LIST, 18, L.accent);
            text("Planned changes", 17, L.text, true);
            bare_row(.width = BARE_GROW, .clip = true) text(disk, 12.5f, L.muted, false);
        }
        int tone;
        const DiskPlanned *p = &P.q.v[P.sel];
        uint64_t at = place_of(p, &tone);
        bare_column(.width = BARE_GROW, .gap = 6) {
            bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) { bare_row(.width = 52) dk_label("Now"); dk_bar(d, 0, 0, true, 10); }
            snprintf(line, sizeof line, "After %d", P.sel + 1);
            bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) { bare_row(.width = 52) dk_label(line); dk_bar(p->after, at, tone, p->r.op == DISK_OP_SETUP, 11); }
        }
        float most = app.win.y - 330 - (lose ? 190 : 0);
        bare_column(.id = BARE_ID("dq_body"), .width = BARE_GROW, .max_height = most < 80 ? 80 : most, .pad = { 2, 2, 2, 2 }, .scroll = BARE_SCROLL_Y) rows(&go, &to);
        if (P.error[0]) para(P.error, L.danger);
        dk_label("Conqueror checks each change again right before it starts. If one can't run, the rest stays in the list.");
        if (lose && P.q.n) bare_column(.width = BARE_GROW, .gap = 9, .pad = { 3, 3, 4, 3 }, .clip = true) {
            loss_lines(line, sizeof line);
            dk_loss_box(line, "");
            BareState f = dk_word_field(BARE_ID("dq_word"), d, P.word, sizeof P.word);
            if (f.submitted && disk_confirm_ok(d, P.word) && P.up) { bare_focus(BARE_ID("dq_start")); P.up = false; }
        }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            if (ui_button(BARE_ID("dq_clear"), 0, "Clear the list", true, false).clicked) wipe = true;
            bare_box(.width = BARE_GROW);
            if (ui_button(BARE_ID("dq_close"), 0, "Close", true, false).clicked) close = true;
            start = dk_start_button(BARE_ID("dq_start"), lose ? "Erase and run" : P.q.n == 1 ? "Run" : "Run all", lose, armed && (!lose || disk_confirm_ok(d, P.word)));
        }
    }
    if (wipe) clear();
    else if (go >= 0) edit(go, to);
    else if (start) run_start();
    else if (close) P.open = false;
}

static void run_sheet(bool esc) {
    char title[80], what[400] = "", left[60];
    bool done = false;
    if (!bare_key_down(BARE_KEY_ENTER) && !bare_key_down(BARE_KEY_SPACE)) P.up = true;
    snprintf(title, sizeof title, "Planned changes");
    SHEET("dq_run", title, 560) {
        bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) { ui_icon(IC_LIST, 18, L.accent); text(title, 17, L.text, true); }
        if (P.run == RUN_END) {
            bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_START, .pad = { 6, 0, 6, 0 }) {
                ui_icon(P.good ? IC_CHECK : IC_WARN, 18, P.good ? L.good : L.warn);
                bare_row(.width = BARE_GROW) para(P.end, L.text);
            }
            for (int i = 0; i < P.n_warn; i++) bare_row(.width = BARE_GROW, .gap = 9, .align = BARE_START) {
                bare_row(.pad = { 3, 0, 0, 0 }) ui_icon(IC_WARN, 13, L.warn);
                bare_row(.width = BARE_GROW) para(P.warn[i], L.text);
            }
        } else {
            if (P.q.n) disk_planned_text(&P.q.v[0], what, sizeof what);
            snprintf(left, sizeof left, "%d of %d", P.done + 1, P.all);
            dk_tank(((float)P.done + part_done()) / (float)(P.all ? P.all : 1), what, P.run == RUN_WORK ? "" : "Checking the disk", left);
            dk_label(P.stop ? "The list stops after this change." : "Keep this PC on and the disk connected.");
        }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_box(.width = BARE_GROW);
            if (P.run == RUN_END) {
                if (P.q.n && ui_button(BARE_ID("dq_rest"), 0, "Show the list", true, false).clicked) { P.run = RUN_NO; show(); }
                if (ui_button(BARE_ID("dq_done"), 0, "Done", true, true).clicked || esc || (bare_key_pressed(BARE_KEY_ENTER) && P.up && bare_time() - P.at > 0.45)) done = true;
            } else {
                if (ui_button(BARE_ID("dq_stop"), 0, "Stop after this", !P.stop, false).clicked) { P.stop = true; if (P.run == RUN_PLAN) j_stop(); }
                if (ui_button(BARE_ID("dq_hide"), 0, "Hide", true, false).clicked || esc) P.hidden = true;
            }
        }
    }
    if (done) { P.run = RUN_NO; P.open = false; }
}

void dk_planned_sheet(bool esc) {
    if (P.ask) { if (esc) P.ask = false; else ask_sheet(); return; }
    if (P.run != RUN_NO) run_sheet(esc);
    else if (P.q.n) plan_sheet(esc);
    else P.open = false;
}
