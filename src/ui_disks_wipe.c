/* ui_disks_wipe.c: the erase of files and folders, and of the free space of a drive (docs/plans/m24-disk-suite.md, features 177 and 178). The
 * program ConquerorDisk does the work through the file system, without more rights. The model is wipe.c. The words are in
 * docs/notes/m24-disks-wording.md.
 *
 * Files: Choose, Check (the plan), Confirm with a word, Run, End. Free space: Choose, Run, End, because no file goes away. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "copy_jobs.h"
#include "ui_commands.h"
#include "ui_disks_sample.h"
#include "util.h"
#include "wipe.h"
#include "plat/plat_sync.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

enum { ROWS = 200, SHOWN = 6 };
typedef enum Step { W_NONE = 0, W_CHOOSE, W_SCAN, W_CONFIRM, W_RUN, W_END } Step;

static struct {
    Step step;
    bool space;                          /* the free space of a drive, not files */
    WipeAsk a;
    WipePlan p;
    WipeEnd e;
    DiskRead *read;
    DiskReadInfo i;
    struct { char *path, *why; } row[ROWS]; int n_rows;
    char word[24], error[400], end[1600];
    bool good, hidden, stop, ask, quit;
} S;

static void rows_free(void) {
    for (int i = 0; i < S.n_rows; i++) { free(S.row[i].path); free(S.row[i].why); }
    S.n_rows = 0;
}
static void read_end(void) { if (S.read) disk_read_free(S.read); S.read = NULL; }
static void all_free(void) {
    bool quit = S.quit;
    read_end();
    rows_free();
    wipe_free(&S.a);
    memset(&S, 0, sizeof S);
    S.quit = quit;
}
static DiskRead *start(const char *op, char *args) {      /* takes args */
    DiskRead *r = NULL;
    if (args) {
#ifdef CONQUEROR_DEV_TOOLS
        if (dk_sample()) r = disks_sample_read(op, NULL, NULL, args, app_wake); else
#endif
        r = disk_copy_start(op, args, app_wake);
    }
    free(args);
    return r;
}
static bool begin(const char *op, char *args, Step step) {
    read_end();
    rows_free();
    S.error[0] = 0;
    S.stop = false;
    memset(&S.i, 0, sizeof S.i);
    S.read = start(op, args);
    if (!S.read) { snprintf(S.error, sizeof S.error, "Not enough memory. Close some apps, then try again."); return false; }
    S.step = step;
    return true;
}
static void check(void) {
    S.word[0] = 0;
    if (!begin("wipe_plan", wipe_files_args(&S.a, NULL), W_SCAN)) S.step = W_CHOOSE;
}
static void run(void) {
    bool ok = S.space ? begin("wipe_free", wipe_space_args(&S.a), W_RUN) : begin("wipe_files", wipe_files_args(&S.a, S.p.plan), W_RUN);
    if (!ok) S.step = W_CHOOSE;
}
static bool word_ok(void) {
    const char *w = WIPE_WORD, *s = S.word;
    while (*s == ' ') s++;
    for (; *w; w++, s++) if ((*s | 0x20) != *w) return false;
    while (*s == ' ') s++;
    return !*s;
}
static const char *fail_text(void) {
    const char *c = S.i.code;
    if (!strcmp(c, "busy")) return "Another Conqueror window uses the copies. Close it, then try again.";
    if (!strcmp(c, "changed")) return "The files changed since the check. Check them again.";
    if (!strcmp(c, "engine")) return disks_can_read(false) ? "The erase program stopped. Try again." : "The program that erases files isn't here. Install Conqueror again.";
    return S.i.message[0] ? S.i.message : "That didn't work.";
}

/* ---- the answers ---- */

static void rows_take(void) {
    for (JsonNode *o; (o = disk_read_row(S.read)) != NULL; json_free(o)) {
        const char *p = json_get_str(o, "path");
        char why[400];
        if (!p || S.n_rows == ROWS) continue;
        wipe_row_text(o, why, sizeof why);
        char *a = _strdup(p), *b = _strdup(why);
        if (!a || !b) { free(a); free(b); continue; }
        S.row[S.n_rows].path = a;
        S.row[S.n_rows++].why = b;
    }
}
void dk_wipe_frame(void) {
    if (!S.read) {
        if (S.quit) { S.quit = false; ui_vedit_window_close(); }      /* the close that waited for this */
        return;
    }
    rows_take();
    disk_read_info(S.read, &S.i);
    if (S.i.state < DISK_READ_DONE) return;
    rows_take();
    bool done = S.i.state == DISK_READ_DONE, scan = S.step == W_SCAN;
    if (scan) {
        if (done && wipe_plan_read(&S.p, disk_read_result(S.read))) S.step = W_CONFIRM;
        else { S.step = W_CHOOSE; if (S.i.state != DISK_READ_STOPPED) snprintf(S.error, sizeof S.error, "%s", fail_text()); }
        read_end();
        return;
    }
    S.good = false;
    if (done && wipe_end_read(&S.e, disk_read_result(S.read), S.space)) S.good = wipe_end_text(&S.e, S.end, sizeof S.end);
    else if (S.i.state == DISK_READ_STOPPED) snprintf(S.end, sizeof S.end, "Stopped before the erase started. Nothing changed.");
    else if (!done && !S.i.done) {                                     /* nothing began: back to the choices */
        snprintf(S.error, sizeof S.error, "%s", fail_text());
        S.step = W_CHOOSE;
        S.hidden = S.ask = false;
        read_end();
        return;
    } else snprintf(S.end, sizeof S.end, "The erase isn't complete. %s", done ? "The program gave no result." : fail_text());
    read_end();
    S.step = W_END;
    bare_announce(S.end, false);
    if (S.hidden && !ui_disks_shown()) { app_toast("%s", S.end); app.toast_cmd = S.space ? UC_DISKS_WIPE_SPACE : UC_DISKS_WIPE_FILES; app.toast_cmd_label = "Show"; }
    S.hidden = S.ask = false;
}

/* ---- the parts of the sheet ---- */

static int pick(const char *id, const char *name, int n, const char *const *words, int on) {
    int hit = -1;
    bare_column(.width = BARE_GROW, .gap = 6) {
        dk_label(name);
        bare_row(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = name })
            for (int k = 0; k < n; k++) if (dk_chip(BARE_IDI(id, (uint32_t)k), words[k], words[k], k == on, true, 0)) hit = k;
    }
    return hit;
}
static void failed(void) {
    if (!S.error[0]) return;
    bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_WARN, 14, L.danger); bare_row(.width = BARE_GROW) para(S.error, L.danger); }
}
static void add_files(bool folder) {
    if (dk_sample()) { wipe_add(&S.a, folder ? "D:" PLAT_SEPS "Old taxes" : "D:" PLAT_SEPS "Letters" PLAT_SEPS "Contract.pdf"); return; }      /* a capture can't use the dialog of the system */
    if (folder) {
        static wchar_t dir[ADDR_MAX];
        if (!shell_pick_folder(NULL, dir, ADDR_MAX)) return;
        char *s = u8_dup_w(dir);
        if (s) wipe_add(&S.a, s);
        free(s);
        return;
    }
    wchar_t **v = NULL;
    int n = shell_pick_files(NULL, L"Choose files", &v);
    for (int k = 0; k < n; k++) { char *s = u8_dup_w(v[k]); if (s) wipe_add(&S.a, s); free(s); free(v[k]); }
    free(v);
}
static void how(void) {
    static const char *const m[] = { "Zeros", "Random data" }, *const t[] = { "Once", "3 times", "7 times" };
    int k = pick("dw_method", "Overwrite with", 2, m, S.a.random);
    if (k >= 0) S.a.random = k == 1;
    if (S.space) return;
    k = pick("dw_times", "How often", 3, t, S.a.passes == 7 ? 2 : S.a.passes == 3 ? 1 : 0);
    if (k >= 0) S.a.passes = k == 2 ? 7 : k == 1 ? 3 : 1;
}
static void choose_files(void) {
    para("Conqueror overwrites the data of the files, then deletes them. They don't go to the " W_BIN ", and there is no undo.", L.text);
    int drop = -1;
    bare_column(.width = BARE_GROW, .gap = 4, .a11y = { .role = BARE_ROLE_GROUP, .label = "Files and folders" }) {
        dk_label("Files and folders");
        for (int i = 0; i < S.a.n && i < SHOWN; i++) bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW, .clip = true) text(S.a.path[i], L.font, L.text, false);
            if (ui_button(BARE_IDI("dw_drop", (uint32_t)i), 0, "Remove", true, false).clicked) drop = i;
        }
        if (S.a.n > SHOWN) { char t[60]; snprintf(t, sizeof t, "and %d more", S.a.n - SHOWN); dk_label(t); }
        bare_row(.gap = 6) {
            if (ui_button(BARE_ID("dw_files"), 0, "Add files" ELL, true, false).clicked) add_files(false);
            if (ui_button(BARE_ID("dw_folder"), 0, "Add a folder" ELL, true, false).clicked) add_files(true);
        }
    }
    wipe_drop(&S.a, drop);
    how();
    para("On an SSD or a memory card, old copies of the data can stay in areas that no app can reach. Only an erase of the full disk covers more.", L.muted);
}
static void choose_space(void) {
    const DiskList *l = dk_list();
    para("Conqueror fills the free space with files of its own, then removes them. Your files stay, but nobody can recover the files that you deleted before.", L.text);
    bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Drive" }) {
        dk_label("Drive");
        for (int i = 0; l && i < l->count; i++) for (int k = 0; k < l->disks[i].n_parts; k++) {
            const DiskPartInfo *p = &l->disks[i].parts[k];
            wchar_t root[300];
            char name[200], u[900], z[32], note[80];
            if (!p->mount[0] || p->locked || l->disks[i].read_only || l->disks[i].offline || !dk_root_of(p->mount, root)) continue;
            u8_from_w(u, sizeof u, root, -1);
            disk_part_title(p, name, sizeof name);
            disk_size_text(p->free, z, sizeof z);
            snprintf(note, sizeof note, "%s free", z);
            if (dk_choice(BARE_IDI("dw_drive", (uint32_t)(i * 100 + k)), IC_DRIVE, name, note, !strcmp(S.a.root, u), true)) snprintf(S.a.root, sizeof S.a.root, "%s", u);
        }
    }
    how();
    para("The drive is almost full during the work. Don't save large files on it until the end. On an SSD, old data can stay in areas that no app can reach.", L.muted);
}
static void problems(float most) {
    if (!S.n_rows) return;
    bare_column(.id = BARE_ID("dw_rows"), .scroll = BARE_SCROLL_Y, .focusable = true, .width = BARE_GROW, .height = (float)S.n_rows * 24 + 12 < most ? (float)S.n_rows * 24 + 12 : most, .padding = 6, .radius = 6, .color = dk_well(),
                .a11y = { .role = BARE_ROLE_LIST, .label = "Files with a problem" })
        for (int i = 0; i < S.n_rows; i++) bare_row(.width = BARE_GROW, .height = 24, .gap = 12, .align = BARE_CENTER, .pad = { 0, 6, 0, 6 }) {
            bare_row(.width = BARE_GROW, .clip = true) text(S.row[i].path, 12, L.text, false);
            text(S.row[i].why, 12, L.muted, false);
        }
}
static void confirm_step(void) {
    char t[300], z[120];
    wipe_plan_text(&S.p, z, sizeof z);
    if (S.p.can_run) {
        snprintf(t, sizeof t, "%s All of it will be erased. There is no undo.", z);
        dk_loss_box(t, "");
    } else para(S.p.refused ? "Conqueror doesn't erase some of these items. Go back and remove them." : z, L.text);
    problems(150);
    if (S.p.hard && !S.p.refused) {
        bool on = S.a.links;
        dk_check(BARE_ID("dw_links"), "Also erase files that have more than one name", &on);
        if (on != S.a.links) { S.a.links = on; check(); return; }
    }
    if (S.p.moved && !S.p.refused) {
        bool on = S.a.anyway;
        dk_check(BARE_ID("dw_anyway"), "Delete files that can't be overwritten at their place. Their data can stay on the disk", &on);
        if (on != S.a.anyway) { S.a.anyway = on; check(); return; }
    }
    if (!S.p.can_run) return;
    para("Enter " WIPE_WORD " to confirm.", L.text);
    BareBox box = dk_field_box();
    if (word_ok()) box.border_color = L.good;
    bare_input(S.word, sizeof S.word, .id = BARE_ID("dw_word"), .style = &box, .width = 220, .caret = L.accent, .label = "Enter " WIPE_WORD " to confirm");
}
static float part_done(void) { return S.i.total ? (float)((double)S.i.done / (double)S.i.total) : 0; }
static const char *run_word(void) {
    if (S.stop) return "Stopping" ELL;
    if (S.step == W_SCAN || !strcmp(S.i.phase, "scan")) return "Checking the files";
    if (!strcmp(S.i.phase, "remove")) return "Removing the files that filled the drive";
    return S.space ? "Overwriting the free space" : "Erasing the files";
}
static void run_tank(void) {
    char t[300] = "", a[32], b[32], left[64];
    if (S.i.total && S.step == W_RUN) {
        disk_size_text(S.i.done, a, sizeof a);
        disk_size_text(S.i.total, b, sizeof b);
        snprintf(t, sizeof t, "%s of %s", a, b);
        if (S.i.rate) { disk_size_text(S.i.rate, a, sizeof a); snprintf(b, sizeof b, "%s/s", a); dk_join(t, sizeof t, b); }
        copy_left_text(S.i.left_ms, left, sizeof left);
        if (left[0]) dk_join(t, sizeof t, left);
    }
    dk_tank(part_done(), run_word(), t, "");
}
static void stop(void) { S.stop = true; if (S.read) disk_read_stop(S.read); }

void dk_wipe_sheet(bool esc) {
    const char *title = S.space ? "Erase free space" : "Erase files";
    bool close = false;
    if (S.ask) {
        if (esc) S.ask = false;
        SHEET("dw_ask", "An erase is running", 480) {
            text("An erase is running", 17, L.text, true);
            para(S.space ? "If you close Conqueror, the erase stops. The files that fill the drive go away." : "If you close Conqueror, the erase stops. The files that are erased stay erased.", L.text);
            bare_row(.width = BARE_GROW, .gap = 8) {
                bare_box(.width = BARE_GROW, .height = 1);
                if (ui_button(BARE_ID("dw_ask_stop"), 0, "Stop and close", true, false).clicked) { S.ask = false; S.quit = true; stop(); }
                if (ui_button(BARE_ID("dw_ask_keep"), 0, "Keep working", true, true).clicked) S.ask = false;
            }
        }
        return;
    }
    if (esc) { if (S.step == W_RUN) S.hidden = true; else if (S.step == W_SCAN) stop(); else if (S.step == W_CONFIRM) S.step = W_CHOOSE; else { all_free(); return; } }
    SHEET("dw_sheet", title, 600) {
        bare_row(.gap = 10, .align = BARE_CENTER) { ui_icon(IC_DELETE, 18, L.accent); text(title, 17, L.text, true); }
        if (S.step == W_CHOOSE) {
            if (S.space) choose_space(); else choose_files();
            failed();
        } else if (S.step == W_CONFIRM) confirm_step();
        else if (S.step == W_END) {
            bare_row(.width = BARE_GROW, .gap = 10) { ui_icon(S.good ? IC_CHECK : IC_WARN, 16, S.good ? L.good : L.warn); bare_row(.width = BARE_GROW) para(S.end, L.text); }
            problems(220);
        } else {
            run_tank();
            if (S.step == W_RUN && S.i.file[0]) bare_row(.width = BARE_GROW, .clip = true) dk_label(S.i.file);
        }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            Step now = S.step;
            if (now == W_CONFIRM && ui_button(BARE_ID("dw_back"), 0, "Back", true, false).clicked) S.step = W_CHOOSE;
            bare_box(.width = BARE_GROW, .height = 1);
            if (now == W_CHOOSE || now == W_CONFIRM) {
                if (ui_button(BARE_ID("dw_cancel"), 0, "Cancel", true, false).clicked) close = true;
                if (now == W_CHOOSE && !S.space && ui_button(BARE_ID("dw_check"), 0, "Continue", S.a.n > 0, true).clicked) check();
                if (now == W_CHOOSE && S.space && ui_button(BARE_ID("dw_start"), 0, "Erase free space", S.a.root[0] != 0, true).clicked) run();
                if (now == W_CONFIRM && dk_start_button(BARE_ID("dw_erase"), "Erase", true, S.p.can_run && word_ok())) run();
            } else if (now == W_END) {
                if (ui_button(BARE_ID("dw_done"), 0, "Done", true, true).clicked) close = true;
            } else {
                if (ui_button(BARE_ID("dw_stop"), 0, "Stop", !S.stop, false).clicked) stop();
                if (now == W_RUN && ui_button(BARE_ID("dw_hide"), 0, "Hide", true, false).clicked) S.hidden = true;
            }
        }
    }
    if (close) all_free();
}
void dk_wipe_card(void) {
    if (S.step != W_RUN || !S.hidden) return;
    bare_column(.id = BARE_ID("dw_card"), .width = BARE_GROW, .padding = 14, .gap = 8, .radius = L.liquid ? 16.0f : 6.0f, .color = L.field, .border = 1, .border_color = app.high_contrast ? L.edge : BARE_CLEAR,
                .a11y = { .role = BARE_ROLE_GROUP, .label = "Erase" }) {
        run_tank();
        bare_row(.width = BARE_GROW, .gap = 8) {
            bare_box(.width = BARE_GROW, .height = 1);
            if (ui_button(BARE_ID("dw_card_stop"), 0, "Stop", !S.stop, false).clicked) stop();
            if (ui_button(BARE_ID("dw_show"), 0, "Show", true, false).clicked) S.hidden = false;
        }
    }
}

/* ---- for the view and the commands ---- */

bool dk_wipe_open(void) { return S.step && (!S.hidden || S.ask); }
bool dk_wipe_runs(void) { return S.step == W_RUN; }
void dk_wipe_ask(void) { S.ask = true; }
bool ui_disks_wipe_files(const wchar_t *const *paths, int n) {
    if (S.step == W_RUN) { S.hidden = false; return true; }
    if (S.step == W_END && S.hidden) { S.hidden = false; return true; }
    all_free();
    for (int i = 0; i < n; i++) { char *s = u8_dup_w(paths[i]); if (s) wipe_add(&S.a, s); free(s); }
    S.a.passes = 1;
    S.step = W_CHOOSE;
    return true;
}
bool dk_wipe_cmd(int cmd) {
    if (cmd != UC_DISKS_WIPE_SPACE) return false;
    if (S.step == W_RUN || S.step == W_END) { S.hidden = false; return true; }
    all_free();
    S.space = true;
    S.step = W_CHOOSE;
    const DiskPartInfo *p = dk_part();
    wchar_t root[300];
    if (p && p->mount[0] && !p->locked && dk_root_of(p->mount, root)) u8_from_w(S.a.root, sizeof S.a.root, root, -1);
    return true;
}
void dk_wipe_tiles(float w, int cols) {
    static const struct { int cmd; const char *name, *line; } t[] = {
        { UC_DISKS_WIPE_FILES, "Erase files", "So that nobody can recover them" }, { UC_DISKS_WIPE_SPACE, "Erase free space", "Files that you deleted before" },
    };
    for (int i = 0; i < 2;) bare_row(.width = BARE_GROW, .gap = 8) for (int k = 0; k < cols && i < 2; k++, i++)
        if (dk_tile(BARE_IDI("dw_tile", (uint32_t)i), IC_DELETE, t[i].name, t[i].line, "", false, w)) ui_cmd(t[i].cmd, active_tab());
}
void dk_wipe_quit(void) {
    if (S.read) {                        /* the files that fill a drive go away before the end. A rest goes away at the next start */
        DiskReadInfo i;
        disk_read_stop(S.read);
        for (int k = 0; k < 250; k++) { disk_read_info(S.read, &i); if (i.state >= DISK_READ_DONE) break; plat_sleep(20); }
    }
    all_free();
}
