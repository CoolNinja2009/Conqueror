/* git.h: the git state of the items of a folder, and the branch (see docs/plans/m14-git-terminal.md, section 2).
 *
 * Conqueror runs git.exe (git status --porcelain=v2) on a worker thread for each repository that a tab shows. A
 * watch of the repository runs it again after a change. The UI thread owns the results: git_tick puts a new result
 * in place, so the drawing reads them without a lock. A folder outside a repository starts no process. No Bare,
 * no Windows headers. */
#ifndef CONQUEROR_GIT_H
#define CONQUEROR_GIT_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

/* In order of strength: the state of a folder is the strongest state of the items in it. */
typedef enum GitState {
    GIT_CLEAN = 0,       /* tracked and not changed (or not known) */
    GIT_IGNORED,
    GIT_UNTRACKED,
    GIT_ADDED,
    GIT_RENAMED,
    GIT_DELETED,         /* only for the folders above it: a deleted item is not in the folder */
    GIT_MODIFIED,
    GIT_CONFLICT,
    GIT_STATE_COUNT
} GitState;

/* The word for the column ("Modified"), "" for GIT_CLEAN. A folder with a deleted item is "Modified". */
const char *git_state_word(GitState s);

typedef struct GitItem { char *path; uint8_t state; bool dir; } GitItem;   /* path: '/' separators, no '/' at the end */

typedef struct GitStatus {
    char branch[256];        /* "main"; "" when detached */
    char oid[48];            /* the commit ("" for a repository with no commit) */
    char upstream[256];      /* "origin/main"; "" when none */
    int ahead, behind;       /* against the upstream */
    bool detached, has_ab;
    GitItem *items;          /* sorted by path (byte order) */
    int count;
    GitItem *dirs;           /* the folders above changed items, with their strongest state; sorted */
    int dir_count;
} GitStatus;

/* Reads the output of `git status --porcelain=v2 -z --branch --untracked-files=normal --ignored=matching`.
 * NULL when out of memory. Free with git_status_free. */
GitStatus *git_parse(const char *out, int len);
void       git_status_free(GitStatus *s);
/* The state of the item at rel (relative to the root, '/' separators, "" for the root itself). dir: the item is
 * a folder (it then gets the state of the items in it). */
GitState   git_state(const GitStatus *s, const char *rel, bool dir);

/* ---- the repositories --------------------------------------------------------------------------------------- */

/* Finds git.exe and starts the worker thread. wake runs (on the worker thread) when a result is ready. Without
 * git.exe nothing starts, and git_folder always returns NULL. */
void git_init(void (*wake)(void));
void git_quit(void);
/* True when git.exe was found. */
bool git_available(void);

/* The UI thread, once a frame: puts new results in place. Returns true when a result changed. */
bool git_tick(void);

/* The repository of a folder on disk (a normal path, no \\?\). Returns NULL when the folder is not in a
 * repository, or before the first result. rel gets the path of the folder relative to the root ('/' separators,
 * "" at the root). It asks for a result when there is none, and keeps the watch of the repository. UI thread. */
const GitStatus *git_folder(const wchar_t *folder, char *rel, int cap);
/* The root of the repository of folder, without a result ("" and false when none). UI thread. Cached. */
bool git_root_of(const wchar_t *folder, wchar_t *root, int cap);
/* Runs the status of the repository of folder again now. */
void git_refresh(const wchar_t *folder);
/* Goes up by one each time a result changes. */
uint64_t git_revision(void);

/* The command line of the status run (for the tests and the log): git_cmdline(exe, root, out, cap). */
bool git_cmdline(const wchar_t *exe, const wchar_t *root, wchar_t *out, int cap);
/* Runs git status in root now, on the calling thread, and reads it. NULL on failure (err gets the reason). */
GitStatus *git_run(const wchar_t *exe, const wchar_t *root, char *err, int cap);
/* The path of git.exe ("" when there is none). */
const wchar_t *git_exe(void);

#endif
