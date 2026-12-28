/* openwith.h: "Always open with": the app that Conqueror opens each media extension with (docs/notes/media-wording.md).
 *
 * The choice is one setting for each extension ("open.always.mp4"), only in Conqueror: the default apps of the system stay
 * as they are. Without a choice, the file opens as before. */
#ifndef CONQUEROR_OPENWITH_H
#define CONQUEROR_OPENWITH_H

#include <stdbool.h>
#include <wchar.h>

typedef struct OpenChoice {
    char id[1024];          /* plat_openers.h */
    char name[128];         /* "VLC media player" */
} OpenChoice;

/* False only for a ".ts" file that is not an MPEG transport stream (TypeScript). It reads such a file. */
bool openwith_ts_ok(const wchar_t *path);
/* A video, a song or a picture, by its extension. ext (can be NULL) gets the extension in lower case, without the dot. */
bool openwith_media(const wchar_t *path, char *ext, int cap);

bool openwith_get(const wchar_t *path, OpenChoice *out);              /* false: no choice for this extension */
bool openwith_set(const wchar_t *path, const char *id, const char *name);   /* false: not a media file, or too long */
void openwith_clear(const wchar_t *path);

#endif
