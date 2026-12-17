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

#define DIM BARE_RGBA(255, 255, 255, 165)

typedef struct Choice { const char *label, *value; } Choice;

typedef enum Scope { ALL, ASCII_ONLY, PARTICLES_ONLY } Scope;

typedef struct Row {
    const char *key, *label;
    Scope scope;
    Choice choices[8];   /* in the order of the tab; ends with a NULL label */
} Row;

static const Row STYLE = { "style", "Style", ALL, { { "ASCII spectrum", "ascii" }, { "Particles", "particles" }, { "Off", "off" } } };

static const Row ROWS[] = {
    { "sensitivity", "Sensitivity", ALL, { { "Auto", "auto" }, { "Low", "low" }, { "Normal", "normal" }, { "High", "high" } } },
    { "idle", "Idle animation on pause", ALL, { { "On", "yes" }, { "Off", "no" } } },
    { "ascii-layout", "Layout", ASCII_ONLY, { { "Symmetric", "symmetric" }, { "Left to right", "linear" }, { "Ring", "ring" } } },
    { "ascii-chars", "Characters", ASCII_ONLY, { { "Dense", "dense" }, { "Blocks", "blocks" }, { "Dots", "dots" }, { "Simple", "simple" } } },
    { "ascii-colour", "Colour", ASCII_ONLY, { { "Spectrum", "spectrum" }, { "White", "white" }, { "Green", "green" }, { "Amber", "amber" },
                                             { "Aurora", "aurora" }, { "Cover art", "cover" } } },
    { "ascii-mirror", "Mirror", ASCII_ONLY, { { "On", "yes" }, { "Off", "no" } } },
    { "ascii-density", "Density", ASCII_ONLY, { { "Fine", "fine" }, { "Normal", "normal" }, { "Large", "large" } } },
    { "ascii-fall", "Fall speed", ASCII_ONLY, { { "Fast", "fast" }, { "Normal", "normal" }, { "Slow", "slow" } } },
    { "ascii-peaks", "Peak hold", ASCII_ONLY, { { "On", "yes" }, { "Off", "no" } } },
    { "ascii-glow", "Glow", ASCII_ONLY, { { "On", "yes" }, { "Off", "no" } } },
    { "particles-colour", "Colour", PARTICLES_ONLY, { { "Cover art", "cover" }, { "Blue", "blue" }, { "Violet", "violet" }, { "Pink", "pink" },
                                                     { "Amber", "amber" }, { "Green", "green" }, { "White", "white" } } },
    { "particles-count", "Particles", PARTICLES_ONLY, { { "Few", "few" }, { "Normal", "normal" }, { "Many", "many" } } },
    { "particles-ring", "Ring", PARTICLES_ONLY, { { "Bars", "bars" }, { "Line", "line" }, { "Dots", "dots" } } },
    { "particles-bass", "Bass sensitivity", PARTICLES_ONLY, { { "Low", "low" }, { "Normal", "normal" }, { "High", "high" } } },
    { "particles-shake", "Camera shake", PARTICLES_ONLY, { { "On", "yes" }, { "Off", "no" } } },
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
        bare_row(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = r->label }) {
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

void vis_options_tab(void) {
    const VisOpts *o = vis_options();
    bare_column(.id = BARE_ID("vis_tab"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .gap = 8,
                .a11y = { .role = BARE_ROLE_GROUP, .label = "Visualiser" }) {
        bare_text("Visualiser", .size = 14, .weight = BARE_SEMIBOLD, .color = BARE_WHITE);
        bare_text("Shows for files with no video.", .size = 12, .color = DIM);
        const char *status = vis_feed_state_text();
        if (status) bare_text(status, .size = 12, .color = BARE_RGBA(255, 196, 60, 255));
        if (!vis_particles_available())
            bare_text("Particles is not available on this device.", .size = 12, .color = BARE_RGBA(255, 196, 60, 255));
        row(0, &STYLE);
        if (o->style != VIS_STYLE_OFF) {
            for (int i = 0; i < (int)(sizeof ROWS / sizeof ROWS[0]); i++) {
                const Row *r = &ROWS[i];
                if (r->scope == ASCII_ONLY && o->style != VIS_STYLE_ASCII) continue;
                if (r->scope == PARTICLES_ONLY && o->style != VIS_STYLE_PARTICLES) continue;
                row(i + 1, r);
            }
        }
        bare_row(.pad = { 6, 0, 2, 0 }) {
            if (opts_chip(BARE_ID("vis_reset"), "Reset to defaults", false, BARE_ROLE_BUTTON)) vis_reset_options();
        }
    }
}
