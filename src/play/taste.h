/* taste.h: what the log of the player (PlayEvent in store.h) tells about songs, as numbers for the shuffle. Fixed rules, no learning machine:
 * a song that the user starts by hand gains, a song that the user skips early loses, and each event counts half after some weeks.
 * Pure (tests/test_taste.c). tests/bench_shuffle.c measures the rules on a real log. */
#ifndef PLAY_TASTE_H
#define PLAY_TASTE_H

#include <stdbool.h>
#include <stdint.h>

#include "store.h"

#define TASTE_EVENTS 50        /* with fewer events in the log, the shuffle has its old rules */
#define TASTE_NEAR 4           /* partners of a song */

typedef struct TasteOf {
    bool   known;              /* the log has the song */
    double like;               /* -6 to 9 */
    double hour_fit;           /* -1 to 1: the user hears the song at this hour of the day less or more than other songs */
    bool   surprise;           /* not heard for a long time, or skipped a long time ago */
    uint64_t after[TASTE_NEAR];   /* songs that fit after this one, or do not. 0: none */
    float  after_cost[TASTE_NEAR];
} TasteOf;

typedef struct Taste Taste;
/* The events must be in the order of time. NULL: too few events, or no memory. */
Taste  *taste_build(const PlayEvent *v, int n, uint64_t now);
TasteOf taste_of(const Taste *t, uint64_t song, int hour);
void    taste_free(Taste *t);

/* less than 20 seconds or less than 15% heard, and the user went on */
bool taste_early_skip(const PlayEvent *e);
/* the user wanted this song: by hand with half of it or 30 seconds, or nearly all of it (80%) */
bool taste_liked(const PlayEvent *e);

#endif
