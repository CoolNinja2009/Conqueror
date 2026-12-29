/* ui_vedit_export.c: the export queue of the video editor (docs/plans/m13-export.md, section 2.7).
 *
 * One export runs at a time (VeditExport, src/vedit/export.c), and up to 8 plans wait. Each plan is a copy of the
 * edit at the time of Export, so the editor stays usable: the user can change the edit, close it or open another
 * video while exports run or wait.
 *
 * vx_frame runs each frame on the UI thread. It polls the export that runs. At READY_TO_REPLACE it tells the editor
 * to let go of the original (vedit_let_go), waits a short time for the preview and the frames to close the file, and
 * calls vedit_export_continue. At the end it shows the result, pushes the Undo record (ui_undo_new_file, or
 * ui_undo_replace for Replace), and starts the next plan.
 *
 * The recovery: vx_init starts a thread with vedit_recover on <folder of db_file()>\video-exports. Its result shows
 * as one message. No export starts before the recovery ends.
 *
 * The export thread wakes the UI through app_wake. The engine calls the wake at most 4 times in a second, and at each
 * change of state. The texts come from docs/notes/m13-wording.md, section "Export". */
#include "plat/plat_text.h"
#include "ui_vedit.h"
#include "ui_commands.h"
#include "db.h"
#include "plat/plat_sync.h"
#include "plat/plat_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WAIT_MAX 8
#define LET_GO_S 0.5     /* the time that the preview and the frames get to close the original before the replace */
#define CARD_W 380.0f

/* ---- wording (docs/notes/m13-wording.md, section "Export") ------------------------------------------------------- */

static const char *const T_START = "Starting the export\xE2\x80\xA6";
static const char *const T_CHECK = "Checking the new video\xE2\x80\xA6";
static const char *const T_STARTED = "The export started.";
static const char *const T_FULL = "Eight exports are waiting. Wait for one to finish.";
static const char *const T_NONE = "No export is running.";
static const char *const T_FAILED = "The export failed. No file was made.";
static const char *const T_STOPPED = "The export stopped. No file was made.";
static const char *const T_LABEL = "Video export";

/* ---- state ------------------------------------------------------------------------------------------------------ */

typedef struct Job {
    VeditPlan *plan;
    bool replace;
    wchar_t ffprobe[VEDIT_PATH];
    char name[256];                 /* the leaf of the output (the original for Replace), UTF-8 */
} Job;

static struct {
    VeditExport *x;                 /* the export that runs, or NULL */
    Job run;                        /* its data; the export owns run.plan */
    VeditProgress prog;
    VeditExportState state;
    bool stopping;
    bool holding;                   /* READY_TO_REPLACE was seen: the editor let go of the original */
    bool continued;
    double hold_at;
    wchar_t original[VEDIT_PATH];
    Job wait[WAIT_MAX];
    int nwait;
    /* the card of a failed export (until Close or the next export) */
    bool card;
    char card_text[600];
    /* the recovery */
    wchar_t journal_dir[VEDIT_PATH];
    PlatThread *rec;
    PlatAtomic rec_done;
    bool rec_over;                  /* the recovery ended (or did not start): exports can start */
    PlatLock rec_lock;
    int rec_cleaned, rec_published;
    char rec_name[256];
} Q;

/* ---- the recovery ------------------------------------------------------------------------------------------------ */

static void rec_report(void *user, VeditRecoverWhat what, const wchar_t *journal, const wchar_t *published) {
    (void)user;
    (void)journal;
    plat_lock(&Q.rec_lock);
    if (what == VEDIT_RECOVER_CLEANED) Q.rec_cleaned++;
    else if (what == VEDIT_RECOVER_PUBLISHED) {
        Q.rec_published++;
        if (published) u8_from_w(Q.rec_name, sizeof Q.rec_name, path_leaf(published), -1);
    }
    plat_unlock(&Q.rec_lock);
}

static unsigned rec_thread(void *arg) {
    (void)arg;
    vedit_recover(Q.journal_dir, rec_report, NULL);
    plat_atomic_set(&Q.rec_done, 1);
    app_wake();
    return 0;
}

static void rec_join(void) {
    if (!Q.rec) return;
    plat_thread_join(Q.rec, PLAT_FOREVER);
    plat_thread_free(Q.rec);
    Q.rec = NULL;
}

/* Once a frame until the recovery ends: then one message tells what it did. */
static void rec_frame(void) {
    if (Q.rec_over) return;
    if (Q.rec && !plat_atomic_get(&Q.rec_done)) return;
    rec_join();
    Q.rec_over = true;
    plat_lock(&Q.rec_lock);
    int cleaned = Q.rec_cleaned, published = Q.rec_published;
    char name[256];
    snprintf(name, sizeof name, "%s", Q.rec_name);
    plat_unlock(&Q.rec_lock);
    if (published) app_toast("Finished an interrupted export: %s.", name);
    else if (cleaned) app_toast("Removed the temporary files of an interrupted export.");
}

void vx_init(void) {
    if (Q.rec || Q.rec_over) return;
    plat_lock_init(&Q.rec_lock);
    wchar_t sdir[VEDIT_PATH];
    const wchar_t *db = db_file();
    Q.journal_dir[0] = 0;
    if (db && db[0] && path_parent(db, sdir, VEDIT_PATH)) path_join(Q.journal_dir, VEDIT_PATH, sdir, L"video-exports");
    if (!Q.journal_dir[0]) { Q.rec_over = true; return; }   /* no state folder: an export then fails at its journal */
    Q.rec = plat_thread_start(rec_thread, NULL);
    if (!Q.rec) Q.rec_over = true;
}

/* ---- the queue --------------------------------------------------------------------------------------------------- */

static void job_drop(Job *j) {
    if (j->plan) {
        vedit_plan_free(j->plan);
        free(j->plan);
    }
    memset(j, 0, sizeof *j);
}

static void wake(void *user) {
    (void)user;
    app_wake();   /* thread-safe; the engine calls this at most 4 times in a second */
}

static void start_next(void) {
    while (!Q.x && Q.nwait > 0 && Q.rec_over) {
        Job j = Q.wait[0];
        memmove(&Q.wait[0], &Q.wait[1], (size_t)(Q.nwait - 1) * sizeof Q.wait[0]);
        Q.nwait--;
        memset(&Q.wait[Q.nwait], 0, sizeof Q.wait[0]);
        VeditExportOptions o = { 0 };
        o.ffprobe = j.ffprobe;
        o.journal_dir = Q.journal_dir;
        o.replace = j.replace;
        o.owner = plat_ui_owner();
        o.wake = wake;
        Q.x = vedit_export_start(j.plan, &o);
        if (!Q.x) {
            job_drop(&j);
            app_toast("%s", T_FAILED);
            continue;
        }
        Q.run = j;
        Q.run.plan = NULL;   /* the export owns it now */
        memset(&Q.prog, 0, sizeof Q.prog);
        Q.prog.left_us = -1;
        Q.prog.nsteps = j.plan->nsteps;
        Q.state = VEDIT_EXPORT_RUNNING;
        Q.stopping = Q.holding = Q.continued = false;
        Q.original[0] = 0;
        Q.card = false;
    }
}

bool vx_enqueue(VeditPlan *plan, bool replace, const wchar_t *ffprobe) {
    if (!plan) return false;
    if (Q.nwait >= WAIT_MAX) { app_toast("%s", T_FULL); return false; }
    Job *j = &Q.wait[Q.nwait];
    memset(j, 0, sizeof *j);
    j->plan = plan;
    j->replace = replace;
    if (ffprobe) wcsncpy(j->ffprobe, ffprobe, VEDIT_PATH - 1);
    const wchar_t *shown = replace && plan->nsources > 0 ? plan->sources[0].path : plan->final_path;
    u8_from_w(j->name, sizeof j->name, path_leaf(shown), -1);
    int before = Q.nwait + (Q.x ? 1 : 0);
    Q.nwait++;
    start_next();
    if (before == 0) app_toast("%s", T_STARTED);   /* or in a moment, when the recovery ends */
    else if (before == 1) app_toast("The export starts after 1 other export.");
    else app_toast("The export starts after %d other exports.", before);
    app_wake();
    return true;
}

bool vx_busy(void) { return Q.x != NULL || Q.nwait > 0; }

int vx_count(void) { return (Q.x ? 1 : 0) + Q.nwait; }

bool vx_holding(const wchar_t *path) {
    return Q.x && Q.holding && path && Q.original[0] && !plat_path_cmp(path, Q.original);
}

bool vx_stop(bool all) {
    if (!Q.x && !(all && Q.nwait)) { app_toast("%s", T_NONE); return false; }
    if (all) {
        for (int i = 0; i < Q.nwait; i++) job_drop(&Q.wait[i]);
        Q.nwait = 0;
    }
    if (Q.x && !Q.stopping) {
        Q.stopping = true;
        vedit_export_stop(Q.x);   /* returns at once; the state changes later */
    }
    app_wake();
    return true;
}

void vx_enc_text(VeditEnc e, char *out, int cap) {
    const VeditEncInfo *i = vedit_enc_info(e);
    if (!i) { snprintf(out, (size_t)cap, "%s", ""); return; }
    snprintf(out, (size_t)cap, "%s (%s)", i->label, vedit_enc_hardware(e) ? "graphics card" : "processor");
}

/* The end of the export that ran: the result, the Undo record, the editor. */
static void finish(VeditExportState s, const VeditResult *r) {
    VeditExport *x = Q.x;
    Q.x = NULL;
    vedit_export_free(x);   /* the thread ended: the join is at once */
    bool gone = r->replaced || r->original_deleted || r->recycled[0];
    if (Q.holding) vedit_source_back(Q.original, gone);
    Q.holding = Q.continued = false;
    char name[256] = "";
    if (r->done_path[0]) u8_from_w(name, sizeof name, path_leaf(r->done_path), -1);
    if (s == VEDIT_EXPORT_DONE && r->replaced && r->original_deleted) {
        app_toast("Replaced %s. The original was too large for the " W_BIN ", so it was deleted permanently.", name);
    } else if (s == VEDIT_EXPORT_DONE && r->replaced && r->recycled[0]) {
        ui_undo_replace(r->done_path, r->recycled, name);
        app_toast("Replaced %s. The original is in the " W_BIN ".", name);
        app.toast_undo = ui_undo_available();
        if (app.toast_undo) bare_wake_in(6.2f);
    } else if (s == VEDIT_EXPORT_DONE) {
        ui_undo_new_file(r->done_path, name);
        vedit_saved(r->done_path);
        if (r->err[0]) app_toast("%s", r->err);   /* Replace fell back: the note tells why */
        else if (r->failed_enc && r->enc) {   /* an encoder failed, and the next one made the video */
            const VeditEncInfo *bad = vedit_enc_info(r->failed_enc), *good = vedit_enc_info(r->enc);
            app_toast("Saved %s. %s failed, so %s made the video.", name, bad ? bad->label : "The encoder",
                      good ? good->label : "the next encoder");
        } else app_toast("Saved %s.", name);
    } else if (s == VEDIT_EXPORT_STOPPED) {
        app_toast("%s", r->err[0] ? r->err : T_STOPPED);
    } else {
        snprintf(Q.card_text, sizeof Q.card_text, "%s", r->err[0] ? r->err : T_FAILED);
        Q.card = true;
        app_toast("%s", Q.card_text);
    }
    Q.stopping = false;
}

void vx_frame(void) {
    rec_frame();
    if (Q.x) {
        static VeditResult res;   /* large: not on the stack */
        VeditExportState s = vedit_export_poll(Q.x, &Q.prog, &res);
        Q.state = s;
        if (s == VEDIT_EXPORT_READY_TO_REPLACE) {
            if (!Q.holding) {
                wcsncpy(Q.original, res.original, VEDIT_PATH - 1);
                Q.original[VEDIT_PATH - 1] = 0;
                Q.holding = true;
                Q.hold_at = bare_time();
                vedit_let_go(Q.original);
            }
            if (!Q.continued) {
                if (Q.stopping) Q.continued = true;   /* the stop already let the export go on */
                else if (bare_time() - Q.hold_at >= LET_GO_S) {
                    Q.continued = true;
                    vedit_export_continue(Q.x);
                } else {
                    bare_wake_in((float)LET_GO_S);
                }
            }
        } else if (s != VEDIT_EXPORT_RUNNING) {
            finish(s, &res);
        }
    }
    if (!Q.x) start_next();
    if (Q.x || Q.nwait) bare_wake_in(1.0f);   /* the line of the panel; the engine also wakes at each progress */
    if (Q.x && plat_test_run()) { plat_sleep(10); bare_wake(); }   /* the clock of a hidden test does not wait for ffmpeg */
}

void vx_quit(void) {
    for (int i = 0; i < Q.nwait; i++) job_drop(&Q.wait[i]);
    Q.nwait = 0;
    if (Q.x) {
        vedit_export_free(Q.x);   /* stops, joins (the kill, then the clean-up) and frees the plan */
        Q.x = NULL;
    }
    rec_join();
}

/* ---- drawing ------------------------------------------------------------------------------------------------------ */

static double fraction(void) {
    if (Q.prog.total_us <= 0) return 0;
    double f = (double)Q.prog.done_us / (double)Q.prog.total_us;
    return f < 0 ? 0 : f > 1 ? 1 : f;
}

/* "{done} of {total} · {speed}× · About {left} left", or the text of the phase. */
static void progress_line(char *out, int cap) {
    if (!Q.x) { snprintf(out, (size_t)cap, "%s", T_START); return; }
    if (Q.prog.phase == VEDIT_PHASE_CHECK) { snprintf(out, (size_t)cap, "%s", T_CHECK); return; }
    if (Q.prog.done_us <= 0 && Q.prog.pid == 0 && Q.prog.step == 0) { snprintf(out, (size_t)cap, "%s", T_START); return; }
    char done[32], total[32];
    vedit_fmt_time(done, sizeof done, Q.prog.done_us);
    vedit_fmt_time(total, sizeof total, Q.prog.total_us);
    int n = snprintf(out, (size_t)cap, "%s of %s", done, total);
    if (n < 0 || n >= cap) return;
    if (Q.prog.speed > 0) {
        int m = snprintf(out + n, (size_t)(cap - n), "  \xC2\xB7  %.1f\xC3\x97", Q.prog.speed);
        if (m > 0 && m < cap - n) n += m;
    }
    if (Q.prog.left_us >= 0) {
        char left[32];
        vedit_fmt_time(left, sizeof left, (Q.prog.left_us + 999999) / 1000000 * 1000000);
        snprintf(out + n, (size_t)(cap - n), "  \xC2\xB7  About %s left", left);
    }
}

static const char *title_name(void) {
    if (Q.x) return Q.run.name;
    return Q.nwait ? Q.wait[0].name : "";
}

static void bar(float width, const char *label) {
    double f = fraction();
    char pct[16];
    snprintf(pct, sizeof pct, "%d%%", (int)(f * 100 + 0.5));
    bare_row(.width = width > 0 ? width : BARE_GROW, .height = 4, .radius = 2, .color = L.hairline,
             .a11y = { .role = BARE_ROLE_PROGRESS, .label = label, .value = pct, .now = (float)(f * 100), .max = 100 }) {
        float w = width > 0 ? width : bare_this().rect.w;
        bare_box(.width = w * (float)f, .height = 4, .radius = 2, .color = L.accent, .animate = L.fast);
    }
}

static void stop_button(BareId id) {
    if (ui_button(id, 0, Q.stopping ? "Stopping" : "Stop", Q.x && !Q.stopping, false).clicked)
        ui_cmd(UC_EDIT_STOP, active_tab());
}

bool ui_vedit_exporting(void) { return vx_busy(); }

/* While the workspace of the editor shows, its strip has the progress and Stop: the card of a running export does
 * not show then (it covered the right end of the tool row). The card of a failed export always shows. */
static bool busy_card(void) { return vx_busy() && !ui_vedit_shown(); }

bool ui_vedit_panel_wanted(void) { return busy_card() || Q.card; }

void ui_vedit_panel(void) {
    if (!ui_vedit_panel_wanted()) return;
    bare_column(.id = BARE_ID("vedit_export_card"), .width = CARD_W, .padding = 16, .gap = 9,
                .radius = L.liquid ? 20.0f : 8.0f, .a11y = { .role = BARE_ROLE_GROUP, .label = T_LABEL },
                .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar,
                .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
        if (!busy_card()) {   /* the card of a failed export */
            bare_row(.width = BARE_GROW, .gap = 8) {
                ui_icon(IC_WARN, 16, L.danger);
                bare_column(.width = BARE_GROW) {
                    bare_text(Q.card_text, .font = app.font, .size = 12.5f, .color = L.text, .shadow = L.text_shadow);
                }
            }
            bare_row(.width = BARE_GROW, .justify = BARE_END) {
                if (ui_button(BARE_ID("vx_card_close"), 0, "Close", true, true).clicked) Q.card = false;
            }
        } else {
            char title[300], line[160];
            snprintf(title, sizeof title, "Exporting \"%s\"", title_name());
            progress_line(line, sizeof line);
            bare_text(title, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                      .ellipsis = true, .shadow = L.text_shadow);
            bare_text(line, .font = app.font, .size = 12.5f, .color = L.muted, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
            if (Q.x && Q.prog.enc) {   /* "Encoder: NVIDIA NVENC (graphics card)" */
                char enc[96], el[128];
                vx_enc_text(Q.prog.enc, enc, sizeof enc);
                snprintf(el, sizeof el, "Encoder: %s", enc);
                bare_text(el, .font = app.font, .size = 12.5f, .color = L.muted, .nowrap = true, .ellipsis = true,
                          .shadow = L.text_shadow);
            }
            bar(CARD_W - 2 * 16, title);
            int more = Q.x ? Q.nwait : Q.nwait - 1;
            bare_row(.width = BARE_GROW, .align = BARE_CENTER) {
                if (more == 1) bare_text("1 more export is waiting.", .font = app.font, .size = 12.5f, .color = L.muted,
                                         .shadow = L.text_shadow);
                else if (more > 1) {
                    char q[64];
                    snprintf(q, sizeof q, "%d more exports are waiting.", more);
                    bare_text(q, .font = app.font, .size = 12.5f, .color = L.muted, .shadow = L.text_shadow);
                }
                bare_box(.width = BARE_GROW);
                stop_button(BARE_ID("vx_panel_stop"));
            }
        }
    }
}

void vx_strip(void) {
    if (!vx_busy()) return;
    char pct[48], line[160];
    snprintf(pct, sizeof pct, "Export: %d%%", (int)(fraction() * 100 + 0.5));
    progress_line(line, sizeof line);
    bare_row(.id = BARE_ID("vedit_export_strip"), .width = BARE_GROW, .height = 34, .pad = { 0, 8, 0, 12 }, .gap = 10,
             .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_GROUP, .label = T_LABEL }) {
        bare_text(pct, .font = app.font, .size = 12.5f, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                  .shadow = L.text_shadow);
        bare_column(.width = BARE_GROW, .gap = 3) {
            bar(0, pct);
        }
        bare_text(line, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true,
                  .shadow = L.text_shadow);
        stop_button(BARE_ID("vx_strip_stop"));
    }
}
