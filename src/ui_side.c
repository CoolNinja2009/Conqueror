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
#include "ui_git.h"
#include "ui_nexus.h"
#include "db.h"
#include "rpath.h"
#include "side_tree.h"
#include "ui_library.h"

#include <math.h>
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
    int view;                       /* not a folder: the command that opens its view (Home, Library), 0: none */
    int tree;                       /* a folder of the tree: 1 closed, 2 open, 3 no subfolders (0: not in the tree) */
} Item;

static BareRect pinned_head;        /* the Pinned section label, last frame */
static BareRect tree_rect, tree_rect_now;   /* the row of the active folder in a tree, last frame and now */
static wchar_t tree_path[ADDR_MAX], tree_path_now[ADDR_MAX];   /* the folder of that row */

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
        bool share = path_is_unc(p);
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
    return t->path && it->path && plat_path_cmp(t->path, it->path) == 0;
}

/* A section label. Liquid: set in the display face, spaced out, with a hairline running to the edge. */
static void section(const char *label) {
    if (!L.liquid) {
        bare_row(.width = BARE_GROW, .pad = { 10, 12, 4, 12 }) {
            bare_text(label, .font = app.font, .size = 11, .weight = BARE_SEMIBOLD, .color = L.faint, .nowrap = true);
        }
        return;
    }
    if (L.glassy) {
        bare_row(.width = BARE_GROW, .pad = { L.compact ? 8.0f : 14.0f, 12, L.compact ? 2.0f : 5.0f, L.compact ? 8.0f : 12.0f })
            ui_section(NULL, label);
        return;
    }
    bare_row(.width = BARE_GROW, .pad = { 14, 12, 6, 14 }, .gap = 10, .align = BARE_CENTER) {
        bare_text(label, .font = app.display, .size = 10.5f, .color = L.faint, .nowrap = true,
                  .transform = BARE_UPPERCASE, .letter_spacing = 1.6f, .shadow = L.text_shadow);
        bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    }
}

static BareId side_current;

static BareImage orbit_ring(int slot, int used);

BareId ui_side_current(void) { return side_current; }

static bool item(const Item *it, int index, bool selected) {
    bool clicked = false;
    bool ring = app.nav_side && ui_nav_ring(NAV_SIDE, it->id);
    if (selected) side_current = it->id;
    bare_row(.id = it->id, .width = BARE_GROW, .height = L.side_row_h, .pad = { 0, L.compact ? 6.0f : 10.0f, 0, (it->tree ? 2.0f : L.compact ? 6.0f : 12.0f) + it->indent }, .gap = L.compact ? 6.0f : 10.0f,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .selected = selected, .disabled = !it->enabled, .focused = ring,
                       .help = it->help },
             .align = BARE_CENTER, .radius = L.liquid ? L.r_control : 4,
             .color = ui_dnd_hot(it->id) ? L.accent_soft : BARE_CLEAR,
             .border = ring ? 2.0f : ui_dnd_hot(it->id) ? 1.0f : 0,
             .border_color = L.accent, .hover = { .color = selected ? BARE_CLEAR : L.hover }, .press = { .scale = L.liquid ? 0.98f : 0 },
             .cursor = it->enabled ? BARE_CURSOR_DEFAULT : BARE_CURSOR_NOT_ALLOWED, .animate = L.fast) {
        BareState s = bare_this();
        if (index < SIDE_MAX) item_rects[index] = s.rect;
        else if (selected && it->path) {   /* a row of a tree: the selection surface goes there */
            tree_rect_now = s.rect;
            size_t pn = wcslen(it->path);
            if (pn >= ADDR_MAX) pn = ADDR_MAX - 1;
            wmemcpy(tree_path_now, it->path, pn);
            tree_path_now[pn] = 0;
        }
        /* The chevron of a folder in the tree. A click on it opens or closes the folder and does not go to the row. */
        bool chev_hit = false, chev_press = false;
        if (it->tree == 3) {
            bare_box(.width = 12, .height = L.side_row_h);
        } else if (it->tree) {
            bare_stack(.id = bare_id_index("side_chev", (uint32_t)it->id), .width = 12, .height = L.side_row_h,
                       .align = BARE_CENTER, .radius = 3, .hover = { .color = L.hover },
                       .a11y = { .role = BARE_ROLE_BUTTON, .label = it->tree == 2 ? "Close folder" : "Open folder" }) {
                BareState cs = bare_this();
                chev_press = cs.pressed;
                if (cs.middle_clicked || cs.right_clicked) chev_hit = true;
                if (cs.clicked) {
                    chev_hit = true;
                    side_tree_toggle(it->path);
                }
                ui_icon(it->tree == 2 ? IC_CHEVRON_D : IC_CHEVRON_R, 9, L.faint);
            }
        }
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
        if (folder && it->drag && ui_dnd_press(it->id, s.pressed && !chev_press, s.rect)) ui_dnd_start_folder(it->path);
        if (it->bin) ui_dnd_bin_zone(it->id, s.rect);
        NavState ns = ui_nav_item(NAV_SIDE, it->id, s.rect);
        clicked = ((s.clicked && !chev_hit) || ns.activate) && it->enabled && !ui_dnd_swallow();
        /* Ctrl+click and the middle button open the folder in a new tab, as in Explorer */
        if (folder && ((s.middle_clicked && !chev_hit) || (clicked && bare_key_down(BARE_KEY_CTRL)))) {
            app_new_tab(LOC_DIR, it->path, !s.middle_clicked);
            clicked = false;
        }
        if (it->view && it->enabled && (s.middle_clicked || (clicked && bare_key_down(BARE_KEY_CTRL)))) {
            ui_cmd_new_tab(it->view, !s.middle_clicked);
            clicked = false;
        }
        if (it->view && it->enabled && (s.right_clicked || ns.menu)) ui_ctx_view(it->view);
        if (((s.right_clicked && !chev_hit) || ns.menu) && it->enabled && it->kind == LOC_DIR && it->path) {
            if (it->pinned) ui_ctx_pin(it->path);
            else ui_ctx_path(it->path, true);
        }
        if ((L.part[TP_DRIVES] == 1) && it->used >= 0 && it->path && it->path[0] >= L'A' && it->path[0] <= L'Z') {
            int used = (int)(it->used * 100 + 0.5f);
            bare_box(.width = 22, .height = 22, .image = orbit_ring(it->path[0] - L'A' + 1, used));
        } else if (it->image) bare_box(.width = L.compact ? 15.0f : 18.0f, .height = L.compact ? 15.0f : 18.0f, .image = it->image);
        else ui_icon(it->glyph, L.compact ? 12.0f : 15.0f, it->enabled ? (selected && L.liquid ? L.text : L.muted) : L.faint);
        bare_column(.width = BARE_GROW, .gap = 5) {
            bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER) {
                bare_text(it->label, .font = app.font, .size = L.font, .nowrap = true, .ellipsis = true,
                          .color = it->enabled ? L.text : L.faint,
                          .weight = selected && L.liquid ? BARE_SEMIBOLD : BARE_REGULAR, .shadow = L.text_shadow);
                bare_box(.width = BARE_GROW);
                if (L.liquid && it->used >= 0 && (!L.compact || it->used > 0.85f)) {   /* the figure, in the display face */
                    char pct[8];
                    snprintf(pct, sizeof pct, "%d%%", (int)(it->used * 100 + 0.5f));
                    bare_text(pct, .font = app.display, .size = 11, .nowrap = true,
                              .color = it->used > 0.85f ? ui_fill_color(it->used) : L.faint, .shadow = L.text_shadow);
                }
            }
            if (L.liquid && !L.compact && !(L.part[TP_DRIVES] == 1) && it->used >= 0) {   /* how full the drive is, at a glance: a hairline meter */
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

/* The tree kind of a folder row: the chevron, from what the model knows. */
static int tree_kind(const wchar_t *path) {
    if (!path || !path[0] || rpath_is_remote(path)) return 0;
    if (side_tree_is_open(path)) return 2;
    return side_tree_has_kids(path, app.show_hidden) == 0 ? 3 : 1;
}

static uint32_t hash_path(const wchar_t *p) {
    uint32_t h = 2166136261u;
    for (; *p; p++) h = (h ^ (uint32_t)(*p | 0x20)) * 16777619u;
    return h;
}

/* The rows under an open folder, one more level in for each depth. The model reads the folders on a worker. */
static void tree_rows(const wchar_t *path, int depth, Tab *t, bool can_select) {
    if (depth > 32 || !side_tree_is_open(path)) return;
    const SideTreeKid *kids;
    SideTreeState st;
    int n = side_tree_get(path, &kids, &st);
    float indent = 14.0f * (float)depth;
    if (n == 0 && st == SIDE_TREE_LOADING) {
        bare_row(.width = BARE_GROW, .height = L.side_row_h, .pad = { 0, 10, 0, 2 + indent + 12 + 10 + 18 + 10 },
                 .align = BARE_CENTER) {
            bare_text("Loading\xE2\x80\xA6", .font = app.font, .size = L.font, .nowrap = true, .color = L.faint);
        }
        return;
    }
    for (int i = 0; i < n; i++) {
        if (kids[i].hidden && !app.show_hidden) continue;
        char name[NAME_MAX_U8];
        u8_from_w(name, sizeof name, kids[i].name, -1);
        Item it = { .id = BARE_IDI("side_tree", hash_path(kids[i].path)), .kind = LOC_DIR, .path = kids[i].path,
                    .label = name, .glyph = IC_FOLDER, .image = icons_folder("blue", 18), .indent = indent,
                    .enabled = true, .used = -1, .drag = true, .tree = tree_kind(kids[i].path) };
        bool selected = can_select && here(t, &it);
        if (item(&it, SIDE_MAX, selected)) {
            app_end_edit();
            if (t) tab_go(t, LOC_DIR, it.path, NULL);
        }
        tree_rows(kids[i].path, depth + 1, t, can_select);
    }
}

/* A cached two-colour gauge. Only a change in the percentage needs a new texture. */
static BareImage orbit_ring(int slot, int used) {
    static BareImage rings[27];
    static int previous[27];
    static BareColor ink[27][2];
    BareColor from = L.hue[5], to = L.accent;   /* the ring goes from the violet of the theme to its accent */
    BareImage ring = rings[slot];
    if (ring && previous[slot] == used && !memcmp(ink[slot], (BareColor[2]){ from, to }, sizeof ink[0])) return ring;
    ink[slot][0] = from;
    ink[slot][1] = to;
    static BareColor px[192][192];
    for (int y = 0; y < 192; y++) for (int x = 0; x < 192; x++) {
        float u = x - 95.5f, v = y - 95.5f;
        float d = fabsf(sqrtf(u*u + v*v) - 84);
        float a = atan2f(u, -v) / 6.2831853f;
        if (a < 0) a += 1;
        bool lit = a * 100 < used;
        BareColor c = lit ? BARE_RGB((int)(from.r + (to.r - from.r) * a), (int)(from.g + (to.g - from.g) * a), (int)(from.b + (to.b - from.b) * a))
                          : L.dark ? BARE_RGB(55, 71, 88) : BARE_RGB(205, 212, 220);
        c.a = d <= 5 ? 255 : d < 6 ? (uint8_t)((6-d)*255) : lit && d < 12 ? (uint8_t)((12-d)*7) : 0;
        px[y][x] = c;
    }
    if (ring) bare_image_update(ring, px);
    else ring = bare_image_from_pixels(192, 192, px);
    rings[slot] = ring;
    previous[slot] = used;
    return ring;
}

static void nexus_storage(Tab *t, Drive *drives, int dn) {
    if (!t || t->kind != LOC_DIR || !t->path) return;
    if (ui_rail_visible()) bare_box(.height = 8);
    else bare_row(.width = BARE_GROW, .height = 42, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 4) {
        if (ui_icon_button(BARE_ID("nx_home"), IC_HOME, true, "Home").clicked) ui_cmd(UC_GO_HOME, t);
        if (ui_icon_button(BARE_ID("nx_spaces"), IC_TILES, true, "Workspaces").clicked) ui_cmd(UC_WS_SHOW, t);
        if (ui_icon_button(BARE_ID("nx_net"), IC_NETWORK, true, "Conqueror network").clicked) ui_cmd(UC_NET, t);
        if (ui_git_column_shown(t)) {
            if (ui_icon_button(BARE_ID("nx_git"), IC_HISTORY, true, "Git timeline").clicked) ui_cmd(UC_TIMELINE, t);
        } else if (ui_icon_button(BARE_ID("nx_pc"), IC_PC, true, W_PC).clicked) ui_cmd(UC_GO_PC, t);
    }
    int here = shell_drive_of(drives, dn, t->path);
    for (int i = 0; i < dn; i++) {
        Drive *d = &drives[i];
        if (i != here || !d->ready || !d->total) continue;
        int used = (int)(100.0 * (1.0 - (double)d->free / d->total) + 0.5);
        char pct[16], free_size[32], available[64];
        fmt_size(free_size, sizeof free_size, d->free);
        snprintf(pct, sizeof pct, "%d%%", used);
        snprintf(available, sizeof available, "%s free", free_size);
        bare_column(.width = BARE_GROW, .padding = 10, .gap = 5, .radius = 12, .color = L.card,
                    .align = BARE_CENTER, .border = 1, .border_color = L.hairline) {
            bare_stack(.width = 116, .height = 116, .align = BARE_CENTER, .image = orbit_ring(0, used)) {
                bare_column(.align = BARE_CENTER, .gap = 2) {
                    bare_text(pct, .font = app.display, .size = 23, .color = L.text);
                    bare_text(available, .font = app.font, .size = 10, .color = L.muted);
                }
            }
            bare_text(d->label, .font = app.font, .size = 12, .color = L.text, .nowrap = true, .ellipsis = true);
            ui_drive_graph(d->root, ui_edge_w(UI_EDGE_SIDEBAR) - 52);
        }
        break;
    }
    if (!t->arc && !tab_searching(t)) {
        static uint64_t revision = UINT64_MAX;
        static char names[4][TAG_NAME];
        static int count;
        if (revision != tags_revision()) {
            revision = tags_revision();
            count = tags_all(names, NULL, 4);
        }
        if (count) bare_row(.pad = { 10, 0, 4, 10 }) bare_text("Filter tags", .font = app.font, .size = 12, .color = L.muted);
        for (int i = 0; i < count; i++) {
            char term[96], label[96];
            snprintf(term, sizeof term, strchr(names[i], ' ') ? "tag:\"%s\"" : "tag:%s", names[i]);
            snprintf(label, sizeof label, "#%s", names[i]);
            bool on = ui_tags_filter_has(t, term);
            bare_row(.id = BARE_IDI("nx_tag", i), .pad = {4, 10, 4, 10}, .radius = 12,
                     .focusable = true, .border = 1, .border_color = L.hue[i], .color = on ? L.sel : L.card,
                     .hover = { .color = L.hover }, .a11y = { .role = BARE_ROLE_BUTTON, .label = label }) {
                if (bare_this().clicked || (bare_this().focused && bare_key_pressed(BARE_KEY_ENTER))) ui_tags_filter_toggle(t, term);
                bare_text(label, .font = app.font, .size = 12, .color = L.text, .nowrap = true, .ellipsis = true);
            }
        }
    }
    bare_box(.height = 8);
}

bool ui_sidebar_visible(void) {
    if (!app.sidebar || app.win.x < 820) return false;
    /* Leave enough space for the address field when Inspect is open. */
    if (L.part[TP_HEADER] == 1 && (app.preview || app.details) && app.win.x >= 900 && !ui_coder_shown() &&
        !ui_vedit_shown() && !ui_download_shown() && (!ui_tools_shown() || ui_tools_map_shown()))
        return app.win.x >= 1080;
    return true;
}

/* The sidebar is a vessel: its liquid stands as high as the drive of the open folder is full. A change of the drive moves
 * the level, and a change of the folder gives the liquid a small push. The colour is the one of the meters. */
static BareGlass side_glass(const Tab *t, const Drive *drives, int dn) {
    static UiVessel v;
    static uint32_t folder;
    BareGlass g = L.glass_side;
    float used = 0;
    const wchar_t *path = t && t->kind == LOC_DIR && !t->remote ? t->path : NULL;
    if (!t || !t->remote)
        for (int i = 0, longest = 0; i < dn; i++) {   /* Home and This PC: the first drive, where the system is */
            int n = (int)wcslen(drives[i].root);
            if (!drives[i].ready || !drives[i].total) continue;
            if (path) {   /* the longest root that has the path: "/home" before "/" */
                bool whole = n && plat_is_sep(drives[i].root[n - 1]);
                if (n <= longest || plat_path_ncmp(drives[i].root, path, n) || !(whole || !path[n] || plat_is_sep(path[n]))) continue;
            }
            used = 1.0f - (float)((double)drives[i].free / (double)drives[i].total);
            longest = n;
            if (!path) break;
        }
    uint32_t at = path ? hash_path(path) : 1;
    used = roundf(used * 200) / 200;      /* a small file moves nothing */
    ui_vessel(&v, &g, used, ui_fill_color(used), 1, folder && at != folder);
    folder = at;
    return g;
}

void ui_sidebar(void) {
    Tab *t = active_tab();
    bool show = ui_sidebar_visible();
    float w = ui_edge_w(UI_EDGE_SIDEBAR);   /* the user drags its right edge (ui_edges.c) */
    static Drive drives[DRIVES_MAX];
    int dn = shell_drives(drives, 26);
    side_tree_set_wake(app_wake);
    side_tree_frame();

    if (recent_open < 0) recent_open = db_get_bool("side.recent_open", true);
    if (recent_open) recent_update();

    Item items[SIDE_MAX];   /* Home, Recent and 8 folders, 32 pins, This PC, 26 drives, Network, Recycle Bin */
    int n = 0;
    items[n++] = (Item){ BARE_ID("side_home"), LOC_HOME, NULL, "Home", IC_HOME, icons_object("home", 18), 0, true, -1, .view = UC_GO_HOME };
    int lib_at = -1;        /* the media library (ui_library.c), in place of the folder of the tab */
    if (ui_library_side_on()) {
        lib_at = n;
        items[n++] = (Item){ BARE_ID("side_library"), LOC_HOME, NULL, "Library", 0xE8F1, 0, 0, true, -1, .view = UC_LIBRARY };
    }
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
                             .pin = i + 1, .drag = true, .tree = tree_kind(app.pins[i].path) };
    int pc_from = n;
    items[n++] = (Item){ BARE_ID("side_pc"), LOC_THISPC, NULL, W_PC, IC_PC, icons_object("pc", 18), 0, true, -1, .view = UC_GO_PC };
    for (int i = 0; i < dn && n < SIDE_MAX - 2; i++)
        items[n++] = (Item){ BARE_IDI("side_drive", (uint32_t)i), LOC_DIR, drives[i].root, drives[i].label, IC_DRIVE,
                             icons_for_drive(drives[i].root, (int)drives[i].type, 18), 0, drives[i].ready || drives[i].type == 4,
                             drives[i].total ? 1.0f - (float)((double)drives[i].free / (double)drives[i].total) : -1.0f,
                             .tree = drives[i].ready ? tree_kind(drives[i].root) : 0 };
    int net_from = n;
    items[n++] = (Item){ BARE_ID("side_net"), LOC_HOME, NULL, "Network", IC_NETWORK, icons_object("network", 18), 0, false, -1 };
    int bin_at = n;   /* the Recycle Bin view (ui_safety.c), in place of the folder of the tab */
    items[n++] = (Item){ BARE_ID("side_bin"), LOC_HOME, NULL, W_BIN, IC_DELETE, 0, 0, true, -1, .bin = true, .view = UC_RECYCLE };

    int sel = -1;
    if (ui_safety_recycle_shown()) sel = bin_at;
    else if (ui_library_shown()) sel = lib_at;
    for (int i = 0; i < n && sel < 0; i++)
        if (i != net_from && i != bin_at && i != lib_at && i != recent_at && (i < recent_from || i >= recent_to) && here(t, &items[i]))
            sel = i;
    /* a folder that is also pinned or a drive is marked there; a recent row marks only a folder that is not */
    for (int i = recent_from; i < recent_to && sel < 0; i++)
        if (here(t, &items[i])) sel = i;

    /* A row of a tree takes the selection surface when no pinned or drive row shows the folder */
    bool tree_ok = t && t->kind == LOC_DIR && t->path && (sel < 0 || (sel >= recent_from && sel < recent_to));
    bool use_tree = tree_ok && tree_rect.w > 0 && plat_path_cmp(t->path, tree_path) == 0;
    tree_rect_now = (BareRect){ 0 };
    tree_path_now[0] = 0;

    bool more_below = false;   /* the list runs past the foot of the pane */
    bare_column(.id = BARE_ID("sidebar"), .width = show ? w : BARE_ZERO, .height = BARE_GROW, .clip = true,
                .radius = L.radius, .glass = L.liquid && show ? (L.glassy ? side_glass(t, drives, dn) : L.glass_panel) : (BareGlass){ 0 },
                .color = L.liquid ? (show ? L.side : BARE_CLEAR) : L.side,
                .border = L.liquid && show ? 1.0f : 0, .border_color = L.edge,
                .shadow = L.liquid && show ? L.float_shadow : (BareShadow){ 0 },
                .animate = L.panel_anim, .animate_layout = ui_edge_anim(UI_EDGE_SIDEBAR, L.panel_anim)) {
        if (show) ui_edge_panel(UI_EDGE_SIDEBAR, bare_this().rect, L.liquid ? L.gap : 0);
        if (L.liquid && L.part[TP_BRAND] == 0) {
            /* The wordmark: the tile and the name in capitals on a plate, the same width as the selection pills
             * below. The tile's centre lines up with the nav icons, and the name with their labels, so the header
             * and the list share one grid. Like the tab strip beside it, it drags the window. */
            if (L.glassy) {
                bare_row(.id = BARE_ID("brand"), .width = w, .height = 52, .pad = { 2, 12, 0, 18 }, .gap = 9, .align = BARE_CENTER,
                         .window_drag = true, .a11y = { .role = BARE_ROLE_TEXT, .label = "Conqueror" }) {
                    BareImage brand = shell_brand();
                    if (brand) bare_box(.width = 24, .height = 24, .image = brand);
                    bare_text("Conqueror", .font = app.display, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                              .shadow = L.text_shadow);
                }
            } else {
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
                    /* The app icon (Settings > Appearance > App icon): an open folder with no tile, so it has no
                     * border or shadow of its own. */
                    if (brand) bare_box(.width = 24, .height = 24, .image = brand);
                    else bare_stack(.width = 24, .height = 24, .radius = 6, .align = BARE_CENTER, .glass = L.glass_knob,
                               .color = L.dark ? BARE_RGBA(255, 255, 255, 16) : BARE_RGBA(255, 255, 255, 140),
                               .border = 1, .border_color = L.edge, .shadow = { 0, 4, 12, -2, BARE_RGBA(0, 0, 0, 60) }) {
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
        }
        bare_column(.id = BARE_ID("side_scroll"), .width = w, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                    .a11y = { .role = BARE_ROLE_LIST, .label = "Navigation" },
                    .pad = { L.part[TP_BRAND] == 0 && L.liquid ? 0.0f : 6.0f, L.compact ? 5.0f : 8.0f, 10, L.compact ? 5.0f : 8.0f }, .gap = L.compact ? 0.0f : L.liquid ? 2.0f : 1.0f) {
            BareRect col = bare_this().rect;
            BareVec2 sc = bare_this().scroll;
            int last = n < SIDE_MAX ? n - 1 : SIDE_MAX - 1;
            more_below = item_rects[last].h > 0 && item_rects[last].y + item_rects[last].h > col.y + col.h + 1;
            ui_nav_reveal(NAV_SIDE, BARE_ID("side_scroll"));
            ui_dnd_clip(col);
            if ((L.part[TP_DRIVES] == 1) && show) nexus_storage(t, drives, dn);
            /* the selection surface, behind the items: it slides when the location changes */
            if (use_tree || (sel >= 0 && item_rects[sel].w > 0)) {
                BareRect r = use_tree ? tree_rect : item_rects[sel];
                /* Liquid: a quiet accent tint with the rail at its left edge, the one mark of "here" used across
                 * the app (selected rows carry it too). It slides when the location changes. */
                bare_stack(.id = BARE_ID("side_knob"), .position = BARE_ABSOLUTE, .x = r.x - col.x,
                           .y = r.y - col.y + sc.y, .width = r.w, .height = r.h, .radius = L.liquid ? L.r_control : 4,
                           .color = L.liquid ? L.accent_soft : L.sel, .border = L.liquid && !L.glassy ? 1.0f : 0,
                           .border_color = with_alpha_c(L.accent, L.dark ? 40 : 60), .passthrough = true,
                           .animate_layout = L.slide, .animate = L.ui) {
                    if (L.liquid && !L.glassy)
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
                    else if (i == lib_at) ui_cmd(UC_LIBRARY, t);
                    else if (i == recent_at) {   /* opens or closes the section; it goes nowhere */
                        recent_open = !recent_open;
                        db_set_bool("side.recent_open", recent_open);
                        R.head = NULL;   /* read the list again when it opens */
                    }
                    else if (t) { ui_library_close(t); tab_go(t, items[i].kind, items[i].path, NULL); }
                }
                if (items[i].tree && (i < recent_from || i >= recent_to)) tree_rows(items[i].path, 1, t, tree_ok);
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
            tree_rect = tree_rect_now;
            wmemcpy(tree_path, tree_path_now, wcslen(tree_path_now) + 1);
            ui_remote_side();
            ui_plugins_side(section);   /* the sections of plugins (ui_plugins.c) */
            ui_dnd_unclip();
        }
        /* Settings, at the foot of the pane: always in reach, never scrolled away. A hairline above it while the
         * list goes on below, so the cut-off row reads as the edge of a scrolled list. */
        bare_row(.width = w, .pad = { 0, 14, 0, 14 }) {
            bare_box(.width = BARE_GROW, .height = 1, .color = more_below ? L.hairline : BARE_CLEAR, .animate = L.fast);
        }
        bare_row(.width = w, .pad = { L.compact ? 2.0f : 4.0f, L.compact ? 5.0f : 8.0f, L.compact ? 5.0f : 8.0f, L.compact ? 5.0f : 8.0f }) {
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
