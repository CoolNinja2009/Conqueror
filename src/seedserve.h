/* seedserve.h: the work of the helper ConquerorSeeds (docs/plans/m27-seeds.md). It gives the bytes of a seed to the program that opens
 * it, does the jobs of the catalogue (seeds.h) and looks after the sources. One helper works on a state folder. */
#ifndef CONQUEROR_SEEDSERVE_H
#define CONQUEROR_SEEDSERVE_H

#include "seeds.h"

typedef struct SeedServeOptions {
    PlatAtomic *quit;              /* ends the work when it is not 0. The seeds stay. Can be NULL */
    const wchar_t *exe;            /* this program, for the start at sign-in while there are seeds. NULL: no such start */
    uint32_t idle_ms;              /* without seeds and jobs it ends after this time (0: 5 seconds) */
    uint64_t keep_free;            /* so much space stays free (0: SEEDS_FREE, but at most 2% of the drive) */
    uint32_t again_ms;             /* for tests: "shrink again" after this time in place of the days */
} SeedServeOptions;

/* Works until quit, or until there is no seed and no job. Returns 0 at once when another helper works on this folder. */
int seeds_serve(const wchar_t *state_dir, const SeedServeOptions *o);

/* ---- for the setup program and the command line ---- */
int  seeds_on_disk(const wchar_t *state_dir);                            /* the number of seeds, -1 when the catalogue cannot be read */
bool seeds_end_helper(const wchar_t *state_dir, uint32_t wait_ms);       /* false: it still runs. The seeds stay closed for programs */
/* Brings back the seeds at path and below it (NULL: all). First it stops the jobs that make seeds there, so a file that is not a seed yet
 * stays complete. It starts the work in this process when no helper runs. Returns the number of seeds that are left there, -1 when the
 * catalogue cannot be read. After a 0, no job from before makes a seed there. */
int  seeds_bring_back(const wchar_t *state_dir, const wchar_t *path, const SeedServeOptions *o);
bool seeds_below(const wchar_t *path, const wchar_t *dir);               /* path is dir or is below it */

#endif
