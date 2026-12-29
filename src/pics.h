/* pics.h: which files have a picture, and who makes it. One table for the list, the preview pane, the Details pane and Quick look.
 *
 * Pure functions: no Bare, no system calls. posters.c makes the pictures of PIC_RAW, PIC_MADE and PIC_DOC, ui_pics.c shows them. */
#ifndef CONQUEROR_PICS_H
#define CONQUEROR_PICS_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

typedef enum PicClass {
    PIC_NONE,
    PIC_PLAIN,      /* Bare or the system reads the file itself (JPEG, PNG, HEIC, ...) */
    PIC_RAW,        /* a camera RAW file: the photo that the camera put into it */
    PIC_MADE,       /* ConquerorDoc or ffmpeg makes the picture (PSD, SVG, 3D models, covers of books, ...) */
    PIC_DOC,        /* a document: page one or its cover, for the list only. The panes have doc_preview.c */
} PicClass;

PicClass pics_class(const char *ext);              /* the extension without the dot */
PicClass pics_class_of(const wchar_t *path);
/* The extension in lower case, UTF-8. "" when the name has none, or a long one. */
void pics_ext(const wchar_t *path, char *out, int cap);
bool pics_by_ffmpeg(const char *ext);              /* ffmpeg is the first choice for this picture */
bool pics_can_be_text(const char *ext);            /* without a picture, the file can still be text (SVG, OBJ, G-code, ...) */
bool pics_is_book(const char *ext);                /* a container that shows as its cover and not as an archive */
bool pics_wants_paper(const char *ext);            /* black lines on nothing: draw a light area behind it */

/* The size of a PSD, PSB, QOI, DDS or XCF picture from its first bytes (26 are enough). */
bool pics_header_size(const uint8_t *b, int n, int *w, int *h);

#endif
