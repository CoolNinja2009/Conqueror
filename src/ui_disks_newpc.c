/* ui_disks_newpc.c: "Windows for a new PC" (docs/plans/m24-disk-suite.md, feature 234): a restored Windows gets its standard disk drivers,
 * and drivers from a folder. The model is disk_newpc.c, the work is in disk/src/write/newpc.rs. ui_disks_start.c passes the calls of the
 * view on to this file.
 *
 * Steps: Rights, Form (the Windows drive and a folder with drivers), Check, Confirm, Run, End. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_newpc.h"
#include "ui_commands.h"
#include "ui_disks_sample.h"
#include "util.h"
#include "plat/plat_file.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"
#include "plat/plat_ui.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

typedef enum Step { N_NONE = 0, N_RIGHTS, N_FORM, N_CHECK, N_SURE, N_RUN, N_END } Step;
static struct {
    Step step;
    NewPcAsk a;
    int write;
    DiskRead *read;
    DiskReadInfo i;
    char error[1800], note[1800], end[2700];
    bool good, back;                          /* back: the copy of the old registry is there, so a take back can run */
    int64_t log;
} S;

static void read_end(void) { if (S.read) disk_read_free(S.read); S.read = NULL; }
static void all_free(void) { read_end(); disk_info_free(S.a.disk); memset(&S, 0, sizeof S); }

static DiskRead *begin(const char *op, const char *args) {
    read_end();
    memset(&S.i, 0, sizeof S.i);
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) return disks_sample_read(op, NULL, NULL, args, app_wake);
#endif
    return disk_read_start(op, NULL, NULL, args, true, plat_ui_owner(), app_wake);
}

/* "<state>/tables/SYSTEM-20261224-101500.hive" */
static void undo_set(void) {
    wchar_t dir[ADDR_MAX];
    PlatDate t;
    S.a.undo[0] = 0;
    if (!dk_tables_folder(dir, ADDR_MAX)) return;
    plat_make_dirs(dir);
    if (plat_attrs(dir) == PLAT_ATTR_INVALID) return;
    char *u = u8_dup_w(dir);
    plat_date_now(&t);
    if (u) snprintf(S.a.undo, sizeof S.a.undo, "%s%cSYSTEM-%04d%02d%02d-%02d%02d%02d.hive", u, PLAT_SEPC, t.year, t.month, t.day, t.hour, t.minute, t.second);
    free(u);
}
static void check_go(void) {
    S.error[0] = 0;
    if (!S.a.restore) undo_set();             /* a take back reads the copy that the last run made */
    if (newpc_wrong(&S.a, S.error, sizeof S.error)) return;
    char *args = newpc_json(&S.a);
    S.read = args ? begin("write_plan", args) : NULL;
    free(args);
    if (S.read) S.step = N_CHECK; else snprintf(S.error, sizeof S.error, "Couldn't start. Nothing changed.");
}
static void run(void) {
    char args[40];
    snprintf(args, sizeof args, "{\"write\":%d}", S.write);
    S.read = begin("write_apply", args);
    if (!S.read) { snprintf(S.error, sizeof S.error, "Couldn't start. Nothing changed."); return; }
    S.log = disks_hist_job_begin("This PC", "Windows for a new PC", S.note);
    S.step = N_RUN;
}

static void frame(void) {
    if (!S.read) return;
    for (JsonNode *o; (o = disk_read_row(S.read)) != NULL; json_free(o)) { }
    disk_read_info(S.read, &S.i);
    if (S.i.state < DISK_READ_DONE) return;
    bool done = S.i.state == DISK_READ_DONE;
    const char *why = newpc_fail_text(S.i.code, S.i.message);
    if (S.step == N_CHECK) {
        bool can = done && newpc_plan_text(disk_read_result(S.read), &S.write, S.note, sizeof S.note);
        S.step = can ? N_SURE : N_FORM;
        if (!can) snprintf(S.error, sizeof S.error, "%s", done ? S.note : why);
    } else {
        S.good = done;
        wchar_t copy[ADDR_MAX];
        /* also after a failure: the drivers of the folder can fail after the registry changed, and a take back can stop */
        S.back = !(done && S.a.restore) && S.a.undo[0] && w_from_u8(copy, ADDR_MAX, S.a.undo, -1) > 0 && plat_attrs(copy) != PLAT_ATTR_INVALID;
        if (done && S.a.restore) snprintf(S.end, sizeof S.end, "The registry files from before are back.");
        else if (done) snprintf(S.end, sizeof S.end, "This Windows is ready for the other PC. The old registry is in %s.", S.a.undo);
        else snprintf(S.end, sizeof S.end, "%s", why);
        disks_hist_job_end(S.log, done ? "done" : "failed", S.end);
        S.log = 0;
        S.step = N_END;
        bare_announce(S.end, false);
    }
    read_end();
}

/* A drive whose files can be opened, with a Windows on it. */
static bool has_windows(const DiskPartInfo *p) {
    wchar_t root[300], file[400];
    if (!p->mount[0] || p->locked || !dk_root_of(p->mount, root)) return false;
    if (dk_sample()) return true;
    swprintf(file, 400, L"%lsWindows%cSystem32%cconfig%cSYSTEM", root, PLAT_SEPC, PLAT_SEPC, PLAT_SEPC);
    return plat_attrs(file) != PLAT_ATTR_INVALID;
}

static void form_step(void) {
    const DiskList *l = dk_list();
    static uint32_t serial = 0xFFFFFFFFu;
    static struct { int disk, part; } w[26];
    static int n;
    if (serial != dk_list_serial()) {                             /* a drive that sleeps answers slowly, so not in each frame */
        serial = dk_list_serial();
        n = 0;
        for (int i = 0; l && i < l->count; i++) for (int k = 0; k < l->disks[i].n_parts && n < 26; k++)
            if (!l->disks[i].system && has_windows(&l->disks[i].parts[k])) { w[n].disk = i; w[n++].part = k; }
    }
    para("A Windows that you restored or cloned for another PC can stop at its start, because the disk drivers of the old PC don't fit. Conqueror makes the standard disk drivers of Windows start.", L.text);
    dk_label("Windows drive");
    bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Windows drive" })
        for (int i = 0; l && i < n; i++) {
            if (w[i].disk >= l->count || w[i].part >= l->disks[w[i].disk].n_parts) continue;
            const DiskInfo *d = &l->disks[w[i].disk];
            const DiskPartInfo *p = &d->parts[w[i].part];
            char t[200], name[200];
            disk_part_title(p, name, sizeof name);
            disk_title(d, t, sizeof t);
            if (dk_choice(BARE_IDI("np_win", (uint32_t)i), IC_DRIVE, name, t, newpc_chosen(&S.a, d, p), true)) {
                DiskInfo *copy = disk_info_copy(d);
                if (copy) { disk_info_free(S.a.disk); S.a.disk = copy; S.a.part = p->number; S.a.start = p->start; S.error[0] = 0; }
            }
        }
    if (!n) para("No other disk has a Windows drive that can be opened. The Windows that runs now isn't listed.", L.muted);
#ifdef _WIN32
    dk_label("More drivers (not necessary)");
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
        bare_row(.width = BARE_GROW, .clip = true) para(S.a.drivers[0] ? S.a.drivers : "No folder", S.a.drivers[0] ? L.text : L.muted);
        if (ui_button(BARE_ID("np_folder"), IC_FOLDER, "Choose folder" ELL, true, false).clicked) {
            wchar_t dir[ADDR_MAX] = L"";
            if (shell_pick_folder(NULL, dir, ADDR_MAX)) { char *u = u8_dup_w(dir); if (u) snprintf(S.a.drivers, sizeof S.a.drivers, "%s", u); free(u); }
        }
        if (S.a.drivers[0] && ui_button(BARE_ID("np_clear"), 0, "Remove", true, false).clicked) S.a.drivers[0] = 0;
    }
#endif
}

/* dk_para shows one line: each line of the text gets its own. */
static void lines(const char *s, BareColor c) {
    bare_column(.width = BARE_GROW, .gap = 4)
        while (*s) {
            char one[400];
            size_t n = strcspn(s, "\n");
            snprintf(one, sizeof one, "%.*s", (int)n, s);
            para(one, c);
            s += n + (s[n] != 0);
        }
}

static void sheet(bool esc) {
    const char *title = "Windows for a new PC";
    bool close = false;
    Step now = S.step;
    if (esc) { if (now == N_SURE) { S.step = now = N_FORM; } else if (now != N_RUN) { all_free(); return; } }
    SHEET("np_sheet", title, 660) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
            ui_icon(IC_DRIVE, 18, L.accent);
            bare_row(.width = BARE_GROW, .clip = true) text(title, 17, L.text, true);
            bare_row(.pad = { 4, 10, 4, 10 }, .radius = L.liquid ? 11.0f : 4.0f, .color = dk_alpha(L.warn, L.dark ? 40 : 50), .border = app.high_contrast ? 1.0f : 0, .border_color = L.warn)
                text("Experimental", 11.5f, L.text, true);
        }
        if (now == N_RIGHTS) {
            para("Prepares a restored or cloned Windows for a PC with other hardware.", L.text);
            para(T_ASK_RIGHTS, L.muted);
        } else if (now == N_CHECK || now == N_RUN) dk_tank(0, now == N_CHECK ? "Checking" : "Preparing Windows", "", "");
        else if (now == N_FORM) form_step();
        else if (now == N_SURE) {
            char disk[200] = "", part[200] = "", which[440];
            if (S.a.disk) disk_title(S.a.disk, disk, sizeof disk);
            for (int i = 0; S.a.disk && i < S.a.disk->n_parts; i++) if (S.a.disk->parts[i].number == S.a.part) disk_part_title(&S.a.disk->parts[i], part, sizeof part);
            snprintf(which, sizeof which, "%s, %s", part, disk);
            para(which, L.text);
            para(S.a.restore ? "Conqueror takes back its changes to the registry. Added drivers stay." : "These changes go into the Windows drive. Your files and apps stay as they are.", L.text);
            if (S.note[0]) lines(S.note, L.text);
            if (S.a.drivers[0]) para("Then Windows adds the drivers from the folder.", L.text);
            if (!S.a.restore) para("Conqueror saves the old registry first.", L.muted);
        } else bare_row(.width = BARE_GROW, .gap = 10) { ui_icon(S.good ? IC_CHECK : IC_WARN, 16, S.good ? L.good : L.warn); bare_row(.width = BARE_GROW) para(S.end, L.text); }
        if (S.error[0] && now == N_FORM) bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_WARN, 14, L.danger); bare_row(.width = BARE_GROW) lines(S.error, L.danger); }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_box(.width = BARE_GROW, .height = 1);
            if (now == N_RIGHTS) {
                if (ui_button(BARE_ID("np_cancel"), 0, "Cancel", true, false).clicked) close = true;
                if (dk_start_button(BARE_ID("np_go"), "Continue", false, true)) S.step = N_FORM;
            } else if (now == N_FORM) {
                if (ui_button(BARE_ID("np_close"), 0, "Close", true, false).clicked) close = true;
                if (ui_button(BARE_ID("np_next"), 0, "Continue", S.a.disk != NULL, true).clicked) { S.a.restore = false; check_go(); }
            } else if (now == N_SURE) {
                if (ui_button(BARE_ID("np_back"), 0, "Cancel", true, false).clicked) S.step = N_FORM;
                if (dk_start_button(BARE_ID("np_run"), S.a.restore ? "Take back" : "Prepare Windows", false, true)) run();
            } else if (now == N_END) {
                if (S.back && ui_button(BARE_ID("np_undo"), 0, "Take back", true, false).clicked) { S.a.restore = true; S.a.drivers[0] = 0; check_go(); }
                if (ui_button(BARE_ID("np_done"), 0, "Done", true, true).clicked) close = true;
            } else if (now == N_CHECK && ui_button(BARE_ID("np_stop"), 0, "Cancel", true, false).clicked) close = true;
        }
    }
    if (close) all_free();
}

/* ---- for ui_disks_start.c ---- */

bool dk_newpc_open(void) { return S.step != N_NONE; }
bool dk_newpc_runs(void) { return S.step == N_RUN; }
void dk_newpc_sheet(bool esc) { sheet(esc); }
void dk_newpc_frame(void) { frame(); }
bool dk_newpc_cmd(int cmd) {
    if (cmd != UC_DISKS_NEWPC) return false;
    if (S.step == N_RUN) return true;
    if (dk_change_open()) { app_toast("Another disk job is running. Wait until it finishes."); return true; }
    all_free();
    S.step = dk_rights() ? N_FORM : N_RIGHTS;
    return true;
}
void dk_newpc_quit(void) {
    /* the files change in moments; DISM takes longer, and it ends on its own */
    for (int k = 0; S.step == N_RUN && S.read && k < 500; k++) { DiskReadInfo i; disk_read_info(S.read, &i); if (i.state >= DISK_READ_DONE) break; plat_sleep(20); }
    all_free();
}
