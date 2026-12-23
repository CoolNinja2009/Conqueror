/* ui_timeline.h: the Git timeline strip between the command bar and the file list (see
 * docs/superpowers/specs/2026-12-19-git-timeline-design.md and docs/plans/m14-git-timeline-strip.md, section 5).
 * The log and the model are in git.c and gitlog.c. */
#ifndef CONQUEROR_UI_TIMELINE_H
#define CONQUEROR_UI_TIMELINE_H

#include "app.h"

/* ui_main(), before the folder: the strip, when the tab shows a folder in a repository. */
bool ui_timeline_strip(Tab *t);         /* false: it drew nothing (no repository, or the storage graph has the row) */
/* The root of the repository of tab t. False without one. */
bool ui_timeline_root(const Tab *t, wchar_t *root, int cap);
/* The first call of ui_overlays(): the canvas of the marks, the peek card and the menu of the strip.
 * It draws nothing in a frame without a call of ui_timeline_strip (Clean, Compare, the Editor and other full views). */
void ui_timeline_overlay(void);
/* main.c shortcuts(): true when the axis has the keyboard focus and took the key. */
bool ui_timeline_keys(void);
/* The menu of the strip is open (for app_sheet_open). */
bool ui_timeline_menu_open(void);
/* The setting "Show the Git timeline in repositories". */
bool ui_timeline_on(void);
void ui_timeline_set_on(bool on);
/* UC_TIMELINE: no word toggles the strip; "show", "hide"; "open" opens the large view at HEAD. */
bool ui_timeline_run(int id, Tab *t, const char *const *argv, int argc);
/* The large view at a commit (an index of the log, or -1 for the changes that are not committed). This task: it
 * keeps the commit and shows a toast. */
void ui_timeline_open(int commit);
/* The tab shows a folder in a repository (the View menu item "Open the Git timeline"). */
bool ui_timeline_in_repo(const Tab *t);

#endif
