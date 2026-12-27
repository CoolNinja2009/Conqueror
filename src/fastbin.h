/* fastbin.h: the fast engine of a delete to the Recycle Bin. No UI.
 *
 * It moves an item into the bin with one rename, also a folder with many files (plat_bin_put). An item that it does not take stays
 * where it is: the caller gives it to the shell engine, which has the questions of Windows (a full bin, a file in use, a cloud file). */
#ifndef CONQUEROR_FASTBIN_H
#define CONQUEROR_FASTBIN_H

#include <stdbool.h>
#include <wchar.h>
#include "plat/plat.h"

typedef struct FastBinHost {
    void *user;
    PlatAtomic *cancel;                                            /* not 0: stop before the next item */
    void (*done)(void *user, int i, const wchar_t *now);           /* item i is in the bin, at now. On the calling thread */
} FastBinHost;

/* The items that this process put into a bin this way. For tests: without it, a refusal looks like a success of the shell. */
long fastbin_count(void);

void fastbin_run(const wchar_t *const *paths, int n, const FastBinHost *host);

#endif
