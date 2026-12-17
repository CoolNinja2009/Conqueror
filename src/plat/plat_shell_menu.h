/* plat_shell_menu.h: the system shell's own context menu for items, and its verbs run directly (see plat_base.h).
 *
 * The functions use the program's active window (the main window) as the owner, and must run on its thread. */
#ifndef CONQUEROR_PLAT_SHELL_MENU_H
#define CONQUEROR_PLAT_SHELL_MENU_H

#include "plat_base.h"

typedef enum PlatMenuResult {
    PLAT_MENU_NONE = 0,     /* the user closed the menu */
    PLAT_MENU_RAN,          /* the chosen command ran */
    PLAT_MENU_RENAME,       /* the user chose Rename: the caller does it */
    PLAT_MENU_FAILED,       /* no menu, or the command failed */
} PlatMenuResult;

/* Shows the shell's menu at the pointer and runs the command the user chooses. paths: items, all in one folder
 * (at most 512); count 0: the menu of the empty space of folder. Blocks while the menu is open. Shift held: the
 * extended commands too, as in Explorer. */
PlatMenuResult plat_shell_menu_show(const PlatChar *folder, const PlatChar *const *paths, int count);

/* Runs one verb ("properties", "openas") of the items' menu (or of the folder's menu when count is 0). */
bool plat_shell_menu_verb(const char *verb, const PlatChar *folder, const PlatChar *const *paths, int count);

/* Opens the system's share sheet for the items. False when their menu does not offer it. */
bool plat_shell_share(const PlatChar *const *paths, int count);

/* Opens the system's Properties window of one item. */
bool plat_shell_properties(const PlatChar *path);

#endif
