/* ui_clean.c: the Clean screen (docs/plans/m16-clean-screen.md). Ravager (ravager" W_EXE ") finds the candidates and moves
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
#include "ui_seeds.h"
#include "clean.h"
#include "fastdelete.h"
#include "xferstat.h"
#include "db.h"
#include "ui_commands.h"
#include "ui_rules.h"
#include "ui_safety.h"
#include "util.h"
#include "plat/plat_ui.h"
#include "plat/plat_fileop.h"
#include "plat/plat_safety.h"
#include "ui_library.h"
#include "ui_clean_pc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define W_CLEAN_ADMIN " " W_OS " asks for your permission."
#else
#define W_CLEAN_ADMIN ""        /* no such step on Linux: as administrator, the items would go to the Trash of root */
#endif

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
    bool stopped_sheet;            /* an `error` line stopped the last clean: step 3 shows the sheet "Cleanup stopped" */
    int stopped_done, stopped_del; /* the items that the stopped clean cleaned, and how many of them it deleted permanently */
    char stopped_name[NAME_MAX_U8];/* the name of the item of the `error` line */
    char stopped_text[512];        /* the text of its why code */
    bool admin;                    /* the clean that starts next runs with administrator rights */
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
    const char *s = path ? strrchr(path, PLAT_SEPC) : NULL;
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
    app_toast("\"%s\" is back, but some files with very long paths are still packed inside it.", name);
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
static void hist_add(const char *kind, int items, int deleted, uint64_t bytes);   /* below: the history */

static void after_undo(void *ctx, const wchar_t *const *restored, int n) {
    CleanUndo *u = ctx;
    if (!u) return;
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < u->n; k++) {
            if (!u->paths[k] || plat_path_cmp(u->paths[k], restored[i]) != 0 || u->folded[k] <= 0) continue;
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
    if (n > 0) hist_add("undo", n, 0, 0);
    if (n > 0 && screen_has(restored, n)) C.rescan = true;   /* ui_clean_frame scans when the queue has ended */
    app_wake();   /* ui_clean_frame starts the jobs: this runs inside an Undo, which must not make a new record */
}

/* ---- the history ---- */

static char hist_scope[512];   /* the folder of the last scan (UTF-8), "" for the PC: the scope of the next clean */

static void hist_set_scope(const wchar_t *folder) {
    if (folder && folder[0]) u8_from_w(hist_scope, sizeof hist_scope, folder, -1);
    else hist_scope[0] = 0;
}

static void hist_add(const char *kind, int items, int deleted, uint64_t bytes) {
    CleanHist e = { 0 };
    e.when = (int64_t)(plat_time_now() / 10000000ULL) - 11644473600LL;
    e.items = items;
    e.deleted = deleted;
    e.bytes = bytes;
    snprintf(e.kind, sizeof e.kind, "%s", kind);
    snprintf(e.scope, sizeof e.scope, "%s", hist_scope);
    size_t cap = 96 * 1024;
    char *old = malloc(cap);
    if (!old) return;
    if (!db_get_text("clean.history", old, cap)) old[0] = 0;
    char *nt = clean_history_add(old, &e, CLEAN_HIST_MAX);
    free(old);
    if (!nt) return;
    db_set_text("clean.history", nt);
    free(nt);
    if (strcmp(kind, "undo")) {
        int64_t gone = db_get_int("clean.total_cleans", 0) > 0 ? db_get_int("clean.total_deleted", 0) : 0;   /* 0 after Clear history */
        db_set_int("clean.total_deleted", gone + deleted);
        db_set_int("clean.total_bytes", db_get_int("clean.total_bytes", 0) + (int64_t)bytes);
        db_set_int("clean.total_items", db_get_int("clean.total_items", 0) + items);
        db_set_int("clean.total_cleans", db_get_int("clean.total_cleans", 0) + 1);
    }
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
    int n_cl = 0, n_kept = 0, n_bin = 0, n_del = 0;
    uint64_t bytes = 0, left = 0;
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
        left += r->left;
        n_del += r->deleted;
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
        C.stopped_del = n_del;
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
    if (n_cl > 0) hist_add(rule ? "rule" : "clean", n_cl, n_del, bytes);
    if (n_cl == 0) {
        if (result == CLEAN_RES_FAILED || result == CLEAN_RES_NOT_FOUND || result == CLEAN_RES_WRONG_VERSION) {
            char text[CLEAN_ERR_CAP + 64];
            if (ui_clean_problem_text(text, (int)sizeof text)) app_toast("%s", text);
        } else if (result == CLEAN_RES_STOPPED && C.screen_error[0]) {
            app_toast("%s", C.screen_error);   /* the user said no at the prompt of Windows */
        } else {
            app_toast(rule ? "The rule didn't clean anything. Open Clean to see why."
                           : "Nothing was cleaned. The list shows why.");
        }
    } else if (result == CLEAN_RES_FAILED) {   /* the program ended with no `done` line: the counts are not sure */
        app_toast(n_del ? "Clean stopped unexpectedly. Items cleaned: %d." : "Clean stopped unexpectedly. Items moved to the " W_BIN ": %d.", n_cl);
    } else if (n_del) {   /* items went for good; the others are in the Recycle Bin, and Undo restores only those */
        char rest[160] = "", open[32];
        fmt_size(open, sizeof open, left);
        if (n_kept) snprintf(rest, sizeof rest, " The list shows the %d that stayed.", n_kept);
        else if (left) snprintf(rest, sizeof rest, " %s stayed, because apps use it now.", open);
        else if (n_undo) snprintf(rest, sizeof rest, " Undo can restore %d of them.", n_undo);
        char what[160];
        clean_done_text(n_cl, n_del, size, what, sizeof what);
        if (n_cl == 1) app_toast("Deleted \"%s\" permanently (%s).%s", first, size, rest);
        else app_toast("%s.%s", what, rest);
    } else if (n_undo < n_cl && n_cl == 1) {
        app_toast("Moved \"%s\" (%s) to the " W_BIN ". Undo can't restore it.", first, size);
    } else if (n_undo < n_cl) {               /* Undo cannot restore all the moved items */
        app_toast("Moved %d items (%s) to the " W_BIN ". Undo can restore %d of them.", n_cl, size, n_undo);
    } else if (n_kept == 0 && n_cl == 1) {
        app_toast("Moved \"%s\" (%s) to the " W_BIN ".", first, size);
    } else if (n_kept == 0) {
        app_toast("Moved %d items (%s) to the " W_BIN ".", n_cl, size);
    } else if (rule) {
        app_toast("Moved %d of %d items (%s) to the " W_BIN ". The other %d stayed.", n_cl, n_cl + n_kept, size, n_kept);
    } else {
        app_toast("Moved %d of %d items to the " W_BIN ". The list shows the other %d.", n_cl, n_cl + n_kept, n_kept);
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

/* An item that holds the last source of a seed, or a seed, stays: a clean must not take the content of a file. */
static void seeds_stay(void) {
    CleanModel *m = clean_run_lock(C.run);
    const wchar_t **paths = calloc((size_t)(m->n_items ? m->n_items : 1), sizeof *paths);
    int *item = calloc((size_t)(m->n_items ? m->n_items : 1), sizeof *item), n = 0, stay = 0;
    for (int i = 0; paths && item && i < m->n_items; i++)
        if (m->items[i]->marked && (paths[n] = w_dup_u8(m->items[i]->path)) != NULL) item[n++] = i;
    const bool some = n && (ui_seeds_needs(paths, n) || ui_seeds_has(paths, n));
    for (int i = 0; some && i < n; i++) {
        if (!ui_seeds_uses(paths[i]) && !ui_seeds_has(&paths[i], 1)) continue;
        clean_mark_item(m, item[i], false);
        stay++;
    }
    if (stay) clean_recount(m);
    clean_run_unlock(C.run);
    if (n && !some) ui_seeds_let_go(paths, n);
    for (int i = 0; i < n; i++) free((void *)paths[i]);
    free(paths);
    free(item);
    if (stay) app_toast(stay == 1 ? "Seeds use 1 of the items, so it stays." : "Seeds use %d of the items, so they stay.", stay);
}
/* The safe items that apps make again go for good, so they need no space in the Recycle Bin. A rule clean always uses
 * the Recycle Bin, because nobody looks at it. */
static int delete_on(void) {
#ifdef _WIN32
    int64_t v = db_get_int("clean.delete", CLEAN_DELETE_SAFE);
    return v < CLEAN_DELETE_NONE || v > CLEAN_DELETE_MADE ? CLEAN_DELETE_SAFE : (int)v;
#else
    return CLEAN_DELETE_NONE;
#endif
}

static bool start_dry(void) {
    seeds_stay();
    clean_run_set_delete(C.run, C.auto_stage == CLEAN_IDLE ? delete_on() : CLEAN_DELETE_NONE);
    return clean_run_dry(C.run);
}

static bool start_clean(void) {
    return C.admin ? clean_run_clean_admin(C.run, plat_ui_owner()) : clean_run_clean(C.run);
}

/* Starts the dry run or the clean that waited for a queue. A start that fails shows its text through check_end and
 * the screen. */
static void start_wanted(void) {
    if (C.want == CLEAN_IDLE || clean_run_busy(C.run)) return;
    CleanRunKind k = C.want;
    C.want = CLEAN_IDLE;
    bool ok = k == CLEAN_RUN_DRY ? start_dry() : start_clean();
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
    if (ui_clean_problem_text(text, (int)sizeof text)) app_toast("The rule didn't run. %s", text);
    else app_toast("The rule didn't run. %s", what);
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
        if (start_dry()) C.auto_stage = CLEAN_RUN_DRY;
        else { check_end(); auto_fail("Couldn't check the items."); }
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

bool ui_clean_safe(const wchar_t *folder, int level, char *why, int cap) {
    if (!why || cap <= 0) return false;
    if (level < 0 || level >= CLEAN_LEVELS) level = CLEAN_LEVEL_ALL;
    why[0] = 0;
    if (!run()) { snprintf(why, (size_t)cap, "Couldn't start Clean."); return false; }
    check_end();
    if (folder && folder[0]) {
        uint32_t a = plat_attrs(folder);
        if (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY)) { snprintf(why, (size_t)cap, "Couldn't find that folder."); return false; }
    }
    if (C.auto_stage != CLEAN_IDLE || C.want != CLEAN_IDLE || clean_run_busy(C.run) || clean_run_clean_ended(C.run)) {
        snprintf(why, (size_t)cap, "A scan or a cleanup is running, so the rule didn't run.");
        return false;
    }
    if (screen_open()) {
        snprintf(why, (size_t)cap, "The Clean screen is open. Close it, then run the rule again.");
        return false;
    }
    hist_set_scope(folder);
    char *f = folder && folder[0] ? u8_dup_w(folder) : NULL;
    if (folder && folder[0] && !f) { snprintf(why, (size_t)cap, "Couldn't start Clean."); return false; }
    clean_run_set_removed(C.run, NULL);    /* no leftover rule of an earlier scan */
    C.stopped_sheet = false;
    C.rescan = false;
    screen_drop();   /* the scan resets the model */
    {   /* the rule cleans the safe items of its level. The view of the screen comes back when the screen opens. */
        CleanModel *m = clean_run_lock(C.run);
        m->view.level = (CleanLevel)level;
        m->view.filter[0] = m->view.only[0] = 0;
        m->view.min_size = 0;
        m->view.min_days = 0;
        m->view.mark_review = false;   /* view_apply sets it again for the screen */
        clean_run_unlock(C.run);
    }
    bool ok = clean_run_scan(C.run, f);
    free(f);
    if (!ok) {
        check_end();
        if (!ui_clean_problem_text(why, cap)) snprintf(why, (size_t)cap, "Clean didn't start.");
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
        snprintf(buf, (size_t)cap, "Clean isn't installed. Install Conqueror again.");
        return true;
    case CLEAN_RES_WRONG_VERSION:
        snprintf(buf, (size_t)cap, "Clean doesn't match this version of Conqueror. Update Conqueror.");
        return true;
    case CLEAN_RES_FAILED:
        snprintf(buf, (size_t)cap, "Clean couldn't finish. %s", C.screen_error);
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
        app_toast("Wait until the current scan or cleanup finishes.");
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
    bool ok = k == CLEAN_RUN_DRY ? start_dry() : start_clean();
    check_end();
    return ok;
}

bool ui_clean_dry_run(void) { return start_or_wait(CLEAN_RUN_DRY); }

bool ui_clean_confirm(bool admin) {
    C.admin = admin;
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
    if (blocked) { app_toast("Wait until the current scan or cleanup finishes."); return; }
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
#define IC_SHIELD 0xEA18u              /* Shield: an administrator step */
#define ROW_H 44                       /* all rows of the list have this height (the list is virtual) */
#define SROW_H 30                      /* a row of a list in a sheet */
#define APP_W 150                      /* the column of the app name, and of the buttons of a hovered row */
#define SIZE_W 78

typedef enum UiSheet { SH_NONE = 0, SH_CHECK, SH_CONFIRM, SH_STOPPED, SH_KEPT, SH_WHY, SH_HISTORY, SH_APPS, SH_WORK } UiSheet;

/* The right-click menus of the screen. */
typedef enum UiMenu { CM_NONE = 0, CM_ITEM, CM_HEAD, CM_GROUP, CM_LIST, CM_SORT, CM_BY, CM_MARKS, CM_FILTER } UiMenu;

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
    int n_mv, n_stay, mv_folded, mv_review;
    uint64_t mv_bytes, mv_review_bytes;   /* mv_review: the items of Review first in `mv` */
    int n_del;                     /* the items of `mv` that go for good */
    uint64_t del_bytes;
    int n_full;                    /* the items of `stay` that the full Recycle Bin refused, and the drives (bit 0: A) */
    uint64_t full_bytes;
    uint32_t full_drives;
    bool then_clean;               /* the dry run in work follows an empty of the Recycle Bin: clean at its end */
    uint64_t run_start;            /* plat_ticks_ms at the start of the run in work, 0: none */
    CleanRunKind run_kind;
    double left, left_at;          /* the time left that shows (seconds, -1: not known), and when it was set */
    int n_admin;                   /* the items of `stay` that a clean with administrator rights can move */
    uint64_t admin_bytes;
    int btn_hot, btn_hot_now;      /* the button of a hovered row that has the mouse (1 to 3), of last frame and now */
    CleanPoll P;                   /* the poll of this frame */
    char sel_id[40];               /* the item row that the user clicked (an id, not an index) */
    char hot_id[40];               /* the item row under the mouse in this frame */
    float list_w;                  /* the width of the list in the last frame, for the folder text */
    /* the view: the level, the order, the headings and the search text (saved in state.db, except the search) */
    bool view_loaded;
    CleanLevel level;
    CleanSort sort;
    CleanBy by;
    char filter[128];
    int f_size, f_age;             /* the filters: indexes in filter_sizes and filter_days (not saved, as the search) */
    char f_cat[32];                /* a category code, "": all */
    CleanPage page;                /* ui_clean_pc.h */
    char *left_app;                /* the scan looks for what this app left, NULL: a normal scan */
    /* the menu that is open */
    UiMenu menu;
    float menu_x, menu_y;
    uint64_t menu_frame, frame;
    char menu_id[40];              /* CM_ITEM: the item */
    int menu_a;                    /* CM_HEAD: the heading; CM_GROUP: the group */
    char why_id[40];               /* SH_WHY: the item */
    BareRect sel_rect;             /* the selected row in the last frame (Shift+F10 opens its menu there) */
    float list_y, list_h, list_scroll;
    int sel_row_want;              /* a key moved the selection: the list scrolls to this row (-1: none) */
} U;

/* One job next to the runs: it empties the Recycle Bin of some drives, or it closes apps. */
#define APPS_MAX 24
static struct {
    PlatThread *th;
    PlatAtomic done, stop;
    bool empty;
    uint32_t drives;
    char names[APPS_MAX][CLEAN_APP_CAP];
    int n, left;                   /* the apps; what stayed (apps, or items of the Recycle Bin) */
} J;

static void empty_bins(void) {
    wchar_t **bins = NULL;
    int nb = plat_recycle_bins(&bins);
    for (int b = 0; b < nb; b++) {
        wchar_t c = bins[b][0] | 0x20;
        if (c >= L'a' && c <= L'z' && (J.drives >> (c - L'a') & 1)) {
            wchar_t **v = NULL;
            int n = 0, cap = 0;
            PlatDirEntry e;
            PlatDir *d = plat_dir_open(bins[b], 0);
            while (d && plat_dir_next(d, &e)) {
                if (wcslen(e.name) < 3 || _wcsnicmp(e.name, L"$R", 2)) continue;
                if (n == cap) {
                    wchar_t **g = realloc(v, (size_t)(cap = cap ? cap * 2 : 256) * sizeof *v);
                    if (!g) break;
                    v = g;
                }
                size_t l = wcslen(bins[b]) + wcslen(e.name) + 2;
                if (!(v[n] = malloc(l * sizeof **v))) break;
                swprintf(v[n++], l, L"%ls%lc%ls", bins[b], (wint_t)PLAT_SEP, e.name);
            }
            if (d) plat_dir_close(d);
            if (n) fastdelete_run((const wchar_t *const *)v, n, &(FastDeleteHost){ .cancel = &J.stop });
            for (int i = 0; i < n; i++) {   /* the record of each item, and what the fast engine left */
                if (!plat_atomic_get(&J.stop)) {
                    if (plat_attrs(v[i]) != PLAT_ATTR_INVALID || plat_last_error() != PLAT_ERR_FILE_NOT_FOUND) J.left += plat_recycle_purge(v[i]) != 0;
                    else {   /* the item is gone: its record $I goes too */
                        v[i][wcslen(bins[b]) + 2] = L'I';
                        plat_delete_file(v[i]);
                    }
                }
                free(v[i]);
            }
            free(v);
        }
        free(bins[b]);
    }
    free(bins);
    plat_recycle_changed();
}

static unsigned job_main(void *arg) {
    (void)arg;
    if (J.empty) empty_bins();
    else {
        const char *names[APPS_MAX];
        for (int i = 0; i < J.n; i++) names[i] = J.names[i];
        J.left = plat_apps_close(names, J.n, 60000, &J.stop);
    }
    plat_atomic_set(&J.done, 1);
    app_wake();
    return 0;
}

static void job_end(void) {
    if (!J.th) return;
    plat_thread_join(J.th, PLAT_FOREVER);
    plat_thread_free(J.th);
    J.th = NULL;
}

static bool job_start(bool empty) {
    if (J.th) return false;
    J.empty = empty;
    J.left = 0;
    plat_atomic_set(&J.done, 0);
    plat_atomic_set(&J.stop, 0);
    J.th = plat_thread_start(job_main, NULL);
    return J.th != NULL;
}

/* ---- the state ---- */

static void sheet_reset(void) {
    free(U.mv);
    free(U.stay);
    U.mv = U.stay = NULL;
    U.n_mv = U.n_stay = U.mv_folded = U.mv_review = 0;
    U.mv_bytes = U.mv_review_bytes = 0;
    U.n_admin = U.n_del = U.n_full = 0;
    U.admin_bytes = U.del_bytes = U.full_bytes = 0;
    U.full_drives = 0;
    U.then_clean = false;   /* without its sheet, the next check must ask again */
    U.sheet = SH_NONE;
}

static void close_screen(void) {
    if (U.sheet == SH_CHECK) ui_clean_stop();   /* a dry run only reads */
    if (J.th) plat_atomic_set(&J.stop, 1);
    sheet_reset();
    C.stopped_sheet = false;
    U.open = false;
    U.tab = 0;
    clean_pc_close();
}

bool ui_clean_on(const Tab *t) { return U.open && t && t->uid == U.tab; }
void ui_clean_close(const Tab *t) { if (ui_clean_on(t)) close_screen(); }
bool ui_clean_shown(void) { return ui_clean_on(active_tab()); }

bool ui_clean_sheet_open(void) { return ui_clean_shown() && (U.sheet != SH_NONE || U.menu != CM_NONE || clean_pc_sheet_open()); }

static const CleanResult *sort_results;   /* for the two sorts of enter_confirm */
static int by_size_desc(const void *a, const void *b) {
    const CleanResult *x = &sort_results[*(const int *)a], *y = &sort_results[*(const int *)b];
    return x->size < y->size ? 1 : x->size > y->size ? -1 : 0;
}
static int by_name(const void *a, const void *b) {
    const char *x = sort_results[*(const int *)a].path, *y = sort_results[*(const int *)b].path;
    const char *lx = x ? strrchr(x, PLAT_SEPC) : NULL, *ly = y ? strrchr(y, PLAT_SEPC) : NULL;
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
            if (m->results[i].outcome == CLEAN_WOULD_CLEAN) {
                U.mv[U.n_mv++] = i;
                if (m->results[i].deleted) { U.n_del++; U.del_bytes += m->results[i].size; }
                if (m->results[i].group == CLEAN_REVIEW) { U.mv_review++; U.mv_review_bytes += m->results[i].size; }
            }
            else if (m->results[i].outcome == CLEAN_KEPT) {
                const CleanResult *r = &m->results[i];
                U.stay[U.n_stay++] = i;
                if (r->why && !strcmp(r->why, "bin_full") && r->path) {
                    int c = r->path[0] | 0x20;
                    U.n_full++;
                    U.full_bytes += r->size;
                    if (c >= 'a' && c <= 'z') U.full_drives |= 1u << (c - 'a');
                }
            }
        }
        sort_results = m->results;
        qsort(U.mv, (size_t)U.n_mv, sizeof *U.mv, by_size_desc);
        qsort(U.stay, (size_t)U.n_stay, sizeof *U.stay, by_name);
        U.mv_bytes = 0;
        clean_result_stats(m, CLEAN_WOULD_CLEAN, &U.mv_bytes, &U.mv_folded);
        U.n_admin = clean_admin_count(m, &U.admin_bytes, NULL);
    }
    clean_run_unlock(C.run);
    U.sheet = SH_CONFIRM;
}

static void confirm_go(bool admin) {
    CleanModel *m = clean_run_lock(C.run);
    U.clean_total = clean_confirmed_count(m, NULL) + (admin ? U.n_admin : 0);
    clean_run_unlock(C.run);
    sheet_reset();
    ui_clean_confirm(admin);
}

static bool scan_now(const wchar_t *folder);
static void check_now(void);

/* The end of the job: the next step of what the user asked for. */
static void job_frame(void) {
    if (!J.th || !plat_atomic_get(&J.done)) return;
    job_end();
    bool left = U.sheet != SH_WORK;   /* the user went to another page: the marks can be different now */
    if (!left) U.sheet = SH_NONE;
    if (!U.open || plat_atomic_get(&J.stop)) return;
    if (J.empty) {
        if (J.left) app_toast("Some items of the " W_BIN " are in use, so they stayed.");
        if (left) return;
        U.then_clean = true;
        check_now();
        if (U.sheet != SH_CHECK) U.then_clean = false;
    } else {
        if (J.left == 1) app_toast("1 app is still open, so its items stay.");
        else if (J.left) app_toast("%d apps are still open, so their items stay.", J.left);
        scan_now(U.scope);
    }
}

/* The time left. A scan compares with the last scan of this PC, a clean with the work that is done. */
static void time_left(void) {
    double now = (double)plat_ticks_ms() / 1000;
    if (U.P.state != U.run_kind) {
        if (U.run_kind == CLEAN_RUN_SCAN && U.run_start && U.P.last == CLEAN_RUN_SCAN && U.P.result == CLEAN_RES_OK && !hist_scope[0])   /* also a rule can scan a folder */
            db_set_int("clean.scan_ms", (int64_t)(plat_ticks_ms() - U.run_start));
        U.run_kind = U.P.state;
        U.run_start = U.P.state == CLEAN_IDLE ? 0 : plat_ticks_ms();
        U.left = -1;
        U.left_at = now;
    }
    if (!U.run_start) return;
    bare_wake_in(0.5f);
    if (now - U.left_at < 1) return;
    double took = now - (double)U.run_start / 1000, left = -1;
    if (U.P.state == CLEAN_RUN_SCAN) {
        double last = (double)db_get_int("clean.scan_ms", 0) / 1000;
        if (!hist_scope[0] && last > took) left = last - took;
    } else if (U.P.state == CLEAN_RUN_CLEAN || U.P.state == CLEAN_RUN_DRY) {
        CleanModel *m = clean_run_lock(C.run);
        double f = clean_progress(m);
        clean_run_unlock(C.run);
        if (f > 0.01 && f < 1) left = took * (1 - f) / f;
        if (left >= 0 && U.left >= 0) left = 0.6 * (U.left - (now - U.left_at)) + 0.4 * left;   /* a calm number */
        if (left < 0 && U.left >= 0) left = 0;
    }
    U.left = left;
    U.left_at = now;
}

static void left_text(char *out, int cap) {
    char t[64];
    xferstat_left_text(t, (int)sizeof t, U.left);
    snprintf(out, (size_t)cap, "%s%s", t[0] ? ". " : "", t);
}

static void screen_frame(void) {
    clean_pc_frame();
    job_frame();   /* first: it can start a run, and U.P must know that run */
    clean_run_poll(C.run, &U.P);
    time_left();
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
        bool go = U.then_clean;
        U.then_clean = false;
        if (U.P.last == CLEAN_RUN_DRY && U.P.dry_ready) {
            enter_confirm();
            if (go && U.n_mv) confirm_go(false);   /* the user said yes before the Recycle Bin became empty */
        } else U.sheet = SH_NONE;   /* stopped or failed: the status line shows the text */
    }
    if (C.stopped_sheet && U.sheet == SH_NONE && ui_clean_shown()) U.sheet = SH_STOPPED;
}

static void screen_quit(void) {
    clean_pc_quit();
    free(U.left_app);
    plat_atomic_set(&J.stop, 1);
    job_end();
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
    bool slash = len > 0 && U.scope[len - 1] == PLAT_SEP;
    for (int i = 0; i < n; i++) {
        if (!paths[i]) continue;
        if (!plat_path_cmp(paths[i], U.scope)) return true;
        if (plat_path_ncmp(paths[i], U.scope, len) == 0 && (slash || paths[i][len] == PLAT_SEP)) return true;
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

static void view_apply(void);

/* A scan of the folder (NULL: the PC). False when a run works now. */
static bool scan_now(const wchar_t *folder) {
    wchar_t *keep = folder ? w_dup(folder) : NULL;   /* `folder` can be U.scope itself */
    view_apply();   /* before the scan: the first marks follow the level */
    clean_run_set_removed(C.run, U.left_app);   /* a rule can have cleared it since the last scan */
    bool ok = ui_clean_scan(keep);
    bool busy = !ok && clean_run_busy(C.run);
    if (!busy) {
        hist_set_scope(keep);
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

static const uint64_t filter_sizes[] = { 0, 10u << 20, 100u << 20, 1u << 30 };
static const char *const filter_size_texts[] = { "Any size", "10 MB or more", "100 MB or more", "1 GB or more" };
static const int filter_days[] = { 0, 30, 90, 180, 365 };
static const char *const filter_day_texts[] = { "Any age", "Not used for 30 days", "Not used for 90 days", "Not used for 180 days", "Not used for a year" };

/* Seconds since 1970 (UTC): a file time counts 100 ns from 1601. */
static int64_t unix_now(void) { return (int64_t)(plat_time_now() / 10000000ULL) - 11644473600LL; }

static bool filter_on(void) { return U.f_size || U.f_age || U.f_cat[0]; }

static void view_load(void) {
    if (U.view_loaded) return;
    U.view_loaded = true;
    int64_t l = db_get_int("clean.level", CLEAN_LEVEL_FIRST), s = db_get_int("clean.sort", CLEAN_SORT_SIZE),
            b = db_get_int("clean.group_by", CLEAN_BY_CATEGORY);
    U.level = l >= 0 && l < CLEAN_LEVELS ? (CleanLevel)l : CLEAN_LEVEL_FIRST;
    U.sort = s >= 0 && s < CLEAN_SORTS ? (CleanSort)s : CLEAN_SORT_SIZE;
    U.by = b >= 0 && b < CLEAN_BYS ? (CleanBy)b : CLEAN_BY_CATEGORY;
    U.filter[0] = 0;
    U.sel_row_want = -1;
}

/* The view of the screen to the model (each frame; it changes the model only when they differ). */
static void view_apply(void) {
    if (!C.run || C.auto_stage != CLEAN_IDLE) return;
    CleanModel *m = clean_run_lock(C.run);
    m->view.mark_review = !U.left_app;   /* a level marks all that it shows: the button gives the size of the level. What an app left starts with no mark: it can be settings */
    if (m->view.level != U.level) clean_set_level(m, U.level);
    if (m->view.sort != U.sort) clean_set_sort(m, U.sort);
    if (m->view.by != U.by) clean_set_by(m, U.by);
    if (strcmp(m->view.filter, U.filter)) clean_set_filter(m, U.filter);
    if (m->view.min_size != filter_sizes[U.f_size] || m->view.min_days != filter_days[U.f_age] || strcmp(m->view.only, U.f_cat))
        clean_set_limits(m, filter_sizes[U.f_size], filter_days[U.f_age], unix_now(), U.f_cat);
    clean_run_unlock(C.run);
}

static void set_level(CleanLevel l) {
    if (l == U.level) {   /* the level again: all its marks come back */
        if (!C.run || C.auto_stage != CLEAN_IDLE) return;
        CleanModel *m = clean_run_lock(C.run);
        clean_mark_level(m);
        clean_run_unlock(C.run);
        return;
    }
    U.level = l;
    db_set_int("clean.level", l);
    view_apply();
}

void ui_clean_level(int level) {
    view_load();
    if (level < 0 || level >= CLEAN_LEVELS) level = CLEAN_LEVEL_ALL;
    U.level = (CleanLevel)level;
    db_set_int("clean.level", level);
    if (C.run && !clean_run_busy(C.run)) view_apply();
}

static void filter_clear(void) {
    U.f_size = U.f_age = 0;
    U.f_cat[0] = 0;
    view_apply();
}

static void set_sort(CleanSort s) { U.sort = s; db_set_int("clean.sort", s); view_apply(); }
static void set_by(CleanBy b) { U.by = b; db_set_int("clean.group_by", b); view_apply(); }

/* A normal scan again, or a scan for what the app left. */
static bool left_set(const char *name) {
    char *copy = name ? _strdup(name) : NULL;
    if ((name && !copy) || !clean_run_set_removed(C.run, name)) { free(copy); return false; }
    free(U.left_app);
    U.left_app = copy;
    return true;
}

#ifdef _WIN32
static void page_set(CleanPage p) {
    if (U.page == p) return;
    U.page = p;
    U.menu = CM_NONE;
    clean_pc_show(p);
    if (p == CP_FILES && !U.have && U.P.state == CLEAN_IDLE) scan_now(U.scope);   /* the screen opened at a different page */
}
#endif

bool ui_clean_left(const char *name) {
    if (!run() || !ui_clean_shown() || clean_run_busy(C.run) || C.want != CLEAN_IDLE || C.auto_stage != CLEAN_IDLE || !left_set(name)) return false;
    U.level = CLEAN_LEVEL_EXTREME;         /* the level of the leftovers. It is not saved */
    U.filter[0] = 0;
    filter_clear();
    snprintf(U.f_cat, sizeof U.f_cat, "orphan");
    U.page = CP_FILES;
    clean_pc_show(CP_FILES);
    return scan_now(NULL);
}

static void tab_take(Tab *t) {
    if (t == active_tab()) app_show_files();   /* the Editor, the Video editor or Downloads would hide the screen, and so would the Recycle Bin */
    ui_safety_close(t);
    ui_library_close(t);   /* one screen in a tab */
    ui_games_close(t);
    ui_disks_close(t);
    ui_seeds_close(t);
    U.open = true;
    U.tab = t->uid;
    U.nav = t->nav;
    U.menu = CM_NONE;
    sheet_reset();
    app_end_edit();
}

bool ui_clean_page(Tab *t, int page) {
    if (!t || !run()) return false;
    view_load();
    if (C.auto_stage != CLEAN_IDLE) { app_toast("A rule is cleaning. Wait until it finishes."); return false; }
    tab_take(t);
    U.page = (CleanPage)page;
    clean_pc_show(U.page);
    return true;
}

bool ui_clean_open(Tab *t, const wchar_t *folder) {
    if (!t || !run()) return false;
    view_load();
    U.page = CP_FILES;
    clean_pc_close();
    if (U.left_app && left_set(NULL)) { filter_clear(); U.view_loaded = false; view_load(); U.have = false; }
    if (C.auto_stage != CLEAN_IDLE) { app_toast("A rule is cleaning. Wait until it finishes."); return false; }
    if (folder && folder[0]) {
        uint32_t a = plat_attrs(folder);
        if (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY)) { app_toast("Couldn't find that folder."); return false; }
    }
    bool same = U.have && ((!folder && !U.scope) || (folder && U.scope && !plat_path_cmp(folder, U.scope)));
    if (same) {
        if (!clean_run_busy(C.run)) {   /* the result of the earlier scan: remove what is not there now */
            CleanModel *m = clean_run_lock(C.run);
            clean_remove_missing(m, exists_cb, NULL);
            clean_run_unlock(C.run);
        }
    } else if (!scan_now(folder)) {
        return false;
    }
    tab_take(t);
    view_apply();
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
    const char *s = path ? strrchr(path, PLAT_SEPC) : NULL;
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
        const char *b = strchr(p, PLAT_SEPC);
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
    ACT_NONE = 0, ACT_GROUP_OPEN, ACT_GROUP_MARK, ACT_CAT_OPEN, ACT_CAT_MARK, ACT_ITEM_MARK, ACT_KEEP, ACT_ALWAYS, ACT_LOCATE, ACT_UNFILTER
} ActKind;

typedef struct Act {
    ActKind kind;
    int a;
    char id[40];                   /* an item action: the id of the item (an index changes when the worker removes an item) */
    wchar_t *path;                 /* ACT_LOCATE: the full path (malloc) */
} Act;

static void menu_open(UiMenu kind, float x, float y) {
    U.menu = kind;
    U.menu_x = x;
    U.menu_y = y;
    U.menu_frame = U.frame;
}

static void act_run(Act *act) {
    if (act->kind == ACT_NONE) return;
    switch (act->kind) {
    case ACT_UNFILTER: filter_clear(); break;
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
                                       : "Old or leftover items. Check each one before you clean it.";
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
        if (s.right_clicked) { BareVec2 mp = bare_mouse(); U.menu_a = g; menu_open(CM_GROUP, mp.x, mp.y); }
    }
}

static void cat_row(const CleanModel *m, int k, Act *act, bool busy) {
    const CleanCat *c = &m->cats[k];
    const char *name = clean_cat_label(m, k);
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
        if (s.right_clicked) { BareVec2 mp = bare_mouse(); U.menu_a = k; menu_open(CM_HEAD, mp.x, mp.y); }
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
        snprintf(shared, sizeof shared, "Other folders also use %s of these files, so that space isn't freed.", ss);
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
                if (it->level == CLEAN_LEVEL_EXTREME && U.by != CLEAN_BY_LEVEL) {   /* a heavy item: look before you clean it */
                    bare_row(.pad = { 1, 6, 1, 6 }, .radius = 6, .color = L.warn, .align = BARE_CENTER) {
                        bare_text("Extreme", .font = app.font, .size = 11.0f, .weight = BARE_SEMIBOLD, .color = L.on_accent, .nowrap = true);
                    }
                }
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
        if (s.double_clicked && !child) { act->kind = ACT_LOCATE; act->path = w_dup_u8(it->path); }   /* as Explorer: it opens */
        if (s.right_clicked) {
            BareVec2 mp = bare_mouse();
            snprintf(U.sel_id, sizeof U.sel_id, "%s", it->id);
            snprintf(U.menu_id, sizeof U.menu_id, "%s", it->id);
            menu_open(CM_ITEM, mp.x, mp.y);
        }
        if (selected) U.sel_rect = s.rect;
    }
}

typedef struct Snap {
    int n_items, all_items, n_rows, n_marked, unread, results;
    int review_marked, in_use;     /* the marked items of Review first; the items that a program uses (no mark) */
    uint64_t dirs, bytes_seen, marked_size, safe_size, total_size;
    bool scan_done;
    double progress;
} Snap;

static void snapshot(Snap *s) {
    memset(s, 0, sizeof *s);
    CleanModel *m = clean_run_lock(C.run);
    s->n_items = m->groups[CLEAN_SAFE].count + m->groups[CLEAN_REVIEW].count;   /* the items that the view shows */
    s->all_items = m->n_items;
    s->n_rows = m->n_rows;
    s->n_marked = m->n_marked;
    s->marked_size = m->marked_size;
    s->unread = m->unread;
    s->results = m->n_results;
    s->dirs = m->dirs;
    s->bytes_seen = m->bytes_seen;
    s->safe_size = m->groups[CLEAN_SAFE].size;
    s->total_size = m->groups[CLEAN_SAFE].size + m->groups[CLEAN_REVIEW].size;
    s->review_marked = m->groups[CLEAN_REVIEW].n_marked;
    s->in_use = s->n_items - m->groups[CLEAN_SAFE].n_markable - m->groups[CLEAN_REVIEW].n_markable;
    s->scan_done = m->scan_done;
    s->progress = clean_progress(m);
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
        BareState ls = bare_this();
        float lw = ls.rect.w;
        if (lw > 200) U.list_w = lw;
        U.list_y = ls.rect.y;
        U.list_h = ls.rect.h;
        U.list_scroll = ls.scroll.y;
        if (ls.right_clicked && U.menu == CM_NONE) { BareVec2 mp = bare_mouse(); menu_open(CM_LIST, mp.x, mp.y); }
        if (U.sel_row_want >= 0) {   /* a key moved the selection: keep its row in view */
            float y = (float)U.sel_row_want * ROW_H + 2;
            if (y < U.list_scroll) bare_scroll_to(BARE_ID("cl_list"), -1, y, true);
            else if (U.list_h > ROW_H && y + ROW_H > U.list_scroll + U.list_h) bare_scroll_to(BARE_ID("cl_list"), -1, y + ROW_H - U.list_h + 4, true);
            U.sel_row_want = -1;
        }
        if (!m->n_rows && U.have && U.P.state != CLEAN_RUN_SCAN && (sn->scan_done || U.scan_cut) && !problem) {
            bare_column(.width = BARE_GROW, .pad = { 40, 0, 0, 0 }, .align = BARE_CENTER, .gap = 6) {
                if (sn->all_items > 0 && filter_on()) {
                    ui_icon(IC_SEARCH, 28, L.muted);
                    text(U.filter[0] ? "No items match the search and the filter." : "No items match the filter.", L.muted, 0);
                    if (ui_button(BARE_ID("cl_unfilter"), 0, "Clear the filter", true, false).clicked) act.kind = ACT_UNFILTER;
                } else if (sn->all_items > 0 && U.filter[0]) {
                    ui_icon(IC_SEARCH, 28, L.muted);
                    text("No items match the search.", L.muted, 0);
                } else if (sn->all_items > 0) {
                    ui_icon(IC_INFO, 28, L.muted);
                    text("Nothing at this level. Choose a deeper level.", L.muted, 0);
                } else {
                    ui_icon(IC_CHECK, 28, L.muted);
                    text("Nothing to clean here.", L.muted, 0);
                }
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

#ifdef _WIN32
static void page_bar(void) {
    bare_row(.id = BARE_ID("cl_pages"), .gap = 2, .pad = { 2, 2, 2, 2 }, .radius = L.liquid ? 12.0f : 5.0f, .color = L.field, .border = 1,
             .border_color = L.hairline, .a11y = { .role = BARE_ROLE_GROUP, .label = "Page" }) {
        for (int i = 0; i < CP_PAGES; i++) {
            bool on = U.page == (CleanPage)i;
            bare_row(.id = BARE_IDI("cl_page", (uint32_t)i), .height = 26, .pad = { 0, 12, 0, 12 }, .align = BARE_CENTER, .radius = L.liquid ? 10.0f : 4.0f,
                     .color = on ? L.accent : BARE_CLEAR, .hover = { .color = on ? L.accent : L.hover }, .animate = L.fast, .focusable = true,
                     .a11y = { .role = BARE_ROLE_RADIO, .label = clean_page_text((CleanPage)i), .checked = on, .index = i + 1, .count = CP_PAGES }) {
                if (bare_this().clicked) page_set((CleanPage)i);
                bare_text(clean_page_text((CleanPage)i), .font = app.font, .size = 12.5f, .color = on ? L.on_accent : L.text, .nowrap = true);
            }
        }
    }
}
#endif

static void title_bar(bool busy) {
    char title[ADDR_MAX * 3 + 16], full[ADDR_MAX * 3 + 16];
    if (U.scope) {
        char f[ADDR_MAX * 3];
        u8_from_w(f, sizeof f, U.scope, -1);
        size_t l = strlen(f);
        while (l > PLAT_ROOT_LEN && f[l - 1] == PLAT_SEPC) f[--l] = 0;   /* "C:\" keeps its text */
        const char *name = strrchr(f, PLAT_SEPC);
        snprintf(title, sizeof title, "Clean: %s", name && name[1] ? name + 1 : f);
        snprintf(full, sizeof full, "Clean: %s", f);
    } else {
        snprintf(title, sizeof title, "Clean");
        snprintf(full, sizeof full, "Clean");
    }
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .pad = { 8, 10, 4, 14 }) {
        ui_icon(IC_BROOM, 18, L.accent);
        bare_row(.max_width = 260, .clip = true, .a11y = { .role = BARE_ROLE_TEXT, .label = full }) {
            bare_text(title, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                      .ellipsis = true, .shadow = L.text_shadow);
        }
#ifdef _WIN32
        page_bar();
        bare_box(.width = BARE_GROW);
#endif
        if (U.page == CP_FILES) {
            if (ui_button(BARE_ID("cl_rescan"), IC_REFRESH, "Scan again", !busy, false).clicked) scan_now(U.scope);
            if (ui_button(BARE_ID("cl_hist"), IC_HISTORY, "History", true, false).clicked) U.sheet = SH_HISTORY;
            if (ui_button(BARE_ID("cl_kept"), IC_LOCK, "Kept items", true, false).clicked) {
                ui_clean_open_list();
                U.sheet = SH_KEPT;
            }
        }
        if (ui_icon_button(BARE_ID("cl_close"), IC_CLOSE, true, "Close").clicked) close_screen();
    }
}

static const char *const sort_texts[CLEAN_SORTS] = { "Size", "Name", "Oldest first", "App" };
static const char *const by_texts[CLEAN_BYS] = { "Category", "App", "Drive", "Project", "Level" };

/* The levels as one control of five parts. Each part shows the size that the level offers. */
static void level_bar(bool busy) {
    int count[CLEAN_LEVELS];
    uint64_t bytes[CLEAN_LEVELS];
    CleanModel *m = clean_run_lock(C.run);
    clean_level_totals(m, count, bytes);
    clean_run_unlock(C.run);
    bare_row(.id = BARE_ID("cl_levels"), .gap = 2, .pad = { 2, 2, 2, 2 }, .radius = L.liquid ? 12.0f : 5.0f, .color = L.field,
             .border = 1, .border_color = L.hairline, .a11y = { .role = BARE_ROLE_GROUP, .label = "Clean level" }) {
        for (int l = 0; l < CLEAN_LEVELS; l++) {
            bool on = U.level == (CleanLevel)l;
            char sz[32], label[160], tip[200];
            fmt_size(sz, sizeof sz, bytes[l]);
            snprintf(label, sizeof label, "%s, %s", clean_level_text((CleanLevel)l), sz);
            snprintf(tip, sizeof tip, "%s (%d)", clean_level_help((CleanLevel)l), l + 1);
            bare_column(.id = BARE_IDI("cl_lv", (uint32_t)l), .width = 96, .height = 38, .align = BARE_CENTER, .justify = BARE_CENTER,
                        .radius = L.liquid ? 10.0f : 4.0f, .color = on ? L.accent : BARE_CLEAR,
                        .hover = { .color = on ? L.accent : L.hover }, .animate = L.fast, .focusable = !busy,
                        .a11y = { .role = BARE_ROLE_RADIO, .label = label, .checked = on, .disabled = busy, .help = tip }) {
                if (bare_this().clicked && !busy) set_level((CleanLevel)l);
                BareColor tc = on ? L.on_accent : busy ? L.faint : L.text;
                bare_text(clean_level_text((CleanLevel)l), .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = tc,
                          .nowrap = true);
                bare_text(U.have ? sz : "", .font = app.font, .size = 11.0f, .color = on ? L.on_accent : L.muted, .nowrap = true);
            }
        }
    }
}

static void view_bar(const Snap *sn, bool busy) {
    bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER, .pad = { 2, 14, 4, 14 }) {
        level_bar(busy);
        /* what the level offers */
        bool ex = U.have && sn->review_marked > 0;
        char line[400];
        if (ex)
            snprintf(line, sizeof line, "%s The items under \"Review first\" are marked too, so check them before you clean.",
                     clean_level_help(U.level));
        else snprintf(line, sizeof line, "%s", clean_level_help(U.level));
        if (U.have && U.level < CLEAN_LEVEL_ALL) {   /* what a deeper level adds */
            int count[CLEAN_LEVELS];
            uint64_t bytes[CLEAN_LEVELS];
            CleanModel *m = clean_run_lock(C.run);
            clean_level_totals(m, count, bytes);
            clean_run_unlock(C.run);
            for (int l = U.level + 1; l < CLEAN_LEVELS; l++)
                if (bytes[l] > bytes[U.level]) {
                    char sz[32];
                    fmt_size(sz, sizeof sz, bytes[l] - bytes[U.level]);
                    size_t ln = strlen(line);
                    snprintf(line + ln, sizeof line - ln, " %s adds %s (%d).", clean_level_text((CleanLevel)l), sz, l + 1);
                    break;
                }
        }
        bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER) {
            ui_icon(ex ? IC_WARN : IC_INFO, 13, ex ? L.warn : L.muted);
            bare_column(.width = BARE_GROW) {
                bare_text(line, .font = app.font, .size = 12.0f, .color = ex ? L.warn : L.muted, .shadow = L.text_shadow);
            }
        }
    }
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .pad = { 2, 14, 2, 14 }) {
        BareBox fb = { .padding = 8, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline };
        bare_row(.width = BARE_GROW, .align = BARE_CENTER) {
            BareState f = bare_input(U.filter, sizeof U.filter, .id = BARE_ID("cl_filter"), .style = &fb, .width = BARE_GROW,
                                     .caret = L.accent, .placeholder = "Search the list (Ctrl+F)", .label = "Search the list");
            if (f.changed) view_apply();
        }
        if (U.filter[0] && ui_icon_button(BARE_ID("cl_filter_x"), IC_CLOSE, true, "Clear the search").clicked) {
            U.filter[0] = 0;
            view_apply();
        }
        char b1[64], b2[64], b3[200] = "Filter";
        if (filter_on())   /* the button tells what the list hides */
            snprintf(b3, sizeof b3, "%s%s%s%s%s", U.f_size ? filter_size_texts[U.f_size] : "", U.f_size && (U.f_age || U.f_cat[0]) ? ", " : "",
                     U.f_age ? filter_day_texts[U.f_age] : "", U.f_age && U.f_cat[0] ? ", " : "", U.f_cat[0] ? clean_category_text(U.f_cat) : "");
        BareState lb = ui_button(BARE_ID("cl_limit"), IC_FILTER, b3, true, false);
        if (lb.clicked) menu_open(CM_FILTER, lb.rect.x, lb.rect.y + lb.rect.h + 4);
        snprintf(b1, sizeof b1, "Sort: %s", sort_texts[U.sort]);
        snprintf(b2, sizeof b2, "Group by: %s", by_texts[U.by]);
        BareState sb = ui_button(BARE_ID("cl_sort"), IC_SORT, b1, true, false);
        if (sb.clicked) menu_open(CM_SORT, sb.rect.x, sb.rect.y + sb.rect.h + 4);
        BareState gb = ui_button(BARE_ID("cl_by"), IC_LIST, b2, true, false);
        if (gb.clicked) menu_open(CM_BY, gb.rect.x, gb.rect.y + gb.rect.h + 4);
        BareState mb = ui_button(BARE_ID("cl_marks"), IC_CHECK, "Select", !busy && U.have, false);
        if (mb.clicked) menu_open(CM_MARKS, mb.rect.x, mb.rect.y + mb.rect.h + 4);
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
        char lt[80];
        left_text(lt, (int)sizeof lt);
        snprintf(line, sizeof line, sn->dirs == 1 ? "Scanning" ELL " %llu folder, %s%s" : "Scanning" ELL " %llu folders, %s%s",
                 (unsigned long long)sn->dirs, sz, lt);
        c = L.muted;
    } else if (run_clean) {
        char lt[80];
        left_text(lt, (int)sizeof lt);
        if (U.P.stopping) snprintf(line, sizeof line, "Stopping after the items in work" ELL);
        else snprintf(line, sizeof line, "Cleaning" ELL " %d of %d%s", sn->results, U.clean_total, lt);
        frac = (float)sn->progress;
        c = L.muted;
    } else if (ui_clean_problem_text(line, (int)sizeof line)) {
        c = L.danger;
    } else if (U.have && sn->n_items > 0) {
        fmt_size(sz, sizeof sz, sn->total_size);
        fmt_size(sz2, sizeof sz2, sn->safe_size);
        char cnt[32];
        count_text(cnt, sizeof cnt, sn->n_items);
        int ln = snprintf(line, sizeof line, "%s, %s. %s is safe to clean.", cnt, sz, sz2);
        if (sn->in_use > 0 && ln > 0 && ln < (int)sizeof line)   /* why the button has fewer items than the list */
            snprintf(line + ln, sizeof line - (size_t)ln, sn->in_use == 1 ? " %d item is in use." : " %d items are in use.", sn->in_use);
    }
    if (!run_scan && !run_clean) {
        if (sn->unread > 0) snprintf(extra, sizeof extra, sn->unread == 1 ? "%d folder couldn't be read." : "%d folders couldn't be read.", sn->unread);
        if (U.scan_cut) {
            size_t l = strlen(extra);
            snprintf(extra + l, sizeof extra - l, "%sThe scan stopped early, so the list isn't complete.", l ? " " : "");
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
        } else if (U.have && sn->in_use > 0 && U.P.state == CLEAN_IDLE && !J.th) {
            if (ui_button(BARE_ID("cl_apps"), 0, "Close the apps" ELL, true, false).clicked) U.sheet = SH_APPS;
        }
    }
}

/* The space of each heading as one bar, with a legend. A click on a part goes to its heading. */
static const BareColor *bar_colors(void) {
    static BareColor c[8];
    c[0] = BARE_RGBA(0x2a, 0x9d, 0x8f, 255); c[1] = BARE_RGBA(0xe7, 0x6f, 0x51, 255); c[2] = BARE_RGBA(0x45, 0x7b, 0x9d, 255);
    c[3] = BARE_RGBA(0xe9, 0xc4, 0x6a, 255); c[4] = BARE_RGBA(0x9b, 0x5d, 0xe5, 255); c[5] = BARE_RGBA(0x6a, 0x99, 0x4e, 255);
    c[6] = BARE_RGBA(0xd6, 0x4f, 0x8c, 255); c[7] = BARE_RGBA(0x8d, 0x99, 0xae, 255);
    return c;
}

static void space_bar(void) {
    enum { MAXP = 8 };
    char name[MAXP][160];
    uint64_t size[MAXP], total = 0, rest = 0;
    int cat[MAXP], np = 0;
    CleanModel *m = clean_run_lock(C.run);
    /* the headings with the most bytes (the two groups together); the rest is one part */
    for (int k = 0; k < m->n_cats; k++) {
        if (m->cats[k].size == 0 || m->cats[k].count == 0) continue;
        total += m->cats[k].size;
        uint64_t sz = m->cats[k].size;
        int at = np;
        for (int j = 0; j < np; j++) if (sz > size[j]) { at = j; break; }
        if (at >= MAXP - 1) { rest += sz; continue; }
        if (np == MAXP - 1) { rest += size[np - 1]; np--; }
        for (int j = np; j > at; j--) { size[j] = size[j - 1]; cat[j] = cat[j - 1]; memcpy(name[j], name[j - 1], sizeof name[j]); }
        size[at] = sz;
        cat[at] = k;
        snprintf(name[at], sizeof name[at], "%s%s", clean_cat_label(m, k), m->cats[k].group == CLEAN_REVIEW ? " (review)" : "");
        np++;
    }
    int go = -1;
    clean_run_unlock(C.run);
    if (total == 0 || np == 0) return;
    const BareColor *pc = bar_colors();
    bare_column(.width = BARE_GROW, .gap = 5, .pad = { 0, 14, 6, 14 }, .a11y = { .role = BARE_ROLE_GROUP, .label = "Space by heading" }) {
        bare_stack(.id = BARE_ID("cl_bars"), .width = BARE_GROW, .height = 8, .radius = 4, .clip = true, .color = L.field) {
            float bw = bare_this().rect.w, x = 0;   /* absolute parts: they never make the page wider */
            for (int i = 0; i < np && bw > 0; i++) {
                float w = bw * (float)((double)size[i] / (double)total);
                if (w < 2) w = 2;
                if (bare_box(.id = BARE_IDI("cl_bar", (uint32_t)i), .position = BARE_ABSOLUTE, .x = x, .y = 0, .width = w,
                             .height = 8, .color = pc[i % 8]).clicked) go = cat[i];
                x += w;
            }
        }
        bare_row(.width = BARE_GROW, .gap = 14, .scroll = BARE_SCROLL_X, .align = BARE_CENTER) {   /* never wider than the page */
            for (int i = 0; i < np; i++) {
                char sz[32], lab[220];
                fmt_size(sz, sizeof sz, size[i]);
                snprintf(lab, sizeof lab, "%s %s", name[i], sz);
                bare_row(.id = BARE_IDI("cl_leg", (uint32_t)i), .gap = 5, .align = BARE_CENTER, .radius = 4, .pad = { 1, 4, 1, 4 },
                         .hover = { .color = L.hover }, .a11y = { .role = BARE_ROLE_BUTTON, .label = lab }) {
                    if (bare_this().clicked) go = cat[i];
                    bare_box(.width = 9, .height = 9, .radius = 2, .color = pc[i % 8]);
                    small(lab, L.muted);
                }
            }
            if (rest > 0) {
                char sz[32], lab[64];
                fmt_size(sz, sizeof sz, rest);
                snprintf(lab, sizeof lab, "Other %s", sz);
                small(lab, L.faint);
            }
        }
    }
    if (go >= 0) {   /* open the heading and its group, then show its row */
        m = clean_run_lock(C.run);
        if (go < m->n_cats) {
            m->groups[m->cats[go].group].open = true;
            m->cats[go].open = true;
            clean_rows_build(m);
            for (int k = 0; k < m->n_rows; k++)
                if (m->rows[k].kind == CLEAN_ROW_CATEGORY && m->rows[k].cat == go) { U.sel_row_want = k; break; }
        }
        clean_run_unlock(C.run);
    }
}

static void bin_line(void) {
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .pad = { 0, 14, 6, 14 }) {
        ui_icon(IC_INFO, 13, L.muted);
        bare_row(.width = BARE_GROW, .clip = true) {
            small(delete_on() ? "What apps make again is deleted permanently. Other items go to the " W_BIN "."
                              : "Cleaned items go to the " W_BIN ". Disk space comes back when you empty it.", L.muted);
        }
        if (ui_button(BARE_ID("cl_bin"), IC_DELETE, "Open " W_BIN, true, false).clicked) ui_cmd(UC_RECYCLE, active_tab());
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
    char drives[400] = "";
    if (sn->n_marked > 0) {
        char d[8][CLEAN_DRIVE];
        uint64_t b[8];
        CleanModel *m = clean_run_lock(C.run);
        int nd = clean_drive_totals(m, d, b, 8);
        clean_run_unlock(C.run);
        size_t l = 0;
        for (int i = 0; i < nd && l < sizeof drives - 60; i++) {
            char ds[32], fs[32] = "";
            fmt_size(ds, sizeof ds, b[i]);
            bool net = !d[i][0];
            if (!net) {   /* the free space of the drive now (a cache: it changes slowly) */
                static char c_drive[8][CLEAN_DRIVE];
                static uint64_t c_free[8], c_at[8];
                int slot = -1;
                for (int k = 0; k < 8; k++) if (!strcmp(c_drive[k], d[i])) { slot = k; break; }
                if (slot < 0) { for (int k = 0; k < 8; k++) if (!c_drive[k][0]) { slot = k; break; } }
                if (slot < 0) slot = 0;
                uint64_t now = plat_ticks_ms();
                if (strcmp(c_drive[slot], d[i]) || now - c_at[slot] > 3000) {
                    wchar_t root[CLEAN_DRIVE + 2];
                    int rn = w_from_u8(root, CLEAN_DRIVE, d[i], -1);
                    if (rn == 2 && PLAT_ROOT_LEN == 3) { root[2] = PLAT_SEP; root[3] = 0; }      /* "C:" */
                    uint64_t avail = 0;
                    c_free[slot] = plat_disk_space(root, &avail, NULL, NULL) ? avail : 0;
                    c_at[slot] = now;
                    snprintf(c_drive[slot], sizeof c_drive[slot], "%s", d[i]);
                }
                if (c_free[slot]) {
                    char f2[32];
                    fmt_size(f2, sizeof f2, c_free[slot]);
                    snprintf(fs, sizeof fs, " (%s free)", f2);
                }
            }
            l += (size_t)snprintf(drives + l, sizeof drives - l, "%s%s on %s%s", i ? ", " : "Frees ", ds,
                                  net ? "network folders" : d[i], fs);
            if (l >= sizeof drives) l = sizeof drives - 1;   /* long mount paths */
        }
        if (l) snprintf(drives + l, sizeof drives - l, delete_on() ? "." : " after you empty the " W_BIN ".");
    }
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .justify = BARE_END, .pad = { 8, 14, 10, 14 }) {
        bare_row(.width = BARE_GROW, .clip = true) { if (drives[0]) small(drives, L.muted); }
        if (ui_button(BARE_ID("cl_clean"), IC_BROOM, label, can, can).clicked) check_now();
    }
}

/* The dry run of the marked items, with its sheet. */
static void check_now(void) {
    CleanModel *m = clean_run_lock(C.run);
    int n = m->n_marked;
    clean_run_unlock(C.run);
    if (n <= 0 || !ui_clean_dry_run()) return;
    U.check_count = n;
    U.sheet = SH_CHECK;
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
            if (l >= sizeof meta) l = sizeof meta - 1;
            if (it->rule && it->rule[0]) l += (size_t)snprintf(meta + l, sizeof meta - l, "%sRule: %s", l ? ", " : "", it->rule);
            if (l >= sizeof meta) l = sizeof meta - 1;
            if (it->shared > 0) {
                char ss[32];
                fmt_size(ss, sizeof ss, it->shared);
                snprintf(meta + l, sizeof meta - l, "%sOther folders also use %s of these files, so that space isn't freed.", l ? ". " : "", ss);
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

/* The scan looks for what one app left (ui_clean_left). */
static void left_bar(bool busy) {
    if (!U.left_app) return;
    char s[300];
    snprintf(s, sizeof s, "Folders that %s left. Check each one before you clean.", U.left_app);
    bare_row(.id = BARE_ID("cl_left"), .width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .pad = { 2, 14, 2, 14 }) {
        ui_icon(IC_INFO, 13, L.accent);
        text(s, L.text, 0);
        if (ui_button(BARE_ID("cl_left_all"), 0, "Show everything", !busy, false).clicked && left_set(NULL)) {
            filter_clear();
            U.view_loaded = false;         /* the saved level comes back */
            view_load();
            scan_now(U.scope);
        }
    }
}

static void screen_body(void) {
    U.frame++;
    view_apply();
    Snap sn;
    snapshot(&sn);
    bool busy = U.P.state != CLEAN_IDLE || C.want != CLEAN_IDLE;
    /* the primary button also works while a queue (feedback) runs: the dry run waits for it */
    bool run_busy = U.P.state == CLEAN_RUN_SCAN || U.P.state == CLEAN_RUN_DRY || U.P.state == CLEAN_RUN_CLEAN || C.want != CLEAN_IDLE;
    title_bar(busy);
    if (U.page != CP_FILES) { clean_pc_body(U.page); return; }
    left_bar(busy);
    view_bar(&sn, run_busy);
    status_line(&sn);
    if (U.have && sn.n_items > 0) space_bar();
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
                .glass = L.glass_panel, .color = L.panel, .border = 1, .border_color = L.panel_edge,
                .shadow = L.panel_shadow, .animate = L.panel_anim, .pad = { 6, 4, 4, 4 },
                .a11y = { .role = BARE_ROLE_PANE, .label = label }) {
        screen_body();
    }
}

/* The row of the selected item in m->rows, -1 when it has none. */
static int sel_row(const CleanModel *m) {
    if (!U.sel_id[0]) return -1;
    for (int k = 0; k < m->n_rows; k++)
        if (m->rows[k].kind == CLEAN_ROW_ITEM && !strcmp(m->items[m->rows[k].item]->id, U.sel_id)) return k;
    return -1;
}

/* Moves the selection over the item rows: dir -1 or +1 one row, -2 the first, +2 the last, -10 or +10 a page. */
static void sel_move(int dir) {
    CleanModel *m = clean_run_lock(C.run);
    int n = m->n_rows, cur = sel_row(m), want = -1;
    int page = U.list_h > ROW_H ? (int)(U.list_h / ROW_H) - 1 : 8;
    if (page < 1) page = 1;
    if (dir == -2 || (cur < 0 && dir < 0)) { for (int k = 0; k < n; k++) if (m->rows[k].kind == CLEAN_ROW_ITEM) { want = k; break; } }
    else if (dir == 2 || (cur < 0 && dir > 0)) {
        if (dir == 2) { for (int k = n - 1; k >= 0; k--) if (m->rows[k].kind == CLEAN_ROW_ITEM) { want = k; break; } }
        else { for (int k = 0; k < n; k++) if (m->rows[k].kind == CLEAN_ROW_ITEM) { want = k; break; } }
    } else {
        int step = dir > 0 ? 1 : -1, left = dir == 10 || dir == -10 ? page : 1;
        for (int k = cur + step; k >= 0 && k < n && left > 0; k += step)
            if (m->rows[k].kind == CLEAN_ROW_ITEM) { want = k; left--; }
        if (want < 0) want = cur;
    }
    if (want >= 0) {
        snprintf(U.sel_id, sizeof U.sel_id, "%s", m->items[m->rows[want].item]->id);
        U.sel_row_want = want;
    }
    clean_run_unlock(C.run);
}

static bool busy_now(void) { return U.P.state != CLEAN_IDLE || C.want != CLEAN_IDLE; }

static void marks_toast(int changed, const char *what) {
    char cnt[32];
    count_text(cnt, sizeof cnt, changed);
    if (changed == 0) app_toast("No marks changed.");
    else app_toast("%s: %s changed.", what, cnt);
}

/* Esc closes the screen (the sheets take Esc themselves), F5 scans again. The other keys: see the wording note. */
bool ui_clean_keys(void) {
    if (!ui_clean_shown() || U.sheet != SH_NONE || U.menu != CM_NONE) return false;
    bool ctrl = bare_key_down(BARE_KEY_CTRL), shift = bare_key_down(BARE_KEY_SHIFT), alt = bare_key_down(BARE_KEY_ALT);
    if (clean_pc_sheet_open()) return false;
    bool busy = busy_now();
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { close_screen(); return true; }
    if (U.page != CP_FILES) return clean_pc_keys(U.page);
    if (bare_key_pressed(BARE_KEY_F5)) {
        if (U.P.state == CLEAN_IDLE) scan_now(U.scope);
        return true;
    }
    if (ctrl && bare_key_pressed(BARE_KEY_F)) { bare_focus(BARE_ID("cl_filter")); return true; }
    if (ctrl && bare_key_pressed(BARE_KEY_A)) {
        if (busy) return true;
        CleanModel *m = clean_run_lock(C.run);
        int n = clean_mark_visible(m, !shift);
        clean_run_unlock(C.run);
        marks_toast(n, shift ? "Unmark all" : "Mark all");
        return true;
    }
    if (ctrl && bare_key_pressed(BARE_KEY_I)) {
        if (busy) return true;
        CleanModel *m = clean_run_lock(C.run);
        int n = clean_mark_invert(m);
        clean_run_unlock(C.run);
        marks_toast(n, "Invert the marks");
        return true;
    }
    if (!ctrl && !alt) {   /* 1 to 5: the levels */
        for (int l = 0; l < CLEAN_LEVELS; l++)
            if (bare_key_pressed((int)BARE_KEY_1 + l)) { if (!busy) set_level((CleanLevel)l); return true; }
    }
    if (bare_key_pressed(BARE_KEY_DOWN)) { sel_move(1); return true; }
    if (bare_key_pressed(BARE_KEY_UP)) { sel_move(-1); return true; }
    if (bare_key_pressed(BARE_KEY_HOME)) { sel_move(-2); return true; }
    if (bare_key_pressed(BARE_KEY_END)) { sel_move(2); return true; }
    if (bare_key_pressed(BARE_KEY_PAGE_DOWN)) { sel_move(10); return true; }
    if (bare_key_pressed(BARE_KEY_PAGE_UP)) { sel_move(-10); return true; }
    if (!ctrl && !alt && bare_key_pressed(BARE_KEY_H)) { U.sheet = SH_HISTORY; return true; }
    if (!U.sel_id[0]) return false;
    /* the keys of the selected item */
    char path[2048] = "";
    bool marked = false, blocked = false;
    int index = -1;
    {
        CleanModel *m = clean_run_lock(C.run);
        index = clean_find_id(m, U.sel_id);
        if (index >= 0) {
            snprintf(path, sizeof path, "%s", m->items[index]->path);
            marked = m->items[index]->marked;
            blocked = m->items[index]->n_blocked > 0;
        }
        clean_run_unlock(C.run);
    }
    if (index < 0) { U.sel_id[0] = 0; return false; }
    if (bare_key_pressed(BARE_KEY_SPACE)) {
        if (!busy && !blocked) {
            CleanModel *m = clean_run_lock(C.run);
            int i = clean_find_id(m, U.sel_id);
            if (i >= 0) clean_mark_item(m, i, !marked);
            clean_run_unlock(C.run);
        }
        return true;
    }
    if (bare_key_pressed(BARE_KEY_ENTER)) {
        Act a = { .kind = ACT_LOCATE, .path = w_dup_u8(path) };
        act_run(&a);
        return true;
    }
    if (ctrl && bare_key_pressed(BARE_KEY_C)) { bare_set_clipboard(path); app_toast("Path copied"); return true; }
    if ((shift && bare_key_pressed(BARE_KEY_F10)) || ui_menu_key()) {
        snprintf(U.menu_id, sizeof U.menu_id, "%s", U.sel_id);
        menu_open(CM_ITEM, U.sel_rect.x + 60, U.sel_rect.y + U.sel_rect.h - 4);
        return true;
    }
    if (bare_key_pressed(BARE_KEY_I) && !ctrl) {
        snprintf(U.why_id, sizeof U.why_id, "%s", U.sel_id);
        U.sheet = SH_WHY;
        return true;
    }
    if (bare_key_pressed(BARE_KEY_K) && !ctrl) {
        if (shift) ui_clean_always_keep(index);
        else ui_clean_keep(index);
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
                    .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,      \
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
    char lt[64];
    xferstat_left_text(lt, (int)sizeof lt, U.left);
    SHEET("cl_check", "Checking", 420) {
        sheet_title(IC_BROOM, line, L.accent);
        if (lt[0]) para(lt, L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("cl_check_cancel"), 0, "Cancel", true, false).clicked || esc) {
                U.then_clean = false;   /* also when the check ends before it sees the stop */
                ui_clean_stop();
            }
        }
    }
}

/* Move: only a click starts the clean. Enter and Space (on a button that has the focus) do not. */
static void confirm_sheet(bool esc) {
    bool none = U.n_mv == 0;
    const char *title = none && !U.n_full ? "Nothing can be cleaned" : U.n_del || U.n_full ? "Clean these items?" : "Move to " W_BIN "?";
    bool close = esc, move = false, admin = false, empty = false;
    int other = -1;
    SHEET("cl_confirm", title, 620) {
        CleanModel *m = clean_run_lock(C.run);
        sheet_title(none && !U.n_full ? IC_WARN : IC_BROOM, title, none && !U.n_full ? L.warn : L.accent);
        if (!none) {
            char cnt[32], sz[32], line[300], stay[32];
            count_text(cnt, sizeof cnt, U.n_mv);
            fmt_size(sz, sizeof sz, U.mv_bytes);
            if (U.n_del) {
                char dc[32], ds[32];
                count_text(dc, sizeof dc, U.n_del);
                fmt_size(ds, sizeof ds, U.del_bytes);
                snprintf(line, sizeof line, U.n_del == 1 ? "%s, %s, will be deleted permanently. An app makes it again when it needs it."
                                                        : "%s, %s, will be deleted permanently. Apps make them again when they need them.", dc, ds);
                para(line, L.text);
                count_text(cnt, sizeof cnt, U.n_mv - U.n_del);
                fmt_size(sz, sizeof sz, U.mv_bytes - U.del_bytes);
                snprintf(line, sizeof line, "%s, %s, will move to the " W_BIN ". You can undo that part.", cnt, sz);
                if (U.n_mv == U.n_del) line[0] = 0;
            } else if (U.n_stay) {
                count_text(stay, sizeof stay, U.n_stay);
                snprintf(line, sizeof line, "%s, %s, will move to the " W_BIN ". %s will stay.", cnt, sz, stay);
            } else {
                snprintf(line, sizeof line, "%s, %s, will move to the " W_BIN ". You can undo this.", cnt, sz);
            }
            if (line[0]) para(line, L.muted);
            if (U.n_mv > U.n_del) para("The space comes back when you empty the " W_BIN ".", L.muted);
            if (U.mv_review) {
                count_text(cnt, sizeof cnt, U.mv_review);
                fmt_size(sz, sizeof sz, U.mv_review_bytes);
                snprintf(line, sizeof line, U.mv_review == 1 ? "%s, %s, is from \"Review first\". Check it before you clean."
                                                             : "%s, %s, are from \"Review first\". Check them before you clean.", cnt, sz);
                para(line, L.warn);
            }
            if (U.mv_folded == 1)
                para("1 folder has a very long path. Conqueror packs it before the move and unpacks it when you undo.", L.muted);
            else if (U.mv_folded > 1) {
                snprintf(line, sizeof line, "%d folders have very long paths. Conqueror packs them before the move and unpacks them when you undo.", U.mv_folded);
                para(line, L.muted);
            }
            bare_text(U.n_del ? "Will go" : "Will move", .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
            int rows = U.n_mv < 6 ? U.n_mv : 6;
            bare_column(.id = BARE_ID("cl_mv_list"), .width = BARE_GROW, .height = (float)(rows * SROW_H), .scroll = BARE_SCROLL_Y,
                        .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline,
                        .a11y = { .role = BARE_ROLE_LIST, .label = U.n_del ? "Will go" : "Will move" }) {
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
                    if (r->error && r->error[0] && clean_why_detail(r->why)) {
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
#ifdef _WIN32
        bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER) {
            static const char *const what[] = { "Nothing", "Safe items", "All that apps make again" };
            para("Delete permanently:", L.muted);
            for (int i = 0; i < 3; i++)
                if (ui_button(BARE_IDI("cl_confirm_other", (uint32_t)i), 0, what[i], true, i == delete_on()).clicked && i != delete_on()) other = i;
        }
#endif
        if (U.n_full) {
            char cnt[32], sz[32], line[400], dr[80] = "";
            count_text(cnt, sizeof cnt, U.n_full);
            fmt_size(sz, sizeof sz, U.full_bytes);
            for (int d = 0; d < 26; d++)
                if (U.full_drives >> d & 1) {
                    size_t l = strlen(dr);
                    snprintf(dr + l, sizeof dr - l, "%s%c:", l ? ", " : "", 'A' + d);
                }
            snprintf(line, sizeof line, U.n_full == 1 ? "%s, %s, needs space in the " W_BIN " of %s, and it is full. \"Empty and clean\" first deletes all that is in it. You can't undo that."
                                                         : "%s, %s, need space in the " W_BIN " of %s, and it is full. \"Empty and clean\" first deletes all that is in it. You can't undo that.",
                     cnt, sz, dr);
            para(line, L.warn);
        }
        if (U.n_admin && !U.n_del) {
            char cnt[32], sz[32], line[300];
            count_text(cnt, sizeof cnt, U.n_admin);
            fmt_size(sz, sizeof sz, U.admin_bytes);
            snprintf(line, sizeof line, "%s, %s, can move only with administrator rights." W_CLEAN_ADMIN, cnt, sz);
            para(line, L.muted);
        }
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (U.n_full) {
                BareState b = ui_button(BARE_ID("cl_confirm_empty"), IC_DELETE, "Empty and clean", true, none);
                if (b.clicked && !bare_key_pressed(BARE_KEY_ENTER) && !bare_key_pressed(BARE_KEY_SPACE)) empty = true;
            }
            if (U.n_admin && !U.n_del && W_CLEAN_ADMIN[0]) {
                BareState b = ui_button(BARE_ID("cl_confirm_admin"), IC_SHIELD, none ? "Move as administrator" : "Move all as administrator", true, false);
                if (b.clicked && !bare_key_pressed(BARE_KEY_ENTER) && !bare_key_pressed(BARE_KEY_SPACE)) move = admin = true;
            }
            if (none) {
                if (ui_button(BARE_ID("cl_confirm_close"), 0, "Close", true, !U.n_full).clicked) close = true;
            } else {
                if (ui_button(BARE_ID("cl_confirm_no"), 0, "Cancel", true, false).clicked) close = true;
                BareState b = ui_button(BARE_ID("cl_confirm_yes"), IC_BROOM, U.n_del ? "Clean" : "Move", true, true);
                if (b.clicked && !bare_key_pressed(BARE_KEY_ENTER) && !bare_key_pressed(BARE_KEY_SPACE)) move = true;
            }
        }
    }
    if (move) {
        confirm_go(admin);
    } else if (empty) {
        J.drives = U.full_drives;
        sheet_reset();
        if (job_start(true)) U.sheet = SH_WORK;
    } else if (other >= 0) {   /* the other way for the safe items: check again, because the space counts in another way */
        db_set_int("clean.delete", other);
        sheet_reset();
        check_now();
    } else if (close) {
        sheet_reset();
    }
}

/* The apps that keep items from a clean. Only a click closes them. */
static void apps_sheet(bool esc) {
    static char names[APPS_MAX][CLEAN_APP_CAP];
    int items = 0;
    uint64_t bytes = 0;
    CleanModel *m = clean_run_lock(C.run);
    int n = clean_blocking_apps(m, names, APPS_MAX, &items, &bytes);
    clean_run_unlock(C.run);
    if (!n) { U.sheet = SH_NONE; return; }
    bool close = esc, go = false;
    SHEET("cl_apps_sheet", "Close these apps?", 460) {
        char cnt[32], sz[32], line[300];
        sheet_title(IC_BROOM, "Close these apps?", L.accent);
        count_text(cnt, sizeof cnt, items);
        fmt_size(sz, sizeof sz, bytes);
        snprintf(line, sizeof line, items == 1 ? "%s, %s, is in use by the apps below." : "%s, %s, are in use by the apps below.", cnt, sz);
        para(line, L.muted);
        for (int i = 0; i < n; i++) para(names[i], L.text);
        para("Save your work first. An app can ask you to save, and then it stays open until you answer.", L.warn);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("cl_apps_no"), 0, "Cancel", true, false).clicked) close = true;
            BareState b = ui_button(BARE_ID("cl_apps_yes"), 0, "Close and scan again", true, true);
            if (b.clicked && !bare_key_pressed(BARE_KEY_ENTER) && !bare_key_pressed(BARE_KEY_SPACE)) go = true;
        }
    }
    if (go) {
        memcpy(J.names, names, sizeof names);
        J.n = n;
        U.sheet = job_start(false) ? SH_WORK : SH_NONE;
    } else if (close) U.sheet = SH_NONE;
}

static void work_sheet(bool esc) {
    const char *t = J.empty ? "Emptying the " W_BIN ELL : "Closing the apps" ELL;
    SHEET("cl_work", t, 420) {
        sheet_title(IC_BROOM, t, L.accent);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("cl_work_stop"), 0, "Cancel", !plat_atomic_get(&J.stop), false).clicked || esc) plat_atomic_set(&J.stop, 1);
        }
    }
}

static void stopped_sheet(bool esc) {
    char body[400], detail[1400], cnt[32];
    int del = C.stopped_del, moved = C.stopped_done - del;
    count_text(cnt, sizeof cnt, moved || !del ? moved : del);
    if (!del) snprintf(body, sizeof body, "The cleanup stopped because a check after a move failed. %s %s in the " W_BIN ".", cnt, moved == 1 ? "is" : "are");
    else if (!moved) snprintf(body, sizeof body, "The cleanup stopped because a check after a move failed. %s %s deleted permanently.", cnt, del == 1 ? "was" : "were");
    else snprintf(body, sizeof body, "The cleanup stopped because a check after a move failed. %s %s in the " W_BIN ", and %d %s deleted permanently.", cnt,
                  moved == 1 ? "is" : "are", del, del == 1 ? "was" : "were");
    snprintf(detail, sizeof detail, "\"%s\": %s", C.stopped_name, C.stopped_text);
    bool close = esc, bin = false;
    SHEET("cl_stopped", "Cleanup stopped", 520) {
        sheet_title(IC_WARN, "Cleanup stopped", L.warn);
        para(body, L.text);
        para(detail, L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("cl_stopped_bin"), IC_DELETE, "Open " W_BIN, true, false).clicked) bin = true;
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
        para("Clean never offers these items or anything in them.", L.muted);
        CleanModel *m = clean_run_lock(C.run);
        int n = m->n_excludes;
        if (!n && U.P.state == CLEAN_IDLE) {
            bare_column(.width = BARE_GROW, .pad = { 12, 0, 12, 0 }, .align = BARE_CENTER) { text("The list is empty.", L.muted, 0); }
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

/* ---- the menus ---- */

static bool menu_row(BareId id, const char *label, bool enabled, bool checked) {
    bool c = false;
    bare_row(.id = id, .width = BARE_GROW, .height = 30, .pad = { 0, 14, 0, 10 }, .gap = 8, .align = BARE_CENTER,
             .radius = L.liquid ? 10.0f : 4.0f, .hover = { .color = enabled ? L.hover : BARE_CLEAR }, .animate = L.fast,
             .a11y = { .role = BARE_ROLE_MENU_ITEM, .label = label, .checked = checked, .disabled = !enabled }) {
        c = bare_this().clicked && enabled;
        bare_stack(.width = 16, .height = 16, .align = BARE_CENTER, .passthrough = true) {
            if (checked) ui_icon(IC_CHECK, 12, L.accent);
        }
        bare_text(label, .font = app.font, .size = L.font, .color = enabled ? L.text : L.faint, .nowrap = true);
    }
    return c;
}

static void menu_line(void) { bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline, .passthrough = true); }

enum {
    MA_NONE = 0, MA_MARK, MA_SHOW, MA_OPEN, MA_COPY_PATH, MA_COPY_LINE, MA_WHY, MA_KEEP, MA_ALWAYS, MA_MARK_APP, MA_UNMARK_APP,
    MA_SCAN_PARENT, MA_SCAN_ITEM, MA_OPEN_PROJECT, MA_HEAD_MARK, MA_HEAD_UNMARK, MA_HEAD_TOGGLE, MA_EXPAND_ALL, MA_COLLAPSE_ALL,
    MA_OPEN_HEAD, MA_GROUP_MARK, MA_GROUP_UNMARK, MA_GROUP_TOGGLE, MA_RESCAN, MA_MARK_ALL, MA_UNMARK_ALL, MA_INVERT,
    MA_MARK_SAFE, MA_OLDER_30, MA_OLDER_90, MA_OLDER_180, MA_COPY_LIST, MA_KEPT, MA_BIN, MA_TREE, MA_TERMINAL,
    MA_MARK_PROJECT, MA_UNMARK_PROJECT, MA_HISTORY, MA_RULE, MA_CSV, MA_JSON, MA_UNFILTER, MA_SORT0 = 100, MA_BY0 = 200, MA_FSIZE0 = 300, MA_FAGE0 = 400, MA_FCAT0 = 500
};

/* What the menu needs to know of its item or heading (copied under the lock). */
typedef struct MenuInfo {
    bool have, marked, blocked, is_dir, open;
    char path[2048], app[160], project[1024], head[1024];
    CleanMark st;
} MenuInfo;

static void menu_info(MenuInfo *mi) {
    memset(mi, 0, sizeof *mi);
    CleanModel *m = clean_run_lock(C.run);
    if (U.menu == CM_ITEM) {
        int i = clean_find_id(m, U.menu_id);
        if (i >= 0) {
            const CleanItem *it = m->items[i];
            mi->have = true;
            mi->marked = it->marked;
            mi->blocked = it->n_blocked > 0;
            mi->is_dir = it->is_dir;
            snprintf(mi->path, sizeof mi->path, "%s", it->path);
            snprintf(mi->app, sizeof mi->app, "%s", it->app && it->app[0] ? it->app : it->rule ? it->rule : "");
            snprintf(mi->project, sizeof mi->project, "%s", it->project ? it->project : "");
        }
    } else if (U.menu == CM_HEAD && U.menu_a >= 0 && U.menu_a < m->n_cats) {
        mi->have = true;
        mi->open = m->cats[U.menu_a].open;
        mi->st = clean_cat_state(m, U.menu_a);
        snprintf(mi->head, sizeof mi->head, "%s", m->cats[U.menu_a].code);
    } else if (U.menu == CM_GROUP && U.menu_a >= 0 && U.menu_a < CLEAN_GROUPS) {
        mi->have = true;
        mi->open = m->groups[U.menu_a].open;
        mi->st = clean_group_state(m, (CleanGroup)U.menu_a);
    } else {
        mi->have = true;
    }
    clean_run_unlock(C.run);
}

#define FILTER_CATS 16

static void open_tab_u8(const char *path) {
    wchar_t *w = w_dup_u8(path);
    if (!w) return;
    uint32_t a = plat_attrs(w);
    if (a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY)) app_new_tab(LOC_DIR, w, true);
    else app_toast("That folder is gone.");
    free(w);
}

/* The text of the list for the clipboard: one line for each item that the view shows (size, path, app, reason). */
static void copy_list(void) {
    CleanModel *m = clean_run_lock(C.run);
    size_t cap = 256, len = 0;
    for (int k = 0; k < m->n_rows; k++)
        if (m->rows[k].kind == CLEAN_ROW_ITEM) {
            const CleanItem *it = m->items[m->rows[k].item];
            cap += strlen(it->path) + (it->app ? strlen(it->app) : 0) + (it->text ? strlen(it->text) : 0) + 64;
        }
    char *buf = malloc(cap);
    int n = 0;
    if (buf) {
        len += (size_t)snprintf(buf, cap, "Size\tPath\tApp\tMarked\tReason\r\n");
        for (int k = 0; k < m->n_rows; k++) {
            if (m->rows[k].kind != CLEAN_ROW_ITEM) continue;
            const CleanItem *it = m->items[m->rows[k].item];
            char sz[32];
            fmt_size(sz, sizeof sz, it->size);
            len += (size_t)snprintf(buf + len, cap - len, "%s\t%s\t%s\t%s\t%s\r\n", sz, it->path, it->app ? it->app : "",
                                    it->marked ? "yes" : "no", it->text ? it->text : "");
            n++;
        }
    }
    clean_run_unlock(C.run);
    if (!buf) return;
    bare_set_clipboard(buf);
    free(buf);
    char cnt[32];
    count_text(cnt, sizeof cnt, n);
    app_toast("Copied the list (%s).", cnt);
}

/* The items that the list shows, as a file in `to` (NULL: the user chooses the folder). Never over a file that exists. */
bool ui_clean_report(bool json, const wchar_t *to) {
    static wchar_t dir[ADDR_MAX], file[ADDR_MAX];
    if (!C.run || !U.have) { app_toast("Scan first. There is no list to save."); return false; }
    if (busy_now()) { app_toast("Wait until the current scan or cleanup finishes."); return false; }
    if (to && wcslen(to) < ADDR_MAX) wcscpy(dir, to);
    else if (!shell_pick_folder(NULL, dir, ADDR_MAX)) return false;
    char scope[ADDR_MAX * 3];
    if (U.scope) u8_from_w(scope, sizeof scope, U.scope, -1);
    size_t len = 0;
    int64_t now = unix_now();
    CleanModel *m = clean_run_lock(C.run);
    char *data = clean_report(m, json ? CLEAN_JSON : CLEAN_CSV, U.scope ? scope : NULL, now, &len);
    clean_run_unlock(C.run);
    PlatFile *f = NULL;
    char leaf[80];
    for (int i = 1; data && !f && i < 100; i++) {
        wchar_t w[80];
        if (i == 1) snprintf(leaf, sizeof leaf, "Clean report.%s", json ? "json" : "csv");
        else snprintf(leaf, sizeof leaf, "Clean report (%d).%s", i, json ? "json" : "csv");
        w_from_u8(w, 80, leaf, -1);
        if (!path_join(file, ADDR_MAX, dir, w)) break;
        f = plat_file_open(file, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
        if (!f && plat_attrs(file) == PLAT_ATTR_INVALID) break;   /* not the name: no permission, or no folder */
    }
    bool ok = f && plat_file_write_all(f, data, len);
    if (f) plat_file_close(f);
    free(data);
    if (ok) app_toast("Saved %s", leaf);
    else {
        if (f) plat_delete_file(file);     /* the part of the file that this call made */
        app_toast("Couldn't save the report. Check the permissions and free space.");
    }
    return ok;
}

static void all_open(bool open) {
    CleanModel *m = clean_run_lock(C.run);
    for (int g = 0; g < CLEAN_GROUPS; g++) m->groups[g].open = open || g == CLEAN_SAFE;
    for (int k = 0; k < m->n_cats; k++) m->cats[k].open = open;
    clean_rows_build(m);
    clean_run_unlock(C.run);
}

static void menu_do(int pick, const MenuInfo *mi) {
    bool busy = busy_now();
    if (pick >= MA_FCAT0) {
        const char *codes[FILTER_CATS];
        CleanModel *m = clean_run_lock(C.run);
        int n = clean_categories(m, codes, FILTER_CATS);
        clean_run_unlock(C.run);
        snprintf(U.f_cat, sizeof U.f_cat, "%s", pick > MA_FCAT0 && pick - MA_FCAT0 <= n ? codes[pick - MA_FCAT0 - 1] : "");
        view_apply();
        return;
    }
    if (pick >= MA_FAGE0) { U.f_age = pick - MA_FAGE0; view_apply(); return; }
    if (pick >= MA_FSIZE0) { U.f_size = pick - MA_FSIZE0; view_apply(); return; }
    if (pick >= MA_BY0) { set_by((CleanBy)(pick - MA_BY0)); return; }
    if (pick >= MA_SORT0) { set_sort((CleanSort)(pick - MA_SORT0)); return; }
    switch (pick) {
    case MA_SHOW: { Act a = { .kind = ACT_LOCATE, .path = w_dup_u8(mi->path) }; act_run(&a); break; }
    case MA_OPEN: open_tab_u8(mi->path); break;
    case MA_OPEN_PROJECT: open_tab_u8(mi->project); break;
    case MA_OPEN_HEAD: open_tab_u8(mi->head); break;
    case MA_COPY_PATH: bare_set_clipboard(mi->path); app_toast("Path copied"); break;
    case MA_COPY_LINE: {
        CleanModel *m = clean_run_lock(C.run);
        int i = clean_find_id(m, U.menu_id);
        char line[4096] = "";
        if (i >= 0) {
            char sz[32];
            fmt_size(sz, sizeof sz, m->items[i]->size);
            snprintf(line, sizeof line, "%s (%s): %s", m->items[i]->path, sz, m->items[i]->text ? m->items[i]->text : "");
        }
        clean_run_unlock(C.run);
        if (line[0]) { bare_set_clipboard(line); app_toast("Details copied"); }
        break;
    }
    case MA_WHY: snprintf(U.why_id, sizeof U.why_id, "%s", U.menu_id); U.sheet = SH_WHY; break;
    case MA_KEEP: case MA_ALWAYS: { Act a = { .kind = pick == MA_KEEP ? ACT_KEEP : ACT_ALWAYS }; snprintf(a.id, sizeof a.id, "%s", U.menu_id); act_run(&a); break; }
    case MA_SCAN_PARENT: case MA_SCAN_ITEM: {
        wchar_t *w = w_dup_u8(mi->path);
        wchar_t parent[ADDR_MAX];
        if (w && pick == MA_SCAN_PARENT && path_parent(w, parent, ADDR_MAX)) scan_now(parent);
        else if (w) scan_now(w);
        free(w);
        break;
    }
    case MA_RESCAN: if (U.P.state == CLEAN_IDLE) scan_now(U.scope); break;
    case MA_KEPT: ui_clean_open_list(); U.sheet = SH_KEPT; break;
    case MA_HISTORY: U.sheet = SH_HISTORY; break;
    case MA_RULE: ui_rules_new_clean(U.scope, clean_level_word(U.level)); break;
    case MA_TREE: {   /* the Tree view of the item in a new tab: the Clean screen stays in its tab */
        wchar_t *w = w_dup_u8(mi->path);
        if (w && plat_attrs(w) != PLAT_ATTR_INVALID) {
            app_new_tab(LOC_DIR, w, true);
            const wchar_t *one[1] = { w };
            Tab *nt = active_tab();
            if (nt) ui_cmd_on(UC_DISKMAP, nt, one, 1);
        } else {
            app_toast("That folder is gone.");
        }
        free(w);
        break;
    }
    case MA_TERMINAL: {
        wchar_t *w = w_dup_u8(mi->path);
        wchar_t dir[ADDR_MAX];
        if (w) {
            if (mi->is_dir) ui_open_terminal(w);
            else if (path_parent(w, dir, ADDR_MAX)) ui_open_terminal(dir);
        }
        free(w);
        break;
    }
    case MA_BIN: ui_cmd(UC_RECYCLE, active_tab()); break;
    case MA_COPY_LIST: copy_list(); break;
    case MA_CSV: case MA_JSON: ui_clean_report(pick == MA_JSON, NULL); break;
    case MA_UNFILTER: filter_clear(); break;
    case MA_EXPAND_ALL: all_open(true); break;
    case MA_COLLAPSE_ALL: all_open(false); break;
    default: {
        if (busy) { app_toast("Wait until the current scan or cleanup finishes."); break; }
        CleanModel *m = clean_run_lock(C.run);
        int n = -1;
        const char *what = NULL;
        switch (pick) {
        case MA_MARK: { int i = clean_find_id(m, U.menu_id); if (i >= 0) clean_mark_item(m, i, !mi->marked); break; }
        case MA_MARK_APP: n = clean_mark_app(m, mi->app, true); what = "Mark the items of this app"; break;
        case MA_MARK_PROJECT: n = clean_mark_project(m, mi->project, true); what = "Mark the items of this project"; break;
        case MA_UNMARK_PROJECT: n = clean_mark_project(m, mi->project, false); what = "Unmark the items of this project"; break;
        case MA_UNMARK_APP: n = clean_mark_app(m, mi->app, false); what = "Unmark the items of this app"; break;
        case MA_HEAD_MARK: clean_mark_cat(m, U.menu_a, true); break;
        case MA_HEAD_UNMARK: clean_mark_cat(m, U.menu_a, false); break;
        case MA_HEAD_TOGGLE: clean_cat_open(m, U.menu_a, !mi->open); break;
        case MA_GROUP_MARK: clean_mark_group(m, (CleanGroup)U.menu_a, true); break;
        case MA_GROUP_UNMARK: clean_mark_group(m, (CleanGroup)U.menu_a, false); break;
        case MA_GROUP_TOGGLE: clean_group_open(m, (CleanGroup)U.menu_a, !mi->open); break;
        case MA_MARK_ALL: n = clean_mark_visible(m, true); what = "Mark all"; break;
        case MA_UNMARK_ALL: n = clean_mark_visible(m, false); what = "Unmark all"; break;
        case MA_INVERT: n = clean_mark_invert(m); what = "Invert the marks"; break;
        case MA_MARK_SAFE: n = clean_mark_group_safe(m); what = "Mark the safe items"; break;
        case MA_OLDER_30: n = clean_mark_older(m, 30, unix_now()); what = "Mark the items not used for 30 days"; break;
        case MA_OLDER_90: n = clean_mark_older(m, 90, unix_now()); what = "Mark the items not used for 90 days"; break;
        case MA_OLDER_180: n = clean_mark_older(m, 180, unix_now()); what = "Mark the items not used for 180 days"; break;
        default: break;
        }
        clean_run_unlock(C.run);
        if (what) marks_toast(n, what);
        break;
    }
    }
}

static void menu_draw(void) {
    if (U.menu == CM_NONE) return;
    if (escape_edge()) { U.menu = CM_NONE; return; }
    if (U.frame != U.menu_frame) {
        BareState c = bare_box(.id = BARE_ID("cl_menu_catcher"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW);
        if (c.clicked || c.right_clicked) { U.menu = CM_NONE; return; }
    }
    MenuInfo mi;
    menu_info(&mi);
    if (!mi.have) { U.menu = CM_NONE; return; }
    bool busy = busy_now();
    float w = U.menu == CM_MARKS || U.menu == CM_LIST || U.menu == CM_ITEM ? 330.0f : 260.0f, h = 0;
    const char *codes[FILTER_CATS];
    int n_codes = 0;
    if (U.menu == CM_FILTER) {   /* two columns: size and age, and the categories of the list */
        w = 500;
        CleanModel *m = clean_run_lock(C.run);
        n_codes = clean_categories(m, codes, FILTER_CATS);
        clean_run_unlock(C.run);
    }
    switch (U.menu) {   /* the height, so that the menu stays in the window */
    case CM_ITEM: h = 17 * 30 + 3 * 1 + 12; break;
    case CM_HEAD: h = 6 * 30 + 2 + 12; break;
    case CM_GROUP: h = 3 * 30 + 12; break;
    case CM_LIST: h = 19 * 30 + 4 + 12; break;
    case CM_SORT: h = CLEAN_SORTS * 30 + 12; break;
    case CM_BY: h = CLEAN_BYS * 30 + 12; break;
    case CM_MARKS: h = 10 * 30 + 1 + 12; break;
    case CM_FILTER: h = (float)(n_codes + 1 > 9 ? n_codes + 1 : 9) * 30 + 34 + 12; break;
    default: break;
    }
    float x = U.menu_x, y = U.menu_y;
    if (x > app.win.x - 8 - w) x = app.win.x - 8 - w;
    if (y > app.win.y - 8 - h) y = app.win.y - 8 - h;
    if (x < 8) x = 8;
    if (y < 8) y = 8;
    int pick = MA_NONE;
    char t1[200], t2[200];
    bare_column(.id = BARE_ID("cl_menu"), .position = BARE_ABSOLUTE, .x = x, .y = y, .width = w, .padding = 6,
                .radius = L.liquid ? 18.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge, .shadow = L.float_shadow,
                .a11y = { .role = BARE_ROLE_MENU, .label = "Clean" }) {
        switch (U.menu) {
        case CM_ITEM:
            if (menu_row(BARE_ID("cl_m_mark"), mi.marked ? "Unmark" : "Mark", !busy && !mi.blocked, false)) pick = MA_MARK;
            if (menu_row(BARE_ID("cl_m_why"), "Why is it here?", true, false)) pick = MA_WHY;
            menu_line();
            if (menu_row(BARE_ID("cl_m_show"), "Show in folder", true, false)) pick = MA_SHOW;
            if (menu_row(BARE_ID("cl_m_open"), "Open in a new tab", mi.is_dir, false)) pick = MA_OPEN;
            if (menu_row(BARE_ID("cl_m_proj"), "Open the project folder", mi.project[0] != 0, false)) pick = MA_OPEN_PROJECT;
            if (menu_row(BARE_ID("cl_m_copy"), "Copy path", true, false)) pick = MA_COPY_PATH;
            if (menu_row(BARE_ID("cl_m_line"), "Copy details", true, false)) pick = MA_COPY_LINE;
            menu_line();
            snprintf(t1, sizeof t1, "Mark all of %s", mi.app[0] ? mi.app : "this app");
            snprintf(t2, sizeof t2, "Unmark all of %s", mi.app[0] ? mi.app : "this app");
            if (menu_row(BARE_ID("cl_m_app"), t1, !busy && mi.app[0], false)) pick = MA_MARK_APP;
            if (menu_row(BARE_ID("cl_m_unapp"), t2, !busy && mi.app[0], false)) pick = MA_UNMARK_APP;
            if (menu_row(BARE_ID("cl_m_proj_mark"), "Mark all of this project", !busy && mi.project[0], false)) pick = MA_MARK_PROJECT;
            if (menu_row(BARE_ID("cl_m_proj_unmark"), "Unmark all of this project", !busy && mi.project[0], false)) pick = MA_UNMARK_PROJECT;
            if (menu_row(BARE_ID("cl_m_scanp"), "Scan the folder above it", !busy, false)) pick = MA_SCAN_PARENT;
            if (menu_row(BARE_ID("cl_m_tree"), "Show the space inside", mi.is_dir, false)) pick = MA_TREE;
            if (menu_row(BARE_ID("cl_m_term"), "Open a terminal here", true, false)) pick = MA_TERMINAL;
            menu_line();
            if (menu_row(BARE_ID("cl_m_keep"), "Keep until the next scan", !busy, false)) pick = MA_KEEP;
            if (menu_row(BARE_ID("cl_m_always"), "Always keep", !busy, false)) pick = MA_ALWAYS;
            break;
        case CM_HEAD:
            if (menu_row(BARE_ID("cl_m_hmark"), "Mark all here", !busy && mi.st != CLEAN_MARK_ALL, false)) pick = MA_HEAD_MARK;
            if (menu_row(BARE_ID("cl_m_hunmark"), "Unmark all here", !busy && mi.st != CLEAN_MARK_NONE, false)) pick = MA_HEAD_UNMARK;
            if (menu_row(BARE_ID("cl_m_htoggle"), mi.open ? "Collapse" : "Expand", true, false)) pick = MA_HEAD_TOGGLE;
            menu_line();
            if (menu_row(BARE_ID("cl_m_hexp"), "Expand all", true, false)) pick = MA_EXPAND_ALL;
            if (menu_row(BARE_ID("cl_m_hcol"), "Collapse all", true, false)) pick = MA_COLLAPSE_ALL;
            if (menu_row(BARE_ID("cl_m_hopen"), "Open the folder", U.by == CLEAN_BY_PROJECT && mi.head[0] && (mi.head[0] == PLAT_SEPC || mi.head[1] == ':'), false))
                pick = MA_OPEN_HEAD;
            break;
        case CM_GROUP:
            if (menu_row(BARE_ID("cl_m_gmark"), "Mark all here", !busy && mi.st != CLEAN_MARK_ALL, false)) pick = MA_GROUP_MARK;
            if (menu_row(BARE_ID("cl_m_gunmark"), "Unmark all here", !busy && mi.st != CLEAN_MARK_NONE, false)) pick = MA_GROUP_UNMARK;
            if (menu_row(BARE_ID("cl_m_gtoggle"), mi.open ? "Collapse" : "Expand", true, false)) pick = MA_GROUP_TOGGLE;
            break;
        case CM_MARKS: case CM_LIST:
            if (U.menu == CM_LIST) {
                if (menu_row(BARE_ID("cl_m_rescan"), "Scan again", U.P.state == CLEAN_IDLE, false)) pick = MA_RESCAN;
                menu_line();
            }
            if (menu_row(BARE_ID("cl_m_all"), "Mark all (Ctrl+A)", !busy, false)) pick = MA_MARK_ALL;
            if (menu_row(BARE_ID("cl_m_none"), "Unmark all (Ctrl+Shift+A)", !busy, false)) pick = MA_UNMARK_ALL;
            if (menu_row(BARE_ID("cl_m_inv"), "Invert the marks (Ctrl+I)", !busy, false)) pick = MA_INVERT;
            if (menu_row(BARE_ID("cl_m_safe"), "Mark only the safe items", !busy, false)) pick = MA_MARK_SAFE;
            menu_line();
            if (menu_row(BARE_ID("cl_m_o30"), "Mark the items not used for 30 days", !busy, false)) pick = MA_OLDER_30;
            if (menu_row(BARE_ID("cl_m_o90"), "Mark the items not used for 90 days", !busy, false)) pick = MA_OLDER_90;
            if (menu_row(BARE_ID("cl_m_o180"), "Mark the items not used for 180 days", !busy, false)) pick = MA_OLDER_180;
            if (U.menu == CM_LIST) {
                menu_line();
                if (menu_row(BARE_ID("cl_m_lexp"), "Expand all", true, false)) pick = MA_EXPAND_ALL;
                if (menu_row(BARE_ID("cl_m_lcol"), "Collapse all", true, false)) pick = MA_COLLAPSE_ALL;
                if (menu_row(BARE_ID("cl_m_lcopy"), "Copy the list", U.have, false)) pick = MA_COPY_LIST;
                if (menu_row(BARE_ID("cl_m_lcsv"), "Save the list as CSV" ELL, U.have && !busy, false)) pick = MA_CSV;
                if (menu_row(BARE_ID("cl_m_ljson"), "Save the list as JSON" ELL, U.have && !busy, false)) pick = MA_JSON;
                menu_line();
                if (menu_row(BARE_ID("cl_m_lrule"), "Clean this every week", true, false)) pick = MA_RULE;
                if (menu_row(BARE_ID("cl_m_lhist"), "History", true, false)) pick = MA_HISTORY;
                if (menu_row(BARE_ID("cl_m_lkept"), "Kept items", true, false)) pick = MA_KEPT;
                if (menu_row(BARE_ID("cl_m_lbin"), "Open " W_BIN, true, false)) pick = MA_BIN;
            } else {
                if (menu_row(BARE_ID("cl_m_mcopy"), "Copy the list", U.have, false)) pick = MA_COPY_LIST;
                if (menu_row(BARE_ID("cl_m_mcsv"), "Save the list as CSV" ELL, U.have && !busy, false)) pick = MA_CSV;
                if (menu_row(BARE_ID("cl_m_mjson"), "Save the list as JSON" ELL, U.have && !busy, false)) pick = MA_JSON;
            }
            break;
        case CM_SORT:
            for (int k = 0; k < CLEAN_SORTS; k++)
                if (menu_row(BARE_IDI("cl_m_sort", (uint32_t)k), sort_texts[k], true, U.sort == (CleanSort)k)) pick = MA_SORT0 + k;
            break;
        case CM_FILTER:
            bare_row(.width = BARE_GROW, .gap = 8) {
                bare_column(.width = BARE_GROW) {
                    for (int k = 0; k < 4; k++)
                        if (menu_row(BARE_IDI("cl_m_fs", (uint32_t)k), filter_size_texts[k], true, U.f_size == k)) pick = MA_FSIZE0 + k;
                    menu_line();
                    for (int k = 0; k < 5; k++)
                        if (menu_row(BARE_IDI("cl_m_fa", (uint32_t)k), filter_day_texts[k], true, U.f_age == k)) pick = MA_FAGE0 + k;
                }
                bare_column(.width = BARE_GROW) {
                    if (menu_row(BARE_ID("cl_m_fc_all"), "All categories", true, !U.f_cat[0])) pick = MA_FCAT0;
                    for (int k = 0; k < n_codes; k++)
                        if (menu_row(BARE_IDI("cl_m_fc", (uint32_t)k), clean_category_text(codes[k]), true, !strcmp(U.f_cat, codes[k]))) pick = MA_FCAT0 + 1 + k;
                }
            }
            menu_line();
            if (menu_row(BARE_ID("cl_m_fclear"), "Clear the filter", filter_on(), false)) pick = MA_UNFILTER;
            break;
        case CM_BY:
            for (int k = 0; k < CLEAN_BYS; k++)
                if (menu_row(BARE_IDI("cl_m_by", (uint32_t)k), by_texts[k], true, U.by == (CleanBy)k)) pick = MA_BY0 + k;
            break;
        default: break;
        }
    }
    if (pick == MA_NONE) return;
    U.menu = CM_NONE;
    menu_do(pick, &mi);
}

/* ---- the sheet "Why is it here?" ---- */

/* A reason code of Ravager as a sentence. An unknown code shows as it is. */
static void reason_text(const char *r, char *out, size_t cap) {
    const char *v = strchr(r, ':');
    char key[64];
    size_t kl = v ? (size_t)(v - r) : strlen(r);
    if (kl >= sizeof key) kl = sizeof key - 1;
    memcpy(key, r, kl);
    key[kl] = 0;
    v = v ? v + 1 : "";
    if (!strcmp(key, "detector")) snprintf(out, cap, "A built-in check found it.");
    else if (!strcmp(key, "regenerable")) snprintf(out, cap, "An app can rebuild it.");
    else if (!strcmp(key, "project")) snprintf(out, cap, "It is in a %s project.", v);
    else if (!strcmp(key, "marker")) snprintf(out, cap, "The project has %s.", v);
    else if (!strcmp(key, "age_days")) snprintf(out, cap, !strcmp(v, "1") ? "Not changed for %s day." : "Not changed for %s days.", v);
    else if (!strcmp(key, "bulk_access")) snprintf(out, cap, "A tool, not a person, read its files all at once.");
    else if (!strcmp(key, "rule")) snprintf(out, cap, "The rule \"%s\" found it.", v);
    else if (!strcmp(key, "app")) snprintf(out, cap, "It belongs to %s.", v);
    else if (!strcmp(key, "stale")) snprintf(out, cap, "Not used for a long time.");
    else if (!strcmp(key, "orphan")) snprintf(out, cap, "The app that made it isn't installed.");
    else if (!strcmp(key, "removed")) snprintf(out, cap, "You uninstalled the app now, so its age doesn't matter.");
    else if (!strcmp(key, "active_project")) snprintf(out, cap, "The project changed recently.");
    else if (!strcmp(key, "proof")) snprintf(out, cap, "The folder above has %s, so it is build output.", v);
    else if (!strcmp(key, "git_untracked")) snprintf(out, cap, "Git doesn't track it.");
    else if (!strcmp(key, "last_access")) snprintf(out, cap, "Its age is based on when its files were last opened.");
    else if (!strcmp(key, "feedback")) snprintf(out, cap, "Your earlier choices changed its place in the list.");
    else if (!strcmp(key, "in_use")) snprintf(out, cap, "An app is using a file in it.");
    else if (!strncmp(key, "model", 5)) {   /* model:<feature>:+ or - */
        char f[64];
        const char *sign = strrchr(v, ':');
        size_t fl = sign ? (size_t)(sign - v) : strlen(v);
        if (fl >= sizeof f) fl = sizeof f - 1;
        memcpy(f, v, fl);
        f[fl] = 0;
        const char *what = !strcmp(f, "p_build") ? "it looks like build output" : !strcmp(f, "p_cache") ? "it looks like a cache"
                         : !strcmp(f, "p_config") ? "it looks like settings" : !strcmp(f, "p_user_work") ? "it looks like your work"
                         : !strcmp(f, "source_safe") ? "its rule is safe" : !strcmp(f, "detector") ? "a built-in check found it" : f;
        bool plus = sign && sign[1] == '+';
        snprintf(out, cap, "Ranking: %s, %s.", what, plus ? "in favor of cleaning" : "against cleaning");
    }
    else snprintf(out, cap, "%s", r);
}

static void why_sheet(bool esc) {
    bool close = esc;
    int act = 0;
    char path[2048] = "", title[300] = "Why is it here?", info[4][400];
    char reasons[16][300];
    int nr = 0;
    memset(info, 0, sizeof info);
    char text_line[1400] = "";
    {
        CleanModel *m = clean_run_lock(C.run);
        int i = clean_find_id(m, U.why_id);
        if (i >= 0) {
            const CleanItem *it = m->items[i];
            char sz[32];
            fmt_size(sz, sizeof sz, it->size);
            snprintf(path, sizeof path, "%s", it->path);
            snprintf(title, sizeof title, "%s", leaf_of(it->path));
            snprintf(text_line, sizeof text_line, "%s", it->text ? it->text : "");
            snprintf(info[0], sizeof info[0], "%s, %s%s", sz, it->group == CLEAN_SAFE ? "Safe to clean" : "Review first",
                     it->marked ? ", marked" : "");
            snprintf(info[1], sizeof info[1], "Level: %s  \xC2\xB7  Category: %s", clean_level_text(it->level), clean_category_text(it->category));
            snprintf(info[2], sizeof info[2], "%s%s%s%s", it->app && it->app[0] ? "App: " : "", it->app ? it->app : "",
                     it->rule && it->rule[0] ? (it->app && it->app[0] ? "  \xC2\xB7  Rule: " : "Rule: ") : "", it->rule ? it->rule : "");
            if (it->project && it->project[0]) snprintf(info[3], sizeof info[3], "Project: %s", it->project);
            for (int k = 0; k < it->n_reasons && nr < 16; k++) reason_text(it->reasons[k], reasons[nr++], sizeof reasons[0]);
        }
        clean_run_unlock(C.run);
    }
    if (!path[0]) { U.sheet = SH_NONE; return; }
    SHEET("cl_why", "Why is it here?", 560) {
        sheet_title(IC_INFO, title, L.accent);
        small(path, L.muted);
        if (text_line[0]) para(text_line, L.text);
        for (int k = 0; k < 4; k++) if (info[k][0]) para(info[k], L.muted);
        if (nr) {
            bare_text("Reasons", .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
            bare_column(.id = BARE_ID("cl_why_list"), .width = BARE_GROW, .gap = 2, .pad = { 6, 10, 6, 10 }, .radius = L.liquid ? 12.0f : 4.0f,
                        .color = L.field, .border = 1, .border_color = L.hairline, .a11y = { .role = BARE_ROLE_LIST, .label = "Reasons" }) {
                for (int k = 0; k < nr; k++) small(reasons[k], L.text);
            }
        }
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("cl_why_show"), IC_FOLDER, "Show in folder", true, false).clicked) act = 1;
            if (ui_button(BARE_ID("cl_why_keep"), IC_EYE, "Keep", !busy_now(), false).clicked) act = 2;
            if (ui_button(BARE_ID("cl_why_always"), IC_PIN, "Always keep", !busy_now(), false).clicked) act = 3;
            if (ui_button(BARE_ID("cl_why_close"), 0, "Close", true, true).clicked) close = true;
        }
    }
    if (act || close) U.sheet = SH_NONE;
    if (act == 1) { Act a = { .kind = ACT_LOCATE, .path = w_dup_u8(path) }; act_run(&a); }
    else if (act == 2 || act == 3) { Act a = { .kind = act == 2 ? ACT_KEEP : ACT_ALWAYS }; snprintf(a.id, sizeof a.id, "%s", U.why_id); act_run(&a); }
}

static void history_sheet(bool esc) {
    bool close = esc, clear = false;
    static CleanHist h[CLEAN_HIST_MAX];
    static int nh = -1;
    static uint64_t loaded_frame;
    if (nh < 0 || loaded_frame + 1 < U.frame) {   /* read again each time the sheet opens */
        size_t cap = 96 * 1024;
        char *t = malloc(cap);
        nh = 0;
        if (t) {
            if (db_get_text("clean.history", t, cap)) nh = clean_history_parse(t, h, CLEAN_HIST_MAX);
            free(t);
        }
    }
    loaded_frame = U.frame;
    int64_t tb = db_get_int("clean.total_bytes", 0), ti = db_get_int("clean.total_items", 0), tc = db_get_int("clean.total_cleans", 0);
    SHEET("cl_hist_sheet", "History", 640) {
        sheet_title(IC_HISTORY, "History", L.accent);
        char line[300], sz[32];
        fmt_size(sz, sizeof sz, (uint64_t)(tb > 0 ? tb : 0));
        if (tc > 0) {
            char done[160];
            clean_done_text(ti, db_get_int("clean.total_deleted", 0), sz, done, sizeof done);
            snprintf(line, sizeof line, "%s in %lld %s. Undo doesn't change this total.", done, (long long)tc, tc == 1 ? "cleanup" : "cleanups");
        } else
            snprintf(line, sizeof line, "No cleanups yet.");
        para(line, L.muted);
        if (nh > 0) {
            int rows = nh < 8 ? nh : 8;
            bare_column(.id = BARE_ID("cl_hist_list"), .width = BARE_GROW, .height = (float)(rows * 44), .scroll = BARE_SCROLL_Y,
                        .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline,
                        .a11y = { .role = BARE_ROLE_LIST, .label = "History" }) {
                bare_visible(k, nh, 44) {
                    const CleanHist *e = &h[k];
                    char when[64], what[200], s2[32];
                    fmt_time(when, sizeof when, ((uint64_t)e->when + 11644473600ULL) * 10000000ULL);
                    fmt_size(s2, sizeof s2, e->bytes);
                    const char *kind = !strcmp(e->kind, "rule") ? "Rule" : !strcmp(e->kind, "undo") ? "Undo" : "Clean screen";
                    if (!strcmp(e->kind, "undo")) snprintf(what, sizeof what, e->items == 1 ? "Restored 1 item" : "Restored %d items", e->items);
                    else if (e->deleted) clean_done_text(e->items, e->deleted, s2, what, sizeof what);
                    else if (e->items == 1) snprintf(what, sizeof what, "Moved 1 item (%s)", s2);
                    else snprintf(what, sizeof what, "Moved %d items (%s)", e->items, s2);
                    bare_row(.id = BARE_IDI("cl_hist", (uint32_t)k), .width = BARE_GROW, .height = 44, .gap = 10, .align = BARE_CENTER,
                             .pad = { 0, 10, 0, 10 }, .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = what }) {
                        bare_column(.width = BARE_GROW, .gap = 1, .clip = true) {
                            bare_text(what, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
                            char sub[700];
                            snprintf(sub, sizeof sub, "%s  \xC2\xB7  %s", kind, e->scope[0] ? e->scope : W_PC);
                            small(sub, L.faint);
                        }
                        small(when, L.muted);
                    }
                }
            }
        }
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("cl_hist_clear"), IC_DELETE, "Clear history", nh > 0 || tc > 0, false).clicked) clear = true;
            if (ui_button(BARE_ID("cl_hist_close"), 0, "Close", true, true).clicked) close = true;
        }
    }
    if (clear) {
        db_unset("clean.history");
        db_unset("clean.total_bytes");
        db_unset("clean.total_items");
        db_unset("clean.total_deleted");
        db_unset("clean.total_cleans");
        nh = -1;
        app_toast("Cleanup history cleared.");
    }
    if (close) { U.sheet = SH_NONE; nh = -1; }
}

void ui_clean_sheet(void) {
    bool esc = U.menu != CM_NONE ? false : escape_edge();
    if (!ui_clean_shown()) { U.menu = CM_NONE; return; }
    if (U.menu != CM_NONE && U.sheet == SH_NONE) { menu_draw(); return; }
    U.menu = CM_NONE;
    if (U.sheet == SH_NONE && clean_pc_sheet_open()) { clean_pc_sheet(esc); return; }
    switch (U.sheet) {
    case SH_CHECK: check_sheet(esc); break;
    case SH_CONFIRM: confirm_sheet(esc); break;
    case SH_STOPPED: stopped_sheet(esc); break;
    case SH_KEPT: kept_sheet(esc); break;
    case SH_WHY: why_sheet(esc); break;
    case SH_HISTORY: history_sheet(esc); break;
    case SH_APPS: apps_sheet(esc); break;
    case SH_WORK: work_sheet(esc); break;
    default: break;
    }
}
