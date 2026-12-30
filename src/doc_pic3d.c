/* doc_pic3d.c: a picture of a 3D model (doc_pic.h): STL, OBJ, PLY, OFF, glTF, GLB and 3MF. The processor draws the triangles with a depth
 * buffer, a light and, for glTF, the colours and pictures of the materials. There is no animation. */
#include "doc_pic.h"
#include "json.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MOST_TRIANGLES 20000000
#define SCREEN_W 1920
#define SCREEN_H 1440

typedef struct Skin { float rgb[3]; uint8_t *px; int w, h; } Skin;

typedef struct Mesh {
    float *v;                      /* x y z */
    uint8_t *rgb;                  /* a colour for each point, or NULL */
    float *uv;                     /* or NULL */
    uint32_t *t;                   /* three points */
    uint16_t *skin;                /* for each triangle, or NULL */
    size_t nv, cv, nt, ct;
    Skin *skins;
    int nskins;
    bool z_up, bad;
} Mesh;

static uint32_t point(Mesh *m, float x, float y, float z) {
    if (m->nv == m->cv) {
        size_t c = m->cv ? m->cv * 2 : 4096;
        float *v = c > (size_t)MOST_TRIANGLES * 3 ? NULL : realloc(m->v, c * 3 * sizeof *v);
        if (!v) { m->bad = true; return 0; }
        m->v = v, m->cv = c;
    }
    float *p = m->v + m->nv * 3;
    p[0] = x, p[1] = y, p[2] = z;
    return (uint32_t)m->nv++;
}

static void triangle(Mesh *m, uint32_t a, uint32_t b, uint32_t c) {
    if (m->nt == m->ct) {
        size_t n = m->ct ? m->ct * 2 : 4096;
        uint32_t *t = n > MOST_TRIANGLES * 2 ? NULL : realloc(m->t, n * 3 * sizeof *t);
        if (!t) { m->bad = true; return; }
        m->t = t, m->ct = n;
    }
    uint32_t *t = m->t + m->nt++ * 3;
    t[0] = a, t[1] = b, t[2] = c;
}

/* ---- draw ------------------------------------------------------------------------------------------------------------- */

typedef struct Screen { float *depth; uint8_t *px; } Screen;

static void fill(Screen *s, const float p[3][3], const float n[3], const float col[3], const float *uv[3], const Skin *skin) {
    float light = 0.35f + 0.50f * fabsf(n[0] * -0.36f + n[1] * 0.66f + n[2] * 0.66f) + 0.15f * fabsf(n[2]);
    float area = (p[1][0] - p[0][0]) * (p[2][1] - p[0][1]) - (p[2][0] - p[0][0]) * (p[1][1] - p[0][1]);
    if (!(fabsf(area) > 1e-9f)) return;
    int x0 = (int)floorf(fminf(p[0][0], fminf(p[1][0], p[2][0]))), x1 = (int)ceilf(fmaxf(p[0][0], fmaxf(p[1][0], p[2][0])));
    int y0 = (int)floorf(fminf(p[0][1], fminf(p[1][1], p[2][1]))), y1 = (int)ceilf(fmaxf(p[0][1], fmaxf(p[1][1], p[2][1])));
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= SCREEN_W) x1 = SCREEN_W - 1;
    if (y1 >= SCREEN_H) y1 = SCREEN_H - 1;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            float fx = x + 0.5f, fy = y + 0.5f;
            float b = ((fx - p[0][0]) * (p[2][1] - p[0][1]) - (p[2][0] - p[0][0]) * (fy - p[0][1])) / area;
            float c = ((p[1][0] - p[0][0]) * (fy - p[0][1]) - (fx - p[0][0]) * (p[1][1] - p[0][1])) / area, a = 1 - b - c;
            if (a < -1e-5f || b < -1e-5f || c < -1e-5f) continue;
            float z = a * p[0][2] + b * p[1][2] + c * p[2][2];
            size_t at = (size_t)y * SCREEN_W + x;
            if (z <= s->depth[at]) continue;
            float r[3] = { col[0], col[1], col[2] };
            if (skin && skin->px && uv[0]) {
                float u = a * uv[0][0] + b * uv[1][0] + c * uv[2][0], v = a * uv[0][1] + b * uv[1][1] + c * uv[2][1];
                u -= floorf(u), v -= floorf(v);
                int tx = (int)(u * skin->w), ty = (int)(v * skin->h);
                if (!(tx >= 0 && tx < skin->w)) tx = 0;
                if (!(ty >= 0 && ty < skin->h)) ty = 0;
                const uint8_t *t = skin->px + ((size_t)ty * skin->w + tx) * 4;
                if (t[3] < 100) continue;
                for (int k = 0; k < 3; k++) r[k] *= t[k] / 255.0f;
            }
            s->depth[at] = z;
            for (int k = 0; k < 3; k++) { float v = r[k] * light * 255; s->px[at * 4 + k] = v > 255 ? 255 : (uint8_t)v; }
        }
}

static bool draw(Mesh *m, PicOut *o) {
    if (m->bad || m->nv < 3) return false;
    static const float steel[3] = { 0.66f, 0.73f, 0.84f };
    const float yaw = 0.62f, pitch = 0.42f, cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch);
    float lo[3] = { FLT_MAX, FLT_MAX, FLT_MAX }, hi[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
    for (size_t i = 0; i < m->nv; i++) {             /* the view: from the front, a little to the side and above */
        float *p = m->v + i * 3, x = p[0], y = m->z_up ? p[2] : p[1], z = m->z_up ? -p[1] : p[2];
        if (!isfinite(x) || !isfinite(y) || !isfinite(z)) x = y = z = 0;
        float x2 = x * cy - z * sy, z2 = x * sy + z * cy;
        p[0] = x2, p[1] = y * cp - z2 * sp, p[2] = y * sp + z2 * cp;
    }
    bool cloud = m->nt == 0;
    if (cloud) for (size_t i = 0; i < m->nv; i++) for (int k = 0; k < 3; k++) lo[k] = fminf(lo[k], m->v[i * 3 + k]), hi[k] = fmaxf(hi[k], m->v[i * 3 + k]);
    for (size_t i = 0; i < m->nt * 3; i++) {         /* only the points that a triangle uses */
        if (m->t[i] >= m->nv) { m->t[i] = 0; continue; }
        const float *p = m->v + (size_t)m->t[i] * 3;
        for (int k = 0; k < 3; k++) lo[k] = fminf(lo[k], p[k]), hi[k] = fmaxf(hi[k], p[k]);
    }
    float w = hi[0] - lo[0], h = hi[1] - lo[1];
    if (!(w > 0 || h > 0) || !isfinite(w) || !isfinite(h)) return false;
    float k = fminf(w > 0 ? SCREEN_W * 0.86f / w : FLT_MAX, h > 0 ? SCREEN_H * 0.86f / h : FLT_MAX);
    float mx = (lo[0] + hi[0]) / 2, my = (lo[1] + hi[1]) / 2;
    size_t n = (size_t)SCREEN_W * SCREEN_H;
    Screen s = { malloc(n * sizeof(float)), malloc(n * 4) };
    if (!s.depth || !s.px) { free(s.depth), free(s.px); return false; }
    for (size_t i = 0; i < n; i++) {
        s.depth[i] = -FLT_MAX;
        uint8_t v = (uint8_t)(58 - 24 * (i / SCREEN_W) / SCREEN_H);
        s.px[i * 4] = v, s.px[i * 4 + 1] = (uint8_t)(v + 3), s.px[i * 4 + 2] = (uint8_t)(v + 9), s.px[i * 4 + 3] = 255;
    }
    for (size_t i = 0; i < m->nv; i++) {
        float *p = m->v + i * 3;
        p[0] = (p[0] - mx) * k + SCREEN_W / 2.0f, p[1] = SCREEN_H / 2.0f - (p[1] - my) * k, p[2] *= k;
        if (cloud && p[0] >= 1 && p[1] >= 1 && p[0] < SCREEN_W - 2 && p[1] < SCREEN_H - 2)
            for (int dy = 0; dy < 2; dy++) for (int dx = 0; dx < 2; dx++) {
                size_t at = ((size_t)p[1] + dy) * SCREEN_W + (size_t)p[0] + dx;
                if (p[2] <= s.depth[at]) continue;
                s.depth[at] = p[2];
                for (int c = 0; c < 3; c++) s.px[at * 4 + c] = m->rgb ? m->rgb[i * 3 + c] : (uint8_t)(steel[c] * 230);
            }
    }
    for (size_t i = 0; i < m->nt; i++) {
        const uint32_t *t = m->t + i * 3;
        float p[3][3], a[3], b[3];
        for (int j = 0; j < 3; j++) memcpy(p[j], m->v + (size_t)t[j] * 3, sizeof p[j]);
        for (int j = 0; j < 3; j++) a[j] = p[1][j] - p[0][j], b[j] = p[2][j] - p[0][j];
        float nx[3] = { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
        float len = sqrtf(nx[0] * nx[0] + nx[1] * nx[1] + nx[2] * nx[2]);
        if (!(len > 0)) continue;
        nx[0] /= len, nx[1] /= -len, nx[2] /= len;
        if (nx[2] < 0) nx[0] = -nx[0], nx[1] = -nx[1], nx[2] = -nx[2];   /* both sides are lit */
        const Skin *skin = m->skin && m->skin[i] < m->nskins ? &m->skins[m->skin[i]] : NULL;
        float col[3];
        for (int j = 0; j < 3; j++)
            col[j] = m->rgb ? (m->rgb[t[0] * 3ull + j] + m->rgb[t[1] * 3ull + j] + m->rgb[t[2] * 3ull + j]) / 765.0f : skin ? skin->rgb[j] : steel[j];
        const float *uv[3] = { 0 };
        if (m->uv) for (int j = 0; j < 3; j++) uv[j] = m->uv + (size_t)t[j] * 2;
        fill(&s, p, nx, col, uv, skin);
    }
    for (int y = 0; y < SCREEN_H / 2; y++)           /* half the size: smooth edges */
        for (int x = 0; x < SCREEN_W / 2; x++)
            for (int c = 0; c < 4; c++) {
                const uint8_t *p = s.px + ((size_t)y * 2 * SCREEN_W + x * 2) * 4 + c;
                s.px[((size_t)y * (SCREEN_W / 2) + x) * 4 + c] = (uint8_t)((p[0] + p[4] + p[SCREEN_W * 4] + p[SCREEN_W * 4 + 4] + 2) / 4);
            }
    bool ok = pic_put_rgba(o, s.px, SCREEN_W / 2, SCREEN_H / 2);
    free(s.depth), free(s.px);
    return ok;
}

static void drop(Mesh *m) {
    for (int i = 0; i < m->nskins; i++) free(m->skins[i].px);
    free(m->v), free(m->rgb), free(m->uv), free(m->t), free(m->skin), free(m->skins);
}

/* ---- text formats ------------------------------------------------------------------------------------------------------ */

static const char *blank(const char *p) { while (*p == ' ' || *p == '\t' || *p == '\r') p++; return p; }
static const char *next_line(const char *p) { const char *e = strchr(p, '\n'); return e ? e + 1 : p + strlen(p); }

/* Much faster than strtof, which matters for a file of 100 MB. */
static float number(const char **at) {
    const char *p = blank(*at);
    bool neg = *p == '-';
    if (*p == '-' || *p == '+') p++;
    double v = 0, scale = 1;
    const char *from = p;
    for (; *p >= '0' && *p <= '9'; p++) v = v * 10 + (*p - '0');
    if (*p == '.') for (p++; *p >= '0' && *p <= '9'; p++) v = v * 10 + (*p - '0'), scale *= 10;
    v /= scale;
    if (p != from && (*p == 'e' || *p == 'E')) {
        p++;
        bool minus = *p == '-';
        if (*p == '-' || *p == '+') p++;
        int e = 0;
        for (; *p >= '0' && *p <= '9'; p++) if (e < 1000) e = e * 10 + (*p - '0');
        v *= pow(10, minus ? -e : e);
    }
    if (p == from) while (*p && *p != ' ' && *p != '\n' && *p != '\t') p++;
    *at = p;
    return (float)(neg ? -v : v);
}

static void stl(PicSrc *s, Mesh *m) {
    m->z_up = true;
    uint32_t n = pic_u32(s, 80, false);
    if (s->size >= 84 && 84 + n * 50ull <= s->size && n && n <= MOST_TRIANGLES) {
        uint8_t *d = pic_load(s, 84, n * 50ull);
        for (uint32_t i = 0; d && i < n && !m->bad; i++) {
            float f[9];
            memcpy(f, d + i * 50ull + 12, sizeof f);
            uint32_t a = point(m, f[0], f[1], f[2]), b = point(m, f[3], f[4], f[5]);
            triangle(m, a, b, point(m, f[6], f[7], f[8]));
        }
        free(d);
        return;
    }
    char *t = (char *)pic_load(s, 0, s->size);
    int k = 0;
    for (const char *p = t; p && !memchr(t, 0, s->size > 512 ? 512 : (size_t)s->size) && (p = strstr(p, "vertex")) != NULL && !m->bad;) {
        p += 6;
        float x = number(&p), y = number(&p), z = number(&p);
        uint32_t v = point(m, x, y, z);
        if (++k % 3 == 0) triangle(m, v - 2, v - 1, v);
    }
    free(t);
}

static void obj(PicSrc *s, Mesh *m) {
    char *t = (char *)pic_load(s, 0, s->size);
    if (!t || memchr(t, 0, s->size > 4096 ? 4096 : (size_t)s->size)) { free(t); return; }   /* the object file of a compiler */
    for (const char *p = t; *p && !m->bad; p = next_line(p)) {
        p = blank(p);
        if (p[0] == 'v' && (p[1] == ' ' || p[1] == '\t')) {
            p += 2;
            float x = number(&p), y = number(&p), z = number(&p);
            point(m, x, y, z);
        } else if (p[0] == 'f' && (p[1] == ' ' || p[1] == '\t')) {
            uint32_t first = 0, last = 0;
            p += 2;
            for (int k = 0; k < 1000; k++) {
                p = blank(p);
                if (*p != '-' && (*p < '0' || *p > '9')) break;
                long v = strtol(p, NULL, 10);
                int64_t i = v < 0 ? (int64_t)m->nv + v : (int64_t)v - 1;
                while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') p++;
                if (i < 0 || i >= (int64_t)m->nv) break;
                if (k == 0) first = (uint32_t)i;
                else if (k > 1) triangle(m, first, last, (uint32_t)i);
                last = (uint32_t)i;
            }
        }
    }
    free(t);
    if (!m->nt) m->nv = 0;
}

static void off(PicSrc *s, Mesh *m) {
    char *t = (char *)pic_load(s, 0, s->size);
    const char *p = t;
    if (!t || !strstr(t, "OFF") || strstr(t, "OFF") - t > 8) { free(t); return; }
    p = strstr(t, "OFF") + 3;
    for (p = blank(p); *p == '\n' || *p == '#'; p = blank(p)) p = next_line(p);
    double nv = number(&p), nf = number(&p);
    p = next_line(p);
    for (double i = 0; i < nv && *p && !m->bad; p = next_line(p)) {
        const char *q = blank(p);
        if (*q == '#' || *q == '\n') continue;
        float x = number(&q), y = number(&q), z = number(&q);
        point(m, x, y, z), i++;
    }
    for (double i = 0; i < nf && *p && !m->bad; p = next_line(p)) {
        const char *q = blank(p);
        if (*q == '#' || *q == '\n') continue;
        int n = (int)number(&q);
        uint32_t a = 0, b = 0;
        for (int k = 0; k < n && k < 1000; k++) {
            float f = number(&q);
            uint32_t v = f >= 0 && f < (float)m->nv ? (uint32_t)f : 0;
            if (k == 0) a = v;
            else if (k > 1) triangle(m, a, b, v);
            b = v;
        }
        i++;
    }
    free(t);
}

/* ---- PLY --------------------------------------------------------------------------------------------------------------- */

enum { P_X, P_Y, P_Z, P_R, P_G, P_B, P_LIST, P_OTHER };
typedef struct Prop { int what, size, kind, count_size; } Prop;      /* kind: 0 unsigned, 1 signed, 2 real */

static bool ply_type(const char *t, Prop *p) {
    static const struct { const char *n; int size, kind; } k[] = {
        { "char", 1, 1 }, { "uchar", 1, 0 }, { "short", 2, 1 }, { "ushort", 2, 0 }, { "int", 4, 1 }, { "uint", 4, 0 }, { "float", 4, 2 }, { "double", 8, 2 },
        { "int8", 1, 1 }, { "uint8", 1, 0 }, { "int16", 2, 1 }, { "uint16", 2, 0 }, { "int32", 4, 1 }, { "uint32", 4, 0 }, { "float32", 4, 2 }, { "float64", 8, 2 } };
    for (int i = 0; i < 16; i++) if (!strcmp(t, k[i].n)) { p->size = k[i].size, p->kind = k[i].kind; return true; }
    return false;
}

static double ply_value(const uint8_t **at, const uint8_t *end, int size, int kind, int mode) {
    if (mode == 0) {   /* a space can be at the end of a line, before the next one */
        const char *p = (const char *)*at;
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
        if (!*p) { *at = end; return 0; }
        float v = number(&p); *at = (const uint8_t *)p; return v; }
    if (end - *at < size) { *at = end; return 0; }
    uint8_t b[8] = { 0 };
    for (int i = 0; i < size; i++) b[i] = (*at)[mode == 2 ? size - 1 - i : i];
    *at += size;
    uint64_t u = 0;
    for (int i = 7; i >= 0; i--) u = u << 8 | b[i];
    if (kind == 2) { if (size == 4) { float f; memcpy(&f, b, 4); return f; } double d; memcpy(&d, b, 8); return d; }
    if (kind == 1) return size == 1 ? (int8_t)u : size == 2 ? (int16_t)u : (int32_t)u;
    return (double)u;
}

static void ply(PicSrc *s, Mesh *m) {
    uint8_t *t = pic_load(s, 0, s->size);
    if (!t || memcmp(t, "ply", 3)) { free(t); return; }
    struct { char name[16]; double count; Prop p[32]; int n; } el[8];
    int ne = 0, mode = 0;
    const char *p = (const char *)t;
    char a[32], b[32], c[32], d[32], e[32];
    for (int i = 0; i < 1000; i++) {
        p = next_line(p);
        if (!*p || !strncmp(p, "end_header", 10)) break;
        a[0] = b[0] = c[0] = d[0] = e[0] = 0;
        char row[200];
        size_t len = strcspn(p, "\r\n");
        snprintf(row, sizeof row, "%.*s", (int)(len > 199 ? 199 : len), p);
        sscanf(row, "%31s %31s %31s %31s %31s", a, b, c, d, e);
        if (!strcmp(a, "format")) mode = !strcmp(b, "ascii") ? 0 : strstr(b, "big") ? 2 : 1;
        else if (!strcmp(a, "element") && ne < 8) { snprintf(el[ne].name, 16, "%.15s", b); el[ne].count = atof(c), el[ne++].n = 0; }
        else if (!strcmp(a, "property") && ne && el[ne - 1].n < 32) {
            Prop q = { P_OTHER, 0, 0, 0 };
            if (!strcmp(b, "list")) { if (!ply_type(c, &q)) break; q.count_size = q.size; if (!ply_type(d, &q)) break; q.what = P_LIST; }
            else {
                if (!ply_type(b, &q)) break;
                static const char *const names[] = { "x", "y", "z", "red", "green", "blue" };
                for (int k = 0; k < 6; k++) if (!strcmp(c, names[k])) q.what = k;
            }
            el[ne - 1].p[el[ne - 1].n++] = q;
        }
    }
    const uint8_t *at = (const uint8_t *)next_line(p), *end = t + s->size;
    for (int i = 0; i < ne; i++) {
        bool points = !strcmp(el[i].name, "vertex") && !m->nv, faces = !strcmp(el[i].name, "face"), coloured = false;
        for (int k = 0; k < el[i].n; k++) coloured = coloured || el[i].p[k].what == P_R;
        if (points) free(m->rgb), m->rgb = NULL;   /* a "vertex" element with no points can come first */
        if (points && coloured && el[i].count < MOST_TRIANGLES * 3.0) m->rgb = malloc((size_t)el[i].count * 3 + 3);
        for (double j = 0; el[i].n && j < el[i].count && at < end && !m->bad; j++) {
            float v[6] = { 0 };
            for (int k = 0; k < el[i].n; k++) {
                const Prop *q = &el[i].p[k];
                if (q->what != P_LIST) {
                    double x = ply_value(&at, end, q->size, q->kind, mode);
                    if (q->what < 6) v[q->what] = (float)(q->what >= P_R && q->kind == 2 ? x * 255 : x);
                    continue;
                }
                double n = ply_value(&at, end, q->count_size, 0, mode);
                uint32_t first = 0, last = 0;
                for (double z = 0; z < n && at < end; z++) {
                    double x = ply_value(&at, end, q->size, q->kind, mode);
                    uint32_t u = x >= 0 && x < (double)m->nv ? (uint32_t)x : 0;
                    if (z == 0) first = u;
                    else if (z > 1 && faces && k == 0) triangle(m, first, last, u);
                    last = u;
                }
            }
            if (points) {
                if (m->rgb) for (int k = 0; k < 3; k++) m->rgb[m->nv * 3 + k] = (uint8_t)v[P_R + k];
                point(m, v[0], v[1], v[2]);
            }
        }
    }
    free(t);
}

/* ---- 3MF --------------------------------------------------------------------------------------------------------------- */

static float xml_number(const char *tag, const char *end, const char *name) {
    size_t n = strlen(name);
    for (const char *p = tag; p + n < end; p++)
        if (p[0] == ' ' && !strncmp(p + 1, name, n) && p[1 + n] == '=') { p += n + 3; return number(&p); }
    return 0;
}

bool pic_model_3mf(char *xml, size_t len, PicOut *o) {
    Mesh m = { .z_up = true };
    size_t base = 0;
    (void)len;
    for (const char *p = xml; (p = strchr(p, '<')) != NULL && !m.bad;) {
        const char *end = strchr(p, '>');
        if (!end) break;
        if (!strncmp(p, "<mesh", 5)) base = m.nv;
        else if (!strncmp(p, "<vertex ", 8)) point(&m, xml_number(p, end, "x"), xml_number(p, end, "y"), xml_number(p, end, "z"));
        else if (!strncmp(p, "<triangle ", 10)) {
            uint32_t v[3] = { (uint32_t)xml_number(p, end, "v1"), (uint32_t)xml_number(p, end, "v2"), (uint32_t)xml_number(p, end, "v3") };
            triangle(&m, (uint32_t)base + v[0], (uint32_t)base + v[1], (uint32_t)base + v[2]);
        }
        p = end;
    }
    bool ok = m.nt && draw(&m, o);
    drop(&m);
    return ok;
}

/* ---- glTF -------------------------------------------------------------------------------------------------------------- */

typedef struct Gltf {
    PicSrc *s;
    const JsonNode *root;
    uint8_t *bin[16];
    size_t len[16];
    Mesh *m;
    int calls;
} Gltf;

/* Data in the text, or a file next to the model. A path that leaves the folder is not opened. */
static uint8_t *uri(Gltf *g, const char *u, size_t *n) {
    if (!u) return NULL;
    if (!strncmp(u, "data:", 5)) { const char *c = strchr(u, ','); return c ? pic_base64(c + 1, strlen(c + 1), n) : NULL; }
    wchar_t path[4096], name[512];
    char plain[1024];
    size_t k = 0;
    for (; *u && k + 1 < sizeof plain; u++) {
        unsigned v;
        if (*u == '%' && u[1] && u[2] && sscanf(u + 1, "%2x", &v) == 1) plain[k++] = (char)v, u += 2;
        else plain[k++] = *u;
    }
    plain[k] = 0;
    if (strstr(plain, "..") || strchr(plain, ':') || plat_is_sep((wchar_t)plain[0])) return NULL;
    int wn = plat_utf8_to_utf16(plain, (int)k, name, 511);
    const wchar_t *leaf = g->s->path;
    for (const wchar_t *p = leaf; *p; p++) if (plat_is_sep(*p)) leaf = p + 1;
    size_t dir = (size_t)(leaf - g->s->path);
    if (wn <= 0 || dir + (size_t)wn + 1 > 4096) return NULL;
    name[wn] = 0;
    wmemcpy(path, g->s->path, dir);
    for (int i = 0; i <= wn; i++) path[dir + (size_t)i] = name[i] == L'/' ? PLAT_SEP : name[i];
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    uint64_t size = 0;
    uint8_t *b = f && plat_file_size(f, &size) && size && size < PIC_LOAD ? malloc((size_t)size) : NULL;
    if (b && !plat_file_read_all(f, b, (size_t)size)) free(b), b = NULL;
    if (f) plat_file_close(f);
    *n = (size_t)size;
    return b;
}

static const uint8_t *view(Gltf *g, int index, size_t *len, int *stride) {
    const JsonNode *v = json_at(json_get(g->root, "bufferViews"), index);
    int b = (int)json_get_num(v, "buffer", 0);
    double from = json_get_num(v, "byteOffset", 0), n = json_get_num(v, "byteLength", 0);
    if (index < 0 || !v || b < 0 || b >= 16 || !g->bin[b] || from < 0 || n <= 0 || from + n > (double)g->len[b]) return NULL;
    if (stride) *stride = (int)json_get_num(v, "byteStride", 0);
    *len = (size_t)n;
    return g->bin[b] + (size_t)from;
}

/* The numbers of an accessor, with parts for each item (free). */
static float *values(Gltf *g, int index, int parts, size_t *count) {
    const JsonNode *a = json_at(json_get(g->root, "accessors"), index);
    if (index < 0 || !a || parts < 1) return NULL;
    int type = (int)json_get_num(a, "componentType", 0), size = type == 5120 || type == 5121 ? 1 : type == 5122 || type == 5123 ? 2 : 4, stride = 0;
    size_t len = 0;
    const uint8_t *d = view(g, (int)json_get_num(a, "bufferView", -1), &len, &stride);
    double from = json_get_num(a, "byteOffset", 0), n = json_get_num(a, "count", 0);
    bool norm = json_get(a, "normalized") && json_get(a, "normalized")->type == JSON_TRUE;
    if (stride < 1) stride = size * parts;
    if (!d || from < 0 || n < 1 || n > MOST_TRIANGLES * 3.0 || from + (n - 1) * stride + size * parts > (double)len) return NULL;
    float *out = malloc((size_t)n * parts * sizeof *out);
    for (size_t i = 0; out && i < (size_t)n; i++)
        for (int k = 0; k < parts; k++) {
            const uint8_t *p = d + (size_t)from + i * stride + (size_t)k * size;
            float v;
            if (type == 5126) memcpy(&v, p, 4);
            else if (type == 5125) v = (float)((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24);
            else if (type == 5123) v = (float)(p[0] | p[1] << 8) / (norm ? 65535.0f : 1);
            else if (type == 5122) v = (float)(int16_t)(p[0] | p[1] << 8) / (norm ? 32767.0f : 1);
            else if (type == 5121) v = p[0] / (norm ? 255.0f : 1);
            else v = (float)(int8_t)p[0] / (norm ? 127.0f : 1);
            out[i * parts + k] = v;
        }
    *count = (size_t)n;
    return out;
}

typedef float Mat[16];                               /* columns, as in glTF */

static void times(const Mat a, const Mat b, Mat out) {
    for (int c = 0; c < 4; c++) for (int r = 0; r < 4; r++) {
        float v = 0;
        for (int k = 0; k < 4; k++) v += a[k * 4 + r] * b[c * 4 + k];
        out[c * 4 + r] = v;
    }
}

static void place(const JsonNode *n, Mat out) {
    const JsonNode *m = json_get(n, "matrix"), *t = json_get(n, "translation"), *r = json_get(n, "rotation"), *s = json_get(n, "scale");
    if (m && m->count == 16) { for (int i = 0; i < 16; i++) out[i] = (float)json_num(json_at(m, i), 0); return; }
    float q[4] = { 0, 0, 0, 1 }, k[3] = { 1, 1, 1 };
    for (int i = 0; r && i < 4; i++) q[i] = (float)json_num(json_at(r, i), i == 3);
    for (int i = 0; s && i < 3; i++) k[i] = (float)json_num(json_at(s, i), 1);
    float x = q[0], y = q[1], z = q[2], w = q[3];
    const float rot[9] = { 1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w), 2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
                           2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y) };
    memset(out, 0, sizeof(Mat));
    for (int c = 0; c < 3; c++) for (int i = 0; i < 3; i++) out[c * 4 + i] = rot[c * 3 + i] * k[c];
    for (int i = 0; i < 3; i++) out[12 + i] = (float)json_num(json_at(t, i), 0);
    out[15] = 1;
}

static void primitive(Gltf *g, const JsonNode *p, const Mat at) {
    Mesh *m = g->m;
    const JsonNode *a = json_get(p, "attributes");
    int mode = (int)json_get_num(p, "mode", 4);
    size_t nv = 0, ni = 0, nu = 0, base = m->nv;
    if (mode < 4 || mode > 6) return;
    float *v = values(g, (int)json_get_num(a, "POSITION", -1), 3, &nv);
    if (!v) return;
    float *uv = values(g, (int)json_get_num(a, "TEXCOORD_0", -1), 2, &nu);
    for (size_t i = 0; i < nv && !m->bad; i++) {
        const float *q = v + i * 3;
        point(m, at[0] * q[0] + at[4] * q[1] + at[8] * q[2] + at[12], at[1] * q[0] + at[5] * q[1] + at[9] * q[2] + at[13],
              at[2] * q[0] + at[6] * q[1] + at[10] * q[2] + at[14]);
    }
    float *all = m->bad ? NULL : realloc(m->uv, m->nv * 2 * sizeof *all);
    if (!all) { m->bad = true; free(v), free(uv); return; }
    m->uv = all;
    for (size_t i = 0; i < nv; i++) for (int k = 0; k < 2; k++) m->uv[(base + i) * 2 + k] = uv && i < nu ? uv[i * 2 + k] : 0;
    int index = (int)json_get_num(p, "indices", -1);
    float *t = values(g, index, 1, &ni);
    size_t first = m->nt, n = index >= 0 ? ni : nv;
    for (size_t i = 0; i + 2 < n && (index < 0 || t) && !m->bad; i += mode == 4 ? 3 : 1) {
        size_t k[3] = { mode == 6 ? 0 : i, i + 1, i + 2 };
        uint32_t w[3];
        for (int j = 0; j < 3; j++) { float x = t ? t[k[j]] : (float)k[j]; w[j] = (uint32_t)base + (x < (float)nv ? (uint32_t)x : 0); }
        triangle(m, w[0], w[1], w[2]);
    }
    uint16_t *skin = m->bad || !m->nt ? NULL : realloc(m->skin, m->nt * sizeof *skin);
    if (skin) m->skin = skin;
    double mat = json_get_num(p, "material", -1);
    for (size_t i = first; skin && i < m->nt; i++) skin[i] = mat >= 0 && mat < 65535 ? (uint16_t)mat : 65535;
    free(v), free(uv), free(t);
}

static void node(Gltf *g, int index, const Mat up, int depth) {
    const JsonNode *n = json_at(json_get(g->root, "nodes"), index);
    Mat own, at;
    if (index < 0 || !n || depth > 60 || ++g->calls > 200000) return;
    place(n, own);
    times(up, own, at);
    const JsonNode *mesh = json_get(n, "mesh") ? json_at(json_get(g->root, "meshes"), (int)json_get_num(n, "mesh", -1)) : NULL;
    const JsonNode *list = json_get(mesh, "primitives");
    for (const JsonNode *p = list ? list->child : NULL; p; p = p->next) primitive(g, p, at);
    const JsonNode *kids = json_get(n, "children");
    for (const JsonNode *k = kids ? kids->child : NULL; k; k = k->next) node(g, (int)json_num(k, -1), at, depth + 1);
}

static void skins(Gltf *g) {
    const JsonNode *mats = json_get(g->root, "materials");
    Mesh *m = g->m;
    int n = mats ? mats->count : 0;
    if (n < 1 || n > 4096 || !(m->skins = calloc((size_t)n, sizeof *m->skins))) return;
    m->nskins = n;
    int64_t budget = 200 << 20;
    int i = 0;
    for (const JsonNode *mat = mats->child; mat; mat = mat->next, i++) {
        const JsonNode *pbr = json_get(mat, "pbrMetallicRoughness"), *c = json_get(pbr, "baseColorFactor"), *ref = json_get(pbr, "baseColorTexture");
        if (!pbr) {
            pbr = json_get(json_get(mat, "extensions"), "KHR_materials_pbrSpecularGlossiness");
            c = json_get(pbr, "diffuseFactor"), ref = json_get(pbr, "diffuseTexture");
        }
        Skin *k = &m->skins[i];
        for (int j = 0; j < 3; j++) k->rgb[j] = powf((float)json_num(json_at(c, j), 1), 1 / 2.2f);
        const JsonNode *tex = ref ? json_at(json_get(g->root, "textures"), (int)json_get_num(ref, "index", -1)) : NULL;
        const JsonNode *img = tex ? json_at(json_get(g->root, "images"), (int)json_get_num(tex, "source", -1)) : NULL;
        if (!img || budget < 0) continue;
        size_t len = 0;
        uint8_t *own = json_get(img, "bufferView") ? NULL : uri(g, json_get_str(img, "uri"), &len);
        const uint8_t *d = own ? own : json_get(img, "bufferView") ? view(g, (int)json_get_num(img, "bufferView", -1), &len, NULL) : NULL;
        k->px = d ? pic_decode(d, len, &k->w, &k->h) : NULL;
        if (k->px) budget -= (int64_t)k->w * k->h * 4;
        free(own);
    }
}

static void gltf(PicSrc *s, Mesh *m) {
    Gltf g = { .s = s, .m = m };
    bool glb = pic_u32(s, 0, false) == 0x46546C67;
    uint64_t from = glb ? 20 : 0, len = glb ? pic_u32(s, 12, false) : s->size;
    char *text = (char *)pic_load(s, from, len);
    JsonNode *root = text ? json_parse(text, (size_t)len) : NULL;
    g.root = root;
    free(text);
    const JsonNode *buffers = json_get(root, "buffers");
    int i = 0;
    for (const JsonNode *b = buffers ? buffers->child : NULL; b && i < 16; b = b->next, i++) {
        const char *u = json_get_str(b, "uri");
        if (u) g.bin[i] = uri(&g, u, &g.len[i]);
        else if (glb && i == 0 && from + len + 8 < s->size) {
            uint64_t n = pic_u32(s, from + len, false);
            if (n > s->size - from - len - 8) n = s->size - from - len - 8;
            g.bin[0] = pic_load(s, from + len + 8, n), g.len[0] = g.bin[0] ? (size_t)n : 0;
        }
    }
    if (root) {
        const Mat one = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
        const JsonNode *scene = json_at(json_get(root, "scenes"), (int)json_get_num(root, "scene", 0)), *list = json_get(scene, "nodes");
        skins(&g);
        for (const JsonNode *n = list ? list->child : NULL; n; n = n->next) node(&g, (int)json_num(n, -1), one, 0);
    }
    for (i = 0; i < 16; i++) free(g.bin[i]);
    json_free(root);
    if (!m->nt) m->nv = 0;
}

bool pic_model(PicSrc *s, const char *ext, PicOut *o) {
    Mesh m = { 0 };
    if (!strcmp(ext, "stl")) stl(s, &m);
    else if (!strcmp(ext, "obj")) obj(s, &m);
    else if (!strcmp(ext, "ply")) ply(s, &m);
    else if (!strcmp(ext, "off")) off(s, &m);
    else gltf(s, &m);
    bool ok = draw(&m, o);
    drop(&m);
    return ok;
}
