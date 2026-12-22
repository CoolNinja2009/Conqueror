/* typeicon.c: Conqueror's own pictures for file types and drives (image.h). A small distance-field painter makes them at each
 * size, so they are the same on every desktop. */
#include "image.h"

#include <math.h>

typedef struct Pen { float *px; int size; float k; } Pen;   /* px: premultiplied RGBA; k: pixels for one unit of a 48 x 48 grid */
typedef float (*Shape)(float x, float y, const float *a);

/* hypotf needs glibc 2.35, and Rocky Linux 9 has 2.34 */
static float length2(float x, float y) { return sqrtf(x * x + y * y); }
static float box(float x, float y, const float *a) {       /* x, y, w, h, radius */
    float cx = a[0] + a[2] / 2, cy = a[1] + a[3] / 2, r = a[4];
    float dx = fabsf(x - cx) - a[2] / 2 + r, dy = fabsf(y - cy) - a[3] / 2 + r;
    return length2(dx > 0 ? dx : 0, dy > 0 ? dy : 0) + fminf(fmaxf(dx, dy), 0) - r;
}
static float ring(float x, float y, const float *a) { return fabsf(length2(x - a[0], y - a[1]) - a[2]) - a[3]; }   /* centre, radius, half width */
static float disc(float x, float y, const float *a) { return length2(x - a[0], y - a[1]) - a[2]; }
static float line(float x, float y, const float *a) {      /* from, to, half width */
    float px = x - a[0], py = y - a[1], bx = a[2] - a[0], by = a[3] - a[1], t = (px * bx + py * by) / (bx * bx + by * by);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return length2(px - bx * t, py - by * t) - a[4];
}
static float triangle(float x, float y, const float *a) {  /* three points in clockwise order */
    float d = -1e9f;
    for (int i = 0; i < 3; i++) {
        float ax = a[i * 2], ay = a[i * 2 + 1], bx = a[(i * 2 + 2) % 6], by = a[(i * 2 + 3) % 6], l = length2(bx - ax, by - ay);
        d = fmaxf(d, ((by - ay) * (x - ax) - (bx - ax) * (y - ay)) / l);
    }
    return d;
}
static float page(float x, float y, const float *a) {      /* a sheet with a cut corner */
    (void)a;
    static const float b[] = { 9, 4, 30, 40, 3.5f };
    return fmaxf(box(x, y, b), ((x - 29) - (y - 4)) / 1.41421f);
}

static void fill(Pen *p, Shape s, const float *a, uint32_t top, uint32_t bottom, float alpha) {
    for (int y = 0; y < p->size; y++)
        for (int x = 0; x < p->size; x++) {
            float fx = ((float)x + .5f) / p->k, fy = ((float)y + .5f) / p->k, c = .5f - s(fx, fy, a) * p->k;
            if (c <= 0) continue;
            if (c > 1) c = 1;
            c *= alpha;
            float t = fy / 48, *o = p->px + ((size_t)y * (size_t)p->size + (size_t)x) * 4;
            for (int i = 0; i < 3; i++) {
                float a0 = (float)(top >> (16 - 8 * i) & 255) / 255, b0 = (float)(bottom >> (16 - 8 * i) & 255) / 255;
                o[i] = o[i] * (1 - c) + (a0 + (b0 - a0) * t) * c;
            }
            o[3] = o[3] * (1 - c) + c;
        }
}
#define FILL(shape, color, ...) fill(&p, shape, (const float[]){ __VA_ARGS__ }, color, color, 1)
#define FADE(shape, top, bottom, ...) fill(&p, shape, (const float[]){ __VA_ARGS__ }, top, bottom, 1)
#define SOFT(shape, color, alpha, ...) fill(&p, shape, (const float[]){ __VA_ARGS__ }, color, color, alpha)

unsigned char *lx_type_icon(int kind, int size) {
    static const uint32_t tint[LX_KIND_COUNT] = {
        [LX_FILE] = 0x8A94A6, [LX_TEXT] = 0x5B7C99, [LX_CODE] = 0x5A67D8, [LX_IMAGE] = 0x2A9D8F, [LX_AUDIO] = 0xD6568C, [LX_VIDEO] = 0x7C4DDB, [LX_ARCHIVE] = 0xC98A1B,
        [LX_PDF] = 0xD64541, [LX_DOCUMENT] = 0x2F6FDE, [LX_SHEET] = 0x2E9E5B, [LX_SLIDES] = 0xE0702B, [LX_PROGRAM] = 0x475569, [LX_PACKAGE] = 0xA9713A,
        [LX_DISC] = 0x64748B, [LX_FONT] = 0x374151, [LX_WEB] = 0x1F8FCB, [LX_LINK] = 0x4B8BF4 };
    if (kind < 0 || kind >= LX_KIND_COUNT) return NULL;
    Pen p = { calloc((size_t)size * (size_t)size * 4, sizeof(float)), size, (float)size / 48 };
    unsigned char *out = malloc((size_t)size * (size_t)size * 4);
    if (!p.px || !out) { free(p.px); free(out); return NULL; }
    uint32_t c = tint[kind];
    if (kind == LX_FOLDER) {
        FILL(box, 0xD9982B, 4, 9, 19, 12, 3);
        FADE(box, 0xF0B640, 0xDC9A28, 4, 13, 40, 27, 3);
        FADE(box, 0xFFDB7D, 0xF3B945, 4, 17, 40, 23, 3);
    } else if (kind == LX_DRIVE || kind == LX_USB || kind == LX_NETWORK) {
        FADE(box, 0xC9D2DE, 0x8D99AA, 5, 14, 38, 21, 4);
        FADE(box, 0x7C8899, 0x566173, 5, 27, 38, 8, 4);
        FILL(disc, 0x5EEAD4, 37, 31, 1.7f);
        if (kind == LX_USB) { FILL(line, 0x334155, 24, 11, 24, 24, 1.1f); FILL(disc, 0x334155, 24, 24, 2.6f); FILL(triangle, 0x334155, 24, 6, 27.5f, 12, 20.5f, 12); FILL(line, 0x334155, 24, 20, 30, 16, 1); }
        if (kind == LX_NETWORK) { FILL(line, 0x334155, 24, 35, 24, 41, 1.2f); FILL(line, 0x334155, 12, 42, 36, 42, 1.2f); FILL(disc, 0x1F8FCB, 24, 42, 3); }
    } else {
        SOFT(page, 0x0F172A, .10f, 0);
        FADE(page, 0xFFFFFF, 0xE9EDF3, 0);
        fill(&p, box, (const float[]){ 9, 35, 30, 9, 3.5f }, c, c, 1);
        FILL(box, c, 9, 35, 30, 4, 0);
        FILL(triangle, 0xC5CEDB, 29, 4, 39, 14, 29, 14);
        switch (kind) {
        case LX_TEXT: for (int i = 0; i < 4; i++) FILL(line, 0x9AA7B8, 15, 18 + (float)i * 4, i == 3 ? 26.f : 33.f, 18 + (float)i * 4, .9f); break;
        case LX_DOCUMENT: FILL(box, c, 15, 16, 9, 8, 1); for (int i = 0; i < 4; i++) FILL(line, 0x9AA7B8, i < 2 ? 27.f : 15.f, 17.5f + (float)i * 4.3f, 33, 17.5f + (float)i * 4.3f, .9f); break;
        case LX_PDF: FILL(line, c, 16, 30, 24, 15, 1.2f); FILL(line, c, 24, 15, 32, 28, 1.2f); FILL(line, c, 17, 27, 32, 25, 1.2f); break;
        case LX_CODE: FILL(line, c, 20, 18, 15, 23.5f, 1.2f); FILL(line, c, 15, 23.5f, 20, 29, 1.2f); FILL(line, c, 28, 18, 33, 23.5f, 1.2f); FILL(line, c, 33, 23.5f, 28, 29, 1.2f); break;
        case LX_IMAGE: FILL(box, 0xCDEBE6, 14, 16, 20, 15, 2); FILL(disc, 0xF4B740, 20, 20.5f, 2); FILL(triangle, c, 26, 20, 33.5f, 30.5f, 18.5f, 30.5f); break;
        case LX_AUDIO: FILL(disc, c, 20, 28.5f, 3); FILL(disc, c, 30, 26.5f, 3); FILL(line, c, 22.4f, 28, 22.4f, 17.5f, .9f); FILL(line, c, 32.4f, 26, 32.4f, 15.5f, .9f); FILL(line, c, 22.4f, 17.7f, 32.4f, 15.7f, 1.3f); break;
        case LX_VIDEO: FILL(box, c, 14, 16, 20, 15, 2.5f); FILL(triangle, 0xFFFFFF, 21.5f, 19.5f, 28.5f, 23.5f, 21.5f, 27.5f); break;
        case LX_ARCHIVE: for (int i = 0; i < 5; i++) FILL(box, c, i & 1 ? 24.f : 21.f, 8 + (float)i * 3.4f, 3, 2.4f, .4f); FILL(box, c, 20.5f, 25.5f, 7, 7, 1.5f); FILL(box, 0xFFFFFF, 22.7f, 28, 2.6f, 2.8f, .6f); break;
        case LX_SHEET: FILL(box, 0xD5EFDF, 14, 16, 20, 15, 1.5f); for (int i = 0; i < 4; i++) FILL(line, c, 14, 16 + (float)i * 5, 34, 16 + (float)i * 5, .6f); for (int i = 0; i < 3; i++) FILL(line, c, 14 + (float)i * 10, 16, 14 + (float)i * 10, 31, .6f); break;
        case LX_SLIDES: FILL(box, 0xFBE3D3, 14, 16, 20, 13, 1.5f); FILL(disc, c, 21, 22.5f, 4); FILL(line, c, 28, 20, 32, 20, .9f); FILL(line, c, 28, 24, 32, 24, .9f); FILL(line, c, 24, 29, 24, 32, .9f); break;
        case LX_PROGRAM: FILL(box, 0x1E293B, 14, 16, 20, 15, 2); FILL(line, 0x86EFAC, 17.5f, 20, 21, 23, 1); FILL(line, 0x86EFAC, 21, 23, 17.5f, 26, 1); FILL(line, 0x86EFAC, 23.5f, 27, 28.5f, 27, 1); break;
        case LX_PACKAGE: FILL(box, 0xE4C49A, 15, 17, 18, 14, 1.5f); FILL(box, c, 15, 17, 18, 4, 1.5f); FILL(box, c, 22, 17, 4, 9, .5f); break;
        case LX_DISC: FILL(disc, 0xCBD5E1, 24, 24, 8.5f); FILL(ring, c, 24, 24, 8.5f, .7f); FILL(disc, 0xFFFFFF, 24, 24, 2.6f); FILL(ring, c, 24, 24, 2.6f, .6f); break;
        case LX_FONT: FILL(line, c, 17, 31, 24, 14.5f, 1.4f); FILL(line, c, 24, 14.5f, 31, 31, 1.4f); FILL(line, c, 19.7f, 25.5f, 28.3f, 25.5f, 1.2f); break;
        case LX_WEB: FILL(ring, c, 24, 24, 8, .9f); FILL(line, c, 16, 24, 32, 24, .7f); FILL(line, c, 24, 16, 24, 32, .7f); FILL(ring, c, 18, 24, 10, .6f); break;
        case LX_LINK: FILL(line, c, 17, 30, 29, 18, 1.5f); FILL(line, c, 22, 17.5f, 30, 17.5f, 1.5f); FILL(line, c, 30, 17.5f, 30, 25.5f, 1.5f); break;
        default: for (int i = 0; i < 3; i++) FILL(line, 0xC5CEDB, 15, 20 + (float)i * 4.5f, i == 2 ? 25.f : 33.f, 20 + (float)i * 4.5f, .9f); break;
        }
    }
    for (int i = 0; i < size * size; i++) {
        float a = p.px[i * 4 + 3];
        for (int k = 0; k < 3; k++) out[i * 4 + k] = (unsigned char)(a > 0 ? fminf(p.px[i * 4 + k] / a, 1) * 255 + .5f : 0);
        out[i * 4 + 3] = (unsigned char)(a * 255 + .5f);
    }
    free(p.px);
    return out;
}
