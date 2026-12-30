/* covergen.c: see covergen.h. */
#include "covergen.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "covers.h"

#define LETTERS 9
#define WORDS_FROM 150      /* a smaller picture has no words */

typedef struct Palette { uint32_t back, one, two, ink; } Palette;   /* 0xRRGGBB */
static const Palette palettes[] = {
    { 0x1F2A44, 0xE8A87C, 0xC38D9E, 0xF4EDE4 }, { 0xF1E9DA, 0x2F5D62, 0xD9722E, 0x23302F }, { 0x2B2D2F, 0xF2C14E, 0xF78154, 0xF5F1E8 },
    { 0xDCE5E2, 0x31493C, 0x7A9E7E, 0x1E2B24 }, { 0x3C1642, 0xF2A65A, 0x5DB7A5, 0xF7EFE5 }, { 0xEAD7C5, 0x8C2F39, 0x33658A, 0x2A1B1D },
    { 0x0F3D3E, 0xE2DCC8, 0xF1A661, 0xF1F1F1 }, { 0xC9D6DF, 0x1E2022, 0xE4572E, 0x1E2022 }, { 0x4A2C2A, 0xD8B384, 0x9CAF88, 0xF6EBDD },
    { 0x222E50, 0x9BC1BC, 0xED6A5A, 0xF4F1BB }, { 0xF4F1DE, 0x3D405B, 0xE07A5F, 0x3D405B }, { 0x2D3A3A, 0xA3B18A, 0xDAD7CD, 0xF2F0E9 },
};

static uint32_t hash(const char *s, uint32_t h) {
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h ^ (h >> 15);
}

static float cover01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static void mix(uint8_t *p, uint32_t c, float k) {
    for (int i = 0; i < 3; i++) {
        float v = (float)((c >> (16 - i * 8)) & 255);
        p[i] = (uint8_t)((float)p[i] + (v - (float)p[i]) * k + 0.5f);
    }
}

/* How much of the pixel at x is inside a..b. */
static float span(float x, float a, float b) { return cover01(fminf(x + 1, b) - fmaxf(x, a)); }

typedef struct Letters { float size[LETTERS]; int n; } Letters;   /* size: 0.12 to 1 */

static Letters letters_of(const char *name) {
    char t[COVERS_TEXT];
    Letters l = { { 0 }, 0 };
    covers_normalise(name, t, sizeof t);
    for (const unsigned char *c = (const unsigned char *)t; *c && l.n < LETTERS; c++) {
        if (*c == ' ') continue;
        int v = *c >= 'a' && *c <= 'z' ? *c - 'a' : *c >= '0' && *c <= '9' ? (*c - '0') * 2 : *c % 26;
        l.size[l.n++] = 0.12f + 0.88f * (float)v / 25;
    }
    for (int i = 0; l.n < 5; i++) l.size[l.n++] = 0.2f + 0.15f * (float)((i * 3 + 1) % 5);   /* a short name */
    return l;
}

/* The shapes fill w * h pixels from the top. */
static void shapes(uint8_t *px, int side, float h, int style, const Letters *l, const Palette *p) {
    float s = (float)side, pad = s * 0.09f, step = (s - pad * 2) / (float)l->n;
    for (int y = 0; y < side && (float)y < h; y++)
        for (int x = 0; x < side; x++) {
            uint8_t *q = px + ((size_t)y * (size_t)side + (size_t)x) * 4;
            float fx = (float)x, fy = (float)y;
            if (style == 0) {            /* bars: a skyline of letters */
                for (int i = 0; i < l->n; i++) {
                    float a = pad + step * (float)i, top = h - (h - pad) * l->size[i];
                    float k = span(fx, a, a + step * 0.8f) * span(fy, top, h);
                    if (k > 0) mix(q, i % 3 == 1 ? p->two : p->one, k);
                }
            } else if (style == 1) {     /* rings: each letter is the width of one */
                float cx = s - pad * 0.4f, cy = h, r = hypotf(fx + 0.5f - cx, fy + 0.5f - cy), at = s * 0.08f, room = s * 1.02f, sum = 0;
                for (int i = 0; i < l->n; i++) sum += l->size[i] + 0.25f;
                for (int i = 0; i < l->n; i++) {
                    float wide = room * (l->size[i] + 0.25f) / sum;
                    float k = cover01(fminf(r + 0.5f, at + wide * 0.62f) - fmaxf(r - 0.5f, at));
                    if (k > 0) mix(q, i % 2 ? p->two : p->one, k);
                    at += wide;
                }
            } else {                     /* dots: a grid that repeats the name */
                int cols = l->n < 6 ? l->n : 6;
                float cell = (s - pad * 2) / (float)cols;
                int c = (int)floorf((fx + 0.5f - pad) / cell), r = (int)floorf((fy + 0.5f - pad) / cell);
                if (c < 0 || c >= cols || r < 0 || pad + cell * (float)(r + 1) > h + cell * 0.3f) continue;
                int i = (r * cols + c) % l->n;
                float d = hypotf(fx + 0.5f - pad - cell * ((float)c + 0.5f), fy + 0.5f - pad - cell * ((float)r + 0.5f));
                float k = cover01(cell * (0.12f + 0.36f * l->size[i]) - d + 0.5f);
                if (k > 0) mix(q, (r + c) % 4 == 1 ? p->two : p->one, k);
            }
        }
}

static void put_text(uint8_t *px, int side, CoverText text, const char *s, int weight, float size, float x, float y, uint32_t ink, float k) {
    int w = 0, h = 0, ox = 0, oy = 0;
    unsigned char *mask = text(s, weight, size, &w, &h, &ox, &oy, NULL);
    for (int j = 0; mask && j < h; j++)
        for (int i = 0; i < w; i++) {
            int tx = (int)x + ox + i, ty = (int)y + oy + j;
            if (tx >= 0 && ty >= 0 && tx < side && ty < side && mask[j * w + i]) mix(px + ((size_t)ty * (size_t)side + (size_t)tx) * 4, ink, k * (float)mask[j * w + i] / 255);
        }
    free(mask);
}

static float width_of(CoverText text, const char *s, int weight, float size) {
    float a = 0;
    free(text(s, weight, size, NULL, NULL, NULL, NULL, &a));
    return a;
}

/* Cuts s so that it fits, with "..." at the end. */
static void fit(CoverText text, char *s, size_t cap, int weight, float size, float room) {
    if (width_of(text, s, weight, size) <= room) return;
    size_t n = strlen(s);
    if (n > cap - 4) n = cap - 4;
    while (n > 1) {
        do n--; while (n && ((unsigned char)s[n] & 0xC0) == 0x80);   /* whole characters */
        memcpy(s + n, "\xE2\x80\xA6", 4);
        if (width_of(text, s, weight, size) <= room) return;
    }
}

void covergen_draw(uint8_t *px, int side, const char *artist, const char *album, const char *title, CoverText text) {
    const char *name = album[0] ? album : title;
    uint32_t a = hash(artist[0] ? artist : name, 2166136261u), b = hash(name, a);
    const Palette *p = &palettes[a % (sizeof palettes / sizeof *palettes)];
    for (size_t i = 0; i < (size_t)side * (size_t)side; i++) {
        px[i * 4] = (uint8_t)(p->back >> 16);
        px[i * 4 + 1] = (uint8_t)(p->back >> 8);
        px[i * 4 + 2] = (uint8_t)p->back;
        px[i * 4 + 3] = 255;
    }
    bool words = text && side >= WORDS_FROM;
    float s = (float)side, h = words ? s * 0.64f : s;
    Letters l = letters_of(name);
    shapes(px, side, h, (int)(b % 3), &l, p);
    if (!words) return;
    char line[COVERS_TEXT];
    float pad = s * 0.09f, room = s - pad * 2;
    snprintf(line, sizeof line, "%s", name);
    float size = s * 0.105f, small = s * 0.055f;
    while (size > s * 0.065f && width_of(text, line, 1, size) > room) size *= 0.93f;   /* a long name is a little smaller */
    fit(text, line, sizeof line, 1, size, room);
    put_text(px, side, text, line, 1, size, pad, s * 0.82f, p->ink, 1);
    if (!artist[0]) return;
    snprintf(line, sizeof line, "%s", artist);
    fit(text, line, sizeof line, 0, small, room);
    put_text(px, side, text, line, 0, small, pad, s * 0.905f, p->ink, 0.75f);
}
