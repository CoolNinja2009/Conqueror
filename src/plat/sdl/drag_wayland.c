/* drag_wayland.c: a drag from the window to other programs in Wayland. SDL only receives drops, and it does not tell the
 * number ("serial") of the last button press, which a drag needs. So this file has its own pointer on SDL's connection,
 * with its own queue of events. libwayland-client loads at run time. */
#include "sdl.h"

#include <dlfcn.h>

/* The inline functions of the header use the names of the library. Here they are pointers that load() sets. */
#define wl_proxy_marshal_flags             (*cq_wl_proxy_marshal_flags)
#define wl_proxy_add_listener              (*cq_wl_proxy_add_listener)
#define wl_proxy_destroy                   (*cq_wl_proxy_destroy)
#define wl_proxy_get_version               (*cq_wl_proxy_get_version)
#define wl_proxy_set_user_data             (*cq_wl_proxy_set_user_data)
#define wl_proxy_get_user_data             (*cq_wl_proxy_get_user_data)
#define wl_proxy_create_wrapper            (*cq_wl_proxy_create_wrapper)
#define wl_proxy_wrapper_destroy           (*cq_wl_proxy_wrapper_destroy)
#define wl_proxy_set_queue                 (*cq_wl_proxy_set_queue)
#define wl_display_create_queue            (*cq_wl_display_create_queue)
#define wl_display_dispatch_queue_pending  (*cq_wl_display_dispatch_queue_pending)
#define wl_display_roundtrip_queue         (*cq_wl_display_roundtrip_queue)
#define wl_display_flush                   (*cq_wl_display_flush)
#define wl_registry_interface              (*cq_wl_registry_interface)
#define wl_seat_interface                  (*cq_wl_seat_interface)
#define wl_pointer_interface               (*cq_wl_pointer_interface)
#define wl_data_device_manager_interface   (*cq_wl_data_device_manager_interface)
#define wl_data_device_interface           (*cq_wl_data_device_interface)
#define wl_data_source_interface           (*cq_wl_data_source_interface)
#define wl_surface_interface               (*cq_wl_surface_interface)
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>
const struct wl_interface *cq_wl_registry_interface;
const struct wl_interface *cq_wl_seat_interface;
const struct wl_interface *cq_wl_pointer_interface;
const struct wl_interface *cq_wl_data_device_manager_interface;
const struct wl_interface *cq_wl_data_device_interface;
const struct wl_interface *cq_wl_data_source_interface;
const struct wl_interface *cq_wl_surface_interface;

static bool load(void) {
#define P(n) { (void *)&cq_wl_##n, "wl_" #n }
    static const struct { void *at; const char *name; } all[] = {
        P(proxy_marshal_flags), P(proxy_add_listener), P(proxy_destroy), P(proxy_get_version),
        P(proxy_set_user_data), P(proxy_get_user_data), P(proxy_create_wrapper), P(proxy_wrapper_destroy),
        P(proxy_set_queue), P(display_create_queue), P(display_dispatch_queue_pending), P(display_roundtrip_queue),
        P(display_flush), P(registry_interface), P(seat_interface), P(pointer_interface),
        P(data_device_manager_interface), P(data_device_interface), P(data_source_interface), P(surface_interface),
    };
#undef P
    void *h = dlopen("libwayland-client.so.0", RTLD_NOW | RTLD_LOCAL);
    for (size_t i = 0; h && i < SDL_arraysize(all); i++) {
        void *p = dlsym(h, all[i].name);
        if (!p) return false;
        memcpy(all[i].at, &p, sizeof p);
    }
    return h != NULL;
}

static struct {
    struct wl_display *display;
    struct wl_event_queue *queue;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct wl_data_device_manager *manager;
    struct wl_data_device *device;
    uint32_t serial;                            /* of the last press of a button */
    /* the drag that runs */
    PlatClipData *data;
    bool ended, done;
    uint32_t action;
} S;

/* ---- the pointer ---- */

static void enter(void *u, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) { (void)u; (void)p; (void)serial; (void)s; (void)x; (void)y; }
static void leave(void *u, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) { (void)u; (void)p; (void)serial; (void)s; }
static void motion(void *u, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y) { (void)u; (void)p; (void)time; (void)x; (void)y; }
static void button(void *u, struct wl_pointer *p, uint32_t serial, uint32_t time, uint32_t b, uint32_t state) {
    (void)u; (void)p; (void)time; (void)b;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) S.serial = serial;
}
static void axis(void *u, struct wl_pointer *p, uint32_t time, uint32_t a, wl_fixed_t v) { (void)u; (void)p; (void)time; (void)a; (void)v; }
static const struct wl_pointer_listener pointer_events = { .enter = enter, .leave = leave, .motion = motion, .button = button, .axis = axis };

static void capabilities(void *u, struct wl_seat *seat, uint32_t caps) {
    (void)u;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !S.pointer) {
        S.pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(S.pointer, &pointer_events, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && S.pointer) {       /* the mouse is away: the next one needs a new pointer */
        wl_pointer_destroy(S.pointer);
        S.pointer = NULL;
    }
}
static const struct wl_seat_listener seat_events = { .capabilities = capabilities };

static void global(void *u, struct wl_registry *r, uint32_t name, const char *face, uint32_t version) {
    (void)u;
    if (!strcmp(face, "wl_seat") && !S.seat) {
        S.seat = wl_registry_bind(r, name, &wl_seat_interface, 1);
        wl_seat_add_listener(S.seat, &seat_events, NULL);
    } else if (!strcmp(face, "wl_data_device_manager") && !S.manager)
        S.manager = wl_registry_bind(r, name, &wl_data_device_manager_interface, version < 3 ? version : 3);
}
static void global_remove(void *u, struct wl_registry *r, uint32_t name) { (void)u; (void)r; (void)name; }
static const struct wl_registry_listener registry_events = { .global = global, .global_remove = global_remove };

/* The device also tells about the drops of others. SDL takes those, so the answers here are empty. */
static void d_offer(void *u, struct wl_data_device *d, struct wl_data_offer *o) { (void)u; (void)d; if (o) wl_proxy_destroy((struct wl_proxy *)o); }
static void d_enter(void *u, struct wl_data_device *d, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *o) { (void)u; (void)d; (void)serial; (void)s; (void)x; (void)y; (void)o; }
static void d_leave(void *u, struct wl_data_device *d) { (void)u; (void)d; }
static void d_motion(void *u, struct wl_data_device *d, uint32_t time, wl_fixed_t x, wl_fixed_t y) { (void)u; (void)d; (void)time; (void)x; (void)y; }
static void d_drop(void *u, struct wl_data_device *d) { (void)u; (void)d; }
static void d_selection(void *u, struct wl_data_device *d, struct wl_data_offer *o) { (void)u; (void)d; (void)o; }
static const struct wl_data_device_listener device_events = { d_offer, d_enter, d_leave, d_motion, d_drop, d_selection };

static bool SDLCALL dispatch(void *user, SDL_Event *e) {
    (void)user; (void)e;
    if (S.queue) wl_display_dispatch_queue_pending(S.display, S.queue);
    return true;
}

/* At the start of the program: the press that starts a drag must come to this pointer too. */
void sd_wayland_watch(void) {
    static bool tried;
    const char *name = SDL_GetCurrentVideoDriver();
    if (tried || !name || strcmp(name, "wayland")) return;
    tried = true;
    S.display = SDL_GetPointerProperty(SDL_GetWindowProperties(sd_window()), SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, NULL);
    if (!S.display || !load() || !(S.queue = wl_display_create_queue(S.display))) return;
    struct wl_display *own = wl_proxy_create_wrapper(S.display);
    if (!own) return;
    wl_proxy_set_queue((struct wl_proxy *)own, S.queue);      /* all that comes from it uses the queue */
    struct wl_registry *r = wl_display_get_registry(own);
    wl_proxy_wrapper_destroy(own);
    wl_registry_add_listener(r, &registry_events, NULL);
    wl_display_roundtrip_queue(S.display, S.queue);
    wl_display_roundtrip_queue(S.display, S.queue);           /* the abilities of the seat */
    if (S.manager && S.seat) {
        S.device = wl_data_device_manager_get_data_device(S.manager, S.seat);
        wl_data_device_add_listener(S.device, &device_events, NULL);
        SDL_AddEventWatch(dispatch, NULL);
    }
}

/* ---- the source of a drag ---- */

static void s_target(void *u, struct wl_data_source *s, const char *mime) { (void)u; (void)s; (void)mime; }
static void s_send(void *u, struct wl_data_source *s, const char *mime, int32_t fd) {
    (void)u; (void)s;
    size_t n = 0, at = 0;
    char *t = NULL;
    if (sd_make_lazy(S.data))
        t = !strcmp(mime, "text/uri-list") ? sd_uris(S.data, "\r\n", NULL, &n) : !strncmp(mime, "x-special", 9) ? sd_uris(S.data, "\n", "copy\n", &n) : sd_uris(S.data, "\n", NULL, &n);
    while (t && at < n) {
        ssize_t k = write(fd, t + at, n - at);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        at += (size_t)k;
    }
    free(t);
    close(fd);
}
static void s_cancelled(void *u, struct wl_data_source *s) { (void)u; (void)s; S.ended = true; }
static void s_dropped(void *u, struct wl_data_source *s) { (void)u; (void)s; }
static void s_finished(void *u, struct wl_data_source *s) { (void)u; (void)s; S.done = S.ended = true; }
static void s_action(void *u, struct wl_data_source *s, uint32_t action) { (void)u; (void)s; S.action = action; }
static const struct wl_data_source_listener source_events = { s_target, s_send, s_cancelled, s_dropped, s_finished, s_action };

bool sd_wayland_drag(SDL_Window *w, PlatClipData *data, uint32_t allowed, uint32_t *effect, bool *cancelled) {
    struct wl_surface *surface = SDL_GetPointerProperty(SDL_GetWindowProperties(w), SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, NULL);
    if (!S.device || !surface || !S.serial) return false;
    S.data = data;
    S.ended = S.done = false;
    S.action = 0;
    struct wl_data_source *s = wl_data_device_manager_create_data_source(S.manager);
    if (!s) return false;
    wl_data_source_add_listener(s, &source_events, NULL);
    wl_data_source_offer(s, "text/uri-list");
    if (!data->token[0]) {
        wl_data_source_offer(s, "x-special/gnome-copied-files");
        wl_data_source_offer(s, "text/plain;charset=utf-8");
    }
    bool actions = wl_proxy_get_version((struct wl_proxy *)s) >= 3;
    if (actions) wl_data_source_set_actions(s, (allowed & PLAT_DROP_MOVE ? WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE : 0u) | WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
    wl_data_device_start_drag(S.device, s, surface, NULL, S.serial);
    S.serial = 0;
    /* The desktop ends each drag with "cancelled" or "finished". Before version 3 there is only "cancelled". */
    while (!S.ended && wl_display_flush(S.display) >= 0) {
        SDL_PumpEvents();
        if (wl_display_dispatch_queue_pending(S.display, S.queue) < 0) break;
        if (!actions && !SDL_GetMouseState(NULL, NULL)) break;
        SDL_Delay(6);
    }
    wl_data_source_destroy(s);
    wl_display_flush(S.display);
    *effect = !S.done ? PLAT_DROP_NONE : data->token[0] || S.action & WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE ? PLAT_DROP_MOVE : PLAT_DROP_COPY;
    if (cancelled) *cancelled = false;                 /* Wayland does not tell if it was Esc or a drop on nothing */
    S.data = NULL;
    return true;
}
