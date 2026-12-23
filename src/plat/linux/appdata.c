/* appdata.c: the data that is in the program (plat_shell_app_data): the icon pack and the pictures of the app. The numbers are
 * those of src/app.rc. 101 to 103 are the window icons as PNG. */
#include "linux.h"

#include "../plat_shell.h"

#define DATA(name, file) \
    __asm__(".pushsection .rodata\n.balign 16\n" #name ":\n.incbin \"" file "\"\n" #name "_end:\n.byte 0\n.popsection\n"); \
    extern const unsigned char name[], name##_end[]
#ifdef CONQUEROR_ICON_PACK
DATA(app_icon_pack, CONQUEROR_ICON_PACK);
#endif
#ifdef CONQUEROR_BRAND
DATA(app_brand, CONQUEROR_BRAND);
#endif
#ifdef CONQUEROR_BRAND_AMBER
DATA(app_brand_amber, CONQUEROR_BRAND_AMBER);
DATA(app_brand_teal, CONQUEROR_BRAND_TEAL);
#endif
#ifdef CONQUEROR_ICON_PNG
DATA(app_icon, CONQUEROR_ICON_PNG);
DATA(app_icon_amber, CONQUEROR_ICON_AMBER_PNG);
DATA(app_icon_teal, CONQUEROR_ICON_TEAL_PNG);
#endif

const void *plat_shell_app_data(int id, int *size) {
    const unsigned char *p = NULL, *e = NULL;
    switch (id) {
#ifdef CONQUEROR_BRAND
    case 2: p = app_brand; e = app_brand_end; break;
#endif
#ifdef CONQUEROR_ICON_PACK
    case 3: p = app_icon_pack; e = app_icon_pack_end; break;
#endif
#ifdef CONQUEROR_BRAND_AMBER
    case 4: p = app_brand_amber; e = app_brand_amber_end; break;
    case 5: p = app_brand_teal; e = app_brand_teal_end; break;
#endif
#ifdef CONQUEROR_ICON_PNG
    case 101: p = app_icon; e = app_icon_end; break;
    case 102: p = app_icon_amber; e = app_icon_amber_end; break;
    case 103: p = app_icon_teal; e = app_icon_teal_end; break;
#endif
    default: break;
    }
    if (size) *size = (int)(e - p);
    return p;
}
