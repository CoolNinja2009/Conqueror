/* main.c: Conqueror's window, frame loop and global shortcuts.
 *
 * Conqueror [folder]: opens the folder (or selects a file in its folder);
 * without one, Home. */
#include "app.h"
#include "arcview.h"
#include "sizes.h"
#include "catalog.h"
#include "clip.h"
#include "db.h"
#include "posters.h"

#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#include <ole2.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

App app;

Tab *active_tab(void) {
    if (app.split && app.pane == 1 && app.pane2) return app.pane2;
    return app.tab_count ? app.tabs[app.active] : NULL;
}

uint32_t ui_pane;

Tab *app_other_pane(void) {
    if (!app.split || !app.pane2 || !app.tab_count) return NULL;
    return app.pane == 1 ? app.tabs[app.active] : app.pane2;
}

Tab *app_tab_by_uid(uint32_t uid) {
    for (int i = 0; i < app.tab_count; i++)
        if (app.tabs[i]->uid == uid) return app.tabs[i];
    if (app.pane2 && app.pane2->uid == uid) return app.pane2;
    return NULL;
}

void ui_focus_pane(int pane) {
    if (app.pane == pane) return;
    app_end_edit();
    app.pane = pane;
}

void app_size_units(bool binary) {
    app.size_binary = binary;
    fmt_size_units(binary);
    bare_wake();
}

void app_split(bool on) {
    app_end_edit();
    if (on && !app.split) {
        Tab *cur = active_tab();
        if (!app.pane2) app.pane2 = tab_new(cur ? cur->kind : LOC_HOME, cur ? cur->path : NULL);
        if (!app.pane2) return;
        if (cur && app.pane2->view_from == VIEW_FROM_NONE) app.pane2->mode = cur->mode;
        app.split = true;
        app.pane = 1;   /* the new pane has focus, ready to go somewhere else */
        app_toast("Split view opened. The second pane has focus.");
    } else if (!on && app.split) {
        app.split = false;
        app.pane = 0;
        if (app.pane2) { tab_free(app.pane2); app.pane2 = NULL; }
        app_toast("Split view closed. The first pane has focus.");
    }
}

void app_wake(void) { bare_wake(); }

void app_toast(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(app.toast, sizeof app.toast, fmt, ap);
    va_end(ap);
    bare_announce(app.toast, false);   /* screen readers say it without moving focus */
    app.toast_at = bare_time();
    app.toast_undo = false;
    bare_wake_in(2.6f);
}

/* Puts t after the active tab. */
static void insert_tab(Tab *t, bool activate) {
    int at = app.tab_count ? app.active + 1 : 0;
    memmove(app.tabs + at + 1, app.tabs + at, sizeof(Tab *) * (size_t)(app.tab_count - at));
    app.tabs[at] = t;
    app.tab_count++;
    if (activate) { app.active = at; app.pane = 0; }
    app_end_edit();
}

void app_new_tab(LocKind kind, const wchar_t *path, bool activate) {
    if (app.tab_count >= MAX_TABS) { app_toast("You have %d tabs open: close one first", MAX_TABS); return; }
    Tab *t = tab_new(kind, path);
    if (!t) return;
    Tab *cur = active_tab();
    if (cur && t->view_from == VIEW_FROM_NONE) {   /* nothing saved for where it opens: look like the tab it came from */
        t->mode = cur->mode;
        memcpy(t->col_w, cur->col_w, sizeof t->col_w);
        if (t->sort != cur->sort || t->desc != cur->desc) tab_set_sort(t, cur->sort, cur->desc);
    }
    insert_tab(t, activate);

}

static void remove_tab(int i) {
    tab_free(app.tabs[i]);
    memmove(app.tabs + i, app.tabs + i + 1, sizeof(Tab *) * (size_t)(app.tab_count - i - 1));
    app.tab_count--;
    if (app.tab_count == 0) { app_new_tab(LOC_HOME, NULL, true); return; }
    if (app.active > i || app.active >= app.tab_count) app.active--;
    if (app.active < 0) app.active = 0;
    app_end_edit();
}

void app_close_tab(int i) {
    if (i < 0 || i >= app.tab_count) return;
    Tab *t = app.tabs[i];
    if (app.closed_count == MAX_CLOSED) {
        tabstate_free(&app.closed[0]);
        memmove(app.closed, app.closed + 1, sizeof(TabState) * (MAX_CLOSED - 1));
        app.closed_count--;
    }
    tab_capture(t, &app.closed[app.closed_count]);   /* its history too, so Back works after reopening */
    if (app.closed[app.closed_count].count) app.closed_count++;
    remove_tab(i);
}

static struct {
    HANDLE event, process;
    uint32_t uid, nav;
    uint64_t started, focus;
    ViewMode mode;
    FsSort sort;
    bool desc;
    char token[40], filter[256];
} moving_tab;
static HANDLE tab_arrival_event;

static void event_name(const wchar_t *token, wchar_t *name, int cap) {
    swprintf(name, (size_t)cap, L"Local\\Conqueror.MoveTab.%ls", token);
}

static wchar_t *window_environment(void) {
    wchar_t *env = GetEnvironmentStringsW();
    if (!env) return NULL;
    const wchar_t *end = env;
    while (*end) end += wcslen(end) + 1;
    wchar_t *copy = calloc((size_t)(end - env) + 2, sizeof *copy);
    if (copy) {
        wchar_t *out = copy;
        for (const wchar_t *p = env; *p; p += wcslen(p) + 1) {
            if (!_wcsnicmp(p, L"BARE_CAPTURE", 12) || !_wcsnicmp(p, L"BARE_RECORD", 11) ||
                !_wcsnicmp(p, L"BARE_EVENTS=", 12) || !_wcsnicmp(p, L"BARE_FIXED_DT=", 14) ||
                !_wcsnicmp(p, L"CONQUEROR_FRAMETIMES=", 21)) continue;
            wcscpy(out, p);
            out += wcslen(p) + 1;
        }
    }
    FreeEnvironmentStringsW(env);
    return copy;
}

void app_move_tab_to_window(void) {
    if (moving_tab.event || !app.tab_count) return;
    if (db_status() == DB_NOT_SAVED) { app_toast("Moving a tab to a new window needs writable saved state."); return; }
    wchar_t exe[32768], args[32860], token[40], name[70];
    DWORD n = GetModuleFileNameW(NULL, exe, countof(exe));
    GUID guid;
    if (!n || n >= countof(exe) || FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(&guid, token, countof(token))) {
        app_toast("Couldn't prepare a new window.");
        return;
    }
    wchar_t *env = window_environment();
    if (!env) return;
    event_name(token, name, countof(name));
    HANDLE done = CreateEventW(NULL, FALSE, FALSE, name);
    Tab *t = app.tabs[app.active];
    u8_from_w(moving_tab.token, sizeof moving_tab.token, token, -1);
    bool staged = done && session_stage_tab(t, moving_tab.token);
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi = { 0 };
    bool launched = staged && swprintf(args, countof(args), L"\"%ls\" --take-tab %ls", exe, token) >= 0 &&
                    CreateProcessW(exe, args, NULL, NULL, FALSE, CREATE_UNICODE_ENVIRONMENT, env, NULL, &si, &pi);
    free(env);
    if (!launched) {
        if (staged) session_drop_staged_tab(moving_tab.token);
        if (done) CloseHandle(done);
        app_toast("Couldn't open a new window. The tab is still here.");
        return;
    }
    CloseHandle(pi.hThread);
    moving_tab.event = done;
    moving_tab.process = pi.hProcess;
    moving_tab.uid = t->uid;
    moving_tab.nav = t->nav;
    moving_tab.mode = t->mode;
    moving_tab.focus = t->focus;
    moving_tab.sort = t->sort;
    moving_tab.desc = t->desc;
    strcpy(moving_tab.filter, t->filter);
    moving_tab.started = GetTickCount64();
    bare_wake_in(0.1f);
}

static void move_tab_update(void) {
    if (!moving_tab.event) return;
    bool arrived = WaitForSingleObject(moving_tab.event, 0) == WAIT_OBJECT_0;
    bool exited = WaitForSingleObject(moving_tab.process, 0) == WAIT_OBJECT_0;
    if (!arrived && !exited && GetTickCount64() - moving_tab.started < 10000) { bare_wake_in(0.1f); return; }
    CloseHandle(moving_tab.event);
    CloseHandle(moving_tab.process);
    moving_tab.event = NULL;
    if (!arrived) {
        session_drop_staged_tab(moving_tab.token);
        app_toast("The new window didn't open in time. The tab is still here.");
        return;
    }
    for (int i = 0; i < app.tab_count; i++) {
        Tab *t = app.tabs[i];
        if (t->uid != moving_tab.uid) continue;
        if (t->nav == moving_tab.nav && t->mode == moving_tab.mode && t->sort == moving_tab.sort &&
            t->desc == moving_tab.desc && t->focus == moving_tab.focus && !strcmp(t->filter, moving_tab.filter))
            remove_tab(i);
        else app_toast("Opened the saved view in a new window and kept your current tab.");
        break;
    }
}

void app_reopen_tab(void) {
    if (!app.closed_count) return;
    if (app.tab_count >= MAX_TABS) { app_toast("You have %d tabs open: close one first", MAX_TABS); return; }
    TabState s = app.closed[--app.closed_count];
    Tab *t = tab_restore(&s);
    tabstate_free(&s);
    if (t) insert_tab(t, true);
}

void app_begin_edit(void) {
    Tab *t = active_tab();
    app.addr_workdir[0] = 0;
    if (t && tab_searching(t)) {
        int pos = t->focus && tab_selected(t, t->focus) ? tab_find(t, t->focus) : -1;
        const FsEntry *entry = pos >= 0 ? tab_at(t, pos) : NULL;
        if (entry) {
            wchar_t path[ADDR_MAX];
            tab_entry_path(t, entry, path, ADDR_MAX);
            if (path[0]) path_parent(path, app.addr_workdir, ADDR_MAX);
        }
    } else if (t && t->kind == LOC_DIR && t->path) {
        if (wcslen(t->path) < countof(app.addr_workdir)) wcscpy(app.addr_workdir, t->path);
    }
    app.editing = true;
    snprintf(app.addr, sizeof app.addr, "%s", t && t->kind == LOC_DIR ? t->path_u8 : "");
    app.addr_seen[0] = 1;   /* differs from anything: classify again */
    app.sugg_count = 0;
    app.sugg_sel = -1;
    app.paste_review = false;
    app.addr_focus_pending = true;
}

void app_end_edit(void) {
    if (!app.editing) return;
    app.editing = false;
    app.addr_focus_pending = false;
    app.review_open = false;
    if (bare_focused() == BARE_ID("address")) bare_focus(0);
}

/* ---- start-up ------------------------------------------------------------------------------- */

static BareFont load_font(const wchar_t *file) {
    wchar_t dir[MAX_PATH], path[MAX_PATH];
    GetWindowsDirectoryW(dir, MAX_PATH);
    _snwprintf(path, MAX_PATH, L"%ls\\Fonts\\%ls", dir, file);
    path[MAX_PATH - 1] = 0;
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return 0;
    char u8[MAX_PATH * 3];
    u8_from_w(u8, sizeof u8, path, -1);
    return bare_font_load(u8);
}

static void load_fonts(void) {
    /* Inter, built into Bare (regular, semibold, bold), for the UI, headings and names; ui_text_font picks a Windows
     * font for text it can't draw. */
    app.font = 0;
    app.display = 0;
    app.icons = load_font(L"SegoeIcons.ttf");
    if (!app.icons) app.icons = load_font(L"segmdl2.ttf");
}

BareFont app_load_system_font(const wchar_t *regular, const wchar_t *semibold, const wchar_t *bold) {
    BareFont f = load_font(regular);
    if (!f) return 0;
    BareFont semi = semibold ? load_font(semibold) : 0, b = bold ? load_font(bold) : 0;
    if (semi) bare_font_add_face(f, semi, BARE_SEMIBOLD, false);
    if (b) bare_font_add_face(f, b, BARE_BOLD, false);
    return f;
}

static bool saving;                 /* settings_load: off for a run whose look was forced (see below) */

/* The last session's tabs (when that's on), then the start location from the command line as the active tab: a
 * folder, or a file's folder with the file selected. Home when there's neither. */
static void open_start(void) {
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc == 3 && !wcscmp(argv[1], L"--take-tab")) {
        GUID guid;
        wchar_t id[40], name[70];
        Tab *tab = NULL;
        if (SUCCEEDED(CLSIDFromString(argv[2], &guid)) && StringFromGUID2(&guid, id, countof(id))) {
            char token[40];
            u8_from_w(token, sizeof token, id, -1);
            event_name(id, name, countof(name));
            HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, name);
            if (event) {
                tab = session_take_tab(token);
                if (tab) { insert_tab(tab, true); tab_arrival_event = event; }
                else CloseHandle(event);
            }
        }
        LocalFree(argv);
        if (!tab) { app_new_tab(LOC_HOME, NULL, true); app_toast("The tab couldn't be restored in this window."); }
        return;   /* the other window still owns the shared startup session */
    }
    int restored = saving ? session_load() : 0;   /* a forced-look capture run neither restores nor saves tabs */
    bool opened = false;
    if (argv && argc > 1) {
        wchar_t cwd[ADDR_MAX], full[ADDR_MAX];
        GetCurrentDirectoryW(countof(cwd), cwd);
        AddrResult r;
        addr_classify(argv[1], cwd, &r);
        if (r.kind == ADDR_FOLDER || (r.kind == ADDR_FILE && arcview_is_archive_name(r.path))) {
            app_new_tab(LOC_DIR, r.path, true);   /* an archive opens as a folder (the opt-in association) */
            opened = true;
        } else if (r.kind == ADDR_FILE && path_parent(r.path, full, countof(full))) {
            app_new_tab(LOC_DIR, full, true);
            u8_from_w(active_tab()->pending_focus, NAME_MAX_U8, path_leaf(r.path), -1);
            opened = true;
        }
    }
    char missing[ADDR_MAX * 3] = "";
    if (argv && argc > 1 && !opened) u8_from_w(missing, sizeof missing, path_leaf(argv[1]), -1);
    if (argv) LocalFree(argv);
    if (!opened && !restored) app_new_tab(LOC_HOME, NULL, true);
    if (missing[0]) app_toast("Couldn't find \"%s\". Opened Home instead.", missing);
}

/* ---- shortcuts ------------------------------------------------------------------------------------ */

static bool ctrl(void) { return bare_key_down(BARE_KEY_CTRL); }
static bool shift(void) { return bare_key_down(BARE_KEY_SHIFT); }
static bool alt(void) { return bare_key_down(BARE_KEY_ALT); }

/* F6 (Shift+F6 back): the sidebar, the first pane, the second pane when split, and round again. */
static void cycle_focus(bool back) {
    app_end_edit();
    int stops[3], n = 0, at = 0;
    if (app.sidebar) stops[n++] = -1;
    stops[n++] = 0;
    if (app.split && app.pane2) stops[n++] = 1;
    int here = app.nav_side ? -1 : app.pane;
    for (int i = 0; i < n; i++)
        if (stops[i] == here) at = i;
    int next = stops[(at + (back ? n - 1 : 1)) % n];
    if (next < 0) {
        app.nav_side = true;
        ui_nav_enter(NAV_SIDE, ui_side_current());
    } else {
        app.nav_side = false;
        ui_focus_pane(next);
        Tab *t = active_tab();
        if (t && !tab_lists(t)) ui_nav_enter(NAV_PAGE + next, 0);
    }
}

static void shortcuts(void) {
    Tab *t = active_tab();
    if (bare_key_down(BARE_KEY_CTRL) && bare_key_pressed(BARE_KEY_K) && !ui_ops_sheet_open() && !ui_xfer_sheet_open() &&
        !ui_history_sheet_open() && !ui_settings_open_now() && !ui_getplayer_open() && !ui_rename_open_now() &&
        !ui_arc_sheet_open()) {
        ui_palette_toggle();
        return;
    }
    if (bare_key_down(BARE_KEY_CTRL) && bare_key_pressed(BARE_KEY_COMMA) && !ui_settings_open_now()) {
        ui_settings_open();
        return;
    }
    if (ui_ops_sheet_open() || ui_xfer_sheet_open() || ui_arc_sheet_open() || ui_history_sheet_open() || ui_settings_open_now() || ui_getplayer_open() || ui_rename_open_now() || app.review_open || ui_ctx_open() ||
        ui_palette_open())
        return;   /* a sheet takes the keys: Delete typed in its field stays there */
    static BareId menu_opener;   /* the button that had Bare's focus when the menu opened */
    static bool menu_was_open;
    if (app.menu && !menu_was_open) menu_opener = 0;
    menu_was_open = app.menu != MENU_NONE;
    if (app.menu) {   /* an open menu takes the arrows and Enter; Esc closes it */
        /* Bare uses Esc to remove its focus: the menu takes the focus, so that Esc comes here. */
        BareId held = bare_focused();
        if (held) { menu_opener = held; bare_focus(0); }
        if (bare_key_pressed(BARE_KEY_ESCAPE)) {
            app.menu = MENU_NONE;
            menu_was_open = false;
            if (menu_opener) bare_focus(menu_opener);   /* back to the button that opened it */
        } else {
            ui_nav_keys(NAV_MENU);
        }
        return;
    }
    BareId f = bare_focused();
    bool in_field = f == BARE_ID("address") || f == BARE_ID("search");

    if ((ctrl() && bare_key_pressed(BARE_KEY_L)) || (alt() && bare_key_pressed(BARE_KEY_D)) ||
        (!in_field && bare_key_pressed(BARE_KEY_F4))) {
        app_begin_edit();
        return;
    }
    if (ctrl() && bare_key_pressed(BARE_KEY_F)) {
        app_end_edit();
        if (shift() && t && t->kind != LOC_HOME) {   /* global search opens on Home */
            char typed[256];
            snprintf(typed, sizeof typed, "%s", t->filter);
            tab_go(t, LOC_HOME, NULL, NULL);
            tab_set_content(t, false);
            snprintf(t->filter, sizeof t->filter, "%s", typed);
        }
        bare_focus(BARE_ID("search"));
        bare_edit(BARE_ID("search"), BARE_EDIT_SELECT_ALL);
        return;
    }
    if (ctrl() && bare_key_pressed(BARE_KEY_T)) {
        if (shift()) app_reopen_tab();
        else app_new_tab(t ? t->kind : LOC_HOME, t ? t->path : NULL, true);
        return;
    }
    if (ctrl() && bare_key_pressed(BARE_KEY_W)) {
        if (app.split && app.pane == 1) app_split(false);   /* the second pane closes like a tab */
        else app_close_tab(app.active);
        return;
    }
    if (bare_key_pressed(BARE_KEY_F6)) { cycle_focus(shift()); return; }
    if (ctrl() && bare_key_pressed(BARE_KEY_TAB) && app.tab_count > 1) {
        app.active = (app.active + (shift() ? app.tab_count - 1 : 1)) % app.tab_count;
        app.pane = 0;
        app_end_edit();
        return;
    }
    if (ctrl() && !shift()) {
        for (int k = 0; k < 9; k++)
            if (bare_key_pressed((BareKey)(BARE_KEY_1 + k))) {
                app.active = k == 8 ? app.tab_count - 1 : (k < app.tab_count ? k : app.active);
                app.pane = 0;
                app_end_edit();
                return;
            }
    }
    if (!t) return;
    if (alt() && bare_key_pressed(BARE_KEY_LEFT)) { app_end_edit(); tab_back(t); return; }
    if (alt() && bare_key_pressed(BARE_KEY_RIGHT)) { app_end_edit(); tab_forward(t); return; }
    if (alt() && bare_key_pressed(BARE_KEY_UP)) { app_end_edit(); tab_up(t); return; }
    if (alt() && bare_key_pressed(BARE_KEY_P)) { app.preview = !app.preview; return; }
    if (bare_key_pressed(BARE_KEY_F5) || (ctrl() && bare_key_pressed(BARE_KEY_R))) { tab_reload(t, true); return; }
    if (bare_key_pressed(BARE_KEY_ESCAPE) && app.menu) { app.menu = MENU_NONE; return; }
    if (ctrl() && shift() && bare_key_pressed(BARE_KEY_N)) { app_end_edit(); ui_ops_new_folder(t); return; }
    if (!in_field && ctrl() && !shift() && bare_key_pressed(BARE_KEY_Z)) { ui_undo(); return; }
    if (in_field) return;
    if (f) {   /* a button Tab reached: Enter and Space press it; an arrow hands the keys back to the files */
        if (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE)) return;
        if (bare_key_pressed(BARE_KEY_UP) || bare_key_pressed(BARE_KEY_DOWN) || bare_key_pressed(BARE_KEY_LEFT) ||
            bare_key_pressed(BARE_KEY_RIGHT))
            bare_focus(0);
    }
    if (app.nav_side) {   /* the sidebar has the keys: Esc goes back to the files */
        if (bare_key_pressed(BARE_KEY_ESCAPE)) app.nav_side = false;
        else ui_nav_keys(NAV_SIDE);
        return;
    }
    if (!tab_lists(t) && ui_nav_keys(NAV_PAGE + app.pane)) return;   /* Home and This PC */
    ui_files_keys();
}

/* ---- saved settings ----------------------------------------------------------------------------- */

/* What the user chose, as last written. High contrast isn't here: it follows Windows. */
typedef struct Saved {
    Appearance appear;
    bool follow, dark, clear_glass, opaque_glass, show_hidden, preview, sidebar, restore;
    int motion;
    bool show_length, size_binary, live_glass;
    float col_w[COL_COUNT];
} Saved;
static Saved saved;

static const char *col_keys[COL_COUNT] = { "columns.name", "columns.modified", "columns.type", "columns.size", "columns.length" };

static Saved now_chosen(void) {
    Saved s = { app.appear, app.follow_system_theme, app.dark, app.clear_glass, app.opaque_glass, app.show_hidden,
                app.preview, app.sidebar, app.restore_session, app.motion, app.show_length, app.size_binary,
                app.live_glass, { 0 } };
    memcpy(s.col_w, app.col_w, sizeof s.col_w);
    return s;
}

void settings_load(void) {
    char v[32];
    if (db_get_text("appearance", v, sizeof v)) app.appear = !strcmp(v, "normal") ? APPEAR_NORMAL : APPEAR_LIQUID;
    if (db_get_text("theme", v, sizeof v)) {
        app.follow_system_theme = strcmp(v, "dark") != 0 && strcmp(v, "light") != 0;
        app.dark = app.follow_system_theme ? shell_dark_mode() : !strcmp(v, "dark");
    }
    if (db_get_text("glass", v, sizeof v)) {
        app.clear_glass = !strcmp(v, "clear");
        app.opaque_glass = !strcmp(v, "opaque");
    }
    if (db_get_text("motion", v, sizeof v))
        app.motion = !strcmp(v, "full") ? MOTION_FULL : !strcmp(v, "reduced") ? MOTION_REDUCED : MOTION_SYSTEM;
    app.reduced_motion = app_reduced_motion();
    app.show_hidden = db_get_bool("hidden_items", app.show_hidden);
    app.preview = db_get_bool("preview_pane", app.preview);
    app.sidebar = db_get_bool("navigation_pane", app.sidebar);
    app.restore_session = db_get_bool("restore_session", app.restore_session);
    app.show_length = db_get_bool("columns.show_length", false);
    app.size_binary = db_get_bool("sizes.binary", false);
    app.live_glass = db_get_bool("glass.live", false);
    fmt_size_units(app.size_binary);
    for (int i = 0; i < COL_COUNT; i++) {
        double w = db_get_float(col_keys[i], app.col_w[i]);
        if (w >= 60 && w <= 1200) app.col_w[i] = (float)w;    /* the same bounds as dragging a column */
    }
    saved = now_chosen();
    saving = true;
}

void settings_save(void) {
    if (!saving) return;
    Saved s = now_chosen();
    bool same = s.appear == saved.appear && s.follow == saved.follow && s.dark == saved.dark &&
                s.clear_glass == saved.clear_glass && s.opaque_glass == saved.opaque_glass &&
                s.motion == saved.motion && s.show_hidden == saved.show_hidden &&
                s.preview == saved.preview && s.sidebar == saved.sidebar && s.restore == saved.restore &&
                s.show_length == saved.show_length && s.size_binary == saved.size_binary &&
                s.live_glass == saved.live_glass;
    for (int i = 0; i < COL_COUNT && same; i++) same = s.col_w[i] == saved.col_w[i];
    if (same) return;
    if (s.appear != saved.appear) db_set_text("appearance", s.appear == APPEAR_NORMAL ? "normal" : "liquid");
    if (s.follow != saved.follow || (!s.follow && s.dark != saved.dark))
        db_set_text("theme", s.follow ? "system" : s.dark ? "dark" : "light");
    if (s.clear_glass != saved.clear_glass || s.opaque_glass != saved.opaque_glass)
        db_set_text("glass", s.opaque_glass ? "opaque" : s.clear_glass ? "clear" : "frosted");
    if (s.motion != saved.motion)
        db_set_text("motion", s.motion == MOTION_FULL ? "full" : s.motion == MOTION_REDUCED ? "reduced" : "system");
    if (s.show_hidden != saved.show_hidden) db_set_bool("hidden_items", s.show_hidden);
    if (s.preview != saved.preview) db_set_bool("preview_pane", s.preview);
    if (s.sidebar != saved.sidebar) db_set_bool("navigation_pane", s.sidebar);
    if (s.restore != saved.restore) db_set_bool("restore_session", s.restore);
    if (s.show_length != saved.show_length) db_set_bool("columns.show_length", s.show_length);
    if (s.size_binary != saved.size_binary) db_set_bool("sizes.binary", s.size_binary);
    if (s.live_glass != saved.live_glass) db_set_bool("glass.live", s.live_glass);
    for (int i = 0; i < COL_COUNT; i++)
        if (s.col_w[i] != saved.col_w[i]) db_set_float(col_keys[i], s.col_w[i]);   /* a drag: batched by db.c */
    saved = s;
}

/* ---- the frame ---------------------------------------------------------------------------------- */

bool app_reduced_motion(void) {
    return app.motion == MOTION_SYSTEM ? shell_reduced_motion() : app.motion == MOTION_REDUCED;
}

static void settings_follow_system(void) {
    /* Cheap registry reads, but not every frame: once a second is plenty for theme changes. */
    static double next;
    if (bare_time() < next) return;
    next = bare_time() + 1.0;
    bool dark = app.follow_system_theme ? shell_dark_mode() : app.dark;
    bool rm = app_reduced_motion(), hc = shell_high_contrast();
    BareColor acc = shell_accent();
    static BareColor last_acc;
    static BareContrast last_hc;   /* a change from one contrast theme to another */
    BareContrast now_hc = *shell_contrast();
    if (dark != app.dark || rm != app.reduced_motion || hc != app.high_contrast ||
        memcmp(&acc, &last_acc, sizeof acc) != 0 || memcmp(&now_hc, &last_hc, sizeof now_hc) != 0) {
        last_hc = now_hc;
        app.dark = dark;
        app.reduced_motion = rm;
        app.high_contrast = hc;
        last_acc = acc;
        look_update();
    }
}

static void update_title(void) {
    Tab *t = active_tab();
    char title[sizeof app.title];
    snprintf(title, sizeof title, "%s - Conqueror", t ? t->title : "Conqueror");
    if (strcmp(title, app.title) != 0) {
        strcpy(app.title, title);
        bare_title(title);
    }
}

static void frame(void) {
    move_tab_update();
    static uint32_t index_revision;
    uint32_t current_index = catalog_revision();
    if (current_index != index_revision) {
        index_revision = current_index;
        tabs_catalog_updated();
    }
    app.win = bare_window_size();
    ui_nav_frame();
    settings_follow_system();
    ui_arc_update();                /* before the tabs: a list that ended shows this frame */
    for (int i = 0; i < app.tab_count; i++) tab_update(app.tabs[i]);
    if (app.pane2) tab_update(app.pane2);
    ui_dnd_frame();
    ui_ops_update();
    ui_xfer_update();
    shortcuts();
    update_title();
    settings_save();
    session_save(false);
    pins_follow_places();
    /* Liquid's glass: live (out of screenshots, follows everything behind at once) or resting (in screenshots,
     * a quick look every 2 s and when windows behind move). Normal captures nothing at all. */
    bool behind = L.liquid && !app.opaque_glass;   /* opaque surfaces: the desktop isn't read at all */
    bare_window_backdrop_mode(!behind ? BARE_BACKDROP_OFF : app.live_glass ? BARE_BACKDROP_LIVE : BARE_BACKDROP_RESTING,
                              2.0f);
    app.backdrop = behind ? bare_window_backdrop() : 0;

    bare_stack(.id = BARE_ID("root"), .width = app.win.x, .height = app.win.y,
               .image = app.backdrop, .color = L.liquid ? (app.backdrop ? BARE_CLEAR : L.window) : L.window,
               .text_color = L.text) {
        if (behind && !app.backdrop) ui_backdrop();
        if (L.liquid)
            bare_box(.id = BARE_ID("window_glass"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
                     .glass = L.glass_window, .passthrough = true, .animate = L.panel_anim);
        if (L.liquid) {
            /* Liquid: the navigation pane runs the window's height; tabs sit over the folder they show,
             * whose panel carries its own header and dock. */
            bare_row(.width = BARE_GROW, .height = BARE_GROW, .padding = 10, .gap = 10) {
                ui_sidebar();
                bare_column(.width = BARE_GROW, .height = BARE_GROW, .gap = 8) {
                    ui_titlebar();
                    bare_row(.width = BARE_GROW, .height = BARE_GROW, .gap = 10) {
                        ui_main();
                        ui_preview();
                    }
                }
            }
        } else {
            /* Normal: Explorer's arrangement, top to bottom. */
            bare_column(.width = BARE_GROW, .height = BARE_GROW) {
                ui_titlebar();
                ui_toolbar();
                ui_commandbar();
                bare_row(.width = BARE_GROW, .height = BARE_GROW) {
                    ui_sidebar();
                    ui_main();
                    ui_preview();
                }
            }
        }
        ui_overlays();
    }
}

static double precise_ms(void) {
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * 1000.0 / (double)freq.QuadPart;
}

/* Start marks for the CONQUEROR_FRAMETIMES log: the time from process creation to each start-up phase. */
static struct { const char *name; double ms; } marks[24];
static int mark_count;

static double since_created(void) {
    FILETIME created, x1, x2, x3, now;
    GetProcessTimes(GetCurrentProcess(), &created, &x1, &x2, &x3);
    GetSystemTimePreciseAsFileTime(&now);
    ULARGE_INTEGER a = { .LowPart = created.dwLowDateTime, .HighPart = created.dwHighDateTime },
                   b = { .LowPart = now.dwLowDateTime, .HighPart = now.dwHighDateTime };
    return (double)(b.QuadPart - a.QuadPart) / 10000.0;
}

static void mark(const char *name) {
    if (mark_count < (int)countof(marks)) marks[mark_count].name = name, marks[mark_count++].ms = since_created();
}

int main(void) {
    mark("main");
    bare_prepare();                 /* the GPU device is made on a thread while the setup below runs */
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    HRESULT ole = OleInitialize(NULL);
    mark("ole");
    db_open();                      /* saved state; problems are told once the window is up */
    mark("db");
    app.appear = APPEAR_LIQUID;
    app.follow_system_theme = true;
    app.dark = shell_dark_mode();
    app.reduced_motion = shell_reduced_motion();
    app.high_contrast = shell_high_contrast();
    app.sidebar = true;
    app.restore_session = true;
    app.col_w[COL_NAME] = 320; app.col_w[COL_MODIFIED] = 170; app.col_w[COL_TYPE] = 150;
    app.col_w[COL_SIZE] = 100; app.col_w[COL_LENGTH] = 90;
    settings_load();
    mark("settings");
    /* Setup that needs no window, before it: it runs while the GPU device is made. */
    shell_init();
    mark("shell");
    app.place_count = shell_places(app.places, countof(app.places));
    mark("places");
    pins_load();
    for (int i = 0; i < app.pin_count; i++) shell_path_icon_prefetch(app.pins[i].path);
    mark("pin icons");
    search_roots_load();
    views_load();
    history_load();
    watch_load();
    sizes_load(app_wake);
    mark("loads");
    ui_arc_init();                  /* before a restored tab lists an archive */
    mark("arc");
    media_load();
    media_set_wake(bare_wake);
    posters_start(bare_wake);
    player_set_wake(bare_wake);
    mark("media");
    const char *appear = getenv("CONQUEROR_APPEARANCE");   /* for captures: liquid | normal | normal-light ... */
    if (appear && appear[0]) {
        saving = false;             /* a forced look is for this run only, never saved over the user's choice */
        app.appear = strstr(appear, "normal") ? APPEAR_NORMAL : APPEAR_LIQUID;
        if (strstr(appear, "light")) { app.dark = false; app.follow_system_theme = false; }
        if (strstr(appear, "dark")) { app.dark = true; app.follow_system_theme = false; }
    }

    /* For captures: CONQUEROR_ZOOM=1.5 draws as a 150% display would, and CONQUEROR_WINDOW=1200x700 sets the
     * window's size in logical pixels (1280 x 800 at 200% is taller than many screens). */
    const char *zoom = getenv("CONQUEROR_ZOOM"), *win = getenv("CONQUEROR_WINDOW");
    int ww = 1280, wh = 800;
    if (win && sscanf(win, "%dx%d", &ww, &wh) != 2) ww = 1280, wh = 800;
    bare_window_with(.width = ww, .height = wh, .title = "Conqueror", .frameless = true, .min_width = 720,
                     .min_height = 460, .zoom = zoom ? (float)atof(zoom) : 0);
    mark("window");
    load_fonts();
    mark("fonts");
    /* Up and Down pick address suggestions; single-line fields shouldn't also jump to the ends */
    bare_edit_bind(BARE_KEY_UP, 0, BARE_EDIT_NONE);
    bare_edit_bind(BARE_KEY_DOWN, 0, BARE_EDIT_NONE);
    look_update();
    mark("look");
    open_start();
    mark("open");
    if (db_problem()[0]) app_toast("%s", db_problem());

    /* CONQUEROR_FRAMETIMES=file: one line per frame, "build_ms interval_ms" (the UI pass, and the time
     * since the previous frame began, presentation included), for measuring on the real clock. Its first line,
     * "# start ms", is the time from process creation to the start of the second frame: the first frame is on the
     * screen by then. */
    const char *ft_path = getenv("CONQUEROR_FRAMETIMES");
    FILE *ft = ft_path ? fopen(ft_path, "w") : NULL;
    double last = precise_ms();
    long frame_no = 0;
    while (bare_frame()) {
        double t0 = precise_ms();
        if (++frame_no == 1) mark("frame 1 begins");
        if (ft && frame_no == 2) {
            fprintf(ft, "# start %.1f\n", since_created());
            for (int i = 0; i < mark_count; i++) fprintf(ft, "# mark %s %.1f\n", marks[i].name, marks[i].ms);
        }
        media_frame();
        posters_frame();
        frame();
        ui_dnd_after_frame();
        if (tab_arrival_event) {
            SetEvent(tab_arrival_event);
            CloseHandle(tab_arrival_event);
            tab_arrival_event = NULL;
        }
        if (frame_no == 1) mark("frame 1 built");
        if (ft) fprintf(ft, "%.3f %.3f\n", precise_ms() - t0, t0 - last);
        last = t0;
    }
    if (ft) fclose(ft);

    session_save(true);             /* with the latest scroll and focus */
    if (tab_arrival_event) CloseHandle(tab_arrival_event);
    for (int i = 0; i < app.tab_count; i++) tab_free(app.tabs[i]);
    if (app.pane2) tab_free(app.pane2);
    for (int i = 0; i < app.closed_count; i++) tabstate_free(&app.closed[i]);

    settings_save();
    pins_free();
    catalog_stop();
    search_roots_free();
    views_free();
    history_free();
    ui_files_quit();
    ui_arc_quit();                  /* stops archive jobs; their temporary files go */
    player_quit();                  /* each player saves where it was; mpv keeps playing */
    sizes_free();   /* before db_close */
    watch_free();
    media_free();
    posters_stop();

    db_close();                     /* writes whatever is still queued */
    shell_quit();
    clip_flush();
    bare_quit();
    if (SUCCEEDED(ole)) OleUninitialize();
    CoUninitialize();
    return 0;
}
