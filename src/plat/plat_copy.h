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

/* Notes of the files that the engine makes now, for a copy whose process ends in the middle. Windows makes a new file without bytes
 * before plat_copy_file can mark it, so an empty file, or one with only zeros, can stay with the name of a complete one.
 * open: one file in dir. NULL is good for the other calls. close: a run came to its end, so the notes go.
 * plat_copy_note: this lane makes `to` now. to NULL: it is ready.
 * plat_copy_notes_clean: reads the notes of processes that ended. It removes a target only when that is new, has no byte
 * except zeros, and is different from its source. So no data can go. Returns how many. */
#define PLAT_COPY_LANES 16
typedef struct PlatCopyNotes PlatCopyNotes;
PlatCopyNotes *plat_copy_notes_open(const PlatChar *dir);
void plat_copy_note(PlatCopyNotes *n, int lane, const PlatChar *from, const PlatChar *to);
void plat_copy_notes_close(PlatCopyNotes *n);
int  plat_copy_notes_clean(const PlatChar *dir);

#endif
