/* seedpack.h: the seed packet (.cqseeds), a small text file with the names, the sizes, the hashes and the links of files. A different PC
 * makes them again from the links. A packet has no paths of the PC that wrote it, and only sources with a public address. */
#ifndef CONQUEROR_SEEDPACK_H
#define CONQUEROR_SEEDPACK_H

#include "seeds.h"

#define SEEDPACK_EXT L".cqseeds"

typedef struct SeedPackItem {
    wchar_t *name;                 /* a safe relative path with the separators of this system */
    PlatSeedId id;                 /* seed is 0 */
    uint8_t *blocks;
    uint32_t count;
    SeedSrc *src;                  /* links only */
    int nsrc;
} SeedPackItem;
typedef struct SeedPack { SeedPackItem *item; int n; uint64_t bytes; } SeedPack;

/* Writes the seeds that have a link. Their names are relative to dir (the leaf alone when a seed is not below dir). *skipped gets the
 * number of seeds without a link. False and the last error: nothing was written. */
bool seedpack_write(SeedsDb *d, const wchar_t *file, const Seed *seeds, int n, const wchar_t *dir, int *written, int *skipped);
/* Reads and checks a packet. False: it is not a packet, or a name or an address in it is not safe. */
bool seedpack_read(const wchar_t *file, SeedPack *out);
void seedpack_free(SeedPack *p);

#endif
