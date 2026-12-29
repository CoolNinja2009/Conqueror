/* pcapps.c: the model of pcapps.h. */
#include "pcapps.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat/plat.h"

/* ---- installed apps ---- */

void pc_apps_free(PcApp *a, int n) {
    for (int i = 0; i < n; i++) {
        free(a[i].id); free(a[i].name); free(a[i].version); free(a[i].publisher);
        free(a[i].folder); free(a[i].uninstall); free(a[i].program);
    }
    free(a);
}

static int by_name(const void *x, const void *y) {
    const PcApp *a = x, *b = y;
    int c = _stricmp(a->name, b->name);
    return c ? c : strcmp(a->id, b->id);
}
static int by_size(const void *x, const void *y) {
    const PcApp *a = x, *b = y;
    return a->size != b->size ? (a->size > b->size ? -1 : 1) : by_name(x, y);
}
static int by_used(const void *x, const void *y) {
    const PcApp *a = x, *b = y;
    if (a->last_used == b->last_used) return by_name(x, y);
    if (!a->last_used || !b->last_used) return a->last_used ? -1 : 1;
    return a->last_used < b->last_used ? -1 : 1;
}

void pc_apps_sort(PcApp *a, int n, PcSort by) {
    if (n > 1) qsort(a, (size_t)n, sizeof *a, by == PC_BY_NAME ? by_name : by == PC_BY_USED ? by_used : by_size);
}

static bool has(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    for (; *hay; hay++)
        if (!_strnicmp(hay, needle, n)) return true;
    return false;
}

bool pc_app_matches(const PcApp *a, const char *text) { return !text || !*text || has(a->name, text) || has(a->publisher, text); }

static bool product_code(const char *s) {   /* {8-4-4-4-12} */
    if (strlen(s) != 38 || s[0] != '{' || s[37] != '}') return false;
    for (int i = 1; i < 37; i++) {
        bool dash = i == 9 || i == 14 || i == 19 || i == 24;
        if (dash ? s[i] != '-' : !isxdigit((unsigned char)s[i])) return false;
    }
    return true;
}

static bool give(char *out, size_t cap, const char *s, size_t n) {
    if (n >= cap) return false;
    memcpy(out, s, n);
    out[n] = 0;
    return true;
}

bool pc_uninstall_split(const char *cmd, bool msi, const char *key, bool (*is_file)(const char *, void *), void *user,
                        char *exe, size_t exe_cap, char *args, size_t args_cap) {
    exe[0] = args[0] = 0;
    if (msi && key && product_code(key)) {
        snprintf(exe, exe_cap, "msiexec.exe");
        return (size_t)snprintf(args, args_cap, "/x %s", key) < args_cap;
    }
    if (!cmd) return false;
    while (*cmd == ' ') cmd++;
    const char *rest = NULL;
    if (*cmd == '"') {
        const char *e = strchr(cmd + 1, '"');
        if (!e || !give(exe, exe_cap, cmd + 1, (size_t)(e - cmd - 1)) || !is_file(exe, user)) { exe[0] = 0; return false; }
        rest = e + 1;
    } else {
        for (const char *p = cmd;; p++) {   /* the shortest part that is a file */
            if (*p && *p != ' ') continue;
            size_t n = (size_t)(p - cmd);
            if (n && give(exe, exe_cap, cmd, n)) {
                bool found = is_file(exe, user);
                if (!found && n + 4 < exe_cap && (n < 4 || _stricmp(exe + n - 4, ".exe"))) {
                    memcpy(exe + n, ".exe", 5);
                    found = is_file(exe, user);
                }
                if (found) { rest = p; break; }
            }
            if (!*p) { exe[0] = 0; return false; }
        }
    }
    while (*rest == ' ') rest++;
    return give(args, args_cap, rest, strlen(rest));
}

bool pc_folder_ok(const char *f, const char *windows) {
    if (!f || !isalpha((unsigned char)f[0]) || f[1] != ':' || !plat_is_sep((PlatChar)f[2]) || strstr(f, "..")) return false;
    size_t w = windows ? strlen(windows) : 0;
    if (w && !_strnicmp(f, windows, w) && (!f[w] || plat_is_sep((PlatChar)f[w]))) return false;
    int parts = 0;
    for (const char *p = f + 2; *p; p++) if (plat_is_sep((PlatChar)*p) && p[1] && !plat_is_sep((PlatChar)p[1])) parts++;
    return parts >= 2;
}

#define TO_UNIX(ft) ((int64_t)((ft) / 10000000ull) - 11644473600ll)

bool pc_used_parse(const wchar_t *name, const uint8_t *data, size_t n, wchar_t *path, size_t cap, int64_t *when) {
    size_t i = 0;
    if (n < 68) return false;
    for (; name[i] && i + 1 < cap; i++) {
        wchar_t c = name[i];
        if (c >= L'a' && c <= L'z') c = (wchar_t)(L'a' + (c - L'a' + 13) % 26);
        else if (c >= L'A' && c <= L'Z') c = (wchar_t)(L'A' + (c - L'A' + 13) % 26);
        path[i] = c;
    }
    path[i] = 0;
    if (name[i]) return false;
    uint64_t ft = 0;
    for (int k = 7; k >= 0; k--) ft = ft << 8 | data[60 + k];
    *when = TO_UNIX(ft);
    return *when > 0 && *when < 32503680000ll;   /* the year 3000 */
}

bool pc_app_owns(const PcApp *a, const char *path) {
    if (a->program[0] && !_stricmp(a->program, path)) return true;
    size_t n = strlen(a->folder);
    while (n && plat_is_sep((PlatChar)a->folder[n - 1])) n--;
    return n > 3 && !_strnicmp(a->folder, path, n) && plat_is_sep((PlatChar)path[n]);
}

/* ---- startup apps ---- */

void pc_starts_free(PcStart *s, int n) {
    for (int i = 0; i < n; i++) { free(s[i].key); free(s[i].name); free(s[i].command); }
    free(s);
}

static int start_cmp(const void *x, const void *y) {
    const PcStart *a = x, *b = y;
    int c = _stricmp(a->name, b->name);
    return c ? c : (int)a->kind - (int)b->kind;
}
void pc_starts_sort(PcStart *s, int n) { if (n > 1) qsort(s, (size_t)n, sizeof *s, start_cmp); }

const char *pc_start_place(PcStartKind k) {
    switch (k) {
    case PC_START_USER: return "Registry, only for you";
    case PC_START_PC: case PC_START_PC32: return "Registry, for all users";
    case PC_START_FOLDER: return "Startup folder, only for you";
    default: return "Startup folder, for all users";
    }
}

bool pc_start_on(const uint8_t *data, size_t n) { return n < 1 || !(data[0] & 1); }

void pc_start_bytes(bool on, uint64_t now, uint8_t out[12]) {
    memset(out, 0, 12);
    out[0] = on ? 2 : 3;
    for (int k = 0; !on && k < 8; k++) out[4 + k] = (uint8_t)(now >> (8 * k));
}

/* ---- the disk files of WSL and Docker ---- */

void pc_disks_free(PcDisk *d, int n) {
    for (int i = 0; i < n; i++) { free(d[i].name); free(d[i].path); }
    free(d);
}

const char *pc_disk_help(bool docker) {
    return docker ? "This file grows and doesn't shrink by itself. Remove unused images and build cache in Docker first. Volumes can hold your data."
                  : "This file grows and doesn't shrink by itself. To get the space back, export the distribution and import it again. "
                    "Test the exported file before you remove anything.";
}
const char *pc_disk_url(bool docker) {
    return docker ? "https://docs.docker.com/engine/manage-resources/pruning/" : "https://learn.microsoft.com/windows/wsl/basic-commands";
}
