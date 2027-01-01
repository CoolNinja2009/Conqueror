/* vis_ascii.c: the ASCII style of the visualiser (docs/plans/m4-audio-visualiser.md, section 2.5).
 *
 * vis_ascii_cells (vis_dsp.c) fills the grid. This file draws it: each row is one bare_paragraph with one span for
 * each run of one colour (row_text of ..\Bare\examples\ascii.c, the owner's own code). Each colour channel has 6
 * levels, so that a row has few spans. Behind the characters, a pass shader (vis_glow.glsl) draws a soft shape of
 * the same levels into a canvas of half the size of the window. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vis_custom.h"
#include "vis_draw.h"
#include "vis_shaders.h"
#include "../plat/plat.h"
#include "../plat/plat_font.h"

#define PI_F 3.14159265f
#define MARGIN 16.0f
#define RING_SAMPLES 256
#define GLOW_MAX 0.35f       /* the glow is 35% of the colour at most */
#define IDLE_DIM 0.45f       /* the idle animation is at 45% brightness */

static float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

/* ---- fonts ----------------------------------------------------------------------------------------------------- */

/* For each character set: 0 not checked, 1 BARE_MONO, 2 Cascadia Mono, -1 no font has the glyphs. */
static int font_choice[4];
static BareFont cascadia;
static bool cascadia_tried;

static BareFont load_cascadia(void) {
    if (cascadia_tried) return cascadia;
    cascadia_tried = true;
    PlatChar path[PLAT_PATH_MAX * 2];
    if (!plat_font_file(L"CascadiaMono.ttf", path, PLAT_PATH_MAX * 2)) return 0;
    char u8[PLAT_PATH_MAX * 6];
    if (plat_utf16_to_utf8(path, -1, u8, (int)sizeof u8) <= 0) return 0;
    cascadia = bare_font_load(u8);
    return cascadia;
}

/* The coverage mask of one code point at 32 pixels. NULL when nothing shows. */
static unsigned char *mask_of(BareFont font, uint32_t cp, int *w, int *h, float *advance) {
    char u8[8];
    int n = vis_utf8(cp, u8), x = 0, y = 0;
    u8[n] = 0;
    *w = *h = 0;
    *advance = 0;
    return bare_text_pixels(u8, font, 32, w, h, &x, &y, advance);
}

/* True when the font has each glyph, with the advance of "M", and not as the glyph of a missing character. */
static bool font_has(BareFont font, const uint32_t *cps, int n) {
    int mw, mh, nw, nh;
    float madv, nadv;
    unsigned char *m = mask_of(font, 'M', &mw, &mh, &madv);
    free(m);
    if (madv <= 0) return false;
    unsigned char *none = mask_of(font, 0x0378, &nw, &nh, &nadv);   /* U+0378 has no character */
    bool ok = true;
    for (int i = 0; i < n && ok; i++) {
        int w, h;
        float adv;
        unsigned char *g = mask_of(font, cps[i], &w, &h, &adv);
        if (!g || fabsf(adv - madv) > 0.5f) ok = false;
        else if (none && w == nw && h == nh && !memcmp(g, none, (size_t)w * (size_t)h)) ok = false;
        free(g);
    }
    free(none);
    return ok;
}

static int choose_font(VisChars chars) {
    if (chars == VIS_CHARS_DENSE || chars == VIS_CHARS_SIMPLE) return 1;
    if (font_choice[chars]) return font_choice[chars];
    static const uint32_t blocks[] = { 0x2588, 0x2593, 0x2592, 0x2591, 0x2581, 0x2582, 0x2583, 0x2584, 0x2585, 0x2586,
                                       0x2587, 0x2580, 0x2594, 0x2500, 0x00B7 };
    static const uint32_t dots[] = { 0x2801, 0x2809, 0x2847, 0x28B8, 0x28FF };
    const uint32_t *cps = chars == VIS_CHARS_BLOCKS ? blocks : dots;
    int n = chars == VIS_CHARS_BLOCKS ? (int)(sizeof blocks / sizeof *blocks) : (int)(sizeof dots / sizeof *dots);
    int pick = -1;
    if (font_has(BARE_MONO, cps, n)) pick = 1;
    else if (load_cascadia() && font_has(cascadia, cps, n)) pick = 2;
    font_choice[chars] = pick;
    return pick;
}

bool vis_ascii_chars_available(VisChars chars) { return choose_font(chars) > 0; }

/* The advance of one cell, for each em pixel of the font. */
static float advance_of(BareFont font) {
    static float adv[3];
    int slot = font == BARE_MONO ? 1 : 2;
    if (adv[slot] > 0) return adv[slot];
    int w, h;
    float a;
    unsigned char *m = mask_of(font, 'M', &w, &h, &a);
    free(m);
    adv[slot] = a > 0 ? a / 32.0f : 0.6f;
    return adv[slot];
}

/* ---- the grid -------------------------------------------------------------------------------------------------- */

typedef struct Grid {
    int cols, rows;
    float size, cw;           /* the font size (one row) and the advance of one cell, in logical pixels */
    float x0, y0;
    BareFont font;
    VisChars chars;
} Grid;

static bool grid_of(const VisOpts *o, BareVec2 s, Grid *g) {
    g->chars = o->ascii_chars;
    int pick = choose_font(g->chars);
    if (pick < 0) { g->chars = VIS_CHARS_DENSE; pick = 1; }
    g->font = pick == 2 ? cascadia : BARE_MONO;
    g->size = o->ascii_density == VIS_DENSITY_FINE ? 8.0f : o->ascii_density == VIS_DENSITY_LARGE ? 15.0f : 11.0f;
    g->cw = g->size * advance_of(g->font);
    g->cols = (int)((s.x - 2 * MARGIN) / g->cw);
    g->rows = (int)((s.y - 2 * MARGIN) / g->size);
    if (g->cols > VIS_MAX_COLS) g->cols = VIS_MAX_COLS;
    if (g->rows > VIS_MAX_ROWS) g->rows = VIS_MAX_ROWS;
    if (g->cols < 2 || g->rows < 2) return false;
    g->x0 = floorf((s.x - (float)g->cols * g->cw) * 0.5f);
    g->y0 = floorf((s.y - (float)g->rows * g->size) * 0.5f);
    return true;
}

int vis_draw_bands(const VisOpts *opt, BareVec2 size) {
    if (opt->style == VIS_STYLE_SWARM) return 64;
    if (opt->style == VIS_STYLE_CUSTOM) return 64;   /* vis_script_bands has the number of a file */
    if (opt->style == VIS_STYLE_PARTICLES && vis_particles_available()) return 64;   /* the ring: 64 for each half */
    if (opt->style == VIS_STYLE_PHONK && vis_phonk_available()) return 64;
    Grid g;
    if (!grid_of(opt, size, &g)) return 32;
    int n = opt->ascii_layout == VIS_LAYOUT_LINEAR ? g.cols : opt->ascii_layout == VIS_LAYOUT_RING ? 96 : g.cols / 2;
    return n < 16 ? 16 : n > VIS_MAX_BANDS ? VIS_MAX_BANDS : n;
}

/* ---- colours --------------------------------------------------------------------------------------------------- */

static void gradient(const float (*stops)[3], int n, float x, float out[3]) {
    x = clamp01(x) * (float)(n - 1) * 0.9999f;
    int i = (int)x;
    float f = x - (float)i;
    for (int k = 0; k < 3; k++) out[k] = stops[i][k] + (stops[i + 1][k] - stops[i][k]) * f;
}

/* The colour of a cell at full shade. pos: 0 to 1, the place on the spectrum. */
static void base_colour(const VisFrame *f, float pos, float out[3]) {
    static const float tints[3][3] = { { 236, 236, 236 }, { 90, 255, 140 }, { 255, 186, 80 } };   /* ascii.c */
    static const float spectrum[4][3] = { { 70, 210, 255 }, { 150, 120, 255 }, { 255, 100, 170 }, { 255, 190, 80 } };
    static const float aurora[3][3] = { { 40, 225, 190 }, { 60, 140, 255 }, { 170, 100, 255 } };
    switch (f->opt->ascii_colour) {
    case VIS_ACOL_WHITE: case VIS_ACOL_GREEN: case VIS_ACOL_AMBER:
        memcpy(out, tints[f->opt->ascii_colour - VIS_ACOL_WHITE], sizeof tints[0]);
        return;
    case VIS_ACOL_AURORA:
        gradient(aurora, 3, pos, out);
        return;
    case VIS_ACOL_COVER:
        if (f->cover && f->cover->found) {
            float c[2][3];
            for (int k = 0; k < 3; k++) c[0][k] = f->cover->primary[k], c[1][k] = f->cover->secondary[k];
            for (int s = 0; s < 2; s++) {   /* bright enough to read on black */
                float m = fmaxf(fmaxf(c[s][0], c[s][1]), fmaxf(c[s][2], 1.0f));
                if (m < 220) for (int k = 0; k < 3; k++) c[s][k] *= 220 / m;
            }
            gradient(c, 2, pos, out);
            return;
        }
        break;   /* no cover, or a grey one: Spectrum */
    default: break;
    }
    gradient(spectrum, 4, pos, out);
}

/* 0..255 to one of six levels: neighbours share a colour, so a row is a few spans (ascii.c). */
static uint8_t level6(float x) {
    int l = (int)(x / 51.0f + 0.5f);
    return (uint8_t)((l > 5 ? 5 : l < 0 ? 0 : l) * 51);
}

static bool same(BareColor a, BareColor b) { return a.r == b.r && a.g == b.g && a.b == b.b; }

/* ---- rows ------------------------------------------------------------------------------------------------------ */

/* One row of characters at (x, y): a paragraph with a span for each run of one colour (row_text of ascii.c). */
static void row_text(const VisCell *cells, const BareColor *colors, int n, float x, float y, const Grid *g) {
    int first = 0, last = n - 1;
    while (first < n && cells[first].ch == ' ') first++;
    while (last >= first && cells[last].ch == ' ') last--;
    if (first > last) return;
    bare_paragraph(.font = g->font, .size = g->size, .line_height = 1, .nowrap = true, .position = BARE_ABSOLUTE,
                   .x = x + (float)first * g->cw, .y = y) {
        for (int c = first; c <= last;) {
            int e = c, len = 0;
            char run[VIS_MAX_COLS * 4 + 1];
            while (e <= last && (same(colors[e], colors[c]) || cells[e].ch == ' ')) len += vis_utf8(cells[e].ch, run + len), e++;
            run[len] = 0;
            bare_span(run, .color = colors[c]);
            c = e;
        }
    }
}

/* ---- the glow -------------------------------------------------------------------------------------------------- */

typedef struct GlowParams {   /* std140: four vec4 */
    float grid[4];            /* x0, y0, x1, y1 of the grid, in canvas pixels */
    float ring[4];            /* the centre (canvas pixels), the base radius and the bar length (rows) */
    float info[4];            /* mode (0 mirror, 1 from the bottom, 2 ring), row height (canvas pixels), strength,
                                 the width of one texel (0 to 1) */
    float size[4];            /* the canvas in pixels */
} GlowParams;

static struct {
    BareShader shader;
    bool shader_failed;
    BareImage canvas, levels;
    int cw, ch;               /* the canvas size */
    int lw;                   /* the width of the levels texture */
    bool repeat;
    unsigned char rgba[RING_SAMPLES * 2 * 4 > VIS_MAX_COLS * 2 * 4 ? RING_SAMPLES * 2 * 4 : VIS_MAX_COLS * 2 * 4];
} G;

static float ring_pos(float angle) {
    float a = fmodf(angle, 2 * PI_F);
    if (a < 0) a += 2 * PI_F;
    return a <= PI_F ? a / PI_F : (2 * PI_F - a) / PI_F;
}

/* Draws the glow behind the grid. False when it cannot (no shader). */
static bool glow(const VisFrame *f, const Grid *g) {
    const VisAudio *a = f->audio;
    if (!a || a->nbands < 1 || G.shader_failed) return false;
    if (!G.shader) {
        G.shader = bare_shader(&vis_glow_shader);
        if (!G.shader) { G.shader_failed = true; return false; }
    }
    int w = (int)(f->size.x * f->scale * 0.5f), h = (int)(f->size.y * f->scale * 0.5f);
    if (w < 1 || h < 1) return false;
    if (w != G.cw || h != G.ch || !G.canvas) {
        if (G.canvas) bare_image_free(G.canvas);
        G.canvas = bare_canvas(.width = w, .height = h);
        G.cw = w, G.ch = h;
        if (!G.canvas) return false;
    }
    bool ring = f->opt->ascii_layout == VIS_LAYOUT_RING;
    int n = ring ? RING_SAMPLES : g->cols;
    float L[RING_SAMPLES > VIS_MAX_COLS ? RING_SAMPLES : VIS_MAX_COLS], P[sizeof L / sizeof L[0]];
    if (ring) {
        for (int i = 0; i < n; i++) {
            float ang = ((float)i + 0.5f) / (float)n * 2 * PI_F;
            L[i] = vis_layout_ring(a->level, a->nbands, ang);
            P[i] = vis_layout_ring(a->peak, a->nbands, ang);
        }
    } else if (f->opt->ascii_layout == VIS_LAYOUT_LINEAR) {
        vis_layout_linear(a->level, a->nbands, L, n);
        vis_layout_linear(a->peak, a->nbands, P, n);
    } else {
        vis_layout_symmetric(a->level, a->nbands, L, n);
        vis_layout_symmetric(a->peak, a->nbands, P, n);
    }
    for (int i = 0; i < n; i++) {
        float pos = ring ? ring_pos(((float)i + 0.5f) / (float)n * 2 * PI_F)
                  : f->opt->ascii_layout == VIS_LAYOUT_SYMMETRIC ? fabsf((float)(2 * i - (n - 1))) / (float)(n - 1)
                                                                 : (float)i / (float)(n - 1);
        float c[3];
        base_colour(f, pos, c);
        unsigned char *top = G.rgba + (size_t)i * 4, *bottom = G.rgba + ((size_t)n + (size_t)i) * 4;
        top[0] = (unsigned char)(clamp01(L[i]) * 255 + 0.5f);
        top[1] = (unsigned char)(clamp01(P[i]) * 255 + 0.5f);
        top[2] = 0;
        top[3] = 255;
        for (int k = 0; k < 3; k++) bottom[k] = (unsigned char)(c[k] < 0 ? 0 : c[k] > 255 ? 255 : c[k]);
        bottom[3] = 255;
    }
    if (n != G.lw || ring != G.repeat || !G.levels) {
        if (G.levels) bare_image_free(G.levels);
        G.levels = bare_texture(.width = n, .height = 2, .rgba8 = G.rgba, .repeat = ring);
        G.lw = n, G.repeat = ring;
        if (!G.levels) return false;
    } else {
        bare_image_update(G.levels, G.rgba);
    }
    float k = (float)w / f->size.x;   /* logical pixels to canvas pixels */
    float lh = g->size * k;
    GlowParams p = { { g->x0 * k, g->y0 * k, (g->x0 + (float)g->cols * g->cw) * k, (g->y0 + (float)g->rows * g->size) * k },
                     { 0, 0, 0, 1 },
                     { ring ? 2.0f : f->opt->ascii_mirror ? 0.0f : 1.0f, lh, GLOW_MAX, 1.0f / (float)n },
                     { (float)w, (float)h, 0, 0 } };
    if (ring) {   /* the geometry of vis_ascii_cells: a cell is 0.6 wide and 1 high */
        float rmax = fmaxf(0.5f * fminf((float)g->cols * 0.6f, (float)g->rows) - 0.5f, 2.0f);
        p.ring[0] = (p.grid[0] + p.grid[2]) * 0.5f;
        p.ring[1] = (p.grid[1] + p.grid[3]) * 0.5f;
        p.ring[2] = 0.42f * rmax;
        p.ring[3] = rmax - p.ring[2];
        p.info[1] = lh;
    }
    bare_pass(.target = G.canvas, .shader = G.shader, .inputs = { G.levels }, BARE_PARAMS(p));
    bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = f->size.x, .height = f->size.y, .image = G.canvas,
             .passthrough = true);
    return true;
}

/* ---- the style ------------------------------------------------------------------------------------------------- */

void vis_ascii_draw(const VisFrame *f) {
    Grid g;
    if (!f || !f->opt || !grid_of(f->opt, f->size, &g)) return;
    if (f->opt->ascii_glow && !f->idle) glow(f, &g);
    static VisCell cells[VIS_MAX_COLS * VIS_MAX_ROWS];
    VisCellsIn in = {
        .level = f->audio ? f->audio->level : NULL, .peak = f->audio ? f->audio->peak : NULL,
        .nbands = f->audio ? f->audio->nbands : 0, .cols = g.cols, .rows = g.rows, .layout = f->opt->ascii_layout,
        .chars = g.chars, .mirror = f->opt->ascii_mirror, .peaks = f->opt->ascii_peaks, .idle = f->idle,
        .time = (float)f->time,
    };
    vis_ascii_cells(&in, cells);
    static const float shade[3] = { 0.55f, 0.8f, 1.0f };
    float dim = f->idle ? IDLE_DIM : 1.0f;
    for (int r = 0; r < g.rows; r++) {
        const VisCell *row = cells + (size_t)r * (size_t)g.cols;
        BareColor colors[VIS_MAX_COLS];
        for (int c = 0; c < g.cols; c++) {
            float base[3], k = shade[row[c].shade > 2 ? 2 : row[c].shade] * dim;
            base_colour(f, (float)row[c].pos / 255.0f, base);
            colors[c] = BARE_RGB(level6(base[0] * k), level6(base[1] * k), level6(base[2] * k));
        }
        row_text(row, colors, g.cols, g.x0, g.y0 + (float)r * g.size, &g);
    }
}

void vis_draw_free(void) {
    vis_particles_free();
    vis_phonk_free();
    vis_custom_free();
    if (G.canvas) bare_image_free(G.canvas);
    if (G.levels) bare_image_free(G.levels);
    if (G.shader) bare_shader_free(G.shader);
    memset(&G, 0, sizeof G);
}
