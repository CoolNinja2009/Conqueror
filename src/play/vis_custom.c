/* vis_custom.c: see vis_custom.h. The script gives a list of shapes (vis_script.c). Each frame:
 *   1. vis_trail.glsl puts the last picture into the scene, when the file calls trail. Else the scene is black.
 *   2. vis_shape.glsl draws the shapes as instances. A new draw starts only when a shape needs a different picture (the cover, a text).
 *   3. The bloom, the blur and the output are the shaders of the Particles style. */
#include "vis_custom.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "vis_shaders.h"

enum { MAX_LONG = 2560, MAX_SHORT = 1440, KEPT = 48, TEXT_PIXELS = 320 };

typedef struct Word {          /* the picture of one text */
    char text[256];
    int size;
    BareImage image;           /* 0: nothing to see */
    int w, h, x, y;
    float advance;
    uint32_t used;
} Word;

static struct {
    BareShader shape, ball, trail, bloom, blur, post;
    bool failed;
    BareImage scene[2], half_a, half_b, quarter_a, quarter_b, out;
    int w, h, now;
    bool has_last;
    uint32_t frame;
    Word words[KEPT];
    VisShape *work;
} C;

static void free_canvases(void) {
    BareImage *all[] = { &C.scene[0], &C.scene[1], &C.half_a, &C.half_b, &C.quarter_a, &C.quarter_b, &C.out };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        if (*all[i]) bare_image_free(*all[i]);
        *all[i] = 0;
    }
    C.w = C.h = 0;
    C.has_last = false;
}

static bool make_canvases(int w, int h) {
    if (w == C.w && h == C.h && C.out) return true;
    free_canvases();
    int hw = (w + 1) / 2, hh = (h + 1) / 2, qw = (w + 3) / 4, qh = (h + 3) / 4;
    for (int i = 0; i < 2; i++) C.scene[i] = bare_canvas(.width = w, .height = h, .format = BARE_RGBA16F);
    C.half_a = bare_canvas(.width = hw, .height = hh, .format = BARE_RGBA16F);
    C.half_b = bare_canvas(.width = hw, .height = hh, .format = BARE_RGBA16F);
    C.quarter_a = bare_canvas(.width = qw, .height = qh, .format = BARE_RGBA16F);
    C.quarter_b = bare_canvas(.width = qw, .height = qh, .format = BARE_RGBA16F);
    C.out = bare_canvas(.width = w, .height = h);
    if (!C.scene[0] || !C.scene[1] || !C.half_a || !C.half_b || !C.quarter_a || !C.quarter_b || !C.out) {
        free_canvases();
        return false;
    }
    C.w = w, C.h = h;
    return true;
}

static bool make_shaders(void) {
    if (C.post) return true;
    C.shape = bare_shader(&vis_shape_shader);
    C.ball = bare_shader(&vis_ball_shader);
    C.trail = bare_shader(&vis_trail_shader);
    C.bloom = bare_shader(&vis_bloom_shader);
    C.blur = bare_shader(&vis_blur_shader);
    C.post = bare_shader(&vis_post_shader);
    if (!C.work) C.work = malloc(sizeof *C.work * VIS_SCRIPT_SHAPES);
    return C.shape && C.ball && C.trail && C.bloom && C.blur && C.post && C.work;
}

bool vis_custom_available(void) { return !C.failed; }
void vis_custom_restart(void) { C.has_last = false; }

void vis_custom_free(void) {
    free_canvases();
    BareShader all[] = { C.shape, C.ball, C.trail, C.bloom, C.blur, C.post };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) if (all[i]) bare_shader_free(all[i]);
    for (int i = 0; i < KEPT; i++) if (C.words[i].image) bare_image_free(C.words[i].image);
    free(C.work);
    memset(&C, 0, sizeof C);
}

/* The picture of a text. Its size in pixels goes in steps of about 20%, so a text that grows with the beat does not need a new one each frame. */
static const Word *word(const char *text, float pixels) {
    int size = 12;
    while (size < pixels && size < TEXT_PIXELS) size += size / 5;
    Word *old = &C.words[0];
    for (int i = 0; i < KEPT; i++) {
        Word *w = &C.words[i];
        if (w->size == size && !strcmp(w->text, text)) { w->used = C.frame; return w; }
        if (w->used < old->used) old = w;
    }
    if (old->image) bare_image_free(old->image);
    memset(old, 0, sizeof *old);
    strcpy(old->text, text);
    old->size = size;
    old->used = C.frame;
    unsigned char *mask = bare_text_pixels(text, 0, (float)size, &old->w, &old->h, &old->x, &old->y, &old->advance);
    unsigned char *rgba = mask && old->w > 0 && old->h > 0 && old->w <= 8192 ? malloc((size_t)old->w * (size_t)old->h * 4) : NULL;
    if (rgba) {
        for (size_t i = 0, n = (size_t)old->w * (size_t)old->h; i < n; i++) memset(rgba + i * 4, 255, 3), rgba[i * 4 + 3] = mask[i];
        old->image = bare_image_from_pixels(old->w, old->h, rgba);
    }
    free(rgba);
    bare_free(mask);
    return old;
}

/* Fills in the box of a text. Returns its picture, or 0. */
static BareImage place_text(const VisText *t, VisShape *v, float unit) {
    const Word *w = word(t->text, t->size * unit);
    if (!w->image) return 0;
    float k = t->size / (float)w->size;                       /* units for each pixel of the picture */
    if (t->max_width > 0 && w->advance * k > t->max_width) k = t->max_width / w->advance;
    float left = (float)w->x * k - w->advance * k * (float)(t->align + 1) * 0.5f;
    float top = (float)w->y * k + 0.36f * (float)w->size * k;  /* y is the middle of the capital letters */
    float hw = (float)w->w * k * 0.5f, hh = (float)w->h * k * 0.5f, x = left + hw, y = top + hh;
    v->a[0] += v->b[2] * x - v->b[3] * y;
    v->a[1] += v->b[3] * x + v->b[2] * y;
    v->a[2] = hw, v->a[3] = hh;
    return w->image;
}

static void ball(const VisShape *v, BareImage target, float unit) {
    float side = floorf(v->b[3]), r = v->a[2] * unit;
    const float p[16] = { (float)C.w, (float)C.h, side, v->b[2], v->a[0] * unit, v->a[1] * unit, r, r / side * v->b[1], v->a[3], v->b[0], v->k[1], 0,
                          v->c1[0], v->c1[1], v->c1[2], v->c1[3] };
    bare_draw(.target = target, .shader = C.ball, .vertex_count = 4, .strip = true, .instance_count = (int)side * (int)side, .blend = BARE_BLEND_OVER, BARE_PARAMS(p));
}

static void shapes(const VisFrame *f, const VisScene *s, BareImage target, float unit) {
    const float view[4] = { (float)C.w, (float)C.h, unit, 0 };
    BareImage now = 0;
    int first = 0, text = 0;
    memcpy(C.work, s->shapes, sizeof *C.work * (size_t)s->nshapes);
    for (int i = 0; i <= s->nshapes; i++) {
        BareImage need = 0;
        if (i < s->nshapes) {
            VisShape *v = &C.work[i];
            if ((int)v->k[0] == VIS_SHAPE_PICTURE) {
                need = f->cover_image;
                if (!need) v->c1[3] = 0;
            } else if ((int)v->k[0] == VIS_SHAPE_TEXT) {
                need = text < s->ntexts && s->texts[text].shape == i ? place_text(&s->texts[text++], v, unit) : 0;
                if (!need) v->c1[3] = 0;
            }
        }
        bool dots = i < s->nshapes && (int)C.work[i].k[0] == VIS_SHAPE_BALL;
        if (i == s->nshapes || dots || (need && now && need != now)) {
            if (i > first)
                bare_draw(.target = target, .shader = C.shape, .inputs = { now ? now : bare_blue_noise() }, .vertex_count = 4, .strip = true,
                          .blend = BARE_BLEND_OVER, BARE_INSTANCES(&C.work[first], i - first), .params = view, .params_size = sizeof view);
            first = i;
            now = 0;
        }
        if (need) now = need;
        if (dots) {
            ball(&C.work[i], target, unit);
            first = i + 1;
        }
    }
}

bool vis_custom_draw(const VisFrame *f) {
    if (!f || !f->script || C.failed) return false;
    float scale = f->scale > 0 ? f->scale : 1, pw = f->size.x * scale, ph = f->size.y * scale;
    if (pw < 2 || ph < 2) return true;
    float k = fminf(1.0f, fminf(MAX_LONG / fmaxf(pw, ph), MAX_SHORT / fminf(pw, ph)));
    int w = (int)(pw * k + 0.5f), h = (int)(ph * k + 0.5f);
    if (w < 2 || h < 2) return true;
    VisScriptIn in = { .audio = f->audio, .samples = f->samples, .aspect = pw / ph, .time = f->time, .position = f->position, .duration = f->duration, .dt = f->dt,
                       .idle = f->idle, .paused = f->paused, .motion = f->animations, .cover = f->cover_image != 0, .title = f->title, .artist = f->artist,
                       .colours = f->cover };
    const VisScene *s = vis_script_draw(f->script, &in);
    if (!s) return false;
    if (!make_shaders() || !make_canvases(w, h)) {
        vis_custom_free();
        C.failed = true;
        return false;
    }
    C.frame++;
    float unit = (float)(w < h ? w : h) / 1000.0f;
    BareImage last = C.scene[C.now], scene = C.scene[C.now ^= 1];

    /* 1. the last picture, or black */
    bool trail = s->trail && C.has_last;
    const float tp[8] = { (float)w, (float)h, s->move_x * unit, s->move_y * unit, trail ? s->keep : 0, s->zoom, cosf(s->turn), sinf(s->turn) };
    bare_pass(.target = scene, .shader = C.trail, .inputs = { trail ? last : bare_blue_noise() }, .params = tp, .params_size = sizeof tp);
    C.has_last = true;

    /* 2. the shapes */
    shapes(f, s, scene, unit);

    /* 3. the glow and the output */
    BareImage glow1 = s->glow > 0 ? C.half_a : bare_blue_noise(), glow2 = s->glow > 0 ? C.quarter_a : bare_blue_noise();
    int hw = (w + 1) / 2, hh = (h + 1) / 2, qh = (h + 3) / 4;
    const float bright[4] = { 0.5f / (float)w, 0.5f / (float)h, 0.45f, 0.35f };
    const float b1[4] = { 1.0f / (float)hw }, b2[4] = { 0, 1.0f / (float)hh }, b3[4] = { 2.0f / (float)hw }, b4[4] = { 0, 1.0f / (float)qh };
    if (s->glow > 0) {
        bare_pass(.target = C.half_a, .shader = C.bloom, .inputs = { scene }, BARE_PARAMS(bright));
        bare_pass(.target = C.half_b, .shader = C.blur, .inputs = { C.half_a }, BARE_PARAMS(b1));
        bare_pass(.target = C.half_a, .shader = C.blur, .inputs = { C.half_b }, BARE_PARAMS(b2));
        bare_pass(.target = C.quarter_b, .shader = C.blur, .inputs = { C.half_a }, BARE_PARAMS(b3));
        bare_pass(.target = C.quarter_a, .shader = C.blur, .inputs = { C.quarter_b }, BARE_PARAMS(b4));
    }
    uint32_t n = C.frame * 2654435761u;
    const float post[8] = { 0.6f * s->glow, 0.8f * s->glow, 0, 2.0f / 255.0f, (float)w, (float)h, (float)(n & 63u), (float)(n >> 6 & 63u) };
    bare_pass(.target = C.out, .shader = C.post, .inputs = { scene, glow1, glow2, bare_blue_noise() }, BARE_PARAMS(post));
    bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = f->size.x, .height = f->size.y, .image = C.out, .passthrough = true);
    return true;
}
