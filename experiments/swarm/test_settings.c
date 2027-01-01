/* test-text: as it is
 * The settings of Swarm: the limits, the modes, the file and its errors. */
#include "test.h"
#include "settings.h"

#include <math.h>
#include <string.h>

static char last[200];
static void other(void *user, const char *name, const char *value) { (*(int *)user)++; snprintf(last, sizeof last, "%s=%s", name, value); }

TEST(table) {
    for (int i = 0; i < SETTING_COUNT; i++) {
        const SettingInfo *d = &SETTING[i];
        char a[64];
        CHECK(d->lo < d->hi && d->start >= d->lo && d->start <= d->hi);
        for (int k = 0; k < i; k++) CHECK(strcmp(d->name, SETTING[k].name));
        if (d->kind == K_CHOICE) CHECK(setting_choice(i, (int)d->hi, a, sizeof a) && !setting_choice(i, (int)d->hi + 1, a, sizeof a));
    }
}
TEST(modes) {
    Settings s;
    settings_start(&s);
    CHECK(settings_mode_of(&s) == MODE_INTENSE);
    s.light_glow = 3;
    settings_mode(&s, MODE_MILD);
    CHECK(settings_mode_of(&s) == MODE_MILD && s.light_glow == 3 && s.explode_on == 2);
    s.explode_size = 2;
    settings_mode(&s, MODE_INTENSE);
    CHECK(settings_mode_of(&s) == MODE_INTENSE && s.explode_size == 2 && s.explode_gap == 0.28f);      /* the own choice stays */
    s.explode_gap = 1;
    CHECK(settings_mode_of(&s) == -1);
}
TEST(file) {
    static char text[32768];
    Settings a, b;
    settings_surprise((settings_start(&a), &a), 5);
    a.explode_gap = 1.234f;
    int n = settings_write(&a, text, sizeof text);
    CHECK(n > 1000 && n < (int)sizeof text - 100);
    settings_start(&b);
    CHECK(settings_read(&b, text, NULL, NULL) == SETTING_COUNT);
    for (int i = 0; i < SETTING_COUNT; i++) CHECK(fabsf(*setting_at(&a, i) - *setting_at(&b, i)) < 0.001f * (SETTING[i].hi - SETTING[i].lo));
    int more = 0;
    settings_start(&b);
    CHECK(settings_read(&b, "light_glow = 999\r\nexplode_gap=nan\nvolume = loud\n# volume = 0\nstars = Dragon; Skull # two\nno value\n= 3\nmove_speed = 2", other, &more) == 3);
    CHECK(b.light_glow == 5 && b.move_speed == 2 && b.volume == 0.8f && b.explode_gap == 0.28f);
    CHECK(more == 1 && !strcmp(last, "stars=Dragon; Skull"));
    char tiny[40];
    settings_write(&a, tiny, sizeof tiny);
    CHECK(strlen(tiny) < sizeof tiny);
}
TEST(surprise) {
    for (unsigned k = 1; k < 200; k++) {
        Settings s, t;
        settings_start(&s);
        settings_surprise(&s, k);
        t = s;
        settings_clean(&t);
        CHECK(!memcmp(&s, &t, sizeof s) && s.volume == 0.8f && s.particles == 1 && s.color_theme >= 1);
    }
}
int main(void) { RUN(table); RUN(modes); RUN(file); RUN(surprise); return TEST_EXIT(); }
