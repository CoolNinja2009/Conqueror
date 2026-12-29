/* seedsrc.h: the sources of a seed: read one from its start, compare it with the hashes, look whether it is still there. A source is a
 * copy of the file, an item in an archive, or a link. All calls read the disk or the network: use them on a worker thread only. */
#ifndef CONQUEROR_SEEDSRC_H
#define CONQUEROR_SEEDSRC_H

#include "seeds.h"

/* Gets the bytes in order. False: the caller has all that it needs. */
typedef bool (*SeedTake)(void *user, const void *bytes, uint32_t n);

typedef struct SeedRead {
    const wchar_t *stage;                  /* a folder for an item of a 7z, RAR or other archive. The call makes and removes its files */
    PlatAtomic *cancel;                    /* can be NULL */
    SeedSrcState state;                    /* after the call: SRC_OK, or what is wrong with the source */
    PlatErr error;
} SeedRead;

/* Reads the source from the byte from on. size: the size of the file. True: take got all bytes, or it had enough. */
bool seedsrc_stream(SeedSrc *s, uint64_t size, uint64_t from, SeedTake take, void *user, SeedRead *r);

/* The hashes of a file, made in steps. */
typedef struct SeedHash SeedHash;
SeedHash *seedhash_new(uint64_t size);
bool      seedhash_add(SeedHash *h, const void *bytes, size_t n);
/* All bytes came: the hash of the file, and the hashes of the blocks (they belong to h). */
bool      seedhash_end(SeedHash *h, uint8_t sha[32], const uint8_t **blocks, uint32_t *count);
void      seedhash_free(SeedHash *h);

/* Compares the source with the hashes of the blocks. It stops at the first block that is different (SRC_BAD). done (can be NULL) gets
 * the number of bytes that are correct. */
bool seedsrc_compare(SeedSrc *s, uint64_t size, const uint8_t *blocks, uint32_t count, PlatAtomic64 *done, SeedRead *r);

/* Gives the blocks that ask wants, each one after its check. r->state says how the source was. True: ask has all its blocks. */
bool seedsrc_give(SeedSrc *s, uint64_t size, const uint8_t *blocks, uint32_t count, const PlatSeedAsk *ask, SeedRead *r);

/* Looks at the source without a read of its bytes, and updates state. A source with a new name is found by its identity, and place then has the new path.
 * True when something in s changed. A link stays as it is. */
/* A file at source can keep the bytes of a file at seed. False: it is in a temporary folder or in the memory, and the seed is not. */
bool seedsrc_lasts(const wchar_t *source, const wchar_t *seed);
bool seedsrc_there(const SeedSrc *s);                      /* one look at the size and the date, without a change. A link: true */
bool seedsrc_look(SeedSrc *s);
/* The size, date and identity of a new source. False: no ordinary file is there. */
bool seedsrc_identify(SeedSrc *s);

/* A link that this program accepts: https, or this computer. */
bool seedsrc_link_ok(const char *url);
/* A link that works later too, from what a browser saved: the address of a file, the page and the name of the file. Addresses with a
 * signature stop to work after a short time. For GitHub and Hugging Face this makes the permanent address. False: there is none. */
bool seedsrc_link_from(const char *url, const char *page, const char *leaf, char *out, int cap);

/* A path from the system without the prefix for long paths. */
const wchar_t *seeds_plain(const wchar_t *path);

/* ---- ZIP ---- */
typedef struct SeedZip SeedZip;
typedef struct SeedZipItem { const wchar_t *name; uint64_t size; uint32_t crc; bool good, encrypted; } SeedZipItem;   /* good: this code can read it */
SeedZip *seedzip_open(const wchar_t *path);
int      seedzip_count(const SeedZip *z);
bool     seedzip_item(SeedZip *z, int i, SeedZipItem *out);         /* name stays valid until the next call. False: a folder */
void     seedzip_close(SeedZip *z);

#endif
