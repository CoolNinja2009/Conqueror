/* art.c: see art.h. The order for a song: the cover that the user chose, the one in the file, one next to it, one from the internet
 * (covers.c). */
#include "art.h"

#include <stdlib.h>
#include <string.h>

#include "covers.h"
#include "kit.h"
#include "../plat/plat_text.h"

#define SLOTS 1024
#define PATH 2048

/* Songs whose file has no picture. Bare tries a failed picture again each 5 seconds; then the row would show the sign for a moment. */
static uint64_t no_art[SLOTS];

static uint64_t key_of(const PlistItem *it) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (const unsigned char *c = (const unsigned char *)it->path; *c; c++) h = (h ^ *c) * 0x100000001B3ull;
    h = (h ^ it->size) * 0x100000001B3ull;
    h = (h ^ it->written) * 0x100000001B3ull;
    return h ? h : 1;
}

void art_forget(void) { memset(no_art, 0, sizeof no_art); }

BareImage art_of(const PlistItem *it, int px) {
    if (!it->read || !it->size || strstr(it->path, "://")) return 0;
    BarePictureOptions inside = { .width = px, .height = it->kind == PLIST_SONG ? px : 0, .still = true, .poster = true };
    if (it->kind != PLIST_SONG) return bare_picture_(it->path, inside);
    wchar_t path[PATH], cover[PATH];
    char cover8[PATH * 3];
    bool have = plat_utf8_to_utf16(it->path, -1, path, PATH) > 0 && covers_cached(path, it->size, it->written, cover, PATH) &&
                plat_utf16_to_utf8(cover, -1, cover8, sizeof cover8) > 0;
    BarePictureOptions file = { .width = px, .height = px, .still = true };
    if (have && covers_is_own(cover)) return bare_picture_(cover8, file);
    uint64_t key = key_of(it);
    if (no_art[key % SLOTS] != key) {
        BareImage img = bare_picture_(it->path, inside);
        if (img) return img;
        if (!bare_picture_failed(it->path, inside)) return 0;
        no_art[key % SLOTS] = key;
    }
    return have ? bare_picture_(cover8, file) : 0;
}

void art_box(const PlistItem *it, float w, float h, float radius) {
    BareImage img = art_of(it, (int)((w > h ? w : h) * bare_pixel_scale() + 0.5f));
    bare_row(.width = w, .height = h, .radius = radius, .color = BARE_RGBA(255, 255, 255, 18), .image = img, .image_fit = BARE_FIT_COVER,
             .align = BARE_CENTER, .justify = BARE_CENTER, .passthrough = true, .clip = true) {
        if (!img) kit_icon(it->kind == PLIST_SONG ? IC_AUDIO : IC_VIDEO, h * 0.36f, FAINT);
    }
}
