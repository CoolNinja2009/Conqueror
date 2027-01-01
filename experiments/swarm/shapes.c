/* shapes.c: the kit that makes the shapes (shapes.h): brushes, the share of points for each part, and the last size and place. */
#include "shapes.h"
#include "shapes_own.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "plat_sync.h"

#define TAU 6.2831853f

typedef enum PartKind { P_BALL, P_BOX, P_TUBE, P_LATHE, P_CUT, P_SHEET } PartKind;
typedef struct Part {
    PartKind kind;
    float m[12], inv[12];
    float a[4];
    int at, n;              /* in the arena */
    SurfFn f;
    float arg[8];
    float ear0, ear1, limb, area;
    bool mirror, solid;
} Part;

/* ---- numbers ------------------------------------------------------------------------------------------------------ */

V v_add(V a, V b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
V v_sub(V a, V b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
V v_mul(V a, float s) { return v3(a.x * s, a.y * s, a.z * s); }
V v_cross(V a, V b) { return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
float v_dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float v_len(V a) { return sqrtf(v_dot(a, a)); }
V v_unit(V a) { float l = v_len(a); return l > 1e-9f ? v_mul(a, 1 / l) : v3(0, 1, 0); }

static uint32_t step(uint32_t *s) { uint32_t x = *s; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return *s = x; }
static float rnd(uint32_t *s) { return (float)(step(s) >> 8) / 16777216.0f; }
float kit_rnd(Kit *k) { return rnd(&k->seed); }
float kit_gauss(Kit *k) { return sqrtf(-2 * logf(kit_rnd(k) + 1e-7f)) * cosf(TAU * kit_rnd(k)); }
static V dir(uint32_t *s) { float z = 2 * rnd(s) - 1, a = TAU * rnd(s), r = sqrtf(1 - z * z); return v3(r * cosf(a), z, r * sinf(a)); }
V kit_dir(Kit *k) { return dir(&k->seed); }

static float lattice(int x, int y, int z) {
    uint32_t h = (uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u ^ (uint32_t)z * 83492791u;
    h ^= h >> 16, h *= 0x7feb352du, h ^= h >> 15, h *= 0x846ca68bu, h ^= h >> 16;
    return (float)(h & 65535u) / 32767.5f - 1;
}
float kit_noise(float x, float y, float z) {
    float fx = floorf(x), fy = floorf(y), fz = floorf(z), u = x - fx, v = y - fy, w = z - fz, sum = 0;
    u = u * u * (3 - 2 * u), v = v * v * (3 - 2 * v), w = w * w * (3 - 2 * w);
    for (int i = 0; i < 8; i++)
        sum += lattice((int)fx + (i & 1), (int)fy + (i >> 1 & 1), (int)fz + (i >> 2)) * (i & 1 ? u : 1 - u) * (i & 2 ? v : 1 - v) * (i & 4 ? w : 1 - w);
    return sum;
}

/* ---- where the next part goes ------------------------------------------------------------------------------------- */

static V apply(const float *m, V p) { return v3(m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3], m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7], m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]); }
static void times(float *m, const float *b) {
    float r[12];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 4; j++) r[i * 4 + j] = m[i * 4] * b[j] + m[i * 4 + 1] * b[4 + j] + m[i * 4 + 2] * b[8 + j] + (j == 3 ? m[i * 4 + 3] : 0);
    memcpy(m, r, sizeof r);
}
static float det(const float *m) { return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]); }
static void invert(const float *m, float *r) {
    float d = det(m);
    d = fabsf(d) > 1e-20f ? 1 / d : 0;
    r[0] = (m[5] * m[10] - m[6] * m[9]) * d, r[1] = (m[2] * m[9] - m[1] * m[10]) * d, r[2] = (m[1] * m[6] - m[2] * m[5]) * d;
    r[4] = (m[6] * m[8] - m[4] * m[10]) * d, r[5] = (m[0] * m[10] - m[2] * m[8]) * d, r[6] = (m[2] * m[4] - m[0] * m[6]) * d;
    r[8] = (m[4] * m[9] - m[5] * m[8]) * d, r[9] = (m[1] * m[8] - m[0] * m[9]) * d, r[10] = (m[0] * m[5] - m[1] * m[4]) * d;
    for (int i = 0; i < 3; i++) r[i * 4 + 3] = -(r[i * 4] * m[3] + r[i * 4 + 1] * m[7] + r[i * 4 + 2] * m[11]);
}
/* A normal goes through the inverse the other way around. */
static V apply_n(const float *inv, V n) { return v_unit(v3(inv[0] * n.x + inv[4] * n.y + inv[8] * n.z, inv[1] * n.x + inv[5] * n.y + inv[9] * n.z, inv[2] * n.x + inv[6] * n.y + inv[10] * n.z)); }

void push(Kit *k) { if (k->depth < 24) memcpy(k->stack[k->depth], k->m, sizeof k->m); k->depth++; }
void pop(Kit *k) { if (--k->depth < 24) memcpy(k->m, k->stack[k->depth], sizeof k->m); }
void move(Kit *k, float x, float y, float z) { const float b[12] = { 1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z }; times(k->m, b); }
void grow(Kit *k, float x, float y, float z) { const float b[12] = { x, 0, 0, 0, 0, y, 0, 0, 0, 0, z, 0 }; times(k->m, b); }
void turn(Kit *k, char axis, float degrees) {
    float a = degrees * TAU / 360, c = cosf(a), s = sinf(a);
    const float x[12] = { 1, 0, 0, 0, 0, c, -s, 0, 0, s, c, 0 }, y[12] = { c, 0, s, 0, 0, 1, 0, 0, -s, 0, c, 0 }, z[12] = { c, -s, 0, 0, s, c, 0, 0, 0, 0, 1, 0 };
    times(k->m, axis == 'x' ? x : axis == 'y' ? y : z);
}
void ears(Kit *k, float a, float b) { k->ear0 = a, k->ear1 = b; }

/* ---- the brushes -------------------------------------------------------------------------------------------------- */

void dot(Kit *k, V p, V normal, float ear) {
    if (k->n >= k->cap) return;
    V q = apply(k->m, p);
    k->p[k->n++] = (ShapePoint){ q.x, q.y, q.z, ear, normal.x, normal.y, normal.z, k->limb };
}

static Part *part(Kit *k, PartKind kind, float area) {
    static Part none;
    if (k->nparts >= SHAPE_PARTS || !k->part) return &none;
    Part *q = &k->part[k->nparts++];
    memset(q, 0, sizeof *q);
    q->kind = kind, q->ear0 = k->ear0, q->ear1 = k->ear1, q->limb = k->limb, q->mirror = k->mirror;
    memcpy(q->m, k->m, sizeof q->m);
    invert(q->m, q->inv);
    float grown = powf(fabsf(det(q->m)), 2 / 3.0f);
    q->area = area * (grown > 0 ? grown : 1) * k->weight * (k->mirror ? 2 : 1);
    return q;
}
static float *room(Kit *k, int floats, int *at) {
    if (k->used + floats > k->room) {
        int want = (k->used + floats) * 2 + 4096;
        float *a = realloc(k->arena, (size_t)want * sizeof *a);
        if (!a) return NULL;
        k->arena = a, k->room = want;
    }
    *at = k->used, k->used += floats;
    return k->arena + *at;
}

void ball(Kit *k, float x, float y, float z, float rx, float ry, float rz) {
    push(k), move(k, x, y, z), grow(k, rx, ry, rz);
    float a = powf(rx * ry, 1.6f), b = powf(rx * rz, 1.6f), c = powf(ry * rz, 1.6f), g = powf(fabsf(rx * ry * rz), 2 / 3.0f);
    part(k, P_BALL, 2 * TAU * powf((a + b + c) / 3, 1 / 1.6f) / (g > 0 ? g : 1))->solid = !k->open;
    pop(k);
}
void box(Kit *k, float x, float y, float z, float hx, float hy, float hz) {
    push(k), move(k, x, y, z);
    Part *q = part(k, P_BOX, 8 * (hx * hy + hy * hz + hx * hz));
    q->a[0] = hx, q->a[1] = hy, q->a[2] = hz, q->solid = !k->open;
    pop(k);
}
void tube(Kit *k, int n, const float (*c)[4]) {
    if (n < 2) return;
    int at, steps = (n - 1) * 12 + 1;
    float *o = room(k, steps * 5, &at), sum = 0;
    if (!o) return;
    for (int i = 0; i < steps; i++) {
        int s = i / 12 < n - 1 ? i / 12 : n - 2;
        float f = (float)(i - s * 12) / 12;
        const float *p1 = c[s], *p2 = c[s + 1], *p0 = s > 0 ? c[s - 1] : p1, *p3 = s + 2 < n ? c[s + 2] : p2;
        for (int j = 0; j < 4; j++)
            o[i * 5 + j] = 0.5f * (2 * p1[j] + (p2[j] - p0[j]) * f + (2 * p0[j] - 5 * p1[j] + 4 * p2[j] - p3[j]) * f * f + (3 * p1[j] - p0[j] - 3 * p2[j] + p3[j]) * f * f * f);
        if (o[i * 5 + 3] < 0.0005f) o[i * 5 + 3] = 0.0005f;
        if (i) {
            float *a = o + i * 5 - 5, *b = o + i * 5;
            sum += sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])) * (a[3] + b[3]) * 0.5f * TAU;
        }
        o[i * 5 + 4] = sum;
    }
    Part *q = part(k, P_TUBE, sum);
    q->at = at, q->n = steps, q->solid = k->merge;
    if (k->merge) for (int e = 0; e < 2; e++) { const float *p = k->arena + at + (e ? (steps - 1) * 5 : 0); float r = p[3]; if (r > 0.012f) { float a = k->ear0, b = k->ear1; if (a >= 0) k->ear0 = k->ear1 = e ? b : a; ball(k, p[0], p[1], p[2], r, r, r), k->ear0 = a, k->ear1 = b; } }
}
void rod(Kit *k, float x0, float y0, float z0, float x1, float y1, float z1, float r0, float r1) {
    const float c[2][4] = { { x0, y0, z0, r0 }, { x1, y1, z1, r1 } };
    tube(k, 2, c);
}
/* The corners become curves: eight points for each. */
static int bend(const float (*c)[2], int n, bool closed, float (*out)[2]) {
    int m = 0;
    for (int i = 0; i < (closed ? n : n - 1); i++)
        for (int s = 0; s < 8; s++) {
            const float *b = c[i], *d = c[(i + 1) % n], *a = i > 0 ? c[i - 1] : closed ? c[n - 1] : b, *e = i + 2 < n ? c[i + 2] : closed ? c[(i + 2) % n] : d;
            float f = (float)s / 8;
            for (int j = 0; j < 2; j++) out[m][j] = 0.5f * (2 * b[j] + (d[j] - a[j]) * f + (2 * a[j] - 5 * b[j] + 4 * d[j] - e[j]) * f * f + (3 * b[j] - a[j] - 3 * d[j] + e[j]) * f * f * f);
            m++;
        }
    if (!closed) out[m][0] = c[n - 1][0], out[m++][1] = c[n - 1][1];
    return m;
}
void lathe(Kit *k, int n, const float (*c)[2]) {
    float smooth[400][2];
    if (k->soft && n > 2 && n < 48) { n = bend(c, n, false, smooth), c = (const float (*)[2])smooth; for (int i = 0; i < n; i++) if (smooth[i][0] < 0) smooth[i][0] = 0; }
    int at;
    float *o = room(k, n * 3, &at), sum = 0;
    if (!o) return;
    for (int i = 0; i < n; i++) {
        o[i * 3] = c[i][0], o[i * 3 + 1] = c[i][1];
        if (i) sum += hypotf(c[i][0] - c[i - 1][0], c[i][1] - c[i - 1][1]) * (c[i][0] + c[i - 1][0]) * 0.5f * TAU;
        o[i * 3 + 2] = sum;
    }
    Part *q = part(k, P_LATHE, sum);
    q->at = at, q->n = n;
}
void ring(Kit *k, float x, float y, float z, float R, float r, char axis) {
    float c[17][2];
    for (int i = 0; i < 17; i++) c[i][0] = R + r * cosf(TAU * (float)i / 16), c[i][1] = r * sinf(TAU * (float)i / 16);
    push(k), move(k, x, y, z);
    if (axis == 'x') turn(k, 'z', 90);
    if (axis == 'z') turn(k, 'x', 90);
    lathe(k, 17, c);
    pop(k);
}
void wirebox(Kit *k, float x, float y, float z, float hx, float hy, float hz, float r) {
    push(k), move(k, x, y, z);
    for (int i = 0; i < 4; i++) {
        float a = i & 1 ? 1.0f : -1.0f, b = i & 2 ? 1.0f : -1.0f;
        rod(k, -hx, a * hy, b * hz, hx, a * hy, b * hz, r, r), rod(k, a * hx, -hy, b * hz, a * hx, hy, b * hz, r, r), rod(k, a * hx, b * hy, -hz, a * hx, b * hy, hz, r, r);
    }
    pop(k);
}
void cut(Kit *k, int n, const float (*c)[2], float thick) {
    float smooth[400][2];
    if (k->soft && n > 2 && n < 48) n = bend(c, n, true, smooth), c = (const float (*)[2])smooth;
    int at;
    float *o = room(k, n * 3 + 3, &at), sum = 0, area = 0;
    if (!o) return;
    for (int i = 0; i <= n; i++) {
        const float *a = c[i % n], *b = c[(i + n - 1) % n];
        o[i * 3] = a[0], o[i * 3 + 1] = a[1];
        if (i) sum += hypotf(a[0] - b[0], a[1] - b[1]), area += a[0] * b[1] - b[0] * a[1];
        o[i * 3 + 2] = sum;
    }
    float face = fabsf(area), edge = sum * (thick + 0.02f) * 3;         /* the edge gets more points: it draws the form */
    Part *q = part(k, P_CUT, face + edge);
    q->at = at, q->n = n + 1, q->a[0] = thick, q->a[1] = edge / (face + edge);
    float lo0 = 1e9f, lo1 = 1e9f, hi0 = -1e9f, hi1 = -1e9f;
    for (int i = 0; i < n; i++) lo0 = fminf(lo0, c[i][0]), hi0 = fmaxf(hi0, c[i][0]), lo1 = fminf(lo1, c[i][1]), hi1 = fmaxf(hi1, c[i][1]);
    q->arg[0] = lo0, q->arg[1] = hi0, q->arg[2] = lo1, q->arg[3] = hi1;
}

enum { CELLS = 96 };
void sheet(Kit *k, SurfFn f, const float *arg) {
    int at;
    float *o = room(k, CELLS * CELLS, &at), sum = 0;
    V *g = malloc((CELLS + 1) * (CELLS + 1) * sizeof *g);
    if (!o || !g) { free(g); return; }
    for (int i = 0; i <= CELLS; i++) for (int j = 0; j <= CELLS; j++) g[i * (CELLS + 1) + j] = f((float)i / CELLS, (float)j / CELLS, arg);
    for (int i = 0; i < CELLS; i++)
        for (int j = 0; j < CELLS; j++) {
            V a = g[i * (CELLS + 1) + j], b = g[(i + 1) * (CELLS + 1) + j], c = g[i * (CELLS + 1) + j + 1], d = g[(i + 1) * (CELLS + 1) + j + 1];
            float s = v_len(v_cross(v_sub(d, a), v_sub(c, b))) * 0.5f;
            sum += s < 1e4f ? s : 0;
            o[i * CELLS + j] = sum;
        }
    free(g);
    Part *q = part(k, P_SHEET, sum);
    q->at = at, q->f = f;
    if (arg) memcpy(q->arg, arg, sizeof q->arg);
}

void curve(Kit *k, CurveFn f, const float *arg, int n) {
    for (int i = 0; i < n; i++) {
        float s = (float)i / (float)n;
        V p = f(s, arg), t = v_unit(v_sub(f(s + 0.0005f, arg), p));
        dot(k, p, v_unit(v_cross(t, v3(0.2f, 1, 0.1f))), k->ear0 < 0 ? s : k->ear0 + (k->ear1 - k->ear0) * s);
    }
}

typedef struct Dig { FieldFn f; const float *arg; float reach; uint32_t seed; ShapePoint *p; int want, n; } Dig;
static V slope(const Dig *d, V p, float h) {
    float a = d->f(v3(p.x + h, p.y - h, p.z - h), d->arg), b = d->f(v3(p.x - h, p.y - h, p.z + h), d->arg), c = d->f(v3(p.x - h, p.y + h, p.z - h), d->arg), e = d->f(v3(p.x + h, p.y + h, p.z + h), d->arg);
    return v_mul(v3(a - b - c + e, -a - b + c + e, -a + b - c + e), 1 / (4 * h));
}
/* A line through the space in a random direction: each place where the sign changes is on the surface. That gives equal numbers for equal areas. */
static unsigned dig(void *arg) {
    Dig *d = arg;
    float r = fabsf(d->reach);
    for (int tries = 0; d->n < d->want && tries < d->want * 6; tries++) {
        V w = dir(&d->seed), o = v_mul(dir(&d->seed), r * 1.74f * sqrtf(rnd(&d->seed)));
        o = v_sub(o, v_mul(w, v_dot(o, w)));
        float len = r * 1.74f, h = r / 40, t = -len + h * rnd(&d->seed), last = 0;
        bool had = false;
        for (; t < len && d->n < d->want; t += h) {
            V p = v_add(o, v_mul(w, t));
            if (d->reach > 0 ? v_dot(p, p) > r * r : fabsf(p.x) > r || fabsf(p.y) > r || fabsf(p.z) > r) { had = false; continue; }
            float now = d->f(p, d->arg);
            if (had && (now > 0) != (last > 0)) {
                float a = t - h, b = t;
                for (int i = 0; i < 12; i++) {
                    float m = (a + b) * 0.5f;
                    if ((d->f(v_add(o, v_mul(w, m)), d->arg) > 0) == (last > 0)) a = m; else b = m;
                }
                V q = v_add(o, v_mul(w, a)), n = v_unit(slope(d, q, r * 0.003f));
                d->p[d->n++] = (ShapePoint){ q.x, q.y, q.z, -1, n.x, n.y, n.z, -1 };
            }
            last = now, had = true;
        }
    }
    return 0;
}
void field(Kit *k, FieldFn f, const float *arg, float reach, int n) {
    enum { WORKERS = 6 };
    if (n > k->cap - k->n) n = k->cap - k->n;
    Dig d[WORKERS];
    PlatThread *t[WORKERS] = { 0 };
    ShapePoint *base = k->p + k->n;
    int each = n / WORKERS;
    for (int i = 0; i < WORKERS; i++) {
        d[i] = (Dig){ f, arg, reach, k->seed + 7919u * (uint32_t)(i + 1), base + i * each, each, 0 };
        if (i) t[i] = plat_thread_start(dig, &d[i]);
        if (i && !t[i]) dig(&d[i]);
    }
    dig(&d[0]);
    int have = 0;
    for (int i = 0; i < WORKERS; i++) {
        if (t[i]) plat_thread_join(t[i], 0xFFFFFFFFu), plat_thread_free(t[i]);
        memmove(base + have, d[i].p, (size_t)d[i].n * sizeof *base);
        have += d[i].n;
    }
    for (int i = 0; i < have; i++) {
        V p = apply(k->m, v3(base[i].x, base[i].y, base[i].z));
        base[i].x = p.x, base[i].y = p.y, base[i].z = p.z;
    }
    k->n += have;
}

/* ---- from parts to points ----------------------------------------------------------------------------------------- */

static bool in_cut(const float *o, int n, float x, float y) {
    bool in = false;
    for (int i = 1; i < n; i++) {
        float x0 = o[i * 3 - 3], y0 = o[i * 3 - 2], x1 = o[i * 3], y1 = o[i * 3 + 1];
        if ((y0 > y) != (y1 > y) && x < (x1 - x0) * (y - y0) / (y1 - y0) + x0) in = !in;
    }
    return in;
}
static int find(const float *sums, int stride, int n, float want) {       /* the first place with a sum above want */
    int a = 0, b = n - 1;
    while (a < b) { int m = (a + b) / 2; if (sums[m * stride] > want) b = m; else a = m + 1; }
    return a;
}

static void sample(Kit *k, const Part *q, V *p, V *n, float *s) {
    const float *o = k->arena + q->at;
    float a = kit_rnd(k), b = kit_rnd(k);
    switch (q->kind) {
    case P_BALL: *n = kit_dir(k), *p = *n, *s = p->y * 0.5f + 0.5f; break;
    case P_BOX: {
        float x = q->a[0], y = q->a[1], z = q->a[2], w = kit_rnd(k) * (x * y + y * z + x * z), side = a < 0.5f ? 1.0f : -1.0f, u = b * 2 - 1, v = kit_rnd(k) * 2 - 1;
        if (kit_rnd(k) < 0.22f) u = u < 0 ? -1.0f : 1.0f;                  /* the edges draw the box */
        if (w < x * y) *p = a < 0.25f || a > 0.75f ? v3(u * x, v * y, side * z) : v3(v * x, u * y, side * z), *n = v3(0, 0, side);
        else if (w < x * y + y * z) *p = a < 0.25f || a > 0.75f ? v3(side * x, u * y, v * z) : v3(side * x, v * y, u * z), *n = v3(side, 0, 0);
        else *p = a < 0.25f || a > 0.75f ? v3(u * x, side * y, v * z) : v3(v * x, side * y, u * z), *n = v3(0, side, 0);
        *s = y > 0 ? p->y / y * 0.5f + 0.5f : 0.5f;
        break;
    }
    case P_TUBE: {
        int i = find(o + 4, 5, q->n, a * o[(q->n - 1) * 5 + 4]);
        if (i < 1) i = 1;
        const float *c = o + i * 5 - 5, *d = o + i * 5;
        V t = v_unit(v3(d[0] - c[0], d[1] - c[1], d[2] - c[2])), u = v_unit(v_cross(t, fabsf(t.y) < 0.9f ? v3(0, 1, 0) : v3(1, 0, 0))), v = v_cross(t, u);
        float f = kit_rnd(k), r = c[3] + (d[3] - c[3]) * f;
        *n = v_add(v_mul(u, cosf(TAU * b)), v_mul(v, sinf(TAU * b)));
        *p = v_add(v3(c[0] + (d[0] - c[0]) * f, c[1] + (d[1] - c[1]) * f, c[2] + (d[2] - c[2]) * f), v_mul(*n, r));
        *s = ((float)i - 1 + f) / (float)(q->n - 1);
        break;
    }
    case P_LATHE: {
        int i = find(o + 2, 3, q->n, a * o[(q->n - 1) * 3 + 2]);
        if (i < 1) i = 1;
        const float *c = o + i * 3 - 3, *d = o + i * 3;
        float f = kit_rnd(k), r = c[0] + (d[0] - c[0]) * f, y = c[1] + (d[1] - c[1]) * f, l = hypotf(d[0] - c[0], d[1] - c[1]) + 1e-9f;
        float ca = cosf(TAU * b), sa = sinf(TAU * b), nr = (d[1] - c[1]) / l, ny = -(d[0] - c[0]) / l;
        *p = v3(r * ca, y, r * sa), *n = v3(nr * ca, ny, nr * sa), *s = ((float)i - 1 + f) / (float)(q->n - 1);
        break;
    }
    case P_CUT: {
        float side = b < 0.5f ? 0.5f : -0.5f;
        *s = 0.5f;
        if (kit_rnd(k) < q->a[1]) {
            int i = find(o + 2, 3, q->n, a * o[(q->n - 1) * 3 + 2]);
            if (i < 1) i = 1;
            float f = kit_rnd(k), dx = o[i * 3] - o[i * 3 - 3], dy = o[i * 3 + 1] - o[i * 3 - 2], l = hypotf(dx, dy) + 1e-9f;
            *p = v3(o[i * 3 - 3] + dx * f, o[i * 3 - 2] + dy * f, (b - 0.5f) * q->a[0]), *n = v3(dy / l, -dx / l, 0);
            *s = (o[i * 3 - 1] + (o[i * 3 + 2] - o[i * 3 - 1]) * f) / o[(q->n - 1) * 3 + 2];
            break;
        }
        float x = 0, y = 0;
        for (int i = 0; i < 60; i++) {
            x = q->arg[0] + kit_rnd(k) * (q->arg[1] - q->arg[0]), y = q->arg[2] + kit_rnd(k) * (q->arg[3] - q->arg[2]);
            if (in_cut(o, q->n, x, y)) break;
        }
        *p = v3(x, y, side * q->a[0]), *n = v3(0, 0, side * 2);
        *s = hypotf(x, y) / (hypotf(q->arg[1], q->arg[3]) + 1e-6f);
        break;
    }
    case P_SHEET: {
        int c = find(o, 1, CELLS * CELLS, a * o[CELLS * CELLS - 1]);
        float u = ((float)(c / CELLS) + b) / CELLS, v = ((float)(c % CELLS) + kit_rnd(k)) / CELLS, h = 0.002f;
        *p = q->f(u, v, q->arg);
        *n = v_unit(v_cross(v_sub(q->f(u + h, v, q->arg), q->f(u - h, v, q->arg)), v_sub(q->f(u, v + h, q->arg), q->f(u, v - h, q->arg))));
        *s = u;
        break;
    }
    }
}

static bool inside(const Kit *k, const Part *q, V p) {
    for (int side = 0; side <= (q->mirror ? 1 : 0); side++, p.x = -p.x) {
        V l = apply(q->inv, p);
        if (q->kind == P_TUBE) {
            const float *o = k->arena + q->at;
            for (int i = 0; i < q->n; i += 2) { float x = l.x - o[i * 5], y = l.y - o[i * 5 + 1], z = l.z - o[i * 5 + 2], r = o[i * 5 + 3] * 0.96f; if (x * x + y * y + z * z < r * r) return true; }
            continue;
        }
        if (q->kind == P_BALL ? v_dot(l, l) < 0.94f : fabsf(l.x) < q->a[0] * 0.99f && fabsf(l.y) < q->a[1] * 0.99f && fabsf(l.z) < q->a[2] * 0.99f) return true;
    }
    return false;
}

static void spread(Kit *k) {
    float sum = 0;
    for (int i = 0; i < k->nparts; i++) sum += k->part[i].area;
    if (sum <= 0) return;
    int left = k->cap - k->n, solids = 0;
    Part **solid = malloc((size_t)(k->nparts ? k->nparts : 1) * sizeof *solid);
    for (int i = 0; solid && i < k->nparts; i++) if (k->part[i].solid) solid[solids++] = &k->part[i];
    for (int i = 0; i < k->nparts; i++) {
        const Part *q = &k->part[i];
        int n = (int)((float)left * q->area / sum);
        for (int j = 0, lost = 0; j < n && k->n < k->cap; j++) {
            V p = { 0 }, w = { 0 };
            float s = 0;
            sample(k, q, &p, &w, &s);
            p = apply(q->m, p), w = apply_n(q->inv, w);
            bool hidden = false;
            for (int h = 0; h < solids && !hidden; h++) hidden = solid[h] != q && inside(k, solid[h], p);
            if (hidden) { if (lost++ > n * 8) break; j--; continue; }    /* a part that is fully inside gets no points */
            if (q->mirror && kit_rnd(k) < 0.5f) p.x = -p.x, w.x = -w.x;
            if (!(fabsf(p.x) < 1e6f && fabsf(p.y) < 1e6f && fabsf(p.z) < 1e6f)) continue;
            k->p[k->n++] = (ShapePoint){ p.x, p.y, p.z, q->ear0 < 0 ? -1 : q->ear0 + (q->ear1 - q->ear0) * s, w.x, w.y, w.z, q->limb < 0 ? -1 : floorf(q->limb) + s * 0.999f };
        }
    }
    free(solid);
}

static int up(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }

/* Puts the middle at 0 and gives all shapes about the same size. */
static void settle(Kit *k) {
    enum { LOOK = 8192 };
    static const float NONE[3] = { 0, 0, 0 };
    float *v = malloc(LOOK * sizeof *v), mid[3] = { NONE[0], NONE[1], NONE[2] }, scale = 1;
    if (v && k->n > 0 && !k->whole) {
        for (int a = 0; a < 3; a++) {
            for (int i = 0; i < LOOK; i++) v[i] = (&k->p[(int64_t)i * k->n / LOOK].x)[a];
            qsort(v, LOOK, sizeof *v, up);
            mid[a] = (v[LOOK / 400] + v[LOOK - 1 - LOOK / 400]) * 0.5f;
        }
        if (k->s.four > 0) mid[0] = mid[1] = mid[2] = 0;
        for (int i = 0; i < LOOK; i++) {
            const ShapePoint *p = &k->p[(int64_t)i * k->n / LOOK];
            v[i] = v_len(v3(p->x - mid[0], p->y - mid[1], p->z - mid[2]));
        }
        qsort(v, LOOK, sizeof *v, up);
        scale = k->size / fmaxf(v[LOOK * 97 / 100], 1e-6f);
    }
    free(v);
    float low = 1e9f, widest = 1e-6f;
    for (int i = 0; i < k->n; i++) {
        ShapePoint *p = &k->p[i];
        p->x = (p->x - mid[0]) * scale, p->y = (p->y - mid[1]) * scale, p->z = (p->z - mid[2]) * scale;
        float l = sqrtf(p->x * p->x + p->y * p->y + p->z * p->z);
        if (l > 3.1f) p->x *= 3.1f / l, p->y *= 3.1f / l, p->z *= 3.1f / l, l = 3.1f;
        if (k->s.four > 0) p->nx *= scale;
        if (p->y < low) low = p->y;
        if (l > widest) widest = l;
    }
    for (int i = 0; i < k->n; i++) if (k->p[i].ear < 0) {
        ShapePoint *p = &k->p[i];
        float l = sqrtf(p->x * p->x + p->y * p->y + p->z * p->z) / widest;
        p->ear = 0.75f * l + 0.25f * (p->y - low) / (2 * widest);
    }
    k->s.low = low;
}

/* ---- the list ----------------------------------------------------------------------------------------------------- */

static const ShapeGroup *group(int g) {
    if (g < SHAPES_LIFE_N) return &SHAPES_LIFE[g];
    g -= SHAPES_LIFE_N;
    if (g < SHAPES_THINGS_N) return &SHAPES_THINGS[g];
    return &SHAPES_MATH[g - SHAPES_THINGS_N];
}
static int built_groups(void) { return SHAPES_LIFE_N + SHAPES_THINGS_N + SHAPES_MATH_N; }
int shapes_built(void) { int n = 0; for (int g = 0; g < built_groups(); g++) n += group(g)->n; return n; }
int shapes_groups(void) { return built_groups() + 1; }             /* the last one: the shapes of the user */
const char *shapes_group(int g, int *first, int *n) {
    bool own = g >= built_groups();
    *first = 0;
    for (int i = 0; i < g && i < built_groups(); i++) *first += group(i)->n;
    *n = own ? own_count() : group(g)->n;
    return own ? "My shapes" : group(g)->name;
}
static const ShapeDef *def(int i) {
    for (int g = 0; g < built_groups(); i -= group(g)->n, g++) if (i < group(g)->n) return &group(g)->shape[i];
    return &group(0)->shape[0];
}
int shapes_count(void) { return shapes_built() + own_count(); }
const char *shapes_name(int i) { int own = i - shapes_built(); return own >= 0 && own < own_count() ? own_name(own) : def(i)->name; }

bool shapes_make(int i, Cloud *out) {
    memset(out, 0, sizeof *out);
    const ShapeDef *d = def(i);
    int own = i - shapes_built();
    if (own >= own_count()) return false;
    Kit *k = calloc(1, sizeof *k);
    if (!k) return false;
    k->cap = SHAPE_POINTS;
    k->p = malloc((size_t)k->cap * sizeof *k->p), k->part = malloc(SHAPE_PARTS * sizeof *k->part);
    bool ok = k->p && k->part;
    if (ok) {
        k->seed = 2463534242u + (uint32_t)i * 7919u, k->weight = 1, k->limb = -1, k->ear0 = -1, k->size = 1.85f, k->pitch = 0.18f, k->far = 4.75f;
        k->m[0] = k->m[5] = k->m[10] = 1;
        k->s.push = 0.22f;
        if (own >= 0) own_make(k, own);
        else d->make(k, d->arg);
        spread(k);
        settle(k);
        float tall = 0;
        for (int j = 0; j < k->n; j++) tall = fmaxf(tall, fabsf(k->p[j].y));
        k->far = fmaxf(k->far, tall * 3.1f);      /* a tall shape stays in a wide window */
        k->s.n = (float)k->n;
        if (k->s.loop <= 0) k->s.loop = (float)k->n;
        ok = k->n > 0;
    }
    free(k->part), free(k->arena);
    if (ok) *out = (Cloud){ k->p, k->n, k->s, k->pitch, k->far, k->flat };
    else free(k->p);
    free(k);
    return ok;
}
void shapes_free(Cloud *c) { free(c->p); memset(c, 0, sizeof *c); }
