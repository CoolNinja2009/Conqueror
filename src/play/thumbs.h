/* thumbs.h: pictures from inside a video, for the player's timeline and for scrubbing BareSplorer's tiles. A hidden
 * mpv (libmpv, mpvlib_load first) opens the file (no sound, no subtitles, frames scaled down) and a thread of its own
 * seeks it to where the mouse hovers and grabs a frame (screenshot-raw). Frames are kept for a grid of places (200
 * across the film), so moving back over them is instant. bare_wake when one arrives. */
#ifndef PLAY_THUMBS_H
#define PLAY_THUMBS_H

#include "bare.h"

void thumbs_open(const char *path);   /* UTF-8; "" or NULL: none */
BareImage thumbs_at(double frac);     /* the nearest picture there is (0: none yet); asks for the one at frac (0..1) */
double thumbs_length(void);           /* seconds, once the file has opened; 0 before */
void thumbs_close(void);

#endif
