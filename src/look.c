/* look.c: the three appearances and the small widgets they share.
 *
 * Liquid: the window is a pane of glass. The live desktop is drawn behind
 * everything (bare_window_backdrop) and every surface is glass that bends and
 * frosts it, with only a breath of tint: the colour comes from what's behind.
 * Filenames sit on the most frosted surface so they stay crisp over any
 * wallpaper, with a soft shadow under the text.
 *
 * Normal: Windows 11 Explorer's layout. System accent, Inter, flat surfaces,
 * square-ish hover tiles, the usual selection blue.
 *
 * Motion is one system (PRODUCT_SPEC: feedback 90-140 ms, panels 160-240 ms):
 *   fast        feedback: hover, press, focus, colours        ease-out 120 ms
 *   ui          controls that change shape, menus, sheets     spring, settles in ~180 ms
 *   panel_anim  panes and panels that open, close or resize   spring, settles in ~220 ms
 *   slide       indicators that travel (tab, selection rail)  spring, settles in ~200 ms, a little bounce
 * Every animation starts from where the element is now, so a reversed input retargets without a jump, and
 * rows are keyed by file ID, so a row never inherits another file's animation. Reduced motion (Windows'
 * Animation effects, or Settings > Appearance > Motion) makes them all instant. Liquid's opaque glass keeps
 * the shapes and drops the desktop behind them. */
#include "app.h"
#include "db.h"
#include "plat/plat_font.h"
#include "ui_theme.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- text fallback ----------------------------------------------------------------------------------------- */

/* What Bare's built-in Inter covers (its subset: Latin-1 and common punctuation and symbols). */
static bool inter_has(uint32_t c) {
    return c < 0x100 || c == 0x131 || c == 0x152 || c == 0x153 || c == 0x2BB || c == 0x2BC || c == 0x2C6 ||
           c == 0x2DA || c == 0x2DC || (c >= 0x2000 && c <= 0x206F) || c == 0x2074 || c == 0x20AC || c == 0x2122 ||
           (c >= 0x2190 && c <= 0x2193) || c == 0x2212 || c == 0x2215 || c == 0x2713 || c == 0x2715 || c == 0xFEFF;
}

static bool is_hangul(uint32_t c) { return (c >= 0x1100 && c <= 0x11FF) || (c >= 0x3130 && c <= 0x318F) || (c >= 0xAC00 && c <= 0xD7AF); }
static bool is_cjk(uint32_t c) {
    return (c >= 0x2E80 && c <= 0x2FFF) || (c >= 0x3000 && c <= 0x312F) || (c >= 0x3190 && c <= 0x9FFF) ||
           (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF) || (c >= 0x20000 && c <= 0x3FFFF);
}

/* Fallback fonts load the first time a string needs them; a missing one counts as tried (-1). */
static BareFont fallback(BareFont *slot, const wchar_t *r, const wchar_t *s, const wchar_t *b) {
    if (*slot == 0) {
        BareFont f = app_load_system_font(r, s, b);
        *slot = f ? f : (BareFont)-1;
    }
    return *slot == (BareFont)-1 ? 0 : *slot;
}

/* The font that the system prefers for a character (Linux). A font can draw the whole block of the character, so one
 * font is kept for each block of 256 characters. */
static BareFont system_fallback(uint32_t c) {
    static struct { uint32_t block; BareFont font; } cache[32];
    static struct { wchar_t path[PLAT_PATH_MAX]; BareFont font; } loaded[12];
    static int n, nl;
    for (int i = 0; i < n; i++) if (cache[i].block == c >> 8) return cache[i].font;
    if (n == (int)countof(cache)) return 0;
    wchar_t path[PLAT_PATH_MAX];
    BareFont f = 0;
    if (plat_font_for_char(c, false, path, PLAT_PATH_MAX)) {
        int k = 0;
        while (k < nl && wcscmp(loaded[k].path, path)) k++;
        if (k < nl) f = loaded[k].font;
        else if (nl < (int)countof(loaded)) {
            char u8[PLAT_PATH_MAX * 3];
            u8_from_w(u8, sizeof u8, path, -1);
            f = bare_font_load(u8);
            wchar_t bold[PLAT_PATH_MAX];
            if (f && plat_font_for_char(c, true, bold, PLAT_PATH_MAX) && wcscmp(bold, path)) {
                u8_from_w(u8, sizeof u8, bold, -1);
                BareFont b = bare_font_load(u8);
                if (b) bare_font_add_face(f, b, BARE_BOLD, false);
            }
            wcscpy(loaded[nl].path, path);
            loaded[nl++].font = f;
        }
    }
    cache[n].block = c >> 8;
    return cache[n++].font = f;
}

BareFont ui_text_font(BareFont font, const char *text) {
    if (font != app.font && font != app.display) return font;   /* icons, mono, or a font chosen on purpose */
    if (!text) return font;
    bool other = false, cjk = false, hangul = false;
    uint32_t miss = 0;      /* the first character of the most special script */
    for (const unsigned char *p = (const unsigned char *)text; *p;) {
        uint32_t c = *p;
        int n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        if (n > 1) {
            c &= 0x3F >> (n - 1);
            int i = 1;
            for (; i < n && (p[i] & 0xC0) == 0x80; i++) c = (c << 6) | (p[i] & 0x3F);
            if (i < n || *p < 0xC2) { c = 0xFFFD; n = i; }   /* not UTF-8 */
        }
        for (int i = 0; i < n && *p; i++) p++;
        if (inter_has(c)) continue;
        if (!miss || (!cjk && !hangul && (is_cjk(c) || is_hangul(c)))) miss = c;
        if (is_hangul(c)) hangul = true;
        else if (is_cjk(c)) cjk = true;
        else other = true;
    }
    BareFont f = miss ? system_fallback(miss) : 0;
    if (f) return f;
    if (hangul) f = fallback(&app.hangul, L"malgun.ttf", NULL, L"malgunbd.ttf");
    else if (cjk) f = fallback(&app.cjk, L"msyh.ttc", NULL, L"msyhbd.ttc");
    else if (other) f = fallback(&app.wide, L"segoeui.ttf", L"seguisb.ttf", L"segoeuib.ttf");
    return f ? f : font;
}

Look L;

static BareColor rgba(int r, int g, int b, int a) { return BARE_RGBA(r, g, b, a); }
static BareColor with_alpha(BareColor c, int a) { c.a = (uint8_t)a; return c; }
static BareColor mix(BareColor a, BareColor b, float t) {
    return BARE_RGBA(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t);
}

/* WCAG relative luminance and contrast ratio, for the high-contrast selection. */
static double channel(int v) { double c = v / 255.0; return c <= 0.03928 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
static double luminance(BareColor c) { return 0.2126 * channel(c.r) + 0.7152 * channel(c.g) + 0.0722 * channel(c.b); }
static double contrast(BareColor a, BareColor b) {
    double x = luminance(a) + 0.05, y = luminance(b) + 0.05;
    return x > y ? x / y : y / x;
}

/* A command can arrive inside the address field. Finish that frame with
 * one layout so that Bare gets each navigation control exactly once. */
static bool pending;
static Appearance requested;
static Theme custom, requested_theme;      /* the theme of the user over the appearance (ui_theme.c) */
static bool has_custom, requested_has;

const Theme *look_theme(void) { return has_custom ? &custom : NULL; }

/* The values of a part, from the most special one: the theme, Nexus when it is the base, then the base itself. */
static int part_of(Appearance style, const Theme *theme, ThemePartId id) {
    if (app.high_contrast) return 0;
    if (theme && theme->part[id] >= 0) return theme->part[id];
    const Theme *nexus = style == APPEAR_NEXUS ? ui_theme_builtin("nexus") : NULL;
    if (nexus && nexus->part[id] >= 0) return nexus->part[id];
    return 0;
}

int look_part(ThemePartId id) { return part_of(app.appear, look_theme(), id); }

void look_choose(Appearance style) {
    requested = style;
    requested_has = false;      /* a built-in appearance has no theme over it */
    pending = true;
    app_wake();
}

void look_set_theme(const Theme *theme) {
    requested_has = theme != NULL;
    if (theme) requested_theme = *theme;
    requested = theme ? (Appearance)theme->base : app.appear;
    pending = true;
    app_wake();
}

void look_apply_pending(void) {
    if (!pending) return;
    pending = false;
    if (requested == app.appear && !requested_has && !has_custom) return;
    bool was = look_part(TP_TILES) == 1, inspect_was = look_part(TP_PREVIEW) == 1;
    has_custom = requested_has;
    if (has_custom) custom = requested_theme;
    app.appear = requested;
    bool nexus = look_part(TP_TILES) == 1, inspect = look_part(TP_PREVIEW) == 1;
    if (inspect != inspect_was && !app.details)
        app.preview = inspect ? db_get_bool("nexus_inspect", true) : db_get_bool("preview_pane", false);
    if (was != nexus) {
        /* The theme default never overwrites a saved folder view. */
        for (int i = 0; i <= app.tab_count; i++) {
            Tab *t = i == app.tab_count ? app.pane2 : app.tabs[i];
            if (t && t->kind == LOC_DIR && t->view_from == VIEW_FROM_NONE) {
                t->mode = nexus ? VIEW_TILES : VIEW_DETAILS;
                t->reveal = true;
            }
        }
    }
    look_update();
}

static BareColor of(ThemeColour c) { return BARE_RGBA(c.r, c.g, c.b, c.a); }

/* The colours and the sizes of a theme over a finished look. A theme that changes the accent also gets the colours that
 * come from the accent, when it does not name them. */
static void apply_theme(Look *l, const Theme *t) {
    const ThemeColour *c;
    if ((c = theme_colour(t, TC_ACCENT, l->dark)) != NULL) {
        l->accent = l->rail = of(*c);
        l->accent_soft = with_alpha(l->accent, 44);
        l->sel = with_alpha(l->accent, l->dark ? 52 : 44);
        l->sel_hover = with_alpha(l->accent, l->dark ? 68 : 60);
        l->sel_border = with_alpha(l->accent, 90);
        l->on_accent = luminance(l->accent) > 0.32 ? BARE_BLACK : BARE_WHITE;
    }
    struct { ThemeColourId id; BareColor *to; } map[] = {
        { TC_TEXT, &l->text }, { TC_MUTED, &l->muted }, { TC_FAINT, &l->faint }, { TC_ON_ACCENT, &l->on_accent },
        { TC_WINDOW, &l->window }, { TC_CHROME, &l->chrome }, { TC_BAR, &l->bar }, { TC_PANEL, &l->panel },
        { TC_SIDE, &l->side }, { TC_FIELD, &l->field }, { TC_FIELD_BORDER, &l->field_border },
        { TC_HAIRLINE, &l->hairline }, { TC_HOVER, &l->hover }, { TC_PRESS, &l->press }, { TC_SEL, &l->sel },
        { TC_SEL_HOVER, &l->sel_hover }, { TC_SEL_BORDER, &l->sel_border }, { TC_CARD, &l->card },
        { TC_CARD_HOVER, &l->card_hover }, { TC_CARD_BORDER, &l->card_border }, { TC_ACCENT_SOFT, &l->accent_soft },
        { TC_RAIL, &l->rail }, { TC_TRACK, &l->track }, { TC_DANGER, &l->danger }, { TC_WARN, &l->warn },
        { TC_GOOD, &l->good }, { TC_GLASS, &l->glass_panel.tint }, { TC_MENU, &l->glass_menu.tint },
        { TC_SEARCH_GLOW, &l->search_glow }, { TC_SEL_GLOW, &l->sel_glow }, { TC_DESKTOP, &l->hue[0] },
        { TC_DOWNLOADS, &l->hue[1] }, { TC_DOCUMENTS, &l->hue[2] }, { TC_PICTURES, &l->hue[3] },
        { TC_MUSIC, &l->hue[4] }, { TC_VIDEOS, &l->hue[5] },
    };
    for (int i = 0; i < (int)countof(map); i++) if ((c = theme_colour(t, map[i].id, l->dark)) != NULL) *map[i].to = of(*c);
    struct { ThemeNumberId id; float *to; } sizes[] = {
        { TN_RADIUS, &l->radius }, { TN_R_CARD, &l->r_card }, { TN_R_CONTROL, &l->r_control }, { TN_R_CHIP, &l->r_chip },
        { TN_ROW, &l->row_h }, { TN_SIDE_ROW, &l->side_row_h }, { TN_FONT, &l->font }, { TN_CAPTION, &l->caption },
        { TN_TITLE, &l->title },
    };
    for (int i = 0; i < (int)countof(sizes); i++) if (t->has_num[sizes[i].id]) *sizes[i].to = t->num[sizes[i].id];
    if (l->liquid && l->radius < 1 && t->has_num[TN_RADIUS]) l->radius = 1;   /* Bare reads 0 as "not set" */
    if (t->has_num[TN_SHADOW]) l->float_shadow.color.a = (uint8_t)fminf(255, l->float_shadow.color.a * t->num[TN_SHADOW]);
    if (!app.opaque_glass) {
        BareGlass *all[] = { &l->glass_panel, &l->glass_window, &l->glass_bar, &l->glass_menu };
        for (int i = 0; i < 4; i++) {
            if (t->has_num[TN_BLUR]) all[i]->blur = t->num[TN_BLUR] > 0 ? t->num[TN_BLUR] : BARE_ZERO;
            if (t->has_num[TN_REFRACTION]) all[i]->refraction = t->num[TN_REFRACTION] > 0 ? t->num[TN_REFRACTION] : BARE_ZERO;
            if (t->has_num[TN_DISPERSION]) all[i]->dispersion = t->num[TN_DISPERSION] > 0 ? t->num[TN_DISPERSION] : BARE_ZERO;
            if (t->has_num[TN_SHINE]) all[i]->shine = t->num[TN_SHINE];
        }
    }
    if (t->has_gradient) for (int i = 0; i < 4; i++) l->gradient[i] = of(t->gradient[i]);
}

/* The fonts of the theme. A font stays in memory after its first use. */
static BareFont theme_font(const char *file) {
    static struct { char file[64]; BareFont font; } cache[8];
    static int n;
    if (!file[0]) return 0;
    for (int i = 0; i < n; i++) if (!strcmp(cache[i].file, file)) return cache[i].font;
    if (n == (int)countof(cache)) return 0;
    wchar_t w[64];
    w_from_u8(w, 64, file, -1);
    snprintf(cache[n].file, sizeof cache[n].file, "%s", file);
    return cache[n++].font = app_load_system_font(w, NULL, NULL);
}

void look_update(void) {
    static BareFont inter, inter_display;
    static bool know_fonts;
    if (!know_fonts && app.icons) { know_fonts = true; inter = app.font; inter_display = app.display; }
    if (know_fonts) {
        const Theme *t = app.high_contrast ? NULL : look_theme();
        BareFont f = t ? theme_font(t->text_font) : 0, d = t ? theme_font(t->display_font) : 0;
        app.font = f ? f : inter;
        app.display = d ? d : inter_display;
    }
    L = look_build(app.appear, look_theme());
    bare_background(L.window);
    {   /* Text fields take the theme's body text: Conqueror's font and size, not Bare's 16 px default, so a field's
         * text matches the labels around it. The selection in a field is the accent. */
        BareTheme th = *bare_theme_dark();
        th.body = (BareTextStyle){ .font = app.font, .size = L.font, .color = L.text };
        th.selection = with_alpha(L.accent, L.dark ? 110 : 80);
        bare_set_theme(&th);
    }
    look_focus_ring(false);
}

Look look_build(Appearance style, const Theme *theme) {
    Look l;
    memset(&l, 0, sizeof l);
    if (app.high_contrast) theme = NULL;
    const Theme *nexus = style == APPEAR_NEXUS && !app.high_contrast ? ui_theme_builtin("nexus") : NULL;
    for (int i = 0; i < TP_COUNT; i++) l.part[i] = part_of(style, theme, (ThemePartId)i);
    l.liquid = style != APPEAR_NORMAL && !app.high_contrast;
    ThemeMode mode = theme && theme->mode != THEME_MODE_ANY ? theme->mode : nexus ? nexus->mode : THEME_MODE_ANY;
    l.dark = mode == THEME_MODE_ANY ? app.dark : mode == THEME_MODE_DARK;
    BareColor accent = shell_accent();

    if (l.liquid) {
        bool d = l.dark;
        /* Text: white on dark glass, ink on light; a soft shadow carries it over busy wallpapers. */
        l.text = d ? rgba(255, 255, 255, 250) : rgba(14, 16, 24, 245);
        l.muted = d ? rgba(255, 255, 255, 178) : rgba(14, 16, 24, 165);
        l.faint = d ? rgba(255, 255, 255, 110) : rgba(14, 16, 24, 105);
        l.accent = d ? mix(accent, BARE_WHITE, 0.22f) : accent;
        l.on_accent = BARE_WHITE;
        l.window = d ? rgba(16, 18, 28, 255) : rgba(222, 228, 240, 255);
        l.panel = d ? rgba(8, 10, 18, app.clear_glass ? 34 : 70) : rgba(255, 255, 255, app.clear_glass ? 48 : 96);
        l.field = d ? rgba(255, 255, 255, 20) : rgba(255, 255, 255, 120);
        l.field_border = d ? rgba(255, 255, 255, 34) : rgba(255, 255, 255, 200);
        l.hairline = d ? rgba(255, 255, 255, 38) : rgba(255, 255, 255, 190);
        l.hover = d ? rgba(255, 255, 255, 24) : rgba(0, 0, 0, 16);
        l.press = d ? rgba(255, 255, 255, 14) : rgba(0, 0, 0, 24);
        l.sel = with_alpha(l.accent, d ? 92 : 70);
        l.sel_hover = with_alpha(l.accent, d ? 118 : 92);
        l.sel_border = with_alpha(mix(l.accent, BARE_WHITE, 0.35f), d ? 150 : 170);
        l.danger = rgba(255, 105, 97, 255);
        l.text_shadow = d ? (BareShadow){ 0, 1, 3, 0, rgba(0, 0, 0, 120) } : (BareShadow){ 0, 1, 2, 0, rgba(255, 255, 255, 120) };
        l.float_shadow = (BareShadow){ 0, 18, 44, -6, rgba(0, 0, 0, d ? 110 : 55) };
        float frost = app.clear_glass ? 6.0f : 22.0f;
        /* Dark glass stays dark enough for white text over anything behind it, a white page included:
         * the window sheet and the panel tint compound to ~6:1 over pure white (frosted). */
        l.glass_panel = (BareGlass){ .refraction = 0.75f, .depth = 28, .blur = frost, .dispersion = 0.55f,
                                     .shine = 1.15f, .light = 20,
                                     .tint = d ? rgba(20, 22, 34, app.clear_glass ? 60 : 120) : rgba(255, 255, 255, app.clear_glass ? 60 : 105) };
        /* The window itself is one sheet of glass: the desktop stays recognisable through it, softened
         * enough that its text doesn't compete with ours in the gaps between panels. */
        l.glass_window = (BareGlass){ .refraction = 0.5f, .depth = 16, .blur = app.clear_glass ? 6.0f : 14.0f,
                                      .dispersion = 0.4f, .shine = 0.9f, .light = 20,
                                      .tint = d ? rgba(12, 14, 22, app.clear_glass ? 70 : 110) : rgba(240, 242, 248, app.clear_glass ? 90 : 150) };
        l.glass_bar = (BareGlass){ .refraction = 1.0f, .depth = 22, .blur = app.clear_glass ? 3.0f : 12.0f,
                                   .dispersion = 0.8f, .shine = 1.35f, .light = 20,
                                   .tint = d ? rgba(30, 32, 48, 22) : rgba(255, 255, 255, 90) };
        l.glass_knob = (BareGlass){ .refraction = 1.0f, .depth = 12, .blur = 1.5f, .dispersion = 1.0f, .shine = 1.7f,
                                    .tint = d ? rgba(255, 255, 255, 26) : rgba(255, 255, 255, 90) };
        l.glass_menu = (BareGlass){ .refraction = 0.7f, .depth = 20, .blur = 28, .dispersion = 0.5f, .shine = 1.2f,
                                    .tint = d ? rgba(22, 24, 38, 120) : rgba(250, 250, 255, 150) };
        if (app.opaque_glass) {   /* solid surfaces: the same shapes and edges, nothing shows through */
            BareGlass *all[] = { &l.glass_panel, &l.glass_window, &l.glass_bar, &l.glass_menu };
            BareColor solid[] = { d ? rgba(30, 33, 46, 255) : rgba(246, 247, 251, 255),
                                  d ? rgba(18, 20, 30, 255) : rgba(226, 230, 240, 255),
                                  d ? rgba(40, 43, 58, 255) : rgba(255, 255, 255, 255),
                                  d ? rgba(36, 39, 54, 255) : rgba(252, 252, 255, 255) };
            for (int i = 0; i < 4; i++) {
                all[i]->tint = solid[i];
                all[i]->refraction = all[i]->dispersion = all[i]->blur = BARE_ZERO;
            }
            l.panel = BARE_CLEAR;
            l.text_shadow = (BareShadow){ 0 };
        }
        l.card = d ? rgba(255, 255, 255, 10) : rgba(255, 255, 255, 120);
        l.card_hover = d ? rgba(255, 255, 255, 18) : rgba(255, 255, 255, 175);
        l.card_border = d ? rgba(255, 255, 255, 22) : rgba(255, 255, 255, 200);
        l.accent_soft = with_alpha(l.accent, d ? 40 : 46);
        l.rail = d ? mix(l.accent, BARE_WHITE, 0.15f) : l.accent;
        l.track = d ? rgba(255, 255, 255, 22) : rgba(0, 0, 0, 22);
        /* selection: a quiet accent tint, its edge marked by the rail (see ui_files.c) */
        l.sel = with_alpha(l.accent, d ? 44 : 50);
        l.sel_hover = with_alpha(l.accent, d ? 60 : 66);
        l.sel_border = with_alpha(l.accent, d ? 70 : 90);
        l.radius = 20;
        l.r_card = 14;
        l.r_control = 10;
        l.r_chip = 6;
        l.row_h = 38;
        l.side_row_h = 36;
        l.font = 13.5f;
        l.caption = 12;
        l.title = 22;
    } else {
        bool d = l.dark && !app.high_contrast;
        if (app.high_contrast) {
            /* High contrast: the colours of the system's contrast theme, flat and opaque. */
            const BareContrast *c = shell_contrast();
            l.dark = luminance(c->window) < 0.5;
            l.text = c->text; l.muted = c->text; l.faint = c->gray;
            l.window = l.chrome = l.bar = l.panel = l.side = l.field = c->window;
            l.field_border = l.hairline = c->text;
            l.hover = with_alpha(c->highlight, 70); l.press = with_alpha(c->highlight, 110);
            l.accent = c->hot; l.on_accent = c->window;
            /* The rows draw L.text on L.sel: an opaque mix toward the highlight that keeps 7:1 for the text. */
            float t = 0.5f;
            while (t > 0.05f && contrast(c->text, mix(c->window, c->highlight, t)) < 7.0) t -= 0.05f;
            l.sel = l.sel_hover = mix(c->window, c->highlight, t);
            l.sel_border = c->highlight;
        } else {
            l.text = d ? rgba(255, 255, 255, 255) : rgba(0, 0, 0, 230);
            l.muted = d ? rgba(255, 255, 255, 200) : rgba(0, 0, 0, 160);
            l.faint = d ? rgba(255, 255, 255, 120) : rgba(0, 0, 0, 110);
            l.accent = d ? mix(accent, BARE_WHITE, 0.3f) : accent;
            l.on_accent = d ? BARE_BLACK : BARE_WHITE;
            l.window = d ? rgba(32, 32, 32, 255) : rgba(243, 243, 243, 255);
            l.chrome = d ? rgba(32, 32, 32, 255) : rgba(238, 238, 238, 255);
            l.bar = d ? rgba(44, 44, 44, 255) : rgba(249, 249, 249, 255);
            l.panel = d ? rgba(25, 25, 25, 255) : rgba(255, 255, 255, 255);
            l.side = d ? rgba(25, 25, 25, 255) : rgba(255, 255, 255, 255);
            l.field = d ? rgba(55, 55, 55, 255) : rgba(255, 255, 255, 255);
            l.field_border = d ? rgba(70, 70, 70, 255) : rgba(222, 222, 222, 255);
            l.hairline = d ? rgba(255, 255, 255, 22) : rgba(0, 0, 0, 22);
            l.hover = d ? rgba(255, 255, 255, 15) : rgba(0, 0, 0, 10);
            l.press = d ? rgba(255, 255, 255, 10) : rgba(0, 0, 0, 16);
            /* Explorer's selection: a translucent accent with a lighter border on hover */
            l.sel = d ? rgba(119, 119, 119, 70) : with_alpha(mix(accent, BARE_WHITE, 0.78f), 255);
            l.sel_hover = d ? rgba(140, 140, 140, 85) : with_alpha(mix(accent, BARE_WHITE, 0.7f), 255);
            l.sel_border = BARE_CLEAR;
        }
        l.danger = rgba(196, 43, 28, 255);
        l.float_shadow = (BareShadow){ 0, 8, 24, 0, rgba(0, 0, 0, d ? 120 : 50) };
        l.card = l.bar;
        l.card_hover = l.hover;
        l.card_border = l.hairline;
        l.accent_soft = with_alpha(l.accent, 40);
        l.rail = l.accent;
        l.track = l.field_border;
        l.radius = 0;
        l.r_card = 6;
        l.r_control = 4;
        l.r_chip = 3;
        l.row_h = 30;
        l.side_row_h = 32;
        l.font = 12;
        l.caption = 12;
        l.title = 20;
    }
    if (l.liquid && app.opaque_glass && !l.dark) {
        /* Light glass draws its edges and fields in white, which shows only against the desktop behind it.
         * On a solid white surface they need ink instead. */
        l.hairline = rgba(0, 0, 0, 26);
        l.field = rgba(0, 0, 0, 8);
        l.field_border = rgba(0, 0, 0, 44);
        l.card = rgba(0, 0, 0, 4);
        l.card_hover = rgba(0, 0, 0, 10);
        l.card_border = rgba(0, 0, 0, 22);
    }
    {   /* the few colours besides the accent; brighter on dark, deeper on light */
        bool d = l.dark;
        l.warn = d ? rgba(255, 196, 64, 255) : rgba(196, 128, 0, 255);
        l.good = d ? rgba(80, 220, 120, 255) : rgba(20, 150, 70, 255);
        static const int h[6][3] = { { 64, 156, 255 }, { 38, 198, 170 }, { 140, 150, 255 },
                                     { 56, 190, 255 }, { 255, 112, 98 }, { 176, 110, 255 } };
        for (int i = 0; i < 6; i++)
            l.hue[i] = d ? rgba(h[i][0], h[i][1], h[i][2], 255)
                         : rgba(h[i][0] * 3 / 4, h[i][1] * 3 / 4, h[i][2] * 3 / 4, 255);
        if (app.high_contrast) {
            l.warn = l.good = l.danger = l.rail = l.accent;
            for (int i = 0; i < 6; i++) l.hue[i] = l.text;
            l.float_shadow = (BareShadow){ 0 };
            l.accent_soft = with_alpha(shell_contrast()->highlight, 70);
            /* Not the text colour: the knob of an off switch is the text colour, and must show on the track. */
            l.track = mix(shell_contrast()->window, l.text, 0.25f);
        }
    }
    if (l.liquid && l.part[TP_BACKDROP] != 0) {   /* the desktop is not behind the panels: they are flat */
        l.glass_panel = l.glass_bar = l.glass_knob = (BareGlass){ 0 };
        l.text_shadow = (BareShadow){ 0 };
        l.float_shadow = (BareShadow){ 0, 7, 24, 0, rgba(0, 0, 0, l.dark ? 88 : 40) };
        l.panel = l.dark ? rgba(20, 23, 32, 240) : rgba(255, 255, 255, 240);
        l.side = l.panel;
    } else if (l.liquid) l.side = l.panel;
    if (nexus) apply_theme(&l, nexus);
    if (theme) apply_theme(&l, theme);
    bool calm = app.reduced_motion;
    float slow = theme && theme->has_num[TN_SPEED] ? 1 / theme->num[TN_SPEED] : 1;
    l.fast = calm ? BARE_INSTANT : BARE_EASE(0.12f * slow, BARE_EASE_OUT);
    l.ui = calm ? BARE_INSTANT : BARE_SPRING(0.18f * slow, 0.86f);
    l.panel_anim = calm ? BARE_INSTANT : BARE_SPRING(0.22f * slow, 0.9f);
    l.slide = calm ? BARE_INSTANT : BARE_SPRING(0.2f * slow, 0.78f);
    return l;
}


/* The focus ring: always in high contrast, else for the keyboard only. field: the focused element is a text field
 * whose box already shows focus with an accent border, so a second ring inside it is left out (not in high
 * contrast). Cheap: the UI calls it each frame. */
void look_focus_ring(bool field) {
    if (app.high_contrast) bare_set_focus_ring((BareFocusRing){ L.text, 2, 1, true });
    else bare_set_focus_ring((BareFocusRing){ L.accent, field ? 0.0f : 2.0f, 1, false });
}

/* A fraction for .pivot. Bare reads 0 as "the centre", so the left or top edge is BARE_ZERO. */
float ui_pivot(float at, float from, float size) {
    float f = size > 0 ? (at - from) / size : 0.5f;
    if (f <= 0) return BARE_ZERO;
    return f > 1 ? 1.0f : f;
}

void ui_section(const char *index, const char *label) {
    if (!L.liquid) {
        bare_text(label, .font = app.font, .size = 13, .weight = BARE_SEMIBOLD, .color = L.muted, .nowrap = true);
        return;
    }
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
        if (index) bare_text(index, .font = app.display, .size = 11, .color = L.accent, .nowrap = true,
                             .letter_spacing = 0.8f, .shadow = L.text_shadow);
        bare_text(label, .font = app.display, .size = 11, .color = L.muted, .nowrap = true, .transform = BARE_UPPERCASE,
                  .letter_spacing = 1.8f, .shadow = L.text_shadow);
        bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    }
}

/* ---- widgets ------------------------------------------------------------------------ */

static int utf8(uint32_t cp, char *s) {
    if (cp < 0x80) { s[0] = (char)cp; s[1] = 0; return 1; }
    if (cp < 0x800) { s[0] = (char)(0xC0 | cp >> 6); s[1] = (char)(0x80 | (cp & 63)); s[2] = 0; return 2; }
    s[0] = (char)(0xE0 | cp >> 12);
    s[1] = (char)(0x80 | ((cp >> 6) & 63));
    s[2] = (char)(0x80 | (cp & 63));
    s[3] = 0;
    return 3;
}

BareColor ui_fill_color(float used) {
    return used > 0.9f ? L.danger : used > 0.85f ? L.warn : L.accent;
}

BareColor ui_place_hue(uint32_t glyph) {
    switch (glyph) {
    case IC_DESKTOP: return L.hue[0];
    case IC_DOWNLOAD: return L.hue[1];
    case IC_DOCUMENTS: return L.hue[2];
    case IC_PICTURES: return L.hue[3];
    case IC_MUSIC: return L.hue[4];
    case IC_VIDEO: return L.hue[5];
    default: return L.accent;
    }
}

BareTextStyle ui_text(float size, BareColor color) {
    return (BareTextStyle){ .font = app.font, .size = size, .color = color, .shadow = L.text_shadow, .nowrap = true };
}

BareState ui_icon(uint32_t cp, float size, BareColor color) {
    char s[5];
    for (int i = 0; has_custom && !app.high_contrast && i < custom.icons; i++)
        if (custom.icon[i].from == cp) { cp = custom.icon[i].to; break; }
    utf8(cp, s);
    return bare_text(s, .font = app.icons, .size = size, .color = color, .line_height = 1.0f, .nowrap = true,
                     .shadow = L.liquid ? L.text_shadow : (BareShadow){ 0 });
}

BareState ui_icon_button(BareId id, uint32_t cp, bool enabled, const char *tip) {
    return ui_icon_button_help(id, cp, enabled, tip, NULL);
}

BareState ui_icon_button_help(BareId id, uint32_t cp, bool enabled, const char *tip, const char *help) {
    float s = L.liquid ? 34.0f : 32.0f;
    BareState st = { 0 };
    bare_stack(.id = id, .width = s, .height = s, .radius = L.liquid ? s / 2 : 4, .align = BARE_CENTER,
               .a11y = { .role = BARE_ROLE_BUTTON, .label = tip, .disabled = !enabled, .help = help },
               .cursor = enabled ? BARE_CURSOR_DEFAULT : BARE_CURSOR_NOT_ALLOWED, .focusable = enabled,
               .hover = { .color = enabled ? L.hover : BARE_CLEAR },
               .press = { .color = enabled ? L.press : BARE_CLEAR, .scale = enabled && L.liquid ? 0.9f : 0 },
               .focus = { .border_color = L.accent }, .border = 1, .border_color = BARE_CLEAR,
               .animate = L.fast) {
        st = bare_this();
        ui_icon(cp, L.liquid ? 15.0f : 14.0f, enabled ? L.text : L.faint);
    }
    if (!enabled) st.clicked = false;
    if (enabled && st.focused && bare_key_pressed(BARE_KEY_ENTER)) st.clicked = true;
    return st;
}

BareState ui_button(BareId id, uint32_t cp, const char *label, bool enabled, bool primary) {
    return ui_button_named(id, cp, label, label, enabled, primary);
}

BareState ui_button_named(BareId id, uint32_t cp, const char *label, const char *name, bool enabled, bool primary) {
    BareState st = { 0 };
    BareColor fg = !enabled ? L.faint : primary ? L.on_accent : L.text;
    BareColor bg = primary ? (!enabled ? L.field : L.liquid ? with_alpha(L.accent, 200) : L.accent) : BARE_CLEAR;
    bare_row(.id = id, .height = L.liquid ? 34.0f : 32.0f, .pad = { 0, 12, 0, cp ? 10.0f : 12.0f }, .gap = 8,
             .a11y = { .role = BARE_ROLE_BUTTON, .label = name, .disabled = !enabled },
             .align = BARE_CENTER, .radius = L.liquid ? 17.0f : 4.0f, .color = bg,
             .glass = primary && L.liquid ? L.glass_knob : (BareGlass){ 0 },
             .cursor = enabled ? BARE_CURSOR_DEFAULT : BARE_CURSOR_NOT_ALLOWED, .focusable = enabled,
             .hover = { .color = enabled ? (primary ? with_alpha(L.accent, 230) : L.hover) : BARE_CLEAR },
             .press = { .scale = enabled && L.liquid ? 0.95f : 0, .color = enabled && !primary ? L.press : BARE_CLEAR },
             .focus = { .border_color = L.accent }, .border = 1, .border_color = BARE_CLEAR, .animate = L.fast) {
        st = bare_this();
        if (cp) ui_icon(cp, 14, fg);
        bare_text(label, .font = app.font, .size = L.font, .color = fg, .nowrap = true,
                  .shadow = primary ? (BareShadow){ 0 } : L.text_shadow);
    }
    if (!enabled) st.clicked = false;
    if (enabled && st.focused && bare_key_pressed(BARE_KEY_ENTER)) st.clicked = true;
    return st;
}
