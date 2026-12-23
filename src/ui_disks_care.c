/* ui_disks_care.c: the care of a disk on the page Tools (docs/plans/m24-disk-suite.md, features 149, 151, 185, 261 and 262).
 *
 * TRIM, the state of a disk, a drive in a folder, the stop of the motor and the levels of noise and power. None of them changes a file, so
 * there is no plan. The words are in docs/notes/m24-disks-wording.md. The work is in the request `care` of the session. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui_commands.h"
#include "util.h"
#include "words.h"
#include "json.h"
#include "plat/plat_ui.h"
#ifdef CONQUEROR_DEV_TOOLS
#include "ui_disks_sample.h"
#endif

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

#ifdef _WIN32
#define CARE_WEEK "Windows does this each week."
#define CARE_STATE "Offline or read-only", "", ""
#define CARE_AWAY ""
#else
#define CARE_WEEK "Many Linux systems do this each week."
#define CARE_STATE "Read-only or not", "", "The disk is writable again after a restart, or when you connect it again."
#define CARE_AWAY " Its drives unmount first."
#endif

typedef struct Care { int cmd; const char *word; uint32_t glyph; const char *name, *line, *about, *more, *button, *done; bool part, system; } Care;   /* system: also for the disk of the system */
static const Care cares[] = {
    { UC_DISKS_TRIM, "trim", 0xE945, "TRIM", "Keeps an SSD fast", "Tells the SSD which space is free, so it can prepare that space for new files. Your files don't change.", CARE_WEEK " Use it after you deleted a lot.",
      "Run TRIM", "The SSD knows which space is free.", true, true },
    { UC_DISKS_STATE, "state", IC_LOCK, "Disk state", CARE_STATE, "Change", "The disk has its new state.", false, false },
    { UC_DISKS_FOLDER, "folder", IC_FOLDER, "Show in a folder", "A drive without a letter", "The drive shows in an empty folder on another drive. It keeps its letter too.", "The folder must be on an NTFS drive in this PC.",
      "Show there", "The drive shows in the folder.", true, false },
    { UC_DISKS_LEVELS, "power", 0xE767, "Noise and power", "Levels of a hard disk", "Some hard disks have levels for noise and power. Many disks go back to their own levels when the PC restarts.", "",
      "Change", "The disk has its new levels.", false, true },
    { UC_DISKS_PARK, "sleep", 0xE708, "Stop the motor", "For a hard disk at rest", "Conqueror writes the cache of the disk first, then the motor stops. It starts again when an app opens a file on the disk.", "",
      "Stop motor", "The motor stops.", false, false },
};

static struct {
    const Care *care;
    DiskInfo *disk;
    int part;                  /* -1: the full disk */
    DiskRead *read;
    double at;
    bool asks_levels, have_levels, ended, away;
    bool offline, read_only;
    int apm, aam, apm_was, aam_was;
    char folder[ADDR_MAX * 3], error[300], more[300];
} C;

/* The session of Linux knows only these (disk/src/write/care.rs). */
static bool care_here(int cmd) {
#ifdef _WIN32
    (void)cmd;
    return true;
#else
    return cmd == UC_DISKS_TRIM || cmd == UC_DISKS_STATE || cmd == UC_DISKS_LEVELS || cmd == UC_DISKS_PARK;
#endif
}
static const Care *care_of(int cmd) { for (int i = 0; i < countof(cares); i++) if (cares[i].cmd == cmd && care_here(cmd)) return &cares[i]; return NULL; }
bool dk_is_care(int cmd) { return care_of(cmd) != NULL; }
bool dk_care_open(void) { return C.care != NULL; }
void dk_care_free(void) {
    disk_read_free(C.read);
    disk_info_free(C.disk);
    memset(&C, 0, sizeof C);
}

static bool possible(const Care *c, char *why, size_t cap) {
    const DiskInfo *d = dk_disk();
    const DiskPartInfo *p = dk_part();
    bool changes = c->cmd == UC_DISKS_STATE || c->cmd == UC_DISKS_FOLDER;
    why[0] = 0;
    if (!d) snprintf(why, cap, "Select a disk first.");
    else if (d->error) snprintf(why, cap, "Couldn't read this disk (" W_ERR_TEXT ").", W_ERR_ARG(d->error));
    else if (c->part && !p) snprintf(why, cap, "Select a partition first.");
    else if (c->part && p->locked) snprintf(why, cap, "This drive is locked. Unlock it first.");
    else if (c->cmd == UC_DISKS_TRIM && !p->mount[0]) snprintf(why, cap, "Select a drive that you can open first.");
    else if (c->cmd == UC_DISKS_FOLDER && (!p->fs[0] || p->kind != DISK_PART_DATA)) snprintf(why, cap, "Select a drive that you can open first.");
    else if (!c->system && d->system) snprintf(why, cap, "This isn't possible for the disk of " W_OS ".");
    else if (changes && disk_queue_is(dk_planned(), d)) snprintf(why, cap, "This disk has planned changes. Run them or clear the list first.");
    else if (changes || c->cmd == UC_DISKS_PARK) return dk_can_write(d, why, cap);
    return !why[0];
}

/* ---- the work ----------------------------------------------------------------------------------------------------------- */

static void start(const char *args, bool ask) {
    const DiskPartInfo *p = C.care->part && C.part >= 0 ? &C.disk->parts[C.part] : NULL;
    disk_read_free(C.read);
    C.error[0] = C.more[0] = 0;
    C.asks_levels = ask;
    C.read = dk_read("care", C.disk, p, args, true);
    if (!C.read) snprintf(C.error, sizeof C.error, "Couldn't start. Nothing changed.");
}

static void go(void) {
    char a[ADDR_MAX * 6 + 80], f[ADDR_MAX * 6];
    size_t k = 0;
    switch (C.care->cmd) {
    case UC_DISKS_STATE:
        k = (size_t)snprintf(a, sizeof a, "{\"do\":\"state\"");
        if (C.offline != C.disk->offline) k += (size_t)snprintf(a + k, sizeof a - k, ",\"offline\":%s", C.offline ? "true" : "false");
        if (C.read_only != C.disk->read_only) k += (size_t)snprintf(a + k, sizeof a - k, ",\"read_only\":%s", C.read_only ? "true" : "false");
        snprintf(a + k, sizeof a - k, "}");
        break;
    case UC_DISKS_LEVELS:
        k = (size_t)snprintf(a, sizeof a, "{\"do\":\"power\"");
        if (C.apm != C.apm_was) k += (size_t)snprintf(a + k, sizeof a - k, ",\"apm\":%d", C.apm);
        if (C.aam != C.aam_was) k += (size_t)snprintf(a + k, sizeof a - k, ",\"aam\":%d", C.aam);
        snprintf(a + k, sizeof a - k, "}");
        break;
    case UC_DISKS_FOLDER:
        for (const char *s = C.folder; *s && k + 3 < sizeof f; s++) { if (*s == 0x5C || *s == '"') f[k++] = 0x5C; f[k++] = *s; }
        f[k] = 0;
        snprintf(a, sizeof a, "{\"do\":\"folder\",\"on\":%s,\"folder\":\"%s\"}", C.away ? "false" : "true", f);
        break;
    default: snprintf(a, sizeof a, "{\"do\":\"%s\"}", C.care->word); break;
    }
    start(a, false);
}

static const char *fail_text(const char *code, const char *message) {
    if (!strcmp(code, "folder")) return "The folder must be empty and on an NTFS drive in this PC.";
    if (!strcmp(code, "changed")) return "The folder doesn't show this drive any more.";
    if (!strcmp(code, "cancelled")) return "Nothing changed, because " W_OS " didn't get your permission.";
    if (!strcmp(code, "denied") && strstr(message, "use")) return "An app uses a file on this disk. Close it and try again.";
    if (!strcmp(code, "locked") || !strcmp(code, "busy")) return "An app uses a file on this disk. Close it and try again.";
    if (!strcmp(code, "unsupported")) return C.disk->bus == DISK_BUS_USB ? "This disk or its USB adapter doesn't support that." : "This disk doesn't support that.";
    if (!strcmp(code, "identity")) return "This isn't the disk that was in the list. Refresh the disks.";
    if (!strcmp(code, "check")) return "This isn't possible for the disk of " W_OS ".";
    return C.asks_levels ? "The disk couldn't be read." : "The disk didn't take the change.";
}

static void take(void) {
    DiskReadInfo i;
    if (!C.read) return;
    disk_read_info(C.read, &i);
    if (i.state == DISK_READ_ASKING || i.state == DISK_READ_RUNNING) return;
    if (i.state == DISK_READ_DONE) {
        const JsonNode *r = disk_read_result(C.read);
        if (C.care->cmd == UC_DISKS_LEVELS) {
            C.apm = C.apm_was = (int)json_get_num(r, "apm", -1);
            C.aam = C.aam_was = (int)json_get_num(r, "aam", -1);
            C.have_levels = true;
            if (C.apm < 0 && C.aam < 0) snprintf(C.error, sizeof C.error, "This disk has no levels to change.");
        }
        C.ended = !C.asks_levels;
        if (C.ended && (C.care->cmd == UC_DISKS_STATE || C.care->cmd == UC_DISKS_FOLDER)) dk_refresh();
    } else if (i.state == DISK_READ_FAILED) {
        snprintf(C.error, sizeof C.error, "%s", fail_text(i.code, i.message));
        snprintf(C.more, sizeof C.more, "%s", i.message);
    }
    disk_read_free(C.read);
    C.read = NULL;
}

bool dk_care_cmd(int cmd) {
    const Care *c = care_of(cmd);
    char why[260];
    if (!c) return false;
    if (!possible(c, why, sizeof why)) { app_toast("%s", why); return false; }
    DiskInfo *d = disk_info_copy(dk_disk());
    if (!d) return false;
    int part = -1;
    for (int i = 0; c->part && i < d->n_parts; i++) if (d->parts[i].start == dk_part()->start) part = i;
    dk_care_free();
    C.care = c;
    C.disk = d;
    C.part = part;
    C.at = bare_time();
    C.offline = d->offline;
    C.read_only = d->read_only;
    C.apm = C.aam = C.apm_was = C.aam_was = -1;
    if (part >= 0 && strlen(d->parts[part].mount) > 3 && cmd == UC_DISKS_FOLDER) { C.away = true; snprintf(C.folder, sizeof C.folder, "%s", d->parts[part].mount); }
    if (cmd == UC_DISKS_LEVELS && dk_write_rights()) start("{\"do\":\"power\"}", true);
    return true;
}

/* ---- the sheet ---------------------------------------------------------------------------------------------------------------- */

static void levels(const char *id, const char *name, const int *at, const char *const *names, int n, int *v) {
    if (*v < 0) return;
    dk_label(name);
    bare_row(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = name })
        for (int i = 0; i < n; i++) {
            /* a disk can have a level between two of ours: the nearest one below it is on */
            bool on = i + 1 < n ? *v >= at[i] && *v < at[i + 1] : *v >= at[i];
            if (dk_chip(BARE_IDI(id, (uint32_t)i), names[i], names[i], on, !C.read, 0) && !on) *v = at[i];
        }
}

void dk_care_sheet(bool esc) {
    static const int apm[] = { 0, 1, 128, 254 }, aam[] = { 0, 128, 254 };
    static const char *const apm_names[] = { "Off", "Save power", "Balanced", "Fast" }, *const aam_names[] = { "Off", "Quiet", "Fast" };
    const Care *c = C.care;
    char title[300], part[200];
    bool close = false, run = false;
    take();
    bool busy = C.read != NULL, armed = bare_time() - C.at > 0.25;
    if (esc) { if (busy) disk_read_stop(C.read); else close = true; }
    disk_title(C.disk, title, sizeof title);
    if (C.part >= 0) { disk_part_title(&C.disk->parts[C.part], part, sizeof part); dk_join(title, sizeof title, part); }
    SHEET("dc_sheet", c->name, 480.0f) {
        bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) {
            ui_icon(c->glyph, 18, L.accent);
            bare_column(.width = BARE_GROW, .gap = 2, .clip = true) {
                text(c->name, 17, L.text, true);
                text(title, 12.5f, L.muted, false);
            }
        }
        if (C.ended) para(C.away ? "The drive doesn't show in the folder any more." : c->done, L.text);
        else {
            if (c->about[0]) para(c->about, L.muted);
            if (c->more[0]) para(c->more, L.muted);
            if (c->cmd == UC_DISKS_STATE) {
#ifdef _WIN32
                dk_check(BARE_ID("dc_off"), "Offline", &C.offline);
                bare_row(.width = BARE_GROW, .pad = { 0, 0, 6, 27 }) para("The drives of the disk go away until you turn this off. Close your files on it first.", L.muted);
#endif
                dk_check(BARE_ID("dc_ro"), "Read-only", &C.read_only);
                bare_row(.width = BARE_GROW, .pad = { 0, 0, 6, 27 }) para("No app can change or delete a file on the disk." CARE_AWAY, L.muted);
            } else if (c->cmd == UC_DISKS_FOLDER) {
                bare_row(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "What to do" }) {
                    if (dk_chip(BARE_ID("dc_show"), "Show", "Show", !C.away, !busy, 0)) C.away = false;
                    if (dk_chip(BARE_ID("dc_hide"), "Remove from a folder", "Remove from a folder", C.away, !busy, 0)) C.away = true;
                }
                bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                    bare_row(.width = BARE_GROW, .clip = true) text(C.folder[0] ? C.folder : "No folder yet", L.font, C.folder[0] ? L.text : L.muted, false);
                    if (ui_button(BARE_ID("dc_pick"), IC_FOLDER, "Choose folder" ELL, !busy, !C.folder[0]).clicked && armed) {
                        wchar_t got[ADDR_MAX];
                        if (shell_pick_folder(NULL, got, ADDR_MAX)) { char *s = u8_dup_w(got); if (s) snprintf(C.folder, sizeof C.folder, "%s", s); free(s); C.error[0] = C.more[0] = 0; }
                    }
                }
            } else if (c->cmd == UC_DISKS_LEVELS && C.have_levels) {
                levels("dc_aam", "Noise", aam, aam_names, countof(aam), &C.aam);
                levels("dc_apm", "Power", apm, apm_names, countof(apm), &C.apm);
            }
        }
        if (C.error[0]) bare_column(.width = BARE_GROW, .gap = 3) {
            para(C.error, L.danger);
            if (C.more[0]) para(C.more, L.muted);
        }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW) if (busy) dk_label(C.asks_levels ? "Reading" ELL : "Working" ELL);
            if (C.ended) { if (ui_button(BARE_ID("dc_done"), 0, "Done", true, true).clicked) close = true; }
            else {
                bool read = c->cmd == UC_DISKS_LEVELS && !C.have_levels, none = C.have_levels && C.apm < 0 && C.aam < 0;
                bool ready = !busy && !none;
                if (c->cmd == UC_DISKS_STATE) ready = ready && (C.offline != C.disk->offline || C.read_only != C.disk->read_only);
                if (c->cmd == UC_DISKS_FOLDER) ready = ready && C.folder[0];
                if (C.have_levels) ready = ready && (C.apm != C.apm_was || C.aam != C.aam_was);
                if (busy && c->cmd == UC_DISKS_TRIM) { if (ui_button(BARE_ID("dc_stop"), 0, "Stop", true, false).clicked) disk_read_stop(C.read); }
                else if (ui_button(BARE_ID("dc_close"), 0, none ? "Close" : "Cancel", !busy, none).clicked) close = true;
                if (!none && ui_button(BARE_ID("dc_go"), dk_write_rights() ? 0 : IC_SHIELD, read ? "Read levels" : C.away ? "Remove" : c->button, ready, true).clicked && armed) run = true;
            }
        }
    }
    if (run) { if (c->cmd == UC_DISKS_LEVELS && !C.have_levels) start("{\"do\":\"power\"}", true); else go(); }
    if (close) dk_care_free();
}

/* ---- the tiles, for the page Tools ----------------------------------------------------------------------------------------------- */

/* One tile of the page. True: the user opens it. why: the reason that it is not possible now, or "". */
bool dk_tile(BareId id, uint32_t glyph, const char *name, const char *line, const char *why, bool shield, float w) {
    BareState s = { 0 };
    char all[500];
    bool ok = !why[0];
    snprintf(all, sizeof all, "%s. %s", name, ok ? line : why);
    bare_row(.id = id, .width = w, .height = 58, .pad = { 0, 12, 0, 14 }, .gap = 13, .align = BARE_CENTER, .radius = L.liquid ? 14.0f : 5.0f, .color = L.field, .border = 1,
             .border_color = app.high_contrast ? L.edge : BARE_CLEAR, .hover = { .color = ok ? L.hover : L.field }, .focus = { .border_color = L.accent }, .focusable = ok,
             .cursor = ok ? BARE_CURSOR_DEFAULT : BARE_CURSOR_NOT_ALLOWED, .animate = L.fast, .a11y = { .role = BARE_ROLE_BUTTON, .label = all, .disabled = !ok }) {
        s = bare_this();
        ui_icon(glyph, 17, ok ? L.accent : L.faint);
        bare_column(.width = BARE_GROW, .gap = 2, .clip = true) {
            text(name, L.font, ok ? L.text : L.faint, true);
            text(line, 12, ok ? L.muted : L.faint, false);
        }
        if (shield) ui_icon(IC_SHIELD, 12, L.faint);
    }
    if (!ok) ui_arc_tip(id, s, why); else if (shield) ui_arc_tip(id, s, T_ASK_RIGHTS);
    return ok && (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE))));
}

void dk_care_tiles(float w, int cols) {
    for (int i = 0; i < countof(cares);) bare_row(.width = BARE_GROW, .gap = 8) for (int k = 0; k < cols && i < countof(cares); i++) {
        const Care *c = &cares[i];
        if (!care_here(c->cmd)) continue;
        k++;
        char why[260];
        possible(c, why, sizeof why);
        if (dk_tile(BARE_IDI("dc_tile", (uint32_t)i), c->glyph, c->name, c->line, why, !dk_write_rights(), w)) ui_cmd(c->cmd, active_tab());
    }
}
