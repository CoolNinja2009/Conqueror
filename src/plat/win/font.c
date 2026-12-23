/* font.c: the files of installed fonts (plat_font.h). */
#include "../plat_font.h"
#include "../plat_file.h"
#include "../plat_proc.h"

#include <stdio.h>

bool plat_font_file(const PlatChar *name, PlatChar *out, int cap) {
    PlatChar dir[PLAT_PATH_MAX];
    if (cap <= 0 || plat_os_dir(dir, PLAT_PATH_MAX) <= 0) return false;
    int n = _snwprintf(out, (size_t)cap, L"%ls\\Fonts\\%ls", dir, name);
    if (n < 0 || n >= cap) { out[0] = 0; return false; }
    return plat_attrs(out) != PLAT_ATTR_INVALID;
}

bool plat_font_for_char(uint32_t c, bool bold, PlatChar *out, int cap) {
    (void)c; (void)bold; (void)out; (void)cap;
    return false;
}

const void *plat_font_icons(int *size) {
    if (size) *size = 0;
    return NULL;
}
