/* test_soundrule.c: the rules of the sound (src/play/soundrule.c). */
#include "test.h"

#include <math.h>
#include <string.h>

#include "soundrule.h"

static bool near_to(double a, double b) { return fabs(a - b) < 0.02; }

TEST(equalizer) {
    char s[1200];
    float g[EQ_BANDS];
    CHECK(eq_flat(eq_presets[0].gain) && eq_pregain(eq_presets[0].gain) == 0);
    for (int i = 0; i < eq_preset_count; i++) {
        CHECK(eq_find(eq_presets[i].gain) == i && eq_pregain(eq_presets[i].gain) <= 0);
        eq_text(eq_presets[i].gain, s, sizeof s);
        CHECK(eq_read(s, g) && eq_find(g) == i);
        for (int b = 0; b < EQ_BANDS; b++) CHECK(eq_presets[i].gain[b] + eq_pregain(eq_presets[i].gain) <= 0.001f);
    }
    eq_filter(eq_presets[1].gain, s, sizeof s);
    CHECK(!strncmp(s, "lavfi=[volume@pre=volume=-6.0dB,equalizer@b0=f=31:t=o:w=1:g=6.0,", 64));
    CHECK(strstr(s, "equalizer@b9=f=16000:t=o:w=1:g=0.0]") != NULL);
    CHECK(!eq_read("1 2 3", g) && !eq_read("", g) && !eq_read("1 2 3 4 5 6 7 8 9 nan", g));
    CHECK(eq_read("99 -99 0 0 0 0 0 0 0 0", g) && g[0] == EQ_MAX && g[1] == -EQ_MAX && eq_find(g) < 0);
}
TEST(loudness) {
    double i = 0, p = 0;
    CHECK(loud_read("[x] Summary:\n\n  Integrated loudness:\n    I:         -9.4 LUFS\n    Threshold: -19.6 LUFS\n\n  Loudness range:\n    LRA:         5.1 LU\n\n  True peak:\n    Peak:        0.3 dBFS\n", &i, &p));
    CHECK(near_to(i, -9.4) && near_to(p, 0.3) && near_to(loud_gain(i, p), -8.6));
    CHECK(near_to(loud_gain(-26, -3), 2));         /* a quiet song with a high peak */
    CHECK(near_to(loud_gain(-26, -20), 8) && near_to(loud_gain(-50, -45), 12));
    CHECK(!loud_read("", &i, &p) && !loud_read("Summary:\n I: -70.0 LUFS\n Peak: -inf dBFS", &i, &p) && !loud_read("Summary:\n I: -inf LUFS", &i, &p));
}
TEST(fades) {
    FadeSong a = { "Mira Vale", "Paper Suns", "", 1, 3, 200 }, b = { "mira vale", "Paper Suns", "", 1, 4, 180 }, c = { "Kite", "Other", "", 1, 4, 180 };
    CHECK(fade_seconds(6, &a, &b) == 0);           /* the next song of the album */
    CHECK(fade_seconds(6, &b, &a) == 6 && fade_seconds(6, &a, &c) == 6 && fade_seconds(0, &a, &c) == 0);
    FadeSong last = a, first = b;
    last.track = 12; first.disc = 2; first.track = 1;
    CHECK(fade_seconds(6, &last, &first) == 0);
    c.length = 20;
    CHECK(fade_seconds(6, &a, &c) == 0);
    c.length = 40;
    CHECK(near_to(fade_seconds(12, &a, &c), 10));
    double o, i;
    for (int k = 0; k <= 10; k++) {                /* the power of both together stays the same */
        fade_gains(k / 10.0, &o, &i);
        CHECK(near_to(pow(10, o / 10) + pow(10, i / 10), 1));
    }
    fade_gains(0, &o, &i);
    CHECK(o == 0 && i == -90);
    CHECK(sleep_gain(30, 20) == 0 && sleep_gain(0, 20) == -60 && sleep_gain(10, 20) < sleep_gain(15, 20));
}

int main(void) {
    RUN(equalizer);
    RUN(loudness);
    RUN(fades);
    return TEST_EXIT();
}
