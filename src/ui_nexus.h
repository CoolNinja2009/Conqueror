/* ui_nexus.h: the icon rail, the drive graph and the Inspect parts of a card theme (ui_nexus.c). */
#ifndef CONQUEROR_UI_NEXUS_H
#define CONQUEROR_UI_NEXUS_H

#include "app.h"

bool ui_rail_visible(void);
void ui_rail(void);                                          /* the icons between the navigation pane and the files */
void ui_drive_graph(const wchar_t *root, float width);      /* read and write speed; nothing when the system has no data */
BareImage ui_inspect_shape(float width, float height);       /* the background of the Inspect pane */
void ui_file_activity(const wchar_t *path, float width);     /* the commits of one file; nothing outside a repository */
void ui_tag_chips(const char *tags);                         /* "Work;Urgent" */

#endif
