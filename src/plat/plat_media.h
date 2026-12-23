/* plat_media.h: media properties that the system reads from a file (see plat_base.h). */
#ifndef CONQUEROR_PLAT_MEDIA_H
#define CONQUEROR_PLAT_MEDIA_H

#include "plat_base.h"

/* The length of a video or a sound file in ms, as the system's property handlers give it (Windows: the property
 * System.Media.Duration, which Explorer's Length column shows). fast_only: use only what the system has without
 * a read of the file (for online-only files). -1 when there is none. The calling thread must have begun the
 * system's object model (plat_thread_os_begin). */
int64_t plat_media_duration_ms(const PlatChar *path, bool fast_only);

/* The loudness of a sound file at n equal steps, 0 to 100, for a small picture of its wave (Windows: the source reader of
 * Media Foundation, a short read at each step). False when the system cannot decode it. Not for the UI thread. */
bool plat_media_loudness(const PlatChar *path, uint8_t *out, int n);

/* The rating, the picture size and the date of a photo or a video, for the file list. The type of the file does not have to
 * hold all of them: 0 when there is none. */
typedef struct PlatPhoto {
    int rating;                 /* 0 to 99, as the system keeps it (0: none) */
    int w, h;                   /* pixels, after the orientation */
    uint64_t taken;             /* file time (UTC): when the photo was taken, or when the video was made */
} PlatPhoto;
/* picture: the image codecs can give a size that the property handler does not give (a RAW file). fast_only: as above. False
 * when the file could not be read. The calling thread must have begun the system's object model. */
bool plat_photo_read(const PlatChar *path, bool picture, bool fast_only, PlatPhoto *out);

#endif
