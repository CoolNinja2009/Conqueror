/* ui_disks_off.c: "Back up, then turn off" (`:disks shutdown`), and the hold on the end of the session while a job of the kind "Before I
 * turn off the PC" is due or runs. The model is shutjobs.c, the jobs run in ui_disks_tasks.c. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "shutjobs.h"
#include "ui_commands.h"
#include "ui_disks_sample.h"
#include "util.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

static struct {
    ShutFlow f;
    char running[17];          /* the job that this flow started */
    int left;
    double held_at, unseen;
    int docs;                  /* DOCS_*: unsaved documents */
    bool docs_only;            /* only they are the reason of the hold */
    char name[100];
} O;

/* The one function that ends a session for this flow. A capture with sample data, and a run with played input or a capture, get one
 * that does nothing: a test can never end the session. */
static bool end_session(PlatEnd how) {
    if (dk_sample() || plat_test_run() || getenv("BARE_CAPTURE") || getenv("BARE_EVENTS") || getenv("BARE_RECORD")) { app_toast("This is a test run. The PC stays on."); return true; }
    return plat_session_end(how);
}

/* The editor or the video editor has work that the end of the session would lose. */
enum { DOCS_NONE, DOCS_CHANGED, DOCS_EXPORT };
static int documents_unsaved(void) {
    return ui_coder_unsaved() > 0 || ui_vedit_dirty() ? DOCS_CHANGED : ui_vedit_exporting() ? DOCS_EXPORT : DOCS_NONE;
}

const char *dk_off_blocked(void) {
    if (ui_disks_busy()) return "A change of a disk is in work, so the PC stays on.";
    int docs = documents_unsaved();
    if (docs == DOCS_CHANGED) return "A document has changes that are not saved, so the PC stays on.";
    if (docs == DOCS_EXPORT) return "The export of a video is in work, so the PC stays on.";
    if (ui_copies_busy() || ui_images_busy() || dk_remote_runs() || dk_backup_runs()) return "A copy is in work, so the PC stays on.";
    return NULL;
}

static void hold_step(void) {
    if (dk_sample()) return;
    int docs = documents_unsaved();    /* a change of this one does not wait for the 2 seconds */
    if (docs == O.docs && O.held_at && bare_time() - O.held_at < 2) return;
    O.docs = docs;
    O.held_at = bare_time();
    bool need = dk_backup_off_runs(), busy = ui_disks_busy();
    const DiskTasks *l = dk_backup_jobs();
    int64_t now = db_now();
    for (int i = 0; !need && i < l->n; i++) need = task_due_off(&l->v[i], now);
    O.docs_only = docs && !busy && !need;
    plat_session_hold(busy ? "A change of a disk is in work. Turn off this PC after it ends, or you can lose files. Select Cancel."
                      : need ? "A backup runs before this PC turns off. Select Cancel. Then select Back up, then turn off in Conqueror."
                      : docs == DOCS_CHANGED ? "A document has changes that are not saved. Select Cancel, then save it."
                      : docs ? "The export of a video is in work. Select Cancel, then wait for its end." : NULL, app_wake);
}

static void show(void) {
    ui_cmd(UC_DISKS_BACKUPS, active_tab());
    O.unseen = 0;
}

static bool begin(PlatEnd how, bool ask) {
    if (shut_active(&O.f)) { show(); return true; }
    shut_begin(&O.f, dk_backup_jobs(), how, ask, db_now());
    O.running[0] = 0;
    O.name[0] = 0;
    dk_backup_off_forget();            /* the older countdown of a job does not run next to this one */
    show();
    app_wake();
    return true;
}
bool ui_backup_shutdown(const char *word) {
    PlatEnd how;
    if (!shut_how(word, &how)) { app_toast("Enter off, restart or signout."); return false; }
    return begin(how, false);
}

bool dk_off_active(void) { return shut_active(&O.f); }
bool dk_off_open(void) { return O.f.state != SHUT_IDLE && O.f.state != SHUT_CANCELLED && O.f.state != SHUT_ENDED; }

static void cancel(void) {
    shut_cancel(&O.f);
    memset(&O.f, 0, sizeof O.f);
}

static void job_step(void) {
    const char *id = shut_job(&O.f);
    char why[300] = "";
    if (!id) return;
    const DiskTasks *l = dk_backup_jobs();
    for (int i = 0; i < l->n; i++) if (!strcmp(l->v[i].id, id)) snprintf(O.name, sizeof O.name, "%s", l->v[i].name);
    int r = strcmp(O.running, id) ? dk_backup_off_start(id, why, sizeof why) : dk_backup_off_state(why, sizeof why);
    if (!strcmp(O.running, id)) {
        if (r > 0) shut_done(&O.f); else if (r < 0) shut_fail(&O.f, O.name, why);
    } else if (r > 0) snprintf(O.running, sizeof O.running, "%s", id);
    else if (r < 0) shut_fail(&O.f, O.name, why);
    if (O.f.state != SHUT_RUN) show();             /* the countdown and a failure are on the screen */
}

void dk_off_frame(void) {
    PlatEnd how;
    bool docs_only = O.docs_only;      /* of the hold that stopped the try: hold_step can change it */
    hold_step();
    if (!dk_sample() && plat_session_tried(&how) && !shut_active(&O.f)) {
        if (ui_disks_busy()) app_toast("A change of a disk is in work. Turn off this PC after it ends.");
        else if (docs_only) {
            if (documents_unsaved()) ui_vedit_window_close();   /* the sheet of the video editor, then the Save sheet of the editor */
        } else begin(how, true);
    }
    if (O.f.state == SHUT_RUN) job_step();
    if (O.f.state == SHUT_COUNT) {
        /* a countdown that nobody sees does not end the session */
        double now = bare_time();
        if (ui_disks_shown()) O.unseen = 0;
        else if (!O.unseen) O.unseen = now;
        else if (now - O.unseen > 2) { cancel(); app_toast("You left Disks, so the PC stays on."); return; }
        shut_block(&O.f, dk_off_blocked());
        O.left = shut_tick(&O.f, now, end_session);
        bare_wake_in(0.25f);
    }
    if (O.f.state == SHUT_RUN) bare_wake_in(0.25f);
}

void dk_off_sheet(bool esc) {
    bool close = esc, yes = false;
    char s[300];
    SHEET("off_sheet", shut_title(O.f.how), 460) {
        text(shut_title(O.f.how), 17, L.text, true);
        if (O.f.state == SHUT_ASK) {
            para(O.f.how == PLAT_END_SIGNOUT ? "You started to sign out. A backup needs to run first." : "You started to turn off this PC. A backup needs to run first.", L.text);
        } else if (O.f.state == SHUT_RUN) {
            snprintf(s, sizeof s, "Backing up %s (%d of %d)" ELL, O.name, O.f.at + 1, O.f.n);
            para(s, L.text);
            dk_backup_off_progress(s, sizeof s);
            if (s[0]) para(s, L.muted);
        } else if (O.f.state == SHUT_COUNT) {
            snprintf(s, sizeof s, "%s in %d %s.", shut_count_text(O.f.how), O.left, O.left == 1 ? "second" : "seconds");
            if (O.f.n) para(O.f.n == 1 ? "The backup is finished." : "The backups are finished.", L.muted);
            else para("No backup needs to run.", L.muted);
            para(s, L.text);
        } else {
            para("The PC stays on.", L.text);
            para(O.f.why, L.danger);
        }
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (O.f.state == SHUT_FAILED) { if (ui_button(BARE_ID("off_close"), 0, "Close", true, true).clicked) close = true; }
            else if (O.f.state == SHUT_ASK) {
                if (ui_button(BARE_ID("off_no"), 0, "Not now", true, false).clicked) close = true;
                if (ui_button(BARE_ID("off_yes"), 0, shut_title(O.f.how), true, true).clicked) yes = true;
            } else if (ui_button(BARE_ID("off_cancel"), 0, O.f.how == PLAT_END_SIGNOUT ? "Don't sign out" : O.f.how == PLAT_END_RESTART ? "Don't restart" : "Don't turn off", true, false).clicked) close = true;
        }
    }
    if (yes) shut_yes(&O.f);
    if (close) {
        if (O.f.state == SHUT_RUN) app_toast("The PC stays on. The backup goes on.");
        cancel();
        memset(&O.f, 0, sizeof O.f);
    }
}

void dk_off_quit(void) {
    plat_session_hold(NULL, NULL);
    memset(&O, 0, sizeof O);
}
