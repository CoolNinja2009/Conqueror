/* ui_chrome.c: the tab strip with the window buttons, and the tool bar: Back,
 * Forward, Up, Refresh, the breadcrumb / editable address bar and search.
 *
 * Liquid: tabs float on the desktop with a glass knob that slides to the
 * active one; the tool bar is one glass capsule. Normal: Explorer's tabs in
 * the title bar and a flat tool bar. */
#include "app.h"
#include "icons.h"
#include "remoteview.h"
#include "rpath.h"
#include "ui_commands.h"
#include "ui_git.h"
#include "ui_nexus.h"
#include "ui_persona.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static BareRect tab_rects[MAX_TABS];
static BareRect coder_rect;         /* the Editor tab (ui_coder.c), after the folder tabs */
static BareRect vedit_rect;         /* the Video editor tab (ui_vedit.c), after the Editor tab */
static BareRect dl_rect;            /* the Downloads tab (ui_download.c), the last tab */
static BareRect addr_rect;          /* the address box, for the suggestion popup */
static BareRect search_rect;        /* the search box, for its menu of examples */
static bool field_was_focused;

/* ---- window buttons ------------------------------------------------------------------- */

static void caption_buttons(void) {
    const char *names[3] = { "Minimize", bare_window_maximized() ? "Restore" : "Maximize", "Close" };
    struct { uint32_t glyph; int what; } b[3] = {
        { IC_MIN, 0 }, { bare_window_maximized() ? IC_RESTORE : IC_MAX, 1 }, { IC_CLOSE, 2 } };
    /* Liquid: one capsule of glass with three quiet marks. The mark under the mouse gets its colour. */
    float ch = L.compact ? 24.0f : 32.0f;
    bool quiet = L.glassy || L.sheet;
    bare_row(.height = quiet ? ch : L.liquid ? 32.0f : 40.0f, .gap = L.liquid && !quiet ? 6.0f : 0.0f, .align = BARE_CENTER,
             .radius = L.glassy ? ch / 2 : 0, .glass = L.glassy ? L.glass_knob : (BareGlass){ 0 },
             .border = L.glassy ? 1.0f : 0, .border_color = L.edge) {
        for (int i = 0; i < 3; i++) {
            bool close = b[i].what == 2;
            BareState s = { 0 };
            if (quiet) {
                static const BareColor hue[3] = { { 255, 189, 46, 255 }, { 48, 209, 88, 255 }, { 255, 69, 58, 255 } };
                BareColor c = hue[b[i].what];
                bare_stack(.id = BARE_IDI("cap", i), .width = ch + 4, .height = ch - 2, .radius = ch / 2 - 1, .align = BARE_CENTER,
                           .a11y = { .role = BARE_ROLE_BUTTON, .label = names[b[i].what] },
                           .hover = { .color = c }, .press = { .scale = 0.92f }, .animate = L.fast) {
                    s = bare_this();
                    ui_icon(b[i].glyph, L.compact ? 8.0f : 10.0f, s.hovered ? (close ? BARE_WHITE : BARE_RGB(20, 20, 24)) : L.muted);
                }
            } else if (L.liquid) {
                /* each button has its colour: amber, green, red. At rest a tinted ring and glyph; under the
                 * mouse it fills, so the colour says what it does before the click */
                static const BareColor hue[3] = { { 255, 189, 46, 255 }, { 48, 209, 88, 255 }, { 255, 69, 58, 255 } };
                BareColor c = hue[b[i].what];
                BareColor ring = c, soft = c;
                ring.a = L.dark ? 120 : 150;
                soft.a = L.dark ? 34 : 46;
                bare_stack(.id = BARE_IDI("cap", i), .width = 30, .height = 30, .radius = 15, .align = BARE_CENTER,
                           .a11y = { .role = BARE_ROLE_BUTTON, .label = names[b[i].what] },
                           .glass = L.glass_knob, .color = soft, .border = 1, .border_color = ring,
                           .hover = { .color = BARE_RGBA(c.r, c.g, c.b, 230), .scale = 1.06f },
                           .press = { .scale = 0.9f }, .animate = L.ui) {
                    s = bare_this();
                    BareColor glyph = c;
                    if (!L.dark) glyph = BARE_RGB(c.r * 0.7f, c.g * 0.7f, c.b * 0.7f);
                    ui_icon(b[i].glyph, 10, s.hovered ? (close ? BARE_WHITE : BARE_RGB(20, 20, 24)) : glyph);
                }
            } else {
                bare_stack(.id = BARE_IDI("cap", i), .width = 46, .height = 40, .align = BARE_CENTER,
                           .a11y = { .role = BARE_ROLE_BUTTON, .label = names[b[i].what] },
                           .hover = { .color = close ? BARE_RGB(196, 43, 28) : L.hover },
                           .press = { .color = close ? BARE_RGBA(196, 43, 28, 200) : L.press }, .animate = L.fast) {
                    s = bare_this();
                    ui_icon(b[i].glyph, 10, s.hovered && close ? BARE_WHITE : L.text);
                }
            }
            if (s.clicked) {
                if (b[i].what == 0) bare_window_minimize();
                else if (b[i].what == 1) bare_window_maximize();
                else ui_vedit_window_close();   /* asks first when the edit or a document has changes */
            }
        }
    }
}

/* ---- tabs ---------------------------------------------------------------------------------- */

static void tab_glyph(const Tab *t, bool lit, float size, BareColor c) {
    if (L.part[TP_TAB_ICONS] == 1) {
        uint32_t glyph = t->kind == LOC_HOME ? IC_HOME : t->kind == LOC_THISPC ? IC_PC :
                         t->remote ? IC_NETWORK : t->arc ? IC_ZIP : tab_searching(t) ? IC_SEARCH : IC_FOLDER;
        ui_icon(glyph, size - 1, lit ? L.accent : c);
        return;
    }
    BareImage img = t->kind == LOC_HOME ? icons_window("home", size)
                  : t->kind == LOC_THISPC ? icons_window("pc", size) : icons_for_location(t->path, size);
    if (!img && t->kind == LOC_HOME) { ui_icon(IC_HOME, size - 2, c); return; }
    if (!img && t->kind == LOC_THISPC) { ui_icon(IC_PC, size - 2, c); return; }
    if (img) bare_box(.width = size, .height = size, .image = img);
    else ui_icon(IC_FOLDER, size - 2, c);
}

/* A drag that rests on a tab opens it, as in a browser. This is for all tabs: from Home or This PC, for example, the drag
 * goes on to a folder or a drive. on: the tab is open now. */
static bool drag_rests(BareId id, bool on) {
    if (!ui_dnd_rested(id, on, DND_REST_TAB)) return false;
    ui_dnd_log("a rest opens the tab %08x", (unsigned)id);
    return true;
}

typedef struct TabPick { int close, activate; } TabPick;    /* what the user did with a tab in this frame (-1: nothing) */

/* The surface behind the open tab. */
static void tab_knob(BareId id, BareRect r, BareRect strip) {
    if (r.w <= 0) return;
    if (L.sheet) {      /* a line under the name, as under the names in the list */
        bare_box(.id = id, .position = BARE_ABSOLUTE, .x = r.x - strip.x + 12, .y = r.y - strip.y + r.h - 2,
                 .width = r.w - 24, .height = 1, .color = L.accent, .passthrough = true, .animate_layout = L.slide, .animate = L.ui);
    } else if (L.liquid) {
        bare_box(.id = id, .position = BARE_ABSOLUTE, .x = r.x - strip.x, .y = r.y - strip.y,
                 .width = r.w, .height = r.h, .radius = L.part[TP_TABS] == 1 ? L.r_control - 1 : r.h / 2, .glass = L.glass_knob,
                 .color = L.glassy ? BARE_CLEAR : L.dark ? BARE_RGBA(255, 255, 255, 18) : BARE_RGBA(255, 255, 255, 110),
                 .border = 1, .border_color = L.edge, .shadow = { 0, 5, 16, -5, BARE_RGBA(0, 0, 0, L.dark ? 80 : 40) },
                 .passthrough = true, .animate_layout = L.slide, .animate = L.ui);
    } else {
        bare_box(.id = id, .position = BARE_ABSOLUTE, .x = r.x - strip.x, .y = r.y - strip.y,
                 .width = r.w, .height = r.h + 8, .radius = 8, .color = L.bar, .passthrough = true,
                 .animate_layout = L.fast);
    }
}

/* One folder tab: tab i of app.tabs, as number index of count in its bar. on: it is the one on the screen there. */
static void folder_tab(int i, int index, int count, float tab_w, float h, bool on, TabPick *pick) {
    Tab *t = app.tabs[i];
    bool small = tab_w < 64;        /* only the icon, and on the open tab only the X */
    bool tight = tab_w < 118;       /* no room for the icon, the name and the X: the open tab has no icon, the others have no X */
    BareId tab_id = BARE_IDI("tab", t->uid);
    uint32_t tool_glyph = 0;   /* a tool in place of the folder gives the tab its name and icon */
    const char *tool = ui_tools_tab_title(t, &tool_glyph);
    bool tab_hot = ui_dnd_hot(tab_id);
    bare_row(.id = tab_id, .width = tab_w, .height = h, .pad = { 0, small ? 3.0f : 6.0f, 0, small ? 3.0f : tight ? 8.0f : 12.0f }, .gap = tight ? 6.0f : 8.0f,
             .clip = small, .justify = small ? BARE_CENTER : BARE_START,
             .color = tab_hot ? L.accent_soft : BARE_CLEAR,
             .border = tab_hot ? 1.0f : 0, .border_color = L.accent,
             .a11y = { .role = BARE_ROLE_TAB, .label = tool ? tool : t->title, .selected = on, .index = index,
                       .count = count },
             .align = BARE_CENTER, .radius = L.part[TP_TABS] == 1 ? L.r_control - 1 : L.liquid ? h / 2 : 8,
             .hover = { .color = on ? BARE_CLEAR : L.hover }, .animate = L.fast,
             .animate_layout = L.ui,
             .cursor = BARE_CURSOR_ARROW) {   /* takes the press, also when active: not a window drag */
        BareState s = bare_this();
        if (i < MAX_TABS) tab_rects[i] = s.rect;
        if (s.clicked) pick->activate = i;
        if (s.middle_clicked) pick->close = i;   /* middle-click closes the tab, as in a browser */
        if (t->kind == LOC_DIR && t->path) ui_dnd_zone(tab_id, s.rect, t->path);   /* files dropped on the tab go into its folder */
        else ui_dnd_rest_zone(tab_id, s.rect);
        if (drag_rests(tab_id, on)) pick->activate = i;
        ui_tabdock_tab(i, s);   /* drag: a new place, a new window, or another window */
        if (tight && on) {}      /* the X stands in the place of the icon */
        else if (tool) ui_icon(tool_glyph, L.compact ? 12.0f : 14.0f, on ? L.text : L.muted);
        else tab_glyph(t, on, L.compact ? 14.0f : 16.0f, on ? L.text : L.muted);
        if (!small) bare_text(tool ? tool : t->title, .font = app.font, .size = L.font, .color = on ? L.text : L.muted,
                  .weight = on && L.liquid ? BARE_SEMIBOLD : BARE_REGULAR, .nowrap = true, .ellipsis = true,
                  .shadow = L.text_shadow, .animate = L.fast);
        if (!tight || (on && !small)) bare_box(.width = BARE_GROW);
        bool show_x = on || s.hovered;
        if (!tight || on) bare_stack(.id = BARE_IDI("tab_x", t->uid), .width = 22, .height = 22, .radius = L.liquid ? 11.0f : 4.0f,
                   .a11y = { .role = BARE_ROLE_BUTTON, .label = "Close tab", .keys = on ? "Ctrl+W" : NULL },
                   .align = BARE_CENTER, .opacity = show_x ? 1.0f : BARE_ZERO,
                   .hover = { .color = L.hover }, .press = { .scale = 0.85f }, .animate = L.fast) {
            if (bare_this().clicked) pick->close = i;
            ui_icon(IC_CLOSE, 9, L.muted);
        }
    }
}

/* The tab bar of one pane, when there are two or more. The line under it shows the pane with the focus. */
void ui_pane_tabs(int pane, float w) {
    int list[MAX_TABS], tabs = app_pane_tabs(pane, list);
    const Tab *open = app_pane_tab(pane);
    bool focus = app.pane == pane, close = false;
    float h = L.compact ? 22.0f : L.liquid ? 28.0f : 30.0f, bar = L.compact ? 26.0f : 36.0f, between = L.liquid ? 4.0f : 2.0f;
    float avail = w - 16 - L.btn * (tabs > 1 ? 2 : 1) - between * (float)(tabs + 2);
    float tab_w = tabs ? avail / (float)tabs : 200;
    if (tab_w > (L.compact ? 160 : 200)) tab_w = L.compact ? 160.0f : 200.0f;
    bool over = tab_w < 28;
    if (over) tab_w = 28;
    TabPick pick = { -1, -1 };
    bare_row(.id = BARE_IDI("pane_bar", (uint32_t)pane), .width = BARE_GROW, .height = bar, .pad = { 0, 6, 0, 6 }, .gap = between,
             .align = BARE_CENTER, .color = L.liquid ? BARE_CLEAR : L.chrome) {
        ui_tabdock_bar(pane, bare_this().rect);
        bare_row(.id = BARE_IDI("pane_strip", (uint32_t)pane), .height = bar, .align = L.liquid ? BARE_CENTER : BARE_END, .gap = between,
                 .clip = over, .max_width = over ? fmaxf(28, avail + between * (float)tabs) : 0,
                 .a11y = { .role = BARE_ROLE_TAB_LIST, .label = "Tabs" }) {
            BareRect strip = bare_this().rect;
            for (int k = 0; k < tabs; k++)
                if (app.tabs[list[k]] == open) tab_knob(BARE_IDI("pane_knob", (uint32_t)pane), tab_rects[list[k]], strip);
            for (int k = 0; k < tabs; k++) folder_tab(list[k], k + 1, tabs, tab_w, h, app.tabs[list[k]] == open, &pick);
        }
        if (ui_icon_button(BARE_IDI("pane_new", (uint32_t)pane), IC_ADD, true, "New tab").clicked) {
            ui_focus_pane(pane);
            app_new_tab(LOC_HOME, NULL, true);
        }
        bare_box(.width = BARE_GROW);
        if (tabs > 1) {         /* a pane with one tab closes with the X of that tab */
            BareId id = BARE_IDI("pane_close", (uint32_t)pane);
            bare_stack(.id = id, .width = L.btn, .height = L.btn, .radius = L.liquid ? L.btn / 2 : 4, .align = BARE_CENTER,
                       .a11y = { .role = BARE_ROLE_BUTTON, .label = "Close the pane", .keys = "Ctrl+Shift+W" },
                       .hover = { .color = L.hover }, .press = { .color = L.press }, .animate = L.fast) {
                BareState x = bare_this();
                if (x.clicked) close = true;
                ui_arc_tip(id, x, "Close the pane and its tabs (Ctrl+Shift+W)");
                ui_icon(IC_CLOSE, 9, L.muted);
            }
        }
    }
    bare_box(.width = BARE_GROW, .height = 2, .color = focus ? L.accent : L.hairline, .animate = L.fast);
    if (close) app_pane_close(pane);
    else if (pick.close >= 0) app_close_tab(pick.close);
    else if (pick.activate >= 0) app_activate(pick.activate);
}

/* With two or more panes, each pane has its own tab bar, and the title bar shows a small map of them. When a tool or an editor
 * hides the panes, the tabs of the pane with the focus are here. */
void ui_titlebar(void) {
    TabPick pick = { -1, -1 };
    bool split = app_is_split();
    int list[MAX_TABS], tabs = split && !ui_full_view_shown() ? 0 : app_pane_tabs(app.pane, list);
    bool coder_tab = ui_coder_tab_wanted(), coder_on = ui_coder_shown(), coder_click = false;
    bool vedit_tab = ui_vedit_tab_wanted(), vedit_on = ui_vedit_shown(), vedit_click = false;
    bool dl_tab = ui_download_tab_wanted(), dl_on = ui_download_shown(), dl_click = false, dl_close = false;
    int slots = tabs + (coder_tab ? 1 : 0) + (vedit_tab ? 1 : 0) + (dl_tab ? 1 : 0);
    /* The space for the tabs: without the new tab button, the window buttons and a free part that drags the window. In Liquid
     * the sidebar stands beside the title bar. */
    float avail = app.win.x - (L.liquid ? 200.0f : 230.0f) - (split ? 46.0f : 0);
    if (L.liquid) avail -= 3 * L.gap + (ui_sidebar_visible() ? ui_edge_w(UI_EDGE_SIDEBAR) : 0) + (ui_rail_visible() ? 44 + L.gap : 0);
    avail -= (L.liquid ? 4.0f : 2.0f) * (float)slots;
    float tab_w = slots ? avail / (float)slots : 200;
    if (tab_w > (L.compact ? 160 : 240)) tab_w = L.compact ? 160.0f : 240.0f;
    bool over = tab_w < 28;         /* a narrow window with many tabs: the strip ends before the window buttons */
    if (over) tab_w = 28;
    bool small = tab_w < 64;        /* only the icon, and on the open tab only the X */
    float h = L.compact ? 24.0f : 34.0f;
    if (L.part[TP_TABS] == 1 && tab_w > 198) tab_w = 198;

    bare_row(.id = BARE_ID("titlebar"), .width = BARE_GROW, .height = L.compact ? 26.0f : L.liquid ? 36.0f : 40.0f, .align = BARE_END,
             .pad = { 0, 0, 0, L.liquid ? 2.0f : 8.0f }, .gap = 4, .window_drag = true,
             .color = L.liquid ? BARE_CLEAR : L.chrome) {
        if (split) bare_row(.height = BARE_GROW, .pad = { 0, 4, 0, L.liquid ? 0.0f : 4.0f }, .align = BARE_CENTER) ui_panes_map();
        bare_row(.id = BARE_ID("tabstrip"), .height = L.compact ? 26.0f : L.liquid ? 36.0f : 40.0f, .align = L.liquid ? BARE_CENTER : BARE_END,
                 .a11y = { .role = BARE_ROLE_TAB_LIST, .label = "Tabs" },
                 .gap = L.liquid ? 4.0f : 2.0f, .clip = over, .max_width = over ? fmaxf(28, avail + (L.liquid ? 4.0f : 2.0f) * (float)slots) : 0) {
            BareRect strip = bare_this().rect;
            if (tabs) ui_tabdock_bar(app.pane, strip);
            /* The active tab's surface slides between tabs; declared first so labels sit on it. */
            if (dl_on || vedit_on || coder_on || tabs)
                tab_knob(BARE_ID("tab_knob"), dl_on ? dl_rect : vedit_on ? vedit_rect : coder_on ? coder_rect : tab_rects[app.active < MAX_TABS ? app.active : 0], strip);
            for (int k = 0; k < tabs; k++)
                folder_tab(list[k], k + 1, slots, tab_w, h, list[k] == app.active && !coder_on && !vedit_on && !dl_on, &pick);
            if (coder_tab) {   /* the Editor tab (ui_coder.c): the open documents, after the folder tabs */
                bool dot = ui_coder_unsaved() > 0;
                bare_row(.id = BARE_ID("tab_coder"), .width = tab_w, .height = h, .pad = { 0, small ? 3.0f : 12.0f, 0, small ? 3.0f : 12.0f }, .gap = small ? 2.0f : 8.0f,
                         .clip = small, .justify = small ? BARE_CENTER : BARE_START,
                         .a11y = { .role = BARE_ROLE_TAB, .label = "Editor", .selected = coder_on,
                                   .index = tabs + 1, .count = slots },
                         .align = BARE_CENTER, .radius = L.part[TP_TABS] == 1 ? L.r_control - 1 : L.liquid ? h / 2 : 8,
                         .hover = { .color = coder_on ? BARE_CLEAR : L.hover }, .animate = L.fast, .animate_layout = L.ui) {
                    BareState s = bare_this();
                    coder_rect = s.rect;
                    ui_dnd_rest_zone(BARE_ID("tab_coder"), s.rect);
                    if (s.clicked || drag_rests(BARE_ID("tab_coder"), coder_on)) coder_click = true;
                    ui_icon(IC_DOC, 14, coder_on ? L.text : L.muted);
                    if (!small) bare_text("Editor", .font = app.font, .size = L.font, .color = coder_on ? L.text : L.muted,
                              .weight = coder_on && L.liquid ? BARE_SEMIBOLD : BARE_REGULAR, .nowrap = true,
                              .ellipsis = true, .shadow = L.text_shadow, .animate = L.fast);
                    if (!small) bare_box(.width = BARE_GROW);
                    if (dot) bare_box(.width = 8, .height = 8, .radius = 4, .color = L.accent);   /* changes not saved */
                }
            }
            if (vedit_tab) {   /* the Video editor tab (ui_vedit.c): the edit, after the Editor tab */
                bool dot = ui_vedit_dirty();
                bare_row(.id = BARE_ID("tab_vedit"), .width = tab_w, .height = h, .pad = { 0, small ? 3.0f : 12.0f, 0, small ? 3.0f : 12.0f }, .gap = small ? 2.0f : 8.0f,
                         .clip = small, .justify = small ? BARE_CENTER : BARE_START,
                         .a11y = { .role = BARE_ROLE_TAB, .label = "Video editor", .selected = vedit_on,
                                   .index = tabs + (coder_tab ? 2 : 1), .count = slots },
                         .align = BARE_CENTER, .radius = L.part[TP_TABS] == 1 ? L.r_control - 1 : L.liquid ? h / 2 : 8,
                         .hover = { .color = vedit_on ? BARE_CLEAR : L.hover }, .animate = L.fast, .animate_layout = L.ui) {
                    BareState s = bare_this();
                    vedit_rect = s.rect;
                    ui_dnd_rest_zone(BARE_ID("tab_vedit"), s.rect);
                    if (s.clicked || drag_rests(BARE_ID("tab_vedit"), vedit_on)) vedit_click = true;
                    ui_icon(IC_VIDEO, 14, vedit_on ? L.text : L.muted);
                    if (!small) bare_text("Video editor", .font = app.font, .size = L.font, .color = vedit_on ? L.text : L.muted,
                              .weight = vedit_on && L.liquid ? BARE_SEMIBOLD : BARE_REGULAR, .nowrap = true,
                              .ellipsis = true, .shadow = L.text_shadow, .animate = L.fast);
                    if (!small) bare_box(.width = BARE_GROW);
                    if (dot) bare_box(.width = 8, .height = 8, .radius = 4, .color = L.accent);   /* changes not saved */
                }
            }
            if (dl_tab) {   /* the Downloads tab (ui_download.c): the last tab; its X hides it, the downloads go on */
                bare_row(.id = BARE_ID("tab_download"), .width = tab_w, .height = h, .pad = { 0, small ? 3.0f : 6.0f, 0, small ? 3.0f : 12.0f }, .gap = 8,
                         .clip = small, .justify = small ? BARE_CENTER : BARE_START,
                         .a11y = { .role = BARE_ROLE_TAB, .label = "Downloads", .selected = dl_on, .index = slots,
                                   .count = slots },
                         .align = BARE_CENTER, .radius = L.part[TP_TABS] == 1 ? L.r_control - 1 : L.liquid ? h / 2 : 8,
                         .hover = { .color = dl_on ? BARE_CLEAR : L.hover }, .animate = L.fast, .animate_layout = L.ui) {
                    BareState s = bare_this();
                    dl_rect = s.rect;
                    ui_dnd_rest_zone(BARE_ID("tab_download"), s.rect);
                    if (s.clicked || drag_rests(BARE_ID("tab_download"), dl_on)) dl_click = true;
                    if (!small || !dl_on) ui_icon(IC_DOWNLOAD, 14, dl_on ? L.text : L.muted);
                    if (!small) bare_text("Downloads", .font = app.font, .size = L.font, .color = dl_on ? L.text : L.muted,
                              .weight = dl_on && L.liquid ? BARE_SEMIBOLD : BARE_REGULAR, .nowrap = true,
                              .ellipsis = true, .shadow = L.text_shadow, .animate = L.fast);
                    if (!small) bare_box(.width = BARE_GROW);
                    if (!small || dl_on) bare_stack(.id = BARE_ID("tab_download_x"), .width = 22, .height = 22,
                               .radius = L.liquid ? 11.0f : 4.0f, .a11y = { .role = BARE_ROLE_BUTTON, .label = "Close tab" },
                               .align = BARE_CENTER, .opacity = dl_on || s.hovered ? 1.0f : BARE_ZERO,
                               .hover = { .color = L.hover }, .press = { .scale = 0.85f }, .animate = L.fast) {
                        if (bare_this().clicked) dl_close = true;
                        ui_icon(IC_CLOSE, 9, L.muted);
                    }
                }
            }
        }
        if (tabs && ui_icon_button(BARE_ID("newtab"), IC_ADD, true, "New tab").clicked) app_new_tab(LOC_HOME, NULL, true);
        bare_box(.width = BARE_GROW, .height = 1);   /* empty title bar: drags the window */
        caption_buttons();
    }
    if (pick.close >= 0) app_close_tab(pick.close);
    else if (dl_close) ui_download_close_tab();
    else if (dl_click) ui_download_show(true);   /* it hides the Editor tab and the Video editor tab */
    else if (coder_click) { ui_vedit_show(false); ui_download_show(false); ui_coder_show(true); }
    else if (vedit_click) { ui_download_show(false); ui_vedit_show(true); }   /* it hides the Editor tab */
    else if (pick.activate >= 0) {
        if (coder_on) ui_coder_show(false);   /* a folder tab hides the Editor tab */
        ui_vedit_show(false);                 /* and the Video editor tab; the edit stays */
        ui_download_show(false);              /* and the Downloads tab; the downloads go on */
        app_activate(pick.activate);
    }
}

/* ---- breadcrumbs ---------------------------------------------------------------------------- */

static bool tight;   /* the header has no space for a long trail: the panes beside it are open */
static bool trail;   /* the Liquid header's trail: smaller crumbs under the title */

static bool crumb_middle;   /* the last crumb() call: the segment got a middle-click */
static bool crumb_rest;     /* the last crumb() call: a drag rested on the segment, so its place opens */
static const wchar_t *crumb_open;   /* the open folder: a drop goes there while the drag still is where it opened the folder */

/* dir is the folder that the segment opens (NULL: no drop, but a drag that rests there opens it). */
static bool crumb(BareId id, const char *label, bool last, const wchar_t *dir) {
    bool clicked = false;
    bool here = last && !trail, held = ui_dnd_held();
    bool hot = held ? here && ui_dnd_hot(id) : here ? dir && ui_dnd_hot(id) : ui_dnd_over(id);
    crumb_middle = false;
    crumb_rest = ui_dnd_rested(id, here, DND_REST_TAB);
    bare_row(.id = id, .height = trail || L.compact ? 22.0f : L.liquid ? 28.0f : 26.0f, .pad = { 0, trail ? 6.0f : 7.0f, 0, trail ? 6.0f : 7.0f },
             .a11y = { .role = BARE_ROLE_BUTTON, .help = here ? "Edit the address" : "Go to this folder" },
             .align = BARE_CENTER, .radius = L.liquid ? 14.0f : 4.0f, .hover = { .color = L.hover },
             .color = hot ? L.accent_soft : BARE_CLEAR, .border = hot ? 1.0f : 0, .border_color = L.accent,
             .press = { .color = L.press }, .animate = L.fast) {
        BareState cs = bare_this();
        clicked = cs.clicked;
        crumb_middle = cs.middle_clicked;
        if (held && crumb_open) ui_dnd_zone(id, cs.rect, crumb_open);
        else if (dir) ui_dnd_zone(id, cs.rect, dir);
        else ui_dnd_rest_zone(id, cs.rect);
        bare_text(label, .font = app.font, .size = trail ? 12.0f : L.font, .color = last && !trail ? L.text : L.muted,
                  .nowrap = true, .ellipsis = true, .weight = last && L.liquid && !trail ? BARE_SEMIBOLD : BARE_REGULAR,
                  .shadow = L.text_shadow);
    }
    return clicked;
}

static void path_node(void) {
    if (L.part[TP_CRUMBS] == 0) { ui_icon(IC_CHEVRON_R, 8, L.faint); return; }
    bare_box(.width = 10, .height = 1, .color = L.field_border);
    bare_box(.width = 6, .height = 6, .radius = 3, .color = L.accent, .shadow = {0, 0, 8, 2, L.accent});
}

static void rest_goes(Tab *t, LocKind kind, const wchar_t *path) {
    wchar_t go[ADDR_MAX] = L"";
    if (path) wcscpy(go, path);
    ui_dnd_log("a rest opens the folder %ls", kind == LOC_DIR ? go : kind == LOC_HOME ? L"Home" : L"This PC");
    tab_go(t, kind, kind == LOC_DIR ? go : NULL, NULL);
}

static void breadcrumbs(Tab *t) {
    crumb_open = t->kind == LOC_DIR && !t->remote ? t->path : NULL;
    if (t->kind == LOC_HOME || t->kind == LOC_THISPC) {
        ui_icon(t->kind == LOC_HOME ? IC_HOME : IC_PC, 14, L.muted);
        if (t->kind == LOC_THISPC) {
            if (crumb(BARE_ID("crumb_home"), "Home", false, NULL)) tab_go(t, LOC_HOME, NULL, NULL);
            else if (crumb_rest) { rest_goes(t, LOC_HOME, NULL); return; }
            path_node();
        }
        if (crumb(BARE_ID("crumb_last"), t->title, true, NULL)) app_begin_edit();
        return;
    }
    /* Split the path into (prefix, label) pairs: the root first. */
    static wchar_t prefix[24][ADDR_MAX];
    static char label[24][NAME_MAX_U8];
    int n = 0;
    wchar_t cur[ADDR_MAX];
    wcsncpy(cur, t->path, ADDR_MAX - 1);
    cur[ADDR_MAX - 1] = 0;
    static wchar_t stack[64][ADDR_MAX];   /* a path can pass 260 characters: a cut copy names and opens a wrong folder */
    int depth = 0;
    for (;;) {
        if (depth < 64) {
            wcsncpy(stack[depth], cur, ADDR_MAX - 1);
            stack[depth][ADDR_MAX - 1] = 0;
            depth++;
        }
        wchar_t up[ADDR_MAX];
        if (!path_parent(cur, up, ADDR_MAX)) break;
        wcscpy(cur, up);
    }
    int first = depth > 24 ? depth - 24 : 0;
    for (int i = depth - 1 - first; i >= 0; i--) {   /* the deepest 24: the last one is the open folder */
        wcscpy(prefix[n], stack[i]);
        if (i == depth - 1 && rpath_is_remote(stack[i])) {
            /* the root of a remote location: the name of the server ("me@host"), as the location gives it */
            RemoteView *v = remoteview_of(stack[i], false);
            if (v && v->display[0]) snprintf(label[n], NAME_MAX_U8, "%s", v->display);
            else {
                wchar_t root[ADDR_MAX];
                int r = rpath_root_len(stack[i]);
                const wchar_t *s = wcsstr(stack[i], L"://");
                int from = s ? (int)(s - stack[i]) + 3 : 0;
                int len = r - from;
                if (len > 0 && stack[i][from + len - 1] == L'/') len--;
                wcsncpy(root, stack[i] + from, (size_t)len);
                root[len] = 0;
                u8_from_w(label[n], NAME_MAX_U8, root, -1);
            }
        } else if (i == depth - 1 && path_is_root(stack[i])) {
            label[n][0] = 0;
            Drive d[DRIVES_MAX];
            int dn = shell_drives(d, 26);
            for (int k = 0; k < dn; k++)
                if (plat_path_cmp(d[k].root, stack[i]) == 0) strcpy(label[n], d[k].label);
            if (!label[n][0]) u8_from_w(label[n], NAME_MAX_U8, stack[i], -1);
        } else {
            u8_from_w(label[n], NAME_MAX_U8, path_leaf(stack[i]), -1);
        }
        n++;
    }
    /* Long paths: the last few, after an ellipsis that opens the address for editing. */
    int limit = (L.part[TP_HEADER] == 1) ? (app.win.x < 1200 && !L.compact ? 1 : 3) : L.glassy ? (tight ? 2 : 3) : 5;
    int show_from = n > limit ? n - limit : 0;
    /* the trail under Liquid's title leaves out the folder itself: the title names it */
    int end = trail ? n - 1 : n;
    if (show_from == 0 && t->remote) {
        crumb(BARE_ID("crumb_net"), "Network", false, NULL);   /* remote locations have no page of their own yet */
        if (end > 0) path_node();
    } else if (show_from == 0) {
        if (crumb(BARE_ID("crumb_pc"), W_PC, false, NULL)) tab_go(t, LOC_THISPC, NULL, NULL);
        else if (crumb_rest) { rest_goes(t, LOC_THISPC, NULL); return; }
        if (end > 0) path_node();
    } else {
        if (crumb(BARE_ID("crumb_more"), "\xE2\x80\xA6", false, NULL)) app_begin_edit();
        else if (crumb_rest) { rest_goes(t, LOC_DIR, prefix[show_from - 1]); return; }   /* the nearest folder that is not shown */
        path_node();
    }
    for (int i = show_from; i < end; i++) {
        bool last = i == end - 1;
        bool seg_click = crumb(BARE_IDI("crumb", (uint32_t)i), label[i], last,
                              rpath_is_remote(prefix[i]) ? NULL : prefix[i]);
        if (crumb_rest) { rest_goes(t, LOC_DIR, prefix[i]); return; }
        bool seg_new = crumb_middle || (seg_click && bare_key_down(BARE_KEY_CTRL));   /* middle or Ctrl+click: new tab */
        if (seg_new) {
            wchar_t go[ADDR_MAX];
            wcscpy(go, prefix[i]);
            app_new_tab(LOC_DIR, go, false);
            return;
        }
        if (seg_click) {
            if (last && !trail) { app_begin_edit(); return; }
            wchar_t go[ADDR_MAX];
            wcscpy(go, prefix[i]);
            tab_go(t, LOC_DIR, go, NULL);
            return;
        }
        if (!last) path_node();
    }
}

/* ---- the address field ----------------------------------------------------------------------- */

static const wchar_t *address_workdir(void) { return app.addr_workdir[0] ? app.addr_workdir : NULL; }

static bool is_command(AddrKind k) {
    return k == ADDR_CMD || k == ADDR_CMD_TAIL || k == ADDR_CMD_PREFIX || k == ADDR_EXEC;
}

/* After the folders that complete the text: folders opened lately whose path contains it, or, for a command,
 * commands run before that start with it. */
static void add_recent(Tab *t) {
    app.sugg_recent = app.sugg_count;
    memset(app.sugg_cmd, 0, sizeof app.sugg_cmd);
    if (!app.addr[0]) return;
    bool cmd = is_command(app.cls.kind) || app.addr[0] == '>';
    const char *m[8];
    int n = history_match(cmd ? HIST_COMMAND : HIST_LOCATION, app.addr, cmd, m, 8);
    static wchar_t w[ADDR_MAX];
    for (int i = 0; i < n && app.sugg_count < 6; i++) {
        if (cmd ? !strcmp(m[i], app.addr) : !_stricmp(m[i], app.addr)) continue;   /* what's typed already */
        w_from_u8(w, ADDR_MAX, m[i], -1);
        if (!cmd && t && t->kind == LOC_DIR && t->path && !plat_path_cmp(w, t->path)) continue;   /* here */
        bool dup = false;
        for (int j = 0; j < app.sugg_count && !dup; j++) dup = !plat_path_cmp(app.sugg[j], w);
        if (dup) continue;
        wcscpy(app.sugg[app.sugg_count], w);
        snprintf(app.sugg_u8[app.sugg_count], sizeof app.sugg_u8[0], "%s", m[i]);
        app.sugg_cmd[app.sugg_count] = cmd;
        app.sugg_count++;
    }
}

static void classify_if_changed(Tab *t) {
    if (strcmp(app.addr, app.addr_seen) == 0) return;
    strcpy(app.addr_seen, app.addr);
    static wchar_t w[ADDR_MAX];
    w_from_u8(w, ADDR_MAX, app.addr, -1);
    addr_classify(w, address_workdir(), &app.cls);
    if (app.cls.kind == ADDR_COMMAND || ui_cmdline_on() || ui_progline_on()) {   /* these lines have their own rows */
        app.sugg_count = 0;
        app.sugg_sel = -1;
        return;
    }
    app.sugg_count = addr_suggest(w, address_workdir(), app.sugg, 6);
    for (int i = 0; i < app.sugg_count; i++) u8_from_w(app.sugg_u8[i], ADDR_MAX, app.sugg[i], -1);
    add_recent(t);
    if (app.sugg_sel >= app.sugg_count) app.sugg_sel = -1;
}

/* Enter: exactly once per press. */
static void commit(Tab *t) {
    static wchar_t w[ADDR_MAX];
    w_from_u8(w, ADDR_MAX, app.addr, -1);
    static AddrResult r;
    const wchar_t *cwd = address_workdir();
    addr_classify(w, cwd, &r);
    static wchar_t err[512];
    char msg[600];
    switch (r.kind) {
    case ADDR_EMPTY:
        app_end_edit();
        break;
    case ADDR_FOLDER:
        app_end_edit();
        tab_go(t, LOC_DIR, r.path, NULL);
        break;
    case ADDR_FILE:
    case ADDR_SHELL:
        if (addr_run(&r, cwd, err, 512)) app_end_edit();
        else { u8_from_w(msg, sizeof msg, err, -1); app_toast("%s", msg); }
        break;
    case ADDR_UNRESOLVED:
        if (r.looks_like_path) app_toast(W_OS " can't find \"%s\". Check the spelling and try again.", app.addr);
        break;   /* stays editable: the popup offers Search and Command Prompt */
    default:
        if (r.needs_folder) { app_toast("Select a search result or open a working folder first."); break; }
        if (app.paste_review) {   /* a multi-line paste is reviewed before it runs */
            app.review_open = true;
            snprintf(app.review_text, sizeof app.review_text, "%s", app.addr);
            break;
        }
        if (addr_run(&r, cwd, err, 512)) { history_add(HIST_COMMAND, app.addr); app_end_edit(); }
        else { u8_from_w(msg, sizeof msg, err, -1); app_toast("%s", msg); }
        break;
    }
}

/* Runs the unresolved text as a ">" command (the popup's Run in Command Prompt). */
void ui_run_in_cmd(void);
void ui_run_in_cmd(void) {
    const wchar_t *cwd = address_workdir();
    if (!cwd) { app_toast("Select a search result or open a working folder first."); return; }
    if (app.paste_review) {
        app.review_open = true;
        snprintf(app.review_text, sizeof app.review_text, ">%s", app.addr);
        return;
    }
    static AddrResult r;
    memset(&r, 0, sizeof r);
    r.kind = ADDR_CMD_PREFIX;
    w_from_u8(r.args, ADDR_MAX, app.addr, -1);
    static wchar_t err[512];
    if (addr_run(&r, cwd, err, 512)) {
        char again[ADDR_MAX * 3 + 2];
        snprintf(again, sizeof again, ">%s", app.addr);   /* as it would be typed to run the same way */
        history_add(HIST_COMMAND, again);
        app_end_edit();
    }
    else { char msg[600]; u8_from_w(msg, sizeof msg, err, -1); app_toast("%s", msg); }
}

void ui_review_run(void);
void ui_review_run(void) {
    app.paste_review = false;
    app.review_open = false;
    static wchar_t w[ADDR_MAX], err[512];
    static AddrResult r;
    w_from_u8(w, ADDR_MAX, app.review_text, -1);
    if (ui_cmdline_review_run(active_tab(), app.review_text)) return;   /* ":" commands */
    addr_classify(w, address_workdir(), &r);
    if (addr_run(&r, address_workdir(), err, 512)) { history_add(HIST_COMMAND, app.review_text); app_end_edit(); }
    else { char msg[600]; u8_from_w(msg, sizeof msg, err, -1); app_toast("%s", msg); }
}

static void address_field(Tab *t) {
    classify_if_changed(t);
    bool line = ui_cmdline_on();
    bool cmd = is_command(app.cls.kind) || app.addr[0] == '>' || line;
    if (cmd) {   /* the command indicator: Enter will run this */
        bare_row(.id = BARE_ID("cmd_badge"), .height = 22, .pad = { 0, 8, 0, 6 }, .gap = 5, .align = BARE_CENTER,
                 .radius = 11, .color = L.liquid ? BARE_RGBA(L.accent.r, L.accent.g, L.accent.b, 150) : L.accent) {
            ui_icon(IC_CMD, 11, L.on_accent);
            bare_text(line ? "Command" : app.cls.kind == ADDR_EXEC ? "Run" : "CMD", .font = app.font, .size = 11, .weight = BARE_SEMIBOLD,
                      .color = L.on_accent, .nowrap = true);
        }
    }
    BareBox plain = { .pad = { 0, 4, 0, 4 }, .color = { 0, 0, 0, 0 }, .border = 0 };
    plain.pad.top = plain.pad.bottom = (28 - L.font * 1.3f) / 2;   /* the line centred in 28 px */
    BareTextStyle ts = { .font = app.font, .size = L.font + (L.liquid ? 0.5f : 0), .color = L.text };
    BareState s = bare_input(app.addr, sizeof app.addr, .id = BARE_ID("address"), .label = "Address", .style = &plain, .text_style = &ts,
                             .width = BARE_GROW, .caret = L.accent, .keep_tab = line || ui_progline_on());
    field_was_focused = s.focused;
    if (s.changed) {
        const char *clip = bare_clipboard();
        if (clip && (strchr(clip, '\n') || strchr(clip, '\r'))) {
            char first[256];
            int k = 0;
            while (clip[k] && clip[k] != '\n' && clip[k] != '\r' && k < 255) { first[k] = clip[k]; k++; }
            first[k] = 0;
            if (k > 0 && strstr(app.addr, first)) app.paste_review = true;
        }
        app.sugg_sel = -1;
    }
    if (ui_cmdline_field(t, s)) return;   /* ":" text: its own keys, and Enter */
    if (ui_progline_field(t, s)) return;  /* a program line: Tab, and Enter on a candidate, complete the word */
    if (s.focused && app.sugg_count) {
        int move = bare_key_pressed(BARE_KEY_DOWN) ? 1 : bare_key_pressed(BARE_KEY_UP) ? -1 : 0;
        if (move) {   /* arrows pick a suggestion into the text; they never run anything */
            app.sugg_sel += move;
            if (app.sugg_sel < -1) app.sugg_sel = app.sugg_count - 1;
            if (app.sugg_sel >= app.sugg_count) app.sugg_sel = -1;
            if (app.sugg_sel >= 0) {
                snprintf(app.addr, sizeof app.addr, "%s", app.sugg_u8[app.sugg_sel]);
                strcpy(app.addr_seen, app.addr);
                static wchar_t w[ADDR_MAX];
                w_from_u8(w, ADDR_MAX, app.addr, -1);
                addr_classify(w, address_workdir(), &app.cls);
            }
        }
    }
    if (s.submitted) commit(t);
}

/* ---- the tool bar ------------------------------------------------------------------------------- */

/* The search box's keys: Enter opens the selected (or first) result, Ctrl+Enter its folder, Down moves into
 * the results, Esc clears the box (a second Esc leaves it). The field swallows Enter and Esc, so Enter
 * arrives as submitted and Esc is seen as the key going down while the field had focus. */
static void search_keys(Tab *t, bool had_focus, BareState field) {
    static bool esc_was;
    bool esc = bare_key_down(BARE_KEY_ESCAPE), esc_hit = esc && !esc_was;
    esc_was = esc;
    if (had_focus && esc_hit) {
        if (t->filter[0]) { t->filter[0] = 0; bare_focus(BARE_ID("search")); }
        return;
    }
    /* a search counts as used once it's run with Enter or left with text in it (a result opened, say) */
    if (had_focus && t->filter[0] && (field.submitted || !field.focused)) history_add(HIST_SEARCH, t->filter);
    bool down = had_focus && bare_key_pressed(BARE_KEY_DOWN);
    if ((!field.submitted && !down) || !tab_lists(t) || !t->filter[0] || tab_count(t) == 0) return;
    int p = t->focus ? tab_find(t, t->focus) : -1;
    if (p < 0) {
        p = 0;
        tab_select_none(t);
        t->focus = tab_at(t, 0)->id;
        tab_select(t, t->focus, true);
        t->anchor = 0;
        t->reveal = true;
    }
    if (down) { bare_focus(0); return; }
    if (bare_key_down(BARE_KEY_CTRL) && tab_searching(t)) tab_reveal(t, tab_at(t, p));
    else tab_open_selection(t);
}

/* Names or the text inside files: a small switch at the end of the search box, labelled while it's on. */
static bool refocus_search;   /* the toggle's press blurred the field: give it back before it's built */

static void search_refocus(void) {
    if (!refocus_search) return;
    refocus_search = false;
    bare_focus(BARE_ID("search"));
    bare_edit(BARE_ID("search"), BARE_EDIT_TEXT_END);
}

static void contents_toggle(Tab *t) {
    bool on = t->content;
    bare_row(.id = BARE_ID("contents"), .height = 24, .radius = L.liquid ? 12.0f : 4.0f,
             .a11y = { .role = BARE_ROLE_CHECKBOX, .label = "Search file contents", .checked = on },
             .pad = { 0, on ? 9.0f : 6.0f, 0, on ? 8.0f : 6.0f }, .gap = 5, .align = BARE_CENTER,
             .color = on ? L.sel : BARE_CLEAR, .border = 1, .border_color = on ? L.sel_border : BARE_CLEAR,
             .hover = { .color = on ? L.sel_hover : L.hover }, .animate = L.fast) {
        BareState st = bare_this();
        if (st.clicked) tab_set_content(t, !on);
        /* the field was built earlier this frame, so a focus set now would be dropped: next frame, then */
        if (st.clicked) { refocus_search = true; bare_wake_in(0); }
        ui_icon(IC_DOC, 12, on ? L.text : L.muted);
        if (on) bare_text("Contents", .font = app.font, .size = 12, .color = L.text, .nowrap = true);
    }
}

static void search_placeholder(const Tab *t, char *ph, int cap) {
    if (t->kind == LOC_HOME) snprintf(ph, (size_t)cap, "Search selected folders");
    else if (L.compact && !t->content) snprintf(ph, (size_t)cap, "Search");   /* the field is short, and the path is next to it */
    else snprintf(ph, (size_t)cap, t->content ? "Search inside files in %s" : "Search %s", t->title);
}

/* The focus of the address and search fields, the same in both appearances (ui_toolbar and ui_header). */
static void fields_focus(void) {
    if (app.addr_focus_pending) {
        bare_focus(BARE_ID("address"));
        bare_edit(BARE_ID("address"), BARE_EDIT_SELECT_ALL);
        app.addr_focus_pending = false;
    }
    if (ui_coder_text_focused()) look_focus_ring(RING_FIELD);   /* the text fields do this themselves (ui_input_) */
    /* Leaving the field (Escape, a click elsewhere) restores the breadcrumbs, unless the click was in its popup. */
    if (app.editing && bare_focused() != BARE_ID("address") && !app.suggest_hovered && !app.review_open)
        app_end_edit();
}

void ui_toolbar(void) {
    Tab *t = active_tab();
    if (!t) return;
    fields_focus();

    bool liquid = L.liquid;
    bare_row(.id = BARE_ID("toolbar"), .width = BARE_GROW, .height = liquid ? 50.0f : 48.0f, .radius = liquid ? 25.0f : 0.0f,
             .pad = { 0, liquid ? 8.0f : 8.0f, 0, liquid ? 8.0f : 8.0f }, .gap = liquid ? 4.0f : 4.0f, .align = BARE_CENTER,
             .glass = liquid ? L.glass_bar : (BareGlass){ 0 }, .color = liquid ? L.panel : L.bar,
             .border = liquid ? 1.0f : 0, .border_color = L.edge, .shadow = liquid ? L.float_shadow : (BareShadow){ 0 },
             .animate = L.panel_anim) {
        if (ui_icon_button(BARE_ID("back"), IC_BACK, t->pos > 0, "Back").clicked) { app_end_edit(); tab_back(t); }
        if (ui_icon_button(BARE_ID("fwd"), IC_FORWARD, t->pos + 1 < t->hist_count, "Forward").clicked) {
            app_end_edit();
            tab_forward(t);
        }
        if (ui_icon_button(BARE_ID("up"), IC_UP, t->kind != LOC_HOME, "Up").clicked) { app_end_edit(); tab_up(t); }
        if (ui_icon_button(BARE_ID("refresh"), IC_REFRESH, true, "Refresh").clicked) ui_cmd(UC_REFRESH, t);
        bare_box(.width = 4);

        /* address */
        bare_row(.id = BARE_ID("addrbox"), .width = BARE_GROW, .height = liquid ? 36.0f : 32.0f, .radius = liquid ? 18.0f : 4.0f,
                 .pad = { 0, 6, 0, liquid ? 10.0f : 6.0f }, .gap = 2, .align = BARE_CENTER, .clip = true,
                 .color = L.field, .border = 1,
                 .border_color = app.editing ? L.accent : L.field_border, .animate = L.fast) {
            BareState box = bare_this();
            addr_rect = box.rect;
            if (app.editing) {
                address_field(t);
            } else {
                breadcrumbs(t);
                /* a click on the empty end of the bar edits the path */
                if (bare_box(.id = BARE_ID("addr_empty"), .width = BARE_GROW, .height = 28,
                             .cursor = BARE_CURSOR_TEXT).clicked)
                    app_begin_edit();
                ui_git_branch(t, false);   /* the branch, when the folder is in a git repository (ui_git.c) */
            }
        }
        bare_box(.width = 4);

        /* search: filters this folder as you type, then searches its subfolders (tabs.c) */
        bare_row(.id = BARE_ID("searchbox"), .width = app.win.x > 1000 ? 280.0f : 200.0f, .height = liquid ? 36.0f : 32.0f,
                 .radius = liquid ? 18.0f : 4.0f, .pad = { 0, 6, 0, 12 }, .gap = 8, .align = BARE_CENTER, .clip = true,
                 .color = L.field, .border = 1,
                 .border_color = bare_focused() == BARE_ID("search") ? L.accent : L.field_border, .animate = L.fast) {
            search_rect = bare_this().rect;
            ui_icon(IC_SEARCH, 13, L.muted);
            char ph[NAME_MAX_U8 + 32];
            search_placeholder(t, ph, sizeof ph);
            /* no box of its own; the text's line sits centred in the bar's 28 px */
            BareBox plain = { .color = { 0, 0, 0, 0 }, .border = 0 };
            plain.pad.top = plain.pad.bottom = (28 - L.font * 1.3f) / 2;
            BareTextStyle ts = { .font = app.font, .size = L.font, .color = L.text };
            search_refocus();
            bool had = bare_focused() == BARE_ID("search");
            search_keys(t, had, bare_input(t->filter, sizeof t->filter, .id = BARE_ID("search"), .style = &plain,
                                           .text_style = &ts, .placeholder = ph, .width = BARE_GROW, .caret = L.accent));
            if (t->kind == LOC_DIR) contents_toggle(t);
            if (t->filter[0]) {
                bare_stack(.id = BARE_ID("search_x"), .width = 22, .height = 22, .radius = 11, .align = BARE_CENTER,
                           .a11y = { .role = BARE_ROLE_BUTTON, .label = "Clear search" },
                           .hover = { .color = L.hover }, .animate = L.fast) {
                    if (bare_this().clicked) t->filter[0] = 0;
                    ui_icon(IC_CLOSE, 9, L.muted);
                }
            }
        }
    }
}

/* ---- the suggestion popup (drawn with the overlays, on top of everything) ------------------------- */

static bool popup_row(BareId id, uint32_t glyph, const char *title, const char *detail, bool highlight) {
    bool clicked = false;
    bare_row(.id = id, .width = BARE_GROW, .height = 40, .pad = { 0, 12, 0, 12 }, .gap = 10, .align = BARE_CENTER,
             .radius = L.liquid ? 12.0f : 4.0f, .color = highlight ? L.sel : BARE_CLEAR, .hover = { .color = L.hover },
             .press = { .scale = L.liquid ? 0.98f : 0 }, .animate = L.fast) {
        clicked = bare_this().clicked;
        ui_icon(glyph, 14, L.muted);
        bare_column(.width = BARE_GROW, .gap = 1) {
            bare_text(title, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
            if (detail && detail[0])
                bare_text(detail, .font = app.font, .size = 11, .color = L.muted, .nowrap = true, .ellipsis = true,
                          .shadow = L.text_shadow);
        }
    }
    return clicked;
}

void ui_address_popup(void);
void ui_address_popup(void) {
    Tab *t = active_tab();
    bool show = app.editing && t && (app.cls.kind != ADDR_EMPTY || app.sugg_count || ui_cmdline_on()) && !app.review_open;
    app.suggest_hovered = false;
    if (!show) return;
    bool main_hi = app.sugg_sel < 0 && ui_progline_sel() < 0;   /* Enter does what the first row says */
    char line[ADDR_MAX + 128], detail[ADDR_MAX + 128];
    char p8[ADDR_MAX], a8[ADDR_MAX];
    u8_from_w(p8, sizeof p8, app.cls.path, -1);
    u8_from_w(a8, sizeof a8, app.cls.args, -1);
    char where[ADDR_MAX * 3];
    if (address_workdir()) u8_from_w(where, sizeof where, address_workdir(), -1);
    else snprintf(where, sizeof where, "no working folder");
    /* The address box of Nexus is short: the list gets the width that its text needs, inside the window. */
    float room = bare_window_size().x - addr_rect.x - 12, wide = addr_rect.w < 460 ? 460 : addr_rect.w;
    if (wide > room) wide = room > addr_rect.w ? room : addr_rect.w;
    bare_column(.id = BARE_ID("addr_popup"), .position = BARE_ABSOLUTE, .x = addr_rect.x,
                .y = addr_rect.y + addr_rect.h + 6, .width = wide, .padding = 6, .gap = 2,
                .radius = L.liquid ? 18.0f : 6.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,
                .shadow = L.float_shadow, .animate = L.ui) {
        app.suggest_hovered = bare_this().hovered;
        if (ui_cmdline_on()) { ui_cmdline_popup(t); goto done; }
        switch (app.cls.kind) {
        case ADDR_FOLDER:
            snprintf(line, sizeof line, "Open %s", p8);
            popup_row(BARE_ID("pop_main"), IC_FOLDER, line, "Enter", main_hi);
            break;
        case ADDR_FILE:
            snprintf(line, sizeof line, "Open %s", p8);
            popup_row(BARE_ID("pop_main"), IC_OPEN, line, "with its default app", main_hi);
            break;
        case ADDR_SHELL:
            snprintf(line, sizeof line, "Open %s", p8);
            popup_row(BARE_ID("pop_main"), IC_OPEN, line, "through " W_OS, main_hi);
            break;
        case ADDR_CMD:
            snprintf(detail, sizeof detail, "in %s", where);
            popup_row(BARE_ID("pop_main"), IC_CMD, "Open " W_SHELL, detail, main_hi);
            break;
        case ADDR_CMD_TAIL:
            snprintf(line, sizeof line, "cmd.exe %s", a8);
            snprintf(detail, sizeof detail, "%s  \xC2\xB7  in %s", app.cls.keep_open ? "keeps the window open" : "closes when done", where);
            popup_row(BARE_ID("pop_main"), IC_CMD, line, detail, main_hi);
            break;
        case ADDR_CMD_PREFIX:
            snprintf(line, sizeof line, "Run in " W_SHELL ": %s", a8);
            snprintf(detail, sizeof detail, "in %s", where);
            popup_row(BARE_ID("pop_main"), IC_CMD, line, detail, main_hi);
            break;
        case ADDR_EXEC: {   /* "Run ffmpeg -i clip.mp4", and where the program is */
            const char *leaf = strrchr(p8, PLAT_SEPC);
            char name[260];
            snprintf(name, sizeof name, "%s", leaf ? leaf + 1 : p8);
            char *dot = strrchr(name, '.');
            if (dot && (!_stricmp(dot, ".exe") || !_stricmp(dot, ".com"))) *dot = 0;   /* as it is typed */
            snprintf(line, sizeof line, "Run %s%s%s", name, a8[0] ? " " : "", a8);
            snprintf(detail, sizeof detail, "%s  \xC2\xB7  in %s", p8, where);
            popup_row(BARE_ID("pop_main"), IC_CMD, line, detail, main_hi);
            break;
        }
        case ADDR_UNRESOLVED: {
            snprintf(line, sizeof line, "Search %s for \"%s\"", t->title, app.addr);
            if (popup_row(BARE_ID("pop_search"), IC_SEARCH, line, "filters this folder", false)) {
                snprintf(t->filter, sizeof t->filter, "%s", app.addr);
                app_end_edit();
            }
            snprintf(line, sizeof line, "Run in " W_SHELL ": %s", app.addr);
            if (popup_row(BARE_ID("pop_cmd"), IC_CMD, line, where, false)) ui_run_in_cmd();
            break;
        }
        default:
            break;
        }
        ui_progline_popup(t);   /* candidates for the word at the end of a program line */
        for (int i = 0; i < app.sugg_count; i++) {
            const char *note = i < app.sugg_recent ? NULL : app.sugg_cmd[i] ? "Run before" : "Recent";
            if (popup_row(BARE_IDI("pop_sugg", (uint32_t)i), app.sugg_cmd[i] ? IC_CMD : IC_FOLDER, app.sugg_u8[i],
                          note, i == app.sugg_sel)) {
                if (app.sugg_cmd[i]) {   /* into the field, to run with Enter: history never runs by itself */
                    snprintf(app.addr, sizeof app.addr, "%s", app.sugg_u8[i]);
                    bare_focus(BARE_ID("address"));
                    bare_edit(BARE_ID("address"), BARE_EDIT_TEXT_END);
                } else {
                    app_end_edit();
                    tab_go(t, LOC_DIR, app.sugg[i], NULL);
                }
                break;
            }
        }
    done:;
    }
}

/* ---- the search menu: what can be typed, while the box is empty -------------------------------------- */

typedef struct Example { const char *text, *what; } Example;

static const Example name_examples[] = {
    { "ext:pdf", "PDFs" },
    { "size:>100mb", "Files over 100 MB" },
    { "date:week", "Changed in the last 7 days" },
    { "\"annual report\"", "A phrase, as typed" },
    { "report -draft", "report, but not draft" },
    { "folder:", "Only folders, or file: for files" },
    { "regex:^img_\\d+", "A regular expression" },
};
static const Example content_examples[] = {
    { "TODO", "Files with TODO in their text" },
    { "regex:TODO|FIXME", "A regular expression, in ripgrep's syntax" },
};

void ui_search_menu(void);
void ui_search_menu(void) {
    static bool hovered;
    Tab *t = active_tab();
    bool focused = bare_focused() == BARE_ID("search");
    bool show = t && !t->filter[0] && !app.editing && !app.menu && (focused || hovered) &&
                search_rect.w > 0;
    if (!show) { hovered = false; return; }
    bool content = t->content && t->kind == LOC_DIR;
    const Example *ex = content ? content_examples : name_examples;
    int n = content ? (int)countof(content_examples) : (int)countof(name_examples);
    float w = search_rect.w < 360 ? 360 : search_rect.w;
    bare_column(.id = BARE_ID("search_menu"), .position = BARE_ABSOLUTE, .x = search_rect.x + search_rect.w - w,
                .y = search_rect.y + search_rect.h + 6, .width = w, .padding = 6, .gap = 0,
                .radius = L.liquid ? 18.0f : 6.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,
                .shadow = L.float_shadow, .animate = L.ui) {
        hovered = bare_this().hovered;
        const char *recent[4];
        int rn = history_match(HIST_SEARCH, NULL, false, recent, 4);
        if (rn) {
            bare_row(.width = BARE_GROW, .pad = { 4, 10, 4, 10 }) {
                bare_text("Recent searches", .font = app.font, .size = 11, .weight = BARE_SEMIBOLD, .color = L.faint,
                          .nowrap = true);
            }
            for (int i = 0; i < rn; i++) {
                bare_row(.id = BARE_IDI("search_recent", (uint32_t)i), .width = BARE_GROW, .height = 30,
                         .pad = { 0, 10, 0, 10 }, .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? 10.0f : 4.0f,
                         .hover = { .color = L.hover }, .press = { .scale = L.liquid ? 0.98f : 0 }, .animate = L.fast) {
                    if (bare_this().clicked) {
                        snprintf(t->filter, sizeof t->filter, "%s", recent[i]);
                        refocus_search = true;
                        bare_wake_in(0);
                    }
                    ui_icon(IC_HISTORY, 12, L.muted);
                    bare_text(recent[i], .font = app.font, .size = 12, .color = L.text, .nowrap = true, .ellipsis = true);
                }
            }
            bare_row(.width = BARE_GROW, .pad = { 4, 6, 4, 6 }) { bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline); }
        }
        bare_row(.width = BARE_GROW, .pad = { 4, 10, 4, 10 }) {
            bare_text(content ? "Search inside files" : t->kind == LOC_HOME ? "Search selected folders" : "Try",
                      .font = app.font, .size = 11, .weight = BARE_SEMIBOLD, .color = L.faint, .nowrap = true);
        }
        for (int i = 0; i < n; i++) {
            bare_row(.id = BARE_IDI("search_ex", (uint32_t)i), .width = BARE_GROW, .height = 30, .pad = { 0, 10, 0, 10 },
                     .gap = 12, .align = BARE_CENTER, .radius = L.liquid ? 10.0f : 4.0f, .hover = { .color = L.hover },
                     .press = { .scale = L.liquid ? 0.98f : 0 }, .animate = L.fast) {
                if (bare_this().clicked) {   /* the field lost focus to this press: it gets it back next frame */
                    snprintf(t->filter, sizeof t->filter, "%s", ex[i].text);
                    refocus_search = true;
                    bare_wake_in(0);
                }
                bare_row(.width = 140) {
                    bare_text(ex[i].text, .font = app.font, .size = 12, .weight = BARE_SEMIBOLD, .color = L.text,
                              .nowrap = true);
                }
                bare_row(.width = BARE_GROW) {
                    bare_text(ex[i].what, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true);
                }
            }
        }
        bare_row(.width = BARE_GROW, .pad = { 4, 6, 4, 6 }) { bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline); }
        const char *hint = t->kind == LOC_HOME ? "Include in global search is in each folder's menu"
                         : content           ? "The page button switches back to names"
                                             : "Ctrl+Shift+F searches the folders you included";
        bare_row(.width = BARE_GROW, .pad = { 2, 10, 4, 10 }) {
            bare_text(hint, .font = app.font, .size = 11, .color = L.faint, .nowrap = true, .ellipsis = true);
        }
    }
}

/* ---- Liquid: the folder header -----------------------------------------------------------------------
 *
 * Liquid doesn't have a tool bar. The open folder is named at the top of its panel in large type, with
 * the way back to it as a trail of small crumbs and the counts beside them. Navigation sits in a small
 * glass capsule to its left, search in a pill to its right. A click on the title, Ctrl+L or Alt+D turns
 * the title into the address field (the same field, rules and popup as Normal's bar). */


static void nav_capsule(Tab *t) {
    bare_row(.id = BARE_ID("nav"), .height = L.ctl, .pad = { 0, 3, 0, 3 }, .gap = 0, .align = BARE_CENTER, .radius = L.ctl / 2,
             .glass = L.glass_knob, .color = L.glassy || L.sheet ? BARE_CLEAR : L.dark ? BARE_RGBA(255, 255, 255, 10) : BARE_RGBA(255, 255, 255, 120),
             .border = 1, .border_color = L.sheet ? BARE_CLEAR : L.edge, .animate = L.ui) {
        if (ui_icon_button(BARE_ID("back"), IC_BACK, t->pos > 0, "Back").clicked) { app_end_edit(); tab_back(t); }
        if (ui_icon_button(BARE_ID("fwd"), IC_FORWARD, t->pos + 1 < t->hist_count, "Forward").clicked) {
            app_end_edit();
            tab_forward(t);
        }
        if (ui_icon_button(BARE_ID("up"), IC_UP, t->kind != LOC_HOME, "Up").clicked) { app_end_edit(); tab_up(t); }
        if (ui_icon_button(BARE_ID("refresh"), IC_REFRESH, true, "Refresh").clicked) ui_cmd(UC_REFRESH, t);
    }
}

static void search_pill(Tab *t, float w) {
    bool focused = bare_focused() == BARE_ID("search");
    bare_row(.id = BARE_ID("searchbox"), .width = focused || t->filter[0] ? w + 60 : w, .height = L.ctl, .radius = L.ctl / 2,
             .pad = { 0, L.compact ? 3.0f : 8.0f, 0, L.compact ? 9.0f : 14.0f }, .gap = L.compact ? 5.0f : 8.0f, .align = BARE_CENTER, .clip = true,
             .glass = L.glassy ? L.glass_knob : (BareGlass){ 0 }, .color = L.glassy ? BARE_CLEAR : L.field,
             .border = 1, .border_color = focused ? L.accent : L.glassy ? L.edge : L.field_border,
             .shadow = L.search_glow.a ? (BareShadow){ 0, 0, 16, 0, L.search_glow } : (BareShadow){0},
             .animate = L.fast, .animate_layout = L.ui) {
        search_rect = bare_this().rect;
        ui_icon(IC_SEARCH, L.compact ? 11.0f : 13.0f, focused ? L.accent : L.muted);
        char ph[NAME_MAX_U8 + 32];
        search_placeholder(t, ph, sizeof ph);
        BareBox plain = { .color = { 0, 0, 0, 0 }, .border = 0 };
        plain.pad.top = plain.pad.bottom = (28 - L.font * 1.3f) / 2;
        BareTextStyle ts = { .font = app.font, .size = L.font, .color = L.text };
        search_refocus();
        bool had = bare_focused() == BARE_ID("search");
        search_keys(t, had, bare_input(t->filter, sizeof t->filter, .id = BARE_ID("search"), .style = &plain,
                                       .text_style = &ts, .placeholder = ph, .width = BARE_GROW, .caret = L.accent));
        if (t->kind == LOC_DIR) contents_toggle(t);
        if (t->filter[0]) {
            bare_stack(.id = BARE_ID("search_x"), .width = 24, .height = 24, .radius = 12, .align = BARE_CENTER,
                       .a11y = { .role = BARE_ROLE_BUTTON, .label = "Clear search" },
                       .color = L.hover, .hover = { .color = L.press }, .animate = L.fast) {
                if (bare_this().clicked) t->filter[0] = 0;
                ui_icon(IC_CLOSE, 9, L.text);
            }
        }
    }
}

/* Liquid: the field while the address is edited, in the header or above a full view. */
static void address_box(Tab *t) {
    bare_row(.id = BARE_ID("addrbox"), .width = BARE_GROW, .height = L.ctl, .radius = L.ctl / 2,
             .pad = { 0, 8, 0, 12 }, .gap = 4, .align = BARE_CENTER, .clip = true, .color = L.field,
             .border = 1, .border_color = L.accent, .animate = L.fast) {
        addr_rect = bare_this().rect;
        address_field(t);
    }
}

/* Liquid: a full view (Clean, the Editor, ...) hides the header. The field then shows above the view. */
void ui_address_strip(void) {
    Tab *t = active_tab();
    if (!t) return;
    fields_focus();   /* also when no edit is on: it gives the focus and ends an edit that lost it */
    if (app.editing) address_box(t);
}

void ui_header(void) {
    Tab *t = active_tab();
    if (!t) return;
    fields_focus();
    char summary[256];
    ui_summary(t, summary, sizeof summary);
    bare_row(.id = BARE_ID("folder_header"), .width = BARE_GROW, .pad = { L.compact ? 5.0f : L.glassy ? 10.0f : 16.0f, L.compact ? 6.0f : L.glassy ? 10.0f : 16.0f, L.compact ? 3.0f : L.glassy ? 4.0f : 10.0f, L.compact ? 6.0f : L.glassy ? 10.0f : 18.0f },
             .gap = L.compact ? 6.0f : 14.0f, .align = BARE_START) {
        nav_capsule(t);
        bare_column(.width = BARE_GROW, .gap = 2) {
            if (app.editing) {
                address_box(t);
            } else if ((L.part[TP_HEADER] == 1)) {
                bare_row(.id = BARE_ID("title"), .height = L.ctl, .width = BARE_GROW, .align = BARE_CENTER, .clip = true) {
                    addr_rect = bare_this().rect;
                    breadcrumbs(t);
                    if ((L.glassy || L.sheet) && bare_box(.id = BARE_ID("addr_empty"), .width = BARE_GROW, .height = L.ctl, .cursor = BARE_CURSOR_TEXT).clicked)
                        app_begin_edit();   /* the empty end of the path edits it, as in Normal */
                    if (t->kind == LOC_DIR && !(app.preview && app.win.x >= 900)) ui_git_branch(t, true);
                }
            } else {
                /* the title: a click edits the location */
                bare_row(.id = BARE_ID("title"), .height = L.ctl, .pad = { 0, 10, 0, 4 }, .gap = L.glassy ? 8.0f : 10.0f, .align = BARE_CENTER,
                         .radius = 12, .hover = { .color = L.hover }, .cursor = BARE_CURSOR_TEXT, .animate = L.fast) {
                    BareState s = bare_this();
                    addr_rect = s.rect;
                    tab_glyph(t, true, L.glassy ? 22.0f : 26.0f, L.text);
                    const char *title = t->kind == LOC_HOME ? "Home" : t->title;
                    bare_text(title, .font = app.display, .size = L.glassy ? L.title : 27.0f, .color = L.text, .letter_spacing = -0.2f,
                              .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
                    if (s.clicked) app_begin_edit();
                }
            }
            tight = L.glassy && app.win.x - (app.preview || app.details ? 310 : 0) - (ui_sidebar_visible() ? 250 : 0) < 900;
            if (!(L.part[TP_HEADER] == 1)) bare_row(.id = BARE_ID("trail"), .width = BARE_GROW, .height = 22, .gap = 0, .align = BARE_CENTER,
                     .clip = true, .opacity = app.editing ? 0.35f : 1.0f, .animate = L.fast) {
                if (t->kind == LOC_DIR) {
                    trail = true;
                    breadcrumbs(t);
                    trail = false;
                    bare_text("\xC2\xB7", .font = app.font, .size = 12, .color = L.faint, .nowrap = true);
                    bare_box(.width = 6);
                }
                bare_text(summary, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true,
                          .shadow = L.text_shadow);
                if (t->kind == LOC_DIR && !app.editing) {   /* the git branch (ui_git.c) */
                    bare_box(.width = 8);
                    ui_git_branch(t, true);
                }
                if (!app.editing && app.win.x >= 900 && !tight) {     /* Liquid has no status line: "Programmer 71%" is here */
                    bare_box(.width = BARE_GROW);
                    ui_persona_chip();
                }
            }
        }
        search_pill(t, L.compact ? 150.0f : (L.part[TP_HEADER] == 1) && app.win.x < 1200 ? 150.0f : app.win.x > 1100 ? 240.0f : 180.0f);
        if ((L.glassy || L.sheet) && L.part[TP_DOCK] == 2) {   /* no dock: its More button is here, with the sort and the view in it */
            BareState m = { 0 };
            bare_stack(.width = L.ctl, .height = L.ctl, .radius = L.ctl / 2, .align = BARE_CENTER, .glass = L.glass_knob,
                       .border = 1, .border_color = L.sheet ? BARE_CLEAR : L.edge)
                m = ui_icon_button(BARE_ID("cmd_more"), IC_MORE, true, "More");
            if (m.clicked) ui_more_menu(m.rect);
        }
    }
}
