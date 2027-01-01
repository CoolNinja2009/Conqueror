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

/* An explosion. */
typedef struct SongBlast {
    double at;
    float force, punch;     /* as in SongDrop */
} SongBlast;

/* When the song explodes (settings.h has the limits). */
typedef struct SongRules {
    int on;                       /* 0 never, 1 drops, 2 and the hardest bass hits, 3 and each peak of the loudness */
    float ease;                   /* 1: normal. More: weaker hits too */
    float gap, rest;              /* seconds between two explosions, and after a drop */
    float build, build_least;     /* seconds that are free before a drop with a force of build_least or more */
    float small, large;           /* the punch of the weakest and of the hardest hit */
    float drop_size;
} SongRules;

typedef struct SongMap {
    double duration;
    int nparts, ndrops, nkinds, nblasts;
    SongPart part[SONG_PARTS];
    SongDrop drop[SONG_DROPS];
    SongBlast blast[SONG_BLASTS];     /* in the order of time; song_blasts makes them */
    float *hit, *loud;                /* how the bass goes up in each 50 ms, the loudness in each 10 ms */
    int nhit, nloud;
} SongMap;

/* mono: n samples at rate, -1 to 1. False: no memory. */
bool song_map(const float *mono, int n, int rate, SongMap *out);
void song_blasts(SongMap *m, const SongRules *r);
void song_map_free(SongMap *m);
int  song_part_at(const SongMap *m, double t);    /* the index of the part */
/* The drop that comes next (at >= t), the explosion that was last (at <= t); NULL: none. */
const SongDrop *song_next_drop(const SongMap *m, double t);
const SongBlast *song_last_blast(const SongMap *m, double t);

#endif
