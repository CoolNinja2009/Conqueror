/* ui_workspace.h: workspaces in the app (docs/plans/m14-workspaces.md, section 2): the commands :workspace save, open,
 * delete and show, and the Workspaces sheet. The model is workspace.c. */
#ifndef CONQUEROR_UI_WORKSPACE_H
#define CONQUEROR_UI_WORKSPACE_H

#include "app.h"

#include "command_icons.h"

bool ui_workspace_save(const char *name);     /* :workspace save <name> */
bool ui_workspace_open(const char *name);     /* :workspace open <name>: saves the open workspace first */
bool ui_workspace_delete(const char *name);   /* :workspace delete <name> */
void ui_workspace_show(void);                 /* :workspace show: the Workspaces sheet */
const char *ui_workspace_current(void);       /* the name of the open workspace, or "" */
void ui_workspace_session(bool restored);     /* this window saves the session. restored: with its tabs, so it holds the open workspace */
void ui_workspace_frame(void);                /* at the start of a frame, before the tabs: applies an open */
void ui_workspace_quit(void);                 /* at exit: saves the open workspace */

bool ui_workspace_sheet_open(void);
void ui_workspace_sheet(void);                /* after the overlays */

/* Completion for ":workspace open" and ":workspace delete" (ui_cmdline.c): the names that start with prefix, then the
 * names that contain it (no case). Returns the count. */
int ui_workspace_names(const char *prefix, char (*out)[64], int cap);

#endif
