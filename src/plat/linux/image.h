/* image.h: pictures in memory with stb (straight-alpha RGBA, rows top to bottom). */
#ifndef CONQUEROR_LX_IMAGE_H
#define CONQUEROR_LX_IMAGE_H

#include "linux.h"

unsigned char *lx_image_decode(const void *data, size_t n, int *w, int *h);      /* free with free() */
unsigned char *lx_image_load(const char *path, int *w, int *h);
void          *lx_png_encode(const unsigned char *rgba, int w, int h, uint32_t *n);
void          *lx_to_png(const void *data, size_t n, uint32_t *count);
unsigned char *lx_image_scale(const unsigned char *rgba, int w, int h, int nw, int nh);
/* The turn in the EXIF data of a JPEG, 1 to 8. */
int            lx_jpeg_turn(const unsigned char *data, size_t n);
/* The picture of a type, size x size. kind is an LxKind. */
unsigned char *lx_type_icon(int kind, int size);

typedef enum LxKind {
    LX_FOLDER, LX_FILE, LX_TEXT, LX_CODE, LX_IMAGE, LX_AUDIO, LX_VIDEO, LX_ARCHIVE, LX_PDF, LX_DOCUMENT, LX_SHEET, LX_SLIDES, LX_PROGRAM, LX_PACKAGE,
    LX_DISC, LX_FONT, LX_WEB, LX_LINK, LX_DRIVE, LX_USB, LX_NETWORK, LX_KIND_COUNT
} LxKind;

#endif
