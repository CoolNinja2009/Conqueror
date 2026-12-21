/* ui_clean.c: the Clean screen (docs/plans/m16-clean-screen.md). Ravager (ravager.exe) finds the candidates and moves
 * the items to the Recycle Bin. Conqueror shows the list, makes the Undo record and writes the feedback.
 *
 * Part 1 (step 2) has no drawing: the one run object (clean.h), the end of each run, the Undo record of a clean and
 * its hook (unpack and `feedback keep`), the jobs that wait for the run object, and the functions for the buttons.
 * Part 2 (step 3) is the screen, its sheets and its keys.
 *
 * Use only the ui_clean_* functions of part 1 to start a run: they handle the end of the last run first.
 *
 * The end of a clean is not lost: the run object keeps a flag "a clean ended and is not handled" (clean.h). check_end
 * handles it whatever run ended after it, and while it is set, no scan, dry run or clean can start and clear the
 * results. Each start function and start_pending call check_end first.
 *
 * A queue (feedback, list, unfold) and the buttons: a queue is short, and its jobs must not be lost. Thus the dry run
 * and the confirm do not stop a queue. They wait: C.want keeps the action, and ui_clean_frame starts it when the queue
 * ends, before the next queue. Stop cancels a waiting action, and it does not stop a queue.
 *
 * At quit, ui_clean_quit waits at most 5 s for a clean (clean_run_free). The results that arrive in that time get no
 * Undo record and no `feedback clean`: the items are in the Recycle Bin, and the feedback only changes the order of
 * later scans.
 *
 * After an Undo that restored an item of the screen, C.rescan is set. When the queue has ended and the run object is
 * free, ui_clean_frame scans again by itself (a closed screen only drops its result, so the next `:clean` scans).
 * The first scan that ends after an Undo gives the restored items no mark (C.unmark), as the user wants to keep them.
 *
 * A rule clean (`:clean safe [folder]`, ui_clean_safe) uses the same run object with no screen: a scan, a dry run of
 * the safe items that the scan marked (never a review item), then the clean of the items that the dry run gave as
 * would_clean. C.auto_stage keeps the step, and auto_frame starts the next step when a step ends. The end of the clean
 * goes through clean_ended, as for the screen: one Undo record, the toast with Undo and the feedback. While a rule
 * clean works, the screen does not open, and it cannot start while the screen is open. */
#include "app.h"
#include "clean.h"
#include "ui_commands.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== Part 1 (step 2): the runs, the Undo record and the feedback. No drawing. ==================================== */

typedef struct PendJob {
    CleanRunKind kind;             /* CLEAN_RUN_FEEDBACK, CLEAN_RUN_LIST or CLEAN_RUN_UNFOLD */
    char decision[16];
    char *path;                    /* UTF-8; NULL for a list */
} PendJob;

/* The context of the Undo record of one clean: the original path of each item in the record, and its fold count. */
typedef struct CleanUndo {
    int n;
    wchar_t **paths;
    int *folded;
} CleanUndo;

static struct {
    CleanRun *run;
    long seen_ended;
    PendJob *pend;                 /* jobs that wait until the run object is free */
    int n_pend, cap_pend;
    /* the last run of the screen (scan, dry run, clean), for step 3 */
    CleanRunKind screen_last;
    CleanRunResult screen_result;
    char screen_error[CLEAN_ERR_CAP];
    bool stopped_sheet;            /* an `error` line stopped the last clean: step 3 shows the sheet "Clean stopped" */
    int stopped_done;              /* the items that the stopped clean moved to the Recycle Bin */
    char stopped_name[NAME_MAX_U8];/* the name of the item of the `error` line */
    char stopped_text[512];        /* the text of its why code */
    CleanRunKind want;             /* a dry run or a clean that waits for the end of a queue; CLEAN_IDLE: none */
    bool rescan;                   /* an Undo restored items of the screen: scan again when the queue has ended */
    char **unmark;                 /* UTF-8 paths that an Undo restored: the first scan after it gives them no mark */
    int n_unmark, cap_unmark;
    CleanRunKind auto_stage;       /* a rule clean: the step in work (scan, dry run, clean); CLEAN_IDLE: none */
    bool auto_end;                 /* the clean that ends next is of a rule: the toasts do not point to the list */
} C;

#define UNMARK_MAX 4096            /* the limit of C.unmark: the rest of the paths is dropped */

static CleanRun *run(void) {
    if (!C.run) C.run = clean_run_new(app_wake);
    return C.run;
}

static void leaf8(char *out, size_t cap, const char *path) {
    const char *s = path ? strrchr(path, '\\') : NULL;
    snprintf(out, cap, "%s", s ? s + 1 : (path ? path : ""));
}

static void pend_free(PendJob *j) { free(j->path); }

static void pend_add(CleanRunKind kind, const char *decision, const char *path) {
    if (kind != CLEAN_RUN_LIST && (!path || !*path)) return;
    if (C.n_pend == C.cap_pend) {
        int nc = C.cap_pend ? C.cap_pend * 2 : 16;
        PendJob *p = realloc(C.pend, sizeof *p * (size_t)nc);
        if (!p) return;
        C.pend = p;
        C.cap_pend = nc;
    }
    PendJob *j = &C.pend[C.n_pend];
    memset(j, 0, sizeof *j);
    j->kind = kind;
    if (decision) snprintf(j->decision, sizeof j->decision, "%s", decision);
    if (path) {
        j->path = malloc(strlen(path) + 1);
        if (!j->path) return;
        strcpy(j->path, path);
    }
    C.n_pend++;
}

static void pend_clear(void) {
    for (int i = 0; i < C.n_pend; i++) pend_free(&C.pend[i]);
    C.n_pend = 0;
}

static void unmark_clear(void) {
    for (int i = 0; i < C.n_unmark; i++) free(C.unmark[i]);
    free(C.unmark);
    C.unmark = NULL;
    C.n_unmark = C.cap_unmark = 0;
}

static void unmark_add(const char *path) {
    if (!path || !*path || C.n_unmark >= UNMARK_MAX) return;
    if (C.n_unmark == C.cap_unmark) {
        int nc = C.cap_unmark ? C.cap_unmark * 2 : 16;
        char **p = realloc(C.unmark, sizeof *p * (size_t)nc);
        if (!p) return;
        C.unmark = p;
        C.cap_unmark = nc;
    }
    char *d = malloc(strlen(path) + 1);
    if (!d) return;
    strcpy(d, path);
    C.unmark[C.n_unmark++] = d;
}

static void toast_unpack_failed(const char *path) {
    char name[NAME_MAX_U8];
    leaf8(name, sizeof name, path);
    app_toast("\"%s\" is back, but some long paths are still packed in its \".ravager-long\" folder.", name);
}

static void check_end(void);

/* Starts the waiting jobs as one queue when the run object is free, and no dry run or clean waits. */
static void start_pending(void) {
    if (!C.n_pend || !run()) return;
    check_end();   /* the end of the last run first: a queue that ends before the next frame must not hide it */
    if (C.want != CLEAN_IDLE || clean_run_busy(C.run)) return;
    CleanJob *jobs = calloc((size_t)C.n_pend, sizeof *jobs);
    if (!jobs) return;
    for (int i = 0; i < C.n_pend; i++) {
        jobs[i].kind = C.pend[i].kind;
        jobs[i].decision = C.pend[i].decision[0] ? C.pend[i].decision : NULL;
        jobs[i].path = C.pend[i].path;
    }
    bool started = clean_run_queue(C.run, jobs, C.n_pend);
    free(jobs);
    if (!started && !clean_run_busy(C.run)) {
        /* it cannot start (no program, or a bad job): an unpack that does not run leaves the item packed */
        for (int i = 0; i < C.n_pend; i++)
            if (C.pend[i].kind == CLEAN_RUN_UNFOLD) { toast_unpack_failed(C.pend[i].path); break; }
    }
    if (started || !clean_run_busy(C.run)) pend_clear();   /* the queue has its own copy */
}

/* ---- the Undo hook ---- */

static void undo_ctx_free(void *ctx) {
    CleanUndo *u = ctx;
    if (!u) return;
    for (int i = 0; i < u->n; i++) free(u->paths[i]);
    free(u->paths);
    free(u->folded);
    free(u);
}

static bool screen_has(const wchar_t *const *paths, int n);   /* part 2: does the result of the screen hold one of them */

/* Undo put back these items: unpack each folded one, then `feedback keep` for each (the user wants to keep them). */
static void after_undo(void *ctx, const wchar_t *const *restored, int n) {
    CleanUndo *u = ctx;
    if (!u) return;
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < u->n; k++) {
            if (!u->paths[k] || _wcsicmp(u->paths[k], restored[i]) != 0 || u->folded[k] <= 0) continue;
            char *p = u8_dup_w(restored[i]);
            if (p) pend_add(CLEAN_RUN_UNFOLD, NULL, p);
            free(p);
            break;
        }
    }
    for (int i = 0; i < n; i++) {
        char *p = u8_dup_w(restored[i]);
        if (p) {
            pend_add(CLEAN_RUN_FEEDBACK, "keep", p);
            unmark_add(p);
        }
        free(p);
    }
    if (n > 0 && screen_has(restored, n)) C.rescan = true;   /* ui_clean_frame scans when the queue has ended */
    app_wake();   /* ui_clean_frame starts the jobs: this runs inside an Undo, which must not make a new record */
}

/* ---- the end of a run ---- */

static void free_wlist(wchar_t **v, int n) {
    if (!v) return;
    for (int i = 0; i < n; i++) free(v[i]);
    free(v);
}

/* A clean ended (complete, stopped, or failed): one Undo record, the toast, the kept marks, the feedback. */
static void clean_ended(CleanRunResult result) {
    CleanModel *m = clean_run_lock(C.run);
    int n_cl = 0, n_kept = 0, n_bin = 0;
    uint64_t bytes = 0;
    char first[NAME_MAX_U8] = "";
    wchar_t **from = calloc((size_t)(m->n_results ? m->n_results : 1), sizeof *from);
    wchar_t **bins = calloc((size_t)(m->n_results ? m->n_results : 1), sizeof *bins);
    CleanUndo *u = calloc(1, sizeof *u);
    if (u) {
        u->paths = calloc((size_t)(m->n_results ? m->n_results : 1), sizeof *u->paths);
        u->folded = calloc((size_t)(m->n_results ? m->n_results : 1), sizeof *u->folded);
    }
    for (int i = 0; i < m->n_results; i++) {
        const CleanResult *r = &m->results[i];
        if (r->outcome == CLEAN_KEPT) { n_kept++; continue; }
        if (r->outcome != CLEAN_CLEANED) continue;
        if (!n_cl) leaf8(first, sizeof first, r->path);
        n_cl++;
        bytes += r->size;
        pend_add(CLEAN_RUN_FEEDBACK, "clean", r->path);
        /* only an item with a bin_path can go into the Undo record (ui_undo_recycle checks its identity) */
        if (!r->bin_path || !from || !bins || !u || !u->paths || !u->folded) continue;
        from[n_bin] = w_dup_u8(r->path);
        bins[n_bin] = w_dup_u8(r->bin_path);
        if (!from[n_bin] || !bins[n_bin]) { free(from[n_bin]); free(bins[n_bin]); from[n_bin] = bins[n_bin] = NULL; continue; }
        u->paths[n_bin] = w_dup(from[n_bin]);
        u->folded[n_bin] = r->folded;
        n_bin++;
    }
    if (u) u->n = n_bin;
    bool rule = C.auto_end;
    C.auto_end = false;
    C.stopped_sheet = m->run_stopped && !rule;   /* a rule clean has no screen: the toast tells it */
    if (m->run_stopped) {
        C.stopped_done = n_cl;
        leaf8(C.stopped_name, sizeof C.stopped_name, m->stop_path);
        clean_why_text(m->stop_why, NULL, C.stopped_text, sizeof C.stopped_text);
        if (m->stop_error && *m->stop_error) {
            size_t l = strlen(C.stopped_text);
            snprintf(C.stopped_text + l, sizeof C.stopped_text - l, " %s", m->stop_error);
        }
    }
    clean_unmark_kept(m);
    clean_run_unlock(C.run);

    int n_undo = 0;   /* the items in the Undo record: ui_undo_recycle can drop an item that fails its identity check */
    if (n_bin > 0 && u)
        n_undo = ui_undo_recycle_then((const wchar_t *const *)from, (const wchar_t *const *)bins, n_bin,
                                      n_cl == 1 ? first : "", after_undo, undo_ctx_free, u);
    else
        undo_ctx_free(u);
    free_wlist(from, n_bin);
    free_wlist(bins, n_bin);

    char size[32];
    fmt_size(size, sizeof size, bytes);
    if (n_cl == 0) {
        if (result == CLEAN_RES_FAILED || result == CLEAN_RES_NOT_FOUND || result == CLEAN_RES_WRONG_VERSION) {
            char text[CLEAN_ERR_CAP + 64];
            if (ui_clean_problem_text(text, (int)sizeof text)) app_toast("%s", text);
        } else {
            app_toast(rule ? "The rule cleaned no item. Open Clean to see the reasons."
                           : "No item was cleaned. See the list for the reasons.");
        }
    } else if (result == CLEAN_RES_FAILED) {   /* the program ended with no `done` line: the counts are not sure */
        app_toast("The cleaner program stopped. %d items are in the Recycle Bin.", n_cl);
    } else if (n_undo < n_cl) {               /* Undo cannot restore all the moved items */
        app_toast("Moved %d items (%s) to the Recycle Bin. Undo can restore %d of them.", n_cl, size, n_undo);
    } else if (n_kept == 0 && n_cl == 1) {
        app_toast("Moved \"%s\" (%s) to the Recycle Bin.", first, size);
    } else if (n_kept == 0) {
        app_toast("Moved %d items (%s) to the Recycle Bin.", n_cl, size);
    } else if (rule) {
        app_toast("Moved %d of %d items (%s) to the Recycle Bin. %d items stay.", n_cl, n_cl + n_kept, size, n_kept);
    } else {
        app_toast("Moved %d of %d items to the Recycle Bin. %d items stay: see the list.", n_cl, n_cl + n_kept, n_kept);
    }
    if (n_undo > 0) {   /* docs/notes/m16-cleaner-wording.md: Undo on the toast; no record, no button */
        app.toast_undo = true;
        bare_wake_in(6.2f);
    }
}

/* Handles the end of the last run, once, and the end of a clean that is not handled (whatever ran after it). Each
 * start function calls it first. */
static void check_end(void) {
    if (!C.run) return;
    CleanPoll *p = malloc(sizeof *p);
    if (!p) return;
    clean_run_poll(C.run, p);
    if (p->ended != C.seen_ended) {
        C.seen_ended = p->ended;
        if (p->last == CLEAN_RUN_SCAN || p->last == CLEAN_RUN_DRY || p->last == CLEAN_RUN_CLEAN) {
            C.screen_last = p->last;
            C.screen_result = p->result;
            snprintf(C.screen_error, sizeof C.screen_error, "%s", p->error);
        }
        if (p->last == CLEAN_RUN_SCAN && !C.rescan && C.n_unmark > 0) {
            /* the first scan after an Undo (also a stopped one): the user wants these items, so they get no mark */
            CleanModel *m = clean_run_lock(C.run);
            for (int i = 0; i < C.n_unmark; i++) {
                int idx = clean_find_path(m, C.unmark[i]);
                if (idx >= 0) clean_mark_item(m, idx, false);
            }
            clean_run_unlock(C.run);
            unmark_clear();
        }
        if (p->last == CLEAN_RUN_UNFOLD) {
            char first[NAME_MAX_U8 * 4];
            if (clean_run_unfold_problems(C.run, first, sizeof first) > 0) toast_unpack_failed(first);
        }
    }
    CleanRunResult res = CLEAN_RES_NONE;
    if (clean_run_take_clean_end(C.run, &res, p->error, sizeof p->error)) {
        C.screen_last = CLEAN_RUN_CLEAN;
        C.screen_result = res;
        snprintf(C.screen_error, sizeof C.screen_error, "%s", p->error);
        clean_ended(res);
        clean_run_clean_handled(C.run);
    }
    free(p);
}

static bool queue_works(CleanRunKind k) { return k == CLEAN_RUN_FEEDBACK || k == CLEAN_RUN_LIST || k == CLEAN_RUN_UNFOLD; }

/* Starts the dry run or the clean that waited for a queue. A start that fails shows its text through check_end and
 * the screen. */
static void start_wanted(void) {
    if (C.want == CLEAN_IDLE || clean_run_busy(C.run)) return;
    CleanRunKind k = C.want;
    C.want = CLEAN_IDLE;
    bool ok = k == CLEAN_RUN_DRY ? clean_run_dry(C.run) : clean_run_clean(C.run);
    if (!ok && k == CLEAN_RUN_CLEAN && !clean_run_clean_ended(C.run)) app_toast("There is nothing to clean.");
    check_end();
}

static void screen_frame(void);   /* part 2: the poll of the screen, its sheets and the tab check */
static void screen_quit(void);
static void rescan_frame(void);   /* part 2: the scan after an Undo */
static void screen_drop(void);    /* part 2: the model no longer holds the result of the screen */
static bool screen_open(void);    /* part 2: the screen is open in a tab */

/* ---- the clean of a rule ---- */

static void auto_fail(const char *what) {
    char text[CLEAN_ERR_CAP + 64];
    if (ui_clean_problem_text(text, (int)sizeof text)) app_toast("The rule did not clean. %s", text);
    else app_toast("The rule did not clean. %s", what);
}

/* The next step of a rule clean when the step in work ended. check_end ran first, so the end of a clean is handled. */
static void auto_frame(void) {
    if (C.auto_stage == CLEAN_IDLE || clean_run_busy(C.run)) return;
    CleanRunKind st = C.auto_stage;
    C.auto_stage = CLEAN_IDLE;
    if (st == CLEAN_RUN_CLEAN) return;   /* clean_ended gave the toast */
    CleanPoll *p = malloc(sizeof *p);
    if (!p) return;
    clean_run_poll(C.run, p);
    bool ok = p->last == st && p->result == CLEAN_RES_OK && (st != CLEAN_RUN_DRY || p->dry_ready);
    free(p);
    if (!ok) { auto_fail("The scan or the check stopped."); return; }
    if (st == CLEAN_RUN_SCAN) {
        /* The scan marked the safe items that no program uses (and no item that an Undo restored): keep only those */
        CleanModel *m = clean_run_lock(C.run);
        clean_mark_group(m, CLEAN_REVIEW, false);
        int n = m->n_marked;
        clean_run_unlock(C.run);
        if (n == 0) { app_toast("The rule found nothing to clean."); return; }
        if (clean_run_dry(C.run)) C.auto_stage = CLEAN_RUN_DRY;
        else { check_end(); auto_fail("The check of the items did not start."); }
        return;
    }
    /* the dry run ended: clean the items that it gave as would_clean */
    if (clean_run_clean(C.run)) {
        C.auto_stage = CLEAN_RUN_CLEAN;
        C.auto_end = true;
    } else if (!clean_run_clean_ended(C.run)) {
        app_toast("The rule found nothing to clean.");
    } else {
        C.auto_end = true;   /* a clean that could not start: check_end gives its toast */
        check_end();
    }
}

bool ui_clean_safe(const wchar_t *folder, char *why, int cap) {
    if (!why || cap <= 0) return false;
    why[0] = 0;
    if (!run()) { snprintf(why, (size_t)cap, "Conqueror can't start the cleaner program."); return false; }
    check_end();
    if (folder && folder[0]) {
        uint32_t a = plat_attrs(folder);
        if (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY)) { snprintf(why, (size_t)cap, "There is no folder with this path."); return false; }
    }
    if (C.auto_stage != CLEAN_IDLE || C.want != CLEAN_IDLE || clean_run_busy(C.run) || clean_run_clean_ended(C.run)) {
        snprintf(why, (size_t)cap, "A scan or a clean works now. The rule did not clean.");
        return false;
    }
    if (screen_open()) {
        snprintf(why, (size_t)cap, "The Clean screen is open. Close it, then run the rule again.");
        return false;
    }
    char *f = folder && folder[0] ? u8_dup_w(folder) : NULL;
    if (folder && folder[0] && !f) { snprintf(why, (size_t)cap, "Conqueror can't start the cleaner program."); return false; }
    C.stopped_sheet = false;
    C.rescan = false;
    screen_drop();   /* the scan resets the model */
    bool ok = clean_run_scan(C.run, f);
    free(f);
    if (!ok) {
        check_end();
        if (!ui_clean_problem_text(why, cap)) snprintf(why, (size_t)cap, "The cleaner program did not start.");
        return false;
    }
    C.auto_stage = CLEAN_RUN_SCAN;
    return true;
}

void ui_clean_frame(void) {
    if (!C.run) return;
    check_end();
    auto_frame();
    start_wanted();
    start_pending();
    screen_frame();
    rescan_frame();
}

void ui_clean_quit(void) {
    C.rescan = false;
    C.auto_stage = CLEAN_IDLE;
    unmark_clear();
    screen_quit();
    /* clean_run_free: a clean gets its pipe closed, then at most 5 s of wait; a clean, a feedback or an unfold is
     * never killed. The jobs that wait are lost (a feedback only changes the order of later scans). */
    if (C.run) {
        check_end();
        clean_run_free(C.run);
        C.run = NULL;
    }
    pend_clear();
    free(C.pend);
    C.pend = NULL;
    C.cap_pend = 0;
}

bool ui_clean_problem_text(char *buf, int cap) {
    if (!buf || cap <= 0) return false;
    buf[0] = 0;
    switch (C.screen_result) {
    case CLEAN_RES_NOT_FOUND:
        snprintf(buf, (size_t)cap, "The cleaner program (ravager.exe) is not next to Conqueror.");
        return true;
    case CLEAN_RES_WRONG_VERSION:
        snprintf(buf, (size_t)cap, "This cleaner program is a different version. Update Conqueror.");
        return true;
    case CLEAN_RES_FAILED:
        snprintf(buf, (size_t)cap, "The cleaner program stopped: %s", C.screen_error);
        return true;
    default:
        return false;
    }
}

/* ---- the functions for the buttons ---- */

static bool not_busy(void) {
    check_end();
    if (!run()) return false;
    if (clean_run_busy(C.run) || C.want != CLEAN_IDLE) {
        app_toast("Wait until the current scan or clean is complete.");
        return false;
    }
    return true;
}

bool ui_clean_scan(const wchar_t *folder) {
    if (!not_busy()) return false;
    char *f = folder && folder[0] ? u8_dup_w(folder) : NULL;
    C.stopped_sheet = false;
    bool ok = clean_run_scan(C.run, f);
    free(f);
    check_end();
    return ok;
}

/* The dry run or the clean: at once, or after the queue that works now (see the header comment). */
static bool start_or_wait(CleanRunKind k) {
    check_end();
    if (!run()) return false;
    if (C.want == CLEAN_IDLE && clean_run_busy(C.run)) {
        CleanPoll *p = malloc(sizeof *p);
        if (!p) return false;
        clean_run_poll(C.run, p);
        bool queue = queue_works(p->state);
        free(p);
        if (queue) {
            C.want = k;
            return true;
        }
    }
    if (!not_busy()) return false;
    bool ok = k == CLEAN_RUN_DRY ? clean_run_dry(C.run) : clean_run_clean(C.run);
    check_end();
    return ok;
}

bool ui_clean_dry_run(void) { return start_or_wait(CLEAN_RUN_DRY); }

bool ui_clean_confirm(void) {
    C.stopped_sheet = false;
    return start_or_wait(CLEAN_RUN_CLEAN);
}

/* Stops a scan, a dry run or a clean, and cancels a dry run or clean that waits. A queue is not stopped: its jobs
 * must not be lost. */
void ui_clean_stop(void) {
    C.want = CLEAN_IDLE;
    if (!C.run) return;
    CleanPoll *p = malloc(sizeof *p);
    if (!p) return;
    clean_run_poll(C.run, p);
    if (!queue_works(p->state)) clean_run_stop(C.run);
    free(p);
}

/* Keep and Always keep: the row goes now, and the feedback runs when the run object is free. */
static void keep_item(int item, const char *decision) {
    if (!run()) return;
    CleanPoll *p = malloc(sizeof *p);
    if (!p) return;
    clean_run_poll(C.run, p);
    bool blocked = p->state == CLEAN_RUN_DRY || p->state == CLEAN_RUN_CLEAN || C.want != CLEAN_IDLE;
    free(p);
    if (blocked) { app_toast("Wait until the current scan or clean is complete."); return; }
    CleanModel *m = clean_run_lock(C.run);
    char *path = NULL;
    if (item >= 0 && item < m->n_items && m->items[item]->path) {
        size_t l = strlen(m->items[item]->path);
        path = malloc(l + 1);
        if (path) memcpy(path, m->items[item]->path, l + 1);
    }
    if (path) clean_remove_path(m, path);
    clean_run_unlock(C.run);
    if (!path) return;
    char name[NAME_MAX_U8];
    leaf8(name, sizeof name, path);
    pend_add(CLEAN_RUN_FEEDBACK, decision, path);
    free(path);
    start_pending();
    if (!strcmp(decision, "keep-always")) app_toast("\"%s\" is on your Always keep list.", name);
    else app_toast("Kept \"%s\". It can show again after the next scan.", name);
}

void ui_clean_keep(int item) { keep_item(item, "keep"); }
void ui_clean_always_keep(int item) { keep_item(item, "keep-always"); }

void ui_clean_forget(const char *path) {
    if (!path || !*path || !run()) return;
    char name[NAME_MAX_U8];
    leaf8(name, sizeof name, path);
    pend_add(CLEAN_RUN_FEEDBACK, "forget", path);
    pend_add(CLEAN_RUN_LIST, NULL, NULL);
    start_pending();
    app_toast("Removed \"%s\" from the list. Scan again to see it.", name);
}

void ui_clean_open_list(void) {
    if (!run()) return;
    pend_add(CLEAN_RUN_LIST, NULL, NULL);
    start_pending();
}

/* ==== Part 2 (step 3): the screen, its sheets and its keys. ======================================================
 *
 * The screen shows in the place of the folder view of one tab (as the tools of ui_tools.c do). ui_tools.c passes its
 * shown, view, keys and sheet calls on to this part. The model is in the run object (clean.h): the screen reads it
 * under the lock, and it holds the lock only to copy numbers or to draw the visible rows. A click on a row only
 * writes an Act. The Act runs after the lock is free, because the ui_clean_* functions take the lock themselves. */

#define ELL "\xE2\x80\xA6"             /* the ellipsis of the wording note */
#define IC_BROOM 0xEA99u               /* Broom */
#define ROW_H 44                       /* all rows of the list have this height (the list is virtual) */
#define SROW_H 30                      /* a row of a list in a sheet */
#define APP_W 150                      /* the column of the app name, and of the buttons of a hovered row */
#define SIZE_W 78

typedef enum UiSheet { SH_NONE = 0, SH_CHECK, SH_CONFIRM, SH_STOPPED, SH_KEPT } UiSheet;

static struct {
    bool open;
    uint32_t tab, nav;             /* the tab of the screen; it closes when the tab goes or navigates */
    wchar_t *scope;                /* the folder of the last scan, NULL for the PC */
    bool have;                     /* the model holds the result of a scan of `scope` */
    bool scan_cut;                 /* the last scan was stopped by the user */
    long seen_ended;
    UiSheet sheet;
    int check_count;               /* the items of the dry run in work */
    int clean_total;               /* the items of the clean in work */
    int *mv, *stay;                /* the sheet "Move to Recycle Bin?": indexes in CleanModel.results */
    int n_mv, n_stay, mv_folded;
    uint64_t mv_bytes;
    int btn_hot, btn_hot_now;      /* the button of a hovered row that has the mouse (1 to 3), of last frame and now */
    CleanPoll P;                   /* the poll of this frame */
    char sel_id[40];               /* the item row that the user clicked (an id, not an index) */
    char hot_id[40];               /* the item row under the mouse in this frame */
    float list_w;                  /* the width of the list in the last frame, for the folder text */
} U;

/* ---- the state ---- */

static void sheet_reset(void) {
    free(U.mv);
    free(U.stay);
    U.mv = U.stay = NULL;
    U.n_mv = U.n_stay = U.mv_folded = 0;
    U.mv_bytes = 0;
    U.sheet = SH_NONE;
}

static void close_screen(void) {
    if (U.sheet == SH_CHECK) ui_clean_stop();   /* a dry run only reads */
    sheet_reset();
    C.stopped_sheet = false;
    U.open = false;
    U.tab = 0;
}

void ui_clean_close(void) {
    if (U.open) close_screen();
}

bool ui_clean_shown(void) {
    Tab *t = active_tab();
    return U.open && t && t->uid == U.tab;
}

bool ui_clean_sheet_open(void) { return ui_clean_shown() && U.sheet != SH_NONE; }

static const CleanResult *sort_results;   /* for the two sorts of enter_confirm */
static int by_size_desc(const void *a, const void *b) {
    const CleanResult *x = &sort_results[*(const int *)a], *y = &sort_results[*(const int *)b];
    return x->size < y->size ? 1 : x->size > y->size ? -1 : 0;
}
static int by_name(const void *a, const void *b) {
    const char *x = sort_results[*(const int *)a].path, *y = sort_results[*(const int *)b].path;
    const char *lx = x ? strrchr(x, '\\') : NULL, *ly = y ? strrchr(y, '\\') : NULL;
    return _stricmp(lx ? lx + 1 : (x ? x : ""), ly ? ly + 1 : (y ? y : ""));
}

/* The sheet "Move to Recycle Bin?": the results of the dry run. */
static void enter_confirm(void) {
    sheet_reset();
    CleanModel *m = clean_run_lock(C.run);
    int n = m->n_results;
    U.mv = calloc((size_t)(n ? n : 1), sizeof *U.mv);
    U.stay = calloc((size_t)(n ? n : 1), sizeof *U.stay);
    if (U.mv && U.stay) {
        for (int i = 0; i < n; i++) {
            if (m->results[i].outcome == CLEAN_WOULD_CLEAN) U.mv[U.n_mv++] = i;
            else if (m->results[i].outcome == CLEAN_KEPT) U.stay[U.n_stay++] = i;
        }
        sort_results = m->results;
        qsort(U.mv, (size_t)U.n_mv, sizeof *U.mv, by_size_desc);
        qsort(U.stay, (size_t)U.n_stay, sizeof *U.stay, by_name);
        U.mv_bytes = 0;
        clean_result_stats(m, CLEAN_WOULD_CLEAN, &U.mv_bytes, &U.mv_folded);
    }
    clean_run_unlock(C.run);
    U.sheet = SH_CONFIRM;
}

static void screen_frame(void) {
    clean_run_poll(C.run, &U.P);
    if (U.P.ended != U.seen_ended) {
        U.seen_ended = U.P.ended;
        if (U.P.last == CLEAN_RUN_SCAN) {
            U.scan_cut = U.P.result == CLEAN_RES_STOPPED;
            if (U.P.result != CLEAN_RES_OK && U.P.result != CLEAN_RES_STOPPED) U.have = false;
        }
    }
    if (!U.open) return;
    Tab *t = app_tab_by_uid(U.tab);
    if (!t || t->nav != U.nav) { close_screen(); return; }   /* the tab went, or it opened another folder */
    if (U.sheet == SH_CHECK && U.P.state != CLEAN_RUN_DRY && C.want != CLEAN_RUN_DRY) {   /* C.want: it waits */
        if (U.P.last == CLEAN_RUN_DRY && U.P.dry_ready) enter_confirm();
        else U.sheet = SH_NONE;   /* stopped or failed: the status line shows the text */
    }
    if (C.stopped_sheet && U.sheet == SH_NONE && ui_clean_shown()) U.sheet = SH_STOPPED;
}

static void screen_quit(void) {
    sheet_reset();
    free(U.scope);
    memset(&U, 0, sizeof U);
}

static bool screen_open(void) { return U.open; }

static void screen_drop(void) {
    U.have = false;
    U.scan_cut = false;
    U.sel_id[0] = 0;
}

/* True when the result of the screen can change because Undo restored one of these paths: the screen shows the PC, or
 * a path is the scope or is below it (no case, and a `\` after the scope unless the scope ends with `\`). */
static bool screen_has(const wchar_t *const *paths, int n) {
    if (!U.have) return false;
    if (!U.scope) return true;
    size_t len = wcslen(U.scope);
    bool slash = len > 0 && U.scope[len - 1] == L'\\';
    for (int i = 0; i < n; i++) {
        if (!paths[i]) continue;
        if (!_wcsicmp(paths[i], U.scope)) return true;
        if (_wcsnicmp(paths[i], U.scope, len) == 0 && (slash || paths[i][len] == L'\\')) return true;
    }
    return false;
}

static bool exists_cb(const char *path, void *user) {
    (void)user;
    wchar_t w[ADDR_MAX];
    if (w_from_u8(w, ADDR_MAX, path, -1) <= 0) return true;
    return plat_attrs(w) != PLAT_ATTR_INVALID;
}

static void set_scope(const wchar_t *folder) {
    free(U.scope);
    U.scope = folder && folder[0] ? w_dup(folder) : NULL;
}

/* A scan of the folder (NULL: the PC). False when a run works now. */
static bool scan_now(const wchar_t *folder) {
    wchar_t *keep = folder ? w_dup(folder) : NULL;   /* `folder` can be U.scope itself */
    bool ok = ui_clean_scan(keep);
    bool busy = !ok && clean_run_busy(C.run);
    if (!busy) {
        set_scope(keep);
        U.have = ok;
        U.scan_cut = false;
        U.sel_id[0] = 0;
        sheet_reset();
    }
    free(keep);
    return !busy;
}

/* After an Undo: scan again when the queue (unpack, feedback) has ended and the run object is free. */
static void rescan_frame(void) {
    if (!C.rescan || C.n_pend != 0 || C.want != CLEAN_IDLE || clean_run_busy(C.run)) return;
    if (!U.open) {   /* the next `:clean` scans again */
        U.have = false;
        C.rescan = false;
        return;
    }
    if (U.sheet != SH_NONE) return;   /* the scan starts when the sheet closes */
    if (scan_now(U.scope)) C.rescan = false;
    else if (!clean_run_busy(C.run)) C.rescan = false;
}

bool ui_clean_open(Tab *t, const wchar_t *folder) {
    if (!t || !run()) return false;
    if (C.auto_stage != CLEAN_IDLE) { app_toast("A rule cleans now. Wait until it is complete."); return false; }
    if (folder && folder[0]) {
        uint32_t a = plat_attrs(folder);
        if (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY)) { app_toast("There is no folder with this path."); return false; }
    }
    bool same = U.have && ((!folder && !U.scope) || (folder && U.scope && !_wcsicmp(folder, U.scope)));
    if (same) {
        if (!clean_run_busy(C.run)) {   /* the result of the earlier scan: remove what is not there now */
            CleanModel *m = clean_run_lock(C.run);
            clean_remove_missing(m, exists_cb, NULL);
            clean_run_unlock(C.run);
        }
    } else if (!scan_now(folder)) {
        return false;
    }
    U.open = true;
    U.tab = t->uid;
    U.nav = t->nav;
    sheet_reset();
    app_end_edit();
    return true;
}

/* ---- drawing helpers (static copies, as ui_tools.c and ui_safety.c have) ---- */

static void text(const char *s, BareColor c, float w) {
    if (w > 0) {
        bare_row(.width = w, .clip = true) {
            bare_text(s, .font = app.font, .size = L.font, .color = c, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
        }
    } else {
        bare_text(s, .font = app.font, .size = L.font, .color = c, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
    }
}

static void small(const char *s, BareColor c) {
    bare_text(s, .font = app.font, .size = 12.0f, .color = c, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
}

static void para(const char *s, BareColor c) {
    bare_text(s, .font = app.font, .size = L.font, .color = c, .shadow = L.text_shadow);
}

/* A check box with three states. Returns true when it was clicked. */
static bool check_box(BareId id, CleanMark st, bool enabled, const char *label) {
    bool clicked = false;
    bare_stack(.id = id, .width = 26, .height = 26, .align = BARE_CENTER, .justify = BARE_CENTER, .radius = 6,
               .hover = { .color = enabled ? L.hover : BARE_CLEAR },
               .a11y = { .role = BARE_ROLE_CHECKBOX, .label = label, .checked = st == CLEAN_MARK_ALL, .mixed = st == CLEAN_MARK_SOME,
                         .disabled = !enabled }) {
        BareState s = bare_this();
        if (s.clicked && enabled) clicked = true;
        bare_stack(.width = 16, .height = 16, .radius = 4, .align = BARE_CENTER, .justify = BARE_CENTER,
                   .color = st != CLEAN_MARK_NONE ? L.accent : BARE_CLEAR, .border = 1,
                   .border_color = st != CLEAN_MARK_NONE ? L.accent : enabled ? L.muted : L.faint) {
            if (st == CLEAN_MARK_ALL) ui_icon(IC_CHECK, 10, L.on_accent);
            else if (st == CLEAN_MARK_SOME) bare_box(.width = 8, .height = 2, .radius = 1, .color = L.on_accent);
        }
    }
    return clicked;
}

static void count_text(char *buf, size_t cap, int n) {
    snprintf(buf, cap, n == 1 ? "%d item" : "%d items", n);
}

static void folder_of(char *out, size_t cap, const char *path, const char *leaf) {
    size_t n = leaf > path ? (size_t)(leaf - path) - 1 : 0;
    if (n >= cap) n = cap - 1;
    memcpy(out, path, n);
    out[n] = 0;
}

static const char *leaf_of(const char *path) {
    const char *s = path ? strrchr(path, '\\') : NULL;
    return s ? s + 1 : (path ? path : "");
}

/* Copies `s` to `out`. When it is wider than maxw, it drops the leading parts of the path ("...\\source\\repos\\x"), so the
 * end of the path stays visible. */
static void tail_fit(char *out, size_t cap, const char *s, float size, float maxw) {
    BareTextStyle st = { .font = app.font, .size = size };
    snprintf(out, cap, "%s", s);
    if (maxw <= 0 || bare_text_width(out, &st) <= maxw) return;
    const char *p = s;
    for (;;) {
        const char *b = strchr(p, '\\');
        if (!b || !b[1]) break;
        p = b + 1;
        snprintf(out, cap, ELL "\\%s", p);
        if (bare_text_width(out, &st) <= maxw) return;
    }
    /* one part is still too wide: drop characters at its start */
    while (*p && bare_text_width(out, &st) > maxw) {
        p++;
        while ((*p & 0xC0) == 0x80) p++;
        snprintf(out, cap, ELL "%s", p);
    }
}

static bool escape_edge(void) {
    static bool was_down;
    bool down = bare_key_down(BARE_KEY_ESCAPE);
    bool esc = down && !was_down;
    was_down = down;
    return esc;
}

/* ---- the list ---- */

typedef enum ActKind {
    ACT_NONE = 0, ACT_GROUP_OPEN, ACT_GROUP_MARK, ACT_CAT_OPEN, ACT_CAT_MARK, ACT_ITEM_MARK, ACT_KEEP, ACT_ALWAYS, ACT_LOCATE
} ActKind;

typedef struct Act {
    ActKind kind;
    int a;
    char id[40];                   /* an item action: the id of the item (an index changes when the worker removes an item) */
    wchar_t *path;                 /* ACT_LOCATE: the full path (malloc) */
} Act;

static void act_run(Act *act) {
    if (act->kind == ACT_NONE) return;
    switch (act->kind) {
    case ACT_KEEP: case ACT_ALWAYS: {
        CleanModel *m = clean_run_lock(C.run);
        int i = clean_find_id(m, act->id);
        clean_run_unlock(C.run);
        if (i >= 0) { if (act->kind == ACT_KEEP) ui_clean_keep(i); else ui_clean_always_keep(i); }
        break;
    }
    case ACT_LOCATE:
        if (act->path) {   /* the folder of the item in a new tab, with the item selected */
            wchar_t parent[ADDR_MAX];
            if (path_parent(act->path, parent, ADDR_MAX)) {
                char name[NAME_MAX_U8];
                u8_from_w(name, sizeof name, path_leaf(act->path), -1);
                app_new_tab(LOC_DIR, parent, true);
                Tab *nt = active_tab();
                if (nt) tab_select_soon(nt, name);
            }
        }
        break;
    default: {
        CleanModel *m = clean_run_lock(C.run);
        switch (act->kind) {
        case ACT_GROUP_OPEN: clean_group_open(m, (CleanGroup)act->a, !m->groups[act->a].open); break;
        case ACT_GROUP_MARK: clean_mark_group(m, (CleanGroup)act->a, clean_group_state(m, (CleanGroup)act->a) != CLEAN_MARK_ALL); break;
        case ACT_CAT_OPEN: if (act->a >= 0 && act->a < m->n_cats) clean_cat_open(m, act->a, !m->cats[act->a].open); break;
        case ACT_CAT_MARK: if (act->a >= 0 && act->a < m->n_cats) clean_mark_cat(m, act->a, clean_cat_state(m, act->a) != CLEAN_MARK_ALL); break;
        case ACT_ITEM_MARK: {
            int i = clean_find_id(m, act->id);
            if (i >= 0) clean_mark_item(m, i, !m->items[i]->marked);
            break;
        }
        default: break;
        }
        clean_run_unlock(C.run);
        break;
    }
    }
    free(act->path);
    act->path = NULL;
}

/* The two number columns that all rows share. */
static void numbers(const char *middle, BareColor mc, const char *size, bool bold) {
    bare_row(.width = APP_W, .clip = true, .align = BARE_CENTER) { small(middle, mc); }
    bare_row(.width = SIZE_W, .justify = BARE_END, .align = BARE_CENTER) {
        bare_text(size, .font = app.font, .size = L.font, .weight = bold ? BARE_SEMIBOLD : BARE_REGULAR, .color = L.text,
                  .nowrap = true, .shadow = L.text_shadow);
    }
}

static void group_row(const CleanModel *m, int g, Act *act, bool busy) {
    const CleanGroupInfo *gi = &m->groups[g];
    const char *name = g == CLEAN_SAFE ? "Safe to clean" : "Review first";
    const char *help = g == CLEAN_SAFE ? "Apps make these items again when they need them."
                                       : "Old or left items. Look at each one before you clean it.";
    char cnt[32], sz[32], label[160];
    count_text(cnt, sizeof cnt, gi->count);
    fmt_size(sz, sizeof sz, gi->size);
    snprintf(label, sizeof label, "%s, %s, %s", name, cnt, sz);
    bare_row(.id = BARE_IDI("cl_g", (uint32_t)g), .width = BARE_GROW, .height = ROW_H, .gap = 8, .align = BARE_CENTER,
             .pad = { 0, 10, 0, 8 }, .radius = L.liquid ? 8.0f : 3.0f, .color = L.card, .hover = { .color = L.card_hover },
             .a11y = { .role = BARE_ROLE_BUTTON, .label = label, .expand = gi->open ? BARE_EXPANDED : BARE_COLLAPSED }) {
        BareState s = bare_this();
        bool child = false;
        ui_icon(gi->open ? IC_CHEVRON_D : IC_CHEVRON_R, 12, L.muted);
        if (check_box(BARE_IDI("cl_gb", (uint32_t)g), clean_group_state(m, (CleanGroup)g), gi->n_markable > 0 && !busy, name)) {
            act->kind = ACT_GROUP_MARK;
            act->a = g;
            child = true;
        }
        bare_column(.width = BARE_GROW, .gap = 1, .clip = true) {
            bare_text(name, .font = app.font, .size = L.font + 1, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                      .shadow = L.text_shadow);
            small(help, L.muted);
        }
        numbers(cnt, L.muted, sz, true);
        if (s.clicked && !child) { act->kind = ACT_GROUP_OPEN; act->a = g; }
    }
}

static void cat_row(const CleanModel *m, int k, Act *act, bool busy) {
    const CleanCat *c = &m->cats[k];
    const char *name = clean_category_text(c->code);
    char cnt[32], sz[32], label[200];
    count_text(cnt, sizeof cnt, c->count);
    fmt_size(sz, sizeof sz, c->size);
    snprintf(label, sizeof label, "%s, %s, %s", name, cnt, sz);
    bare_row(.id = BARE_IDI("cl_c", (uint32_t)k), .width = BARE_GROW, .height = ROW_H, .gap = 8, .align = BARE_CENTER,
             .pad = { 0, 10, 0, 28 }, .radius = L.liquid ? 8.0f : 3.0f, .hover = { .color = L.hover },
             .a11y = { .role = BARE_ROLE_BUTTON, .label = label, .expand = c->open ? BARE_EXPANDED : BARE_COLLAPSED }) {
        BareState s = bare_this();
        bool child = false;
        ui_icon(c->open ? IC_CHEVRON_D : IC_CHEVRON_R, 12, L.muted);
        if (check_box(BARE_IDI("cl_cb", (uint32_t)k), clean_cat_state(m, k), c->n_markable > 0 && !busy, name)) {
            act->kind = ACT_CAT_MARK;
            act->a = k;
            child = true;
        }
        bare_row(.width = BARE_GROW, .clip = true) {
            bare_text(name, .font = app.font, .size = L.font, .weight = BARE_MEDIUM, .color = L.text, .nowrap = true,
                      .ellipsis = true, .shadow = L.text_shadow);
        }
        numbers(cnt, L.muted, sz, false);
        if (s.clicked && !child) { act->kind = ACT_CAT_OPEN; act->a = k; }
    }
}

static void item_row(const CleanModel *m, int index, Act *act, bool busy) {
    const CleanItem *it = m->items[index];
    const char *leaf = leaf_of(it->path);
    char folder[1024], l2[1200], sz[32], label[1400], shared[160];
    folder_of(folder, sizeof folder, it->path, leaf);
    {   /* the parent folder, cut at its start so that its end stays visible */
        float row_w = (U.list_w > 200 ? U.list_w : 900) - 8;
        float leaf_w = bare_text_width(leaf, &(BareTextStyle){ .font = app.font, .size = L.font });
        char full[1024];
        snprintf(full, sizeof full, "%s", folder);
        tail_fit(folder, sizeof folder, full, 12.0f, row_w - 352 - leaf_w - 8);
    }
    bool selected = U.sel_id[0] && !strcmp(U.sel_id, it->id);
    fmt_size(sz, sizeof sz, it->size);
    bool blocked = it->n_blocked > 0 && it->blocked_by && it->blocked_by[0] && it->blocked_by[0][0];
    bool kept = it->outcome == CLEAN_KEPT;
    BareColor c2 = L.muted;
    if (kept) { clean_item_why(it, l2, sizeof l2); c2 = L.warn; }
    else if (blocked) { snprintf(l2, sizeof l2, "In use by %s", it->blocked_by[0]); c2 = L.warn; }
    else snprintf(l2, sizeof l2, "%s", it->text ? it->text : "");
    shared[0] = 0;
    if (it->shared > 0) {
        char ss[32];
        fmt_size(ss, sizeof ss, it->shared);
        snprintf(shared, sizeof shared, "Other folders also use %s of these files. That space stays.", ss);
    }
    char tip_blocked[300] = "";
    if (blocked) snprintf(tip_blocked, sizeof tip_blocked, "Close %s, then scan again.", it->blocked_by[0]);
    snprintf(label, sizeof label, "%s, %s, %s", leaf, l2, sz);
    const char *middle = it->app && it->app[0] ? it->app : it->rule ? it->rule : "";
    bare_row(.id = BARE_IDI("cl_i", (uint32_t)index), .width = BARE_GROW, .height = ROW_H, .gap = 8, .align = BARE_CENTER,
             .pad = { 0, 10, 0, 52 }, .radius = L.liquid ? 8.0f : 3.0f, .color = selected ? L.sel : BARE_CLEAR,
             .hover = { .color = selected ? L.sel_hover : L.hover },
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = label, .selected = selected,
                       .help = blocked ? tip_blocked : shared[0] ? shared : NULL }) {
        BareState s = bare_this();
        if (s.hovered) snprintf(U.hot_id, sizeof U.hot_id, "%s", it->id);
        bool child = false;
        if (blocked) {
            bare_stack(.width = 26, .height = 26, .align = BARE_CENTER, .justify = BARE_CENTER) { ui_icon(IC_LOCK, 14, L.warn); }
        } else if (check_box(BARE_IDI("cl_ib", (uint32_t)index), it->marked ? CLEAN_MARK_ALL : CLEAN_MARK_NONE, !busy, leaf)) {
            act->kind = ACT_ITEM_MARK;
            snprintf(act->id, sizeof act->id, "%s", it->id);
            child = true;
        }
        bare_column(.width = BARE_GROW, .gap = 1, .clip = true) {
            bare_row(.gap = 8, .align = BARE_CENTER) {
                bare_text(leaf, .font = app.font, .size = L.font, .color = blocked ? L.muted : L.text, .nowrap = true,
                          .shadow = L.text_shadow);
                small(folder, L.faint);
            }
            /* a hovered row tells what the button under the mouse does, or why the item has no check box */
            const char *l2s = l2;
            BareColor c2s = c2;
            if (s.hovered) {
                if (U.btn_hot == 1) { l2s = "Show in folder"; c2s = L.text; }
                else if (U.btn_hot == 2) { l2s = "Keep: hide it until the next scan"; c2s = L.text; }
                else if (U.btn_hot == 3) { l2s = "Always keep: never offer it again"; c2s = L.text; }
                else if (blocked) { l2s = tip_blocked; c2s = L.text; }
                else if (shared[0]) { l2s = shared; c2s = L.text; }
            }
            bare_row(.gap = 6, .align = BARE_CENTER) {
                if (it->shared > 0 && !kept && !blocked) ui_icon(IC_INFO, 11, L.muted);
                small(l2s, c2s);
            }
        }
        bare_row(.width = APP_W, .clip = true, .align = BARE_CENTER, .justify = s.hovered ? BARE_END : BARE_START) {
            if (s.hovered) {
                BareState b;
                b = ui_icon_button(BARE_IDI("cl_show", (uint32_t)index), IC_FOLDER, true, "Show in folder");
                if (b.hovered) U.btn_hot_now = 1;
                if (b.clicked) { act->kind = ACT_LOCATE; act->path = w_dup_u8(it->path); child = true; }
                b = ui_icon_button(BARE_IDI("cl_keep", (uint32_t)index), IC_EYE, !busy, "Keep: hide it until the next scan");
                if (b.hovered) U.btn_hot_now = 2;
                if (b.clicked) { act->kind = ACT_KEEP; snprintf(act->id, sizeof act->id, "%s", it->id); child = true; }
                b = ui_icon_button(BARE_IDI("cl_always", (uint32_t)index), IC_PIN, !busy, "Always keep: never offer it again");
                if (b.hovered) U.btn_hot_now = 3;
                if (b.clicked) { act->kind = ACT_ALWAYS; snprintf(act->id, sizeof act->id, "%s", it->id); child = true; }
            } else {
                small(middle, L.muted);
            }
        }
        bare_row(.width = SIZE_W, .justify = BARE_END, .align = BARE_CENTER) {
            bare_text(sz, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
        }
        if (s.clicked && !child) snprintf(U.sel_id, sizeof U.sel_id, "%s", it->id);   /* a row click selects; only the check box marks */
    }
}

typedef struct Snap {
    int n_items, n_rows, n_marked, unread, results;
    uint64_t dirs, bytes_seen, marked_size, safe_size, total_size;
    bool scan_done;
} Snap;

static void snapshot(Snap *s) {
    memset(s, 0, sizeof *s);
    CleanModel *m = clean_run_lock(C.run);
    s->n_items = m->n_items;
    s->n_rows = m->n_rows;
    s->n_marked = m->n_marked;
    s->marked_size = m->marked_size;
    s->unread = m->unread;
    s->results = m->n_results;
    s->dirs = m->dirs;
    s->bytes_seen = m->bytes_seen;
    s->safe_size = m->groups[CLEAN_SAFE].size;
    s->total_size = m->groups[CLEAN_SAFE].size + m->groups[CLEAN_REVIEW].size;
    s->scan_done = m->scan_done;
    clean_run_unlock(C.run);
}

/* The rows. The lock is held while the visible rows are declared. The Act runs after the lock is free. */
static void list_view(const Snap *sn) {
    Act act = { 0 };
    bool busy = U.P.state == CLEAN_RUN_DRY || U.P.state == CLEAN_RUN_CLEAN || C.want != CLEAN_IDLE;   /* item indexes change while the worker removes items */
    bool problem = C.screen_result == CLEAN_RES_FAILED || C.screen_result == CLEAN_RES_NOT_FOUND ||
                   C.screen_result == CLEAN_RES_WRONG_VERSION;
    U.btn_hot_now = 0;
    U.hot_id[0] = 0;
    CleanModel *m = clean_run_lock(C.run);
    bare_column(.id = BARE_ID("cl_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 2, 4, 2, 4 },
                .a11y = { .role = BARE_ROLE_LIST, .label = "Items to clean" }) {
        float lw = bare_this().rect.w;
        if (lw > 200) U.list_w = lw;
        if (!m->n_rows && U.have && U.P.state != CLEAN_RUN_SCAN && (sn->scan_done || U.scan_cut) && !problem) {
            bare_column(.width = BARE_GROW, .pad = { 40, 0, 0, 0 }, .align = BARE_CENTER, .gap = 6) {
                ui_icon(IC_CHECK, 28, L.muted);
                text("Nothing to clean here.", L.muted, 0);
            }
        }
        bare_visible(k, m->n_rows, ROW_H) {
            CleanRow r = m->rows[k];
            if (r.kind == CLEAN_ROW_GROUP) group_row(m, r.group, &act, busy);
            else if (r.kind == CLEAN_ROW_CATEGORY) cat_row(m, r.cat, &act, busy);
            else item_row(m, r.item, &act, busy);
        }
    }
    clean_run_unlock(C.run);
    U.btn_hot = U.btn_hot_now;
    act_run(&act);
}

/* ---- the parts of the screen ---- */

static void title_bar(bool busy) {
    char title[ADDR_MAX * 3 + 16], full[ADDR_MAX * 3 + 16];
    if (U.scope) {
        char f[ADDR_MAX * 3];
        u8_from_w(f, sizeof f, U.scope, -1);
        size_t l = strlen(f);
        while (l > 3 && f[l - 1] == '\\') f[--l] = 0;   /* "C:\" keeps its text */
        const char *name = strrchr(f, '\\');
        snprintf(title, sizeof title, "Clean: %s", name && name[1] ? name + 1 : f);
        snprintf(full, sizeof full, "Clean: %s", f);
    } else {
        snprintf(title, sizeof title, "Clean");
        snprintf(full, sizeof full, "Clean");
    }
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .pad = { 8, 10, 4, 14 }) {
        ui_icon(IC_BROOM, 18, L.accent);
        bare_row(.width = BARE_GROW, .clip = true, .a11y = { .role = BARE_ROLE_TEXT, .label = full }) {
            bare_text(title, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                      .ellipsis = true, .shadow = L.text_shadow);
        }
        if (ui_button(BARE_ID("cl_rescan"), IC_REFRESH, "Scan again", !busy, false).clicked) scan_now(U.scope);
        if (ui_button(BARE_ID("cl_kept"), IC_LOCK, "Kept items", true, false).clicked) {
            ui_clean_open_list();
            U.sheet = SH_KEPT;
        }
        if (ui_icon_button(BARE_ID("cl_close"), IC_CLOSE, true, "Close").clicked) close_screen();
    }
}

static void status_line(const Snap *sn) {
    char line[ADDR_MAX], extra[300], sz[32], sz2[32];
    extra[0] = 0;
    line[0] = 0;
    bool run_scan = U.P.state == CLEAN_RUN_SCAN, run_clean = U.P.state == CLEAN_RUN_CLEAN;
    float frac = -1.0f;
    BareColor c = L.text;
    if (run_scan) {
        fmt_size(sz, sizeof sz, sn->bytes_seen);
        snprintf(line, sizeof line, "Scanning" ELL " %llu folders, %s", (unsigned long long)sn->dirs, sz);
        c = L.muted;
    } else if (run_clean) {
        if (U.P.stopping) snprintf(line, sizeof line, "Stopping after this item" ELL);
        else snprintf(line, sizeof line, "Cleaning" ELL " %d of %d", sn->results, U.clean_total);
        if (U.clean_total > 0) frac = (float)sn->results / (float)U.clean_total;
        c = L.muted;
    } else if (ui_clean_problem_text(line, (int)sizeof line)) {
        c = L.danger;
    } else if (U.have && sn->n_items > 0) {
        fmt_size(sz, sizeof sz, sn->total_size);
        fmt_size(sz2, sizeof sz2, sn->safe_size);
        char cnt[32];
        count_text(cnt, sizeof cnt, sn->n_items);
        snprintf(line, sizeof line, "%s, %s. %s is safe to clean.", cnt, sz, sz2);
    }
    if (!run_scan && !run_clean) {
        if (sn->unread > 0) snprintf(extra, sizeof extra, sn->unread == 1 ? "%d folder could not be read." : "%d folders could not be read.", sn->unread);
        if (U.scan_cut) {
            size_t l = strlen(extra);
            snprintf(extra + l, sizeof extra - l, "%sThe scan was stopped. The list is not complete.", l ? " " : "");
        }
    }
    bare_row(.width = BARE_GROW, .height = 40, .gap = 10, .align = BARE_CENTER, .pad = { 2, 14, 2, 14 }) {
        bare_row(.clip = true) { bare_text(line, .font = app.font, .size = L.font, .color = c, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow); }
        if (frac >= 0) {
            if (frac > 1) frac = 1;
            bare_row(.width = 160, .height = 6, .radius = 3, .color = L.field) {
                bare_box(.width = 160 * frac, .height = 6, .radius = 3, .color = L.accent);
            }
        }
        bare_row(.width = BARE_GROW, .clip = true) { if (extra[0]) small(extra, L.warn); }
        if (run_scan) {
            if (ui_button(BARE_ID("cl_cancel"), 0, "Cancel", !U.P.stopping, false).clicked) ui_clean_stop();
        } else if (run_clean) {
            if (ui_button(BARE_ID("cl_stop"), 0, "Stop", !U.P.stopping, false).clicked) ui_clean_stop();
        }
    }
}

static void bin_line(void) {
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .pad = { 0, 14, 6, 14 }) {
        ui_icon(IC_INFO, 13, L.muted);
        bare_row(.width = BARE_GROW, .clip = true) {
            small("Cleaned items go to the Recycle Bin. Disk space comes back when you empty it.", L.muted);
        }
        if (ui_button(BARE_ID("cl_bin"), IC_DELETE, "Open Recycle Bin", true, false).clicked) ui_cmd(UC_RECYCLE, active_tab());
    }
}

static void bottom_bar(const Snap *sn, bool busy) {
    char label[96], sz[32];
    bool can = sn->n_marked > 0 && !busy;
    if (can) {
        fmt_size(sz, sizeof sz, sn->marked_size);
        if (sn->n_marked == 1) snprintf(label, sizeof label, "Clean 1 item (%s)", sz);
        else snprintf(label, sizeof label, "Clean %d items (%s)", sn->n_marked, sz);
    } else {
        snprintf(label, sizeof label, "Clean");
    }
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .justify = BARE_END, .pad = { 8, 14, 10, 14 }) {
        if (ui_button(BARE_ID("cl_clean"), IC_BROOM, label, can, can).clicked && ui_clean_dry_run()) {
            U.check_count = sn->n_marked;
            U.sheet = SH_CHECK;
        }
    }
}

/* The strip under the list: the full path, the full reason and what the model has, for the row under the mouse (else the
 * row that was clicked). Its height is fixed, so the list does not jump. */
static void details_strip(void) {
    static char path[2048], reason[1400], meta[800];
    bool have = false, warn = false;
    const char *id = U.hot_id[0] ? U.hot_id : U.sel_id;
    path[0] = reason[0] = meta[0] = 0;
    if (id[0]) {
        CleanModel *m = clean_run_lock(C.run);
        int i = clean_find_id(m, id);
        if (i >= 0) {
            const CleanItem *it = m->items[i];
            have = true;
            snprintf(path, sizeof path, "%s", it->path ? it->path : "");
            bool blocked = it->n_blocked > 0 && it->blocked_by && it->blocked_by[0] && it->blocked_by[0][0];
            if (it->outcome == CLEAN_KEPT) { clean_item_why(it, reason, sizeof reason); warn = true; }
            else if (blocked) {
                snprintf(reason, sizeof reason, "In use by %s. Close %s, then scan again.", it->blocked_by[0], it->blocked_by[0]);
                warn = true;
            } else snprintf(reason, sizeof reason, "%s", it->text ? it->text : "");
            size_t l = 0;
            if (it->is_dir && it->files > 0)
                l += (size_t)snprintf(meta + l, sizeof meta - l, it->files == 1 ? "%llu file" : "%llu files", (unsigned long long)it->files);
            if (it->app && it->app[0]) l += (size_t)snprintf(meta + l, sizeof meta - l, "%s%s", l ? ", " : "", it->app);
            if (it->rule && it->rule[0]) l += (size_t)snprintf(meta + l, sizeof meta - l, "%sRule: %s", l ? ", " : "", it->rule);
            if (it->shared > 0) {
                char ss[32];
                fmt_size(ss, sizeof ss, it->shared);
                snprintf(meta + l, sizeof meta - l, "%sOther folders also use %s of these files. That space stays.", l ? ". " : "", ss);
            }
        }
        clean_run_unlock(C.run);
    }
    char shown[2048];
    tail_fit(shown, sizeof shown, path, 12.0f, (U.list_w > 200 ? U.list_w : 900) - 40);
    bare_column(.id = BARE_ID("cl_details"), .width = BARE_GROW, .height = 104, .gap = 3, .clip = true, .pad = { 6, 14, 4, 14 },
                .a11y = { .role = BARE_ROLE_GROUP, .label = have ? path : "Details" }) {
        if (have) {
            small(shown, L.muted);
            bare_text(reason, .font = app.font, .size = L.font, .color = warn ? L.warn : L.text, .shadow = L.text_shadow);
            if (meta[0]) bare_text(meta, .font = app.font, .size = 12.0f, .color = L.faint, .shadow = L.text_shadow);
        }
    }
}

static void screen_body(void) {
    Snap sn;
    snapshot(&sn);
    bool busy = U.P.state != CLEAN_IDLE || C.want != CLEAN_IDLE;
    /* the primary button also works while a queue (feedback) runs: the dry run waits for it */
    bool run_busy = U.P.state == CLEAN_RUN_SCAN || U.P.state == CLEAN_RUN_DRY || U.P.state == CLEAN_RUN_CLEAN || C.want != CLEAN_IDLE;
    title_bar(busy);
    status_line(&sn);
    bin_line();
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    list_view(&sn);
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    details_strip();
    bottom_bar(&sn, run_busy);
}

void ui_clean_view(void) {
    const char *label = "Clean";
    if (!L.liquid) {
        bare_column(.id = BARE_ID("clean_ws"), .width = BARE_GROW, .height = BARE_GROW, .color = L.panel,
                    .a11y = { .role = BARE_ROLE_PANE, .label = label }) {
            screen_body();
        }
        return;
    }
    bare_column(.id = BARE_ID("clean_ws"), .width = BARE_GROW, .height = BARE_GROW, .radius = L.radius, .clip = true,
                .glass = L.glass_panel, .color = L.panel, .border = 1, .border_color = L.hairline,
                .shadow = L.float_shadow, .animate = L.panel_anim, .pad = { 6, 4, 4, 4 },
                .a11y = { .role = BARE_ROLE_PANE, .label = label }) {
        screen_body();
    }
}

/* Esc closes the screen (the sheets take Esc themselves), F5 scans again. */
bool ui_clean_keys(void) {
    if (!ui_clean_shown() || U.sheet != SH_NONE) return false;
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { close_screen(); return true; }
    if (bare_key_pressed(BARE_KEY_F5)) {
        if (U.P.state == CLEAN_IDLE) scan_now(U.scope);
        return true;
    }
    return false;
}

/* ---- the sheets ---- */

#define SHEET(idv, lbl, w)                                                                                          \
    bare_stack(.id = BARE_ID(idv "_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,       \
               .a11y = { .role = BARE_ROLE_DIALOG, .label = (lbl) }, .align = BARE_CENTER,                          \
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110))                                                     \
        bare_column(.id = BARE_ID(idv), .width = (w), .padding = 22, .gap = 10, .radius = L.liquid ? 26.0f : 8.0f,   \
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },                                            \
                    .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.hairline,      \
                    .shadow = L.float_shadow, .animate = L.ui)

static void sheet_title(uint32_t glyph, const char *s, BareColor c) {
    bare_row(.gap = 10, .align = BARE_CENTER) {
        ui_icon(glyph, 18, c);
        bare_text(s, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
    }
}

static void check_sheet(bool esc) {
    char line[96], cnt[32];
    count_text(cnt, sizeof cnt, U.check_count);
    snprintf(line, sizeof line, "Checking %s" ELL, cnt);
    SHEET("cl_check", "Checking", 420) {
        sheet_title(IC_BROOM, line, L.accent);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("cl_check_cancel"), 0, "Cancel", true, false).clicked || esc) ui_clean_stop();
        }
    }
}

/* Move: only a click starts the clean. Enter and Space (on a button that has the focus) do not. */
static void confirm_sheet(bool esc) {
    bool none = U.n_mv == 0;
    const char *title = none ? "Nothing can be cleaned now" : "Move to Recycle Bin?";
    bool close = esc, move = false;
    SHEET("cl_confirm", title, 620) {
        CleanModel *m = clean_run_lock(C.run);
        sheet_title(none ? IC_WARN : IC_BROOM, title, none ? L.warn : L.accent);
        if (!none) {
            char cnt[32], sz[32], line[300], stay[32];
            count_text(cnt, sizeof cnt, U.n_mv);
            fmt_size(sz, sizeof sz, U.mv_bytes);
            if (U.n_stay) {
                count_text(stay, sizeof stay, U.n_stay);
                snprintf(line, sizeof line, "%s, %s, will move to the Recycle Bin. %s will stay.", cnt, sz, stay);
            } else {
                snprintf(line, sizeof line, "%s, %s, will move to the Recycle Bin. You can undo this.", cnt, sz);
            }
            para(line, L.muted);
            if (U.mv_folded == 1)
                para("1 folder has a very long path. Conqueror packs it before the move and unpacks it when you undo.", L.muted);
            else if (U.mv_folded > 1) {
                snprintf(line, sizeof line, "%d folders have very long paths. Conqueror packs them before the move and unpacks them when you undo.", U.mv_folded);
                para(line, L.muted);
            }
            bare_text("Will move", .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
            int rows = U.n_mv < 6 ? U.n_mv : 6;
            bare_column(.id = BARE_ID("cl_mv_list"), .width = BARE_GROW, .height = (float)(rows * SROW_H), .scroll = BARE_SCROLL_Y,
                        .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline,
                        .a11y = { .role = BARE_ROLE_LIST, .label = "Will move" }) {
                bare_visible(k, U.n_mv, SROW_H) {
                    const CleanResult *r = &m->results[U.mv[k]];
                    const char *leaf = leaf_of(r->path);
                    char folder[1024], s2[32];
                    folder_of(folder, sizeof folder, r->path, leaf);
                    {
                        char full[1024];
                        snprintf(full, sizeof full, "%s", folder);
                        tail_fit(folder, sizeof folder, full, 12.0f,
                                 470 - bare_text_width(leaf, &(BareTextStyle){ .font = app.font, .size = L.font }));
                    }
                    fmt_size(s2, sizeof s2, r->size);
                    bare_row(.id = BARE_IDI("cl_mv", (uint32_t)k), .width = BARE_GROW, .height = SROW_H, .gap = 8, .align = BARE_CENTER,
                             .pad = { 0, 10, 0, 10 }, .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = leaf }) {
                        bare_row(.width = BARE_GROW, .clip = true, .gap = 8, .align = BARE_CENTER) {
                            bare_text(leaf, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
                            small(folder, L.faint);
                        }
                        bare_text(s2, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
                    }
                }
            }
        }
        if (U.n_stay) {
            bare_text("Will stay", .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
            int rows = U.n_stay < 4 ? U.n_stay : 4;
            bare_column(.id = BARE_ID("cl_stay_list"), .width = BARE_GROW, .height = (float)(rows * 44), .scroll = BARE_SCROLL_Y,
                        .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline,
                        .a11y = { .role = BARE_ROLE_LIST, .label = "Will stay" }) {
                bare_visible(k, U.n_stay, 44) {
                    const CleanResult *r = &m->results[U.stay[k]];
                    const char *leaf = leaf_of(r->path);
                    char why[1200];
                    clean_why_text(r->why ? r->why : "", r->app, why, sizeof why);
                    if (r->error && r->error[0]) {
                        size_t l = strlen(why);
                        snprintf(why + l, sizeof why - l, " %s", r->error);
                    }
                    bare_column(.id = BARE_IDI("cl_stay", (uint32_t)k), .width = BARE_GROW, .height = 44, .gap = 1, .justify = BARE_CENTER,
                                .pad = { 0, 10, 0, 10 }, .clip = true, .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = leaf, .value = why }) {
                        bare_text(leaf, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
                        small(why, L.warn);
                    }
                }
            }
        }
        clean_run_unlock(C.run);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (none) {
                if (ui_button(BARE_ID("cl_confirm_close"), 0, "Close", true, true).clicked) close = true;
            } else {
                if (ui_button(BARE_ID("cl_confirm_no"), 0, "Cancel", true, false).clicked) close = true;
                BareState b = ui_button(BARE_ID("cl_confirm_yes"), IC_BROOM, "Move", true, true);
                if (b.clicked && !bare_key_pressed(BARE_KEY_ENTER) && !bare_key_pressed(BARE_KEY_SPACE)) move = true;
            }
        }
    }
    if (move) {
        CleanModel *m = clean_run_lock(C.run);
        U.clean_total = clean_confirmed_count(m, NULL);
        clean_run_unlock(C.run);
        sheet_reset();
        ui_clean_confirm();
    } else if (close) {
        sheet_reset();
    }
}

static void stopped_sheet(bool esc) {
    char body[400], detail[1400], cnt[32];
    count_text(cnt, sizeof cnt, C.stopped_done);
    snprintf(body, sizeof body, "Conqueror stopped the clean because a check after a move failed. %s %s in the Recycle Bin.", cnt,
             C.stopped_done == 1 ? "is" : "are");
    snprintf(detail, sizeof detail, "\"%s\": %s", C.stopped_name, C.stopped_text);
    bool close = esc, bin = false;
    SHEET("cl_stopped", "Clean stopped", 520) {
        sheet_title(IC_WARN, "Clean stopped", L.warn);
        para(body, L.text);
        para(detail, L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("cl_stopped_bin"), IC_DELETE, "Open Recycle Bin", true, false).clicked) bin = true;
            if (ui_button(BARE_ID("cl_stopped_close"), 0, "Close", true, true).clicked) close = true;
        }
    }
    if (bin || close) {
        C.stopped_sheet = false;
        U.sheet = SH_NONE;
    }
    if (bin) ui_cmd(UC_RECYCLE, active_tab());
}

static void kept_sheet(bool esc) {
    bool close = esc;
    char *forget = NULL;
    SHEET("cl_kept_sheet", "Kept items", 620) {
        sheet_title(IC_LOCK, "Kept items", L.accent);
        para("Conqueror never offers these items or anything in them.", L.muted);
        CleanModel *m = clean_run_lock(C.run);
        int n = m->n_excludes;
        if (!n && U.P.state == CLEAN_IDLE) {
            bare_column(.width = BARE_GROW, .pad = { 12, 0, 12, 0 }, .align = BARE_CENTER) { text("No item is on the list.", L.muted, 0); }
        } else if (n) {
            int rows = n < 8 ? n : 8;
            bare_column(.id = BARE_ID("cl_ex_list"), .width = BARE_GROW, .height = (float)(rows * 40), .scroll = BARE_SCROLL_Y,
                        .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline,
                        .a11y = { .role = BARE_ROLE_LIST, .label = "Kept items" }) {
                bare_visible(k, n, 40) {
                    const CleanExclude *e = &m->excludes[k];
                    bare_row(.id = BARE_IDI("cl_ex", (uint32_t)k), .width = BARE_GROW, .height = 40, .gap = 8, .align = BARE_CENTER,
                             .pad = { 0, 6, 0, 10 }, .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = e->path }) {
                        const char *leaf = leaf_of(e->path);
                        char folder[1024];
                        folder_of(folder, sizeof folder, e->path, leaf);
                        {
                            char full[1024];
                            snprintf(full, sizeof full, "%s", folder);
                            tail_fit(folder, sizeof folder, full, 12.0f,
                                     400 - bare_text_width(leaf, &(BareTextStyle){ .font = app.font, .size = L.font }));
                        }
                        bare_row(.width = BARE_GROW, .clip = true, .gap = 8, .align = BARE_CENTER) {
                            bare_text(leaf, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
                            small(folder, L.faint);
                        }
                        if (ui_button(BARE_IDI("cl_forget", (uint32_t)k), 0, "Remove", true, false).clicked && !forget) {
                            forget = malloc(strlen(e->path) + 1);
                            if (forget) strcpy(forget, e->path);
                        }
                    }
                }
            }
        }
        clean_run_unlock(C.run);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("cl_kept_close"), 0, "Close", true, true).clicked) close = true;
        }
    }
    if (forget) { ui_clean_forget(forget); free(forget); }
    if (close) U.sheet = SH_NONE;
}

void ui_clean_sheet(void) {
    bool esc = escape_edge();
    if (!ui_clean_shown()) return;
    switch (U.sheet) {
    case SH_CHECK: check_sheet(esc); break;
    case SH_CONFIRM: confirm_sheet(esc); break;
    case SH_STOPPED: stopped_sheet(esc); break;
    case SH_KEPT: kept_sheet(esc); break;
    default: break;
    }
}
