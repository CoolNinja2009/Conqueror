/* shapes_math.c: knots, strange attractors, fractals, surfaces, solids and shapes of four dimensions for Swarm (shapes.h). */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "shapes.h"

#define PI 3.14159265f
#define TAU 6.2831853f
#define C cosf
#define S sinf
#define N(a) ((int)(sizeof (a) / sizeof (a)[0]))

/* ---- knots and curves: the particles run along them ---------------------------------------------------------------- */

static void rope(Kit *k, float fat, float seconds) { k->s.fat = fat, k->s.stream = (float)(k->s.loop > 0 ? k->s.loop : (float)k->n) / seconds, k->s.push = 0.12f, k->s.pulse = 0.5f; }

static V torus_knot(float s, const float *a) { float t = s * TAU, r = 1 + a[2] * C(a[1] * t); return v3(r * C(a[0] * t), a[2] * 1.2f * S(a[1] * t), r * S(a[0] * t)); }
static void knot(Kit *k, const float *a) { curve(k, torus_knot, a, 32768); rope(k, a[3], 26); k->pitch = 0.5f; }
static V fourier(float s, const float *a) {
    float t = s * TAU;
    switch ((int)a[0]) {
    case 0: return v3((2 + C(2 * t)) * C(3 * t), S(4 * t), (2 + C(2 * t)) * S(3 * t));                                          /* figure eight */
    case 1: return v3(C(3 * t + 0.7f), C(4 * t + 0.2f), C(7 * t));
    case 2: return v3(C(3 * t + 1.5f), C(2 * t + 0.2f), C(5 * t));
    case 3: return v3(C(5 * t + 0.3f), C(6 * t + 1.1f), C(7 * t));
    case 4: return v3(-22 * C(t) - 128 * S(t) - 44 * C(3 * t) - 78 * S(3 * t), -10 * C(2 * t) - 27 * S(2 * t) + 38 * C(4 * t) + 46 * S(4 * t), 70 * C(3 * t) - 40 * S(3 * t));   /* granny */
    case 5: return v3(C(t) + 1.6f * C(-7 * t) * 0.35f, 0.5f * S(3.5f * 2 * t), S(t) + 1.6f * S(-7 * t) * 0.35f);
    case 6: return v3(S(t), S(t) * C(t), 0.35f * S(3 * t));                                                                     /* infinity */
    case 7: { float h = 2 * s - 1, r = sqrtf(fmaxf(1 - h * h, 0)); return v3(r * C(60 * t), h, r * S(60 * t)); }               /* a ball of thread */
    case 8: { float r = 0.15f + s * s * 1.1f; return v3(r * C(26 * t) + 0.12f * S(s * 9), s * 2.4f, r * S(26 * t) + 0.12f * C(s * 7)); }
    case 9: { float r = C(t * 5), f = t * 2; return v3(r * C(f), r * S(f), S(t * 10) * 0.4f); }
    case 10: { float r = 1 + 0.28f * C(40 * t); return v3(r * C(t), 0.28f * S(40 * t), r * S(t)); }                             /* a coil */
    case 11: { float R = 1 + 0.35f * C(3 * t), r = R + 0.16f * C(70 * t); return v3(r * C(2 * t), 0.35f * S(3 * t) + 0.16f * S(70 * t), r * S(2 * t)); }
    case 12: { float R = 5, r = 3.03f, d = 5, q = t * 101; return v3((R - r) * C(q) + d * C((R - r) / r * q), (R - r) * S(q) - d * S((R - r) / r * q), 1.5f * S(t * 3)); }
    case 13: { float q = t * 89; return v3(3 * C(q) - 2.1f * C(3.0337f * q), 2.4f * S(t * 2), 3 * S(q) - 2.1f * S(3.0337f * q)); }
    default: { float q = t * 50; return v3(S(q * 1.01f) * expf(-s * 1.1f), C(q * 1.5f + 0.6f) * expf(-s * 1.1f), S(q * 2.005f) * expf(-s * 0.9f)); }   /* a harmonograph */
    }
}
static void line(Kit *k, const float *a) { curve(k, fourier, a, a[2] > 0 ? 131072 : 32768); rope(k, a[1], a[3] > 0 ? a[3] : 26); k->pitch = 0.35f; k->flat = a[4] > 0; }
static V circle(float s, const float *a) {       /* a: the middle, the radius, the plane, and the other radius */
    float x = a[3] * C(s * TAU), y = a[5] * S(s * TAU);
    return a[4] == 0 ? v3(a[0] + x, a[1] + y, a[2]) : a[4] == 1 ? v3(a[0] + x, a[1], a[2] + y) : v3(a[0], a[1] + x, a[2] + y);
}
static void links(Kit *k, const float *a) {
    int kind = (int)a[0], n = kind == 0 ? 3 : kind == 1 ? 5 : 12;
    for (int i = 0; i < n; i++) {
        float t = (float)i / (float)n * TAU;
        const float borromean[3][6] = { { 0, 0, 0, 1.0f, 0, 0.55f }, { 0, 0, 0, 0.55f, 1, 1.0f }, { 0, 0, 0, 1.0f, 2, 0.55f } };
        const float five[6] = { ((float)i - 2) * 0.62f, i & 1 ? -0.5f : 0, i & 1 ? 0.08f : -0.08f, 0.55f, 0, 0.55f };
        const float chain[6] = { 0, 0, 0, 0.42f, i & 1 ? 1.0f : 0.0f, 0.24f };
        push(k);
        if (kind == 2) turn(k, 'y', t * 360 / TAU), move(k, 0, 0, 1.3f);
        ears(k, (float)i / (float)n, (float)(i + 1) / (float)n);
        curve(k, circle, kind == 0 ? borromean[i] : kind == 1 ? five : chain, 8192);
        pop(k);
    }
    k->s.loop = 8192;
    rope(k, a[1], 7);
    k->flat = kind == 1, k->pitch = kind == 2 ? 0.5f : 0.2f;
}
static void hopf(Kit *k, const float *a) {       /* the circles of the Hopf fibration, from four dimensions */
    for (int i = 0; i < 64; i++) {
        float band = (float)(i / 16), h = a[0] + band * a[1], f = (float)(i % 16) / 16 * TAU, c = C(h), s = S(h);
        for (int j = 0; j < 4096; j++) {
            float t = (float)j / 4096 * TAU, w = 1 / (1.02f - s * S(t));
            dot(k, v3(c * C(t + f) * w, s * C(t) * w, c * S(t + f) * w), v3(0, 1, 0), band / 4 + (float)j / 16384);
        }
    }
    k->s.loop = 4096;
    rope(k, 0.018f, 9);
    k->pitch = 0.4f;
}

/* ---- strange attractors -------------------------------------------------------------------------------------------- */

static V flow(int w, V p) {
    float x = p.x, y = p.y, z = p.z;
    switch (w) {
    case 0: return v3(10 * (y - x), x * (28 - z) - y, x * y - 2.6667f * z);
    case 1: return v3((z - 0.7f) * x - 3.5f * y, 3.5f * x + (z - 0.7f) * y, 0.6f + 0.95f * z - z * z * z / 3 - (x * x + y * y) * (1 + 0.25f * z) + 0.1f * z * x * x * x);
    case 2: return v3(S(y) - 0.208186f * x, S(z) - 0.208186f * y, S(x) - 0.208186f * z);
    case 3: return v3(-1.4f * x - 4 * y - 4 * z - y * y, -1.4f * y - 4 * z - 4 * x - z * z, -1.4f * z - 4 * x - 4 * y - x * x);
    case 4: return v3(-y - z, x + 0.2f * y, 0.2f + z * (x - 5.7f));
    case 5: return v3(y - 3 * x + 2.7f * y * z, 1.7f * y - x * z + z, 2 * x * y - 9 * z);
    case 6: return v3(40 * (y - x), -12 * x - x * z + 28 * y, x * y - 3 * z);
    case 7: return v3(y, -x - y * z, y * y - 1);
    case 8: return v3(y * (z - 1 + x * x) + 0.1f * x, x * (3 * z + 1 - x * x) + 0.1f * y, -2 * z * (0.14f + x * y));
    case 9: return v3(-10 * (x + y), -y - 10 * x * z, 10 * x * y + 4.272f);
    case 10: return v3(y, z, 5.5f * x - 3.5f * y - z - x * x * x);
    case 11: return v3(-0.4f * x + y + 10 * y * z, -x - 0.4f * y + 5 * x * z, 0.175f * z - 5 * x * y);
    case 12: return v3(40 * (y - x) + 0.16f * x * z, 55 * x - x * z + 20 * y, 1.833f * z + x * y - 0.65f * x * x);
    case 13: return v3(-0.25f * x - y * y - z * z + 0.25f * 8, -y + x * y - 4 * x * z + 1, -z + 4 * x * y + x * z);
    case 14: return v3(y * z * 1.0f, x - y, 1 - x * y);
    case 15: return v3(36 * (y - x), -x * z + 20 * y, x * y - 3 * z);
    case 16: return v3(0.2f * x + y * z, 0.01f * x - 0.4f * y - x * z, -z - x * y);
    case 17: return v3(y + 2 * x * y + x * z, 1 - 2 * x * x + y * z, x - x * x - y * y);
    case 18: return v3(x * (4 - y) + 0.3f * z, -y * (1 - x * x), -x * (1.5f - z) - 0.05f * z);
    case 19: return v3(y * 1.0f, -x + y * z, 1 - y * y + 0.0f * x);
    default: return v3(4.999f * x + z + x * y, -0.2f * y - x * x, -x - 1.1f * z);
    }
}
static void attractor(Kit *k, const float *a) {  /* which, the step, x, y, z at the start, thickness, points each second / 1000 */
    V p = v3(a[2], a[3], a[4]);
    float h = a[1];
    for (int i = -4000; i < k->cap; i++) {
        V k1 = flow((int)a[0], p), k2 = flow((int)a[0], v_add(p, v_mul(k1, h / 2))), k3 = flow((int)a[0], v_add(p, v_mul(k2, h / 2))), k4 = flow((int)a[0], v_add(p, v_mul(k3, h)));
        V d = v_mul(v_add(v_add(k1, k4), v_mul(v_add(k2, k3), 2)), h / 6);
        p = v_add(p, d);
        if (!(v_len(p) < 1e4f)) p = v3(a[2], a[3], a[4]);
        if (i >= 0) dot(k, v3(p.x, p.z, p.y), v_unit(v_cross(d, v3(0, 1, 0.3f))), -1);
    }
    k->s.fat = 0.012f, k->s.stream = (a[5] > 0 ? a[5] : 1) * 240, k->s.push = 0.20f;
    k->size = 2.0f;
}
static void dust(Kit *k, const float *a) {       /* attractors that jump: Clifford, Pickover and others */
    float x = 0.1f, y = 0.1f, z = 0.1f;
    for (int i = -100; i < k->cap; i++) {
        float nx, ny, nz;
        if (a[0] == 0) nx = S(a[1] * y) + a[3] * C(a[1] * x), ny = S(a[2] * x) + a[4] * C(a[2] * y), nz = 0.9f * S(z + x * 0.9f);
        else if (a[0] == 1) nx = S(a[1] * y) - z * C(a[2] * x), ny = z * S(a[3] * x) - C(a[4] * y), nz = S(x);
        else nx = S(a[1] * y) - C(a[2] * x), ny = S(a[3] * x) - C(a[4] * y), nz = S(a[1] * x) * 0.7f;
        x = nx, y = ny, z = nz;
        if (i >= 0) dot(k, v3(x, y, z), v_unit(v3(x, y, z)), -1);
    }
    k->s.push = 0.26f, k->size = 2.0f, k->flat = a[0] != 1;
}

/* ---- fractals ------------------------------------------------------------------------------------------------------ */

static int corners(int kind, V *v);
/* The wires of a solid, in small copies of it: pyramids, sponges and crystals. arg: the kind, how deep */
static void copies(Kit *k, const float *a) {
    int kind = (int)a[0], depth = (int)a[1], n, ne = 0, nt = 0;
    V v[64], to[64];
    static short edge[400][2];
    bool cube = kind >= 20;
    n = corners(cube ? 1 : kind, v);
    float best = 1e9f, r = a[2];
    for (int i = 0; i < n; i++) for (int j = 0; j < i; j++) best = fminf(best, v_len(v_sub(v[i], v[j])));
    for (int i = 0; i < n; i++) for (int j = 0; j < i; j++) if (v_len(v_sub(v[i], v[j])) < best * 1.02f && ne < 400) edge[ne][0] = (short)i, edge[ne++][1] = (short)j;
    if (cube) for (int i = 0; i < 27; i++) { V c = v3((float)(i % 3 - 1), (float)(i / 3 % 3 - 1), (float)(i / 9 - 1)); int zero = (c.x == 0) + (c.y == 0) + (c.z == 0); if (kind == 20 ? zero < 2 : kind == 21 ? zero >= 2 : zero == 0 || zero == 3) to[nt++] = c; }
    else for (int i = 0; i < n; i++) to[nt++] = v[i];
    for (int i = 0; i < k->cap; i++) {
        const short *e = edge[(int)(kit_rnd(k) * (float)ne)];
        float f = kit_rnd(k);
        V p = v_add(v_mul(v[e[0]], f), v_mul(v[e[1]], 1 - f));
        for (int d = 0; d < depth; d++) p = v_add(v_mul(p, r), v_mul(to[(int)(kit_rnd(k) * (float)nt)], 1 - r));
        if (kind == 0) p = v3((p.x - p.z) * 0.7071f, (p.x + p.z - p.y) * 0.57735f, (p.x + p.z + 2 * p.y) * 0.40825f);
        dot(k, p, v_unit(p), -1);
    }
    k->s.push = 0.35f, k->s.fat = 0.012f, k->pitch = 0.42f;
}
static void affine(Kit *k, const float *a) {     /* ferns and trees from four small copies */
    static const float F[3][4][7] = {
        { { 0, 0, 0, 0.16f, 0, 0, 0.02f }, { 0.85f, 0.04f, -0.04f, 0.85f, 0, 1.6f, 0.84f }, { 0.2f, -0.26f, 0.23f, 0.22f, 0, 1.6f, 0.07f }, { -0.15f, 0.28f, 0.26f, 0.24f, 0, 0.44f, 0.07f } },
        { { 0.05f, 0, 0, 0.6f, 0, 0, 0.12f }, { 0.45f, -0.22f, 0.22f, 0.45f, 0, 1.0f, 0.3f }, { 0.47f, 0.22f, -0.22f, 0.47f, 0, 1.0f, 0.3f }, { 0.49f, 0, 0, 0.51f, 0, 1.3f, 0.28f } },
        { { 0.14f, 0.01f, 0, 0.51f, -0.08f, -1.31f, 0.10f }, { 0.43f, 0.52f, -0.45f, 0.5f, 1.49f, -0.75f, 0.35f }, { 0.45f, -0.49f, 0.47f, 0.47f, -1.62f, -0.74f, 0.35f }, { 0.49f, 0, 0, 0.51f, 0.02f, 1.62f, 0.20f } } };
    int kind = (int)a[0], copies = (int)a[1];
    float x = 0, y = 0, z = 0;
    for (int i = -50; i < k->cap; i++) {
        float w = kit_rnd(k);
        const float (*f)[7] = F[kind];
        int n = 0;
        while (n < 3 && w > f[n][6]) w -= f[n++][6];
        float nx = f[n][0] * x + f[n][1] * y + f[n][4], ny = f[n][2] * x + f[n][3] * y + f[n][5];
        z = z * 0.7f + (n == 2 ? 0.10f : n == 3 ? -0.10f : 0) * fabsf(ny) * 0.6f;
        x = nx, y = ny;
        if (i < 0) continue;
        push(k), turn(k, 'y', (float)(i % copies) * 360 / (float)copies);
        if (copies > 2) turn(k, 'z', -28);
        dot(k, v3(x, y, z), v3(0.3f, 0, 1), -1);
        pop(k);
    }
    k->s.push = 0.25f, k->s.sway = 0.35f, k->size = 2.0f, k->pitch = 0.12f;
}
static void branch(Kit *k, int depth, float len, float r, float spread_deg, int arms, float less, float up) {
    float tip = len * (0.9f + 0.2f * kit_rnd(k));
    ears(k, 1 - (float)depth / 8, 1 - (float)(depth - 1) / 8);
    rod(k, 0, 0, 0, 0, tip, 0, r, r * 0.72f);
    move(k, 0, tip, 0);
    if (depth <= 1) { if (up > 0) { ears(k, 0.6f, 1); k->weight *= 0.6f; ball(k, 0, 0, 0, up, up, up); k->weight /= 0.6f; } return; }
    for (int i = 0; i < arms; i++) {
        push(k);
        turn(k, 'y', 360.0f * ((float)i + 0.3f * kit_rnd(k)) / (float)arms + (float)depth * 50), turn(k, 'z', spread_deg * (0.8f + 0.4f * kit_rnd(k)));
        branch(k, depth - 1, len * less, r * 0.68f, spread_deg, arms, less, up);
        pop(k);
    }
}
static void tree(Kit *k, const float *a) { k->open = true; branch(k, (int)a[0], 1, 0.09f, a[1], (int)a[2], a[3], a[4]); k->s.sway = a[5], k->pitch = 0.1f; k->s.push = 0.3f; }
static void lightning(Kit *k, const float *a) {
    (void)a;
    for (int b = 0; b < 46; b++) {
        float p[14][4];
        int from = b < 3 ? 0 : 0, n = 14;
        static float trunk[3][14][4];
        float spread = b < 3 ? 0.16f : 0.13f, size = b < 3 ? 0.030f : 0.010f, x = 0, y = 2, z = 0;
        if (b >= 3) { int t = b % 3, i = 2 + (int)(kit_rnd(k) * 9); x = trunk[t][i][0], y = trunk[t][i][1], z = trunk[t][i][2], from = 0, n = 6 + (int)(kit_rnd(k) * 5); }
        float dx = (kit_rnd(k) - 0.5f) * (b < 3 ? 0.10f : 0.42f), dz = (kit_rnd(k) - 0.5f) * (b < 3 ? 0.10f : 0.42f);
        for (int i = from; i < n; i++) {
            p[i][0] = x, p[i][1] = y, p[i][2] = z, p[i][3] = size * (1 - 0.8f * (float)i / (float)n);
            x += dx + (kit_rnd(k) - 0.5f) * spread * 2, z += dz + (kit_rnd(k) - 0.5f) * spread * 2, y -= b < 3 ? 0.30f : 0.06f + 0.18f * kit_rnd(k);
        }
        if (b < 3) memcpy(trunk[b], p, sizeof p);
        ears(k, 0, 1), tube(k, n, (const float (*)[4])p);
    }
    k->open = true, k->s.pulse = 2, k->s.push = 0.5f, k->pitch = 0.05f;
}
static float bulb(V c, const float *a) {
    V z = c;
    float dr = 1, r = 0;
    for (int i = 0; i < 7; i++) {
        r = v_len(z);
        if (r > 2) break;
        float th = acosf(z.y / (r + 1e-9f)) * a[0] + a[1], ph = atan2f(z.z, z.x) * a[0], zr = powf(r, a[0]);
        dr = powf(r, a[0] - 1) * a[0] * dr + 1;
        z = v_add(v_mul(v3(S(th) * C(ph), C(th), S(ph) * S(th)), zr), c);
    }
    return 0.5f * logf(r + 1e-9f) * r / dr - 0.004f;
}
static float julia(V p, const float *a) {        /* a slice of a Julia set of quaternions */
    float x = p.x, y = p.y, z = p.z, w = a[4], d2 = 1, m = 0;
    for (int i = 0; i < 10; i++) {
        d2 *= 4 * (x * x + y * y + z * z + w * w);
        float nx = x * x - y * y - z * z - w * w + a[0];
        y = 2 * x * y + a[1], z = 2 * x * z + a[2], w = 2 * x * w + a[3], x = nx;
        m = x * x + y * y + z * z + w * w;
        if (m > 8) break;
    }
    return 0.25f * sqrtf(m / d2) * logf(m + 1e-9f) - 0.004f;
}
static void solid_bulb(Kit *k, const float *a) { field(k, bulb, a, 1.25f, 131072); k->s.push = 0.2f; }
static void solid_julia(Kit *k, const float *a) { field(k, julia, a, 1.5f, 131072); k->s.push = 0.2f; }
static void relief(Kit *k, const float *a) {     /* the Mandelbrot set and its family as a land */
    for (int i = 0; i < k->cap; i++) {
        float u = kit_rnd(k) * a[3] - a[3] / 2 + a[1], v = kit_rnd(k) * a[3] - a[3] / 2 + a[2], x = a[0] >= 2 ? u : 0, y = a[0] >= 2 ? v : 0, cx = a[0] >= 2 ? a[4] : u, cy = a[0] >= 2 ? a[5] : v, n = 0;
        for (; n < 90 && x * x + y * y < 64; n++) {
            float t = x * x - y * y + cx;
            y = a[0] == 1 ? fabsf(2 * x * y) + cy : 2 * x * y + cy, x = t;
        }
        if (n < 90) n += 1 - log2f(log2f(x * x + y * y + 1e-6f) * 0.5f);
        if (n < 2.2f || (n < 5 && kit_rnd(k) > 0.25f)) { i -= kit_rnd(k) < 0.97f; continue; }
        float h = n >= 90 ? 0.02f : powf(n / 40, 0.45f);
        dot(k, v3(u - a[1], (h > 1.3f ? 1.3f : h) * a[3] * 0.22f, v - a[2]), v3(0, 2, 0), n >= 90 ? 0.02f : fminf(n / 30, 1));
    }
    k->pitch = 0.75f, k->size = 2.1f, k->s.push = 0.3f;
}
static void hilbert(Kit *k, const float *a) {
    int bits = (int)a[0], total = 1 << (3 * bits);
    for (int i = 0; i < k->cap; i++) {
        V q[2];
        float s = (float)i / (float)k->cap * (float)(total - 1);
        for (int e = 0; e < 2; e++) {
            unsigned h = (unsigned)s + (unsigned)e, x[3] = { 0, 0, 0 };
            for (int b = 0; b < 3 * bits; b++) x[2 - b % 3] |= (h >> b & 1u) << (b / 3);
            unsigned top = 2u << (bits - 1), t = x[2] >> 1;              /* Skilling's method */
            for (int j = 2; j > 0; j--) x[j] ^= x[j - 1];
            x[0] ^= t;
            for (unsigned m = 2; m != top; m <<= 1)
                for (int j = 2; j >= 0; j--)
                    if (x[j] & m) x[0] ^= m - 1; else t = (x[0] ^ x[j]) & (m - 1), x[0] ^= t, x[j] ^= t;
            q[e] = v3((float)x[0], (float)x[1], (float)x[2]);
        }
        float f = s - floorf(s);
        dot(k, v_add(v_mul(q[0], 1 - f), v_mul(q[1], f)), v3(0, 1, 0), s / (float)total);
    }
    k->s.fat = bits == 3 ? 0.035f : 0.016f, k->s.stream = 2600, k->s.pulse = 1, k->pitch = 0.5f;
}
static void dragon(Kit *k, const float *a) {
    enum { STEPS = 16384 };
    static V q[STEPS + 1];
    int x = 0, y = 0, d = 0;
    for (int i = 0; i <= STEPS; i++) {
        q[i] = v3((float)x, a[0] * sqrtf((float)i) * 0.45f, (float)y);
        x += d == 0 ? 1 : d == 2 ? -1 : 0, y += d == 1 ? 1 : d == 3 ? -1 : 0;
        int n = i + 1;
        d = (d + ((n & -n) << 1 & n ? 1 : 3)) & 3;
    }
    for (int i = 0; i < k->cap; i++) {
        float s = (float)i / (float)k->cap * (STEPS - 1), f = s - floorf(s);
        V p = v_add(v_mul(q[(int)s], 1 - f), v_mul(q[(int)s + 1], f));
        dot(k, p, v3(0, 1, 0), s / STEPS);
    }
    k->s.fat = 0.010f, k->s.stream = 2600, k->pitch = 0.9f, k->size = 2.1f;
}
static void bubbles(Kit *k, const float *a) {    /* balls that fill the gaps between balls */
    static float b[700][4];
    int n = 0;
    for (float r = 0.62f; n < 700 && r > 0.025f; r *= 0.93f)
        for (int t = 0; t < 900 && n < 700; t++) {
            V p = v_mul(kit_dir(k), (1.6f - r) * (a[0] > 0 ? 1 : powf(kit_rnd(k), 0.4f)));
            bool ok = true;
            for (int i = 0; i < n && ok; i++) ok = hypotf(hypotf(p.x - b[i][0], p.y - b[i][1]), p.z - b[i][2]) > r + b[i][3];
            if (ok) b[n][0] = p.x, b[n][1] = p.y, b[n][2] = p.z, b[n++][3] = r;
        }
    k->open = true;
    for (int i = 0; i < n; i++) { float e = 1 - powf(b[i][3] / 0.62f, 0.5f); ears(k, e, e); ball(k, b[i][0], b[i][1], b[i][2], b[i][3], b[i][3], b[i][3]); }
    k->s.push = 0.25f;
}
static void flake(Kit *k, const float *a) {      /* a snow crystal: one arm, six times */
    k->seed = 1000003u * (uint32_t)(a[0] + 1);
    for (int i = 0; i < 40; i++) kit_rnd(k);
    float at[7], len[7];
    for (int i = 0; i < 7; i++) at[i] = 0.18f + 0.13f * (float)i, len[i] = (kit_rnd(k) < 0.25f ? 0.03f : 0.12f + 0.45f * kit_rnd(k)) * (i < 6 ? 1 - 0.09f * (float)i : 0.3f);
    for (int arm = 0; arm < 6; arm++) {
        push(k), turn(k, 'z', (float)arm * 60);
        ears(k, 0, 1), rod(k, 0, 0, 0, 0, 1.12f, 0, 0.026f, 0.014f);
        for (int i = 0; i < 7; i++)
            for (int s = -1; s < 2; s += 2) {
                push(k), move(k, 0, at[i], 0), turn(k, 'z', (float)s * 60);
                ears(k, at[i], at[i] + len[i]), rod(k, 0, 0, 0, 0, len[i], 0, 0.018f, 0.008f);
                for (int j = 1; j < 4; j++) for (int u = -1; u < 2; u += 2) { push(k), move(k, 0, len[i] * (float)j / 4, 0), turn(k, 'z', (float)u * 60), rod(k, 0, 0, 0, 0, len[i] * 0.28f, 0, 0.010f, 0.005f), pop(k); }
                pop(k);
            }
        pop(k);
    }
    ears(k, 0, 0.3f);
    float hex[6][2];
    for (int i = 0; i < 6; i++) hex[i][0] = (0.14f + 0.1f * a[1]) * C((float)i * PI / 3), hex[i][1] = (0.14f + 0.1f * a[1]) * S((float)i * PI / 3);
    cut(k, 6, (const float (*)[2])hex, 0.05f);
    k->open = true, k->flat = true, k->s.roll = 0.15f, k->s.push = 0.3f;
}

/* ---- surfaces ------------------------------------------------------------------------------------------------------ */

static float sgnpow(float x, float p) { return x < 0 ? -powf(-x, p) : powf(x, p); }
static float superr(float t, float m, float n1, float n2, float n3) { return powf(powf(fabsf(C(m * t / 4)), n2) + powf(fabsf(S(m * t / 4)), n3), -1 / n1); }
static V surf(float u, float v, const float *a) {
    float s = u * TAU, t = v * TAU, x, y, r;
    switch ((int)a[0]) {
    case 0: x = v * 2 - 1, r = 1 + 0.45f * x * C(a[1] * s / 2); return v3(r * C(s), 0.45f * x * S(a[1] * s / 2), r * S(s));       /* Moebius */
    case 1: {                                                                                                                 /* Klein bottle */
        float cu = C(s), su = S(s), cv = C(t), sv = S(t), R = 4 * (1 - cu / 2);
        x = s < PI ? 6 * cu * (1 + su) + R * cu * cv : 6 * cu * (1 + su) + R * C(t + PI), y = s < PI ? 16 * su + R * su * cv : 16 * su;
        return v3(x, -y, R * sv);
    }
    case 2: r = 2 + C(s / 2) * S(t) - S(s / 2) * S(2 * t); return v3(r * C(s), S(s / 2) * S(t) + C(s / 2) * S(2 * t), r * S(s));
    case 3: {                                                                                                                 /* Boy's surface */
        float p = (v - 0.5f) * PI, q = u * PI, d = 2 - sqrtf(2) * S(3 * q) * S(2 * p);
        return v3((sqrtf(2) * C(p) * C(p) * C(2 * q) + C(q) * S(2 * p)) / d, 3 * C(p) * C(p) / d, (sqrtf(2) * C(p) * C(p) * S(2 * q) - S(q) * S(2 * p)) / d);
    }
    case 4: x = u * PI, y = v * PI - PI / 2; return v3(S(2 * x) * C(y) * C(y), S(x) * S(2 * y), C(x) * S(2 * y));                /* Roman */
    case 5: y = v * PI / 2; return v3(C(s) * S(2 * y), C(y) * C(y) - C(s) * C(s) * S(y) * S(y), S(s) * S(2 * y));                /* cross-cap */
    case 6: r = v * a[1]; x = r * C(s), y = r * S(s); return v3(x - x * x * x / 3 + x * y * y, x * x - y * y, y - y * y * y / 3 + y * x * x);   /* Enneper */
    case 7: x = v * 2 - 1, r = (u - 0.5f) * TAU * a[1]; return v3(x * C(r), (u - 0.5f) * 2.6f, x * S(r));                        /* helicoid */
    case 8: x = (v - 0.5f) * 3.4f; return v3(coshf(x) * C(s), x * 1.3f, coshf(x) * S(s));
    case 9: x = u * 4 * PI, y = 0.02f + v * 1.9f; return v3(C(x) * S(y), (C(y) + logf(tanf(y / 2))) * 0.8f + 0.2f * x, S(x) * S(y));             /* Dini */
    case 10: {                                                                                                                /* breather */
        float b = 0.4f, w = sqrtf(1 - b * b), p = (u - 0.5f) * 26, q = (v - 0.5f) * 74, d = b * (powf(w * coshf(b * p), 2) + powf(b * S(w * q), 2));
        x = -p + 2 * w * w * coshf(b * p) * sinhf(b * p) / d;
        return v3(2 * w * coshf(b * p) * (-w * C(q) * C(w * q) - S(q) * S(w * q)) / d, x, 2 * w * coshf(b * p) * (-w * S(q) * C(w * q) + C(q) * S(w * q)) / d);
    }
    case 11: {                                                                                                                /* Kuen */
        float p = (u - 0.5f) * 9, q = 0.03f + v * (PI - 0.06f), d = 1 + p * p * S(q) * S(q);
        return v3(2 * (C(p) + p * S(p)) * S(q) / d, logf(tanf(q / 2)) + 2 * C(q) / d, 2 * (S(p) - p * C(p)) * S(q) / d);
    }
    case 12: {                                                                                                                /* sea shells: turns, growth, height, how round, ribs */
        float w = u * a[1] * TAU, g = expf(a[2] * (w - a[1] * TAU)), rib = 1 + a[5] * S(w * 12);
        return v3((1 + a[4] * C(t) * rib) * g * C(w), (a[3] * (1 - g) + a[4] * S(t) * rib * g) * 1.0f, (1 + a[4] * C(t) * rib) * g * S(w));
    }
    case 13: r = 1 + a[1] * C(t); return v3(r * C(s), a[1] * S(t), r * S(s));
    case 14: r = a[1] * C(t) * 0.7f, y = a[1] * S(t); return v3((1 + r * C(s / 3) - y * S(s / 3)) * C(s), r * S(s / 3) + y * C(s / 3), (1 + r * C(s / 3) - y * S(s / 3)) * S(s));
    case 15: {                                                                                                                /* superformula */
        float th = s - PI, ph = (v - 0.5f) * PI, r1 = superr(th, a[1], a[2], a[3], a[3]), r2 = superr(ph, a[4], a[5], a[6], a[6]);
        return v3(r1 * C(th) * r2 * C(ph), r2 * S(ph), r1 * S(th) * r2 * C(ph));
    }
    case 16: {                                                                                                                /* sphere with waves of sines */
        float th = v * PI;
        r = powf(S(a[1] * th), a[2]) + powf(C(a[3] * th), a[4]) + powf(S(a[5] * s), a[6]) + powf(C(a[7] * s), a[6]);
        return v3(r * S(th) * C(s), r * C(th), r * S(th) * S(s));
    }
    case 17: r = v * 1.6f; return v3(r * C(s), 0.55f * S(r * a[1]) / (1 + r * 1.2f) * (1 + 0.5f * C(s * a[2])), r * S(s));           /* ripples */
    case 18: x = 0.12f + v * 2.2f, r = 0.16f / x; return v3(r * C(s) * 1.6f, 1.6f - x * 1.4f, r * S(s) * 1.6f);                        /* trumpet */
    case 19: r = v * 1.3f; return v3(r * C(s), 0.5f * powf(r, a[1]) * C(a[1] * s), r * S(s));                                        /* saddles */
    case 20: y = (v - 0.5f) * 2.6f, r = sqrtf(0.22f + y * y * 0.5f); return v3(r * C(s), y, r * S(s));
    case 21: y = (v - 0.5f) * PI; return v3(sgnpow(C(y), a[1]) * sgnpow(C(s), a[2]), sgnpow(S(y), a[1]), sgnpow(C(y), a[1]) * sgnpow(S(s), a[2]));
    case 22: x = (u - 0.5f) * TAU * 1.5f, y = (v - 0.5f) * TAU * 1.5f; return v3(x * 0.3f, 0.35f * S(x) * C(y) + 0.12f * S(3 * x + y), y * 0.3f);   /* dunes */
    case 23: r = 0.25f + 0.9f * v; return v3(r * C(s), (1 - v) * (1 - v) * -1.6f + 0.15f * v * S(s * 6), r * S(s));                        /* a hole in space */
    case 24: y = v * 2 - 1; x = s + y * 2.2f; r = 0.75f + 0.25f * C(3 * s); return v3(r * C(x), y * 1.5f, r * S(x));                    /* a twisted column */
    default: y = (v - 0.5f) * PI, r = 1 + 0.25f * S(a[1] * s + a[2] * y) * C(y); return v3(r * C(y) * C(s), r * S(y), r * C(y) * S(s));
    }
}
static void surface(Kit *k, const float *a) {
    sheet(k, surf, a);
    k->s.push = 0.28f, k->pitch = 0.3f;
    if (a[0] == 17 || a[0] == 22 || a[0] == 19) k->pitch = 0.6f;
}
static float fields(V p, const float *a) {
    float x = p.x * a[1], y = p.y * a[1], z = p.z * a[1];
    switch ((int)a[0]) {
    case 0: return S(x) * C(y) + S(y) * C(z) + S(z) * C(x);
    case 1: return C(x) + C(y) + C(z);
    case 2: return S(x) * S(y) * S(z) + S(x) * C(y) * C(z) + C(x) * S(y) * C(z) + C(x) * C(y) * S(z);
    case 3: { float q = x * x + 2.25f * z * z + y * y - 1; return q * q * q - x * x * y * y * y - 0.1125f * z * z * y * y * y; }                 /* a heart */
    case 4: return x * x * x * x - 5 * x * x + y * y * y * y - 5 * y * y + z * z * z * z - 5 * z * z + 11.8f;
    case 5: {                                                                                                                                /* Barth's sextic */
        float f = 2.618034f, q = x * x + y * y + z * z - 1;
        return 4 * (f * x * x - y * y) * (f * y * y - z * z) * (f * z * z - x * x) - (1 + 2 * 1.618034f) * q * q;
    }
    case 6: {                                                                                                                                /* Chmutov */
        float q = 0, c[3] = { x, y, z };
        for (int i = 0; i < 3; i++) { float s = c[i] * c[i]; q += 32 * s * s * s - 48 * s * s + 18 * s - 1; }
        return q;
    }
    case 7: { float q = x * (x - 1) * (x - 1) * (x - 2) + y * y; return q * q + z * z - 0.01f; }                                                 /* two holes */
    case 8: { float q = 0; for (int i = 0; i < 9; i++) { float t = (float)i; V c = v3(1.0f * S(t * 2.4f), 0.95f * S(t * 1.7f + 1), 0.9f * C(t * 3.1f)); V d = v_sub(p, c); q += 0.10f / (v_dot(d, d) + 0.01f); } return 1 - q * 0.80f; }
    case 9: return 3 * (C(x) + C(y) + C(z)) + 4 * C(x) * C(y) * C(z);
    case 10: { float q = x * x + y * y + z * z; return (q - 1.1f) * (q - 1.1f) - 3 * (x * x * y * y + y * y * z * z + z * z * x * x) * 0.5f + 0.02f; }
    case 11: return S(x) * S(y) + S(y) * S(z) + S(z) * S(x) + S(3 * x) * 0.3f;
    default: return kit_noise(x + 7, y, z) + 0.5f * kit_noise(x * 2, y * 2 + 3, z * 2);
    }
}
static void implicit(Kit *k, const float *a) { field(k, fields, a, a[2], 196608); k->s.push = 0.22f, k->pitch = 0.3f; if (a[0] == 3) k->flat = true, k->s.beat = 0.35f, k->pitch = 0.05f; }

/* Legendre, for the forms of sound in a ball. */
static float legendre(int l, int m, float x) {
    float p = 1, f = 1, s = sqrtf(fmaxf(1 - x * x, 0));
    for (int i = 0; i < m; i++) p *= -f * s, f += 2;
    if (l == m) return p;
    float q = x * (float)(2 * m + 1) * p;
    for (int i = m + 2; i <= l; i++) { float n = (x * (float)(2 * i - 1) * q - (float)(i + m - 1) * p) / (float)(i - m); p = q, q = n; }
    return q;
}
static V harmonic(float u, float v, const float *a) {
    float th = v * PI, s = u * TAU, r = fabsf(legendre((int)a[0], (int)a[1], C(th)) * C(a[1] * s)) / a[2] + a[3];
    return v3(r * S(th) * C(s), r * C(th), r * S(th) * S(s));
}
static void orbital(Kit *k, const float *a) { sheet(k, harmonic, a); k->s.push = 0.4f, k->s.beat = 0.1f; }
static void chladni(Kit *k, const float *a) {    /* sand on a plate that sounds */
    for (int i = 0, t = 0; i < k->cap && t < 1 << 26; t++) {
        float x = kit_rnd(k) * 2 - 1, y = kit_rnd(k) * 2 - 1, c = C(a[0] * PI * x) * C(a[1] * PI * y) - a[2] * C(a[1] * PI * x) * C(a[0] * PI * y);
        if (a[3] > 0 && x * x + y * y > 1) continue;
        if (fabsf(c) > 0.05f + 0.25f * kit_rnd(k) * kit_rnd(k) * kit_rnd(k)) continue;
        dot(k, v3(x, 0, y), v3(0, 3, 0), hypotf(x, y) * 0.7f), i++;
    }
    k->pitch = 1.0f, k->s.push = 0.35f;
}

/* ---- solids, and four dimensions ----------------------------------------------------------------------------------- */

static int corners(int kind, V *v) {
    const float g = 1.618034f, h = 0.618034f;
    int n = 0;
    for (int i = 0; i < 8; i++) {
        float a = i & 1 ? 1.0f : -1.0f, b = i & 2 ? 1.0f : -1.0f, c = i & 4 ? 1.0f : -1.0f;
        if (kind == 0 && (a * b * c > 0)) v[n++] = v3(a, b, c);
        if (kind == 1 || kind == 3) v[n++] = v3(a, b, c);
        if (i < 4) {
            if (kind == 3) v[n++] = v3(0, a * h, b * g), v[n++] = v3(a * h, b * g, 0), v[n++] = v3(a * g, 0, b * h);
            if (kind == 4) v[n++] = v3(0, a, b * g), v[n++] = v3(a, b * g, 0), v[n++] = v3(a * g, 0, b);
            if (kind == 5) v[n++] = v3(a, b, 0), v[n++] = v3(a, 0, b), v[n++] = v3(0, a, b);
        }
        if (kind == 2 && i < 2) v[n++] = v3(a, 0, 0), v[n++] = v3(0, a, 0), v[n++] = v3(0, 0, a);
        if (kind == 6) {
            if (i < 4) v[n++] = v3(0, a, b * 3 * g), v[n++] = v3(a, b * 3 * g, 0), v[n++] = v3(a * 3 * g, 0, b);
            v[n++] = v3(a * 2, b * (1 + 2 * g), c * g), v[n++] = v3(b * (1 + 2 * g), c * g, a * 2), v[n++] = v3(c * g, a * 2, b * (1 + 2 * g));
            v[n++] = v3(a, b * (2 + g), c * 2 * g), v[n++] = v3(b * (2 + g), c * 2 * g, a), v[n++] = v3(c * 2 * g, a, b * (2 + g));
        }
    }
    return n;
}
static void wires(Kit *k, int kind, float size, float r) {
    V v[64];
    int n = corners(kind, v);
    float best = 1e9f;
    for (int i = 0; i < n; i++) for (int j = 0; j < i; j++) best = fminf(best, v_len(v_sub(v[i], v[j])));
    for (int i = 0; i < n; i++) {
        float l = size / v_len(v[0]);
        for (int j = 0; j < i; j++) if (v_len(v_sub(v[i], v[j])) < best * 1.02f) rod(k, v[i].x * l, v[i].y * l, v[i].z * l, v[j].x * l, v[j].y * l, v[j].z * l, r, r);
        ball(k, v[i].x * l, v[i].y * l, v[i].z * l, r * 2.2f, r * 2.2f, r * 2.2f);
    }
}
static void solid(Kit *k, const float *a) {
    int kind = (int)a[0];
    k->open = true;
    if (kind < 10) { wires(k, kind, 1.6f, 0.035f); if (a[1] > 0) wires(k, (int)a[1], 1.0f, 0.02f); if (a[2] > 0) wires(k, (int)a[2], 0.55f, 0.015f); }
    else if (kind == 10) { wires(k, 0, 1.6f, 0.035f); turn(k, 'y', 90); wires(k, 0, 1.6f, 0.035f); }
    else if (kind == 11) for (int i = 0; i < 7; i++) { push(k), turn(k, 'y', (float)i * 13), turn(k, 'x', (float)i * 9), ears(k, (float)i / 7, (float)i / 7), wires(k, 1, 1.7f - 0.22f * (float)i, 0.014f), pop(k); }
    else {                                       /* spikes on the directions of a solid */
        V v[64];
        int n = corners(kind - 12, v);
        ears(k, 0, 0.2f), ball(k, 0, 0, 0, 0.55f, 0.55f, 0.55f);
        for (int i = 0; i < n; i++) { V u = v_mul(v_unit(v[i]), 1.7f), w = v_mul(v_unit(v[i]), 0.4f); ears(k, 0.2f, 1), rod(k, w.x, w.y, w.z, u.x, u.y, u.z, 0.30f, 0.005f); }
    }
    k->s.push = 0.3f, k->pitch = 0.35f;
}
static void geodesic(Kit *k, const float *a) {
    (void)a;
    V v[12];
    int n = corners(4, v);
    const float e = v_len(v_sub(v[0], v[0])) + 2.0f;
    for (int i = 0; i < n; i++) for (int j = 0; j < i; j++) for (int h = 0; h < j; h++) {
        if (v_len(v_sub(v[i], v[j])) > e * 1.02f || v_len(v_sub(v[i], v[h])) > e * 1.02f || v_len(v_sub(v[j], v[h])) > e * 1.02f) continue;
        enum { D = 4 };
        for (int p = 0; p < D; p++) for (int q = 0; q < D - p; q++) {
            V c[3];
            for (int s = 0; s < 3; s++) { float x = (float)(p + (s == 1)) / D, y = (float)(q + (s == 2)) / D; c[s] = v_unit(v_add(v_add(v_mul(v[i], 1 - x - y), v_mul(v[j], x)), v_mul(v[h], y))); }
            for (int s = 0; s < 3; s++) rod(k, c[s].x, c[s].y, c[s].z, c[(s + 1) % 3].x, c[(s + 1) % 3].y, c[(s + 1) % 3].z, 0.012f, 0.012f);
        }
    }
    k->open = true, k->s.push = 0.4f;
}
typedef struct V4 { float c[4]; } V4;
static void poly4(Kit *k, const float *a) {
    static V4 v[600];
    int kind = (int)a[0], n = 0;
    const float g = 1.618034f, h = 0.618034f;
    if (kind == 0 || kind == 3 || kind == 4) for (int i = 0; i < 16; i++) { for (int j = 0; j < 4; j++) v[n].c[j] = i >> j & 1 ? 1.0f : -1.0f; n++; }
    if (kind == 1) { static const float F[5][4] = { { 1, 1, 1, -0.4472f }, { 1, -1, -1, -0.4472f }, { -1, 1, -1, -0.4472f }, { -1, -1, 1, -0.4472f }, { 0, 0, 0, 1.78885f } }; memcpy(v, F, sizeof F), n = 5; }
    if (kind == 2 || kind == 3 || kind == 4) for (int i = 0; i < 8; i++) { memset(&v[n], 0, sizeof v[0]); v[n++].c[i / 2] = i & 1 ? 2.0f : -2.0f; }
    if (kind == 4) {                             /* 600-cell: also 96 even orders of (g, 1, 1/g, 0) */
        static const int E[12][4] = { { 0, 1, 2, 3 }, { 0, 2, 3, 1 }, { 0, 3, 1, 2 }, { 1, 0, 3, 2 }, { 1, 2, 0, 3 }, { 1, 3, 2, 0 }, { 2, 0, 1, 3 }, { 2, 1, 3, 0 }, { 2, 3, 0, 1 }, { 3, 0, 2, 1 }, { 3, 1, 0, 2 }, { 3, 2, 1, 0 } };
        for (int e = 0; e < 12; e++) for (int s = 0; s < 8; s++) { v[n].c[E[e][0]] = s & 1 ? g : -g, v[n].c[E[e][1]] = s & 2 ? 1.0f : -1.0f, v[n].c[E[e][2]] = s & 4 ? h : -h, v[n++].c[E[e][3]] = 0; }
    }
    if (kind == 5) for (int i = 0; i < (int)a[1]; i++) for (int j = 0; j < (int)a[2]; j++) { float x = (float)i / a[1] * TAU, y = (float)j / a[2] * TAU; v[n++] = (V4){ { C(x), S(x), C(y), S(y) } }; }
    static short edge[2000][2];
    int ne = 0;
    float best = 1e9f;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < n; i++) for (int j = 0; j < i; j++) {
            float d = 0;
            for (int c = 0; c < 4; c++) d += (v[i].c[c] - v[j].c[c]) * (v[i].c[c] - v[j].c[c]);
            if (kind == 5) {                     /* both circles: near in one, the same in the other */
                int i0 = i / (int)a[2], i1 = i % (int)a[2], j0 = j / (int)a[2], j1 = j % (int)a[2], d0 = abs(i0 - j0), d1 = abs(i1 - j1);
                bool near0 = d0 == 1 || d0 == (int)a[1] - 1, near1 = d1 == 1 || d1 == (int)a[2] - 1;
                if (pass && ne < 2000 && ((near0 && !d1) || (near1 && !d0))) edge[ne][0] = (short)i, edge[ne++][1] = (short)j;
            } else if (!pass) best = fminf(best, d);
            else if (d < best * 1.03f && ne < 2000) edge[ne][0] = (short)i, edge[ne++][1] = (short)j;
        }
    for (int i = 0; i < k->cap && ne; i++) {
        const short *e = edge[i % ne];
        float f = kit_rnd(k), p[4];
        for (int c = 0; c < 4; c++) p[c] = v[e[0]].c[c] * f + v[e[1]].c[c] * (1 - f);
        dot(k, v3(p[0], p[1], p[2]), v3(p[3], 0, 0), fabsf(f - 0.5f) * 1.2f + 0.4f * (float)(i % ne) / (float)ne);
    }
    k->s.four = 1, k->s.fat = a[3], k->size = 1.5f, k->pitch = 0.25f;
}
static void clifford(Kit *k, const float *a) {
    for (int i = 0; i < k->cap; i++) {
        float x = kit_rnd(k) * TAU, y = kit_rnd(k) * TAU;
        if (a[0] > 0) { x = floorf(x / TAU * a[0]) / a[0] * TAU; if (i & 1) { float t = x; x = y, y = t; } }
        dot(k, v3(C(x), S(x), C(y)), v3(S(y), 0, 0), x / TAU);
    }
    k->s.four = 1, k->s.fat = 0.012f, k->size = 1.3f;
}

/* ---- the lists ------------------------------------------------------------------------------------------------------ */

static const ShapeDef KNOTS[] = {
    { "Trefoil", knot, { 2, 3, 0.42f, 0.10f } }, { "Cinquefoil", knot, { 2, 5, 0.38f, 0.075f } }, { "Seven leaves", knot, { 2, 7, 0.36f, 0.06f } },
    { "Cable", knot, { 3, 4, 0.40f, 0.07f } }, { "Crown knot", knot, { 3, 8, 0.35f, 0.05f } }, { "Basket", knot, { 5, 8, 0.42f, 0.035f } },
    { "Wicker ring", knot, { 8, 21, 0.38f, 0.016f } }, { "Figure eight", line, { 0, 0.07f } }, { "Cat's cradle", line, { 1, 0.045f } },
    { "Loose knot", line, { 2, 0.07f } }, { "Wire cage", line, { 3, 0.035f } }, { "Granny knot", line, { 4, 0.08f } }, { "Infinity", line, { 6, 0.10f, 0, 12, 1 } },
    { "Ball of thread", line, { 7, 0.010f, 1, 40 } }, { "Cyclone", line, { 8, 0.022f, 1, 14 } }, { "Coil", line, { 10, 0.03f, 1, 30 } }, { "Coiled knot", line, { 11, 0.018f, 1, 30 } },
    { "Spirograph", line, { 12, 0.008f, 1, 40, 1 } }, { "Spiral gear", line, { 13, 0.008f, 1, 40 } }, { "Harmonograph", line, { 14, 0.008f, 1, 40 } },
    { "Borromean rings", links, { 0, 0.07f } }, { "Five rings", links, { 1, 0.05f } }, { "Chain", links, { 2, 0.05f } },
    { "Hopf bundle", hopf, { 0.35f, 0.24f } }, { "Hopf lantern", hopf, { 0.75f, 0.14f } },
};
static const ShapeDef CHAOS[] = {
    { "Lorenz butterfly", attractor, { 0, 0.0030f, 1, 1, 20, 1.6f } }, { "Aizawa", attractor, { 1, 0.006f, 0.1f, 0, 0, 1.6f } }, { "Thomas maze", attractor, { 2, 0.035f, 1, 0.1f, 0, 1.5f } },
    { "Halvorsen", attractor, { 3, 0.0025f, -1.5f, -1.5f, 1, 2 } }, { "Roessler", attractor, { 4, 0.008f, 1, 1, 0, 2 } }, { "Dadras", attractor, { 5, 0.004f, 1, 1, 0, 2 } },
    { "Chen", attractor, { 6, 0.0012f, -3, 2, 20, 2 } }, { "Sprott ring", attractor, { 7, 0.012f, 1, 1, 0, 2 } }, { "Rabinovich", attractor, { 8, 0.004f, -1, 0, 0.5f, 2 } },
    { "Burke and Shaw", attractor, { 9, 0.0028f, 0.6f, 0, 0, 2 } }, { "Arneodo", attractor, { 10, 0.006f, 0.2f, 0.2f, -0.75f, 2 } }, { "Newton and Leipnik", attractor, { 11, 0.009f, 0.35f, 0, -0.16f, 2 } },
    { "Three scrolls", attractor, { 12, 0.0006f, -0.3f, -0.1f, 1, 2 } }, { "Storm of 1984", attractor, { 13, 0.006f, 1, 0, 0, 2 } }, { "Rikitake", attractor, { 14, 0.010f, 1, 0, 0.5f, 2 } },
    { "Lu", attractor, { 15, 0.0012f, 0.1f, 0.3f, -0.6f, 2 } }, { "Four wings", attractor, { 16, 0.03f, 1.3f, -0.18f, 0.01f, 2 } }, { "Sprott knot", attractor, { 17, 0.008f, 0.63f, 0.47f, -0.54f, 2 } },
    { "Bouali", attractor, { 18, 0.006f, 1, 0.1f, 0.1f, 2 } }, { "Nose and Hoover", attractor, { 19, 0.012f, 0, 5, 0, 2 } }, { "Market", attractor, { 20, 0.004f, 0.1f, 4, 0, 2 } },
    { "Clifford cloth", dust, { 0, -1.4f, 1.6f, 1.0f, 0.7f } }, { "Clifford smoke", dust, { 0, 1.7f, 1.7f, 0.6f, 1.2f } }, { "Clifford eye", dust, { 0, -1.8f, -2.0f, -0.5f, -0.9f } },
    { "Pickover", dust, { 1, 2.24f, 0.43f, -0.65f, -2.43f } }, { "De Jong silk", dust, { 2, -2.0f, -2.0f, -1.2f, 2.0f } }, { "De Jong wings", dust, { 2, 1.4f, -2.3f, 2.4f, -2.1f } },
};
static const ShapeDef FRACTALS[] = {
    { "Sierpinski pyramid", copies, { 0, 4, 0.5f } }, { "Crystal of crystals", copies, { 2, 3, 0.5f } }, { "Menger sponge", copies, { 20, 2, 0.33333f } }, { "Cross sponge", copies, { 21, 2, 0.33333f } }, { "Cantor cubes", copies, { 1, 2, 0.36f } },
    { "Snow cube", copies, { 22, 2, 0.33333f } }, { "Star of stars", copies, { 4, 2, 0.382f } }, { "Ball of balls", copies, { 3, 2, 0.28f } }, { "Fern", affine, { 0, 2 } }, { "Fern circle", affine, { 0, 7 } },
    { "Lace tree", affine, { 1, 3 } }, { "Maple fractal", affine, { 2, 2 } }, { "Binary tree", tree, { 8, 32, 2, 0.76f, 0, 0.3f } }, { "Coral", tree, { 6, 38, 3, 0.74f, 0, 0.1f } },
    { "Lungs", tree, { 5, 44, 4, 0.72f, 0.05f, 0.05f } }, { "Lightning", lightning, { 0 } }, { "Mandelbulb", solid_bulb, { 8, 0 } }, { "Bulb of four", solid_bulb, { 4, 0 } },
    { "Bulb of three", solid_bulb, { 3, 0.5f } }, { "Spiny bulb", solid_bulb, { 12, 0 } }, { "Twisted bulb", solid_bulb, { 7, 1.2f } },
    { "Julia cloud", solid_julia, { -0.2f, 0.8f, 0, 0, 0 } }, { "Julia bone", solid_julia, { -1, 0.2f, 0, 0, 0 } }, { "Julia claw", solid_julia, { -0.291f, -0.399f, 0.339f, 0.437f, 0 } },
    { "Julia coil", solid_julia, { -0.125f, -0.256f, 0.847f, 0.0895f, 0 } }, { "Julia root", solid_julia, { -0.213f, -0.041f, -0.563f, -0.560f, 0 } },
    { "Mandelbrot land", relief, { 0, -0.6f, 0, 3.0f } },
    { "Burning ship", relief, { 1, -0.45f, -0.5f, 3.2f } }, { "Julia land", relief, { 2, 0, 0, 3.0f, -0.8f, 0.156f } }, { "Dragon land", relief, { 2, 0, 0, 3.0f, -0.123f, 0.745f } },
    { "Hilbert cube", hilbert, { 3 } }, { "Hilbert maze", hilbert, { 4 } }, { "Dragon curve", dragon, { 0.5f } }, { "Bubbles", bubbles, { 0 } }, { "Foam", bubbles, { 1 } },
    { "Snow crystal", flake, { 3, 0 } }, { "Snow star", flake, { 11, 1 } }, { "Snow feather", flake, { 21, 0.4f } },
};
static const ShapeDef SURFACES[] = {
    { "Moebius band", surface, { 0, 1 } }, { "Triple band", surface, { 0, 3 } }, { "Klein bottle", surface, { 1 } }, { "Klein ring", surface, { 2 } }, { "Boy's surface", surface, { 3 } },
    { "Roman surface", surface, { 4 } }, { "Cross cap", surface, { 5 } }, { "Enneper", surface, { 6, 1.9f } }, { "Spiral stairs", surface, { 7, 2.0f } }, { "Catenoid", surface, { 8 } },
    { "Dini horn", surface, { 9 } }, { "Breather", surface, { 10 } }, { "Kuen", surface, { 11 } }, { "Nautilus", surface, { 12, 3, 0.17f, 0, 0.62f, 0 } },
    { "Conch", surface, { 12, 6, 0.10f, 2.4f, 0.60f, 0.06f } }, { "Turret shell", surface, { 12, 11, 0.055f, 6.0f, 0.75f, 0.03f } }, { "Ammonite", surface, { 12, 5, 0.085f, 0, 0.27f, 0.14f } },
    { "Ring", surface, { 13, 0.42f } }, { "Umbilic ring", surface, { 14, 0.5f } }, { "Star fruit", surface, { 15, 5, 0.3f, 1.7f, 4, 1, 1 } }, { "Sea urchin", surface, { 15, 16, 0.6f, 1.2f, 12, 0.8f, 1.2f } },
    { "Pillow star", surface, { 15, 6, 1, 1.4f, 6, 1, 1.4f } }, { "Spinning top", surface, { 15, 3, 4.5f, 10, 4, 2, 2 } }, { "Cross flower", surface, { 15, 8, 0.5f, 0.5f, 4, 10, 10 } },
    { "Jewel", surface, { 15, 7, 20, 20, 4, 8, 8 } }, { "Sine ball 1", surface, { 16, 4, 2, 3, 2, 5, 2, 4 } }, { "Sine ball 2", surface, { 16, 2, 3, 6, 2, 8, 4, 2 } }, { "Sine ball 3", surface, { 16, 6, 2, 2, 3, 3, 2, 6 } },
    { "Ripples", surface, { 17, 11, 0 } }, { "Ripple star", surface, { 17, 8, 6 } }, { "Gabriel's horn", surface, { 18 } }, { "Monkey saddle", surface, { 19, 3 } }, { "Six saddle", surface, { 19, 6 } },
    { "Cooling tower", surface, { 20 } }, { "Star pillow", surface, { 21, 2.6f, 2.6f } }, { "Soft cube", surface, { 21, 0.35f, 0.35f } }, { "Dunes", surface, { 22 } }, { "Gravity well", surface, { 23 } },
    { "Twisted column", surface, { 24 } }, { "Swirl ball", surface, { 25, 6, 8 } }, { "Ribbed melon", surface, { 25, 12, 0 } },
    { "Gyroid", implicit, { 0, 4.2f, 1.6f } }, { "Gyroid cube", implicit, { 0, 5.0f, -1.3f } }, { "Schwarz pipes", implicit, { 1, 4.4f, 1.6f } }, { "Diamond pipes", implicit, { 2, 3.9f, 1.6f } },
    { "Neovius", implicit, { 9, 3.6f, 1.6f } }, { "Heart", implicit, { 3, 1, 1.5f } }, { "Tangle cube", implicit, { 4, 1.55f, 1.65f } }, { "Barth star", implicit, { 5, 1.1f, 1.6f } },
    { "Swiss cube", implicit, { 6, 0.72f, -1.45f } }, { "Double ring", implicit, { 7, 1, 2.3f } }, { "Lava lamp", implicit, { 8, 1, 2.0f } }, { "Orbit cage", implicit, { 10, 1, 1.9f } },
    { "Wax", implicit, { 11, 3.5f, 1.6f } }, { "Bone sponge", implicit, { 12, 2.6f, 1.6f } },
    { "Orbital 3", orbital, { 3, 2, 15, 0.05f } }, { "Orbital 4", orbital, { 4, 2, 16, 0.05f } }, { "Orbital 5", orbital, { 5, 3, 130, 0.05f } }, { "Orbital 6", orbital, { 6, 0, 1, 0.05f } },
    { "Orbital 8", orbital, { 8, 4, 2600, 0.08f } }, { "Orbital 9", orbital, { 9, 6, 300000, 0.08f } },
    { "Chladni 3-5", chladni, { 3, 5, 1, 0 } }, { "Chladni 2-7", chladni, { 2, 7, 1, 0 } }, { "Chladni 4-9", chladni, { 4, 9, 1, 1 } }, { "Chladni 6-7", chladni, { 6, 7, -1, 1 } },
};
static const ShapeDef SOLIDS[] = {
    { "Tetrahedron", solid, { 0, 0, 0 } }, { "Cube", solid, { 1, 2, 0 } }, { "Octahedron", solid, { 2, 1, 0 } }, { "Dodecahedron", solid, { 3, 4, 0 } }, { "Icosahedron", solid, { 4, 3, 0 } },
    { "Cuboctahedron", solid, { 5, 2, 0 } }, { "Carbon 60", solid, { 6, 0, 0 } }, { "Kepler's nest", solid, { 3, 1, 2 } }, { "Star tetrahedron", solid, { 10 } }, { "Cubes in cubes", solid, { 11 } },
    { "Twelve spikes", solid, { 16 } }, { "Twenty spikes", solid, { 15 } }, { "Virus", solid, { 18 } }, { "Geodesic dome", geodesic, { 0 } },
    { "Tesseract", poly4, { 0, 0, 0, 0.05f } }, { "Five cell", poly4, { 1, 0, 0, 0.06f } }, { "Sixteen cell", poly4, { 2, 0, 0, 0.05f } }, { "Twenty-four cell", poly4, { 3, 0, 0, 0.035f } },
    { "Six hundred cell", poly4, { 4, 0, 0, 0.014f } }, { "Duoprism 5-7", poly4, { 5, 5, 7, 0.035f } }, { "Duoprism 12-12", poly4, { 5, 12, 12, 0.018f } },
    { "Clifford torus", clifford, { 0 } }, { "Clifford net", clifford, { 18 } },
};
#define G(name, list) { name, list, N(list) }
const ShapeGroup SHAPES_MATH[] = { G("Knots", KNOTS), G("Chaos", CHAOS), G("Fractals", FRACTALS), G("Surfaces", SURFACES), G("Solids and 4D", SOLIDS) };
const int SHAPES_MATH_N = N(SHAPES_MATH);
