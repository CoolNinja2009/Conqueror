/* play.c: ConquerorPlayer.exe, Conqueror's own video player: mpv's engine (libmpv) with controls drawn by Bare.
 *
 * Two windows make one player. The video window (plain Win32, the one in the taskbar) is where libmpv draws, through
 * its "wid" option. Over it, owned by it so it always stays on top, is a frameless, see-through Bare window the same
 * size: the controls, and the surface that takes every click and key. When the Bare window moves or resizes, the
 * video window follows within the same message.
 *
 * Everything else is mpv's. The command line takes mpv's options (--name=value, --name, --no-name) and files, so
 * Conqueror starts it exactly like mpv.exe (--input-ipc-server, --start, --) and follows it over mpv's own IPC.
 * mpv's config folder, input.conf and scripts load as usual, and keys go to mpv as keypresses, so every default
 * binding works; mpv's "fullscreen" property and its quit drive this window. */
#include <windows.h>
#include <shellapi.h>
#include <dwmapi.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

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

/* Our changes to mpv's built-in bindings, in a section of default (weak) bindings on top of mpv's: they replace
 * mpv's built-in ones for the same keys, and the user's input.conf still replaces them.
 *   - The zoom keys zoom toward the cursor, as Ctrl+wheel does (mpv's own zoom keys grow from the middle).
 *   - The unshifted "+" key (= on US and many other layouts) does what "+" does with Alt and Ctrl, so Alt with the
 *     plus key zooms in without Shift. */
static void default_bindings(void) {
    static const char section[] =
        "Alt++ script-binding positioning/cursor-centric-zoom 0.1\n"
        "Alt+= script-binding positioning/cursor-centric-zoom 0.1\n"
        "Alt+- script-binding positioning/cursor-centric-zoom -0.1\n"
        "Alt+KP_ADD script-binding positioning/cursor-centric-zoom 0.1\n"
        "Alt+KP_SUBTRACT script-binding positioning/cursor-centric-zoom -0.1\n"
        "ZOOMIN script-binding positioning/cursor-centric-zoom 0.1\n"
        "ZOOMOUT script-binding positioning/cursor-centric-zoom -0.1\n"
        "Ctrl+= add audio-delay 0.1\n";
    int defaults = 1;   /* --no-input-default-bindings turns ours off too */
    if (M.mpv_get_property(P.mpv, "input-default-bindings", MPV_FORMAT_FLAG, &defaults) >= 0 && !defaults) return;
    mpv_cmd4("define-section", "conqueror", section, "default");
    mpv_cmd("enable-section", "conqueror", NULL);
}

/* The user's scripts, except those that replace mpv's on-screen controls (uosc, ModernX, ModernZ, mfpbar, a copy of
 * osc.lua...): they would draw a second set of controls, and take keys and clicks, over ours. mpv's own loading is
 * off (load-scripts=no before mpv_initialize), and each script in the config folder's scripts folder is loaded
 * here, by name, as mpv would have: a .lua/.js/.run/.dll file or a folder with a main script in it. */
static bool replaces_controls(const wchar_t *name) {
    wchar_t low[MAX_PATH];
    size_t n = 0;
    for (; name[n] && n + 1 < MAX_PATH; n++) low[n] = (wchar_t)towlower(name[n]);
    low[n] = 0;
    static const wchar_t *const words[] = { L"osc", L"modernx", L"modernz", L"mordenx", L"mfpbar", L"tethys" };
    for (size_t i = 0; i < sizeof words / sizeof *words; i++)
        if (wcsstr(low, words[i])) return true;
    return false;
}

static bool script_file(const wchar_t *name) {
    const wchar_t *dot = wcsrchr(name, L'.');
    return dot && (!_wcsicmp(dot, L".lua") || !_wcsicmp(dot, L".js") || !_wcsicmp(dot, L".run") || !_wcsicmp(dot, L".dll"));
}

static void load_user_scripts(void) {
    int loaded = 0;   /* an mpv.conf that says load-scripts=yes has had mpv load them all already */
    if (M.mpv_get_property(P.mpv, "load-scripts", MPV_FORMAT_FLAG, &loaded) >= 0 && loaded) return;
    const char *args[] = { "expand-path", "~~/scripts", NULL };
    mpv_node out;
    if (M.mpv_command_ret(P.mpv, args, &out) < 0) return;
    wchar_t dir[MAX_PATH], pattern[MAX_PATH + 4];
    bool ok = out.format == MPV_FORMAT_STRING && MultiByteToWideChar(CP_UTF8, 0, out.u.string, -1, dir, MAX_PATH);
    M.mpv_free_node_contents(&out);
    if (!ok || _snwprintf(pattern, MAX_PATH + 4, L"%ls\\*", dir) < 0) return;
    pattern[MAX_PATH + 3] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' || replaces_controls(fd.cFileName)) continue;
        bool folder = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (!folder && !script_file(fd.cFileName)) continue;
        wchar_t path[MAX_PATH * 2];
        char u8[MAX_PATH * 6];
        if (_snwprintf(path, MAX_PATH * 2, L"%ls\\%ls", dir, fd.cFileName) < 0) continue;
        path[MAX_PATH * 2 - 1] = 0;
        if (WideCharToMultiByte(CP_UTF8, 0, path, -1, u8, sizeof u8, NULL, NULL)) mpv_cmd("load-script", u8, NULL);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static bool start_mpv(void) {
    P.mpv = M.mpv_create();
    if (!P.mpv) return false;
    char wid[32];
    snprintf(wid, sizeof wid, "%lld", (long long)(intptr_t)P.video);
    M.mpv_set_option_string(P.mpv, "wid", wid);
    M.mpv_set_option_string(P.mpv, "config", "yes");             /* the user's mpv.conf, input.conf and scripts */
    M.mpv_set_option_string(P.mpv, "osc", "no");                 /* our controls instead of mpv's */
    M.mpv_set_option_string(P.mpv, "load-scripts", "no");        /* load_user_scripts: all but other controls */
    M.mpv_set_option_string(P.mpv, "input-default-bindings", "yes");
    M.mpv_set_option_string(P.mpv, "input-vo-keyboard", "no");   /* keys come to us and go to mpv as keypresses */
    M.mpv_set_option_string(P.mpv, "input-cursor", "no");        /* the mouse is ours */
    /* stay on the last frame of every file: replay, and Up next counts down before the next one ("yes" moves on by
     * itself before the last file, so Up next never showed) */
    M.mpv_set_option_string(P.mpv, "keep-open", "always");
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
    load_user_scripts();
    default_bindings();
    return true;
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
    if (!P.mpv || !P.overlay || !GetClientRect(P.overlay, &c) || !GetCursorPos(&pt) || !ScreenToClient(P.overlay, &pt)) return;
    if (!PtInRect(&c, pt) && GetCapture() != P.overlay) { pt.x = c.right / 2; pt.y = c.bottom / 2; }
    if (pt.x == mouse_sent_x && pt.y == mouse_sent_y) return;
    mouse_sent_x = pt.x;
    mouse_sent_y = pt.y;
    char x[16], y[16];
    snprintf(x, sizeof x, "%ld", (long)pt.x);
    snprintf(y, sizeof y, "%ld", (long)pt.y);
    mpv_cmd("mouse", x, y);   /* async commands run in order: mpv has the position before the key that follows */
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
    mpv_cmd("keypress", k, scale);
}

static void send_key(int mods, const char *name) { send_key_scaled(mods, name, NULL); }

/* A wheel message, as mpv's own window sends it: one keypress per message, scaled by the notches turned (precise
 * wheels and touchpads send less than a notch), with the modifiers held when it came. Not over our controls, which
 * scroll in Bare. */
static void wheel(UINT msg, WPARAM wp) {
    if (ui_over_controls()) return;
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
    if (ui_key(vk)) return true;
    char_consumed = false;
    UINT scan = (UINT)((lp >> 16) & 0xff);
    bool extended = ((lp >> 24) & 1) != 0;
    int mods = held_mods();
    if (vk == VK_RETURN && (mods & KEYMOD_ALT) && !(mods & KEYMOD_CTRL)) {   /* Enter-with-Alt: fullscreen */
        mpv_cmd("cycle", "fullscreen", NULL);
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

static char drag_key[64];   /* the mouse key held down in mpv during a Ctrl+drag, "" otherwise */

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
        bare_took_key = ui_wants_key(wp);
        if (bare_took_key) break;
        if (key_down(wp, lp)) return 0;
        break;
    case WM_CHAR:
        if (opts_typing()) break;
        if (bare_took_key) { bare_took_key = false; break; }
        key_char(wp);
        return 0;
    case WM_MOUSEMOVE:
        sync_mouse();
        break;
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
        P.last_input = bare_time();
        wheel(msg, wp);
        break;   /* Bare still scrolls its panels and menus */
    case WM_LBUTTONDOWN:   /* Ctrl+drag on the picture: mpv's Ctrl+MBTN_LEFT (drag-to-pan), held while the button is */
        if (!drag_key[0] && (wp & MK_CONTROL) && !P.pip && !opts_typing() && !ui_over_controls()) {
            key_name(held_mods(), "MBTN_LEFT", drag_key, sizeof drag_key);
            sync_mouse();
            mpv_cmd("keydown", drag_key, NULL);
            SetCapture(w);
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (drag_key[0]) { ReleaseCapture(); return 0; }   /* WM_CAPTURECHANGED lets the key go */
        break;
    case WM_CAPTURECHANGED:
        if (drag_key[0]) {
            mpv_cmd("keyup", drag_key, NULL);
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
    return CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, cls, L"Conqueror Player",
                           WS_POPUP | WS_CLIPCHILDREN, r.left, r.top, r.right - r.left, r.bottom - r.top, P.overlay, NULL,
                           wc.hInstance, NULL);
}

static bool attach_windows(void) {
    EnumThreadWindows(GetCurrentThreadId(), find_overlay, (LPARAM)&P.overlay);
    if (!P.overlay) return false;
    bare_proc = (WNDPROC)SetWindowLongPtrW(P.overlay, GWLP_WNDPROC, (LONG_PTR)overlay_proc);
    P.video = make_picture_window(L"ConquerorPlayerVideo");
    face = make_picture_window(L"ConquerorPlayerFace");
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
    if (!title || !title[0] || !MultiByteToWideChar(CP_UTF8, 0, title, -1, w, 512)) wcscpy(w, L"Conqueror Player");
    bare_title(title && title[0] ? title : "Conqueror Player");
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
        MessageBoxW(NULL, L"libmpv-2.dll is missing next to ConquerorPlayer.exe. Reinstall Conqueror with its player.",
                    L"Conqueror Player", MB_OK | MB_ICONWARNING);
        return 2;
    }
    if (!bare_window_with(.width = 960, .height = 540, .title = "Conqueror Player", .frameless = true,
                          .min_width = 240, .min_height = 135, .no_snapshot = true))
        return 2;
    if (!attach_windows()) return 2;
    P.icons = load_system_font(L"SegoeIcons.ttf");
    if (!P.icons) P.icons = load_system_font(L"segmdl2.ttf");
    if (!start_mpv()) {
        MessageBoxW(NULL, L"mpv couldn't start.", L"Conqueror Player", MB_OK | MB_ICONWARNING);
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
    M.mpv_terminate_destroy(P.mpv);   /* tells IPC clients (Conqueror) it ended */
    P.mpv = NULL;
    DestroyWindow(face);
    DestroyWindow(P.video);
    bare_quit();
    return 0;
}
