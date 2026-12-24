/* ui_side.h: the groups and the tools of the sidebar in the app (ui_side.c). The model is in sidebar.h. */
#ifndef CONQUEROR_UI_SIDE_H
#define CONQUEROR_UI_SIDE_H

#include "app.h"
#include "sidebar.h"

/* Can this system show the part? Some tools are not on each system, and two parts belong to the Nexus sidebar. */
bool ui_side_can(SidePart p);
/* The icon of a tool. */
uint32_t ui_side_icon(SidePart p);
/* Hides a part, with a toast that has Undo. label: a group of a plugin, and p has no use then (NULL: the part p). */
void ui_side_hide(SidePart p, const char *label);
/* Opens or closes all groups. */
void ui_side_open_all(bool open);

/* The menus (ui_context.c): of a group, and of a row that can be hidden (cmd: the view that it opens, 0: none). */
void ui_ctx_side(SidePart p, const char *label);
void ui_ctx_side_row(SidePart p, int cmd);

/* The width (ui_edges.c). ui_side_size: a SideSize, or SIDE_SIZES when the user dragged the edge. */
int  ui_side_size(void);
void ui_side_size_set(int size);

void ui_settings_open_sidebar(void);        /* Settings at the page Sidebar */

#endif
