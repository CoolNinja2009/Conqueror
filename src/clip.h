/* clip.h: OLE clipboard and Shell file data objects. Cut marks the source until a paste actually moves it. */
#ifndef SPLORER_CLIP_H
#define SPLORER_CLIP_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

/* Data in clipboard formats (plat/plat_clip.h; an IDataObject on Windows). */
typedef struct PlatClipData PlatClipData;
PlatClipData *clip_shell_data(const wchar_t *const *paths, int count);
bool clip_data_effect(PlatClipData *obj, const wchar_t *format, uint32_t effect);
void clip_flush(void);  /* keep published data available when Conqueror exits */

/* owner is the window the clipboard is opened for (an HWND), or NULL. */
bool clip_put_files(const wchar_t *const *paths, int count, bool cut, void *owner);

/* The files on the clipboard: a list to free with clip_free_list, and whether they were cut. 0 when there are
 * none (text, a picture, nothing). */
int clip_get_files(wchar_t ***out, bool *cut, void *owner);
void clip_free_list(wchar_t **list, int count);
bool clip_has_files(void);
bool clip_has_text(void);
wchar_t *clip_text_copy(void *owner);                 /* Unicode snapshot, free with free() */
bool clip_has_image(void);
void *clip_png_copy(void *owner, uint32_t *count);     /* PNG snapshot, free with free() */
void *clip_encode_png(void *bitmap, uint32_t *count); /* encode a Win32 HBITMAP without taking ownership */

/* Changes each time anything is put on the clipboard, by any program. */
uint32_t clip_seq(void);

/* After a paste moved the cut files: empty the clipboard, as Explorer does, so the same list can't be pasted
 * (and moved) twice; only while it's still the list that was pasted (seq). */
void clip_moved(uint32_t seq, void *owner);

/* The CF_HDROP block itself, for tests: made from paths (an HGLOBAL), and read back. */
void *clip_hdrop_make(const wchar_t *const *paths, int count);
int clip_hdrop_read(void *hglobal, wchar_t ***out);

#endif
