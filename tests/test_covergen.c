/* test_covergen.c: covers from names (src/covergen.c). With a file name, it writes a sheet of covers as a PPM picture. */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "covergen.h"

static uint8_t *draw(int side, const char *artist, const char *album, const char *title) {
    uint8_t *px = malloc((size_t)side * (size_t)side * 4 + 4);
    memset(px + (size_t)side * (size_t)side * 4, 0xA5, 4);
    covergen_draw(px, side, artist, album, title, NULL);
    CHECK(px[(size_t)side * (size_t)side * 4] == 0xA5);
    return px;
}
static int differ(const uint8_t *a, const uint8_t *b, int side) {
    int n = 0;
    for (int i = 0; i < side * side; i++) n += memcmp(a + i * 4, b + i * 4, 3) != 0;
    return n;
}

TEST(names_decide) {
    uint8_t *a = draw(64, "Mira Vale", "Paper Suns", "Slow Neon"), *b = draw(64, "Mira Vale", "Paper Suns", "Afterglow");
    uint8_t *c = draw(64, "Mira Vale", "Other Album", "Slow Neon"), *d = draw(64, "The Quiet Harbour", "Low Tide", "Low Tide");
    CHECK(differ(a, b, 64) == 0);                  /* the songs of an album */
    CHECK(differ(a, c, 64) > 200);
    CHECK(!memcmp(a, c, 3));                       /* one artist: the same background */
    CHECK(differ(a, d, 64) > 200);
    free(a); free(b); free(c); free(d);
}
TEST(names_that_are_not_usual) {
    static const char *const names[] = { "", "a", "!!!", "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E", "9", "zzzzzzzzzzzzzzzzzzzzzzzzzzzzz", "\xFF\xFE" };
    for (int i = 0; i < 7; i++)
        for (int side = 1; side <= 97; side += 32) {
            uint8_t *p = draw(side, names[i], names[(i + 1) % 7], names[(i + 2) % 7]);
            CHECK(p[3] == 255);
            if (side > 60) { uint8_t *plain = malloc((size_t)side * (size_t)side * 4); for (int k = 0; k < side * side; k++) memcpy(plain + k * 4, p, 4); CHECK(differ(p, plain, side) > 40); free(plain); }
            free(p);
        }
}

static void sheet(const char *file) {
    static const char *const names[][2] = { { "Mira Vale", "Paper Suns" }, { "The Quiet Harbour", "Low Tide" }, { "Oskar Lindqvist Trio", "Night Bus" }, { "Anna Berg", "Snow" },
        { "Mira Vale", "Second Album" }, { "Delta Nine", "Go" }, { "Kite", "Everything we said" }, { "The Paper Boats", "Harvest" }, { "Lumen", "Zigzag" }, { "Ada", "Quartz" },
        { "Hollow Coast", "Tin Roof" }, { "Nils", "Fjord" } };
    enum { S = 200, C = 6, R = 2 };
    uint8_t *all = calloc((size_t)S * C * S * R, 3);
    for (int i = 0; i < C * R; i++) {
        uint8_t *p = malloc(S * S * 4);
        covergen_draw(p, S, names[i][0], names[i][1], "", NULL);
        for (int y = 0; y < S; y++) for (int x = 0; x < S; x++) memcpy(all + ((size_t)(i / C * S + y) * (S * C) + (size_t)(i % C * S + x)) * 3, p + (y * S + x) * 4, 3);
        free(p);
    }
    FILE *f = fopen(file, "wb");
    if (f) { fprintf(f, "P6 %d %d 255\n", S * C, S * R); fwrite(all, 3, (size_t)S * C * S * R, f); fclose(f); }
    free(all);
}

int main(int argc, char **argv) {
    RUN(names_decide);
    RUN(names_that_are_not_usual);
    if (argc > 1) sheet(argv[1]);
    return TEST_EXIT();
}
