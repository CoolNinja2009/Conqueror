/* clip.c: files on the clipboard. See clip.h; the system's clipboard is in plat/plat_clip.h. */
#include <stdlib.h>
#include "clip.h"
#include "util.h"

#include "plat/plat_clip.h"

PlatClipData *clip_shell_data(const wchar_t *const *paths, int n) { return plat_clip_shell_data(paths, n); }

bool clip_data_effect(PlatClipData *obj, const wchar_t *format, uint32_t effect) {
    return plat_clip_data_effect(obj, format, effect);
}

void clip_flush(void) { plat_clip_flush(); }

void *clip_hdrop_make(const wchar_t *const *paths, int count) { return plat_clip_hdrop_make(paths, count); }

int clip_hdrop_read(void *hglobal, wchar_t ***out) { return plat_clip_hdrop_read(hglobal, out); }

void clip_free_list(wchar_t **list, int count) {
    for (int i = 0; list && i < count; i++) free(list[i]);
    free(list);
}

bool clip_put_files(const wchar_t *const *paths, int count, bool cut, void *owner) {
    return plat_clip_put_files(paths, count, cut, owner);
}

bool clip_has_files(void) { return plat_clip_has_files(); }
bool clip_has_text(void) { return plat_clip_has_text(); }

wchar_t *clip_text_copy(void *owner) { return plat_clip_text(owner); }

bool clip_has_image(void) { return plat_clip_has_image(); }

void *clip_encode_png(void *bitmap, uint32_t *count) { return plat_clip_encode_png(bitmap, count); }

void *clip_png_copy(void *owner, uint32_t *count) { return plat_clip_png(owner, count); }

uint32_t clip_seq(void) { return plat_clip_seq(); }

int clip_get_files(wchar_t ***out, bool *cut, void *owner) {
    if (cut) *cut = false;
    uint32_t effect = PLAT_CLIP_EFFECT_NONE;
    int n = plat_clip_get_files(out, cut ? &effect : NULL, owner);
    /* a move only when the source offered nothing else: Explorer's Cut is DROPEFFECT_MOVE alone */
    if (n && cut) *cut = (effect & PLAT_CLIP_EFFECT_MOVE) && !(effect & PLAT_CLIP_EFFECT_COPY);
    return n;
}

void clip_moved(uint32_t seq, void *owner) { plat_clip_moved(seq, owner); }
