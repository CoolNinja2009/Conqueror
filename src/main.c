/* main.c: BareSplorer's window, frame loop and global shortcuts.
 *
 * BareSplorer [folder]: opens the folder (or selects a file in its folder);
 * without one, Home. */
#include "app.h"
#include "db.h"

#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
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

void app_split(bool on) {
    app_end_edit();
    if (on && !app.split) {
        Tab *cur = active_tab();
        if (!app.pane2) app.pane2 = tab_new(cur ? cur->kind : LOC_HOME, cur ? cur->path : NULL);
        if (!app.pane2) return;
        if (cur && app.pane2->view_from == VIEW_FROM_NONE) app.pane2->mode = cur->mode;
        app.split = true;
        app.pane = 1;   /* the new pane has focus, ready to go somewhere else */
    } else if (!on && app.split) {
        app.split = false;
        app.pane = 0;
        if (app.pane2) { tab_free(app.pane2); app.pane2 = NULL; }
    }
}

void app_wake(void) { bare_wake(); }

void app_toast(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(app.toast, sizeof app.toast, fmt, ap);
    va_end(ap);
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
    tab_free(t);
    memmove(app.tabs + i, app.tabs + i + 1, sizeof(Tab *) * (size_t)(app.tab_count - i - 1));
    app.tab_count--;
    if (app.tab_count == 0) { app_new_tab(LOC_HOME, NULL, true); return; }
    if (app.active > i || app.active >= app.tab_count) app.active--;
    if (app.active < 0) app.active = 0;
    app_end_edit();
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
    app.editing = true;
    snprintf(app.addr, sizeof app.addr, "%s", t && t->kind == LOC_DIR ? t->path_u8 : "");
    app.addr_seen[0] = 1;   /* differs from anything: classify again */
    app.sugg_count = 0;
    app.sugg_sel = -1;
    app.paste_review = false;
    bare_focus(BARE_ID("address"));
    bare_edit(BARE_ID("address"), BARE_EDIT_SELECT_ALL);
}

void app_end_edit(void) {
    if (!app.editing) return;
    app.editing = false;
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
    int restored = saving ? session_load() : 0;   /* a forced-look capture run neither restores nor saves tabs */

    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool opened = false;
    if (argv && argc > 1) {
        wchar_t cwd[ADDR_MAX], full[ADDR_MAX];
        GetCurrentDirectoryW(countof(cwd), cwd);
        AddrResult r;
        addr_classify(argv[1], cwd, &r);
        if (r.kind == ADDR_FOLDER) {
            app_new_tab(LOC_DIR, r.path, true);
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
        !ui_history_sheet_open() && !ui_getplayer_open() && !ui_rename_open_now()) {
        ui_palette_toggle();
        return;
    }
    if (ui_ops_sheet_open() || ui_xfer_sheet_open() || ui_history_sheet_open() || ui_getplayer_open() || ui_rename_open_now() || app.review_open || ui_ctx_open() ||
        ui_palette_open())
        return;   /* a sheet takes the keys: Delete typed in its field stays there */
    if (app.menu) {   /* an open menu takes the arrows and Enter; Esc closes it */
        if (bare_key_pressed(BARE_KEY_ESCAPE)) app.menu = MENU_NONE;
        else ui_nav_keys(NAV_MENU);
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
        if (shift() && t && t->kind != LOC_HOME) {   /* everywhere: Home searches the known folders */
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

/* What the user chose, as last written. Reduced motion and high contrast aren't here: they follow Windows. */
typedef struct Saved {
    Appearance appear;
    bool follow, dark, clear_glass, show_hidden, preview, sidebar, restore;
    float col_w[4];
} Saved;
static Saved saved;

static const char *col_keys[4] = { "columns.name", "columns.modified", "columns.type", "columns.size" };

static Saved now_chosen(void) {
    Saved s = { app.appear, app.follow_system_theme, app.dark, app.clear_glass, app.show_hidden, app.preview,
                app.sidebar, app.restore_session, { 0 } };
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
    if (db_get_text("glass", v, sizeof v)) app.clear_glass = !strcmp(v, "clear");
    app.show_hidden = db_get_bool("hidden_items", app.show_hidden);
    app.preview = db_get_bool("preview_pane", app.preview);
    app.sidebar = db_get_bool("navigation_pane", app.sidebar);
    app.restore_session = db_get_bool("restore_session", app.restore_session);
    for (int i = 0; i < 4; i++) {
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
                s.clear_glass == saved.clear_glass && s.show_hidden == saved.show_hidden &&
                s.preview == saved.preview && s.sidebar == saved.sidebar && s.restore == saved.restore;
    for (int i = 0; i < 4 && same; i++) same = s.col_w[i] == saved.col_w[i];
    if (same) return;
    if (s.appear != saved.appear) db_set_text("appearance", s.appear == APPEAR_NORMAL ? "normal" : "liquid");
    if (s.follow != saved.follow || (!s.follow && s.dark != saved.dark))
        db_set_text("theme", s.follow ? "system" : s.dark ? "dark" : "light");
    if (s.clear_glass != saved.clear_glass) db_set_text("glass", s.clear_glass ? "clear" : "frosted");
    if (s.show_hidden != saved.show_hidden) db_set_bool("hidden_items", s.show_hidden);
    if (s.preview != saved.preview) db_set_bool("preview_pane", s.preview);
    if (s.sidebar != saved.sidebar) db_set_bool("navigation_pane", s.sidebar);
    if (s.restore != saved.restore) db_set_bool("restore_session", s.restore);
    for (int i = 0; i < 4; i++)
        if (s.col_w[i] != saved.col_w[i]) db_set_float(col_keys[i], s.col_w[i]);   /* a drag: batched by db.c */
    saved = s;
}

/* ---- the frame ---------------------------------------------------------------------------------- */

static void settings_follow_system(void) {
    /* Cheap registry reads, but not every frame: once a second is plenty for theme changes. */
    static double next;
    if (bare_time() < next) return;
    next = bare_time() + 1.0;
    bool dark = app.follow_system_theme ? shell_dark_mode() : app.dark;
    bool rm = shell_reduced_motion(), hc = shell_high_contrast();
    BareColor acc = shell_accent();
    static BareColor last_acc;
    if (dark != app.dark || rm != app.reduced_motion || hc != app.high_contrast ||
        memcmp(&acc, &last_acc, sizeof acc) != 0) {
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
    snprintf(title, sizeof title, "%s - BareSplorer", t ? t->title : "BareSplorer");
    if (strcmp(title, app.title) != 0) {
        strcpy(app.title, title);
        bare_title(title);
    }
}

static void frame(void) {
    app.win = bare_window_size();
    ui_nav_frame();
    settings_follow_system();
    for (int i = 0; i < app.tab_count; i++) tab_update(app.tabs[i]);
    if (app.pane2) tab_update(app.pane2);
    ui_dnd_frame();
    ui_ops_update();
    ui_xfer_update();
    shortcuts();
    update_title();
    settings_save();
    session_save(false);
    app.backdrop = L.liquid ? bare_window_backdrop() : 0;

    bare_stack(.id = BARE_ID("root"), .width = app.win.x, .height = app.win.y,
               .image = app.backdrop, .color = L.liquid ? (app.backdrop ? BARE_CLEAR : L.window) : L.window,
               .text_color = L.text) {
        if (L.liquid && !app.backdrop) ui_backdrop();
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

int main(void) {
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    db_open();                      /* saved state; problems are told once the window is up */
    app.appear = APPEAR_LIQUID;
    app.follow_system_theme = true;
    app.dark = shell_dark_mode();
    app.reduced_motion = shell_reduced_motion();
    app.high_contrast = shell_high_contrast();
    app.sidebar = true;
    app.restore_session = true;
    app.col_w[0] = 320; app.col_w[1] = 170; app.col_w[2] = 150; app.col_w[3] = 100;
    settings_load();
    const char *appear = getenv("BARESPLORER_APPEARANCE");   /* for captures: liquid | normal | normal-light ... */
    if (appear && appear[0]) {
        saving = false;             /* a forced look is for this run only, never saved over the user's choice */
        app.appear = strstr(appear, "normal") ? APPEAR_NORMAL : APPEAR_LIQUID;
        if (strstr(appear, "light")) { app.dark = false; app.follow_system_theme = false; }
        if (strstr(appear, "dark")) { app.dark = true; app.follow_system_theme = false; }
    }

    bare_window_with(.width = 1280, .height = 800, .title = "BareSplorer", .frameless = true, .min_width = 720,
                     .min_height = 460);
    load_fonts();
    /* Up and Down pick address suggestions; single-line fields shouldn't also jump to the ends */
    bare_edit_bind(BARE_KEY_UP, 0, BARE_EDIT_NONE);
    bare_edit_bind(BARE_KEY_DOWN, 0, BARE_EDIT_NONE);
    shell_init();
    app.place_count = shell_places(app.places, countof(app.places));
    pins_load();
    views_load();
    history_load();
    watch_load();
    media_load();
    media_set_wake(bare_wake);
    player_set_wake(bare_wake);
    look_update();
    open_start();
    if (db_problem()[0]) app_toast("%s", db_problem());

    /* BARESPLORER_FRAMETIMES=file: one line per frame, "build_ms interval_ms" (the UI pass, and the time
     * since the previous frame began, presentation included), for measuring on the real clock. */
    const char *ft_path = getenv("BARESPLORER_FRAMETIMES");
    FILE *ft = ft_path ? fopen(ft_path, "w") : NULL;
    double last = precise_ms();
    while (bare_frame()) {
        double t0 = precise_ms();
        media_frame();
        frame();
        ui_dnd_after_frame();
        if (ft) fprintf(ft, "%.3f %.3f\n", precise_ms() - t0, t0 - last);
        last = t0;
    }
    if (ft) fclose(ft);

    session_save(true);             /* with the latest scroll and focus */
    for (int i = 0; i < app.tab_count; i++) tab_free(app.tabs[i]);
    if (app.pane2) tab_free(app.pane2);
    for (int i = 0; i < app.closed_count; i++) tabstate_free(&app.closed[i]);

    settings_save();
    pins_free();
    views_free();
    history_free();
    ui_files_quit();
    player_quit();                  /* each player saves where it was; mpv keeps playing */
    watch_free();
    media_free();

    db_close();                     /* writes whatever is still queued */
    shell_quit();
    bare_quit();
    CoUninitialize();
    return 0;
}
