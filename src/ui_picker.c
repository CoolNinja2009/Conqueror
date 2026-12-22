/* A compact window with the file manager's navigation, file list and preview. */
#include "picker.h"
#include "ui_commands.h"
#include <stdio.h>
#include <string.h>

static void keys(Tab *t) {
    bool ctrl = bare_key_down(BARE_KEY_CTRL), alt = bare_key_down(BARE_KEY_ALT);
    if (app_sheet_open() || ui_dnd_active()) return;
    if (app.menu && bare_key_pressed(BARE_KEY_ESCAPE)) { app.menu = MENU_NONE; return; }
    if (bare_mouse_back()) { ui_cmd(UC_GO_BACK, t); return; }
    if (bare_mouse_forward()) { ui_cmd(UC_GO_FORWARD, t); return; }
    if (bare_key_pressed(BARE_KEY_ESCAPE)) {
        if (picker.replace[0]) { picker.replace[0] = 0; picker.error = NULL; }
        else if (bare_focused() == BARE_ID("address")) app_end_edit();
        else if (bare_focused() == BARE_ID("search")) bare_focus(0);
        else bare_window_close();
    } else if (ctrl && bare_key_pressed(BARE_KEY_L)) app_begin_edit();
    else if (ctrl && bare_key_pressed(BARE_KEY_F)) bare_focus(BARE_ID("search"));
    else if (alt && bare_key_pressed(BARE_KEY_N)) bare_focus(BARE_ID("pick_name"));
    else if (alt && bare_key_pressed(BARE_KEY_LEFT)) ui_cmd(UC_GO_BACK, t);
    else if (alt && bare_key_pressed(BARE_KEY_RIGHT)) ui_cmd(UC_GO_FORWARD, t);
    else if (alt && bare_key_pressed(BARE_KEY_UP)) ui_cmd(UC_GO_UP, t);
    else if (alt && bare_key_pressed(BARE_KEY_P)) ui_cmd(UC_SHOW_PREVIEW, t);
    else if (bare_key_pressed(BARE_KEY_F5)) ui_cmd(UC_REFRESH, t);
    else if (ctrl && bare_key_down(BARE_KEY_SHIFT) && bare_key_pressed(BARE_KEY_N)) ui_cmd(UC_NEW_FOLDER, t);
    else if (!bare_focused()) {
        if (ctrl && bare_key_pressed(BARE_KEY_Z)) ui_cmd(UC_UNDO, t);
        else if (app.nav_side) ui_nav_keys(NAV_SIDE);
        else if (!tab_lists(t)) ui_nav_keys(NAV_PAGE + app.pane);
        else if (picker.mode == PICK_FOLDER && !t->sel.count && bare_key_pressed(BARE_KEY_ENTER)) picker_accept(t);
        else ui_files_keys();
    }
}

/* Cache the first completion until the text or listing changes. A click fills the
 * field without submitting it. Keep very large folders bounded while typing. */
static void completion(Tab *t, BareId id) {
    static char prefix[NAME_MAX_U8], match[NAME_MAX_U8];
    static uint64_t version;
    static unsigned nav;
    if (!picker.edited || !picker.name[0] || picker.error || !tab_lists(t) ||
        strlen(picker.name) >= sizeof prefix || strpbrk(picker.name, "\\/*?")) return;
    if (strcmp(prefix, picker.name) || version != t->snap.version || nav != t->nav) {
        strcpy(prefix, picker.name);
        version = t->snap.version;
        nav = t->nav;
        match[0] = 0;
        int n = tab_count(t);
        for (int i = 0; i < n && i < 4096; i++) {
            const FsEntry *e = tab_at(t, i);
            if (u8_starts_with_ci(e->name, prefix) && strlen(prefix) < (size_t)e->name_len) {
                snprintf(match, sizeof match, "%.*s", e->name_len, e->name);
                break;
            }
        }
    }
    if (match[0] && strlen(match) < 65 && ui_button(BARE_ID("pick_completion"), 0, match, true, false).clicked) {
        strcpy(picker.name, match);
        bare_focus(id);
    }
}

static void footer(Tab *t) {
    static uint64_t prev;
    static unsigned nav;
    static int count;
    static bool first = true;
    Picker *p = &picker;
    bool folder = p->mode == PICK_FOLDER;
    if (nav != t->nav || prev != t->focus || count != t->sel.count) {
        if (count > 1 && !t->sel.count && !p->edited) p->name[0] = 0;
        p->replace[0] = 0;
        p->error = NULL;
        if (t->sel.count) {
            if (p->wildcard[0] && !p->pattern[0]) p->name[0] = 0;
            int pos = t->focus ? tab_find(t, t->focus) : -1;
            if (t->sel.count > 1) snprintf(p->name, sizeof p->name, "%d items selected", (int)t->sel.count);
            else if (pos >= 0) {
                const FsEntry *e = tab_at(t, pos);
                if (folder || !fs_is_dir(e)) snprintf(p->name, sizeof p->name, "%.*s", e->name_len, e->name);
                else if (p->mode != PICK_SAVE) p->name[0] = 0;
            }
            p->edited = false;
        } else if (!p->edited && p->mode != PICK_SAVE) p->name[0] = 0;
        nav = t->nav;
        prev = t->focus;
        count = t->sel.count;
    }
    BareId id = BARE_ID("pick_name");
    if (first && p->mode == PICK_SAVE) { bare_focus(id); bare_edit(id, BARE_EDIT_SELECT_ALL); }
    first = false;
    BareBox box = { .padding = 8, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1,
                    .border_color = p->error ? L.danger : bare_focused() == id ? L.accent : L.hairline };
    bare_column(.width = BARE_GROW, .padding = 12, .gap = 9, .color = L.panel) {
        if (p->error) bare_text(p->error, .font = app.font, .size = 13, .color = L.danger);
        completion(t, id);
        bool enter = false;
        bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
            const char *label = folder ? "Folder" : "File name";
            bare_text(label, .font = app.font, .size = 14, .color = L.text);
            char old[sizeof p->name];
            strcpy(old, p->name);
            BareState field = bare_input(p->name, sizeof p->name, .id = id, .style = &box, .width = BARE_GROW,
                                         .caret = L.accent, .label = label);
            if (strcmp(old, p->name)) {
                p->edited = true;
                p->error = NULL;
                p->replace[0] = 0;
            }
            enter = field.submitted;
        }
        bare_row(.width = BARE_GROW, .gap = 9, .align = BARE_CENTER) {
            if (!folder && (p->pattern[0] || p->wildcard[0])) {
                if (ui_button(BARE_ID("pick_type"), 0, p->wildcard[0] ? "Clear filter" :
                              p->all ? "All files" : strlen(p->type) > 32 ? "Matching files" : p->type, true, false).clicked) {
                    if (p->wildcard[0]) { p->wildcard[0] = 0; p->name[0] = 0; }
                    else p->all = !p->all;
                    t->view_version = UINT64_MAX;
                    p->replace[0] = 0;
                    p->error = NULL;
                }
            } else bare_text(folder ? "Select a folder or use the current one" :
                             p->mode == PICK_MANY ? "Ctrl or Shift to select multiple files" : "All files",
                             .font = app.font, .size = 13, .color = L.muted);
            bare_box(.width = BARE_GROW);
            const char *ok = p->replace[0] ? "Replace" : folder ? "Select folder" : p->mode == PICK_SAVE ? "Save" : "Open";
            if (ui_button(BARE_ID("pick_ok"), 0, ok, true, true).clicked || enter) picker_accept(t);
            if (ui_button(BARE_ID("pick_cancel"), 0, "Cancel", true, false).clicked) bare_window_close();
        }
    }
}

void picker_frame(void) {
    Tab *t = active_tab();
    if (!t) return;
    keys(t);
    bare_stack(.width = app.win.x, .height = app.win.y, .color = L.window, .text_color = L.text) {
        bare_column(.width = BARE_GROW, .height = BARE_GROW, .gap = 5, .padding = L.liquid ? 8.0f : 0.0f) {
            ui_toolbar();
            bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .padding = 4) {
                if (ui_button(BARE_ID("pick_new"), 0, "New folder", t->kind == LOC_DIR, false).clicked)
                    ui_cmd(UC_NEW_FOLDER, t);
                bare_box(.width = BARE_GROW);
                if (ui_button(BARE_ID("pick_details"), 0, "Details", true, false).clicked) ui_cmd(UC_VIEW_DETAILS, t);
                if (ui_button(BARE_ID("pick_icons"), 0, "Thumbnails", true, false).clicked) ui_cmd(UC_ICONS_LARGE, t);
                if (ui_button(BARE_ID("pick_preview"), 0, "Preview", app.win.x >= 900, app.preview).clicked)
                    ui_cmd(UC_SHOW_PREVIEW, t);
            }
            bare_row(.width = BARE_GROW, .height = BARE_GROW, .gap = 6) {
                ui_sidebar();
                bare_column(.width = BARE_GROW, .height = BARE_GROW, .color = L.panel, .clip = true, .radius = L.radius) {
                    if (tab_lists(t)) ui_folder(t);
                    else ui_places(t);
                }
                ui_preview();
            }
            footer(t);
        }
        ui_overlays();
    }
}
