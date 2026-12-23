/* known.c: the known folders (plat_paths.h): xdg-user-dirs and the XDG base folders. */
#include "linux.h"

#include "../plat_paths.h"

/* A folder of user-dirs.dirs: XDG_DOWNLOAD_DIR="$HOME/Downloads". */
static bool user_dir(const char *key, char *out, size_t cap) {
    char p[PATH_MAX], b[PATH_MAX], line[PATH_MAX + 64];
    px_xdg("XDG_CONFIG_HOME", ".config", b, sizeof b - 20);
    snprintf(p, sizeof p, "%s/user-dirs.dirs", b);
    FILE *f = fopen(p, "re");
    bool ok = false;
    size_t n = strlen(key);
    if (!f) return false;
    while (!ok && fgets(line, sizeof line, f)) {
        char *s = line + strspn(line, " \t");
        if (strncmp(s, key, n) || s[n] != '=' || s[n + 1] != '"') continue;
        s += n + 2;
        char *e = strrchr(s, '"');
        if (!e) continue;
        *e = 0;
        if (!strncmp(s, "$HOME", 5)) snprintf(out, cap, "%s%s", px_home(), s + 5);
        else if (s[0] == '/') snprintf(out, cap, "%s", s);
        else continue;
        n = strlen(out);
        while (n > 1 && out[n - 1] == '/') out[--n] = 0;
        ok = strcmp(out, px_home()) != 0;              /* the home folder means: there is none */
        break;
    }
    fclose(f);
    return ok;
}

PlatChar *plat_known_folder(PlatKnownFolder folder, uint32_t flags) {
    static const struct { const char *key, *name; } U[] = {
        [PLAT_FOLDER_DESKTOP] = { "XDG_DESKTOP_DIR", "Desktop" }, [PLAT_FOLDER_DOWNLOADS] = { "XDG_DOWNLOAD_DIR", "Downloads" },
        [PLAT_FOLDER_DOCUMENTS] = { "XDG_DOCUMENTS_DIR", "Documents" }, [PLAT_FOLDER_PICTURES] = { "XDG_PICTURES_DIR", "Pictures" },
        [PLAT_FOLDER_MUSIC] = { "XDG_MUSIC_DIR", "Music" }, [PLAT_FOLDER_VIDEOS] = { "XDG_VIDEOS_DIR", "Videos" },
    };
    char b[PATH_MAX];
    struct stat st;
    if (folder == PLAT_FOLDER_LOCAL_APPDATA) px_xdg("XDG_STATE_HOME", ".local/state", b, sizeof b);
    else if (folder == PLAT_FOLDER_CACHE) px_xdg("XDG_CACHE_HOME", ".cache", b, sizeof b);
    else if (folder == PLAT_FOLDER_RECENT || folder == PLAT_FOLDER_PROGRAM_FILES) return NULL;
    else if ((flags & PLAT_KNOWN_DEFAULT_PATH) || !user_dir(U[folder].key, b, sizeof b)) snprintf(b, sizeof b, "%s/%s", px_home(), U[folder].name);
    if (!(flags & PLAT_KNOWN_DONT_VERIFY) && (stat(b, &st) || !S_ISDIR(st.st_mode))) {
        /* the base folders are made at the first use, with the mode of the XDG specification */
        if ((folder != PLAT_FOLDER_LOCAL_APPDATA && folder != PLAT_FOLDER_CACHE) || px_make_dirs(b, 0700)) return NULL;
    }
    return px_wide(b);
}
