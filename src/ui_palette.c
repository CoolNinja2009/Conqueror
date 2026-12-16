/* ui_palette.c: the command palette (Ctrl+K).
 *
 * One field for everything you'd otherwise hunt for: commands (with their shortcuts, so the palette also
 * teaches them), your places and drives, the open tabs, a path typed in full, and as the last resort a
 * search of every folder and drive for the text. Matching ranks a name that starts with what you typed
 * above one where it starts a word, above one that merely contains it, above the letters in order.
 *
 * Keys: Up/Down, Enter, Esc. A click outside closes it. */
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum Group { G_GO = 0, G_PLACE, G_DRIVE, G_TAB, G_CMD, G_SEARCH } Group;
static const char *group_names[] = { "Go to", "Place", "Drive", "Tab", "Command", "Search" };

typedef struct Cand {
    Group group;
    uint32_t icon;
    char label[300];
    const char *keys;
    int action;                     /* commands: what to do; places, drives, tabs: an index */
    int score;
    BareImage image;
} Cand;

enum {
    A_NEW_TAB = 1, A_CLOSE_TAB, A_REOPEN, A_NEW_FOLDER, A_PASTE, A_UNDO, A_SELECT_ALL, A_PREVIEW, A_SIDEBAR,
    A_HIDDEN, A_DETAILS, A_TILES, A_SORT_NAME, A_SORT_DATE, A_SORT_TYPE, A_SORT_SIZE, A_LIQUID, A_NORMAL,
    A_DARK, A_LIGHT, A_FOLLOW, A_CLEAR, A_FROST, A_TERMINAL, A_COPY_PATH, A_PROPS, A_HOME, A_THISPC, A_UP,
    A_BACK, A_FORWARD, A_REFRESH, A_ADDRESS, A_FIND, A_EVERYWHERE, A_CONTENTS, A_RESTORE, A_SAVE_FOLDER,
    A_SAVE_SUBTREE, A_SAVE_ALL, A_INHERIT, A_CLEAR_HISTORY, A_SPLIT, A_OTHER_PANE, A_COPY_PANE, A_MOVE_PANE, A_SHARE,
    A_MARK_WATCHED, A_CLEAR_PROGRESS, A_PLAY, A_START_OVER, A_USE_MPV, A_USE_VLC, A_LOCATE_MPV, A_CONTINUE_WATCHING, A_SORT_WATCHED,
    A_GROUP, A_LIST, A_LENGTH, A_SIZE_CALC, A_SIZE_RECALC, A_SIZE_AUTO, A_SIZE_DEC, A_SIZE_BIN, A_PRIVATE_PLAYBACK, A_MOVE_TO, A_COPY_TO, A_MOVE_TAB, A_ADD_SEARCH_ROOT, A_LOCATE_CODE, A_OPEN_CODE,
    A_PAUSE_INDEX, A_REBUILD_INDEX, A_SETTINGS, A_REMOVE_INDEX, A_SEARCH_CLOUD, A_QUICK_ZIP, A_QUICK_7Z,
    A_EXTRACT_ALL, A_EXTRACT_SEL, A_TEST_ARC, A_COMPRESS, A_ADD_FILES, A_REMOVE_SEARCH_ROOT = 1000
};

static const struct { int action; uint32_t icon; const char *label; const char *keys; } commands[] = {
    { A_NEW_TAB, IC_ADD, "New tab", "Ctrl+T" },
    { A_CLOSE_TAB, IC_CLOSE, "Close tab", "Ctrl+W" },
    { A_MOVE_TAB, IC_OPEN, "Move tab to a new window", "" },
    { A_REOPEN, IC_BACK, "Reopen closed tab", "Ctrl+Shift+T" },
    { A_NEW_FOLDER, IC_FOLDER, "New folder", "Ctrl+Shift+N" },
    { A_GROUP, IC_FOLDER, "Add to New Folder", "" },
    { A_QUICK_ZIP, IC_ZIP, "Quick ZIP", "" },
    { A_QUICK_7Z, IC_ZIP, "Quick 7z", "" },
    { A_COMPRESS, IC_ZIP, "Compress\xE2\x80\xA6", "" },
    { A_ADD_FILES, IC_ADD, "Add files\xE2\x80\xA6", "" },
    { A_EXTRACT_ALL, IC_DOWNLOAD, "Extract all\xE2\x80\xA6", "" },
    { A_EXTRACT_SEL, IC_DOWNLOAD, "Extract selected\xE2\x80\xA6", "" },
    { A_TEST_ARC, IC_CHECK, "Test integrity", "" },
    { A_MOVE_TO, IC_CUT, "Move to Folder", "" },
    { A_COPY_TO, IC_COPY, "Copy to Folder", "" },
    { A_PASTE, IC_PASTE, "Paste", "Ctrl+V" },
    { A_UNDO, IC_BACK, "Undo", "Ctrl+Z" },
    { A_SELECT_ALL, IC_CHECK, "Select all", "Ctrl+A" },
    { A_FIND, IC_SEARCH, "Search this folder", "Ctrl+F" },
    { A_EVERYWHERE, IC_SEARCH, "Search selected folders globally", "Ctrl+Shift+F" },
    { A_PAUSE_INDEX, IC_SEARCH, "Pause or resume local indexing", "" },
    { A_REBUILD_INDEX, IC_REFRESH, "Rebuild local search index", "" },
    { A_REMOVE_INDEX, IC_DELETE, "Remove local search index", "" },
    { A_CONTENTS, IC_DOC, "Search inside files", "" },
    { A_ADDRESS, IC_RENAME, "Edit the address", "Ctrl+L" },
    { A_PREVIEW, IC_PREVIEW, "Show or hide the preview pane", "Alt+P" },
    { A_SIDEBAR, IC_SIDEBAR, "Show or hide the navigation pane", "" },
    { A_HIDDEN, IC_EYE, "Show or hide hidden items", "" },
    { A_RESTORE, IC_REFRESH, "Restore previous session at start: on or off", "" },
    { A_SAVE_FOLDER, IC_VIEW, "Save view for this folder", "" },
    { A_SAVE_SUBTREE, IC_VIEW, "Save view for this folder and subfolders", "" },
    { A_SAVE_ALL, IC_VIEW, "Save view for all folders", "" },
    { A_INHERIT, IC_VIEW, "Use inherited view", "" },
    { A_SPLIT, IC_SIDEBAR, "Split view: open or close the second pane", "" },
    { A_OTHER_PANE, IC_SIDEBAR, "Switch to the other pane", "F6" },
    { A_COPY_PANE, IC_COPY, "Copy the selection to the other pane", "" },
    { A_MOVE_PANE, IC_CUT, "Move the selection to the other pane", "" },
    { A_SETTINGS, IC_SETTINGS, "Settings", "Ctrl+," },
    { A_CLEAR_HISTORY, IC_HISTORY, "Clear history: recent locations, searches, closed tabs, commands", "" },
    { A_DETAILS, IC_LIST, "View as details", "" },
    { A_LIST, IC_LIST, "View as list", "" },
    { A_TILES, IC_TILES, "View as thumbnails", "" },
    { A_LENGTH, IC_VIEW, "Show or hide the video Length column", "" },
    { A_SIZE_CALC, IC_REFRESH, "Calculate now", "" },
    { A_SIZE_RECALC, IC_REFRESH, "Recalculate", "" },
    { A_SIZE_AUTO, IC_FOLDER, "Calculate folder sizes automatically: on or off", "" },
    { A_SIZE_DEC, IC_VIEW, "Sizes: 1 KB = 1,000 bytes", "" },
    { A_SIZE_BIN, IC_VIEW, "Sizes: 1 KB = 1,024 bytes, as Explorer", "" },
    { A_SORT_NAME, IC_SORT, "Sort by name", "" },
    { A_SORT_DATE, IC_SORT, "Sort by date modified", "" },
    { A_SORT_TYPE, IC_SORT, "Sort by type", "" },
    { A_SORT_SIZE, IC_SORT, "Sort by size", "" },
    { A_SORT_WATCHED, IC_SORT, "Sort by last watched", "" },
    { A_LIQUID, IC_COLOR, "Appearance: Liquid", "" },
    { A_NORMAL, IC_COLOR, "Appearance: Normal (Explorer)", "" },
    { A_DARK, IC_COLOR, "Theme: dark", "" },
    { A_LIGHT, IC_COLOR, "Theme: light", "" },
    { A_FOLLOW, IC_COLOR, "Theme: follow Windows", "" },
    { A_CLEAR, IC_COLOR, "Glass: clear", "" },
    { A_FROST, IC_COLOR, "Glass: frosted", "" },
    { A_TERMINAL, IC_CMD, "Open in Terminal", "" },
    { A_OPEN_CODE, IC_OPEN, "Open with Code", "" },
    { A_LOCATE_CODE, IC_OPEN, "Locate Code", "" },
    { A_COPY_PATH, IC_LINK, "Copy folder path", "" },
    { A_PROPS, IC_INFO, "Folder properties", "" },
    { A_SHARE, IC_SHARE, "Share the selection", "" },
    { A_PLAY, IC_PLAY, "Play or resume the video", "" },
    { A_PRIVATE_PLAYBACK, IC_PLAY, "Private playback: on or off", "" },
    { A_CONTINUE_WATCHING, IC_PLAY, "Continue watching: show or hide unfinished videos", "" },
    { A_START_OVER, IC_START_OVER, "Start the video over", "" },
    { A_USE_MPV, IC_PLAY, "Play videos in mpv", "" },
    { A_USE_VLC, IC_PLAY, "Play videos in VLC", "" },
    { A_LOCATE_MPV, IC_PLAY, "Locate mpv", "" },
    { A_SEARCH_CLOUD, IC_SEARCH, "Search online-only files too", "" },
    { A_MARK_WATCHED, IC_CHECK, "Mark watched", "" },
    { A_CLEAR_PROGRESS, IC_HISTORY, "Clear progress", "" },
    { A_HOME, IC_HOME, "Go Home", "" },
    { A_THISPC, IC_PC, "Go to This PC", "" },
    { A_UP, IC_UP, "Go up", "Alt+Up" },
    { A_BACK, IC_BACK, "Go back", "Alt+Left" },
    { A_FORWARD, IC_FORWARD, "Go forward", "Alt+Right" },
    { A_REFRESH, IC_REFRESH, "Refresh", "F5" },
};

#define MAX_CANDS 96
static struct {
    bool open;
    char text[256], seen[256];
    int hot;
    uint32_t seq;
    uint64_t frame, opened_frame;
    Cand cands[MAX_CANDS];
    int count;
    Drive drives[26];
    int drive_count;
    wchar_t go[ADDR_MAX];           /* the text, as a folder that exists */
} P;

static BareColor alpha(BareColor c, int a) { c.a = (uint8_t)a; return c; }

bool ui_palette_open(void) { return P.open; }

void ui_palette_toggle(void) {
    if (P.open) { P.open = false; return; }
    app.menu = MENU_NONE;
    app_end_edit();
    P.open = true;
    P.text[0] = 0;
    P.seen[0] = 1;   /* differs from any text: rank on the first frame */
    P.hot = 0;
    P.seq++;
    P.opened_frame = P.frame;
}

/* ---- matching ---------------------------------------------------------------------------------------------- */

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

/* Higher is better; 0: no match. */
static int score(const char *label, const char *q) {
    if (!q[0]) return 1;
    size_t n = strlen(q), m = strlen(label);
    for (size_t i = 0; i + n <= m; i++) {
        size_t k = 0;
        while (k < n && lower(label[i + k]) == lower(q[k])) k++;
        if (k < n) continue;
        if (i == 0) return 1000 - (int)m;
        char before = label[i - 1];
        if (before == ' ' || before == ':' || before == '(' || before == '\\') return 700 - (int)m;
        return 500 - (int)m;
    }
    /* the letters in order */
    size_t k = 0;
    for (size_t i = 0; i < m && k < n; i++)
        if (lower(label[i]) == lower(q[k])) k++;
    return k == n ? 100 - (int)m / 4 : 0;
}

static void add(Group g, uint32_t icon, const char *label, const char *keys, int action, BareImage image) {
    if (P.count >= MAX_CANDS) return;
    int s = score(label, P.text);
    if (!s) return;
    Cand *c = &P.cands[P.count++];
    c->group = g;
    c->icon = icon;
    snprintf(c->label, sizeof c->label, "%s", label);
    c->keys = keys;
    c->action = action;
    c->score = s + (g == G_PLACE ? 40 : g == G_DRIVE ? 30 : g == G_TAB ? 20 : 0);
    c->image = image;
}

static int by_score(const void *a, const void *b) {
    const Cand *x = a, *y = b;
    if (x->group == G_SEARCH || y->group == G_SEARCH) return (x->group == G_SEARCH) - (y->group == G_SEARCH);
    if (x->group == G_GO || y->group == G_GO) return (y->group == G_GO) - (x->group == G_GO);
    return y->score - x->score;
}

static void rank(void) {
    P.count = 0;
    P.go[0] = 0;
    /* a folder typed in full */
    if (P.text[0] && (strchr(P.text, '\\') || strchr(P.text, ':'))) {
        wchar_t w[ADDR_MAX];
        w_from_u8(w, ADDR_MAX, P.text, -1);
        DWORD a = GetFileAttributesW(w);
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
            wcscpy(P.go, w);
            Cand *c = &P.cands[P.count++];
            memset(c, 0, sizeof *c);
            c->group = G_GO;
            c->icon = IC_FOLDER;
            snprintf(c->label, sizeof c->label, "%s", P.text);
            c->score = 100000;
        }
    }
    for (int i = 0; i < app.place_count; i++)
        add(G_PLACE, app.places[i].glyph, app.places[i].name, "", i, shell_path_icon(app.places[i].path, false));
    P.drive_count = shell_drives(P.drives, 26);
    for (int i = 0; i < P.drive_count; i++)
        if (P.drives[i].ready) add(G_DRIVE, IC_DRIVE, P.drives[i].label, "", i, shell_drive_icon(P.drives[i].root, false));
    for (int i = 0; i < app.tab_count; i++)
        if (i != app.active && app.tabs[i]->title[0]) add(G_TAB, IC_TILES, app.tabs[i]->title, "", i, 0);
    for (size_t i = 0; i < countof(commands); i++)
        add(G_CMD, commands[i].icon, commands[i].label, commands[i].keys, commands[i].action, 0);
    Tab *t = active_tab();
    if (t && t->kind == LOC_DIR && !search_root_contains(t->path))
        add(G_CMD, IC_SEARCH, "Include this folder in global search", "", A_ADD_SEARCH_ROOT, 0);
    for (int i = 0; i < search_root_count(); i++) {
        char path[ADDR_MAX * 3], label[ADDR_MAX * 3 + 48];
        u8_from_w(path, sizeof path, search_root_at(i), -1);
        snprintf(label, sizeof label, "Remove global search folder: %s", path);
        add(G_CMD, IC_SEARCH, label, "", A_REMOVE_SEARCH_ROOT + i, 0);
    }
    qsort(P.cands, (size_t)P.count, sizeof *P.cands, by_score);
    if (P.count > 9) P.count = 9;
    if (P.text[0] && P.count < MAX_CANDS) {   /* always offered last: search everywhere for the text */
        Cand *c = &P.cands[P.count++];
        memset(c, 0, sizeof *c);
        c->group = G_SEARCH;
        c->icon = IC_SEARCH;
        snprintf(c->label, sizeof c->label, "Search selected folders for \"%s\"", P.text);
        c->action = A_EVERYWHERE;
    }
}

/* ---- doing it ---------------------------------------------------------------------------------------------- */

static void everywhere(Tab *t, const char *text) {
    if (t->kind != LOC_HOME) tab_go(t, LOC_HOME, NULL, NULL);
    tab_set_content(t, false);
    snprintf(t->filter, sizeof t->filter, "%s", text);
    bare_focus(BARE_ID("search"));
    bare_edit(BARE_ID("search"), BARE_EDIT_TEXT_END);
}

static void command(Tab *t, int a) {
    bool dir = t->kind == LOC_DIR;
    if (a >= A_REMOVE_SEARCH_ROOT) {
        const wchar_t *root = search_root_at(a - A_REMOVE_SEARCH_ROOT);
        if (root) search_root_toggle(root);
        return;
    }
    /* in an archive, the actions for files on disk aren't available */
    static const int disk_only[] = { A_GROUP, A_MOVE_TO, A_COPY_TO, A_COPY_PANE, A_MOVE_PANE, A_SHARE, A_TERMINAL,
                                     A_OPEN_CODE, A_PROPS, A_NEW_FOLDER, A_SIZE_CALC, A_SIZE_RECALC,
                                     A_ADD_SEARCH_ROOT, A_CONTENTS, A_MARK_WATCHED, A_CLEAR_PROGRESS, A_PLAY, A_START_OVER };
    for (int i = 0; t->arc && i < countof(disk_only); i++)
        if (a == disk_only[i]) { app_toast("This action isn't available in archives. Extract the files first."); return; }
    switch (a) {
    case A_QUICK_ZIP: case A_QUICK_7Z:
        if (ui_arc_can_compress(t)) ui_arc_quick(t, a == A_QUICK_7Z);
        else app_toast("Select the items to compress first.");
        break;
    case A_EXTRACT_ALL: if (ui_arc_can_extract(t, false)) ui_arc_extract(t, false); else app_toast("Open an archive first."); break;
    case A_EXTRACT_SEL:
        if (ui_arc_can_extract(t, true)) ui_arc_extract(t, true);
        else app_toast(t->arc ? "Select an entry to extract, rename or delete." : "Open an archive first.");
        break;
    case A_TEST_ARC: if (ui_arc_can_test(t)) ui_arc_test(t); else app_toast("Open an archive first."); break;
    case A_COMPRESS:
        if (ui_arc_can_compress(t)) ui_arc_compress(t);
        else app_toast("Select the items to compress first.");
        break;
    case A_ADD_FILES:
        if (ui_arc_can_change(t)) ui_arc_add_files(t);
        else app_toast("%s", t->arc && ui_arc_why_not(t, UI_ARC_CHANGE) ? ui_arc_why_not(t, UI_ARC_CHANGE)
                                                                        : "Open a ZIP or 7z archive first.");
        break;
    case A_PAUSE_INDEX: {
        bool pause = !search_index_paused();
        search_index_pause(pause);
        app_toast(pause ? "Local indexing paused." : "Local indexing resumed.");
        break;
    }
    case A_REBUILD_INDEX: search_index_reset(false); app_toast("Rebuilding the local search index."); break;
    case A_REMOVE_INDEX: search_index_reset(true); app_toast("Removing the local index and pausing indexing."); break;
    case A_LOCATE_CODE: ui_locate_code(); break;
    case A_LOCATE_MPV: ui_locate_mpv(); break;
    case A_OPEN_CODE: {
        wchar_t **paths = NULL;
        int n = ui_xfer_selection(t, &paths);
        if (n) ui_open_code((const wchar_t *const *)paths, n);
        else if (dir) {
            const wchar_t *one[] = { t->path };
            ui_open_code(one, 1);
        }
        else app_toast("Select files or open a folder first.");
        for (int i = 0; i < n; i++) free(paths[i]);
        free(paths);
        break;
    }
    case A_ADD_SEARCH_ROOT: if (dir) search_root_toggle(t->path); break;
    case A_NEW_TAB: app_new_tab(t->kind, t->path, true); break;
    case A_CLOSE_TAB: app_close_tab(app.active); break;
    case A_MOVE_TAB: app_move_tab_to_window(); break;
    case A_REOPEN: app_reopen_tab(); break;
    case A_NEW_FOLDER: if (ui_ops_can_new(t)) ui_ops_new_folder(t); else app_toast("Open a folder first"); break;
    case A_GROUP: ui_ops_group(t, NULL, 0); break;
    case A_MOVE_TO: ui_xfer_to_folder(t, NULL, 0, true); break;
    case A_COPY_TO: ui_xfer_to_folder(t, NULL, 0, false); break;
    case A_PASTE: if (ui_xfer_can_paste(t)) ui_xfer_paste(t); else app_toast("Nothing to paste here"); break;
    case A_UNDO: ui_undo(); break;
    case A_SELECT_ALL: tab_select_all(t); break;
    case A_PREVIEW: app.preview = !app.preview; break;
    case A_SIDEBAR: app.sidebar = !app.sidebar; break;
    case A_HIDDEN:
        app.show_hidden = !app.show_hidden;
        for (int i = 0; i < app.tab_count; i++) tab_reload(app.tabs[i], true);
        if (app.pane2) tab_reload(app.pane2, true);
        app_toast(app.show_hidden ? "Showing hidden items" : "Hiding hidden items");
        break;
    case A_RESTORE:
        app.restore_session = !app.restore_session;
        app_toast(app.restore_session ? "Your tabs will reopen when Conqueror starts."
                                      : "Conqueror will start with a new tab.");
        break;
    case A_SAVE_FOLDER: if (dir) views_save(t, VIEW_FROM_FOLDER); else app_toast("Open a folder first"); break;
    case A_SAVE_SUBTREE: if (dir) views_save(t, VIEW_FROM_SUBTREE); else app_toast("Open a folder first"); break;
    case A_SAVE_ALL: if (dir) views_save(t, VIEW_FROM_ALL); else app_toast("Open a folder first"); break;
    case A_INHERIT:
        if (dir && views_has_own(t)) views_forget(t);
        else app_toast("This folder has no view of its own");
        break;
    case A_SETTINGS: ui_settings_open(); break;
    case A_CLEAR_HISTORY: ui_history_open(); break;
    case A_SPLIT: app_split(!app.split); break;
    case A_OTHER_PANE: if (app.split) app.pane = !app.pane; else app_toast("Open split view first"); break;
    case A_COPY_PANE: ui_xfer_to_pane(false); break;
    case A_MOVE_PANE: ui_xfer_to_pane(true); break;
    case A_DETAILS: t->mode = VIEW_DETAILS; t->reveal = true; break;
    case A_LIST: t->mode = VIEW_LIST; t->reveal = true; break;
    case A_LENGTH: app.show_length = !app.show_length; break;
    case A_SIZE_CALC: case A_SIZE_RECALC: ui_sizes_calculate(t); break;
    case A_SIZE_AUTO: ui_sizes_toggle_auto(); break;
    case A_SIZE_DEC: app_size_units(false); break;
    case A_SIZE_BIN: app_size_units(true); break;
    case A_PRIVATE_PLAYBACK: {
        bool on = !watch_private();
        watch_set_private(on);
        app_toast(on ? "Private playback on for new videos." : "Private playback off for new videos.");
        break;
    }


    case A_TILES: t->mode = VIEW_TILES; t->reveal = true; break;
    case A_SORT_NAME: tab_set_sort(t, FS_SORT_NAME, false); break;
    case A_SORT_DATE: tab_set_sort(t, FS_SORT_DATE, true); break;
    case A_SORT_TYPE: tab_set_sort(t, FS_SORT_TYPE, false); break;
    case A_SORT_SIZE: tab_set_sort(t, FS_SORT_SIZE, true); break;
    case A_LIQUID: app.appear = APPEAR_LIQUID; look_update(); break;
    case A_NORMAL: app.appear = APPEAR_NORMAL; look_update(); break;
    case A_DARK: app.follow_system_theme = false; app.dark = true; look_update(); break;
    case A_LIGHT: app.follow_system_theme = false; app.dark = false; look_update(); break;
    case A_FOLLOW: app.follow_system_theme = true; app.dark = shell_dark_mode(); look_update(); break;
    case A_CLEAR: app.clear_glass = true; look_update(); break;
    case A_FROST: app.clear_glass = false; look_update(); break;
    case A_TERMINAL: if (dir) ui_open_terminal(t->path); else app_toast("Open a folder first"); break;
    case A_COPY_PATH:
        if (dir) { const wchar_t *one[1] = { t->path }; shell_copy_paths(one, 1); app_toast("Copied the path"); }
        else app_toast("Open a folder first");
        break;
    case A_SHARE:
        if (ui_ops_can_share(t)) ui_ops_share(t);
        else if (!shell_can_share()) app_toast("Share isn't available on this Windows");
        else if (t && (t->sel.count || t->focus)) app_toast("Folders can't be shared. Select files instead.");
        else app_toast("Select files to share first");
        break;
    case A_PLAY: ui_ops_play(t, ui_ops_play_target(t), true, PLAYER_PREFERRED); break;
    case A_CONTINUE_WATCHING:
        if (tab_lists(t)) tab_watch_filter(t, !t->continue_watching);
        else app_toast("Open a folder first.");
        break;
    case A_SORT_WATCHED:
        if (tab_lists(t)) tab_watch_sort(t, true);
        else app_toast("Open a folder first.");
        break;
    case A_START_OVER: ui_ops_play(t, ui_ops_play_target(t), false, PLAYER_PREFERRED); break;
    case A_USE_MPV: case A_USE_VLC: {
        PlayerKind k = a == A_USE_VLC ? PLAYER_VLC : PLAYER_MPV;
        player_set_preferred(k);
        app_toast(player_available(k) ? (k == PLAYER_VLC ? "Videos play in VLC" : "Videos play in mpv")
                                      : (k == PLAYER_VLC ? "Videos play in VLC once it's installed" : "Videos play in mpv once it's installed"));
        break;
    }
    case A_MARK_WATCHED: ui_ops_mark_watched(t); break;
    case A_CLEAR_PROGRESS: ui_ops_clear_progress(t); break;
    case A_SEARCH_CLOUD: ui_ops_search_cloud(t); break;
    case A_PROPS: if (dir) shell_properties(t->path); else app_toast("Open a folder first"); break;
    case A_HOME: tab_go(t, LOC_HOME, NULL, NULL); break;
    case A_THISPC: tab_go(t, LOC_THISPC, NULL, NULL); break;
    case A_UP: tab_up(t); break;
    case A_BACK: tab_back(t); break;
    case A_FORWARD: tab_forward(t); break;
    case A_REFRESH: tab_reload(t, true); break;
    case A_ADDRESS: app_begin_edit(); break;
    case A_FIND: bare_focus(BARE_ID("search")); bare_edit(BARE_ID("search"), BARE_EDIT_SELECT_ALL); break;
    case A_EVERYWHERE: everywhere(t, ""); break;
    case A_CONTENTS:
        if (dir) { tab_set_content(t, true); bare_focus(BARE_ID("search")); }
        else app_toast("Open a folder first");
        break;
    default: break;
    }
}

static void run(const Cand *c) {
    Tab *t = active_tab();
    char text[256];
    snprintf(text, sizeof text, "%s", P.text);
    P.open = false;
    if (!t) return;
    switch (c->group) {
    case G_GO: tab_go(t, LOC_DIR, P.go, NULL); break;
    case G_PLACE: tab_go(t, LOC_DIR, app.places[c->action].path, NULL); break;
    case G_DRIVE: tab_go(t, LOC_DIR, P.drives[c->action].root, NULL); break;
    case G_TAB: if (c->action < app.tab_count) { app.active = c->action; app.pane = 0; } break;
    case G_CMD: command(t, c->action); break;
    case G_SEARCH: everywhere(t, text); break;
    }
}

/* ---- drawing ----------------------------------------------------------------------------------------------- */

void ui_palette(void) {
    P.frame++;
    if (!P.open) return;
    static bool esc_was;
    bool esc = bare_key_down(BARE_KEY_ESCAPE), esc_hit = esc && !esc_was;
    esc_was = esc;
    if (esc_hit) { P.open = false; return; }
    if (strcmp(P.text, P.seen) != 0) {
        strcpy(P.seen, P.text);
        rank();
        P.hot = 0;
    }
    if (P.count) {
        if (bare_key_pressed(BARE_KEY_DOWN)) P.hot = (P.hot + 1) % P.count;
        if (bare_key_pressed(BARE_KEY_UP)) P.hot = (P.hot + P.count - 1) % P.count;
    }
    bool shown = P.frame != P.opened_frame;
    float w = app.win.x - 80 < 640 ? app.win.x - 80 : 640;
    const Cand *chosen = NULL;
    bare_stack(.id = BARE_ID("pal_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Command palette" },
               .align = BARE_START, .justify = BARE_CENTER,
               .color = BARE_RGBA(0, 0, 0, L.dark ? 70 : 40), .animate = L.ui) {
        if (bare_this().clicked && P.frame > P.opened_frame + 1) { P.open = false; }
        bare_column(.width = BARE_GROW, .align = BARE_CENTER, .pad = { app.win.y * 0.14f, 0, 0, 0 }, .passthrough = true) {
            bare_column(.id = BARE_IDI("palette", P.seq), .width = w, .padding = 8, .gap = 2, .radius = 18,
                        .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar,
                        .border = 1, .border_color = L.hairline, .shadow = L.float_shadow,
                        .opacity = shown ? 1.0f : BARE_ZERO, .scale = shown ? 1.0f : 0.96f,
                        .offset = { 0, shown ? 0.0f : -10.0f }, .animate = L.ui) {
                /* the field */
                bare_row(.width = BARE_GROW, .height = 50, .pad = { 0, 12, 0, 14 }, .gap = 12, .align = BARE_CENTER) {
                    ui_icon(IC_SEARCH, 16, L.accent);
                    BareBox plain = { .color = { 0, 0, 0, 0 }, .border = 0 };
                    BareTextStyle ts = { .font = app.font, .size = 17, .color = L.text };
                    if (P.frame <= P.opened_frame + 1) bare_focus(BARE_ID("pal_field"));
                    BareState f = bare_input(P.text, sizeof P.text, .id = BARE_ID("pal_field"), .style = &plain,
                                             .text_style = &ts, .width = BARE_GROW, .caret = L.accent,
                                             .placeholder = "Type a command, a place, a drive or a path",
                                             .label = "Command or place");
                    if (f.submitted && P.count) chosen = &P.cands[P.hot < P.count ? P.hot : 0];
                    bare_stack(.height = 22, .pad = { 0, 7, 0, 7 }, .radius = L.r_chip, .align = BARE_CENTER,
                               .border = 1, .border_color = L.hairline) {
                        bare_text("Esc", .font = app.display, .size = 11, .color = L.faint, .nowrap = true);
                    }
                }
                bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
                bare_box(.height = 4);
                bare_column(.width = BARE_GROW, .gap = 2, .a11y = { .role = BARE_ROLE_LIST, .label = "Results" })
                for (int i = 0; i < P.count; i++) {
                    const Cand *c = &P.cands[i];
                    bool hot = i == P.hot;
                    bare_row(.id = BARE_IDI("pal_row", P.seq * 64u + (uint32_t)i), .width = BARE_GROW, .height = 40,
                             .pad = { 0, 12, 0, 12 }, .gap = 12, .align = BARE_CENTER, .radius = L.r_control,
                             .color = hot ? L.accent_soft : BARE_CLEAR, .hover = { .color = hot ? L.accent_soft : L.hover },
                             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = c->label, .value = group_names[c->group],
                                       .keys = c->keys, .selected = hot, .index = i + 1, .count = P.count },
                             .animate = L.fast) {
                        BareState s = bare_this();
                        if (s.clicked) chosen = c;
                        if (hot)
                            bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 12, .width = 3, .height = 16, .radius = 1.5f,
                                     .color = L.rail, .passthrough = true);
                        bare_stack(.width = 20, .align = BARE_CENTER) {
                            if (c->image) bare_box(.width = 18, .height = 18, .image = c->image);
                            else ui_icon(c->icon, 14, hot ? L.text : L.muted);
                        }
                        bare_text(c->label, .font = app.font, .size = 13.5f, .color = L.text, .nowrap = true,
                                  .ellipsis = true, .weight = hot ? BARE_SEMIBOLD : BARE_REGULAR, .shadow = L.text_shadow);
                        bare_box(.width = BARE_GROW);
                        if (c->keys && c->keys[0])
                            bare_text(c->keys, .font = app.display, .size = 11, .color = L.faint, .nowrap = true,
                                      .letter_spacing = 0.4f, .shadow = L.text_shadow);
                        bare_text(group_names[c->group], .font = app.display, .size = 10, .nowrap = true,
                                  .color = hot ? alpha(L.accent, 255) : L.faint, .transform = BARE_UPPERCASE,
                                  .letter_spacing = 1.4f, .shadow = L.text_shadow);
                    }
                }
                if (!P.count)
                    bare_row(.width = BARE_GROW, .height = 40, .pad = { 0, 14, 0, 14 }, .align = BARE_CENTER) {
                        bare_text("Nothing matches", .font = app.font, .size = 13, .color = L.faint);
                    }
            }
        }
    }
    if (chosen) {
        Cand c = *chosen;
        run(&c);
    }
}
