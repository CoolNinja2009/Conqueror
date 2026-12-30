/* panel.h: the panel at the right side of the window. Music mode: Queue, Lyrics and Sound. Video mode: Playlist, Picture, Subtitles and
 * Sound. */
#ifndef PLAY_PANEL_H
#define PLAY_PANEL_H

#include "bare.h"
#include "plist.h"

typedef enum Side { SIDE_NONE, SIDE_QUEUE, SIDE_LYRICS, SIDE_PICTURE, SIDE_SUBS, SIDE_SOUND } Side;

void side_init(void);
Side side_open(void);               /* what shows now */
void side_toggle(Side s);
void side_close(void);
bool side_hovered(void);
bool side_dragging(void);           /* the mouse moves a row of the queue: Esc stops it */
float side_width(BareVec2 size);    /* 0 when it is closed */
void side_panel(BareVec2 size);
/* The rows of the menus: of one item, and of the whole queue. True when the menu can close. */
bool side_item_menu(int64_t id);
bool side_queue_menu(void);
bool side_sort_menu(void);
bool side_mode_menu(void);
void side_dialogs(void);            /* the answers of the file dialogs */

#endif
