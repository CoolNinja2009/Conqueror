/* vis_ui.c: the tab "Visualizer" of the options panel (docs/plans/m4-audio-visualiser.md, section 2.7; the words are
 * in docs/notes/player-visualiser-wording.md).
 *
 * The heading, one line of help, the status lines that apply, the switch, the library (folders, then the visualisers of the open folder), then only the
 * settings of the chosen visualiser, then "Reset to defaults". Each row is a label and a group of chips with the role radio (opts_chip). A chip calls
 * vis_set_option, the same path as the client message "conqueror-vis", and the option is saved at once. */
#include <stdio.h>
#include <string.h>

#include "opts.h"
#include "vis.h"
#include "vis_draw.h"
#include "vis_custom.h"
#include "vis_face.h"
#include "vis_list.h"
#include "kit.h"

typedef struct Choice { const char *label, *value; } Choice;

typedef enum Scope { ALL, ASCII_ONLY, PARTICLES_ONLY, PHONK_ONLY } Scope;

typedef struct Row {
    const char *key, *label;
    Scope scope;
    Choice choices[8];   /* in the order of the tab; ends with a NULL label */
} Row;

/* The styles of the program itself. Each one is a folder of the library, and each value of its key is a visualiser in it (vis_list.h has the others). */
typedef struct Native { const char *folder; VisStyle style; const char *name, *key; Choice items[4]; } Native;
static const Native NATIVE[] = {
    { "ASCII", VIS_STYLE_ASCII, "ascii", "ascii-layout", { { "Symmetric", "symmetric" }, { "Left to right", "linear" }, { "Ring", "ring" } } },
    { "3D", VIS_STYLE_PARTICLES, "particles", "particles-ring", { { "Line", "line" }, { "Bars", "bars" }, { "Dots", "dots" } } },
    { "Phonk", VIS_STYLE_PHONK, "phonk", "phonk-look", { { NULL, NULL } } },   /* its items: LOOK */
};
enum { NATIVES = sizeof NATIVE / sizeof NATIVE[0] };

static const Row ROWS[] = {
    { "sensitivity", "Sensitivity", ALL, { { "Auto", "auto" }, { "Low", "low" }, { "Normal", "normal" }, { "High", "high" } } },
    { "idle", "Idle animation on pause", ALL, { { "On", "yes" }, { "Off", "no" } } },
    { "ascii-chars", "Characters", ASCII_ONLY, { { "Dense", "dense" }, { "Blocks", "blocks" }, { "Dots", "dots" }, { "Simple", "simple" } } },
    { "ascii-colour", "Color", ASCII_ONLY, { { "Spectrum", "spectrum" }, { "White", "white" }, { "Green", "green" }, { "Amber", "amber" },
                                             { "Aurora", "aurora" }, { "Cover art", "cover" } } },
    { "ascii-mirror", "Mirror", ASCII_ONLY, { { "On", "yes" }, { "Off", "no" } } },
    { "ascii-density", "Density", ASCII_ONLY, { { "Fine", "fine" }, { "Normal", "normal" }, { "Large", "large" } } },
    { "ascii-fall", "Fall speed", ASCII_ONLY, { { "Fast", "fast" }, { "Normal", "normal" }, { "Slow", "slow" } } },
    { "ascii-peaks", "Peak hold", ASCII_ONLY, { { "On", "yes" }, { "Off", "no" } } },
    { "ascii-glow", "Glow", ASCII_ONLY, { { "On", "yes" }, { "Off", "no" } } },
    { "particles-colour", "Color", PARTICLES_ONLY, { { "Cover art", "cover" }, { "Blue", "blue" }, { "Violet", "violet" }, { "Pink", "pink" },
                                                     { "Amber", "amber" }, { "Green", "green" }, { "White", "white" } } },
    { "particles-count", "Particles", PARTICLES_ONLY, { { "Few", "few" }, { "Normal", "normal" }, { "Many", "many" } } },
    { "particles-bass", "Bass sensitivity", PARTICLES_ONLY, { { "Low", "low" }, { "Normal", "normal" }, { "High", "high" } } },
    { "particles-shake", "Camera shake", PARTICLES_ONLY, { { "On", "yes" }, { "Off", "no" } } },
    { "phonk-change", "A different preset for each song", PHONK_ONLY, { { "On", "yes" }, { "Off", "no" } } },
    { "phonk-colour", "Color", PHONK_ONLY, { { "From the preset", "look" }, { "Cover art", "cover" }, { "Gold", "gold" }, { "Red", "red" },
                                             { "Green", "green" }, { "Blue", "blue" }, { "Violet", "violet" }, { "White", "white" } } },
    { "phonk-centre", "Center", PHONK_ONLY, { { "Initials", "letters" }, { "Cover art", "cover" }, { "Nothing", "none" } } },
    { "phonk-timer", "Song time", PHONK_ONLY, { { "On", "yes" }, { "Off", "no" } } },
    { "phonk-smoke", "Smoke", PHONK_ONLY, { { "On", "yes" }, { "Off", "no" } } },
    { "phonk-camera", "Camera moves", PHONK_ONLY, { { "On", "yes" }, { "Off", "no" } } },
};

/* These two show below the picture of a face. */
static const Row PICTURE_ROWS[] = {
    { "phonk-picture-size", "Picture size", PHONK_ONLY, { { "Normal", "normal" }, { "Large", "large" }, { "Largest", "largest" } } },
    { "phonk-picture-place", "Picture position", PHONK_ONLY, { { "Higher", "higher" }, { "Middle", "middle" }, { "Lower", "lower" } } },
};

/* A chip that shows the value but cannot change it. */
static void disabled_chip(const char *label, bool on) {
    bare_row(.pad = { 4, 10, 4, 10 }, .radius = 8, .color = on ? BARE_RGBA(72, 160, 255, 70) : BARE_RGBA(255, 255, 255, 8),
             .a11y = { .role = BARE_ROLE_RADIO, .label = label, .checked = on, .disabled = true }) {
        bare_text(label, .size = 12, .color = BARE_RGBA(255, 255, 255, 110), .nowrap = true);
    }
}

static bool choice_shown(const Row *r, const Choice *c) {
    if (strcmp(r->key, "ascii-chars")) return true;
    if (!strcmp(c->value, "blocks")) return vis_chars_available(VIS_CHARS_BLOCKS);
    if (!strcmp(c->value, "dots")) return vis_chars_available(VIS_CHARS_DOTS);
    return true;
}

static void row(int index, const Row *r) {
    const char *now = vis_opts_get(vis_options(), r->key);
    bool disabled = !strcmp(r->key, "ascii-mirror") && vis_options()->ascii_layout == VIS_LAYOUT_RING;
    bare_column(.width = BARE_GROW, .gap = 4, .pad = { 0, 2, 4, 2 }) {
        bare_text(r->label, .size = 12, .color = DIM);
        bare_row(.id = BARE_IDI("vis_row", index), .width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = r->label }) {
            for (int i = 0; i < 8 && r->choices[i].label; i++) {
                const Choice *c = &r->choices[i];
                if (!choice_shown(r, c)) continue;
                bool on = now && !strcmp(now, c->value);
                if (disabled) disabled_chip(c->label, on);
                else if (opts_chip(BARE_IDI("vis_opt", index * 16 + i), c->label, on, BARE_ROLE_RADIO) && !on)
                    vis_set_option(r->key, c->value);
            }
        }
        if (disabled) bare_text("Not available with the layout Ring.", .size = 11, .color = DIM);
    }
}

#define X(id, key, label) { label, key },
static const Choice LOOK[] = { VIS_LOOKS(X) };
#undef X

/* ---- the library ------------------------------------------------------------------------------------------------------- */

static const Choice *items_of(const Native *n, int *count) {
    if (n->style == VIS_STYLE_PHONK) { *count = (int)(sizeof LOOK / sizeof LOOK[0]); return LOOK; }
    for (*count = 0; *count < 4 && n->items[*count].label;) ++*count;
    return n->items;
}

static const Native *native_of(VisStyle style) {
    for (int i = 0; i < NATIVES; i++) if (NATIVE[i].style == style) return &NATIVE[i];
    return NULL;
}

/* The folder of the visualiser that shows. */
static const char *folder_now(void) {
    const Native *n = native_of(vis_options()->style);
    return n ? n->folder : vis_list_folder();
}

const char *vis_label(const VisOpts *o) {
    const Native *n = native_of(o->style);
    if (!n) return bare_fmt("%s  \xC2\xB7  %s", vis_list_folder(), vis_list_name());
    int count;
    const Choice *c = items_of(n, &count);
    const char *value = vis_opts_get(o, n->key);
    for (int i = 0; i < count; i++) if (value && !strcmp(value, c[i].value)) return bare_fmt("%s  \xC2\xB7  %s", n->folder, c[i].label);
    return n->folder;
}

static struct { char open[128], chosen[128]; } T;   /* the open folder, and the folder of the chosen one in the last frame */

static void folder_tile(int i, const char *name, int count) {
    bool on = !strcmp(T.open, name), here = !strcmp(T.chosen, name);
    bare_row(.id = BARE_IDI("vis_folder_tile", i), .width = BARE_GROW, .height = 44, .pad = { 0, 10, 0, 10 }, .gap = 9, .radius = 9, .align = BARE_CENTER,
             .color = on ? BARE_RGBA(72, 160, 255, 70) : BARE_RGBA(255, 255, 255, 12), .border = 1, .border_color = on ? BARE_RGBA(72, 160, 255, 255) : BARE_CLEAR,
             .hover = { .color = on ? BARE_RGBA(72, 160, 255, 90) : HOVER }, .cursor = BARE_CURSOR_HAND, .focusable = true,
             .a11y = { .role = BARE_ROLE_TAB, .label = name, .value = bare_fmt("%d", count), .selected = on }) {
        if (bare_this().clicked || kit_key_pressed(bare_this())) snprintf(T.open, sizeof T.open, "%s", name);
        kit_icon(0xE8B7, 15, here ? ACCENT : BARE_WHITE);
        bare_row(.width = BARE_GROW) bare_text(name, .size = 12.5f, .color = BARE_WHITE, .nowrap = true, .ellipsis = true, .max_lines = 1);
        bare_text(bare_fmt("%d", count), .size = 11.5f, .color = FAINT, .nowrap = true);
    }
}

typedef struct Folder { const char *name; int count; } Folder;
enum { FOLDERS = 64, FOLDER_LINE = 3, ITEM_LINE = 4 };

/* NCS and the other built-in folders come after the styles of the program, and the folders of the user are last. */
static int folders(Folder out[FOLDERS]) {
    int n = 0;
    for (; n < NATIVES; n++) { out[n].name = NATIVE[n].folder; items_of(&NATIVE[n], &out[n].count); }
    for (int i = 0; i < vis_list_count(); i++) {
        const char *name = vis_list_item(i).folder;
        int k = 0;
        while (k < n && strcmp(out[k].name, name)) k++;
        if (k == n && n == FOLDERS) continue;
        if (k == n) out[n++] = (Folder){ name, 0 };
        out[k].count++;
    }
    return n;
}

/* One visualiser. look: a Phonk preset, which shows its colours; -1: none. True when the user chose it. */
static bool item_tile(BareId id, const char *name, const char *help, bool on, int look) {
    bool chosen = false;
    bare_row(.id = id, .width = BARE_GROW, .height = 34, .pad = { 0, 8, 0, look < 0 ? 10.0f : 6.0f }, .gap = 7, .radius = 8, .align = BARE_CENTER,
             .color = on ? ACCENT : BARE_RGBA(255, 255, 255, 18), .hover = { .color = on ? ACCENT : BARE_RGBA(255, 255, 255, 40) },
             .cursor = BARE_CURSOR_HAND, .focusable = true, .a11y = { .role = BARE_ROLE_RADIO, .label = name, .help = help, .checked = on }) {
        chosen = !on && (bare_this().clicked || kit_key_pressed(bare_this()));
        if (look >= 0) {
            float g[3], b[3];
            vis_phonk_swatch(look, g, b);
            bare_row(.width = 20, .height = 20, .radius = 6, .color = BARE_RGBA((int)(b[0] * 110), (int)(b[1] * 110), (int)(b[2] * 110), 255), .align = BARE_CENTER,
                     .justify = BARE_CENTER) {
                bare_box(.width = 12, .height = 12, .radius = 6, .color = BARE_RGBA(0, 0, 0, 255), .border = 2,
                         .border_color = BARE_RGBA((int)(g[0] * 255), (int)(g[1] * 255), (int)(g[2] * 255), 255));
            }
        }
        bare_text(name, .size = 12, .color = BARE_WHITE, .nowrap = true, .ellipsis = true, .max_lines = 1);
    }
    return chosen;
}

static void library(void) {
    const VisOpts *o = vis_options();
    vis_list_refresh();
    if (strcmp(T.chosen, folder_now())) {   /* at the start, and after a copy or a new file: show where it is */
        snprintf(T.chosen, sizeof T.chosen, "%s", folder_now());
        snprintf(T.open, sizeof T.open, "%s", T.chosen);
    }
    Folder f[FOLDERS];
    int nf = folders(f), open = 0;
    while (open < nf && strcmp(f[open].name, T.open)) open++;
    if (open == nf) snprintf(T.open, sizeof T.open, "%s", f[open = 0].name);   /* the folder went away */
    bare_column(.width = BARE_GROW, .gap = 6, .pad = { 0, 14, 4, 2 }, .a11y = { .role = BARE_ROLE_GROUP, .label = "Library" }) {
        bare_text("Library", .size = 12, .color = DIM);
        for (int line = 0; line < nf; line += FOLDER_LINE)
            bare_row(.width = BARE_GROW, .gap = 6)
                for (int i = line; i < line + FOLDER_LINE; i++) {
                    if (i < nf) folder_tile(i, f[i].name, f[i].count);
                    else bare_box(.width = BARE_GROW);
                }
        vis_list_add_row();
        bare_text("A visualizer is one .cqvis file. It only draws: it can't open your files or use the internet.", .size = 11, .color = DIM);
    }
    const Native *n = open < NATIVES ? &NATIVE[open] : NULL;
    int own = 0, choose = -1;   /* own: the items of the program. The files come after them */
    const Choice *c = n ? items_of(n, &own) : NULL;
    int count = own;
    const char *value = n && o->style == n->style ? vis_opts_get(o, n->key) : NULL;
    int at[300];   /* the items of vis_list.h in this folder */
    for (int i = 0; i < vis_list_count() && count - own < 300; i++) if (!strcmp(vis_list_item(i).folder, T.open)) at[count++ - own] = i;
    /* A large folder scrolls by itself, so the settings below it stay near. */
    enum { LINES = 5, STEP = 40 };
    bool large = count > LINES * ITEM_LINE;
    bare_column(.width = BARE_GROW, .gap = 6, .pad = { 0, 14, 4, 2 }) {
        bare_text(T.open, .size = 12, .color = DIM);
        bare_column(.id = BARE_ID("vis_items"), .width = BARE_GROW, .height = large ? LINES * STEP + STEP / 2 : BARE_FIT, .scroll = large ? BARE_SCROLL_Y : 0, .gap = 6,
                    .pad = { 0, large ? 10.0f : 0, 0, 0 }, .a11y = { .role = BARE_ROLE_GROUP, .label = T.open }) {
            for (int left = 0; left < count; left += ITEM_LINE)
                bare_row(.width = BARE_GROW, .gap = 6)
                    for (int i = left; i < left + ITEM_LINE; i++) {
                        if (i >= count) { bare_box(.width = BARE_GROW); continue; }
                        if (i < own) {
                            if (item_tile(BARE_IDI("vis_look", i), c[i].label, NULL, value && !strcmp(value, c[i].value), n->style == VIS_STYLE_PHONK ? i : -1)) choose = i;
                        } else {
                            VisListItem it = vis_list_item(at[i - own]);
                            if (item_tile(BARE_IDI("vis_file", at[i - own]), it.name, it.own ? it.file : NULL, it.chosen, -1)) choose = i;
                        }
                    }
        }
        if (n && n->style == VIS_STYLE_PHONK && value && o->phonk_change) {
            bare_text(bare_fmt("This song uses %s.", LOOK[vis_look_now()].label), .size = 11, .color = DIM);
            bare_text("Each song has its own preset now. Turn this off below to use the preset that you select.", .size = 11, .color = DIM);
        }
    }
    if (choose >= 0 && choose < own) {
        vis_set_option(n->key, c[choose].value);
        vis_set_option("style", n->name);
    } else if (choose >= 0) vis_list_choose(at[choose - own]);
}

/* The picture for the background of a preset: its file names, and the buttons to choose and to remove it. */
static void face_row(VisPlace place) {
    bool face = place == VIS_PLACE_FACE;
    const char *f = bare_file_chosen(BARE_ID("vis_face"));
    if (f && f[0]) kit_say(vis_face_choose(place, f) ? "Background picture changed." : "Couldn't use this file. Choose a JPG, PNG or WebP picture.");
    const char *tall = vis_face_name(place), *wide = face ? vis_face_name(VIS_PLACE_FACE_WIDE) : "";
    VisBuiltIn built = vis_face_built(place);
    bare_column(.width = BARE_GROW, .gap = 4, .pad = { 0, 14, 4, 2 }, .a11y = { .role = BARE_ROLE_GROUP, .label = "Background picture" }) {
        bare_text("Background picture", .size = 12, .color = DIM);
        if (*tall) bare_text(tall, .size = 12, .color = BARE_WHITE, .nowrap = true, .ellipsis = true, .max_lines = 1);
        if (*wide) bare_text(wide, .size = 12, .color = BARE_WHITE, .nowrap = true, .ellipsis = true, .max_lines = 1);
        if (!*tall && !*wide && built == VIS_BUILT_ON) bare_text("Built-in picture", .size = 12, .color = BARE_WHITE);
        bare_row(.gap = 6) {
            if (opts_chip(BARE_ID("vis_face_choose"), "Choose a picture\xE2\x80\xA6", false, BARE_ROLE_BUTTON))
                bare_file_dialog(BARE_ID("vis_face"), BARE_FILE_OPEN, "Pictures:jpg;jpeg;png;webp;bmp", NULL);
            if (*tall && *wide) {
                if (opts_chip(BARE_ID("vis_face_tall"), "Remove tall", false, BARE_ROLE_BUTTON)) vis_face_remove_one(VIS_PLACE_FACE);
                if (opts_chip(BARE_ID("vis_face_wide"), "Remove wide", false, BARE_ROLE_BUTTON)) vis_face_remove_one(VIS_PLACE_FACE_WIDE);
            } else if ((*tall || *wide || built == VIS_BUILT_ON) && opts_chip(BARE_ID("vis_face_remove"), "Remove", false, BARE_ROLE_BUTTON)) vis_face_remove(place);
            else if (!*tall && !*wide && built == VIS_BUILT_OFF && opts_chip(BARE_ID("vis_face_built"), "Use built-in", false, BARE_ROLE_BUTTON)) vis_face_use_built(place);
        }
        if (place != VIS_PLACE_FIGURE)
            bare_text(face ? "A tall picture shows in a tall window, and a wide one in a wide window. One picture alone shows in both." : "The picture shows in a tall window.", .size = 11, .color = DIM);
    }
    for (int i = 0; face && i < (int)(sizeof PICTURE_ROWS / sizeof PICTURE_ROWS[0]); i++) row(40 + i, &PICTURE_ROWS[i]);
}

void vis_options_tab(void) {
    const VisOpts *o = vis_options();
    bare_column(.id = BARE_ID("vis_tab"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .gap = 8,
                .a11y = { .role = BARE_ROLE_GROUP, .label = "Visualizer" }) {
        bare_text("Visualizer", .size = 14, .weight = BARE_SEMIBOLD, .color = BARE_WHITE);
        bare_text("Shows for files with no video.", .size = 12, .color = DIM);
        const char *status = vis_feed_state_text();
        if (status) bare_text(status, .size = 12, .color = BARE_RGBA(255, 196, 60, 255));
        if (!vis_particles_available())
            bare_text("The folder 3D isn't available on this PC.", .size = 12, .color = BARE_RGBA(255, 196, 60, 255));
        if (!vis_phonk_available())
            bare_text("The folder Phonk isn't available on this PC.", .size = 12, .color = BARE_RGBA(255, 196, 60, 255));
        if (!vis_custom_available())
            bare_text("Visualizers from files aren't available on this PC.", .size = 12, .color = BARE_RGBA(255, 196, 60, 255));
        bare_row(.width = BARE_GROW, .pad = { 0, 10, 0, 0 })
            if (kit_switch(BARE_ID("vis_on"), "Show the visualizer", NULL, o->style != VIS_STYLE_OFF)) vis_turn(o->style == VIS_STYLE_OFF);
        if (o->style != VIS_STYLE_OFF) {
            library();
            bare_text(vis_label(o), .size = 13, .weight = BARE_SEMIBOLD, .color = BARE_WHITE);
        }
        if (o->style == VIS_STYLE_CUSTOM) vis_list_rows();
        VisPlace place = o->style == VIS_STYLE_PHONK ? (VisPlace)vis_phonk_place_of(vis_look_now()) : VIS_PLACE_NONE;
        if (place != VIS_PLACE_NONE) face_row(place);
        if (o->style != VIS_STYLE_OFF) {
            for (int i = 0; i < (int)(sizeof ROWS / sizeof ROWS[0]); i++) {
                const Row *r = &ROWS[i];
                if (r->scope == ASCII_ONLY && o->style != VIS_STYLE_ASCII) continue;
                if (r->scope == PHONK_ONLY && o->style != VIS_STYLE_PHONK) continue;
                if (r->scope == PARTICLES_ONLY && o->style != VIS_STYLE_PARTICLES) continue;
                row(i + 1, r);
            }
        }
        bare_row(.pad = { 6, 0, 2, 0 }) {
            if (opts_chip(BARE_ID("vis_reset"), "Reset to defaults", false, BARE_ROLE_BUTTON)) vis_reset_options();
        }
    }
}
