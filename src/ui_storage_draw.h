/* ui_storage_draw.h: the shapes of the storage graph in a picture: a small one from the CPU, a large one on a canvas
 * (GPU), or as Bare boxes when the shaders fail. */
#ifndef CONQUEROR_UI_STORAGE_DRAW_H
#define CONQUEROR_UI_STORAGE_DRAW_H

#include "app.h"

typedef struct SgInst { float a[4], b[4], c[4], d[4]; } SgInst;    /* one shape: see shaders/storage.glsl */
typedef struct SgCanvas {
    BareImage ca, cb;                   /* the canvases */
    BareImage small;                    /* the picture from the CPU */
    int cw, ch, sw, sh;
    uint64_t drawn;
    SgInst *inst;
    int n, cap;
    float w, h, plot;                   /* logical pixels */
} SgCanvas;

/* All places are logical pixels in the canvas, y down. plot: the y of the bottom of the plot, for the fade of an area. */
void sg_begin(SgCanvas *c, float w, float h, float plot);
/* The area between a top edge and a bottom edge. low, high: the alpha at the bottom and at the top of the plot. */
void sg_area(SgCanvas *c, float x0, float y0, float x1, float y1, float b0, float b1, BareColor col, float low, float high);
/* dash: the period of the dashes, 0 for a solid line. before: the length of the path before this part. */
void sg_line(SgCanvas *c, float x0, float y0, float x1, float y1, float width, BareColor col, float alpha, float before, float dash);
void sg_dot(SgCanvas *c, float x, float y, float r, BareColor col, float alpha);
void sg_ring(SgCanvas *c, float x, float y, float r, float stroke, BareColor col, float alpha);
void sg_box(SgCanvas *c, float x, float y, float w, float h, float radius, float stroke, BareColor col, float alpha);   /* x, y: the corner */
/* Draws what changed, and shows the canvas at x, y of the window. */
void sg_end(SgCanvas *c, BareId id, float x, float y, float opacity);
void sg_free(SgCanvas *c);

#endif
