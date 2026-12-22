/* hotkey.c: global hotkeys (plat_hotkey.h) through the X11 server. Under Wayland no program can take keys of other
 * programs, so the calls report that this system cannot do it. libX11 is loaded when a rule needs a hotkey. */
#include "linux.h"

#include <dlfcn.h>
#include <poll.h>

#include "../plat_hotkey.h"

typedef struct XDisplay XDisplay;
typedef unsigned long XID_;
typedef union XEvent_ { int type; struct { int type; unsigned long serial; int send; XDisplay *d; XID_ w, root, sub; unsigned long time; int x, y, rx, ry; unsigned state, keycode; int same; } key; long pad[24]; } XEvent_;
typedef struct XError_ { int type; XDisplay *d; XID_ id; unsigned long serial; unsigned char code, request, minor; } XError_;

static struct {
    void *lib;
    XDisplay *(*open)(const char *);
    int (*close)(XDisplay *), (*fd)(XDisplay *), (*pending)(XDisplay *), (*next)(XDisplay *, XEvent_ *), (*sync)(XDisplay *, int);
    XID_ (*root)(XDisplay *);
    int (*grab)(XDisplay *, int, unsigned, XID_, int, int, int), (*ungrab)(XDisplay *, int, unsigned, XID_);
    unsigned char (*code)(XDisplay *, unsigned long);
    int (*(*handler)(int (*)(XDisplay *, XError_ *)))(XDisplay *, XError_ *);
    int (*repeat)(XDisplay *, int, int *);
} X;
static bool load(void) {
    if (X.lib) return true;
    void *l = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!l) return false;
#define GET(f, name) (*(void **)&X.f = dlsym(l, name)) != NULL
    if (GET(open, "XOpenDisplay") && GET(close, "XCloseDisplay") && GET(fd, "XConnectionNumber") && GET(pending, "XPending") && GET(next, "XNextEvent") && GET(sync, "XSync") &&
        GET(root, "XDefaultRootWindow") && GET(grab, "XGrabKey") && GET(ungrab, "XUngrabKey") && GET(code, "XKeysymToKeycode") && GET(handler, "XSetErrorHandler") && GET(repeat, "XkbSetDetectableAutoRepeat")) X.lib = l;
    else dlclose(l);
    return X.lib != NULL;
}

typedef struct Key { int id; unsigned mods; int code; bool down; } Key;
typedef struct Ask { int what, id; uint32_t mods, key; PlatErr result; bool done; } Ask;   /* what: 1 add, 2 remove, 3 end */
struct PlatHotkeys {
    void (*fired)(int, void *);
    void *ctx;
    XDisplay *d;
    Key *key;
    int n, wake;
    Ask *ask;                                  /* one at a time */
    pthread_mutex_t lock, calls;
    pthread_cond_t answered;
    pthread_t thread;
};

static int refused;
static int on_error(XDisplay *d, XError_ *e) { (void)d; if (e->code == 10) refused = 1; return 0; }        /* BadAccess */

static unsigned long keysym(uint32_t k) {
    static const unsigned long named[] = { ' ', 0xFF0D, 0xFF09, 0xFF1B, 0xFF63, 0xFFFF, 0xFF50, 0xFF57, 0xFF55, 0xFF56, 0xFF52, 0xFF54, 0xFF51, 0xFF53 };
    if (k >= '0' && k <= '9') return k;
    if (k >= 'A' && k <= 'Z') return k + 32;
    if (k >= PLAT_KEY_F1 && k <= PLAT_KEY_F24) return 0xFFBE + k - PLAT_KEY_F1;
    if (k >= PLAT_KEY_SPACE && k <= PLAT_KEY_RIGHT) return named[k - PLAT_KEY_SPACE];
    return 0;
}
static void grab(PlatHotkeys *h, const Key *k, bool on) {
    static const unsigned locks[] = { 0, 2, 16, 18 };        /* Caps Lock and Num Lock do not change a hotkey */
    for (int i = 0; i < 4; i++) {
        if (on) X.grab(h->d, k->code, k->mods | locks[i], X.root(h->d), 0, 1, 1);
        else X.ungrab(h->d, k->code, k->mods | locks[i], X.root(h->d));
    }
}
static PlatErr serve(PlatHotkeys *h, const Ask *a) {
    int at = -1;
    for (int i = 0; i < h->n; i++) if (h->key[i].id == a->id) at = i;
    if (a->what == 2) {
        if (at < 0) return PLAT_ERR_NOT_FOUND;
        grab(h, &h->key[at], false);
        X.sync(h->d, 0);
        h->key[at] = h->key[--h->n];
        return PLAT_ERR_SUCCESS;
    }
    if (at >= 0) return PLAT_ERR_ALREADY_EXISTS;
    Key k = { .id = a->id, .code = X.code(h->d, keysym(a->key)) };
    k.mods = (a->mods & PLAT_MOD_SHIFT ? 1u : 0) | (a->mods & PLAT_MOD_CTRL ? 4u : 0) | (a->mods & PLAT_MOD_ALT ? 8u : 0) | (a->mods & PLAT_MOD_WIN ? 64u : 0);
    if (!k.code) return PLAT_ERR_INVALID_PARAMETER;
    for (int i = 0; i < h->n; i++) if (h->key[i].code == k.code && h->key[i].mods == k.mods) return PLAT_ERR_HOTKEY_ALREADY_REGISTERED;
    Key *m = realloc(h->key, sizeof *m * (size_t)(h->n + 1));
    if (!m) return PLAT_ERR_NOT_ENOUGH_MEMORY;
    h->key = m;
    X.sync(h->d, 0);
    refused = 0;
    void *old = (void *)X.handler(on_error);
    grab(h, &k, true);
    X.sync(h->d, 0);
    if (refused) { grab(h, &k, false); X.sync(h->d, 0); }
    X.handler((int (*)(XDisplay *, XError_ *))old);
    if (refused) return PLAT_ERR_HOTKEY_ALREADY_REGISTERED;
    h->key[h->n++] = k;
    return PLAT_ERR_SUCCESS;
}

static void *run(void *p) {
    PlatHotkeys *h = p;
    for (bool end = false; !end; ) {
        while (X.pending(h->d)) {
            XEvent_ e;
            X.next(h->d, &e);
            if (e.type != 2 && e.type != 3) continue;
            for (int i = 0; i < h->n; i++) {
                Key *k = &h->key[i];
                if (k->code != (int)e.key.keycode) continue;
                if (e.type == 3) k->down = false;
                else if (k->mods == (e.key.state & 77u) && !k->down) { k->down = true; h->fired(k->id, h->ctx); break; }
            }
        }
        struct pollfd f[2] = { { X.fd(h->d), POLLIN, 0 }, { h->wake, POLLIN, 0 } };
        poll(f, 2, -1);
        if (!(f[1].revents & POLLIN)) { if (f[0].revents & (POLLHUP | POLLERR)) usleep(200000); continue; }
        px_signal_clear(h->wake);
        pthread_mutex_lock(&h->lock);
        Ask *a = h->ask;
        h->ask = NULL;
        pthread_mutex_unlock(&h->lock);
        if (!a) continue;
        if (a->what == 3) end = true;
        else a->result = serve(h, a);
        pthread_mutex_lock(&h->lock);
        a->done = true;
        pthread_cond_broadcast(&h->answered);
        pthread_mutex_unlock(&h->lock);
    }
    return NULL;
}

PlatHotkeys *plat_hotkeys_start(void (*fired)(int, void *), void *ctx) {
    const char *type = getenv("XDG_SESSION_TYPE");
    if (!getenv("DISPLAY") || (getenv("WAYLAND_DISPLAY") && !(type && !strcmp(type, "x11"))) || !load()) { px_fail(PLAT_ERR_NOT_SUPPORTED); return NULL; }
    PlatHotkeys *h = calloc(1, sizeof *h);
    if (!h) { px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    h->fired = fired;
    h->ctx = ctx;
    h->wake = px_signal_new();
    pthread_mutex_init(&h->lock, NULL);
    pthread_mutex_init(&h->calls, NULL);
    pthread_cond_init(&h->answered, NULL);
    if ((h->d = X.open(NULL)) != NULL) X.repeat(h->d, 1, NULL);
    if (!h->d || h->wake < 0 || pthread_create(&h->thread, NULL, run, h)) {
        if (h->d) X.close(h->d);
        px_signal_close(h->wake);
        free(h);
        px_fail(PLAT_ERR_NOT_SUPPORTED);
        return NULL;
    }
    return h;
}
static PlatErr ask(PlatHotkeys *h, Ask *a) {
    if (pthread_equal(pthread_self(), h->thread)) return serve(h, a);        /* from fired */
    pthread_mutex_lock(&h->calls);
    pthread_mutex_lock(&h->lock);
    h->ask = a;
    px_signal_set(h->wake);
    while (!a->done) pthread_cond_wait(&h->answered, &h->lock);
    pthread_mutex_unlock(&h->lock);
    pthread_mutex_unlock(&h->calls);
    return a->result;
}
PlatErr plat_hotkey_add(PlatHotkeys *h, int id, uint32_t mods, uint32_t key) {
    if (!h || id < 0 || id > 0xBFFF || !keysym(key)) return PLAT_ERR_INVALID_PARAMETER;
    return ask(h, &(Ask){ .what = 1, .id = id, .mods = mods, .key = key });
}
PlatErr plat_hotkey_remove(PlatHotkeys *h, int id) { return h ? ask(h, &(Ask){ .what = 2, .id = id }) : PLAT_ERR_INVALID_PARAMETER; }
void plat_hotkeys_stop(PlatHotkeys *h) {
    if (!h) return;
    ask(h, &(Ask){ .what = 3 });
    pthread_join(h->thread, NULL);
    X.close(h->d);
    px_signal_close(h->wake);
    free(h->key);
    free(h);
}
