/* ui_gitdiff.h: the files column and the diff pane of the large view of the Git timeline, and the details of the
 * selected commit (see docs/superpowers/specs/2026-12-19-git-timeline-design.md, "The large view").
 *
 * The data comes from git queries on the log thread (git_query in git.c). The last 32 commits keep their details
 * and their files in a cache, so that Older and Newer are fast. */
#ifndef CONQUEROR_UI_GITDIFF_H
#define CONQUEROR_UI_GITDIFF_H

#include "app.h"
#include "gitlog.h"

/* Selects what the columns show: the commit oid (40 hex digits) with that many parents, or the work tree (oid NULL:
 * the changes that are not committed, against HEAD). The first file is selected. */
void ui_gitdiff_select(const wchar_t *root, const char *oid, int parents, bool extend);
/* Forgets the queries in flight and empties the diff (the large view closed). The cache stays. */
void ui_gitdiff_close(void);
void ui_gitdiff_snapshot(void);
void ui_gitdiff_stop_media(void);
bool ui_gitdiff_blob(char oid[41], char name[256]);
bool ui_gitdiff_path(char *out, int cap);
/* Takes the results of the queries. Call it in each frame while the large view is open. */
void ui_gitdiff_tick(void);
/* The details of the selected commit: NULL while they load, or for the work tree. *failed: git could not read them. */
const GlDetail *ui_gitdiff_detail(bool *failed);
/* The files column. Gives the path of a file that the user double-clicked (UTF-8, "/" between the folders,
 * relative to the root of the repository), else NULL. */
const char *ui_gitdiff_files(void);
/* The diff pane: the diff of the selected file in a read-only editor. */
void ui_gitdiff_pane(void);
/* Up and Down move the selected file, when the diff editor does not have the focus. True when it used a key. */
bool ui_gitdiff_keys(void);
bool ui_gitdiff_command(int id);
bool ui_gitdiff_split(void);

#endif
