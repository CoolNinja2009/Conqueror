/* desktop.c: MIME types and applications (desktop.h). The tables are read one time and again after 30 seconds. */
#include "desktop.h"

#include <dirent.h>

#include "../plat_shell.h"

/* ---- the data folders ---- */

/* Calls fn for each data folder: the user's first, then the system's. Stops when fn returns true. */
static bool each_data_dir(bool (*fn)(const char *dir, void *user), void *user) {
    char b[PATH_MAX];
    px_xdg("XDG_DATA_HOME", ".local/share", b, sizeof b);
    if (fn(b, user)) return true;
    const char *d = getenv("XDG_DATA_DIRS");
    if (!d || !*d) d = "/usr/local/share:/usr/share";
    bool usual = false;
    while (*d) {
        size_t n = strcspn(d, ":");
        if (n && n < sizeof b && d[0] == '/') {
            snprintf(b, sizeof b, "%.*s", (int)n, d);
            size_t k = strlen(b);
            while (k > 1 && b[k - 1] == '/') b[--k] = 0;
            if (!strcmp(b, "/usr/share")) usual = true;
            if (fn(b, user)) return true;
        }
        d += n;
        while (*d == ':') d++;
    }
    return !usual && fn("/usr/share", user);
}

/* ---- MIME types ---- */

typedef struct Glob { char *ext, *mime; int weight; bool cased; } Glob;      /* ext: ".tar.gz", or a whole name with no star */
static PlatLock lock = PLAT_LOCK_INIT;
static Glob *globs;
static int glob_n, glob_cap;
static bool globs_read;

static bool read_globs(const char *dir, void *user) {
    (void)user;
    char p[PATH_MAX], line[1024];
    snprintf(p, sizeof p, "%s/mime/globs2", dir);
    FILE *f = fopen(p, "re");
    if (!f) return false;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '#') continue;
        char *mime = strchr(line, ':'), *glob = mime ? strchr(mime + 1, ':') : NULL;
        if (!glob) continue;
        *mime++ = 0;
        *glob++ = 0;
        char *flags = strchr(glob, ':');
        if (flags) *flags++ = 0;
        if (glob[0] == '*') glob++;
        if (!glob[0] || strpbrk(glob, "*?[")) continue;
        if (glob_n == glob_cap) {
            Glob *m = realloc(globs, sizeof *m * (size_t)(glob_cap = glob_cap ? glob_cap * 2 : 1024));
            if (!m) break;
            globs = m;
        }
        globs[glob_n++] = (Glob){ strdup(glob), strdup(mime), atoi(line), flags && strstr(flags, "cs") };
    }
    fclose(f);
    return false;
}

/* The types that matter to Conqueror, for a system without shared-mime-info. */
static const char *const BASIC[][2] = {
    { ".txt", "text/plain" }, { ".md", "text/markdown" }, { ".html", "text/html" }, { ".htm", "text/html" }, { ".css", "text/css" }, { ".csv", "text/csv" },
    { ".c", "text/x-csrc" }, { ".h", "text/x-chdr" }, { ".cpp", "text/x-c++src" }, { ".py", "text/x-python" }, { ".sh", "application/x-shellscript" },
    { ".js", "text/javascript" }, { ".json", "application/json" }, { ".xml", "application/xml" }, { ".yaml", "application/yaml" }, { ".toml", "application/toml" },
    { ".pdf", "application/pdf" }, { ".zip", "application/zip" }, { ".7z", "application/x-7z-compressed" }, { ".rar", "application/vnd.rar" },
    { ".tar", "application/x-tar" }, { ".gz", "application/gzip" }, { ".xz", "application/x-xz" }, { ".zst", "application/zstd" }, { ".tar.gz", "application/x-compressed-tar" },
    { ".png", "image/png" }, { ".jpg", "image/jpeg" }, { ".jpeg", "image/jpeg" }, { ".gif", "image/gif" }, { ".webp", "image/webp" }, { ".bmp", "image/bmp" },
    { ".svg", "image/svg+xml" }, { ".tif", "image/tiff" }, { ".tiff", "image/tiff" }, { ".mp3", "audio/mpeg" }, { ".flac", "audio/flac" }, { ".ogg", "audio/ogg" },
    { ".wav", "audio/x-wav" }, { ".m4a", "audio/mp4" }, { ".opus", "audio/x-opus+ogg" }, { ".mp4", "video/mp4" }, { ".mkv", "video/x-matroska" }, { ".webm", "video/webm" },
    { ".avi", "video/x-msvideo" }, { ".mov", "video/quicktime" }, { ".deb", "application/vnd.debian.binary-package" }, { ".rpm", "application/x-rpm" },
    { ".iso", "application/x-cd-image" }, { ".desktop", "application/x-desktop" }, { ".ttf", "font/ttf" }, { ".otf", "font/otf" }, { ".torrent", "application/x-bittorrent" },
    { ".docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document" }, { ".odt", "application/vnd.oasis.opendocument.text" },
    { ".xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet" }, { ".pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation" },
};

const char *lx_mime(const char *name, const char *path, bool folder) {
    if (folder) return "inode/directory";
    const char *leaf = strrchr(name, '/'), *best = NULL;
    leaf = leaf ? leaf + 1 : name;
    size_t n = strlen(leaf), best_len = 0;
    int best_weight = -1;
    plat_lock(&lock);
    if (!globs_read) { globs_read = true; each_data_dir(read_globs, NULL); }
    for (int i = 0; i < glob_n; i++) {
        const Glob *g = &globs[i];
        size_t k = strlen(g->ext);
        if (k > n || (g->cased ? strcmp(leaf + n - k, g->ext) : strcasecmp(leaf + n - k, g->ext))) continue;
        if (g->ext[0] != '.' && k != n) continue;
        if (k > best_len || (k == best_len && g->weight > best_weight)) { best = g->mime; best_len = k; best_weight = g->weight; }
    }
    bool none = !glob_n;
    plat_unlock(&lock);
    for (size_t i = 0; none && i < sizeof BASIC / sizeof BASIC[0]; i++) {
        size_t k = strlen(BASIC[i][0]);
        if (k <= n && k > best_len && !strcasecmp(leaf + n - k, BASIC[i][0])) { best = BASIC[i][1]; best_len = k; }
    }
    if (best || !path) return best ? best : "application/octet-stream";
    unsigned char b[1024];
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    ssize_t k = fd >= 0 ? read(fd, b, sizeof b) : -1;
    if (fd >= 0) close(fd);
    if (k < 0) return "application/octet-stream";
    if (!k) return "application/x-zerosize";
    if (k > 4 && !memcmp(b, "\177ELF", 4)) return "application/x-executable";
    if (k > 2 && b[0] == '#' && b[1] == '!') return "application/x-shellscript";
    for (ssize_t i = 0; i < k; i++) if (b[i] < 9 || (b[i] > 13 && b[i] < 32 && b[i] != 27)) return "application/octet-stream";
    return "text/plain";
}

typedef struct Comment { const char *mime; char *out; size_t cap; } Comment;
static bool read_comment(const char *dir, void *user) {
    Comment *c = user;
    char p[PATH_MAX], b[32768], tag[64];
    snprintf(p, sizeof p, "%s/mime/%s.xml", dir, c->mime);
    FILE *f = fopen(p, "re");
    if (!f) return false;
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = 0;
    const char *s = strstr(b, "<comment>");
    size_t skip = 9;
    const char *lang = getenv("LC_MESSAGES");
    if (!lang || !*lang) lang = getenv("LANG");
    if (lang && lang[0] && strncmp(lang, "en", 2) && strcmp(lang, "C") && strncmp(lang, "C.", 2) && strncmp(lang, "POSIX", 5)) {
        snprintf(tag, sizeof tag, "<comment xml:lang=\"%.2s\">", lang);
        const char *l = strstr(b, tag);
        if (l) { s = l; skip = strlen(tag); }
    }
    if (!s) return false;
    s += skip;
    size_t k = strcspn(s, "<"), o = 0;
    for (size_t i = 0; i < k && o + 1 < c->cap; i++) {
        if (!strncmp(s + i, "&amp;", 5)) { c->out[o++] = '&'; i += 4; }
        else c->out[o++] = s[i];
    }
    c->out[o] = 0;
    if (c->out[0] >= 'a' && c->out[0] <= 'z') c->out[0] = (char)(c->out[0] - 32);
    return c->out[0] != 0;
}
void lx_mime_text(const char *mime, char *out, size_t cap) {
    Comment c = { mime, out, cap };
    out[0] = 0;
    if (!strcmp(mime, "application/octet-stream")) return;
    each_data_dir(read_comment, &c);
}

/* ---- applications ---- */

static void unescape(char *s) {
    char *o = s;
    for (; *s; s++) {
        if (*s != '\\' || !s[1]) { *o++ = *s; continue; }
        s++;
        *o++ = *s == 's' ? ' ' : *s == 'n' ? '\n' : *s == 't' ? '\t' : *s == 'r' ? '\r' : *s;
    }
    *o = 0;
}

static bool read_app(const char *file, LxApp *a) {
    FILE *f = fopen(file, "re");
    char line[4096], lang[16] = "", key[64];
    bool in = false, named = false, app = false, deleted = false;
    if (!f) return false;
    memset(a, 0, sizeof *a);
    snprintf(a->file, sizeof a->file, "%s", file);
    const char *leaf = strrchr(file, '/');
    snprintf(a->id, sizeof a->id, "%s", leaf ? leaf + 1 : file);
    const char *l = getenv("LC_MESSAGES");
    if (!l || !*l) l = getenv("LANG");
    if (l && strlen(l) >= 2 && l[0] != 'C') snprintf(lang, sizeof lang, "%.2s", l);
    snprintf(key, sizeof key, "Name[%s]=", lang);
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '[') { if (in) break; in = !strcmp(line, "[Desktop Entry]"); continue; }
        if (!in) continue;
        if (!strncmp(line, "Name=", 5) && !named) { snprintf(a->name, sizeof a->name, "%.127s", line + 5); unescape(a->name); }
        else if (lang[0] && !strncmp(line, key, strlen(key))) { snprintf(a->name, sizeof a->name, "%.127s", line + strlen(key)); unescape(a->name); named = true; }
        else if (!strncmp(line, "Exec=", 5)) { snprintf(a->exec, sizeof a->exec, "%.1023s", line + 5); unescape(a->exec); }
        else if (!strncmp(line, "Icon=", 5)) snprintf(a->icon, sizeof a->icon, "%.255s", line + 5);
        else if (!strncmp(line, "Path=", 5)) snprintf(a->dir, sizeof a->dir, "%.255s", line + 5);
        else if (!strcmp(line, "Terminal=true")) a->terminal = true;
        else if (!strcmp(line, "NoDisplay=true")) a->hidden = true;
        else if (!strcmp(line, "Hidden=true")) deleted = true;
        else if (!strcmp(line, "Type=Application")) app = true;
        else if (!strncmp(line, "TryExec=", 8)) {
            char found[PATH_MAX];
            if (!px_find_program(line + 8, found, sizeof found)) { fclose(f); return false; }
        }
    }
    fclose(f);
    return app && !deleted && a->exec[0];
}

/* The first file with the name counts, also when it only says that the application is deleted. */
typedef struct FindApp { const char *id; LxApp *out; bool found; } FindApp;
static bool app_at(const char *file, FindApp *q) {
    if (access(file, R_OK)) return false;
    q->found = read_app(file, q->out);
    snprintf(q->out->id, sizeof q->out->id, "%s", q->id);
    return true;
}
static bool app_in(const char *dir, void *user) {
    FindApp *q = user;
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s/applications/%s", dir, q->id);
    if (app_at(p, q)) return true;
    /* "kde4-dolphin.desktop" can be kde4/dolphin.desktop */
    for (char *s = strrchr(p, '/') + 1; (s = strchr(s, '-')) != NULL; ) {
        *s = '/';
        if (app_at(p, q)) return true;
        *s++ = '-';
    }
    return false;
}
bool lx_app_read(const char *id, LxApp *out) {
    if (id[0] == '/') return read_app(id, out);
    FindApp q = { id, out, false };
    each_data_dir(app_in, &q);
    return q.found;
}

typedef struct Ids { char (*id)[200]; int n, cap; const char *mime; char (*no)[200]; int no_n; } Ids;

static void add_ids(Ids *l, char *list) {
    for (char *s = list, *next; s && *s; s = next) {
        next = strchr(s, ';');
        if (next) *next++ = 0;
        if (!*s || strlen(s) >= sizeof l->id[0]) continue;
        bool have = false;
        for (int i = 0; i < l->n && !have; i++) have = !strcmp(l->id[i], s);
        for (int i = 0; i < l->no_n && !have; i++) have = !strcmp(l->no[i], s);
        if (have) continue;
        if (l->n == l->cap) {
            void *m = realloc(l->id, sizeof *l->id * (size_t)(l->cap = l->cap ? l->cap * 2 : 16));
            if (!m) return;
            l->id = m;
        }
        strcpy(l->id[l->n++], s);
    }
}

/* One list file. what: 0 the default applications, 1 the added ones, 2 the removed ones, 3 a cache file. */
static void read_list(Ids *l, const char *path, int what) {
    static const char *const group[] = { "[Default Applications]", "[Added Associations]", "[Removed Associations]", "[MIME Cache]" };
    FILE *f = fopen(path, "re");
    char line[8192];
    bool in = false;
    size_t n = strlen(l->mime);
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '[') { in = !strcmp(line, group[what]); continue; }
        if (!in || strncmp(line, l->mime, n) || line[n] != '=') continue;
        if (what != 2) add_ids(l, line + n + 1);
        else {
            Ids no = { .mime = l->mime, .id = l->no, .n = l->no_n, .cap = l->no_n };
            add_ids(&no, line + n + 1);
            l->no = no.id;
            l->no_n = no.n;
        }
    }
    fclose(f);
}

static void user_lists(Ids *l, int what) {
    char b[PATH_MAX], p[PATH_MAX], desk[128];
    const char *desktop = getenv("XDG_CURRENT_DESKTOP"), *dirs = getenv("XDG_CONFIG_DIRS");
    snprintf(desk, sizeof desk, "%s", desktop ? desktop : "");
    desk[strcspn(desk, ":")] = 0;
    for (char *c = desk; *c; c++) if (*c >= 'A' && *c <= 'Z') *c = (char)(*c + 32);
    px_xdg("XDG_CONFIG_HOME", ".config", b, sizeof b);
    if (desk[0]) { snprintf(p, sizeof p, "%s/%s-mimeapps.list", b, desk); read_list(l, p, what); }
    snprintf(p, sizeof p, "%s/mimeapps.list", b);
    read_list(l, p, what);
    if (!dirs || !*dirs) dirs = "/etc/xdg";
    while (*dirs) {
        size_t n = strcspn(dirs, ":");
        if (desk[0]) { snprintf(p, sizeof p, "%.*s/%s-mimeapps.list", (int)n, dirs, desk); read_list(l, p, what); }
        snprintf(p, sizeof p, "%.*s/mimeapps.list", (int)n, dirs);
        read_list(l, p, what);
        dirs += n;
        while (*dirs == ':') dirs++;
    }
}
static bool data_default(const char *dir, void *user) {
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s/applications/mimeapps.list", dir);
    read_list(user, p, 0);
    snprintf(p, sizeof p, "%s/applications/defaults.list", dir);
    read_list(user, p, 0);
    return false;
}
static bool data_added(const char *dir, void *user) {
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s/applications/mimeapps.list", dir);
    read_list(user, p, 1);
    return false;
}
static bool data_cache(const char *dir, void *user) {
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s/applications/mimeinfo.cache", dir);
    read_list(user, p, 3);
    return false;
}

static void ids_for(const char *mime, Ids *l) {
    l->mime = mime;
    user_lists(l, 0);
    each_data_dir(data_default, l);
    user_lists(l, 2);
    user_lists(l, 1);
    each_data_dir(data_added, l);
    each_data_dir(data_cache, l);
}

int lx_apps_for(const char *mime, LxApp **out) {
    Ids l = { 0 };
    char base[128];
    ids_for(mime, &l);
    /* a type that has a wider type: a source file is a text too */
    const char *wide = !strncmp(mime, "text/", 5) && strcmp(mime, "text/plain") ? "text/plain"
                     : strstr(mime, "json") || strstr(mime, "xml") || strstr(mime, "script") || strstr(mime, "yaml") || strstr(mime, "toml") || !strcmp(mime, "application/x-zerosize") ? "text/plain"
                     : NULL;
    if (wide && strncmp(mime, "application/vnd", 15)) { snprintf(base, sizeof base, "%s", wide); ids_for(base, &l); }
    LxApp *a = l.n ? malloc(sizeof *a * (size_t)l.n) : NULL;
    int n = 0;
    for (int i = 0; a && i < l.n; i++) if (lx_app_read(l.id[i], &a[n])) n++;
    free(l.id);
    free(l.no);
    if (!n) { free(a); a = NULL; }
    *out = a;
    return n;
}
typedef struct All { LxApp *a; int n, cap; bool any; } All;
static bool dir_all(const char *dir, void *user) {
    All *l = user;
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s/applications", dir);
    DIR *d = opendir(p);
    for (struct dirent *e; d && (e = readdir(d)) != NULL; ) {
        size_t n = strlen(e->d_name);
        bool have = n < 9 || n >= sizeof l->a->id || strcmp(e->d_name + n - 8, ".desktop");
        for (int i = 0; i < l->n && !have; i++) have = !strcmp(l->a[i].id, e->d_name);
        if (have) continue;
        if (l->n == l->cap) {
            LxApp *m = realloc(l->a, sizeof *m * (size_t)(l->cap ? l->cap * 2 : 64));
            if (!m) break;
            l->a = m;
            l->cap = l->cap ? l->cap * 2 : 64;
        }
        LxApp *a = &l->a[l->n];
        if (lx_app_read(e->d_name, a) && !a->hidden &&
            (l->any || strstr(a->exec, "%f") || strstr(a->exec, "%F") || strstr(a->exec, "%u") || strstr(a->exec, "%U"))) l->n++;
    }
    if (d) closedir(d);
    return false;
}
static int by_name(const void *a, const void *b) { return strcasecmp(((const LxApp *)a)->name, ((const LxApp *)b)->name); }
static int apps_list(LxApp **out, bool any) {
    All l = { .any = any };
    each_data_dir(dir_all, &l);
    if (l.n) qsort(l.a, (size_t)l.n, sizeof *l.a, by_name);
    *out = l.a;
    return l.n;
}
int lx_apps_all(LxApp **out) { return apps_list(out, false); }
int lx_apps_menu(LxApp **out) { return apps_list(out, true); }
bool lx_app_default(const char *mime, LxApp *out) {
    LxApp *a;
    int n = lx_apps_for(mime, &a);
    if (n) *out = a[0];
    free(a);
    return n > 0;
}

/* ---- the start ---- */

bool lx_start(char *const *argv, const char *dir, bool in_terminal) {
    int n = 0, t = 0;
    while (argv[n]) n++;
    const char **v = malloc(((size_t)n + 4) * sizeof *v);
    if (!v) return px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY);
    if (in_terminal) {
        t = px_terminal(v);
        if (!t) { free(v); return px_fail(PLAT_ERR_FILE_NOT_FOUND); }
    }
    for (int i = 0; i <= n; i++) v[t + i] = argv[i];
    PxSpawn s = { .argv = (char *const *)(const void *)v, .cwd = dir, .in = -1, .out = -1, .err = -1, .keep = { -1, -1, -1, -1 }, .session = true, .tty = -1 };
    pid_t pid = px_spawn(&s);
    int e = errno;
    free(v);
    if (pid < 0) return px_fail(px_err_of(e));
    px_forget(pid);
    return true;
}

static char *to_url(const char *path) {
    char *u = malloc(strlen(path) * 3 + 8), *o = u;
    if (!u) return NULL;
    o += sprintf(o, "file://");
    for (; *path; path++) {
        unsigned char c = (unsigned char)*path;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("/-_.~!$&'()*+,;=:@", c)) *o++ = (char)c;
        else o += sprintf(o, "%%%02X", c);
    }
    *o = 0;
    return u;
}

bool lx_app_start(const LxApp *a, const char *const *items, int n, const char *dir) {
    /* the words of Exec, with its own quoting rules */
    char **v = calloc((size_t)n + 80, sizeof *v), word[4096];
    int k = 0, cap = n + 78;
    bool took = false, ok = false;
    if (!v) return px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY);
    const char *p = a->exec;
    while (*p && k < cap) {
        while (*p == ' ') p++;
        if (!*p) break;
        size_t w = 0;
        bool quoted = false, drop = false;
        for (; *p && (quoted || *p != ' ') && w + 1100 < sizeof word; p++) {
            if (*p == '"') quoted = !quoted;
            else if (quoted && *p == '\\' && p[1]) word[w++] = *++p;
            else if (*p == '%' && p[1]) {
                char c = *++p;
                if (c == '%') word[w++] = '%';
                else if (c == 'f' || c == 'u') {
                    if (n) {
                        char *u = c == 'u' && items[0][0] == '/' ? to_url(items[0]) : strdup(items[0]);
                        if (u) w += (size_t)snprintf(word + w, sizeof word - w - 1, "%s", u);
                        if (w >= sizeof word) w = sizeof word - 1;
                        free(u);
                    } else drop = true;
                    took = true;
                } else if (c == 'F' || c == 'U') {
                    for (int i = 0; i < n && k < cap; i++) v[k++] = c == 'U' && items[i][0] == '/' ? to_url(items[i]) : strdup(items[i]);
                    took = drop = true;
                } else if (c == 'i') {
                    if (a->icon[0] && k + 2 < cap) { v[k++] = strdup("--icon"); v[k++] = strdup(a->icon); }
                    drop = true;
                } else if (c == 'c') w += (size_t)snprintf(word + w, 200, "%s", a->name);
                else if (c == 'k') w += (size_t)snprintf(word + w, 600, "%s", a->file);
                else drop = !w;
            } else word[w++] = *p;
        }
        word[w] = 0;
        if (!(drop && !w)) v[k++] = strdup(word);
    }
    if (!took) for (int i = 0; i < n && k < cap; i++) v[k++] = strdup(items[i]);
    if (k) ok = lx_start(v, a->dir[0] ? a->dir : dir, a->terminal);
    else px_fail(PLAT_ERR_BAD_FORMAT);
    PlatErr e = plat_last_error();
    for (int i = 0; i < k; i++) free(v[i]);
    free(v);
    plat_set_last_error(e);
    return ok;
}

bool lx_open(const char *item, const char *dir) {
    LxApp a;
    char mime[160], tool[PATH_MAX];
    struct stat st;
    if (item[0] == '/' && stat(item, &st)) return px_errno();
    if (item[0] == '/') {
        snprintf(mime, sizeof mime, "%s", lx_mime(item, item, S_ISDIR(st.st_mode)));
        if (!strcmp(mime, "application/x-desktop") && (st.st_mode & 0111) && lx_app_read(item, &a)) return lx_app_start(&a, NULL, 0, dir);
    } else {
        size_t n = strcspn(item, ":");
        snprintf(mime, sizeof mime, "x-scheme-handler/%.*s", (int)n, item);
    }
    const char *one[1] = { item };
    if (lx_app_default(mime, &a)) return lx_app_start(&a, one, 1, dir);
    if (px_find_program("xdg-open", tool, sizeof tool)) {
        char *v[] = { tool, (char *)(uintptr_t)item, NULL };
        return lx_start(v, dir, false);
    }
    return px_fail(1155);                              /* ERROR_NO_ASSOCIATION */
}

typedef struct Runs { const char *program; bool window; } Runs;
static bool dir_runs(const char *dir, void *user) {
    Runs *r = user;
    char p[PATH_MAX], line[2048];
    snprintf(p, sizeof p, "%s/applications", dir);
    DIR *d = opendir(p);
    for (struct dirent *e; d && !r->window && (e = readdir(d)) != NULL; ) {
        size_t n = strlen(e->d_name);
        if (n < 9 || strcmp(e->d_name + n - 8, ".desktop") || snprintf(p, sizeof p, "%s/applications/%s", dir, e->d_name) >= (int)sizeof p) continue;
        FILE *f = fopen(p, "re");
        bool same = false, terminal = false, head = false;
        while (f && fgets(line, sizeof line, f)) {
            if (line[0] == '[') { if (head) break; head = !strncmp(line, "[Desktop Entry]", 15); }
            else if (head && !strncmp(line, "Terminal=true", 13)) terminal = true;
            else if (head && !strncmp(line, "Exec=", 5)) {
                char *w = line + 5, end = ' ';
                if (*w == '"') { w++; end = '"'; }
                w[strcspn(w, end == '"' ? "\"\n" : " \n")] = 0;
                const char *a = strrchr(w, '/'), *b = strrchr(r->program, '/');
                same = w[0] == '/' ? !strcmp(w, r->program) : !strcmp(a ? a + 1 : w, b ? b + 1 : r->program);
            }
        }
        if (f) fclose(f);
        r->window = same && !terminal;
    }
    if (d) closedir(d);
    return r->window;
}
bool lx_app_runs(const char *program) {
    Runs r = { program, false };
    return each_data_dir(dir_runs, &r);
}
