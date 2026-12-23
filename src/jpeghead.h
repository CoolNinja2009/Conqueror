/* jpeghead.h: the star rating, the size and the date of a photo from the first bytes of a JPEG file, for the file list
 * (photo.c). It is about 20 times faster than the property handler of Windows, and it gives the same values: when the
 * header has something that needs more rules (a rating or a date only in XMP), it gives no answer, and the caller asks
 * the system. No Bare, no Win32, no file access. */
#ifndef CONQUEROR_JPEGHEAD_H
#define CONQUEROR_JPEGHEAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct JpegHead {
    int rating;                              /* 0 to 99, as System.Rating; 0: none */
    int w, h;                                /* pixels, after the orientation */
    int year, month, day, hour, minute, second;   /* the local time of the camera; year 0: none */
} JpegHead;

typedef enum JpegAnswer {
    JPEG_KNOWN,                              /* out has all the values */
    JPEG_MORE,                               /* the header goes on after these bytes */
    JPEG_ASK                                 /* not a clear case, or not a JPEG: ask the system */
} JpegAnswer;

JpegAnswer jpeg_head(const uint8_t *bytes, size_t count, JpegHead *out);

#endif
