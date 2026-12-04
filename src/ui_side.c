/* ui_side.c: the navigation pane. Home, pinned folders (the known folders
 * until pinning arrives with persistence), This PC and its drives, Network.
 * A selection surface slides to the current location (glass in Liquid). */
#include "app.h"

#include <stdio.h>
#include <string.h>

typedef struct Item {
    BareId id;
    LocKind kind;
    const wchar_t *path;
    const char *label;
    uint32_t glyph;
    BareImage image;
    float indent;
    bool enabled;
    float used;                     /* drives: 0..1 full (-1: not a drive, or unknown) */
} Item;

static BareRect item_rects[48];

static bool here(const Tab *t, const Item *it) {
    if (!t || t->kind != it->kind) return false;
    if (it->kind != LOC_DIR) return true;
    return t->path && it->path && _wcsicmp(t->path, it->path) == 0;
}

static void section(const char *label) {
    bare_row(.width = BARE_GROW, .pad = { L.liquid ? 12.0f : 10.0f, 12, 4, 12 }) {
        bare_text(label, .font = app.font, .size = 11, .weight = BARE_SEMIBOLD, .color = L.faint, .nowrap = true,
                  .transform = L.liquid ? BARE_UPPERCASE : BARE_TRANSFORM_NONE, .letter_spacing = L.liquid ? 0.6f : 0,
                  .shadow = L.text_shadow);
    }
}

static bool item(const Item *it, int index, bool selected) {
    bool clicked = false;
    bare_row(.id = it->id, .width = BARE_GROW, .height = L.side_row_h, .pad = { 0, 10, 0, 12 + it->indent }, .gap = 10,
             .align = BARE_CENTER, .radius = L.liquid ? L.side_row_h / 2 : 4,
             .hover = { .color = selected ? BARE_CLEAR : L.hover }, .press = { .scale = L.liquid ? 0.97f : 0 },
             .cursor = it->enabled ? BARE_CURSOR_DEFAULT : BARE_CURSOR_NOT_ALLOWED, .animate = L.fast) {
        BareState s = bare_this();
        if (index < 48) item_rects[index] = s.rect;
        clicked = s.clicked && it->enabled;
        if (it->image) bare_box(.width = 18, .height = 18, .image = it->image);
        else ui_icon(it->glyph, 15, it->enabled ? (selected && L.liquid ? L.text : L.muted) : L.faint);
        bare_column(.width = BARE_GROW, .gap = 4) {
            bare_text(it->label, .font = app.font, .size = L.font, .nowrap = true, .ellipsis = true,
                      .color = it->enabled ? L.text : L.faint, .weight = selected && L.liquid ? BARE_SEMIBOLD : BARE_REGULAR,
                      .shadow = L.text_shadow);
            if (L.liquid && it->used >= 0) {   /* how full the drive is, at a glance */
                BareColor fill = it->used > 0.9f ? L.danger : L.accent;
                bare_row(.width = BARE_GROW, .height = 3, .radius = 1.5f, .color = L.hover) {
                    bare_box(.width = BARE_PERCENT(it->used * 100), .height = 3, .radius = 1.5f, .color = fill);
                }
            }
        }
    }
    return clicked;
}

void ui_sidebar(void) {
    Tab *t = active_tab();
    bool show = app.sidebar && app.win.x >= 820;
    float w = L.liquid ? 236.0f : 224.0f;
    static Drive drives[26];
    int dn = shell_drives(drives, 26);

    Item items[48];
    int n = 0;
    items[n++] = (Item){ BARE_ID("side_home"), LOC_HOME, NULL, "Home", IC_HOME, 0, 0, true, -1 };
    int pinned_from = n;
    for (int i = 0; i < app.place_count && n < 40; i++)
        items[n++] = (Item){ BARE_IDI("side_place", (uint32_t)i), LOC_DIR, app.places[i].path, app.places[i].name,
                             app.places[i].glyph, shell_path_icon(app.places[i].path, false), 0, true, -1 };
    int pc_from = n;
    items[n++] = (Item){ BARE_ID("side_pc"), LOC_THISPC, NULL, "This PC", IC_PC, 0, 0, true, -1 };
    for (int i = 0; i < dn && n < 46; i++)
        items[n++] = (Item){ BARE_IDI("side_drive", (uint32_t)i), LOC_DIR, drives[i].root, drives[i].label, IC_DRIVE,
                             shell_drive_icon(drives[i].root, false), 14, drives[i].ready || drives[i].type == 4,
                             drives[i].total ? 1.0f - (float)((double)drives[i].free / (double)drives[i].total) : -1.0f };
    int net_from = n;
    items[n++] = (Item){ BARE_ID("side_net"), LOC_HOME, NULL, "Network", IC_NETWORK, 0, 0, false, -1 };

    int sel = -1;
    for (int i = 0; i < n && sel < 0; i++)
        if (i != net_from && here(t, &items[i])) sel = i;

    bare_column(.id = BARE_ID("sidebar"), .width = show ? w : BARE_ZERO, .height = BARE_GROW, .clip = true,
                .radius = L.radius, .glass = L.liquid && show ? L.glass_panel : (BareGlass){ 0 },
                .color = L.liquid ? (show ? L.panel : BARE_CLEAR) : L.side,
                .border = L.liquid && show ? 1.0f : 0, .border_color = L.hairline,
                .shadow = L.liquid && show ? L.float_shadow : (BareShadow){ 0 },
                .animate = L.panel_anim, .animate_layout = L.panel_anim) {
        if (L.liquid) {
            /* the wordmark; like the tab strip beside it, it drags the window */
            bare_row(.id = BARE_ID("brand"), .width = w, .height = 54, .pad = { 0, 14, 0, 16 }, .gap = 10,
                     .align = BARE_CENTER, .window_drag = true) {
                BareImage brand = shell_brand();
                /* radius: the tile's own rounding, so its shadow is rounded too and not a square */
                if (brand) bare_box(.width = 30, .height = 30, .radius = 8, .image = brand,
                                    .shadow = { 0, 3, 10, -3, BARE_RGBA(0, 0, 0, L.dark ? 90 : 45) });
                else bare_stack(.width = 30, .height = 30, .radius = 10, .align = BARE_CENTER, .glass = L.glass_knob,
                           .color = L.dark ? BARE_RGBA(255, 255, 255, 16) : BARE_RGBA(255, 255, 255, 140),
                           .border = 1, .border_color = L.hairline, .shadow = { 0, 4, 12, -2, BARE_RGBA(0, 0, 0, 60) }) {
                    ui_icon(IC_FOLDER, 14, L.accent);
                }
                bare_text("BareSplorer", .font = app.font, .size = 15, .weight = BARE_SEMIBOLD, .color = L.text,
                          .nowrap = true, .shadow = L.text_shadow);
            }
        }
        bare_column(.id = BARE_ID("side_scroll"), .width = w, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                    .pad = { L.liquid ? 0.0f : 6.0f, 8, 10, 8 }, .gap = L.liquid ? 2.0f : 1.0f) {
            BareRect col = bare_this().rect;
            BareVec2 sc = bare_this().scroll;
            /* the selection surface, behind the items: it slides when the location changes */
            if (sel >= 0 && item_rects[sel].w > 0) {
                BareRect r = item_rects[sel];
                bare_box(.id = BARE_ID("side_knob"), .position = BARE_ABSOLUTE, .x = r.x - col.x,
                         .y = r.y - col.y + sc.y, .width = r.w, .height = r.h, .radius = L.liquid ? r.h / 2 : 4,
                         .glass = L.liquid ? L.glass_knob : (BareGlass){ 0 },
                         .color = L.liquid ? BARE_RGBA(L.accent.r, L.accent.g, L.accent.b, L.dark ? 70 : 60) : L.sel,
                         .border = L.liquid ? 1.0f : 0, .border_color = L.sel_border, .passthrough = true,
                         .animate_layout = L.slide, .animate = L.ui);
            }
            for (int i = 0; i < n; i++) {
                if (i == pinned_from) section("Pinned");
                if (i == pc_from) section("Devices");
                if (i == net_from) bare_box(.height = 6);
                if (item(&items[i], i, i == sel)) {
                    app_end_edit();
                    if (t) tab_go(t, items[i].kind, items[i].path, NULL);
                }
            }
        }
    }
    if (show && !L.liquid) bare_box(.width = 1, .height = BARE_GROW, .color = L.hairline);
}
