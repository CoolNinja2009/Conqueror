/* main.c: Conqueror's window, frame loop and global shortcuts.
 *
 * Conqueror [folder]: opens the folder (or selects a file in its folder);
 * without one, Home. */
#include "app.h"
#include "textfonts.h"
#include "picker.h"
#include "plat/plat_font.h"
#include "plat/plat_ui.h"
#include "plat/plat_window.h"
#include "ui_commands.h"
#include "ui_openalways.h"
#include "ui_profiles.h"
#include "ui_rules.h"
#include "ui_continue.h"
#include "ui_library.h"
#include "ui_seeds.h"
#include "arcview.h"
#include "sizes.h"
#include "facts.h"
#include "treecache.h"
#include "library.h"
#include "catalog.h"
#include "nameindex.h"
#include "clip.h"
#include "db.h"
#include "fastcopy.h"
#include "doccache.h"
#include "icons.h"
#include "posters.h"
#include "query.h"
#include "doc_preview.h"
#include "ui_tags.h"
#include "ui_fm.h"
#include "plat/plat_fm.h"
#include "ui_quick.h"
#include "ui_term.h"
#include "ui_hashes.h"
#include "ui_props.h"
#include "ui_persona.h"
#include "ui_storage.h"
#include "ui_timeline.h"
#include "ui_workspace.h"
#include "ui_plugins.h"
#include "portable.h"
#include "ui_about.h"
#include "mediatools.h"
#include "ui_theme.h"
#include "ui_nexus.h"
#include "cardfacts.h"
#include "git.h"
#include "repos.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

App app;

Tab *front_tab(void) {
    return app.tab_count ? app.tabs[app.active] : NULL;
}

Tab *active_tab(void) {
    Tab *t = front_tab();
    if (t && t->asleep) tab_wake(t);
    return t;
}

uint32_t ui_pane;

Tab *app_tab_by_uid(uint32_t uid) {
    for (int i = 0; i < app.tab_count; i++)
        if (app.tabs[i]->uid == uid) return app.tabs[i];
    return NULL;
}

void app_size_units(bool binary) {
    app.size_binary = binary;
    fmt_size_units(binary);
    bare_wake();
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
    app.toast_review = false;
    app.toast_cmd = 0;
    bare_wake_in(2.6f);
}

/* The files that the user copied, moved, deleted or packed in the dialog of another app. The window is hidden now. A question can't
 * be asked any more, so a job that needs an answer stops there. */
static void picker_finish_work(void) {
    while (ui_xfer_busy() || ui_ops_busy() || ui_arc_busy()) {
        ui_xfer_update();
        ui_ops_update();
        ui_arc_update();
        if (ui_xfer_sheet_open() || ui_ops_sheet_open() || ui_arc_sheet_open()) return;
        plat_sleep(15);
    }
}

void app_show_files(void) {
    ui_download_show(false);
    ui_coder_show(false);
    ui_vedit_show(false);
}

/* Puts t after the active tab, in its pane. */
static void insert_tab(Tab *t, bool activate) {
    int at = app.tab_count ? app.active + 1 : 0;
    memmove(app.tabs + at + 1, app.tabs + at, sizeof(Tab *) * (size_t)(app.tab_count - at));
    app.tabs[at] = t;
    app.tab_count++;
    t->pane = app.pane;
    app_panes_settle();
    if (activate) { app_activate(at); app_show_files(); }
    app_end_edit();
}

void app_new_tab(LocKind kind, const wchar_t *path, bool activate) {
    if (picker_active() && app.tab_count) {   /* a file dialog has no tab strip: a second tab would hide the first one */
        if (activate) tab_go(active_tab(), kind, path, NULL);
        return;
    }
    if (app.tab_count >= MAX_TABS) { app_toast("You have %d tabs open. Close one first.", MAX_TABS); return; }
    Tab *t = tab_new(kind, path);
    if (!t) return;
    Tab *cur = front_tab();         /* it can sleep on: at a start with a folder, that folder opens beside it */
    if (cur && t->view_from == VIEW_FROM_NONE) {   /* nothing saved: the default layout, the order and widths of the tab before */
        memcpy(t->col_w, cur->col_w, sizeof t->col_w);
        if (t->sort != cur->sort || t->desc != cur->desc) tab_set_sort(t, cur->sort, cur->desc);
    }
    insert_tab(t, activate);

}

/* The tabs that closed in this frame. A command in the address bar or the dock can close a tab while the frame draws it,
 * so the memory goes before the next frame (closed_tabs_free). */
static Tab **gone;
static int gone_count, gone_cap;

static void closed_tabs_free(void) {
    for (int i = 0; i < gone_count; i++) tab_free(gone[i]);
    gone_count = 0;
}

static void tab_free_later(Tab *t) {
    if (!t) return;
    if (gone_count == gone_cap) {
        int cap = gone_cap ? gone_cap * 2 : 16;
        Tab **g = realloc(gone, sizeof *g * (size_t)cap);
        if (!g) return;   /* no memory: the tab stays, which is safe */
        gone = g;
        gone_cap = cap;
    }
    gone[gone_count++] = t;
    app_wake();
}

/* The next tab of the same pane comes on the screen, else the one before. A pane without tabs closes. */
static void remove_tab(int i) {
    Tab *t = app.tabs[i];
    if (app.pane_open[t->pane] == t->uid) {
        int near[MAX_TABS], n = app_pane_tabs(t->pane, near), k = 0;
        while (k < n && near[k] != i) k++;
        app.pane_open[t->pane] = k + 1 < n ? app.tabs[near[k + 1]]->uid : k > 0 ? app.tabs[near[k - 1]]->uid : 0;
    }
    tab_free_later(t);
    memmove(app.tabs + i, app.tabs + i + 1, sizeof(Tab *) * (size_t)(app.tab_count - i - 1));
    app.tab_count--;
    if (app.tab_count == 0) { app_new_tab(LOC_HOME, NULL, true); return; }
    app_panes_settle();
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

/* A workspace opens (ui_workspace.c): the tabs of all panes go to the closed list (Ctrl+Shift+T), and the new tabs take
 * their place. The new tabs are the caller's (tab_new); n is MAX_TABS at most, and the others are freed. */
void app_replace_tabs(Tab *const *tabs, int n, int active, const PaneLayout *layout, const uint32_t open[PANES_MAX]) {
    if (n <= 0) return;
    app_end_edit();
    for (int i = app.tab_count - 1; i >= 0; i--) {
        if (app.closed_count == MAX_CLOSED) {
            tabstate_free(&app.closed[0]);
            memmove(app.closed, app.closed + 1, sizeof(TabState) * (MAX_CLOSED - 1));
            app.closed_count--;
        }
        tab_capture(app.tabs[i], &app.closed[app.closed_count]);
        if (app.closed[app.closed_count].count) app.closed_count++;
        tab_free_later(app.tabs[i]);
        app.tabs[i] = NULL;
    }
    app.tab_count = 0;
    for (int i = 0; i < n; i++) {
        if (app.tab_count < MAX_TABS) app.tabs[app.tab_count++] = tabs[i];
        else tab_free(tabs[i]);
    }
    app.panes = layout ? *layout : (PaneLayout){ 0 };
    app.pane = 0;
    memset(app.pane_used, 0, sizeof app.pane_used);
    for (int p = 0; p < PANES_MAX; p++) app.pane_open[p] = open ? open[p] : 0;
    app_panes_settle();
    app_activate(active >= 0 && active < app.tab_count ? active : 0);
}

static struct {
    PlatEvent *event;
    PlatProc *process;
    uint32_t uid, nav;
    uint64_t started, focus;
    ViewMode mode;
    FsSort sort;
    bool desc;
    char token[40], filter[256];
    bool close_after;               /* a tab docked in another window was the last one: this window closes */
} moving_tab;
static PlatEvent *tab_arrival_event;

static void event_name(const wchar_t *token, wchar_t *name, int cap) {
    swprintf(name, (size_t)cap, L"Local\\Conqueror.MoveTab.%ls", token);
}

static wchar_t *window_environment(void) {
    wchar_t *env = plat_env_block();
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
    plat_env_block_free(env);
    return copy;
}

bool app_tab_moving(void) { return moving_tab.event != NULL; }

void app_move_tab_to_window(void) { app_move_tab_to_window_at(app.active, false, 0, 0); }

/* Moves tab i to a new window. at: the new window opens with its first tab under the screen point (sx, sy). */
void app_move_tab_to_window_at(int i, bool at, int sx, int sy) {
    if (moving_tab.event || i < 0 || i >= app.tab_count) return;
    if (db_status() == DB_NOT_SAVED) { app_toast("Can't move a tab to a new window because Conqueror can't save changes."); return; }
    wchar_t exe[32768], args[32860], token[40], name[70];
    int n = plat_exe_path(exe, countof(exe));
    if (!n || !plat_guid_text(token)) {
        app_toast("Couldn't prepare a new window.");
        return;
    }
    wchar_t *env = window_environment();
    if (!env) return;
    event_name(token, name, countof(name));
    PlatEvent *done = plat_event_new_named(name, false, false);
    Tab *t = app.tabs[i];
    u8_from_w(moving_tab.token, sizeof moving_tab.token, token, -1);
    bool staged = done && session_stage_tab(t, moving_tab.token);
    PlatProcSpec spec = { .exe = exe, .cmdline = args, .env = env, .flags = PLAT_PROC_UNICODE_ENV };
    int made = at ? swprintf(args, countof(args), L"\"%ls\" --take-tab %ls --at %d %d", exe, token, sx, sy)
                  : swprintf(args, countof(args), L"\"%ls\" --take-tab %ls", exe, token);
    PlatProc *proc = staged && made >= 0 ? plat_proc_start(&spec) : NULL;
    bool launched = proc != NULL;
    free(env);
    if (!launched) {
        if (staged) session_drop_staged_tab(moving_tab.token);
        plat_event_free(done);
        app_toast("Couldn't open a new window. The tab is still here.");
        return;
    }
    moving_tab.event = done;
    moving_tab.process = proc;
    moving_tab.close_after = false;
    moving_tab.uid = t->uid;
    moving_tab.nav = t->nav;
    moving_tab.mode = t->mode;
    moving_tab.focus = t->focus;
    moving_tab.sort = t->sort;
    moving_tab.desc = t->desc;
    strcpy(moving_tab.filter, t->filter);
    moving_tab.started = plat_ticks_ms();
    bare_wake_in(0.1f);
}

static void move_tab_update(void) {
    if (!moving_tab.event) return;
    bool arrived = plat_wait(moving_tab.event, 0);
    bool exited = moving_tab.process && plat_wait(moving_tab.process, 0);
    if (!arrived && !exited && plat_ticks_ms() - moving_tab.started < 10000) { bare_wake_in(0.1f); return; }
    plat_event_free(moving_tab.event);
    plat_proc_free(moving_tab.process);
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
            t->desc == moving_tab.desc && t->focus == moving_tab.focus && !strcmp(t->filter, moving_tab.filter)) {
            remove_tab(i);
            if (moving_tab.close_after) bare_window_close();
        }
        else app_toast("Opened the saved view in a new window and kept your current tab.");
        break;
    }
}

/* Another window takes tab i (a tab dragged to its tab bar): done is set when the tab is there, and then the tab
 * goes from here. The window closes when that was its last tab. Takes done. */
void app_await_tab_move(PlatEvent *done, const char *token, int i) {
    if (moving_tab.event || i < 0 || i >= app.tab_count) { plat_event_free(done); return; }
    Tab *t = app.tabs[i];
    snprintf(moving_tab.token, sizeof moving_tab.token, "%s", token);
    moving_tab.event = done;
    moving_tab.process = NULL;
    moving_tab.close_after = app.tab_count == 1 && !ui_coder_tab_wanted() && !ui_vedit_tab_wanted() &&
                              !ui_download_tab_wanted();
    moving_tab.uid = t->uid;
    moving_tab.nav = t->nav;
    moving_tab.mode = t->mode;
    moving_tab.focus = t->focus;
    moving_tab.sort = t->sort;
    moving_tab.desc = t->desc;
    strcpy(moving_tab.filter, t->filter);
    moving_tab.started = plat_ticks_ms();
    bare_wake_in(0.05f);
}

void app_adopt_tab(Tab *t, int pane, int at) {
    if (!t) return;
    if (app.tab_count >= MAX_TABS) { tab_free(t); app_toast("You have %d tabs open. Close one first.", MAX_TABS); return; }
    t->pane = panes_has(&app.panes, pane) ? pane : app.pane;
    app.tabs[app.tab_count++] = t;
    app_panes_settle();
    app_tab_to_pane(app.tab_count - 1, t->pane, at, false);
}

void app_reopen_tab(void) {
    if (!app.closed_count) return;
    if (app.tab_count >= MAX_TABS) { app_toast("You have %d tabs open. Close one first.", MAX_TABS); return; }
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
    wchar_t path[PLAT_PATH_MAX];
    if (!plat_font_file(file, path, PLAT_PATH_MAX)) return 0;
    char u8[PLAT_PATH_MAX * 3];
    u8_from_w(u8, sizeof u8, path, -1);
    return bare_font_load(u8);
}

static void load_fonts(void) {
    /* Inter, built into Bare (regular, semibold, bold), for the UI, headings and names; ui_text_font picks a Windows
     * font for text it can't draw. */
    app.font = 0;
    app.display = 0;
    int size;
    const void *icons = plat_font_icons(&size);
    app.icons = icons ? bare_font_from_memory(icons, size) : load_font(L"SegoeIcons.ttf");
    if (!app.icons) app.icons = load_font(L"segmdl2.ttf");
    textfonts_add();                          /* for text that ui_text_font does not change (the code editor, text previews, the mono font), and more scripts */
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
static double precise_ms(void);
static char want_job[200];          /* --job "<name>": starts this backup job with the first frame */
static bool want_disks;             /* --disks: open the Disks view with the first frame (the rescue stick starts so) */
static wchar_t want_link[8200];     /* --download <link or .torrent file>: the add sheet opens with it */
static double want_front_until;   /* --fm: bring the window to the front once it is on the screen (until this time) */

/* True for a start without a folder or a file: the profile panel can show then (ui_profiles.c). */
static bool open_start(void) {
    int argc = 0;
    wchar_t **argv = plat_args(&argc);
    bool place = argv && argc == 6 && !wcscmp(argv[3], L"--at");   /* where the user released the tab */
    if (argv && (argc == 3 || place) && !wcscmp(argv[1], L"--take-tab")) {
        wchar_t id[40], name[70];
        Tab *tab = NULL;
        if (plat_guid_normalize(argv[2], id)) {
            char token[40];
            u8_from_w(token, sizeof token, id, -1);
            event_name(id, name, countof(name));
            PlatEvent *event = plat_event_open_named(name);
            if (event) {
                tab = session_take_tab(token);
                if (tab) { insert_tab(tab, true); tab_arrival_event = event; }
                else plat_event_free(event);
            }
        }
        if (place) plat_window_place((int)wcstol(argv[4], NULL, 10), (int)wcstol(argv[5], NULL, 10), 110.0f, 18.0f);   /* the tab under the pointer */
        plat_args_free(argv);
        if (!tab) { app_new_tab(LOC_HOME, NULL, true); app_toast("Couldn't restore the tab in this window."); }
        return false;   /* the other window still owns the shared startup session */
    }
    bool fm_select = argv && argc == 5 && !wcscmp(argv[1], L"--fm") && !wcscmp(argv[3], L"--select");
    if (argv && (argc == 3 || fm_select) && !wcscmp(argv[1], L"--fm")) {
        /* a folder open from the shell, through ConquerorOpen.exe (ui_fm.c): one tab, and the session of the other
         * windows stays as it is (this window does not load it, so it does not save it). --select <name>: the item
         * of the folder to select (a "Show in folder" of another app). The window comes to the front: the helper
         * is not the active program, so the shell does not do that for us. */
        if (!wcscmp(argv[2], L":pc")) app_new_tab(LOC_THISPC, NULL, true);
        else if (!wcscmp(argv[2], L":home") || !argv[2][0]) app_new_tab(LOC_HOME, NULL, true);
        else {
            app_new_tab(LOC_DIR, argv[2], true);
            if (fm_select) u8_from_w(active_tab()->pending_focus, NAME_MAX_U8, argv[4], -1);
            ui_fm_expect_select(argv[2]);   /* the item of a "Show in folder" that comes after the start */
        }
        want_front_until = precise_ms() + 2000;
        plat_args_free(argv);
        return false;
    }
    /* --open [path]: the menu and the desktop of Linux. A path gives a window of its own, like --fm. */
    bool desk = argv && argc > 1 && !wcscmp(argv[1], L"--open");
    if (desk && argc == 3) {
        wchar_t cwd[ADDR_MAX], dir[ADDR_MAX];
        plat_current_dir(cwd, countof(cwd));
        AddrResult r;
        addr_classify(argv[2], cwd, &r);
        bool folder = r.kind == ADDR_FOLDER || (r.kind == ADDR_FILE && arcview_is_archive_name(r.path));
        if (folder || (r.kind == ADDR_FILE && path_parent(r.path, dir, countof(dir)))) {
            app_new_tab(LOC_DIR, folder ? r.path : dir, true);
            if (!folder) u8_from_w(active_tab()->pending_focus, NAME_MAX_U8, path_leaf(r.path), -1);
            want_front_until = precise_ms() + 2000;
            plat_args_free(argv);
            return false;
        }
    }
    /* A magnet link comes from a web page: only this form is good, and nothing starts before the user says so. */
    if (argv && argc == 3 && !wcscmp(argv[1], L"--download")) {
        if (wcslen(argv[2]) < countof(want_link) && ui_download_good_link(argv[2])) wcscpy(want_link, argv[2]);
        app_new_tab(LOC_HOME, NULL, true);
        want_front_until = precise_ms() + 2000;
        plat_args_free(argv);
        return false;
    }
    want_disks = argv && argc == 2 && !wcscmp(argv[1], L"--disks");
    if (argv && argc == 3 && !wcscmp(argv[1], L"--job")) { u8_from_w(want_job, sizeof want_job, argv[2], -1); want_disks = true; }
    int first = want_job[0] ? 3 : desk || want_disks ? 2 : 1;       /* the argument that is a path */
    bool plain = !want_disks && !(argv && argc > first);
    int restored = saving ? session_load() : 0;   /* a forced-look capture run neither restores nor saves tabs */
    if (saving) ui_workspace_session(restored > 0);   /* the restored tabs are those of the open workspace */
    bool opened = false;
    if (argv && argc > first) {
        wchar_t cwd[ADDR_MAX], full[ADDR_MAX];
        plat_current_dir(cwd, countof(cwd));
        AddrResult r;
#ifdef _WIN32
        /* A shell gives "D:\" and "C:\My Folder\" with the last backslash: the argument is then D:" (as in fm_helper.c). */
        size_t len = wcslen(argv[first]);
        if (len > 1 && argv[first][len - 1] == L'"') argv[first][len - 1] = 0;
#endif
        addr_classify(argv[first], cwd, &r);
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
    if (argv && argc > first && !opened) u8_from_w(missing, sizeof missing, path_leaf(argv[first]), -1);
    plat_args_free(argv);
    if (!opened && !restored) app_new_tab(LOC_HOME, NULL, true);
    if (missing[0]) app_toast("Couldn't find \"%s\". Opened Home instead.", missing);
    return plain;
}

/* ---- shortcuts ------------------------------------------------------------------------------------ */

static bool ctrl(void) { return bare_key_down(BARE_KEY_CTRL); }
static bool shift(void) { return bare_key_down(BARE_KEY_SHIFT); }
static bool alt(void) { return bare_key_down(BARE_KEY_ALT); }

/* F6 (Shift+F6 back): the sidebar, the panes in reading order, the editor when one is on the screen, the video editor
 * workspace when it shows, and round again. */
enum { STOP_SIDE = -1, STOP_EDITOR = PANES_MAX, STOP_VIDEO };   /* the others are the numbers of the panes */

static void cycle_focus(bool back) {
    app_end_edit();
    int stops[PANES_MAX + 3], n = 0, at = 0;
    if (ui_sidebar_visible()) stops[n++] = STOP_SIDE;   /* ui_sidebar hides it in a narrower window */
    n += panes_list(&app.panes, stops + n);
    if (ui_coder_focus_stop()) stops[n++] = STOP_EDITOR;
    if (ui_vedit_shown()) stops[n++] = STOP_VIDEO;
    int here = ui_coder_focused() ? STOP_EDITOR : ui_vedit_focused() ? STOP_VIDEO : app.nav_side ? STOP_SIDE : app.pane;
    for (int i = 0; i < n; i++)
        if (stops[i] == here) at = i;
    int next = stops[(at + (back ? n - 1 : 1)) % n];
    if ((here == STOP_EDITOR || here == STOP_VIDEO) && next != here) bare_focus(0);
    if (next == STOP_VIDEO) {
        app.nav_side = false;
        ui_vedit_focus();
    } else if (next == STOP_EDITOR) {
        app.nav_side = false;
        ui_coder_focus();
    } else if (next < 0) {
        app.nav_side = true;
        ui_nav_enter(NAV_SIDE, ui_side_current());
    } else {
        app.nav_side = false;
        ui_focus_pane(next);
        Tab *t = active_tab();
        if (t && !tab_lists(t)) ui_nav_enter(NAV_PAGE + next, 0);
    }
}

bool app_sheet_open(void) {
    return ui_ops_sheet_open() || ui_xfer_sheet_open() || ui_arc_sheet_open() || ui_remote_sheet_open() || ui_history_sheet_open() ||
           ui_settings_open_now() || ui_getplayer_open() || ui_rename_open_now() || ui_icons_open_now() || app.review_open || ui_ctx_open() ||
           ui_palette_open() || ui_rules_sheet_open() || ui_coder_sheet_open() || ui_vedit_sheet_open() ||
           ui_download_sheet_open() || ui_tools_sheet_open() || ui_quick_open_now() || ui_hashes_open() || ui_persona_open() ||
           ui_workspace_sheet_open() || ui_plugins_sheet_open() || ui_timeline_menu_open() || ui_storage_menu_open() || ui_setup_open_now() || ui_openalways_open();
}

static void shortcuts(void) {
    Tab *t = active_tab();
    if (ui_tabdock_keys()) return;   /* Esc stops the drag of a tab */
    if (bare_key_down(BARE_KEY_CTRL) && bare_key_pressed(BARE_KEY_K) && !ui_ops_sheet_open() && !ui_xfer_sheet_open() &&
        !ui_history_sheet_open() && !ui_settings_open_now() && !ui_getplayer_open() && !ui_rename_open_now() && !ui_icons_open_now() &&
        !ui_arc_sheet_open() && !ui_remote_sheet_open() && !ui_rules_sheet_open() && !ui_coder_sheet_open() && !ui_vedit_sheet_open() &&
        !ui_download_sheet_open() && !ui_tools_sheet_open() && !ui_workspace_sheet_open() && !ui_plugins_sheet_open() && !ui_setup_open_now() && !ui_openalways_open()) {
        ui_palette_toggle();
        return;
    }
    if (bare_key_down(BARE_KEY_CTRL) && bare_key_pressed(BARE_KEY_COMMA) && !ui_settings_open_now() && !ui_setup_open_now()) {
        ui_settings_open();
        return;
    }
    if (ui_quick_keys()) return;   /* Quick look: Space, Esc, the arrows and Enter (ui_quick.c) */
    if (app_sheet_open())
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
    bool in_field = f == BARE_ID("address") || f == BARE_ID("search") || f == BARE_ID("dl_query") || ui_tags_field(f);   /* ui_tags: the folder filter */
    /* The editor has the keys (the workspace is shown, or an editor has the focus): its own keys first (Ctrl+S,
     * Ctrl+W, Ctrl+F, ...), and below the file-list keys do nothing (Delete, F2, type-to-select, Ctrl+Z). */
    /* The terminal pane has all keys while it has the focus; Ctrl+` opens or closes it from anywhere (ui_term.c). */
    if (ui_term_keys()) return;
    bool coder = !in_field && ui_coder_owns_keys();
    if (coder && ui_coder_keys()) return;
    /* The video editor workspace has the keys while it shows (ui_vedit.c): Space, S, Delete, Ctrl+Z, ... */
    bool vedit = !in_field && ui_vedit_owns_keys();
    if (vedit && ui_vedit_keys()) return;
    /* The Downloads tab has the arrow keys, Space, Enter and Delete while it shows (ui_download.c). */
    if (!in_field && ui_download_keys()) return;
    /* The Git timeline strip (when its axis has the focus): Esc, Left, Right, Enter before any tool handles Esc. */
    if (!in_field && ui_timeline_keys()) return;
    if (!in_field && ui_storage_keys()) return;    /* the storage graph, in the same way */
    /* A tool of the tab (ui_tools.c): Esc, F5, Backspace. */
    if (!in_field && ui_tools_keys()) return;

    if ((ctrl() && bare_key_pressed(BARE_KEY_L)) || (alt() && bare_key_pressed(BARE_KEY_D)) ||
        (!in_field && bare_key_pressed(BARE_KEY_F4))) {
        app_begin_edit();
        return;
    }
    /* Ctrl+F, and Explorer's other keys for the search box: F3 and Ctrl+E */
    if ((ctrl() && bare_key_pressed(BARE_KEY_F)) || (!in_field && bare_key_pressed(BARE_KEY_F3)) ||
        (ctrl() && !shift() && bare_key_pressed(BARE_KEY_E))) {
        app_end_edit();
        if (ui_download_shown() && !shift()) { bare_focus(BARE_ID("dl_query")); return; }
        if (shift()) app_show_files();   /* also when the tab behind Downloads is Home already */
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
    if (ctrl() && !shift() && bare_key_pressed(BARE_KEY_I) && t && !ui_download_shown() && !ui_tools_shown()) {
        app_end_edit();
        ui_cmd(UC_FILTER, t);   /* the folder filter (ui_tags.c) */
        return;
    }
    if (ctrl() && bare_key_pressed(BARE_KEY_T)) {
        if (shift()) app_reopen_tab();
        else app_new_tab(t ? t->kind : LOC_HOME, t ? t->path : NULL, true);
        return;
    }
    if (ctrl() && bare_key_pressed(BARE_KEY_W)) {
        if (ui_download_shown()) { ui_download_close_tab(); return; }   /* not the folder tab behind it */
        if (shift() && (ui_coder_shown() || ui_vedit_shown())) return;  /* nor the panes behind an editor */
        if (shift()) app_pane_close(app.pane);
        else app_close_tab(app.active);
        return;
    }
    if (bare_key_pressed(BARE_KEY_F6)) { cycle_focus(shift()); return; }
    if (bare_key_pressed(BARE_KEY_F11)) { ui_cmd(UC_FULLSCREEN, t); return; }
    if (ctrl() && bare_key_pressed(BARE_KEY_TAB) &&
        (app.tab_count > 1 || ui_coder_tab_wanted() || ui_vedit_tab_wanted() || ui_download_tab_wanted())) {
        /* the Editor tab, the Video editor tab and the Downloads tab are in the cycle, after the folder tabs */
        int list[MAX_TABS], tabs = app_pane_tabs(app.pane, list), slots = tabs, now = 0;   /* the tabs of this pane */
        while (now < tabs - 1 && list[now] != app.active) now++;
        int coder_slot = ui_coder_tab_wanted() ? slots++ : -1;
        int vedit_slot = ui_vedit_tab_wanted() ? slots++ : -1;
        int dl_slot = ui_download_tab_wanted() ? slots++ : -1;
        int here = ui_coder_shown() ? coder_slot : ui_vedit_shown() ? vedit_slot : ui_download_shown() ? dl_slot : now;
        int next = (here + (shift() ? slots - 1 : 1)) % slots;
        ui_download_show(false);
        ui_vedit_show(next == vedit_slot);
        ui_coder_show(next == coder_slot);
        if (next == dl_slot) ui_download_show(true);
        if (next < tabs) app_activate(list[next]);
        app_end_edit();
        return;
    }
    if (ctrl() && !shift()) {
        for (int k = 0; k < 9; k++)
            if (bare_key_pressed((BareKey)(BARE_KEY_1 + k))) {
                ui_coder_show(false);
                ui_vedit_show(false);
                ui_download_show(false);
                int list[MAX_TABS], tabs = app_pane_tabs(app.pane, list);
                if (k == 8) k = tabs - 1;
                if (k < tabs) app_activate(list[k]);
                app_end_edit();
                return;
            }
    }
    if (alt() && !ctrl() && !shift() && app_is_split()) {
        int list[PANES_MAX], panes = panes_list(&app.panes, list);
        for (int k = 0; k < panes; k++)
            if (bare_key_pressed((BareKey)(BARE_KEY_1 + k))) { app.nav_side = false; ui_focus_pane(list[k]); return; }
    }
    if (!t) return;
    if (coder) return;   /* no folder keys while the editor has the keys */
    if (vedit) return;   /* no folder keys while the video editor workspace shows */
    if (ui_download_shown() || (ui_tools_shown() && !ui_tools_map_shown())) {   /* the folder view is hidden: only Ctrl+Z (Undo) */
        if (!in_field && ctrl() && !shift() && bare_key_pressed(BARE_KEY_Z)) ui_undo();
        return;
    }
    bool in_tree = ui_tools_map_shown();
    if (ctrl() && !shift() && !alt() && bare_key_pressed(BARE_KEY_BACKSLASH)) { ui_cmd(UC_SPLIT, t); return; }
    if (alt() && shift() && !ctrl()) {
        static const struct { BareKey key; int cmd; } side[] = { { BARE_KEY_LEFT, UC_SPLIT_LEFT }, { BARE_KEY_RIGHT, UC_SPLIT_RIGHT },
                                                                 { BARE_KEY_UP, UC_SPLIT_UP }, { BARE_KEY_DOWN, UC_SPLIT_DOWN } };
        for (int k = 0; k < countof(side); k++)
            if (bare_key_pressed(side[k].key)) { app_end_edit(); ui_cmd(side[k].cmd, t); return; }
    }
    /* The Back and Forward buttons of the mouse */
    if (bare_mouse_back()) { app_end_edit(); tab_back(t); return; }
    if (bare_mouse_forward()) { app_end_edit(); tab_forward(t); return; }
    if (alt() && bare_key_pressed(BARE_KEY_LEFT)) { app_end_edit(); tab_back(t); return; }
    if (alt() && bare_key_pressed(BARE_KEY_RIGHT)) { app_end_edit(); tab_forward(t); return; }
    if (alt() && bare_key_pressed(BARE_KEY_UP)) {
        app_end_edit();
        if (!in_tree || !ui_cmd(UC_MAP_UP, t)) tab_up(t);
        return;
    }
    if (alt() && shift() && bare_key_pressed(BARE_KEY_P)) { app.details = !app.details; if (app.details) app.preview = false; return; }
    if (alt() && bare_key_pressed(BARE_KEY_P)) { app.preview = !app.preview; if (app.preview) app.details = false; return; }
    if ((bare_key_pressed(BARE_KEY_F5) && !alt()) || (ctrl() && bare_key_pressed(BARE_KEY_R))) {
        if (in_tree) ui_cmd(UC_MAP_SCAN, t);
        else ui_cmd(UC_REFRESH, t);
        return;
    }
    if (bare_key_pressed(BARE_KEY_ESCAPE) && app.menu) { app.menu = MENU_NONE; return; }
    if (ctrl() && shift() && bare_key_pressed(BARE_KEY_N)) { app_end_edit(); ui_ops_new_folder(t); return; }
    if (ctrl() && shift() && bare_key_pressed(BARE_KEY_G)) { ui_cmd(UC_TIMELINE, t); return; }
    if (ctrl() && shift() && bare_key_pressed(BARE_KEY_U)) { ui_cmd(UC_STORAGE, t); return; }
    if (ctrl() && !shift() && bare_key_pressed(BARE_KEY_N)) { app_end_edit(); ui_cmd(UC_WINDOW_NEW, t); return; }
    if (!in_field && ctrl() && !shift() && bare_key_pressed(BARE_KEY_Z)) { ui_undo(); return; }
    if (in_field) return;
    if (in_tree) return;   /* Tree view's own navigation keys ran in ui_tools_keys() */
    if (f) {   /* a button Tab reached: Enter and Space press it; an arrow hands the keys back to the files */
        if (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE)) return;
        if (bare_key_pressed(BARE_KEY_UP) || bare_key_pressed(BARE_KEY_DOWN) || bare_key_pressed(BARE_KEY_LEFT) ||
            bare_key_pressed(BARE_KEY_RIGHT))
            bare_focus(0);
    }
    if (app.nav_side && !ui_sidebar_visible()) app.nav_side = false;   /* the sidebar is hidden now */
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
    int app_icon;
    bool details;
    float col_w[COL_COUNT];
} Saved;
static Saved saved;

static const char *col_keys[COL_COUNT] = { "columns.name", "columns.modified", "columns.type", "columns.size", "columns.length",
                                           "columns.tags", "columns.git", "columns.rating", "columns.dimensions", "columns.taken" };

static Saved now_chosen(void) {
    Saved s = { app.appear, app.follow_system_theme, app.dark, app.clear_glass, app.opaque_glass, app.show_hidden,
                app.preview, app.sidebar, app.restore_session, app.motion, app.show_length, app.size_binary,
                app.live_glass, app.app_icon, app.details, { 0 } };
    memcpy(s.col_w, app.col_w, sizeof s.col_w);
    return s;
}

void settings_load(void) {
    char v[32];
    if (db_get_text("appearance", v, sizeof v)) app.appear = !strcmp(v, "normal") ? APPEAR_NORMAL : !strcmp(v, "nexus") ? APPEAR_NEXUS : APPEAR_LIQUID;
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
    ui_theme_load();
    app.show_hidden = db_get_bool("hidden_items", app.show_hidden);
    app.show_ext = db_get_bool("file_extensions", true);
    app.col_hidden = cols_hidden_read(db_get_int("columns.hidden", 0), db_get_int("columns.extra", 0));
    app.icon_size = (int)db_get_int("icon_size", ICONS_LARGE);
    if (app.icon_size < ICONS_MEDIUM || app.icon_size > ICONS_EXTRA_LARGE) app.icon_size = ICONS_LARGE;
    app.check_boxes = db_get_bool("item_checkboxes", false);
    ui_files_load_columns();
    app.preview = look_part(TP_PREVIEW) == 1 ? db_get_bool("nexus_inspect", true) : db_get_bool("preview_pane", app.preview);
    app.details = db_get_bool("details_pane", app.details) && !app.preview;
    app.sidebar = db_get_bool("navigation_pane", app.sidebar);
    app.restore_session = db_get_bool("restore_session", app.restore_session);
    app.show_length = db_get_bool("columns.show_length", false);
    app.size_binary = db_get_bool("sizes.binary", false);
    app.live_glass = db_get_bool("glass.live", false);
    if (db_get_text("app_icon", v, sizeof v))
        app.app_icon = !strcmp(v, "amber") ? APP_ICON_AMBER : !strcmp(v, "teal") ? APP_ICON_TEAL : APP_ICON_GRAPHITE;
    fmt_size_units(app.size_binary);
    for (int i = 0; i < COL_COUNT; i++) {
        double w = db_get_float(col_keys[i], app.col_w[i]);
        if (w >= 60 && w <= 1200) app.col_w[i] = (float)w;    /* the same bounds as dragging a column */
    }
    saved = now_chosen();
    saving = !picker_active();      /* a file dialog shows its own panes: they are not the choice of the user */
}

void settings_save(void) {
    if (!saving) return;
    Saved s = now_chosen();
    bool same = s.appear == saved.appear && s.follow == saved.follow && s.dark == saved.dark &&
                s.clear_glass == saved.clear_glass && s.opaque_glass == saved.opaque_glass &&
                s.motion == saved.motion && s.show_hidden == saved.show_hidden &&
                s.preview == saved.preview && s.sidebar == saved.sidebar && s.restore == saved.restore &&
                s.show_length == saved.show_length && s.size_binary == saved.size_binary &&
                s.live_glass == saved.live_glass && s.app_icon == saved.app_icon && s.details == saved.details;
    for (int i = 0; i < COL_COUNT && same; i++) same = s.col_w[i] == saved.col_w[i];
    if (same) return;
    if (s.appear != saved.appear) db_set_text("appearance", s.appear == APPEAR_NORMAL ? "normal" : s.appear == APPEAR_NEXUS ? "nexus" : "liquid");
    if (s.follow != saved.follow || (!s.follow && s.dark != saved.dark))
        db_set_text("theme", s.follow ? "system" : s.dark ? "dark" : "light");
    if (s.clear_glass != saved.clear_glass || s.opaque_glass != saved.opaque_glass)
        db_set_text("glass", s.opaque_glass ? "opaque" : s.clear_glass ? "clear" : "frosted");
    if (s.motion != saved.motion)
        db_set_text("motion", s.motion == MOTION_FULL ? "full" : s.motion == MOTION_REDUCED ? "reduced" : "system");
    if (s.show_hidden != saved.show_hidden) db_set_bool("hidden_items", s.show_hidden);
    if (s.preview != saved.preview) db_set_bool(look_part(TP_PREVIEW) == 1 ? "nexus_inspect" : "preview_pane", s.preview);
    if (s.details != saved.details) db_set_bool("details_pane", s.details);
    if (s.sidebar != saved.sidebar) db_set_bool("navigation_pane", s.sidebar);
    if (s.restore != saved.restore) db_set_bool("restore_session", s.restore);
    if (s.show_length != saved.show_length) db_set_bool("columns.show_length", s.show_length);
    if (s.size_binary != saved.size_binary) db_set_bool("sizes.binary", s.size_binary);
    if (s.live_glass != saved.live_glass) db_set_bool("glass.live", s.live_glass);
    if (s.app_icon != saved.app_icon)
        db_set_text("app_icon", s.app_icon == APP_ICON_AMBER ? "amber" : s.app_icon == APP_ICON_TEAL ? "teal" : "graphite");
    for (int i = 0; i < COL_COUNT; i++)
        if (s.col_w[i] != saved.col_w[i]) db_set_float(col_keys[i], s.col_w[i]);   /* a drag: batched by db.c */
    saved = s;
}

/* ---- the frame ---------------------------------------------------------------------------------- */

bool app_reduced_motion(void) {
    return app.motion == MOTION_SYSTEM ? shell_reduced_motion() : app.motion == MOTION_REDUCED;
}

#ifdef __linux__
static PlatAtomic look_news;     /* the desktop told a change (another thread) */
static void on_look(void) { plat_atomic_set(&look_news, 1); bare_wake(); }
#endif

static void settings_follow_system(void) {
    /* Cheap registry reads, but not every frame: once a second is plenty for theme changes. */
    static double next;
#ifdef __linux__
    if (plat_atomic_set(&look_news, 0)) next = 0;
#endif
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
    look_apply_pending();
    closed_tabs_free();
    move_tab_update();
    static uint32_t index_revision;
    uint32_t current_index = catalog_revision();
    if (current_index != index_revision) {
        index_revision = current_index;
        tabs_catalog_updated();
    }
    app.win = bare_window_size();
    look_focus_ring(RING_BOX);      /* the focused element can change it later in the frame */
    ui_nav_frame();
    settings_follow_system();
    if (picker_active()) {
        ui_arc_update();
        for (int i = 0; i < app.tab_count; i++) tab_update(app.tabs[i]);
        ui_dnd_frame();
        ui_ops_update();
        ui_xfer_update();
        static bool preview_started;
        if (app.preview && !preview_started) { ui_coder_init(); preview_started = true; }
        if (preview_started) ui_coder_frame();
        picker_frame();
        return;
    }
    ui_arc_update();                /* before the tabs: a list that ended shows this frame */
    ui_remote_update();             /* before the tabs too: remote listings and sign-ins */
    ui_workspace_frame();           /* a workspace that opens changes the tabs here, before they update */
    for (int i = 0; i < app.tab_count; i++) tab_update(app.tabs[i]);
    ui_dnd_frame();
    ui_ops_update();
    ui_xfer_update();
    ui_rules_update();              /* after the jobs: a rule run reads the outcome of a job that ended */
    ui_plugins_update();            /* the column, preview and sidebar runs of plugins, and the plugin folder watch */
    ui_coder_frame();               /* the editor's loads and parse, before the keys */
    ui_vedit_frame();               /* the video editor's probes, export and play, before the keys */
    ui_download_frame();            /* the download events and request results, before the keys */
    ui_tools_frame();               /* the results of the tools and the steps of a sync, before the keys */
    ui_continue_frame();            /* a video of Continue watching or of the library plays after its check (ui_continue.c) */
    ui_library_frame();             /* a new result of the media library, before the keys (ui_library.c) */
    ui_seeds_frame();               /* the state of the seeds and the ends of their jobs, before the keys (ui_seeds.c) */
    ui_games_frame();               /* the Games view closes when its tab opens another folder */
    ui_disks_frame();               /* the newest list of disks and the state of a disk job (ui_disks.c) */
    ui_clean_frame();               /* the end of a run of ravager.exe (the Undo record of a clean), the feedback jobs */
    static bool fm_started;         /* the default file manager helper (ui_fm.c), once */
    if (!fm_started) { fm_started = true; ui_fm_start(); }
    if (want_link[0]) { ui_download_open_link(want_link); want_link[0] = 0; }
    if (want_disks) { want_disks = false; ui_cmd(want_job[0] ? UC_DISKS_BACKUPS : UC_DISKS, active_tab()); }
    if (want_job[0]) { ui_backup_run(want_job); want_job[0] = 0; }
    if (ui_fm_tick()) want_front_until = precise_ms() + 2000;   /* a late "Show in folder" item came */
    /* the close of the window asks first: the edit of the video editor, then the documents (ui_coder.c) */
    bare_window_guard_close(ui_coder_unsaved() > 0 || ui_vedit_dirty() || ui_vedit_exporting() || ui_disks_busy());
    if (bare_window_close_asked()) ui_vedit_window_close();
    shortcuts();
    ui_theme_frame();
    update_title();
    settings_save();
    session_save(false);
    pins_follow_places();
    /* Liquid's glass: live (out of screenshots, follows everything behind at once) or resting (in screenshots,
     * a quick look every 2 s and when windows behind move). Normal captures nothing at all. */
    bool behind = L.liquid && L.part[TP_BACKDROP] == 0 && !app.opaque_glass;   /* opaque surfaces: the desktop isn't read at all */
    bare_window_backdrop_mode(!behind ? BARE_BACKDROP_OFF : app.live_glass ? BARE_BACKDROP_LIVE : BARE_BACKDROP_RESTING,
                              2.0f);
    app.backdrop = behind ? bare_window_backdrop() : 0;

    bare_stack(.id = BARE_ID("root"), .width = app.win.x, .height = app.win.y,
               .image = app.backdrop, .color = L.liquid ? (app.backdrop ? BARE_CLEAR : L.window) : L.window,
               .text_color = L.text) {
        if (L.liquid && !app.backdrop) ui_backdrop();
        if (behind)
            bare_box(.id = BARE_ID("window_glass"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
                     .glass = L.glass_window, .passthrough = true, .animate = L.panel_anim);
        if (L.liquid) {
            /* Liquid: the navigation pane runs the window's height; tabs sit over the folder they show,
             * whose panel carries its own header and dock. */
            bare_row(.width = BARE_GROW, .height = BARE_GROW, .padding = L.gap, .gap = L.gap) {
                if (L.part[TP_SIDEBAR] == 0) { ui_sidebar(); ui_rail(); }
                bare_column(.width = BARE_GROW, .height = BARE_GROW, .gap = L.compact ? 2.0f : L.glassy ? 4.0f : 8.0f) {
                    ui_titlebar();
                    bare_row(.width = BARE_GROW, .height = BARE_GROW, .gap = L.gap) {
                        ui_main();
                        ui_preview();
                    }
                }
                if (L.part[TP_SIDEBAR] == 1) { ui_rail(); ui_sidebar(); }
            }
        } else {
            /* Normal: Explorer's arrangement, top to bottom. */
            bare_column(.width = BARE_GROW, .height = BARE_GROW) {
                ui_titlebar();
                ui_toolbar();
                ui_commandbar();
                bare_row(.width = BARE_GROW, .height = BARE_GROW) {
                    if (L.part[TP_SIDEBAR] == 0) ui_sidebar();
                    ui_main();
                    ui_preview();
                    if (L.part[TP_SIDEBAR] == 1) ui_sidebar();
                }
            }
        }
        ui_edges_overlay();         /* the grips on the panel edges, under the menus and sheets */
        ui_panes_overlay();         /* the grips between the panes */
        ui_overlays();
        ui_workspace_sheet();       /* the Workspaces sheet (ui_workspace.c) */
        ui_plugins_sheet();         /* the Plugins sheet and the review of a plugin (ui_plugins.c) */
        ui_setup_sheet();           /* the panel of the first start (ui_setup.c) */
        ui_rules_sheet();           /* the dry run of a rule, above the other sheets */
        ui_tabdock_overlay();       /* a dragged tab, above everything */
    }
}

/* The work of one frame, from the main loop or from inside a loop of the system. */
static void whole_frame(void *user) {
    (void)user;
    media_frame();
    photo_frame();
    posters_frame();
    frame();
}

void app_frame_inside(void) { bare_frame_inside(whole_frame, NULL); }

static double precise_ms(void) {
    return (double)plat_perf_counter() * 1000.0 / (double)plat_perf_frequency();
}

/* Start marks for the CONQUEROR_FRAMETIMES log: the time from process creation to each start-up phase. */
static struct { const char *name; double ms; } marks[24];
static int mark_count;

static double since_created(void) {
    uint64_t created = plat_spare_began();   /* a start that this process got as the spare */
    if (!created) plat_process_times(&created, NULL, NULL);
    return (double)(plat_time_now() - created) / 10000.0;
}

static void mark(const char *name) {
    if (mark_count < (int)countof(marks)) marks[mark_count].name = name, marks[mark_count++].ms = since_created();
}

bool app_fast_start(void) { return !portable_on() && db_get_bool("fast_start", true); }

void app_fast_start_set(bool on) {
    db_set_bool("fast_start", on);
    if (on) plat_spare_start();
    else plat_spare_quit();
}

/* The fast card draws unless the user chose Power saving. That choice is an empty file next to the saved state, as "processor" is
 * (ui_theme.h): the GPU device is made before the state is open. */
static void saving_gpu_note(wchar_t *out) {
    db_state_dir(out, ADDR_MAX - 16);
    wcscat(out, PLAT_SEPW L"saving-gpu");
}

bool app_fast_gpu(void) {
    wchar_t path[ADDR_MAX];
    saving_gpu_note(path);
    return plat_attrs(path) == PLAT_ATTR_INVALID;
}

bool app_fast_gpu_set(bool on) {
    if (on == app_fast_gpu()) return true;
    wchar_t path[ADDR_MAX];
    saving_gpu_note(path);
    if (!on) {
        PlatFile *f = plat_file_open(path, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
        if (f) plat_file_close(f);
    } else plat_delete_file(path);
    if (on != app_fast_gpu()) return false;
    if (app_fast_start()) {         /* the process that waits for the next start has a device on the other card */
        plat_spare_quit();
        plat_spare_start();
    }
    return true;
}

/* The next start is fast when a process waits for it. It starts when this window is at rest: 3 seconds after its first frame. */
static void next_spare(bool first) {
    static double at;
    if (first) at = app_fast_start() && !picker_active() ? precise_ms() + 3000 : 0;
    if (!at) return;
    double left = at - precise_ms();
    if (left > 0) { bare_wake_in((float)(left / 1000.0) + 0.01f); return; }
    at = 0;
    plat_spare_start();
}

/* The window: made early in a spare, else after the saved state is read. */
/* The size of the window that closed last, in logical pixels ("1280 800 0"; the last number: maximized). */
static struct { int w, h; bool max; } place = { 1280, 800, false };

/* ready: db_open was called. The process that waits for a start reads the size without it, so its window has the right size from
 * the start: a new size at that moment costs about 80 ms. */
static void place_load(bool ready) {
    char t[48];
    int w, h, m;
    if (picker_active() || getenv("CONQUEROR_WINDOW") ||
        !(ready ? db_get_text : db_peek_text)("window.size", t, sizeof t) || sscanf(t, "%d %d %d", &w, &h, &m) != 3) return;
    if (w < 720 || h < 460 || w > 16000 || h > 16000) return;
    place.w = w, place.h = h, place.max = m != 0;
}

static void place_frame(void) {
    place.max = bare_window_maximized();
    if (!place.max && !plat_window_fullscreen_on()) place.w = (int)app.win.x, place.h = (int)app.win.y;
}

static void place_save(void) {
    char t[48];
    snprintf(t, sizeof t, "%d %d %d", place.w, place.h, place.max);
    if (saving && !getenv("CONQUEROR_WINDOW")) db_set_text("window.size", t);
}

/* early: only the window and the picture of the last run, before the setup that needs no window. */
static bool open_window(bool spare, bool early) {
    /* For captures: CONQUEROR_ZOOM=1.5 draws as a 150% display would, and CONQUEROR_WINDOW=1200x700 sets the
     * window's size in logical pixels (1280 x 800 at 200% is taller than many screens). */
    const char *zoom = getenv("CONQUEROR_ZOOM"), *win = getenv("CONQUEROR_WINDOW");
    int ww = picker_active() ? 1000 : place.w, wh = picker_active() ? 660 : place.h;
    if (picker.pipe) {              /* the size of the last dialog */
        char size[32];
        if (!db_get_text("dialog.size", size, sizeof size) || sscanf(size, "%dx%d", &ww, &wh) != 2) ww = 1000, wh = 660;
    }
    if (win && sscanf(win, "%dx%d", &ww, &wh) != 2) ww = 1280, wh = 800;
    BareWindowOptions o = { .width = ww, .height = wh, .title = picker_active() ? picker_title() : "Conqueror", .frameless = !picker_active(), .min_width = 720,
                            .min_height = 460, .zoom = zoom ? (float)atof(zoom) : 0, .maximized = place.max, .prepared = spare,
                            .no_snapshot = portable_on() };   /* getenv in Bare does not see the BARE_BEATER of portable.c */
    return early ? bare_window_early_(&o) : bare_window_with_(&o);
}

/* Two frames before the window shows: the graphics driver compiles the shaders, and the letters and the icons are drawn once for the
 * sizes of the UI. The first real frame has all of them then. The window can show the last of these frames for a moment, so all of
 * it has the colour of the window. */
static void warm_frames(void) {
    static const float sizes[] = { 10, 10.5f, 11, 11.5f, 12, 12.5f, 13, 13.5f, 14, 16, 17, 20 };
    static const char letters[] = "etaoinshrdlucmfwypvbgkjqxz 0123456789 ETAOINSHRDLUCMFWYPVBGKJQXZ .,:-_()/\\%&+\xE2\x80\xA6";
    app.dark = shell_dark_mode();
    look_update();
    for (int k = 0; k < 2 && bare_frame(); k++) {
        bare_column(.width = BARE_GROW, .height = BARE_GROW, .color = L.window) {
            for (int i = 0; i < countof(sizes); i++)
                for (int w = 0; w < 2; w++)
                    bare_text(letters, .font = app.font, .size = sizes[i], .color = L.window, .weight = w ? BARE_SEMIBOLD : BARE_REGULAR);
            ui_commands_warm_icons();
        }
    }
}

/* The shell and the places take 30 ms and need no window and no saved state: a thread gets them while the window opens. */
static unsigned early_shell(void *arg) {
    (void)arg;
    bool os = plat_thread_os_begin(PLAT_APARTMENT_SINGLE);
    shell_init();
    app.place_count = shell_places(app.places, countof(app.places));
    if (os) plat_thread_os_end();
    return 0;
}

/* A hidden test (bare test) has a new home folder, but Windows still gives the real one. So the state, and the helpers that get this
 * environment, go to the folder that the variable names. */
static void test_state(void) {
    wchar_t dir[ADDR_MAX];
    if (!plat_test_run() || plat_env_get(L"CONQUEROR_STATE_DIR", dir, ADDR_MAX) > 0) return;
    if (plat_env_get(L"LOCALAPPDATA", dir, ADDR_MAX - 16) <= 0) return;
    wcscat(dir, PLAT_SEPW PLAT_APP_FOLDER);
    plat_make_dirs(dir);
    plat_env_set(L"CONQUEROR_STATE_DIR", dir);
}

int main(void) {
    if (plat_spare_hand()) return 0;   /* a process that is ready takes this start (plat_spare.h) */
    mark("main");
    bool spare = false;
    {   /* Conqueror --check-theme <file>: the report of a theme author, on standard output */
        int n = 0;
        wchar_t **args = plat_args(&n);
        if (args && n == 3 && !wcscmp(args[1], L"--check-theme")) return ui_theme_check_file(args[2]);
        if (args && n == 2 && !wcscmp(args[1], L"--version")) { puts("Conqueror " CONQUEROR_VERSION); return 0; }
        if (args && n == 2 && !wcscmp(args[1], L"--spare-quit")) { plat_spare_quit(); return 0; }   /* setup, before it replaces files */
        if (args && n == 2 && !wcscmp(args[1], L"--get-media")) return media_tools_run();      /* setup, at its end */
        spare = args && n == 2 && !wcscmp(args[1], L"--spare");
#ifdef __linux__
        if (args && n == 2 && !wcscmp(args[1], L"--file-manager-service")) return plat_fm_service();
#endif
        if (args) plat_args_free(args);
    }
    if (spare && !plat_spare_claim()) return 0;
    if (!spare && !picker_parse()) return 2;
    if (picker_active()) saving = false;
    portable_apply();               /* portable mode: the state folder next to the program, before Bare and db_open */
    test_state();
    fs_tools_on_path();
    bare_window_cpu(ui_theme_starts_on_processor());     /* then there is no GPU device to make */
    bare_window_low_power(!app_fast_gpu());
    bare_prepare();                 /* the GPU device is made on a thread while the setup below runs */
    plat_ui_thread_begin();
    if (spare) {                    /* only what does not depend on the saved state */
        place_load(false);
        place.max = false;          /* only a visible window can be maximized */
        if (!open_window(true, false)) return 1;
        load_fonts();
        shell_init();
        app.place_count = shell_places(app.places, countof(app.places));   /* their names are slow the first time */
        shell_types_warm();
        warm_frames();
        if (!plat_spare_wait()) { bare_quit(); return 0; }
        bare_window_start();
        mark_count = 0;
        want_front_until = precise_ms() + 2000;
    }
    PlatThread *shell_thread = spare ? NULL : plat_thread_start(early_shell, NULL);
    mark("ole");
    db_open();                      /* saved state; problems are told once the window is up */
    mark("db");
    app.appear = APPEAR_LIQUID;
    app.follow_system_theme = true;
    app.dark = shell_dark_mode();
    app.reduced_motion = shell_reduced_motion();
    app.high_contrast = shell_high_contrast();
#ifdef __linux__
    plat_shell_look_changed(on_look);
#endif
    app.sidebar = true;
    app.restore_session = true;
    app.col_w[COL_NAME] = 320; app.col_w[COL_MODIFIED] = 170; app.col_w[COL_TYPE] = 150;
    app.col_w[COL_SIZE] = 100; app.col_w[COL_LENGTH] = 90; app.col_w[COL_TAGS] = 160;
    app.col_w[COL_GIT] = 120; app.col_w[COL_RATING] = 110; app.col_w[COL_DIMS] = 120; app.col_w[COL_TAKEN] = 170;
    settings_load();
    place_load(true);
    if (spare) bare_window_set_size(place.w, place.h, place.max);
    else if (!picker_active()) open_window(false, true);
    mark("early window");
    mark("settings");
    /* Setup that needs no window, before it: it runs while the GPU device is made. */
    if (shell_thread) {
        plat_thread_join(shell_thread, PLAT_FOREVER);
        plat_thread_free(shell_thread);
    } else {
        if (!spare) shell_init();
        app.place_count = shell_places(app.places, countof(app.places));
    }
    mark("places");
    pins_load();
    icons_load();   /* the icons people gave folders; the pins draw Conqueror's own icons, not the shell's */
    mark("folder icons");
    search_roots_load();
    views_load();
    history_load();
    repos_init(app_wake);           /* the repositories of Home: a worker reads them */
    watch_load();
    ui_persona_init();   /* the title of the last scan, for the status line */
    tags_load();
    sizes_load(app_wake);
    treecache_load(app_wake);
    store_load(app_wake);
    library_load(app_wake);         /* the media library: its folders only. The worker starts when the view opens */
    cardfacts_set_wake(app_wake);
    mark("loads");
    ui_commands_init();
    if (!picker_active()) {
        ui_profiles_init();             /* before the network, which waits for the panel of the first start */
        ui_rules_init();                /* the rules load 1 second after the first frame */
        ui_update_init();
        media_tools_init(app_wake);     /* ffmpeg and libmpv of an installed copy */
        ui_plugins_init();              /* the plugin folder, after the commands of Conqueror (plugin ids can't take them) */
        ui_coder_init();                /* picker starts this on demand for the preview */
        ui_vedit_init();                /* the video editor (no thread until an edit opens) */
        ui_download_init();             /* the downloads that wait start a short time after the window opens */
        ui_arc_init();                  /* before a restored tab lists an archive */
        ui_remote_init();               /* before a restored tab lists a remote folder */
    }
    mark("arc");
    media_load();
    media_set_wake(bare_wake);
    photo_set_wake(bare_wake);
    facts_set_wake(bare_wake);
    query_stars = photo_query_stars;   /* rating: in a search */
    posters_start(bare_wake);
    player_set_wake(bare_wake);
    mark("media");
    const char *appear = getenv("CONQUEROR_APPEARANCE");   /* for captures: liquid | nexus | normal | normal-light | theme-ink dark ... */
    if (appear && appear[0]) {
        saving = false;             /* a forced look is for this run only, never saved over the user's choice */
        app.appear = strstr(appear, "normal") ? APPEAR_NORMAL : strstr(appear, "nexus") ? APPEAR_NEXUS : APPEAR_LIQUID;
        if (!strncmp(appear, "theme-", 6)) {   /* theme-ember: a theme of themes/ */
            char id[THEME_ID_MAX];
            sscanf(appear + 6, "%40[^ ]", id);
            const Theme *t = ui_theme_builtin(id);
            app.appear = APPEAR_LIQUID;
            if (t) { look_set_theme(t); look_apply_pending(); }
        }
        if (look_part(TP_PREVIEW) == 1 && !app.details) app.preview = db_get_bool("nexus_inspect", true);
        if (strstr(appear, "light")) { app.dark = false; app.follow_system_theme = false; }
        if (strstr(appear, "dark")) { app.dark = true; app.follow_system_theme = false; }
    }

    if (!spare && !open_window(false, false)) {
#ifdef __linux__
        plat_window_failed("Conqueror");
#endif
        return 1;
    }
    mark("window");
    if (app.app_icon != APP_ICON_GRAPHITE) shell_app_icon_set(app.app_icon);   /* the .exe has graphite */
    if (!spare) load_fonts();
    mark("fonts");
    /* Up and Down pick address suggestions; single-line fields shouldn't also jump to the ends */
    bare_edit_bind(BARE_KEY_UP, 0, BARE_EDIT_NONE);
    bare_edit_bind(BARE_KEY_DOWN, 0, BARE_EDIT_NONE);
    look_update();
    mark("look");
    if (picker.pipe) picker_pipe_window();
    else if (picker_active()) picker_start();
    else {
        bool plain = open_start();
        if (plain && saving && ui_start_split() && !app_is_split()) app_split(true);   /* "Start with two panes" */
        ui_profiles_started(plain);
    }
    mark("open");
    if (db_problem()[0]) app_toast("%s", db_problem());
    wchar_t state[1024];
    db_state_dir(state, 1024);
    fastcopy_notes_in(state);       /* and the blank files of a copy that did not come to its end go */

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
        if (want_front_until > 0) {   /* the window shows after the first frames: try until it stays in front */
            static double front_since;
            double now = precise_ms();
            if (!plat_window_front()) front_since = 0;
            else if (!front_since) front_since = now;
            if (now > want_front_until || (front_since && now - front_since > 400)) want_front_until = 0;
            else bare_wake_in(0.05f);
        }
        bare_window_cpu(look_draws_on_processor());
        if (saving) ui_theme_note_start();
        whole_frame(NULL);
        place_frame();
        next_spare(frame_no == 1);
        if (!picker_active()) { ui_update_frame(); ui_media_frame(); }
        ui_dnd_after_frame();
        ui_tabdock_after_frame();   /* a tab dragged out of the window: the system's drag loop */
        if (tab_arrival_event) {
            plat_event_set(tab_arrival_event);
            plat_event_free(tab_arrival_event);
            tab_arrival_event = NULL;
        }
        if (frame_no == 1) mark("frame 1 built");
        if (ft) fprintf(ft, "%.3f %.3f\n", precise_ms() - t0, t0 - last);
        last = t0;
    }
    if (ft) fclose(ft);

    picker_pipe_end();              /* the app of the dialog gets its answer first */
    picker_board_end();
    if (!picker_active()) place_save();
    bool ready = !picker_active() && app_fast_start();   /* a process for the next start, also after a very short run */
    plat_window_hide();             /* the window goes at once: the quit steps below can wait for threads and helpers */
    media_tools_quit();             /* before setup: it replaces the archive program that unpacks them */
    if (!picker_active() && ui_update_at_quit()) ready = false;
    if (ready) plat_spare_start();
    if (picker.pipe) picker_finish_work();   /* the app has its file: a copy or a delete of the user goes on to its end */
    ui_xfer_quit();                 /* a copy stops, without a partial file */
    if (!picker_active()) {
        ui_workspace_quit();        /* the open workspace keeps the tabs of now, before they are freed */
        session_save(true);         /* with the latest scroll and focus */
    }
    plat_event_free(tab_arrival_event);
    for (int i = 0; i < app.tab_count; i++) tab_free(app.tabs[i]);
    closed_tabs_free();
    for (int i = 0; i < app.closed_count; i++) tabstate_free(&app.closed[i]);

    settings_save();
    pins_free();
    catalog_stop();
    nameindex_stop();
    search_roots_free();
    views_free();
    history_free();
    ui_vedit_quit();                /* the export, the probes, the scans and the preview stop; before ui_files_quit */
    ui_quick_quit();                /* the sound, the preview handler and a convert stop */
    ui_term_quit();                 /* the shell ends */
    ui_props_quit();
    ui_hashes_quit();               /* a hash job stops */
    ui_persona_quit();              /* a scan for the "What you are" item stops; before git_quit */
    repos_quit();                   /* a git status of the list stops; before git_quit */
    git_quit();                     /* the git worker stops */
    ui_files_quit();
    ui_instant_quit();              /* the instant copies go on in their own process */
    ui_arc_quit();                  /* stops archive jobs; their temporary files go */
    ui_download_stop();             /* the download threads take no more work; they end after ui_remote_quit */
    ui_tools_quit();                /* the tool worker stops (a sync that runs is cancelled) */
    cardfacts_stop();
    ui_library_quit();
    library_free();
    treecache_free();               /* before db_close */
    ui_disks_quit();                /* a disk job stops at a safe place */
    ui_storage_quit();
    store_free();                   /* before db_close */
    ui_seeds_quit();                /* the jobs go on in ConquerorSeeds; before db_close */
    ui_games_quit();                /* the worker that looks for games; waits at most 2 s */
    ui_clean_quit();                /* a clean gets its pipe closed; at most 5 s of wait; ravager.exe is never killed then */
    ui_remote_quit();               /* stops the remote jobs and ConquerorRemote.exe */
    ui_download_quit();             /* after ui_remote_quit: the calls that wait end at once, so the join is short */
    ui_continue_quit();
    player_quit();                  /* each player saves where it was; mpv keeps playing */
    ui_rules_shutdown();            /* the rules thread and the queue, before db_close */
    ui_plugins_quit();              /* the plugin runs stop, and the plugins are freed */
    ui_coder_quit();                /* the documents and the loader thread; changes were asked about */
    sizes_free();   /* before db_close */
    watch_free();
    tags_free();
    media_free();
    photo_free();
    posters_stop();
#ifdef CONQUEROR_DOC_PREVIEW
    doc_preview_clear();
#endif

    ui_theme_quit();
    doccache_close();
    db_close();                     /* writes whatever is still queued */
    shell_quit();
    clip_flush();
    bare_quit();
    plat_ui_thread_end();
    return picker_active() ? picker_result() : 0;
}
