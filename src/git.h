/* git.h: the git state of the items of a folder, and the branch (see docs/plans/m14-git-terminal.md, section 2).
 *
 * Conqueror runs git.exe (git status --porcelain=v2) on a worker thread for each repository that a tab shows. A
 * watch of the repository runs it again after a change. The UI thread owns the results: git_tick puts a new result
 * in place, so the drawing reads them without a lock. A folder outside a repository starts no process. No Bare,
 * no Windows headers. */
#ifndef CONQUEROR_GIT_H
#define CONQUEROR_GIT_H

#include <stdbool.h>
#include <stddef.h>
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
    char oid[65];            /* the commit ("" for a repository with no commit) */
    char upstream[256];      /* "origin/main"; "" when none */
    int ahead, behind;       /* against the upstream */
    bool detached, has_ab;
    GitState root_state;
    int tracked_changes, staged, unstaged, conflicts, untracked;  /* porcelain records, including both sides of a mixed change */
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
/* The next git_root_of of each folder looks at the disk again, also on a network drive (the user refreshes). */
void git_look_again(void);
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

/* ---- a general run of git (see docs/plans/m14-git-timeline-strip.md, section 4.1) ------------------------------ */

typedef struct GitOutput { char *data; size_t len; uint32_t code; } GitOutput;   /* data ends with a 0 byte */
/* Runs git.exe in root with these arguments, on the calling thread: git -C <root> --no-optional-locks
 * -c core.quotepath=false -c core.fsmonitor=false -c color.ui=false -c log.showSignature=false
 * -c i18n.logOutputEncoding=UTF-8 <args>. Each argument is quoted alone: no shell reads them. True when git ran and
 * ended (out->code has its exit code). False when git did not start, ran longer than timeout_ms, wrote more than
 * max_bytes, *cancel became nonzero (cancel can be NULL), or memory ran out (err gets the reason). Free out with
 * git_output_free. */
bool git_exec(const wchar_t *root, const wchar_t *const *args, int argc, uint32_t timeout_ms, size_t max_bytes,
              const volatile long *cancel, GitOutput *out, char *err, int cap);
/* As git_exec, with up to 16 MiB of text on standard input. */
bool git_exec_input(const char *input, const wchar_t *root, const wchar_t *const *args, int argc, uint32_t timeout_ms, size_t max_bytes,
              const volatile long *cancel, GitOutput *out, char *err, int cap);
void git_output_free(GitOutput *o);

/* ---- the log of a repository (section 4.3). A thread of its own, which starts at the first git_log_want ---- */

struct GitLog;   /* gitlog.h */
/* The log of the repository at root (UI thread). Asks for pass 1 when there is no log for root, or when again is
 * true. Only one root is wanted at a time: a new root cancels the run of the old one. */
enum { GIT_PAGE_SIZE = 5000 };
int git_log_page(int delta);
void git_log_want(const wchar_t *root, bool again);
/* The latest log of root, NULL before the first one, or when pass 1 failed (*failed is then true; failed can be
 * NULL). UI thread. The UI thread owns it until the next git_tick that replaces it. */
struct GitLog *git_log_get(const wchar_t *root, bool *failed);
/* Pass 2: the sizes of these commits (indexes in the current log, at most 256). At most one block is in flight;
 * returns false when a block is in flight, or when log is not the current log. */
bool git_log_sizes_want(const struct GitLog *log, const int *idx, int n);
/* The time (plat_ticks_ms) when the size of commit idx of the current log arrived, 0 when it did not arrive. */
uint64_t git_log_sized_at(int idx);
/* Goes up when a log or a block of sizes arrives. */
uint64_t git_log_revision(void);

/* Queries: one run of git on the log thread, for the large view of the timeline (the message of a commit, its
 * files, the diff of one file). A query runs after a pass 1 and before a size block. At most 16 queries wait; a
 * 17th drops the oldest one, which then gives failed. At most 16 arguments of 2,048 characters in all. Gives a
 * ticket (0 when the query cannot start). UI thread. */
uint64_t git_query(const wchar_t *root, const wchar_t *const *args, int argc, size_t max_bytes);
/* True when the query of the ticket is done: *out gets its output (the caller frees it with git_output_free) and
 * *failed is true when git did not run to its end. The ticket is then forgotten. False while it runs. UI thread. */
bool git_query_take(uint64_t ticket, GitOutput *out, bool *failed);
/* Forgets a ticket that the caller does not need now (its result is freed when it comes). UI thread. */
void git_query_forget(uint64_t ticket);

#endif
