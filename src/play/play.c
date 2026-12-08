/* play.c: BareSplorerPlayer.exe, BareSplorer's own video player: mpv's engine (libmpv) with controls drawn by Bare.
 *
 * Two windows make one player. The video window (plain Win32, the one in the taskbar) is where libmpv draws, through
 * its "wid" option. Over it, owned by it so it always stays on top, is a frameless, see-through Bare window the same
 * size: the controls, and the surface that takes every click and key. When the Bare window moves or resizes, the
 * video window follows within the same message.
 *
 * Everything else is mpv's. The command line takes mpv's options (--name=value, --name, --no-name) and files, so
 * BareSplorer starts it exactly like mpv.exe (--input-ipc-server, --start, --) and follows it over mpv's own IPC.
 * mpv's config folder, input.conf and scripts load as usual, and keys go to mpv as keypresses, so every default
 * binding works; mpv's "fullscreen" property and its quit drive this window. */
#include <windows.h>
#include <shellapi.h>
#include <dwmapi.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bare.h"
#include "mpvlib.h"
#include "opts.h"
#include "thumbs.h"
#include "ui.h"

Player P;

/* ---- mpv ---- */

enum {   /* observed properties, by reply id */
    OB_PAUSE = 1, OB_TIME, OB_DURATION, OB_VOLUME, OB_MUTE, OB_TITLE, OB_PATH, OB_FULLSCREEN, OB_TRACKS, OB_CHAPTERS,
    OB_PLPOS, OB_PLCOUNT, OB_EOF, OB_IDLE, OB_SPEED, OB_CACHE, OB_DW, OB_DH, OB_AB_A, OB_AB_B, OB_CHAPTER, OB_PLAYLIST,
    OB_LOOP_FILE,
};

static void on_wake(void *d) {
    (void)d;
    bare_wake();
}

void mpv_cmd(const char *a, const char *b, const char *c) {
    const char *args[] = { a, b, c, NULL };
    M.mpv_command_async(P.mpv, 0, args);
}

void mpv_cmd4(const char *a, const char *b, const char *c, const char *d) {
    const char *args[] = { a, b, c, d, NULL };
    M.mpv_command_async(P.mpv, 0, args);
}

void mpv_set_double(const char *name, double v) { M.mpv_set_property(P.mpv, name, MPV_FORMAT_DOUBLE, &v); }
void mpv_set_flag(const char *name, bool v) {
    int f = v;
    M.mpv_set_property(P.mpv, name, MPV_FORMAT_FLAG, &f);
}

static const char *node_str(const mpv_node *map, const char *key) {
    if (map->format != MPV_FORMAT_NODE_MAP) return NULL;
    for (int i = 0; i < map->u.list->num; i++)
        if (!strcmp(map->u.list->keys[i], key) && map->u.list->values[i].format == MPV_FORMAT_STRING)
            return map->u.list->values[i].u.string;
    return NULL;
}

static bool node_num(const mpv_node *map, const char *key, double *out) {
    if (map->format != MPV_FORMAT_NODE_MAP) return false;
    for (int i = 0; i < map->u.list->num; i++) {
        if (strcmp(map->u.list->keys[i], key)) continue;
        const mpv_node *v = &map->u.list->values[i];
        if (v->format == MPV_FORMAT_INT64) { *out = (double)v->u.int64; return true; }
        if (v->format == MPV_FORMAT_DOUBLE) { *out = v->u.double_; return true; }
        if (v->format == MPV_FORMAT_FLAG) { *out = v->u.flag; return true; }
    }
    return false;
}

static void copy(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    snprintf(dst, cap, "%s", src ? src : "");
}

static void read_tracks(const mpv_node *n) {
    P.ntracks = 0;
    if (n->format != MPV_FORMAT_NODE_ARRAY) return;
    for (int i = 0; i < n->u.list->num && P.ntracks < MAX_TRACKS; i++) {
        const mpv_node *t = &n->u.list->values[i];
        Track *k = &P.tracks[P.ntracks];
        double id = 0, sel = 0, ext = 0;
        if (!node_num(t, "id", &id)) continue;
        k->id = (int64_t)id;
        copy(k->type, sizeof k->type, node_str(t, "type"));
        copy(k->title, sizeof k->title, node_str(t, "title"));
        copy(k->lang, sizeof k->lang, node_str(t, "lang"));
        copy(k->codec, sizeof k->codec, node_str(t, "codec"));
        node_num(t, "selected", &sel);
        node_num(t, "external", &ext);
        k->selected = sel != 0;
        k->external = ext != 0;
        P.ntracks++;
    }
}

static void read_chapters(const mpv_node *n) {
    P.nchapters = 0;
    if (n->format != MPV_FORMAT_NODE_ARRAY) return;
    for (int i = 0; i < n->u.list->num && P.nchapters < MAX_CHAPTERS; i++) {
        const mpv_node *c = &n->u.list->values[i];
        double t = 0;
        if (!node_num(c, "time", &t)) continue;
        P.chapters[P.nchapters].time = t;
        copy(P.chapters[P.nchapters].title, sizeof P.chapters[0].title, node_str(c, "title"));
        P.nchapters++;
    }
}

static void read_playlist(const mpv_node *n) {
    P.nplaylist = 0;
    if (n->format != MPV_FORMAT_NODE_ARRAY) return;
    for (int i = 0; i < n->u.list->num && P.nplaylist < MAX_PLAYLIST; i++) {
        const mpv_node *e = &n->u.list->values[i];
        const char *f = node_str(e, "filename"), *t = node_str(e, "title");
        copy(P.playlist[P.nplaylist].file, sizeof P.playlist[0].file, f);
        copy(P.playlist[P.nplaylist].title, sizeof P.playlist[0].title, t);
        P.nplaylist++;
    }
}

static void on_property(const mpv_event *e) {
    const mpv_event_property *p = e->data;
    bool none = p->format == MPV_FORMAT_NONE;
    double d = p->format == MPV_FORMAT_DOUBLE ? *(double *)p->data : p->format == MPV_FORMAT_INT64 ? (double)*(int64_t *)p->data : 0;
    bool flag = p->format == MPV_FORMAT_FLAG && *(int *)p->data;
    const char *s = p->format == MPV_FORMAT_STRING ? *(char **)p->data : NULL;
    switch (e->reply_userdata) {
    case OB_PAUSE: P.pause = flag; break;
    case OB_TIME: P.pos = none ? -1 : d; break;
    case OB_DURATION: P.dur = none ? 0 : d; break;
    case OB_VOLUME: P.volume = d; break;
    case OB_MUTE: P.mute = flag; break;
    case OB_TITLE: copy(P.title, sizeof P.title, s); win_title(P.title); break;
    case OB_PATH: copy(P.path, sizeof P.path, s); break;
    case OB_FULLSCREEN: win_fullscreen(flag); break;
    case OB_TRACKS: if (!none) read_tracks(p->data); else P.ntracks = 0; break;
    case OB_CHAPTERS: if (!none) read_chapters(p->data); else P.nchapters = 0; break;
    case OB_PLAYLIST: if (!none) read_playlist(p->data); else P.nplaylist = 0; break;
    case OB_PLPOS: P.plpos = none ? -1 : (int64_t)d; break;
    case OB_PLCOUNT: P.plcount = none ? 0 : (int64_t)d; break;
    case OB_EOF: P.eof = flag; break;
    case OB_IDLE: P.idle = flag; break;
    case OB_SPEED: P.speed = d; break;
    case OB_CACHE: P.cache = none ? -1 : d; break;
    case OB_DW: P.dw = none ? 0 : (int)d; win_fit_video(); break;
    case OB_DH: P.dh = none ? 0 : (int)d; win_fit_video(); break;
    case OB_AB_A: P.ab_a = p->format == MPV_FORMAT_DOUBLE ? d : -1; break;
    case OB_AB_B: P.ab_b = p->format == MPV_FORMAT_DOUBLE ? d : -1; break;
    case OB_CHAPTER: P.chapter = none ? -1 : (int)d; break;
    case OB_LOOP_FILE: P.loop_file = s && strcmp(s, "no"); break;
    }
}

static void video_children(void);

/* The position and the buffered time are read here, once a frame, not observed: mpv reports them on every video
 * frame, and each wake is a frame that Bare draws and reads back (ui_frame wakes a few times a second while they show). */
static void read_clock(void) {
    double d;
    P.pos = P.idle || M.mpv_get_property(P.mpv, "time-pos", MPV_FORMAT_DOUBLE, &d) < 0 ? -1 : d;
    P.cache = P.idle || M.mpv_get_property(P.mpv, "demuxer-cache-time", MPV_FORMAT_DOUBLE, &d) < 0 ? -1 : d;
}

static void pump(void) {
    read_clock();
    for (;;) {
        mpv_event *e = M.mpv_wait_event(P.mpv, 0);
        if (e->event_id == MPV_EVENT_NONE) break;
        if (e->event_id == MPV_EVENT_PLAYBACK_RESTART || e->event_id == MPV_EVENT_SEEK) read_clock();
        if (e->event_id == MPV_EVENT_PROPERTY_CHANGE) on_property(e);
        else if (e->event_id == MPV_EVENT_SHUTDOWN) P.quit = true;
        else if (e->event_id == MPV_EVENT_FILE_LOADED) { P.loaded_at = bare_time(); P.fitted = false; ui_file_loaded(); }
        else if (e->event_id == MPV_EVENT_START_FILE) P.ab_a = P.ab_b = -1;
        else if (e->event_id == MPV_EVENT_VIDEO_RECONFIG) video_children();
    }
}

static void observe(void) {
    static const struct { int id; const char *name; mpv_format f; } obs[] = {
        { OB_PAUSE, "pause", MPV_FORMAT_FLAG },
        { OB_DURATION, "duration", MPV_FORMAT_DOUBLE }, { OB_VOLUME, "volume", MPV_FORMAT_DOUBLE },
        { OB_MUTE, "mute", MPV_FORMAT_FLAG }, { OB_TITLE, "media-title", MPV_FORMAT_STRING },
        { OB_PATH, "path", MPV_FORMAT_STRING }, { OB_FULLSCREEN, "fullscreen", MPV_FORMAT_FLAG },
        { OB_TRACKS, "track-list", MPV_FORMAT_NODE }, { OB_CHAPTERS, "chapter-list", MPV_FORMAT_NODE },
        { OB_PLAYLIST, "playlist", MPV_FORMAT_NODE }, { OB_PLPOS, "playlist-pos", MPV_FORMAT_INT64 },
        { OB_PLCOUNT, "playlist-count", MPV_FORMAT_INT64 }, { OB_EOF, "eof-reached", MPV_FORMAT_FLAG },
        { OB_IDLE, "idle-active", MPV_FORMAT_FLAG }, { OB_SPEED, "speed", MPV_FORMAT_DOUBLE },
        { OB_DW, "dwidth", MPV_FORMAT_INT64 },
        { OB_DH, "dheight", MPV_FORMAT_INT64 }, { OB_AB_A, "ab-loop-a", MPV_FORMAT_DOUBLE },
        { OB_AB_B, "ab-loop-b", MPV_FORMAT_DOUBLE }, { OB_CHAPTER, "chapter", MPV_FORMAT_INT64 },
        { OB_LOOP_FILE, "loop-file", MPV_FORMAT_STRING },
    };
    for (size_t i = 0; i < sizeof obs / sizeof obs[0]; i++) M.mpv_observe_property(P.mpv, (uint64_t)obs[i].id, obs[i].name, obs[i].f);
}

/* mpv's options and files from our command line. Returns the number of files queued. */
static int apply_args(void) {
    int argc = 0, files = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool options = true;
    for (int i = 1; argv && i < argc; i++) {
        char a[8192];
        if (!WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, a, sizeof a, NULL, NULL)) continue;
        if (options && !strcmp(a, "--")) { options = false; continue; }
        if (options && a[0] == '-' && a[1] == '-' && a[2]) {
            char *name = a + 2, *eq = strchr(name, '=');
            const char *value = "yes";
            if (eq) { *eq = 0; value = eq + 1; }
            else if (!strncmp(name, "no-", 3)) { name += 3; value = "no"; }
            if (!strcmp(name, "wid") || !strcmp(name, "osc")) continue;   /* ours */
            if (!strcmp(name, "start")) copy(P.start, sizeof P.start, value);
            M.mpv_set_option_string(P.mpv, name, value);
            continue;
        }
        files++;
        mpv_cmd("loadfile", a, files == 1 ? "replace" : "append");
    }
    LocalFree(argv);
    return files;
}

static bool start_mpv(void) {
    P.mpv = M.mpv_create();
    if (!P.mpv) return false;
    char wid[32];
    snprintf(wid, sizeof wid, "%lld", (long long)(intptr_t)P.video);
    M.mpv_set_option_string(P.mpv, "wid", wid);
    M.mpv_set_option_string(P.mpv, "config", "yes");             /* the user's mpv.conf, input.conf and scripts */
    M.mpv_set_option_string(P.mpv, "osc", "no");                 /* our controls instead of mpv's */
    M.mpv_set_option_string(P.mpv, "input-default-bindings", "yes");
    M.mpv_set_option_string(P.mpv, "input-vo-keyboard", "no");   /* keys come to us and go to mpv as keypresses */
    M.mpv_set_option_string(P.mpv, "input-cursor", "no");        /* the mouse is ours */
    M.mpv_set_option_string(P.mpv, "keep-open", "yes");          /* stay on the last frame: replay, up next */
    M.mpv_set_option_string(P.mpv, "idle", "yes");
    M.mpv_set_option_string(P.mpv, "force-window", "yes");
    M.mpv_set_option_string(P.mpv, "hwdec", "auto-safe");
    M.mpv_set_option_string(P.mpv, "vo", "gpu-next");
    M.mpv_set_option_string(P.mpv, "screenshot-directory", "~~desktop/");
    M.mpv_set_option_string(P.mpv, "osd-bar", "no");             /* our bar shows seeks */
    M.mpv_set_option_string(P.mpv, "osd-font-size", "40");
    M.mpv_set_option_string(P.mpv, "autocreate-playlist", "filter");   /* the rest of the folder: next, previous, up next */
    M.mpv_set_option_string(P.mpv, "directory-filter-types", "video");
    opts_load_config();                                          /* options kept from the settings panel */
    if (M.mpv_initialize(P.mpv) < 0) return false;
    opts_load_config();                                          /* again: over what the user's mpv.conf set */
    /* the config may have turned these on again; ours win */
    M.mpv_set_property_string(P.mpv, "input-vo-keyboard", "no");
    M.mpv_set_property_string(P.mpv, "input-cursor", "no");
    M.mpv_set_wakeup_callback(P.mpv, on_wake, NULL);
    observe();
    return true;
}

/* ---- keys: Windows messages to mpv key names ---- */

static const char *special_key(WPARAM vk) {
    switch (vk) {
    case VK_SPACE: return "SPACE";
    case VK_RETURN: return "ENTER";
    case VK_ESCAPE: return "ESC";
    case VK_LEFT: return "LEFT";
    case VK_RIGHT: return "RIGHT";
    case VK_UP: return "UP";
    case VK_DOWN: return "DOWN";
    case VK_BACK: return "BS";
    case VK_TAB: return "TAB";
    case VK_DELETE: return "DEL";
    case VK_INSERT: return "INS";
    case VK_HOME: return "HOME";
    case VK_END: return "END";
    case VK_PRIOR: return "PGUP";
    case VK_NEXT: return "PGDWN";
    case VK_MEDIA_PLAY_PAUSE: return "PLAYPAUSE";
    case VK_MEDIA_NEXT_TRACK: return "NEXT";
    case VK_MEDIA_PREV_TRACK: return "PREV";
    case VK_MEDIA_STOP: return "STOP";
    }
    if (vk >= VK_F1 && vk <= VK_F12) {
        static char f[8];
        snprintf(f, sizeof f, "F%d", (int)(vk - VK_F1 + 1));
        return f;
    }
    return NULL;
}

static void keypress(const char *mods, const char *name) {
    char k[64];
    snprintf(k, sizeof k, "%s%s", mods, name);
    mpv_cmd("keypress", k, NULL);
}

static void mods_of(char *out, size_t cap, bool shift) {
    out[0] = 0;
    bool ctrl = GetKeyState(VK_CONTROL) < 0, alt = GetKeyState(VK_MENU) < 0;
    if (ctrl && alt) return;   /* AltGr: the character itself */
    snprintf(out, cap, "%s%s%s", ctrl ? "Ctrl+" : "", alt ? "Alt+" : "", shift && GetKeyState(VK_SHIFT) < 0 ? "Shift+" : "");
}

/* True when the key was taken (no WM_CHAR wanted). */
static bool key_down(WPARAM vk) {
    if (ui_key(vk)) return true;
    char mods[32];
    const char *name = special_key(vk);
    if (name) {
        if (vk == VK_RETURN && GetKeyState(VK_MENU) < 0) { mpv_cmd("cycle", "fullscreen", NULL); return true; }
        mods_of(mods, sizeof mods, true);
        keypress(mods, name);
        return true;
    }
    bool ctrl = GetKeyState(VK_CONTROL) < 0, alt = GetKeyState(VK_MENU) < 0;
    if ((ctrl != alt) && ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))) {   /* Ctrl+x, Alt+x */
        char ch[2] = { (char)(vk >= 'A' && vk <= 'Z' && GetKeyState(VK_SHIFT) >= 0 ? vk + 32 : vk), 0 };
        mods_of(mods, sizeof mods, false);
        keypress(mods, ch);
        return true;
    }
    return false;
}

static void key_char(WPARAM ch) {
    if (ch < 0x20 || ch == 0x7f || ch == ' ') return;
    static wchar_t high;
    wchar_t w[3] = { 0 };
    if (IS_HIGH_SURROGATE(ch)) { high = (wchar_t)ch; return; }
    if (IS_LOW_SURROGATE(ch) && high) { w[0] = high; w[1] = (wchar_t)ch; high = 0; }
    else w[0] = (wchar_t)ch;
    char u8[16];
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, u8, sizeof u8, NULL, NULL)) return;
    const char *name = !strcmp(u8, "#") ? "SHARP" : u8;   /* '#' starts a comment in mpv's key syntax */
    keypress("", name);
}

/* ---- the three windows ----
 *
 * Windows ignores the alpha of a GPU swapchain window, and a window region is all
 * or nothing per pixel, so the controls can't be a see-through window over the
 * video. Instead, from the bottom up:
 *   - Bare's window (P.overlay): the app's window. It takes every click, key, drag,
 *     resize and drop, and draws as usual, but its own picture is hidden behind:
 *   - the video window (P.video), where mpv draws, and
 *   - the face window (face), which shows Bare's frames (bare_window_frames,
 *     premultiplied alpha) with UpdateLayeredWindow, so the controls blend with the
 *     video pixel by pixel, soft edges and shadows included.
 * Both are owned by Bare's window, so they stay above it and move, minimise and
 * come to the front with it, and both are layered and transparent to the mouse, so
 * the mouse always reaches Bare's window under them. */

static WNDPROC bare_proc;
static HWND face;
static RECT before_fullscreen, before_pip;

/* The SDL window's client area on screen: where the video and face windows go. A maximised window's frame hangs past
   the screen, so the window rect is not it. False while minimised. */
static bool overlay_rect(RECT *r) {
    POINT o = { 0, 0 };
    if (!P.overlay || IsIconic(P.overlay) || !GetClientRect(P.overlay, r) || r->right <= 0 || r->bottom <= 0) return false;
    if (!ClientToScreen(P.overlay, &o)) return false;
    OffsetRect(r, o.x, o.y);
    return true;
}

static void follow_overlay(void) {
    RECT r;
    if (!overlay_rect(&r)) return;
    UINT f = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    if (P.video) SetWindowPos(P.video, NULL, r.left, r.top, r.right - r.left, r.bottom - r.top, f);
    if (face) SetWindowPos(face, NULL, r.left, r.top, r.right - r.left, r.bottom - r.top, f);
}

/* Each frame Bare draws, onto the face window. */
static struct {
    HDC dc;
    HBITMAP bmp, old;
    void *bits;
    int w, h;
} L;

static void on_frame(void *user, const void *pixels, int w, int h, int pitch, bool bgra) {
    (void)user;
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
}

static LRESULT CALLBACK overlay_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_WINDOWPOSCHANGING: {   /* SDL places its window HWND_NOTOPMOST as it moves it: keep picture in picture on top */
        LRESULT r = CallWindowProcW(bare_proc, w, msg, wp, lp);
        WINDOWPOS *pos = (WINDOWPOS *)lp;
        if (P.pip && !(pos->flags & SWP_NOZORDER)) pos->hwndInsertAfter = HWND_TOPMOST;
        return r;
    }
    case WM_WINDOWPOSCHANGED: {
        LRESULT r = CallWindowProcW(bare_proc, w, msg, wp, lp);
        follow_overlay();
        return r;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && P.hide_cursor) { SetCursor(NULL); return TRUE; }
        break;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        P.last_input = bare_time();
        if (opts_typing() && !(wp == VK_ESCAPE || (wp == VK_OEM_COMMA && GetKeyState(VK_CONTROL) < 0))) break;   /* typing in a field */
        if (key_down(wp)) return 0;
        break;
    case WM_CHAR:
        if (opts_typing()) break;
        key_char(wp);
        return 0;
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

static void video_children(void) { EnumChildWindows(P.video, disable_child, 0); }

static LRESULT CALLBACK picture_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: {
        if (w != P.video) return 1;
        RECT r;
        GetClientRect(w, &r);
        FillRect((HDC)wp, &r, GetStockObject(BLACK_BRUSH));
        return 1;
    }
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_CLOSE:
        P.quit = true;
        bare_wake();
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
    GetWindowRect(P.overlay, &r);
    return CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, cls, L"BareSplorer Player",
                           WS_POPUP | WS_CLIPCHILDREN, r.left, r.top, r.right - r.left, r.bottom - r.top, P.overlay, NULL,
                           wc.hInstance, NULL);
}

static bool attach_windows(void) {
    EnumThreadWindows(GetCurrentThreadId(), find_overlay, (LPARAM)&P.overlay);
    if (!P.overlay) return false;
    bare_proc = (WNDPROC)SetWindowLongPtrW(P.overlay, GWLP_WNDPROC, (LONG_PTR)overlay_proc);
    P.video = make_picture_window(L"BareSplorerPlayerVideo");
    face = make_picture_window(L"BareSplorerPlayerFace");
    if (!P.video || !face) return false;
    SetLayeredWindowAttributes(P.video, 0, 255, LWA_ALPHA);   /* opaque; layered only so the mouse goes through */
    SetWindowPos(P.video, face, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);   /* the face on top */
    DWORD round = 2;   /* DWMWCP_ROUND, like Bare's frameless window */
    DwmSetWindowAttribute(P.video, 33, &round, sizeof round);
    bare_window_frames(on_frame, NULL);
    ShowWindow(P.video, SW_SHOWNOACTIVATE);
    ShowWindow(face, SW_SHOWNOACTIVATE);
    follow_overlay();
    return true;
}

void win_title(const char *title) {
    wchar_t w[512];
    if (!title || !title[0] || !MultiByteToWideChar(CP_UTF8, 0, title, -1, w, 512)) wcscpy(w, L"BareSplorer Player");
    bare_title(title && title[0] ? title : "BareSplorer Player");
}

static RECT work_area(void) {
    MONITORINFO mi = { sizeof mi };
    GetMonitorInfoW(MonitorFromWindow(P.overlay ? P.overlay : P.video, MONITOR_DEFAULTTONEAREST), &mi);
    return mi.rcWork;
}

/* Once per file: the window takes the video's shape, at most 70% of the screen, around its old centre. */
void win_fit_video(void) {
    if (P.fitted || P.fullscreen || P.pip || P.dw <= 0 || P.dh <= 0 || !P.overlay || IsZoomed(P.overlay)) return;
    P.fitted = true;
    RECT wa = work_area(), cur;
    GetWindowRect(P.overlay, &cur);
    double maxw = (wa.right - wa.left) * 0.7, maxh = (wa.bottom - wa.top) * 0.7, s = fmin(maxw / P.dw, maxh / P.dh);
    if (s > 1.0) s = 1.0;
    int w = (int)(P.dw * s), h = (int)(P.dh * s);
    int minw = (int)(480 * bare_pixel_scale());
    if (w < minw) { h = h * minw / (w ? w : 1); w = minw; }
    int cx = (cur.left + cur.right) / 2, cy = (cur.top + cur.bottom) / 2;
    int x = cx - w / 2, y = cy - h / 2;
    if (x < wa.left) x = wa.left;
    if (y < wa.top) y = wa.top;
    if (x + w > wa.right) x = wa.right - w;
    if (y + h > wa.bottom) y = wa.bottom - h;
    SetWindowPos(P.overlay, NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

void win_fullscreen(bool on) {
    if (on == P.fullscreen || !P.overlay) return;
    if (on) {
        if (P.pip) win_pip(false);
        GetWindowRect(P.overlay, &before_fullscreen);
        MONITORINFO mi = { sizeof mi };
        GetMonitorInfoW(MonitorFromWindow(P.overlay, MONITOR_DEFAULTTONEAREST), &mi);
        P.fullscreen = true;
        RECT m = mi.rcMonitor;
        SetWindowPos(P.overlay, HWND_TOP, m.left, m.top, m.right - m.left, m.bottom - m.top, SWP_NOACTIVATE);
    } else {
        P.fullscreen = false;
        RECT r = before_fullscreen;
        SetWindowPos(P.overlay, NULL, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    DWORD round = on ? 1 : 2;   /* square corners in fullscreen */
    DwmSetWindowAttribute(P.video, 33, &round, sizeof round);
    DwmSetWindowAttribute(P.overlay, 33, &round, sizeof round);
    bare_wake();
}

/* Picture in picture: a small window in the corner of the screen, above everything. */
void win_pip(bool on) {
    if (on == P.pip || !P.overlay) return;
    if (on) {
        if (P.fullscreen) mpv_set_flag("fullscreen", false);
        GetWindowRect(P.overlay, &before_pip);
        RECT wa = work_area();
        double scale = bare_pixel_scale(), aspect = P.dw > 0 && P.dh > 0 ? (double)P.dw / P.dh : 16.0 / 9.0;
        int w = (int)(400 * scale), h = (int)(w / aspect), m = (int)(24 * scale);
        P.pip = true;
        SetWindowPos(P.overlay, HWND_TOPMOST, wa.right - w - m, wa.bottom - h - m, w, h, SWP_NOACTIVATE);
    } else {
        P.pip = false;
        RECT r = before_pip;
        SetWindowPos(P.overlay, HWND_NOTOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOACTIVATE);
    }
    bare_wake();
}

void win_minimize(void) { ShowWindow(P.overlay, SW_MINIMIZE); }

/* ---- main ---- */

static BareFont load_system_font(const wchar_t *file) {
    wchar_t dir[MAX_PATH], path[MAX_PATH * 2];
    GetWindowsDirectoryW(dir, MAX_PATH);
    _snwprintf(path, MAX_PATH * 2, L"%ls\\Fonts\\%ls", dir, file);
    path[MAX_PATH * 2 - 1] = 0;
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return 0;
    char u8[MAX_PATH * 3];
    WideCharToMultiByte(CP_UTF8, 0, path, -1, u8, sizeof u8, NULL, NULL);
    return bare_font_load(u8);
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    P.pos = -1;
    P.cache = -1;
    P.ab_a = P.ab_b = -1;
    P.plpos = -1;
    P.chapter = -1;
    if (!mpvlib_load(NULL)) {
        MessageBoxW(NULL, L"libmpv-2.dll is missing next to BareSplorerPlayer.exe. Reinstall BareSplorer with its player.",
                    L"BareSplorer Player", MB_OK | MB_ICONWARNING);
        return 2;
    }
    if (!bare_window_with(.width = 960, .height = 540, .title = "BareSplorer Player", .frameless = true,
                          .min_width = 240, .min_height = 135, .no_snapshot = true))
        return 2;
    if (!attach_windows()) return 2;
    P.icons = load_system_font(L"SegoeIcons.ttf");
    if (!P.icons) P.icons = load_system_font(L"segmdl2.ttf");
    if (!start_mpv()) {
        MessageBoxW(NULL, L"mpv couldn't start.", L"BareSplorer Player", MB_OK | MB_ICONWARNING);
        return 2;
    }
    apply_args();
    bare_background(BARE_RGBA(0, 0, 0, 0));   /* clear: the video shows wherever there are no controls */
    while (!P.quit && bare_frame()) {
        pump();
        if (P.quit) break;
        ui_frame();
    }
    thumbs_close();
    M.mpv_terminate_destroy(P.mpv);   /* tells IPC clients (BareSplorer) it ended */
    P.mpv = NULL;
    DestroyWindow(face);
    DestroyWindow(P.video);
    bare_quit();
    return 0;
}
