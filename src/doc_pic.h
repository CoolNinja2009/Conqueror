/* doc_pic.h: the picture mode of ConquerorDoc: "ConquerorDoc picture <file> <new file>" writes a JPEG, PNG or other picture for a file that
 * Bare cannot read. It runs in its own process, because the files are not trusted. pics.c has the list of the formats. */
#ifndef CONQUEROR_DOC_PIC_H
#define CONQUEROR_DOC_PIC_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#include "plat/plat.h"
#include "plat/plat_file.h"

#define PIC_EDGE 2560              /* the longest side of a picture that is made or made smaller */
#define PIC_LOAD (512u << 20)      /* the most bytes that one step reads into memory */

/* A file with a window, so small reads do not each go to the system. A read after the end gives zeros. */
typedef struct PicSrc {
    PlatFile *f;
    const wchar_t *path;
    uint64_t size, at;
    uint32_t got;
    uint8_t win[1 << 16];
} PicSrc;

int pic_u8(PicSrc *s, uint64_t off);
uint32_t pic_u16(PicSrc *s, uint64_t off, bool big);
uint32_t pic_u32(PicSrc *s, uint64_t off, bool big);
bool pic_read(PicSrc *s, uint64_t off, void *dst, size_t n);
/* n bytes in new memory with a NUL after them. NULL: outside the file, or too large. */
uint8_t *pic_load(PicSrc *s, uint64_t off, uint64_t n);

typedef struct PicOut { PlatFile *f; bool ok; } PicOut;
bool pic_put_rgba(PicOut *o, const uint8_t *rgba, int w, int h);
bool pic_put_turned(PicOut *o, const uint8_t *rgba, int w, int h, int turn);   /* turn: the EXIF orientation (0: none) */
/* A picture file in memory. turn: the EXIF orientation for a JPEG that has none (0: none). */
bool pic_put_file(PicOut *o, const uint8_t *data, size_t n, int turn);
/* Pixels of a PNG or JPEG in memory (free with free). */
uint8_t *pic_decode(const uint8_t *data, size_t n, int *w, int *h);
uint8_t *pic_base64(const char *text, size_t len, size_t *n);

bool pic_model(PicSrc *s, const char *ext, PicOut *o);            /* doc_pic3d.c */
bool pic_model_3mf(char *xml, size_t len, PicOut *o);
bool pic_layers(PicSrc *s, const char *ext, PicOut *o);           /* doc_piclayers.c: PSD, XCF, Aseprite */

/* doc_picraw.c: saved pictures of old cameras that are not JPEG files. */
typedef struct PicStrip { uint64_t off; int w, h; } PicStrip;
bool pic_x3f(PicSrc *s, PicOut *o);
bool pic_kodak(PicSrc *s, const PicStrip *p, bool big, int turn, PicOut *o);
bool pic_rgb(PicSrc *s, const PicStrip *p, int turn, PicOut *o);
int pic_crw_turn(PicSrc *s);                                       /* the EXIF orientation. 0: not known */

/* The exit code of the process: 0 when dest has a picture. */
int doc_pic(const wchar_t *path, const wchar_t *dest);

#endif
