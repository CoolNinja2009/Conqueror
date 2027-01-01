/* shapes_life.c: animals, people and plants for Swarm (shapes.h). An animal looks to +z, and up is +y. */
#include <math.h>

#include "shapes.h"

#define PI 3.14159265f
#define TAU 6.2831853f
#define C cosf
#define S sinf
#define N(a) ((int)(sizeof (a) / sizeof (a)[0]))
#define TUBE(...) tube(k, (int)(sizeof (const float[][4])__VA_ARGS__ / sizeof (float[4])), (const float[][4])__VA_ARGS__)
#define CUT(thick, ...) cut(k, (int)(sizeof (const float[][2])__VA_ARGS__ / sizeof (float[2])), (const float[][2])__VA_ARGS__, thick)
#define LATHE(...) lathe(k, (int)(sizeof (const float[][2])__VA_ARGS__ / sizeof (float[2])), (const float[][2])__VA_ARGS__)

/* A rod that is a leg or an arm: it moves with the phase. */
static void limb(Kit *k, float phase, int n, const float (*c)[4]) { float was = k->limb; k->limb = phase; tube(k, n, c); k->limb = was; }

/* ---- animals with four legs ----------------------------------------------------------------------------------------- */

typedef enum Extra { E_CAT, E_WOLF, E_HORSE, E_GIRAFFE, E_ELEPHANT, E_DEER, E_RABBIT, E_LION, E_BULL, E_CAMEL, E_RHINO, E_TRICERATOPS, E_LONGNECK, E_UNICORN, E_MAMMOTH, E_FOX, E_BEAR, E_PEGASUS } Extra;

static void wing_sheet(Kit *k, float span, float chord, float up);

/* arg: which, legs, length, thickness, neck, angle of the neck, head, tail */
static void beast(Kit *k, const float *a) {
    Extra e = (Extra)(int)a[0];
    float leg = a[1], len = a[2], r = a[3], neck = a[4], an = a[5] * PI / 180, head = a[6], tail = a[7], top = leg + r * 0.7f;
    k->merge = true;
    const float body[5][4] = { { 0, top, -len * 0.5f, r * 0.72f }, { 0, top + r * 0.06f, -len * 0.28f, r * 0.98f }, { 0, top - r * 0.05f, 0, r * 0.90f }, { 0, top + r * 0.04f, len * 0.28f, r * 1.08f }, { 0, top + r * 0.1f, len * 0.5f, r * 0.72f } };
    ears(k, 0, 0.25f), tube(k, 5, body);
    ball(k, 0, top, -len * 0.5f, r * 0.72f, r * 0.72f, r * 0.55f);
    for (int i = 0; i < 4; i++) {                /* the legs: two at a time */
        float x = (i & 1 ? 1 : -1) * r * 0.55f, z = (i & 2 ? 0.40f : -0.44f) * len, back = i & 2 ? 0.0f : 0.10f * leg;
        const float l[5][4] = { { x, top - r * 0.15f, z, r * 0.42f }, { x, leg * 0.62f, z + (i & 2 ? 0.02f : 0.05f) * leg, r * 0.27f }, { x, leg * 0.34f, z - back, r * 0.17f }, { x, leg * 0.06f, z - back * 0.5f, r * 0.15f }, { x, 0, z + r * 0.16f, r * 0.17f } };
        ears(k, 0.3f, 0.75f), limb(k, (float)((i & 1) ^ (i >> 1)) * 2, 5, l);
    }
    float hx = len * 0.48f + C(an) * neck, hy = top + r * 0.35f + S(an) * neck, nr = e == E_GIRAFFE || e == E_LONGNECK ? 0.34f : 0.52f;
    const float nk[3][4] = { { 0, top + r * 0.1f, len * 0.42f, r * 0.80f }, { 0, top + r * 0.3f + S(an) * neck * 0.5f, len * 0.5f + C(an) * neck * 0.42f, r * nr }, { 0, hy, hx, r * nr * 0.8f } };
    ears(k, 0.25f, 0.5f), tube(k, 3, nk);
    push(k), move(k, 0, hy, hx);                 /* the head */
    ears(k, 0.5f, 0.8f);
    float snout = e == E_HORSE || e == E_UNICORN || e == E_PEGASUS || e == E_DEER || e == E_GIRAFFE || e == E_CAMEL ? 1.5f : e == E_WOLF || e == E_FOX ? 1.25f : e == E_CAT || e == E_RABBIT || e == E_LION ? 0.5f : 0.9f;
    ball(k, 0, 0, head * 0.15f, head * 0.62f, head * 0.62f, head * 0.72f);
    const float sn[3][4] = { { 0, -head * 0.05f, head * 0.3f, head * 0.45f }, { 0, -head * 0.22f, head * (0.4f + snout * 0.5f), head * 0.30f }, { 0, -head * 0.30f, head * (0.5f + snout * 0.7f), head * 0.22f } };
    tube(k, 3, sn), ball(k, 0, -head * 0.30f, head * (0.5f + snout * 0.7f), head * 0.22f, head * 0.22f, head * 0.16f);
    k->merge = false, k->mirror = true, k->weight = 2.5f;
    ears(k, 1, 1), ball(k, head * 0.42f, head * 0.14f, head * 0.52f, head * 0.10f, head * 0.10f, head * 0.10f);   /* the eyes */
    k->weight = 1, ears(k, 0.8f, 1);
    if (e == E_CAT || e == E_WOLF || e == E_FOX) rod(k, head * 0.34f, head * 0.45f, 0, head * 0.48f, head * (e == E_FOX ? 1.35f : 1.1f), -head * 0.05f, head * 0.24f, 0.004f);
    if (e == E_HORSE || e == E_UNICORN || e == E_PEGASUS || e == E_CAMEL || e == E_DEER || e == E_GIRAFFE) rod(k, head * 0.28f, head * 0.45f, -head * 0.1f, head * 0.40f, head * 0.95f, -head * 0.1f, head * 0.14f, 0.004f);
    if (e == E_RABBIT) { const float q[4][4] = { { head * 0.2f, head * 0.5f, 0, head * 0.14f }, { head * 0.28f, head * 1.2f, -head * 0.15f, head * 0.20f }, { head * 0.34f, head * 1.8f, -head * 0.35f, head * 0.14f }, { head * 0.36f, head * 2.1f, -head * 0.45f, 0.005f } }; tube(k, 4, q); }
    if (e == E_LION || e == E_BEAR) ball(k, head * 0.45f, head * 0.5f, 0, head * 0.2f, head * 0.2f, head * 0.1f);
    if (e == E_BULL) { const float q[4][4] = { { head * 0.4f, head * 0.4f, 0, head * 0.16f }, { head * 1.1f, head * 0.5f, 0.02f, head * 0.13f }, { head * 1.45f, head * 1.0f, head * 0.2f, head * 0.08f }, { head * 1.4f, head * 1.4f, head * 0.3f, 0.004f } }; tube(k, 4, q); }
    if (e == E_DEER) for (int i = 0; i < 4; i++) {
        const float q[4][4] = { { head * 0.2f, head * 0.5f, 0, head * 0.09f }, { head * 0.7f, head * 1.3f, -head * 0.5f, head * 0.07f }, { head * 1.1f, head * 2.2f, -head * 0.4f, head * 0.05f }, { head * 0.95f, head * 3.0f, head * 0.1f, 0.006f } };
        if (!i) tube(k, 4, q);
        else rod(k, q[1][0] + 0.2f * head * (float)(i - 1), q[1][1] + 0.45f * head * (float)(i - 1), q[1][2], q[1][0] + 0.1f * head, q[1][1] + head * (0.7f + 0.45f * (float)(i - 1)), q[1][2] + head * 0.75f, head * 0.05f, 0.004f);
    }
    if (e == E_GIRAFFE) rod(k, head * 0.15f, head * 0.5f, 0.02f, head * 0.2f, head * 1.0f, 0, head * 0.07f, head * 0.09f);
    if (e == E_ELEPHANT || e == E_MAMMOTH) {
        push(k), move(k, head * 0.5f, head * 0.1f, 0), turn(k, 'y', -35);
        CUT(0.03f, { { 0, 0.30f }, { 0.22f, 0.40f }, { 0.50f, 0.34f }, { 0.60f, 0.08f }, { 0.50f, -0.25f }, { 0.28f, -0.45f }, { 0.10f, -0.30f }, { 0, -0.1f } });
        pop(k);
        const float q[4][4] = { { head * 0.25f, -head * 0.35f, head * 0.5f, head * 0.10f }, { head * 0.35f, -head * 0.9f, head * 1.0f, head * 0.09f }, { head * 0.32f, -head * (e == E_MAMMOTH ? 1.0f : 0.9f), head * 1.6f, head * 0.06f }, { head * 0.15f, -head * (e == E_MAMMOTH ? 0.1f : 0.6f), head * (e == E_MAMMOTH ? 2.2f : 1.9f), 0.005f } };
        tube(k, 4, q);
    }
    k->mirror = false;
    if (e == E_ELEPHANT || e == E_MAMMOTH) { const float q[6][4] = { { 0, -head * 0.1f, head * 0.7f, head * 0.30f }, { 0, -head * 0.7f, head * 1.15f, head * 0.22f }, { 0, -head * 1.5f, head * 1.2f, head * 0.17f }, { 0, -head * 2.1f, head * 1.3f, head * 0.13f }, { 0, -head * 2.3f, head * 1.7f, head * 0.10f }, { 0, -head * 2.0f, head * 2.0f, head * 0.07f } }; limb(k, 1, 6, q); }
    if (e == E_UNICORN) rod(k, 0, head * 0.45f, head * 0.45f, 0, head * 1.9f, head * 1.2f, head * 0.10f, 0.003f);
    if (e == E_RHINO) rod(k, 0, -head * 0.1f, head * 1.1f, 0, head * 0.9f, head * 1.5f, head * 0.2f, 0.004f), rod(k, 0, head * 0.2f, head * 0.7f, 0, head * 0.7f, head * 0.85f, head * 0.15f, 0.004f);
    if (e == E_TRICERATOPS) {
        push(k), move(k, 0, head * 0.35f, -head * 0.25f), turn(k, 'x', -25);
        float q[24][2];
        for (int i = 0; i < 24; i++) { float t = (float)i / 23 * 1.3f * PI - 0.15f * PI, R = head * (i & 1 ? 1.55f : 1.38f); q[i][0] = R * C(t), q[i][1] = R * S(t); }
        cut(k, 24, (const float (*)[2])q, 0.04f);
        pop(k), k->mirror = true, rod(k, head * 0.32f, head * 0.4f, head * 0.35f, head * 0.5f, head * 1.0f, head * 1.7f, head * 0.14f, 0.004f), k->mirror = false;
        rod(k, 0, 0, head * 0.95f, 0, head * 0.45f, head * 1.2f, head * 0.12f, 0.004f);
    }
    if (e == E_LION) for (int i = 0; i < 46; i++) { float t = (float)i * 2.4f, R = head * (0.75f + 0.3f * (float)(i % 3)); rod(k, C(t) * head * 0.5f, S(t) * head * 0.5f, head * 0.05f, C(t) * R * 1.15f, S(t) * R * 1.15f - 0.02f, -head * 0.35f, head * 0.14f, 0.01f); }
    pop(k);
    if (e == E_HORSE || e == E_UNICORN || e == E_PEGASUS) for (int i = 0; i < 16; i++) {     /* the mane */
        float t = (float)i / 15, y = top + r * 0.5f + (hy + head * 0.4f - top - r * 0.4f) * t, z = len * 0.36f + (hx - len * 0.36f) * t - r * 0.3f;
        ears(k, 0.7f, 1), rod(k, 0, y, z, (i & 1 ? 0.5f : -0.5f) * r, y - r * 0.55f, z - r * 0.55f, r * 0.10f, 0.006f);
    }
    if (e == E_CAMEL) ball(k, 0, top + r * 0.95f, -len * 0.2f, r * 0.5f, r * 0.75f, r * 0.5f), ball(k, 0, top + r * 0.95f, len * 0.2f, r * 0.5f, r * 0.75f, r * 0.5f);
    if (e == E_PEGASUS) { k->mirror = true; push(k), move(k, r * 0.5f, top + r * 0.5f, len * 0.2f), wing_sheet(k, 1.5f, 0.6f, 0.9f), pop(k); k->mirror = false; k->s.flap = 0.5f; }
    bool bushy = e == E_FOX || e == E_WOLF || e == E_HORSE || e == E_UNICORN || e == E_PEGASUS;
    const float t[5][4] = { { 0, top + r * 0.3f, -len * 0.5f, r * (e == E_LONGNECK ? 0.6f : bushy ? 0.16f : 0.12f) }, { 0, top + r * (e == E_CAT ? 0.9f : 0.15f), -len * 0.5f - tail * 0.35f, r * (e == E_LONGNECK ? 0.35f : bushy ? 0.30f : 0.10f) },
        { 0, top + r * (e == E_CAT ? 1.9f : -0.3f), -len * 0.5f - tail * 0.6f, r * (e == E_LONGNECK ? 0.18f : bushy ? 0.34f : 0.09f) }, { 0, top + r * (e == E_CAT ? 2.4f : -0.6f), -len * 0.5f - tail * 0.85f, r * (bushy ? 0.22f : 0.08f) }, { 0, top + r * (e == E_CAT ? 2.3f : -0.7f), -len * 0.5f - tail, 0.01f } };
    ears(k, 0.4f, 1), limb(k, 1, 5, t);
    k->merge = false, k->s.gait = 0.55f, k->s.push = 0.12f, k->s.beat = 0.05f, k->pitch = 0.12f;
}

/* ---- wings ------------------------------------------------------------------------------------------------------------ */

static V wing(float u, float v, const float *a) {  /* from the body out to the point; v: from the front to the back */
    float back = a[1] * powf(1 - u, 0.45f) * (1 + 0.18f * fabsf(S(u * 26)) * v), sweep = -0.55f * u * u * a[1];
    return v3(u * a[0], a[2] * (S(u * 2.0f) * 0.45f) - 0.06f * v * S(v * 3), sweep + (0.25f - v) * back);
}
static void wing_sheet(Kit *k, float span, float chord, float up) { const float a[8] = { span, chord, up }; ears(k, 0.1f, 1), sheet(k, wing, a); }
static void feathers(Kit *k, float span, float chord, float up, int n) {
    wing_sheet(k, span, chord * 0.55f, up);
    for (int i = 0; i < n; i++) {
        float u = 0.12f + 0.88f * (float)i / (float)(n - 1), y = up * S(u * 2) * 0.45f, len = chord * (0.85f + 0.5f * u), fan = (u - 0.35f) * 1.5f;
        ears(k, u, 1), rod(k, u * span * 0.94f, y, -0.5f * u * u * chord, u * span * 0.94f + len * S(fan > 0 ? fan : 0), y - 0.03f, -0.5f * u * u * chord - len * C(fan > 0 ? fan : 0), chord * 0.05f, 0.006f);
    }
}
/* arg: which, span, chord, body length, thickness, neck */
static void bird(Kit *k, const float *a) {
    int w = (int)a[0];
    float L = a[3], r = a[4], nk = a[5];
    k->merge = true;
    const float body[5][4] = { { 0, 0, -L * 0.5f, r * 0.25f }, { 0, 0, -L * 0.25f, r * 0.8f }, { 0, 0, 0.05f * L, r }, { 0, 0.02f, L * 0.35f, r * 0.7f }, { 0, 0.05f, L * 0.5f, r * 0.42f } };
    ears(k, 0, 0.3f), tube(k, 5, body);
    const float neck[3][4] = { { 0, 0.05f, L * 0.45f, r * 0.45f }, { 0, 0.05f + nk * 0.45f, L * 0.5f + nk * 0.35f, r * 0.30f }, { 0, 0.08f + nk * 0.55f, L * 0.55f + nk * 0.9f, r * 0.36f } };
    tube(k, 3, neck);
    float hx = L * 0.55f + nk * 0.9f, hy = 0.08f + nk * 0.55f;
    ears(k, 0.4f, 0.7f), ball(k, 0, hy, hx, r * 0.5f, r * 0.5f, r * 0.6f);
    ears(k, 0.8f, 1), rod(k, 0, hy, hx + r * 0.4f, 0, hy - r * 0.15f, hx + r * (w == 2 ? 3.4f : w == 3 ? 2.2f : 1.3f), r * (w == 2 ? 0.1f : 0.24f), 0.005f);
    k->mirror = true;
    k->merge = false, push(k), move(k, r * 0.5f, r * 0.35f, L * 0.18f);
    push(k), grow(k, 1, 1, 1.35f);
    if (w == 4) {                                /* a bat and a pterosaur have skin, and bones in it */
        wing_sheet(k, a[1], a[2], 0.5f);
        for (int i = 0; i < 4; i++) { float u = 0.3f + 0.23f * (float)i; rod(k, a[1] * 0.25f, 0.12f, 0.05f, u * a[1], 0.5f * S(u * 2) * 0.45f, -0.55f * u * u * a[2] - 0.5f * a[2] * (1 - u), 0.016f, 0.005f); }
    } else feathers(k, a[1], a[2], w == 2 ? 1.0f : 0.55f, 15);
    pop(k), pop(k);
    if (w == 4 && nk < 0.2f) rod(k, r * 0.25f, hy + r * 0.3f, hx, r * 0.42f, hy + r * 1.4f, hx - 0.02f, r * 0.24f, 0.004f);
    k->weight = 3, ears(k, 1, 1), ball(k, r * 0.36f, hy + r * 0.12f, hx + r * 0.25f, r * 0.10f, r * 0.10f, r * 0.10f), k->weight = 1;
    k->mirror = false;
    int tails = w == 5 ? 11 : 7;
    for (int i = 0; i < tails; i++) {            /* the tail */
        float t = ((float)i / (float)(tails - 1) - 0.5f) * (w == 5 ? 1.1f : 0.8f), l = w == 5 ? 1.5f + 0.5f * C(t * 3) : 0.36f + 0.1f * C(t * 3);
        const float q[4][4] = { { 0, 0, -L * 0.45f, 0.025f }, { S(t) * l * 0.4f, -0.05f, -L * 0.45f - l * 0.4f, 0.04f }, { S(t) * l * 0.8f, w == 5 ? -0.25f : -0.06f, -L * 0.45f - C(t) * l * 0.8f, 0.035f }, { S(t) * l * 1.1f, w == 5 ? -0.15f : -0.06f, -L * 0.45f - C(t) * l, 0.01f } };
        ears(k, 0.4f, 1);
        if (w == 5) limb(k, (float)(i % 4), 4, q), ball(k, q[3][0], q[3][1], q[3][2], 0.06f, 0.02f, 0.09f);
        else tube(k, 4, q);
    }
    k->s.flap = w == 2 ? 0.75f : 0.55f, k->s.wave = 0.3f, k->pitch = 0.85f, k->size = 2.0f;
}

static V butterfly_wing(float u, float v, const float *a) {
    float t = (u * 2 - 1) * PI, top = a[0], r;
    if (top > 0) { float q = (t + PI) / TAU; r = S(q * PI); r = powf(r, 0.5f) * (0.62f + 0.38f * S(q * 5.2f - 0.4f)); t = 0.05f + q * 1.45f; r *= 1.5f; }
    else { float q = (t + PI) / TAU; r = powf(S(q * PI), 0.45f) * (0.9f + 0.10f * C(q * 30)) * (q < 0.35f ? 1.0f + 0.5f * (0.35f - q) * S(q * 9) : 1); t = -1.45f + q * 1.42f; r *= 1.0f; }
    r *= v;
    return v3(r * C(t), 0.02f * S(r * 9), r * S(t));
}
static void butterfly(Kit *k, const float *a) {
    k->mirror = true;
    ears(k, 0.15f, 0.9f);
    push(k), grow(k, a[0], 1, a[1]), move(k, 0.05f, 0, 0);
    for (int w = 0; w < 2; w++) {
        const float q[8] = { w ? 0.0f : 1.0f };
        k->weight = 1, sheet(k, butterfly_wing, q);
        for (int i = 1; i < 9; i++) {            /* the veins */
            V e = butterfly_wing((float)i / 9, 0.97f, q), m = butterfly_wing((float)i / 9, 0.5f, q);
            const float c[3][4] = { { 0, 0.01f, 0, 0.018f }, { m.x, m.y + 0.01f, m.z, 0.014f }, { e.x, e.y + 0.01f, e.z, 0.008f } };
            tube(k, 3, c);
        }
        for (int i = 0; i < 60; i++) { V e = butterfly_wing(((float)i + 0.5f) / 60, 1, q); k->weight = 2; ball(k, e.x, e.y, e.z, 0.02f, 0.02f, 0.02f); }
    }
    k->weight = 1, pop(k);
    TUBE({ { 0.02f, 0.04f, 0.42f, 0.010f }, { 0.12f, 0.16f, 0.7f, 0.008f }, { 0.3f, 0.22f, 0.95f, 0.008f }, { 0.36f, 0.2f, 1.0f, 0.028f } });
    k->mirror = false;
    ears(k, 0, 0.3f), TUBE({ { 0, 0, -0.75f, 0.02f }, { 0, 0, -0.4f, 0.06f }, { 0, 0.02f, 0, 0.05f }, { 0, 0.03f, 0.2f, 0.09f }, { 0, 0.02f, 0.42f, 0.06f } }), ball(k, 0, 0.03f, 0.46f, 0.075f, 0.07f, 0.075f);
    k->s.flap = 0.95f, k->pitch = 0.75f, k->size = 1.9f, k->s.push = 0.16f;
}
static V blade(float u, float v, const float *a) { float w = a[1] * powf(S(powf(u, a[2]) * PI), 0.6f); return v3(u * a[0], a[3] * u * u, (v - 0.5f) * 2 * w); }
/* arg: which (0 dragonfly, 1 bee, 2 mosquito, 3 beetle, 4 ladybird) */
static void insect(Kit *k, const float *a) {
    int w = (int)a[0];
    bool fat = w == 1 || w >= 3;
    ears(k, 0, 0.5f);
    if (w == 0) for (int i = 0; i < 9; i++) ball(k, 0, 0, -0.25f - 0.16f * (float)i, 0.05f, 0.05f, 0.09f);
    else ball(k, 0, 0, fat ? -0.55f : -0.5f, fat ? 0.38f : 0.10f, fat ? 0.33f : 0.10f, fat ? 0.60f : 0.5f);
    if (w == 1) for (int i = 0; i < 4; i++) ears(k, 1, 1), ring(k, 0, 0, -0.3f - 0.18f * (float)i, 0.37f - 0.05f * fabsf((float)i - 1), 0.03f, 'z');
    if (w == 4) { ears(k, 1, 1), k->weight = 3; for (int i = 0; i < 7; i++) { float t = (float)i * 2.4f; push(k), move(k, 0.24f * C(t), 0.27f - 0.02f * (float)i, -0.55f + 0.34f * S(t)), ball(k, 0, 0, 0, 0.07f, 0.03f, 0.07f), pop(k); } k->weight = 1; }
    ears(k, 0.3f, 0.6f), ball(k, 0, 0.02f, 0, 0.17f + 0.1f * fat, 0.17f + 0.1f * fat, 0.22f);
    ears(k, 0.5f, 0.9f), ball(k, 0, 0, 0.30f, 0.14f, 0.13f, 0.12f);
    k->mirror = true;
    k->weight = 2, ears(k, 1, 1), ball(k, 0.10f, 0.03f, 0.35f, 0.085f, 0.09f, 0.085f), k->weight = 1;
    for (int i = 0; i < 3; i++) {
        float z = 0.13f - 0.14f * (float)i, out = (float)(1 - i) * 0.35f;
        const float q[4][4] = { { 0.1f, -0.1f, z, 0.025f }, { 0.42f, 0.06f, z + out * 0.5f, 0.018f }, { 0.68f, -0.3f, z + out, 0.014f }, { 0.78f, -0.44f, z + out * 1.3f, 0.008f } };
        ears(k, 0.4f, 1), limb(k, (float)(i & 1) * 2, 4, q);
    }
    TUBE({ { 0.05f, 0.1f, 0.38f, 0.012f }, { 0.14f, 0.3f, 0.6f, 0.010f }, { 0.28f, 0.34f, 0.8f, 0.014f } });
    for (int i = 0; i < (w == 3 || w == 4 ? 1 : 2); i++) {
        const float q[8] = { w == 0 ? 1.7f : 1.15f, w == 0 ? 0.15f : 0.24f, 1.3f, 0.12f };
        push(k), move(k, 0.1f, 0.16f, 0.06f - 0.2f * (float)i), turn(k, 'y', w == 0 ? (i ? 14.0f : -10.0f) : i ? 45.0f : 12.0f), turn(k, 'z', w >= 3 ? 42 : 10);
        ears(k, 0.5f, 1), sheet(k, blade, q);
        for (int j = -1; j < 2; j++) rod(k, 0, 0, 0, q[0] * 0.95f, 0.11f, (float)j * q[1] * 0.5f, 0.010f, 0.004f);
        pop(k);
    }
    k->mirror = false;
    if (w == 2) rod(k, 0, -0.02f, 0.38f, 0, -0.35f, 0.95f, 0.014f, 0.003f);
    if (w == 3) { ears(k, 0.6f, 1); TUBE({ { 0, 0.05f, 0.38f, 0.07f }, { 0, 0.18f, 0.7f, 0.06f }, { 0, 0.45f, 0.95f, 0.05f }, { 0, 0.72f, 1.0f, 0.02f } }); }
    k->s.flap = w == 0 ? 0.35f : 0.7f, k->s.gait = 0.15f, k->pitch = 0.6f;
}

/* ---- the sea ----------------------------------------------------------------------------------------------------------- */

/* arg: which (0 fish, 1 shark, 2 whale, 3 dolphin, 4 angler, 5 clown fish) */
static void fish(Kit *k, const float *a) {
    int w = (int)a[0];
    static const float H[6][7] = { { 0.05f, 0.34f, 0.52f, 0.50f, 0.30f, 0.11f, 0.05f }, { 0.03f, 0.20f, 0.33f, 0.34f, 0.22f, 0.10f, 0.05f }, { 0.25f, 0.55f, 0.60f, 0.52f, 0.34f, 0.15f, 0.06f }, { 0.04f, 0.20f, 0.30f, 0.30f, 0.20f, 0.09f, 0.04f }, { 0.35f, 0.62f, 0.60f, 0.44f, 0.25f, 0.10f, 0.05f }, { 0.12f, 0.33f, 0.44f, 0.42f, 0.28f, 0.15f, 0.08f } };
    float flat = w == 0 ? 0.35f : w == 5 ? 0.45f : w == 4 ? 0.85f : 0.9f, c[7][4];
    for (int i = 0; i < 7; i++) c[i][0] = 0, c[i][1] = 0, c[i][2] = 1.6f - 0.55f * (float)i, c[i][3] = H[w][i];
    push(k), grow(k, flat, 1, 1), ears(k, 0, 0.7f), tube(k, 7, (const float (*)[4])c), pop(k);
    bool side = w == 2 || w == 3;                /* the tail of a whale is flat */
    push(k), move(k, 0, 0, -1.68f);
    if (side) turn(k, 'z', 90);
    turn(k, 'y', 90), ears(k, 0.7f, 1);
    CUT(0.04f, { { -0.05f, 0 }, { 0.12f, 0.10f }, { 0.42f, 0.62f }, { 0.72f, 0.80f }, { 0.58f, 0.40f }, { 0.44f, 0 }, { 0.55f, -0.34f }, { 0.66f, -0.68f }, { 0.38f, -0.52f }, { 0.12f, -0.10f } });
    pop(k);
    if (w != 2) { push(k), turn(k, 'y', 90), move(k, w == 1 ? -0.15f : 0.1f, H[w][3] * 0.9f, 0), ears(k, 0.5f, 1);
        if (w == 0 || w == 5) CUT(0.03f, { { -0.7f, -0.02f }, { -0.5f, 0.22f }, { -0.2f, 0.40f }, { 0.1f, 0.36f }, { 0.4f, 0.26f }, { 0.75f, 0.14f }, { 0.7f, -0.12f }, { 0, -0.06f } });
        else CUT(0.04f, { { -0.32f, -0.04f }, { 0.02f, 0.40f }, { 0.26f, 0.55f }, { 0.22f, 0.25f }, { 0.34f, -0.06f } });
        pop(k); }
    k->mirror = true;
    push(k), move(k, H[w][2] * flat * 0.8f, -H[w][2] * 0.35f, 0.5f), turn(k, 'z', -30), turn(k, 'x', 90), turn(k, 'z', w == 2 ? -20 : -35), ears(k, 0.5f, 1);
    CUT(0.03f, { { 0, 0.12f }, { 0.35f, 0.14f }, { 0.75f, -0.10f }, { 0.90f, -0.34f }, { 0.55f, -0.24f }, { 0.20f, -0.14f }, { 0, -0.12f } });
    pop(k), k->weight = 3, ears(k, 1, 1), ball(k, H[w][1] * flat * 0.95f, 0.10f, 1.12f, 0.05f, 0.05f, 0.05f), k->weight = 1;
    if (w == 1) for (int i = 0; i < 5; i++) ears(k, 1, 1), rod(k, H[w][1] * 1.16f + 0.01f * (float)i, 0.12f, 0.78f - 0.07f * (float)i, H[w][1] * 1.14f + 0.01f * (float)i, -0.12f, 0.78f - 0.07f * (float)i, 0.012f, 0.012f);
    if (w == 4) for (int i = 0; i < 8; i++) rod(k, 0.05f + 0.06f * (float)i, -0.05f, 1.55f - 0.04f * (float)(i * i) * 0.3f, 0.05f + 0.06f * (float)i, i & 1 ? 0.2f : -0.25f, 1.62f - 0.04f * (float)(i * i) * 0.3f, 0.03f, 0.003f);
    k->mirror = false;
    if (w == 4) { ears(k, 0.8f, 1); TUBE({ { 0, 0.5f, 0.9f, 0.03f }, { 0, 1.0f, 1.3f, 0.02f }, { 0, 1.05f, 1.9f, 0.015f }, { 0, 0.75f, 2.2f, 0.012f } }); k->weight = 4, ears(k, 0, 0), ball(k, 0, 0.66f, 2.25f, 0.12f, 0.12f, 0.12f), k->weight = 1; }
    if (w == 5) for (int i = 0; i < 3; i++) { push(k), grow(k, 0.47f, 1, 1), ears(k, 1, 1), ring(k, 0, 0, 1.05f - 0.75f * (float)i, H[5][1 + i] * (i == 2 ? 1.1f : 1.18f), 0.04f, 'z'), pop(k); }
    k->s.swim = side ? 0.10f : 0.24f, k->pitch = 0.15f, k->size = 1.95f;
}
static V manta_wing(float u, float v, const float *a) { (void)a; float l = 0.95f * powf(1 - u, 0.8f) + 0.02f; return v3(u * 1.7f, 0.16f * (1 - u) * S(v * PI) + 0.15f * u * u, 0.25f - 0.45f * u + (0.5f - v) * l * 1.4f - 0.2f * u * u); }
static void manta(Kit *k, const float *a) {
    k->mirror = true, ears(k, 0, 0.9f), sheet(k, manta_wing, a);
    grow(k, 1, 1, 1), TUBE({ { 0.22f, 0.02f, 0.85f, 0.07f }, { 0.27f, 0, 1.1f, 0.05f }, { 0.2f, -0.03f, 1.3f, 0.01f } });
    k->mirror = false, ears(k, 0.5f, 1), TUBE({ { 0, 0.05f, -0.4f, 0.06f }, { 0, 0.03f, -1.0f, 0.025f }, { 0, 0, -1.8f, 0.014f }, { 0, 0.05f, -2.4f, 0.005f } });
    k->s.flap = 0.55f, k->pitch = 0.5f;
}
/* arg: which (0 octopus, 1 squid, 2 kraken), arms, length */
static void octopus(Kit *k, const float *a) {
    int w = (int)a[0], n = (int)a[1];
    k->merge = true, ears(k, 0, 0.3f);
    if (w == 1) { LATHE({ { 0.01f, 1.9f }, { 0.12f, 1.6f }, { 0.28f, 1.0f }, { 0.34f, 0.4f }, { 0.28f, 0.05f }, { 0.2f, -0.05f } }); push(k), move(k, 0, 1.35f, 0), ears(k, 0.5f, 1), CUT(0.03f, { { 0, 0.6f }, { 0.55f, 0.1f }, { 0.3f, -0.15f }, { 0, -0.1f }, { -0.3f, -0.15f }, { -0.55f, 0.1f } }), pop(k); }
    else ball(k, 0, 0.62f, -0.12f, 0.50f, 0.62f, 0.55f), ball(k, 0, 0.1f, 0, 0.36f, 0.3f, 0.36f);
    k->mirror = true, k->weight = 2, ears(k, 1, 1), ball(k, w == 1 ? 0.20f : 0.25f, w == 1 ? 0.1f : 0.2f, w == 1 ? 0.16f : 0.28f, 0.10f, 0.11f, 0.10f), k->mirror = false, k->weight = 1;
    for (int i = 0; i < n; i++) {
        float t = ((float)i + 0.5f) / (float)n * TAU, c[8][4], len = a[2] * (0.85f + 0.3f * kit_rnd(k)), curl = (i & 1 ? 1.0f : -1.0f) * (0.6f + kit_rnd(k));
        for (int j = 0; j < 8; j++) {
            float f = (float)j / 7, R = w == 1 ? 0.14f + 0.2f * f : 0.25f + len * 0.62f * powf(f, 0.8f), q = t + curl * f * f * 0.7f;
            c[j][0] = R * C(q), c[j][2] = R * S(q), c[j][1] = w == 1 ? -0.05f - len * f : -0.02f - len * 0.62f * f + 0.55f * f * f * f * len * 0.8f, c[j][3] = (w == 1 ? 0.05f : 0.13f) * (1 - f) + 0.012f;
        }
        ears(k, 0.2f, 1), limb(k, (float)(i % 4), 8, (const float (*)[4])c);
    }
    k->s.wave = 0.42f, k->s.beat = 0.08f, k->pitch = 0.2f, k->size = 1.95f;
}
static void seahorse(Kit *k, const float *a) {
    (void)a;
    ears(k, 0, 1), TUBE({ { 0, 1.28f, 0.02f, 0.17f }, { 0, 1.0f, -0.16f, 0.15f }, { 0, 0.62f, -0.10f, 0.24f }, { 0, 0.20f, 0.05f, 0.29f }, { 0, -0.25f, -0.02f, 0.22f }, { 0, -0.7f, -0.16f, 0.13f }, { 0, -1.1f, -0.10f, 0.09f }, { 0, -1.38f, 0.12f, 0.07f }, { 0, -1.32f, 0.38f, 0.055f }, { 0, -1.08f, 0.36f, 0.045f }, { 0, -1.10f, 0.20f, 0.03f } });
    ears(k, 0.5f, 1), TUBE({ { 0, 1.27f, 0.1f, 0.14f }, { 0, 1.18f, 0.4f, 0.07f }, { 0, 1.15f, 0.58f, 0.08f } });
    for (int i = 0; i < 14; i++) { float t = (float)i / 13, y = 1.5f - 2.2f * t, z = -0.30f - 0.12f * S(t * 5); rod(k, 0, y, z + 0.12f, 0, y + 0.10f, z - 0.10f, 0.05f, 0.004f); }
    push(k), move(k, 0, 0.3f, -0.18f), turn(k, 'y', 90), CUT(0.02f, { { 0, 0.22f }, { 0.34f, 0.30f }, { 0.44f, 0.05f }, { 0.34f, -0.18f }, { 0, -0.15f } }), pop(k);
    k->mirror = true, k->weight = 3, ears(k, 1, 1), ball(k, 0.13f, 1.33f, 0.1f, 0.045f, 0.045f, 0.045f);
    k->s.sway = 0.2f, k->s.beat = 0.05f, k->pitch = 0.05f;
}
static void turtle(Kit *k, const float *a) {
    (void)a;
    ears(k, 0, 0.5f), push(k), move(k, 0, 0.05f, 0), grow(k, 0.95f, 0.5f, 1.15f), LATHE({ { 1, 0 }, { 0.97f, 0.25f }, { 0.8f, 0.6f }, { 0.5f, 0.87f }, { 0, 1 } });
    k->weight = 2, ears(k, 0.8f, 0.8f);
    for (int i = 0; i < 7; i++) { float t = (float)i * PI / 3, x = i < 6 ? 0.58f * C(t) : 0, z = i < 6 ? 0.58f * S(t) : 0; push(k), move(k, x, sqrtf(1 - x * x - z * z) * 1.02f, z); for (int j = 0; j < 6; j++) { float p = (float)j * PI / 3, q = p + PI / 3; V u = v3(x + 0.3f * C(p), 0, z + 0.3f * S(p)), v = v3(x + 0.3f * C(q), 0, z + 0.3f * S(q)); float y0 = sqrtf(fmaxf(1 - u.x * u.x - u.z * u.z, 0)), y1 = sqrtf(fmaxf(1 - v.x * v.x - v.z * v.z, 0)), o = sqrtf(1 - x * x - z * z) * 1.02f; rod(k, u.x - x, y0 * 1.02f - o, u.z - z, v.x - x, y1 * 1.02f - o, v.z - z, 0.02f, 0.02f); } pop(k); }
    k->weight = 1, pop(k), ears(k, 0.3f, 0.5f), ball(k, 0, 0.05f, 0, 0.9f, 0.12f, 1.1f);
    TUBE({ { 0, 0.1f, 1.0f, 0.16f }, { 0, 0.16f, 1.3f, 0.14f }, { 0, 0.22f, 1.5f, 0.2f }, { 0, 0.2f, 1.75f, 0.10f } });
    k->mirror = true;
    { static const float q[2][4][4] = { { { 0.6f, 0.05f, 0.7f, 0.18f }, { 1.2f, 0.05f, 0.75f, 0.16f }, { 1.7f, 0, 0.35f, 0.10f }, { 1.95f, -0.05f, -0.05f, 0.02f } }, { { 0.55f, 0.02f, -0.85f, 0.14f }, { 0.85f, 0, -1.15f, 0.14f }, { 1.05f, 0, -1.4f, 0.10f }, { 1.1f, 0, -1.6f, 0.03f } } }; ears(k, 0.4f, 1), limb(k, 0, 4, q[0]), limb(k, 2, 4, q[1]); }
    k->s.wave = 0.25f, k->s.flap = 0.3f, k->pitch = 0.6f;
}
static void starfish(Kit *k, const float *a) {
    int n = (int)a[0];
    for (int i = 0; i < n; i++) {
        float t = (float)i / (float)n * TAU;
        const float q[4][4] = { { 0, 0, 0, 0.34f }, { 0.5f * S(t), 0.5f * C(t), 0, 0.25f }, { 1.1f * S(t), 1.1f * C(t), 0.03f, 0.15f }, { 1.7f * S(t), 1.7f * C(t), 0.1f, 0.02f } };
        push(k), grow(k, 1, 1, 0.6f), ears(k, 0, 0.9f), limb(k, (float)(i % 4), 4, q);
        for (int j = 1; j < 12; j++) { float r = 0.14f * (float)j; k->weight = 2, ears(k, 1, 1), ball(k, r * S(t), r * C(t), 0.34f - 0.18f * r, 0.03f, 0.03f, 0.04f), k->weight = 1; }
        pop(k);
    }
    k->open = true, k->flat = true, k->s.wave = 0.35f, k->s.roll = 0.12f;
}

/* ---- snakes, spiders, dragons and others -------------------------------------------------------------------------------- */

static void snake(Kit *k, const float *a) {      /* 0: a cobra, 1: a coil */
    float c[40][4];
    for (int i = 0; i < 40; i++) {
        float f = (float)i / 39, t = f * (a[0] > 0 ? 24.0f : 15.0f), R = 0.95f - 0.45f * f;
        c[i][0] = R * C(t), c[i][2] = R * S(t), c[i][1] = -1.0f + (a[0] > 0 ? 2.2f : 0.9f) * f, c[i][3] = 0.02f + 0.15f * powf(S(fminf(f * 2, 1) * PI / 2), 0.7f);
    }
    ears(k, 1, 0.3f), tube(k, 40, (const float (*)[4])c);
    push(k), move(k, c[39][0], c[39][1], c[39][2]);
    { static const float q[5][4] = { { 0, 0, 0, 0.17f }, { -0.3f, 0.45f, 0.05f, 0.17f }, { -0.45f, 0.95f, 0.1f, 0.15f }, { -0.35f, 1.35f, 0.25f, 0.13f }, { -0.35f, 1.5f, 0.5f, 0.10f } }; ears(k, 0.3f, 0), tube(k, 5, q); }
    move(k, -0.38f, 1.0f, 0.14f);
    if (a[0] == 0) { push(k), grow(k, 1, 1, 0.3f), ears(k, 0, 0.6f), ball(k, 0, 0, 0, 0.42f, 0.55f, 0.3f), pop(k); }
    move(k, 0.03f, 0.5f, 0.35f), ears(k, 0, 0.4f), ball(k, 0, 0, 0, 0.16f, 0.11f, 0.24f);
    k->mirror = false, k->weight = 3, ears(k, 1, 1), ball(k, 0.1f, 0.06f, 0.1f, 0.035f, 0.035f, 0.035f), ball(k, -0.1f, 0.06f, 0.1f, 0.035f, 0.035f, 0.035f);
    rod(k, 0, -0.02f, 0.2f, 0.06f, -0.03f, 0.5f, 0.010f, 0.003f), rod(k, 0, -0.02f, 0.2f, -0.06f, -0.03f, 0.5f, 0.010f, 0.003f);
    pop(k), k->s.sway = 0.25f, k->pitch = 0.25f;
}
/* arg: which (0 spider, 1 scorpion, 2 crab, 3 ant) */
static void crawler(Kit *k, const float *a) {
    int w = (int)a[0], legs = w == 3 ? 3 : 4;
    k->merge = true;
    ears(k, 0, 0.3f);
    if (w == 2) { push(k), grow(k, 1.1f, 0.42f, 0.75f), ball(k, 0, 0, 0, 0.85f, 0.85f, 0.85f), pop(k); }
    else if (w == 3) ball(k, 0, 0, 0, 0.20f, 0.18f, 0.32f), ball(k, 0, 0.1f, -0.85f, 0.38f, 0.34f, 0.52f), ball(k, 0, 0.05f, 0.55f, 0.28f, 0.24f, 0.26f), rod(k, 0, 0, -0.25f, 0, 0.05f, -0.5f, 0.06f, 0.06f);
    else ball(k, 0, 0, 0.15f, 0.34f, 0.22f, 0.40f), ball(k, 0, w == 0 ? 0.16f : 0, w == 0 ? -0.65f : -0.45f, w == 0 ? 0.50f : 0.32f, w == 0 ? 0.44f : 0.2f, w == 0 ? 0.62f : 0.5f);
    k->mirror = true;
    for (int i = 0; i < legs; i++) {
        float f = (float)i / (float)(legs - 1), t = (0.9f - 1.9f * f), z = w == 2 ? 0.2f - 0.6f * f : 0.40f - 0.55f * f, L = w == 0 ? 1.0f : 0.75f, x0 = w == 2 ? 0.8f : 0.2f;
        const float q[5][4] = { { x0, 0, z, 0.06f }, { x0 + 0.45f * L * C(t), 0.55f * L, z + 0.45f * L * S(t), 0.05f }, { x0 + 0.95f * L * C(t), 0.45f * L, z + 0.95f * L * S(t), 0.04f }, { x0 + 1.25f * L * C(t), -0.15f * L, z + 1.25f * L * S(t), 0.03f }, { x0 + 1.45f * L * C(t), -0.6f * L, z + 1.45f * L * S(t), 0.008f } };
        ears(k, 0.3f, 1), limb(k, (float)(i & 1) * 2, 5, q);
    }
    if (w == 1 || w == 2) {                      /* the claws */
        static const float q[4][4] = { { 0.2f, 0.02f, 0.4f, 0.06f }, { 0.75f, 0.08f, 0.75f, 0.06f }, { 0.75f, 0.1f, 1.15f, 0.07f }, { 0.62f, 0.1f, 1.3f, 0.10f } };
        push(k);
        if (w == 2) move(k, 0.45f, 0.1f, 0);
        ears(k, 0.4f, 0.8f), limb(k, 1, 4, q), move(k, 0.58f, 0.1f, 1.45f), turn(k, 'x', 90), ears(k, 0.7f, 1);
        CUT(0.14f, { { -0.14f, -0.2f }, { 0.12f, -0.2f }, { 0.28f, 0.1f }, { 0.20f, 0.45f }, { 0.10f, 0.55f }, { 0.10f, 0.25f }, { 0.02f, 0.10f }, { -0.05f, 0.28f }, { -0.02f, 0.52f }, { -0.18f, 0.35f }, { -0.24f, 0.05f } });
        pop(k);
    }
    if (w == 3) { TUBE({ { 0.1f, 0.2f, 0.7f, 0.03f }, { 0.35f, 0.5f, 0.85f, 0.02f }, { 0.5f, 0.35f, 1.3f, 0.02f } }); TUBE({ { 0.1f, 0, 0.75f, 0.04f }, { 0.16f, -0.05f, 0.95f, 0.03f }, { 0.02f, -0.07f, 1.05f, 0.01f } }); }
    k->weight = 3, ears(k, 1, 1);
    if (w == 2) rod(k, 0.2f, 0.25f, 0.5f, 0.24f, 0.6f, 0.6f, 0.03f, 0.03f), ball(k, 0.24f, 0.64f, 0.6f, 0.07f, 0.07f, 0.07f);
    else for (int i = 0; i < (w == 3 ? 1 : 3); i++) ball(k, 0.06f + 0.08f * (float)i + (w == 3 ? 0.16f : 0), 0.14f - 0.03f * (float)i, (w == 3 ? 0.68f : 0.48f) - 0.04f * (float)i, 0.045f, 0.045f, 0.045f);
    k->weight = 1, k->mirror = false;
    if (w == 1) { float c[8][4]; for (int i = 0; i < 8; i++) { float t = -0.5f + (float)i * 0.48f; c[i][0] = 0, c[i][1] = 0.72f - 0.78f * C(t), c[i][2] = -0.85f - 0.62f * S(t), c[i][3] = 0.12f - 0.008f * (float)i; } ears(k, 0.4f, 1), limb(k, 1, 8, (const float (*)[4])c); ball(k, 0, c[7][1], c[7][2], 0.14f, 0.14f, 0.14f), rod(k, 0, c[7][1], c[7][2], 0, c[7][1] - 0.35f, c[7][2] + 0.25f, 0.07f, 0.003f); }
    k->s.gait = 0.35f, k->pitch = 0.55f;
}
static void dragon(Kit *k, const float *a) {     /* 0: the long one of the east, 1: with wings */
    if (a[0] == 0) {
        float c[36][4];
        for (int i = 0; i < 36; i++) { float f = (float)i / 35, t = f * 11; c[i][0] = 0.75f * S(t), c[i][1] = 0.55f * S(t * 0.7f + 1) + 0.25f * f, c[i][2] = -2.3f + 4.0f * f, c[i][3] = 0.02f + 0.20f * powf(S(fminf(f * 1.6f, 1) * PI / 2), 0.8f); }
        ears(k, 1, 0), tube(k, 36, (const float (*)[4])c);
        for (int i = 3; i < 35; i++) ears(k, 0.9f, 1), rod(k, c[i][0], c[i][1] + c[i][3] * 0.8f, c[i][2], c[i][0], c[i][1] + c[i][3] + 0.20f, c[i][2] - 0.12f, 0.05f, 0.004f);
        for (int i = 0; i < 4; i++) { const float *q = c[i < 2 ? 14 : 27]; float s = i & 1 ? 1.0f : -1.0f; const float l[4][4] = { { q[0], q[1], q[2], 0.09f }, { q[0] + s * 0.35f, q[1] - 0.2f, q[2] - 0.1f, 0.07f }, { q[0] + s * 0.45f, q[1] - 0.5f, q[2] + 0.1f, 0.05f }, { q[0] + s * 0.5f, q[1] - 0.6f, q[2] + 0.35f, 0.01f } }; ears(k, 0.4f, 1), limb(k, (float)i, 4, l); }
        move(k, c[35][0], c[35][1] + 0.05f, c[35][2] + 0.1f), k->s.swim = 0.3f;
    } else {
        k->merge = true, ears(k, 0, 0.5f), TUBE({ { 0, -0.5f, -2.3f, 0.01f }, { 0, -0.45f, -1.6f, 0.07f }, { 0, -0.15f, -0.9f, 0.16f }, { 0, 0, -0.3f, 0.32f }, { 0, 0.1f, 0.25f, 0.34f }, { 0, 0.45f, 0.7f, 0.18f }, { 0, 0.85f, 0.9f, 0.13f }, { 0, 1.0f, 1.2f, 0.14f } });
        for (int i = 0; i < 16; i++) { float f = (float)i / 15, z = -1.9f + 2.6f * f, y = -0.45f + 0.95f * powf(f, 1.4f); ears(k, 1, 1), rod(k, 0, y + 0.1f + 0.2f * S(f * PI), z, 0, y + 0.28f + 0.3f * S(f * PI), z - 0.12f, 0.06f, 0.004f); }
        k->mirror = true;
        push(k), move(k, 0.2f, 0.3f, 0.25f), wing_sheet(k, 2.1f, 1.25f, 0.9f);
        for (int i = 0; i < 4; i++) { float u = 0.35f + 0.21f * (float)i; rod(k, 0.5f, 0.35f, 0.1f, u * 2.1f, 0.9f * S(u * 2) * 0.45f, -0.55f * u * u * 1.25f - 0.7f * (1 - u), 0.03f, 0.006f); }
        pop(k);
        for (int i = 0; i < 2; i++) { float z = i ? 0.3f : -0.45f; const float l[4][4] = { { 0.2f, -0.05f, z, 0.17f }, { 0.35f, -0.4f, z + 0.12f, 0.10f }, { 0.33f, -0.75f, z - 0.08f, 0.06f }, { 0.35f, -0.85f, z + 0.2f, 0.02f } }; limb(k, (float)i * 2, 4, l); }
        k->mirror = false, move(k, 0, 1.02f, 1.25f), k->s.flap = 0.5f, k->s.gait = 0.15f;
    }
    ears(k, 0, 0.3f), ball(k, 0, 0, 0.05f, 0.20f, 0.18f, 0.26f), rod(k, 0, 0, 0.2f, 0, -0.03f, 0.62f, 0.15f, 0.09f), rod(k, 0, -0.12f, 0.15f, 0, -0.24f, 0.55f, 0.08f, 0.05f);
    k->mirror = false;
    for (int s = -1; s < 2; s += 2) {
        float x = (float)s;
        const float horn[3][4] = { { x * 0.1f, 0.14f, -0.05f, 0.05f }, { x * 0.2f, 0.4f, -0.3f, 0.035f }, { x * 0.22f, 0.5f, -0.65f, 0.005f } }, beard[4][4] = { { x * 0.08f, -0.05f, 0.58f, 0.02f }, { x * 0.35f, -0.1f, 0.75f, 0.015f }, { x * 0.55f, -0.35f, 0.5f, 0.012f }, { x * 0.7f, -0.3f, 0.1f, 0.004f } };
        ears(k, 0.6f, 1), tube(k, 3, horn), limb(k, 1, 4, beard), k->weight = 4, ears(k, 1, 1), ball(k, x * 0.13f, 0.08f, 0.18f, 0.045f, 0.04f, 0.05f), k->weight = 1;
    }
    k->s.wave = 0.12f, k->pitch = 0.3f, k->size = 2.05f;
}
static void snail(Kit *k, const float *a) {
    (void)a, k->merge = true;
    ears(k, 0.5f, 0.9f), TUBE({ { 0, -0.55f, -1.2f, 0.03f }, { 0, -0.5f, -0.6f, 0.18f }, { 0, -0.45f, 0.1f, 0.24f }, { 0, -0.3f, 0.7f, 0.22f }, { 0, 0.05f, 1.05f, 0.19f }, { 0, 0.15f, 1.2f, 0.12f } });
    float c[48][4];
    for (int i = 0; i < 48; i++) { float t = (float)i * 0.42f, r = 0.80f * expf(-t * 0.13f); c[i][0] = 0.14f * (float)i / 47, c[i][1] = 0.38f + r * S(t - 1.3f), c[i][2] = -0.15f + r * C(t - 1.3f), c[i][3] = r * 0.40f; }
    ears(k, 0, 1), tube(k, 48, (const float (*)[4])c);
    k->mirror = true, ears(k, 0.9f, 1), rod(k, 0.08f, 0.25f, 1.1f, 0.22f, 0.75f, 1.3f, 0.035f, 0.02f), ball(k, 0.22f, 0.78f, 1.3f, 0.055f, 0.055f, 0.055f), rod(k, 0.07f, 0.08f, 1.25f, 0.14f, 0.1f, 1.5f, 0.025f, 0.01f);
    k->s.beat = 0.08f, k->pitch = 0.12f;
}
static void rex(Kit *k, const float *a) {
    (void)a, k->merge = true;
    ears(k, 0, 0.5f), TUBE({ { 0, 0.05f, -2.2f, 0.01f }, { 0, 0.05f, -1.5f, 0.11f }, { 0, 0.1f, -0.8f, 0.24f }, { 0, 0.15f, -0.15f, 0.42f }, { 0, 0.4f, 0.45f, 0.36f }, { 0, 0.85f, 0.75f, 0.22f }, { 0, 1.1f, 0.95f, 0.23f } });
    ears(k, 0.4f, 0.7f), ball(k, 0, 1.15f, 1.1f, 0.26f, 0.27f, 0.32f);
    { static const float q[2][3][4] = { { { 0, 1.18f, 1.2f, 0.22f }, { 0, 1.14f, 1.6f, 0.17f }, { 0, 1.1f, 1.85f, 0.10f } }, { { 0, 0.98f, 1.1f, 0.14f }, { 0, 0.78f, 1.45f, 0.11f }, { 0, 0.72f, 1.7f, 0.06f } } }; tube(k, 3, q[0]), tube(k, 3, q[1]); }
    k->mirror = true;
    for (int i = 0; i < 7; i++) ears(k, 1, 1), rod(k, 0.12f, 1.02f, 1.35f + 0.07f * (float)i, 0.11f, 0.90f, 1.36f + 0.07f * (float)i, 0.022f, 0.002f);
    k->weight = 3, ball(k, 0.2f, 1.26f, 1.2f, 0.045f, 0.045f, 0.045f), k->weight = 1;
    { static const float q[2][6][4] = { { { 0.26f, 0.1f, -0.15f, 0.30f }, { 0.34f, -0.35f, 0.15f, 0.20f }, { 0.34f, -0.75f, -0.18f, 0.11f }, { 0.34f, -1.1f, 0, 0.09f }, { 0.34f, -1.18f, 0.2f, 0.09f }, { 0.34f, -1.2f, 0.42f, 0.03f } }, { { 0.2f, 0.35f, 0.65f, 0.07f }, { 0.28f, 0.15f, 0.78f, 0.05f }, { 0.26f, 0.15f, 0.95f, 0.03f }, { 0.24f, 0.12f, 1.02f, 0.01f } } }; ears(k, 0.3f, 1), limb(k, 0, 6, q[0]), limb(k, 1, 4, q[1]); }
    k->mirror = false, k->s.gait = 0.2f, k->s.beat = 0.06f, k->s.swim = 0.06f;
}
/* arg: 0 a penguin, 1 an owl, 2 a duck, 3 a teddy bear, 4 a ghost */
static void toy(Kit *k, const float *a) {
    int w = (int)a[0];
    ears(k, 0, 0.4f);
    if (w == 4) {
        k->soft = true;
        LATHE({ { 0, 1.5f }, { 0.35f, 1.42f }, { 0.68f, 1.15f }, { 0.85f, 0.7f }, { 0.88f, 0 }, { 0.92f, -0.8f }, { 1.0f, -1.3f } });
        for (int i = 0; i < 9; i++) { float t = (float)i / 9 * TAU; ears(k, 0.5f, 1), rod(k, 0.9f * C(t), -1.2f, 0.9f * S(t), 0.95f * C(t), -1.65f, 0.95f * S(t), 0.26f, 0.05f); }
        k->mirror = true, k->weight = 4, ears(k, 1, 1), ball(k, 0.3f, 0.75f, 0.76f, 0.15f, 0.22f, 0.08f), k->weight = 1;
        TUBE({ { 0.8f, 0.2f, 0.1f, 0.2f }, { 1.2f, 0.3f, 0.35f, 0.15f }, { 1.4f, 0.55f, 0.5f, 0.05f } });
        k->s.sway = 0.35f, k->s.beat = 0.08f;
        return;
    }
    if (w == 3) ball(k, 0, -0.3f, 0, 0.72f, 0.82f, 0.62f), ball(k, 0, 0.85f, 0.05f, 0.62f, 0.56f, 0.55f), ears(k, 0.5f, 0.7f), ball(k, 0, 0.70f, 0.5f, 0.26f, 0.20f, 0.2f);
    else if (w == 2) { ball(k, 0, -0.3f, -0.1f, 0.72f, 0.60f, 1.0f), ball(k, 0, 0.55f, 0.55f, 0.46f, 0.46f, 0.46f), rod(k, 0, -0.1f, -0.8f, 0, 0.25f, -1.35f, 0.3f, 0.03f); ears(k, 0.9f, 1), push(k), move(k, 0, 0.48f, 1.05f), grow(k, 1.3f, 0.4f, 1), ball(k, 0, 0, 0, 0.18f, 0.18f, 0.24f), pop(k); }
    else ball(k, 0, -0.15f, 0, 0.66f, 1.05f, 0.58f), ball(k, 0, 1.0f, 0.06f, w == 1 ? 0.60f : 0.42f, w == 1 ? 0.48f : 0.42f, 0.44f), ears(k, 0.9f, 1), rod(k, 0, w == 1 ? 0.95f : 1.0f, 0.42f, 0, w == 1 ? 0.75f : 0.95f, w == 1 ? 0.6f : 0.85f, 0.10f, 0.004f);
    k->mirror = true;
    k->weight = 3, ears(k, 1, 1);
    if (w == 1) ring(k, 0.24f, 1.04f, 0.47f, 0.20f, 0.03f, 'z'), ball(k, 0.24f, 1.04f, 0.45f, 0.09f, 0.09f, 0.06f);
    else ball(k, w == 3 ? 0.22f : 0.17f, w == 2 ? 0.7f : w == 3 ? 0.98f : 1.1f, w == 2 ? 0.94f : w == 3 ? 0.55f : 0.42f, 0.055f, 0.055f, 0.05f);
    k->weight = 1, ears(k, 0.5f, 1);
    if (w == 3) { ball(k, 0.48f, 1.32f, 0, 0.22f, 0.22f, 0.12f), ball(k, 0.48f, -0.95f, 0.42f, 0.28f, 0.26f, 0.48f); { static const float q[3][4] = { { 0.55f, 0.2f, 0.1f, 0.24f }, { 0.95f, 0, 0.3f, 0.22f }, { 1.1f, -0.1f, 0.5f, 0.2f } }; limb(k, 0, 3, q); } }
    else if (w != 2) { static const float q[4][4] = { { 0.5f, 0.55f, 0, 0.14f }, { 0.85f, 0.1f, 0, 0.13f }, { 0.95f, -0.35f, 0, 0.09f }, { 0.92f, -0.65f, 0, 0.02f } }; push(k), grow(k, 1, 1, 1.5f), limb(k, 0, 4, q), pop(k); ball(k, 0.28f, -1.18f, 0.22f, 0.22f, 0.07f, 0.34f); if (w == 1) rod(k, 0.35f, 1.3f, 0.1f, 0.52f, 1.75f, 0.05f, 0.16f, 0.004f); }
    else ball(k, 0.66f, -0.2f, -0.2f, 0.14f, 0.34f, 0.62f);
    k->mirror = false, k->s.beat = 0.14f, k->s.wave = 0.25f, k->pitch = 0.1f;
    if (w == 1) for (int i = 0; i < 26; i++) { float t = (float)(i % 7 - 3) * 0.2f, y = 0.45f - 0.22f * (float)(i / 7) ; push(k), turn(k, 'y', t * 57), ears(k, 0.6f, 1), rod(k, 0, y, 0.52f, 0, y - 0.16f, 0.60f, 0.05f, 0.006f), pop(k); }
}

/* ---- people ------------------------------------------------------------------------------------------------------------ */

/* One person: elbows, hands, knees and feet (left and right), and the lean. */
typedef struct Pose { float e[2][3], h[2][3], k[2][3], f[2][3]; float lean, head; } Pose;
static const Pose POSE[] = {
    { { { -0.55f, 0.62f, 0 }, { 0.55f, 0.62f, 0 } }, { { -0.62f, 0.12f, 0.12f }, { 0.62f, 0.12f, 0.12f } }, { { -0.20f, -0.75f, 0.03f }, { 0.20f, -0.75f, 0.03f } }, { { -0.22f, -1.5f, 0 }, { 0.22f, -1.5f, 0 } }, 0, 0 },           /* stands */
    { { { -0.72f, 1.25f, 0 }, { 0.70f, 0.80f, 0.1f } }, { { -0.55f, 1.85f, 0.1f }, { 1.20f, 1.05f, 0.1f } }, { { -0.12f, -0.75f, 0 }, { 0.65f, -0.35f, 0.25f } }, { { -0.10f, -1.5f, 0 }, { 0.16f, -0.72f, 0.1f } }, 0.10f, 0.1f },       /* dances */
    { { { -0.45f, 0.60f, -0.35f }, { 0.45f, 0.65f, 0.25f } }, { { -0.30f, 0.45f, -0.75f }, { 0.30f, 0.95f, 0.65f } }, { { -0.16f, -0.45f, 0.62f }, { 0.16f, -0.70f, -0.22f } }, { { -0.16f, -1.05f, 0.25f }, { 0.16f, -0.95f, -0.95f } }, 0.28f, 0 },   /* runs */
    { { { -0.62f, 0.55f, 0.12f }, { 0.62f, 0.55f, 0.12f } }, { { -0.72f, 0.02f, 0.42f }, { 0.72f, 0.02f, 0.42f } }, { { -0.85f, -0.25f, 0.45f }, { 0.85f, -0.25f, 0.45f } }, { { 0.25f, -0.35f, 0.70f }, { -0.25f, -0.35f, 0.62f } }, 0, 0 },          /* sits and thinks */
    { { { -0.55f, 0.75f, 0.45f }, { 0.50f, 1.05f, 0.45f } }, { { -0.28f, 1.15f, 0.65f }, { 0.35f, 1.15f, 1.15f } }, { { -0.40f, -0.70f, 0.32f }, { 0.35f, -0.75f, -0.25f } }, { { -0.38f, -1.45f, 0.15f }, { 0.42f, -1.45f, -0.55f } }, 0.15f, 0 },     /* boxes */
    { { { -0.75f, 1.05f, 0 }, { 0.75f, 1.05f, 0 } }, { { -1.35f, 1.15f, 0 }, { 1.35f, 1.15f, 0 } }, { { -0.14f, -0.75f, 0.05f }, { 0.14f, -0.75f, 0.05f } }, { { -0.10f, -1.5f, -0.05f }, { 0.10f, -1.5f, -0.05f } }, 0, 0 },                 /* arms wide */
    { { { -0.60f, 1.45f, 0.05f }, { 0.60f, 1.45f, 0.05f } }, { { -0.48f, 2.05f, 0.1f }, { 0.48f, 2.05f, 0.1f } }, { { -0.35f, -0.55f, 0.35f }, { 0.35f, -0.55f, 0.35f } }, { { -0.42f, -1.1f, -0.15f }, { 0.42f, -1.1f, -0.15f } }, -0.06f, -0.1f },   /* jumps */
};
static void person(Kit *k, const float *a) {     /* arg: the pose, what it has, how wide */
    const Pose *q = &POSE[(int)a[0]];
    int w = (int)a[1];
    float fat = a[2] > 0 ? a[2] : 1, l = q->lean;
    V neck = v3(0, 1.12f, l * 1.1f), hip = v3(0, 0, 0);
    const float body[6][4] = { { 0, -0.08f, 0, 0.20f * fat }, { 0, 0.12f, l * 0.1f, 0.21f * fat }, { 0, 0.42f, l * 0.4f, 0.20f * fat }, { 0, 0.78f, l * 0.78f, 0.25f * fat }, { 0, 1.0f, l, 0.20f * fat }, { 0, 1.15f, neck.z, 0.09f * fat } };
    k->merge = true, push(k), grow(k, 1.15f, 1, 0.8f), ears(k, 0, 0.3f), tube(k, 6, body), pop(k);
    ears(k, 0.3f, 0.5f), rod(k, 0, neck.y, neck.z, 0, 1.3f, neck.z + 0.02f, 0.08f * fat, 0.08f * fat), ball(k, 0, 1.47f, neck.z + 0.05f + q->head, 0.17f * (w == 3 ? 1.6f : 1), 0.215f * (w == 3 ? 1.4f : 1), 0.19f * (w == 3 ? 1.6f : 1));
    for (int i = 0; i < 2; i++) {
        float x = i ? 1.0f : -1.0f;
        const float arm[5][4] = { { x * 0.27f * fat, 1.02f, l * 1.02f, 0.105f * fat }, { (x * 0.27f + q->e[i][0]) / 2, (1.02f + q->e[i][1]) / 2, (l + q->e[i][2]) / 2, 0.085f * fat }, { q->e[i][0], q->e[i][1], q->e[i][2], 0.065f * fat }, { (q->e[i][0] + q->h[i][0]) / 2, (q->e[i][1] + q->h[i][1]) / 2, (q->e[i][2] + q->h[i][2]) / 2, 0.062f * fat }, { q->h[i][0], q->h[i][1], q->h[i][2], 0.042f * fat } };
        const float leg[6][4] = { { x * 0.13f * fat, hip.y - 0.05f, hip.z, 0.165f * fat }, { (x * 0.13f + q->k[i][0]) / 2, (hip.y + q->k[i][1]) / 2, (hip.z + q->k[i][2]) / 2, 0.135f * fat }, { q->k[i][0], q->k[i][1], q->k[i][2], 0.092f * fat }, { q->k[i][0] * 0.6f + q->f[i][0] * 0.4f, q->k[i][1] * 0.6f + q->f[i][1] * 0.4f, q->k[i][2] * 0.6f + q->f[i][2] * 0.4f - 0.02f, 0.092f * fat }, { q->f[i][0], q->f[i][1], q->f[i][2], 0.052f * fat }, { q->f[i][0], q->f[i][1] - 0.06f, q->f[i][2] + 0.22f, 0.04f * fat } };
        ears(k, 0.2f, 1), limb(k, (float)i * 2, 5, arm), ball(k, q->h[i][0], q->h[i][1], q->h[i][2], 0.065f * fat, 0.085f * fat, 0.065f * fat);
        limb(k, (float)(1 - i) * 2 + 1, 6, leg);
    }
    k->merge = false;
    if (w == 1) { k->mirror = true, push(k), move(k, 0.08f, 0.85f, -0.16f), turn(k, 'x', -70), feathers(k, 1.9f, 0.85f, 0.8f, 17), pop(k), k->mirror = false; ears(k, 1, 1), ring(k, 0, 1.88f, neck.z + 0.05f, 0.22f, 0.02f, 'y'); k->s.flap = 0.3f; }
    if (w == 2) { ears(k, 0.8f, 1), k->weight = 1.5f; for (int i = 0; i < 26; i++) { float t = (float)i / 26 * TAU; const float c[4][4] = { { 0.2f * C(t), 0.05f, 0.18f * S(t), 0.02f }, { 0.5f * C(t), -0.2f, 0.5f * S(t), 0.02f }, { 0.9f * C(t + 0.1f), -0.42f, 0.9f * S(t + 0.1f), 0.018f }, { 1.05f * C(t + 0.2f), -0.55f, 1.05f * S(t + 0.2f), 0.008f } }; limb(k, (float)(i % 4), 4, c); } k->weight = 1; }
    if (w == 3) { ears(k, 0.9f, 1), ring(k, 0, 1.3f, neck.z + 0.04f, 0.22f, 0.035f, 'y'), box(k, 0, 0.72f, -0.36f, 0.26f, 0.36f, 0.13f); push(k), move(k, 0, 1.5f, neck.z + 0.2f), ball(k, 0, 0, 0, 0.2f, 0.17f, 0.14f), pop(k); }
    if (w == 4) { ears(k, 0.6f, 1), rod(k, 0.3f, 1.1f, 1.15f, 0.42f, 1.25f, 2.6f, 0.03f, 0.005f), ring(k, 0.3f, 1.12f, 1.2f, 0.11f, 0.02f, 'z'); }
    if (w == 5) for (int i = 0; i < 40; i++) { float t = (float)i * 2.4f, y = 1.55f - 0.1f * (float)(i % 4); const float c[4][4] = { { 0.13f * C(t), y, neck.z + 0.05f - 0.1f, 0.02f }, { 0.25f * C(t), y - 0.05f, neck.z - 0.25f, 0.02f }, { 0.35f * C(t), y - 0.35f, neck.z - 0.5f, 0.016f }, { 0.4f * C(t), y - 0.7f, neck.z - 0.6f, 0.005f } }; ears(k, 0.5f, 1), limb(k, (float)(i % 4), 4, c); }
    k->s.wave = 0.16f, k->s.beat = 0.05f, k->s.sway = 0.08f, k->s.push = 0.14f, k->pitch = 0.05f;
    if ((int)a[0] == 2) k->s.gait = 0.3f;
}
static void skull(Kit *k, const float *a) {
    (void)a;
    ears(k, 0, 0.5f);
    k->mirror = false, ball(k, 0, 0.55f, -0.12f, 0.80f, 0.78f, 0.95f);
    push(k), move(k, 0, 0.1f, 0.42f), grow(k, 1, 1, 0.9f), LATHE({ { 0.58f, 0.35f }, { 0.66f, 0.1f }, { 0.55f, -0.15f }, { 0.40f, -0.38f }, { 0.36f, -0.52f } }), pop(k);
    k->mirror = true, k->open = true;
    ears(k, 1, 1), k->weight = 2.2f, ring(k, 0.30f, 0.33f, 0.80f, 0.20f, 0.05f, 'z');
    k->weight = 1.4f, ears(k, 0.6f, 0.9f), TUBE({ { 0.42f, 0.12f, 0.82f, 0.09f }, { 0.68f, 0.14f, 0.55f, 0.08f }, { 0.78f, 0.22f, 0.1f, 0.06f } });
    TUBE({ { 0.08f, 0.56f, 0.86f, 0.05f }, { 0.32f, 0.62f, 0.84f, 0.07f }, { 0.58f, 0.48f, 0.66f, 0.05f } });
    TUBE({ { 0, -0.92f, 0.72f, 0.11f }, { 0.28f, -0.88f, 0.62f, 0.11f }, { 0.52f, -0.62f, 0.22f, 0.10f }, { 0.62f, -0.15f, -0.02f, 0.08f } });
    k->weight = 2.6f, ears(k, 1, 1), TUBE({ { 0, 0.28f, 0.98f, 0.03f }, { 0.10f, 0.02f, 0.96f, 0.035f }, { 0.07f, -0.06f, 0.94f, 0.02f } });
    for (int i = 0; i < 5; i++) { float t = 0.06f + 0.11f * (float)i, z = 0.84f - 0.10f * (float)(i * i) * 0.22f; ball(k, t * 0.95f, -0.46f, z, 0.050f, 0.085f, 0.045f), ball(k, t * 0.9f, -0.68f, z - 0.04f, 0.045f, 0.080f, 0.045f); }
    k->weight = 1, k->s.beat = 0.16f, k->s.push = 0.2f, k->pitch = 0.05f, k->flat = true;
    /* the eyes and the nose are holes: no points there */
    k->mirror = false;
}
static V brain_half(float u, float v, const float *a) {
    (void)a;
    float t = v * PI, s = (u - 0.5f) * PI, x = S(t) * C(s), y = C(t), z = S(t) * S(s), f = 1 + 0.10f * fabsf(S(9 * kit_noise(x * 2.2f + 3, y * 2.2f, z * 2.2f) * 2.2f));
    return v3((0.05f + 0.78f * x) * f, (y * 0.82f + 0.08f * z) * f, z * 1.15f * f);
}
static void brain(Kit *k, const float *a) {
    k->mirror = true, ears(k, 0, 1), sheet(k, brain_half, a);
    push(k), move(k, 0.28f, -0.62f, -0.75f), ears(k, 0.8f, 1), ball(k, 0, 0, 0, 0.42f, 0.28f, 0.34f), pop(k);
    k->mirror = false, rod(k, 0, -0.5f, -0.35f, 0, -1.35f, -0.55f, 0.18f, 0.10f);
    k->s.pulse = 2.2f, k->s.push = 0.16f, k->pitch = 0.3f;
}
static void eye(Kit *k, const float *a) {
    (void)a;
    ears(k, 0.7f, 1), ball(k, 0, 0, 0, 1.2f, 1.2f, 1.2f), k->open = true;
    for (int i = 0; i < 90; i++) { float t = (float)i / 90 * TAU, w = 0.04f * S((float)i * 5); ears(k, 0.1f, 0.5f), k->weight = 1.6f; const float c[3][4] = { { 0.26f * C(t), 0.26f * S(t), 1.22f, 0.012f }, { 0.42f * C(t + w), 0.42f * S(t + w), 1.20f, 0.016f }, { 0.60f * C(t), 0.60f * S(t), 1.10f, 0.010f } }; tube(k, 3, c); }
    ears(k, 0, 0), k->weight = 3, ring(k, 0, 0, 1.2f, 0.25f, 0.02f, 'z'), ring(k, 0, 0, 1.08f, 0.62f, 0.02f, 'z'), k->weight = 1.5f;
    for (int i = 0; i < 26; i++) { float t = (float)i * 2.4f, c[5][4]; for (int j = 0; j < 5; j++) { float f = 0.62f + 0.42f * (float)j, q = t + 0.25f * S((float)j * 2 + (float)i); c[j][0] = 1.22f * S(f) * C(q), c[j][1] = 1.22f * S(f) * S(q), c[j][2] = 1.22f * C(f), c[j][3] = 0.006f + 0.005f * (float)j; } ears(k, 1, 0.3f), tube(k, 5, (const float (*)[4])c); }
    TUBE({ { 0, 0, -1.15f, 0.25f }, { 0.1f, 0.05f, -1.6f, 0.18f }, { 0.05f, 0.2f, -2.2f, 0.12f } });
    k->s.beat = 0.10f, k->pitch = 0.05f, k->flat = true;
}
static void hand(Kit *k, const float *a) {       /* 0: open, 1: the sign of rock, 2: peace */
    static const float BASE[5][3] = { { -0.42f, -0.35f, 62 }, { -0.36f, 0.35f, 12 }, { -0.12f, 0.42f, 3 }, { 0.13f, 0.38f, -6 }, { 0.36f, 0.26f, -16 } }, LEN[5] = { 0.72f, 0.92f, 1.05f, 0.95f, 0.72f };
    int w = (int)a[0];
    k->merge = true, push(k), grow(k, 1, 1, 0.42f), ears(k, 0, 0.3f), TUBE({ { 0, -1.5f, 0, 0.30f }, { 0, -0.95f, 0, 0.30f }, { 0, -0.45f, 0, 0.47f }, { 0, 0.05f, 0, 0.52f }, { 0, 0.34f, 0, 0.42f } }), pop(k);
    for (int i = 0; i < 5; i++) {
        bool bent = w == 1 ? i == 2 || i == 3 : w == 2 ? i == 0 || i > 2 : false;
        float l = LEN[i], r = i ? 0.105f : 0.125f;
        push(k), move(k, BASE[i][0], BASE[i][1], 0), turn(k, 'z', BASE[i][2] * (bent ? 0.3f : 1));
        const float straight[4][4] = { { 0, -0.1f, 0, r * 1.15f }, { 0, l * 0.4f, 0.03f, r }, { 0, l * 0.75f, 0.05f, r * 0.92f }, { 0, l, 0.03f, r * 0.72f } }, folded[5][4] = { { 0, -0.05f, 0, r * 1.15f }, { 0, l * 0.32f, 0.12f, r }, { 0, l * 0.22f, 0.36f, r }, { 0, -l * 0.1f, 0.38f, r * 0.9f }, { 0, -l * 0.25f, 0.24f, r * 0.75f } };
        ears(k, 0.2f, 1);
        if (bent) tube(k, 5, folded); else limb(k, (float)(i % 4), 4, straight), ball(k, 0, l, 0.03f, r * 0.72f, r * 0.8f, r * 0.72f);
        pop(k);
    }
    k->s.wave = 0.14f, k->s.beat = 0.08f, k->flat = true, k->pitch = 0.05f;
}
static V face_sheet(float u, float v, const float *a) {       /* a mask: an oval */
    float R = sqrtf(u), x = R * C(v * TAU), y = R * S(v * TAU), z = sqrtf(fmaxf(1.15f - x * x * 0.85f - y * y * 0.55f, 0)), ax = fabsf(x);
#define BUMP(px, py, sx, sy) expf(-((ax - (px)) * (ax - (px)) / ((sx) * (sx)) + (y - (py)) * (y - (py)) / ((sy) * (sy))))
    z += 0.34f * BUMP(0, -0.02f, 0.10f, 0.22f) + 0.13f * BUMP(0, -0.16f, 0.17f, 0.07f) - 0.17f * BUMP(0.34f, 0.17f, 0.17f, 0.10f) + 0.07f * BUMP(0.34f, 0.16f, 0.10f, 0.05f) + 0.09f * BUMP(0.34f, 0.36f, 0.22f, 0.05f)
       + 0.11f * BUMP(0, -0.40f, 0.17f, 0.035f) + 0.10f * BUMP(0, -0.51f, 0.14f, 0.045f) - 0.05f * BUMP(0, -0.455f, 0.2f, 0.018f) + 0.10f * BUMP(0, -0.78f, 0.16f, 0.12f) + 0.05f * BUMP(0.5f, -0.1f, 0.15f, 0.15f);
    if (a[0] > 0) z += 0.06f * BUMP(0.34f, 0.17f, 0.03f, 0.03f);
    return v3(x * 0.98f * (1 - 0.18f * (y < 0 ? y * y : 0)), y * 1.3f, z * 0.95f);
}
static void face(Kit *k, const float *a) { ears(k, -1, -1), sheet(k, face_sheet, a); k->s.push = 0.18f, k->s.beat = 0.06f, k->flat = true, k->pitch = 0.05f; for (int i = 0; i < 1; i++) k->s.pulse = 0.6f; }
static void ribs(Kit *k, const float *a) {
    (void)a;
    for (int i = 0; i < 17; i++) ears(k, 0, 0), ball(k, 0, 1.3f - 0.17f * (float)i, -0.35f + 0.10f * S((float)i * 0.4f), 0.11f, 0.065f, 0.10f);
    k->mirror = true;
    for (int i = 0; i < 10; i++) { float w = 0.45f + 0.42f * S(0.5f + (float)i * 0.25f), y = 1.15f - 0.17f * (float)i, d = i > 6 ? 0.55f : 1; const float c[5][4] = { { 0.08f, y, -0.3f, 0.035f }, { w * 0.75f, y + 0.02f, -0.4f, 0.04f }, { w, y - 0.14f, 0.02f, 0.04f }, { w * 0.75f * d, y - 0.28f, 0.42f * d, 0.035f }, { 0.1f / d, y - 0.30f + 0.1f * d, 0.55f * d, 0.03f } }; ears(k, 0.1f, 1), tube(k, 5, c); }
    ears(k, 0.5f, 0.5f), TUBE({ { 0.03f, 1.05f, 0.42f, 0.05f }, { 0.5f, 1.15f, 0.2f, 0.045f }, { 0.95f, 1.2f, -0.15f, 0.05f } });
    TUBE({ { 0.12f, -1.3f, -0.3f, 0.12f }, { 0.5f, -1.15f, -0.2f, 0.10f }, { 0.68f, -1.3f, 0.05f, 0.08f }, { 0.4f, -1.6f, 0.15f, 0.08f }, { 0.05f, -1.65f, 0.2f, 0.06f } });
    k->mirror = false, rod(k, 0, 1.05f, 0.48f, 0, 0.05f, 0.58f, 0.07f, 0.05f);
    k->weight = 2, ears(k, 0, 0), ball(k, 0.08f, 0.55f, 0.12f, 0.20f, 0.26f, 0.18f), k->weight = 1;
    k->s.beat = 0.10f, k->s.push = 0.2f, k->pitch = 0.1f;
}

/* ---- plants ------------------------------------------------------------------------------------------------------------- */

static V petal(float u, float v, const float *a) {   /* length, width, how it bends out, point */
    float w = a[1] * powf(S(powf(u, a[3]) * PI * 0.97f + 0.02f), 0.7f), x = (v - 0.5f) * 2, t = a[2] * u * u;
    return v3(x * w, u * a[0] * C(t) + 0.10f * x * x * w, u * a[0] * S(t) - 0.28f * x * x * w + a[4] * S(u * 12) * 0.05f);
}
/* arg: rows, petals in a row, length, width, the angle inside, the angle outside, bend, point */
static void flower(Kit *k, const float *a) {
    int rows = (int)a[0], n = (int)a[1];
    for (int r = 0; r < rows; r++) {
        float f = rows > 1 ? (float)r / (float)(rows - 1) : 1;
        for (int i = 0; i < n; i++) {
            const float q[8] = { a[2] * (0.45f + 0.55f * f), a[3] * (0.5f + 0.5f * f), a[6], a[7], 1 };
            push(k), turn(k, 'y', ((float)i + (float)r * 0.5f) * 360 / (float)n + (float)r * 7), turn(k, 'x', a[4] + (a[5] - a[4]) * f), move(k, 0, 0.06f, 0);
            ears(k, 0.1f + 0.4f * f, 0.4f + 0.6f * f), sheet(k, petal, q);
            pop(k);
        }
    }
    ears(k, 0, 0.2f);
    for (int i = 0; i < 18; i++) { float t = (float)i * 2.4f, R = 0.045f * sqrtf((float)i); rod(k, R * C(t) * 0.5f, 0, R * S(t) * 0.5f, R * C(t) * 1.6f, 0.34f * a[2], R * S(t) * 1.6f, 0.012f, 0.008f), ball(k, R * C(t) * 1.6f, 0.35f * a[2], R * S(t) * 1.6f, 0.03f, 0.03f, 0.03f); }
    k->open = true, k->s.beat = 0.14f, k->s.push = 0.3f, k->pitch = 0.65f, k->s.pulse = 0.6f;
}
static void stem_leaf(Kit *k, float y, float turned, float len) { const float q[8] = { len, len * 0.22f, 1.0f, 0.8f, 0 }; push(k), move(k, 0, y, 0), turn(k, 'y', turned), turn(k, 'x', 48), ears(k, 0.5f, 0.9f), sheet(k, petal, q), pop(k); }
/* a: where it starts around the middle, how far it goes around, how wide, how high, how far it bends out */
static V rose_leaf(float u, float v, const float *a) {
    float x = v * 2 - 1, t = a[0] + x * a[1], top = 1 - 0.35f * x * x * x * x, y = u * top, R = a[2] * (0.35f + 0.65f * powf(y, 0.6f)) * (1 + 0.10f * x) + a[4] * y * y * y;
    return v3(R * C(t), y * a[3] - a[4] * 0.45f * powf(y, 6) + 0.02f * S(x * 7), R * S(t));
}
static void rose(Kit *k, const float *a) {
    for (int i = 0; i < 22; i++) {
        float f = (float)i / 21;
        const float q[8] = { (float)i * 2.3999f, 1.5f - 0.65f * f, 0.07f + 0.58f * f, 0.95f - 0.28f * f, 0.02f + 0.42f * f * f };
        ears(k, 0.4f * f, 0.25f + 0.6f * f), sheet(k, rose_leaf, q);
    }
    if (a[0] > 0) { ears(k, 0.6f, 1), TUBE({ { 0, 0.02f, 0, 0.05f }, { 0.05f, -0.7f, 0.02f, 0.035f }, { -0.03f, -1.5f, 0.05f, 0.035f }, { 0.08f, -2.2f, 0, 0.03f } }); stem_leaf(k, -0.9f, 30, 0.75f), stem_leaf(k, -1.25f, 200, 0.8f), stem_leaf(k, -1.5f, 110, 0.6f); k->s.sway = 0.25f; }
    k->open = true, k->s.beat = 0.1f, k->pitch = a[0] > 0 ? 0.3f : 0.8f;
}
static void sunflower(Kit *k, const float *a) {
    int seeds = 520;
    k->open = true;
    for (int i = 0; i < seeds; i++) { float t = (float)i * 2.399963f, r = 0.030f * sqrtf((float)i), e = (float)i / (float)seeds; ears(k, e * 0.5f, e * 0.5f), ball(k, r * C(t), r * S(t), 0.16f - 0.25f * r * r, 0.020f, 0.020f, 0.035f); }
    for (int i = 0; i < 34; i++) { const float q[8] = { 0.75f + 0.1f * (float)(i % 3), 0.13f, 0.5f, 0.8f, 1 }; push(k), turn(k, 'z', (float)i * 137.5f), move(k, 0, 0.62f, -0.05f * (float)(i % 3)), turn(k, 'x', 8 + 9 * (float)(i % 3)), ears(k, 0.6f, 1), sheet(k, petal, q), pop(k); }
    if (a[0] > 0) { push(k), ears(k, 0.5f, 0.9f), TUBE({ { 0, -0.6f, -0.1f, 0.06f }, { 0, -1.4f, -0.15f, 0.055f }, { 0.05f, -2.4f, -0.05f, 0.05f } }), stem_leaf(k, -1.6f, 80, 0.8f), stem_leaf(k, -1.9f, 260, 0.8f), pop(k); k->s.sway = 0.2f; }
    k->flat = true, k->s.push = 0.35f, k->pitch = 0.05f, k->open = true;
}
static void dandelion(Kit *k, const float *a) {
    int n = (int)a[0];
    for (int i = 0; i < n; i++) {
        float y = 1 - 2 * ((float)i + 0.5f) / (float)n, r = sqrtf(1 - y * y), t = (float)i * 2.399963f;
        V d = v3(r * C(t), y, r * S(t)), u = v_unit(v_cross(d, v3(0.3f, 1, 0.2f))), w = v_cross(d, u);
        ears(k, 0, 0.6f), rod(k, d.x * 0.18f, d.y * 0.18f, d.z * 0.18f, d.x, d.y, d.z, 0.006f, 0.005f);
        for (int j = 0; j < 7; j++) { float p = (float)j / 7 * TAU; V e = v_add(v_mul(d, 1.16f), v_add(v_mul(u, 0.16f * C(p)), v_mul(w, 0.16f * S(p)))); ears(k, 0.6f, 1), rod(k, d.x, d.y, d.z, e.x, e.y, e.z, 0.004f, 0.003f); }
    }
    ears(k, 0, 0), k->weight = 2, ball(k, 0, 0, 0, 0.18f, 0.18f, 0.18f), k->weight = 1;
    if (a[1] > 0) { ears(k, 0.8f, 0.3f), TUBE({ { 0, -0.15f, 0, 0.03f }, { 0.05f, -1.3f, 0, 0.03f }, { 0, -2.3f, 0.05f, 0.035f } }); k->s.sway = 0.3f; }
    k->s.push = 0.6f, k->open = true;
}
/* arg: 0 cherry, 1 pine, 2 palm, 3 bonsai, 4 willow, 5 baobab */
static void real_tree(Kit *k, const float *a) {
    int w = (int)a[0];
    k->open = true, k->s.sway = 0.22f, k->pitch = 0.1f, k->s.push = 0.4f;
    if (w == 1) {
        ears(k, 0, 0.2f), rod(k, 0, -1.7f, 0, 0, 1.6f, 0, 0.12f, 0.02f);
        for (int i = 0; i < 190; i++) { float f = (float)i / 190, y = -1.1f + 2.7f * f, L = 1.05f * (1 - f) * (0.75f + 0.25f * (float)(i % 3)) + 0.05f, t = (float)i * 2.4f; const float c[3][4] = { { 0, y, 0, 0.03f }, { L * 0.5f * C(t), y - 0.08f, L * 0.5f * S(t), 0.06f }, { L * C(t), y - 0.3f * L - 0.06f, L * S(t), 0.01f } }; ears(k, 0.3f, 1), tube(k, 3, c); }
        k->weight = 4, ears(k, 1, 1), ball(k, 0, 1.68f, 0, 0.07f, 0.07f, 0.07f);
        return;
    }
    if (w == 2) {
        ears(k, 0, 0.3f), TUBE({ { -0.35f, -1.7f, 0, 0.14f }, { -0.1f, -0.8f, 0, 0.10f }, { 0.05f, 0.1f, 0, 0.085f }, { 0.35f, 0.95f, 0, 0.08f } });
        for (int i = 0; i < 12; i++) {
            float t = (float)i * 2.4f, L = 1.1f + 0.2f * (float)(i % 3), up = 0.5f - 0.13f * (float)(i % 5);
            for (int j = 0; j < 22; j++) { float f = (float)(j + 1) / 23, x = 0.35f + L * f * C(t), z = L * f * S(t), y = 0.98f + up * f * 1.5f - 1.3f * f * f; for (int s = -1; s < 2; s += 2) ears(k, f, 1), rod(k, x, y, z, x - (float)s * 0.26f * S(t) * (1.1f - f), y - 0.18f, z + (float)s * 0.26f * C(t) * (1.1f - f), 0.014f, 0.003f); }
        }
        for (int i = 0; i < 4; i++) ears(k, 0, 0), ball(k, 0.35f + 0.13f * C((float)i * 1.6f), 0.86f, 0.13f * S((float)i * 1.6f), 0.10f, 0.11f, 0.10f);
        return;
    }
    float at[400][3];
    int n = 0;
    static const float TRUNK[6][4] = { { 0.13f, 1.0f, 0.9f, 1 }, { 0 }, { 0 }, { 0.16f, 0.6f, 1.3f, 1 }, { 0.15f, 1.1f, 0.7f, 1 }, { 0.38f, 1.6f, 0.6f, 1 } };
    float r = TRUNK[w][0], h = TRUNK[w][1];
    if (w == 3) { ears(k, 0, 0.3f), TUBE({ { -0.1f, -1.0f, 0, 0.24f }, { 0.25f, -0.6f, 0.05f, 0.17f }, { 0.05f, -0.15f, 0, 0.13f }, { -0.35f, 0.15f, -0.05f, 0.09f } }); ears(k, 0.8f, 1), push(k), move(k, 0, -1.25f, 0), LATHE({ { 0, -0.18f }, { 0.65f, -0.18f }, { 0.85f, 0.18f }, { 0.78f, 0.18f }, { 0, 0.14f } }), pop(k); }
    else { ears(k, 0, 0.3f); const float c[3][4] = { { 0, -1.6f, 0, r * 1.5f }, { 0.03f, -1.6f + h * 0.5f, 0, r }, { 0, -1.6f + h, 0, r * 0.85f } }; tube(k, 3, c); }
    int main_n = w == 3 ? 5 : 9;
    for (int i = 0; i < main_n; i++) {
        float t = (float)i * 2.4f, L = TRUNK[w][2] * (0.8f + 0.4f * kit_rnd(k)), bx = w == 3 ? -0.2f + 0.1f * (float)i : 0, by = w == 3 ? -0.3f + 0.12f * (float)i : -1.6f + h * (0.85f + 0.1f * kit_rnd(k)), rise = w == 3 ? 0.35f : 0.9f;
        V e = v3(bx + L * C(t) * 0.8f, by + L * rise * (0.7f + 0.5f * kit_rnd(k)), L * S(t) * 0.8f);
        const float c[3][4] = { { bx, by, 0, r * 0.5f }, { bx + (e.x - bx) * 0.5f, by + (e.y - by) * 0.62f, e.z * 0.5f, r * 0.3f }, { e.x, e.y, e.z, r * 0.12f } };
        ears(k, 0.2f, 0.5f), tube(k, 3, c);
        for (int j = 0; j < 7 && n < 400; j++) { V q = v_add(e, v_mul(kit_dir(k), 0.42f * (w == 3 ? 0.9f : 1))); if (w == 3) q.y = e.y + (q.y - e.y) * 0.4f; rod(k, e.x, e.y, e.z, q.x, q.y, q.z, r * 0.1f, 0.006f); at[n][0] = q.x, at[n][1] = q.y, at[n++][2] = q.z; }
    }
    for (int i = 0; i < n; i++)
        if (w == 4) for (int j = 0; j < 3; j++) { float x = at[i][0] + 0.25f * (kit_rnd(k) - 0.5f), z = at[i][2] + 0.25f * (kit_rnd(k) - 0.5f), L = 0.8f + 0.9f * kit_rnd(k); const float c[3][4] = { { x, at[i][1], z, 0.014f }, { x * 1.12f, at[i][1] - L * 0.4f, z * 1.12f, 0.018f }, { x * 1.15f, at[i][1] - L, z * 1.15f, 0.005f } }; ears(k, 0.4f, 1), limb(k, (float)(i % 4), 3, c); }
        else for (int j = 0; j < (w == 5 ? 4 : 12); j++) { V q = v_mul(kit_dir(k), 0.30f * kit_rnd(k)); float s = 0.035f + 0.03f * kit_rnd(k), e = 0.5f + 0.5f * kit_rnd(k); if (w == 3) q.y *= 0.4f; ears(k, e, e), ball(k, at[i][0] + q.x, at[i][1] + q.y, at[i][2] + q.z, s, s * 0.6f, s); }
    k->s.wave = w == 4 ? 0.3f : 0;
}
/* arg: 0 mushrooms, 1 cactus, 2 pineapple, 3 cherries, 4 grapes, 5 pumpkin, 6 clover, 7 maple leaf, 8 feather, 9 wheat, 10 apple */
static void plant(Kit *k, const float *a) {
    int w = (int)a[0];
    k->pitch = 0.2f, k->s.beat = 0.08f, k->soft = w == 0 || w == 6 || w == 10;
    if (w == 0) for (int i = 0; i < 5; i++) {
        static const float M[5][4] = { { 0, 0, 1.0f, 0 }, { 0.95f, 0.2f, 0.55f, 14 }, { -0.85f, 0.35f, 0.62f, -12 }, { 0.3f, 0.95f, 0.4f, 8 }, { -0.4f, -0.8f, 0.45f, -6 } };
        push(k), move(k, M[i][0], -1.2f, M[i][1]), turn(k, 'z', -M[i][3]), grow(k, M[i][2], M[i][2], M[i][2]);
        ears(k, 0.6f, 0.3f), LATHE({ { 0.26f, 0 }, { 0.17f, 0.4f }, { 0.15f, 1.0f }, { 0.18f, 1.5f } }), ears(k, 0, 0.5f), LATHE({ { 0, 2.35f }, { 0.35f, 2.28f }, { 0.68f, 2.05f }, { 0.92f, 1.65f }, { 0.95f, 1.48f }, { 0.85f, 1.48f } });
        for (int j = 0; j < 26; j++) { float t = (float)j / 26 * TAU; ears(k, 0.8f, 1), rod(k, 0.2f * C(t), 1.56f, 0.2f * S(t), 0.88f * C(t), 1.48f, 0.88f * S(t), 0.012f, 0.012f); }
        k->weight = 2, ears(k, 1, 1); for (int j = 0; j < 9; j++) { float t = (float)j * 2.4f, q = 0.3f + 0.12f * (float)(j % 5), R = 0.95f * S(q * 1.7f); ball(k, R * C(t), 1.5f + 0.85f * C(q * 1.6f), R * S(t), 0.07f, 0.05f, 0.07f); } k->weight = 1, pop(k);
    }
    else if (w == 1) for (int i = 0; i < 3; i++) {
        static const float Q[3][5][4] = { { { 0, -1.6f, 0, 0.3f }, { 0, -0.6f, 0, 0.34f }, { 0, 0.5f, 0, 0.33f }, { 0, 1.3f, 0, 0.25f }, { 0, 1.55f, 0, 0.03f } }, { { 0.2f, -0.3f, 0, 0.2f }, { 0.7f, -0.25f, 0, 0.2f }, { 0.9f, 0.1f, 0, 0.21f }, { 0.9f, 0.7f, 0, 0.19f }, { 0.9f, 0.95f, 0, 0.03f } }, { { -0.2f, -0.7f, 0, 0.18f }, { -0.65f, -0.65f, 0, 0.18f }, { -0.85f, -0.3f, 0, 0.19f }, { -0.85f, 0.25f, 0, 0.17f }, { -0.85f, 0.45f, 0, 0.03f } } };
        ears(k, 0, 0.7f), tube(k, 5, Q[i]);
        for (int j = 0; j < 130; j++) { int s = j % 4; float f = kit_rnd(k), t = (float)(j % 9) / 9 * TAU, r = Q[i][s][3] * (1 - f) + Q[i][s + 1][3] * f, x = Q[i][s][0] * (1 - f) + Q[i][s + 1][0] * f, y = Q[i][s][1] * (1 - f) + Q[i][s + 1][1] * f; ears(k, 0.9f, 1), rod(k, x + r * C(t), y, r * S(t), x + (r + 0.14f) * C(t), y + 0.03f, (r + 0.14f) * S(t), 0.008f, 0.002f); }
        k->weight = 2, ears(k, 1, 1); if (i < 2) for (int j = 0; j < 7; j++) { const float q[8] = { 0.22f, 0.08f, 0.9f, 0.8f, 0 }; push(k), move(k, Q[i][4][0], Q[i][4][1], 0), turn(k, 'y', (float)j * 51), turn(k, 'x', 30), sheet(k, petal, q), pop(k); } k->weight = 1;
    }
    else if (w == 2) {
        ears(k, 0, 0.4f), ball(k, 0, -0.5f, 0, 0.72f, 1.0f, 0.72f);
        for (int i = 0; i < 150; i++) { float y = 1 - 2 * ((float)i + 0.5f) / 150, r = sqrtf(1 - y * y), t = (float)i * 2.399963f; ears(k, 0.6f, 0.9f), rod(k, 0.72f * r * C(t), y - 0.5f, 0.72f * r * S(t), 0.84f * r * C(t), y * 1.02f - 0.42f, 0.84f * r * S(t), 0.055f, 0.006f); }
        for (int i = 0; i < 26; i++) { float f = (float)i / 26; const float q[8] = { 1.25f - 0.5f * f, 0.09f, 0.9f, 0.5f, 0 }; push(k), move(k, 0, 0.42f, 0), turn(k, 'y', (float)i * 137.5f), turn(k, 'x', 5 + 48 * f), ears(k, 0.5f, 1), sheet(k, petal, q), pop(k); }
    }
    else if (w == 3) { ears(k, 0, 0.5f), ball(k, -0.62f, -0.8f, 0, 0.58f, 0.55f, 0.58f), ball(k, 0.68f, -0.6f, 0.1f, 0.58f, 0.55f, 0.58f), ears(k, 0.6f, 1); TUBE({ { -0.62f, -0.28f, 0, 0.03f }, { -0.4f, 0.5f, 0, 0.03f }, { 0.2f, 1.3f, 0, 0.04f } }); TUBE({ { 0.68f, -0.08f, 0.1f, 0.03f }, { 0.6f, 0.6f, 0.05f, 0.03f }, { 0.2f, 1.3f, 0, 0.04f } }); push(k), move(k, 0.2f, 1.25f, 0), turn(k, 'z', -75), sheet(k, petal, (const float[8]){ 1.1f, 0.3f, 0.5f, 0.8f, 0 }); pop(k); k->s.sway = 0.2f; }
    else if (w == 4) { int n = 0; for (int i = 0; i < 9; i++) for (int j = 0, m = i < 3 ? 6 + i : 10 - i; j < m; j++, n++) { float t = ((float)j + 0.5f * (float)(i & 1)) / (float)m * TAU, R = 0.085f * (float)m, e = kit_rnd(k); ears(k, e * 0.5f, e), ball(k, R * C(t), 0.85f - 0.27f * (float)i, R * S(t), 0.19f, 0.20f, 0.19f); } ears(k, 0.8f, 1); TUBE({ { 0, 0.95f, 0, 0.05f }, { 0.03f, 1.3f, 0, 0.05f }, { 0.25f, 1.55f, 0, 0.05f } }); push(k), move(k, 0.05f, 1.3f, 0), turn(k, 'z', -60), sheet(k, petal, (const float[8]){ 0.9f, 0.42f, 0.5f, 0.7f, 0 }); pop(k); }
    else if (w == 5) { for (int i = 0; i < 12; i++) { float t = (float)i / 12 * TAU; push(k), turn(k, 'y', t * 57.29578f), move(k, 0.62f, 0, 0), ears(k, 0.1f, 0.7f), ball(k, 0, 0, 0, 0.55f, 0.82f, 0.34f), pop(k); } ears(k, 0.9f, 1); TUBE({ { 0, 0.7f, 0, 0.16f }, { 0.03f, 1.0f, 0, 0.10f }, { 0.2f, 1.25f, 0.05f, 0.10f } });
        k->open = true, k->weight = 4, ears(k, 0, 0); push(k), move(k, 0, 0, 1.13f), grow(k, 0.8f, 1, 1), k->mirror = true; CUT(0.06f, { { 0.18f, 0.12f }, { 0.55f, 0.15f }, { 0.36f, 0.45f } }); CUT(0.06f, { { 0, -0.5f }, { 0.35f, -0.42f }, { 0.68f, -0.12f }, { 0.48f, -0.2f }, { 0.38f, -0.1f }, { 0.26f, -0.28f }, { 0.12f, -0.18f }, { 0, -0.3f } }); pop(k), k->mirror = false, k->weight = 1; }
    else if (w == 6) { for (int i = 0; i < 4; i++) { push(k), turn(k, 'z', (float)i * 90 + 45), move(k, 0, 0.1f, 0), ears(k, 0.1f, 0.9f); CUT(0.08f, { { 0, 0 }, { 0.30f, 0.30f }, { 0.58f, 0.62f }, { 0.60f, 0.92f }, { 0.40f, 1.12f }, { 0.15f, 1.08f }, { 0, 0.90f }, { -0.15f, 1.08f }, { -0.40f, 1.12f }, { -0.60f, 0.92f }, { -0.58f, 0.62f }, { -0.30f, 0.30f } }); pop(k); } TUBE({ { 0, 0, 0, 0.04f }, { 0.1f, -0.9f, 0, 0.04f }, { 0.4f, -1.7f, 0.05f, 0.05f } }); k->flat = true; }
    else if (w == 7) { ears(k, 0.1f, 1); CUT(0.05f, { { 0.05f, -0.9f }, { 0.55f, -0.98f }, { 0.48f, -0.78f }, { 1.15f, -0.25f }, { 1.0f, -0.15f }, { 1.15f, 0.25f }, { 0.82f, 0.18f }, { 0.74f, 0.35f }, { 0.42f, 0.0f }, { 0.55f, 0.78f }, { 0.32f, 0.68f }, { 0, 1.3f }, { -0.32f, 0.68f }, { -0.55f, 0.78f }, { -0.42f, 0.0f }, { -0.74f, 0.35f }, { -0.82f, 0.18f }, { -1.15f, 0.25f }, { -1.0f, -0.15f }, { -1.15f, -0.25f }, { -0.48f, -0.78f }, { -0.55f, -0.98f }, { -0.05f, -0.9f } }); k->weight = 3, ears(k, 0, 0.5f), rod(k, 0, -1.55f, 0, 0, 1.1f, 0.03f, 0.03f, 0.008f); k->mirror = true, rod(k, 0, -0.8f, 0.03f, 0.95f, 0.1f, 0.03f, 0.02f, 0.006f), rod(k, 0, -0.85f, 0.03f, 0.95f, -0.25f, 0.03f, 0.02f, 0.006f), rod(k, 0, -0.5f, 0.03f, 0.42f, 0.6f, 0.03f, 0.016f, 0.006f); k->mirror = false, k->weight = 1, k->flat = true, k->s.sway = 0.25f; }
    else if (w == 8) { for (int i = 0; i < 120; i++) for (int s = -1; s < 2; s += 2) { float f = (float)i / 119, y = -1.0f + 2.6f * f, L = 0.62f * powf(S(f * 2.6f + 0.25f), 0.7f) * (i % 23 < 2 ? 0.6f : 1), x = 0.25f * S(f * 2); const float c[3][4] = { { x, y, 0, 0.010f }, { x + (float)s * L * 0.6f, y + 0.18f, 0.06f, 0.012f }, { x + (float)s * L, y + 0.42f, 0.02f, 0.003f } }; ears(k, 0.2f + 0.3f * f, 1), tube(k, 3, c); } k->weight = 3, ears(k, 0, 0.3f); TUBE({ { -0.25f, -1.9f, 0, 0.03f }, { 0, -1.0f, 0, 0.03f }, { 0.21f, 0.2f, 0, 0.02f }, { 0.23f, 1.6f, 0, 0.005f } }); k->weight = 1, k->flat = true, k->s.sway = 0.35f; }
    else if (w == 9) { for (int p = 0; p < 9; p++) { float x = ((float)p - 4) * 0.24f, z = 0.3f * S((float)p * 2.3f), h = 1.2f + 0.3f * C((float)p * 1.7f); push(k), move(k, x * 0.5f, -1.6f, z), turn(k, 'z', -x * 16); ears(k, 0, 0.3f), rod(k, 0, 0, 0, 0, h + 1.3f, 0, 0.016f, 0.012f); for (int i = 0; i < 16; i++) { float t = (float)(i & 1) * PI + 0.3f, y = h + 0.085f * (float)i; ears(k, 0.5f, 0.8f), push(k), move(k, 0.07f * C(t), y, 0.07f * S(t)), turn(k, 'z', -25 * C(t)), ball(k, 0, 0, 0, 0.05f, 0.11f, 0.05f), ears(k, 0.9f, 1), rod(k, 0, 0.08f, 0, 0, 0.5f, 0, 0.005f, 0.002f), pop(k); } pop(k); } k->s.sway = 0.45f; }
    else { ears(k, 0, 0.7f), LATHE({ { 0, 0.75f }, { 0.15f, 0.85f }, { 0.5f, 1.02f }, { 0.9f, 0.85f }, { 1.08f, 0.35f }, { 1.0f, -0.25f }, { 0.72f, -0.8f }, { 0.4f, -0.98f }, { 0.15f, -0.9f }, { 0, -0.85f } }); ears(k, 0.9f, 1); TUBE({ { 0, 0.75f, 0, 0.05f }, { 0.04f, 1.1f, 0, 0.045f }, { 0.16f, 1.4f, 0, 0.06f } }); push(k), move(k, 0.05f, 1.1f, 0), turn(k, 'z', -65), sheet(k, petal, (const float[8]){ 0.85f, 0.24f, 0.5f, 0.8f, 0 }); pop(k); }
}

static const ShapeDef ANIMALS[] = {
    { "Cat", beast, { E_CAT, 0.62f, 1.15f, 0.25f, 0.35f, 50, 0.30f, 0.7f } }, { "Wolf", beast, { E_WOLF, 0.85f, 1.3f, 0.30f, 0.45f, 42, 0.30f, 0.8f } }, { "Fox", beast, { E_FOX, 0.62f, 1.1f, 0.23f, 0.35f, 38, 0.26f, 1.0f } },
    { "Horse", beast, { E_HORSE, 1.2f, 1.5f, 0.38f, 0.85f, 55, 0.30f, 0.9f } }, { "Unicorn", beast, { E_UNICORN, 1.2f, 1.45f, 0.36f, 0.85f, 60, 0.30f, 1.0f } }, { "Pegasus", beast, { E_PEGASUS, 1.2f, 1.45f, 0.36f, 0.85f, 58, 0.30f, 1.0f } },
    { "Giraffe", beast, { E_GIRAFFE, 1.5f, 1.15f, 0.34f, 1.9f, 68, 0.26f, 0.7f } }, { "Elephant", beast, { E_ELEPHANT, 1.0f, 1.5f, 0.62f, 0.35f, 30, 0.48f, 0.6f } }, { "Mammoth", beast, { E_MAMMOTH, 1.0f, 1.45f, 0.68f, 0.35f, 42, 0.52f, 0.5f } },
    { "Stag", beast, { E_DEER, 1.15f, 1.25f, 0.30f, 0.75f, 62, 0.25f, 0.25f } }, { "Rabbit", beast, { E_RABBIT, 0.38f, 0.75f, 0.32f, 0.25f, 55, 0.27f, 0.15f } }, { "Lion", beast, { E_LION, 0.85f, 1.45f, 0.34f, 0.40f, 42, 0.36f, 1.0f } },
    { "Bull", beast, { E_BULL, 0.85f, 1.5f, 0.46f, 0.40f, 20, 0.33f, 0.8f } }, { "Camel", beast, { E_CAMEL, 1.25f, 1.35f, 0.36f, 0.95f, 50, 0.27f, 0.5f } }, { "Rhino", beast, { E_RHINO, 0.70f, 1.6f, 0.52f, 0.42f, 5, 0.40f, 0.5f } }, { "Bear", beast, { E_BEAR, 0.70f, 1.4f, 0.50f, 0.42f, 25, 0.38f, 0.1f } },
    { "Triceratops", beast, { E_TRICERATOPS, 0.75f, 1.6f, 0.52f, 0.45f, 5, 0.42f, 1.1f } }, { "Long neck", beast, { E_LONGNECK, 0.95f, 1.5f, 0.55f, 1.9f, 48, 0.24f, 2.2f } }, { "T. rex", rex, { 0 } },
    { "Eagle", bird, { 0, 1.7f, 0.62f, 1.2f, 0.21f, 0.15f } }, { "Hummingbird", bird, { 2, 0.95f, 0.42f, 0.85f, 0.19f, 0.15f } }, { "Swan", bird, { 3, 1.6f, 0.65f, 1.2f, 0.27f, 1.1f } }, { "Phoenix", bird, { 5, 1.9f, 0.85f, 1.1f, 0.20f, 0.35f } },
    { "Bat", bird, { 4, 1.7f, 0.95f, 0.75f, 0.19f, 0.12f } }, { "Pterosaur", bird, { 4, 2.2f, 0.75f, 0.95f, 0.18f, 0.6f } },
    { "Butterfly", butterfly, { 1, 1 } }, { "Moth", butterfly, { 1.25f, 0.72f } }, { "Dragonfly", insect, { 0 } }, { "Bee", insect, { 1 } }, { "Mosquito", insect, { 2 } }, { "Rhino beetle", insect, { 3 } }, { "Ladybird", insect, { 4 } },
    { "Fish", fish, { 0 } }, { "Clown fish", fish, { 5 } }, { "Shark", fish, { 1 } }, { "Whale", fish, { 2 } }, { "Dolphin", fish, { 3 } }, { "Angler fish", fish, { 4 } }, { "Manta ray", manta, { 0 } },
    { "Octopus", octopus, { 0, 8, 2.1f } }, { "Squid", octopus, { 1, 10, 1.9f } }, { "Kraken", octopus, { 2, 14, 2.9f } }, { "Seahorse", seahorse, { 0 } }, { "Turtle", turtle, { 0 } }, { "Starfish", starfish, { 5 } }, { "Sun star", starfish, { 11 } },
    { "Cobra", snake, { 0 } }, { "Python", snake, { 1 } }, { "Spider", crawler, { 0 } }, { "Scorpion", crawler, { 1 } }, { "Crab", crawler, { 2 } }, { "Ant", crawler, { 3 } }, { "Snail", snail, { 0 } },
    { "Long dragon", dragon, { 0 } }, { "Winged dragon", dragon, { 1 } }, { "Penguin", toy, { 0 } }, { "Owl", toy, { 1 } }, { "Duck", toy, { 2 } }, { "Teddy bear", toy, { 3 } }, { "Ghost", toy, { 4 } },
};
static const ShapeDef PEOPLE[] = {
    { "Person", person, { 0, 0 } }, { "Dancer", person, { 1, 2 } }, { "Runner", person, { 2, 5 } }, { "Meditation", person, { 3, 0 } }, { "Boxer", person, { 4, 0, 1.15f } }, { "Swordsman", person, { 4, 4 } }, { "Angel", person, { 5, 1 } },
    { "Astronaut", person, { 0, 3, 1.35f } }, { "Jump for joy", person, { 6, 5 } }, { "Giant", person, { 0, 0, 1.7f } }, { "Skull", skull, { 0 } }, { "Ribs", ribs, { 0 } }, { "Brain", brain, { 0 } }, { "Eye", eye, { 0 } }, { "Face", face, { 1 } },
    { "Open hand", hand, { 0 } }, { "Rock sign", hand, { 1 } }, { "Peace sign", hand, { 2 } },
};
static const ShapeDef PLANTS[] = {
    { "Lotus", flower, { 4, 8, 1.3f, 0.26f, 8, 56, 0.25f, 0.8f } }, { "Lily", flower, { 1, 6, 1.6f, 0.30f, 26, 26, 0.75f, 0.75f } }, { "Daisy", flower, { 2, 17, 1.4f, 0.13f, 78, 86, 0.2f, 0.7f } }, { "Tulip", flower, { 2, 3, 1.5f, 0.46f, 10, 17, -0.25f, 0.95f } },
    { "Dahlia", flower, { 7, 13, 1.25f, 0.16f, 6, 78, 0.15f, 0.75f } }, { "Orchid", flower, { 2, 5, 1.3f, 0.42f, 36, 56, 0.35f, 0.6f } }, { "Star flower", flower, { 1, 5, 1.6f, 0.34f, 58, 58, 0.1f, 0.9f } }, { "Chrysanthemum", flower, { 9, 19, 1.3f, 0.09f, 5, 88, 0.45f, 0.6f } },
    { "Rose", rose, { 1 } }, { "Rose from above", rose, { 0 } }, { "Sunflower", sunflower, { 0 } }, { "Tall sunflower", sunflower, { 1 } }, { "Dandelion", dandelion, { 130, 1 } }, { "Seed ball", dandelion, { 260, 0 } },
    { "Cherry tree", real_tree, { 0 } }, { "Pine tree", real_tree, { 1 } }, { "Palm tree", real_tree, { 2 } }, { "Bonsai", real_tree, { 3 } }, { "Willow", real_tree, { 4 } }, { "Baobab", real_tree, { 5 } },
    { "Mushrooms", plant, { 0 } }, { "Cactus", plant, { 1 } }, { "Pineapple", plant, { 2 } }, { "Cherries", plant, { 3 } }, { "Grapes", plant, { 4 } }, { "Pumpkin", plant, { 5 } }, { "Clover", plant, { 6 } }, { "Maple leaf", plant, { 7 } }, { "Feather", plant, { 8 } }, { "Wheat", plant, { 9 } }, { "Apple", plant, { 10 } },
};
#define G(name, list) { name, list, N(list) }
const ShapeGroup SHAPES_LIFE[] = { G("Animals", ANIMALS), G("People", PEOPLE), G("Plants", PLANTS) };
const int SHAPES_LIFE_N = N(SHAPES_LIFE);
