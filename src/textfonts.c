/* textfonts.c: see textfonts.h. */
#include "textfonts.h"

#include <stdint.h>
#include <string.h>
#include <wchar.h>

#include "bare.h"
#include "plat/plat.h"
#include "plat/plat_font.h"
#include "plat/plat_text.h"

#define AT_MOST 16      /* Bare takes no more */

/* In this order. Windows has the file. Linux has the font that fontconfig gives for the character. */
static const struct { const wchar_t *file, *or; uint32_t c; } fonts[] = {
    { L"segoeui.ttf", NULL, 0x0628 },               /* Arabic, Hebrew, Greek, Cyrillic, Armenian and Georgian */
    { L"CascadiaMono.ttf", NULL, 0x276F },          /* blocks and arrows of terminal programs, one cell wide */
    { L"seguisym.ttf", NULL, 0x273B },              /* other symbols, letters of mathematics and most emoji */
    { L"msyh.ttc", L"simsun.ttc", 0x4E2D },         /* Chinese and Japanese */
    { L"malgun.ttf", NULL, 0xD55C },                /* Korean */
    { L"LeelawUI.ttf", L"leelawad.ttf", 0x0E01 },   /* Thai, Lao and Khmer */
    { L"Nirmala.ttc", L"Nirmala.ttf", 0x0928 },     /* the scripts of India, and Sinhala */
#ifndef __linux__
    { L"seguiemj.ttf", NULL, 0x1FAE0 },             /* new emoji, without colour */
    { L"ebrima.ttf", NULL, 0x1200 },                /* Ethiopic, N'Ko, Tifinagh and Vai */
    { L"mmrtext.ttf", NULL, 0x1000 },               /* Burmese */
    { L"himalaya.ttf", NULL, 0x0F40 },              /* Tibetan */
    { L"gadugi.ttf", NULL, 0x13A0 },                /* Cherokee and Canadian Aboriginal */
    { L"monbaiti.ttf", NULL, 0x1820 },              /* Mongolian */
    { L"msyi.ttf", NULL, 0xA000 },                  /* Yi */
    { L"mvboli.ttf", NULL, 0x0780 },                /* Thaana */
    { L"simsunb.ttf", NULL, 0x20001 },              /* rare Chinese characters */
#else                                               /* a font of Linux has one script. The font of the emoji has only pictures, which Bare can't draw */
    { NULL, NULL, 0x05D0 }, { NULL, NULL, 0x0995 }, { NULL, NULL, 0x0BA4 }, { NULL, NULL, 0x0C24 }, { NULL, NULL, 0x0C95 },
    { NULL, NULL, 0x0D24 }, { NULL, NULL, 0x0A97 }, { NULL, NULL, 0x0A15 }, { NULL, NULL, 0x10D0 },
#endif
};

void textfonts_add(void) {
    static wchar_t have[AT_MOST][PLAT_PATH_MAX];
    int n = 0;
    for (size_t i = 0; i < sizeof fonts / sizeof *fonts && n < AT_MOST; i++) {
        wchar_t *path = have[n];
        if (!plat_font_for_char(fonts[i].c, false, path, PLAT_PATH_MAX) && !(fonts[i].file && plat_font_file(fonts[i].file, path, PLAT_PATH_MAX)) &&
            !(fonts[i].or && plat_font_file(fonts[i].or, path, PLAT_PATH_MAX))) continue;
        bool twice = false;
        for (int k = 0; k < n; k++) twice = twice || !wcscmp(have[k], path);
        if (twice) continue;
        char u8[PLAT_PATH_MAX * 3];
        if (plat_utf16_to_utf8(path, -1, u8, sizeof u8) <= 0) continue;
        BareFont f = bare_font_later(u8);
        if (!f) continue;
        bare_font_add_fallback(f);
        n++;
    }
}
