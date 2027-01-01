/* ui_context.c: right-click menus.
 *
 * Three menus, opened where the mouse is: the selected items (Open, Open with, Pin or Unpin, Cut, Copy, Rename,
 * Delete, Copy as path, Properties), one place on Home or in the sidebar (a pinned one can also move up or
 * down), and a folder's empty space (View and Sort as chips, New folder, Paste, Undo, Terminal, Pin,
 * Properties). Each ends with "Show more options", the shell's
 * own menu with everything extensions add (Send to, 7-Zip, Share, ...), as Windows 11's Explorer does.
 *
 * The menu is ours, drawn in the app's glass; the shell's opens after ours has closed, from the next frame,
 * so the two never show at once. Keys: Up/Down, Enter, Esc. Shift+F10 opens the item menu. */
#include "ui_side.h"
#include "picker.h"
#include "arctools.h"
#include "plat/plat_ui.h"
#include "ui_commands.h"
#include "ui_safety.h"
#include "ui_seeds.h"
#include "copy_jobs.h"
#include "ui_rules.h"
#include "ui_plugins.h"
#include "ui_tags.h"
#include "covers.h"
#include "git.h"
#include "player.h"
#include "openwith.h"
#include "db.h"
#include "rpath.h"
#include "quick.h"
#include "clip.h"

#include <stdio.h>
#include <string.h>

typedef enum Kind { CTX_NONE = 0, CTX_ITEMS, CTX_PATH, CTX_SPACE, CTX_COLUMN, CTX_SMART, CTX_COLUMNS, CTX_VIEW, CTX_SIDE, CTX_SIDE_ROW } Kind;

static struct {
    Kind kind;
    uint32_t seq;                   /* each opening is a new element, springing out where it opened */
    BareVec2 at;
    BareRect box;                   /* last frame's: to keep it inside the window */
    wchar_t path[ADDR_MAX];         /* CTX_PATH */
    bool path_dir;
    bool tree;
    bool from_pins;                 /* CTX_PATH opened on a pinned folder in the sidebar: it can be moved */
    bool from_repos;                /* CTX_PATH opened on a repository of Home (ui_repos.c) */
    uint32_t tab;                   /* the tab it was opened over */
    int hot, rows;                  /* keyboard: the highlighted row, rows this frame */
    bool keyed;                     /* the keyboard moved the highlight */
    uint64_t frame, opened_frame;
    Kind native;                    /* the shell's menu waits for the next frame */
    double closed_at;
    int column;                     /* CTX_COLUMN: the column of the quick filters */
    char smart[TAG_NAME];           /* CTX_SMART: the name of the smart folder */
    int view;                       /* CTX_VIEW, CTX_SIDE_ROW: the command that opens the view (0: none) */
    SidePart part;                  /* CTX_SIDE, CTX_SIDE_ROW: the group or the row of the sidebar */
    char label[96];                 /* CTX_SIDE: a group of a plugin, "": the part */
} C;

static int row_indent;               /* extra left space of a row in the Rules list */
static bool rules_open;              /* the Rules list of the item menu is open (more than 5 rules) */
static bool tools_open;              /* "Disk tools" of the menu of a drive is open */
static bool drive_ready;             /* the drive of the menu can open */

static BareColor alpha(BareColor c, int a) { c.a = (uint8_t)a; return c; }

static Tab *tab_now(void) {
    Tab *t = active_tab();
    return t && t->uid == C.tab ? t : NULL;
}

static bool place_set;
static BareVec2 place_at;
static int gather(Tab *t);
static void free_paths(void);
#define CHECK_PATHS 512              /* the most items that a check of the menu reads from the disk */
static wchar_t **paths;              /* all items of the menu: the actions get each of them */
static int path_count, path_cap;

static bool add_path(const wchar_t *path) {
    if (path_count == path_cap) {
        int cap = path_cap ? path_cap * 2 : 64;
        wchar_t **more = realloc(paths, sizeof *more * (size_t)cap);
        if (!more) return false;
        paths = more;
        path_cap = cap;
    }
    if (!(paths[path_count] = _wcsdup(path))) return false;
    path_count++;
    return true;
}

void ui_ctx_place(float x, float y) { place_set = true; place_at = (BareVec2){ x, y }; }

static void open_at(Kind k) {
    Tab *t = active_tab();
    if (!t) { place_set = false; return; }
    app.menu = MENU_NONE;
    app_end_edit();
    C.kind = k;
    C.seq++;
    C.at = place_set ? place_at : bare_mouse();
    C.tab = t->uid;
    C.hot = place_set ? 0 : -1;   /* opened from the keys: the first item is ready for Enter */
    C.keyed = place_set;
    C.opened_frame = C.frame;
    rules_open = tools_open = false;
    if (k == CTX_ITEMS || k == CTX_PATH) gather(t);
    if (k == CTX_PATH) {
        Drive ds[32];
        int nd = shell_drives(ds, 32);
        drive_ready = true;
        for (int i = 0; i < nd; i++) if (plat_path_cmp(ds[i].root, C.path) == 0) drive_ready = ds[i].ready;
    }
    place_set = false;
}

void ui_ctx_selection(void) { open_at(CTX_ITEMS); }
void ui_ctx_space(void) { open_at(CTX_SPACE); }

void ui_ctx_path(const wchar_t *path, bool dir) {
    if (!path || !path[0]) return;
    wcsncpy(C.path, path, ADDR_MAX - 1);
    C.path[ADDR_MAX - 1] = 0;
    C.path_dir = dir;
    C.tree = false;
    C.from_pins = false;
    C.from_repos = false;
    open_at(CTX_PATH);
}

void ui_ctx_tree(const wchar_t *path, bool dir) {
    ui_ctx_path(path, dir);
    C.tree = C.kind == CTX_PATH;
}

void ui_ctx_pin(const wchar_t *path) {
    ui_ctx_path(path, true);
    C.from_pins = C.kind == CTX_PATH;
}

void ui_ctx_repo(const wchar_t *path) {
    ui_ctx_path(path, true);
    C.from_repos = C.kind == CTX_PATH;
}

bool ui_ctx_open(void) { return C.kind != CTX_NONE; }

void ui_ctx_column(int col) {
    C.column = col;
    open_at(CTX_COLUMN);
}

void ui_ctx_columns(void) { open_at(CTX_COLUMNS); }

void ui_ctx_view(int cmd) {
    C.view = cmd;
    open_at(CTX_VIEW);
}

void ui_ctx_side(SidePart p, const char *label) {
    C.part = p;
    snprintf(C.label, sizeof C.label, "%s", label ? label : "");
    open_at(CTX_SIDE);
}

void ui_ctx_side_row(SidePart p, int cmd) {
    C.part = p;
    C.view = cmd;
    C.label[0] = 0;
    open_at(CTX_SIDE_ROW);
}

void ui_ctx_smart(const char *name) {
    snprintf(C.smart, sizeof C.smart, "%s", name ? name : "");
    open_at(CTX_SMART);
}


/* Alt+Enter: the selection's properties, without the menu. */
void ui_ctx_properties(void) {
    Tab *t = active_tab();
    if (!t || t->arc) return;   /* an archive's entries have no Windows properties */
    ui_cmd(UC_PROPERTIES, t);
}

/* "Show more options" without our menu: the Windows menu for these items (or the selection, or the folder). */
void ui_ctx_more(const wchar_t *const *list, int n) {
    Tab *t = active_tab();
    if (!t || t->arc) return;
    C.tab = t->uid;
    if (list && n > 0) {
        free_paths();
        for (int i = 0; i < n && add_path(list[i]); i++) { }
    } else {
        Kind k = C.kind;
        C.kind = CTX_ITEMS;
        gather(t);
        C.kind = k;
    }
    C.native = path_count ? CTX_ITEMS : CTX_SPACE;
}

static void close_menu(void) {
    if (C.kind) C.closed_at = bare_time();
    C.kind = CTX_NONE;
}

/* ---- what the items are ------------------------------------------------------------------------------------ */

static bool any_dir, any_file;
static int songs;                    /* the songs among the items, and those with a cover that the user chose */
static int own_covers;
static bool media;                   /* one video, song or picture: "Always open with" */

static void free_paths(void) {
    ui_rules_context_prepare(NULL, 0);
    for (int i = 0; i < path_count; i++) free(paths[i]);
    path_count = 0;
    any_dir = any_file = false;
    songs = own_covers = 0;
    media = false;
}

/* The songs among the items, for "Add cover art" (covers.h). Once for each opening: covers_own reads a file. */
static void count_songs(void) {
    wchar_t picture[ADDR_MAX];
    for (int i = 0; i < path_count; i++) {
        if (!player_is_audio(paths[i])) continue;
        songs++;
        if (i < CHECK_PATHS && own_covers < 64 && covers_own(paths[i], picture, ADDR_MAX)) own_covers++;
    }
}

/* The selection's full paths (or the one place). */
static int gather(Tab *t) {
    free_paths();
    if (C.kind == CTX_PATH) {
        if (!add_path(C.path)) return 0;
        any_dir = C.path_dir;
        any_file = !C.path_dir;
        if (any_file) count_songs();
        media = any_file && _wcsnicmp(C.path, L"peer://", 7) && openwith_media(C.path, NULL, 0) && openwith_ts_ok(C.path);
        ui_rules_context_prepare((const wchar_t *const *)paths, 1);
        return 1;
    }
    if (!t) return 0;
    for (int i = 0; i < tab_count(t); i++) {
        const FsEntry *e = tab_at(t, i);
        if (!tab_selected(t, e->id)) continue;
        wchar_t p[ADDR_MAX];
        tab_entry_path(t, e, p, ADDR_MAX);
        if (!add_path(p)) break;
        if (fs_is_dir(e)) any_dir = true;
        else any_file = true;
    }
    if (!t->arc && !t->remote && any_file) count_songs();
    media = !t->arc && !t->remote && path_count == 1 && any_file && openwith_media(paths[0], NULL, 0) && openwith_ts_ok(paths[0]);
    ui_rules_context_prepare((const wchar_t *const *)paths, path_count);   /* the rules for these items */
    return path_count;
}

static const FsEntry *first_selected(Tab *t) {
    for (int i = 0; t && i < tab_count(t); i++) {
        const FsEntry *e = tab_at(t, i);
        if (tab_selected(t, e->id)) return e;
    }
    return NULL;
}

/* Paths from one folder only: the shell's menu wants items that share a parent. */
static int same_folder(void) {
    if (path_count < 2) return path_count;
    wchar_t a[ADDR_MAX], b[ADDR_MAX];
    if (!path_parent(paths[0], a, ADDR_MAX)) return 1;
    int n = 1;
    for (int i = 1; i < path_count; i++) {
        if (!path_parent(paths[i], b, ADDR_MAX) || plat_path_cmp(a, b) != 0) continue;
        if (n != i) { wchar_t *x = paths[n]; paths[n] = paths[i]; paths[i] = x; }
        n++;
    }
    return n;
}

void ui_open_terminal(const wchar_t *dir) {
#ifndef _WIN32
    wchar_t sh[ADDR_MAX], cmd[ADDR_MAX + 8];
    int k = 0;
    if (plat_env_get(PL("SHELL"), sh, ADDR_MAX) <= 0 || plat_attrs(sh) == PLAT_ATTR_INVALID) wcscpy(sh, L"/bin/sh");
    cmd[0] = 0;
    win_arg_append(cmd, ADDR_MAX + 8, &k, sh);
    PlatProc *p = plat_proc_start(&(PlatProcSpec){ .cmdline = cmd, .cwd = dir, .flags = PLAT_PROC_NEW_CONSOLE });
    if (!p) app_toast("No terminal app was found. Set its name in the variable TERMINAL.");
    plat_proc_free(p);
#else
    /* Windows Terminal when it's there, else Command Prompt; both start in the folder */
    wchar_t args[ADDR_MAX + 16];
    int n = 0;   /* Windows quoting: a path that ends in a backslash ("C:\") keeps its closing quote */
    args[0] = 0;
    if (!win_arg_append(args, ADDR_MAX + 16, &n, L"-d") || !win_arg_append(args, ADDR_MAX + 16, &n, dir)) {
        app_toast("Couldn't open a terminal here");
        return;
    }
    if (plat_ui_shell_open(NULL, L"wt.exe", args, dir, true)) return;
    if (!plat_ui_shell_open(NULL, L"cmd.exe", NULL, dir, true))
        app_toast("Couldn't open a terminal here");
#endif
}

/* The shell's own menu, a frame after ours has gone. */
static void run_native(void) {
    Kind k = C.native;
    C.native = CTX_NONE;
    Tab *t = active_tab();
    if (!t) return;
    ShellMenuResult r;
    if (k == CTX_SPACE) {
        if (t->kind != LOC_DIR || !t->path) return;
        r = shell_menu_show(t->path, NULL, 0);
    } else {
        if (!path_count) return;
        r = shell_menu_show(NULL, (const wchar_t *const *)paths, same_folder());
    }
    if (r == SHELL_MENU_RENAME && k == CTX_ITEMS) ui_ops_rename(t);
    else if (r == SHELL_MENU_RENAME && k == CTX_PATH && path_count == 1) {
        if (!shell_is_drive(paths[0])) ui_ops_rename_path(t, paths[0]);
        else {   /* the Disks view has no network drives and discs */
            PlatDriveType dt = plat_drive_type(paths[0]);
            bool disk = dt != PLAT_DRIVE_CDROM && dt != PLAT_DRIVE_REMOTE;
            ui_cmd_on(disk && ui_cmd_here(UC_DISKS_RENAME) ? UC_DISKS_RENAME : UC_PROPERTIES, t, (const wchar_t *const *)paths, 1);
        }
    }
    else if (r == SHELL_MENU_FAILED) app_toast("The " W_OS " menu isn't available for this item");
}

/* ---- drawing ----------------------------------------------------------------------------------------------- */

static int row_index;
static float menu_scroll;           /* how far a menu higher than the window has moved */
static bool mouse_moved;            /* this frame: hovering takes the highlight back from the keyboard */

/* False for the rows that need the main window. A file dialog can't show what they open (ui_cmd_run refuses their commands too). */
static bool dialog_row(const char *id) {
    static const char *const main_only[] = {
        "cx_tab", "cx_view_tab", "cx_disks", "cx_dtools", "cx_card", "cx_coder", "cx_edit", "cx_clean", "cx_clean_here", "cx_storage",
        "cx_storage_here", "cx_copy_check", "cx_image", "cx_stick", "cx_hash_check", "cx_shrink", "cx_seed_back", "cx_seed_pack",
        "cx_repo_tl", "cx_repo_find", "cx_repo_rm",
    };
    for (size_t i = 0; i < countof(main_only); i++) if (!strcmp(id, main_only[i])) return false;
    return true;
}

/* One row: an icon, the label, its shortcut. Returns true when chosen (click, or Enter on it). */
static bool row(const char *id, uint32_t icon, const char *label, const char *keys, bool enabled) {
    if (picker_active() && !dialog_row(id)) return false;
    int me = row_index++;
    bool hot = C.keyed && C.hot == me;
    bool chosen = false;
    bare_row(.id = BARE_IDI(id, C.seq), .width = BARE_GROW, .height = 32, .pad = { 0, 12, 0, 10.0f + (float)row_indent }, .gap = 12,
             .a11y = { .role = BARE_ROLE_MENU_ITEM, .label = label, .keys = keys && keys[0] ? keys : NULL,
                       .disabled = !enabled, .focused = hot },
             .align = BARE_CENTER, .radius = 8, .color = hot && enabled ? L.hover : BARE_CLEAR,
             .hover = { .color = enabled ? L.hover : BARE_CLEAR }, .press = { .scale = enabled ? 0.98f : 0 },
             .cursor = enabled ? BARE_CURSOR_DEFAULT : BARE_CURSOR_NOT_ALLOWED, .animate = L.fast) {
        BareState s = bare_this();
        if (s.hovered && mouse_moved) { C.hot = me; C.keyed = false; }
        float under = s.rect.y + s.rect.h + 6 - (C.box.y + C.box.h), over = C.box.y + 6 - s.rect.y;
        if (hot && s.rect.h > 0 && (under > 0.5f || over > 0.5f))     /* the arrows went to a row that is not on the screen */
            bare_scroll_to(BARE_IDI("ctx_menu", C.seq), -1, menu_scroll + (under > 0.5f ? under : -over), true);
        chosen = enabled && (s.clicked || (hot && bare_key_pressed(BARE_KEY_ENTER)));
        bare_stack(.width = 16, .align = BARE_CENTER) {
            if (icon) ui_icon(icon, 14, enabled ? L.muted : L.faint);
        }
        bare_text(label, .font = app.font, .size = 13, .color = enabled ? L.text : L.faint, .nowrap = true,
                  .shadow = L.text_shadow);
        bare_box(.width = BARE_GROW);
        if (keys && keys[0])
            bare_text(keys, .font = app.display, .size = 11, .color = L.faint, .nowrap = true, .letter_spacing = 0.4f,
                      .shadow = L.text_shadow);
    }
    return chosen;
}

static void sep(void) {
    bare_row(.width = BARE_GROW, .pad = { 4, 8, 4, 8 }) {
        bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    }
}

/* A row of choices (View, Sort): the current one carries the accent. Returns the index clicked, or -1. */
static int chips(const char *id, const char *label, const char *const *names, int n, int current) {
    int hit = -1;
    bare_row(.width = BARE_GROW, .pad = { 4, 8, 4, 12 }, .gap = 4, .align = BARE_CENTER) {
        bare_text(label, .font = app.display, .size = 10.5f, .color = L.faint, .nowrap = true,
                  .transform = BARE_UPPERCASE, .letter_spacing = 1.4f, .shadow = L.text_shadow);
        bare_box(.width = BARE_GROW);
        for (int i = 0; i < n; i++) {
            bool on = i == current;
            bare_stack(.id = BARE_IDI(id, C.seq * 16u + (uint32_t)i), .height = 26, .pad = { 0, 9, 0, 9 },
                       .align = BARE_CENTER, .radius = L.r_chip, .color = on ? L.accent_soft : BARE_CLEAR,
                       .border = 1, .border_color = on ? alpha(L.accent, 120) : L.hairline,
                       .hover = { .color = on ? L.accent_soft : L.hover }, .press = { .scale = 0.95f },
                       .animate = L.fast) {
                if (bare_this().clicked) hit = i;
                bare_text(names[i], .font = app.font, .size = 12, .color = on ? L.text : L.muted, .nowrap = true,
                          .weight = on ? BARE_SEMIBOLD : BARE_REGULAR, .shadow = L.text_shadow);
            }
        }
    }
    return hit;
}

/* An archive's folder: its entries can be opened and extracted; nothing else is a file on disk. */
static void archive_menu(Tab *t) {
    bool items = C.kind == CTX_ITEMS;
    if (items && row("cx_open", IC_OPEN, "Open", "Enter", path_count > 0)) { close_menu(); ui_cmd(UC_OPEN, t); return; }
    if (items && row("cx_arc_sel", IC_OPEN, "Extract selected\xE2\x80\xA6", "", ui_arc_can_extract(t, true))) {
        close_menu();
        ui_cmd(UC_ARC_EXTRACT_SEL, t);
        return;
    }
    if (items && row("cx_arc_sel_h", IC_DOWNLOAD, "Extract selected here", "", ui_arc_can_extract(t, true))) {
        close_menu();
        ui_arc_extract_sel_here(t);
        return;
    }
    if (items) sep();
    if (row("cx_arc_all", IC_DOWNLOAD, "Extract all\xE2\x80\xA6", "", ui_arc_can_extract(t, false))) {
        close_menu();
        ui_cmd(UC_ARC_EXTRACT, t);
        return;
    }
    if (row("cx_arc_here", IC_DOWNLOAD, "Extract here", "", ui_arc_can_extract(t, false))) {
        close_menu();
        ui_cmd(UC_ARC_EXTRACT_HERE, t);
        return;
    }
    if (row("cx_arc_to", IC_FOLDER, "Extract to subfolder", "", ui_arc_can_extract(t, false))) {
        close_menu();
        ui_cmd(UC_ARC_EXTRACT_TO, t);
        return;
    }
    if (row("cx_arc_smart", IC_DOWNLOAD, "Smart extract", "", ui_arc_can_extract(t, false))) {
        close_menu();
        ui_cmd(UC_ARC_EXTRACT_SMART, t);
        return;
    }
    if (row("cx_arc_test", IC_CHECK, "Test integrity", "", ui_arc_can_test(t))) { close_menu(); ui_cmd(UC_ARC_TEST, t); return; }
    if (row("cx_arc_info", IC_INFO, "Archive info\xE2\x80\xA6", "", ui_arc_ready(t))) { close_menu(); ui_cmd(UC_ARC_INFO, t); return; }
    if (row("cx_arc_pw", IC_LOCK, "Session passwords\xE2\x80\xA6", "", true)) { close_menu(); ui_cmd(UC_ARC_PASSWORDS, t); return; }
    if (ui_arc_can_change(t)) {
        sep();
        if (!items && row("cx_arc_add", IC_ADD, "Add files\xE2\x80\xA6", "", true)) { close_menu(); ui_cmd(UC_ARC_ADD, t); return; }
        if (!items && row("cx_arc_mkdir", IC_FOLDER, "New folder\xE2\x80\xA6", "", true)) { close_menu(); ui_cmd(UC_ARC_MKDIR, t); return; }
        if (!items && row("cx_paste", IC_PASTE, "Paste", "Ctrl+V", ui_xfer_can_paste(t))) { close_menu(); ui_cmd(UC_PASTE, t); return; }
        if (items && row("cx_rename", IC_RENAME, "Rename", "F2", ui_arc_can_rename(t))) { close_menu(); ui_cmd(UC_ARC_RENAME, t); return; }
        if (items && row("cx_delete", IC_DELETE, "Delete", "Del", ui_arc_can_delete(t))) { close_menu(); ui_cmd(UC_ARC_DELETE, t); return; }
    }
    if (row("cx_all", IC_CHECK, "Select all", "Ctrl+A", tab_count(t) > 0)) { close_menu(); ui_cmd(UC_SELECT_ALL, t); return; }
}

/* The color labels as a row of dots: the first one (a ring) removes the label. True when one was chosen. */
static bool label_row(Tab *t, int n) {
    int hit = -1;
    bare_row(.width = BARE_GROW, .pad = { 4, 8, 4, 12 }, .gap = 6, .align = BARE_CENTER) {
        bare_text("Label", .font = app.display, .size = 10.5f, .color = L.faint, .nowrap = true,
                  .transform = BARE_UPPERCASE, .letter_spacing = 1.4f, .shadow = L.text_shadow);
        bare_box(.width = BARE_GROW);
        for (int l = 0; l < TAG_LABELS; l++) {
            bare_stack(.id = BARE_IDI("cx_label", C.seq * 16u + (uint32_t)l), .width = 22, .height = 22, .radius = 11,
                       .align = BARE_CENTER, .hover = { .color = L.hover }, .press = { .scale = 0.9f }, .animate = L.fast,
                       .a11y = { .role = BARE_ROLE_BUTTON, .label = l ? tags_label_title(l) : "No label" }) {
                if (bare_this().clicked) hit = l;
                if (l) bare_box(.width = 14, .height = 14, .radius = 7, .color = ui_tags_color(l), .passthrough = true);
                else bare_box(.width = 14, .height = 14, .radius = 7, .border = 1.5f, .border_color = L.muted,
                              .passthrough = true);
            }
        }
    }
    if (hit < 0) return false;
    close_menu();
    const char *arg[1] = { tags_label_name(hit) };
    ui_cmd_run(UC_LABEL, t, arg, 1, (const wchar_t *const *)paths, n);
    return true;
}

/* The star rating of the items: a click on a star sets it, and a click on the present rating removes it. The row shows
 * the rating when all the items have the same one. True when one was chosen. */
static bool star_row(Tab *t, int n) {
    int now = -1, can = 0, hit = -1;
    bool all = C.kind == CTX_ITEMS && t && n == t->sel.count;   /* else the menu has only a part of a large selection */
    for (int i = 0; i < n && !can; i++) can += quick_meta_kind(paths[i]) != QK_OTHER;
    if (!can) return false;
    if (C.kind == CTX_ITEMS && t && t->sel.count <= CHECK_PATHS)
        for (int i = 0; i < tab_count(t); i++) {
            PhotoInfo p;
            const FsEntry *e = tab_at(t, i);
            if (!tab_selected(t, e->id) || fs_is_dir(e)) continue;
            int s = tab_photo(t, e, true, &p) ? p.stars : 0;
            if (now >= 0 && s != now) { now = 0; break; }
            now = s;
        }
    if (now < 0) now = 0;
    bare_row(.width = BARE_GROW, .pad = { 4, 8, 4, 12 }, .gap = 2, .align = BARE_CENTER) {
        bare_text("Rating", .font = app.display, .size = 10.5f, .color = L.faint, .nowrap = true,
                  .transform = BARE_UPPERCASE, .letter_spacing = 1.4f, .shadow = L.text_shadow);
        bare_box(.width = BARE_GROW);
        for (int s = 1; s <= 5; s++) {
            char label[32];
            if (s == now) snprintf(label, sizeof label, "Remove the rating");
            else photo_stars_text(s, label, sizeof label);
            bare_stack(.id = BARE_IDI("cx_star", C.seq * 16u + (uint32_t)s), .width = 26, .height = 26, .radius = 13,
                       .align = BARE_CENTER, .hover = { .color = L.hover }, .press = { .scale = 0.9f }, .animate = L.fast,
                       .a11y = { .role = BARE_ROLE_BUTTON, .label = label, .selected = s == now }) {
                if (bare_this().clicked) hit = s == now ? 0 : s;
                ui_icon(s <= now ? IC_STAR_FULL : IC_STAR, 15, s <= now ? L.warn : L.muted);
            }
        }
    }
    if (hit < 0) return false;
    close_menu();
    char stars[4];
    snprintf(stars, sizeof stars, "%d", hit);
    const char *arg[1] = { stars };
    ui_cmd_run(UC_RATE, t, arg, 1, all ? (const wchar_t *const *)paths : NULL, all ? n : 0);   /* NULL: the whole selection */
    return true;
}

/* The quick filters of a column header (ui_tags.c gives the choices): a check marks the ones in the filter. */
static void column_menu(Tab *t) {
    UiTagChoice ch[24];
    int n = ui_tags_column_choices(t, C.column, ch, 24);
    for (int i = 0; i < n; i++) {
        char id[24];
        snprintf(id, sizeof id, "cx_qf_%d", i);
        bool on = ui_tags_filter_has(t, ch[i].term);
        if (row(id, on ? IC_CHECK : ch[i].label_color ? IC_TAG : 0, ch[i].label, "", true)) {
            close_menu();
            ui_tags_filter_toggle(t, ch[i].term);
            return;
        }
    }
    sep();
    if (row("cx_qf_clear", IC_CLOSE, "Remove the filter", "", t->qf[0] != 0)) { close_menu(); ui_cmd(UC_FILTER_CLEAR, t); return; }
}

/* The column header: a tick for each column that shows. Name always shows. */
static void view_menu(Tab *t);

/* The last rows of both menus of the sidebar. */
static void side_foot(void) {
    if (row("cx_side_hide", IC_CLOSE, "Hide from sidebar", "", true)) {
        close_menu();
        ui_side_hide(C.part, C.label[0] ? C.label : NULL);
        return;
    }
    if (row("cx_side_set", IC_SETTINGS, "Sidebar settings\xE2\x80\xA6", "", true)) { close_menu(); ui_settings_open_sidebar(); }
}

/* A group of the sidebar. Tools also has the list of its rows, so a hidden tool comes back here. */
static void side_menu(void) {
    const char *name = C.label[0] ? C.label : side_part(C.part)->key;
    bool open = side_open(name), any = false;
    for (int g = 0; g < SIDE_GROUPS; g++) any |= side_on((SidePart)g) && side_open(side_part((SidePart)g)->key);
    for (int i = 0; ui_plugins_side_label(i); i++) any |= side_label_on(ui_plugins_side_label(i)) && side_open(ui_plugins_side_label(i));
    if (row("cx_side_open", 0, open ? "Collapse" : "Expand", "", true)) {
        close_menu();
        side_open_set(name, !open);
        return;
    }
    if (row("cx_side_all", 0, any ? "Collapse all" : "Expand all", "", true)) { close_menu(); ui_side_open_all(!any); return; }
    if (!C.label[0]) {
        if (row("cx_side_up", IC_CHEVRON_U, "Move up", "", side_move(C.part, -1, true))) { close_menu(); side_move(C.part, -1, false); return; }
        if (row("cx_side_down", IC_CHEVRON_D, "Move down", "", side_move(C.part, 1, true))) { close_menu(); side_move(C.part, 1, false); return; }
    }
    sep();
    if (!C.label[0] && C.part == SIDE_TOOLS) {
        for (int p = SIDE_TOOL_FIRST; p < SIDE_PARTS; p++) {
            char id[24];
            bool on = side_on((SidePart)p);
            if (!ui_side_can((SidePart)p)) continue;
            snprintf(id, sizeof id, "cx_tool_%d", p);
            if (row(id, on ? IC_CHECK : 0, side_part((SidePart)p)->name, "", true)) { close_menu(); side_set((SidePart)p, !on); return; }
        }
        sep();
    }
    side_foot();
}

static void side_row_menu(Tab *t) {
    if (C.view) {
        uint32_t seq = C.seq;
        view_menu(t);
        if (C.kind == CTX_NONE || C.seq != seq) return;
        sep();
    }
    side_foot();
}

static void columns_menu(Tab *t) {
    static const int cols[] = { COL_MODIFIED, COL_TYPE, COL_SIZE, COL_RATING, COL_DIMS, COL_TAKEN };
    static const char *names[] = { "Date modified", "Type", "Size", "Rating", "Dimensions", "Date taken" };
    for (int i = 0; i < (int)countof(cols); i++) {
        char id[24];
        snprintf(id, sizeof id, "cx_col_%d", cols[i]);
        bool on = !(app.col_hidden & (1u << cols[i]));
        if (row(id, on ? IC_CHECK : 0, names[i], "", true)) {
            close_menu();
            ui_files_column_toggle(cols[i]);
            return;
        }
    }
    if (row("cx_col_len", app.show_length ? IC_CHECK : 0, "Length", "", true)) { close_menu(); ui_cmd(UC_SHOW_LENGTH, t); return; }
}

/* A view in the sidebar or the icon rail (Home, Library, Downloads). */
static void view_menu(Tab *t) {
    int cmd = C.view;
    if (row("cx_view_open", IC_OPEN, "Open", "", true)) { close_menu(); ui_cmd(cmd, t); return; }
    if (row("cx_view_tab", IC_ADD, "Open in new tab", "", true)) { close_menu(); ui_cmd_new_tab(cmd, false); return; }
}

/* A smart folder in the sidebar: open it, or remove it. */
static void smart_menu(Tab *t) {
    const char *one[1] = { C.smart };
    if (row("cx_smart_open", IC_SEARCH, "Open", "", true)) { close_menu(); ui_cmd_run(UC_SMART_OPEN, t, one, 1, NULL, 0); return; }
    if (row("cx_smart_rm", IC_DELETE, "Remove from sidebar", "", true)) {
        close_menu();
        ui_cmd_run(UC_SMART_REMOVE, t, one, 1, NULL, 0);
        return;
    }
}

/* The end of the item menus: the rules for the items, and "Show more options". */
static void menu_tail(int n) {
    int nr = picker_active() ? 0 : ui_rules_context_count();   /* context rules that match all the items: before "Show more options" */
    if (nr > 0) {
        sep();
        bool group = nr > 5;   /* more than 5 rows go into a "Rules" list */
        if (group && row("cx_rules", rules_open ? IC_CHEVRON_U : IC_CHEVRON_D, "Rules", "", true)) rules_open = !rules_open;
        if (!group || rules_open) {
            row_indent = group ? 18 : 0;
            for (int i = 0; i < nr; i++) {
                char id[24];
                snprintf(id, sizeof id, "cx_rule_%d", i);
                if (row(id, IC_AUTOMATION, ui_rules_context_label(i), "", true)) {
                    close_menu();
                    row_indent = 0;
                    ui_rules_context_run(i);
                    return;
                }
            }
            row_indent = 0;
        }
    }
    if (!ui_cmd_here(UC_MORE)) return;
    sep();
    if (row("cx_more", IC_MORE, "Show more options", C.kind == CTX_ITEMS ? "Shift+F10" : "", n > 0)) {
        C.native = C.kind;
        close_menu();
    }
}

/* One action of a menu for the one path. */
static bool path_row(Tab *t, const char *id, uint32_t icon, const char *label, int cmd, bool enabled) {
    if (!ui_cmd_here(cmd) || !row(id, icon, label, "", enabled)) return false;
    close_menu();
    ui_cmd_on(cmd, t, (const wchar_t *const *)paths, 1);
    return true;
}

/* The rows of "Disk tools" for a drive. A build that only looks at disks (disks_release.h) has only some of them. */
static const struct { int cmd; const char *id; uint32_t icon; const char *label; } drive_tools[] = {
    { UC_DISKS_CHECK, "cx_dt_check", IC_CHECK, "Check for errors\xE2\x80\xA6" },
    { UC_DISKS_REPAIR, "cx_dt_repair", IC_CHECK, "Repair\xE2\x80\xA6" },
    { UC_DRIVE_OPTIMIZE, "cx_dt_opt", 0xE9F5u, "Optimize" },
#ifdef _WIN32
    { UC_DISKS_LETTER, "cx_dt_letter", IC_TAG, "Change letter\xE2\x80\xA6" },
#endif
    { UC_DISKS_RESIZE, "cx_dt_resize", 0xE799u, "Resize\xE2\x80\xA6" },
    { UC_DISKS_SPACE, "cx_dt_space", IC_TILES, "More space\xE2\x80\xA6" },
    { UC_DISKS_CLONE_PART, "cx_dt_clone", IC_COPY, "Clone partition\xE2\x80\xA6" },
    { UC_DISKS_IMAGE, "cx_dt_image", 0xE74Eu, "Save image\xE2\x80\xA6" },
    { UC_DISKS_SPEED, "cx_dt_speed", 0xEC4Au, "Speed test\xE2\x80\xA6" },
    { UC_DISKS_HEALTH, "cx_dt_health", 0xEB51u, "Health" },
};

/* A drive in the sidebar, on Home or in This PC: what File Explorer offers for it, and the Disks view (ui_disks.c). A drive that is
 * not ready (locked, without a file system, an empty reader) has the menu too: it needs Unlock and Format most. */
static void drive_menu(Tab *t) {
    PlatDriveType dt = plat_drive_type(paths[0]);
    bool disc = dt == PLAT_DRIVE_CDROM, net = dt == PLAT_DRIVE_REMOTE, disk = !disc && !net, ready = drive_ready;
    if (path_row(t, "cx_open", IC_OPEN, "Open", UC_OPEN, ready)) return;
    if (path_row(t, "cx_tab", IC_ADD, "Open in new tab", UC_TAB_NEW, ready)) return;
    if (path_row(t, "cx_window", IC_OPEN, "Open in new window", UC_WINDOW_NEW, ready)) return;
    int pin = pins_find(paths[0]);
    if (pin < 0) { if (path_row(t, "cx_pin", IC_PIN, "Pin to sidebar", UC_PIN_ADD, ready)) return; }
    else {
        if (path_row(t, "cx_unpin", IC_UNPIN, "Unpin from sidebar", UC_PIN_REMOVE, true)) return;
        if (C.from_pins) {
            if (path_row(t, "cx_pin_replace", IC_REFRESH, "Replace\xE2\x80\xA6", UC_PIN_REPLACE, true)) return;
            if (path_row(t, "cx_pin_up", IC_CHEVRON_U, "Move up", UC_PIN_UP, pin > 0)) return;
            if (path_row(t, "cx_pin_dn", IC_CHEVRON_D, "Move down", UC_PIN_DOWN, pin < app.pin_count - 1)) return;
        }
    }
    sep();
    if (disk) {
        if (path_row(t, "cx_disks", IC_SETTINGS, "Manage disk", UC_DISKS, true)) return;
        /* Conqueror's own sheets, or the windows of Windows in a build that only looks at disks */
        if (path_row(t, "cx_format", 0xEA99u /* Broom */, "Format\xE2\x80\xA6", ui_cmd_here(UC_DISKS_FORMAT) ? UC_DISKS_FORMAT : UC_DRIVE_FORMAT, true)) return;
        if (path_row(t, "cx_ren", IC_RENAME, "Rename\xE2\x80\xA6", ui_cmd_here(UC_DISKS_RENAME) ? UC_DISKS_RENAME : UC_PROPERTIES, ready)) return;   /* the name is a field of Properties */
#ifdef _WIN32
        const char *lock = "BitLocker\xE2\x80\xA6";
#else
        const char *lock = "Encryption\xE2\x80\xA6";
#endif
        if (path_row(t, "cx_lock", IC_LOCK, lock, ui_cmd_here(UC_DISKS_BITLOCKER) ? UC_DISKS_BITLOCKER : UC_DRIVE_BITLOCKER, true)) return;
        if (row("cx_dtools", tools_open ? IC_CHEVRON_U : IC_CHEVRON_D, "Disk tools", "", true)) tools_open = !tools_open;
        for (int i = 0; tools_open && i < (int)countof(drive_tools); i++) {
            row_indent = 18;
            bool ran = path_row(t, drive_tools[i].id, drive_tools[i].icon, drive_tools[i].label, drive_tools[i].cmd, true);
            row_indent = 0;
            if (ran) return;
        }
    }
    if (dt == PLAT_DRIVE_REMOVABLE && path_row(t, "cx_card", 0xE722u, "Copy camera card\xE2\x80\xA6", UC_DISKS_CARD, ready)) return;
    if ((dt == PLAT_DRIVE_REMOVABLE || disc) && path_row(t, "cx_eject", IC_DRIVE, "Eject", UC_DRIVE_EJECT, true)) return;
    if (net && path_row(t, "cx_netoff", IC_CLOSE, "Disconnect", UC_DRIVE_DISCONNECT, true)) return;
    sep();
    if (path_row(t, "cx_paste", IC_PASTE, "Paste", UC_PASTE, ready && !disc && clip_has_files())) return;
    if (path_row(t, "cx_path", IC_LINK, "Copy as path", UC_COPY_PATH, true)) return;
    if (path_row(t, "cx_lnk", IC_LINK, "Create " W_SHORTCUT, UC_SHORTCUT_CREATE, true)) return;
    if (path_row(t, "cx_term", IC_CMD, "Open in Terminal", UC_TERMINAL, ready)) return;
    if (!disc && path_row(t, "cx_clean", 0xEA99u /* Broom */, "Find space to clean here", UC_CLEAN, ready)) return;
    if (path_row(t, "cx_storage", IC_DRIVE, "Storage graph", UC_STORAGE_OF, ready)) return;
    if (disk && path_row(t, "cx_versions", IC_HISTORY, "Previous versions", UC_VERSIONS, ready)) return;
    if (path_row(t, "cx_icon", IC_COLOR, "Change icon\xE2\x80\xA6", UC_FOLDER_ICON, true)) return;
    if (path_row(t, "cx_prop", IC_INFO, "Properties", UC_PROPERTIES, true)) return;
    menu_tail(1);
}

static void items_menu(Tab *t) {
    if (C.kind == CTX_PATH && C.tree) {
        const wchar_t *one[] = { C.path };
        int action = 0;
        if (row("tree_open", IC_OPEN, "Open", "", true)) action = UC_OPEN;
        if (!C.path_dir && row("tree_quick", IC_EYE, "Quick look", "Space", true)) action = UC_QUICK;
        if (!C.path_dir && row("tree_with", IC_OPEN, "Open with\xE2\x80\xA6", "", true)) action = UC_OPEN_WITH;
        if (media && row("tree_always", IC_OPEN, "Always open with\xE2\x80\xA6", "", true)) action = UC_OPEN_ALWAYS;
        if (C.path_dir && row("tree_tab", IC_ADD, "Open in new tab", "", true)) action = UC_TAB_NEW;
        if (row("tree_reveal", IC_FOLDER, "Show in folder", "Ctrl+Enter", true)) action = UC_MAP_REVEAL;
        sep();
        if (row("tree_cut", IC_CUT, "Cut", "Ctrl+X", true)) action = UC_CUT;
        if (row("tree_copy", IC_COPY, "Copy", "Ctrl+C", true)) action = UC_COPY;
        if (C.path_dir && row("tree_paste", IC_PASTE, "Paste into folder", "Ctrl+V", clip_has_files())) action = UC_PASTE;
        if (row("tree_path", IC_LINK, "Copy as path", "Ctrl+Shift+C", true)) action = UC_COPY_PATH;
        if (row("tree_move", IC_CUT, "Move to folder\xE2\x80\xA6", "", true)) action = UC_MOVE_TO;
        if (row("tree_copyto", IC_COPY, "Copy to folder\xE2\x80\xA6", "", true)) action = UC_COPY_TO;
        sep();
        if (row("tree_code", IC_OPEN, "Open with Code", "", true)) action = UC_CODE;
        if (!C.path_dir && row("tree_coder", IC_DOC, "Open in editor", "", true)) action = UC_CODER;
        if (!C.path_dir && shell_can_share() && row("tree_share", IC_SHARE, "Share", "", true)) action = UC_SHARE;
        if (C.path_dir && row("tree_term", IC_CMD, "Open in Terminal", "", true)) action = UC_TERMINAL;
        sep();
        if (label_row(t, 1)) return;
        if (row("tree_tags", IC_TAG, "Tags\xE2\x80\xA6", "", true)) { close_menu(); ui_tags_prompt(":tag "); return; }
        sep();
        if (row("tree_rename", IC_RENAME, "Rename", "F2", true)) action = UC_RENAME;
        if (row("tree_delete", IC_DELETE, "Delete", "Del", true)) action = UC_DELETE;
        if (row("tree_delperm", IC_DELETE, "Delete permanently", "Shift+Del", true)) action = UC_DELETE_PERMANENT;
        if (!C.path_dir && row("tree_hash", IC_LOCK, "Hashes", "", true)) action = UC_HASH;
        if (!C.path_dir && row("tree_inuse", IC_LOCK, "Show what uses it", "", true)) action = UC_IN_USE;
        if (ui_cmd_here(UC_VERSIONS) && row("tree_versions", IC_HISTORY, "Previous versions", "", true)) action = UC_VERSIONS;
        if (row("tree_props", IC_INFO, "Properties", "Alt+Enter", true)) action = UC_PROPERTIES;
        if (ui_cmd_here(UC_MORE) && row("tree_more", IC_MORE, "Show more options", "", true)) { C.native = CTX_PATH; close_menu(); }
        if (action) { close_menu(); ui_cmd_on(action, t, one, 1); }
        return;
    }
    if (t && t->arc && C.kind == CTX_ITEMS) { archive_menu(t); return; }
    if (C.kind == CTX_PATH && C.path_dir && !C.from_repos && path_count == 1 && shell_is_drive(paths[0])) { drive_menu(t); return; }
    int n = path_count;
    const FsEntry *e = first_selected(t);
    bool dir_view = t && t->kind == LOC_DIR;
    bool one_dir = C.kind == CTX_PATH ? (C.path_dir) : (n == 1 && any_dir);
    bool one_file = n == 1 && any_file;
    if (row("cx_open", IC_OPEN, n > 1 ? "Open all" : "Open", "Enter", n > 0)) {
        close_menu();
        if (C.kind == CTX_PATH) ui_cmd_on(UC_OPEN, t, (const wchar_t *const *)paths, 1);
        else ui_cmd(UC_OPEN, t);
        return;
    }
    if (one_dir && row("cx_tab", IC_ADD, "Open in new tab", "", true)) {
        close_menu();
        ui_cmd_on(UC_TAB_NEW, t, (const wchar_t *const *)paths, 1);
        return;
    }
    if (one_dir && row("cx_window", IC_OPEN, "Open in new window", "", true)) {
        close_menu();
        ui_cmd_on(UC_WINDOW_NEW, t, (const wchar_t *const *)paths, 1);
        return;
    }
    if (one_dir && n == 1) {
        int pin = pins_find(paths[0]);
        if (pin < 0) {
            if (row("cx_pin", IC_PIN, "Pin to sidebar", "", true)) { close_menu(); ui_cmd_on(UC_PIN_ADD, t, (const wchar_t *const *)paths, 1); return; }
        } else {
            if (row("cx_unpin", IC_UNPIN, "Unpin from sidebar", "", true)) { close_menu(); ui_cmd_on(UC_PIN_REMOVE, t, (const wchar_t *const *)paths, 1); return; }
            if (C.from_pins) {
                if (row("cx_pin_replace", IC_REFRESH, "Replace\xE2\x80\xA6", "", true)) {
                    close_menu();
                    ui_cmd_on(UC_PIN_REPLACE, t, (const wchar_t *const *)paths, 1);
                    return;
                }
                if (row("cx_pin_up", IC_CHEVRON_U, "Move up", "", pin > 0)) { close_menu(); ui_cmd_on(UC_PIN_UP, t, (const wchar_t *const *)paths, 1); return; }
                if (row("cx_pin_dn", IC_CHEVRON_D, "Move down", "", pin < app.pin_count - 1)) {
                    close_menu();
                    ui_cmd_on(UC_PIN_DOWN, t, (const wchar_t *const *)paths, 1);
                    return;
                }
            }
        }
    }
    if (n > 0 && any_dir && !any_file && row("cx_icon", IC_COLOR, "Change icon\xE2\x80\xA6", "", true)) {
        close_menu();
        ui_cmd_on(UC_FOLDER_ICON, t, (const wchar_t *const *)paths, n);
        return;
    }
    if (songs && songs == n) {   /* cover art for songs (covers.h): only when all the items are songs */
        if (row("cx_cover", IC_PICTURES, own_covers ? "Change cover art\xE2\x80\xA6" : "Add cover art\xE2\x80\xA6", "", true)) {
            close_menu();
            ui_cmd_on(UC_COVER_ADD, t, (const wchar_t *const *)paths, n);
            return;
        }
        if (own_covers && row("cx_cover_rm", IC_DELETE, "Remove cover art", "", true)) {
            close_menu();
            ui_cmd_on(UC_COVER_REMOVE, t, (const wchar_t *const *)paths, n);
            return;
        }
    }
    if (C.kind == CTX_ITEMS && t && n == 1 && tab_searching(t) && e &&
        row("cx_loc", IC_FOLDER, "Open file location", "Ctrl+Enter", true)) {
        close_menu();
        ui_cmd(UC_LOCATE, t);
        return;
    }
    if (C.kind == CTX_PATH && !C.path_dir && row("cx_loc2", IC_FOLDER, "Open file location", "", true)) {
        close_menu();
        ui_cmd_on(UC_LOCATE, t, (const wchar_t *const *)paths, 1);
        return;
    }
    if (one_file && row("cx_with", IC_OPEN, "Open with\xE2\x80\xA6", "", true)) {
        close_menu();
        ui_cmd_on(UC_OPEN_WITH, t, (const wchar_t *const *)paths, 1);
        return;
    }
    if (one_file && media && row("cx_always", IC_OPEN, "Always open with\xE2\x80\xA6", "", true)) {
        close_menu();
        ui_cmd_on(UC_OPEN_ALWAYS, t, (const wchar_t *const *)paths, 1);
        return;
    }
    if (C.kind == CTX_ITEMS && dir_view) {
        sep();
        bool can_copy = ui_xfer_can_copy(t);
        if (row("cx_cut", IC_CUT, "Cut", "Ctrl+X", can_copy)) { close_menu(); ui_cmd(UC_CUT, t); return; }
        if (row("cx_copy", IC_COPY, "Copy", "Ctrl+C", can_copy)) { close_menu(); ui_cmd(UC_COPY, t); return; }
        if (row("cx_ren", IC_RENAME, "Rename", "F2", ui_ops_can_rename(t))) { close_menu(); ui_cmd(UC_RENAME, t); return; }
        if (row("cx_del", IC_DELETE, "Delete", "Del", ui_ops_can_delete(t))) { close_menu(); ui_cmd(UC_DELETE, t); return; }
    }
    sep();
    if (C.kind == CTX_PATH && C.from_repos) {
        const wchar_t *const *one = (const wchar_t *const *)paths;
        if (git_available() && row("cx_repo_tl", IC_HISTORY, "Git timeline", "", true)) {
            close_menu();
            const char *open[1] = { "open" };
            if (ui_cmd_on(UC_OPEN, t, one, 1)) ui_cmd_run(UC_TIMELINE, t, open, 1, NULL, 0);
            return;
        }
        if (row("cx_repo_code", IC_OPEN, "Open with Code", "", true)) { close_menu(); ui_cmd_on(UC_CODE, t, one, 1); return; }
        if (row("cx_repo_find", IC_SEARCH, "Find in folder", "", true)) { close_menu(); ui_cmd_on(UC_CODER_FOLDER, t, one, 1); return; }
        if (row("cx_repo_rm", IC_CLOSE, "Remove from this list", "", true)) { close_menu(); ui_cmd_on(UC_REPOS_REMOVE, t, one, 1); return; }
    }
    if (C.kind == CTX_ITEMS && t && n > 0 && n == t->sel.count) {
        if (row("cx_code", IC_OPEN, "Open with Code", "", true)) {
            close_menu();
            ui_cmd_on(UC_CODE, t, (const wchar_t *const *)paths, n);
            return;
        }
        if (any_file && !any_dir && row("cx_coder", IC_DOC, "Open in editor", "", true)) {
            close_menu();
            ui_cmd_on(UC_CODER, t, (const wchar_t *const *)paths, n);
            return;
        }
        if (row("cx_group", IC_FOLDER, "Add to new folder\xE2\x80\xA6", "", true)) {
            close_menu();
            ui_cmd_on(UC_GROUP, t, (const wchar_t *const *)paths, n);
            return;
        }
        if (row("cx_move_to", IC_CUT, "Move to folder\xE2\x80\xA6", "", true)) {
            close_menu();
            ui_cmd_on(UC_MOVE_TO, t, (const wchar_t *const *)paths, n);
            return;
        }
        if (row("cx_copy_to", IC_COPY, "Copy to folder\xE2\x80\xA6", "", true)) {
            close_menu();
            ui_cmd_on(UC_COPY_TO, t, (const wchar_t *const *)paths, n);
            return;
        }
    }
    if (C.kind == CTX_ITEMS && dir_view && !any_dir && n > 0) {
        int arc_n = 0;
        bool all_zip = true, one_split = n == 1 && arc_is_split_first(paths[0]);
        for (int i = 0; i < n; i++) {
            if (arc_is_archive_ext(paths[i])) arc_n++;
            if (!arc_is_zip_ext(paths[i])) all_zip = false;
        }
        if (arc_n == n) {
            sep();
            if (n == 1) {
                wchar_t stem_w[NAME_MAX_U8];
                char stem_u8[NAME_MAX_U8], to_lbl[NAME_MAX_U8 + 32];
                arc_stem_of(path_leaf(paths[0]), stem_w, countof(stem_w));
                u8_from_w(stem_u8, sizeof stem_u8, stem_w[0] ? stem_w : L"Extracted", -1);
                snprintf(to_lbl, sizeof to_lbl, "Extract to \"%s\\\"", stem_u8);
                if (row("cx_arc_ex_dlg", IC_DOWNLOAD, "Extract files\xE2\x80\xA6", "", true)) {
                    close_menu();
                    ui_arc_extract_paths_dialog((const wchar_t *const *)paths, n);
                    return;
                }
                if (row("cx_arc_ex_here", IC_DOWNLOAD, "Extract here", "", true)) {
                    close_menu();
                    ui_arc_extract_paths_here((const wchar_t *const *)paths, n);
                    return;
                }
                if (row("cx_arc_ex_to", IC_FOLDER, to_lbl, "", true)) {
                    close_menu();
                    ui_arc_extract_paths_to((const wchar_t *const *)paths, n);
                    return;
                }
                if (row("cx_arc_test_p", IC_CHECK, "Test archive", "", true)) {
                    close_menu();
                    ui_arc_test_paths((const wchar_t *const *)paths, n);
                    return;
                }
                if (row("cx_arc_info_p", IC_INFO, "Archive info\xE2\x80\xA6", "", true)) {
                    close_menu();
                    ui_arc_info_open(paths[0]);
                    return;
                }
                if (row("cx_arc_conv_p", IC_ZIP, "Convert archive\xE2\x80\xA6", "", true)) {
                    close_menu();
                    ui_arc_convert_open(paths[0]);
                    return;
                }
                if (all_zip && row("cx_arc_cmt_p", IC_DOC, "Add / edit comment\xE2\x80\xA6", "", true)) {
                    close_menu();
                    ui_arc_comment_open(paths[0]);
                    return;
                }
                if (all_zip && row("cx_arc_rep_p", IC_WARN, "Repair ZIP archive\xE2\x80\xA6", "", true)) {
                    close_menu();
                    ui_arc_repair_open(paths[0]);
                    return;
                }
                if (one_split && row("cx_arc_comb_p", IC_ZIP, "Combine files\xE2\x80\xA6", "", true)) {
                    close_menu();
                    ui_arc_combine_open(paths[0]);
                    return;
                }
            } else {
                if (row("cx_arc_ex_each", IC_FOLDER, "Extract each to separate folder", "", true)) {
                    close_menu();
                    ui_arc_extract_paths_to((const wchar_t *const *)paths, n);
                    return;
                }
                if (row("cx_arc_ex_here", IC_DOWNLOAD, "Extract all here", "", true)) {
                    close_menu();
                    ui_arc_extract_paths_here((const wchar_t *const *)paths, n);
                    return;
                }
                if (row("cx_arc_test_p", IC_CHECK, "Test all archives", "", true)) {
                    close_menu();
                    ui_arc_test_paths((const wchar_t *const *)paths, n);
                    return;
                }
            }
        } else if (one_split) {
            sep();
            if (row("cx_arc_comb_p", IC_ZIP, "Combine files\xE2\x80\xA6", "", true)) {
                close_menu();
                ui_arc_combine_open(paths[0]);
                return;
            }
        }
    }
    if (C.kind == CTX_ITEMS && dir_view && ui_arc_can_compress(t)) {
        if (row("cx_qzip", IC_ZIP, "Quick ZIP", "", true)) { close_menu(); ui_cmd(UC_ARC_ZIP, t); return; }
        if (row("cx_q7z", IC_ZIP, "Quick 7z", "", true)) { close_menu(); ui_cmd(UC_ARC_7Z, t); return; }
        if (row("cx_compress", IC_ZIP, "Compress\xE2\x80\xA6", "", true)) { close_menu(); ui_cmd(UC_ARC_COMPRESS, t); return; }
        if (n == 1 && !any_dir && row("cx_arc_split", IC_ZIP, "Split file\xE2\x80\xA6", "", true)) {
            close_menu();
            ui_arc_split_open(paths[0]);
            return;
        }
    }
    if (C.kind == CTX_ITEMS && dir_view && shell_can_share() && row("cx_share", IC_SHARE, "Share", "", ui_ops_can_share(t))) {
        close_menu();
        ui_cmd(UC_SHARE, t);
        return;
    }
    if (C.kind == CTX_ITEMS && t) {
        WatchSel ws = ui_ops_watch_sel(t);
        const FsEntry *pv = ws.videos == 1 ? ui_ops_play_target(t) : NULL;
        if (pv && ui_ops_can_resume(t, pv)) {
            if (row("cx_resume", IC_PLAY, "Resume", "", true)) { close_menu(); ui_cmd(UC_PLAY, t); return; }
            if (row("cx_over", IC_START_OVER, "Start over", "", true)) { close_menu(); ui_cmd(UC_PLAY_OVER, t); return; }
        } else if (pv && row("cx_play", IC_PLAY, "Play", "", true)) {
            close_menu();
            ui_cmd(UC_PLAY, t);
            return;
        }
        PlayerKind other = pv ? ui_ops_other_player() : PLAYER_PREFERRED;
        if (other != PLAYER_PREFERRED &&
            row("cx_other", IC_PLAY, other == PLAYER_VLC ? "Play in VLC" : "Play in mpv", "", true)) {
            close_menu();
            const char *player[1] = { other == PLAYER_VLC ? "vlc" : "mpv" };
            ui_cmd_run(UC_PLAY, t, player, 1, NULL, 0);
            return;
        }
        if (pv && !t->arc && row("cx_edit", IC_VIDEO, "Edit video", "", true)) {   /* the video editor (ui_vedit.c) */
            close_menu();
            wchar_t video[ADDR_MAX];
            tab_entry_path(t, pv, video, ADDR_MAX);
            const wchar_t *one[1] = { video };
            ui_cmd_on(UC_EDIT, t, one, 1);
            return;
        }
        if (ws.videos && ws.watched < ws.videos && row("cx_watched", IC_CHECK, "Mark watched", "", true)) {
            close_menu();
            ui_cmd(UC_WATCHED, t);
            return;
        }
        if (ws.with_progress && row("cx_unwatch", IC_HISTORY, "Clear progress", "", true)) {
            close_menu();
            ui_cmd(UC_UNWATCH, t);
            return;
        }
    }
    if (C.kind == CTX_ITEMS && t && !t->arc && !t->remote && n > 0) {   /* tags and labels (ui_tags.c) */
        if (label_row(t, n)) return;
        if (star_row(t, n)) return;
        if (row("cx_tags", IC_TAG, "Tags\xE2\x80\xA6", "", true)) { close_menu(); ui_tags_prompt(":tag "); return; }
    }
    /* seeds (ui_seeds.c) */
    if (n > 0 && ((C.kind == CTX_ITEMS && ui_seeds_can(t)) || (C.kind == CTX_PATH && one_dir && !rpath_is_remote(paths[0]) && ui_seeds_available())) &&
        row("cx_shrink", IC_SEED, "Shrink to seed\xE2\x80\xA6", "", true)) {
        close_menu();
        ui_cmd_on(UC_SHRINK, t, (const wchar_t *const *)paths, n);
        return;
    }
    if (n > 0 && ui_seeds_has((const wchar_t *const *)paths, n)) {
        if (row("cx_seed_back", IC_UNDO, "Bring back", "", true)) { close_menu(); ui_cmd_on(UC_SEEDS_BACK, t, (const wchar_t *const *)paths, n); return; }
        if (ui_seeds_links((const wchar_t *const *)paths, n) && row("cx_seed_pack", IC_SEED, "Save seed packet", "", true)) { close_menu(); ui_cmd_on(UC_SEEDS_PACK, t, (const wchar_t *const *)paths, n); return; }
    }
    if (row("cx_path", IC_LINK, n > 1 ? "Copy as paths" : "Copy as path", C.kind == CTX_ITEMS ? "Ctrl+Shift+C" : "", n > 0)) {
        close_menu();
        ui_cmd_on(UC_COPY_PATH, t, (const wchar_t *const *)paths, n);
        return;
    }
    /* copies with a check, and hash files (ui_copies.c) */
    if (n > 0 && (!t || (!t->arc && !t->remote)) && !rpath_is_remote(paths[0])) {
        if (C.kind == CTX_ITEMS && row("cx_copy_check", IC_COPY, "Copy with a check\xE2\x80\xA6", "", true)) { close_menu(); ui_cmd_on(UC_DISKS_COPY, t, (const wchar_t *const *)paths, n); return; }
        if (n == 1 && !one_dir && ui_is_image(paths[0]) && ui_cmd_here(UC_DISKS_IMAGE_OPEN) && row("cx_image", 0xE7B8u, "Open image", "", true)) { close_menu(); ui_cmd_on(UC_DISKS_IMAGE_OPEN, t, (const wchar_t *const *)paths, 1); return; }
        if (n == 1 && !one_dir && ui_is_media(paths[0]) && ui_cmd_here(UC_DISKS_STICK) && row("cx_stick", 0xE88Eu, "Make a start stick\xE2\x80\xA6", "", true)) { close_menu(); ui_cmd_on(UC_DISKS_STICK, t, (const wchar_t *const *)paths, 1); return; }
        if (n == 1 && !one_dir && copy_is_hash_file(paths[0]) && row("cx_hash_check", IC_CHECK, "Check the files", "", true)) { close_menu(); ui_cmd_on(UC_DISKS_VERIFY, t, (const wchar_t *const *)paths, 1); return; }
    }
    if (n > 0 && (!t || (!t->arc && !t->remote)) && !rpath_is_remote(paths[0]) &&
        row("cx_lnk", IC_LINK, n > 1 ? "Create " W_SHORTCUT "s" : "Create " W_SHORTCUT, "", true)) {
        close_menu();
        ui_cmd_on(UC_SHORTCUT_CREATE, t, (const wchar_t *const *)paths, n);
        return;
    }
    if (one_dir && row("cx_term", IC_CMD, "Open in Terminal", "", true)) { close_menu(); ui_cmd_on(UC_TERMINAL, t, (const wchar_t *const *)paths, 1); return; }
    /* the Clean screen for one folder on disk (ui_clean.c) */
    if (one_dir && n == 1 && (C.kind == CTX_PATH || !t || (!t->arc && !t->remote)) && !rpath_is_remote(paths[0]) &&
        row("cx_clean", 0xEA99 /* Broom */, "Find space to clean here", "", true)) {
        close_menu();
        ui_cmd_on(UC_CLEAN, t, (const wchar_t *const *)paths, 1);
        return;
    }
    if (one_dir && n == 1 && (C.kind == CTX_PATH || !t || (!t->arc && !t->remote)) && !rpath_is_remote(paths[0]) && row("cx_storage", IC_DRIVE, "Storage graph", "", true)) {
        close_menu();
        ui_cmd_on(UC_STORAGE_OF, t, (const wchar_t *const *)paths, 1);
        return;
    }
    const char *size_action = C.kind == CTX_ITEMS ? ui_sizes_action(t) : NULL;   /* folder sizes */
    if (size_action && row("cx_size", IC_REFRESH, size_action, "", true)) { close_menu(); ui_cmd(UC_SIZE_CALC, t); return; }
    if (row("cx_prop", IC_INFO, "Properties", C.kind == CTX_ITEMS ? "Alt+Enter" : "", n > 0)) {
        close_menu();
        ui_cmd_on(UC_PROPERTIES, t, (const wchar_t *const *)paths, n);
        return;
    }
    /* the hashes of one file on disk (ui_hashes.c) */
    if (C.kind == CTX_ITEMS && n == 1 && any_file && !any_dir && t && !t->arc && !t->remote &&
        row("cx_hash", IC_LOCK, "Hashes", "", true)) {
        close_menu();
        ui_cmd_on(UC_HASH, t, (const wchar_t *const *)paths, 1);
        return;
    }
    /* safety and recovery (ui_safety.c): the programs that use a file, earlier versions, cloud files */
    if (C.kind == CTX_ITEMS && n >= 1 && t && !t->arc && !t->remote) {
        if (n == 1 && any_file && !any_dir && row("cx_inuse", IC_LOCK, "Show what uses it", "", true)) {
            close_menu();
            ui_cmd_on(UC_IN_USE, t, (const wchar_t *const *)paths, 1);
            return;
        }
        if (n == 1 && ui_cmd_here(UC_VERSIONS) && row("cx_versions", IC_HISTORY, "Previous versions", "", true)) {
            close_menu();
            ui_cmd_on(UC_VERSIONS, t, (const wchar_t *const *)paths, 1);
            return;
        }
        if (ui_safety_cloud_here(t)) {
            if (row("cx_keep", IC_PIN, "Always keep on this device", "", true)) {
                close_menu();
                ui_cmd_on(UC_KEEP, t, (const wchar_t *const *)paths, n);
                return;
            }
            if (row("cx_free", IC_UNPIN, "Free up space", "", true)) {
                close_menu();
                ui_cmd_on(UC_FREE, t, (const wchar_t *const *)paths, n);
                return;
            }
        }
    }
    menu_tail(n);
}

static void space_menu(Tab *t) {
    if (t->arc) { archive_menu(t); return; }
    static const char *views[] = { "Details", "List", "Content", "Thumbnails", "Tree" };
    static const int modes[] = { UC_VIEW_DETAILS, UC_VIEW_LIST, UC_VIEW_CONTENT, UC_VIEW_TILES, UC_VIEW_TREE };
    static const char *sorts[5] = { "Name", "Date", "Type", "Size", "Rating" };
    int v = chips("cx_view", "View", views, (int)countof(views) - picker_active(), t->mode == VIEW_DETAILS ? 0 : t->mode == VIEW_LIST ? 1
                                                                 : t->mode == VIEW_CONTENT ? 2 : t->mode == VIEW_TREE ? 4 : 3);
    if (v == 4) { close_menu(); ui_cmd(UC_VIEW_TREE, t); return; }
    if (v >= 0) ui_cmd(modes[v], t);
    int cur = t->sort <= FS_SORT_SIZE ? (int)t->sort : t->sort == FS_SORT_RATING ? 4 : -1;
    bool rated = !(app.col_hidden & (1u << COL_RATING)) || cur == 4;   /* only for a user of ratings */
    int s = chips("cx_sort", "Sort", sorts, rated ? 5 : 4, cur);
    if (s >= 0) tab_set_sort(t, s == 4 ? FS_SORT_RATING : (FsSort)s, s == cur ? !t->desc : (s == 4 || s == FS_SORT_DATE || s == FS_SORT_SIZE));
    static const char *groups[5] = { "None", "Name", "Type", "Date", "Size" };
    int g = chips("cx_group", "Group", groups, 5, (int)t->group);
    if (g >= 0) ui_cmd(UC_GROUP_NONE + g, t);
    sep();
    if (row("cx_new", IC_ADD, "New folder", "Ctrl+Shift+N", ui_ops_can_new(t))) { close_menu(); ui_cmd(UC_NEW_FOLDER, t); return; }
    if (row("cx_new_txt", IC_DOC, "New text document", "", ui_ops_can_new(t))) { close_menu(); ui_ops_new_text_file(t); return; }
    if (row("cx_paste", IC_PASTE, "Paste", "Ctrl+V", ui_xfer_can_paste(t))) { close_menu(); ui_cmd(UC_PASTE, t); return; }
    if (!t->remote && clip_has_files() && row("cx_paste_lnk", IC_LINK, "Paste " W_SHORTCUT, "", t->path != NULL)) {
        close_menu();
        ui_cmd(UC_SHORTCUT_PASTE, t);
        return;
    }
    if (row("cx_undo", IC_BACK, "Undo", "Ctrl+Z", ui_undo_available())) { close_menu(); ui_cmd(UC_UNDO, t); return; }
    if (row("cx_all", IC_CHECK, "Select all", "Ctrl+A", tab_count(t) > 0)) { close_menu(); ui_cmd(UC_SELECT_ALL, t); return; }
    if (row("cx_refresh", IC_REFRESH, "Refresh", "F5", true)) { close_menu(); ui_cmd(UC_REFRESH, t); return; }
    sep();
    if (row("cx_term", IC_CMD, "Open in Terminal", "", t->path != NULL)) { close_menu(); ui_cmd(UC_TERMINAL, t); return; }
    if (!t->remote && row("cx_clean_here", 0xEA99 /* Broom */, "Find space to clean here", "", t->path != NULL)) {
        const wchar_t *one[] = { t->path };   /* the Clean screen for this folder (ui_clean.c) */
        close_menu();
        ui_cmd_on(UC_CLEAN, t, one, 1);
        return;
    }
    if (!t->remote && !t->arc && row("cx_storage_here", IC_DRIVE, "Storage graph", "", t->path != NULL)) {
        const wchar_t *one[] = { t->path };
        close_menu();
        ui_cmd_on(UC_STORAGE_OF, t, one, 1);
        return;
    }
    if (row("cx_code_here", IC_OPEN, "Open with Code", "", t->path != NULL)) {
        const wchar_t *one[] = { t->path };
        close_menu();
        ui_cmd_on(UC_CODE, t, one, 1);
        return;
    }
    if (row("cx_cpath", IC_LINK, "Copy folder path", "", t->path != NULL)) {
        close_menu();
        ui_cmd(UC_COPY_FOLDER_PATH, t);
        return;
    }
    if (t->path) {
        bool indexed = search_root_contains(t->path);
        if (row("cx_global", IC_SEARCH, indexed ? "Remove from global search" : "Include in global search", "", true)) {
            close_menu();
            ui_cmd(indexed ? UC_SEARCH_EXCLUDE : UC_SEARCH_INCLUDE, t);
            return;
        }
        int pin = pins_find(t->path);
        if (pin < 0 ? row("cx_pin", IC_PIN, "Pin to sidebar", "", true)
                    : row("cx_unpin", IC_UNPIN, "Unpin from sidebar", "", true)) {
            close_menu();
            ui_cmd(pin < 0 ? UC_PIN_ADD : UC_PIN_REMOVE, t);
            return;
        }
    }
    if (t->path && row("cx_icon_here", IC_COLOR, "Change icon\xE2\x80\xA6", "", true)) {
        const wchar_t *one[] = { t->path };
        close_menu();
        ui_cmd_on(UC_FOLDER_ICON, t, one, 1);
        return;
    }
    if (t->filter[0] && !t->content && !t->remote &&
        row("cx_smart", IC_SEARCH, "Save search as smart folder\xE2\x80\xA6", "", true)) {
        close_menu();
        ui_tags_prompt(":smart save ");
        return;
    }
    if (row("cx_filter", IC_FILTER, "Filter this folder", "Ctrl+I", tab_lists(t))) { close_menu(); ui_cmd(UC_FILTER, t); return; }
    if (row("cx_prop", IC_INFO, "Properties", "", t->path != NULL)) { close_menu(); ui_cmd(UC_FOLDER_PROPERTIES, t); return; }
    if (!ui_cmd_here(UC_MORE)) return;
    sep();
    if (row("cx_more", IC_MORE, "Show more options", "", t->path != NULL)) {
        C.native = CTX_SPACE;
        close_menu();
    }
}

void ui_ctx_overlay(void) {
    ui_cmd_frame();
    C.frame++;
    static BareVec2 last;
    BareVec2 m = bare_mouse();
    mouse_moved = m.x != last.x || m.y != last.y;
    last = m;
    static BareId held;     /* what had Bare's focus when the menu opened, for example the name in a Save dialog */
    static bool held_read;
    if (C.native) { held_read = false; run_native(); return; }
    if (!C.kind) { held_read = false; free_paths(); return; }
    /* Bare uses Esc to remove its focus: the menu takes the focus, so that the first Esc closes it. */
    if (!held_read) { held_read = true; held = bare_focused(); if (held) bare_focus(0); }
    Tab *t = tab_now();
    if (!t) { close_menu(); return; }
    if (C.kind == CTX_SPACE && t->kind != LOC_DIR) { close_menu(); return; }
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { close_menu(); if (held) bare_focus(held); return; }
    if (C.kind == CTX_ITEMS && path_count == 0) { close_menu(); return; }

    /* keyboard: Up and Down move the highlight */
    if (C.rows > 0) {
        if (bare_key_pressed(BARE_KEY_DOWN)) { C.hot = C.hot < 0 ? 0 : (C.hot + 1) % C.rows; C.keyed = true; }
        if (bare_key_pressed(BARE_KEY_UP)) { C.hot = C.hot <= 0 ? C.rows - 1 : C.hot - 1; C.keyed = true; }
    }

    /* a click anywhere else only closes it, as the system's menus do */
    if (C.frame != C.opened_frame + 1) {
        BareState catcher = bare_box(.id = BARE_ID("ctx_catcher"), .position = BARE_ABSOLUTE, .width = BARE_GROW,
                                     .height = BARE_GROW);
        if (catcher.clicked || catcher.right_clicked) { close_menu(); return; }
    }

    float min_w = C.kind == CTX_SPACE ? 354.0f : C.kind == CTX_COLUMN || C.kind == CTX_SMART || C.kind == CTX_COLUMNS || C.kind == CTX_SIDE || C.kind == CTX_SIDE_ROW ? 230.0f : 272.0f, w = min_w;
    if (C.box.w > w && C.frame != C.opened_frame) w = C.box.w;   /* wider when a label needs it (see ui_panels.c) */
    float x = C.at.x + 2, y = C.at.y + 2;
    if (C.box.h > 0 && y + C.box.h > app.win.y - 8) y = C.at.y - C.box.h - 2;
    if (y < 8) y = 8;
    if (x + w > app.win.x - 8) x = C.at.x - w - 2;
    if (x < 8) x = 8;
    bool shown = C.frame != C.opened_frame;
    row_index = 0;
    bare_column(.id = BARE_IDI("ctx_menu", C.seq), .position = BARE_ABSOLUTE, .x = x, .y = y, .min_width = min_w,
                .max_width = app.win.x - 16, .padding = 6, .max_height = app.win.y - 16, .scroll = BARE_SCROLL_Y,   /* a low window */
                .a11y = { .role = BARE_ROLE_MENU, .label = "Actions" },
                .gap = 1, .radius = 14, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,
                .shadow = L.float_shadow, .opacity = shown ? 1.0f : BARE_ZERO, .scale = shown ? 1.0f : 0.94f,
                /* it grows out of the pointer: above it when the menu opened upwards */
                .pivot = { ui_pivot(C.at.x, x, w), y < C.at.y ? 1.0f : BARE_ZERO },
                .offset = { 0, shown ? 0.0f : y < C.at.y ? 6.0f : -6.0f }, .animate = L.ui) {
        C.box = bare_this().rect;
        menu_scroll = bare_this().scroll.y;
        if (C.kind == CTX_SPACE) space_menu(t);
        else if (C.kind == CTX_COLUMN) column_menu(t);
        else if (C.kind == CTX_COLUMNS) columns_menu(t);
        else if (C.kind == CTX_SMART) smart_menu(t);
        else if (C.kind == CTX_VIEW) view_menu(t);
        else if (C.kind == CTX_SIDE) side_menu();
        else if (C.kind == CTX_SIDE_ROW) side_row_menu(t);
        else items_menu(t);
    }
    C.rows = row_index;
}
