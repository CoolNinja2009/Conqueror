/* mediatools.c: see mediatools.h. */
#include "mediatools.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32

#include "db.h"
#include "mediaget.h"
#include "plat/plat.h"
#include "plat/plat_file.h"
#include "plat/plat_spare.h"
#include "portable.h"
#include "util.h"

static bool own;
static MediaPackage list[MEDIA_PACKAGES];
#ifdef CONQUEROR_DEV_TOOLS
static wchar_t sample[16];                  /* CONQUEROR_MEDIA_SAMPLE: one state for a capture */
#endif

bool media_tools_installed(void) {
    wchar_t exe[PLAT_PATH_MAX], dir[PLAT_PATH_MAX];
    if (portable_on() || portable_env() || !plat_reg_string(PLAT_REG_USER, L"Software\\Conqueror", L"InstallLocation", false, dir, countof(dir))) return false;
    if (plat_exe_path(exe, countof(exe)) <= 0) return false;
    size_t n = wcslen(dir);
    while (n && dir[n - 1] == PLAT_SEP) dir[--n] = 0;
    wchar_t *name = wcsrchr(exe, PLAT_SEP);
    if (!name) return false;
    *name = 0;
    return n && !plat_path_cmp(exe, dir);
}

void media_tools_init(void (*wake)(void)) {
    wchar_t exe[PLAT_PATH_MAX], app[PLAT_PATH_MAX], dir[PLAT_PATH_MAX], folder[PLAT_PATH_MAX];
    own = media_tools_installed() && !plat_test_run();
    memcpy(list, media_packages, sizeof list);
#ifdef CONQUEROR_DEV_TOOLS                  /* tools/test_media.py: a server on this PC for this copy, and a made-up state */
    static char urls[MEDIA_PACKAGES][400];
    wchar_t w[300];
    char root[300];
    if (plat_env_get(L"CONQUEROR_MEDIA_ROOT", w, countof(w)) > 0 && u8_from_w(root, sizeof root, w, -1) > 0) {
        own = true;
        for (int i = 0; i < MEDIA_PACKAGES; i++) {
            const char *name = strrchr(list[i].url, '/');
            snprintf(urls[i], sizeof urls[i], "%s%s", root, name ? name : "");
            list[i].url = urls[i];
        }
    }
    if (plat_env_get(L"CONQUEROR_MEDIA_SAMPLE", sample, countof(sample)) <= 0) sample[0] = 0;
    if (sample[0]) { own = false; return; }
#endif
    db_state_dir(dir, countof(dir));
    own = own && plat_exe_path(exe, countof(exe)) > 0 && path_parent(exe, app, countof(app)) && path_join(folder, countof(folder), dir, L"media");
    if (own) mediaget_init(&(MediaConfig){ .app = app, .folder = folder, .agent = "Conqueror/" CONQUEROR_VERSION, .list = list, .count = MEDIA_PACKAGES, .wake = wake });
}

static void state(MediaInfo *i) {
#ifdef CONQUEROR_DEV_TOOLS
    static const struct { const wchar_t *word; MediaInfo info; } made[] = {
        { L"checking", { MEDIA_CHECKING } }, { L"loading", { MEDIA_LOADING, "ffmpeg", 12u << 20, 40u << 20 } }, { L"unpacking", { MEDIA_UNPACKING, "mpv" } },
        { L"ready", { MEDIA_READY } }, { L"metered", { MEDIA_METERED, "ffmpeg" } }, { L"in-use", { MEDIA_IN_USE, "ffmpeg" } },
        { L"no-answer", { MEDIA_NO_ANSWER, "ffmpeg" } }, { L"bad-file", { MEDIA_BAD_FILE, "ffmpeg" } }, { L"wrong-file", { MEDIA_BAD_FILE } },
        { L"no-space", { MEDIA_NO_SPACE, "mpv" } }, { L"no-rights", { MEDIA_NO_RIGHTS, "ffmpeg" } }, { L"not-unpacked", { MEDIA_NOT_UNPACKED, "ffmpeg" } },
    };
    for (int k = 0; sample[0] && k < countof(made); k++) if (!wcscmp(made[k].word, sample)) { *i = made[k].info; return; }
#endif
    mediaget_get(i);
}

bool media_tools_here(void) {
#ifdef CONQUEROR_DEV_TOOLS
    if (sample[0]) return true;
#endif
    return own;
}
void media_tools_start(bool asked) { if (own) mediaget_start(asked); }
void media_tools_use_file(const wchar_t *path) { if (own) mediaget_use_file(path); }
void media_tools_quit(void) { if (own) mediaget_quit(); }

bool media_tools_arrived(void) {
    static MediaState last;
    if (!own) return false;
    MediaInfo i;
    mediaget_get(&i);
    /* also after one package: IN_USE or a failure of the other one */
    bool now = mediaget_ended(i.state) && last != i.state && last != MEDIA_IDLE;
    last = i.state;
    return now;
}

static bool failure(MediaState s) { return s >= MEDIA_METERED && s != MEDIA_IN_USE; }
static const char *tool(const char *name) { return name && !strcmp(name, "mpv") ? "libmpv" : "ffmpeg"; }

static const MediaPackage *package(const char *name) {
    for (int i = 0; i < MEDIA_PACKAGES; i++) if (name && !strcmp(name, media_packages[i].name)) return &media_packages[i];
    return NULL;
}

const char *media_tools_text(char *out, int cap, bool *file) {
    MediaInfo i;
    char a[32], b[32];
    size_t n = (size_t)cap;
    state(&i);
    *file = failure(i.state);
    switch (i.state) {
    case MEDIA_LOADING:
        fmt_size(a, sizeof a, i.done);
        fmt_size(b, sizeof b, i.total);
        snprintf(out, n, "Downloading %s: %s of %s", tool(i.name), a, b);
        return NULL;
    case MEDIA_UNPACKING: snprintf(out, n, "Unpacking %s\xE2\x80\xA6", tool(i.name)); return NULL;
    case MEDIA_READY: snprintf(out, n, "Ready. They make thumbnails, play videos and export edits."); return "Check again";
    case MEDIA_METERED: {
        const MediaPackage *p = package(i.name);
        fmt_size(a, sizeof a, p ? p->size : 0);
        snprintf(out, n, "Your connection has a data limit. %s needs a download of %s.", tool(i.name), a);
        return "Download";
    }
    case MEDIA_IN_USE: snprintf(out, n, "A new %s is ready. Conqueror uses it from the next start.", tool(i.name)); return NULL;
    case MEDIA_NO_ANSWER: snprintf(out, n, "Couldn't get %s from GitHub. Check your internet connection.", tool(i.name)); return "Try again";
    case MEDIA_BAD_FILE:
        snprintf(out, n, i.name ? "The download was damaged, so it was deleted." : "This file isn't a package for this version of Conqueror.");
        return "Try again";
    case MEDIA_NO_SPACE: snprintf(out, n, "There isn't enough space for %s on this drive.", tool(i.name)); return "Try again";
    case MEDIA_NO_RIGHTS: snprintf(out, n, "Conqueror can't write to its own folder."); return "Try again";
    case MEDIA_NOT_UNPACKED: snprintf(out, n, "Couldn't unpack %s. An antivirus program can cause this.", tool(i.name)); return "Try again";
    default: snprintf(out, n, "Looking for the video tools\xE2\x80\xA6"); return NULL;
    }
}

static bool has_player(void) {
    wchar_t exe[PLAT_PATH_MAX], dir[PLAT_PATH_MAX], player[PLAT_PATH_MAX];
    return plat_exe_path(exe, countof(exe)) > 0 && path_parent(exe, dir, countof(dir)) && path_join(player, countof(player), dir, L"ConquerorPlayer" PLAT_EXE) &&
           plat_attrs(player) != PLAT_ATTR_INVALID;
}

bool media_tools_waiting(bool player, char *out, int cap) {
    if (!media_tools_here() || (player && !has_player())) return false;
    MediaInfo i;
    state(&i);
    if (i.state == MEDIA_READY || i.state == MEDIA_IN_USE) return false;
    char text[200];
    bool file;
    bool stopped = media_tools_text(text, sizeof text, &file) != NULL;
    snprintf(out, (size_t)cap, stopped ? "The video tools are missing. %s See Settings > About." : "Conqueror gets its video tools now. %s", text);
    return true;
}

bool media_tools_failed(void) {
    MediaInfo i;
    state(&i);
    return media_tools_here() && failure(i.state);
}

int media_tools_run(void) {
    media_tools_init(NULL);
    if (!own) return 0;
    MediaInfo i;
    if (plat_spare_told_to_quit()) return 1;      /* makes the window first */
    mediaget_start(false);
    do {
        plat_sleep(50);
        mediaget_get(&i);
    } while (!mediaget_ended(i.state) && !plat_spare_told_to_quit());       /* an update or the uninstaller needs the program file */
    mediaget_quit();
    return i.state != MEDIA_READY;
}

#else   /* the packages of the system bring ffmpeg and libmpv */

bool media_tools_installed(void) { return false; }
void media_tools_init(void (*wake)(void)) { (void)wake; }
bool media_tools_here(void) { return false; }
void media_tools_start(bool asked) { (void)asked; }
void media_tools_use_file(const wchar_t *path) { (void)path; }
void media_tools_quit(void) {}
bool media_tools_arrived(void) { return false; }
const char *media_tools_text(char *out, int cap, bool *file) { if (cap > 0) out[0] = 0; *file = false; return NULL; }
bool media_tools_waiting(bool player, char *out, int cap) { (void)player; (void)out; (void)cap; return false; }
bool media_tools_failed(void) { return false; }
int media_tools_run(void) { return 0; }

#endif
