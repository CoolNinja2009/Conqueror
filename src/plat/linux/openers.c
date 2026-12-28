/* openers.c: the apps of "Always open with" on Linux (plat_openers.h), from the .desktop files (apps.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../plat_apps.h"
#include "../plat_openers.h"
#include "desktop.h"

/* The PNG file of the icon in the usual places. An SVG icon gives "". */
static void icon_of(const char *id, char *out, size_t cap) {
    static const char *const dirs[] = { "/usr/share/icons/hicolor/48x48/apps", "/usr/share/icons/hicolor/64x64/apps",
        "/usr/share/icons/hicolor/128x128/apps", "/usr/share/icons/hicolor/256x256/apps", "/usr/share/icons/hicolor/32x32/apps",
        "/var/lib/flatpak/exports/share/icons/hicolor/128x128/apps", "/usr/share/pixmaps" };
    LxApp a;
    out[0] = 0;
    if (!lx_app_read(id, &a) || !a.icon[0]) return;
    if (a.icon[0] == '/') {
        size_t k = strlen(a.icon);
        if (k > 4 && !strcmp(a.icon + k - 4, ".png")) snprintf(out, cap, "%s", a.icon);
        return;
    }
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++) {
        snprintf(out, cap, "%s/%s.png", dirs[i], a.icon);
        if (!access(out, R_OK)) return;
    }
    out[0] = 0;
}

int plat_openers(const PlatChar *path, PlatOpener **out) {
    char mime[160] = "", text[160];
    PlatApp *a = NULL;
    *out = NULL;
    plat_item_type(path, mime, sizeof mime, text, sizeof text);
    int n = plat_apps_for(mime, true, &a, NULL);
    PlatOpener *v = n > 0 ? calloc((size_t)n, sizeof *v) : NULL;
    for (int i = 0; v && i < n; i++) {
        snprintf(v[i].id, sizeof v[i].id, "%s", a[i].id);
        snprintf(v[i].name, sizeof v[i].name, "%s", a[i].name);
        if (i < 200) icon_of(a[i].id, v[i].icon, sizeof v[i].icon);
    }
    free(a);
    *out = v;
    return v ? n : 0;
}

bool plat_opener_open(const char *id, const char *name, const PlatChar *path) { (void)name; return plat_app_open(id, &path, 1); }
