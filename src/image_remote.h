/* image_remote.h: an image of a disk on a remote location (feature 109 of docs/plans/m24-disk-suite.md). The image goes up in parts of
 * one size into the folder `<name>.cqremote`, each part is read back and compared, and `index.json` goes last. A copy that stopped goes
 * on where it was: a part that is there and right is not sent again. The files on this PC go away only when all of them are up and right,
 * and only when the user chose that. A download checks each part by its SHA-256 before the file gets its name.
 * No Bare. The calls block: use a worker thread. The remote side is a table of functions, so that the tests give a false one. */
#ifndef CONQUEROR_IMAGE_REMOTE_H
#define CONQUEROR_IMAGE_REMOTE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "plat/plat_sync.h"
#include "remote.h"

#define RI_SUFFIX ".cqremote"
enum { RI_FILES = 64, RI_PARTS = 100000 };
#define RI_PART (32u << 20)

/* The calls of remote.h on one opened location. ctx is the first argument. Each returns a REMOTE_* code. */
typedef struct RiFar {
    void *ctx;
    int (*stat)(void *ctx, const char *path, uint64_t *size, bool *folder, RemoteError *err);
    int (*mkdir)(void *ctx, const char *path, RemoteError *err);
    int (*write)(void *ctx, const char *path, uint64_t offset, uint8_t flags, const void *data, uint32_t n, uint64_t *size, RemoteError *err);
    int (*read)(void *ctx, const char *path, uint64_t offset, uint64_t len, RemoteSink sink, void *user, RemoteError *err);
    int (*remove)(void *ctx, const char *path, RemoteError *err);
} RiFar;
/* The table for a location that remote_open gave. loc must live as long as the table. */
RiFar ri_far(const uint32_t *loc);

typedef struct RiJob {
    PlatAtomic stop;              /* 1: stop after the chunk in work */
    PlatAtomic64 done, total;     /* bytes: sent and read back count one time each */
    uint32_t part;                /* 0: RI_PART */
    bool remove_local;            /* up: the files on this PC go away after a good end */
    bool removed;                 /* out: they did */
    char first[2400];             /* down: the first file of the image on this PC */
    char error[300];              /* out: a text for the user. "" after a good end and after a stop */
} RiJob;

/* files: full paths (UTF-8) of the files of one image. dir: a folder of the location ("/" or "/a/b"). The image goes to
 * <dir>/<name of the first file>.cqremote. */
bool ri_up(const RiFar *far, const char *const *files, int n, const char *dir, RiJob *job);
/* folder: the .cqremote folder of the location. to: a folder on this PC. */
bool ri_down(const RiFar *far, const char *folder, const char *to, RiJob *job);

#endif
