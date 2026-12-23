/* repos.h: the Git repositories that were used last, for the block "Repositories" on Home (see
 * docs/plans/m23-home-repositories.md).
 *
 * The UI thread asks, and worker threads do all reads: one for local drives, and one for network drives, which can
 * block for a long time. The UI thread waits for a lock only, and no worker holds it during a read. The visits are in
 * the table `repositories` of state.db. No Bare, no Windows headers. All functions are for the UI thread. */
#ifndef CONQUEROR_REPOS_H
#define CONQUEROR_REPOS_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#include "git.h"

#define REPOS_SHOWN 48          /* the most rows that repos_rows gives */
#define REPOS_PATH 1024         /* a longer root is not in the list */

typedef struct RepoRow {
    wchar_t root[REPOS_PATH];
    char name[256];             /* the last part of root */
    char branch[256];           /* "main", "detached at 1234567", or "" when it is not known */
    int64_t at;                 /* ms since 1970: the last visit, or the last write of the log of HEAD when that is later */
    int changes;                /* the changed and untracked items; -1 when it is not known */
    GitState state;             /* the strongest state of these items */
} RepoRow;

/* Starts the worker and reads the saved visits and the history of locations. Call it after db_open. wake runs on a
 * worker thread when the rows changed. */
void repos_init(void (*wake)(void));
/* Before git_quit and db_close. A worker that waits for a server is left alone after a short time. */
void repos_quit(void);

/* A tab opened this folder: its repository, if it has one, was used now. */
void repos_visit(const wchar_t *folder);
/* Home shows the list, once a frame. opened: Home opened in this frame. rows: how many rows show, which is how many
 * get a `git status`. git: git.exe was found (git_available). pins: folders that can be in a repository (read when
 * opened is true). Reads the repositories again when the last time is long enough ago. */
void repos_look(bool opened, int rows, bool git, const wchar_t *const *pins, int npins);
/* The repositories that are on the disk now, the one used last first. The rows stay until the next call. */
const RepoRow *repos_rows(int *n);
/* Goes up when the rows change. */
uint64_t repos_revision(void);
/* The row with this name: the same name, else a name that starts with it, else a name that contains it. */
const RepoRow *repos_find(const char *name);
/* The saved visits are read and each folder that was asked for has its answer (for "no repositories yet"). */
bool repos_settled(void);

/* Removes a repository from the list until a tab opens it again. The files do not change. False when folder is not in
 * a repository of the list. root (can be NULL) gets its root. */
bool repos_remove(const wchar_t *folder, wchar_t *root, int cap);
/* The undo of repos_remove. */
void repos_restore(const wchar_t *root);
/* Forgets all visits ("Clear recent locations"). */
void repos_clear(void);

/* ---- for the tests ---- */

/* The branch in the text of a HEAD file. False when the text is not one. */
bool repos_parse_head(const char *text, char *branch, int cap);
/* The path in the text of a .git file ("gitdir: ../x"), as a full path. root: the folder with the .git file. */
bool repos_parse_gitfile(const char *text, const wchar_t *root, wchar_t *out, int cap);
/* The folder is one that "Open at commit" made ("Conqueror-<10 hex digits>-<number>"). */
bool repos_is_commit_copy(const wchar_t *root);
/* The times between two checks, in ms: after an open of Home, and while Home shows. status_share: git status runs again
 * after this many times the length of its last run (0: at once). */
void repos_set_intervals(uint32_t opened_ms, uint32_t shown_ms, uint32_t status_share);

#endif
