/* dnd.c: drag and drop with SDL3 (plat_dnd.h). SDL gives the files of a drop at its end, so the target gets "enter" with
 * the position and the files come with the drop. */
#include "sdl.h"

#define TAB_PATH "/conqueror-tab/"        /* no real folder: other programs find nothing there */

static const PlatDropTarget *target;
static PlatClipData *coming;
static float at_x, at_y;
static bool inside;
static int own = -1;                       /* what this window did with a drop of its own drag */

static uint32_t keys(void) {
    SDL_Keymod m = SDL_GetModState();
    return (m & SDL_KMOD_CTRL ? PLAT_DRAG_CTRL : 0u) | (m & SDL_KMOD_SHIFT ? PLAT_DRAG_SHIFT : 0u) | (m & SDL_KMOD_ALT ? PLAT_DRAG_ALT : 0u);
}

static bool SDLCALL drop_event(void *user, SDL_Event *e) {
    (void)user;
    if (!target || e->type < SDL_EVENT_DROP_FILE || e->type > SDL_EVENT_DROP_POSITION) return true;
    const uint32_t all = PLAT_DROP_COPY | PLAT_DROP_MOVE | PLAT_DROP_LINK;
    float k = sd_density();
    switch (e->type) {
    case SDL_EVENT_DROP_BEGIN:
        plat_clip_data_release(coming);
        coming = sd_data();
        inside = false;
        break;
    case SDL_EVENT_DROP_POSITION:
        at_x = e->drop.x * k;
        at_y = e->drop.y * k;
        break;
    case SDL_EVENT_DROP_FILE:
        if (!coming) coming = sd_data();
        if (coming && e->drop.data) {
            if (e->drop.data[0] == '/') sd_add_file(coming, e->drop.data);
            else sd_read_uris(coming, e->drop.data, strlen(e->drop.data));
        }
        break;
    case SDL_EVENT_DROP_TEXT:
        if (!coming) coming = sd_data();
        if (coming && e->drop.data && !coming->text) {
            if (!strncmp(e->drop.data, "file://", 7)) sd_read_uris(coming, e->drop.data, strlen(e->drop.data));
            else {
                coming->text = strdup(e->drop.data);
                coming->url = !strncmp(e->drop.data, "http://", 7) || !strncmp(e->drop.data, "https://", 8);
            }
        }
        break;
    case SDL_EVENT_DROP_COMPLETE:
        if (e->drop.x || e->drop.y) { at_x = e->drop.x * k; at_y = e->drop.y * k; }
        if (coming && (coming->count || coming->text)) {
            int x = (int)at_x, y = (int)at_y;
            size_t k = strlen(TAB_PATH);
            if (coming->count == 1 && !strncmp(coming->file[0], TAB_PATH, k)) {
                snprintf(coming->token, sizeof coming->token, "%s", coming->file[0] + k);
                coming->count = 0;
                free(coming->file[0]);
            }
            target->enter(coming, keys(), x, y, all);
            target->over(keys(), x, y, all);
            uint32_t effect = target->drop_at(keys(), x, y, all);
            if (effect) effect = target->drop(coming, effect);
            else target->leave();
            own = (int)effect;
        }
        plat_clip_data_release(coming);
        coming = NULL;
        break;
    default: break;
    }
    return true;
}

bool plat_dnd_register(const PlatDropTarget *t) {
    static bool on;
    if (!sd_window()) return false;
    target = t;
    sd_wayland_watch();
    if (!on) on = SDL_AddEventWatch(drop_event, NULL);
    return on;
}

int plat_dnd_files(PlatDragData *d, PlatChar ***out) {
    *out = NULL;
    if (!d) return 0;
    if (d->lazy) sd_make_lazy(d);
    PlatChar **v = d->count ? calloc((size_t)d->count, sizeof *v) : NULL;
    int n = 0;
    for (int i = 0; v && i < d->count; i++) if ((v[n] = px_wide(d->file[i])) != NULL) n++;
    if (!n) { free(v); v = NULL; }
    *out = v;
    return n;
}
PlatChar *plat_dnd_text(PlatDragData *d, bool *url) {
    if (url) *url = d && d->url;
    return d && d->text ? px_wide(d->text) : NULL;
}
void plat_dnd_describe(PlatDragData *d, PlatDropImage image, const PlatChar *message, const PlatChar *insert) { (void)d; (void)image; (void)message; (void)insert; }
bool plat_dnd_right_down(void) { return (SDL_GetGlobalMouseState(NULL, NULL) & SDL_BUTTON_RMASK) != 0; }
uint32_t plat_dnd_choose(int x, int y, uint32_t allowed, uint32_t preferred, const PlatChar *const labels[4]) { (void)x; (void)y; (void)labels; return preferred & allowed; }
void plat_dnd_report_moved(PlatDragData *d) { if (d) d->moved = true; }

PlatDragData *plat_dnd_lazy_files(PlatDragFilesFn files, PlatDragEndFn end, void *ctx) {
    PlatClipData *d = sd_data();
    if (!d) { if (end) end(ctx); return NULL; }
    d->lazy = files;
    d->end = end;
    d->ctx = ctx;
    d->effect = PLAT_DROP_COPY;
    return d;
}
/* Waits for the release of the button. True when the user pressed Esc. */
static bool wait_release(void) {
    for (;;) {
        SDL_PumpEvents();
        const bool *k = SDL_GetKeyboardState(NULL);
        if (k && k[SDL_SCANCODE_ESCAPE]) return true;
        if (!(SDL_GetGlobalMouseState(NULL, NULL) & (SDL_BUTTON_LMASK | SDL_BUTTON_RMASK)) && !SDL_GetMouseState(NULL, NULL)) return false;
        SDL_Delay(10);
    }
}
static uint32_t drag(PlatDragData *d, uint32_t allowed, bool *cancelled) {
    uint32_t effect = PLAT_DROP_NONE;
    bool stop = false;
    SDL_Window *w = sd_window();
    if (!d) return effect;
    own = -1;
    if (w && !sd_x11_drag(w, d, allowed, &effect, &stop) && !sd_wayland_drag(w, d, allowed, &effect, &stop)) stop = wait_release();
    if (cancelled) *cancelled = stop;
    if (own >= 0) effect = (uint32_t)own;
    plat_clip_data_release(d);
    return effect;
}
uint32_t plat_dnd_drag_out(PlatDragData *d, uint32_t allowed) { return drag(d, allowed, NULL); }
/* Wayland keeps the release of a drag for itself. */
void plat_dnd_end_button(void) {
    SDL_Window *w = sd_window();
    if (!w || !(SDL_GetMouseState(NULL, NULL) & SDL_BUTTON_LMASK)) return;
    SDL_Event e = { .button = { .type = SDL_EVENT_MOUSE_BUTTON_UP, .windowID = SDL_GetWindowID(w), .button = SDL_BUTTON_LEFT, .x = -1, .y = -1 } };
    SDL_PushEvent(&e);
}
void plat_dnd_cursor(int *x, int *y) {
    float gx = 0, gy = 0;
    int wx = 0, wy = 0;
    SDL_Window *w = sd_window();
    float k = sd_density();
    if (w && SDL_GetMouseFocus() == w) SDL_GetMouseState(&gx, &gy);
    else {
        SDL_GetGlobalMouseState(&gx, &gy);
        if (w) SDL_GetWindowPosition(w, &wx, &wy);
    }
    *x = (int)((gx - (float)wx) * k);
    *y = (int)((gy - (float)wy) * k);
}
bool plat_dnd_button_down(void) { return (SDL_GetGlobalMouseState(NULL, NULL) & SDL_BUTTON_LMASK) != 0; }
/* SDL can't tell which window is at the pointer. The keyboard tells when a different window has the front. */
bool plat_dnd_elsewhere(void) {
    SDL_Window *w = sd_window();
    return w && !SDL_GetKeyboardFocus();
}

PlatDragData *plat_dnd_tab_data(const char *token, const PlatChar *title, bool dark) {
    (void)dark;
    PlatClipData *d = sd_data();
    if (!d) return NULL;
    snprintf(d->token, sizeof d->token, "%s", token);
    d->title = px_u8(title);
    return d;
}
bool plat_dnd_tab_token(PlatDragData *d, char *out, int cap) {
    if (!d || !d->token[0]) return false;
    return snprintf(out, (size_t)cap, "%s", d->token) < cap;
}
/* The other window is a Conqueror too. The file name in the drag is the token (sd_add_file knows it). */
uint32_t plat_dnd_drag_tab(PlatDragData *d, bool *cancelled) {
    if (d) {
        char p[sizeof d->token + 32];
        snprintf(p, sizeof p, TAB_PATH "%s", d->token);
        sd_add_file(d, p);
    }
    return drag(d, PLAT_DROP_MOVE, cancelled);
}
