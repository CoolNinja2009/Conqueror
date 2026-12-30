/* player_window.c: the windows of Conqueror Player and its other system calls (plat_player_window.h).
 *
 * Moved as it was from src/play/play.c (the windows, the keys, the mouse for mpv) and src/play/ui.c (the mouse
 * inside, Show in folder, the animation setting), src/play/opts.c (the application data folder). */
#include "win.h"

#include <shellapi.h>
#include <shlobj.h>
#include <dwmapi.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../plat_player_window.h"

static const PlatPlayHooks *H;
static HWND overlay, video, face;
static bool pip, hide_cursor;
static bool direct;      /* plat_playwin_set_direct: the video and face windows stay hidden */
static bool face_wait;   /* the face window shows again after the next frame */

static PlatPlayKey play_key(WPARAM vk) {
    switch (vk) {
    case VK_ESCAPE: return PLAT_PLAYKEY_ESCAPE;
    case VK_TAB: return PLAT_PLAYKEY_TAB;
    case VK_RETURN: return PLAT_PLAYKEY_RETURN;
    case VK_SPACE: return PLAT_PLAYKEY_SPACE;
    case VK_LEFT: return PLAT_PLAYKEY_LEFT;
    case VK_RIGHT: return PLAT_PLAYKEY_RIGHT;
    case VK_UP: return PLAT_PLAYKEY_UP;
    case VK_DOWN: return PLAT_PLAYKEY_DOWN;
    case VK_HOME: return PLAT_PLAYKEY_HOME;
    case VK_END: return PLAT_PLAYKEY_END;
    case VK_OEM_COMMA: return PLAT_PLAYKEY_COMMA;
    case 'P': return PLAT_PLAYKEY_P;
    case VK_DELETE: return PLAT_PLAYKEY_DELETE;
    }
    return PLAT_PLAYKEY_OTHER;
}

bool plat_playwin_held(PlatPlayMod m) {
    int vk = m == PLAT_PLAYMOD_SHIFT ? VK_SHIFT : m == PLAT_PLAYMOD_CTRL ? VK_CONTROL : VK_MENU;
    return GetKeyState(vk) < 0;
}

/* ---- keys: Windows messages to mpv key names ----
 *
 * Mirrors mpv's own Windows keyboard handling (osdep/w32_keyboard.c, video/out/w32_common.c): special keys use
 * mpv's symbolic names and the keypad is told from the navigation keys by the extended-key bit; every other key
 * is the Unicode text the current layout produces for it, with Shift and Caps Lock applied, and with mpv's
 * modifier state (Left Ctrl + Right Alt is AltGr, a character, not a chord). mpv parses these names with the
 * input.conf naming scheme, so its default bindings and the user's input.conf bindings all work. */

enum { KEYMOD_SHIFT = 1, KEYMOD_CTRL = 2, KEYMOD_ALT = 4 };

static bool key_state(int vk) { return (GetKeyState(vk) & 0x8000) != 0; }

static int held_mods(void) {
    bool alt_gr = key_state(VK_RMENU) && key_state(VK_LCONTROL);
    int mods = 0;
    /* The generic VK_CONTROL and VK_MENU too: keys sent by other programs (remappers, remote desktops, on-screen
       keyboards) may not say which side they are */
    if (key_state(VK_RCONTROL) || (key_state(VK_CONTROL) && !alt_gr)) mods |= KEYMOD_CTRL;
    if (key_state(VK_SHIFT)) mods |= KEYMOD_SHIFT;
    if (key_state(VK_LMENU) || (key_state(VK_MENU) && !alt_gr)) mods |= KEYMOD_ALT;
    return mods;
}

/* ---- the mouse, for mpv ----
 *
 * mpv's window never sees the mouse (input-cursor=no, and it is disabled under ours), so mpv's mouse-pos would stay
 * at 0,0 and its cursor-centric zoom (Ctrl+wheel) would grow the picture from the top-left corner. Its position is
 * sent with mpv's "mouse" command, in the video window's pixels, which are the Bare window's client pixels: on every
 * move, and before every key, so zoom keys zoom toward the cursor too. Outside the window, the middle stands in. */
static int mouse_sent_x = -1, mouse_sent_y = -1;

static void sync_mouse(void) {
    RECT c;
    POINT pt;
    if (!H->ready() || !overlay || !GetClientRect(overlay, &c) || !GetCursorPos(&pt) || !ScreenToClient(overlay, &pt)) return;
    if (!PtInRect(&c, pt) && GetCapture() != overlay) { pt.x = c.right / 2; pt.y = c.bottom / 2; }
    if (pt.x == mouse_sent_x && pt.y == mouse_sent_y) return;
    mouse_sent_x = pt.x;
    mouse_sent_y = pt.y;
    char x[16], y[16];
    snprintf(x, sizeof x, "%ld", (long)pt.x);
    snprintf(y, sizeof y, "%ld", (long)pt.y);
    H->command("mouse", x, y);   /* async commands run in order: mpv has the position before the key that follows */
}

static void key_name(int mods, const char *name, char *k, size_t cap) {
    int n = 0;
    if (mods & KEYMOD_SHIFT) n += snprintf(k + n, cap - (size_t)n, "Shift+");
    if (mods & KEYMOD_CTRL) n += snprintf(k + n, cap - (size_t)n, "Ctrl+");
    if (mods & KEYMOD_ALT) n += snprintf(k + n, cap - (size_t)n, "Alt+");
    snprintf(k + n, cap - (size_t)n, "%s", name);
}

static void send_key_scaled(int mods, const char *name, const char *scale) {
    char k[64];
    key_name(mods, name, k, sizeof k);
    sync_mouse();
    H->command("keypress", k, scale);
}

static void send_key(int mods, const char *name) { send_key_scaled(mods, name, NULL); }

/* A wheel message, as mpv's own window sends it: one keypress per message, scaled by the notches turned (precise
 * wheels and touchpads send less than a notch), with the modifiers held when it came. Not over our controls, which
 * scroll in Bare. */
static void wheel(UINT msg, WPARAM wp) {
    if (H->over_controls()) return;
    int d = GET_WHEEL_DELTA_WPARAM(wp);
    if (!d) return;
    const char *name = msg == WM_MOUSEHWHEEL ? (d > 0 ? "WHEEL_RIGHT" : "WHEEL_LEFT") : (d > 0 ? "WHEEL_UP" : "WHEEL_DOWN");
    char scale[32];
    snprintf(scale, sizeof scale, "%f", fabs(d / (double)WHEEL_DELTA));
    int mods = held_mods();
    if (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) mods |= KEYMOD_CTRL;
    if (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) mods |= KEYMOD_SHIFT;
    send_key_scaled(mods, name, scale);
}


static const char *special_key(UINT vk, bool extended, char *buf, size_t cap) {
    if (extended) {   /* the navigation block and arrow keys; keypad Enter has this bit too */
        switch (vk) {
        case VK_LEFT: return "LEFT";
        case VK_UP: return "UP";
        case VK_RIGHT: return "RIGHT";
        case VK_DOWN: return "DOWN";
        case VK_INSERT: return "INS";
        case VK_DELETE: return "DEL";
        case VK_HOME: return "HOME";
        case VK_END: return "END";
        case VK_PRIOR: return "PGUP";
        case VK_NEXT: return "PGDWN";
        case VK_RETURN: return "KP_ENTER";
        }
    }
    switch (vk) {
    case VK_ESCAPE: return "ESC";
    case VK_BACK: return "BS";
    case VK_TAB: return "TAB";
    case VK_RETURN: return "ENTER";
    case VK_PAUSE: return "PAUSE";
    case VK_SLEEP: return "SLEEP";
    case VK_SNAPSHOT: return "PRINT";
    case VK_APPS: return "MENU";
    case VK_CANCEL: return "CANCEL";
    case VK_SUBTRACT: return "KP_SUBTRACT";
    case VK_ADD: return "KP_ADD";
    case VK_MULTIPLY: return "KP_MULTIPLY";
    case VK_DIVIDE: return "KP_DIVIDE";
    case VK_DECIMAL: return "KP_DEC";
    case VK_CLEAR: return "KP_BEGIN";
    case VK_NUMPAD0: return "KP0";
    case VK_NUMPAD1: return "KP1";
    case VK_NUMPAD2: return "KP2";
    case VK_NUMPAD3: return "KP3";
    case VK_NUMPAD4: return "KP4";
    case VK_NUMPAD5: return "KP5";
    case VK_NUMPAD6: return "KP6";
    case VK_NUMPAD7: return "KP7";
    case VK_NUMPAD8: return "KP8";
    case VK_NUMPAD9: return "KP9";
    /* keypad without Num Lock (these have no extended bit); with it they are the navigation keys above */
    case VK_INSERT: return "KP_INS";
    case VK_DELETE: return "KP_DEL";
    case VK_END: return "KP_END";
    case VK_NEXT: return "KP_PGDWN";
    case VK_HOME: return "KP_HOME";
    case VK_PRIOR: return "KP_PGUP";
    case VK_LEFT: return "KP_LEFT";
    case VK_RIGHT: return "KP_RIGHT";
    case VK_UP: return "KP_UP";
    case VK_DOWN: return "KP_DOWN";
    case VK_MEDIA_PLAY_PAUSE: return "PLAYPAUSE";
    case VK_MEDIA_NEXT_TRACK: return "NEXT";
    case VK_MEDIA_PREV_TRACK: return "PREV";
    case VK_MEDIA_STOP: return "STOP";
    case VK_BROWSER_BACK: return "GO_BACK";
    case VK_BROWSER_FORWARD: return "GO_FORWARD";
    case VK_BROWSER_SEARCH: return "SEARCH";
    case VK_BROWSER_FAVORITES: return "FAVORITES";
    case VK_BROWSER_HOME: return "HOMEPAGE";
    case VK_LAUNCH_MAIL: return "MAIL";
    }
    if (vk >= VK_F1 && vk <= VK_F24) {
        snprintf(buf, cap, "F%u", (unsigned)(vk - VK_F1 + 1));
        return buf;
    }
    return NULL;
}

static bool surrogate_high(wchar_t c) { return c >= 0xD800 && c <= 0xDBFF; }
static bool surrogate_low(wchar_t c) { return c >= 0xDC00 && c <= 0xDFFF; }

static int join_surrogates(wchar_t high, wchar_t low) {
    return 0x10000 + ((((int)high & 0x3ff) << 10) | ((int)low & 0x3ff));
}

/* Clear a pending dead key, as mpv does, so the next ToUnicode returns the key's own character. */
static void clear_dead_keys(void) {
    static const BYTE none[256] = { 0 };
    wchar_t buf[10];
    UINT scan = MapVirtualKeyW(VK_DECIMAL, MAPVK_VK_TO_VSC);
    int r;
    do { r = ToUnicode(VK_DECIMAL, scan, none, buf, (int)(sizeof buf / sizeof *buf), 0); } while (r < 0);
}

static int to_unicode(UINT vk, UINT scan, const BYTE keys[256]) {
    wchar_t buf[10] = { 0 };
    clear_dead_keys();
    int len = ToUnicode(vk, scan, keys, buf, (int)(sizeof buf / sizeof *buf), 0);
    if (len < 0) len = -len;   /* a dead key: still has a combining/non-combining character in buf */
    if (len >= 2 && surrogate_high(buf[len - 2]) && surrogate_low(buf[len - 1]))
        return join_surrogates(buf[len - 2], buf[len - 1]);
    return len >= 1 ? buf[len - 1] : 0;
}

/* The Unicode text the key produces in the current layout. Ctrl and Alt turn it into control characters in
 * ToUnicode, so they are removed and retried; their modifiers are added back to the key name. */
static int key_text(UINT vk, UINT scan) {
    BYTE keys[256];
    if (!GetKeyboardState(keys)) return 0;
    int c = to_unicode(vk, scan, keys);
    if (c < 0x20 && (keys[VK_MENU] & 0x80)) {
        keys[VK_LMENU] = keys[VK_RMENU] = keys[VK_MENU] = 0;
        c = to_unicode(vk, scan, keys);
    }
    if (c < 0x20 && (keys[VK_CONTROL] & 0x80)) {
        keys[VK_LCONTROL] = keys[VK_RCONTROL] = keys[VK_CONTROL] = 0;
        c = to_unicode(vk, scan, keys);
    }
    return c >= 0x20 ? c : 0;
}

static void text_key_name(int cp, char *out, size_t cap) {
    if (cp == ' ') { snprintf(out, cap, "SPACE"); return; }
    if (cp == '#') { snprintf(out, cap, "SHARP"); return; }   /* '#' starts a comment in mpv's key syntax */
    size_t n = 0;
    if (cp < 0x80) out[n++] = (char)cp;
    else if (cp < 0x800) {
        out[n++] = (char)(0xC0 | (cp >> 6));
        out[n++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out[n++] = (char)(0xE0 | (cp >> 12));
        out[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[n++] = (char)(0x80 | (cp & 0x3F));
    } else {
        out[n++] = (char)(0xF0 | (cp >> 18));
        out[n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[n++] = (char)(0x80 | (cp & 0x3F));
    }
    out[n < cap ? n : cap - 1] = 0;
}

static bool char_consumed;   /* a WM_CHAR follows a key-down already sent to mpv */
static bool bare_took_key;   /* the last key-down went to the controls: so does its WM_CHAR */

/* True when the key was taken (nothing more from this message). */
static bool key_down(WPARAM vk, LPARAM lp) {
    if (H->key(play_key(vk))) return true;
    char_consumed = false;
    UINT scan = (UINT)((lp >> 16) & 0xff);
    bool extended = ((lp >> 24) & 1) != 0;
    int mods = held_mods();
    if (vk == VK_RETURN && (mods & KEYMOD_ALT) && !(mods & KEYMOD_CTRL)) {   /* Enter-with-Alt: fullscreen */
        H->command("cycle", "fullscreen", NULL);
        return true;
    }
    char name_buf[16];
    const char *name = special_key((UINT)vk, extended, name_buf, sizeof name_buf);
    if (name) {
        send_key(mods, name);
        return true;
    }
    int cp = key_text((UINT)vk, scan);
    if (!cp) return true;   /* a modifier, a dead key, or nothing this layout types */
    char tname[16];
    text_key_name(cp, tname, sizeof tname);
    send_key(mods & (KEYMOD_CTRL | KEYMOD_ALT), tname);   /* Shift and Caps Lock are already in the character */
    char_consumed = true;
    return true;
}

static void key_char(WPARAM ch) {
    if (char_consumed) { char_consumed = false; return; }
    static wchar_t high;
    int cp;
    if (surrogate_high((wchar_t)ch)) { high = (wchar_t)ch; return; }
    if (surrogate_low((wchar_t)ch) && high) { cp = join_surrogates(high, (wchar_t)ch); high = 0; }
    else { high = 0; cp = (int)ch; }
    if (cp < 0x20) return;
    char tname[16];
    text_key_name(cp, tname, sizeof tname);
    send_key(held_mods() & (KEYMOD_CTRL | KEYMOD_ALT), tname);
}

/* ---- the three windows ----
 *
 * Windows ignores the alpha of a GPU swapchain window, and a window region is all
 * or nothing per pixel, so the controls can't be a see-through window over the
 * video. Instead, from the bottom up:
 *   - Bare's window (overlay): the app's window. It takes every click, key, drag,
 *     resize and drop, and draws as usual, but its own picture is hidden behind:
 *   - the video window (video), where mpv draws, and
 *   - the face window (face), which shows Bare's frames (bare_window_frames,
 *     premultiplied alpha) with UpdateLayeredWindow, so the controls blend with the
 *     video pixel by pixel, soft edges and shadows included.
 * Both are owned by Bare's window, so they stay above it and move, minimise and
 * come to the front with it, and both are layered and transparent to the mouse, so
 * the mouse always reaches Bare's window under them. */

static WNDPROC bare_proc;

/* The SDL window's client area on screen: where the video and face windows go. A maximised window's frame hangs past
   the screen, so the window rect is not it. False while minimised. */
static bool overlay_rect(RECT *r) {
    POINT o = { 0, 0 };
    if (!overlay) return plat_test_run();
    if (IsIconic(overlay) || !GetClientRect(overlay, r) || r->right <= 0 || r->bottom <= 0) return false;
    if (!ClientToScreen(overlay, &o)) return false;
    OffsetRect(r, o.x, o.y);
    return true;
}

static void follow_overlay(void) {
    RECT r;
    if (!overlay_rect(&r)) return;
    UINT f = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    if (video) SetWindowPos(video, NULL, r.left, r.top, r.right - r.left, r.bottom - r.top, f);
    if (face) SetWindowPos(face, NULL, r.left, r.top, r.right - r.left, r.bottom - r.top, f);
    /* Direct mode: the two windows stay hidden, also when the system shows them again with Bare's window. After
     * direct mode: the windows that it hid show again when Bare's window is restored. */
    if (video && (IsWindowVisible(video) != 0) == direct) ShowWindow(video, direct ? SW_HIDE : SW_SHOWNOACTIVATE);
    bool face_hidden = direct || face_wait;
    if (face && (IsWindowVisible(face) != 0) == face_hidden) ShowWindow(face, face_hidden ? SW_HIDE : SW_SHOWNOACTIVATE);
}

/* Each frame Bare draws, onto the face window. */
static struct {
    HDC dc;
    HBITMAP bmp, old;
    void *bits;
    int w, h;
} L;

void plat_playwin_show_frame(const void *pixels, int w, int h, int pitch, bool bgra) {
    RECT r;
    if (!face || !pixels || w <= 0 || h <= 0 || !overlay_rect(&r)) return;
    if (r.right - r.left != w || r.bottom - r.top != h) return;   /* mid-resize: the next frame has the new size */
    if (w != L.w || h != L.h || !L.dc) {
        if (L.dc) { SelectObject(L.dc, L.old); DeleteObject(L.bmp); DeleteDC(L.dc); }
        BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0 }, { { 0, 0, 0, 0 } } };   /* top-down */
        L.dc = CreateCompatibleDC(NULL);
        L.bmp = L.dc ? CreateDIBSection(L.dc, &bi, DIB_RGB_COLORS, &L.bits, NULL, 0) : NULL;
        if (!L.bmp) { if (L.dc) DeleteDC(L.dc); L.dc = NULL; L.w = L.h = 0; return; }
        L.old = SelectObject(L.dc, L.bmp);
        L.w = w;
        L.h = h;
    }
    for (int y = 0; y < h; y++) {
        const unsigned char *src = (const unsigned char *)pixels + (size_t)y * (size_t)pitch;
        unsigned char *dst = (unsigned char *)L.bits + (size_t)y * (size_t)w * 4;
        if (bgra) memcpy(dst, src, (size_t)w * 4);
        else for (int x = 0; x < w; x++, src += 4, dst += 4) { dst[0] = src[2]; dst[1] = src[1]; dst[2] = src[0]; dst[3] = src[3]; }
    }
    GdiFlush();
    SIZE size = { w, h };
    POINT zero = { 0, 0 }, at = { r.left, r.top };
    BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };   /* premultiplied, as Bare draws */
    UpdateLayeredWindow(face, NULL, &at, &size, L.dc, &zero, 0, &blend, ULW_ALPHA);
    if (face_wait && !direct) {   /* the end of direct mode: the face has a new frame now */
        face_wait = false;
        ShowWindow(face, SW_SHOWNOACTIVATE);
    }
}

static char drag_key[64];   /* the mouse key held down in mpv during a Ctrl+drag, "" otherwise */

static LRESULT CALLBACK overlay_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_WINDOWPOSCHANGING: {   /* SDL places its window HWND_NOTOPMOST as it moves it: keep picture in picture on top */
        LRESULT r = CallWindowProcW(bare_proc, w, msg, wp, lp);
        WINDOWPOS *pos = (WINDOWPOS *)lp;
        if (pip && !(pos->flags & SWP_NOZORDER)) pos->hwndInsertAfter = HWND_TOPMOST;
        return r;
    }
    case WM_WINDOWPOSCHANGED: {
        LRESULT r = CallWindowProcW(bare_proc, w, msg, wp, lp);
        follow_overlay();
        return r;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && hide_cursor) { SetCursor(NULL); return TRUE; }
        break;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        H->input();
        if (msg == WM_SYSKEYDOWN && wp == VK_F4 && GetKeyState(VK_CONTROL) >= 0) { H->close(); return 0; }   /* Alt+F4 closes the window: it is no key for mpv */
        if (H->typing() && !(wp == VK_ESCAPE || (wp == VK_OEM_COMMA && GetKeyState(VK_CONTROL) < 0))) break;   /* typing in a field */
        bare_took_key = H->wants_key(play_key(wp));
        if (bare_took_key) break;
        if (key_down(wp, lp)) return 0;
        break;
    case WM_CHAR:
        if (H->typing()) break;
        if (bare_took_key) { bare_took_key = false; break; }
        key_char(wp);
        return 0;
    case WM_MOUSEMOVE:
        sync_mouse();
        break;
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
        H->input();
        wheel(msg, wp);
        break;   /* Bare still scrolls its panels and menus */
    case WM_LBUTTONDOWN:   /* Ctrl+drag on the picture: mpv's Ctrl+MBTN_LEFT (drag-to-pan), held while the button is */
        if (!drag_key[0] && (wp & MK_CONTROL) && !pip && !H->typing() && !H->over_controls()) {
            key_name(held_mods(), "MBTN_LEFT", drag_key, sizeof drag_key);
            sync_mouse();
            H->command("keydown", drag_key, NULL);
            SetCapture(w);
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (drag_key[0]) { ReleaseCapture(); return 0; }   /* WM_CAPTURECHANGED lets the key go */
        break;
    case WM_CAPTURECHANGED:
        if (drag_key[0]) {
            H->command("keyup", drag_key, NULL);
            drag_key[0] = 0;
        }
        break;
    case WM_XBUTTONDOWN:   /* the mouse's Back and Forward buttons: mpv's MBTN_BACK and MBTN_FORWARD */
        send_key(held_mods(), HIWORD(wp) == XBUTTON1 ? "MBTN_BACK" : "MBTN_FORWARD");
        return TRUE;
    case WM_SYSCHAR:
        return 0;   /* no menu beep for Alt+key */
    }
    return CallWindowProcW(bare_proc, w, msg, wp, lp);
}

/* mpv draws in a child window of its own; disabled, it never takes the mouse. */
static BOOL CALLBACK disable_child(HWND w, LPARAM lp) {
    (void)lp;
    if (IsWindowEnabled(w)) EnableWindow(w, FALSE);
    return TRUE;
}

void plat_playwin_disable_video_children(void) { EnumChildWindows(video, disable_child, 0); }

static LRESULT CALLBACK picture_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: {
        if (w != video) return 1;
        RECT r;
        GetClientRect(w, &r);
        FillRect((HDC)wp, &r, GetStockObject(BLACK_BRUSH));
        return 1;
    }
    case WM_WINDOWPOSCHANGING:   /* in direct mode, a restore of Bare's window must not show its owned windows */
        if (direct || (w == face && face_wait)) ((WINDOWPOS *)lp)->flags &= ~(UINT)SWP_SHOWWINDOW;
        break;
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_CLOSE:
        H->close();
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static BOOL CALLBACK find_overlay(HWND w, LPARAM lp) {
    wchar_t cls[64];
    GetClassNameW(w, cls, 64);
    if (!wcscmp(cls, L"SDL_app")) {   /* Bare's window (SDL's class); not shown until its first frame */
        *(HWND *)lp = w;
        return FALSE;
    }
    return TRUE;
}

/* A window over Bare's, that the mouse goes through. */
static HWND make_picture_window(const wchar_t *cls) {
    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = picture_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = cls;
    RegisterClassExW(&wc);
    RECT r;
    GetWindowRect(overlay, &r);
    return CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, cls, L"Conqueror Player",
                           WS_POPUP | WS_CLIPCHILDREN, r.left, r.top, r.right - r.left, r.bottom - r.top, overlay, NULL,
                           wc.hInstance, NULL);
}

bool plat_playwin_attach(const PlatPlayHooks *hooks) {
    H = hooks;
    EnumThreadWindows(GetCurrentThreadId(), find_overlay, (LPARAM)&overlay);
    if (!overlay) return plat_test_run();   /* a hidden test has no window: picture.c shows the video */
    bare_proc = (WNDPROC)SetWindowLongPtrW(overlay, GWLP_WNDPROC, (LONG_PTR)overlay_proc);
    video = make_picture_window(L"ConquerorPlayerVideo");
    face = make_picture_window(L"ConquerorPlayerFace");
    if (!video || !face) return false;
    SetLayeredWindowAttributes(video, 0, 255, LWA_ALPHA);   /* opaque; layered only so the mouse goes through */
    SetWindowPos(video, face, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);   /* the face on top */
    DWORD round = 2;   /* DWMWCP_ROUND, like Bare's frameless window */
    DwmSetWindowAttribute(video, 33, &round, sizeof round);
    ShowWindow(video, SW_SHOWNOACTIVATE);
    ShowWindow(face, SW_SHOWNOACTIVATE);
    follow_overlay();
    return true;
}

void plat_playwin_destroy(void) {
    DestroyWindow(face);
    DestroyWindow(video);
}

intptr_t plat_playwin_video_id(void) { return (intptr_t)video; }

/* ---- placing Bare's window ---- */

bool plat_playwin_ready(void) { return overlay != NULL; }

bool plat_playwin_rect(PlatPlayRect *r) {
    RECT w;
    if (!GetWindowRect(overlay, &w)) return false;
    *r = (PlatPlayRect){ w.left, w.top, w.right, w.bottom };
    return true;
}

PlatPlayRect plat_playwin_monitor(bool work_area) {
    MONITORINFO mi = { sizeof mi };
    GetMonitorInfoW(MonitorFromWindow(overlay ? overlay : video, MONITOR_DEFAULTTONEAREST), &mi);
    RECT m = work_area ? mi.rcWork : mi.rcMonitor;
    return (PlatPlayRect){ m.left, m.top, m.right, m.bottom };
}

bool plat_playwin_maximized(void) { return IsZoomed(overlay) != 0; }

void plat_playwin_minimize(void) { ShowWindow(overlay, SW_MINIMIZE); }

void plat_playwin_place(const PlatPlayRect *r, PlatPlayZ z) {
    HWND after = z == PLAT_PLAYZ_TOP ? HWND_TOP : z == PLAT_PLAYZ_TOPMOST ? HWND_TOPMOST
               : z == PLAT_PLAYZ_NOT_TOPMOST ? HWND_NOTOPMOST : NULL;
    UINT f = z == PLAT_PLAYZ_KEEP ? SWP_NOZORDER | SWP_NOACTIVATE : SWP_NOACTIVATE;
    SetWindowPos(overlay, after, r->left, r->top, r->right - r->left, r->bottom - r->top, f);
}

void plat_playwin_square_corners(bool square) {
    DWORD round = square ? 1 : 2;   /* DWMWCP_DONOTROUND or DWMWCP_ROUND */
    DwmSetWindowAttribute(video, 33, &round, sizeof round);
    DwmSetWindowAttribute(overlay, 33, &round, sizeof round);
}

void plat_playwin_set_pip(bool on) { pip = on; }

void plat_playwin_hide_cursor(bool hide) {
    hide_cursor = hide;
    if (hide) SetCursor(NULL);
}

void plat_playwin_keep_awake(bool on) { (void)on; }

bool plat_playwin_mouse_inside(void) {
    if (!overlay) return plat_test_run();
    POINT cp;
    GetCursorPos(&cp);
    RECT wr;
    GetWindowRect(overlay, &wr);
    HWND at = GetAncestor(WindowFromPoint(cp), GA_ROOT);
    return PtInRect(&wr, cp) && (at == overlay || at == video);   /* in direct mode the video window is hidden */
}

void plat_playwin_set_direct(bool on) {
    if (!overlay || on == direct) return;
    direct = on;
    if (on) {
        face_wait = false;
        if (face) ShowWindow(face, SW_HIDE);
        if (video) ShowWindow(video, SW_HIDE);
    } else {
        face_wait = true;   /* plat_playwin_show_frame shows the face with the next frame */
        follow_overlay();   /* shows the video window (when Bare's window is minimized: when it is restored) */
    }
}

bool plat_playwin_shown(void) {
    if (!overlay) return plat_test_run();
    if (IsIconic(overlay) || !IsWindowVisible(overlay)) return false;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(overlay, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked) return false;
    return true;
}

/* ---- other system calls of the player ---- */

void plat_playwin_dpi_aware(void) { SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); }

void plat_playwin_warn(const PlatChar *text) { MessageBoxW(NULL, text, L"Conqueror Player", MB_OK | MB_ICONWARNING); }

void plat_playwin_show_in_folder(const PlatChar *path) {
    wchar_t arg[2100];
    _snwprintf(arg, 2100, L"/select,\"%ls\"", path);
    arg[2099] = 0;
    ShellExecuteW(NULL, L"open", L"explorer.exe", arg, NULL, SW_SHOWNORMAL);
}

bool plat_playwin_animations(void) {
    BOOL on = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
    return on != 0;
}

bool plat_playwin_app_data(PlatChar *out) { return SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, out)); }
