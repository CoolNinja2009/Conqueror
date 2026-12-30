/* covergen.h: a cover drawn from the names of a song, for songs that have no picture anywhere.
 *
 * Pure: the same names always give the same picture. The artist decides the colours, and the letters of the album (or of the title) are the
 * shapes: each letter is one bar, ring or dot, and its place in the alphabet is its size. So the songs of an album share one cover and the
 * albums of an artist belong together. The picture is never saved and never shown as a real cover: whoever shows it large says that it is
 * generated. */
#ifndef CONQUEROR_COVERGEN_H
#define CONQUEROR_COVERGEN_H

#include <stdint.h>

/* One line of text as a coverage mask (bare_text_pixels), for free(). weight: 0 normal, 1 bold. */
typedef unsigned char *(*CoverText)(const char *text, int weight, float size, int *w, int *h, int *x, int *y, float *advance);

/* Draws side * side pixels of RGBA. album can be "". text NULL, or a small side: no words. */
void covergen_draw(uint8_t *rgba, int side, const char *artist, const char *album, const char *title, CoverText text);

#endif
