/* plat_journal.h: the change journal of a drive (see plat_base.h). The name index of all drives uses it.
 *
 * Windows keeps a journal of all changes on an NTFS drive, also of the changes while Conqueror does not run. A normal
 * user can read it (FSCTL_READ_UNPRIVILEGED_USN_JOURNAL). It then gives the ids of the item and of its folder and what
 * happened, but no name. So a reader lists the folder again. Drives without a journal (FAT32, exFAT, network drives,
 * most USB sticks) and other systems give NULL. */
#ifndef CONQUEROR_PLAT_JOURNAL_H
#define CONQUEROR_PLAT_JOURNAL_H

#include "plat_file.h"

typedef struct PlatJournal PlatJournal;

typedef struct PlatJournalInfo {
    uint64_t journal;                 /* a new number when the journal was made again: old positions are of no use then */
    uint64_t root;                    /* the id of the folder that was opened */
    uint32_t volume;                  /* the serial number of the volume */
    int64_t  first, next;             /* the oldest position, and the position of the next change */
    uint64_t size;                    /* bytes that the journal keeps, about */
} PlatJournalInfo;

/* The journal of the fixed drive that holds folder `root`. It keeps the drive open, so close it soon: an open drive
 * cannot be formatted. */
PlatJournal *plat_journal_open(const PlatChar *root, PlatJournalInfo *info);
void         plat_journal_close(PlatJournal *j);

typedef struct PlatJournalChange {
    uint64_t id, folder;              /* the item, and the folder that holds it */
    bool is_dir;
    bool names;                       /* the item came, went or got a different name */
    bool access;                      /* other permissions */
    bool attrs;                       /* other attributes or times, or it is or was a link */
} PlatJournalChange;

typedef enum PlatJournalResult {
    PLAT_JOURNAL_OK,
    PLAT_JOURNAL_LOST,                /* the changes after *at are not in the journal any more, or it is a new journal */
    PLAT_JOURNAL_FAILED,
} PlatJournalResult;
/* Gives each change from position *at to now, and moves *at. fn returns false to stop (then *at does not move). */
PlatJournalResult plat_journal_read(PlatJournal *j, uint64_t journal, int64_t *at,
                                    bool (*fn)(void *ctx, const PlatJournalChange *c), void *ctx);

/* The folder with this id, open for plat_dir_read_ids. It works after a rename of the folder or of one above it. */
PlatFile *plat_journal_folder(PlatJournal *j, uint64_t id);

#endif
