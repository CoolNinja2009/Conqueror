/* fm.c: Conqueror as the application for folders (plat_fm.h). The choice is the line for inode/directory in mimeapps.list. The
 * launcher (ConquerorOpen) also answers org.freedesktop.FileManager1, which other programs use for "Show in folder". */
#include "desktop.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>

#include "../plat_dialogs.h"
#include "../plat_fm.h"

#define APP "conqueror.desktop"

static char test_dir[PATH_MAX];
void plat_fm_test_root(const PlatChar *root) {
    char *r = px_u8(root);
    snprintf(test_dir, sizeof test_dir, "%s", r ? r : "");
    free(r);
}
static void place(const char *var, const char *fallback, const char *leaf, char *out, size_t cap) {
    char b[PATH_MAX];
    if (test_dir[0]) snprintf(b, sizeof b, "%s", test_dir);
    else px_xdg(var, fallback, b, sizeof b);
    snprintf(out, cap, "%s/%s", b, leaf);
}
static void list_file(char *out, size_t cap) { place("XDG_CONFIG_HOME", ".config", "mimeapps.list", out, cap); }
static void own_file(const char *leaf, char *out, size_t cap) {
    char l[100];
    snprintf(l, sizeof l, "conqueror/%s", leaf);
    place("XDG_STATE_HOME", ".local/state", l, out, cap);
}

#define FOLDER "inode/directory"

static char *load(const char *path) {
    FILE *f = fopen(path, "re");
    char *b = f ? malloc(1 << 20) : NULL;
    size_t n = b ? fread(b, 1, (1 << 20) - 1, f) : 0;
    if (b) b[n] = 0;
    if (f) fclose(f);
    return b;
}
static bool store(const char *path, const char *text) {
    char tmp[PATH_MAX + 20], dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%.*s", (int)(strrchr(path, '/') - path), path);
    px_make_dirs(dir, 0700);
    char real[PATH_MAX];
    if (realpath(path, real)) path = real;                    /* a dotfile manager can keep the list behind a link */
    snprintf(tmp, sizeof tmp, "%s.%d.tmp", path, (int)getpid());
    FILE *f = fopen(tmp, "we");
    if (!f) return px_errno();
    bool ok = fputs(text, f) >= 0 && fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (!ok) px_errno();
    if (fclose(f) && ok) ok = px_errno();
    if (ok && rename(tmp, path)) ok = px_errno();
    if (!ok) unlink(tmp);
    return ok;
}

/* The line "<mime>=" of [Default Applications]: *start and *len of its value. *where: the place for a new line. */
static bool find(const char *t, const char *mime, size_t *start, size_t *len, size_t *where) {
    bool in = false;
    *where = SIZE_MAX;
    for (const char *l = t; *l; ) {
        const char *e = strchrnul(l, '\n');
        if (*l == '[') {
            in = !strncmp(l, "[Default Applications]", 22);
            if (in) *where = (size_t)(e - t) + (*e == '\n');
        } else if (in && !strncmp(l, mime, strlen(mime)) && l[strlen(mime)] == '=') {
            *start = (size_t)(l - t);
            *len = (size_t)(e - l) + (*e == '\n');
            return true;
        }
        l = *e ? e + 1 : e;
    }
    return false;
}
static bool put_line(const char *mime, const char *line) {                      /* "" removes it */
    char path[PATH_MAX];
    list_file(path, sizeof path);
    char *t = load(path);
    size_t at = 0, n = 0, where, size = (t ? strlen(t) : 0);
    char *o = malloc(size + strlen(line) + 40);
    if (!o) { free(t); return px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); }
    if (t && find(t, mime, &at, &n, &where)) sprintf(o, "%.*s%s%s", (int)at, t, line, t + at + n);
    else if (t && where != SIZE_MAX) sprintf(o, "%.*s%s%s", (int)where, t, line, t + where);
    else sprintf(o, "%s%s%s%s", t ? t : "", size && t[size - 1] != '\n' ? "\n" : "", line[0] ? "[Default Applications]\n" : "", line);
    bool ok = store(path, o);
    free(o);
    free(t);
    return ok;
}
static bool current(const char *mime, char *out, size_t cap) {                  /* the whole line with its end, "" */
    char path[PATH_MAX];
    list_file(path, sizeof path);
    char *t = load(path);
    size_t at, n, where;
    bool ok = t && find(t, mime, &at, &n, &where);
    snprintf(out, cap, "%.*s%s", ok ? (int)n : 0, ok ? t + at : "", ok && t[at + n - 1] != '\n' ? "\n" : "");
    free(t);
    return ok;
}

PlatFmState plat_fm_state(PlatFmScope scope, const PlatChar *launcher) {
    char line[2048], saved[PATH_MAX];
    (void)launcher;
    if (scope == PLAT_FM_ALL) return PLAT_FM_OFF;
    own_file("folders-before", saved, sizeof saved);
    current(FOLDER, line, sizeof line);
    if (!strncmp(line, "inode/directory=" APP, 16 + strlen(APP))) return PLAT_FM_ON;
    return access(saved, F_OK) == 0 ? PLAT_FM_RESET : PLAT_FM_OFF;
}
bool lx_app_set_default(const char *mime, const char *id) {
    char line[2048], next[2400], *save = NULL;
    size_t k = strlen(mime);
    if (k > 200 || strlen(id) > 199 || strpbrk(mime, "=\n[") || strpbrk(id, ";\n")) return px_fail(PLAT_ERR_INVALID_PARAMETER);
    current(mime, line, sizeof line);
    line[strcspn(line, "\n")] = 0;
    size_t n = (size_t)snprintf(next, sizeof next, "%s=%s;", mime, id);
    for (char *a = strlen(line) > k ? strtok_r(line + k + 1, ";", &save) : NULL; a; a = strtok_r(NULL, ";", &save))
        if (strcmp(a, id) && n + strlen(a) + 3 < sizeof next) n += (size_t)sprintf(next + n, "%s;", a);
    snprintf(next + n, sizeof next - n, "\n");
    return put_line(mime, next);
}

/* The D-Bus file that starts the launcher for "Show in folder". The folder of the user goes before the folders of the system. */
#define BUS_FILE "dbus-1/services/org.freedesktop.FileManager1.service"
#define MARK "# made by Conqueror"

/* A path as one word of an "Exec" line. A .desktop file reads the text two times, and "%" has a meaning there. */
static bool word(char *out, size_t cap, const char *p, bool desktop) {
    size_t n = 0;
    if (cap < 4) return false;
    if (!p[strspn(p, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/._-+")]) return snprintf(out, cap, "%s", p) < (int)cap;   /* xdg-mime knows no quotes */
    out[n++] = '"';
    for (; *p && n + 7 < cap; p++) {
        if (strchr("\"\\`$", *p)) {
            out[n++] = '\\';
            if (desktop) out[n++] = '\\';
            if (desktop && *p == '\\') out[n++] = '\\';
        }
        out[n++] = *p;
        if (*p == '%' && desktop) out[n++] = '%';
    }
    out[n++] = '"';
    out[n] = 0;
    return !*p;
}
static bool ours(const char *path) {
    char *t = load(path);
    bool yes = t && strstr(t, MARK);
    free(t);
    return yes;
}
static PlatErr join_desktop(const PlatChar *launcher) {
    char path[PATH_MAX], exec[PATH_MAX + 200], text[PATH_MAX * 2 + 600], *l = px_u8(launcher), exe[PATH_MAX];
    const char *image = getenv("APPIMAGE");
    if (!l) return PLAT_ERR_INVALID_PARAMETER;
    snprintf(exe, sizeof exe, "%s", image && image[0] == '/' ? image : l);
    free(l);
    if (!word(exec, sizeof exec, exe, false)) return PLAT_ERR_INVALID_PARAMETER;
    snprintf(text, sizeof text, MARK "\n[D-BUS Service]\nName=org.freedesktop.FileManager1\nExec=%s %s\n", exec, image && image[0] == '/' ? "--file-manager-service" : "--service");
    place("XDG_DATA_HOME", ".local/share", BUS_FILE, path, sizeof path);
    if (access(path, F_OK) == 0 && !ours(path)) {      /* one that the user made: keep it, and put it back later */
        char keep[PATH_MAX + 20];
        snprintf(keep, sizeof keep, "%s.before-conqueror", path);
        if (rename(path, keep)) { px_errno(); return plat_last_error(); }
    }
    if (!store(path, text)) return plat_last_error();
    /* An AppImage and an unpacked folder have no file in the menu, and the list of applications needs one. */
    LxApp a;
    if (!test_dir[0] && lx_app_read(APP, &a)) return PLAT_ERR_SUCCESS;
    if (!(image && image[0] == '/')) strcpy(strrchr(exe, '/') + 1, "Conqueror");
    if (!word(exec, sizeof exec, exe, true)) return PLAT_ERR_INVALID_PARAMETER;
    snprintf(text, sizeof text, MARK "\n[Desktop Entry]\nType=Application\nName=Conqueror\nGenericName=File manager\nExec=%s --open %%f\nIcon=conqueror\n"
             "Terminal=false\nStartupNotify=true\nStartupWMClass=conqueror\nCategories=System;FileTools;FileManager;Utility;\nMimeType=inode/directory;\n", exec);
    place("XDG_DATA_HOME", ".local/share", "applications/" APP, path, sizeof path);
    return store(path, text) ? PLAT_ERR_SUCCESS : plat_last_error();
}
static void leave_desktop(void) {
    char path[PATH_MAX], keep[PATH_MAX + 20];
    place("XDG_DATA_HOME", ".local/share", BUS_FILE, path, sizeof path);
    if (ours(path)) {
        unlink(path);
        snprintf(keep, sizeof keep, "%s.before-conqueror", path);
        if (rename(keep, path)) {}                     /* usually there is none */
    }
    place("XDG_DATA_HOME", ".local/share", "applications/" APP, path, sizeof path);
    if (ours(path)) unlink(path);
}

PlatErr plat_fm_set(PlatFmScope scope, const PlatChar *launcher) {
    char line[2048], saved[PATH_MAX], next[2300], *save = NULL;
    if (scope == PLAT_FM_ALL) return PLAT_ERR_NOT_SUPPORTED;
    PlatErr e = join_desktop(launcher);
    if (e != PLAT_ERR_SUCCESS) return e;
    own_file("folders-before", saved, sizeof saved);
    current(FOLDER, line, sizeof line);
    if (access(saved, F_OK) && !store(saved, line)) return plat_last_error();
    int n = snprintf(next, sizeof next, "inode/directory=" APP ";");
    line[strcspn(line, "\n")] = 0;
    for (char *a = strlen(line) > 16 ? strtok_r(line + 16, ";", &save) : NULL; a; a = strtok_r(NULL, ";", &save))
        if (strcmp(a, APP) && n + strlen(a) + 3 < sizeof next) n += sprintf(next + n, "%s;", a);
    snprintf(next + n, sizeof next - (size_t)n, "\n");
    return put_line(FOLDER, next) ? PLAT_ERR_SUCCESS : plat_last_error();
}
PlatErr plat_fm_undo(PlatFmScope scope) {
    char saved[PATH_MAX];
    if (scope == PLAT_FM_ALL) return PLAT_ERR_NOT_SUPPORTED;
    own_file("folders-before", saved, sizeof saved);
    leave_desktop();
    char *t = load(saved);
    if (!t) return PLAT_ERR_SUCCESS;
    bool ok = put_line(FOLDER, t);
    free(t);
    if (!ok) return plat_last_error();
    unlink(saved);
    return PLAT_ERR_SUCCESS;
}

PlatFmTarget plat_fm_classify(const PlatChar *path) {
    struct stat st;
    PxPath p;
    if (!path || !path[0]) return PLAT_FM_TO_HOME;
    if (!px_path(&p, path)) return PLAT_FM_TO_EXPLORER;
    bool folder = stat(p.s, &st) == 0 && S_ISDIR(st.st_mode);
    px_path_free(&p);
    return folder ? PLAT_FM_TO_FOLDER : PLAT_FM_TO_EXPLORER;
}

/* The first file manager for folders that is not Conqueror. */
bool plat_fm_open_in_explorer(const PlatChar *path) {
    LxApp *a = NULL;
    char *p = px_u8(path);
    int n = lx_apps_for("inode/directory", &a);
    bool ok = false;
    for (int i = 0; p && i < n && !ok; i++)
        if (strcmp(a[i].id, APP)) { const char *one[] = { p }; ok = lx_app_start(&a[i], one, 1, NULL); }
    free(a);
    free(p);
    return ok || px_fail(PLAT_ERR_NOT_FOUND);
}
bool plat_fm_explorer_marked(const PlatChar *path) { (void)path; return false; }
bool plat_fm_explorer_recent(void) { return false; }

void plat_fm_publish_folder(const PlatChar *path) {
    char f[PATH_MAX], *p = px_u8(path);
    own_file("last-folder", f, sizeof f);
    if (p) store(f, p);
    free(p);
}
bool plat_fm_last_folder(PlatChar *out, int cap) {
    char f[PATH_MAX];
    own_file("last-folder", f, sizeof f);
    char *t = load(f);
    bool ok = t && t[0] == '/' && px_wide_into(out, cap, t) > 0;
    free(t);
    return ok;
}

/* The item to select waits in a file of the runtime folder: the folder, "//" (which no path has) and the name. */
static void select_file(char *out, size_t cap) {
    if (test_dir[0]) snprintf(out, cap, "%s/select", test_dir);
    else {
        char d[PATH_MAX - 10];
        if (px_runtime_dir(d, sizeof d)) snprintf(out, cap, "%s/select", d);
        else snprintf(out, cap, "/dev/null");
    }
}
void plat_fm_post_select(const PlatChar *folder, const PlatChar *name) {
    char f[PATH_MAX], *d = px_u8(folder), *n = px_u8(name), t[PATH_MAX * 2];
    select_file(f, sizeof f);
    if (d && n && snprintf(t, sizeof t, "%s//%s", d, n) < (int)sizeof t) store(f, t);
    free(d);
    free(n);
}
bool plat_fm_select_taken(void) {
    char f[PATH_MAX];
    select_file(f, sizeof f);
    return access(f, F_OK) != 0;
}
bool plat_fm_take_select(const PlatChar *folder, PlatChar *name, int cap) {
    char f[PATH_MAX], *d = px_u8(folder);
    struct stat st;
    select_file(f, sizeof f);
    if (!d || stat(f, &st) || time(NULL) - st.st_mtime > 15) { free(d); return false; }
    char *t = load(f), *s = t ? strstr(t, "//") : NULL;
    size_t n = strlen(d);
    while (n > 1 && d[n - 1] == '/') d[--n] = 0;
    bool ok = false;
    if (s) {
        *s = 0;
        ok = (!strcmp(t, d) || (!t[0] && !strcmp(d, "/"))) && unlink(f) == 0 && px_wide_into(name, cap, s + 2 + strspn(s + 2, "/")) > 0;      /* "///name": the folder is "/" */
    }
    free(t);
    free(d);
    return ok;
}

bool plat_fm_launcher_path(PlatChar *out, int cap) {
    if (!plat_exe_path(out, cap)) return false;
    PlatChar *s = wcsrchr(out, L'/');
    if (!s || s - out + 16 > cap) return px_fail(PLAT_ERR_INSUFFICIENT_BUFFER);
    wcscpy(s + 1, L"ConquerorOpen");
    PxPath p;
    bool ok = px_path(&p, out) && access(p.s, X_OK) == 0;
    px_path_free(&p);
    return ok || px_fail(PLAT_ERR_FILE_NOT_FOUND);
}
/* ---- "Show in folder" in a window that shows the folder: one socket "show-<pid>" for each window ---- */

#define ASK_MS 500
static struct {
    pthread_mutex_t lock;
    pthread_cond_t answered;
    void (*wake)(void);
    char text[PATH_MAX + 300];         /* the folder, 0, the name, 0 */
    enum { NOTHING, ASKED, TAKEN, SHOWN, REFUSED } state;
    int fd;
    char path[108];
} asked = { .lock = PTHREAD_MUTEX_INITIALIZER, .answered = PTHREAD_COND_INITIALIZER, .fd = -1 };

static void stop_listen(void) { if (asked.path[0]) unlink(asked.path); }
static void *listen_thread(void *arg) {
    (void)arg;
    for (;;) {
        int c = accept4(asked.fd, NULL, NULL, SOCK_CLOEXEC);
        if (c < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            return NULL;
        }
        struct ucred who;
        socklen_t k = sizeof who;
        struct timeval wait = { 1, 0 };
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
        char text[sizeof asked.text];
        ssize_t n = getsockopt(c, SOL_SOCKET, SO_PEERCRED, &who, &k) || who.uid != getuid() ? -1 : recv(c, text, sizeof text - 1, 0);
        if (n > 2 && text[n - 1] == 0 && memchr(text, 0, (size_t)n - 1)) {
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_nsec += ASK_MS * 1000000L;
            if (until.tv_nsec >= 1000000000L) { until.tv_nsec -= 1000000000L; until.tv_sec++; }
            pthread_mutex_lock(&asked.lock);
            memcpy(asked.text, text, (size_t)n);
            asked.state = ASKED;
            asked.wake();
            while (asked.state < SHOWN && !pthread_cond_timedwait(&asked.answered, &asked.lock, &until)) {}
            char yes = asked.state == SHOWN ? 'y' : 'n';
            asked.state = NOTHING;
            pthread_mutex_unlock(&asked.lock);
            if (send(c, &yes, 1, MSG_NOSIGNAL) < 0) {}
        }
        close(c);
    }
}
static bool show_address(struct sockaddr_un *a, const char *leaf) {
    char d[PATH_MAX - 40];
    *a = (struct sockaddr_un){ .sun_family = AF_UNIX };
    return px_runtime_dir(d, sizeof d) && snprintf(a->sun_path, sizeof a->sun_path, "%s/%s", d, leaf) < (int)sizeof a->sun_path;
}
bool plat_fm_listen(void (*wake)(void)) {
    struct sockaddr_un a;
    char leaf[40];
    pthread_t t;
    snprintf(leaf, sizeof leaf, "show-%d", (int)getpid());
    if (asked.fd >= 0 || !show_address(&a, leaf)) return false;
    asked.wake = wake;
    unlink(a.sun_path);                          /* of an earlier process with this number */
    asked.fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (asked.fd < 0 || bind(asked.fd, (struct sockaddr *)&a, sizeof a) || listen(asked.fd, 8)) return px_errno();
    strcpy(asked.path, a.sun_path);
    atexit(stop_listen);
    if (pthread_create(&t, NULL, listen_thread, NULL)) return px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY);
    pthread_detach(t);
    return true;
}
bool plat_fm_asked(PlatChar *folder, int cap, PlatChar *name, int name_cap) {
    pthread_mutex_lock(&asked.lock);
    bool yes = asked.state == ASKED;
    if (yes) {
        asked.state = TAKEN;
        yes = px_wide_into(folder, cap, asked.text) > 0;
        const char *n = asked.text + strlen(asked.text) + 1;
        name[0] = 0;
        if (n[0]) px_wide_into(name, name_cap, n);
    }
    pthread_mutex_unlock(&asked.lock);
    return yes;
}
void plat_fm_answer(bool shown) {
    pthread_mutex_lock(&asked.lock);
    if (asked.state == TAKEN) { asked.state = shown ? SHOWN : REFUSED; pthread_cond_signal(&asked.answered); }
    pthread_mutex_unlock(&asked.lock);
}
bool plat_fm_ask_windows(const char *folder, const char *name) {
    char d[PATH_MAX - 40], text[PATH_MAX + 300];
    size_t f = strlen(folder) + 1, n = strlen(name ? name : "") + 1;
    if (f + n > sizeof text - 1 || !px_runtime_dir(d, sizeof d)) return false;
    memcpy(text, folder, f);
    memcpy(text + f, name ? name : "", n);
    DIR *dir = opendir(d);
    bool shown = false;
    for (struct dirent *e; dir && !shown && (e = readdir(dir)) != NULL; ) {
        struct sockaddr_un a;
        if (strncmp(e->d_name, "show-", 5) || !show_address(&a, e->d_name)) continue;
        int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        struct timeval wait = { 0, (ASK_MS + 200) * 1000 };
        char yes = 0;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
        if (connect(s, (struct sockaddr *)&a, sizeof a) == 0) shown = send(s, text, f + n, MSG_NOSIGNAL) > 0 && recv(s, &yes, 1, 0) == 1 && yes == 'y';
        else if (errno == ECONNREFUSED) unlink(a.sun_path);          /* its window ended without a clean exit */
        close(s);
    }
    if (dir) closedir(dir);
    return shown;
}

int plat_fm_service(void) {
    PlatChar exe[PATH_MAX];
    PxPath p;
    if (!plat_fm_launcher_path(exe, PATH_MAX) || !px_path(&p, exe)) return 2;
    execl(p.s, p.s, "--service", (char *)NULL);
    return 2;
}
bool plat_fm_run_helper(const PlatChar *args, bool elevated, uint32_t *exit_code) {
    PlatChar exe[PATH_MAX];
    if (exit_code) *exit_code = 0;
    if (elevated || !plat_fm_launcher_path(exe, PATH_MAX)) return px_fail(PLAT_ERR_NOT_SUPPORTED);
    char *e = px_u8(exe);
    int n = 0;
    char **v = px_argv(args, &n), *a[8] = { e };
    for (int i = 0; v && i < n && i < 6; i++) a[i + 1] = v[i];
    bool ok = e && lx_start(a, NULL, false);
    free(v);
    free(e);
    return ok;
}

/* The options are lines "name=number" in one file. */
static const char *const opt_name[] = { "watch", "tray", "jump", "decided", "asked" };
uint32_t plat_fm_option_value(PlatFmOpt o) {
    if (o > PLAT_FM_OPT_ASKED) return 0;             /* the options of File Explorer */
    char f[PATH_MAX], key[32];
    own_file("default-fm", f, sizeof f);
    char *t = load(f), *s = NULL;
    snprintf(key, sizeof key, "\n%s=", opt_name[o]);
    s = t ? strstr(t, key) : NULL;
    uint32_t v = s ? (uint32_t)strtoul(s + strlen(key), NULL, 10) : 0;
    free(t);
    return v;
}
PlatErr plat_fm_set_option_value(PlatFmOpt o, uint32_t v) {
    if (o > PLAT_FM_OPT_ASKED) return PLAT_ERR_NOT_SUPPORTED;
    char f[PATH_MAX], t[400] = "# Conqueror, default file manager\n";
    for (int i = 0; i < 5; i++) snprintf(t + strlen(t), sizeof t - strlen(t), "%s=%u\n", opt_name[i], i == (int)o ? v : plat_fm_option_value((PlatFmOpt)i));
    own_file("default-fm", f, sizeof f);
    return store(f, t) ? PLAT_ERR_SUCCESS : plat_last_error();
}
bool plat_fm_any_option(void) { return plat_fm_option(PLAT_FM_OPT_WATCH) || plat_fm_option(PLAT_FM_OPT_TRAY) || plat_fm_option(PLAT_FM_OPT_JUMP); }
bool plat_fm_option(PlatFmOpt o) { return plat_fm_option_value(o) != 0; }
PlatErr plat_fm_set_option(PlatFmOpt o, bool on) { return plat_fm_set_option_value(o, on); }

/* D-Bus starts the launcher when a program asks for it, so nothing has to start at sign-in. */
PlatErr plat_fm_set_autostart(bool on) { return on ? PLAT_ERR_NOT_SUPPORTED : PLAT_ERR_SUCCESS; }
bool plat_fm_autostart(void) { return false; }

/* ---- the Open and Save dialogs of other programs: not on Linux (plat_dialogs.h) ---- */

void plat_dialogs_test_root(const PlatChar *root) { (void)root; }
PlatDialogsState plat_dialogs_state(void) { return PLAT_DIALOGS_OFF; }
PlatErr plat_dialogs_set(void) { return PLAT_ERR_NOT_SUPPORTED; }
PlatErr plat_dialogs_undo(void) { return PLAT_ERR_SUCCESS; }
void plat_dialogs_repair(void) {}
bool plat_dialogs_available(void) { return false; }
void plat_dialogs_apps(PlatDialogsApp fn, void *ctx) { (void)fn; (void)ctx; }
PlatErr plat_dialogs_exclude(const PlatChar *exe, bool on) { (void)exe; (void)on; return PLAT_ERR_NOT_SUPPORTED; }
