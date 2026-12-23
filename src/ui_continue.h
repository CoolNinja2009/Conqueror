/* ui_continue.h: Continue watching on Home, the picture of a video, and a play that checks the file first
 * (docs/plans/m23-media-library.md). */
#ifndef CONQUEROR_UI_CONTINUE_H
#define CONQUEROR_UI_CONTINUE_H

#include "app.h"

/* The block on Home: one row of cards, w wide. It draws nothing without an unfinished video, while playback is private,
 * and when home.continue is off. */
void ui_continue_home(Tab *t, float w);
bool ui_continue_on(void);                 /* the switch of Settings > Layout */
void ui_continue_set_on(bool on);

/* Each frame: a file that was checked plays. At the end: the checks stop. */
void ui_continue_frame(void);
void ui_continue_quit(void);

/* Plays a video from its saved position, or a song. The file is checked on a thread first, so a drive that is not
 * connected cannot stop the window. A file that is gone gives a toast. */
void ui_play_checked(const wchar_t *path);

/* The picture of a video: the thumbnail of the system, else a poster (posters.h). 0 while it is read or when there is none.
 * width and height are pixels of the screen. Each frame, as bare_picture. An online-only file is not read. */
BareImage ui_video_picture(const wchar_t *path, uint64_t size, uint64_t mtime, uint32_t attrs, int width, int height);

/* "1 h 12 min left" */
void ui_time_left(char *out, int cap, int64_t ms);

#endif
