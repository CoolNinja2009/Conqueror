/* ops.h: changes to the user's items: checking a name, New folder, Rename, Delete (to the Recycle Bin, or
 * permanently), Copy and Move. New folder and Rename are quick and run on the caller's thread; Delete, Copy and Move
 * go through the Windows shell (IFileOperation) on a worker, as Explorer's do, so the Recycle Bin, its size limit,
 * long transfers and moves across drives behave the same. Nothing here asks the user anything: the UI confirms first. */
#ifndef SPLORER_OPS_H
#define SPLORER_OPS_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>
#include "fastcopy.h"

typedef enum OpsName {
    OPS_NAME_OK = 0,
    OPS_NAME_EMPTY,       /* nothing, or only spaces */
    OPS_NAME_CHARS,       /* \ / : * ? " < > | or a control character */
    OPS_NAME_RESERVED,    /* CON, PRN, AUX, NUL, COM1-9, LPT1-9, with or without an extension */
    OPS_NAME_DOTS,        /* "." or "..", or a space or period at the end */
    OPS_NAME_LONG         /* more than 255 characters */
} OpsName;

OpsName ops_check_name(const wchar_t *name);

/* A name for a new item in dir that isn't taken: base, then "base (2)", "base (3)"... false if none is free. The number goes before
 * the extension ("a (2).txt"), so the file keeps its type. */
bool ops_free_name(const wchar_t *dir, const wchar_t *base, wchar_t *out, int cap);

/* Both return 0 or a Win32 error: ERROR_ALREADY_EXISTS when the name is taken, ERROR_INVALID_NAME when
 * ops_check_name refuses it, ERROR_SHARING_VIOLATION when another program has the item open. */
uint32_t ops_new_folder(const wchar_t *dir, const wchar_t *name);
uint32_t ops_new_text(const wchar_t *dir, const wchar_t *name, const wchar_t *text);
uint32_t ops_new_data(const wchar_t *dir, const wchar_t *name, const void *data, uint32_t count);
/* A shortcut to target in dir, named as Explorer names it: "Report.docx - Shortcut.lnk", then "... (2).lnk". made
 * (cap characters, may be NULL) gets the new file's path. Returns 0 or a Win32 error. Local folders only. */
uint32_t ops_new_shortcut(const wchar_t *dir, const wchar_t *target, wchar_t *made, int cap);
uint32_t ops_rename(const wchar_t *path, const wchar_t *new_name);   /* in its own folder; a change of case works */

/* Deleting runs on its own worker. owner is the window the shell's own warnings belong to (the one that says an
 * item is too big for the Recycle Bin and would be deleted permanently), or NULL. wake is called when done. */
typedef struct OpsJob OpsJob;
OpsJob *ops_delete(const wchar_t *const *paths, int count, bool recycle, void *owner, void (*wake)(void));

typedef struct OpsResult {
    int count;            /* items asked for */
    int done;             /* delete: gone now; copy, move: at the destination */
    int failed;           /* delete: still there; copy, move: failed */
    int skipped;          /* copy, move: left alone (name taken and skipped, already there, or into itself) */
    int missing;          /* copy, move: files inside the folders above that failed, so they are not at the destination */
    int partial;          /* copy, move: of done, folders that have only a part of their files, because the user stopped the job */
    bool aborted;         /* cancelled, by ops_cancel or in a shell dialog. A failure alone does not set it */
    uint32_t error;       /* HRESULT of the operation as a whole, 0 if it succeeded */
} OpsResult;

/* Copy or move, through the shell too. Each item i goes into dirs[i] under names[i] (NULL, or a NULL entry: its
 * own name), so search results from many folders, and an undo that sends items back where they were, are one job.
 * how says what happens when the name is taken there. A folder is never put inside itself; moving an item to the
 * folder it's already in does nothing to it. Long transfers report progress, and ops_cancel stops them between
 * files: what was done stays done, and ops_item says which. */
typedef enum OpsConflict {
    OPS_KEEP_BOTH = 0,    /* the new one gets a free name, as "name (2)" */
    OPS_SKIP,             /* leave that item where it is */
    OPS_REPLACE           /* the one there is replaced (folders: merged, files with the same name replaced). Two items of the job
                           * with one name do not replace each other: the second one gets a free name */
} OpsConflict;

OpsJob *ops_transfer(const wchar_t *const *paths, const wchar_t *const *dirs, const wchar_t *const *names, int count,
                     bool move, OpsConflict how, void *owner, void (*wake)(void));
void ops_cancel(OpsJob *j);                   /* any thread; a delete runs to the end */

typedef struct OpsProgress {
    double fraction;      /* 0 to 1, from the shell's own measure of the work */
    int current;          /* the item being worked on, -1 before the first */
    int items_done;       /* top-level items finished, well or not */
} OpsProgress;
void ops_progress(OpsJob *j, OpsProgress *p);
/* The bytes, the files and the files that go now. false: not known, because the shell engine does all of the job. */
bool ops_figures(OpsJob *j, FastFigures *f);
/* Uses only the shell engine, also for new files on local drives. For tests; CONQUEROR_COPY_ENGINE=shell does the same. */
void ops_use_shell(bool on);

/* An item's identity: the same file or folder, even after a move or rename on its volume. */
typedef struct OpsId { uint64_t volume, file; } OpsId;
bool ops_identity(const wchar_t *path, OpsId *id);
bool ops_same(OpsId a, OpsId b);
/* Nonzero expected IDs pin the sources and, for a single destination, the destination directory. */
OpsJob *ops_transfer_checked(const wchar_t *const *paths, const wchar_t *const *dirs, const wchar_t *const *names,
                             int count, bool move, OpsConflict how, void *owner, void (*wake)(void),
                             const OpsId *expected, OpsId destination);

typedef enum OpsItemState {
    OPS_ITEM_PENDING = 0, /* not reached: the job was cancelled first */
    OPS_ITEM_DONE,
    OPS_ITEM_FAILED,
    OPS_ITEM_SKIPPED,     /* the name was taken and how was OPS_SKIP, or it was already there */
    OPS_ITEM_INTO_ITSELF  /* a folder into itself or a folder inside it: refused */
} OpsItemState;
/* After it finished: what became of item i, where it is now (done: its new path), the Win32 error or HRESULT
 * when it failed, and its identity when done. For a delete to the Recycle Bin, now is the path of the item in the
 * Recycle Bin ("<volume root>$Recycle.Bin\<SID>\$R...", for plat_recycle_restore), or NULL when the shell gave no
 * path (for example when the item was too large and the user let the shell delete it permanently). For a permanent
 * delete, now is NULL. The identity of a deleted item is zero. */
OpsItemState ops_item(OpsJob *j, int i, const wchar_t **now, uint32_t *error, OpsId *id);

/* After it finished: how many files and folders inside item i failed, while the rest of the folder was copied or moved.
 * path: the source of the first one (until ops_free), error: its Win32 error. Each may be NULL. 0 when nothing is missing.
 * On Linux it is always 0, because the engine there gives the folder as failed. */
int ops_missing(OpsJob *j, int i, const wchar_t **path, uint32_t *error);

/* After it finished: item i has a free name ("x (2).txt"), because an item before it in this job has the name (OPS_REPLACE). So it
 * replaced nothing, and it did not merge with a folder. */
bool ops_free_named(OpsJob *j, int i);

/* Whether dir already holds an item called leaf. */
bool ops_taken(const wchar_t *dir, const wchar_t *leaf);
/* Whether dir is path itself or inside it (copying the folder path into dir would never end). */
bool ops_inside(const wchar_t *dir, const wchar_t *path);

/* Undo of New folder: removes path only while it's the folder id names and is empty. 0 or a Win32 error
 * (ERROR_DIR_NOT_EMPTY when something was put in it since; ERROR_FILE_NOT_FOUND when it isn't that folder). */
uint32_t ops_remove_new_folder(const wchar_t *path, OpsId id);

bool ops_finished(OpsJob *j, OpsResult *r);   /* true once done; r then holds the outcome */
void ops_free(OpsJob *j);                     /* after it finished, or waits for it */

#endif
