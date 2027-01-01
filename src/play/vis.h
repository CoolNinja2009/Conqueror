/* vis.h: the visualiser of Conqueror Player for audio-only files (docs/plans/m4-audio-visualiser.md, section 2.4).
 *
 * The controller: when the visualiser is active, direct mode, the clock, the sample feed, the analysis, the cover
 * art, the options and the statistics. All functions run on the thread of the player (Bare's thread). */
#ifndef PLAY_VIS_H
#define PLAY_VIS_H

#include <stdbool.h>

#include "bare.h"
#include "vis_opts.h"

void vis_init(void);                 /* after start_mpv: loads the options, starts the feed */
void vis_shutdown(void);             /* before mpv_terminate_destroy: stops the feed and its ffmpeg */
void vis_tracks_changed(void);       /* P.tracks has the new track list */
void vis_idle_changed(void);         /* P.idle has the new value of idle-active */
void vis_file_loaded(void);          /* MPV_EVENT_FILE_LOADED */
void vis_seeked(void);               /* MPV_EVENT_SEEK and MPV_EVENT_PLAYBACK_RESTART */
/* "script-message conqueror-vis <key> <value>": argv has the arguments after "conqueror-vis". */
void vis_message(int argc, const char **argv);

bool vis_active(void);               /* the visualiser shows (and the window is in direct mode) */
bool vis_audio_only(void);
int  vis_look_now(void);              /* the Phonk preset that shows, also when each song has its own */
void vis_cover_changed(const char *path);   /* the user changed the cover of this song */
bool vis_cover_generated(void);     /* the cover in the visualiser is drawn from the names */
/* The visualiser, the full size of the window. Call it first in the root stack, below all controls. */
void vis_view(BareVec2 size);
/* The panels of Swarm, above the picture and below the menus. top, bottom and side: the space of the controls. */
void vis_panels(BareVec2 size, float top, float bottom, float side);
/* The mouse buttons that are down on the picture. True: the last press was a drag, so it is not a click. */
bool vis_mouse(bool left, bool right);
bool vis_hovered(void), vis_typing(void), vis_has_keys(void), vis_has_panel(void);
void vis_command(const char *word);  /* "script-message conqueror swarm <word>" */
bool vis_drop(const char *path);     /* true: the file became a shape of Swarm */

/* Sets one option (a key and a value of the file) and saves the file at once. The tab and the client message use
 * it. False for an unknown key or value. */
bool vis_set_option(const char *key, const char *value);
void vis_turn(bool on);               /* hides the visualiser, or shows the last one again */
const char *vis_label(const VisOpts *o);   /* vis_ui.c: "Phonk · Neon", for the frame */
void vis_reset_options(void);        /* the defaults, saved at once */
const VisOpts *vis_options(void);
/* A status line for the tab, or NULL: no ffmpeg, or a source that the visualiser cannot follow. */
const char *vis_feed_state_text(void);
/* False when the font has no glyphs for the character set (the tab does not show it). */
bool vis_chars_available(VisChars chars);

void vis_options_tab(void);          /* vis_ui.c: the tab "Visualiser" of the options panel */

#endif
