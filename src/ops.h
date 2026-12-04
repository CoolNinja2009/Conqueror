/* ops.h: changes to the user's items: checking a name, New folder, Rename, and Delete (to the Recycle Bin, or
 * permanently). New folder and Rename are quick and run on the caller's thread; Delete goes through the Windows
 * shell (IFileOperation) on a worker, as Explorer's does, so the Recycle Bin, its size limit and its undo behave
 * the same. Nothing here asks the user anything: the UI confirms first. */
#ifndef SPLORER_OPS_H
#define SPLORER_OPS_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

typedef enum OpsName {
    OPS_NAME_OK = 0,
    OPS_NAME_EMPTY,       /* nothing, or only spaces */
    OPS_NAME_CHARS,       /* \ / : * ? " < > | or a control character */
    OPS_NAME_RESERVED,    /* CON, PRN, AUX, NUL, COM1-9, LPT1-9, with or without an extension */
    OPS_NAME_DOTS,        /* "." or "..", or a space or period at the end */
    OPS_NAME_LONG         /* more than 255 characters */
} OpsName;

OpsName ops_check_name(const wchar_t *name);

/* A name for a new item in dir that isn't taken: base, then "base (2)", "base (3)"... false if none is free. */
bool ops_free_name(const wchar_t *dir, const wchar_t *base, wchar_t *out, int cap);

/* Both return 0 or a Win32 error: ERROR_ALREADY_EXISTS when the name is taken, ERROR_INVALID_NAME when
 * ops_check_name refuses it, ERROR_SHARING_VIOLATION when another program has the item open. */
uint32_t ops_new_folder(const wchar_t *dir, const wchar_t *name);
uint32_t ops_rename(const wchar_t *path, const wchar_t *new_name);   /* in its own folder; a change of case works */

/* Deleting runs on its own worker. owner is the window the shell's own warnings belong to (the one that says an
 * item is too big for the Recycle Bin and would be deleted permanently), or NULL. wake is called when done. */
typedef struct OpsJob OpsJob;
OpsJob *ops_delete(const wchar_t *const *paths, int count, bool recycle, void *owner, void (*wake)(void));

typedef struct OpsResult {
    int count;            /* items asked for */
    int done;             /* gone now */
    int failed;           /* still there */
    bool aborted;         /* the user cancelled in a shell dialog */
    uint32_t error;       /* HRESULT of the operation as a whole, 0 if it succeeded */
} OpsResult;

bool ops_finished(OpsJob *j, OpsResult *r);   /* true once done; r then holds the outcome */
void ops_free(OpsJob *j);                     /* after it finished, or waits for it */

#endif
