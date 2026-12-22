/* shell.c: type names, type icons, programs and the file dialog (plat_shell.h). The pictures are Conqueror's own
 * (typeicon.c), so a type looks the same on each desktop. */
#include "desktop.h"
#include "image.h"

#include "../plat_fileop.h"
#include "../plat_shell.h"

#include <fnmatch.h>

void plat_shell_icons_init(void) {}

static bool starts(const char *s, const char *with) { return !strncmp(s, with, strlen(with)); }

static LxKind kind_of(const char *m) {
    static const struct { const char *part; LxKind kind; } T[] = {
        { "application/pdf", LX_PDF }, { "postscript", LX_PDF }, { "epub", LX_DOCUMENT }, { "spreadsheet", LX_SHEET }, { "ms-excel", LX_SHEET }, { "text/csv", LX_SHEET },
        { "presentation", LX_SLIDES }, { "powerpoint", LX_SLIDES }, { "wordprocessing", LX_DOCUMENT }, { "msword", LX_DOCUMENT }, { "opendocument.text", LX_DOCUMENT },
        { "application/rtf", LX_DOCUMENT }, { "text/rtf", LX_DOCUMENT }, { "text/html", LX_WEB }, { "xhtml", LX_WEB }, { "x-mswinurl", LX_LINK }, { "x-desktop", LX_LINK },
        { "font", LX_FONT }, { "x-cd-image", LX_DISC }, { "iso9660", LX_DISC }, { "raw-disk", LX_DISC }, { "disk-image", LX_DISC }, { "x-virtualbox", LX_DISC }, { "x-qemu", LX_DISC },
        { "x-rpm", LX_PACKAGE }, { "debian", LX_PACKAGE }, { "x-deb", LX_PACKAGE }, { "flatpak", LX_PACKAGE }, { "snap", LX_PACKAGE }, { "appimage", LX_PROGRAM }, { "x-msi", LX_PACKAGE },
        { "android.package", LX_PACKAGE }, { "x-executable", LX_PROGRAM }, { "x-pie-executable", LX_PROGRAM }, { "x-sharedlib", LX_PROGRAM }, { "portable-executable", LX_PROGRAM },
        { "x-msdownload", LX_PROGRAM }, { "x-ms-dos", LX_PROGRAM }, { "zip", LX_ARCHIVE }, { "compress", LX_ARCHIVE }, { "x-tar", LX_ARCHIVE }, { "x-7z", LX_ARCHIVE }, { "rar", LX_ARCHIVE },
        { "x-xz", LX_ARCHIVE }, { "zstd", LX_ARCHIVE }, { "x-cpio", LX_ARCHIVE }, { "x-archive", LX_ARCHIVE }, { "x-lz", LX_ARCHIVE }, { "java-archive", LX_ARCHIVE },
        { "json", LX_CODE }, { "javascript", LX_CODE }, { "x-shellscript", LX_CODE }, { "xml", LX_CODE }, { "yaml", LX_CODE }, { "toml", LX_CODE }, { "x-python", LX_CODE }, { "x-php", LX_CODE },
        { "x-perl", LX_CODE }, { "x-ruby", LX_CODE }, { "sql", LX_CODE }, { "text/x-", LX_CODE }, { "text/rust", LX_CODE }, { "text/css", LX_CODE }, { "text/vnd.trolltech", LX_CODE } };
    if (starts(m, "image/")) return LX_IMAGE;
    if (starts(m, "audio/")) return LX_AUDIO;
    if (starts(m, "video/")) return LX_VIDEO;
    if (starts(m, "inode/directory")) return LX_FOLDER;
    if (!strcmp(m, "text/plain") || !strcmp(m, "text/markdown") || !strcmp(m, "text/x-log") || !strcmp(m, "text/x-readme")) return LX_TEXT;
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) if (strstr(m, T[i].part)) return T[i].kind;
    return starts(m, "text/") ? LX_TEXT : LX_FILE;
}

int plat_shell_type_info(const PlatChar *name, bool folder, PlatChar *type_name, int cap) {
    char *n = px_u8(name), text[128] = "";
    if (cap > 0) type_name[0] = 0;
    if (!n) return -1;
    const char *mime = lx_mime(n, NULL, folder);
    if (!strcmp(mime, "application/octet-stream")) { free(n); return LX_FILE; }     /* the caller makes "EXT File" */
    lx_mime_text(mime, text, sizeof text);
    if (text[0] >= 'a' && text[0] <= 'z') text[0] = (char)(text[0] - 32);
    px_wide_into(type_name, cap, text);
    free(n);
    return kind_of(mime);
}

bool plat_shell_item(const PlatChar *path, PlatChar *name, int cap, int *icon) {
    PxPath p;
    struct stat st;
    if (name && cap > 0) name[0] = 0;
    if (icon) *icon = -1;
    if (!px_path(&p, path)) return false;
    bool ok = stat(p.s, &st) == 0;
    if (!ok) px_errno();
    size_t k = strlen(p.s);
    while (k > 1 && p.s[k - 1] == '/') p.s[--k] = 0;
    LxMount m;
    bool root = ok && S_ISDIR(st.st_mode) && lx_mount_at(p.s, &m) && !strcmp(m.path, p.s);
    const char *leaf = strrchr(p.s, '/');
    leaf = leaf && leaf[1] ? leaf + 1 : p.s;
    if (ok && icon) {
        if (root) {
            PlatDriveType t = plat_drive_type(path);
            *icon = t == PLAT_DRIVE_REMOTE ? LX_NETWORK : t == PLAT_DRIVE_REMOVABLE ? LX_USB : t == PLAT_DRIVE_CDROM ? LX_DISC : LX_DRIVE;
        } else *icon = kind_of(lx_mime(leaf, p.s, S_ISDIR(st.st_mode)));
    }
    if (ok && name) {
        if (root && lx_label(&m, name, cap)) {}
        else if (!strcmp(p.s, "/")) px_wide_into(name, cap, "File system");
        else if (!px_wide_into(name, cap, leaf)) ok = px_fail(PLAT_ERR_INSUFFICIENT_BUFFER);
    }
    px_path_free(&p);
    return ok;
}

unsigned char *plat_shell_icon_pixels(int index, bool big) { return lx_type_icon(index, big ? 256 : 48); }

/* ---- file dialogs ---- */

bool plat_shell_matches(const PlatChar *name, const PlatChar *pattern) {
    char *n = px_u8(name), *p = px_u8(pattern), *save = NULL;
    bool ok = false;
    for (char *s = p ? strtok_r(p, ";", &save) : NULL; s && n && !ok; s = strtok_r(NULL, ";", &save)) {
        while (*s == ' ') s++;
        ok = !strcmp(s, "*.*") || fnmatch(s, n, FNM_CASEFOLD | FNM_NOESCAPE) == 0;
    }
    free(n);
    free(p);
    return ok;
}

bool plat_shell_ext_known(const PlatChar *ext) {
    if (!ext || ext[0] != L'.' || !ext[1] || wcschr(ext, L'/')) return false;
    char *e = px_u8(ext), name[300];
    if (!e) return false;
    snprintf(name, sizeof name, "file%s", e);
    free(e);
    return strcmp(lx_mime(name, NULL, false), "application/octet-stream") != 0;
}

bool plat_shell_result(const char *utf8) {
    bool ok = fputs(utf8, stdout) >= 0 && fputc('\n', stdout) >= 0;
    return fflush(stdout) == 0 && ok;
}

/* The dialog of the desktop, when Conqueror's own picker cannot answer. One path in each line. */
static char *dialog(const PlatChar *initial, bool folder, bool many, const PlatChar *title, const PlatFileType *types, int n) {
    char prog[PATH_MAX], *in = px_u8(initial), *t = px_u8(title), start[PATH_MAX + 32], head[300], filter[8][300], *out = NULL;
    char *v[24];
    int k = 0, code = -1;
    v[k++] = prog;
    if (px_find_program("kdialog", prog, sizeof prog) && getenv("KDE_FULL_SESSION")) {
        if (many) { v[k++] = (char *)"--multiple"; v[k++] = (char *)"--separate-output"; }
        if (t) { v[k++] = (char *)"--title"; v[k++] = t; }
        v[k++] = folder ? (char *)"--getexistingdirectory" : (char *)"--getopenfilename";
        v[k++] = in ? in : (char *)px_home();
    } else if (px_find_program("zenity", prog, sizeof prog)) {
        v[k++] = (char *)"--file-selection";
        if (folder) v[k++] = (char *)"--directory";
        if (many) { v[k++] = (char *)"--multiple"; v[k++] = (char *)"--separator=\n"; }
        if (t) { snprintf(head, sizeof head, "--title=%s", t); v[k++] = head; }
        if (in) { snprintf(start, sizeof start, "--filename=%s/", in); v[k++] = start; }
        for (int i = 0; i < n && i < 8; i++) {
            snprintf(filter[i], sizeof filter[i], "--file-filter=%ls | %ls", types[i].name, types[i].pattern);
            v[k++] = filter[i];
        }
    } else k = 0;
    if (k) { v[k] = NULL; code = px_run(v, &out, 24 * 3600 * 1000); }
    free(in);
    free(t);
    if (code) { free(out); return NULL; }
    return out;
}
bool plat_shell_pick(const PlatChar *initial, bool folders_only, const PlatChar *title, const PlatFileType *types, int type_count, PlatChar *path, int cap) {
    char *o = dialog(initial, folders_only, false, title, types, type_count);
    if (!o) return false;
    o[strcspn(o, "\n")] = 0;
    bool ok = o[0] == '/' && px_wide_into(path, cap, o) > 0;
    free(o);
    return ok;
}
int plat_shell_pick_files(const PlatChar *initial, const PlatChar *title, PlatChar ***out) {
    char *o = dialog(initial, false, true, title, NULL, 0), *save = NULL;
    int n = 0;
    *out = NULL;
    for (char *s = o ? strtok_r(o, "\n", &save) : NULL; s; s = strtok_r(NULL, "\n", &save)) {
        PlatChar **m = realloc(*out, sizeof *m * (size_t)(n + 1));
        if (!m) break;
        *out = m;
        if ((m[n] = px_wide(s)) != NULL) n++;
    }
    free(o);
    return n;
}

/* ---- programs ---- */

bool plat_shell_is_program(const PlatChar *path) {
    PxPath p;
    struct stat st;
    if (!px_path(&p, path)) return false;
    bool ok = stat(p.s, &st) == 0 && S_ISREG(st.st_mode) && access(p.s, X_OK) == 0;
    px_path_free(&p);
    return ok;
}
bool plat_shell_run(const PlatChar *program, const PlatChar *args, const PlatChar *dir) {
    char *prog = px_u8(program), *d = px_u8(dir), found[PATH_MAX];
    char **v = NULL;
    int n = 0;
    bool ok = false;
    if (prog && px_find_program(prog, found, sizeof found) && (!args || (v = px_argv(args, &n)) != NULL)) {
        char **a = calloc((size_t)n + 2, sizeof *a);
        if (a) {
            a[0] = found;
            for (int i = 0; i < n; i++) a[i + 1] = v[i];
            ok = lx_start(a, d, false);
            free(a);
        }
    } else if (prog && strchr(prog, ':') && !args) ok = lx_open(prog, d);
    PlatErr e = plat_last_error();
    free(v);
    free(prog);
    free(d);
    plat_set_last_error(e);
    return ok;
}

bool plat_player_open_with(const PlatChar *ext, PlatChar *out, int cap) {
    char *e = px_u8(ext), name[300], prog[PATH_MAX];
    LxApp a;
    if (!e) return false;
    snprintf(name, sizeof name, "file%s", e);
    free(e);
    if (!lx_app_default(lx_mime(name, NULL, false), &a)) return false;
    size_t k = strcspn(a.exec, " ");
    a.exec[k] = 0;
    return px_find_program(a.exec, prog, sizeof prog) && px_wide_into(out, cap, prog) > 0;
}

/* GNOME and GTK desktops have the setting. The answer is the same for the life of the program. */
bool plat_shell_animations(void) {
    static int on = -1;
    if (on < 0) {
        char prog[PATH_MAX], *o = NULL;
        char *v[] = { prog, (char *)"get", (char *)"org.gnome.desktop.interface", (char *)"enable-animations", NULL };
        on = !(px_find_program("gsettings", prog, sizeof prog) && px_run(v, &o, 1500) == 0 && o && starts(o, "false"));
        free(o);
    }
    return on;
}
