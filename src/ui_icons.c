/* ui_icons.c: the "Change icon" sheet. It gives the selected folders an icon in Conqueror: a folder colour with an
 * optional emblem from the library (icons.c), an icon that comes with Windows, or a picture of the person's own. "Use the standard icon" takes the
 * folders' own icons away. The folders themselves are not changed (see icons.h). */
#include "app.h"
#include "icons.h"
#include "picker.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { COLUMNS = 9 };
#define CELL_W 76.0f
#define CELL_H 82.0f
#define GAP 4.0f
#define GRID_H 330.0f
#define SWATCH_H 30.0f

static struct {
    bool open;
    int focus_search;           /* frames until the search field takes the keys (not the frame that opened it) */
    wchar_t **paths;
    int n;
    int colour;                 /* icons_colour index */
    char emblem[32];            /* "" for none */
    bool windows;               /* the page with the icons of Windows shows */
    char win[32];               /* the chosen one, a "win:" spec, or "" */
    char search[64];
    bool any_own;               /* one of the folders has its own icon now */
} S;

bool ui_icons_open_now(void) { return S.open; }

static void free_paths(void) {
    for (int i = 0; i < S.n; i++) free(S.paths[i]);
    free(S.paths);
    S.paths = NULL;
    S.n = 0;
}

static void close_sheet(void) {
    S.open = false;
    free_paths();
}

static int colour_index(const char *key, size_t len) {
    for (int i = 0; i < icons_colour_count(); i++) {
        const char *k = icons_colour(i)->key;
        if (strlen(k) == len && !strncmp(k, key, len)) return i;
    }
    return 0;
}

void ui_icons_open(const wchar_t *const *paths, int n) {
    if (n <= 0) return;
    free_paths();
    S.paths = calloc((size_t)n, sizeof *S.paths);
    if (!S.paths) return;
    for (int i = 0; i < n; i++)
        if ((S.paths[S.n] = w_dup(paths[i]))) S.n++;
    if (!S.n) return;
    S.colour = 0;
    S.emblem[0] = 0;
    S.search[0] = 0;
    S.windows = false;
    S.win[0] = 0;
    S.any_own = false;
    char spec[PLAT_PATH_MAX * 3 + 8];
    for (int i = 0; i < S.n; i++)
        if (icons_get(S.paths[i], spec, sizeof spec)) S.any_own = true;
    /* start from what the first folder shows now: its own library icon, or a known folder's emblem */
    if (icons_get(S.paths[0], spec, sizeof spec) && !strncmp(spec, "lib:", 4)) {
        const char *c = spec + 4, *slash = strchr(c, '/');
        S.colour = colour_index(c, slash ? (size_t)(slash - c) : strlen(c));
        if (slash) snprintf(S.emblem, sizeof S.emblem, "%s", slash + 1);
    } else if (icons_get(S.paths[0], spec, sizeof spec) && icons_windows_find(spec)) {
        S.windows = true;
        snprintf(S.win, sizeof S.win, "%s", spec);
    } else if (icons_place_spec(S.paths[0], spec, sizeof spec)) {
        const char *slash = strchr(spec, '/');
        S.colour = colour_index(spec, (size_t)(slash - spec));
        snprintf(S.emblem, sizeof S.emblem, "%s", slash + 1);
    }
    S.open = true;
    S.focus_search = 2;
}

static void spec_of(int colour, const char *emblem, char *out, size_t cap) {
    const char *c = icons_colour(colour)->key;
    if (emblem && emblem[0]) snprintf(out, cap, "%s/%s", c, emblem);
    else snprintf(out, cap, "%s", c);
}

static void apply_spec(const char *spec) {
    int done = 0;
    for (int i = 0; i < S.n; i++)
        if (icons_set(S.paths[i], spec)) done++;
    if (done < S.n) app_toast(done ? "Some folders couldn't get this icon" : "Couldn't use this picture");
    else if (!spec) app_toast(S.n == 1 ? "The folder has the standard icon again" : "The folders have the standard icon again");
    app_wake();
}

static void apply(void) {
    if (S.windows) {
        if (!S.win[0]) return;
        apply_spec(S.win);
        close_sheet();
        return;
    }
    char spec[64], lib[72];
    spec_of(S.colour, S.emblem, spec, sizeof spec);
    snprintf(lib, sizeof lib, "lib:%s", spec);
    apply_spec(lib);
    close_sheet();
}

static void choose_picture(void) {
    static const PlatFileType types[] = {
        { L"Pictures", L"*.png;*.ico;*.jpg;*.jpeg;*.bmp;*.gif;*.webp;*.tif;*.tiff" },
        { L"All files", L"*.*" },
    };
    wchar_t path[PLAT_PATH_MAX];
    if (!picker_one(NULL, false, L"Choose a picture for the folder icon", types, countof(types), path, countof(path)))
        return;
    char spec[PLAT_PATH_MAX * 3 + 8];
    int at = snprintf(spec, sizeof spec, "file:");
    u8_from_w(spec + at, (int)sizeof spec - at, path, -1);
    apply_spec(spec);
    close_sheet();
}

/* ---- drawing ------------------------------------------------------------------------------------------------ */

static BareColor rgb(uint32_t c) { return BARE_RGB((c >> 16) & 255, (c >> 8) & 255, c & 255); }

static bool matches(const char *label, const char *key, const char *group) {
    if (!S.search[0]) return true;
    size_t n = strlen(S.search);
    const char *fields[] = { label, key, group };
    for (int f = 0; f < 3; f++)
        for (const char *s = fields[f]; s && *s; s++) {
            size_t k = 0;
            while (k < n && s[k] && tolower((unsigned char)s[k]) == tolower((unsigned char)S.search[k])) k++;
            if (k == n) return true;
        }
    return false;
}

static void swatches(void) {
    bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER,
             .a11y = { .role = BARE_ROLE_LIST, .label = "Folder color" }) {
        for (int i = 0; i < icons_colour_count(); i++) {
            const IconColour *c = icons_colour(i);
            bool on = i == S.colour;
            bare_stack(.id = BARE_IDI("fi_colour", (uint32_t)i), .width = 30, .height = 30, .radius = 15, .align = BARE_CENTER,
                       .border = on ? 2.0f : 0, .border_color = L.accent, .hover = { .scale = 1.08f },
                       .press = { .scale = 0.94f }, .animate = L.fast,
                       .a11y = { .role = BARE_ROLE_RADIO, .label = c->label, .selected = on }) {
                if (bare_this().clicked) S.colour = i;
                bare_box(.width = 22, .height = 22, .radius = 11, .color = rgb(c->front), .border = 1,
                         .border_color = BARE_RGBA(0, 0, 0, 40), .shadow = { 0, 1, 3, 0, BARE_RGBA(0, 0, 0, 50) });
            }
        }
    }
}

/* One choice in the grid: an emblem, or an icon of Windows (windows: `value` is its spec). True on a double click (choose and
 * apply). */
static bool cell(BareId id, const char *value, const char *label, bool windows) {
    char *chosen = windows ? S.win : S.emblem;
    bool on = !strcmp(chosen, value);
    bool twice = false;
    char spec[64];
    if (!windows) spec_of(S.colour, value, spec, sizeof spec);
    bare_column(.id = id, .width = CELL_W, .height = CELL_H, .align = BARE_CENTER, .pad = { 6, 4, 4, 4 }, .gap = 4,
                .radius = L.liquid ? 14.0f : 6.0f, .color = on ? L.accent_soft : BARE_CLEAR, .border = 1,
                .border_color = on ? L.accent : BARE_CLEAR, .hover = { .color = on ? L.accent_soft : L.hover },
                .press = { .scale = L.liquid ? 0.96f : 0 }, .animate = L.fast,
                .a11y = { .role = BARE_ROLE_RADIO, .label = label, .selected = on }) {
        BareState s = bare_this();
        if (s.clicked) snprintf(chosen, windows ? sizeof S.win : sizeof S.emblem, "%s", value);
        if (s.double_clicked) twice = true;
        BareImage img = windows ? icons_spec(value, 48) : icons_folder(spec, 48);
        if (img) bare_box(.width = 48, .height = 48, .image = img, .passthrough = true);
        else bare_box(.width = 48, .height = 48);
        bare_row(.width = BARE_GROW, .justify = BARE_CENTER) {
            bare_text(label, .font = app.font, .size = 11, .color = on ? L.text : L.muted, .nowrap = true, .ellipsis = true,
                      .weight = on ? BARE_SEMIBOLD : BARE_REGULAR);
        }
    }
    return twice;
}

static bool grid(void) {
    bool twice = false;
    bare_column(.id = BARE_ID("fi_grid"), .width = BARE_GROW, .height = GRID_H, .scroll = BARE_SCROLL_Y, .gap = 6,
                .pad = { 4, 4, 8, 4 }, .a11y = { .role = BARE_ROLE_LIST, .label = "Emblem" }) {
        int count = icons_emblem_count(), shown = 0;
        for (int i = 0; i < count;) {
            /* one group: the emblems that match, in rows; "None" (the plain folder) leads the first one */
            const char *group = icons_emblem(i)->group;
            const IconEmblem *items[160];
            int k = 0;
            for (; i < count && !strcmp(icons_emblem(i)->group, group); i++)
                if (matches(icons_emblem(i)->label, icons_emblem(i)->key, icons_emblem(i)->group) && k < countof(items)) items[k++] = icons_emblem(i);
            if (!k) continue;
            int lead = !shown && !S.search[0];
            bare_row(.pad = { 6, 0, 0, 4 }) {
                bare_text(group, .font = app.font, .size = 12, .weight = BARE_SEMIBOLD, .color = L.faint, .nowrap = true);
            }
            for (int r = 0; r < k + lead; r += COLUMNS)
                bare_row(.gap = GAP) {
                    for (int c = r; c < k + lead && c < r + COLUMNS; c++) {
                        if (lead && c == 0) {
                            if (cell(BARE_ID("fi_none"), "", "None", false)) twice = true;
                            continue;
                        }
                        const IconEmblem *e = items[c - lead];
                        if (cell(BARE_IDI("fi_emblem", (uint32_t)(e - icons_emblem(0))), e->key, e->label, false)) twice = true;
                    }
                }
            shown += k;
        }
        if (!shown)
            bare_row(.pad = { 20, 0, 0, 4 }) {
                bare_text("No emblem has this name.", .font = app.font, .size = 13, .color = L.muted);
            }
    }
    return twice;
}

/* The icons of Windows, in groups. There are about 700, so only the rows on the screen are declared: a spacer has the place of
 * the others. */
static bool windows_grid(void) {
    const float row_h = CELL_H + 6, head_h = 28;
    static int hits[1024];
    bool twice = false;
    int shown = 0;
    bare_column(.id = BARE_ID("fi_wgrid"), .width = BARE_GROW, .height = GRID_H + SWATCH_H + 14, .scroll = BARE_SCROLL_Y,
                .pad = { 4, 4, 8, 4 }, .a11y = { .role = BARE_ROLE_LIST, .label = W_OS " icons" }) {
        float top = bare_this().scroll.y - row_h, bottom = top + GRID_H + SWATCH_H + 3 * row_h, y = 0, skipped = 0;
        int count = icons_windows_count();
        for (int i = 0; i < count;) {
            const char *group = icons_windows(i)->group;
            int k = 0;
            for (; i < count && !strcmp(icons_windows(i)->group, group); i++) {
                char number[16];
                snprintf(number, sizeof number, "%d", icons_windows(i)->id);
                if (k < countof(hits) && matches(icons_windows(i)->label, number, group)) hits[k++] = i;
            }
            if (!k) continue;
            shown += k;
            for (int r = -1; r * COLUMNS < k; r++) {   /* -1: the heading */
                float h = r < 0 ? head_h : row_h;
                bool visible = y + h > top && y < bottom;
                y += h;
                if (!visible) { skipped += h; continue; }
                if (skipped > 0) { bare_box(.width = 1, .height = skipped); skipped = 0; }
                if (r < 0) {
                    bare_row(.height = h, .pad = { 6, 0, 0, 4 }) {
                        bare_text(group, .font = app.font, .size = 12, .weight = BARE_SEMIBOLD, .color = L.faint, .nowrap = true);
                    }
                    continue;
                }
                bare_row(.height = h, .gap = GAP) {
                    for (int c = r * COLUMNS; c < k && c < (r + 1) * COLUMNS; c++) {
                        const WindowsIcon *w = icons_windows(hits[c]);
                        char spec[32], label[24];
                        icons_windows_spec(w, spec, sizeof spec);
                        if (w->label) snprintf(label, sizeof label, "%s", w->label);
                        else snprintf(label, sizeof label, "%d", w->id);
                        if (cell(BARE_IDI("fi_win", (uint32_t)hits[c]), spec, label, true)) twice = true;
                    }
                }
            }
        }
        if (skipped > 0) bare_box(.width = 1, .height = skipped);
        if (!shown)
            bare_row(.pad = { 20, 0, 0, 4 }) {
                bare_text("No icon has this name or number.", .font = app.font, .size = 13, .color = L.muted);
            }
    }
    return twice;
}

/* The two pages: the folders of Conqueror, and the icons of Windows. */
static void pages(void) {
    static const char *const names[] = { "Folder colors", W_OS " icons" };
    bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_TAB_LIST, .label = "Icons" }) {
        for (int i = 0; i < 2; i++) {
            bool on = S.windows == (i == 1);
            bare_row(.id = BARE_IDI("fi_page", (uint32_t)i), .height = 30, .pad = { 0, 14, 0, 14 }, .align = BARE_CENTER,
                     .radius = L.liquid ? 15.0f : 4.0f, .color = on ? L.accent_soft : BARE_CLEAR, .border = 1,
                     .border_color = on ? L.accent : L.hairline, .hover = { .color = on ? L.accent_soft : L.hover }, .animate = L.fast,
                     .a11y = { .role = BARE_ROLE_TAB, .label = names[i], .selected = on }) {
                if (bare_this().clicked && !on) { S.windows = i == 1; S.search[0] = 0; S.focus_search = 1; }
                bare_text(names[i], .font = app.font, .size = 13, .color = on ? L.text : L.muted, .nowrap = true);
            }
        }
    }
}

static void header(void) {
    char spec[64];
    spec_of(S.colour, S.emblem, spec, sizeof spec);
    bare_row(.width = BARE_GROW, .gap = 18, .align = BARE_CENTER) {
        const WindowsIcon *w = S.windows && S.win[0] ? icons_windows_find(S.win) : NULL;
        BareImage big = w ? icons_spec(S.win, 96) : icons_folder(spec, 96);
        bare_stack(.width = 96, .height = 96, .align = BARE_CENTER) {
            if (big) bare_box(.width = 96, .height = 96, .image = big);
        }
        bare_column(.width = BARE_GROW, .gap = 6) {
            bare_text("Change icon", .font = app.font, .size = 18, .weight = BARE_SEMIBOLD, .color = L.text,
                      .shadow = L.text_shadow);
            char who[PLAT_PATH_MAX * 3 + 64];
            if (S.n == 1) u8_from_w(who, sizeof who, path_leaf(S.paths[0]), -1);
            else snprintf(who, sizeof who, "%d folders", S.n);
            bare_text(who, .font = app.font, .size = 13, .color = L.muted, .nowrap = true, .ellipsis = true);
            /* the choice in words: the colour, and the emblem when there is one */
            char choice[96];
            const char *emblem = NULL;
            for (int i = 0; i < icons_emblem_count() && S.emblem[0]; i++)
                if (!strcmp(icons_emblem(i)->key, S.emblem)) emblem = icons_emblem(i)->label;
            if (w && w->label) snprintf(choice, sizeof choice, "%s", w->label);
            else if (w) snprintf(choice, sizeof choice, "Icon %d", w->id);
            else if (S.windows) snprintf(choice, sizeof choice, "Choose an icon");
            else snprintf(choice, sizeof choice, emblem ? "%s, %s" : "%s", icons_colour(S.colour)->label, emblem);
            bare_text(choice, .font = app.font, .size = 13, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true);
            bare_text("Conqueror shows this icon. " W_OS " and other apps show the standard icon.", .font = app.font,
                      .size = 12, .color = L.faint);
        }
    }
}

void ui_icons_sheet(void) {
    if (!S.open) return;
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { close_sheet(); return; }
    /* typing finds an emblem at once. Not in the first frame: the Enter that ran ":icon" is still down then. */
    bool first = S.focus_search == 2;
    if (S.focus_search && --S.focus_search == 0) bare_focus(BARE_ID("fi_search"));
    bool enter = false;
    bare_stack(.id = BARE_ID("fi_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_DIALOG, .label = "Change icon" },
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        float w = COLUMNS * CELL_W + (COLUMNS - 1) * GAP + 8 + 44;
        bare_column(.id = BARE_ID("fi_sheet"), .width = w, .padding = 22, .gap = 14, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            header();
            if (icons_windows_count() > 0) pages();
            if (!S.windows) swatches();
            BareBox box = { .padding = 8, .radius = L.liquid ? 10.0f : 4.0f, .color = L.field, .border = 1,
                            .border_color = L.field_border };
            enter = bare_input(S.search, sizeof S.search, .id = BARE_ID("fi_search"), .style = &box, .width = BARE_GROW,
                               .caret = L.accent, .placeholder = S.windows ? "Find an icon" : "Find an emblem",
                               .label = S.windows ? "Find an icon" : "Find an emblem").submitted;
            bool twice = S.windows ? windows_grid() : grid();
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                bool pick = ui_button(BARE_ID("fi_file"), IC_PICTURES, "Choose a picture\xE2\x80\xA6", true, false).clicked;
                bool reset = ui_button(BARE_ID("fi_reset"), 0, "Use the standard icon", S.any_own, false).clicked;
                bare_box(.width = BARE_GROW);
                bool cancel = ui_button(BARE_ID("fi_cancel"), 0, "Cancel", true, false).clicked;
                bool ok = ui_button(BARE_ID("fi_ok"), IC_CHECK, "Apply", !S.windows || S.win[0], true).clicked;
                if (cancel) close_sheet();
                else if (reset) { apply_spec(NULL); close_sheet(); }
                else if (pick) choose_picture();
                else if (ok || twice || (enter && !first)) apply();
            }
        }
    }
}
