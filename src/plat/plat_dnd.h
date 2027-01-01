/* plat_dnd.h: drag and drop of files with other programs (see plat_base.h).
 *
 * The main window gets a drop target: the system calls the caller's PlatDropTarget functions while something is
 * dragged over the window, and the system draws the drag image and its label (plat_dnd_describe). A drag that
 * leaves the window goes on in the system's own loop (plat_dnd_drag_out). The caller decides the effects; this
 * layer only carries them. All functions run on the window's thread. */
#ifndef CONQUEROR_PLAT_DND_H
#define CONQUEROR_PLAT_DND_H

#include "plat_base.h"

/* Drop effects, as a mask. On Windows they are the DROPEFFECT_ values. */
#define PLAT_DROP_NONE 0u
#define PLAT_DROP_COPY 1u
#define PLAT_DROP_MOVE 2u
#define PLAT_DROP_LINK 4u

/* Keys held during a drag (a mask). */
enum { PLAT_DRAG_CTRL = 1, PLAT_DRAG_SHIFT = 2, PLAT_DRAG_ALT = 4, PLAT_DRAG_RIGHT = 8 };   /* RIGHT: the right button drags */

/* What is dragged (an IDataObject on Windows). */
typedef struct PlatClipData PlatDragData;   /* the same object as plat_clip.h's PlatClipData */

/* The caller's side of the window's drop target. x, y: the pointer in the window, in pixels. allowed: the effects
 * that the source allows. */
typedef struct PlatDropTarget {
    /* Something came over the window. Returns the effect of a drop at the pointer now. */
    uint32_t (*enter)(PlatDragData *data, uint32_t keys, int x, int y, uint32_t allowed);
    /* It moved, or the keys changed. Returns the effect of a drop at the pointer now. */
    uint32_t (*over)(uint32_t keys, int x, int y, uint32_t allowed);
    /* It left the window, or the drag stopped. */
    void     (*leave)(void);
    /* A drop: drop_at gives the effect at the pointer (the drag image shows it), then drop takes the data and
     * returns the effect to tell the source. */
    uint32_t (*drop_at)(uint32_t keys, int x, int y, uint32_t allowed);
    uint32_t (*drop)(PlatDragData *data, uint32_t effect);
    /* A line for the drag log (printf format), or NULL. */
    void     (*log)(const char *fmt, ...);
} PlatDropTarget;

/* Finds the main window of the calling thread and makes it a drop target with t (in place of the one SDL put
 * there). False when there is no window yet or the system refused: call again later. t must stay valid. */
bool plat_dnd_register(const PlatDropTarget *t);

/* The files in the data (CF_HDROP on Windows): a malloc'd list of malloc'd paths in *out. 0 when there are none. */
int  plat_dnd_files(PlatDragData *data, PlatChar ***out);

/* Text in the data, when it has no files: a web link (*url true; the browser's link format) or plain text. A
 * malloc'd string, or NULL when there is neither. */
PlatChar *plat_dnd_text(PlatDragData *data, bool *url);

/* The image and label that the system shows under the pointer. message: "Move to %1", where %1 is insert. message
 * and insert can be NULL. */
typedef enum PlatDropImage {
    PLAT_DROP_IMAGE_INVALID = -1,   /* "no drop" sign */
    PLAT_DROP_IMAGE_NONE = 0,       /* no sign */
    PLAT_DROP_IMAGE_COPY = 1,
    PLAT_DROP_IMAGE_MOVE = 2,
    PLAT_DROP_IMAGE_LINK = 4,
} PlatDropImage;
void plat_dnd_describe(PlatDragData *data, PlatDropImage image, const PlatChar *message, const PlatChar *insert);

/* A drop with the right button: the menu of what to do, at the pointer (x, y: the window's pixels). labels: "Move
 * here", "Copy here", "Create shortcuts here", "Cancel". Only the effects in allowed show; preferred is the default
 * item. Returns the effect chosen, or PLAT_DROP_NONE. */
/* The right mouse button (the secondary one, when the buttons are swapped) is down now. */
bool plat_dnd_right_down(void);
uint32_t plat_dnd_choose(int x, int y, uint32_t allowed, uint32_t preferred, const PlatChar *const labels[4]);

/* After a move drop: tells the source that the items moved already, so it deletes nothing (an optimized move). */
void plat_dnd_report_moved(PlatDragData *data);

/* Data for a drag out that offers files but makes them only when the drop target asks: files(ctx) gives the paths
 * then. end(ctx) runs when the data is freed (also when this call fails). NULL on failure. Copy is the preferred
 * effect. */
typedef int  (*PlatDragFilesFn)(void *ctx, const PlatChar *const **paths);
typedef void (*PlatDragEndFn)(void *ctx);
PlatDragData *plat_dnd_lazy_files(PlatDragFilesFn files, PlatDragEndFn end, void *ctx);

/* Drags data in the system's loop from the main window until the user drops it or stops. Releases data (the
 * caller's reference). Returns the effect that the target reports. */
uint32_t plat_dnd_drag_out(PlatDragData *data, uint32_t allowed);

/* Tells the main window that the mouse button went up at the pointer (the system's drag loop took the release). */
void plat_dnd_end_button(void);
/* The pointer now, in the main window's pixels (screen pixels before the window is found). */
void plat_dnd_cursor(int *x, int *y);
/* True while the primary mouse button is down (the left one, or the right one when the buttons are swapped). */
bool plat_dnd_button_down(void);
/* True when the user takes the drag to a different window while the pointer is still in the main window: the Windows key or Alt+Tab is
 * down, a different window has the front, or a window of a different program is at the pointer. */
bool plat_dnd_elsewhere(void);

/* Tabs between windows. The data of a tab drag: the token under which the source saved the tab, and a drag image
 * with the tab's title (dark: the dark theme). NULL on failure. */
PlatDragData *plat_dnd_tab_data(const char *token, const PlatChar *title, bool dark);
/* The token of a tab drag, in out. False when the data is not a tab. */
bool plat_dnd_tab_token(PlatDragData *data, char *out, int cap);
/* Drags a tab in the system's loop, as plat_dnd_drag_out. Releases data. *cancelled: the user stopped the drag (Esc,
 * or the other button). Returns the effect that the target reports (PLAT_DROP_MOVE: a window took the tab). */
uint32_t plat_dnd_drag_tab(PlatDragData *data, bool *cancelled);

#endif
