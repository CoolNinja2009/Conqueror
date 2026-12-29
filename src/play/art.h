/* art.h: the picture of an item of the playlist: the cover of a song, a still of a video. */
#ifndef PLAY_ART_H
#define PLAY_ART_H

#include "bare.h"
#include "plist.h"

/* The picture for a square of px pixels (0 while it loads). A still of a video keeps its shape. */
BareImage art_of(const PlistItem *it, int px);
/* The box of a picture with a sign in it when there is none. */
void art_box(const PlistItem *it, float w, float h, float radius);
/* A cover changed on the disk: look at all of them again. */
void art_forget(void);

#endif
