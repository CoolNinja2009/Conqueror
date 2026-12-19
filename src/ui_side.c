/* ui_side.c: the navigation pane. Home, Recent (a section that opens and closes, with the folders opened last from
 * history.c; open at the first start), pinned folders (pins.c: the known folders until the user changes
 * the list), This PC and its drives, Network.
 * A selection surface slides to the current location (glass in Liquid). */
#include "app.h"
#include "ui_commands.h"
#include "ui_safety.h"
#include "ui_plugins.h"
#include "icons.h"
#include "ui_tags.h"
#include "db.h"
#include "rpath.h"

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
    bool pinned;
    int expander;                   /* a section that opens and closes: 1 closed, 2 open (0: not one) */
    const char *help;               /* the full path, for a row that shows only the name */
    int pin;                        /* a pinned folder: its place + 1 (0: not one) */
    bool drag;                      /* the folder can be dragged (to the Pinned section) */
    bool bin;                       /* the Recycle Bin: a drop deletes */
} Item;

static BareRect pinned_head;        /* the Pinned section label, last frame */

#define SIDE_MAX 80
static BareRect item_rects[SIDE_MAX];

/* ---- Recent: the folders opened last ---- */

#define RECENT_SHOW 8

static struct {
    int n;
    wchar_t path[RECENT_SHOW][ADDR_MAX];
    char name[RECENT_SHOW][NAME_MAX_U8], full[RECENT_SHOW][NAME_MAX_U8];
    const char *head;               /* the newest history entry when the list was made */
    int count;
    double at;
} R;
static int recent_open = -1;        /* -1: not read from the settings yet */

/* The list changes when the history changes, and each 3 s (a folder that was deleted goes). Drive roots are left out
 * (Devices lists the drives), and so are remote locations. A folder on this PC must still exist; a network share is
 * not checked, as a check can wait for the network. */
static void recent_update(void) {
    const char *head = history_at(HIST_LOCATION, 0);
    int count = history_count(HIST_LOCATION);
    double now = bare_time();
    if (head == R.head && count == R.count && now - R.at < 3.0) return;
    R.head = head;
    R.count = count;
    R.at = now;
    R.n = 0;
    for (int i = 0; i < count && R.n < RECENT_SHOW; i++) {
        const char *v = history_at(HIST_LOCATION, i);
        wchar_t *p = R.path[R.n];
        w_from_u8(p, ADDR_MAX, v, -1);
        if (!p[0] || path_is_root(p) || rpath_is_remote(p)) continue;
        bool share = p[0] == L'\\' && p[1] == L'\\';
        if (!share) {
            uint32_t a = plat_attrs(p);
            if (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY)) continue;
        }
        u8_from_w(R.name[R.n], NAME_MAX_U8, path_leaf(p), -1);
        snprintf(R.full[R.n], NAME_MAX_U8, "%s", v);
        R.n++;
    }
    bare_wake_in(3.05f);   /* look again, for a folder deleted outside Conqueror */
}

static BareColor with_alpha_c(BareColor c, int a) { c.a = (uint8_t)a; return c; }

static bool here(const Tab *t, const Item *it) {
    if (!t || t->kind != it->kind) return false;
    if (it->kind != LOC_DIR) return true;
    return t->path && it->path && _wcsicmp(t->path, it->path) == 0;
}

/* A section label. Liquid: set in the display face, spaced out, with a hairline running to the edge. */
static void section(const char *label) {
    if (!L.liquid) {
        bare_row(.width = BARE_GROW, .pad = { 10, 12, 4, 12 }) {
            bare_text(label, .font = app.font, .size = 11, .weight = BARE_SEMIBOLD, .color = L.faint, .nowrap = true);
        }
        return;
    }
    bare_row(.width = BARE_GROW, .pad = { 14, 12, 6, 14 }, .gap = 10, .align = BARE_CENTER) {
        bare_text(label, .font = app.display, .size = 10.5f, .color = L.faint, .nowrap = true,
                  .transform = BARE_UPPERCASE, .letter_spacing = 1.6f, .shadow = L.text_shadow);
        bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    }
}

static BareId side_current;

BareId ui_side_current(void) { return side_current; }

static bool item(const Item *it, int index, bool selected) {
    bool clicked = false;
    bool ring = app.nav_side && ui_nav_ring(NAV_SIDE, it->id);
    if (selected) side_current = it->id;
    bare_row(.id = it->id, .width = BARE_GROW, .height = L.side_row_h, .pad = { 0, 10, 0, 12 + it->indent }, .gap = 10,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .selected = selected, .disabled = !it->enabled, .focused = ring,
                       .help = it->help },
             .align = BARE_CENTER, .radius = L.liquid ? L.r_control : 4,
             .color = ui_dnd_hot(it->id) ? L.accent_soft : BARE_CLEAR,
             .border = ring ? 2.0f : ui_dnd_hot(it->id) ? 1.0f : 0,
             .border_color = L.accent, .hover = { .color = selected ? BARE_CLEAR : L.hover }, .press = { .scale = L.liquid ? 0.98f : 0 },
             .cursor = it->enabled ? BARE_CURSOR_DEFAULT : BARE_CURSOR_NOT_ALLOWED, .animate = L.fast) {
        BareState s = bare_this();
        if (index < SIDE_MAX) item_rects[index] = s.rect;
        bool folder = it->enabled && it->kind == LOC_DIR && it->path;
        if (folder) ui_dnd_zone(it->id, s.rect, it->path);
        if (it->pin) {
            /* The top and bottom quarter of a pinned row: a drop there pins the folder before or after this one. The
             * middle stays the folder, so a drop there moves or copies into it, as in Explorer. */
            float band = s.rect.h * 0.25f;
            ui_dnd_pin_zone(BARE_IDI("side_pin_above", (uint32_t)it->pin), (BareRect){ s.rect.x, s.rect.y - 1, s.rect.w, band + 1 },
                            it->pin - 1);
            ui_dnd_pin_zone(BARE_IDI("side_pin_below", (uint32_t)it->pin),
                            (BareRect){ s.rect.x, s.rect.y + s.rect.h - band, s.rect.w, band + 2 }, it->pin);
        }
        /* A folder can be dragged to the Pinned section (or out of the window as a shortcut) */
        if (folder && it->drag && ui_dnd_press(it->id, s.pressed, s.rect)) ui_dnd_start_folder(it->path);
        if (it->bin) ui_dnd_bin_zone(it->id, s.rect);
        NavState ns = ui_nav_item(NAV_SIDE, it->id, s.rect);
        clicked = (s.clicked || ns.activate) && it->enabled && !ui_dnd_swallow();
        /* Ctrl+click and the middle button open the folder in a new tab, as in Explorer */
        if (folder && (s.middle_clicked || (clicked && bare_key_down(BARE_KEY_CTRL)))) {
            app_new_tab(LOC_DIR, it->path, !s.middle_clicked);
            clicked = false;
        }
        if ((s.right_clicked || ns.menu) && it->enabled && it->kind == LOC_DIR && it->path) {
            if (it->pinned) ui_ctx_pin(it->path);
            else ui_ctx_path(it->path, true);
        }
        if (it->image) bare_box(.width = 18, .height = 18, .image = it->image);
        else ui_icon(it->glyph, 15, it->enabled ? (selected && L.liquid ? L.text : L.muted) : L.faint);
        bare_column(.width = BARE_GROW, .gap = 5) {
            bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER) {
                bare_text(it->label, .font = app.font, .size = L.font, .nowrap = true, .ellipsis = true,
                          .color = it->enabled ? L.text : L.faint,
                          .weight = selected && L.liquid ? BARE_SEMIBOLD : BARE_REGULAR, .shadow = L.text_shadow);
                bare_box(.width = BARE_GROW);
                if (L.liquid && it->used >= 0) {   /* the figure, in the display face */
                    char pct[8];
                    snprintf(pct, sizeof pct, "%d%%", (int)(it->used * 100 + 0.5f));
                    bare_text(pct, .font = app.display, .size = 11, .nowrap = true,
                              .color = it->used > 0.85f ? ui_fill_color(it->used) : L.faint, .shadow = L.text_shadow);
                }
            }
            if (L.liquid && it->used >= 0) {   /* how full the drive is, at a glance: a hairline meter */
                BareColor fill = ui_fill_color(it->used);
                bare_row(.width = BARE_GROW, .height = 2, .radius = 1, .color = L.track) {
                    bare_box(.width = BARE_PERCENT(it->used * 100), .height = 2, .radius = 1, .color = fill);
                }
            }
        }
        if (it->expander) ui_icon(it->expander == 2 ? IC_CHEVRON_D : IC_CHEVRON_R, 9, L.faint);
    }
    return clicked;
}

void ui_sidebar(void) {
    Tab *t = active_tab();
    bool show = app.sidebar && app.win.x >= 820;
    float w = ui_edge_w(UI_EDGE_SIDEBAR);   /* the user drags its right edge (ui_edges.c) */
    static Drive drives[26];
    int dn = shell_drives(drives, 26);

    if (recent_open < 0) recent_open = db_get_bool("side.recent_open", true);
    if (recent_open) recent_update();

    Item items[SIDE_MAX];   /* Home, Recent and 8 folders, 32 pins, This PC, 26 drives, Network, Recycle Bin */
    int n = 0;
    items[n++] = (Item){ BARE_ID("side_home"), LOC_HOME, NULL, "Home", IC_HOME, icons_object("home", 18), 0, true, -1 };
    int recent_at = n;
    items[n++] = (Item){ BARE_ID("side_recent"), LOC_HOME, NULL, "Recent", IC_HISTORY, icons_object("clock", 18), 0, true,
                         -1, .expander = recent_open ? 2 : 1 };
    int recent_from = n;
    for (int i = 0; recent_open && i < R.n; i++)
        items[n++] = (Item){ BARE_IDI("side_recent_dir", (uint32_t)i), LOC_DIR, R.path[i], R.name[i], IC_FOLDER,
                             icons_for_location(R.path[i], 18), 14, true, -1, .help = R.full[i],
                             .drag = true };
    int recent_to = n;
    int pinned_from = n;
    for (int i = 0; i < app.pin_count && n < 48; i++)
        items[n++] = (Item){ BARE_IDI("side_place", (uint32_t)i), LOC_DIR, app.pins[i].path, app.pins[i].name,
                             app.pins[i].glyph, icons_for_pin(app.pins[i].path, app.pins[i].like, 18), 0, true, -1, true,
                             .pin = i + 1, .drag = true };
    int pc_from = n;
    items[n++] = (Item){ BARE_ID("side_pc"), LOC_THISPC, NULL, "This PC", IC_PC, icons_object("pc", 18), 0, true, -1 };
    for (int i = 0; i < dn && n < SIDE_MAX - 2; i++)
        items[n++] = (Item){ BARE_IDI("side_drive", (uint32_t)i), LOC_DIR, drives[i].root, drives[i].label, IC_DRIVE,
                             icons_for_drive(drives[i].root, (int)drives[i].type, 18), 14, drives[i].ready || drives[i].type == 4,
                             drives[i].total ? 1.0f - (float)((double)drives[i].free / (double)drives[i].total) : -1.0f };
    int net_from = n;
    items[n++] = (Item){ BARE_ID("side_net"), LOC_HOME, NULL, "Network", IC_NETWORK, icons_object("network", 18), 0, false, -1 };
    int bin_at = n;   /* the Recycle Bin view (ui_safety.c), in place of the folder of the tab */
    items[n++] = (Item){ BARE_ID("side_bin"), LOC_HOME, NULL, "Recycle Bin", IC_DELETE, 0, 0, true, -1, .bin = true };

    int sel = -1;
    if (ui_safety_recycle_shown()) sel = bin_at;
    for (int i = 0; i < n && sel < 0; i++)
        if (i != net_from && i != bin_at && i != recent_at && (i < recent_from || i >= recent_to) && here(t, &items[i]))
            sel = i;
    /* a folder that is also pinned or a drive is marked there; a recent row marks only a folder that is not */
    for (int i = recent_from; i < recent_to && sel < 0; i++)
        if (here(t, &items[i])) sel = i;

    bool more_below = false;   /* the list runs past the foot of the pane */
    bare_column(.id = BARE_ID("sidebar"), .width = show ? w : BARE_ZERO, .height = BARE_GROW, .clip = true,
                .radius = L.radius, .glass = L.liquid && show ? L.glass_panel : (BareGlass){ 0 },
                .color = L.liquid ? (show ? L.panel : BARE_CLEAR) : L.side,
                .border = L.liquid && show ? 1.0f : 0, .border_color = L.hairline,
                .shadow = L.liquid && show ? L.float_shadow : (BareShadow){ 0 },
                .animate = L.panel_anim, .animate_layout = ui_edge_anim(UI_EDGE_SIDEBAR, L.panel_anim)) {
        if (show) ui_edge_panel(UI_EDGE_SIDEBAR, bare_this().rect, L.liquid ? 10.0f : 0);
        if (L.liquid) {
            /* The wordmark: the tile and the name in capitals on a plate, the same width as the selection pills
             * below. The tile's centre lines up with the nav icons, and the name with their labels, so the header
             * and the list share one grid. Like the tab strip beside it, it drags the window. */
            static BareFont brand_font;
            static bool brand_font_tried;
            if (!brand_font_tried) {   /* Bahnschrift ships with Windows 10 and 11; Inter is the fallback */
                brand_font_tried = true;
                brand_font = app_load_system_font(L"bahnschrift.ttf", NULL, NULL);
            }
            bare_row(.width = w, .height = 58, .pad = { 0, 8, 0, 8 }, .align = BARE_CENTER, .window_drag = true) {
                bare_row(.id = BARE_ID("brand"), .width = BARE_GROW, .height = 40, .pad = { 0, 10, 0, 7 }, .gap = 6,
                         .align = BARE_CENTER, .window_drag = true, .radius = L.r_control + 2,
                         .color = L.dark ? BARE_RGBA(255, 255, 255, 12) : BARE_RGBA(255, 255, 255, 150),
                         .border = 1, .border_color = L.dark ? BARE_RGBA(255, 255, 255, 22) : BARE_RGBA(255, 255, 255, 210),
                         .shadow = { 0, 1, 3, 0, BARE_RGBA(0, 0, 0, L.dark ? 70 : 18) },
                         .a11y = { .role = BARE_ROLE_TEXT, .label = "Conqueror" }) {
                    BareImage brand = shell_brand();
                    /* radius: the tile's own rounding, so its shadow is rounded too and not a square. The thin
                     * light edge is the same highlight the glass panels have. */
                    if (brand) bare_box(.width = 24, .height = 24, .radius = 6, .image = brand, .border = 1,
                                        .border_color = BARE_RGBA(255, 255, 255, L.dark ? 36 : 90),
                                        .shadow = { 0, 2, 6, -2, BARE_RGBA(0, 0, 0, L.dark ? 110 : 55) });
                    else bare_stack(.width = 24, .height = 24, .radius = 6, .align = BARE_CENTER, .glass = L.glass_knob,
                               .color = L.dark ? BARE_RGBA(255, 255, 255, 16) : BARE_RGBA(255, 255, 255, 140),
                               .border = 1, .border_color = L.hairline, .shadow = { 0, 4, 12, -2, BARE_RGBA(0, 0, 0, 60) }) {
                        ui_icon(IC_FOLDER, 14, L.accent);
                    }
                    if (brand_font)
                        bare_text("CONQUEROR", .font = brand_font, .size = 15, .color = L.text, .letter_spacing = 2.4f,
                                  .nowrap = true, .shadow = L.text_shadow);
                    else
                        bare_text("CONQUEROR", .font = app.font, .size = 13, .weight = BARE_SEMIBOLD, .color = L.text,
                                  .letter_spacing = 2.0f, .nowrap = true, .shadow = L.text_shadow);
                }
            }
        }
        bare_column(.id = BARE_ID("side_scroll"), .width = w, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                    .a11y = { .role = BARE_ROLE_LIST, .label = "Navigation" },
                    .pad = { L.liquid ? 0.0f : 6.0f, 8, 10, 8 }, .gap = L.liquid ? 2.0f : 1.0f) {
            BareRect col = bare_this().rect;
            BareVec2 sc = bare_this().scroll;
            int last = n < SIDE_MAX ? n - 1 : SIDE_MAX - 1;
            more_below = item_rects[last].h > 0 && item_rects[last].y + item_rects[last].h > col.y + col.h + 1;
            ui_nav_reveal(NAV_SIDE, BARE_ID("side_scroll"));
            ui_dnd_clip(col);
            /* the selection surface, behind the items: it slides when the location changes */
            if (sel >= 0 && item_rects[sel].w > 0) {
                BareRect r = item_rects[sel];
                /* Liquid: a quiet accent tint with the rail at its left edge, the one mark of "here" used across
                 * the app (selected rows carry it too). It slides when the location changes. */
                bare_stack(.id = BARE_ID("side_knob"), .position = BARE_ABSOLUTE, .x = r.x - col.x,
                           .y = r.y - col.y + sc.y, .width = r.w, .height = r.h, .radius = L.liquid ? L.r_control : 4,
                           .color = L.liquid ? L.accent_soft : L.sel, .border = L.liquid ? 1.0f : 0,
                           .border_color = with_alpha_c(L.accent, L.dark ? 40 : 60), .passthrough = true,
                           .animate_layout = L.slide, .animate = L.ui) {
                    if (L.liquid)
                        bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = r.h / 2 - 8, .width = 3, .height = 16,
                                 .radius = 1.5f, .color = L.rail, .passthrough = true,
                                 .shadow = { 0, 0, 8, 0, with_alpha_c(L.rail, 160) });
                }
            }
            side_current = 0;
            for (int i = 0; i < n; i++) {
                if (i == pinned_from) {
                    /* Always there, also with no pins: folders dropped on it are pinned at the top */
                    bare_column(.id = BARE_ID("side_pinned_head"), .width = BARE_GROW) {
                        ui_dnd_pin_zone(BARE_ID("side_pinned_head"), bare_this().rect, 0);
                        pinned_head = bare_this().rect;
                        section("Pinned");
                    }
                }
                if (i == pc_from && smart_count()) {   /* saved searches (ui_tags.c) */
                    section("Smart folders");
                    ui_tags_side();
                }
                if (i == pc_from) section("Devices");
                if (i == net_from) bare_box(.height = 6);
                if (item(&items[i], i, i == sel)) {
                    app_end_edit();
                    if (i == bin_at) ui_cmd(UC_RECYCLE, t);
                    else if (i == recent_at) {   /* opens or closes the section; it goes nowhere */
                        recent_open = !recent_open;
                        db_set_bool("side.recent_open", recent_open);
                        R.head = NULL;   /* read the list again when it opens */
                    }
                    else if (t) tab_go(t, items[i].kind, items[i].path, NULL);
                }
            }
            /* Where a drop on the Pinned section puts the folders: a line between the pins */
            int at = ui_dnd_pin_hot();
            if (at >= 0) {
                float y;
                BareRect r = pinned_head;
                if (at < app.pin_count && item_rects[pinned_from + at].w > 0) {
                    r = item_rects[pinned_from + at];
                    y = r.y - 1;
                } else if (app.pin_count && item_rects[pinned_from + app.pin_count - 1].w > 0) {
                    r = item_rects[pinned_from + app.pin_count - 1];
                    y = r.y + r.h;
                } else {
                    y = r.y + r.h - 2;
                }
                bare_box(.position = BARE_ABSOLUTE, .x = r.x - col.x + 6, .y = y - col.y + sc.y - 1, .width = r.w - 12,
                         .height = 2, .radius = 1, .color = L.accent, .passthrough = true);
            }
            ui_remote_side();
            ui_plugins_side(section);   /* the sections of plugins (ui_plugins.c) */
            ui_dnd_unclip();
        }
        /* Settings, at the foot of the pane: always in reach, never scrolled away. A hairline above it while the
         * list goes on below, so the cut-off row reads as the edge of a scrolled list. */
        bare_row(.width = w, .pad = { 0, 14, 0, 14 }) {
            bare_box(.width = BARE_GROW, .height = 1, .color = more_below ? L.hairline : BARE_CLEAR, .animate = L.fast);
        }
        bare_row(.width = w, .pad = { 4, 8, 8, 8 }) {
            bare_row(.id = BARE_ID("side_settings"), .width = BARE_GROW, .height = L.side_row_h, .pad = { 0, 10, 0, 10 },
                     .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? L.r_control : 4.0f,
                     .hover = { .color = L.hover }, .a11y = { .role = BARE_ROLE_BUTTON, .label = "Settings", .keys = "Ctrl+," },
                     .animate = L.fast) {
                if (bare_this().clicked) ui_settings_open();
                ui_icon(IC_SETTINGS, 14, L.muted);
                bare_text("Settings", .font = app.font, .size = L.font, .color = L.text, .nowrap = true,
                          .shadow = L.text_shadow);
            }
        }
    }
    if (show && !L.liquid) bare_box(.width = 1, .height = BARE_GROW, .color = L.hairline);
}
