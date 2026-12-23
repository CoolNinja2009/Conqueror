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
    if (!ready(c, cw, ch)) { boxes(c, id, x, y, opacity); return; }
    uint64_t h = 1469598103934665603ull ^ ((uint64_t)c->n * 7919);
    const uint32_t *p = (const uint32_t *)c->inst;
    size_t words = sizeof *c->inst / 4 * (size_t)c->n;
    for (size_t i = 0; i < words; i++) h = (h ^ p[i]) * 1099511628211ull;
    if (!h) h = 1;
    if (h != c->drawn && c->n) {
        c->drawn = h;
        float res[4] = { (float)cw, (float)ch, c->plot * k, 0 };
        bare_draw(.target = c->ca, .shader = sh, .clear = true, .vertex_count = 6, .instances = c->inst,
                  .instance_size = (int)sizeof(SgInst), .instance_count = c->n, .blend = BARE_BLEND_OVER, BARE_PARAMS(res));
        bare_pass(.target = c->cb, .shader = rs, .inputs = { c->ca });
    }
    if (c->n)
        bare_box(.id = id, .position = BARE_ABSOLUTE, .x = x, .y = y, .width = c->w, .height = c->h, .image = c->cb,
                 .passthrough = true, .opacity = opacity > 0.001f ? opacity : BARE_ZERO);
}

void sg_free(SgCanvas *c) {
    if (c->ca) bare_image_free(c->ca);
    if (c->cb) bare_image_free(c->cb);
    free(c->inst);
    memset(c, 0, sizeof *c);
}
