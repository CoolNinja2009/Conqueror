/* ui_repos.h: the block "Repositories" on Home, and the :repos commands (docs/plans/m23-home-repositories.md). The
 * model is repos.c. */
#ifndef CONQUEROR_UI_REPOS_H
#define CONQUEROR_UI_REPOS_H

#include "app.h"

/* The block, for ui_home and ui_places. w: the width of the page. Draws nothing without a repository. */
void ui_repos_home(Tab *t, float w);
/* The setting home.repos: Home shows the block. */
bool ui_repos_on(void);
void ui_repos_set_on(bool on);
/* :repos (name NULL: Home with all rows; else opens the repository with this name). */
bool ui_repos_show(Tab *t, const char *name);
/* :repos remove, and the menu of a row: removes the repository that holds folder from the list, with Undo. */
bool ui_repos_remove(const wchar_t *folder);

#endif
