/* open_helper.c: ConquerorOpen, the launcher of the default file manager on Linux (docs/plans/m14-default-fm.md).
 *
 *     ConquerorOpen [path or address]   opens the folder, or the folder of the file with the file selected
 *     ConquerorOpen --service           answers org.freedesktop.FileManager1 on the session bus: "Show in folder" of other
 *                                       programs. D-Bus starts it. It stops after two minutes without a call.
 *     ConquerorOpen --background        after a change of the setting: D-Bus reads its files again, a running service stops
 *                                       when the setting is off, and with the setting on this process is the service.
 *
 * It starts "Conqueror --fm <folder> [--select <name>]" next to it, or the AppImage that it came from. libdbus loads at run time. */
#include "../../plat.h"
#include "../../plat_fm.h"
#include "../../posix/posix.h"
#include "../dbus.h"

#include <spawn.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/wait.h>

extern char **environ;

#define NAME "org.freedesktop.FileManager1"
#define PATH_ "/org/freedesktop/FileManager1"
#define IDLE_MS 120000
#define MAX_FOLDERS 8

/* ---- Conqueror ---- */

static bool start(const char *folder, const char *select, const char *token) {
    char exe[PATH_MAX];
    const char *image = getenv("APPIMAGE");
    if (image && image[0] == '/') snprintf(exe, sizeof exe, "%s", image);     /* its folder in /tmp goes away with this process */
    else {
        ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 16);
        if (n <= 0) return false;
        exe[n] = 0;
        strcpy(strrchr(exe, '/') + 1, "Conqueror");
    }
    if (token && token[0] && !strchr(token, '\n')) {      /* the desktop then lets the new window come to the front */
        setenv("XDG_ACTIVATION_TOKEN", token, 1);
        setenv("DESKTOP_STARTUP_ID", token, 1);
    }
    char *a[] = { exe, "--fm", (char *)folder, select ? "--select" : NULL, (char *)select, NULL };
    pid_t pid;
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSID);
    int e = posix_spawn(&pid, exe, NULL, &at, a, environ);
    posix_spawnattr_destroy(&at);
    unsetenv("XDG_ACTIVATION_TOKEN");
    unsetenv("DESKTOP_STARTUP_ID");
    return e == 0;
}

static int hex(char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }
/* A local path from "/path", "file:///path" or "file://host/path". Other addresses stay as they are. */
static bool local(const char *in, char *out, size_t cap) {
    if (strncmp(in, "file:", 5)) {
        if (snprintf(out, cap, "%s", in) >= (int)cap) return false;
        if (in[0] == '/' || strstr(in, "://")) return true;
        char cwd[PATH_MAX];
        return getcwd(cwd, sizeof cwd) && snprintf(out, cap, "%s/%s", cwd, in) < (int)cap;
    }
    in += 5;
    if (!strncmp(in, "//", 2)) in = strchr(in + 2, '/');
    size_t n = 0;
    for (; in && *in && *in != '?' && *in != '#' && n + 1 < cap; in++) {
        int a, b;
        if (*in == '%' && (a = hex(in[1])) >= 0 && (b = hex(in[2])) >= 0) { out[n++] = (char)(a * 16 + b); in += 2; }
        else out[n++] = *in;
        if (!out[n - 1]) return false;
    }
    out[n] = 0;
    return n > 0;
}

typedef struct Shown { char folder[MAX_FOLDERS][PATH_MAX]; int n; } Shown;
/* item: show it in its folder. Else it is a folder to open. A folder opens one time for each call. */
static bool show(Shown *s, const char *address, bool item, const char *token) {
    char p[PATH_MAX], *name = NULL;
    if (s->n >= MAX_FOLDERS || !local(address, p, sizeof p)) return false;
    size_t k = strlen(p);
    while (k > 1 && p[k - 1] == '/' && !strstr(p, "://")) p[--k] = 0;
    if (p[0] == '/' && !item) {
        struct stat st;
        if (stat(p, &st)) return false;
        item = !S_ISDIR(st.st_mode);
    }
    if (item && p[0] == '/' && k > 1) {
        name = strrchr(p, '/');
        *name++ = 0;
    }
    const char *folder = p[0] ? p : "/";
    for (int i = 0; i < s->n; i++) if (!strcmp(s->folder[i], folder)) return true;
    snprintf(s->folder[s->n++], PATH_MAX, "%s", folder);
    return (folder[0] == '/' && plat_fm_ask_windows(folder, name)) || start(folder, name, token);
}

/* ---- the service ---- */

static const char about[] =
    "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\" \"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
    "<node><interface name=\"" NAME "\">"
    "<method name=\"ShowFolders\"><arg type=\"as\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/></method>"
    "<method name=\"ShowItems\"><arg type=\"as\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/></method>"
    "<method name=\"ShowItemProperties\"><arg type=\"as\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/></method>"
    "</interface><interface name=\"org.freedesktop.DBus.Introspectable\"><method name=\"Introspect\"><arg type=\"s\" direction=\"out\"/></method></interface></node>";

static bool call(LxMsg *m, bool item) {
    LxIter i, a;
    const char *token = NULL;
    if (!lx_dbus.message_iter_init(m, &i) || lx_dbus.message_iter_get_arg_type(&i) != 'a') return false;
    lx_dbus.message_iter_recurse(&i, &a);
    if (lx_dbus.message_iter_next(&i) && lx_dbus.message_iter_get_arg_type(&i) == 's') lx_dbus.message_iter_get_basic(&i, &token);
    Shown *s = calloc(1, sizeof *s);
    bool ok = false;
    for (; s && lx_dbus.message_iter_get_arg_type(&a) == 's'; lx_dbus.message_iter_next(&a)) {
        const char *address = NULL;
        lx_dbus.message_iter_get_basic(&a, &address);
        if (address && show(s, address, item, s->n ? NULL : token)) ok = true;
    }
    free(s);
    return ok;
}

static int service(LxBus *c) {
    LxBusError e;
    lx_dbus.error_init(&e);
    int got = lx_dbus.bus_request_name(c, NAME, 4 /* do not wait */, &e);
    lx_dbus.error_free(&e);
    if (got != 1) return 3;                      /* another file manager answers until it stops */
    int64_t last = plat_ticks_ms();
    while (plat_ticks_ms() - last < IDLE_MS && lx_dbus.connection_read_write(c, 5000)) {
        for (LxMsg *m; (m = lx_dbus.connection_pop_message(c)) != NULL; lx_dbus.message_unref(m)) {
            const char *what = lx_dbus.message_get_member(m);
            if (lx_dbus.message_get_type(m) != 1 || !what) continue;
            last = plat_ticks_ms();
            bool quit = !strcmp(what, "ConquerorStop"), ask = !strcmp(what, "Introspect");
            bool item = !strcmp(what, "ShowItems") || !strcmp(what, "ShowItemProperties"), known = quit || ask || item || !strcmp(what, "ShowFolders");
            bool ok = quit || ask || (known && call(m, item));
            LxMsg *r = ok ? lx_dbus.message_new_method_return(m)
                   : known ? lx_dbus.message_new_error(m, "org.freedesktop.DBus.Error.FileNotFound", "Conqueror could not open this item.")
                   : lx_dbus.message_new_error(m, "org.freedesktop.DBus.Error.UnknownMethod", "This method is not known.");
            if (r && ask) {
                LxIter i;
                const char *text = about;
                lx_dbus.message_iter_init_append(r, &i);
                lx_dbus.message_iter_append_basic(&i, 's', &text);
            }
            if (r && !lx_dbus.message_get_no_reply(m)) lx_dbus.connection_send(c, r, NULL);
            if (r) lx_dbus.message_unref(r);
            lx_dbus.connection_flush(c);
            if (quit) { lx_dbus.message_unref(m); return 0; }
        }
        while (waitpid(-1, NULL, WNOHANG) > 0) {}
    }
    return 0;
}

static void ask(LxBus *c, const char *to, const char *path, const char *face, const char *what) {
    LxMsg *m = lx_dbus.message_new_method_call(to, path, face, what);
    if (!m) return;
    LxBusError e;
    lx_dbus.error_init(&e);
    lx_dbus.message_set_auto_start(m, 0);
    LxMsg *r = lx_dbus.connection_send_with_reply_and_block(c, m, 2000, &e);
    if (r) lx_dbus.message_unref(r);
    lx_dbus.error_free(&e);
    lx_dbus.message_unref(m);
}

int main(int argc, char **argv) {
    bool on = argc == 2 && !strcmp(argv[1], "--service"), changed = argc == 2 && !strcmp(argv[1], "--background");
    if (on || changed) {
        LxBus *c = lx_dbus_session();
        if (!c) return 2;
        if (changed) {
            ask(c, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "ReloadConfig");
            ask(c, NAME, PATH_, NAME, "ConquerorStop");
            if (plat_fm_state(PLAT_FM_USER, NULL) != PLAT_FM_ON) return 0;
        }
        return service(c);
    }
    Shown *s = calloc(1, sizeof *s);
    if (!s) return 1;
    if (argc < 2) return start(":home", NULL, getenv("XDG_ACTIVATION_TOKEN")) ? 0 : 1;
    char *token = getenv("XDG_ACTIVATION_TOKEN");
    token = token ? strdup(token) : NULL;
    int bad = 0;
    for (int i = 1; i < argc; i++) bad |= !show(s, argv[i], false, i == 1 ? token : NULL);
    return bad;
}
