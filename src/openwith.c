/* openwith.c: the saved apps of "Always open with" (openwith.h). A value is the id, a line break and the name. */
#include <stdio.h>
#include <string.h>

#include "db.h"
#include "openwith.h"
#include "player.h"
#include "quick.h"
#include "util.h"
#include "watch.h"
#include "plat/plat.h"

bool openwith_ts_ok(const wchar_t *path) {
    const wchar_t *ext = wcsrchr(path, L'.');
    if (!ext || _wcsicmp(ext, L".ts")) return true;
    wchar_t api[2048];
    path_for_api(api, (int)(sizeof api / sizeof *api), path);
    PlatFile *f = plat_file_open(api, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return false;
    /* a transport stream has the sync byte 0x47 at the start of each packet of 188 bytes */
    unsigned char b[189];
    uint32_t got = 0;
    bool ok = plat_file_read(f, b, sizeof b, &got) && got == sizeof b && b[0] == 0x47 && b[188] == 0x47;
    plat_file_close(f);
    return ok;
}

bool openwith_media(const wchar_t *path, char *ext, int cap) {
    const wchar_t *dot = path ? wcsrchr(path, L'.') : NULL;
    if (!dot || wcschr(dot, L'/') || wcschr(dot, PLAT_SEP)) return false;
    char e[8];
    int n = 0;
    for (const wchar_t *p = dot + 1; *p; p++) {
        if (n + 1 >= (int)sizeof e || *p > 127) return false;
        e[n++] = (char)(*p >= L'A' && *p <= L'Z' ? *p + 32 : *p);
    }
    e[n] = 0;
    if (!n || !(watch_is_video(e, n) || player_is_audio(path) || quick_is_image(path))) return false;
    if (ext) snprintf(ext, (size_t)cap, "%s", e);
    return true;
}

static bool key_of(const wchar_t *path, char *key, int cap) {
    char e[8];
    if (!openwith_media(path, e, sizeof e)) return false;
    snprintf(key, (size_t)cap, "open.always.%s", e);
    return true;
}

bool openwith_get(const wchar_t *path, OpenChoice *out) {
    char key[32], v[sizeof out->id + sizeof out->name + 2];
    if (!key_of(path, key, sizeof key) || !db_get_text(key, v, sizeof v)) return false;
    char *nl = strchr(v, '\n');
    if (!nl || nl == v || (size_t)(nl - v) >= sizeof out->id) return false;
    *nl = 0;
    snprintf(out->id, sizeof out->id, "%s", v);
    snprintf(out->name, sizeof out->name, "%.*s", (int)sizeof out->name - 1, nl + 1);
    return true;
}

bool openwith_set(const wchar_t *path, const char *id, const char *name) {
    OpenChoice c;
    char key[32], v[sizeof c.id + sizeof c.name + 2];
    if (!key_of(path, key, sizeof key) || !id[0] || strchr(id, '\n') || strlen(id) >= sizeof c.id || strlen(name) >= sizeof c.name) return false;
    snprintf(v, sizeof v, "%s\n%s", id, name);
    db_set_text(key, v);
    return true;
}

void openwith_clear(const wchar_t *path) {
    char key[32];
    if (key_of(path, key, sizeof key)) db_unset(key);
}
