/* ui_xfer_detail.h: the detailed view of a copy or a move, in the panel at the bottom right (src/ui_transfer.c). */
#ifndef CONQUEROR_UI_XFER_DETAIL_H
#define CONQUEROR_UI_XFER_DETAIL_H

#include "app.h"
#include "ops.h"

void ui_xfer_detail_begin(int count);              /* a job starts */
void ui_xfer_detail_feed(OpsJob *job);             /* each frame of the job, and one time after its end */
/* The job ended. When the view is open, it stays with the result until the user closes it. */
void ui_xfer_detail_end(const char *title);
const char *ui_xfer_detail_result(void);           /* the title of the result that is on the screen, or NULL */
void ui_xfer_detail_close(void);                   /* closes the result */

bool ui_xfer_detail_open(void);
void ui_xfer_detail_toggle(void);
float ui_xfer_detail_width(void);
double ui_xfer_detail_fraction(void);
/* "About 4 min left", or "" when it is not known. */
void ui_xfer_detail_left(char *out, int cap);
/* The large figures, the graph and the files. width: that of the content. */
void ui_xfer_detail_body(float width, bool cancelling);

#endif
