/* launch.c: opens an item with its application (plat_launch.h). */
#include "desktop.h"

#include "../plat_launch.h"

bool plat_launch_open(const PlatChar *path, const PlatChar *dir) {
    char *p = px_u8(path), *d = px_u8(dir);
    bool ok = p && lx_open(p, d);
    PlatErr e = plat_last_error();
    free(p);
    free(d);
    plat_set_last_error(e);
    return ok;
}

bool plat_launch_in_terminal(const PlatChar *program) {
    char *p = px_u8(program);
    bool window = p && lx_app_runs(p);
    free(p);
    return !window;
}
