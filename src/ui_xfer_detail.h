/* ui_xfer_detail.h: the detailed view of a transfer, in the panel at the bottom right. One card has it open at a time.
 * The copies and moves of ui_transfer.c have the id 0, and the instant copies of ui_instant.c have the id of their job. */
#ifndef CONQUEROR_UI_XFER_DETAIL_H
#define CONQUEROR_UI_XFER_DETAIL_H

#include "app.h"
#include "ops.h"
#include "ui_storage_draw.h"
#include "xferstat.h"

/* What the view shows of one transfer. */
typedef struct XferView {
    XferStat stat;
    OpsProgress p;
    FastFigures f;
    bool known;                       /* f has figures */
    bool ended;
    bool at_once;                     /* an instant copy: all items are ready at the start */
    int count;                        /* the selected items */
    double before;                    /* the seconds before stat: the copy started in an earlier window */
    FastFile shown[FASTCOPY_LANES];   /* the files on the screen. Small files change too fast to read, so not each one shows */
    double shown_at, rows_at;
    int rows, most;                   /* rows: for the files. It gets smaller only after some seconds, so that the panel does not jump */
    float top;                        /* the top of the graph, in bytes in a second */
    SgCanvas cv;
} XferView;
/* On a zeroed view. since: the seconds from the start until now. fraction, bytes: what was done before that start. */
void ui_xfer_view_begin(XferView *v, double since, double fraction, uint64_t bytes);
/* After a change of f. age: the seconds since these figures were true. */
void ui_xfer_view_feed(XferView *v, double fraction, double age);

/* The copies and moves of ui_transfer.c. */
XferView *ui_xfer_detail_view(void);
void ui_xfer_detail_begin(int count);              /* a job starts */
void ui_xfer_detail_feed(OpsJob *job);             /* each frame of the job, and one time after its end */
/* The job ended. When the view is open, it stays with the result until the user closes it. */
void ui_xfer_detail_end(const char *title);
const char *ui_xfer_detail_result(void);           /* the title of the result that is on the screen, or NULL */
void ui_xfer_detail_close(void);                   /* closes the result */

/* An instant copy starts: an open view goes to it, when it does not show a copy that still runs. */
void ui_xfer_detail_follow(uint64_t id);
/* It ended. title: the result, NULL for none. An open view then keeps the content of v. */
void ui_xfer_detail_gone(uint64_t id, XferView *v, const char *title);

bool ui_xfer_detail_open(uint64_t id);
void ui_xfer_detail_toggle(uint64_t id);
float ui_xfer_detail_width(bool open);
/* The title, the line below it and the bar of a card. A click on it opens the details or closes them. inner: the width of the content. */
void ui_xfer_detail_head(uint64_t id, const char *title, const char *sub, bool warn, double part, float inner);
/* The large figures, the graph and the files. room: the height of the window that this card can use. */
void ui_xfer_detail_body(XferView *v, float width, float room, bool cancelling);
/* "43% Â· About 4 min left", for a card without the details. */
void ui_xfer_detail_line(const XferView *v, double part);

#endif
