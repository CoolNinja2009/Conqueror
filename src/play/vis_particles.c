/* vis_particles.c: the Particles style of the visualiser (docs/plans/m4-audio-visualiser.md, section 2.6).
 *
 * Our own code on bare_draw and bare_pass. The projects that were studied for the technique are in
 * docs/notes/player-visualiser.md ("Projects that were studied"). No code was copied from them.
 *
 * Each frame:
 *   1. vis_bg.glsl (a pass) fills the scene canvas (RGBA16F, the pixel size of the window, 2560 by 1440 at most).
 *   2. vis_particles.glsl draws the particles (instances of a quad, no instance data, additive blend). The CPU keeps
 *      one number, travel, that grows with the speed: speed = 0.35 + 2.2 * bass + 1.2 * beat, smoothed over 0.12 s.
 *   3. vis_ring.glsl draws the ring in three layers: two coloured layers behind (more smoothing in time, a scale of
 *      1.15 and 1.30), and a white layer in front. The values come from vis_layout_ring (64 bands for each half).
 *   4. vis_disc.glsl draws the disc: the cover art cut to a circle, or a gradient of the colours of the style.
 *   5. vis_bloom.glsl and vis_blur.glsl make the bloom (a bright pass, then a separable blur at half size and at
 *      quarter size). A beat changes the bloom strength by 12% at most, so a beat does not flash the picture.
 *   6. vis_post.glsl adds the bloom, tone maps, and adds a vignette and grain into an RGBA8 canvas. A bare_box shows
 *      it.
 * The camera shake moves the particles, the ring and the disc. It is off by the option, or when the system setting
 * for animations is off. When a canvas or a shader cannot be made, the style draws the ASCII style with no glow. */
#include <math.h>
#include <string.h>

#include "vis_draw.h"
#include "vis_shaders.h"

#define PI_F 3.14159265f
#define RING_N 128           /* values around the ring: 64 bands for each half */
#define MAX_LONG 2560        /* the sides of the canvas, also for a tall window */
#define MAX_SHORT 1440
#define NEAR 0.5f            /* the particle field along z, in world units */
#define FAR 16.0f

static float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

/* std140: each block is vec4 values only. */
typedef struct BgParams { float size[4], tint[4], tint2[4]; } BgParams;
typedef struct PartParams { float view[4], motion[4], shake[4], col1[4], col2[4]; } PartParams;
typedef struct RingParams { float view[4], shape[4], colour[4], misc[4], vals[RING_N]; } RingParams;
typedef struct DiscParams { float view[4], disc[4], col1[4], col2[4], crop[4]; } DiscParams;
typedef struct BloomParams { float info[4]; } BloomParams;
typedef struct BlurParams { float dir[4]; } BlurParams;
typedef struct PostParams { float k[4], size[4]; } PostParams;

static struct {
    BareShader bg, parts, ring, disc, bloom, blur, post;
    bool failed;               /* a shader or a canvas could not be made: the ASCII style */
    BareImage scene, half_a, half_b, quarter_a, quarter_b, out;
    int w, h;                  /* the canvas size */
    bool started;
    double travel;
    float speed;
    float layer[3][RING_N];    /* the ring values of the three layers (0: the white layer in front) */
    float shake_env;
    uint32_t frame;
} R;

/* ---- resources ------------------------------------------------------------------------------------------------- */

static void free_canvases(void) {
    BareImage *all[] = { &R.scene, &R.half_a, &R.half_b, &R.quarter_a, &R.quarter_b, &R.out };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        if (*all[i]) bare_image_free(*all[i]);
        *all[i] = 0;
    }
    R.w = R.h = 0;
}

static bool make_shaders(void) {
    if (R.post) return true;
    R.bg = bare_shader(&vis_bg_shader);
    R.parts = bare_shader(&vis_particles_shader);
    R.ring = bare_shader(&vis_ring_shader);
    R.disc = bare_shader(&vis_disc_shader);
    R.bloom = bare_shader(&vis_bloom_shader);
    R.blur = bare_shader(&vis_blur_shader);
    R.post = bare_shader(&vis_post_shader);
    return R.bg && R.parts && R.ring && R.disc && R.bloom && R.blur && R.post;
}

/* The canvases for a window of w by h pixels. Made again when the size changes; the old ones are freed. */
static bool make_canvases(int w, int h) {
    if (w == R.w && h == R.h && R.out) return true;
    free_canvases();
    int hw = (w + 1) / 2, hh = (h + 1) / 2, qw = (w + 3) / 4, qh = (h + 3) / 4;
    R.scene = bare_canvas(.width = w, .height = h, .format = BARE_RGBA16F);
    R.half_a = bare_canvas(.width = hw, .height = hh, .format = BARE_RGBA16F);
    R.half_b = bare_canvas(.width = hw, .height = hh, .format = BARE_RGBA16F);
    R.quarter_a = bare_canvas(.width = qw, .height = qh, .format = BARE_RGBA16F);
    R.quarter_b = bare_canvas(.width = qw, .height = qh, .format = BARE_RGBA16F);
    R.out = bare_canvas(.width = w, .height = h);
    if (!R.scene || !R.half_a || !R.half_b || !R.quarter_a || !R.quarter_b || !R.out) {
        free_canvases();
        return false;
    }
    R.w = w, R.h = h;
    return true;
}

static void free_all(void) {
    free_canvases();
    BareShader *all[] = { &R.bg, &R.parts, &R.ring, &R.disc, &R.bloom, &R.blur, &R.post };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        if (*all[i]) bare_shader_free(*all[i]);
        *all[i] = 0;
    }
}

bool vis_particles_available(void) { return !R.failed; }

void vis_particles_free(void) {
    free_all();
    memset(&R, 0, sizeof R);
}

/* ---- colours --------------------------------------------------------------------------------------------------- */

/* The primary and the secondary colour of the style (0 to 1). */
static void colours(const VisFrame *f, float c1[3], float c2[3]) {
    static const float fixed[7][2][3] = {
        { { 0.25f, 0.55f, 1.00f }, { 0.35f, 0.92f, 1.00f } },   /* Cover art with no cover: Blue */
        { { 0.25f, 0.55f, 1.00f }, { 0.35f, 0.92f, 1.00f } },   /* Blue */
        { { 0.60f, 0.35f, 1.00f }, { 1.00f, 0.40f, 0.85f } },   /* Violet */
        { { 1.00f, 0.32f, 0.62f }, { 1.00f, 0.62f, 0.35f } },   /* Pink */
        { { 1.00f, 0.64f, 0.18f }, { 1.00f, 0.32f, 0.18f } },   /* Amber */
        { { 0.28f, 1.00f, 0.52f }, { 0.20f, 0.82f, 1.00f } },   /* Green */
        { { 0.92f, 0.94f, 1.00f }, { 0.58f, 0.68f, 0.86f } },   /* White */
    };
    int k = (int)f->opt->particles_colour;
    if (k < 0 || k > 6) k = 1;
    memcpy(c1, fixed[k][0], sizeof fixed[k][0]);
    memcpy(c2, fixed[k][1], sizeof fixed[k][1]);
    if (k == VIS_PCOL_COVER && f->cover && f->cover->found) {
        float *out[2] = { c1, c2 };
        const uint8_t *in[2] = { f->cover->primary, f->cover->secondary };
        for (int s = 0; s < 2; s++) {   /* bright enough to show on black */
            float m = 0;
            for (int i = 0; i < 3; i++) out[s][i] = (float)in[s][i] / 255.0f, m = fmaxf(m, out[s][i]);
            if (m < 0.85f) for (int i = 0; i < 3; i++) out[s][i] *= 0.85f / fmaxf(m, 0.05f);
        }
    }
}

/* ---- the ring values ------------------------------------------------------------------------------------------- */

/* The value at ring position i (0 to RING_N - 1): 0 is the top, the angle goes clockwise. */
static float ring_value(const VisFrame *f, int i, double t) {
    float ang = (float)i / RING_N * 2 * PI_F;
    if (f->idle) {   /* a slow made-up shape: the same on the two halves */
        float a = ang <= PI_F ? ang : 2 * PI_F - ang;
        return 0.10f + 0.07f * sinf(3.0f * a + (float)t * 0.7f) * sinf(1.3f * a - (float)t * 0.45f) + 0.05f * cosf(a);
    }
    const VisAudio *au = f->audio;
    if (!au || au->nbands < 1) return 0;
    /* The level as it is: no soft limit, which lifted the middle values and kept the ring near its top. */
    return clamp01(vis_layout_ring(au->level, au->nbands, ang));
}

/* The ring values of this frame, with more curves (docs/notes/player-visualiser.md):
 *   1. a smoothing across neighbouring values (a 7-tap Gaussian kernel around the circle), so one loud band makes a
 *      round lobe, not a sharp spike;
 *   2. two slow waves along the edge, the same on the two halves, so a steady sound still has soft curves. The
 *      waves scale with the value, so silence stays a circle. */
static void ring_values(const VisFrame *f, double t, float out[RING_N]) {
    float raw[RING_N];
    for (int i = 0; i < RING_N; i++) raw[i] = ring_value(f, i, t);
    if (f->idle) {
        memcpy(out, raw, sizeof raw);
        return;
    }
    static const float k[7] = { 0.036f, 0.113f, 0.216f, 0.270f, 0.216f, 0.113f, 0.036f };
    for (int i = 0; i < RING_N; i++) {
        float v = 0;
        for (int j = -3; j <= 3; j++) v += k[j + 3] * raw[((i + j) % RING_N + RING_N) % RING_N];
        float ang = (float)i / RING_N * 2 * PI_F;
        float a = ang <= PI_F ? ang : 2 * PI_F - ang;   /* the mirror angle: the same on the two halves */
        float wave = 0.10f * sinf(7.0f * a + (float)t * 1.1f) + 0.06f * sinf(13.0f * a - (float)t * 0.8f);
        out[i] = clamp01(v * (1.0f + wave));
    }
}

/* ---- the style ------------------------------------------------------------------------------------------------- */

static bool prepare(const VisFrame *f, int *w, int *h) {
    if (R.failed) return false;
    float pw = f->size.x * (f->scale > 0 ? f->scale : 1), ph = f->size.y * (f->scale > 0 ? f->scale : 1);
    if (pw < 2 || ph < 2) return false;
    float k = fminf(1.0f, fminf(MAX_LONG / fmaxf(pw, ph), MAX_SHORT / fminf(pw, ph)));   /* a larger window uses a scale */
    *w = (int)(pw * k + 0.5f), *h = (int)(ph * k + 0.5f);
    if (*w < 2 || *h < 2) return false;
    if (!make_shaders() || !make_canvases(*w, *h)) {
        R.failed = true;
        free_all();
        return false;
    }
    return true;
}

void vis_particles_draw(const VisFrame *f) {
    if (!f || !f->opt) return;
    int w, h;
    if (!prepare(f, &w, &h)) {
        if (!R.failed) return;   /* a window too small to draw */
        VisOpts o = *f->opt;     /* the fallback: the ASCII style with no glow */
        o.ascii_glow = false;
        VisFrame g = *f;
        g.opt = &o;
        vis_ascii_draw(&g);
        return;
    }
    const VisAudio *au = f->audio;
    float bass = au && !f->idle ? clamp01(au->bass) : 0, beat = au && !f->idle ? clamp01(au->beat) : 0;
    double t = f->time;
    float dt = f->dt < 0 ? 0 : f->dt > 0.25f ? 0.25f : f->dt;
    if (!R.started) {
        R.started = true;
        R.speed = 0.35f;
        float first[RING_N];
        ring_values(f, t, first);
        for (int l = 0; l < 3; l++) memcpy(R.layer[l], first, sizeof first);
    }
    R.frame++;

    /* the speed of the particles and the travel */
    float target = f->idle ? 0.12f : f->paused ? 0.0f : 0.35f + 2.2f * bass + 1.2f * beat;
    float smooth = f->paused && !f->idle ? 0.4f : 0.12f;
    R.speed += (target - R.speed) * (1.0f - expf(-dt / smooth));
    R.travel += (double)(dt * R.speed);
    if (R.travel > 1e6) R.travel = fmod(R.travel, 1000.0);

    /* the ring values: the front layer follows the levels; the layers behind are smoother */
    static const float tau[3] = { 0.0f, 0.08f, 0.16f };
    float now[RING_N];
    ring_values(f, t, now);
    for (int i = 0; i < RING_N; i++) {
        float v = now[i];
        R.layer[0][i] = v;
        for (int l = 1; l < 3; l++) {
            float a = 1.0f - expf(-dt / tau[l]);
            float cur = R.layer[l][i];
            R.layer[l][i] = v > cur ? cur + (v - cur) * fminf(1.0f, a * 2.0f) : cur + (v - cur) * a;
        }
    }

    /* the camera shake: an envelope on a strong beat, smooth noise at 9 Hz to 13 Hz, 1.2% of the height at most */
    bool shake_on = f->opt->particles_shake && f->animations && !f->idle;
    if (shake_on && au && au->beat_now && au->bass > 0.6f) R.shake_env = fmaxf(R.shake_env, au->bass);
    R.shake_env *= expf(-8.0f * dt);
    if (!shake_on) R.shake_env = 0;
    float tt = (float)fmod(t, 1000.0), env = R.shake_env;
    float sx = 0.5f * (sinf(2 * PI_F * 9.3f * tt + 0.4f) + sinf(2 * PI_F * 12.7f * tt + 2.1f));
    float sy = 0.5f * (sinf(2 * PI_F * 10.1f * tt + 1.3f) + sinf(2 * PI_F * 11.9f * tt + 4.0f));
    float shake_x = env * 0.012f * (float)h * sx, shake_y = env * 0.012f * (float)h * sy;
    float roll = env * 0.004f * sinf(2 * PI_F * 10.7f * tt);

    float c1[3], c2[3];
    colours(f, c1, c2);
    float m = (float)(w < h ? w : h);
    float cx = (float)w * 0.5f + shake_x, cy = (float)h * 0.5f + shake_y;
    float disc_r = 0.21f * m * (1.0f + 0.06f * bass);
    float dim = f->idle ? 0.6f : 1.0f;

    /* 1. the background */
    BgParams bg = { { (float)w, (float)h, cx, cy }, { c1[0], c1[1], c1[2], 0.05f }, { c2[0], c2[1], c2[2], 0 } };
    bare_pass(.target = R.scene, .shader = R.bg, BARE_PARAMS(bg));

    /* 2. the particles */
    static const int counts[3] = { 6000, 2000, 16000 };   /* Normal, Few, Many */
    int count = counts[f->opt->particles_count <= VIS_COUNT_MANY ? f->opt->particles_count : 0];
    float bright = (count == 16000 ? 0.75f : count == 2000 ? 1.35f : 1.0f) * dim;
    PartParams pp = {
        { (float)w, (float)h, (float)h * 0.8660254f, tt },   /* focal length: a field of view of 60 degrees */
        { (float)fmod(R.travel, 4096.0), NEAR, FAR, 0.5f * clamp01((R.speed - 0.5f) / 3.0f) },
        { shake_x, shake_y, roll, bright },
        { c1[0], c1[1], c1[2], 1.0f },
        { c2[0], c2[1], c2[2], 0 },
    };
    bare_draw(.target = R.scene, .shader = R.parts, .vertex_count = 4, .instance_count = count, .strip = true,
              .blend = BARE_BLEND_ADD, BARE_PARAMS(pp));

    /* 3. the ring: two coloured layers behind, the white layer in front */
    int style = f->opt->particles_ring == VIS_RING_BARS ? 1 : f->opt->particles_ring == VIS_RING_DOTS ? 2 : 0;
    float amp = 0.17f * m;
    static const float scale[3] = { 1.0f, 1.15f, 1.30f };
    for (int l = 2; l >= 0; l--) {
        RingParams rp;
        memset(&rp, 0, sizeof rp);
        rp.view[0] = (float)w, rp.view[1] = (float)h, rp.view[2] = cx, rp.view[3] = cy;
        rp.shape[0] = disc_r * 0.985f;
        rp.shape[1] = amp * scale[l];
        rp.shape[2] = (float)style;
        rp.shape[3] = (style == 0 ? 0.012f : 0.006f) * m * (l ? 1.6f : 1.0f);
        const float *c = l == 2 ? c2 : c1;
        if (l == 0) rp.colour[0] = rp.colour[1] = rp.colour[2] = 0.95f * dim;
        else for (int i = 0; i < 3; i++) rp.colour[i] = c[i] * dim * 0.9f;
        rp.colour[3] = l ? 0.9f : 1.0f;
        rp.misc[0] = roll;
        rp.misc[1] = l ? 0.5f : 0.7f;
        memcpy(rp.vals, R.layer[l], sizeof rp.vals);
        if (style == 0)
            bare_draw(.target = R.scene, .shader = R.ring, .vertex_count = 2 * (2 * RING_N + 1), .strip = true,
                      .blend = BARE_BLEND_ALPHA, BARE_PARAMS(rp));
        else
            bare_draw(.target = R.scene, .shader = R.ring, .vertex_count = 4, .instance_count = RING_N, .strip = true,
                      .blend = BARE_BLEND_ALPHA, BARE_PARAMS(rp));
    }

    /* 4. the disc */
    BareImage pic = f->cover_image;
    BareVec2 ps = pic ? bare_image_size(pic) : (BareVec2){ 0, 0 };
    if (ps.x < 1 || ps.y < 1) pic = 0;
    DiscParams dp = { { (float)w, (float)h, cx, cy }, { disc_r, fmaxf(1.5f, 0.006f * m), pic ? 1.0f : 0.0f, roll },
                      { c1[0] * dim, c1[1] * dim, c1[2] * dim, 0.25f }, { c2[0] * dim, c2[1] * dim, c2[2] * dim, 0 },
                      { 0, 0, 1, 1 } };
    if (pic) {   /* the middle square of the picture */
        if (ps.x > ps.y) dp.crop[2] = ps.y / ps.x, dp.crop[0] = (1 - dp.crop[2]) * 0.5f;
        else dp.crop[3] = ps.x / ps.y, dp.crop[1] = (1 - dp.crop[3]) * 0.5f;
    }
    bare_draw(.target = R.scene, .shader = R.disc, .inputs = { pic ? pic : bare_blue_noise() }, .vertex_count = 4,
              .strip = true, .blend = BARE_BLEND_ALPHA, BARE_PARAMS(dp));

    /* 5. the bloom */
    int hw = (w + 1) / 2, hh = (h + 1) / 2, qh = (h + 3) / 4;
    BloomParams bp = { { 0.5f / (float)w, 0.5f / (float)h, 0.85f, 0.35f } };
    bare_pass(.target = R.half_a, .shader = R.bloom, .inputs = { R.scene }, BARE_PARAMS(bp));
    BlurParams b1 = { { 1.0f / (float)hw, 0, 0, 0 } }, b2 = { { 0, 1.0f / (float)hh, 0, 0 } };
    bare_pass(.target = R.half_b, .shader = R.blur, .inputs = { R.half_a }, BARE_PARAMS(b1));
    bare_pass(.target = R.half_a, .shader = R.blur, .inputs = { R.half_b }, BARE_PARAMS(b2));
    BlurParams b3 = { { 2.0f / (float)hw, 0, 0, 0 } }, b4 = { { 0, 1.0f / (float)qh, 0, 0 } };
    bare_pass(.target = R.quarter_b, .shader = R.blur, .inputs = { R.half_a }, BARE_PARAMS(b3));
    bare_pass(.target = R.quarter_a, .shader = R.blur, .inputs = { R.quarter_b }, BARE_PARAMS(b4));

    /* 6. the output */
    float bloom = 1.0f + 0.12f * beat;   /* 12% at most: a beat does not flash the picture */
    uint32_t hsh = R.frame * 2654435761u;
    PostParams po = { { 0.55f * bloom, 0.65f * bloom, 0.45f, 3.0f / 255.0f },
                      { (float)w, (float)h, (float)(hsh & 63u), (float)((hsh >> 6) & 63u) } };
    bare_pass(.target = R.out, .shader = R.post, .inputs = { R.scene, R.half_a, R.quarter_a, bare_blue_noise() },
              BARE_PARAMS(po));
    bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = f->size.x, .height = f->size.y, .image = R.out,
             .passthrough = true);
}
