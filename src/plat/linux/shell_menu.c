/* shell_menu.c: verbs of items (plat_shell_menu.h). Linux has no menu of the system for files: Conqueror's own menu has
 * the commands, so plat_shell_menu_show reports that there is none. */
#include "desktop.h"

#include "../plat_shell_menu.h"

PlatMenuResult plat_shell_menu_show(const PlatChar *folder, const PlatChar *const *paths, int count) {
    (void)folder; (void)paths; (void)count;
    return PLAT_MENU_FAILED;
}

/* Unmounts the volume, and turns the power of a removable disk off. */
static bool eject(const char *path) {
    LxMount m;
    char prog[PATH_MAX];
    if (!lx_mount_at(path, &m) || strcmp(m.path, path) || !strcmp(path, "/")) return px_fail(PLAT_ERR_INVALID_PARAMETER);
    if (!strncmp(m.source, "/dev/", 5) && px_find_program("udisksctl", prog, sizeof prog)) {
        char *v[] = { prog, (char *)"unmount", (char *)"--no-user-interaction", (char *)"-b", m.source, NULL };
        if (px_run(v, NULL, 60000)) return px_fail(PLAT_ERR_ACCESS_DENIED);
        char disk[1024], dev[1100];
        if (lx_disk_dir(&m, disk, sizeof disk) && strrchr(disk, '/')) {
            snprintf(dev, sizeof dev, "/dev/%s", strrchr(disk, '/') + 1);
            char *o[] = { prog, (char *)"power-off", (char *)"--no-user-interaction", (char *)"-b", dev, NULL };
            px_run(o, NULL, 30000);                     /* a disk with one more mounted volume keeps its power */
        }
        return true;
    }
    if (px_find_program("gio", prog, sizeof prog)) {
        char *v[] = { prog, (char *)"mount", (char *)"-u", (char *)(uintptr_t)path, NULL };
        if (px_run(v, NULL, 60000) == 0) return true;
    }
    return px_fail(PLAT_ERR_ACCESS_DENIED);
}

bool plat_shell_menu_verb(const char *verb, const PlatChar *folder, const PlatChar *const *paths, int count) {
    char *p = px_u8(count > 0 ? paths[0] : folder);
    bool ok = false;
    if (p && !strcmp(verb, "eject")) {
        size_t n = strlen(p);
        while (n > 1 && p[n - 1] == '/') p[--n] = 0;
        ok = eject(p);
    } else if (p && !strcmp(verb, "open")) ok = lx_open(p, NULL);
    else px_fail(PLAT_ERR_NOT_SUPPORTED);
    PlatErr e = plat_last_error();
    free(p);
    plat_set_last_error(e);
    return ok;
}
bool plat_shell_share(const PlatChar *const *paths, int count) { (void)paths; (void)count; return px_fail(PLAT_ERR_NOT_SUPPORTED); }
bool plat_shell_properties(const PlatChar *path) { (void)path; return px_fail(PLAT_ERR_NOT_SUPPORTED); }
