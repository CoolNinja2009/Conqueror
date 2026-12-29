/* plat_clip.h: the clipboard (see plat_base.h): files with Cut or Copy, text, pictures, data objects in clipboard
 * formats, and virtual files (files without a path, as an e-mail's attachments).
 *
 * owner, where a function takes one, is the window the clipboard is opened for (an HWND on Windows), or NULL.
 * Lists of paths come from malloc: free each path and the list with free(). */
#ifndef CONQUEROR_PLAT_CLIP_H
#define CONQUEROR_PLAT_CLIP_H

#include "plat_base.h"
#include "plat_file.h"
#include "plat_sync.h"

/* Data in clipboard formats, as a drag and drop or the clipboard gives it (Windows: an IDataObject, as a COM
 * reference that the holder releases with plat_clip_data_release). */
typedef struct PlatClipData PlatClipData;

/* What a paste or a drop does with files (the Windows DROPEFFECT_ values). */
#define PLAT_CLIP_EFFECT_NONE 0u
#define PLAT_CLIP_EFFECT_COPY 1u
#define PLAT_CLIP_EFFECT_MOVE 2u
#define PLAT_CLIP_EFFECT_LINK 4u

/* The names of the formats that tell the source of files what was done (for plat_clip_data_effect). */
#define PLAT_CLIP_PREFERRED_EFFECT         PL("Preferred DropEffect")
#define PLAT_CLIP_PERFORMED_EFFECT         PL("Performed DropEffect")
#define PLAT_CLIP_LOGICAL_PERFORMED_EFFECT PL("Logical Performed DropEffect")
#define PLAT_CLIP_PASTE_SUCCEEDED          PL("Paste Succeeded")

/* ---- data objects ---------------------------------------------------------------------------------------------- */

/* The system's data object for these files (all formats the shell gives, CF_HDROP included). NULL on failure. */
PlatClipData *plat_clip_shell_data(const PlatChar *const *paths, int count);
/* Puts an effect value (a 32-bit number) into the data under the format with this name. */
bool plat_clip_data_effect(PlatClipData *data, const PlatChar *format, uint32_t effect);
void plat_clip_data_release(PlatClipData *data);
/* The data on the clipboard now, NULL on failure. */
PlatClipData *plat_clip_get(void);

/* Gives a data object to another thread. plat_clip_handoff_take on that thread gets it (one time); else free the
 * hand-off with plat_clip_handoff_free. */
typedef struct PlatClipHandoff PlatClipHandoff;
PlatClipHandoff *plat_clip_handoff(PlatClipData *data);
/* Frees the hand-off in all cases. Returns the result; *out is NULL on failure. */
PlatResult       plat_clip_handoff_take(PlatClipHandoff *h, PlatClipData **out);
void             plat_clip_handoff_free(PlatClipHandoff *h);

/* ---- the clipboard --------------------------------------------------------------------------------------------- */

/* Puts files on the clipboard, with the effect that cut gives (move or copy). */
bool plat_clip_put_files(const PlatChar *const *paths, int count, bool cut, void *owner);
/* The files on the clipboard, 0 when there are none. effect (may be NULL) gets the source's preferred effect when
 * the source gives one; else it does not change. */
int  plat_clip_get_files(PlatChar ***out, uint32_t *effect, void *owner);
/* Keeps the data that Conqueror put on the clipboard after Conqueror ends. */
void plat_clip_flush(void);
bool plat_clip_has_files(void);
bool plat_clip_has_text(void);
bool plat_clip_has_image(void);
/* The text on the clipboard, from malloc (free with free()). NULL when there is none or it is empty. */
PlatChar *plat_clip_text(void *owner);
/* The picture on the clipboard as a PNG file in memory, from malloc. NULL when there is none. */
void *plat_clip_png(void *owner, uint32_t *count);
/* Encodes a system picture (Windows: an HBITMAP) as a PNG file in memory, from malloc. The picture stays the
 * caller's. */
void *plat_clip_encode_png(void *bitmap, uint32_t *count);
/* A number that changes each time a program puts something on the clipboard. */
uint32_t plat_clip_seq(void);
/* After a paste moved the cut files: tells the source, and empties the clipboard, while seq is still current. */
void plat_clip_moved(uint32_t seq, void *owner);

/* The system's block for a list of files (Windows: CF_HDROP in an HGLOBAL): made from paths, and read back. */
void *plat_clip_hdrop_make(const PlatChar *const *paths, int count);
int   plat_clip_hdrop_read(void *block, PlatChar ***out);

/* ---- virtual files --------------------------------------------------------------------------------------------- */

typedef struct PlatClipVirtual {
    PlatChar name[PLAT_PATH_MAX];   /* as the source gave it: the NUL can be missing */
    bool has_attrs, has_size;
    uint32_t attrs;                 /* PLAT_ATTR_* when has_attrs */
    uint64_t size;                  /* when has_size */
    uint64_t written;               /* the time of the last change (file time), or 0 when the source gives none */
} PlatClipVirtual;

/* Whether the clipboard, or the data, has virtual files. */
bool plat_clip_has_virtual_files(void);
bool plat_clip_data_has_virtual_files(PlatClipData *data);
/* The list of virtual files in the data (at least one), from malloc (free with free()). Returns 0, or the error:
 * PLAT_ERR_INVALID_DATA when the list is empty or damaged, PLAT_ERR_NOT_ENOUGH_MEMORY, or the source's error. */
uint32_t plat_clip_virtual_list(PlatClipData *data, PlatClipVirtual **out, int *count);
/* Writes the bytes of virtual file i to out. known_size: the source gave the size `expected`, and more bytes than
 * that is an error. Stops with PLAT_ERR_CANCELLED when *cancel becomes nonzero. *total gets the bytes written.
 * Returns 0 or the error (PLAT_ERR_INVALID_DATA when the bytes do not agree with the size). */
uint32_t plat_clip_virtual_save(PlatClipData *data, int i, PlatFile *out, bool known_size, uint64_t expected,
                                PlatAtomic *cancel, uint64_t *total);

#endif
