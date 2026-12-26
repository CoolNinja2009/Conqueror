/* ui_storage_draw.c: see ui_storage_draw.h. */
#include "ui_storage_draw.h"
#include "timeline_shaders.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static BareShader sh, rs;
static bool tried, bad;

void sg_begin(SgCanvas *c, float w, float h, float plot) {
    c->n = 0;
    c->w = w, c->h = h, c->plot = plot;
}

static SgInst *push(SgCanvas *c, BareColor col, float alpha) {
    if (c->n == c->cap) {
        int cap = c->cap ? c->cap * 2 : 512;
        SgInst *p = realloc(c->inst, sizeof *p * (size_t)cap);
        if (!p) return NULL;
        c->inst = p;
        c->cap = cap;
    }
    SgInst *s = &c->inst[c->n++];
    memset(s, 0, sizeof *s);
    s->b[0] = col.r / 255.0f, s->b[1] = col.g / 255.0f, s->b[2] = col.b / 255.0f, s->b[3] = alpha * (col.a / 255.0f);
    return s;
}

void sg_area(SgCanvas *c, float x0, float y0, float x1, float y1, float b0, float b1, BareColor col, float low, float high) {
    if (x1 <= x0) return;
    SgInst *s = push(c, col, 1);
    if (!s) return;
    float k = bare_pixel_scale();
    s->a[0] = x0 * k, s->a[1] = y0 * k, s->a[2] = x1 * k, s->a[3] = y1 * k;
    s->d[0] = b0 * k, s->d[1] = b1 * k, s->d[2] = low, s->d[3] = high;
}

void sg_line(SgCanvas *c, float x0, float y0, float x1, float y1, float width, BareColor col, float alpha, float before, float dash) {
    SgInst *s = push(c, col, alpha);
    if (!s) return;
    float k = bare_pixel_scale();
    s->a[0] = x0 * k, s->a[1] = y0 * k, s->a[2] = x1 * k, s->a[3] = y1 * k;
    s->c[0] = 1, s->c[1] = width * k, s->c[2] = before * k, s->c[3] = dash * k;
}

void sg_dot(SgCanvas *c, float x, float y, float r, BareColor col, float alpha) {
    SgInst *s = push(c, col, alpha);
    if (!s) return;
    float k = bare_pixel_scale();
    s->a[0] = x * k, s->a[1] = y * k, s->a[2] = r * k;
    s->c[0] = 2;
}

void sg_ring(SgCanvas *c, float x, float y, float r, float stroke, BareColor col, float alpha) {
    SgInst *s = push(c, col, alpha);
    if (!s) return;
    float k = bare_pixel_scale();
    s->a[0] = x * k, s->a[1] = y * k, s->a[2] = r * k;
    s->c[0] = 3, s->c[1] = stroke * k;
}

void sg_box(SgCanvas *c, float x, float y, float w, float h, float radius, float stroke, BareColor col, float alpha) {
    SgInst *s = push(c, col, alpha);
    if (!s) return;
    float k = bare_pixel_scale();
    s->a[0] = (x + w * 0.5f) * k, s->a[1] = (y + h * 0.5f) * k, s->a[2] = w * k, s->a[3] = h * k;
    s->c[0] = 4, s->c[1] = radius * k, s->c[2] = stroke * k;
}

static bool ready(SgCanvas *c, int cw, int ch) {
    if (bad) return false;
    if (!tried) {
        tried = true;
        sh = bare_shader(&storage_shader);
        rs = bare_shader(&timeline_resolve_shader);
        if (!sh || !rs) { bad = true; return false; }
    }
    if (cw != c->cw || ch != c->ch || !c->ca || !c->cb) {
        if (c->ca) bare_image_free(c->ca);
        if (c->cb) bare_image_free(c->cb);
        c->ca = bare_canvas(.width = cw, .height = ch, .format = BARE_RGBA16F);
        c->cb = bare_canvas(.width = cw, .height = ch);
        c->cw = cw, c->ch = ch;
        c->drawn = 0;
        if (!c->ca || !c->cb) { bad = true; return false; }
    }
    return true;
}

/* ---- small graphs, on the CPU ----
 *
 * A graph of the size of the strip takes less than 1 ms here, and it needs no device: at a start it shows with the first frames,
 * before the graphics driver is ready. The formulas are those of shaders/storage.glsl. */

#define SMALL_PIXELS (256 * 1024)

static float cover(float d) { return d >= 0.5f ? 0 : d <= -0.5f ? 1 : 0.5f - d; }
static float mixf(float a, float b, float t) { return a + (b - a) * t; }
static float unit(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static float shape_alpha(const SgInst *s, int kind, float x, float y, float plot) {
    const float *a = s->a, *c = s->c, *d = s->d;
    if (kind == 0) {
        float w = fmaxf(a[2] - a[0], 0.0001f), t = unit((x - a[0]) / w), st = (a[3] - a[1]) / w, sl = (d[1] - d[0]) / w;
        float k = cover((mixf(a[1], a[3], t) - y) / sqrtf(1 + st * st)) * cover((y - mixf(d[0], d[1], t)) / sqrtf(1 + sl * sl));
        return k * mixf(d[2], d[3], unit(1 - y / fmaxf(plot, 1)));
    }
    if (kind == 1) {
        float ux = a[2] - a[0], uy = a[3] - a[1], len = fmaxf(sqrtf(ux * ux + uy * uy), 0.0001f), px = x - a[0], py = y - a[1];
        float along = fminf(fmaxf((px * ux + py * uy) / len, 0), len), qx = px - ux / len * along, qy = py - uy / len * along;
        float k = cover(sqrtf(qx * qx + qy * qy) - c[1] * 0.5f);
        if (c[3] > 0 && k > 0) {
            float m = c[2] + along, on = c[3] * 0.58f;
            m -= c[3] * floorf(m / c[3]);
            k *= unit(fminf(m, on - m) + 0.5f);
        }
        return k;
    }
    if (kind == 4) {
        float r = fminf(c[1], fminf(a[2], a[3]) * 0.5f), qx = fabsf(x - a[0]) - a[2] * 0.5f + r, qy = fabsf(y - a[1]) - a[3] * 0.5f + r;
        float ox = fmaxf(qx, 0), oy = fmaxf(qy, 0), e = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0) - r;
        return c[2] > 0 ? cover(fabsf(e + c[2] * 0.5f) - c[2] * 0.5f) : cover(e);
    }
    float e = sqrtf((x - a[0]) * (x - a[0]) + (y - a[1]) * (y - a[1])) - a[2];
    return kind == 2 ? cover(e) : cover(fabsf(e) - c[1] * 0.5f);
}

static bool draw_small(SgCanvas *c, int w, int h, float plot) {
    size_t n = (size_t)w * (size_t)h;
    float *f = calloc(n, 4 * sizeof *f);        /* premultiplied */
    uint8_t *px = malloc(n * 4);
    bool ok = f && px;
    for (int i = 0; ok && i < c->n; i++) {
        const SgInst *s = &c->inst[i];
        const float *a = s->a;
        int kind = (int)(s->c[0] + 0.5f);
        float x0, y0, x1, y1, m = s->c[1] * 0.5f + 1;
        if (kind == 0) x0 = a[0], x1 = a[2], y0 = fminf(a[1], a[3]) - 1.5f, y1 = fmaxf(s->d[0], s->d[1]) + 1.5f;
        else if (kind == 1) x0 = fminf(a[0], a[2]) - m, x1 = fmaxf(a[0], a[2]) + m, y0 = fminf(a[1], a[3]) - m, y1 = fmaxf(a[1], a[3]) + m;
        else if (kind == 4) x0 = a[0] - a[2] * 0.5f - 1, x1 = a[0] + a[2] * 0.5f + 1, y0 = a[1] - a[3] * 0.5f - 1, y1 = a[1] + a[3] * 0.5f + 1;
        else x0 = a[0] - a[2] - m, x1 = a[0] + a[2] + m, y0 = a[1] - a[2] - m, y1 = a[1] + a[2] + m;
        /* the pixels with their centre in the shape, as the GPU takes them */
        int ix0 = (int)ceilf(fmaxf(x0, 0) - 0.5f), ix1 = (int)ceilf(fminf(x1, (float)w) - 0.5f);
        int iy0 = (int)ceilf(fmaxf(y0, 0) - 0.5f), iy1 = (int)ceilf(fminf(y1, (float)h) - 0.5f);
        for (int y = iy0; y < iy1; y++)
            for (int x = ix0; x < ix1; x++) {
                float k = shape_alpha(s, kind, (float)x + 0.5f, (float)y + 0.5f, plot) * s->b[3];
                if (k <= 0) continue;
                float *p = f + ((size_t)y * (size_t)w + (size_t)x) * 4;
                for (int j = 0; j < 3; j++) p[j] = s->b[j] * k + p[j] * (1 - k);
                p[3] = k + p[3] * (1 - k);
            }
    }
    for (size_t i = 0; ok && i < n; i++) {
        float al = f[i * 4 + 3];
        for (int j = 0; j < 3; j++) px[i * 4 + (size_t)j] = al > 0 ? (uint8_t)(unit(f[i * 4 + (size_t)j] / al) * 255 + 0.5f) : 0;
        px[i * 4 + 3] = (uint8_t)(unit(al) * 255 + 0.5f);
    }
    if (ok && c->small && c->sw == w && c->sh == h) ok = bare_image_update(c->small, px);
    else if (ok) {
        if (c->small) bare_image_free(c->small);
        c->small = bare_image_from_pixels(w, h, px);
        c->sw = w, c->sh = h;
        ok = c->small != 0;
    }
    free(f);
    free(px);
    return ok;
}

/* The fallback: at most 900 upright boxes. A line is a box for each part, an area a box with its middle height. */
static void boxes(SgCanvas *c, BareId id, float x, float y, float opacity) {
    float k = bare_pixel_scale();
    int step = c->n > 900 ? c->n / 900 + 1 : 1;
    bare_stack(.id = id, .position = BARE_ABSOLUTE, .x = x, .y = y, .width = c->w, .height = c->h, .clip = true, .passthrough = true,
               .opacity = opacity > 0.001f ? opacity : BARE_ZERO) {
        for (int i = 0; i < c->n; i += step) {
            const SgInst *s = &c->inst[i];
            float a = s->b[3], bx, by, bw, bh, r = 0, line = 0;
            int kind = (int)(s->c[0] + 0.5f);
            if (kind == 0) {
                bx = s->a[0], bw = s->a[2] - s->a[0], by = (s->a[1] + s->a[3]) * 0.5f, bh = (s->d[0] + s->d[1]) * 0.5f - by;
                a *= (s->d[2] + s->d[3]) * 0.5f;
            } else if (kind == 1) {
                float w = s->c[1];
                bx = fminf(s->a[0], s->a[2]) - w * 0.5f, bw = fabsf(s->a[2] - s->a[0]) + w;
                by = fminf(s->a[1], s->a[3]) - w * 0.5f, bh = fabsf(s->a[3] - s->a[1]) + w;
                if (s->c[3] > 0) a *= 0.6f;
            } else if (kind == 4) {
                bx = s->a[0] - s->a[2] * 0.5f, by = s->a[1] - s->a[3] * 0.5f, bw = s->a[2], bh = s->a[3], r = s->c[1], line = s->c[2];
            } else {
                bx = s->a[0] - s->a[2], by = s->a[1] - s->a[2], bw = bh = 2 * s->a[2], r = s->a[2], line = s->c[1];
            }
            if (bh <= 0 || bw <= 0) continue;
            BareColor col = { (uint8_t)(s->b[0] * 255), (uint8_t)(s->b[1] * 255), (uint8_t)(s->b[2] * 255), (uint8_t)(a * 255) };
            bare_box(.position = BARE_ABSOLUTE, .x = bx / k, .y = by / k, .width = bw / k, .height = bh / k, .radius = r / k,
                     .color = line > 0 ? BARE_CLEAR : col, .border = line / k, .border_color = col, .passthrough = true);
        }
    }
}

void sg_end(SgCanvas *c, BareId id, float x, float y, float opacity) {
    if (c->w < 4 || c->h < 4) return;
    float k = bare_pixel_scale();
    int cw = (int)ceilf(c->w * k), ch = (int)ceilf(c->h * k);
    bool small = cw * ch <= SMALL_PIXELS;
    if (!small && !ready(c, cw, ch)) { boxes(c, id, x, y, opacity); return; }
    uint64_t h = 1469598103934665603ull ^ ((uint64_t)c->n * 7919);
    const uint32_t *p = (const uint32_t *)c->inst;
    size_t words = sizeof *c->inst / 4 * (size_t)c->n;
    for (size_t i = 0; i < words; i++) h = (h ^ p[i]) * 1099511628211ull;
    h = (h ^ (uint64_t)cw << 32 ^ (uint64_t)ch << 1 ^ (uint64_t)small) * 1099511628211ull;
    if (!h) h = 1;
    if (small) {
        if (h != c->drawn && c->n) {
            if (!draw_small(c, cw, ch, c->plot * k)) { boxes(c, id, x, y, opacity); return; }
            c->drawn = h;
        }
    } else if (h != c->drawn && c->n) {
        c->drawn = h;
        float res[4] = { (float)cw, (float)ch, c->plot * k, 0 };
        bare_draw(.target = c->ca, .shader = sh, .clear = true, .vertex_count = 6, .instances = c->inst,
                  .instance_size = (int)sizeof(SgInst), .instance_count = c->n, .blend = BARE_BLEND_OVER, BARE_PARAMS(res));
        bare_pass(.target = c->cb, .shader = rs, .inputs = { c->ca });
    }
    if (c->n)
        bare_box(.id = id, .position = BARE_ABSOLUTE, .x = x, .y = y, .width = c->w, .height = c->h, .image = small ? c->small : c->cb,
                 .passthrough = true, .opacity = opacity > 0.001f ? opacity : BARE_ZERO);
}

void sg_free(SgCanvas *c) {
    if (c->ca) bare_image_free(c->ca);
    if (c->cb) bare_image_free(c->cb);
    if (c->small) bare_image_free(c->small);
    free(c->inst);
    memset(c, 0, sizeof *c);
}
