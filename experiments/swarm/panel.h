/* panel.h: what belongs to the user: the settings, their files, the presets, the own shapes, and the panel that changes them (key S). */
#ifndef SWARM_PANEL_H
#define SWARM_PANEL_H

#include <stdbool.h>

#include "bare.h"
#include "settings.h"

extern Settings SET;

/* folder (UTF-8): where the files are. NULL: no files (the checks). Call it before the window opens. */
void user_start(const char *folder);
/* Once in each frame, before the settings are used: saves, reads changed files and finds own shapes. Returns true when the list of shapes changed. */
bool user_frame(float dt);
void user_end(void);
/* For the export of the player: what user_start needs to do the same in another process. That process only reads the shapes. It writes nothing, and a
 * change of the files does not change it. text has USER_TEXT bytes. */
enum { USER_TEXT = 131072, USER_PATH = 1200 };
bool user_copy(char *text, char *folder);
void user_start_copy(const char *text, const char *folder);
void user_undo(void);

/* Which shapes the song may use. group: -1 for the nine first forms. */
bool user_group_on(int group);
bool user_star(const char *name);
void user_set_star(const char *name, bool on);
bool user_any_star(void);
unsigned user_shapes_version(void);              /* another number after each change of the groups and the stars */

/* A file that the user dropped: a shape file goes into the folder. Returns its name, or NULL: it is not a shape file. */
const char *user_add_file(const char *path);
const char *user_message(void);                  /* NULL: nothing to say */

void panel_show(bool open);
bool panel_open(void);
bool panel_has_text(void);                       /* a text field of the panel has the keyboard */
bool panel_has_keys(void);                       /* a control of the panel has the keyboard: it uses the arrows, Space and Enter */
bool panel_hovered(void);
/* top: where it starts. alone: the test program, where S opens it. In the player it is Alt+S, and the player has the volume. */
void panel(BareVec2 window, float top, bool alone);

#endif
