/* photo.h: the star rating, the size of the picture and the date of the photo, for the columns of the file list, the
 * thumbnails, Sort, Group by and the search filter (docs/plans/m23-photo-columns.md). No Bare, no Win32.
 *
 * The values come from the file (plat_photo_read) on worker threads. The UI thread reads only the memory. The key is
 * the volume and the file ID, and a value is correct only while the size and the time of the file stay the same. A file
 * that changed keeps its old value on the screen until the new one is there. The table photo_cache keeps the values for
 * the next run. It loads at the first use of this module.
 *
 * There are two queues. The rows that the list draws come first (photo_show), and a row that is not drawn again goes
 * out. All other files of a folder (photo_bulk) come after them, for as long as their tab asks (photo_keep).
 * A file that is not on the disk is never opened: it has only the values that the system gives without a read. */
#ifndef CONQUEROR_PHOTO_H
#define CONQUEROR_PHOTO_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#define PHOTO_READERS 3
#define PHOTO_TIMEOUT_MS 10000
#define PHOTO_KEEP 60000          /* rows kept in photo_cache: the ones read last */

typedef struct PhotoInfo {
    int stars;                    /* 1 to 5; 0: no rating */
    int w, h;                     /* pixels, after the orientation; 0: not known */
    uint64_t taken;               /* file time (UTC); 0: not known */
} PhotoInfo;

typedef struct PhotoKey { uint64_t vol, id, size, mtime; } PhotoKey;

/* What the name of a file can have: PHOTO_NO for a type that has none of the values (never read). */
typedef enum PhotoKind { PHOTO_NO = 0, PHOTO_PICTURE, PHOTO_RAW, PHOTO_VIDEO, PHOTO_AUDIO } PhotoKind;
PhotoKind photo_kind(const wchar_t *name);
PhotoKind photo_kind_u8(const char *ext);      /* the extension without the dot, UTF-8 */

/* The key of a file with no file ID (a search result): the hash of its path. False when the path is too long. */
bool photo_key_path(const wchar_t *path, uint64_t size, uint64_t mtime, PhotoKey *k);

void photo_set_wake(void (*wake)(void));       /* called on a worker when there is something new to show */
void photo_frame(void);                        /* once a frame, before the list asks */
void photo_free(void);                         /* before db_close: stops the workers */
void photo_clear(void);                        /* Clear thumbnails: forgets all values, here and on the disk */

/* The values from memory: false when there are none yet. *wait (can be NULL): the file is not read yet, or it changed. */
bool photo_see(const PhotoKey *k, PhotoInfo *out, bool *wait);
/* True when the file is in the second queue, or a worker reads it. */
bool photo_queued(const PhotoKey *k);
/* The same for a row that is drawn in this frame: it is read soon. attrs: the attributes of the file. */
bool photo_show(const PhotoKey *k, const wchar_t *path, uint32_t attrs, PhotoInfo *out);
/* Puts a file in the second queue, for the owner (a tab). It does nothing when the file is there already. */
void photo_bulk(uint32_t owner, const PhotoKey *k, const wchar_t *path, uint32_t attrs);
/* Once a frame for each owner that uses all files of its folder. False: its queue is gone, so ask for the files again. */
bool photo_keep(uint32_t owner);
/* Reads the file and waits for it: for a search worker, never for the UI thread. False when there are no values. */
bool photo_wait(const wchar_t *path, uint64_t size, uint64_t mtime, uint32_t attrs, PhotoInfo *out);
/* query_stars of query.h: the stars of a search result, from photo_wait. -1 at once for a type that has no rating. */
struct QueryItem;
int photo_query_stars(const struct QueryItem *it);
/* Conqueror changes the metadata of a file: take the identity before the write (the system can put a new file with a new
 * ID in its place), and give it after the write. stars: the new rating, or -1 when only a new read can tell. Both open
 * the file for its ID, so call them on the thread that writes. */
PhotoKey photo_identity(const wchar_t *path);
void photo_changed(const wchar_t *path, PhotoKey before, int stars);

uint64_t photo_revision(void);                 /* changes with each new value */
int      photo_waiting(void);                  /* files in the two queues and in the workers */
int      photo_count(void);                    /* files with values (or known to have none) */
int      photo_reads(void);                    /* files read since the start (tests) */

/* The stars of a system rating (0 to 99), and the text of "4 stars". */
int  photo_stars(int rating);
void photo_stars_text(int stars, char *out, int cap);      /* "4 stars", "1 star", "" for 0 */
void photo_dims_text(const PhotoInfo *p, char *out, int cap);   /* "6000 x 4000" with the sign for times; "" when not known */

#endif
