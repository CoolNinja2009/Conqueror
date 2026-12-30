/* elevate.h: one file operation for the elevated helper, ConquerorAdmin.exe (docs/plans/m14-locked-files.md,
 * section 5). Conqueror builds the command line; the helper reads it, does the operation and exits. Conqueror
 * itself stays a normal process.
 *
 *     ConquerorAdmin.exe copy|move <folder> keep|skip|replace -- <item>...
 *     ConquerorAdmin.exe recycle|delete -- <item>...
 *     ConquerorAdmin.exe rename <new name> -- <item>
 *     ConquerorAdmin.exe restore -- <path in the Recycle Bin> <original path>...   (pairs)
 *     ConquerorAdmin.exe clean <pipe name> safe|review -- <list file> [<data folder>]
 *     ConquerorAdmin.exe disks <pipe name>
 *     ConquerorAdmin.exe windows <pipe name>
 *
 * clean runs `ravager.exe clean --from <list file>` from the folder of the helper (docs/plans/m16-clean-screen.md,
 * section 9). Conqueror is the server of the pipes <pipe name>-out (the JSON lines) and <pipe name>-in (its end is a
 * cancel). Ravager examines each item of the list again, so a changed list can only name real candidates.
 *
 * disks is a session of the disk manager over the same two pipes (docs/notes/disks-protocol.md, src/plat/win/disks_admin.c). It has no
 * paths: all that it does comes from the requests of the protocol.
 *
 * windows is a session of the large items of Windows over the same two pipes (src/winclean.h).
 *
 * The exit code is 0, or the first Win32 error of an item (clean: the exit code of ravager.exe). */
#ifndef CONQUEROR_ELEVATE_H
#define CONQUEROR_ELEVATE_H

#include <stdbool.h>
#include <wchar.h>

typedef enum ElevOp { ELEV_COPY = 0, ELEV_MOVE, ELEV_RECYCLE, ELEV_DELETE, ELEV_RENAME, ELEV_RESTORE, ELEV_CLEAN, ELEV_DISKS, ELEV_WINDOWS } ElevOp;
typedef enum ElevHow { ELEV_KEEP_BOTH = 0, ELEV_SKIP, ELEV_REPLACE } ElevHow;   /* the values of OpsConflict */

typedef struct ElevJob {
    ElevOp op;
    ElevHow how;              /* copy, move: when the name is taken */
    wchar_t *target;          /* copy, move: the folder; rename: the new name; clean, disks, windows: the pipe name; else NULL */
    wchar_t **paths;
    int count;
    bool review;              /* clean: the list has items of the group "review" */
} ElevJob;

/* The parameters for the helper (after its own name), from malloc. NULL when the job is not valid (no items, a
 * rename of more than one item, no target where one is needed) or when there is no memory. */
wchar_t *elev_build(const ElevJob *j);
/* Reads the words after the name of the helper into a new job (free with elev_free). False when they are not a
 * valid job. */
bool elev_parse(int argc, const wchar_t *const *argv, ElevJob *out);
void elev_free(ElevJob *j);

/* The words of a Windows command line, split as the C runtime and CommandLineToArgvW split them (quotes and
 * backslashes). A malloc array of malloc strings; *argc gets the count. NULL when there is no memory. */
wchar_t **elev_split(const wchar_t *cmd, int *argc);

#endif
