/* covergen_ui.h: the generated covers (covergen.h) as pictures of Bare, for the player and the library. They stay in memory only. */
#ifndef CONQUEROR_COVERGEN_UI_H
#define CONQUEROR_COVERGEN_UI_H

#include "bare.h"

/* The cover for these names, about px pixels wide. 0: this frame made some already, and it comes with the next one. */
BareImage covergen_image(const char *artist, const char *album, const char *title, int px);
/* The pixels (side * side RGBA) of one cover, for free(). NULL without memory. */
unsigned char *covergen_pixels(const char *artist, const char *album, const char *title, int side);

#endif
