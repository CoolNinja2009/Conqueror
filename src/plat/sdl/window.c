/* window.c: the main window, system input and system dialogs with SDL3 (plat_window.h, plat_ui.h, parts of plat_shell.h). */
#include "sdl.h"

#include <poll.h>

#include "../linux/desktop.h"
#include "../linux/image.h"
#include "../plat_shell.h"
#include "../plat_ui.h"
#include "../plat_window.h"

SDL_Window *sd_window(void) {
    int n = 0;
    SDL_Window **w = SDL_GetWindows(&n), *first = NULL;
    for (int i = 0; w && i < n; i++) if (!(SDL_GetWindowFlags(w[i]) & (SDL_WINDOW_POPUP_MENU | SDL_WINDOW_TOOLTIP))) { first = w[i]; break; }
    SDL_free(w);
    return first;
}
float sd_density(void) {
    SDL_Window *w = sd_window();
    float d = w ? SDL_GetWindowPixelDensity(w) : 1;
    return d > 0 ? d : 1;
}

/* ---- the place of the window ---- */

/* Wayland tells no program where its window or the pointer is on the screen. Then the values are those in the window. */
void plat_window_cursor(int *sx, int *sy) {
    float x = 0, y = 0;
    SDL_GetGlobalMouseState(&x, &y);
    *sx = (int)x;
    *sy = (int)y;
}

void plat_window_place(int sx, int sy, float lx, float ly) {
    SDL_Window *w = sd_window();
    if (!w) return;
    if (SDL_GetWindowFlags(w) & SDL_WINDOW_MAXIMIZED) { SDL_RestoreWindow(w); SDL_SyncWindow(w); }
    float k = SDL_GetWindowDisplayScale(w) / SDL_GetWindowPixelDensity(w);
    if (!(k > 0)) k = 1;
    int x = sx - (int)(lx * k), y = sy - (int)(ly * k), ww, wh;
    SDL_Rect area;
    SDL_Point p = { sx, sy };
    SDL_GetWindowSize(w, &ww, &wh);
    if (SDL_GetDisplayUsableBounds(SDL_GetDisplayForPoint(&p), &area)) {
        if (x + ww > area.x + area.w) x = area.x + area.w - ww;
        if (y + wh > area.y + area.h) y = area.y + area.h - wh;
        if (x < area.x) x = area.x;
        if (y < area.y) y = area.y;
    }
    SDL_SetWindowPosition(w, x, y);
}
bool plat_window_front(void) {
    SDL_Window *w = sd_window();
    if (!w || (SDL_GetWindowFlags(w) & SDL_WINDOW_HIDDEN)) return false;
    if (SDL_GetWindowFlags(w) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(w);
    SDL_RaiseWindow(w);
    return (SDL_GetWindowFlags(w) & SDL_WINDOW_INPUT_FOCUS) != 0;
}
bool plat_window_fullscreen_on(void) {
    SDL_Window *w = sd_window();
    return w && (SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN);
}

bool plat_window_fullscreen(void) {
    SDL_Window *w = sd_window();
    if (!w) return false;
    bool on = !(SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN);
    return SDL_SetWindowFullscreen(w, on) ? on : !on;
}
bool plat_window_hide_other(int64_t window) { (void)window; return false; }
int  plat_window_hidden(int64_t window) { (void)window; return 0; }
void plat_window_give_back(int64_t window) { (void)window; }

void plat_window_own(int64_t owner) {
    SDL_Window *w = sd_window();
    (void)owner;
    if (w) SDL_SetWindowPosition(w, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
}
void plat_window_hide(void) {
    int n = 0;
    SDL_Window **w = SDL_GetWindows(&n);
    for (int i = 0; w && i < n; i++) SDL_HideWindow(w[i]);
    SDL_free(w);
}

void plat_window_failed(const char *app) {
    char why[1200], text[2000];
    snprintf(why, sizeof why, "%s", SDL_GetError());
    bool screen = SDL_WasInit(SDL_INIT_VIDEO) || SDL_Init(SDL_INIT_VIDEO);
    if (screen) snprintf(text, sizeof text, "%s needs a graphics driver with Vulkan, and this computer has none that works.\n\n"
                         "Install the Vulkan driver of your graphics card. The package mesa-vulkan-drivers has the drivers\n"
                         "for AMD and Intel cards, and a driver that needs no card. On Arch Linux, install vulkan-radeon,\n"
                         "vulkan-intel, nvidia-utils or vulkan-swrast.", app);
    else snprintf(text, sizeof text, "%s found no screen. Start it in a desktop session (Wayland or X11).", app);
    fprintf(stderr, "%s\n(%s)\n", text, why);
    if (screen) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, app, text, NULL);
}

/* ---- the user interface ---- */

void plat_ui_thread_begin(void) {
    /* the name that connects the window with conqueror.desktop (icon and task bar) */
    if (!SDL_GetHint(SDL_HINT_APP_ID)) SDL_SetHint(SDL_HINT_APP_ID, "conqueror");
    SDL_SetHint(SDL_HINT_APP_NAME, "Conqueror");
}
void plat_ui_thread_end(void) {}
void *plat_ui_owner(void) { return NULL; }

bool plat_ui_shell_open(const PlatChar *verb, const PlatChar *file, const PlatChar *args, const PlatChar *dir, bool owned) {
    (void)verb; (void)owned;
    if (args && args[0]) return plat_shell_run(file, args, dir);
    char *f = px_u8(file), *d = px_u8(dir), found[PATH_MAX];
    bool ok = false;
    if (f) {
        if (!strchr(f, '/') && !strchr(f, ':') && px_find_program(f, found, sizeof found)) {     /* a program by its name */
            char *v[] = { found, NULL };
            ok = lx_start(v, d, false);
        } else ok = lx_open(f, d);
    }
    PlatErr e = plat_last_error();
    free(f);
    free(d);
    plat_set_last_error(e);
    return ok;
}
bool plat_ui_mouse_button_held(void) { return (SDL_GetGlobalMouseState(NULL, NULL) & (SDL_BUTTON_LMASK | SDL_BUTTON_RMASK)) != 0; }
bool plat_ui_menu_key_held(void) { return SDL_GetKeyboardFocus() && (SDL_GetModState() & SDL_KMOD_ALT); }
bool plat_ui_display_name(const PlatChar *path, PlatChar *out, int cap) { return plat_shell_item(path, out, cap, NULL); }

bool plat_shell_clip_text(const PlatChar *text) {
    char *t = px_u8(text);
    bool ok = t && SDL_SetClipboardText(t);
    free(t);
    return ok;
}

bool plat_shell_window_icon(int id) {
    static const int png[] = { 0, 101, 102, 103 };          /* the pictures in linux/appdata.c */
    SDL_Window *w = sd_window();
    int size = 0, ww, hh;
    const void *data = id >= 1 && id <= 3 ? plat_shell_app_data(png[id], &size) : NULL;
    unsigned char *px = w && data ? lx_image_decode(data, (size_t)size, &ww, &hh) : NULL;
    if (!px) return false;
    SDL_Surface *s = SDL_CreateSurfaceFrom(ww, hh, SDL_PIXELFORMAT_RGBA32, px, ww * 4);
    bool ok = s && SDL_SetWindowIcon(w, s);
    SDL_DestroySurface(s);
    free(px);
    return ok;
}

/* The window stays alive while the picker is open: SDL answers the questions of the desktop. */
int plat_shell_dialog_wait(PlatProc *child, PlatFile *pipe, char **data) {
    size_t used = 0, cap = 0;
    uint32_t code = 2;
    bool failed = false, open = true;
    while (open) {
        struct pollfd p = { pipe->fd, POLLIN, 0 };
        int r = poll(&p, 1, 30);
        if (r > 0) {
            char block[8192];
            ssize_t n = read(pipe->fd, block, sizeof block);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { open = false; break; }
            if (!failed && used + (size_t)n + 1 > cap) {
                char *m = realloc(*data, cap = (used + (size_t)n + 1) * 2);
                if (m) *data = m;
                else failed = true;
            }
            if (!failed) { memcpy(*data + used, block, (size_t)n); used += (size_t)n; (*data)[used] = 0; }
        } else if (SDL_WasInit(SDL_INIT_VIDEO)) SDL_PumpEvents();
    }
    for (int i = 0; i < 200 && !plat_proc_exit_code(child, &code); i++) plat_wait(child, 50);
    return failed ? 2 : (int)code;
}

bool plat_window_two_gpus(void) { return false; }     /* no choice in Settings yet */
