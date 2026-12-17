/* shell_menu.c: the Windows shell's own context menu ("Show more options"), and its verbs run directly
 * (Properties, Open with). The menu itself is in the platform layer (plat_shell_menu.h). Rename is ours: the
 * shell's rename needs an Explorer view, so that verb comes back to the caller. */
#include "app.h"

#include "plat/plat.h"
#include "plat/plat_shell_menu.h"

ShellMenuResult shell_menu_show(const wchar_t *folder, const wchar_t *const *paths, int count) {
    switch (plat_shell_menu_show(folder, paths, count)) {
    case PLAT_MENU_NONE: return SHELL_MENU_NONE;
    case PLAT_MENU_RAN: return SHELL_MENU_RAN;
    case PLAT_MENU_RENAME: return SHELL_MENU_RENAME;
    default: return SHELL_MENU_FAILED;
    }
}

bool shell_verb(const char *verb, const wchar_t *folder, const wchar_t *const *paths, int count) {
    return plat_shell_menu_verb(verb, folder, paths, count);
}

bool shell_share(const wchar_t *const *paths, int count) { return plat_shell_share(paths, count); }

/* Whether this Windows has the share sheet's menu handler at all (Windows 10 1803 and later). */
bool shell_can_share(void) {
    static int known = -1;
    if (known < 0)
        known = plat_reg_key_exists(PLAT_REG_CLASSES,
                                    L"AllFilesystemObjects\\shellex\\ContextMenuHandlers\\ModernSharing") ? 1 : 0;
    return known == 1;
}

bool shell_properties(const wchar_t *path) { return plat_shell_properties(path); }
