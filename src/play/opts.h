/* opts.h: every mpv option, command and key binding, from mpv itself, in one searchable panel. Options changed here
 * apply at once and are kept in %APPDATA%\BareSplorer\player.conf (mpv's config syntax), loaded at every start. */
#ifndef PLAY_OPTS_H
#define PLAY_OPTS_H

#include <stdbool.h>

#include "bare.h"

void opts_load_config(void);       /* before mpv_initialize */
void opts_toggle(void);
bool opts_open(void);
void opts_panel(BareVec2 size);
bool opts_typing(void);            /* a text field in the panel has the keyboard */
bool opts_hovered(void);           /* the mouse is over the panel */
bool opts_rect(BareRect *r);       /* where the open panel was last frame */

#endif
