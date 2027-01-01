/* swarm_gpu.c: the particles of Swarm on the graphics card.
 *
 * Each frame:
 *   1. swarm_clear.glsl makes the grid of the gas empty (96 x 96 x 96 cells).
 *   2. swarm_move.glsl moves each particle one step. The place and the speed are in two canvases of full floats. Each particle adds itself to its cell.
 *   3. swarm_gas.glsl makes density and light from the cells. The next step and the clouds read it.
 *   4. swarm_points.glsl draws the particles, with the light added. swarm_fog.glsl walks through the gas at a quarter of the size.
 *   5. Six steps down and up make the glow. swarm_final.glsl puts all together. */
#include <math.h>
#include <string.h>

#include "swarm.h"
#include "swarm_shaders.h"
#include "shapes.h"
#include "../../src/plat/plat.h"

enum { GRID = 96, ROWS = 160, LEVELS = 6 };
#define WORLD_W (12 * GRID)
#define WORLD_H (8 * GRID)

static struct {
    BareShader move, gas, clear, points, fog, down, up, final;
    BareBuffer grid, sound, words;
    BareImage pos[2], vel[2], field, blank;
    BareImage scene, mist, glow[LEVELS], out;
    int sx, sy, w, h, now, row, nwords;
    bool failed, fresh;
    int form, old;
    float change, held, rate, row_wait, focus, far, kick_zoom;
    float skin[4][3];
    uint32_t frame;
    /* Shapes: the old one, the new one and the next one. A worker makes the points, and some frames send them to the graphics card. */
    struct Slot { BareBuffer points; int shape; bool ready; ShapeStyle style; float pitch, far; bool flat; } slot[3];
    int wanted;
} S;
static struct { PlatThread *thread; PlatAtomic state; int shape, bad; Cloud cloud; int to, sent; } J;   /* state: 0 nothing, 1 works, 2 the points are here */
enum { ONE_FRAME = 1 << 20 };

/* The colours from bass to treble. They are light: 1 is not the limit. */
static const float SKIN[SWARM_SKINS][4][3] = {
    { { 0.85f, 0.05f, 0.02f }, { 1.00f, 0.30f, 0.04f }, { 1.00f, 0.66f, 0.25f }, { 0.55f, 0.75f, 1.00f } },   /* Ember */
    { { 0.01f, 0.08f, 0.85f }, { 0.00f, 0.42f, 1.00f }, { 0.08f, 0.95f, 0.85f }, { 0.85f, 1.00f, 0.90f } },   /* Deep sea */
    { { 0.28f, 0.02f, 0.90f }, { 0.90f, 0.05f, 0.55f }, { 1.00f, 0.33f, 0.30f }, { 1.00f, 0.84f, 0.55f } },   /* Orchid */
    { { 0.00f, 0.30f, 0.22f }, { 0.04f, 0.90f, 0.38f }, { 0.15f, 0.58f, 1.00f }, { 0.75f, 0.45f, 1.00f } },   /* Aurora */
    { { 0.95f, 0.01f, 0.06f }, { 0.80f, 0.14f, 0.20f }, { 0.35f, 0.62f, 1.00f }, { 0.90f, 0.96f, 1.00f } },   /* Blood and ice */
    { { 0.50f, 0.34f, 0.22f }, { 0.85f, 0.70f, 0.55f }, { 1.00f, 0.95f, 0.88f }, { 0.70f, 0.85f, 1.00f } },   /* Bone */
    { { 0.45f, 0.45f, 0.50f }, { 0.70f, 0.70f, 0.75f }, { 0.90f, 0.90f, 0.95f }, { 1.00f, 1.00f, 1.00f } },   /* Cover (without a cover) */
    { { 0.5f, 0.5f, 0.5f }, { 0.7f, 0.7f, 0.7f }, { 0.9f, 0.9f, 0.9f }, { 1.0f, 1.0f, 1.0f } },               /* the colours of the user: from the settings */
};
/* How far the camera is from each form, and its angle. */
static const float FAR[SWARM_FORMS] = { 5.6f, 5.2f, 5.2f, 4.6f, 5.2f, 4.9f, 5.3f, 5.2f, 5.6f };
static const float PITCH[SWARM_FORMS] = { 0.16f, 0.52f, 0.30f, 0.35f, 0.10f, 0.50f, 0.05f, 0.05f, 0.02f };
static const float SWING[SWARM_FORMS] = { 6.3f, 6.3f, 0.45f, 6.3f, 0.55f, 6.3f, 6.3f, 0.55f, 0.28f };   /* a flat form stays in front */

static float clampf(float x, float a, float b) { return x < a ? a : x > b ? b : x; }

static void hue(float h, float full, float light, float *out) {     /* h in degrees */
    for (int k = 0; k < 3; k++) {
        float x = fabsf(remainderf(h / 60 - 2 * (float)k, 6));
        out[k] = powf(1 - full * clampf(x - 1, 0, 1), 2.2f) * light;
    }
}
/* One of the four colours with the shift of the user. */
static void colour(const SwarmIn *in, int i, float *out) {
    const Settings *u = in->set;
    const float own[4][3] = { { u->own1_hue, u->own1_full, u->own1_light }, { u->own2_hue, u->own2_full, u->own2_light }, { u->own3_hue, u->own3_full, u->own3_light }, { u->own4_hue, u->own4_full, u->own4_light } };
    float c[3];
    memcpy(c, in->skin == SWARM_SKINS - 2 && in->cover_colours ? in->cover_colours[i] : SKIN[in->skin][i], sizeof c);
    if (in->skin == SWARM_SKINS - 1) hue(own[i][0], own[i][1], own[i][2], c);
    float an = (u->color_shift + (float)fmod(in->time * (double)u->color_cycle * 36, 360)) * 0.0174533f, co = cosf(an), si = sinf(an) * 0.57735f, m = (c[0] + c[1] + c[2]) / 3 * (1 - co);
    for (int k = 0; k < 3; k++) out[k] = fmaxf(c[k] * co + m + (c[(k + 2) % 3] - c[(k + 1) % 3]) * si, 0);
}

static unsigned make_shape(void *arg) {
    (void)arg;
    if (!shapes_make(J.shape, &J.cloud)) J.cloud.n = 0;
    plat_atomic_set(&J.state, 2);
    return 0;
}
static struct Slot *slot_of(int form) {
    for (int i = 0; i < 3; i++) if (form >= SWARM_FORMS && S.slot[i].ready && S.slot[i].shape == form - SWARM_FORMS) return &S.slot[i];
    return NULL;
}
static void end_job(void) {
    if (J.thread) plat_thread_join(J.thread, 20000), plat_thread_free(J.thread);
    shapes_free(&J.cloud);
    J.thread = NULL, plat_atomic_set(&J.state, 0);
}
/* Gets the points of a form ready. wait: in this call. */
static void prepare(int form, bool wait) {
    for (;;) {
        bool need = form >= SWARM_FORMS && !slot_of(form);
        if (need && J.bad == form) return;              /* it has no points: do not try in each frame */
        if (plat_atomic_get(&J.state) == 0 && need) {
            J.shape = form - SWARM_FORMS, J.to = -1, J.sent = 0;
            plat_atomic_set(&J.state, 1);
            J.thread = plat_thread_start(make_shape, NULL);
            if (!J.thread) { plat_atomic_set(&J.state, 0); return; }
        }
        if (plat_atomic_get(&J.state) == 2) {
            if (J.cloud.n <= 0) { J.bad = J.shape + SWARM_FORMS; end_job(); return; }
            if (J.to < 0)                               /* a place that is not on the screen */
                for (int i = 0; i < 3; i++) if (!S.slot[i].ready || (S.slot[i].shape != S.form - SWARM_FORMS && (S.slot[i].shape != S.old - SWARM_FORMS || S.change >= 1))) { J.to = i; break; }
            if (J.to >= 0) {
                struct Slot *s = &S.slot[J.to];
                s->ready = false;
                if (!s->points) s->points = bare_buffer(SHAPE_POINTS * (int)sizeof(ShapePoint), NULL);
                int all = J.cloud.n * (int)sizeof(ShapePoint), n = all - J.sent > ONE_FRAME && !wait ? ONE_FRAME : all - J.sent;
                bare_buffer_update(s->points, J.sent, (const char *)J.cloud.p + J.sent, n);
                J.sent += n;
                if (J.sent == all) {
                    s->shape = J.shape, s->style = J.cloud.style, s->pitch = J.cloud.pitch, s->far = J.cloud.far, s->flat = J.cloud.flat, s->ready = true;
                    end_job();
                    if (wait && !slot_of(form) && form >= SWARM_FORMS) continue;
                }
            }
        }
        if (!wait || slot_of(form) || form < SWARM_FORMS) return;
        plat_sleep(2);
    }
}
static float far_of(int form) { const struct Slot *s = slot_of(form); return form < SWARM_FORMS ? FAR[form] : s ? s->far : 5.2f; }
static float pitch_of(int form) { const struct Slot *s = slot_of(form); return form < SWARM_FORMS ? PITCH[form] : s ? s->pitch : 0.2f; }
static float swing_of(int form) { const struct Slot *s = slot_of(form); return form < SWARM_FORMS ? SWING[form] : s && s->flat ? 0.55f : 6.3f; }
int swarm_gpu_form(void) { return S.form; }
void swarm_gpu_forget_own(void) {
    end_job();
    int own = SWARM_FORMS + shapes_built();
    for (int i = 0; i < 3; i++) if (S.slot[i].shape >= shapes_built()) S.slot[i].ready = false;
    if (S.form >= own) S.form = FORM_GALAXY;
    if (S.old >= own) S.old = S.form;
}

static void drop(BareImage *i) { if (*i) bare_image_free(*i); *i = 0; }

static bool make(const SwarmIn *in) {
    if (!S.final) {
        S.move = bare_shader(&swarm_move_shader), S.gas = bare_shader(&swarm_gas_shader), S.clear = bare_shader(&swarm_clear_shader);
        S.points = bare_shader(&swarm_points_shader), S.fog = bare_shader(&swarm_fog_shader);
        S.down = bare_shader(&swarm_down_shader), S.up = bare_shader(&swarm_up_shader), S.final = bare_shader(&swarm_final_shader);
        S.grid = bare_buffer(GRID * GRID * GRID * 8, NULL);
        S.sound = bare_buffer((128 + ROWS * 64) * 4, NULL);
        S.words = bare_buffer(SWARM_WORDS * 16, NULL);
        S.field = bare_canvas(.width = WORLD_W, .height = WORLD_H, .format = BARE_RGBA16F, .storage = true);
        static const uint8_t grey[16] = { 128, 128, 128, 255, 128, 128, 128, 255, 128, 128, 128, 255, 128, 128, 128, 255 };
        S.blank = bare_image_from_pixels(2, 2, grey);
        S.form = S.old = in->form < SWARM_FORMS ? in->form : FORM_GALAXY, S.change = 1, S.far = far_of(S.form), S.focus = S.far;
        S.slot[0].points = bare_buffer(SHAPE_POINTS * (int)sizeof(ShapePoint), NULL);
        for (int i = 0; i < 4; i++) colour(in, i, S.skin[i]);
    }
    if (!S.move || !S.gas || !S.clear || !S.points || !S.fog || !S.down || !S.up || !S.final || !S.grid || !S.sound || !S.words || !S.field || !S.blank) return false;
    if (S.sx != in->side_x || S.sy != in->side_y) {
        for (int i = 0; i < 2; i++) {
            drop(&S.pos[i]), drop(&S.vel[i]);
            S.pos[i] = bare_canvas(.width = in->side_x, .height = in->side_y, .format = BARE_RGBA32F, .nearest = true, .storage = true);
            S.vel[i] = bare_canvas(.width = in->side_x, .height = in->side_y, .format = BARE_RGBA32F, .nearest = true, .storage = true);
            if (!S.pos[i] || !S.vel[i]) return false;
        }
        S.sx = in->side_x, S.sy = in->side_y, S.fresh = true;
    }
    if (S.w != in->w || S.h != in->h) {
        drop(&S.scene), drop(&S.mist), drop(&S.out);
        S.scene = bare_canvas(.width = in->w, .height = in->h, .format = BARE_RGBA16F);
        S.mist = bare_canvas(.width = (in->w + 3) / 4, .height = (in->h + 3) / 4, .format = BARE_RGBA16F);
        S.out = bare_canvas(.width = in->w, .height = in->h);
        bool ok = S.scene && S.mist && S.out;
        for (int i = 0, w = in->w, h = in->h; i < LEVELS; i++) {
            w = w > 3 ? (w + 1) / 2 : w, h = h > 3 ? (h + 1) / 2 : h;
            drop(&S.glow[i]);
            S.glow[i] = bare_canvas(.width = w, .height = h, .format = BARE_RGBA16F);
            ok = ok && S.glow[i];
        }
        if (!ok) return false;
        S.w = in->w, S.h = in->h;
    }
    return true;
}

void swarm_gpu_free(void) {
    end_job();
    for (int i = 0; i < 3; i++) if (S.slot[i].points) bare_buffer_free(S.slot[i].points);
    for (int i = 0; i < 2; i++) drop(&S.pos[i]), drop(&S.vel[i]);
    for (int i = 0; i < LEVELS; i++) drop(&S.glow[i]);
    drop(&S.field), drop(&S.blank), drop(&S.scene), drop(&S.mist), drop(&S.out);
    BareShader all[] = { S.move, S.gas, S.clear, S.points, S.fog, S.down, S.up, S.final };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) if (all[i]) bare_shader_free(all[i]);
    if (S.grid) bare_buffer_free(S.grid);
    if (S.sound) bare_buffer_free(S.sound);
    if (S.words) bare_buffer_free(S.words);
    memset(&S, 0, sizeof S);
}

/* The sound in the buffer: the levels now, and a row of the past 24 times a second. */
static void send_sound(const SwarmIn *in) {
    float now[128];
    for (int i = 0; i < 64; i++) now[i] = in->level[i] * in->set->sound_all, now[64 + i] = in->peak[i] * in->set->sound_all;
    bare_buffer_update(S.sound, 0, now, sizeof now);
    S.row_wait += in->dt;
    while (S.row_wait > 1 / 24.0f) {
        S.row_wait = S.row_wait > 0.2f ? 0 : S.row_wait - 1 / 24.0f;
        S.row = (S.row + 1) % ROWS;
        bare_buffer_update(S.sound, (128 + S.row * 64) * 4, in->level, 64 * 4);
    }
    bare_buffer_update(S.sound, (128 + S.row * 64) * 4, in->level, 64 * 4);
}

BareImage swarm_gpu_frame(const SwarmIn *in) {
    if (S.failed) return 0;
    if (!make(in)) { swarm_gpu_free(); S.failed = true; return 0; }
    S.frame++;
    const Settings *u = in->set;
    const float bass = in->bass * u->sound_bass * u->sound_all, kick = in->kick * u->sound_kick * u->sound_all;
    float dt = clampf(in->dt, 0, 1 / 20.0f), count = (float)S.sx * (float)S.sy, part = 1048576.0f / count, t = (float)fmod(in->time, 4096);
    if (in->words) {
        S.nwords = in->nwords;
        if (S.nwords > 0) bare_buffer_update(S.words, 0, in->words, S.nwords * 16);
    }
    prepare(in->form, in->wait);
    bool here = in->form < SWARM_FORMS || slot_of(in->form);
    if (here) prepare(in->next, false);
    if (in->form != S.form && here) S.old = S.form, S.form = in->form, S.change = 0;
    if (in->again) S.old = FORM_GALAXY, S.change = 0;
    if (S.change == 0) S.held = 0;
    S.held += dt;
    if (S.change == 0) S.rate = 1 / (in->fast ? u->shape_change_blast : in->quick ? fminf(u->shape_change, 1.5f) : u->shape_change);
    S.change = fminf(S.change + dt * S.rate, 1);
    send_sound(in);

    /* The camera. */
    float smooth = 1 - expf(-dt * 1.6f), swing = swing_of(S.form);
    S.far += (far_of(S.form) * (1 - 0.14f * in->hole) - S.far) * smooth;
    S.kick_zoom += (kick - S.kick_zoom) * (1 - expf(-dt * 22));
    float auto_yaw = S.form >= SWARM_FORMS && swing > 6 ? 0.35f + S.held * 0.13f * u->cam_turn : swing > 6 ? t * 0.11f * u->cam_turn : swing * sinf(t * 0.17f) * fminf(u->cam_sway, 2);
    static float yaw, pitch;
    if (S.fresh) yaw = auto_yaw, pitch = pitch_of(S.form);
    float dy = remainderf(auto_yaw - yaw, 6.2831853f);
    yaw += dy * smooth;
    pitch += (pitch_of(S.form) + 0.10f * u->cam_sway * sinf(t * 0.13f) - pitch) * smooth;
    float ya = yaw + in->yaw, pi = clampf(pitch + in->pitch + u->cam_tilt * 0.0174533f, -1.5f, 1.5f);
    float rare = clampf(in->room / 1.6f, 0, 1);        /* many explosions in a short time: the picture does not flash or shake with each one */
    float boom = in->force * (0.15f + 0.95f * in->punch * in->punch) * rare * rare;
    float aspect = (float)S.w / (float)S.h, fit = aspect < 1.25f ? 1.25f / aspect : 1;
    float far = S.far * u->cam_far * in->far * fit * fmaxf(1 - 0.035f * S.kick_zoom * u->cam_kick, 0.4f) * (1 + 0.16f * boom * fminf(u->explode_shake, 2) * expf(-in->since * 2.0f));
    float shake = boom * expf(-in->since * 3.2f) * 0.05f * u->explode_shake;
    float back[3] = { cosf(pi) * sinf(ya), sinf(pi), cosf(pi) * cosf(ya) }, right[3] = { cosf(ya), 0, -sinf(ya) };
    float up[3] = { back[1] * right[2] - back[2] * right[1], back[2] * right[0] - back[0] * right[2], back[0] * right[1] - back[1] * right[0] };
    float eye[3];
    for (int i = 0; i < 3; i++) eye[i] = back[i] * far + right[i] * shake * sinf(t * 61) + up[i] * shake * cosf(t * 53);
    float lens = 2.05f * u->cam_lens;

    /* 1. to 3. the movement and the gas */
    static const float sun0[3] = { 0.48f, 0.72f, 0.50f };
    float ray[3], mouse_force = in->pull * u->move_mouse;
    for (int i = 0; i < 3; i++) ray[i] = right[i] * in->mouse_x * aspect + up[i] * in->mouse_y - back[i] * lens;
    float rl = sqrtf(ray[0] * ray[0] + ray[1] * ray[1] + ray[2] * ray[2]);
    float gas_one = 0.02f * part;
    float mv[22][4] = {
        { (float)S.sx, (float)S.sy, dt, t }, { (float)S.old, (float)S.form, S.change, in->seed }, { bass, kick, in->beat, in->loud },
        { in->hole, in->since, in->force, (float)(in->build + 16 * in->burst) }, { eye[0], eye[1], eye[2], mouse_force }, { ray[0] / rl, ray[1] / rl, ray[2] / rl, (float)S.row },
        { (float)S.nwords, in->treble * u->sound_treble, S.fresh ? -1.0f : in->room, in->punch } };
    const struct Slot *was = slot_of(S.old), *is = slot_of(S.form);
    for (int i = 0; i < 2; i++) {
        const struct Slot *s = i ? is : was;
        if (!s) continue;
        ShapeStyle y = s->style;
        float life = u->shape_life;
        y.flap *= life, y.swim *= life, y.sway *= life, y.gait *= life, y.wave *= life, y.twist *= life, y.orbit *= life, y.spin *= life, y.roll *= life, y.fall *= life;
        memcpy(mv[7 + i * 5], &y, sizeof y);
    }
    const float chosen[5][4] = {
        { u->shape_size, u->shape_fuzz, 0, u->move_hold }, { u->move_air, u->move_flow, u->move_gas, u->sound_push }, { u->shape_loose, u->shape_dust, u->sound_light, 0 },
        { u->move_fall, u->move_wind, u->move_turn, u->explode_size }, { u->explode_speed, u->explode_back, u->explode_swirl, u->move_mouse_wide } };
    memcpy(mv[17], chosen, sizeof chosen);
    BareBuffer none = S.slot[0].points;
    float bends = in->build == BUILD_HOLE ? in->hole : 0;        /* only the black hole bends the light */
    const float gp[4] = { sun0[0], sun0[1], sun0[2], gas_one };
    BareImage cover = in->cover ? in->cover : S.blank;
    int from = S.now, to = S.now ^ 1;
    if (dt > 0 || S.fresh) {
        bare_compute(.shader = S.clear, .rw_buffers = { S.grid }, .groups = { GRID * GRID * GRID * 2 / 256, 1, 1 });
        bare_compute(.shader = S.move, .inputs = { S.pos[from], S.vel[from], S.field, cover }, .buffers = { S.sound, S.words, was ? was->points : none, is ? is->points : none },
                     .outputs = { S.pos[to], S.vel[to] }, .rw_buffers = { S.grid }, BARE_PARAMS(mv));
        bare_compute(.shader = S.gas, .buffers = { S.grid }, .outputs = { S.field }, BARE_PARAMS(gp));
        S.now = to;
        S.fresh = false;
    }

    /* 4. the picture */
    for (int i = 0; i < 4; i++) {
        float want[3];
        colour(in, i, want);
        for (int k = 0; k < 3; k++) S.skin[i][k] += (want[k] - S.skin[i][k]) * (1 - expf(-in->dt * 1.8f * u->color_change));
    }
    float quiet = 1 - in->loud, sun = u->light_sun, focus = far - 0.55f - 0.25f * sinf(t * 0.21f);
    S.focus += (focus - S.focus) * (1 - expf(-dt * 3));
    float from_cover = S.form == FORM_COVER && in->cover ? S.change : S.old == FORM_COVER && in->cover ? 1 - S.change : 0;
    float dark = fmaxf(1 - (in->build == BUILD_HOLE ? 0.55f : 0.20f) * u->build_dark * in->hole, 0);
    const float pt[10][4] = {
        { right[0], right[1], right[2], eye[0] }, { up[0], up[1], up[2], eye[1] }, { back[0], back[1], back[2], eye[2] },
        { (float)S.w, (float)S.h, lens, (float)S.sx },
        { S.focus, u->cam_blur * (0.010f + 0.022f * quiet * quiet * (1 - in->hole)), 0.02f * u->cam_trail, 0.060f * part / powf(u->light_size, 1.3f) },
        { S.skin[0][0], S.skin[0][1], S.skin[0][2], from_cover * (1 - in->hole) },
        { S.skin[1][0], S.skin[1][1], S.skin[1][2], sun * dark * (0.85f + 0.35f * in->loud) },
        { S.skin[2][0], S.skin[2][1], S.skin[2][2], (1.5f + 5.0f * bass * bass + 4.0f * kick) * dark * u->light_core },
        { S.skin[3][0], S.skin[3][1], S.skin[3][2], 1.5f * dark },
        { 0.0052f * powf(part, 0.35f) * u->light_size, bends, 0.12f * fmaxf(u->cam_trail, 1), 0 } };
    bare_draw(.target = S.scene, .shader = S.points, .inputs = { S.pos[S.now], S.vel[S.now], cover }, .vertex_count = 4, .strip = true,
              .instance_count = S.sx * S.sy, .blend = BARE_BLEND_ADD, .clear = true, .clear_color = { 0, 0, 0, 1 }, BARE_PARAMS(pt));
    const float fg[7][4] = {
        { right[0], right[1], right[2], eye[0] }, { up[0], up[1], up[2], eye[1] }, { back[0], back[1], back[2], eye[2] },
        { aspect, lens, (float)(S.frame & 1023), 0.030f },
        { S.skin[0][0], S.skin[0][1], S.skin[0][2], 0 }, { S.skin[1][0], S.skin[1][1], S.skin[1][2], dark * dark * dark }, { S.skin[2][0], S.skin[2][1], S.skin[2][2], pt[7][3] } };
    bare_pass(.target = S.mist, .shader = S.fog, .inputs = { S.field, bare_blue_noise() }, BARE_PARAMS(fg));

    /* 5. the glow and the last step */
    BareImage src = S.scene;
    int w = S.w, h = S.h;
    for (int i = 0; i < LEVELS; i++) {
        const float k[4] = { 1.0f / (float)w, 1.0f / (float)h, i == 0 ? 1.0f : 0.0f };
        bare_pass(.target = S.glow[i], .shader = S.down, .inputs = { src }, BARE_PARAMS(k));
        src = S.glow[i];
        w = w > 3 ? (w + 1) / 2 : w, h = h > 3 ? (h + 1) / 2 : h;
    }
    for (int i = LEVELS - 1; i > 0; i--) {
        BareVec2 s = bare_image_size(S.glow[i]);
        const float k[4] = { 1.0f / s.x, 1.0f / s.y, 0.85f };
        bare_pass(.target = S.glow[i - 1], .shader = S.up, .inputs = { S.glow[i] }, .blend = BARE_BLEND_ADD, BARE_PARAMS(k));
    }
    uint32_t n = S.frame * 2654435761u;
    float flash = boom * expf(-in->since * 5.0f) * u->explode_flash, sky[3];
    hue(u->sky_hue, u->sky_full, 0.006f, sky);
    for (int i = 0; i < 3; i++) sky[i] = (u->sky_own > 0.5f ? sky[i] : S.skin[0][i] * 0.006f + (i == 2 ? 0.0020f : 0.0012f)) * u->sky_light;
    const float fin[5][4] = {
        { (float)S.w, (float)S.h, clampf(0.13f * u->light_glow + 0.10f * flash, 0, 0.9f), 1.15f * (1 + 1.1f * flash) * u->light_all },
        { sky[0], sky[1], sky[2], 0.010f * u->light_fringe + 0.05f * flash },
        { 0.5f, 0.5f, in->since * (0.45f + 0.55f * in->punch) * u->explode_speed, boom * expf(-in->since * 2.2f) * u->explode_bend },
        { (float)(n & 63u), (float)(n >> 6 & 63u), u->light_even, u->light_fog }, { u->light_contrast, u->color_full, u->light_grain, u->light_edge } };
    bare_pass(.target = S.out, .shader = S.final, .inputs = { S.scene, S.glow[0], S.mist, bare_blue_noise(), S.glow[LEVELS - 1] }, BARE_PARAMS(fin));
    return S.out;
}
