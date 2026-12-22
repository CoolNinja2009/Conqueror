/* plat_dialogs.h: Conqueror for the Open and Save dialogs of other apps (docs/plans/m18-file-dialogs.md, section 8).
 *
 * The setting writes the class keys of the two dialogs of Windows for this user, so that COM loads ConquerorDialog.dll.
 * Before it writes, it saves the earlier values. plat_dialogs_undo puts them back exactly. (Windows:
 * HKCU\Software\Classes\CLSID and its WOW6432Node. The saved copy is in HKCU\Software\Conqueror\Dialogs\Saved.) */
#ifndef CONQUEROR_PLAT_DIALOGS_H
#define CONQUEROR_PLAT_DIALOGS_H

#include "plat_base.h"

typedef enum PlatDialogsState {
    PLAT_DIALOGS_OFF,        /* not set */
    PLAT_DIALOGS_ON,         /* set, and the values name a DLL that exists */
    PLAT_DIALOGS_RESET       /* set, but a value or its DLL is gone or changed */
} PlatDialogsState;

/* For the tests: use the keys under HKCU\<root>. NULL goes back to the real keys. */
void plat_dialogs_test_root(const PlatChar *root);

PlatDialogsState plat_dialogs_state(void);
/* Registers the DLLs of this version, which are next to the running program. The 32-bit DLL is optional: without it,
 * 32-bit apps keep the dialog of Windows. */
PlatErr plat_dialogs_set(void);
PlatErr plat_dialogs_undo(void);
/* At start: when the setting is on but it names an old or a missing DLL, registers the DLL of this version, or undoes
 * the setting when there is no DLL. Deletes the DLLs of earlier versions that no program uses. */
void plat_dialogs_repair(void);
/* True when the DLL of this version is next to the running program. */
bool plat_dialogs_available(void);

/* The programs that keep the dialog of Windows: the user put them on the list, or the picker failed in them twice. The
 * callback gets the full path. */
typedef void (*PlatDialogsApp)(void *ctx, const PlatChar *exe, bool failed);
void    plat_dialogs_apps(PlatDialogsApp fn, void *ctx);
PlatErr plat_dialogs_exclude(const PlatChar *exe, bool on);

#endif
