/* ui_fm.c: Conqueror as the default file manager, the Conqueror side (ui_fm.h, docs/plans/m14-default-fm.md). */
#include "app.h"
#include "ui_fm.h"
#include "ui_commands.h"
#include "plat/plat_fm.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static wchar_t launcher[ADDR_MAX];

static const wchar_t *launcher_path(void) {
    if (!launcher[0] && !plat_fm_launcher_path(launcher, ADDR_MAX)) launcher[0] = 0;
    return launcher;
}

static bool any_option(void) {
    return plat_fm_option(PLAT_FM_OPT_WATCH) || plat_fm_option(PLAT_FM_OPT_TRAY) || plat_fm_option(PLAT_FM_OPT_JUMP);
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

void ui_fm_set_option(int o, bool on) {
    if (plat_fm_set_option((PlatFmOpt)o, on) != PLAT_ERR_SUCCESS) { app_toast("Couldn't save the setting."); return; }
    helper_refresh();
}

/* The undo of :fm on and :fm off (this user): the other one. */
static void undo_run(void *ctx) { ui_fm_run((int)(intptr_t)ctx, false, NULL); }

static bool set_user(bool on) {
    const wchar_t *l = launcher_path();
    if (on && (!l[0] || plat_attrs(l) == PLAT_ATTR_INVALID)) {
        app_toast("ConquerorOpen.exe isn't next to Conqueror, so folders can't open here.");
        return false;
    }
    PlatErr e = on ? plat_fm_set(PLAT_FM_USER, l) : plat_fm_undo(PLAT_FM_USER);
    if (e != PLAT_ERR_SUCCESS) {
        app_toast(on ? "Couldn't make Conqueror open folders (error %u)." : "Couldn't give folders back to File Explorer (error %u).",
                  (unsigned)e);
        return false;
    }
    /* Win+E: newer Windows builds ignore the Win+E key, so the helper catches the Explorer window */
    plat_fm_set_option(PLAT_FM_OPT_WATCH, on);
    helper_refresh();
    ui_undo_custom("the folder setting", undo_run, NULL, (void *)(intptr_t)(on ? UC_FM_OFF : UC_FM_ON));
    app_toast(on ? "Folders open in Conqueror now. File Explorer still opens the Control Panel and the Recycle Bin."
                 : "Folders open in File Explorer again.");
    app.toast_undo = true;
    return true;
}

static bool set_all(bool on) {
    uint32_t code = 1;
    if (!plat_fm_run_helper(on ? L"--set all" : L"--undo all", true, &code)) {
        app_toast("Windows didn't give administrator rights, so nothing changed.");
        return false;
    }
    if (code != 0) {
        app_toast("Couldn't change the setting for every user (error %u).", (unsigned)code);
        return false;
    }
    app_toast(on ? "Folders open in Conqueror for every user of this PC." : "Folders open in File Explorer again for every user.");
    return true;
}

bool ui_fm_run(int id, bool all, const wchar_t *path) {
    switch (id) {
    case UC_FM_ON: return all ? set_all(true) : set_user(true);
    case UC_FM_OFF: return all ? set_all(false) : set_user(false);
    case UC_EXPLORER:
        if (!path || !path[0]) { app_toast("Open a folder first."); return false; }
        if (!plat_fm_open_in_explorer(path)) { app_toast("File Explorer didn't open."); return false; }
        return true;
    }
    return false;
}

void ui_fm_start(void) {
    if (any_option()) plat_fm_run_helper(L"--background", false, NULL);   /* exits at once when one already runs */
    if (ui_fm_state(false) == UI_FM_RESET)
        app_toast("Windows reset the folder setting: folders open in File Explorer. Settings > Start-up sets it again.");
}

void ui_fm_tick(void) {
    static wchar_t last[ADDR_MAX];
    Tab *t = active_tab();
    if (!t || t->kind != LOC_DIR || !t->path || !t->path[0]) return;
    if (wcscmp(last, t->path) == 0) return;
    wcsncpy(last, t->path, ADDR_MAX - 1);
    last[ADDR_MAX - 1] = 0;
    plat_fm_publish_folder(last);
}
