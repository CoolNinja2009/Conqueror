/* clip.h: files on the Windows clipboard, the way Explorer puts them there and takes them off: a Unicode
 * CF_HDROP list plus "Preferred DropEffect" saying copy or move. The list belongs to the system once it's there,
 * so it can still be pasted after BareSplorer closes. Cut only marks; nothing moves until a paste. */
#ifndef SPLORER_CLIP_H
#define SPLORER_CLIP_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

/* owner is the window the clipboard is opened for (an HWND), or NULL. */
bool clip_put_files(const wchar_t *const *paths, int count, bool cut, void *owner);

/* The files on the clipboard: a list to free with clip_free_list, and whether they were cut. 0 when there are
 * none (text, a picture, nothing). */
int clip_get_files(wchar_t ***out, bool *cut, void *owner);
void clip_free_list(wchar_t **list, int count);
bool clip_has_files(void);

/* Changes each time anything is put on the clipboard, by any program. */
uint32_t clip_seq(void);

/* After a paste moved the cut files: empty the clipboard, as Explorer does, so the same list can't be pasted
 * (and moved) twice; only while it's still the list that was pasted (seq). */
void clip_moved(uint32_t seq, void *owner);

/* The CF_HDROP block itself, for tests: made from paths (an HGLOBAL), and read back. */
void *clip_hdrop_make(const wchar_t *const *paths, int count);
int clip_hdrop_read(void *hglobal, wchar_t ***out);

#endif
