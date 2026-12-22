/* cleanmap.h: the places that Ravager would clean, on the nodes of a Tree view snapshot. Pure core: no Bare, no Win32.
 *
 * The caller gives the list of a scan (clean.h) and a snapshot (treecache.h) of the same folder. A CleanMap keeps one
 * mark for each node and the bytes to clean below each node. It is valid only for that snapshot: build it again when
 * the snapshot or the list changes. */
#ifndef CONQUEROR_CLEANMAP_H
#define CONQUEROR_CLEANMAP_H

#include "clean.h"
#include "treecache.h"

enum { CMAP_NONE = 0, CMAP_SAFE = 1, CMAP_REVIEW = 2 };

typedef struct CleanMap {
    uint8_t  *kind;            /* CMAP_* of each node; NULL when the map is empty */
    uint64_t *bytes;           /* the bytes to clean in the node and below it */
    uint32_t  count;           /* the number of nodes */
    int       items;           /* the items that are in the snapshot */
    uint64_t  safe, review;    /* their bytes */
} CleanMap;

/* Replaces *out. Items that the view of the model hides, items outside the snapshot and items that the snapshot does not
 * have now are skipped. An item below a combined folder has no node, so only its parents get its bytes. */
bool cleanmap_build(CleanMap *out, const CleanModel *m, const TreeSnap *s);
void cleanmap_free(CleanMap *c);

/* The mark of the node or of the nearest marked parent, so a file in a cache folder gives the mark of the folder. */
int cleanmap_kind(const CleanMap *c, const TreeSnap *s, uint32_t idx);

#endif
