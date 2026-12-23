/* seedfind.h: finds sources for files that can become seeds: archives and copies near the file, on the other drives, and the link that a
 * browser saved. A candidate has the same size, and for a copy also the same bytes at three places. The helper reads each candidate
 * completely before it removes a byte. Call these functions on a worker thread. */
#ifndef CONQUEROR_SEEDFIND_H
#define CONQUEROR_SEEDFIND_H

#include "seeds.h"

typedef struct SeedWant {
    wchar_t *path;
    uint64_t size;
    PlatSeedNo no;                         /* it cannot become a seed: then nothing else is set */
    bool small;                            /* smaller than SEEDS_MIN_SIZE */
    int needed_by;                         /* another file of the list needs this one as its source: its index, else -1 */
    SeedSrc src[SEEDS_SOURCES];            /* the best one first */
    int nsrc;
    PlatFileInfo info;
} SeedWant;

typedef struct SeedFind {
    SeedWant *want;                        /* seedfind_end sorts the sources and frees nothing here */
    int n;
    const wchar_t *const *places;          /* more folders to look in, from the user. Can be NULL */
    int nplaces;
    const wchar_t *skip;                   /* the state folder: nothing in it is a source. Can be NULL */
    PlatAtomic *cancel;                    /* can be NULL */
    PlatAtomic looked;                     /* the files that it looked at, for the UI */
    void *priv;
} SeedFind;

/* The files below path (or path itself) that can be of interest. The list grows; false: no memory, or a stop. */
bool seedfind_list(SeedWant **want, int *n, const wchar_t *path, PlatAtomic *cancel);
/* Fast: the folders near each file, Downloads, the places and the saved links. */
void seedfind_near(SeedFind *f);
/* All drives. It can need minutes. */
void seedfind_deep(SeedFind *f);
void seedwants_free(SeedWant *w, int n);
/* The space that comes free when each file with a source becomes a seed. */
uint64_t seedwants_gain(const SeedWant *w, int n, int *files);
/* An address from the user as a source. False: the address is not accepted. */
bool seedfind_link(SeedWant *w, const char *url);

#endif
