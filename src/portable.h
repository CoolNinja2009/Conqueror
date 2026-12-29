/* portable.h: portable mode (PRODUCT_SPEC "Workspaces, plugins and portable mode"; docs/plans/m14-workspaces.md,
 * section 4). No Bare, no Win32.
 *
 * Portable mode is on when the file Conqueror.portable is in the folder of Conqueror.exe. The state folder is then
 * <that folder>\ConquerorData. portable_apply sets the environment of the process (CONQUEROR_STATE_DIR,
 * CONQUEROR_NET_DIR, CONQUEROR_PORTABLE, BARE_BEATER) before db_open, so all modules and the helper processes keep
 * their files there and nothing goes to %LOCALAPPDATA% or the registry. */
#ifndef CONQUEROR_PORTABLE_H
#define CONQUEROR_PORTABLE_H

#include <stdbool.h>
#include <wchar.h>

#define PORTABLE_MARKER L"Conqueror.portable"
#define PORTABLE_DATA   L"ConquerorData"

/* True when exe_dir has the marker file. data_out (can be NULL) gets <exe_dir>\ConquerorData. */
bool portable_detect(const wchar_t *exe_dir, wchar_t *data_out, int cap);
/* Finds the folder of this program, and sets the environment when portable mode is on. Makes the data folder when it
 * is not there. Call it first in main, before db_open. Returns portable_on(). */
bool portable_apply(void);
/* As portable_apply, for the folder exe_dir (tests). */
bool portable_apply_in(const wchar_t *exe_dir);
bool portable_on(void);
/* True when CONQUEROR_PORTABLE is set in the environment: also in a helper process of a portable Conqueror. */
bool portable_env(void);
const wchar_t *portable_data_dir(void);   /* "" when portable mode is off */
const wchar_t *portable_exe_dir(void);    /* the folder of Conqueror.exe ("" before portable_apply) */

/* Makes or removes the marker file (it takes effect at the next start). With on, it makes the data folder and copies
 * the database now into it (VACUUM INTO, after db_flush) when there is no state.db there yet. False with a sentence in
 * why when the folder of the program can't be written, or the copy failed (portable mode then stays off). */
bool portable_set(bool on, char *why, int cap);
/* What the last portable_set(true) that returned true did with the data. */
typedef enum PortableCopy {
    PORTABLE_ACTIVE,    /* portable mode runs now: the data is in the folder already */
    PORTABLE_COPIED,
    PORTABLE_KEPT       /* an older state.db was there: it stays, and the next start uses it */
} PortableCopy;
PortableCopy portable_copied(void);
/* True when the marker file is there now (after portable_set, before a restart). */
bool portable_next_start(void);

#endif
