/* ui_disks_start.c: "How this PC starts" (docs/plans/m24-disk-suite.md, features 168 and 197): the start entries of UEFI with their order, and new
 * start files for a Windows. The model is pc_start.c, the work is in disk/src/write/start_entries.rs and win_start.rs. The words are in
 * docs/notes/m24-disks-wording.md.
 *
 * Steps: Rights, Read, List, Form (a name, a new entry, a Windows drive), Check, Confirm, Run, End. Each change is one entry, and Conqueror saves
 * the old values in the folder `tables` first. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

typedef enum Step { P_NONE = 0, P_RIGHTS, P_READ, P_LIST, P_FORM, P_CHECK, P_SURE, P_RUN, P_END } Step;
static struct {
    Step step;
    StartList l;
    StartAsk a;
    int sel, write;
    DiskRead *read;
    DiskReadInfo i;
    char none[300], error[400], sure[600], note[1300], end[600];      /* none: why there is no list */
    bool good;
    int64_t log;
} S;

static void read_end(void) { if (S.read) disk_read_free(S.read); S.read = NULL; }
static void all_free(void) { read_end(); start_ask_free(&S.a); memset(&S, 0, sizeof S); }

static DiskRead *begin(const char *op, const char *args) {
    read_end();
    memset(&S.i, 0, sizeof S.i);
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) return disks_sample_read(op, NULL, NULL, args, app_wake);
#endif
    return disk_read_start(op, NULL, NULL, args, true, plat_ui_owner(), app_wake);
}
static void list_go(void) {
    memset(&S.l, 0, sizeof S.l);
    S.none[0] = S.error[0] = 0;
    S.sel = 0;
    S.read = begin("start_entries", NULL);
    S.step = S.read ? P_READ : P_LIST;
    if (!S.read) snprintf(S.none, sizeof S.none, "The start entries couldn't be read.");
}

/* "<state>/tables/start-20261224-013355.json", or a folder of this name for start files. */
static void undo_set(void) {
    wchar_t dir[ADDR_MAX];
    PlatDate t;
    S.a.undo[0] = 0;
    if (!dk_tables_folder(dir, ADDR_MAX)) return;
    plat_make_dirs(dir);
    if (plat_attrs(dir) == PLAT_ATTR_INVALID) return;
    char *u = u8_dup_w(dir);
    plat_date_now(&t);
    if (u) snprintf(S.a.undo, sizeof S.a.undo, "%s%cstart-%04d%02d%02d-%02d%02d%02d%s", u, PLAT_SEPC, t.year, t.month, t.day, t.hour, t.minute, t.second, S.a.what == START_FILES ? "" : ".json");
    free(u);
}
static void check_go(void) {
    S.error[0] = 0;
    undo_set();
    if (start_wrong(&S.a, S.error, sizeof S.error)) return;
    char *args = start_ask_json(&S.a, &S.l);
    start_ask_text(&S.a, &S.l, S.sure, sizeof S.sure);
    S.read = args ? begin("write_plan", args) : NULL;
    free(args);
    if (S.read) S.step = P_CHECK; else snprintf(S.error, sizeof S.error, "Couldn't start. Nothing changed.");
}
static void change(StartDo what) {
    DiskInfo *d = S.a.disk;
    disk_info_free(d);
    memset(&S.a, 0, sizeof S.a);
    S.error[0] = 0;
    S.a.what = what;
    if (S.sel >= 0 && S.sel < S.l.n) S.a.number = S.l.e[S.sel].number;
    if (what == START_RENAME) snprintf(S.a.name, sizeof S.a.name, "%s", S.l.e[S.sel].name);
    if (what == START_ADD) snprintf(S.a.file, sizeof S.a.file, "%cEFI%cBOOT%cBOOTX64.EFI", 0x5C, 0x5C, 0x5C);
    if (what == START_RENAME || what == START_ADD || what == START_FILES) S.step = P_FORM; else check_go();
}
static void restore(const char *file) {
    disk_info_free(S.a.disk);
    memset(&S.a, 0, sizeof S.a);
    S.a.what = START_BACK;
    snprintf(S.a.saved, sizeof S.a.saved, "%s", file);
    check_go();
}
static void run(void) {
    char args[40], line[2600];
    snprintf(args, sizeof args, "{\"write\":%d}", S.write);
    S.read = begin("write_apply", args);
    if (!S.read) { snprintf(S.error, sizeof S.error, "Couldn't start. Nothing changed."); return; }
    snprintf(line, sizeof line, "%s%s%s", S.sure, S.a.undo[0] ? "\nThe old values are in " : "", S.a.undo);
    S.log = disks_hist_job_begin("This PC", S.a.what == START_FILES ? "New start files" : "Start entries", line);
    S.step = P_RUN;
}

void dk_start_frame(void) {
    dk_newpc_frame();
    if (!S.read) return;
    for (JsonNode *o; (o = disk_read_row(S.read)) != NULL; json_free(o)) if (S.step == P_READ) start_row(&S.l, o);
    disk_read_info(S.read, &S.i);
    if (S.i.state < DISK_READ_DONE) return;
    bool done = S.i.state == DISK_READ_DONE;
    const char *why = start_fail_text(S.i.code, S.i.message);
    if (S.step == P_READ) {
        for (JsonNode *o; (o = disk_read_row(S.read)) != NULL; json_free(o)) start_row(&S.l, o);
        if (done) start_done(&S.l, disk_read_result(S.read));
        if (!done || !S.l.uefi) { S.l.n = 0; snprintf(S.none, sizeof S.none, "%s", done ? start_fail_text("unsupported", NULL) : why); }
        else if (!S.l.n) snprintf(S.none, sizeof S.none, "This PC has no start entries.");
        S.step = P_LIST;
    } else if (S.step == P_CHECK) {
        bool can = done && start_plan_text(disk_read_result(S.read), &S.write, S.note, sizeof S.note);
        S.step = P_SURE;
        if (!can) {
            snprintf(S.error, sizeof S.error, "%s", done ? S.note : why);
            S.step = S.a.what == START_RENAME || S.a.what == START_ADD || S.a.what == START_FILES ? P_FORM : P_LIST;
        }
    } else {
        S.good = done;
        if (done) start_end_text(&S.a, S.end, sizeof S.end);
        else snprintf(S.end, sizeof S.end, "%s%s%s", why, S.a.what == START_FILES ? " The old start files are in " : "", S.a.what == START_FILES ? S.a.undo : "");
        disks_hist_job_end(S.log, done ? "done" : "failed", S.end);
        S.log = 0;
        S.step = P_END;
        bare_announce(S.end, false);
    }
    read_end();
}

/* ---- the sheet ---- */

static void where_text(const StartEntry *e, char *out, size_t cap) {
    const DiskList *l = dk_list();
    out[0] = 0;
    for (int i = 0; l && e->partition[0] && i < l->count; i++) for (int k = 0; k < l->disks[i].n_parts; k++) if (!_stricmp(l->disks[i].parts[k].guid, e->partition)) disk_title(&l->disks[i], out, cap);
    if (e->partition[0] && !out[0]) snprintf(out, cap, "A disk that isn't here");
    if (e->file[0]) { if (out[0]) dk_join(out, cap, e->file); else snprintf(out, cap, "%s", e->file); }
    if (!out[0]) snprintf(out, cap, e->readable ? "Made by the PC" : "Can't be read");
}
static void list_step(void) {
    if (S.none[0]) { bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_INFO, 14, L.muted); bare_row(.width = BARE_GROW) para(S.none, L.text); } return; }
    para("The PC tries these entries from top to bottom.", L.muted);
    float most = app.win.y - 430;
    bare_column(.id = BARE_ID("dp_list"), .width = BARE_GROW, .gap = 3, .max_height = most < 150 ? 150 : most, .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_LIST, .label = "Start entries" })
        for (int i = 0; i < S.l.n; i++) {
            const StartEntry *e = &S.l.e[i];
            char where[500], mark[120] = "", num[16] = "", name[700];
            bool on = i == S.sel;
            BareState st = { 0 };
            where_text(e, where, sizeof where);
            if (e->order >= 0) snprintf(num, sizeof num, "%d", e->order + 1);
            if (e->current) dk_join(mark, sizeof mark, "Started this time");
            if (e->next) dk_join(mark, sizeof mark, "Next start");
            if (!e->active) dk_join(mark, sizeof mark, "Off");
            if (e->order < 0) dk_join(mark, sizeof mark, "Not in the order");
            snprintf(name, sizeof name, "%s, %s, %s", e->name, where, mark);
            bare_row(.id = BARE_IDI("dp_row", (uint32_t)i), .width = BARE_GROW, .pad = { 7, 12, 7, 12 }, .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? 12.0f : 4.0f, .color = on ? L.sel : BARE_CLEAR,
                     .hover = { .color = on ? L.sel : L.hover }, .focusable = true, .focus = { .border_color = L.accent }, .border = 1, .border_color = BARE_CLEAR, .animate = L.fast,
                     .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name, .selected = on, .index = i + 1, .count = S.l.n }) {
                st = bare_this();
                bare_row(.width = 18) text(num, L.font, L.muted, false);
                bare_column(.width = BARE_GROW, .gap = 2, .clip = true) {
                    text(e->name, L.font, e->active ? L.text : L.muted, e->current);
                    text(where, 12, L.muted, false);
                }
                text(mark, 12, e->next ? L.accent : L.muted, false);
            }
            if (st.clicked || (st.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER)))) S.sel = i;
        }
}
static void action(const char *id, const char *s, StartDo what, int *go) { if (ui_button(bare_id(id), 0, s, start_no(what, &S.l, S.sel) == NULL, false).clicked) *go = (int)what; }
static void list_buttons(int *go) {
    const StartEntry *e = S.sel >= 0 && S.sel < S.l.n ? &S.l.e[S.sel] : NULL;
    if (e) {
        bare_row(.width = BARE_GROW, .gap = 6) {
            action("dp_up", "Earlier", START_UP, go);
            action("dp_down", "Later", START_DOWN, go);
            if (e->next) action("dp_not", "Don't start next", START_NOT_ONCE, go); else action("dp_once", "Start once", START_ONCE, go);
            if (e->active) action("dp_off", "Turn off", START_OFF, go); else action("dp_on", "Turn on", START_ON, go);
            action("dp_name", "Rename" ELL, START_RENAME, go);
            action("dp_remove", "Remove", START_REMOVE, go);
        }
        if (e->current) dk_label("This PC started with this entry, so you can't turn it off or remove it.");
    }
    bare_row(.width = BARE_GROW, .gap = 6) {
        if (S.l.n) action("dp_add", "New entry" ELL, START_ADD, go);
#ifdef _WIN32
        action("dp_files", "New start files for Windows" ELL, START_FILES, go);
#endif
        if (!S.none[0] && ui_button(BARE_ID("dp_back"), 0, "Restore" ELL, true, false).clicked) *go = (int)START_BACK;
    }
}
static void saved_pick(void) {
    wchar_t dir[ADDR_MAX] = L"", **v = NULL;
    dk_tables_folder(dir, ADDR_MAX);
    int n = shell_pick_files(plat_attrs(dir) != PLAT_ATTR_INVALID ? dir : NULL, L"Choose the saved start entries", &v);
    char *u = n > 0 ? u8_dup_w(v[0]) : NULL;
    for (int i = 0; i < n; i++) free(v[i]);
    free(v);
    if (u) restore(u);
    free(u);
}
static void field(const char *id, const char *name, char *buf, size_t cap) {
    BareBox b = dk_field_box();
    bare_column(.width = BARE_GROW, .gap = 5) {
        dk_label(name);
        bare_input(buf, cap, .id = bare_id(id), .style = &b, .width = BARE_GROW, .caret = L.accent, .label = name);
    }
}
#ifdef _WIN32
static bool has_windows(const DiskPartInfo *p, char *folder, size_t cap) {
    wchar_t root[300], file[400];
    if (!p->mount[0] || p->mount[1] != ':' || p->mount[2] || p->locked || !dk_root_of(p->mount, root)) return false;
    snprintf(folder, cap, "%.2s%cWindows", p->mount, 0x5C);
    if (dk_sample()) return !strcmp(p->mount, "C:");
    swprintf(file, 400, L"%lsWindows%cSystem32%cwinload.efi", root, 0x5C, 0x5C);
    return plat_attrs(file) != PLAT_ATTR_INVALID;
}
#endif
static void form_step(void) {
    const DiskList *l = dk_list();
    if (S.a.what == START_RENAME || S.a.what == START_ADD) field("dp_newname", "Name in the start menu", S.a.name, 101);
    if (S.a.what == START_ADD) {
        dk_label("Start partition");
        bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Start partition" })
            for (int i = 0; l && i < l->count; i++) for (int k = 0; k < l->disks[i].n_parts; k++) {
                const DiskPartInfo *p = &l->disks[i].parts[k];
                char t[200], z[32], note[80];
                if (p->kind != DISK_PART_EFI || !p->guid[0]) continue;
                disk_title(&l->disks[i], t, sizeof t);
                disk_size_text(p->length, z, sizeof z);
                snprintf(note, sizeof note, "Partition %d, %s", p->number, z);
                if (dk_choice(BARE_IDI("dp_esp", (uint32_t)(i * 200 + k)), IC_DRIVE, t, note, !strcmp(S.a.partition, p->guid), true)) snprintf(S.a.partition, sizeof S.a.partition, "%s", p->guid);
            }
        field("dp_path", "Start file on this partition", S.a.file, 260);
    }
#ifdef _WIN32
    if (S.a.what != START_FILES) return;
    static uint32_t serial = 0xFFFFFFFFu;
    static struct { int disk, part; char folder[16]; } w[26];
    static int n;
    if (serial != dk_list_serial()) {                             /* a drive that sleeps answers slowly, so not in each frame */
        serial = dk_list_serial();
        n = 0;
        for (int i = 0; l && i < l->count; i++) for (int k = 0; k < l->disks[i].n_parts && n < 26; k++)
            if (has_windows(&l->disks[i].parts[k], w[n].folder, sizeof w[n].folder)) { w[n].disk = i; w[n++].part = k; }
    }
    para("Use this when a PC doesn't find Windows, for example after a clone or when the start partition is damaged. Conqueror saves the old start files first.", L.text);
    dk_label("Windows drive");
    bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Windows drive" })
        for (int i = 0; l && i < n; i++) {
            if (w[i].disk >= l->count || w[i].part >= l->disks[w[i].disk].n_parts) continue;
            const DiskInfo *d = &l->disks[w[i].disk];
            char t[200], p[200];
            disk_part_title(&d->parts[w[i].part], p, sizeof p);
            disk_title(d, t, sizeof t);
            if (!start_part(d)) snprintf(t, sizeof t, "Its disk has no start partition");
            if (dk_choice(BARE_IDI("dp_win", (uint32_t)i), IC_DRIVE, p, t, !strcmp(S.a.windows, w[i].folder), start_part(d) != NULL)) start_ask_files(&S.a, d, w[i].folder);
        }
    if (!n) para("No drive has a complete Windows.", L.muted);
    if (S.a.disk && S.a.disk->style == DISK_MBR) {
        dk_label("Start partition");
        bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Start partition" }) for (int k = 0; k < S.a.disk->n_parts; k++) {
            const DiskPartInfo *p = &S.a.disk->parts[k];
            char t[200];
            if (p->logical || p->encrypted) continue;
            disk_part_title(p, t, sizeof t);
            if (dk_chip(BARE_IDI("dp_active", (uint32_t)k), t, t, S.a.part == p->number, true, 0)) { S.a.part = p->number; S.a.place = p->start; }
        }
        dk_label("Windows calls it the active partition.");
    }
#endif
}
static bool encrypted(void) {
    const DiskList *l = dk_list();
    for (int i = 0; l && i < l->count; i++) for (int k = 0; k < l->disks[i].n_parts; k++) if (l->disks[i].parts[k].encrypted && (l->disks[i].parts[k].system || S.a.what == START_FILES)) return true;
    return false;
}
static void sure_step(void) {
    para(S.sure, L.text);
    if (S.note[0]) bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_WARN, 14, L.warn); bare_row(.width = BARE_GROW) para(S.note, L.text); }
    if (encrypted() && S.a.what != START_RENAME)
        bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_LOCK, 14, L.warn); bare_row(.width = BARE_GROW) para("BitLocker can ask for the recovery key at the next start. Have it ready first.", L.text); }
    if (S.a.undo[0]) para(S.a.what == START_FILES ? "Conqueror saves the old start files first." : "Conqueror saves the old values first, so you can take this back.", L.muted);
}

void dk_start_sheet(bool esc) {
    if (dk_newpc_open()) { dk_newpc_sheet(esc); return; }
    static const char *const forms[] = { "Rename", "", "New entry", "", "New start files for Windows" };
    const char *title = (S.step == P_FORM || S.step == P_CHECK || S.step == P_SURE) && S.a.what >= START_RENAME ? forms[S.a.what - START_RENAME] : "";
    bool close = false;
    int go = -1;
    Step now = S.step;
    if (!title[0]) title = "How this PC starts";
    if (esc) { if (now == P_FORM || now == P_SURE) { S.step = now = P_LIST; S.error[0] = 0; } else if (now != P_RUN) { all_free(); return; } }
    SHEET("dp_sheet", title, 660) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
            ui_icon(IC_PLAY, 18, L.accent);
            bare_row(.width = BARE_GROW, .clip = true) text(title, 17, L.text, true);
            bare_row(.pad = { 4, 10, 4, 10 }, .radius = L.liquid ? 11.0f : 4.0f, .color = dk_alpha(L.warn, L.dark ? 40 : 50), .border = app.high_contrast ? 1.0f : 0, .border_color = L.warn)
                text("Experimental", 11.5f, L.text, true);
        }
        if (now == P_RIGHTS) {
            para("The PC has a list of what it can start: Windows, Linux, a stick. Here you can change the order, start one of them once, and add or remove entries.", L.text);
            para(T_ASK_RIGHTS, L.muted);
        } else if (now == P_READ || now == P_CHECK || now == P_RUN) dk_tank(0, now == P_READ ? "Reading the start entries" : now == P_CHECK ? "Checking" : "Saving", "", "");
        else if (now == P_LIST) { list_step(); list_buttons(&go); }
        else if (now == P_FORM) form_step();
        else if (now == P_SURE) sure_step();
        else {
            bare_row(.width = BARE_GROW, .gap = 10) { ui_icon(S.good ? IC_CHECK : IC_WARN, 16, S.good ? L.good : L.warn); bare_row(.width = BARE_GROW) para(S.end, L.text); }
            if (S.good && S.a.what == START_FILES) { char t[2400]; snprintf(t, sizeof t, "The old start files are in %s.", S.a.undo); para(t, L.muted); }
        }
        if (S.error[0] && (now == P_LIST || now == P_FORM || now == P_SURE)) bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_WARN, 14, L.danger); bare_row(.width = BARE_GROW) para(S.error, L.danger); }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_box(.width = BARE_GROW, .height = 1);
            if (now == P_RIGHTS) {
                if (ui_button(BARE_ID("dp_cancel"), 0, "Cancel", true, false).clicked) close = true;
                if (dk_start_button(BARE_ID("dp_go"), "Continue", false, true)) list_go();
            } else if (now == P_LIST) {
                if (ui_button(BARE_ID("dp_close"), 0, "Close", true, true).clicked) close = true;
            } else if (now == P_FORM || now == P_SURE) {
                if (ui_button(BARE_ID("dp_cancel"), 0, "Cancel", true, false).clicked) { S.step = P_LIST; S.error[0] = 0; }
                if (now == P_FORM && ui_button(BARE_ID("dp_next"), 0, "Continue", true, true).clicked) check_go();
                if (now == P_SURE && dk_start_button(BARE_ID("dp_save"), S.a.what == START_REMOVE ? "Remove" : S.a.what == START_BACK ? "Restore" : S.a.what == START_FILES ? "Make start files" : "Save", S.a.what == START_REMOVE, true)) run();
            } else if (now == P_END) {
                if (S.good && S.a.what != START_BACK && S.a.what != START_FILES && ui_button(BARE_ID("dp_undo"), IC_HISTORY, "Take back", true, false).clicked) go = -2;
                if (ui_button(BARE_ID("dp_done"), 0, "Done", true, true).clicked) { if (S.none[0]) close = true; else list_go(); }
            } else if (now != P_RUN && ui_button(BARE_ID("dp_stop"), 0, "Cancel", true, false).clicked) close = true;
        }
    }
    if (go == -2) { char file[sizeof S.a.undo]; snprintf(file, sizeof file, "%s", S.a.undo); S.step = P_LIST; restore(file); }
    else if (go == (int)START_BACK) saved_pick();
    else if (go >= 0) change((StartDo)go);
    if (close) all_free();
}

/* ---- for the view and the commands ---- */

bool dk_start_open(void) { return S.step != P_NONE || dk_newpc_open(); }
bool dk_start_runs(void) { return S.step == P_RUN || dk_newpc_runs(); }
bool dk_start_cmd(int cmd) {
    if (dk_newpc_cmd(cmd)) return true;
    if (cmd != UC_DISKS_PCSTART) return false;
    if (S.step == P_RUN) return true;
    if (dk_change_open()) { app_toast("Another disk job is running. Wait until it finishes."); return true; }
    all_free();
    S.step = P_RIGHTS;
    if (dk_rights()) list_go();
    return true;
}
void dk_start_quit(void) {
    dk_newpc_quit();
    for (int k = 0; S.step == P_RUN && S.read && k < 500; k++) { DiskReadInfo i; disk_read_info(S.read, &i); if (i.state >= DISK_READ_DONE) break; plat_sleep(20); }      /* a few values: it ends soon */
    all_free();
}
