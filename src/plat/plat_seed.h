/* plat_seed.h: seeds, files that keep their name and size but have no bytes on the disk (see plat_base.h). When a program
 * opens one, the host gives the bytes again. The design is docs/plans/m27-seeds.md. src/seedserve.c is the host.
 *
 * - Windows (win/seed.c): placeholders of the Cloud Files API on NTFS. A program gets its first byte when all bytes are there.
 * - Linux (linux/seed.c): symbolic links into one FUSE file system. A program gets a block when this block is there.
 * - A system without a backend: plat_seed_can says PLAT_SEED_NO_SYSTEM.
 *
 * Rules for each backend: without the host a program gets an error and never zeros. A crash leaves a seed or a complete file.
 * This layer never decides that bytes can go: plat_seeds_shrink does it, and only under the lock that covered the hash. */
#ifndef CONQUEROR_PLAT_SEED_H
#define CONQUEROR_PLAT_SEED_H

#include "plat_base.h"

#define PLAT_ERR_SEEDS_OTHER 378u          /* plat_seeds_attach: another program with another data folder has this folder (Windows) */
#include "plat_file.h"

#define PLAT_SEED_BLOCK (4u << 20)            /* each block has its own hash */
#define PLAT_SEED_MOST (1ull << 44)           /* 16 TB: the number of blocks fits in 32 bits, also in a hostile packet or link */

/* What a seed carries itself, so that a program without the catalogue knows what it is. */
typedef struct PlatSeedId {
    uint64_t seed;                            /* the number in the catalogue */
    uint64_t size, written;
    uint32_t mode;                            /* the permissions (Linux), 0 on Windows */
    uint8_t  sha[32];                         /* SHA-256 of all bytes */
} PlatSeedId;

typedef enum PlatSeedNo {                     /* why a file cannot become a seed */
    PLAT_SEED_YES, PLAT_SEED_NO_SYSTEM, PLAT_SEED_NO_FILE, PLAT_SEED_NO_DISK, PLAT_SEED_NO_PLACE, PLAT_SEED_NO_CLOUD,
    PLAT_SEED_NO_LINKS, PLAT_SEED_NO_ATTRS, PLAT_SEED_IS_SEED,
} PlatSeedNo;

/* A request for the bytes of a seed. The host calls next, reads that block, compares its hash and calls put, until next gives -1.
 * It can put another block than the one that next named, for a source that it must read from the start. */
typedef struct PlatSeedAsk {
    void *to;
    int64_t (*next)(void *to);                /* the block that is needed first. -1: all are there, or the request ended */
    bool    (*put)(void *to, uint32_t block, const void *bytes, uint32_t n);   /* false: stop */
    PlatChar program[96];                     /* the name of the program that opened the seed, "" when it is not known */
} PlatSeedAsk;

typedef struct PlatSeedHost {
    void *user;
    /* The calls come from many threads. */
    PlatErr (*give)(void *user, const PlatSeedId *id, const PlatSeedAsk *ask);
    /* All bytes are there, or a program closed the file: call plat_seeds_finish, on another thread. path can be "".
     * Linux: with a path that is an ordinary file, a program changed the seed and the file is at its place already */
    void (*finish)(void *user, const PlatSeedId *id, const PlatChar *path);
    void (*moved)(void *user, const PlatSeedId *id, const PlatChar *to);
    void (*removed)(void *user, const PlatSeedId *id);      /* a program deleted the seed */
    bool (*in_use)(void *user, const PlatChar *dir);        /* dir cannot be a root: something else works in it or below it */
    bool (*where)(void *user, const PlatSeedId *id, PlatChar *out, int cap);   /* the path in the catalogue */
} PlatSeedHost;

typedef struct PlatSeeds PlatSeeds;

/* Whether the file at path can be a seed: the volume, the folder and the file itself. It reads no bytes. A folder that
 * is in a seed root is not a cloud folder: PLAT_SEED_NO_CLOUD is only for the roots of other programs. */
PlatSeedNo plat_seed_can(const PlatChar *path);
/* The same for the place only, for a file that is not there yet. */
PlatSeedNo plat_seed_can_be_in(const PlatChar *dir);
/* The bytes of a source are on its disk, and not only in the memory of the system: a power failure must not take the only complete copy.
 * False: the system could not do it, and the file is so new that this matters. */
bool plat_seed_source_sync(const PlatChar *path);
/* The file is on a disk in memory: it goes at a restart. */
bool plat_seed_in_memory(const PlatChar *path);
/* The identity of a seed, without the host and without its bytes. False: it is not a seed. */
bool plat_seed_read(const PlatChar *path, PlatSeedId *out);
/* The address from which a browser got the file, and the page with the link ("" when it is not known), in UTF-8. False when the
 * file does not say it. */
bool plat_seed_origin(const PlatChar *path, char *url, char *page, int cap);

/* Marks a file whose bytes come from the internet (Windows: Zone.Identifier). A seed gets the mark without its bytes. */
void plat_seed_mark_web(const PlatChar *path);
/* The permissions of a file for PlatSeedId.mode. */
uint32_t plat_seed_mode(const PlatChar *path);

PlatSeeds *plat_seeds_open(const PlatChar *state_dir, const PlatSeedHost *host);
void       plat_seeds_close(PlatSeeds *p);
/* The folder that must be attached before a file in dir can be a seed ("" when the system needs none). */
bool       plat_seeds_root_for(PlatSeeds *p, const PlatChar *dir, PlatChar *out, int cap);
PlatErr    plat_seeds_attach(PlatSeeds *p, const PlatChar *root);
/* Ends the work for a folder. Seeds in it are then closed for all programs until the next attach. */
void       plat_seeds_detach(PlatSeeds *p, const PlatChar *root);
/* Makes the folder an ordinary folder. False when a seed is in it, or when a part of it could not be read: nothing changed then. */
bool       plat_seeds_release(PlatSeeds *p, const PlatChar *root);

/* The file for the hash and the removal: no other program has it open, and an open of another program ends the lock. */
typedef struct PlatSeedLock PlatSeedLock;
PlatSeedLock *plat_seed_lock(const PlatChar *path);         /* NULL and the last error */
bool          plat_seed_lock_read(PlatSeedLock *l, uint64_t off, void *buf, uint32_t n);
bool          plat_seed_lock_info(PlatSeedLock *l, PlatFileInfo *out);
void          plat_seed_unlock(PlatSeedLock *l);
/* Removes the bytes of the locked file. PLAT_ERR_SHARING_VIOLATION: another program opened it. On each failure the file is complete. */
PlatErr plat_seeds_shrink(PlatSeeds *p, PlatSeedLock *l, const PlatSeedId *id);
/* Makes a new seed at path. No file is there. */
PlatErr plat_seeds_make(PlatSeeds *p, const PlatChar *path, const PlatSeedId *id);
/* The seed id is at path, and it belongs to the data folder of p: a portable Conqueror has its own numbers. */
bool plat_seeds_is(PlatSeeds *p, const PlatChar *path, const PlatSeedId *id);
/* After a stop of the process in plat_seeds_shrink: makes a seed or a complete file from what is there. */
void plat_seeds_tidy(PlatSeeds *p, const PlatChar *path, const PlatSeedId *id);
/* Gets all bytes (through host->give) and makes the seed an ordinary file. */
PlatErr plat_seeds_fill(PlatSeeds *p, const PlatChar *path, const PlatSeedId *id);
/* After host->finish. PLAT_ERR_SUCCESS: an ordinary file is at path now. PLAT_ERR_NOT_READY: it has not all its bytes.
 * PLAT_ERR_BUSY: it has them, but a program uses it. PLAT_ERR_NOT_FOUND: no file is at path. */
PlatErr plat_seeds_finish(PlatSeeds *p, const PlatChar *path, const PlatSeedId *id);

#endif
