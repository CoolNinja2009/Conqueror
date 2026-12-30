/* plat_quick.h: the system part of Quick look, of the metadata editor and of the batch image convert (see
 * plat_base.h and docs/plans/m14-quick-look.md).
 *
 * Windows: the preview handlers (IPreviewHandler) in a child window of the main window, the sound player of Media
 * Foundation (IMFPMediaPlayer from mfplay.dll), the property store of a file (IPropertyStore) and the image codecs
 * (WIC). The preview handler, the sound player and the property store run on the window's thread, which has begun
 * the system's object model (plat_ui_thread_begin). The image functions run on any thread that has begun it
 * (plat_thread_os_begin). */
#ifndef CONQUEROR_PLAT_QUICK_H
#define CONQUEROR_PLAT_QUICK_H

#include "plat_base.h"

/* ---- preview handlers ------------------------------------------------------------------------------------------ */

/* True when the system has a preview handler for the type of the file (by its extension). */
bool plat_qprev_available(const PlatChar *path);
/* Loads the preview handler of the file into a child window of the main window, at x, y, w, h (physical pixels
 * from the top-left of the window's client area). The main window keeps the keyboard. Closes the last preview
 * first. False when there is no handler or it does not load. */
bool plat_qprev_open(const PlatChar *path, int x, int y, int w, int h);
/* Moves the preview, or hides it (shown false) while something covers that part of the window. */
void plat_qprev_place(int x, int y, int w, int h, bool shown);
/* True after Esc in the preview (the handler had the keyboard): the caller closes Quick look. Reading clears it. */
bool plat_qprev_escape(void);
/* Unloads the preview handler and removes the child window. */
void plat_qprev_close(void);

/* ---- the sound player ---------------------------------------------------------------------------------------- */

typedef struct PlatAudioState {
    bool loaded;           /* the file is open and its length is known */
    bool playing;
    bool failed;           /* the system cannot play the file */
    int64_t pos_ms, len_ms;
} PlatAudioState;

/* Opens a sound file (stops the last one) and starts to play it when play is true. False when the player of the
 * system is missing. */
bool plat_audio_open(const PlatChar *path, bool play);
void plat_audio_play(bool play);           /* play or pause; at the end, play starts again from the start */
void plat_audio_seek(int64_t ms);
PlatAudioState plat_audio_state(void);
void plat_audio_close(void);

/* ---- the property store of a file (EXIF, XMP and ID3 values) ---------------------------------------------------- */

typedef struct PlatProps PlatProps;

/* Opens the properties of a file. write: to change them (the file must not be read-only or locked). */
PlatProps *plat_props_open(const PlatChar *path, bool write);
/* The value of a property by its canonical name ("System.Title") as UTF-8 text: "" when it has none. Lists have
 * "; " between the words, numbers are decimal, dates are "YYYY-MM-DD HH:MM:SS" (local time). False when the
 * name is not known, or when the value can't be read or does not fit: out is then empty or has only the start. */
bool plat_props_get(PlatProps *p, const char *name, char *out, int cap);
/* True when the handler of the file can write the property. */
bool plat_props_writable(PlatProps *p, const char *name);
/* Sets a value as text in the forms of plat_props_get ("" clears it). The file changes at plat_props_commit. */
bool plat_props_set(PlatProps *p, const char *name, const char *value);
bool plat_props_commit(PlatProps *p);
void plat_props_close(PlatProps *p);

/* ---- the image codecs ---------------------------------------------------------------------------------------- */

typedef enum PlatImageFormat { PLAT_IMG_JPEG = 1, PLAT_IMG_PNG, PLAT_IMG_BMP, PLAT_IMG_TIFF, PLAT_IMG_GIF } PlatImageFormat;

/* The size of the first frame of a picture, after its EXIF orientation. */
bool plat_image_size(const PlatChar *path, int *w, int *h);
/* Writes the first frame of src to the new file dst in a format, at w x h, turned by its EXIF orientation.
 * quality: 1 to 100 for JPEG (0: 90). A JPEG from a JPEG keeps its metadata. On failure dst is removed. */
bool plat_image_write(const PlatChar *src, const PlatChar *dst, PlatImageFormat format, int w, int h, int quality);
/* The pixels of a picture of 64 MP or less, 4 bytes each (R, G, B, 255), for free(). NULL on failure. Its orientation does not count. */
unsigned char *plat_image_pixels(const PlatChar *path, int *w, int *h);
/* The square of side pixels at x, y becomes the new JPEG dst with out_side pixels. On failure dst is removed. */
bool plat_image_crop(const PlatChar *src, const PlatChar *dst, int x, int y, int side, int out_side, int quality);

#endif
