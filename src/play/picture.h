/* picture.h: the picture of mpv as an image of Bare, for systems where mpv cannot draw in a window of the player
 * (plat_playwin_video_id gives 0). */
#ifndef PLAY_PICTURE_H
#define PLAY_PICTURE_H

#include <stdbool.h>

#include "bare.h"
#include "mpvlib.h"

bool      picture_start(mpv_handle *mpv);     /* after mpv_initialize and before the first file */
void      picture_stop(void);                 /* before mpv ends */
/* The newest picture for a window of w x h pixels, 0 when there is none. UI thread, one time in each frame. */
BareImage picture_image(int w, int h);

#endif
