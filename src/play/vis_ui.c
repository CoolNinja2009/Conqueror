/* vis_ui.c: the tab "Visualiser" of the options panel (docs/plans/m4-audio-visualiser.md, section 2.7; the words are
 * in docs/notes/player-visualiser-wording.md).
 *
 * The heading, one line of help, the status lines that apply, the row Style, then only the rows of the chosen style,
 * then "Reset to defaults". Each row is a label and a group of chips with the role radio (opts_chip). A chip calls
 * vis_set_option, the same path as the client message "conqueror-vis", and the option is saved at once. */
#include <string.h>

#include "opts.h"
#include "vis.h"
#include "vis_draw.h"
#include "vis_custom.h"
#include "vis_face.h"
#include "vis_list.h"
#include "kit.h"

#define DIM BARE_RGBA(255, 255, 255, 165)

typedef struct Choice { const char *label, *value; } Choice;

typedef enum Scope { ALL, ASCII_ONLY, PARTICLES_ONLY, PHONK_ONLY } Scope;

typedef struct Row {
    const char *key, *label;
    Scope scope;
    Choice choices[8];   /* in the order of the tab; ends with a NULL label */
} Row;

static const Row STYLE = { "style", "Style", ALL, { { "ASCII spectrum", "ascii" }, { "Particles", "particles" }, { "Phonk", "phonk" }, { "Custom", "custom" }, { "Off", "off" } } };

static const Row ROWS[] = {
    { "sensitivity", "Sensitivity", ALL, { { "Auto", "auto" }, { "Low", "low" }, { "Normal", "normal" }, { "High", "high" } } },
    { "idle", "Idle animation on pause", ALL, { { "On", "yes" }, { "Off", "no" } } },
    { "ascii-layout", "Layout", ASCII_ONLY, { { "Symmetric", "symmetric" }, { "Left to right", "linear" }, { "Ring", "ring" } } },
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
    { "particles-ring", "Ring", PARTICLES_ONLY, { { "Bars", "bars" }, { "Line", "line" }, { "Dots", "dots" } } },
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

/* The presets of the Phonk style: a grid of buttons. The ring on a button has the colours of its preset. */
#define PER_LINE 4
#define X(id, key, label) { label, key },
static const Choice LOOK[] = { VIS_LOOKS(X) };
#undef X
static void presets(const VisOpts *o) {
    const int n = (int)(sizeof LOOK / sizeof LOOK[0]);
    bare_column(.width = BARE_GROW, .gap = 4, .pad = { 0, 14, 4, 2 }) {
        bare_text("Preset", .size = 12, .color = DIM);
        bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Preset" }) {
            for (int line = 0; line < n; line += PER_LINE) {
                bare_row(.width = BARE_GROW, .gap = 6) {
                    for (int i = line; i < line + PER_LINE; i++) {
                        if (i >= n) { bare_box(.width = BARE_GROW); continue; }
                        bool on = (int)o->phonk_look == i;
                        float g[3], b[3];
                        vis_phonk_swatch(i, g, b);
                        bare_row(.id = BARE_IDI("vis_look", i), .width = BARE_GROW, .height = 34, .pad = { 0, 8, 0, 6 }, .gap = 7, .radius = 8, .align = BARE_CENTER,
                                 .color = on ? BARE_RGBA(72, 160, 255, 255) : BARE_RGBA(255, 255, 255, 18), .cursor = BARE_CURSOR_HAND, .focusable = true,
                                 .hover = { .color = on ? BARE_RGBA(72, 160, 255, 255) : BARE_RGBA(255, 255, 255, 40) },
                                 .a11y = { .role = BARE_ROLE_RADIO, .label = LOOK[i].label, .checked = on }) {
                            BareState st = bare_this();
                            if (!on && (st.clicked || (st.focused && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE)))))
                                vis_set_option("phonk-look", LOOK[i].value);
                            bare_row(.width = 20, .height = 20, .radius = 6, .color = BARE_RGBA((int)(b[0] * 110), (int)(b[1] * 110), (int)(b[2] * 110), 255), .align = BARE_CENTER,
                                     .justify = BARE_CENTER) {
                                bare_box(.width = 12, .height = 12, .radius = 6, .color = BARE_RGBA(0, 0, 0, 255), .border = 2,
                                         .border_color = BARE_RGBA((int)(g[0] * 255), (int)(g[1] * 255), (int)(g[2] * 255), 255));
                            }
                            bare_text(LOOK[i].label, .size = 12, .color = BARE_WHITE, .nowrap = true, .ellipsis = true, .max_lines = 1);
                        }
                    }
                }
            }
        }
        if (o->phonk_change) bare_text(bare_fmt("This song uses %s.", LOOK[vis_look_now()].label), .size = 11, .color = DIM);
        if (o->phonk_change) bare_text("Each song has its own preset now. Turn this off below to use the preset that you select.", .size = 11, .color = DIM);
    }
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
            bare_text("Particles isn't available on this PC.", .size = 12, .color = BARE_RGBA(255, 196, 60, 255));
        if (!vis_phonk_available())
            bare_text("Phonk isn't available on this PC.", .size = 12, .color = BARE_RGBA(255, 196, 60, 255));
        if (!vis_custom_available())
            bare_text("Custom isn't available on this PC.", .size = 12, .color = BARE_RGBA(255, 196, 60, 255));
        row(0, &STYLE);
        if (o->style == VIS_STYLE_CUSTOM) vis_list_rows();
        VisPlace place = o->style == VIS_STYLE_PHONK ? (VisPlace)vis_phonk_place_of(vis_look_now()) : VIS_PLACE_NONE;
        if (place != VIS_PLACE_NONE) face_row(place);
        if (o->style == VIS_STYLE_PHONK) presets(o);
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
