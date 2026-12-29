/* ui_safety.h: safety and recovery in the UI (docs/plans/m14-locked-files.md): the sheet for items that are in use
 * or need an administrator, the Recycle Bin view, the Previous Versions view and the cloud file states. The two
 * views show in place of the folder view of a tab, as the tools of ui_tools.c do; ui_tools.c passes its frame,
 * view, keys and sheet calls on to this module. */
#ifndef CONQUEROR_UI_SAFETY_H
#define CONQUEROR_UI_SAFETY_H

#include "app.h"
#include "ops.h"

void ui_safety_frame(void);          /* each frame: the results of the workers and the steps of a restore */
void ui_safety_quit(void);
bool ui_safety_on(const Tab *t);     /* the tab t has one of the two views */
bool ui_safety_bin_on(const Tab *t); /* the tab t has the Recycle Bin */
void ui_safety_close(const Tab *t);  /* hides the view when the tab t has it (another tool opens there) */
bool ui_safety_shown(void);          /* the active tab shows the Recycle Bin or Previous Versions */
void ui_safety_view(void);           /* in place of the folder */
bool ui_safety_keys(void);           /* Esc, F5; true when one was used */
bool ui_safety_sheet_open(void);
void ui_safety_sheet(void);          /* with the overlays */
bool ui_safety_recycle_shown(void);  /* the active tab shows the Recycle Bin (the sidebar marks its row) */

/* The operation of a report of items that failed. */
typedef enum UiSafeOp { UI_SAFE_NONE = 0, UI_SAFE_COPY, UI_SAFE_MOVE, UI_SAFE_RECYCLE, UI_SAFE_DELETE, UI_SAFE_RENAME } UiSafeOp;

/* An operation ended with failed items: errors[i] is the error of paths[i], 0 when that item did not fail. target:
 * copy and move: the folder; rename: the new name; else NULL. When an item failed because a program uses it or
 * because of its permissions, a sheet shows the items, the programs that use them, Retry, Skip and "Try as
 * administrator", and the function returns true. Else it returns false and shows nothing. */
bool ui_safety_failed(UiSafeOp op, const wchar_t *const *paths, const uint32_t *errors, int n, const wchar_t *target);
/* After a copy or a move that showed the sheet: what the job does with a taken name. "Try as administrator" does the
 * same. Without this call it keeps both. */
void ui_safety_conflict(OpsConflict how);

/* Undo of a delete: Windows refused to put these items back (bins[i] to to[i]). ConquerorAdmin.exe does it after the
 * prompt of Windows. after(ctx, paths, n) gets the paths that are back, then drop(ctx) runs (both can be NULL). True when
 * the step started: it owns ctx then. */
bool ui_safety_restore_admin(const wchar_t *const *bins, const wchar_t *const *to, int n,
                             void (*after)(void *ctx, const wchar_t *const *restored, int n), void (*drop)(void *ctx), void *ctx);

/* The cloud state glyph of an item, after its name in the file list. Draws nothing for an item that is not a cloud
 * file. */
void ui_safety_cloud_mark(const Tab *t, const FsEntry *e);
/* The folder of the tab is in a cloud folder (the "Always keep" and "Free up space" rows of the menu). */
bool ui_safety_cloud_here(const Tab *t);

/* The commands UC_IN_USE, UC_VERSIONS, UC_RECYCLE, UC_RECYCLE_RESTORE, UC_RECYCLE_PURGE, UC_RECYCLE_EMPTY,
 * UC_KEEP and UC_FREE (ui_commands.c). items: the menu's items, the typed paths or the selection. folder: the
 * typed folder of :recycle, or NULL. */
bool ui_safety_run(int id, Tab *t, const wchar_t *const *items, int n, const wchar_t *folder);

#endif
