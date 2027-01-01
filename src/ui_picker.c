/* A compact window with the file manager's navigation, file list and preview. */
#include "plat/plat_text.h"
#include "picker.h"
#include "clip.h"
#include "clipboard_files.h"
#include "ui_commands.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The list that a button of the footer opens: the types, a combo box, a menu or the menu of the Open button. */
static struct {
    BareId id;                     /* the button, or 0 */
    BareRect at;
    int ctl;                       /* the control in picker.req.ctls, or -1: the types */
    int cursor;                    /* the row of the keyboard */
    bool fresh;
} pop;

static void pop_open(BareId id, BareRect at, int ctl, int cursor) {
    pop.id = id;
    pop.at = at;
    pop.ctl = ctl;
    pop.cursor = cursor;
    pop.fresh = true;
}

static void keys(Tab *t) {
    bool ctrl = bare_key_down(BARE_KEY_CTRL), alt = bare_key_down(BARE_KEY_ALT);
    if (app_sheet_open() || ui_dnd_active() || pop.id || picker.waiting) return;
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
    else if (alt && bare_key_pressed(BARE_KEY_D)) app_begin_edit();
    else if (alt && bare_key_pressed(BARE_KEY_N)) bare_focus(BARE_ID("pick_name"));
    else if (alt && bare_key_pressed(BARE_KEY_LEFT)) ui_cmd(UC_GO_BACK, t);
    else if (alt && bare_key_pressed(BARE_KEY_RIGHT)) ui_cmd(UC_GO_FORWARD, t);
    else if (alt && bare_key_pressed(BARE_KEY_UP)) ui_cmd(UC_GO_UP, t);
    else if (alt && bare_key_pressed(BARE_KEY_P)) ui_cmd(UC_SHOW_PREVIEW, t);
    else if (bare_key_pressed(BARE_KEY_F5)) ui_cmd(UC_REFRESH, t);
    else if (ctrl && bare_key_down(BARE_KEY_SHIFT) && bare_key_pressed(BARE_KEY_N)) ui_cmd(UC_NEW_FOLDER, t);
    else if (ctrl && !alt && !bare_key_down(BARE_KEY_SHIFT) && bare_key_pressed(BARE_KEY_V) && picker_board_on() &&
             (!bare_focused() || bare_focused() == BARE_ID("pick_board") ||
              (!clip_has_text() && (clip_has_files() || clipboard_has_virtual_files()))))
        picker_board_paste(t);           /* a field keeps the paste of text */
    else if (!bare_focused()) {
        if (picker_board_count() && !t->sel.count && !app.nav_side && !alt && bare_key_pressed(BARE_KEY_ENTER)) picker_accept(t);
        else if (ctrl && bare_key_pressed(BARE_KEY_Z)) ui_cmd(UC_UNDO, t);
        else if (app.nav_side) ui_nav_keys(NAV_SIDE);
        else if (!tab_lists(t)) ui_nav_keys(NAV_PAGE + app.pane);
        else if (!alt && picker_fresh(t) && bare_key_pressed(BARE_KEY_ENTER)) { picker.edited = false; picker_accept(t); }   /* New folder, a name, Enter, Enter */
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
        picker_pipe_text();
        bare_focus(id);
    }
}

/* ---- the controls of the app (IFileDialogCustomize) ---------------------------------------------------------------- */

static bool ctl_shown(const PickCtl *c) { return (c->state & PC_VISIBLE) != 0; }
static bool ctl_on(const PickCtl *c) { return (c->state & PC_ENABLED) != 0; }

static const char *item_label(const PickCtl *c, uint32_t id, char *out, size_t cap) {
    out[0] = 0;
    for (int i = 0; i < c->n_items; i++) if (c->items[i].id == id) pick_label(out, cap, c->items[i].label);
    return out;
}

static void ctl_item(PickCtl *c, uint32_t item) {
    if (c->kind != PC_MENU) c->selected = item;
    picker_pipe_control("ctl_item", c->id, item, false);
}

/* A small mark and a label: a check button, or one radio button. */
static bool mark_row(BareId id, const char *label, bool on, bool enabled, bool radio) {
    bool hit = false;
    bare_row(.id = id, .height = 28, .pad = { 0, 8, 0, 4 }, .gap = 7, .align = BARE_CENTER, .radius = L.liquid ? 8.0f : 4.0f,
             .focusable = enabled, .hover = { .color = enabled ? L.hover : BARE_CLEAR }, .opacity = enabled ? 1.0f : 0.5f,
             .a11y = { .role = radio ? BARE_ROLE_RADIO : BARE_ROLE_CHECKBOX, .label = label, .checked = on, .disabled = !enabled }) {
        BareState s = bare_this();
        hit = enabled && (s.clicked || (s.focused && bare_key_pressed(BARE_KEY_SPACE)));
        bare_stack(.width = 16, .height = 16, .radius = radio ? 8.0f : 4.0f, .border = on ? 0.0f : 1.0f, .border_color = L.field_border,
                   .color = on ? L.accent : L.field, .align = BARE_CENTER, .justify = BARE_CENTER, .passthrough = true) {
            if (on && radio) bare_box(.width = 6, .height = 6, .radius = 3, .color = L.on_accent, .passthrough = true);
            else if (on) ui_icon(IC_CHECK, 10, L.on_accent);
        }
        bare_text(label, .font = app.font, .size = 13, .color = L.text, .nowrap = true);
    }
    return hit;
}

static void control(int i) {
    PickCtl *c = &picker.req.ctls[i];
    char label[256];
    BareId id = BARE_IDI("pick_ctl", (uint32_t)i);
    if (!ctl_shown(c)) return;
    pick_label(label, sizeof label, c->label);
    bool on = ctl_on(c);
    switch (c->kind) {
    case PC_TEXT:
        bare_text(label, .font = app.font, .size = 13, .color = on ? L.text : L.faint, .nowrap = true);
        break;
    case PC_SEPARATOR:
        bare_box(.width = 1, .height = 20, .color = L.hairline);
        break;
    case PC_BUTTON:
        if (ui_button(id, 0, label, on, false).clicked) picker_pipe_control("ctl_button", c->id, 0, false);
        break;
    case PC_CHECK:
        if (mark_row(id, label, c->on, on, false)) {
            c->on = !c->on;
            picker_pipe_control("ctl_check", c->id, 0, c->on);
        }
        break;
    case PC_RADIO:
        for (int j = 0; j < c->n_items; j++) {
            PickCtlItem *it = &c->items[j];
            if (!(it->state & PC_VISIBLE)) continue;
            pick_label(label, sizeof label, it->label);
            if (mark_row(BARE_IDI("pick_radio", (uint32_t)(i * 256 + j)), label, c->selected == it->id, on && (it->state & PC_ENABLED), true)) {
                ctl_item(c, it->id);
                break;
            }
        }
        break;
    case PC_EDIT: {
        BareBox box = { .padding = 6, .radius = L.liquid ? 10.0f : 4.0f, .color = L.field, .border = 1,
                        .border_color = bare_focused() == id ? L.accent : L.hairline };
        char old[sizeof c->text];
        strcpy(old, c->text);
        bare_input(c->text, sizeof c->text, .id = id, .style = &box, .width = 180, .caret = L.accent, .label = label[0] ? label : "Text");
        if (!on) strcpy(c->text, old);
        if (strcmp(old, c->text)) picker_pipe_text();
        break;
    }
    case PC_COMBO:
    case PC_MENU: {
        char now[256];
        int at = 0;
        if (c->kind == PC_COMBO) {
            item_label(c, c->selected, now, sizeof now);
            for (int j = 0; j < c->n_items; j++) if (c->items[j].id == c->selected) at = j;
        } else snprintf(now, sizeof now, "%s", label);
        BareState s = ui_button(id, IC_CHEVRON_D, now[0] ? now : "Choose", on && c->n_items, false);
        if (s.clicked && on) {
            picker_pipe_control("ctl_active", c->id, 0, false);
            pop_open(id, s.rect, i, at);
        }
        break;
    }
    default: break;
    }
}

/* The controls, in the order of the app. Each visual group is one line with its label. */
static void controls(void) {
    PickRequest *r = &picker.req;
    bool any = false;
    for (int i = 0; i < r->n_ctls; i++) any = any || (ctl_shown(&r->ctls[i]) && !r->ctls[i].prominent && r->ctls[i].kind != PC_OPEN);
    if (!any) return;
    bare_column(.width = BARE_GROW, .max_height = 148, .gap = 6, .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_GROUP, .label = "Options of the app" }) {
        for (int i = 0; i < r->n_ctls;) {
            PickCtl *c = &r->ctls[i];
            uint32_t group = c->kind == PC_GROUP ? c->id : c->group;
            char label[256] = "";
            bool shown = true;
            if (c->kind == PC_GROUP) {
                pick_label(label, sizeof label, c->label);
                shown = ctl_shown(c);
                i++;
            }
            bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
                if (label[0] && shown) bare_text(label, .font = app.font, .size = 13, .color = L.muted, .nowrap = true);
                int in_row = 0;
                for (; i < r->n_ctls && r->ctls[i].kind != PC_GROUP && r->ctls[i].group == group; i++) {
                    if (!group && in_row >= 4) break;   /* no group: at most four on a line */
                    if (r->ctls[i].kind == PC_OPEN || r->ctls[i].prominent || !shown) continue;
                    if (ctl_shown(&r->ctls[i])) in_row++;
                    control(i);
                }
            }
        }
    }
}

/* The open list, over the footer. */
static void pop_draw(Tab *t) {
    if (!pop.id) return;
    PickRequest *r = &picker.req;
    PickCtl *c = pop.ctl >= 0 && pop.ctl < r->n_ctls ? &r->ctls[pop.ctl] : NULL;
    int n = c ? c->n_items : r->n_types, pick = -1;
    if ((pop.ctl >= 0 && !c) || n <= 0) { pop.id = 0; return; }
    if (pop.cursor >= n) pop.cursor = n - 1;   /* the app can change a list when it opens */
    float h = 12 + 30.0f * (float)(n < 10 ? n : 10), y = pop.at.y - h - 4;
    if (bare_key_pressed(BARE_KEY_DOWN) && pop.cursor < n - 1) pop.cursor++;
    if (bare_key_pressed(BARE_KEY_UP) && pop.cursor > 0) pop.cursor--;
    if (!pop.fresh && bare_key_pressed(BARE_KEY_ENTER)) pick = pop.cursor;
    bool close = bare_key_pressed(BARE_KEY_ESCAPE);
    bare_stack(.id = BARE_ID("pick_pop_back"), .position = BARE_ABSOLUTE, .width = app.win.x, .height = app.win.y) {
        BareState back = bare_this();
        if (!pop.fresh && (back.clicked || back.right_clicked)) close = true;
        float width = pop.at.w > 240 ? pop.at.w : 240, x = pop.at.x;
        if (x + 460 > app.win.x) x = app.win.x - 468 > 8 ? app.win.x - 468 : 8;
        bare_column(.id = BARE_ID("pick_pop"), .position = BARE_ABSOLUTE, .x = x, .y = y < 8 ? 8 : y, .min_width = width, .max_width = 460,
                    .height = h, .padding = 6, .radius = L.liquid ? 14.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                    .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge,
                    .shadow = L.float_shadow, .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_MENU, .label = c ? "Options" : "File type" }) {
            for (int i = 0; i < n; i++) {
                char label[512];
                bool enabled = !c || ((c->items[i].state & PC_ENABLED) != 0);
                if (c && !(c->items[i].state & PC_VISIBLE)) continue;
                if (c) pick_label(label, sizeof label, c->items[i].label);
                else snprintf(label, sizeof label, "%s", r->types[i].name && r->types[i].name[0] ? r->types[i].name : r->types[i].spec);
                bool on = c ? c->kind == PC_COMBO && c->selected == c->items[i].id : r->index == i + 1;
                bare_row(.id = BARE_IDI("pick_pop_row", (uint32_t)i), .width = BARE_GROW, .height = 30, .pad = { 0, 12, 0, 8 }, .gap = 8,
                         .align = BARE_CENTER, .radius = L.liquid ? 9.0f : 4.0f, .color = i == pop.cursor ? L.hover : BARE_CLEAR,
                         .hover = { .color = L.hover }, .a11y = { .role = BARE_ROLE_MENU_ITEM, .label = label, .checked = on, .disabled = !enabled }) {
                    if (bare_this().clicked && enabled) pick = i;
                    bare_stack(.width = 14, .height = 16, .align = BARE_CENTER, .passthrough = true) { if (on) ui_icon(IC_CHECK, 11, L.accent); }
                    bare_text(label, .font = app.font, .size = 13, .color = enabled ? L.text : L.faint, .nowrap = true, .ellipsis = true);
                }
            }
        }
    }
    pop.fresh = false;
    if (pick >= 0 && c && (c->items[pick].state & (PC_ENABLED | PC_VISIBLE)) != (PC_ENABLED | PC_VISIBLE)) pick = -1;
    if (pick >= 0) {
        pop.id = 0;
        if (!c) { picker_set_type(t, pick + 1); picker_pipe_type(); }
        else {
            uint32_t item = c->items[pick].id;
            ctl_item(c, item);
            if (c->kind == PC_OPEN) { if (picker.replace[0]) picker_replace(t); else picker_accept(t); }
        }
    } else if (close) pop.id = 0;
}

/* The selection is the folder that Up or Back left, not a choice of the user. */
static bool came_back(Tab *t) {
    const char *from = t->pos < t->hist_count ? t->hist[t->pos].focus : "";
    int pos = t->sel.count == 1 && t->focus ? tab_find(t, t->focus) : -1;
    const FsEntry *e = pos >= 0 ? tab_at(t, pos) : NULL;
    return e && from[0] && strlen(from) == (size_t)e->name_len && !memcmp(from, e->name, (size_t)e->name_len);
}

static void footer(Tab *t, bool pressed) {
    static uint64_t prev;
    static unsigned nav;
    static int count;
    static char taken[NAME_MAX_U8];   /* the name in the field came from this item */
    static bool first = true, arrived, chosen;   /* chosen: the user selected something in the list after the last paste */
    Picker *p = &picker;
    bool folder = p->mode == PICK_FOLDER;
    if (taken[0] && !p->edited && nav == t->nav && prev == t->focus && t->sel.count == 1) {   /* the user renamed the selected item */
        int pos = tab_find(t, t->focus);
        const FsEntry *e = pos >= 0 ? tab_at(t, pos) : NULL;
        if (e && (strlen(taken) != (size_t)e->name_len || memcmp(taken, e->name, (size_t)e->name_len))) count = -1;
    }
    if (nav != t->nav || prev != t->focus || count != t->sel.count) {
        if (count > 1 && !t->sel.count && !p->edited && p->mode != PICK_SAVE) p->name[0] = 0;
        if (nav != t->nav) arrived = true;
        p->replace[0] = 0;
        p->error = NULL;
        taken[0] = 0;
        if (t->sel.count) {
            chosen = !(arrived && came_back(t));
            if (p->wildcard[0] && !p->pattern[0]) p->name[0] = 0;
            int pos = t->focus ? tab_find(t, t->focus) : -1;
            if (t->sel.count == 1 && !tab_selected(t, t->focus)) {   /* Ctrl+click took the focus to an item that is not selected */
                pos = -1;
                for (int i = 0; i < tab_count(t) && pos < 0; i++) if (tab_selected(t, tab_at(t, i)->id)) pos = i;
            }
            /* Save: the name of the new file stays when several items are selected, and when Up or Back selects the item that they left
             * (Save must not open that folder again) */
            bool keep = false;
            if (p->mode == PICK_SAVE && p->name[0]) {
                const char *from = arrived && t->pos < t->hist_count ? t->hist[t->pos].focus : "";
                const FsEntry *e = pos >= 0 ? tab_at(t, pos) : NULL;
                keep = t->sel.count > 1 || (e && strlen(from) == (size_t)e->name_len && !memcmp(from, e->name, (size_t)e->name_len));
            }
            if (keep || (t->sel.count > 1 && p->mode == PICK_SAVE)) pos = -1;
            else if (t->sel.count > 1) snprintf(p->name, sizeof p->name, "%d items selected", (int)t->sel.count);
            else if (pos >= 0) {
                const FsEntry *e = tab_at(t, pos);
                if (folder || !fs_is_dir(e)) {
                    snprintf(p->name, sizeof p->name, "%.*s", e->name_len, e->name);
                    snprintf(taken, sizeof taken, "%.*s", e->name_len, e->name);
                } else if (p->mode != PICK_SAVE) p->name[0] = 0;
            }
            arrived = false;
            p->edited = keep;
        } else if (!p->edited && p->mode != PICK_SAVE) p->name[0] = 0;
        nav = t->nav;
        prev = t->focus;
        count = t->sel.count;
    }
    if (!t->sel.count) chosen = false;
    /* The last choice counts. A press can also start a drag to the board: it is a choice only after the release. */
    if (chosen && picker_board_count() && !ui_dnd_active() && !pressed) {
        picker_board_clear();
        chosen = false;
        prev = 0;       /* the name of the selection comes in the next frame */
        count = -1;
        bare_wake();
    }
    if (picker_board_count() && !p->edited) picker_board_name(p->name, sizeof p->name);
    BareId id = BARE_ID("pick_name");
    if (first && p->mode == PICK_SAVE) { bare_focus(id); bare_edit(id, BARE_EDIT_SELECT_ALL); }
    first = false;
    BareBox box = { .padding = 8, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1,
                    .border_color = p->error ? L.danger : bare_focused() == id ? L.accent : L.hairline };
    bare_row(.width = BARE_GROW, .padding = 12, .gap = 14, .align = BARE_CENTER, .color = L.panel) {
    if (picker_board_on()) picker_board_draw(t);
    bare_column(.width = BARE_GROW, .gap = 9) {
        if (p->error) bare_text(p->error, .font = app.font, .size = 13, .color = L.danger);
        completion(t, id);
        bool enter = false;
        bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
            char label[256];
            pick_label(label, sizeof label, p->req.label && p->req.label[0] ? p->req.label : folder ? "Folder" : "File name");
            bare_text(label, .font = app.font, .size = 14, .color = L.text);
            char old[sizeof p->name];
            strcpy(old, p->name);
            BareState field = bare_input(p->name, sizeof p->name, .id = id, .style = &box, .width = BARE_GROW,
                                         .caret = L.accent, .label = label);
            if (strcmp(old, p->name)) {
                p->edited = true;
                picker_board_clear();
                p->error = NULL;
                p->replace[0] = 0;
                picker_pipe_text();
            }
            enter = field.submitted;
        }
        if (p->pipe) controls();
        bare_row(.width = BARE_GROW, .gap = 9, .align = BARE_CENTER) {
            if (p->pipe && !folder && p->req.n_types && !p->wildcard[0]) {
                const PickSpec *now = &p->req.types[p->req.index - 1];
                BareState s = ui_button(BARE_ID("pick_types"), IC_CHEVRON_D, now->name && now->name[0] ? now->name : now->spec, true, false);
                if (s.clicked) pop_open(BARE_ID("pick_types"), s.rect, -1, p->req.index - 1);
            } else if (!folder && ((p->pattern[0] && !p->pipe) || p->wildcard[0])) {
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
            int drop = -1;
            for (int i = 0; p->pipe && i < p->req.n_ctls; i++) {
                if (p->req.ctls[i].kind == PC_OPEN && p->req.ctls[i].n_items) drop = i;
                else if (p->req.ctls[i].prominent) control(i);
            }
            char ok[256], cancel[256];
            pick_label(ok, sizeof ok, p->replace[0] && !p->waiting ? (p->mode == PICK_SAVE ? "Replace" : "Create") :
                       p->req.ok && p->req.ok[0] ? p->req.ok : folder ? "Select folder" : p->mode == PICK_SAVE ? "Save" : "Open");
            pick_label(cancel, sizeof cancel, p->req.cancel && p->req.cancel[0] ? p->req.cancel : "Cancel");
            bool ready = !p->waiting && (!(p->options & PO_OK_WAITS) || p->edited || t->sel.count || picker_board_count());
            if (ui_button(BARE_ID("pick_ok"), 0, ok, ready, true).clicked || (enter && ready)) {
                if (p->replace[0] && p->pipe) picker_replace(t);
                else picker_accept(t);
            }
            if (drop >= 0) {
                BareState s = ui_button_named(BARE_ID("pick_drop"), IC_CHEVRON_D, NULL, "More ways to open", ready, false);
                if (s.clicked && ready) pop_open(BARE_ID("pick_drop"), s.rect, drop, 0);
            }
            if (ui_button(BARE_ID("pick_cancel"), 0, cancel, true, false).clicked) bare_window_close();
        }
    }
    }
}

void picker_frame(void) {
    Tab *t = active_tab();
    if (!t) return;
    picker_pipe_frame(t);
    t = active_tab();
    if (t->mode == VIEW_TREE) t->mode = VIEW_DETAILS;   /* a saved Tree view: the dialog has no map. The saved view stays */
    keys(t);
    bare_stack(.width = app.win.x, .height = app.win.y, .color = L.window, .text_color = L.text) {
        BareState root = bare_this();   /* a press on any part of the window */
        bare_column(.width = BARE_GROW, .height = BARE_GROW, .gap = 5, .padding = L.liquid ? 8.0f : 0.0f) {
            ui_toolbar();
            bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .padding = 4) {
                if (ui_button(BARE_ID("pick_new"), 0, "New folder", t->kind == LOC_DIR, false).clicked)
                    ui_cmd(UC_NEW_FOLDER, t);
                for (int i = 0; i < picker.req.n_places && i < 4; i++) {   /* the places of the app */
                    const char *path = picker.req.places[i], *leaf = strrchr(path, PLAT_SEPC);
                    if (!strncmp(path, "::", 2)) continue;   /* a place of the shell that is no folder of a disk */
                    if (ui_button(BARE_IDI("pick_place", (uint32_t)i), 0, leaf && leaf[1] ? leaf + 1 : path, true, false).clicked) {
                        wchar_t *w = w_dup_u8(path);
                        if (w) tab_go(t, LOC_DIR, w, NULL);
                        free(w);
                    }
                }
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
            footer(t, root.pressed || root.right_pressed);
        }
        ui_overlays();
        pop_draw(t);
    }
}
