/* cardfacts.h: what the file cards show in the picture area, and the read and write speed of a drive (Nexus and themes
 * with cards). One low-priority worker reads the files. No Bare, no Win32. The calls are for the UI thread. */
#ifndef CONQUEROR_CARDFACTS_H
#define CONQUEROR_CARDFACTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#define CARD_NAMES 5
#define CARD_BARS 28
#define DRIVE_POINTS 40

typedef enum CardKind { CARD_NOTHING, CARD_SOUND, CARD_ARCHIVE } CardKind;
typedef struct CardFacts {
    bool has;                          /* false: the file gave nothing */
    int count;                         /* CARD_ARCHIVE: all entries */
    int files;                         /* ... and the ones that are not folders */
    uint64_t bytes;                    /* ... and their size when extracted, if sized */
    bool sized, more;                  /* more: the walk stopped before the end of the archive */
    char name[CARD_NAMES][64];         /* CARD_ARCHIVE: the first entries at the top level */
    int names;
    uint8_t bar[CARD_BARS];            /* CARD_SOUND: the loudness, 0 to 100 */
} CardFacts;

CardKind card_kind(const char *ext);   /* the extension without the dot */
void cardfacts_set_wake(void (*wake)(void));
/* NULL while the worker reads (or the queue is full). path must be a local file that is on this PC. */
const CardFacts *cardfacts(const wchar_t *path, uint64_t mtime, uint64_t size, CardKind kind);
/* The bytes per second of the last DRIVE_POINTS seconds, oldest first. False: no data. Asks for the next second. */
bool drive_speed(const wchar_t *root, float read[DRIVE_POINTS], float write[DRIVE_POINTS]);
void cardfacts_stop(void);

/* The entries of a ZIP (its central directory) or an uncompressed TAR. False when it is neither or it is damaged. */
bool card_read_archive(const wchar_t *path, CardFacts *out);

#endif
