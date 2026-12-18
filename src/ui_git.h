/* ui_git.h: the Git column of the file list and the branch in the address bar (docs/plans/m14-git-terminal.md,
 * section 2). The data is in git.c. */
#ifndef CONQUEROR_UI_GIT_H
#define CONQUEROR_UI_GIT_H

#include "app.h"
#include "git.h"

/* Once a frame, before the folders draw: new results from the worker. */
void ui_git_tick(void);
/* The Git column shows for this tab: its folder is in a repository and the status is known. */
bool ui_git_column_shown(const Tab *t);
/* The state of an item of the tab (GIT_CLEAN when not known). */
GitState ui_git_of(const Tab *t, const FsEntry *e);
/* The cell of the Git column. */
void ui_git_cell(GitState s, float width);
BareColor ui_git_color(GitState s);
/* The branch chip: in the address bar (Normal) or after the trail (Liquid, small). Nothing outside a repository. */
void ui_git_branch(Tab *t, bool small);

#endif
