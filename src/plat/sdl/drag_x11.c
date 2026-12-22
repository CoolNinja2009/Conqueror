/* drag_x11.c: a drag from the window to other programs in X11 (XDND version 5). SDL only receives drops.
 *
 * The code has its own connection and one hidden window that owns the selection. SDL keeps the pointer while the button is
 * down, so there is no grab here: a loop asks for the pointer, the button and Esc, and sends the messages to the window
 * under the pointer. libX11 loads at run time. */
#include "sdl.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <dlfcn.h>
#include <poll.h>

#define FUNCS(X) X(XOpenDisplay) X(XCloseDisplay) X(XInternAtom) X(XCreateSimpleWindow) X(XSelectInput) X(XChangeProperty) \
    X(XGetWindowProperty) X(XFree) X(XSetSelectionOwner) X(XQueryPointer) X(XTranslateCoordinates) X(XQueryKeymap) X(XKeysymToKeycode) \
    X(XSendEvent) X(XPending) X(XNextEvent) X(XFlush) X(XSync) X(XSetErrorHandler) X(XGetClassHint) X(XWindowEvent)
#define DECLARE(n) __typeof__(n) *n;
static struct { FUNCS(DECLARE) } L;

static bool load(void) {
    static int state;
    if (state) return state > 0;
    state = -1;
    void *h = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!h) return false;
#define LOAD(n) if (!(L.n = (__typeof__(n) *)dlsym(h, #n))) return false;
    FUNCS(LOAD)
    state = 1;
    return true;
}

enum { AWARE, PROXY, ENTER, POSITION, STATUS, LEAVE, DROP, FINISHED, SELECTION, TYPES, ACTIONS, A_COPY, A_MOVE, A_LINK, TARGETS, URIS, GNOME, UTF8, STAMP, ATOMS };
static const char *const names[ATOMS] = {
    "XdndAware", "XdndProxy", "XdndEnter", "XdndPosition", "XdndStatus", "XdndLeave", "XdndDrop", "XdndFinished", "XdndSelection", "XdndTypeList",
    "XdndActionList", "XdndActionCopy", "XdndActionMove", "XdndActionLink", "TARGETS", "text/uri-list", "x-special/gnome-copied-files", "UTF8_STRING",
    "CONQUEROR_TIME" };

typedef struct Drag {
    Display *d;
    Window root, own;
    Atom a[ATOMS];
    Time time;
    PlatClipData *data;
    Window target, proxy;          /* the window under the pointer that takes drops, and who gets the messages for it */
    int version;
    bool waiting, accepts, finished;
    Atom action, result;
} Drag;

/* A window can end between two calls: that is no reason to stop the program. */
static Display *mine;
static int (*before)(Display *, XErrorEvent *);
static int on_error(Display *d, XErrorEvent *e) { return d == mine || !before ? 0 : before(d, e); }

static unsigned long first_value(Drag *g, Window w, Atom property, Atom type) {
    Atom got;
    int format;
    unsigned long n = 0, left, value = 0;
    unsigned char *p = NULL;
    if (L.XGetWindowProperty(g->d, w, property, 0, 1, False, type, &got, &format, &n, &left, &p) == Success && p) {
        if (n && format == 32) value = *(unsigned long *)p;
        L.XFree(p);
    }
    return value;
}

static void send(Drag *g, int message, long l1, long l2, long l3, long l4) {
    XEvent e = { .xclient = { .type = ClientMessage, .window = g->target, .message_type = g->a[message], .format = 32,
                              .data.l = { (long)g->own, l1, l2, l3, l4 } } };
    L.XSendEvent(g->d, g->proxy, False, NoEventMask, &e);
    L.XFlush(g->d);
}

static bool is_ours(Drag *g, Window w) {
    XClassHint c = { NULL, NULL };
    bool yes = L.XGetClassHint(g->d, w, &c) && c.res_class && !strcasecmp(c.res_class, "conqueror");
    if (c.res_name) L.XFree(c.res_name);
    if (c.res_class) L.XFree(c.res_class);
    return yes;
}

static void find_target(Drag *g, int x, int y, Window *target, Window *proxy, int *version) {
    *target = None;
    Window w = g->root;
    for (int depth = 0; w && depth < 32; depth++) {
        Window other = first_value(g, w, g->a[PROXY], XA_WINDOW);
        if (other && first_value(g, other, g->a[PROXY], XA_WINDOW) != other) other = None;     /* left over from a program that ended */
        int v = (int)first_value(g, other ? other : w, g->a[AWARE], XA_ATOM);
        if (v >= 3 && (!g->data->token[0] || is_ours(g, w))) {
            *target = w;
            *proxy = other ? other : w;
            *version = v > 5 ? 5 : v;
            return;
        }
        Window child = None;
        int wx, wy;
        if (!L.XTranslateCoordinates(g->d, g->root, w, x, y, &wx, &wy, &child)) return;
        w = child;
    }
}

static void answer(Drag *g, const XSelectionRequestEvent *r) {
    XEvent e = { .xselection = { .type = SelectionNotify, .requestor = r->requestor, .selection = r->selection, .target = r->target,
                                 .property = r->property ? r->property : r->target, .time = r->time } };
    Atom p = e.xselection.property;
    if (r->target == g->a[TARGETS]) {
        Atom v[] = { g->a[TARGETS], g->a[URIS], g->a[GNOME], g->a[UTF8] };
        L.XChangeProperty(g->d, r->requestor, p, XA_ATOM, 32, PropModeReplace, (unsigned char *)v, SDL_arraysize(v));
    } else if (r->target == g->a[URIS] || r->target == g->a[GNOME] || r->target == g->a[UTF8]) {
        size_t n = 0;
        char *t = NULL;
        if (sd_make_lazy(g->data)) t = r->target == g->a[URIS] ? sd_uris(g->data, "\r\n", NULL, &n) : r->target == g->a[GNOME] ? sd_uris(g->data, "\n", "copy\n", &n) : sd_uris(g->data, "\n", NULL, &n);
        if (t) L.XChangeProperty(g->d, r->requestor, p, r->target, 8, PropModeReplace, (unsigned char *)t, (int)n);
        else e.xselection.property = None;
        free(t);
    } else e.xselection.property = None;
    L.XSendEvent(g->d, r->requestor, False, NoEventMask, &e);
    L.XFlush(g->d);
}

static void events(Drag *g) {
    while (L.XPending(g->d)) {
        XEvent e;
        L.XNextEvent(g->d, &e);
        if (e.type == SelectionRequest) answer(g, &e.xselectionrequest);
        else if (e.type == ClientMessage && (Window)e.xclient.data.l[0] == g->target) {
            if (e.xclient.message_type == g->a[STATUS]) {
                g->waiting = false;
                g->accepts = (e.xclient.data.l[1] & 1) != 0;
                g->result = g->accepts ? (Atom)e.xclient.data.l[4] : None;
            } else if (e.xclient.message_type == g->a[FINISHED]) {
                g->finished = true;
                if (g->version >= 5) {
                    g->accepts = (e.xclient.data.l[1] & 1) != 0;
                    g->result = g->accepts ? (Atom)e.xclient.data.l[2] : None;
                }
            }
        }
    }
}

/* Waits ms at most for something that a message changes. The window of the program stays alive, it can be the target. */
static void wait_for(Drag *g, const bool *flag, bool value, int ms) {
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    while (*flag != value && SDL_GetTicks() < end) {
        SDL_PumpEvents();
        events(g);
        SDL_Delay(4);
    }
}

bool sd_x11_drag(SDL_Window *w, PlatClipData *data, uint32_t allowed, uint32_t *effect, bool *cancelled) {
    const char *name = SDL_GetCurrentVideoDriver();
    if (!name || strcmp(name, "x11") || !load()) return false;
    Drag g = { .data = data };
    if (!(g.d = L.XOpenDisplay(NULL))) return false;
    mine = g.d;
    before = L.XSetErrorHandler(on_error);
    for (int i = 0; i < ATOMS; i++) g.a[i] = L.XInternAtom(g.d, names[i], False);
    g.root = (Window)SDL_GetNumberProperty(SDL_GetDisplayProperties(SDL_GetDisplayForWindow(w)), "SDL.display.x11.root", (Sint64)DefaultRootWindow(g.d));
    g.own = L.XCreateSimpleWindow(g.d, g.root, -10, -10, 1, 1, 0, 0, 0);
    L.XSelectInput(g.d, g.own, PropertyChangeMask);
    L.XChangeProperty(g.d, g.own, g.a[STAMP], XA_STRING, 8, PropModeReplace, (const unsigned char *)"", 0);
    XEvent stamp;
    L.XWindowEvent(g.d, g.own, PropertyChangeMask, &stamp);
    g.time = stamp.xproperty.time;
    L.XSetSelectionOwner(g.d, g.a[SELECTION], g.own, g.time);
    Atom can[3];
    int ncan = 0;
    if (allowed & PLAT_DROP_COPY) can[ncan++] = g.a[A_COPY];
    if (allowed & PLAT_DROP_MOVE) can[ncan++] = g.a[A_MOVE];
    if (allowed & PLAT_DROP_LINK) can[ncan++] = g.a[A_LINK];
    L.XChangeProperty(g.d, g.own, g.a[ACTIONS], XA_ATOM, 32, PropModeReplace, (unsigned char *)can, ncan);

    SDL_Cursor *cursor = SDL_GetCursor(), *no = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_NOT_ALLOWED), *yes = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_MOVE);
    int last_x = -1, last_y = -1, shown = -1;
    KeyCode escape = L.XKeysymToKeycode(g.d, XK_Escape);
    Uint64 asked = 0;
    bool stop = false, down = true;
    Atom sent = None;
    while (!stop && down) {
        SDL_PumpEvents();
        events(&g);
        Window r, c;
        int x = 0, y = 0, wx, wy;
        unsigned mask = 0;
        char keymap[32];
        L.XQueryPointer(g.d, g.root, &r, &c, &x, &y, &wx, &wy, &mask);
        L.XQueryKeymap(g.d, keymap);
        stop = (keymap[escape / 8] >> (escape % 8)) & 1;
        down = (mask & (Button1Mask | Button3Mask)) != 0;
        Atom want = (mask & ControlMask) && (mask & ShiftMask) ? g.a[A_LINK] : mask & Mod1Mask ? g.a[A_LINK] : mask & ShiftMask ? g.a[A_MOVE] : g.a[A_COPY];
        bool ok = false;
        for (int i = 0; i < ncan; i++) ok |= can[i] == want;
        if (!ok) want = ncan ? can[0] : g.a[A_COPY];
        Window t = None, p = None;
        int v = 0;
        find_target(&g, x, y, &t, &p, &v);
        if (t != g.target) {
            if (g.target) send(&g, LEAVE, 0, 0, 0, 0);
            g.target = t;
            g.proxy = p;
            g.version = v;
            g.waiting = g.accepts = false;
            last_x = -1;
            if (t) send(&g, ENTER, (long)v << 24, (long)g.a[URIS], (long)g.a[GNOME], (long)g.a[UTF8]);
        }
        if (g.waiting && SDL_GetTicks() - asked > 1500) g.waiting = false;      /* no answer: ask again */
        if (g.target && !g.waiting && (x != last_x || y != last_y || want != sent)) {
            send(&g, POSITION, 0, (long)x << 16 | (y & 0xFFFF), (long)g.time, (long)want);
            last_x = x;
            last_y = y;
            sent = want;
            asked = SDL_GetTicks();
            g.waiting = true;
        }
        int now = g.target && g.accepts;
        if (now != shown) { shown = now; SDL_SetCursor(now ? yes : no); }
        if (down && !stop) SDL_Delay(6);
    }
    /* SDL drops the release of the button when the pointer is not over its window, and then it ignores the next press. So it gets
     * one more release, after a round trip on its own connection: it also drops a release with the serial number of the last one. */
    SDL_PumpEvents();
    Display *theirs = SDL_GetPointerProperty(SDL_GetWindowProperties(w), SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
    if (theirs) L.XSync(theirs, False);
    Uint32 held = SDL_GetMouseState(NULL, NULL);
    Window window = (Window)SDL_GetNumberProperty(SDL_GetWindowProperties(w), SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    for (unsigned b = 1; b <= 3 && window; b++) {
        if (!(held & SDL_BUTTON_MASK(b))) continue;
        XEvent e = { .xbutton = { .type = ButtonRelease, .window = window, .root = g.root, .time = g.time, .button = b, .same_screen = True, .x = -1, .y = -1 } };
        L.XSendEvent(g.d, window, False, NoEventMask, &e);
    }
    L.XFlush(g.d);
    if (g.target) {
        if (!stop) wait_for(&g, &g.waiting, false, 1500);
        if (!stop && g.accepts) {
            g.finished = false;
            send(&g, DROP, 0, (long)g.time, 0, 0);
            wait_for(&g, &g.finished, true, 20000);       /* the target reads the names, and an archive makes its files */
        } else {
            send(&g, LEAVE, 0, 0, 0, 0);
            g.accepts = false;
        }
    }
    *effect = !g.target || !g.accepts || !g.finished ? PLAT_DROP_NONE : data->token[0] || g.result == g.a[A_MOVE] ? PLAT_DROP_MOVE
            : g.result == g.a[A_LINK] ? PLAT_DROP_LINK : PLAT_DROP_COPY;
    if (cancelled) *cancelled = stop;
    SDL_SetCursor(cursor);
    SDL_DestroyCursor(no);
    SDL_DestroyCursor(yes);
    L.XSync(g.d, False);
    L.XCloseDisplay(g.d);
    L.XSetErrorHandler(before);
    mine = NULL;
    return true;
}
