/* test_shuffle.c: the orders of a music playlist (src/play/shuffle.c). Each check uses many seeds. */
#include "test.h"

#include <math.h>
#include <stdlib.h>

#include "shuffle.h"

#define MANY 6000
static ShuffleSong songs[MANY];
static char text[MANY][3][32];
static int order_[MANY];

/* n songs: `artists` artists with `per` albums each */
static void fill(int n, int artists, int per) {
    memset(songs, 0, sizeof songs);
    for (int i = 0; i < n; i++) {
        int a = i * artists / n;
        snprintf(text[i][0], 32, "Artist %d", a);
        snprintf(text[i][1], 32, "Album %d.%d", a, i % per);
        snprintf(text[i][2], 32, "Song %d", i);
        songs[i] = (ShuffleSong){ .artist = text[i][0], .album = text[i][1], .title = text[i][2], .hours = -1 };
    }
}

static bool complete(int n) {
    static bool seen[MANY];
    memset(seen, 0, sizeof seen);
    for (int i = 0; i < n; i++) {
        if (order_[i] < 0 || order_[i] >= n || seen[order_[i]]) return false;
        seen[order_[i]] = true;
    }
    return true;
}

static int pairs(int n) {
    int c = 0;
    for (int i = 1; i < n; i++) c += !strcmp(songs[order_[i]].artist, songs[order_[i - 1]].artist);
    return c;
}

static int place(int n, int song) {
    for (int i = 0; i < n; i++)
        if (order_[i] == song) return i;
    return -1;
}

TEST(all_songs_once) {
    for (int kind = SHUFFLE_OFF; kind <= SHUFFLE_ALBUMS; kind++)
        for (int n = 0; n < 40; n += 1 + n / 4) {
            fill(n ? n : 1, 3, 2);
            CHECK(shuffle_order((ShuffleKind)kind, songs, n, n ? n / 2 : -1, 7 + (uint64_t)n, order_));
            CHECK(complete(n));
            if (kind != SHUFFLE_OFF && n > 1) CHECK(order_[0] == n / 2);
        }
}

TEST(same_seed) {
    static int a[200];
    fill(200, 20, 2);
    shuffle_order(SHUFFLE_SMART, songs, 200, -1, 42, order_);
    memcpy(a, order_, sizeof a);
    shuffle_order(SHUFFLE_SMART, songs, 200, -1, 42, order_);
    CHECK(!memcmp(a, order_, sizeof a));
    shuffle_order(SHUFFLE_SMART, songs, 200, -1, 43, order_);
    CHECK(memcmp(a, order_, sizeof a) != 0);
}

TEST(artists_are_apart) {
    fill(100, 10, 2);
    int smart = 0, plain = 0;
    for (uint64_t s = 1; s <= 30; s++) {
        shuffle_order(SHUFFLE_SMART, songs, 100, -1, s, order_);
        smart += pairs(100);
        shuffle_order(SHUFFLE_RANDOM, songs, 100, -1, s, order_);
        plain += pairs(100);
    }
    printf("  pairs of one artist in 30 orders: smart %d, random %d\n", smart, plain);
    CHECK(smart == 0);
    CHECK(plain > 100);
    /* one artist with more than half of the songs: pairs are necessary, and the search ends */
    for (int i = 0; i < 60; i++) songs[i].artist = "One";
    shuffle_order(SHUFFLE_SMART, songs, 100, -1, 5, order_);
    CHECK(complete(100) && pairs(100) <= 24);
}

TEST(recent_and_skipped_come_late) {
    fill(100, 50, 1);
    songs[10].hours = 1;                      /* it played one hour ago */
    songs[10].plays = 5;
    songs[20].hours = 2000, songs[20].plays = 1, songs[20].skips = 12;
    songs[30].rating = 99;
    double recent = 0, skipped = 0, loved = 0;
    for (uint64_t s = 1; s <= 60; s++) {
        shuffle_order(SHUFFLE_SMART, songs, 100, -1, s, order_);
        recent += place(100, 10), skipped += place(100, 20), loved += place(100, 30);
    }
    printf("  mean place of 100: played lately %.0f, often skipped %.0f, 5 stars %.0f\n", recent / 60, skipped / 60, loved / 60);
    CHECK(recent / 60 > 65);
    CHECK(skipped / 60 > 55);
    CHECK(loved / 60 < 50);
    CHECK(fabs(shuffle_skip_rate(0, 0) - 0.25) < 1e-9);
    CHECK(shuffle_skip_rate(1, 9) > shuffle_skip_rate(9, 1));
}

TEST(steps_are_smooth) {
    fill(80, 40, 1);
    for (int i = 0; i < 80; i++) songs[i].genre = i % 2 ? "Jazz" : "Metal", songs[i].bpm = i % 2 ? 70 : 110;
    int smart = 0, plain = 0;
    for (uint64_t s = 1; s <= 20; s++) {
        shuffle_order(SHUFFLE_SMART, songs, 80, -1, s, order_);
        for (int i = 1; i < 80; i++) smart += order_[i] % 2 != order_[i - 1] % 2;
        shuffle_order(SHUFFLE_RANDOM, songs, 80, -1, s, order_);
        for (int i = 1; i < 80; i++) plain += order_[i] % 2 != order_[i - 1] % 2;
    }
    printf("  changes of the genre: smart %d, random %d\n", smart / 20, plain / 20);
    CHECK(smart * 3 < plain * 2);
    /* 140 is the double of 70, so it is a near tempo */
    ShuffleSong two[2] = { { .bpm = 70, .hours = -1 }, { .bpm = 140, .hours = -1 } }, apart[2] = { { .bpm = 70, .hours = -1 }, { .bpm = 98, .hours = -1 } };
    int o[2] = { 0, 1 };
    CHECK(shuffle_cost(two, o, 2) < shuffle_cost(apart, o, 2));
}

TEST(versions_of_a_song) {
    ShuffleSong s[2] = { { .title = "Low Tide", .hours = -1 }, { .title = "low tide (Live)", .hours = -1 } }, t[2] = { { .title = "Low Tide", .hours = -1 }, { .title = "Low", .hours = -1 } };
    int o[2] = { 0, 1 };
    CHECK(shuffle_cost(s, o, 2) > shuffle_cost(t, o, 2) + 9);
}

TEST(albums_stay_whole) {
    fill(60, 5, 2);
    for (int i = 0; i < 60; i++) songs[i].track = 60 - i;      /* the list has them in the wrong order */
    for (uint64_t s = 1; s <= 10; s++) {
        shuffle_order(SHUFFLE_ALBUMS, songs, 60, -1, s, order_);
        int breaks = 0;
        bool tracks = true;
        for (int i = 1; i < 60; i++) {
            const ShuffleSong *a = &songs[order_[i - 1]], *b = &songs[order_[i]];
            if (strcmp(a->album, b->album)) breaks++;
            else if (a->track > b->track) tracks = false;
        }
        CHECK(complete(60) && breaks == 9 && tracks);
    }
}

TEST(large_lists) {
    fill(MANY, 300, 3);
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    CHECK(shuffle_order(SHUFFLE_SMART, songs, MANY, 17, 9, order_));
    QueryPerformanceCounter(&b);
    double ms = (double)(b.QuadPart - a.QuadPart) * 1000 / (double)f.QuadPart;
    printf("  %d songs: %.0f ms, %d pairs\n", MANY, ms, pairs(MANY));
    CHECK(complete(MANY) && order_[0] == 17 && ms < 1500);
    CHECK(pairs(1000) == 0);
}

static double mean_place(int song, int seeds) {
    double at = 0;
    for (int s = 1; s <= seeds; s++) {
        shuffle_order(SHUFFLE_SMART, songs, 100, -1, (uint64_t)s, order_);
        at += place(100, song);
    }
    return at / seeds;
}

TEST(the_log_of_the_player) {
    fill(100, 50, 1);
    for (int i = 0; i < 100; i++) songs[i].has_like = true, songs[i].key = (uint64_t)i + 1, songs[i].plays = 1;
    songs[10].like = 6, songs[20].like = -5, songs[30].hour_fit = 1;
    double liked = mean_place(10, 60), skipped = mean_place(20, 60), hour = mean_place(30, 60);
    printf("  mean place of 100: liked %.0f, skipped %.0f, right hour %.0f\n", liked, skipped, hour);
    CHECK(liked < 25 && skipped > 65 && hour < 45);
    songs[20].like = -5 / 8.0, songs[20].surprise = true;      /* 90 days later: taste_of gives the song a new chance */
    double back_again = mean_place(20, 60);
    printf("  the skipped song after 90 days: %.0f\n", back_again);
    CHECK(back_again < skipped - 20);
    CHECK(fabs(shuffle_start_cost(&songs[50]) - 1) < 1e-9);    /* the same as a song without a history before */
    /* the places 4, 12, 20 and so on */
    songs[10].like = songs[20].like = songs[30].hour_fit = 0, songs[20].surprise = false;
    for (int i = 0; i < 100; i += 5) songs[i].surprise = true;
    int there = 0;
    for (uint64_t s = 1; s <= 20; s++) {
        shuffle_order(SHUFFLE_SMART, songs, 100, -1, s, order_);
        for (int p = 4; p < 100; p += 8) there += songs[order_[p]].surprise;
    }
    printf("  surprises at their places: %d of 240\n", there);
    CHECK(there > 180 && complete(100));
    /* partners: only in this direction */
    int go[2] = { 0, 1 }, back[2] = { 1, 0 };
    fill(2, 2, 1);
    songs[0].has_like = songs[1].has_like = true;
    songs[0].key = 1, songs[1].key = 2;
    songs[0].after[2] = 2, songs[0].after_cost[2] = -1;
    CHECK(fabs(shuffle_cost(songs, go, 2) - shuffle_cost(songs, back, 2) + 1) < 1e-6);
}

int main(void) {
    RUN(all_songs_once);
    RUN(same_seed);
    RUN(artists_are_apart);
    RUN(recent_and_skipped_come_late);
    RUN(steps_are_smooth);
    RUN(versions_of_a_song);
    RUN(albums_stay_whole);
    RUN(the_log_of_the_player);
    RUN(large_lists);
    return TEST_EXIT();
}
