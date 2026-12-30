/* test_taste.c: what the log tells about songs (src/play/taste.c), and a made listener who uses the old and the new shuffle. */
#include "test.h"

#include <math.h>
#include <stdlib.h>

#include "shuffle.h"
#include "taste.h"

#define DAY 864000000000ull
#define NOW (150000 * DAY)
#define MOST 6000
static PlayEvent v[MOST];
static int n;

static void add(uint64_t song, double days, char how, int heard, char end, int hour, uint64_t before) {
    v[n++] = (PlayEvent){ .start = NOW - (uint64_t)(days * (double)DAY), .song = song, .before = before, .heard = heard, .length = 200, .hour = hour, .how = how, .end = end };
}
/* events of a different song, so that there are enough. They are one like for each hour */
static void fill(void) { n = 0; for (int i = 0; i < TASTE_EVENTS; i++) add(999, 1, 'o', 200, 'e', i % 24, 0); }
static TasteOf of(uint64_t song, int hour) {
    Taste *t = taste_build(v, n, NOW);
    CHECK(t != NULL);
    TasteOf o = t ? taste_of(t, song, hour) : (TasteOf){ 0 };
    taste_free(t);
    return o;
}
static bool near_(double a, double b) { return fabs(a - b) < 0.001; }
static double like(double days, char how, int heard, char end) { fill(); add(1, days, how, heard, end, 12, 0); return of(1, 12).like; }

TEST(values) {
    n = 0;
    CHECK(taste_build(v, 0, NOW) == NULL);
    CHECK(near_(like(0, 'h', 30, 'n'), 3) && near_(like(0, 'h', 200, 'e'), 3) && near_(like(0, 'h', 25, 'n'), -0.5));   /* below 15% of 200 seconds */
    CHECK(near_(like(0, 's', 160, 'n'), 1) && near_(like(0, 'o', 200, 'e'), 1) && near_(like(0, 's', 120, 'n'), 0));
    CHECK(near_(like(0, 's', 10, 'n'), -2) && near_(like(0, 'o', 10, 'p'), -2) && near_(like(0, 'h', 10, 'n'), -0.5));
    CHECK(near_(like(0, 's', 10, 'q'), 0) && near_(like(0, 's', 10, 'x'), 0));
    CHECK(near_(like(90, 'h', 200, 'e'), 1.5) && near_(like(30, 's', 5, 'n'), -1) && near_(like(60, 's', 5, 'n'), -0.5) && near_(like(180, 's', 200, 'e'), 0.25));
}

TEST(limits_and_unknown) {
    fill();
    for (int i = 0; i < 10; i++) { add(1, 0, 'h', 200, 'e', 12, 0); add(2, 0, 's', 5, 'n', 12, 0); }
    CHECK(near_(of(1, 12).like, 9) && near_(of(2, 12).like, -6));
    TasteOf o = of(77, 12);
    CHECK(!o.known && o.like == 0 && o.surprise && o.hour_fit == 0 && !o.after[0]);
}

TEST(surprises) {
    fill();
    add(1, 181, 's', 200, 'e', 12, 0);
    add(2, 100, 's', 200, 'e', 12, 0);
    add(3, 61, 's', 5, 'n', 12, 0);
    add(4, 59, 's', 5, 'n', 12, 0);
    CHECK(of(1, 1).surprise && !of(2, 1).surprise && of(3, 1).surprise && !of(4, 1).surprise);
}

TEST(hours) {
    fill();
    for (int i = 0; i < 4; i++) add(1, 1, 's', 200, 'e', 23, 0);
    CHECK(of(1, 23).hour_fit == 0);                              /* 4 events are too few */
    add(1, 1, 's', 200, 'e', 1, 0);
    CHECK(near_(of(1, 23).hour_fit, 1) && near_(of(1, 0).hour_fit, 1) && near_(of(1, 12).hour_fit, -1));
}

TEST(partners) {
    fill();
    for (int i = 0; i < 3; i++) { add(2, 1, 'h', 200, 'e', 12, 1); add(3, 1, 's', 5, 'n', 12, 1); add(4, 1, 'o', 200, 'e', 12, 1); }
    add(1, 1, 'o', 200, 'e', 12, 0);
    for (int i = 0; i < 2; i++) add(5, 1, 'h', 200, 'e', 12, 1);
    TasteOf o = of(1, 12);
    int found = 0;
    for (int i = 0; i < TASTE_NEAR; i++) {
        if (o.after[i] == 2) found += near_(o.after_cost[i], -1);
        else if (o.after[i] == 3) found += near_(o.after_cost[i], 0.5);
        else CHECK(o.after[i] == 0);
    }
    CHECK(found == 2);
}

/* ---- a made listener ---- */

/* splitmix64 */
static uint64_t rnd(uint64_t *s) {
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static double unit(uint64_t *s) { return (double)(rnd(s) >> 11) / 9007199254740992.0; }

#define SONGS 300
#define DAYS 100
#define EACH 20       /* songs of the shuffle on one day */

/* The early skips of a listener with secret likes. Each day: some songs by hand, then 20 songs of a new smart shuffle. */
static int listen_to(uint64_t seed, bool learn) {
    static ShuffleSong s[SONGS];
    static char artist[SONGS][16];
    static double wants[SONGS], last[SONGS];
    static int order[SONGS], plays[SONGS], skips[SONGS];
    uint64_t r = seed;
    int early = 0;
    n = 0;
    for (int i = 0; i < SONGS; i++) {
        wants[i] = unit(&r);
        last[i] = -1;
        plays[i] = skips[i] = 0;
        snprintf(artist[i], sizeof artist[i], "Artist %d", i / 6);
    }
    for (int day = 0; day < DAYS; day++) {
        uint64_t now = NOW + (uint64_t)day * DAY, before = 0;
        for (int k = 0; k < 2; k++) {        /* the best of 8 songs that come to mind */
            int best = 0;
            for (int j = 0, i; j < 8; j++) { i = (int)(unit(&r) * SONGS); if (j == 0 || wants[i] > wants[best]) best = i; }
            v[n++] = (PlayEvent){ now, (uint64_t)best + 1, before, 200, 200, 20, 'h', 'e' };
            before = (uint64_t)best + 1;
            plays[best]++;
            last[best] = day;
        }
        Taste *t = learn ? taste_build(v, n, now) : NULL;
        for (int i = 0; i < SONGS; i++) {
            s[i] = (ShuffleSong){ .artist = artist[i], .hours = last[i] < 0 ? -1 : (day - last[i]) * 24, .plays = plays[i], .skips = skips[i], .key = (uint64_t)i + 1 };
            if (!t) continue;
            TasteOf o = taste_of(t, s[i].key, 20);
            s[i].has_like = true, s[i].like = o.like, s[i].hour_fit = o.hour_fit, s[i].surprise = o.surprise;
            memcpy(s[i].after, o.after, sizeof s[i].after);
            memcpy(s[i].after_cost, o.after_cost, sizeof s[i].after_cost);
        }
        taste_free(t);
        shuffle_order(SHUFFLE_SMART, s, SONGS, -1, rnd(&r), order);
        for (int k = 0; k < EACH; k++) {
            int i = order[k];
            bool skip = unit(&r) < 0.7 * (1 - wants[i]) + 0.03;     /* also a loved song can come at a wrong time */
            v[n++] = (PlayEvent){ now + (uint64_t)k + 1, (uint64_t)i + 1, before, skip ? 8 : 200, 200, 20, 's', skip ? 'n' : 'e' };
            before = (uint64_t)i + 1;
            if (skip) skips[i]++, early++;
            else plays[i]++;
            last[i] = day;
        }
    }
    return early;
}

TEST(a_made_listener) {
    int was = 0, now = 0;
    for (uint64_t seed = 1; seed <= 5; seed++) {
        int a = listen_to(seed, false), b = listen_to(seed, true);
        printf("  listener %d: %d early skips of %d with the old rules, %d with the new ones\n", (int)seed, a, DAYS * EACH, b);
        was += a, now += b;
    }
    printf("  %.1f%% fewer\n", 100.0 * (was - now) / was);
    CHECK(now <= was * 0.85);
}

int main(void) {
    RUN(values);
    RUN(limits_and_unknown);
    RUN(surprises);
    RUN(hours);
    RUN(partners);
    RUN(a_made_listener);
    return TEST_EXIT();
}
