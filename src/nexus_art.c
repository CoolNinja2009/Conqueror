/* nexus_art.c: see nexus_art.h. Each part is a polygon with round corners, drawn from its signed distance, so the edges
 * are smooth at every size. The units are those of the reference picture: the folder is 176 x 135. */
#include "nexus_art.h"

#include <ctype.h>
#include <math.h>
#include <string.h>

#define FOLDER_W 176.0f
#define FOLDER_H 135.0f
#define GLOW 13.0f   /* the space for the glow on each side */

const uint8_t nexus_colours[NEXUS_COLOURS][3] = {
    { 167, 116, 246 }, { 64, 190, 224 }, { 246, 108, 122 }, { 58, 196, 134 }, { 240, 178, 58 }, { 96, 154, 242 },
    { 236, 122, 200 },
};

typedef struct V2 { float x, y; } V2;

/* The signed distance to a polygon that is r smaller on each side than the outline, less r: round corners. */
static float shape(const V2 *v, int n, float r, float x, float y) {
    float d = 1e9f, s = 1;
    for (int i = 0, j = n - 1; i < n; j = i, i++) {
        float ex = v[j].x - v[i].x, ey = v[j].y - v[i].y, wx = x - v[i].x, wy = y - v[i].y;
        float t = (wx * ex + wy * ey) / (ex * ex + ey * ey);
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        float bx = wx - ex * t, by = wy - ey * t, q = bx * bx + by * by;
        if (q < d) d = q;
        int a = y >= v[i].y, b = y < v[j].y, c = ex * wy > ey * wx;
        if ((a && b && c) || (!a && !b && !c)) s = -s;
    }
    return s * sqrtf(d) - r;
}

typedef struct Px { float r, g, b, a; } Px;   /* premultiplied */

static float mixf(float a, float b, float t) { return a + (b - a) * t; }
static float sat(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

/* Puts a colour (0 to 1) with an alpha over the pixel. */
static void over(Px *p, const float c[3], float a) {
    a = sat(a);
    p->r = c[0] * a + p->r * (1 - a);
    p->g = c[1] * a + p->g * (1 - a);
    p->b = c[2] * a + p->b * (1 - a);
    p->a = a + p->a * (1 - a);
}

/* The base colour: k below 1 goes to a deep blue-black, w goes to white. */
static void tone(float out[3], const float c[3], float k, float w) {
    static const float deep[3] = { 0.030f, 0.036f, 0.062f };
    for (int i = 0; i < 3; i++) out[i] = sat(mixf(mixf(deep[i], c[i], k), 1.0f, w));
}

static float fit(int w, int h) {
    float a = (float)w / (FOLDER_W + 2 * GLOW), b = (float)h / (FOLDER_H + 2 * GLOW);
    return a < b ? a : b;
}

void nexus_folder_pixels(uint8_t *rgba, int w, int h, const uint8_t rgb[3]) {
    static const V2 back[]  = { { 17, 9 }, { 58, 9 }, { 75, 23 }, { 159, 23 }, { 159, 111 }, { 17, 111 } };
    static const V2 sheet1[] = { { 29, 23 }, { 147, 23 }, { 147, 90 }, { 29, 90 } };
    static const V2 sheet2[] = { { 23, 33 }, { 153, 33 }, { 153, 90 }, { 23, 90 } };
    static const V2 front[] = { { 10, 55 }, { 89, 55 }, { 106, 41 }, { 166, 41 }, { 159, 126 }, { 17, 126 } };
    float s = fit(w, h), ox = ((float)w - FOLDER_W * s) * 0.5f, oy = ((float)h - FOLDER_H * s) * 0.5f;
    float c[3] = { rgb[0] / 255.0f, rgb[1] / 255.0f, rgb[2] / 255.0f }, col[3];
    for (int py = 0; py < h; py++)
        for (int px = 0; px < w; px++) {
            float x = ((float)px + 0.5f - ox) / s, y = ((float)py + 0.5f - oy) / s;
            float db = shape(back, 6, 9, x, y), df = shape(front, 6, 9, x, y);
            float d1 = shape(sheet1, 4, 4, x, y), d2 = shape(sheet2, 4, 4, x, y);
            float out = db < df ? db : df;
            Px p = { 0 };
#define COVER(d) sat(0.5f - (d) * s)
#define LINE(d, width) sat(0.5f - (fabsf((d) + (width) * 0.5f) - (width) * 0.5f) * s)
            if (out > 0) {   /* the glow: near light and a wide, weak one, to zero at the edge of the picture */
                float g = 0.50f * expf(-out / 3.0f) + 0.20f * expf(-out / 8.0f), end = sat((GLOW - out) / 5.0f);
                over(&p, c, g * end);
            }
            float v = sat((y - 2) / 50.0f);
            tone(col, c, mixf(0.62f, 0.40f, v), 0);
            over(&p, col, COVER(db));
            tone(col, c, 1, 0.12f);
            over(&p, col, LINE(db, 1.7f) * 0.95f);

            float cut = sat(1 - expf(-(df > 0 ? df : 0) / 7.0f) * 0.45f);   /* the shadow of the front on the paper */
            tone(col, c, 0.86f * cut, 0.42f);
            over(&p, col, COVER(d1));
            tone(col, c, 0.98f * mixf(1, cut, 0.8f), 0.66f * mixf(1, cut, 0.4f));
            over(&p, col, COVER(d2));

            float f = sat((y - 32) / 103.0f), side = fabsf(x - 88) / 88;
            float light = mixf(0.86f, 0.40f, powf(f, 0.8f)) + 0.10f * (1 - side * side) * (1 - f);
            float bleed = 0.16f * expf(-(y - 34) / 13.0f) * (1 - side * side * 0.6f);   /* the paper seen through the front */
            float foot = 0.10f * expf((y - 135) / 9.0f);
            tone(col, c, light + foot, sat(bleed));
            over(&p, col, COVER(df) * 0.97f);
            tone(col, c, 1, 0.30f - 0.16f * f);
            over(&p, col, LINE(df, 2.1f));
#undef COVER
#undef LINE
            uint8_t *q = rgba + 4 * ((size_t)py * (size_t)w + (size_t)px);
            float inv = p.a > 0.0005f ? 1 / p.a : 0;
            q[0] = (uint8_t)(sat(p.r * inv) * 255 + 0.5f);
            q[1] = (uint8_t)(sat(p.g * inv) * 255 + 0.5f);
            q[2] = (uint8_t)(sat(p.b * inv) * 255 + 0.5f);
            q[3] = (uint8_t)(sat(p.a) * 255 + 0.5f);
        }
}

float nexus_folder_inset(int w, int h) { return w > 0 ? (1 - FOLDER_W * fit(w, h) / (float)w) * 0.5f : 0; }

void nexus_emblem_place(int w, int h, float *x, float *y, float *size) {
    float s = fit(w, h), oy = ((float)h - FOLDER_H * s) * 0.5f;
    *x = 0.5f;
    *y = (oy + 89 * s) / (float)h;
    *size = 50 * s / (float)h;
}

int nexus_folder_kind(const char *name) {
    static const char *const words[NEXUS_KINDS - 1][12] = {
        { "design", "art", "brand", "figma", "mockup", "wallpaper", "theme", NULL },
        { "code", "src", "source", "dev", "react", "web", "project", "repo", "script", NULL },
        { "photo", "image", "picture", "screenshot", "media", "camera", "meme", "asset", NULL },
        { "3d", "model", "mesh", "blender", "cad", "print", NULL },
        { "music", "audio", "sfx", "sound", "song", "podcast", NULL },
        { "doc", "note", "text", "paper", "report", "book", NULL },
        { "video", "clip", "film", "movie", "capture", "record", "stream", NULL },
        { "download", "installer", "setup", NULL },
        { "game", "steam", "save", "minecraft", NULL },
        { "archive", "backup", "old", "zip", NULL },
    };
    for (const char *p = name; *p; p++) {
        unsigned char here = (unsigned char)*p, prev = p == name ? 0 : (unsigned char)p[-1];
        if (p != name && isalnum(prev) && !(islower(prev) && isupper(here)) && !(isdigit(prev) && isalpha(here))) continue;
        for (int k = 0; k < NEXUS_KINDS - 1; k++)
            for (int j = 0; words[k][j]; j++) {
                size_t n = strlen(words[k][j]), i = 0;
                while (i < n && p[i] && tolower((unsigned char)p[i]) == words[k][j][i]) i++;
                if (i < n) continue;
                /* a short word must end here ("art" is not "article"), but a plural is good */
                const char *e = p + n + (p[n] == 's' || p[n] == 'S');
                if (n > 3 || !islower((unsigned char)*e)) return k;
            }
    }
    return NEXUS_KINDS - 1;
}

int nexus_name_colour(const char *name) {
    uint32_t h = 2166136261u;
    for (const char *p = name; *p; p++) h = (h ^ (uint32_t)tolower((unsigned char)*p)) * 16777619u;
    return (int)((h ^ (h >> 15)) % NEXUS_COLOURS);
}

/* ---- graph and panel ---- */

static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static void lay(uint8_t *p, const uint8_t c[3], float a) {   /* over what is there, straight alpha */
    float under = p[3] / 255.0f, out = a + under * (1 - a);
    if (out <= 0) return;
    for (int i = 0; i < 3; i++) p[i] = (uint8_t)((c[i] * a + p[i] * under * (1 - a)) / out + 0.5f);
    p[3] = (uint8_t)(out * 255 + 0.5f);
}

void nexus_graph_pixels(uint8_t *px, int w, int h, const float *a, const float *b, int n, float least,
                        const uint8_t ink_a[3], const uint8_t ink_b[3]) {
    memset(px, 0, (size_t)w * (size_t)h * 4);
    if (n < 2 || w < 8 || h < 8) return;
    float top = least;
    for (int i = 0; i < n; i++) { if (a[i] > top) top = a[i]; if (b && b[i] > top) top = b[i]; }
    float thick = h / 34.0f < 1 ? 1 : h / 34.0f, pad = thick + 1, usable = h - 2 * pad;
    for (int s = b ? 1 : 0; s >= 0; s--) {
        const float *v = s ? b : a;
        const uint8_t *ink = s ? ink_b : ink_a;
        for (int x = 0; x < w; x++) {
            float at = (float)x / (w - 1) * (n - 1);
            int i = (int)at;
            if (i > n - 2) i = n - 2;
            float f = at - i, e = f * f * (3 - 2 * f);       /* no overshoot below zero */
            float y = h - pad - (top > 0 ? (v[i] + (v[i + 1] - v[i]) * e) / top : 0) * usable;
            float slope = (top > 0 ? (v[i + 1] - v[i]) / top : 0) * usable * 6 * f * (1 - f) * (n - 1) / w;
            float reach = thick * sqrtf(1 + slope * slope);    /* a steep line keeps its width */
            for (int k = 0; k < h; k++) {
                uint8_t *p = px + ((size_t)k * w + x) * 4;
                if (k > y) lay(p, ink, 0.20f * (1 - (k - y) / (h - y + 1)));
                lay(p, ink, clamp01(reach / 2 + 0.5f - fabsf(k + 0.5f - y)));
            }
        }
    }
}

void nexus_panel_pixels(uint8_t *px, int w, int h, float slope, float radius, float line, const uint8_t fill[4], const uint8_t edge[4]) {
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        float up = slope * (1 - (x + 0.5f) / w);               /* 0 at the right edge */
        float top = up, bottom = h - up;                       /* both edges go in at the left */
        float qx = fabsf(x + 0.5f - w / 2.0f) - (w / 2.0f - radius), cy = (top + bottom) / 2;
        float qy = fabsf(y + 0.5f - cy) - ((bottom - top) / 2 - radius);
        float ax = qx > 0 ? qx : 0, ay = qy > 0 ? qy : 0, inside = qx > qy ? qx : qy;
        float d = sqrtf(ax * ax + ay * ay) + (inside < 0 ? inside : 0) - radius;
        uint8_t *p = px + ((size_t)y * w + x) * 4;
        p[0] = p[1] = p[2] = p[3] = 0;
        lay(p, fill, clamp01(0.5f - d) * fill[3] / 255.0f);
        lay(p, edge, clamp01(0.5f - d) * clamp01(d + line + 0.5f) * edge[3] / 255.0f);
    }
}
