/* opts.h: every mpv option, command and key binding, from mpv itself, in one searchable panel. Options changed here
 * apply at once and are kept in %APPDATA%\Conqueror\player.conf (mpv's config syntax), loaded at every start. */
#ifndef PLAY_OPTS_H
#define PLAY_OPTS_H

#include <stdbool.h>
#include <wchar.h>

#include "bare.h"

void opts_load_config(void);       /* before mpv_initialize */
void opts_toggle(void);
bool opts_open(void);
void opts_panel(BareVec2 size);
bool opts_saved(const char *name); /* the user set this option in the panel */
bool opts_typing(void);            /* a text field in the panel has the keyboard */
bool opts_hovered(void);           /* the mouse is over the panel */
/* A file of the player's state next to player.conf (CONQUEROR_STATE_DIR, or %APPDATA%\Conqueror). out holds
 * PLAT_PATH_MAX characters. The folder is made when it is not there. */
bool opts_state_file(const wchar_t *name, wchar_t *out);
/* A chip of the panel: a tab, a radio choice or a button. Enter and Space press a focused chip. */
bool opts_chip(BareId id, const char *label, bool on, BareRole role);

#endif
