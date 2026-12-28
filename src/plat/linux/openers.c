/* openers.c: the apps of "Always open with" on Linux (plat_openers.h), from the .desktop files (apps.c). */
#include <stdio.h>
#include <stdlib.h>

#include "../plat_apps.h"
#include "../plat_openers.h"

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
    }
    free(a);
    *out = v;
    return v ? n : 0;
}

bool plat_opener_open(const char *id, const PlatChar *path) { return plat_app_open(id, &path, 1); }
