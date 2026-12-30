/* covergen_ui.c: see covergen_ui.h. */
#include "covergen_ui.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "covergen.h"

#define KEPT 160
#define PER_FRAME 3

typedef struct Made { uint64_t key; BareImage image; double used; } Made;
static Made made[KEPT];

static unsigned char *words(const char *text, int weight, float size, int *w, int *h, int *x, int *y, float *advance) {
    (void)weight;
    return bare_text_pixels(text, 0, size, w, h, x, y, advance);
}

unsigned char *covergen_pixels(const char *artist, const char *album, const char *title, int side) {
    unsigned char *px = malloc((size_t)side * (size_t)side * 4);
    if (px) covergen_draw(px, side, artist, album, title, words);
    return px;
}

BareImage covergen_image(const char *artist, const char *album, const char *title, int px) {
    static double frame;
    static int here;
    int side = px <= 64 ? 64 : px <= 128 ? 128 : px <= 256 ? 256 : 512;   /* few sizes, so one cover serves many places */
    const char *parts[3] = { artist, album[0] ? album : title, album[0] ? "a" : "t" };
    uint64_t key = 0xCBF29CE484222325ull ^ (uint64_t)side;
    for (int i = 0; i < 3; i++) {
        for (const unsigned char *c = (const unsigned char *)parts[i]; *c; c++) key = (key ^ *c) * 0x100000001B3ull;
        key = (key ^ 0xFF) * 0x100000001B3ull;
    }
    double now = bare_time();
    int oldest = 0;
    for (int i = 0; i < KEPT; i++) {
        if (made[i].image && made[i].key == key) { made[i].used = now; return made[i].image; }
        if (made[i].used < made[oldest].used) oldest = i;
    }
    if (now != frame) { frame = now; here = 0; }
    if (here >= PER_FRAME) { bare_wake(); return 0; }
    here++;
    unsigned char *pixels = covergen_pixels(artist, album, title, side);
    if (!pixels) return 0;
    if (made[oldest].image) bare_image_free(made[oldest].image);
    made[oldest] = (Made){ key, bare_image_from_pixels(side, side, pixels), now };
    free(pixels);
    return made[oldest].image;
}
