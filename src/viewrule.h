/* viewrule.h: which view fits the items of a folder, for "Views that match the content" (docs/plans/m24-profiles.md).
 *
 * It looks at names, sizes and attributes only. No UI, no disk. views.c uses the answer for a folder without a saved view. */
#ifndef CONQUEROR_VIEWRULE_H
#define CONQUEROR_VIEWRULE_H

#include <stdbool.h>
#include <stdint.h>

typedef enum ViewFit {
    FIT_NONE,           /* the start view of the look */
    FIT_PICTURES,       /* mostly pictures and videos: thumbnails */
    FIT_SONGS,          /* mostly songs: Content, with cover art */
} ViewFit;

typedef struct ViewCount { int pictures, songs, others; } ViewCount;

#define FIT_AT_LEAST 3          /* pictures (or songs) in the folder */
#define FIT_PERCENT 60          /* of the items that count */
#define FIT_SAMPLE 4096         /* a larger folder is read in steps: this many items are enough */

/* Counts one item. ext: the extension without the dot, "" when there is none. A hidden item and a file that goes with others
 * (subtitles, side files, playlists, logs) do not count. */
void viewrule_add(ViewCount *c, const char *name, const char *ext, uint64_t size, bool folder, bool hidden);
ViewFit viewrule_fit(const ViewCount *c);

/* The folder has enough items to decide, `ms` after it opened. complete: the list is at its end. */
bool viewrule_ready(bool complete, int items, uint32_t ms);
/* When to look again, in ms from now, while it is not ready. */
uint32_t viewrule_wait(int items, uint32_t ms);

#endif
