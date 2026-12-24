/* seeds.h: the catalogue of the seeds (docs/plans/m27-seeds.md). A seed is a file without its bytes that Conqueror makes again from
 * a source. The catalogue is the SQLite file <state folder>/seeds/seeds.db. Conqueror and the helper ConquerorSeeds both open it:
 * Conqueror adds jobs, and the helper does them (seedserve.c). Each call reads or writes the disk, so do not call it on the UI thread.
 *
 * The bytes of a file go only after the hash, the sources and the state SEED_SHRINKING are on the disk. */
#ifndef CONQUEROR_SEEDS_H
#define CONQUEROR_SEEDS_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#include "plat/plat_file.h"
#include "plat/plat_seed.h"
#include "plat/plat_sync.h"

#define SEEDS_MIN_SIZE (1u << 20)          /* a smaller file gives too little */
#define SEEDS_MAX(a, b) ((a) > (b) ? (a) : (b))
#define SEEDS_FREE (1ull << 30)            /* so much space stays free when a file comes back */
#define SEEDS_SOURCES 8                    /* sources of one seed */
#define SEEDS_MIN(a, b) ((a) < (b) ? (a) : (b))
#define SEEDS_MAX(a, b) ((a) > (b) ? (a) : (b))
#define SEEDS_PATH 4096                    /* characters of a path buffer */

typedef enum SeedKind { SEED_COPY = 1, SEED_ARCHIVE, SEED_LINK } SeedKind;

typedef enum SeedSrcState {
    SRC_OK,
    SRC_AWAY,                              /* its drive is not there, or no server answered */
    SRC_CHANGED,                           /* the size or the date is different: only a full check tells more */
    SRC_GONE,
    SRC_BAD,                               /* it gave bytes that are not the bytes of the file */
} SeedSrcState;

typedef enum SeedState {
    SEED_FULL,                             /* the file has its bytes and never was a seed */
    SEED_SHRINKING,                        /* the bytes can be there or not: seedserve.c looks at its start */
    SEED_ON,                               /* a seed */
    SEED_BACK,                             /* an ordinary file again. Its sources stay in the catalogue */
    SEED_GONE,                             /* the user deleted it */
} SeedState;

typedef struct SeedSrc {
    int64_t id;
    SeedKind kind;
    SeedSrcState state;
    wchar_t *place;                        /* the path of the copy or the archive, or the address */
    wchar_t *item;                         /* ARCHIVE: the path in the archive. Else NULL */
    char *etag;                            /* LINK: the version that the server names. Else NULL */
    PlatFileInfo file;                     /* COPY and ARCHIVE: the size, the date and the identity at the last check. LINK: size only */
    uint64_t checked;                      /* the time of the last complete read (file time) */
} SeedSrc;

typedef struct Seed {
    PlatSeedId id;
    SeedState state;
    wchar_t *path;
    PlatFileInfo file;                     /* the identity of the file */
    uint64_t made, back, asked;            /* file times: it became a seed, it came back, a program asked the last time. See seed_lost for back */
    uint32_t opens;                        /* so many times a program asked */
    char *program;                         /* the last one, UTF-8. Can be NULL */
    SeedSrc *src;
    int nsrc;
} Seed;

/* A seed that is not at its place, and nobody told where it is: a program deleted it or moved it (Linux: no event tells it). It still
 * counts as a seed, so its sources stay protected, for SEEDS_LOST_DAYS. The time since then is in back. */
#define SEEDS_LOST_DAYS 30
static inline bool seed_lost(const Seed *s) { return s->state == SEED_ON && s->back != 0; }

typedef enum SeedHealth { SEED_SAFE, SEED_ONE, SEED_RISK } SeedHealth;     /* two good sources or more, one, none */
SeedHealth seed_health(const Seed *s);

typedef enum SeedJobKind {
    JOB_SHRINK = 1,                        /* path, src: the sources that the user chose, the best one first */
    JOB_AGAIN,                             /* seed: from its known sources */
    JOB_BACK,                              /* seed */
    JOB_BACK_ALL,
    JOB_CHECK,                             /* seed, 0: all. Reads the sources completely */
    JOB_MAKE,                              /* seed: the user deleted it, and wants it again */
    JOB_PLANT,                             /* path: a seed packet. to: the folder */
    JOB_FREE,                              /* path: a source that the user wants to change. The seeds from it come back first */
    JOB_LET_GO,                            /* path: a source that the user deletes, moves or changes in any case */
    JOB_SEEN,                              /* path: a seed or a folder with seeds or sources is there now. to: its path before (can be NULL) */
    JOB_FORGET,                            /* seed: a record that is no seed any more */
    JOB_LOOK,                              /* looks at all sources and seeds, without a read of their bytes. path: only at it and below it.
                                            * to: the same path again, when the user deleted it for good */
} SeedJobKind;

typedef enum SeedJobState { JOB_WAITS, JOB_WORKS, JOB_DONE, JOB_FAILED, JOB_CANCELLED } SeedJobState;

typedef enum SeedFault {                   /* why a job failed: the UI has the words */
    FAULT_NONE, FAULT_SYSTEM /* error */, FAULT_PLACE /* error: a PlatSeedNo */, FAULT_SMALL, FAULT_NO_SOURCE, FAULT_NOT_SAME, FAULT_IN_USE,
    FAULT_IS_SOURCE, FAULT_NO_SPACE, FAULT_CHANGED, FAULT_PACKET, FAULT_MISSING, FAULT_EXISTS,
} SeedFault;

typedef struct SeedJob {
    int64_t id;
    SeedJobKind kind;
    SeedJobState state;
    int64_t seed;
    int64_t group;                         /* the jobs of one action of the user have the same number */
    wchar_t *path, *to;
    SeedSrc *src;
    int nsrc;
    SeedFault fault;
    uint32_t error;
    uint64_t done, total;                  /* bytes */
    uint64_t gained;                       /* SHRINK: the space that came free */
} SeedJob;

typedef struct SeedEvent { int64_t id; uint64_t when; int what; int64_t seed; wchar_t *path; char *text; uint64_t bytes; } SeedEvent;
enum { EVENT_SHRUNK = 1, EVENT_CAME_BACK, EVENT_OPENED, EVENT_FAILED, EVENT_SOURCE_LOST, EVENT_MOVED, EVENT_DELETED, EVENT_PLANTED };

/* The settings that the helper needs. */
typedef struct SeedOptions {
    int again_days;                        /* a file that came back is a seed again after so many days without use. 0: never */
    bool guard;                            /* hold the sources open, so that no program can change or delete them (Windows) */
} SeedOptions;

typedef struct SeedsDb SeedsDb;
/* create false: NULL when there is no catalogue. A damaged catalogue is replaced by its backup copy; *restored (can be NULL) says so. */
SeedsDb *seedsdb_open(const wchar_t *state_dir, bool create, bool *restored);
void     seedsdb_close(SeedsDb *d);
bool     seedsdb_exists(const wchar_t *state_dir);
/* A number that changes when another process changed the catalogue. */
int      seedsdb_version(SeedsDb *d);
bool     seedsdb_backup(SeedsDb *d);

bool  seedsdb_all(SeedsDb *d, Seed **out, int *n);
Seed *seedsdb_get(SeedsDb *d, int64_t id);
Seed *seedsdb_at(SeedsDb *d, const wchar_t *path, bool any_state);     /* the seed (or the newest record) at a path */
void  seeds_free(Seed *s, int n);
uint8_t *seedsdb_blocks(SeedsDb *d, int64_t id, uint32_t *count);       /* the hashes of the blocks, 32 bytes each. free() */
/* Adds a record with its sources and block hashes, in one transaction. s->id.seed gets the number. */
bool  seedsdb_add(SeedsDb *d, Seed *s, const uint8_t *blocks, uint32_t count);
bool  seedsdb_set_state(SeedsDb *d, int64_t id, SeedState st);
bool  seedsdb_came_back(SeedsDb *d, int64_t id);                         /* true for the first of two calls for one return */
bool  seedsdb_set_lost(SeedsDb *d, int64_t id, uint64_t since);         /* SEED_ON only. 0: the seed is found again */
bool  seedsdb_set_file(SeedsDb *d, int64_t id, const wchar_t *path, const PlatFileInfo *file);   /* file can be NULL */
bool  seedsdb_set_src(SeedsDb *d, const SeedSrc *s);
bool  seedsdb_drop_src(SeedsDb *d, int64_t src);
bool  seedsdb_asked(SeedsDb *d, int64_t id, const char *program);
bool  seedsdb_forget(SeedsDb *d, int64_t id);
int   seedsdb_count(SeedsDb *d, bool on_disk_only);                      /* the records in the state SEED_ON or SEED_SHRINKING */

bool  seedsdb_roots(SeedsDb *d, wchar_t ***out, int *n);                 /* free each one and the list */
bool  seedsdb_root(SeedsDb *d, const wchar_t *root, bool on);

int64_t  seedsdb_group(SeedsDb *d);
bool     seedsdb_job_add(SeedsDb *d, SeedJob *j);                         /* j->id gets the number */
/* The first job that waits. large: only the jobs that read files completely (SHRINK, AGAIN, CHECK), else only the others. */
SeedJob *seedsdb_job_next(SeedsDb *d, bool large);
bool     seedsdb_jobs_restart(SeedsDb *d);                                /* the jobs of a helper that did not end well wait again */
bool     seedsdb_job_set(SeedsDb *d, const SeedJob *j);                   /* state, fault, error, done, total, gained, seed */
bool     seedsdb_job_cancel(SeedsDb *d, int64_t group);                   /* 0: all */
/* Stops these jobs. One that waits ends now, also without a helper. One that works ends when the helper sees it. */
bool     seedsdb_jobs_stop(SeedsDb *d, const int64_t *id, int n);
bool     seedsdb_job_cancelled(SeedsDb *d, int64_t id);
bool     seedsdb_jobs(SeedsDb *d, SeedJob **out, int *n);                 /* without the sources */
void     seedsdb_jobs_clear(SeedsDb *d);                                  /* removes the ones that ended more than a day ago */
void     seedjobs_free(SeedJob *j, int n);

void seedsdb_log(SeedsDb *d, int what, int64_t seed, const wchar_t *path, const char *text, uint64_t bytes);
bool seedsdb_events(SeedsDb *d, int max, SeedEvent **out, int *n);        /* the newest first */
void seedevents_free(SeedEvent *e, int n);

SeedOptions seedsdb_options(SeedsDb *d);
bool        seedsdb_set_options(SeedsDb *d, const SeedOptions *o);

void seedsrc_clear(SeedSrc *s, int n);                                     /* frees the strings, not s */
bool seedsrc_copy(SeedSrc *to, const SeedSrc *from);
bool seeds_same_path(const wchar_t *a, const wchar_t *b);

/* <state folder>/seeds, with a name below it when name is not NULL. */
bool seeds_dir(wchar_t *out, int cap, const wchar_t *state_dir, const wchar_t *name);
void seeds_wake(const wchar_t *state_dir);                                 /* tells the helper that a job is there */

#endif
