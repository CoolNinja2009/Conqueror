/* look.c: the look that the user chose for the desktop (PlatLook of plat_shell.h): dark or light, the accent colour, high contrast
 * and motion. A thread asks the desktop portal (org.freedesktop.portal.Settings) and then waits for changes. A desktop without
 * a portal gives the values of gsettings one time. */
#include "../plat_shell.h"
#include "dbus.h"
#include "linux.h"

#include <pthread.h>
#include <time.h>

#define FACE "org.freedesktop.portal.Settings"
#define FIRST_MS 250         /* the first window waits this long for the first answer */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
static bool answered;
static void (*changed)(void);
static struct { int scheme, contrast, gnome_contrast, calm, still, kde_still; double rgb[3]; bool accent, theme_dark; } got = { .scheme = -1 };

/* "Adwaita" colours of the accent names of GNOME. */
static const struct { const char *name; uint32_t rgb; } accent[] = {
    { "blue", 0x3584E4 }, { "teal", 0x2190A4 }, { "green", 0x3A944A }, { "yellow", 0xC88800 }, { "orange", 0xED5B00 },
    { "red", 0xE62D42 }, { "pink", 0xD56199 }, { "purple", 0x9141AC }, { "slate", 0x6F8396 } };
static void accent_rgb(uint32_t c) {
    for (int i = 0; i < 3; i++) got.rgb[i] = (c >> (16 - 8 * i) & 255) / 255.0;
    got.accent = true;
}

typedef struct Value { char type; const char *s; double d[3]; } Value;      /* s, d (all numbers and booleans), or r (three numbers) */
static void take(const char *space, const char *key, const Value *v) {
    int n = (int)v->d[0];
    if (!strcmp(space, "org.freedesktop.appearance")) {
        if (!strcmp(key, "color-scheme") && v->type == 'd') got.scheme = n;
        if (!strcmp(key, "contrast") && v->type == 'd') got.contrast = n == 1;
        if (!strcmp(key, "reduced-motion") && v->type == 'd') got.calm = n == 1;
        if (!strcmp(key, "accent-color") && v->type == 'r') {
            got.accent = true;
            for (int i = 0; i < 3; i++) { got.rgb[i] = v->d[i]; if (!(v->d[i] >= 0 && v->d[i] <= 1)) got.accent = false; }    /* out of range: none is set */
        }
    } else if (!strcmp(space, "org.gnome.desktop.interface")) {
        if (!strcmp(key, "enable-animations") && v->type == 'd') got.still = !n;
        if (!strcmp(key, "gtk-theme") && v->type == 's') { size_t k = strlen(v->s); got.theme_dark = k > 4 && !strcasecmp(v->s + k - 4, "dark"); }
    } else if (!strcmp(space, "org.gnome.desktop.a11y.interface")) {
        if (!strcmp(key, "high-contrast") && v->type == 'd') got.gnome_contrast = n;
    } else if (!strcmp(space, "org.kde.kdeglobals.KDE")) {
        if (!strcmp(key, "AnimationDurationFactor") && v->type == 's') got.kde_still = v->s[0] && strtod(v->s, NULL) == 0;
    }
}

static bool value(LxIter *i, Value *v) {
    int t = lx_dbus.message_iter_get_arg_type(i);
    union { uint32_t u; int32_t n; uint64_t x; double d; const char *s; } b = { 0 };
    *v = (Value){ 0 };
    if (t == 'v') { LxIter in; lx_dbus.message_iter_recurse(i, &in); return value(&in, v); }
    if (t == 'r') {
        LxIter in;
        lx_dbus.message_iter_recurse(i, &in);
        for (int k = 0; k < 3; k++, lx_dbus.message_iter_next(&in)) {
            if (lx_dbus.message_iter_get_arg_type(&in) != 'd') return false;
            lx_dbus.message_iter_get_basic(&in, &v->d[k]);
        }
        v->type = 'r';
        return true;
    }
    if (!t || !strchr("subid", t)) return false;
    lx_dbus.message_iter_get_basic(i, &b);
    v->type = t == 's' ? 's' : 'd';
    if (t == 's') v->s = b.s;
    else v->d[0] = t == 'd' ? b.d : t == 'i' ? b.n : b.u;
    return true;
}

/* ReadAll gives a{sa{sv}}: for each namespace the keys with their values. */
static bool read_all(LxBus *c) {
    static const char *const space[] = { "org.freedesktop.appearance", "org.gnome.desktop.interface", "org.gnome.desktop.a11y.interface", "org.kde.kdeglobals.KDE" };
    LxMsg *m = lx_dbus.message_new_method_call("org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop", FACE, "ReadAll");
    LxIter i, a, e, k, p;
    LxBusError err;
    if (!m) return false;
    lx_dbus.message_iter_init_append(m, &i);
    lx_dbus.message_iter_open_container(&i, 'a', "s", &a);
    for (int n = 0; n < 4; n++) lx_dbus.message_iter_append_basic(&a, 's', &space[n]);
    lx_dbus.message_iter_close_container(&i, &a);
    lx_dbus.error_init(&err);
    LxMsg *r = lx_dbus.connection_send_with_reply_and_block(c, m, 5000, &err);
    lx_dbus.error_free(&err);
    lx_dbus.message_unref(m);
    if (!r) return false;
    pthread_mutex_lock(&lock);
    if (lx_dbus.message_iter_init(r, &i) && lx_dbus.message_iter_get_arg_type(&i) == 'a') {
        for (lx_dbus.message_iter_recurse(&i, &a); lx_dbus.message_iter_get_arg_type(&a) == 'e'; lx_dbus.message_iter_next(&a)) {
            const char *name = NULL;
            lx_dbus.message_iter_recurse(&a, &e);
            if (lx_dbus.message_iter_get_arg_type(&e) != 's') break;
            lx_dbus.message_iter_get_basic(&e, &name);
            if (!lx_dbus.message_iter_next(&e) || lx_dbus.message_iter_get_arg_type(&e) != 'a') break;
            for (lx_dbus.message_iter_recurse(&e, &k); lx_dbus.message_iter_get_arg_type(&k) == 'e'; lx_dbus.message_iter_next(&k)) {
                const char *key = NULL;
                Value v;
                lx_dbus.message_iter_recurse(&k, &p);
                if (lx_dbus.message_iter_get_arg_type(&p) != 's') break;
                lx_dbus.message_iter_get_basic(&p, &key);
                if (lx_dbus.message_iter_next(&p) && value(&p, &v)) take(name, key, &v);
            }
        }
    }
    bool any = got.scheme >= 0;
    pthread_mutex_unlock(&lock);
    lx_dbus.message_unref(r);
    return any;
}

/* "org.gnome.desktop.interface color-scheme 'prefer-dark'" for each key */
static void read_gsettings(void) {
    static const char *const space[] = { "org.gnome.desktop.interface", "org.gnome.desktop.a11y.interface" };
    char prog[PATH_MAX];
    if (!px_find_program("gsettings", prog, sizeof prog)) return;
    for (int n = 0; n < 2; n++) {
        char *v[] = { prog, (char *)"list-recursively", (char *)space[n], NULL }, *o = NULL, *save = NULL;
        if (px_run(v, &o, 3000) == 0 && o) {
            pthread_mutex_lock(&lock);
            for (char *l = strtok_r(o, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
                char key[80], text[200];
                if (sscanf(l, "%*s %79s %199[^\n]", key, text) != 2) continue;
                size_t k = strlen(text);
                bool quoted = k > 1 && text[0] == '\'' && text[k - 1] == '\'';
                if (quoted) text[k - 1] = 0;
                Value x = { quoted ? 's' : 'd', text + quoted, { !strcmp(text, "true") } };
                if (!strcmp(key, "color-scheme")) got.scheme = !strcmp(x.s, "prefer-dark") ? 1 : !strcmp(x.s, "prefer-light") ? 2 : 0;
                else if (!strcmp(key, "accent-color")) { for (size_t i = 0; i < sizeof accent / sizeof *accent; i++) if (!strcmp(x.s, accent[i].name)) accent_rgb(accent[i].rgb); }
                else take(space[n], key, &x);
            }
            pthread_mutex_unlock(&lock);
        }
        free(o);
    }
}

static void tell(void) {
    pthread_mutex_lock(&lock);
    answered = true;
    void (*fn)(void) = changed;
    pthread_cond_broadcast(&ready);
    pthread_mutex_unlock(&lock);
    if (fn) fn();
}

static void *look_thread(void *arg) {
    (void)arg;
    LxBus *c = lx_dbus_session();
    if (!c || !read_all(c)) read_gsettings();
    tell();
    if (!c) return NULL;
    lx_dbus.bus_add_match(c, "type='signal',interface='" FACE "',member='SettingChanged'", NULL);
    lx_dbus.connection_flush(c);
    while (lx_dbus.connection_read_write(c, -1)) {
        bool any = false;
        for (LxMsg *m; (m = lx_dbus.connection_pop_message(c)) != NULL; lx_dbus.message_unref(m)) {
            LxIter i;
            const char *space = NULL, *key = NULL;
            Value v;
            if (!lx_dbus.message_is_signal(m, FACE, "SettingChanged") || !lx_dbus.message_iter_init(m, &i) || lx_dbus.message_iter_get_arg_type(&i) != 's') continue;
            lx_dbus.message_iter_get_basic(&i, &space);
            if (!lx_dbus.message_iter_next(&i) || lx_dbus.message_iter_get_arg_type(&i) != 's') continue;
            lx_dbus.message_iter_get_basic(&i, &key);
            if (!lx_dbus.message_iter_next(&i) || !value(&i, &v)) continue;
            pthread_mutex_lock(&lock);
            take(space, key, &v);
            pthread_mutex_unlock(&lock);
            any = true;
        }
        if (any) tell();
    }
    return NULL;
}

static void start(void) {
    pthread_t t;
    if (pthread_create(&t, NULL, look_thread, NULL)) { answered = true; return; }
    pthread_detach(t);
}

void plat_shell_look(PlatLook *out) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    static bool waited;
    pthread_once(&once, start);
    pthread_mutex_lock(&lock);
    if (!answered && !waited) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += FIRST_MS * 1000000L;
        if (until.tv_nsec >= 1000000000L) { until.tv_nsec -= 1000000000L; until.tv_sec++; }
        while (!answered && !pthread_cond_timedwait(&ready, &lock, &until)) {}
        waited = true;
    }
    /* 1: dark, 2: light, 0: no preference. GNOME has 0 for its light look, so the name of the GTK theme decides. No answer: dark. */
    out->dark = got.scheme < 0 || got.scheme == 1 || (got.scheme == 0 && got.theme_dark);
    out->has_accent = got.accent;
    for (int i = 0; i < 3; i++) out->accent[i] = (uint8_t)(got.rgb[i] * 255 + .5);
    out->contrast = got.contrast || got.gnome_contrast;
    out->animations = !got.calm && !got.still && !got.kde_still;
    pthread_mutex_unlock(&lock);
}
void plat_shell_look_changed(void (*fn)(void)) {
    pthread_mutex_lock(&lock);
    changed = fn;
    pthread_mutex_unlock(&lock);
}
bool plat_shell_animations(void) {
    PlatLook l;
    plat_shell_look(&l);
    return l.animations;
}
