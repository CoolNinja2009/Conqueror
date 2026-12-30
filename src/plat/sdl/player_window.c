/* player_window.c: the window of Conqueror Player and its other system calls with SDL3 (plat_player_window.h).
 *
 * There is one window. libmpv cannot draw in a window of another program in Wayland, so plat_playwin_video_id gives 0 and
 * the player draws the picture of mpv itself (src/play/picture.c). A filter takes the keys, the wheel and Ctrl+drag before
 * Bare sees them and gives them to mpv under its own names. */
#include "sdl.h"

#include "../linux/desktop.h"
#include "../plat_paths.h"
#include "../plat_player_window.h"
#include "../plat_shell.h"

static const PlatPlayHooks *H;
static SDL_Window *W;
static bool pip, held;            /* held: Ctrl+drag, mpv has the left button */
static char held_key[64];

static PlatPlayKey play_key(SDL_Keycode k) {
    switch (k) {
    case SDLK_ESCAPE: return PLAT_PLAYKEY_ESCAPE;
    case SDLK_TAB: return PLAT_PLAYKEY_TAB;
    case SDLK_RETURN: case SDLK_KP_ENTER: return PLAT_PLAYKEY_RETURN;
    case SDLK_SPACE: return PLAT_PLAYKEY_SPACE;
    case SDLK_LEFT: return PLAT_PLAYKEY_LEFT;
    case SDLK_RIGHT: return PLAT_PLAYKEY_RIGHT;
    case SDLK_UP: return PLAT_PLAYKEY_UP;
    case SDLK_DOWN: return PLAT_PLAYKEY_DOWN;
    case SDLK_HOME: return PLAT_PLAYKEY_HOME;
    case SDLK_END: return PLAT_PLAYKEY_END;
    case SDLK_COMMA: return PLAT_PLAYKEY_COMMA;
    case SDLK_P: return PLAT_PLAYKEY_P;
    case SDLK_DELETE: return PLAT_PLAYKEY_DELETE;
    default: return PLAT_PLAYKEY_OTHER;
    }
}

bool plat_playwin_held(PlatPlayMod m) {
    return (SDL_GetModState() & (m == PLAT_PLAYMOD_SHIFT ? SDL_KMOD_SHIFT : m == PLAT_PLAYMOD_CTRL ? SDL_KMOD_CTRL : SDL_KMOD_ALT)) != 0;
}

/* ---- keys and the mouse, with the names of mpv's input.conf ---- */

static void key_name(SDL_Keymod m, const char *name, char *out, size_t cap) {
    snprintf(out, cap, "%s%s%s%s", m & SDL_KMOD_SHIFT ? "Shift+" : "", m & SDL_KMOD_CTRL ? "Ctrl+" : "",
             m & SDL_KMOD_ALT ? "Alt+" : "", name);
}

/* mpv makes the picture larger around the pointer, so it must know where the pointer is. Outside the window: the middle. */
static void sync_mouse(void) {
    static int sent_x = -1, sent_y = -1;
    float fx, fy, d = sd_density();
    int w = 0, h = 0;
    if (!H->ready()) return;
    SDL_GetWindowSizeInPixels(W, &w, &h);
    SDL_GetMouseState(&fx, &fy);
    int x = (int)(fx * d), y = (int)(fy * d);
    if (SDL_GetMouseFocus() != W && !held) { x = w / 2; y = h / 2; }
    if (x == sent_x && y == sent_y) return;
    sent_x = x;
    sent_y = y;
    char sx[16], sy[16];
    snprintf(sx, sizeof sx, "%d", x);
    snprintf(sy, sizeof sy, "%d", y);
    H->command("mouse", sx, sy);
}

static void send_key(SDL_Keymod m, const char *name, const char *scale) {
    char k[64];
    key_name(m, name, k, sizeof k);
    sync_mouse();
    H->command("keypress", k, scale);
}

static const char *special_key(const SDL_KeyboardEvent *e, char *buf, size_t cap) {
    static const struct { SDL_Scancode code; const char *name, *off; } pad[] = {      /* off: without Num Lock */
        { SDL_SCANCODE_KP_0, "KP0", "KP_INS" }, { SDL_SCANCODE_KP_1, "KP1", "KP_END" }, { SDL_SCANCODE_KP_2, "KP2", "KP_DOWN" },
        { SDL_SCANCODE_KP_3, "KP3", "KP_PGDWN" }, { SDL_SCANCODE_KP_4, "KP4", "KP_LEFT" }, { SDL_SCANCODE_KP_5, "KP5", "KP_BEGIN" },
        { SDL_SCANCODE_KP_6, "KP6", "KP_RIGHT" }, { SDL_SCANCODE_KP_7, "KP7", "KP_HOME" }, { SDL_SCANCODE_KP_8, "KP8", "KP_UP" },
        { SDL_SCANCODE_KP_9, "KP9", "KP_PGUP" }, { SDL_SCANCODE_KP_PERIOD, "KP_DEC", "KP_DEL" },
        { SDL_SCANCODE_KP_ENTER, "KP_ENTER", NULL }, { SDL_SCANCODE_KP_PLUS, "KP_ADD", NULL }, { SDL_SCANCODE_KP_MINUS, "KP_SUBTRACT", NULL },
        { SDL_SCANCODE_KP_MULTIPLY, "KP_MULTIPLY", NULL }, { SDL_SCANCODE_KP_DIVIDE, "KP_DIVIDE", NULL },
    };
    static const struct { SDL_Keycode key; const char *name; } other[] = {
        { SDLK_LEFT, "LEFT" }, { SDLK_UP, "UP" }, { SDLK_RIGHT, "RIGHT" }, { SDLK_DOWN, "DOWN" }, { SDLK_INSERT, "INS" },
        { SDLK_DELETE, "DEL" }, { SDLK_HOME, "HOME" }, { SDLK_END, "END" }, { SDLK_PAGEUP, "PGUP" }, { SDLK_PAGEDOWN, "PGDWN" },
        { SDLK_ESCAPE, "ESC" }, { SDLK_BACKSPACE, "BS" }, { SDLK_TAB, "TAB" }, { SDLK_RETURN, "ENTER" }, { SDLK_PAUSE, "PAUSE" },
        { SDLK_SLEEP, "SLEEP" }, { SDLK_PRINTSCREEN, "PRINT" }, { SDLK_APPLICATION, "MENU" }, { SDLK_MENU, "MENU" }, { SDLK_CANCEL, "CANCEL" },
        { SDLK_MEDIA_PLAY_PAUSE, "PLAYPAUSE" }, { SDLK_MEDIA_PLAY, "PLAY" }, { SDLK_MEDIA_PAUSE, "PAUSEONLY" },
        { SDLK_MEDIA_NEXT_TRACK, "NEXT" }, { SDLK_MEDIA_PREVIOUS_TRACK, "PREV" }, { SDLK_MEDIA_STOP, "STOP" },
        { SDLK_AC_BACK, "GO_BACK" }, { SDLK_AC_FORWARD, "GO_FORWARD" }, { SDLK_AC_SEARCH, "SEARCH" },
        { SDLK_AC_BOOKMARKS, "FAVORITES" }, { SDLK_AC_HOME, "HOMEPAGE" },
    };
    for (size_t i = 0; i < SDL_arraysize(pad); i++)
        if (e->scancode == pad[i].code) return pad[i].off && !(e->mod & SDL_KMOD_NUM) ? pad[i].off : pad[i].name;
    for (size_t i = 0; i < SDL_arraysize(other); i++) if (e->key == other[i].key) return other[i].name;
    if (e->key >= SDLK_F1 && e->key <= SDLK_F12) snprintf(buf, cap, "F%d", (int)(e->key - SDLK_F1) + 1);
    else if (e->key >= SDLK_F13 && e->key <= SDLK_F24) snprintf(buf, cap, "F%d", (int)(e->key - SDLK_F13) + 13);
    else return NULL;
    return buf;
}

/* True: the key ends here. */
static bool key_down(const SDL_KeyboardEvent *e) {
    H->input();
    if (H->typing() && !(e->key == SDLK_ESCAPE || (e->key == SDLK_COMMA && (e->mod & SDL_KMOD_CTRL)))) return false;
    if (H->wants_key(play_key(e->key))) return false;
    if (H->key(play_key(e->key))) return true;
    if ((e->key == SDLK_RETURN || e->key == SDLK_KP_ENTER) && (e->mod & SDL_KMOD_ALT) && !(e->mod & SDL_KMOD_CTRL)) {
        H->command("cycle", "fullscreen", NULL);
        return true;
    }
    char b[16];
    const char *name = special_key(e, b, sizeof b);
    if (name) { send_key(e->mod, name, NULL); return true; }
    /* the character of the key in the layout: Shift and Caps Lock are in it, so only Ctrl and Alt stay in the name */
    SDL_Keycode c = SDL_GetKeyFromScancode(e->scancode, e->mod & ~(SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI), false);
    if (c < 0x20 || c == 0x7F || c > 0x10FFFF) return true;       /* a modifier or a dead key */
    if (c == ' ') name = "SPACE";
    else if (c == '#') name = "SHARP";                            /* '#' starts a comment in mpv's key syntax */
    else { *SDL_UCS4ToUTF8(c, b) = 0; name = b; }
    send_key(e->mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT), name, NULL);
    return true;
}

static void wheel(const SDL_MouseWheelEvent *e) {
    H->input();
    if (H->over_controls()) return;
    char scale[32];
    if (e->y != 0) {
        snprintf(scale, sizeof scale, "%f", (double)SDL_fabsf(e->y));
        send_key(SDL_GetModState(), e->y > 0 ? "WHEEL_UP" : "WHEEL_DOWN", scale);
    }
    if (e->x != 0) {
        snprintf(scale, sizeof scale, "%f", (double)SDL_fabsf(e->x));
        send_key(SDL_GetModState(), e->x > 0 ? "WHEEL_RIGHT" : "WHEEL_LEFT", scale);
    }
}

static void let_go(void) {
    if (!held) return;
    held = false;
    H->command("keyup", held_key, NULL);
    SDL_CaptureMouse(false);
}

/* False: Bare does not get the event. */
static bool SDLCALL filter(void *user, SDL_Event *e) {
    (void)user;
    if (!H || !W) return true;
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: return !key_down(&e->key);
    case SDL_EVENT_MOUSE_MOTION: sync_mouse(); return true;
    case SDL_EVENT_MOUSE_WHEEL: wheel(&e->wheel); return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.button == SDL_BUTTON_LEFT && !held && (SDL_GetModState() & SDL_KMOD_CTRL) && !pip && !H->typing() && !H->over_controls()) {
            key_name(SDL_GetModState(), "MBTN_LEFT", held_key, sizeof held_key);      /* mpv moves the picture */
            sync_mouse();
            held = true;
            H->command("keydown", held_key, NULL);
            SDL_CaptureMouse(true);
            return false;
        }
        if (e->button.button == SDL_BUTTON_X1 || e->button.button == SDL_BUTTON_X2) {
            send_key(SDL_GetModState(), e->button.button == SDL_BUTTON_X1 ? "MBTN_BACK" : "MBTN_FORWARD", NULL);
            return false;
        }
        return true;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e->button.button == SDL_BUTTON_LEFT && held) { let_go(); return false; }
        return true;
    case SDL_EVENT_WINDOW_FOCUS_LOST: let_go(); return true;
    default: return true;
    }
}

/* ---- the window ---- */

bool plat_playwin_attach(const PlatPlayHooks *hooks) {
    H = hooks;
    W = sd_window();
    if (W) SDL_SetEventFilter(filter, NULL);
    return W != NULL || plat_test_run();   /* a hidden test has no window */
}
void     plat_playwin_destroy(void) { SDL_SetEventFilter(NULL, NULL); W = NULL; }
intptr_t plat_playwin_video_id(void) { return 0; }
void     plat_playwin_show_frame(const void *pixels, int w, int h, int pitch, bool bgra) { (void)pixels; (void)w; (void)h; (void)pitch; (void)bgra; }
void     plat_playwin_disable_video_children(void) {}
void     plat_playwin_square_corners(bool square) { (void)square; }
void     plat_playwin_set_direct(bool on) { (void)on; }
void     plat_playwin_set_pip(bool on) { pip = on; }
bool     plat_playwin_ready(void) { return W != NULL || plat_test_run(); }

/* The rectangles have pixels. SDL counts in points in Wayland. */
static PlatPlayRect pixels(SDL_Rect r) {
    float d = sd_density();
    return (PlatPlayRect){ (int)(r.x * d), (int)(r.y * d), (int)((r.x + r.w) * d), (int)((r.y + r.h) * d) };
}
bool plat_playwin_rect(PlatPlayRect *r) {
    SDL_Rect a = { 0, 0, 0, 0 };
    if (!W) { *r = pixels(a); return plat_test_run(); }
    SDL_GetWindowPosition(W, &a.x, &a.y);
    SDL_GetWindowSize(W, &a.w, &a.h);
    *r = pixels(a);
    return true;
}
PlatPlayRect plat_playwin_monitor(bool work_area) {
    SDL_Rect a = { 0, 0, 1280, 720 };
    SDL_DisplayID d = SDL_GetDisplayForWindow(W);
    if (!(work_area ? SDL_GetDisplayUsableBounds(d, &a) : SDL_GetDisplayBounds(d, &a))) SDL_GetDisplayBounds(d, &a);
    return pixels(a);
}
bool plat_playwin_maximized(void) { return W && (SDL_GetWindowFlags(W) & SDL_WINDOW_MAXIMIZED); }
void plat_playwin_minimize(void) { SDL_MinimizeWindow(W); }

/* PLAT_PLAYZ_TOP is the full screen: the desktop must know it, or it keeps its panel over the video. */
void plat_playwin_place(const PlatPlayRect *r, PlatPlayZ z) {
    if (!W) return;
    if (z == PLAT_PLAYZ_TOP) { SDL_SetWindowFullscreen(W, true); return; }
    if (SDL_GetWindowFlags(W) & SDL_WINDOW_FULLSCREEN) { SDL_SetWindowFullscreen(W, false); SDL_SyncWindow(W); }
    if (z == PLAT_PLAYZ_TOPMOST || z == PLAT_PLAYZ_NOT_TOPMOST) SDL_SetWindowAlwaysOnTop(W, z == PLAT_PLAYZ_TOPMOST);
    float d = sd_density();
    SDL_SetWindowSize(W, (int)((r->right - r->left) / d + .5f), (int)((r->bottom - r->top) / d + .5f));
    SDL_SetWindowPosition(W, (int)(r->left / d), (int)(r->top / d));      /* Wayland places windows itself */
}

void plat_playwin_hide_cursor(bool hide) {
    if (hide == !SDL_CursorVisible()) return;
    if (hide) SDL_HideCursor();
    else SDL_ShowCursor();
}
void plat_playwin_keep_awake(bool on) {
    if (on != SDL_ScreenSaverEnabled()) return;
    if (on) SDL_DisableScreenSaver();
    else SDL_EnableScreenSaver();
}
bool plat_playwin_mouse_inside(void) { return W ? SDL_GetMouseFocus() == W : plat_test_run(); }
bool plat_playwin_shown(void) {
    if (!W) return plat_test_run();
    return !(SDL_GetWindowFlags(W) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN | SDL_WINDOW_OCCLUDED));
}

/* ---- other system calls of the player ---- */

void plat_playwin_dpi_aware(void) {
    if (!SDL_GetHint(SDL_HINT_APP_ID)) SDL_SetHint(SDL_HINT_APP_ID, "conqueror-player");
    SDL_SetHint(SDL_HINT_APP_NAME, "Conqueror Player");
}
void plat_playwin_warn(const PlatChar *text) {
    char *t = px_u8(text);
    if (!t) return;
    fprintf(stderr, "Conqueror Player: %s\n", t);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Conqueror Player", t, NULL);
    free(t);
}

/* Conqueror is in the folder of the player and can select the file. Without it, the default file manager opens the folder. */
void plat_playwin_show_in_folder(const PlatChar *path) {
    char exe[PATH_MAX], *p = px_u8(path), *slash;
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 16);
    if (p && n > 0) {
        exe[n] = 0;
        if ((slash = strrchr(exe, '/'))) strcpy(slash + 1, "Conqueror");
        if ((slash = strrchr(p, '/')) && slash != p) {
            *slash = 0;
            char *v[] = { exe, (char *)"--fm", p, (char *)"--select", slash + 1, NULL };
            if (access(exe, X_OK) || !lx_start(v, NULL, false)) lx_open(p, NULL);
        }
    }
    free(p);
}
bool plat_playwin_animations(void) { return plat_shell_animations(); }
bool plat_playwin_app_data(PlatChar *out) {
    PlatChar *p = plat_known_folder(PLAT_FOLDER_LOCAL_APPDATA, 0);
    bool ok = p && wcslen(p) < PLAT_PATH_MAX;
    if (ok) wcscpy(out, p);
    free(p);
    return ok;
}
