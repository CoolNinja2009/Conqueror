/* plat_font.h: the files of installed fonts (see plat_base.h). The app has Inter and JetBrains Mono in it. These calls
 * are for the icons, for the fonts that a theme names, and for the text that Inter cannot draw. */
#ifndef CONQUEROR_PLAT_FONT_H
#define CONQUEROR_PLAT_FONT_H

#include "plat_base.h"

/* The full path of an installed font, from its file name, for example "bahnschrift.ttf". False when it is not here. */
bool plat_font_file(const PlatChar *name, PlatChar *out, int cap);

/* The font that the system prefers for the character c. Windows: false, because the app knows the names of its fonts. */
bool plat_font_for_char(uint32_t c, bool bold, PlatChar *out, int cap);

/* The icon font that is in the program. NULL on Windows, which has Segoe Fluent Icons. */
const void *plat_font_icons(int *size);

#endif
