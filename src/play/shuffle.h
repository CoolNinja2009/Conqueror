/* shuffle.h: the orders of a music playlist.
 *
 * SHUFFLE_SMART makes a number of orders in which the songs of one artist and one album are spread, gives each order a cost, takes the
 * best one and makes it better with swaps. The cost counts the same artist, album or title near each other, songs that played or were
 * skipped lately and come early, and large steps between neighbours (genre, year, tempo). Pure: the same seed gives the same order
 * (tests/test_shuffle.c). The caller must make the album unique (with the album artist), so that two "Greatest Hits" stay apart. */
#ifndef CONQUEROR_SHUFFLE_H
#define CONQUEROR_SHUFFLE_H

#include <stdbool.h>
#include <stdint.h>

typedef enum ShuffleKind {
    SHUFFLE_OFF,
    SHUFFLE_SMART,
    SHUFFLE_RANDOM,       /* each order has the same chance */
    SHUFFLE_ALBUMS,       /* the albums in a random order, the songs of an album in theirs */
} ShuffleKind;

typedef struct ShuffleSong {
    const char *artist, *album, *title, *genre;   /* UTF-8, "" or NULL: not known */
    int    year, disc, track;
    double length;                                /* seconds, 0: not known */
    double bpm;                                   /* 0: not known */
    double hours;                                 /* since the song played, below 0: never */
    int    plays, skips;
    int    rating;                                /* 0 to 99 */
} ShuffleSong;

/* The order of n songs into out (indexes). first: this song stays at the start (the one that plays), or -1. False without
 * memory: out is then 0..n-1. */
bool shuffle_order(ShuffleKind kind, const ShuffleSong *songs, int n, int first, uint64_t seed, int *out);
/* The cost of an order, for tests: lower is better. */
double shuffle_cost(const ShuffleSong *songs, const int *order, int n);
/* The chance that the user skips the song, from 0 to 1. A song without a history gives 0.25. */
double shuffle_skip_rate(int plays, int skips);

#endif
