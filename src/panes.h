/* panes.h: how the file area is divided into panes (docs/plans/m34-panes.md). No Bare, no Win32.
 *
 * The layout is a tree of splits. A leaf is a pane with a number from 0 to PANES_MAX - 1, which it keeps while it is open.
 * A layout of zeros is one pane with the number 0. The functions work on a layout that the caller owns, and need no memory. */
#ifndef CONQUEROR_PANES_H
#define CONQUEROR_PANES_H

#include <stdbool.h>

#define PANES_MAX 4
#define PANES_NODES (2 * PANES_MAX - 1)
#define PANES_TEXT 96               /* room for a layout as text */
#define PANES_MIN_W 200.0f          /* a split that makes a pane smaller than this is not offered */
#define PANES_MIN_H 140.0f

typedef enum PaneSide { PANE_LEFT = 0, PANE_RIGHT, PANE_TOP, PANE_BOTTOM, PANE_MIDDLE, PANE_NOWHERE } PaneSide;
typedef enum PaneKind { PANE_LEAF = 0, PANE_BESIDE, PANE_BELOW } PaneKind;

typedef struct PaneNode {
    PaneKind kind;
    int pane;                       /* PANE_LEAF: its number */
    int a, b;                       /* a split: the nodes of the first (left or upper) and the second part */
    float share;                    /* a split: the part of the first one, 0 to 1 */
} PaneNode;

typedef struct PaneLayout {
    PaneNode node[PANES_NODES];
    int root;
    unsigned used;                  /* a bit for each node in use. 0: a layout of zeros, where node 0 is the one pane */
} PaneLayout;

typedef struct PaneRect { float x, y, w, h; } PaneRect;

/* An edge between two parts: node is the split, r is the gap between them, whole is the area of both. */
typedef struct PaneEdge { int node; bool below; PaneRect r, whole; } PaneEdge;

/* Where a tab drops. outer: at the side of all panes together, and pane has no meaning. */
typedef struct PaneDrop { PaneSide side; int pane; bool outer; PaneRect r; } PaneDrop;

int  panes_list(const PaneLayout *l, int out[PANES_MAX]);   /* the numbers in reading order; returns the count */
int  panes_count(const PaneLayout *l);
bool panes_has(const PaneLayout *l, int pane);
int  panes_next(const PaneLayout *l, int pane, int step);   /* in reading order, around the end */

/* A new pane at a side of a pane (or of all panes: outer). Returns its number, or -1 when there are PANES_MAX panes. */
int  panes_split(PaneLayout *l, int pane, PaneSide side, bool outer);
/* The pane goes, and its neighbour takes the space. Returns the pane that now is nearest, or -1 for the last pane. */
int  panes_close(PaneLayout *l, int pane);
void panes_rename(PaneLayout *l, int from, int to);

/* gap: the space between two panes. The rectangles are by the number of the pane. */
void panes_rects(const PaneLayout *l, PaneRect area, float gap, PaneRect out[PANES_MAX]);
int  panes_edges(const PaneLayout *l, PaneRect area, float gap, PaneEdge out[PANES_MAX - 1]);
/* The share that a split can have in this area: each pane keeps its smallest size, when there is space for it. */
float panes_share(const PaneLayout *l, int node, PaneRect whole, float gap, float share);
void panes_set_share(PaneLayout *l, int node, float share);

/* The drop place under (x, y). side is PANE_NOWHERE outside the area. An edge that has no space for a pane gives the middle.
 * from: the pane of the tab. alone: it is the only tab there, so its pane closes, and a fourth pane stays possible. */
PaneDrop panes_drop(const PaneLayout *l, PaneRect area, float gap, float x, float y, int from, bool alone);

void panes_write(const PaneLayout *l, char *out, int cap);
bool panes_read(PaneLayout *l, const char *text);           /* false for a damaged text, and then *l is one pane */

#endif
