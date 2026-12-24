/* ui_disks_bootmenu.c: "Rescue system on this PC" (docs/plans/m24-disk-suite.md, feature 232, `:disks rescuemenu`): the rescue system of a
 * rescue stick goes into the start menu of this PC, or goes away. The work is in disk/src/write/rescue_menu.rs. Windows only.
 *
 * Steps: Rights, Form, Check, Confirm, Run, End. Each change has a plan first. Conqueror saves the old start values in the folder `tables`. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_images.h"
#include "pc_start.h"
#include "ui_commands.h"
#include "ui_disks_sample.h"
#include "util.h"
#include "plat/plat_file.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"
#include "plat/plat_ui.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

typedef enum Step { M_NONE = 0, M_RIGHTS, M_FORM, M_CHECK, M_SURE, M_RUN, M_END } Step;
static struct {
    Step step;
    bool add, once, good;
    int write;
    DiskRead *read;
    char stick[ADDR_MAX], undo[ADDR_MAX], error[1300], note[1300], end[900];
    int64_t log;
} M;

static void read_end(void) { if (M.read) disk_read_free(M.read); M.read = NULL; }
static void all_free(void) { read_end(); memset(&M, 0, sizeof M); }

static DiskRead *begin(const char *op, const char *args) {
    read_end();
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) return disks_sample_read(op, NULL, NULL, args, app_wake);
#endif
    return disk_read_start(op, NULL, NULL, args, true, plat_ui_owner(), app_wake);
}

/* "<state>/tables/rescue-20261224-101500.json" */
static void undo_set(void) {
    wchar_t dir[ADDR_MAX];
    PlatDate t;
    M.undo[0] = 0;
    if (!dk_tables_folder(dir, ADDR_MAX)) return;
    plat_make_dirs(dir);
    if (plat_attrs(dir) == PLAT_ATTR_INVALID) return;
    char *u = u8_dup_w(dir);
    plat_date_now(&t);
    if (u) snprintf(M.undo, sizeof M.undo, "%s%crescue-%04d%02d%02d-%02d%02d%02d.json", u, PLAT_SEPC, t.year, t.month, t.day, t.hour, t.minute, t.second);
    free(u);
}

static void check_go(bool add) {
    char args[ADDR_MAX * 3];
    M.add = add;
    M.error[0] = M.note[0] = 0;
    undo_set();
    if (!M.undo[0]) { snprintf(M.error, sizeof M.error, "Conqueror can't save the old start values, so it changes nothing."); return; }
    char *u = image_quote(M.undo), *s = image_quote(M.stick);
    if (u && s && add) snprintf(args, sizeof args, "{\"op\":\"rescue_menu\",\"action\":\"add\",\"source\":%s,\"once\":%s,\"undo\":%s}", s, M.once ? "true" : "false", u);
    else if (u) snprintf(args, sizeof args, "{\"op\":\"rescue_menu\",\"action\":\"remove\",\"undo\":%s}", u);
    M.read = u && s ? begin("write_plan", args) : NULL;
    free(u);
    free(s);
    if (M.read) M.step = M_CHECK; else snprintf(M.error, sizeof M.error, "Couldn't start. Nothing changed.");
}

static void run(void) {
    char args[40];
    snprintf(args, sizeof args, "{\"write\":%d}", M.write);
    M.read = begin("write_apply", args);
    if (!M.read) { snprintf(M.error, sizeof M.error, "Couldn't start. Nothing changed."); return; }
    M.log = disks_hist_job_begin("This PC", "Rescue system", M.add ? "Add to the start menu" : "Remove from the start menu");
    M.step = M_RUN;
}

/* The answer of a plan: the failed checks and the warnings, each in its own words. True: the plan can run. */
static bool plan_read(const JsonNode *done) {
    const JsonNode *plan = json_get(done, "plan"), *checks = json_get(plan, "checks"), *can = json_get(done, "can_apply");
    M.write = (int)json_get_num(done, "write", 0);
    for (const JsonNode *x = checks ? checks->child : NULL; x; x = x->next) {
        const char *s = json_get_str(x, "status"), *d = json_get_str(x, "detail"), *fix = json_get_str(x, "fix");
        if (!s || !d || !strcmp(s, "ok")) continue;
        char *out = !strcmp(s, "fail") ? M.error : M.note;
        size_t cap = !strcmp(s, "fail") ? sizeof M.error : sizeof M.note, n = strlen(out);
        snprintf(out + n, cap - n, "%s%s%s%s", n ? "\n" : "", d, fix && fix[0] ? " " : "", fix ? fix : "");
    }
    return can && can->type == JSON_TRUE && !M.error[0];
}

static void run_done(const JsonNode *done) {
    const JsonNode *r = json_get(done, "result"), *x = r ? r : done;
    const char *warning = json_get_str(x, "warning");
    const JsonNode *once = json_get(x, "once"), *left = json_get(x, "left"), *stayed = json_get(x, "stayed");
    if (!M.add && stayed && stayed->type == JSON_ARRAY && stayed->count) snprintf(M.end, sizeof M.end, "The rescue system is gone from the start menu, but some of its files are still on the partition CQRESCUE. Close the programs that use it, then remove it again.");
    else if (!M.add) snprintf(M.end, sizeof M.end, "The rescue system is gone from the start menu.%s", left && left->type == JSON_TRUE ? " The partition still has files that Conqueror didn't make." : "");
    else if (once && once->type == JSON_TRUE) snprintf(M.end, sizeof M.end, "The rescue system is in the start menu. The PC starts it one time at the next restart. After that it starts Windows as before.");
    else snprintf(M.end, sizeof M.end, "The rescue system is in the start menu as \"Conqueror rescue\". The PC starts Windows as before. %s",
                  warning && warning[0] ? warning : "To start it, use How this PC starts, then Start once.");
}

void dk_rmenu_frame(void) {
    DiskReadInfo i;
    if (!M.read) return;
    for (JsonNode *o; (o = disk_read_row(M.read)) != NULL; json_free(o)) { }
    disk_read_info(M.read, &i);
    if (i.state < DISK_READ_DONE) return;
    bool done = i.state == DISK_READ_DONE;
    const char *why = start_fail_text(i.code, i.message);
    if (M.step == M_CHECK) {
        bool can = done && plan_read(disk_read_result(M.read));
        M.step = can ? M_SURE : M_FORM;
        if (!can && !M.error[0]) snprintf(M.error, sizeof M.error, "%s", why);
    } else {
        M.good = done;
        if (done) run_done(disk_read_result(M.read)); else snprintf(M.end, sizeof M.end, "%s", why);
        disks_hist_job_end(M.log, done ? "done" : "failed", M.end);
        M.log = 0;
        M.step = M_END;
        bare_announce(M.end, false);
    }
    read_end();
}

static void stick_pick(void) {
    wchar_t w[ADDR_MAX];
    if (shell_pick_folder(NULL, w, ADDR_MAX)) u8_from_w(M.stick, sizeof M.stick, w, -1);
}

static void note_line(uint32_t glyph, BareColor c, const char *s) {
    bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(glyph, 14, c); bare_row(.width = BARE_GROW) para(s, L.text); }
}

void dk_rmenu_sheet(bool esc) {
    bool close = false, pick = false;
    int go = -1;
    Step now = M.step;
    if (esc) { if (now == M_SURE) { M.step = now = M_FORM; M.error[0] = 0; } else if (now != M_RUN) { all_free(); return; } }
    SHEET("drm_sheet", "Rescue system on this PC", 660) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
            ui_icon(IC_PLAY, 18, L.accent);
            bare_row(.width = BARE_GROW, .clip = true) text("Rescue system on this PC", 17, L.text, true);
            bare_row(.pad = { 4, 10, 4, 10 }, .radius = L.liquid ? 11.0f : 4.0f, .color = dk_alpha(L.warn, L.dark ? 40 : 50), .border = app.high_contrast ? 1.0f : 0, .border_color = L.warn)
                text("Experimental", 11.5f, L.text, true);
        }
        if (now == M_RIGHTS) {
            para("With the rescue system on this PC, you can copy and restore the disk of Windows without a USB stick.", L.text);
            para(T_ASK_RIGHTS, L.muted);
        } else if (now == M_CHECK || now == M_RUN) dk_tank(0, now == M_CHECK ? "Checking" : M.add ? "Copying the rescue system" : "Removing", "", "");
        else if (now == M_FORM) {
            para("Connect a rescue stick that you made, and select its drive. Conqueror copies the system to a partition of this PC and adds \"Conqueror rescue\" to the end of the start menu.", L.text);
            para("First make an empty FAT32 partition with the name CQRESCUE, 1 GB or more. Use only a stick that you made yourself: this PC runs its programs.", L.muted);
            para("Does drive C: have BitLocker? Keep its recovery key at hand. The rescue system needs it to open C:, and Windows can ask for it after a change of the start menu.", L.muted);
            bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
                bare_row(.width = BARE_GROW, .clip = true) text(M.stick[0] ? M.stick : "No drive selected", L.font, M.stick[0] ? L.text : L.muted, false);
                if (ui_button(BARE_ID("drm_pick"), 0, "Select drive" ELL, true, false).clicked) pick = true;
            }
            dk_check(BARE_ID("drm_once"), "Start it one time at the next restart", &M.once);
        } else if (now == M_SURE) {
            para(M.add ? "Conqueror copies the rescue system to the partition CQRESCUE, then adds the start entry. Windows stays first." : "Conqueror removes the start entry and the files of the rescue system.", L.text);
            if (M.note[0]) note_line(IC_WARN, L.warn, M.note);
            para("Conqueror saves the old start values first.", L.muted);
        } else note_line(M.good ? IC_CHECK : IC_WARN, M.good ? L.good : L.warn, M.end);
        if (M.error[0] && (now == M_FORM || now == M_SURE)) bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_WARN, 14, L.danger); bare_row(.width = BARE_GROW) para(M.error, L.danger); }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            if (now == M_FORM && ui_button(BARE_ID("drm_remove"), 0, "Remove from this PC", true, false).clicked) go = 0;
            bare_box(.width = BARE_GROW, .height = 1);
            if (now == M_RIGHTS) {
                if (ui_button(BARE_ID("drm_cancel"), 0, "Cancel", true, false).clicked) close = true;
                if (dk_start_button(BARE_ID("drm_go"), "Continue", false, true)) M.step = M_FORM;
            } else if (now == M_FORM) {
                if (ui_button(BARE_ID("drm_close"), 0, "Close", true, false).clicked) close = true;
                if (ui_button(BARE_ID("drm_next"), 0, "Continue", M.stick[0] != 0, true).clicked) go = 1;
            } else if (now == M_SURE) {
                if (ui_button(BARE_ID("drm_back"), 0, "Cancel", true, false).clicked) M.step = M_FORM;
                if (dk_start_button(BARE_ID("drm_save"), M.add ? "Add" : "Remove", !M.add, true)) run();
            } else if (now == M_END) {
                if (ui_button(BARE_ID("drm_done"), 0, "Done", true, true).clicked) close = true;
            } else if (now == M_CHECK && ui_button(BARE_ID("drm_stop"), 0, "Cancel", true, false).clicked) close = true;
        }
    }
    if (pick) stick_pick();
    if (go >= 0) check_go(go == 1);
    if (close) all_free();
}

bool dk_rmenu_open(void) { return M.step != M_NONE; }
bool dk_rmenu_runs(void) { return M.step == M_RUN; }
bool dk_rmenu_cmd(int cmd) {
    if (cmd != UC_DISKS_RESCUEMENU) return false;
    if (M.step == M_RUN) return true;
    if (dk_change_open()) { app_toast("Another disk job is running. Wait until it finishes."); return true; }
    all_free();
    M.step = dk_rights() ? M_FORM : M_RIGHTS;
    return true;
}
void dk_rmenu_quit(void) {
    /* the copy of a few hundred MB: wait for it, so no half set of files stays */
    for (int k = 0; M.step == M_RUN && M.read && k < 6000; k++) { DiskReadInfo i; disk_read_info(M.read, &i); if (i.state >= DISK_READ_DONE) break; plat_sleep(20); }
    all_free();
}
