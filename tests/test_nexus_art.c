/* The Nexus folder picture and the kinds of folder names (nexus_art.c). With a file name, it writes the picture as a
 * PPM on a dark ground, to look at. */
#include "test.h"
#include "nexus_art.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

TEST(kinds) {
    CHECK(nexus_folder_kind("01_Design_System") == 0);
    CHECK(nexus_folder_kind("02_React_Code") == 1);
    CHECK(nexus_folder_kind("Screenshots") == 2);
    CHECK(nexus_folder_kind("gta6clips") == 6);
    CHECK(nexus_folder_kind("MyMusic") == 4);
    CHECK(nexus_folder_kind("Start") == NEXUS_KINDS - 1);      /* not "art" */
    CHECK(nexus_folder_kind("article") == NEXUS_KINDS - 1);
    CHECK(nexus_folder_kind("Arts") == 0);
    CHECK(nexus_folder_kind("") == NEXUS_KINDS - 1);
    CHECK(nexus_name_colour("NVIDIA") == nexus_name_colour("nvidia"));
    for (int i = 0; i < 26; i++) {
        char n[2] = { (char)('a' + i), 0 };
        CHECK(nexus_name_colour(n) >= 0 && nexus_name_colour(n) < NEXUS_COLOURS);
    }
}

TEST(picture) {
    enum { W = 200, H = 150 };
    uint8_t *p = malloc(W * H * 4);
    CHECK(p != NULL);
    if (!p) return;
    nexus_folder_pixels(p, W, H, nexus_colours[1]);
    CHECK(p[3] == 0 && p[(W * H - 1) * 4 + 3] == 0);           /* the corners are clear */
    const uint8_t *mid = p + 4 * (100 * W + W / 2);
    CHECK(mid[3] > 240 && mid[2] > mid[0]);                    /* the front, in its colour */
    nexus_folder_pixels(p, 8, 6, nexus_colours[0]);            /* a very small picture is good too */
    free(p);
}

int main(int argc, char **argv) {
    if (argc > 1) {
        enum { W = 278, H = 208 };
        uint8_t *p = malloc(W * H * 4);
        FILE *f = fopen(argv[1], "wb");
        if (!p || !f) return 1;
        fprintf(f, "P6 %d %d 255\n", W, H * NEXUS_COLOURS);
        for (int k = 0; k < NEXUS_COLOURS; k++) {
            nexus_folder_pixels(p, W, H, nexus_colours[k]);
            for (int i = 0; i < W * H; i++)
                for (int c = 0; c < 3; c++) {
                    static const int ground[3] = { 9, 12, 20 };
                    fputc((p[4 * i + c] * p[4 * i + 3] + ground[c] * (255 - p[4 * i + 3])) / 255, f);
                }
        }
        fclose(f);
        free(p);
        return 0;
    }
    RUN(kinds);
    RUN(picture);
    return TEST_EXIT();
}
