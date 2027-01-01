/* song.h: what Swarm knows about a song before it plays: its parts, and the moments where the drums come in (the drops).
 *
 * Pure C with the FFT of vis_dsp.h. A part that sounds like an earlier part has the same kind, so the chorus gets the same form each time. */
#ifndef SWARM_SONG_H
#define SWARM_SONG_H

#include <stdbool.h>
#include <stdint.h>

enum { SONG_PARTS = 64, SONG_DROPS = 64, SONG_BLASTS = 4096 };

typedef struct SongPart {
    double start;      /* seconds */
    int kind;          /* 0, 1, 2, ...: parts that sound alike have the same kind */
    float power;       /* 0 to 1: how loud this part is in this song */
} SongPart;

typedef struct SongDrop {
    double at;         /* seconds */
    float force;       /* 0 to 1 */
    float punch;       /* 0 to 1: 1 only for a drop that hits very hard in this song and by itself. It sets the size and the speed of the explosion */
} SongDrop;

/* An explosion: each drop, and each peak of the loudness between the drops. */
typedef struct SongBlast {
    double at;
    float force, punch;     /* as in SongDrop */
} SongBlast;

typedef struct SongMap {
    double duration;
    int nparts, ndrops, nkinds, nblasts;
    SongPart part[SONG_PARTS];
    SongDrop drop[SONG_DROPS];
    SongBlast blast[SONG_BLASTS];     /* in the order of time */
} SongMap;

/* mono: n samples at rate, -1 to 1. False: no memory. */
bool song_map(const float *mono, int n, int rate, SongMap *out);
int  song_part_at(const SongMap *m, double t);    /* the index of the part */
/* The drop that comes next (at >= t), the explosion that was last (at <= t); NULL: none. */
const SongDrop *song_next_drop(const SongMap *m, double t);
const SongBlast *song_last_blast(const SongMap *m, double t);

#endif
