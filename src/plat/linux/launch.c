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

bool plat_launch_edit(const PlatChar *path) { return plat_launch_open(path, NULL); }

bool plat_power_off(void) {
    char prog[PATH_MAX];
    char *argv[] = { prog, "poweroff", NULL };
    return (px_find_program("loginctl", prog, sizeof prog) || px_find_program("systemctl", prog, sizeof prog)) && lx_start(argv, NULL, false);
}

bool plat_launch_in_terminal(const PlatChar *program) {
    char *p = px_u8(program);
    bool window = p && lx_app_runs(p);
    free(p);
    return !window;
}

bool plat_launch_install_command(PlatTool tool, PlatChar *out, int cap) {
    static const struct { const char *prog, *line; } P[] = {
        { "pacman", "pacman -S" }, { "apt", "apt install" }, { "dnf", "dnf install" }, { "zypper", "zypper install" }, { "apk", "apk add" },
        { "xbps-install", "xbps-install -S" }, { "emerge", "emerge --ask" }, { "eopkg", "eopkg install" },
    };
    static const char *const name[] = { "mpv", "vlc", "aria2", "yt-dlp" };
    char prog[PATH_MAX];
    const char *root = px_find_program("sudo", prog, sizeof prog) ? "sudo " : px_find_program("doas", prog, sizeof prog) ? "doas " : NULL;
    for (size_t i = 0; root && i < sizeof P / sizeof P[0]; i++) {
        if (!px_find_program(P[i].prog, prog, sizeof prog)) continue;
        int n = swprintf(out, (size_t)cap, L"/bin/sh -c \"echo '%hs%hs %hs'; %hs%hs %hs; r=$?; echo 'Press Enter to close this window.'; read x; exit $r\"",
                         root, P[i].line, name[tool], root, P[i].line, name[tool]);
        return n > 0;
    }
    return px_fail(PLAT_ERR_FILE_NOT_FOUND);
}

/* The package managers above install the newest version that the system has, also when an older one is there. */
bool plat_launch_update_command(PlatTool tool, PlatChar *out, int cap) { return plat_launch_install_command(tool, out, cap); }
