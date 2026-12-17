/* ui_vedit.h: the private interface between the two files of the video editor UI (docs/plans/m13-video-edit.md,
 * section 2.9). ui_vedit.c is the workspace, the timeline, the sheets and the commands. ui_vedit_preview.c is the
 * preview: one hidden mpv (libmpv, through mpvlib.h) and one thread, on the model of src/play/thumbs.c.
 *
 * The preview mpv runs with rebase-start-time=no and demuxer=lavf, so its time-pos is the source timestamp that
 * ffprobe prints. All times are microseconds. Call each vprev_ function on the UI thread. */
#ifndef CONQUEROR_UI_VEDIT_H
#define CONQUEROR_UI_VEDIT_H

#include "app.h"
#include "vedit.h"

/* True when libmpv-2.dll is there (mpvlib_load, tried one time) and the preview mpv works. */
bool      vprev_ready(void);
/* Opens a file (NULL: lets go of the file) and shows the frame at us (an exact seek). The thread starts at the
 * first call. */
void      vprev_open(const wchar_t *path, int64_t us);
/* Shows the frame at us of the open file. exact false: the nearest keyframe (fast, while the mouse scrubs). */
void      vprev_seek(int64_t us, bool exact);
void      vprev_play(bool on);
void      vprev_speed(double speed);                  /* 0.25 to 4 */
/* The filter text of vedit_video_filters (crop, rotate, color). width: the width of the frames (960 or 640). */
void      vprev_filters(const char *filters, int width);
/* The position of the open file after the last vprev_open or vprev_seek. False while that seek or load runs, or
 * when there is no file. eof: the file is at its end. */
bool      vprev_position(int64_t *us, bool *eof);
/* The last frame (made on the UI thread), or 0. */
BareImage vprev_frame(int *w, int *h);
/* True when the last vprev_open could not open the file. */
bool      vprev_failed(void);
/* Stops the thread and frees the mpv handle (at quit). */
void      vprev_quit(void);

#endif
