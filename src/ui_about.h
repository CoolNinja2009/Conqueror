/* ui_about.h: Settings > About, and the updates (update.h) in the app. */
#ifndef CONQUEROR_UI_ABOUT_H
#define CONQUEROR_UI_ABOUT_H

#include <stdbool.h>

void ui_about_page(void);           /* the content of the page */
void ui_update_init(void);          /* after db_open */
void ui_update_frame(void);         /* each frame: the daily check, and the message when a version is ready */
void ui_media_frame(void);          /* each frame: the download of ffmpeg and libmpv (mediatools.h) */
void ui_update_check(void);         /* the user asks now (:update) */
/* After the window closed: a version that is ready installs. True when its setup program started: no process may wait for the next
 * start then, because it would hold the program file. */
bool ui_update_at_quit(void);

#endif
