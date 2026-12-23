/* seedview.h: the seeds as Conqueror shows them. A worker thread keeps a copy of the catalogue (seeds.h), writes the jobs of the user and
 * starts the helper ConquerorSeeds. No call here reads the disk on the thread that calls it. Without a catalogue the worker does nothing. */
#ifndef CONQUEROR_SEEDVIEW_H
#define CONQUEROR_SEEDVIEW_H

#include "seeds.h"

/* One state of the catalogue. It does not change. */
typedef struct SeedView {
    Seed *seed;                            /* ON, SHRINKING, BACK and GONE */
    int n;
    SeedJob *job;                          /* without the sources */
    int njob;
    SeedEvent *event;                      /* the newest first */
    int nevent;
    wchar_t **root;                        /* the folders that the system part works in (Windows) */
    int nroot;
    SeedOptions opt;
    int count[3];                          /* the seeds on the disk, by SeedHealth */
    uint64_t bytes[3];
    bool restored;                         /* the catalogue was damaged: this is its backup copy */
    int *slot, mask;
} SeedView;

/* exe: the helper. wake: called when there is something new, from the worker. */
void seedview_start(const wchar_t *state_dir, const wchar_t *exe, void (*wake)(void));
void seedview_quit(void);
/* The newest state, or NULL. For one thread only. It stays valid until the next call. */
const SeedView *seedview_now(void);
void seedview_shown(bool on);              /* the list is on the screen: look more often */

/* The jobs of one action of the user. The strings and the sources are copied. Returns the number of the group, 0 without memory. */
int64_t seedview_add(const SeedJob *jobs, int n);
void    seedview_cancel(int64_t group);
void    seedview_options(SeedOptions o);
/* Waits until all jobs of the group ended. False: they did not end in time. */
bool    seedview_wait(int64_t group, uint32_t ms);

/* The state of a group. */
typedef struct SeedGroup {
    int jobs, ended, failed, cancelled;
    uint64_t done, total, gained;          /* bytes */
    SeedJobKind kind;
    const SeedJob *works;                  /* the first job that works now, or NULL */
    const SeedJob *bad;                    /* the first job that failed, or NULL */
} SeedGroup;
bool seedview_group(const SeedView *v, int64_t group, SeedGroup *out);        /* false: the catalogue has no such job yet */

/* The seed at a path, or NULL. any: also a file that came back. */
const Seed *seedview_at(const SeedView *v, const wchar_t *path, bool any);
/* dir is in a folder that the system part works in: its files are no cloud files. */
bool seedview_covers(const SeedView *v, const wchar_t *dir);

/* What needs the items: seeds that are not in these items themselves. */
typedef struct SeedUse {
    int seeds, lost;                       /* lost: they have no other good source */
    uint64_t bytes;                        /* of the lost ones */
    const Seed *first;                     /* a lost one if there is one */
    const wchar_t *place;                  /* the source that first needs */
} SeedUse;
/* used (can be NULL): n values, true for each item that is or has such a source. */
bool seedview_uses(const SeedView *v, const wchar_t *const *paths, int n, SeedUse *out, bool *used);
/* A seed or a source is at the path or below it. */
bool seedview_touches(const SeedView *v, const wchar_t *path);

/* Writes a seed packet with these seeds. The result comes later. */
void seedview_export(const wchar_t *file, const wchar_t *dir, const int64_t *seeds, int n);
typedef struct SeedExport { bool ok; int written, skipped; uint32_t error; wchar_t file[SEEDS_PATH]; } SeedExport;
bool seedview_exported(SeedExport *out);   /* true one time for each packet */

#endif
