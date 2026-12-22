/* sdl.h: the parts of the platform layer that use the window of the program. Bare opens the window with SDL3, and this
 * folder uses the same SDL3. Tests without a window do not link it. */
#ifndef CONQUEROR_SDL_H
#define CONQUEROR_SDL_H

#include <SDL3/SDL.h>

#include "../posix/posix.h"
#include "../plat_clip.h"
#include "../plat_dnd.h"

/* Data of the clipboard or of a drag. */
struct PlatClipData {
    int refs;
    char **file;                               /* UTF-8 paths */
    int count;
    char *text;                                /* UTF-8 */
    bool url, moved;
    char token[128];                           /* a tab */
    char *title;
    PlatDragFilesFn lazy;                      /* the files are made when the target asks */
    PlatDragEndFn end;
    void *ctx;
    uint32_t effect;                           /* what the source prefers, 0: nothing */
};
PlatClipData *sd_data(void);                                /* with one reference */
bool          sd_add_file(PlatClipData *d, const char *path);
/* The lines of a text/uri-list or of GNOME's format ("copy" or "cut" in the first line). Returns how many files came. */
int           sd_read_uris(PlatClipData *d, const char *text, size_t n);
/* The files as "file://" lines with this end of line, from malloc. */
char         *sd_uris(const PlatClipData *d, const char *eol, const char *first, size_t *n);
bool          sd_make_lazy(PlatClipData *d);                /* makes the files of a lazy drag now */

/* A drag out of the window, until the drop or the stop. False: this is not the system, or the drag cannot start. */
bool          sd_x11_drag(SDL_Window *w, PlatClipData *d, uint32_t allowed, uint32_t *effect, bool *cancelled);
bool          sd_wayland_drag(SDL_Window *w, PlatClipData *d, uint32_t allowed, uint32_t *effect, bool *cancelled);
void          sd_wayland_watch(void);

SDL_Window *sd_window(void);                                /* the main window, or NULL */
float       sd_density(void);                               /* window pixels for one SDL unit */

#endif
