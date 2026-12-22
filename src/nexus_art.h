/* nexus_art.h: the open folder of the Nexus style, drawn at the exact pixel size. Pure: no Bare, no Win32. */
#ifndef CONQUEROR_NEXUS_ART_H
#define CONQUEROR_NEXUS_ART_H

#include <stdint.h>

/* Draws a folder in one colour: the back with its tab, two sheets of paper and the wide front, with a glow around
 * them. rgba gets w * h pixels with straight alpha. The folder keeps its shape and is in the middle of the picture. */
void nexus_folder_pixels(uint8_t *rgba, int w, int h, const uint8_t rgb[3]);

/* The kind of a folder from the words of its name ("Design", "my_code", "Audio SFX"): 0 to NEXUS_KINDS - 2, or
 * NEXUS_KINDS - 1 when no word tells it. A word counts only at its start, so "Smart" is not "art". */
#define NEXUS_KINDS 11
int nexus_folder_kind(const char *name);
/* A colour of the palette for a name with no kind: the same name always gives the same colour. */
#define NEXUS_COLOURS 7
int nexus_name_colour(const char *name);
extern const uint8_t nexus_colours[NEXUS_COLOURS][3];

/* The centre of the front and the size for the emblem, as a part of the picture (0 to 1 of w, of h and of h). */
void nexus_emblem_place(int w, int h, float *x, float *y, float *size);
/* The space between the left edge of the picture and the folder, as a part of w. */
float nexus_folder_inset(int w, int h);

/* A graph of one or two lines (b can be NULL) with n points each, from left to right. The top is the largest value, or
 * least when all values are lower. A light fill is below each line. Straight alpha. */
void nexus_graph_pixels(uint8_t *rgba, int w, int h, const float *a, const float *b, int n, float least,
                        const uint8_t ink_a[3], const uint8_t ink_b[3]);
/* A panel with round corners whose top and bottom edges rise to the right, by slope pixels. */
void nexus_panel_pixels(uint8_t *rgba, int w, int h, float slope, float radius, float line, const uint8_t fill[4], const uint8_t edge[4]);

#endif
