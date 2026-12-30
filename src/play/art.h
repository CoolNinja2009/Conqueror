/* art.h: the picture of an item of the playlist: the cover of a song, a still of a video. */
#ifndef PLAY_ART_H
#define PLAY_ART_H

#include "bare.h"
#include "plist.h"

typedef enum ArtKind {
    ART_LOADING,
    ART_FILE,        /* in the file of the song, or a still of a video */
    ART_BESIDE,      /* a picture next to the song */
    ART_ONLINE,
    ART_YOUTUBE,     /* the cover of its album track on YouTube */
    ART_VIDEO,       /* the picture of the video that the song comes from */
    ART_OWN,         /* the user chose it */
    ART_GENERATED,   /* no picture anywhere: drawn from the names */
    ART_NONE,        /* a video without a still */
} ArtKind;

/* The picture for a square of px pixels (0 while it loads, or none). A still of a video keeps its shape. */
BareImage art_of(const PlistItem *it, int px, ArtKind *kind);
/* The box of a picture with a sign in it when there is none. */
ArtKind art_box(const PlistItem *it, float w, float h, float radius);
/* The words below a cover that is not from a music database, or "". */
const char *art_label(ArtKind kind);
void art_frame(void);                         /* each frame */
void art_find_all(void);                      /* covers for all songs of the queue that have none */
bool art_finding(int *done, int *total);
void art_stop_finding(void);
/* The menu of a song. */
void art_choose(const PlistItem *it, const char *picture);
void art_wrong(const PlistItem *it);          /* the found cover is not the right one: never again for this file */
void art_remove_own(const PlistItem *it);

#endif
