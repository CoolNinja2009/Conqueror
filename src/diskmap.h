/* diskmap.h: the layout of the disk map (docs/plans/m14-compare.md, section 4). Pure math: no files, no window. */
#ifndef CONQUEROR_DISKMAP_H
#define CONQUEROR_DISKMAP_H

#include <stdint.h>

typedef struct MapRect { float x, y, w, h; } MapRect;

/* A squarified treemap: rectangles for n sizes in the area, with areas in proportion to the sizes. sizes must be
 * sorted, the largest first. A size of 0 gets a rectangle of no size. The rectangles fill the area without
 * overlap. */
void diskmap_layout(const uint64_t *sizes, int n, MapRect area, MapRect *out);

#endif
