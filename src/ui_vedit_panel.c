/* ui_vedit_panel.c: the panel at the right side of the preview (see ui_vedit.h). It has the values of what is selected:
 * the filters of the clips, a title, a picture or the music.
 *
 * A field changes the edit while the user types, so the preview shows each value. All that the user types in one field is
 * one undo step. A value that is not possible does not change the edit, and the value from before comes back. */
#include "plat/plat_text.h"
#include "ui_vedit.h"
#include "ui_commands.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PANEL_W ui_edge_w(UI_EDGE_VEDIT)
#define PAD 14
#define FIELDS 24

static struct {
    char   text[FIELDS][24];
    char   title[256];
    int    had;              /* the field with the focus in the last frame, or -1. FIELDS: the text of a title */
    int    now;              /* of this frame */
    bool   grouped, bad;
    double lo, hi;           /* of the bad value */
} F = { .had = -1 };

void ve_panel_done(void) {
    if (F.grouped && V.list) vedit_group_end(V.list);
    F.grouped = false;
}

bool ve_panel_typing(void) { return V.filters && F.had >= 0; }

static void begin_change(void) {
    if (F.grouped) return;
    vedit_group_begin(V.list);
    F.grouped = true;
}

static float inner(void) { return PANEL_W - 2 * PAD; }

static void section(const char *text) {
    bare_text(text, .font = app.font, .size = 13, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
}

/* A field for a number. True when the user typed a new value that is possible: it is in *out. */
static bool num(int i, const char *label, float width, double now, double lo, double hi, double *out) {
    bool hit = false;
    BareId id = BARE_IDI("vedit_f", i);
    if (bare_focused() != id) ve_fmt_num(F.text[i], (int)sizeof F.text[i], now);
    bare_column(.width = width, .gap = 3) {
        ve_small_text(label, L.muted);
        BareBox box = ve_field_box();
        BareTextStyle ts = ve_field_text();
        BareState s = bare_input(F.text[i], sizeof F.text[i], .id = id, .label = label, .style = &box, .text_style = &ts, .caret = L.accent,
                                 .width = width);
        if (s.focused) F.now = i;
        if (s.changed || s.submitted) {
            char *end;
            double v = strtod(F.text[i], &end);
            while (*end == ' ') end++;
            F.bad = end == F.text[i] || *end || !(v >= lo && v <= hi);
            F.lo = lo, F.hi = hi;
            if (!F.bad && fabs(v - now) > 1e-9) { begin_change(); *out = v; hit = true; }
        }
        if (s.submitted) bare_focus(ve_timeline_id());   /* Enter: back to the timeline and its keys */
    }
    return hit;
}

/* Chips in as many rows as they need. The number of the chip that was chosen, or -1. can: a bit for each chip. */
static int chips(const char *group, BareId base, const char *const *labels, int n, int on, unsigned can, bool switches, unsigned on_bits) {
    int hit = -1, i = 0;
    BareTextStyle ts = { .font = app.font, .size = 12.5f };
    bare_column(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = group }) {
        while (i < n) {
            float w = 0;
            int first = i;
            while (i < n) {
                bool is = switches ? (on_bits >> i & 1) != 0 : i == on;
                float c = bare_text_width(labels[i], &ts) + 23 + (switches && is ? 17 : 0);
                if (i > first && w + 6 + c > inner()) break;
                w += c + (i > first ? 6 : 0);
                i++;
            }
            bare_row(.gap = 6) {
                for (int j = first; j < i; j++) {
                    bool is = switches ? (on_bits >> j & 1) != 0 : j == on;
                    if (ve_chip(base + (BareId)j, labels[j], is, (can >> j & 1) != 0, j + 1, switches ? 0 : n, NULL)) hit = j;
                }
            }
        }
    }
    return hit;
}

static void run_words(int id, const char *a, const char *b) {
    const char *w[2] = { a, b };
    ui_cmd_run(id, active_tab(), w, b ? 2 : 1, NULL, 0);
}

/* ---- the filters of the clips ------------------------------------------------------------------------------------- */

enum { F_SPEED, F_CW, F_CH, F_CX, F_CY, F_BRI, F_CON, F_SAT, F_GAIN, F_FIN, F_FOUT, F_TRANS,
       F_OSTART, F_OLEN, F_OSIZE, F_OPAC, F_OX, F_OY, F_MGAIN, F_MIN, F_MOUT, F_MAT, F_MSKIP };

static void crop_field(int which, double v, VeditFilters f) {
    int pw, ph;
    ve_picture_size(&pw, &ph);
    if (!f.crop_w || !f.crop_h) f.crop_w = pw, f.crop_h = ph, f.crop_x = f.crop_y = 0;
    int n = (int)v;
    if (which == F_CW) { f.crop_w = n; if (f.crop_x + n > pw) f.crop_x = pw - n; }
    if (which == F_CH) { f.crop_h = n; if (f.crop_y + n > ph) f.crop_y = ph - n; }
    if (which == F_CX) { f.crop_x = n; if (f.crop_w + n > pw) f.crop_w = pw - n; }
    if (which == F_CY) { f.crop_y = n; if (f.crop_h + n > ph) f.crop_h = ph - n; }
    if (f.crop_w >= pw && f.crop_h >= ph) f.crop_w = f.crop_h = f.crop_x = f.crop_y = 0;
    ve_set_filters(&f, VEDIT_FX_CROP);
}

static void clip_panel(void) {
    Tab *t = active_tab();
    VeditList *l = V.list;
    VeditFilters f = ve_shown_filters();
    float half = (inner() - 8) / 2, third = (inner() - 16) / 3;
    double v;
    char head[64];
    int n = vedit_marked(l);
    if (n == 0) snprintf(head, sizeof head, l->nclips == 1 ? "The clip" : "All clips");
    else if (n == 1) snprintf(head, sizeof head, "Clip %d", V.sel >= 0 ? V.sel + 1 : 1);
    else snprintf(head, sizeof head, "%d clips", n);
    bare_text(head, .font = app.font, .size = 14, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);

    section("Speed");
    static const char *const speeds[5] = { "0.5", "1", "1.5", "2", "4" };
    static const char *const speed_l[5] = { "0.5\xC3\x97", "1\xC3\x97", "1.5\xC3\x97", "2\xC3\x97", "4\xC3\x97" };
    int on = -1;
    for (int i = 0; i < 5; i++) if (fabs(f.speed - atof(speeds[i])) < 1e-6) on = i;
    int hit = chips("Speed", BARE_ID("ve_sp"), speed_l, 5, on, ~0u, false, 0);
    if (hit >= 0) run_words(UC_EDIT_SPEED, speeds[hit], NULL);
    if (num(F_SPEED, "Other speed (0.25 to 4)", half + 30, f.speed, 0.25, 4, &v)) { f.speed = v; ve_set_filters(&f, VEDIT_FX_SPEED); }

    if (l->nclips > 1 && ve_can(VEDIT_NO_TRANS)) {
        int at = V.sel >= 0 ? V.sel : -1, c;
        int64_t src;
        if (at < 0 && ve_at_playhead(&c, &src)) at = c;
        int into = at > 0 ? at : 1;
        const VeditClip *k = &l->clips[into];
        section(at > 0 ? "Transition from the clip before" : "Transition to the next clip");
        static const char *const kinds[3] = { "None", "Cross-fade", "Through black" }, *const words[3] = { "none", "fade", "black" };
        hit = chips("Transition", BARE_ID("ve_tr"), kinds, 3, k->trans, ~0u, false, 0);
        if (hit >= 0) run_words(UC_EDIT_TRANS, words[hit], NULL);
        if (k->trans != VEDIT_TRANS_NONE &&
            num(F_TRANS, "Seconds", third, (double)k->trans_us / 1e6, 0.1, 10, &v)) {
            vedit_set_transition(l, into, (VeditTrans)k->trans, (int64_t)(v * 1e6));
            ve_after_change();
        }
    }

    section("Fades");
    bare_row(.gap = 8) {
        if (num(F_FIN, "Fade in", half, f.fade_in_s, 0, 10, &v)) { f.fade_in_s = v; ve_set_filters(&f, VEDIT_FX_FADE); }
        if (num(F_FOUT, "Fade out", half, f.fade_out_s, 0, 10, &v)) { f.fade_out_s = v; ve_set_filters(&f, VEDIT_FX_FADE); }
    }

    section("Sound");
    bare_row(.gap = 8, .align = BARE_END) {
        if (num(F_GAIN, "Gain (dB)", half, f.gain_db, -30, 30, &v)) { f.gain_db = v; ve_set_filters(&f, VEDIT_FX_GAIN); }
        if (ve_chip(BARE_ID("ve_mute"), "Mute", f.mute != 0, true, 0, 0, NULL)) ui_cmd(UC_EDIT_MUTE, t);
    }
    if (ve_can(VEDIT_NO_LOUD)) {
        if (ve_chip(BARE_ID("ve_loud"), "Same loudness", f.loud_db != 0, V.nloud == 0, 0, 0,
                    "Measures the sound and makes each clip equally loud."))
            ui_cmd(UC_EDIT_LOUD, t);
        if (f.loud_db != 0) {
            char g[24], text[64];
            ve_fmt_num(g, sizeof g, round(f.loud_db * 10) / 10);
            snprintf(text, sizeof text, "This clip: %s%s dB", f.loud_db > 0 ? "+" : "", g);
            ve_small_text(text, L.muted);
        }
    }

    section("Crop");
    static const char *const shapes[5] = { "None", "16:9", "1:1", "9:16", "4:5" };
    hit = chips("Crop", BARE_ID("ve_cr"), shapes, 5, f.crop_w ? -1 : 0, ~0u, false, 0);
    if (hit == 0) ui_cmd(UC_EDIT_CROP, t);
    else if (hit > 0) run_words(UC_EDIT_CROP, shapes[hit], NULL);
    int pw, ph;
    ve_picture_size(&pw, &ph);
    bool cut = f.crop_w > 0 && f.crop_h > 0;
    bare_row(.gap = 8) {
        if (num(F_CW, "Width", half, cut ? f.crop_w : pw, 2, pw, &v)) crop_field(F_CW, v, f);
        if (num(F_CH, "Height", half, cut ? f.crop_h : ph, 2, ph, &v)) crop_field(F_CH, v, f);
    }
    bare_row(.gap = 8) {
        if (num(F_CX, "Left", half, cut ? f.crop_x : 0, 0, pw - 2, &v)) crop_field(F_CX, v, f);
        if (num(F_CY, "Top", half, cut ? f.crop_y : 0, 0, ph - 2, &v)) crop_field(F_CY, v, f);
    }

    section("Rotate and flip");
    static const char *const deg[4] = { "0", "90", "180", "270" };
    static const char *const deg_l[4] = { "0\xC2\xB0", "90\xC2\xB0", "180\xC2\xB0", "270\xC2\xB0" };
    hit = chips("Rotate", BARE_ID("ve_rot"), deg_l, 4, f.rotate / 90, ~0u, false, 0);
    if (hit >= 0) run_words(UC_EDIT_ROTATE, deg[hit], NULL);
    static const char *const flips[2] = { "Left and right", "Top and bottom" }, *const flip_w[2] = { "horizontal", "vertical" };
    hit = chips("Flip", BARE_ID("ve_flip"), flips, 2, -1, ~0u, true, (f.flip_h ? 1u : 0) | (f.flip_v ? 2u : 0));
    if (hit >= 0) run_words(UC_EDIT_FLIP, flip_w[hit], NULL);

    section("Color");
    bare_row(.gap = 8) {
        if (num(F_BRI, "Brightness", third, f.brightness, -1, 1, &v)) { f.brightness = v; ve_set_filters(&f, VEDIT_FX_COLOR); }
        if (num(F_CON, "Contrast", third, f.contrast, 0.5, 2, &v)) { f.contrast = v; ve_set_filters(&f, VEDIT_FX_COLOR); }
        if (num(F_SAT, "Saturation", third, f.saturation, 0, 3, &v)) { f.saturation = v; ve_set_filters(&f, VEDIT_FX_COLOR); }
    }

    if (ve_can(VEDIT_NO_REVERSE) || ve_can(VEDIT_NO_STEADY)) {
        section("Motion");
        bare_row(.gap = 6) {
            if (ve_can(VEDIT_NO_REVERSE) && ve_chip(BARE_ID("ve_reverse"), "Play backwards", f.reverse != 0, true, 0, 0, NULL))
                ui_cmd(UC_EDIT_REVERSE, t);
            if (ve_can(VEDIT_NO_STEADY) && ve_chip(BARE_ID("ve_steady"), "Less shake", f.steady != 0, true, 0, 0, NULL))
                ui_cmd(UC_EDIT_STEADY, t);
        }
        if (f.reverse) ve_small_text("The preview plays this clip without sound. The export has the sound.", L.muted);
    }
    if (ui_button(BARE_ID("ve_reset"), IC_REFRESH, "Reset filters", vedit_filters_active(&f), false).clicked) ui_cmd(UC_EDIT_RESET, t);
}

/* ---- a title or a picture ------------------------------------------------------------------------------------------ */

static void set_over(const VeditOver *o) {
    vedit_set_over(V.list, V.over, o);
    ve_after_change();
}

/* Nine places on the video. */
static void places(VeditOver *o) {
    int cw, ch;
    vedit_canvas(V.list, &cw, &ch);
    double w, h, m = 0.03;
    ve_over_size(o, ch > 0 ? (double)cw / ch : 1.78, &w, &h);
    double xs[3] = { w / 2 + m, 0.5, 1 - w / 2 - m }, ys[3] = { h / 2 + m, 0.5, 1 - h / 2 - m };
    if (xs[0] > 0.5) xs[0] = xs[2] = 0.5;
    if (ys[0] > 0.5) ys[0] = ys[2] = 0.5;
    static const char *const names[9] = { "Top left", "Top", "Top right", "Left", "Middle", "Right", "Bottom left", "Bottom", "Bottom right" };
    bare_column(.gap = 4, .a11y = { .role = BARE_ROLE_GROUP, .label = "Place" }) {
        for (int y = 0; y < 3; y++) bare_row(.gap = 4) {
            for (int x = 0; x < 3; x++) {
                bool on = fabs(o->x - xs[x]) < 0.004 && fabs(o->y - ys[y]) < 0.004;
                BareState s = bare_box(.id = BARE_IDI("ve_place", y * 3 + x), .width = 38, .height = 22, .radius = 4, .color = on ? L.accent : L.field,
                         .border = 1, .border_color = on ? L.accent : L.field_border, .hover = { .color = on ? L.accent : L.hover },
                         .focusable = true, .focus = { .border_color = L.accent },
                         .a11y = { .role = BARE_ROLE_RADIO, .label = names[y * 3 + x], .checked = on, .index = y * 3 + x + 1, .count = 9 });
                if (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER)))) {
                    o->x = xs[x];
                    o->y = ys[y];
                    set_over(o);
                }
            }
        }
    }
}

static void over_panel(void) {
    VeditOver o = *ve_over();
    bool title = o.kind == VEDIT_OVER_TITLE;
    float half = (inner() - 8) / 2;
    double v, len = (double)vedit_length(V.list) / 1e6;
    bare_text(title ? "Title" : "Picture", .font = app.font, .size = 14, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
    if (title) {
        BareId id = BARE_ID("ve_title_text");
        if (bare_focused() != id) snprintf(F.title, sizeof F.title, "%s", o.text);
        BareBox box = ve_field_box();
        BareTextStyle ts = ve_field_text();
        BareState s = bare_input(F.title, sizeof F.title, .id = id, .label = "Text", .style = &box, .text_style = &ts, .caret = L.accent,
                                 .width = inner(), .multiline = true, .lines = 2);
        if (s.focused) F.now = FIELDS;
        if (s.changed && F.title[0]) {
            begin_change();
            snprintf(o.text, sizeof o.text, "%s", F.title);
            set_over(&o);
        }
        static const char *const fonts[VEDIT_FONTS] = { "Plain", "Bold", "Serif", "Mono" };
        section("Letters");
        int hit = chips("Letters", BARE_ID("ve_font"), fonts, VEDIT_FONTS, o.font, ~0u, false, 0);
        if (hit >= 0) { o.font = hit; set_over(&o); }
        static const struct { uint32_t c; const char *name; } colors[] = {
            { 0xFFFFFF, "White" }, { 0x101010, "Black" }, { 0xFFD54A, "Yellow" }, { 0xFF6B4A, "Red" }, { 0x5AC8FA, "Blue" }, { 0x7ED957, "Green" },
            { 0xFF8AD8, "Pink" },
        };
        bare_row(.gap = 7, .a11y = { .role = BARE_ROLE_GROUP, .label = "Color" }) {
            for (int i = 0; i < 7; i++) {
                bool on = o.color == colors[i].c;
                BareState st = bare_box(.id = BARE_IDI("ve_tcolor", i), .width = 26, .height = 26, .radius = 13, .border = on ? 3.0f : 1.0f,
                         .color = BARE_RGB((unsigned char)(colors[i].c >> 16), (unsigned char)(colors[i].c >> 8), (unsigned char)colors[i].c),
                         .border_color = on ? L.accent : L.field_border, .focusable = true, .focus = { .border_color = L.accent },
                         .a11y = { .role = BARE_ROLE_RADIO, .label = colors[i].name, .checked = on, .index = i + 1, .count = 7 });
                if (st.clicked || (st.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER)))) {
                    o.color = colors[i].c;
                    set_over(&o);
                }
            }
        }
        static const char *const sw[2] = { "Dark box", "Fade" };
        hit = chips("Look", BARE_ID("ve_tlook"), sw, 2, -1, ~0u, true, (o.box ? 1u : 0) | (o.fade ? 2u : 0));
        if (hit == 0) { o.box = !o.box; set_over(&o); }
        if (hit == 1) { o.fade = !o.fade; set_over(&o); }
    } else {
        char name[256];
        u8_from_w(name, sizeof name, path_leaf(V.list->assets[o.asset].path), -1);
        bare_text(name, .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow, .nowrap = true, .ellipsis = true);
    }
    section("Size and place");
    bare_row(.gap = 8) {
        if (num(F_OSIZE, "Size (%)", half, round(o.size * 1000) / 10, title ? 1 : 1, title ? 50 : 100, &v)) { o.size = v / 100; set_over(&o); }
        if (num(F_OPAC, "Opacity (%)", half, round(o.opacity * 100), 5, 100, &v)) { o.opacity = v / 100; set_over(&o); }
    }
    places(&o);
    ve_small_text("Or drag it in the preview.", L.muted);
    section("Time");
    bare_row(.gap = 8) {
        double at = (double)o.start_us / 1e6, size = (double)(o.end_us - o.start_us) / 1e6;
        if (num(F_OSTART, "Starts at (s)", half, round(at * 100) / 100, 0, len - 0.1 > 0 ? len - 0.1 : 0, &v)) {
            o.end_us += (int64_t)(v * 1e6) - o.start_us;
            o.start_us = (int64_t)(v * 1e6);
            set_over(&o);
        }
        if (num(F_OLEN, "Length (s)", half, round(size * 100) / 100, 0.1, len > 1 ? len : 1, &v)) {
            o.end_us = o.start_us + (int64_t)(v * 1e6);
            set_over(&o);
        }
    }
    if (ui_button(BARE_ID("ve_over_remove"), IC_DELETE, title ? "Remove the title" : "Remove the picture", true, false).clicked)
        ui_cmd(UC_EDIT_DELETE, active_tab());
}

/* ---- the music ---------------------------------------------------------------------------------------------------- */

static void music_panel(void) {
    VeditMusic m = V.list->music;
    const VeditAsset *a = &V.list->assets[m.asset];
    float half = (inner() - 8) / 2;
    double v, len = (double)vedit_length(V.list) / 1e6;
    bool set = false;
    char name[256];
    bare_text("Music", .font = app.font, .size = 14, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
    u8_from_w(name, sizeof name, path_leaf(a->path), -1);
    bare_text(name, .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow, .nowrap = true, .ellipsis = true);
    section("Volume");
    if (num(F_MGAIN, "Gain (dB)", half, m.gain_db, -30, 30, &v)) { m.gain_db = v; set = true; }
    if (ve_can(VEDIT_NO_DUCK) && ve_chip(BARE_ID("ve_duck"), "Quieter under speech", m.duck != 0, true, 0, 0, NULL)) { m.duck = !m.duck; set = true; }
    section("Fades");
    bare_row(.gap = 8) {
        if (num(F_MIN, "Fade in", half, m.fade_in_s, 0, 30, &v)) { m.fade_in_s = v; set = true; }
        if (num(F_MOUT, "Fade out", half, m.fade_out_s, 0, 30, &v)) { m.fade_out_s = v; set = true; }
    }
    section("Time");
    bare_row(.gap = 8) {
        if (num(F_MAT, "Starts at (s)", half, round((double)m.at_us / 1e4) / 100, 0, len - 0.1 > 0 ? len - 0.1 : 0, &v)) { m.at_us = (int64_t)(v * 1e6); set = true; }
        double most = (double)a->duration_us / 1e6 - 0.1;
        if (num(F_MSKIP, "Skip of the song (s)", half, round((double)m.in_us / 1e4) / 100, 0, most > 0 ? most : 0, &v)) { m.in_us = (int64_t)(v * 1e6); set = true; }
    }
    if (ve_chip(BARE_ID("ve_loop"), "Repeat to the end", m.loop != 0, true, 0, 0, NULL)) { m.loop = !m.loop; set = true; }
    if (set) { vedit_set_music(V.list, &m); ve_after_change(); }
    if (ui_button(BARE_ID("ve_music_other"), IC_MUSIC, "Other music\xE2\x80\xA6", true, false).clicked) vp_ask_music();
    if (ui_button(BARE_ID("ve_music_remove"), IC_DELETE, "Remove the music", true, false).clicked) ui_cmd(UC_EDIT_DELETE, active_tab());
}

void ve_panel(void) {
    F.now = -1;
    bare_column(.id = BARE_ID("vedit_panel"), .width = PANEL_W, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .padding = PAD, .gap = 10,
                .radius = L.liquid ? 10.0f : 2.0f, .color = L.card, .border = 1, .border_color = L.hairline,
                .a11y = { .role = BARE_ROLE_GROUP, .label = "Filters" }) {
        ui_edge_panel(UI_EDGE_VEDIT, bare_this().rect, 8);
        if (ve_over()) over_panel();
        else if (V.pick == PICK_MUSIC && V.list->music.on) music_panel();
        else if (V.list->nclips > 0) clip_panel();
        else ve_small_text("The timeline has no clip.", L.muted);
    }
    if (F.now != F.had) {   /* the user left the field */
        if (F.had >= 0) {
            if (F.bad) {
                char a[24], b[24];
                ve_fmt_num(a, sizeof a, F.lo);
                ve_fmt_num(b, sizeof b, F.hi);
                app_toast("Enter a value from %s to %s.", a, b);
            }
            bool back = F.bad && F.grouped && V.list->group_pushed;   /* "99": the 9 was a good value, but nobody wants it */
            ve_panel_done();
            if (back) { vedit_undo(V.list); ve_after_change(); }
        }
        F.bad = false;
        F.had = F.now;
    }
}
