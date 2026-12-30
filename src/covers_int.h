/* covers_int.h: what covers.c shares with ytcover.c: the files of the covers cache. */
#ifndef CONQUEROR_COVERS_INT_H
#define CONQUEROR_COVERS_INT_H

#include "covers.h"

#define COVERS_PATH 2048
#define COVERS_SIDE 1200        /* a converted picture is at most this size */
#define COVERS_PICTURE_MAX (8u << 20)
#define COVERS_PICTURE_MIN 1024

/* A file of the cache folder: "<prefix><hash><suffix>". */
bool covers_file(wchar_t *out, int cap, const wchar_t *prefix, uint64_t hash, const wchar_t *suffix);
bool covers_exists(const wchar_t *path);
/* A small text file into buf (NUL-terminated); false when it is not there. */
bool covers_read_small(const wchar_t *path, char *buf, size_t cap);
/* A reader never sees half a file. */
bool covers_write_file(const wchar_t *path, const void *data, size_t n);

#endif
