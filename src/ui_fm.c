/* ui_fm.c: Conqueror as the default file manager, the Conqueror side (ui_fm.h, docs/plans/m14-default-fm.md). */
#include "app.h"
#include "ui_fm.h"
#include "ui_commands.h"
#include "portable.h"
#include "plat/plat_fm.h"
#include "plat/plat_dialogs.h"
#include "plat/plat_explorer.h"
#include "plat/plat_sync.h"
#include "explorerkeep.h"
#include "db.h"
#include "picker.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static wchar_t launcher[ADDR_MAX];

static const wchar_t *launcher_path(void) {
    if (!launcher[0] && !plat_fm_launcher_path(launcher, ADDR_MAX)) launcher[0] = 0;
    return launcher;
}

static bool any_option(void) {
    return plat_fm_any_option() || plat_dialogs_state() != PLAT_DIALOGS_OFF;
}

/* The helper reads the options again (it starts when it does not run, and stops when no option is on). The Run
 * value starts it at sign-in while an option is on. */
static void helper_refresh(void) {
    plat_fm_set_autostart(any_option());
    plat_fm_run_helper(L"--background", false, NULL);   /* a helper that runs reads them again */
}

UiFmState ui_fm_state(bool all) {
    switch (plat_fm_state(all ? PLAT_FM_ALL : PLAT_FM_USER, launcher_path())) {
    case PLAT_FM_ON: return UI_FM_ON;
    case PLAT_FM_RESET: return UI_FM_RESET;
    default: return UI_FM_OFF;
    }
}

bool ui_fm_option(int o) { return plat_fm_option((PlatFmOpt)o); }

/* Portable mode writes nothing to the registry, so the default file manager setting can't change
 * (docs/plans/m14-workspaces.md, section 4). */
static bool portable_refuses(void) {
    if (!portable_env()) return false;
    app_toast("You can't change the default file manager in portable mode, which writes " W_NOTHING_REG ".");
    return true;
}

void ui_fm_set_option(int o, bool on) {
    if (portable_refuses()) return;
    if (plat_fm_set_option((PlatFmOpt)o, on) != PLAT_ERR_SUCCESS) { app_toast("Couldn't save the setting."); return; }
    helper_refresh();
}

/* ---- File Explorer: its memory, a restart, new drives --------------------------------------------------------- */

#ifdef _WIN32
static void set_value(PlatFmOpt o, uint32_t v) {
    if (portable_refuses()) return;
    if (plat_fm_set_option_value(o, v) != PLAT_ERR_SUCCESS) { app_toast("Couldn't save the setting."); return; }
    helper_refresh();
}
int  ui_fm_keep(void) { uint32_t v = plat_fm_option_value(PLAT_FM_OPT_KEEP); return v < KEEP_MODES ? (int)v : KEEP_OFF; }
int  ui_fm_keep_limit(void) { return keep_limit_of(plat_fm_option_value(PLAT_FM_OPT_KEEP_LIMIT)); }
int  ui_fm_drives(void) { uint32_t v = plat_fm_option_value(PLAT_FM_OPT_DRIVES); return v <= PLAT_FM_DRIVES_OPEN ? (int)v : 0; }
void ui_fm_set_keep(int mode) { set_value(PLAT_FM_OPT_KEEP, (uint32_t)mode); }
void ui_fm_set_keep_limit(int mb) { set_value(PLAT_FM_OPT_KEEP_LIMIT, (uint32_t)mb); }
void ui_fm_set_drives(int what) { set_value(PLAT_FM_OPT_DRIVES, (uint32_t)what); }

int ui_fm_explorer_mb(void) {
    static uint64_t at;
    static int mb;
    if (!at || now_ms() - at > 3000) {
        PlatExplorer e;
        mb = plat_explorer_read(&e) ? (int)(e.ram / 1048576) : 0;
        at = now_ms();
    }
    return mb;
}

/* The worker of a restart. done is the last thing that it writes. */
static struct { PlatThread *thread; PlatAtomic done; KeepWhy why; PlatErr err; int before, after; } xr;

static int explorer_mb(void) { PlatExplorer e; return plat_explorer_read(&e) ? (int)(e.ram / 1048576) : 0; }

static unsigned restart_work(void *arg) {
    (void)arg;
    PlatExplorerNow n;
    xr.why = KEEP_SAFE;
    xr.err = PLAT_ERR_SUCCESS;
    if (plat_explorer_now(&n)) xr.why = keep_safe(&(KeepFacts){ .screen_free = n.screen_free, .folder_window = n.folder_window, .copy_window = n.copy_window, .io = n.io }, true);
    if (xr.why == KEEP_SAFE) {
        xr.before = explorer_mb();
        xr.err = plat_explorer_restart(true);
        if (xr.err == PLAT_ERR_SUCCESS) plat_sleep(3000);        /* it needs a moment before its memory says something */
        xr.after = explorer_mb();
    }
    plat_atomic_set(&xr.done, 1);
    bare_wake();
    return 0;
}

bool ui_fm_explorer_restarts(void) { return xr.thread != NULL; }

bool ui_fm_explorer_restart(void) {
    if (xr.thread) return true;
    xr.done = 0;
    xr.thread = plat_thread_start(restart_work, NULL);
    if (!xr.thread) { app_toast("Couldn't restart File Explorer."); return false; }
    app_toast("Restarting File Explorer\xE2\x80\xA6");
    return true;
}

static void restart_look(void) {
    if (!xr.thread || !plat_atomic_get(&xr.done)) return;
    plat_thread_free(xr.thread);
    xr.thread = NULL;
    if (xr.why != KEEP_SAFE) app_toast("%s", keep_why_text(xr.why));
    else if (xr.err == PLAT_ERR_ACCESS_DENIED) app_toast("Conqueror runs as an administrator, so it can't restart File Explorer.");
    else if (xr.err != PLAT_ERR_SUCCESS) app_toast("File Explorer didn't restart (error %u). Press Ctrl+Shift+Esc to run explorer.exe.", (unsigned)xr.err);
    else if (xr.before > xr.after && xr.after) app_toast("Restarted File Explorer. It uses %d MB less memory now.", xr.before - xr.after);
    else app_toast("Restarted File Explorer.");
}
#endif

/* The undo of :fm on and :fm off (this user): the other one. */
static void undo_run(void *ctx) { ui_fm_run((int)(intptr_t)ctx, false, NULL); }

static bool set_user(bool on) {
    const wchar_t *l = launcher_path();
    if (on && (!l[0] || plat_attrs(l) == PLAT_ATTR_INVALID)) {
        app_toast("A part of Conqueror is missing, so folders can't open here. Install Conqueror again.");
        return false;
    }
    PlatErr e = on ? plat_fm_set(PLAT_FM_USER, l) : plat_fm_undo(PLAT_FM_USER);
    if (e != PLAT_ERR_SUCCESS) {
        app_toast(on ? "Couldn't make Conqueror open folders (error %u)." : "Couldn't give folders back to " W_FM " (error %u).",
                  (unsigned)e);
        return false;
    }
    /* Win+E: newer Windows builds ignore the Win+E key, so the helper catches the Explorer window. (ConquerorOpen.exe
     * --set user, which setup runs, does the same.) */
    plat_fm_set_option(PLAT_FM_OPT_WATCH, on);
    plat_fm_set_option(PLAT_FM_OPT_DECIDED, true);
    helper_refresh();
    ui_undo_custom("the folder setting", undo_run, NULL, (void *)(intptr_t)(on ? UC_FM_OFF : UC_FM_ON));
    app_toast(on ? W_FM_NOW
                 : "Folders open in " W_FM " again.");
    app.toast_undo = true;
    return true;
}

static bool set_all(bool on) {
    uint32_t code = 1;
    if (!plat_fm_run_helper(on ? L"--set all" : L"--undo all", true, &code)) {
        app_toast(W_OS " didn't give administrator rights, so nothing changed.");
        return false;
    }
    if (code != 0) {
        app_toast("Couldn't change the setting for every user (error %u).", (unsigned)code);
        return false;
    }
    plat_fm_set_option(PLAT_FM_OPT_DECIDED, true);
    app_toast(on ? "Folders open in Conqueror for every user of this PC." : "Folders open in " W_FM " again for every user.");
    return true;
}

bool ui_fm_run(int id, bool all, const wchar_t *path) {
    if ((id == UC_FM_ON || id == UC_FM_OFF) && portable_refuses()) return false;
    switch (id) {
    case UC_FM_ON: return all ? set_all(true) : set_user(true);
    case UC_FM_OFF: return all ? set_all(false) : set_user(false);
    case UC_EXPLORER:
        if (!path || !path[0]) { app_toast("Open a folder first."); return false; }
        if (!plat_fm_open_in_explorer(path)) { app_toast(W_FM_FAILED); return false; }
        return true;
    }
    return false;
}

/* ---- the Open and Save dialogs of other apps ------------------------------------------------------------------------- */

#define DLG_APPS 32
static wchar_t *dlg_app[DLG_APPS];
static bool dlg_failed[DLG_APPS];
static int dlg_apps = -1;          /* -1: read the list again */
static int dlg_state = -1;

static void dlg_add(void *ctx, const wchar_t *exe, bool failed) {
    (void)ctx;
    if (dlg_apps >= DLG_APPS || !(dlg_app[dlg_apps] = _wcsdup(exe))) return;
    dlg_failed[dlg_apps++] = failed;
}

int ui_dialogs_apps(const wchar_t **exe, bool *failed, int max) {
    if (dlg_apps < 0) {
        for (int i = 0; i < DLG_APPS; i++) { free(dlg_app[i]); dlg_app[i] = NULL; }
        dlg_apps = 0;
        plat_dialogs_apps(dlg_add, NULL);
    }
    int n = dlg_apps < max ? dlg_apps : max;
    for (int i = 0; i < n; i++) { exe[i] = dlg_app[i]; failed[i] = dlg_failed[i]; }
    return n;
}

void ui_dialogs_exclude(const wchar_t *exe, bool on) {
    if (plat_dialogs_exclude(exe, on) != PLAT_ERR_SUCCESS) app_toast("Couldn't save the setting.");
    dlg_apps = -1;
}

bool ui_dialogs_possible(void) { return !portable_env() && plat_dialogs_available(); }

UiFmState ui_dialogs_state(void) {
    if (dlg_state < 0) dlg_state = (int)plat_dialogs_state();
    return dlg_state == PLAT_DIALOGS_ON ? UI_FM_ON : dlg_state == PLAT_DIALOGS_RESET ? UI_FM_RESET : UI_FM_OFF;
}

void ui_dialogs_set(bool on) {
    if (!ui_dialogs_possible() && on) return;
    PlatErr e = on ? plat_dialogs_set() : plat_dialogs_undo();
    dlg_state = -1;
    helper_refresh();   /* it catches the dialogs that the DLL does not get */
    if (e != PLAT_ERR_SUCCESS) app_toast("Couldn't change the file dialogs of other apps (error %u).", (unsigned)e);
    else app_toast(on ? "Your apps now use Conqueror to open and save files."
                      : "Your apps use the " W_OS " dialogs again.");
}

static bool others_can(void) {
#ifdef _WIN32
    return ui_dialogs_possible() || (!portable_env() && ui_dialogs_state() != UI_FM_OFF);
#else
    return false;
#endif
}
bool ui_dialogs_on(void) { return others_can() ? ui_dialogs_state() == UI_FM_ON : picker_enabled(); }

void ui_dialogs_use(bool on) {
    if (others_can()) {
        ui_dialogs_set(on);
        if ((ui_dialogs_state() == UI_FM_ON) != on) return;   /* it tells the error */
    } else app_toast(on ? "Conqueror now uses its own picker." : "Conqueror uses the " W_OS " dialogs again.");
    db_set_bool("dialogs.conqueror", on);
}

/* At start: repairs the registration, and tells one time about a program in which the picker failed twice. */
static void dialogs_start(void) {
    plat_dialogs_repair();
    const wchar_t *exe[DLG_APPS];
    bool failed[DLG_APPS];
    int n = ui_dialogs_state() == UI_FM_OFF ? 0 : ui_dialogs_apps(exe, failed, DLG_APPS);
    for (int i = 0; i < n; i++) {
        char *path = failed[i] ? u8_dup_w(exe[i]) : NULL, key[1200];
        if (!path) continue;
        snprintf(key, sizeof key, "dialog.told|%s", path);
        free(path);
        if (db_get_bool(key, false)) continue;
        db_set_bool(key, true);
        char *name = u8_dup_w(path_leaf(exe[i]));
        app_toast("The Conqueror dialog failed in %s, so that app uses the " W_OS " dialog. Settings > Startup changes it.",
                  name ? name : "an app");
        free(name);
        return;
    }
}

/* At start, Conqueror asks at most this many times (once in each start) whether folders open here. A choice in
 * Settings, with :fm or in setup stops the question. */
#define FM_ASK_MAX 2

static void ask_default(void) {
    /* a capture or a recording does not ask (its toasts would change), unless CONQUEROR_FM_ASK is set to test the
     * question */
    const char *capture = getenv("BARE_CAPTURE"), *record = getenv("BARE_RECORD"), *test = getenv("CONQUEROR_FM_ASK");
    if (((capture && capture[0]) || (record && record[0])) && !(test && test[0])) return;
    if (plat_fm_option(PLAT_FM_OPT_DECIDED) || ui_fm_state(true) == UI_FM_ON) return;
    uint32_t asked = plat_fm_option_value(PLAT_FM_OPT_ASKED);
    if (asked >= FM_ASK_MAX) return;
    const wchar_t *l = launcher_path();
    if (!l[0] || plat_attrs(l) == PLAT_ATTR_INVALID) return;   /* a build with no helper can't do it */
    plat_fm_set_option_value(PLAT_FM_OPT_ASKED, asked + 1);
    app_toast("Open folders from the desktop and other apps in Conqueror? You can change this in Settings > Startup.");
    app.toast_cmd = UC_FM_ON;
    app.toast_cmd_label = "Make default";
    bare_wake_in(12.2f);
}

void ui_fm_start(void) {
    if (portable_env() || plat_test_run()) return;   /* no helper, no question: portable mode and a hidden test do not change the registry */
    dialogs_start();
    if (any_option()) plat_fm_run_helper(L"--background", false, NULL);   /* exits at once when one already runs */
    UiFmState st = ui_fm_state(false);
    if (st == UI_FM_RESET)
        app_toast(W_OS " reset the folder setting, so folders open in " W_FM ". Set it again in Settings > Startup.");
    else if (st == UI_FM_OFF)
        ask_default();
}

/* --fm <folder>: the folder, and until when a late "Show in folder" item can come (ms of now_ms; 0: none). */
static wchar_t expect_folder[ADDR_MAX], expect_norm[ADDR_MAX];   /* as the launcher gave it, and normalized */
static uint64_t expect_from, expect_until;
#define EXPECT_MS 12000   /* the launcher keeps its shell window for 10 s after the start */
#define EXPECT_FAST_MS 2000   /* the usual item comes in this time: look often, so the list selects it at once */

void ui_fm_expect_select(const wchar_t *folder) {
    if (!folder || !folder[0]) return;
    wcsncpy(expect_folder, folder, ADDR_MAX - 1);
    expect_folder[ADDR_MAX - 1] = 0;
    if (!path_normalize(expect_norm, ADDR_MAX, folder)) wcsncpy(expect_norm, expect_folder, ADDR_MAX);
    expect_from = now_ms();
    expect_until = expect_from + EXPECT_MS;
}

/* An item for the folder of this window: the active tab selects it. True when it came. The window takes it only
 * while the active tab shows that folder; else the launcher opens a new window for it. */
#ifndef __linux__
static bool take_select(void) {
    if (!expect_until) return false;
    uint64_t now = now_ms();
    if (now > expect_until) { expect_until = 0; return false; }
    bare_wake_in(now - expect_from < EXPECT_FAST_MS ? 0.03f : 0.25f);   /* look again while the launcher can post */
    Tab *t = active_tab();
    if (!t || t->kind != LOC_DIR || !t->path || plat_path_cmp(t->path, expect_norm) != 0) return false;
    wchar_t name[NAME_MAX_U8];
    if (!plat_fm_take_select(expect_folder, name, NAME_MAX_U8)) return false;
    u8_from_w(t->pending_focus, NAME_MAX_U8, name, -1);
    bare_wake();
    return true;
}
#endif

#ifdef __linux__
/* The launcher asks each window. A tab that shows the folder becomes the active tab and selects the item. */
static bool take_asked(void) {
    static bool started;
    static wchar_t folder[ADDR_MAX], name[NAME_MAX_U8];
    if (!started) { started = true; plat_fm_listen(bare_wake); }
    if (!plat_fm_asked(folder, ADDR_MAX, name, NAME_MAX_U8)) return false;
    Tab *t = NULL;
    for (int k = -1; k < app.tab_count && !t; k++) {              /* the active tab goes first */
        Tab *c = k < 0 ? active_tab() : app.tabs[k];
        if (!c || c->kind != LOC_DIR || !c->path || plat_path_cmp(c->path, folder) != 0) continue;
        t = c;
        if (k >= 0) { app.active = k; app.pane = 0; app_show_files(); }
    }
    if (t && name[0]) {
        char u[NAME_MAX_U8];
        u8_from_w(u, sizeof u, name, -1);
        tab_select_soon(t, u);
        bare_wake();
    }
    plat_fm_answer(t != NULL);
    return t != NULL;
}
#endif

bool ui_fm_tick(void) {
    static wchar_t last[ADDR_MAX];
#ifdef __linux__
    bool front = take_asked();
#else
    bool front = take_select();
#ifdef _WIN32
    restart_look();
#endif
#endif
    Tab *t = active_tab();
    if (!t || t->kind != LOC_DIR || !t->path || !t->path[0]) return front;
    if (wcscmp(last, t->path) == 0) return front;
    wcsncpy(last, t->path, ADDR_MAX - 1);
    last[ADDR_MAX - 1] = 0;
    plat_fm_publish_folder(last);
    return front;
}
