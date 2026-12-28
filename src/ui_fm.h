/* ui_fm.h: Conqueror as the default file manager, the Conqueror side (docs/plans/m14-default-fm.md).
 *
 * The commands :fm on [all], :fm off [all] and :explorer [folder], the Default file manager card of Settings, the
 * start of the background helper ConquerorOpen.exe, and the folder that the dialog jump uses. The registry work is
 * in src/plat/win/fm.c and in the helper. */
#ifndef CONQUEROR_UI_FM_H
#define CONQUEROR_UI_FM_H

#include <stdbool.h>
#include <wchar.h>

typedef struct Tab Tab;

/* Runs UC_FM_ON, UC_FM_OFF or UC_EXPLORER. all: every user of the PC (asks for an administrator). path: the folder
 * for UC_EXPLORER. */
bool ui_fm_run(int id, bool all, const wchar_t *path);

/* Once, after the first frame: starts the helper when an option is on, and tells the user when Windows reset the
 * setting. */
void ui_fm_start(void);
/* Each frame: the folder of the active tab goes to the shared memory when it changes (for the dialog jump), and a
 * late "Show in folder" item is selected (see ui_fm_expect_select). True when the window must come to the front. */
bool ui_fm_tick(void);
/* A window that the launcher started with --fm <folder>: for 12 s, take the items that a "Show in folder" gives the
 * launcher after the start (plat_fm_take_select), and select them in the active tab. */
void ui_fm_expect_select(const wchar_t *folder);

/* The Default file manager card of Settings (ui_settings.c draws the rows; these give the values). */
typedef enum UiFmState { UI_FM_OFF, UI_FM_ON, UI_FM_RESET } UiFmState;
UiFmState ui_fm_state(bool all);
/* The options of the helper: 0 the Explorer watch (Win+E), 1 the tray icon, 2 the dialog jump (Ctrl+G). */
bool ui_fm_option(int o);
/* The Open and Save dialogs of other apps (plat/plat_dialogs.h). ui_dialogs_card draws the rows of Settings after the
 * switch: the programs that keep the dialogs of Windows. */
UiFmState ui_dialogs_state(void);
bool ui_dialogs_possible(void);
void ui_dialogs_set(bool on);
bool ui_dialogs_on(void);       /* the one switch: other apps, or only Conqueror where other apps can't use it */
void ui_dialogs_use(bool on);   /* sets both: other apps and Conqueror itself */
int ui_dialogs_apps(const wchar_t **exe, bool *failed, int max);
void ui_dialogs_exclude(const wchar_t *exe, bool on);
void ui_fm_set_option(int o, bool on);

/* File Explorer (docs/plans/m26-explorer-relief.md, Windows). keep: KeepMode of explorerkeep.h. drives: PlatFmDrives. */
int  ui_fm_keep(void);
int  ui_fm_keep_limit(void);                 /* in MB */
int  ui_fm_drives(void);
void ui_fm_set_keep(int mode);
void ui_fm_set_keep_limit(int mb);
void ui_fm_set_drives(int what);
int  ui_fm_explorer_mb(void);                /* the memory that it uses now, 0: not known */
/* Looks if it is a safe time and restarts it, on a worker. A toast tells the end. */
bool ui_fm_explorer_restart(void);
bool ui_fm_explorer_restarts(void);

#endif
