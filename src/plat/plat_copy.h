/* plat_copy.h: the calls of the fast copy engine (src/fastcopy.c, docs/plans/m29-fast-copy.md; see plat_base.h).
 *
 * Paths: the form that path_for_api (util.h) gives. A root is what plat_volume_root gives: "C:\". The functions can run on
 * more than one thread at the same time. Only Windows has them now: ask plat_copy_available first. */
#ifndef CONQUEROR_PLAT_COPY_H
#define CONQUEROR_PLAT_COPY_H

#include "plat_base.h"

bool plat_copy_available(void);                    /* false: this system has no fast copy */
int  plat_copy_seeks(const PlatChar *root);        /* 1: a hard disk, 0: an SSD, -1: the disk does not tell */
bool plat_copy_target_ok(const PlatChar *root);    /* the volume is NTFS or ReFS */

/* Called during a file, on the thread of the copy, with the bytes since the last call. false stops the copy. */
typedef bool (*PlatCopyStep)(void *user, uint64_t bytes);
/* Copies one file with its dates, attributes and named streams, and never replaces one. Returns 0 or an error:
 * PLAT_ERR_FILE_EXISTS, PLAT_ERR_CANCELLED or that of the system. After an error, there is no partial file. */
uint32_t plat_copy_file(const PlatChar *from, const PlatChar *to, PlatCopyStep step, void *user);
/* Makes one new folder. attrs: those of the source, of which the hidden, system and read-only marks go along, as with the
 * shell engine. Returns 0 or an error: PLAT_ERR_ALREADY_EXISTS when the name is taken. */
uint32_t plat_copy_folder(const PlatChar *to, uint32_t attrs);
/* Tells the other programs (Explorer) that a new item is there. */
void plat_copy_tell(const PlatChar *made, bool folder);

#endif
