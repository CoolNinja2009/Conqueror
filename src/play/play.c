/* play.c: ConquerorPlayer.exe, Conqueror's own video player: mpv's engine (libmpv) with controls drawn by Bare.
 *
 * Two windows make one player. The video window (plain Win32, the one in the taskbar) is where libmpv draws, through
 * its "wid" option. Over it, owned by it so it always stays on top, is a frameless, see-through Bare window the same
 * size: the controls, and the surface that takes every click and key. When the Bare window moves or resizes, the
 * video window follows within the same message.
 *
 * Where mpv cannot draw in a window of ours (Linux), there is one window, and picture.c gives mpv's picture to Bare.
 *
 * Everything else is mpv's. The command line takes mpv's options (--name=value, --name, --no-name) and files, so
 * Conqueror starts it exactly like mpv.exe (--input-ipc-server, --start, --) and follows it over mpv's own IPC.
 * mpv's config folder, input.conf and scripts load as usual, and keys go to mpv as keypresses, so every default
 * binding works; mpv's "fullscreen" property and its quit drive this window. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "bare.h"
#include "mpvlib.h"
#include "../mediatools.h"
#include "opts.h"
#include "picture.h"
#include "artjob.h"
#include "lyricjob.h"
#include "lyricmany.h"
#include "queue.h"
#include "sound.h"
#include "store.h"
#include "tagjob.h"
#include "thumbs.h"
#include "ui.h"
#include "../textfonts.h"
#include "vis.h"
#include "vis_export.h"
#include "vis_list.h"
#include "../plat/plat.h"
#include "../plat/plat_font.h"
#include "../plat/plat_player_window.h"
#ifdef __linux__
#include "../plat/plat_window.h"
#endif

Player P;

/* ---- mpv ---- */

enum {   /* observed properties, by reply id */
    OB_PAUSE = 1, OB_TIME, OB_DURATION, OB_VOLUME, OB_MUTE, OB_TITLE, OB_PATH, OB_FULLSCREEN, OB_TRACKS, OB_CHAPTERS,
    OB_EOF, OB_IDLE, OB_SPEED, OB_CACHE, OB_DW, OB_DH, OB_AB_A, OB_AB_B, OB_CHAPTER, OB_PLAYLIST,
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
        double id = 0, sel = 0, ext = 0, art = 0, img = 0;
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
        node_num(t, "albumart", &art);
        node_num(t, "image", &img);
        k->albumart = art != 0;
        k->image = img != 0;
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

static bool refit;   /* the size of the picture changed: fit after all events, when the width and the height both came */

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
    case OB_TRACKS: if (!none) read_tracks(p->data); else P.ntracks = 0; vis_tracks_changed(); break;
    case OB_CHAPTERS: if (!none) read_chapters(p->data); else P.nchapters = 0; break;
    case OB_PLAYLIST: queue_event(e); break;
    case OB_EOF: P.eof = flag; break;
    case OB_IDLE: P.idle = flag; vis_idle_changed(); break;
    case OB_SPEED: P.speed = d; break;
    case OB_CACHE: P.cache = none ? -1 : d; break;
    case OB_DW: P.dw = none ? 0 : (int)d; refit = true; break;
    case OB_DH: P.dh = none ? 0 : (int)d; refit = true; break;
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
        if (e->event_id == MPV_EVENT_PLAYBACK_RESTART || e->event_id == MPV_EVENT_SEEK) { read_clock(); vis_seeked(); }
        if (e->event_id == MPV_EVENT_SEEK) sound_seeked();
        if (e->event_id == MPV_EVENT_PROPERTY_CHANGE) on_property(e);
        else if (e->event_id == MPV_EVENT_COMMAND_REPLY) queue_event(e);
        else if (e->event_id == MPV_EVENT_SHUTDOWN) P.quit = true;
        else if (e->event_id == MPV_EVENT_FILE_LOADED) {
            P.loaded_at = bare_time();
            P.fitted = false;
            ui_file_loaded();
            vis_file_loaded();
        }
        else if (e->event_id == MPV_EVENT_START_FILE) P.ab_a = P.ab_b = -1;
        else if (e->event_id == MPV_EVENT_END_FILE) {
            const mpv_event_end_file *end = e->data;
            if (end && end->reason == MPV_END_FILE_REASON_ERROR) ui_start_done();   /* the place was for this file only */
        }
        else if (e->event_id == MPV_EVENT_VIDEO_RECONFIG) video_children();
        else if (e->event_id == MPV_EVENT_CLIENT_MESSAGE) {
            const mpv_event_client_message *m = e->data;
            if (m && m->num_args >= 1 && !strcmp(m->args[0], "conqueror-vis")) vis_message(m->num_args - 1, m->args + 1);
            else if (m && m->num_args >= 2 && !strcmp(m->args[0], "conqueror")) ui_message(m->num_args - 1, m->args + 1);
        }
    }
    if (refit) {
        refit = false;
        win_fit_video();
    }
}

static void observe(void) {
    static const struct { int id; const char *name; mpv_format f; } obs[] = {
        { OB_PAUSE, "pause", MPV_FORMAT_FLAG },
        { OB_DURATION, "duration", MPV_FORMAT_DOUBLE }, { OB_VOLUME, "volume", MPV_FORMAT_DOUBLE },
        { OB_MUTE, "mute", MPV_FORMAT_FLAG }, { OB_TITLE, "media-title", MPV_FORMAT_STRING },
        { OB_PATH, "path", MPV_FORMAT_STRING }, { OB_FULLSCREEN, "fullscreen", MPV_FORMAT_FLAG },
        { OB_TRACKS, "track-list", MPV_FORMAT_NODE }, { OB_CHAPTERS, "chapter-list", MPV_FORMAT_NODE },
        { OB_PLAYLIST, "playlist", MPV_FORMAT_NODE },
        { OB_EOF, "eof-reached", MPV_FORMAT_FLAG },
        { OB_IDLE, "idle-active", MPV_FORMAT_FLAG }, { OB_SPEED, "speed", MPV_FORMAT_DOUBLE },
        { OB_DW, "dwidth", MPV_FORMAT_INT64 },
        { OB_DH, "dheight", MPV_FORMAT_INT64 }, { OB_AB_A, "ab-loop-a", MPV_FORMAT_DOUBLE },
        { OB_AB_B, "ab-loop-b", MPV_FORMAT_DOUBLE }, { OB_CHAPTER, "chapter", MPV_FORMAT_INT64 },
        { OB_LOOP_FILE, "loop-file", MPV_FORMAT_STRING },
    };
    int paused = 0;   /* the first message about it can come some frames later, and a file that opens paused must not count as heard */
    if (M.mpv_get_property(P.mpv, "pause", MPV_FORMAT_FLAG, &paused) >= 0) P.pause = paused;
    for (size_t i = 0; i < sizeof obs / sizeof obs[0]; i++) M.mpv_observe_property(P.mpv, (uint64_t)obs[i].id, obs[i].name, obs[i].f);
}

/* UTF-16 to UTF-8 with its NUL. False when it does not fit. */
static bool u8(const wchar_t *w, char *out, int cap) {
    if (!w[0]) { out[0] = 0; return cap > 0; }
    return plat_utf16_to_utf8(w, -1, out, cap) > 0;
}

/* UTF-8 to UTF-16 with its NUL. False when it does not fit. */
static bool w16(const char *s, wchar_t *out, int cap) {
    if (!s[0]) { out[0] = 0; return cap > 0; }
    return plat_utf8_to_utf16(s, -1, out, cap) > 0;
}

/* mpv's options and the files from our command line. */
static void apply_args(void) {
    int argc = 0, files = 0;
    wchar_t **argv = plat_args(&argc);
    char **list = argv ? calloc((size_t)argc + 1, sizeof *list) : NULL;
    bool options = true;
    for (int i = 1; list && i < argc; i++) {
        char a[8192];
        if (!u8(argv[i], a, sizeof a)) continue;
        if (options && !strcmp(a, "--")) { options = false; continue; }
        if (options && a[0] == '-' && a[1] == '-' && a[2]) {
            char *name = a + 2, *eq = strchr(name, '=');
            const char *value = "yes";
            if (eq) { *eq = 0; value = eq + 1; }
            else if (!strncmp(name, "no-", 3)) { name += 3; value = "no"; }
            if (!strcmp(name, "conqueror-private")) { store_private(true); continue; }   /* no queue and no history on the disk */
            if (!strcmp(name, "conqueror-details")) { ui_want_details(); continue; }
            if (!strcmp(name, "wid") || !strcmp(name, "osc")) continue;   /* ours */
            if (!strcmp(name, "start")) copy(P.start, sizeof P.start, value);
            M.mpv_set_option_string(P.mpv, name, value);
            continue;
        }
        if ((list[files] = _strdup(a)) != NULL) files++;
    }
    plat_args_free(argv);
    queue_start((const char *const *)list, files);
    for (int i = 0; i < files; i++) free(list[i]);
    free(list);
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
        "Ctrl+= add audio-delay 0.1\n"
        "Ctrl+l script-message conqueror queue\n"
        "> script-message conqueror next\n"
        "< script-message conqueror previous\n"
        "NEXT script-message conqueror next\n"
        "PREV script-message conqueror previous\n"
        "Ctrl+h script-message conqueror shuffle\n"
        "Alt+s script-message conqueror swarm settings\n"
        "Alt+l script-message conqueror swarm shapes\n"
        "Alt+m script-message conqueror swarm mode\n"
        "Alt+h script-message conqueror swarm help\n"
        "Alt+n script-message conqueror swarm next\n"
        "Alt+b script-message conqueror swarm back\n"
        "Alt+r script-message conqueror swarm new\n"
        "Alt+a script-message conqueror swarm auto\n"
        "Alt+c script-message conqueror swarm colors\n"
        "Alt+z script-message conqueror swarm undo\n";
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
    wchar_t low[PLAT_PATH_MAX];
    size_t n = 0;
    for (; name[n] && n + 1 < PLAT_PATH_MAX; n++) low[n] = (wchar_t)towlower(name[n]);
    low[n] = 0;
    static const wchar_t *const words[] = { L"osc", L"modernx", L"modernz", L"mordenx", L"mfpbar", L"tethys" };
    for (size_t i = 0; i < sizeof words / sizeof *words; i++)
        if (wcsstr(low, words[i])) return true;
    return false;
}

/* autoload.lua of mpv puts the rest of the folder into the playlist. The player does that itself (queue.c), so each song would be there twice. */
static bool adds_folder(const wchar_t *name) { return !_wcsnicmp(name, L"autoload", 8); }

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
    wchar_t dir[PLAT_PATH_MAX], pattern[PLAT_PATH_MAX + 4];
    bool ok = out.format == MPV_FORMAT_STRING && w16(out.u.string, dir, PLAT_PATH_MAX);
    M.mpv_free_node_contents(&out);
    if (!ok || _snwprintf(pattern, PLAT_PATH_MAX + 4, L"%ls" PLAT_SEPW L"*", dir) < 0) return;
    pattern[PLAT_PATH_MAX + 3] = 0;
    PlatDirEntry fd;
    PlatDir *h = plat_dir_open(pattern, PLAT_DIR_PATTERN);
    if (!h) return;
    while (plat_dir_next(h, &fd)) {
        if (fd.name[0] == L'.' || replaces_controls(fd.name) || adds_folder(fd.name)) continue;
        bool folder = (fd.attrs & PLAT_ATTR_DIRECTORY) != 0;
        if (!folder && !script_file(fd.name)) continue;
        wchar_t path[PLAT_PATH_MAX * 2];
        char u8s[PLAT_PATH_MAX * 6];
        if (_snwprintf(path, PLAT_PATH_MAX * 2, L"%ls" PLAT_SEPW L"%ls", dir, fd.name) < 0) continue;
        path[PLAT_PATH_MAX * 2 - 1] = 0;
        if (u8(path, u8s, sizeof u8s)) mpv_cmd("load-script", u8s, NULL);
    }
    plat_dir_close(h);
}

static bool start_mpv(void) {
    P.mpv = M.mpv_create();
    if (!P.mpv) return false;
    char wid[32];
    snprintf(wid, sizeof wid, "%lld", (long long)plat_playwin_video_id());
    bool own_window = plat_playwin_video_id() != 0;               /* else picture.c shows the picture */
    if (own_window) M.mpv_set_option_string(P.mpv, "wid", wid);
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
    M.mpv_set_option_string(P.mpv, "autocreate-playlist", "same");   /* the rest of the folder, videos or songs (queue.c) */
    M.mpv_set_option_string(P.mpv, "directory-filter-types", "video,audio");
    M.mpv_set_option_string(P.mpv, "directory-mode", "ignore");  /* a subfolder is not the next video */
    opts_load_config();                                          /* options kept from the settings panel */
    if (!own_window) {
        M.mpv_set_option_string(P.mpv, "vo", "libmpv");
        M.mpv_set_option_string(P.mpv, "hwdec", "auto-copy-safe");   /* the pixels must come to the memory */
    }
    if (M.mpv_initialize(P.mpv) < 0) return false;
    opts_load_config();                                          /* again: over what the user's mpv.conf set */
    if (!own_window) {
        M.mpv_set_property_string(P.mpv, "vo", "libmpv");
        if (!picture_start(P.mpv)) return false;
    }
    /* the config may have turned these on again; ours win */
    M.mpv_set_property_string(P.mpv, "input-vo-keyboard", "no");
    M.mpv_set_property_string(P.mpv, "input-cursor", "no");
    M.mpv_set_wakeup_callback(P.mpv, on_wake, NULL);
    observe();
    load_user_scripts();
    default_bindings();
    return true;
}

/* ---- the windows (src/plat/win/player_window.c) ----
 *
 * Bare's window takes every click and key. The platform layer puts the video window (where mpv draws) and the face
 * window (Bare's frames, blended over the video) over it, and gives its keys, wheel and Ctrl+drag to mpv through
 * these hooks. */

static bool hook_ready(void) { return P.mpv != NULL; }
static void hook_input(void) { P.last_input = bare_time(); }
static void hook_close(void) {
    P.quit = true;
    bare_wake();
}

static const PlatPlayHooks hooks = {
    .ready = hook_ready, .command = mpv_cmd, .key = ui_key, .wants_key = ui_wants_key, .typing = ui_typing,
    .over_controls = ui_over_controls, .input = hook_input, .close = hook_close,
};

static PlatPlayRect before_fullscreen, before_pip;

static void video_children(void) { plat_playwin_disable_video_children(); }

/* Each frame Bare draws, onto the face window. */
static void on_frame(void *user, const void *pixels, int w, int h, int pitch, bool bgra) {
    (void)user;
    plat_playwin_show_frame(pixels, w, h, pitch, bgra);
}

static bool attach_windows(void) {
    if (!plat_playwin_attach(&hooks)) return false;
    if (plat_playwin_video_id()) bare_window_frames(on_frame, NULL);
    return true;
}

void win_title(const char *title) { bare_title(title && title[0] ? title : "Conqueror Player"); }

/* Once per file: the window takes the video's shape, at most 70% of the screen, around its old centre. */
void win_fit_video(void) {
    if (P.fitted || P.fullscreen || P.pip || P.dw <= 0 || P.dh <= 0 || !plat_playwin_ready() || plat_playwin_maximized())
        return;
    if (vis_active()) return;   /* the visualiser keeps the window's shape: no fit to the cover art */
    P.fitted = true;
    PlatPlayRect wa = plat_playwin_monitor(true), cur;
    plat_playwin_rect(&cur);
    double maxw = (wa.right - wa.left) * 0.7, maxh = (wa.bottom - wa.top) * 0.7, s = fmin(maxw / P.dw, maxh / P.dh);
    if (s > 1.0) s = 1.0;
    int w = (int)(P.dw * s), h = (int)(P.dh * s);
    int minw = (int)(480 * bare_pixel_scale());
    if (w < minw) { h = h * minw / (w ? w : 1); w = minw; }
    if (h > maxh) h = (int)maxh;   /* a tall video in a narrow window: black bars, and the title stays on the screen */
    int cx = (cur.left + cur.right) / 2, cy = (cur.top + cur.bottom) / 2;
    int x = cx - w / 2, y = cy - h / 2;
    if (x < wa.left) x = wa.left;
    if (y < wa.top) y = wa.top;
    if (x + w > wa.right) x = wa.right - w;
    if (y + h > wa.bottom) y = wa.bottom - h;
    plat_playwin_place(&(PlatPlayRect){ x, y, x + w, y + h }, PLAT_PLAYZ_KEEP);
}

void win_fullscreen(bool on) {
    if (on == P.fullscreen || !plat_playwin_ready()) return;
    if (on) {
        if (P.pip) win_pip(false);
        plat_playwin_rect(&before_fullscreen);
        PlatPlayRect m = plat_playwin_monitor(false);
        P.fullscreen = true;
        plat_playwin_place(&m, PLAT_PLAYZ_TOP);
    } else {
        P.fullscreen = false;
        plat_playwin_place(&before_fullscreen, PLAT_PLAYZ_KEEP);
    }
    plat_playwin_square_corners(on);   /* square corners in fullscreen */
    bare_wake();
}

/* Picture in picture: a small window in the corner of the screen, above everything. */
void win_pip(bool on) {
    if (on == P.pip || !plat_playwin_ready()) return;
    if (on) {
        if (P.fullscreen) { mpv_set_flag("fullscreen", false); win_fullscreen(false); }   /* now: the event of mpv comes after the small window */
        plat_playwin_rect(&before_pip);
        PlatPlayRect wa = plat_playwin_monitor(true);
        double scale = bare_pixel_scale(), aspect = P.dw > 0 && P.dh > 0 && !vis_active() ? (double)P.dw / P.dh : 16.0 / 9.0;
        int w = (int)(400 * scale), h = (int)(w / aspect), m = (int)(24 * scale);
        P.pip = true;
        plat_playwin_set_pip(true);
        int x = wa.right - w - m, y = wa.bottom - h - m;
        plat_playwin_place(&(PlatPlayRect){ x, y, x + w, y + h }, PLAT_PLAYZ_TOPMOST);
    } else {
        P.pip = false;
        plat_playwin_set_pip(false);
        plat_playwin_place(&before_pip, PLAT_PLAYZ_NOT_TOPMOST);
    }
    bare_wake();
}

void win_minimize(void) { plat_playwin_minimize(); }

void win_direct(bool on) {
    bool own_window = plat_playwin_video_id() != 0;
    bare_window_frames(on || !own_window ? NULL : on_frame, NULL);
    bare_background(on || !own_window ? BARE_RGBA(0, 0, 0, 255) : BARE_RGBA(0, 0, 0, 0));   /* clear: the video shows */
    plat_playwin_set_direct(on);
    bare_wake();
}

/* ---- main ---- */

static BareFont load_system_font(const wchar_t *file) {
    wchar_t path[PLAT_PATH_MAX];
    if (!plat_font_file(file, path, PLAT_PATH_MAX)) return 0;
    char u8s[PLAT_PATH_MAX * 3];
    u8(path, u8s, sizeof u8s);
    return bare_font_load(u8s);
}

static bool open_window(void) {
    return bare_window_with(.width = 960, .height = 540, .title = "Conqueror Player", .frameless = true,
                            .min_width = 240, .min_height = 135, .no_snapshot = true);
}

/* Setup does not bring libmpv: Conqueror downloads it. A player that starts before that shows the progress, and then plays. False: the user
 * closed the window. */
static bool wait_for_library(bool *window) {
    char text[300];
    if (!open_window()) return true;
    *window = true;
    bare_background(BARE_RGBA(0, 0, 0, 255));
    media_tools_start(false);
    while (bare_frame()) {
        bool more = media_tools_waiting(true, text, sizeof text);       /* before the load: the end can come between the two */
        if (mpvlib_load(NULL)) { media_tools_quit(); return true; }     /* the worker wakes the window after each change */
        if (bare_key_pressed(BARE_KEY_ESCAPE)) break;
        if (!more) snprintf(text, sizeof text, "The player can't use its video tools. In Conqueror, open Settings > About and choose Check again.");
        bare_stack(.id = BARE_ID("wait"), .width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .padding = 32) {
            bare_column(.gap = 16, .align = BARE_CENTER) {
                bare_text(text, .size = 14, .color = BARE_WHITE);
                bare_row(.id = BARE_ID("wait_close"), .pad = { 8, 16, 8, 16 }, .radius = 6, .color = BARE_RGBA(255, 255, 255, 36),
                         .a11y = { .role = BARE_ROLE_BUTTON, .label = "Close" }) {
                    if (bare_this().clicked) bare_window_close();
                    bare_text("Close", .size = 13, .color = BARE_WHITE, .nowrap = true);
                }
            }
        }
    }
    media_tools_quit();
    bare_quit();
    return false;
}

int main(int argc, char **argv) {
    plat_playwin_dpi_aware();
    if (argc == 4 && !strcmp(argv[1], "--render-visualizer")) return vis_export_worker(argv[2], argv[3]);
    if (argc == 3 && !strcmp(argv[1], "--check-visualizer")) {   /* for an author: the result goes to standard output */
        wchar_t file[PLAT_PATH_MAX];
        return plat_utf8_to_utf16(argv[2], -1, file, PLAT_PATH_MAX) > 0 ? vis_list_check(file) : 2;
    }
    P.pos = -1;
    P.cache = -1;
    P.ab_a = P.ab_b = -1;
    P.chapter = -1;
    bool window = false;
    if (!mpvlib_load(NULL)) {
        media_tools_init(bare_wake);
        if (media_tools_here() && !wait_for_library(&window)) return 0;
    }
    if (!mpvlib_load(NULL)) {
#ifdef _WIN32
        plat_playwin_warn(L"A part of the player is missing. Install Conqueror again with its player.");
#else
        plat_playwin_warn(L"The library of mpv (libmpv.so.2) is missing. Install mpv with the packages of your system.");
#endif
        return 2;
    }
    if (!window && !open_window()) {
#ifdef __linux__
        plat_window_failed("Conqueror Player");
#endif
        return 2;
    }
    if (!attach_windows()) return 2;
    int size;
    const void *icons = plat_font_icons(&size);
    P.icons = icons ? bare_font_from_memory(icons, size) : load_system_font(L"SegoeIcons.ttf");
    if (!P.icons) P.icons = load_system_font(L"segmdl2.ttf");
    textfonts_add();
    if (!start_mpv()) {
        plat_playwin_warn(L"mpv couldn't start.");
        return 2;
    }
    vis_init();
    queue_init();
    ui_init();
    apply_args();
    bare_background(BARE_RGBA(0, 0, 0, plat_playwin_video_id() ? 0 : 255));   /* clear: the video shows wherever there are no controls */
    while (!P.quit && bare_frame()) {
        pump();
        if (P.quit) break;
        queue_frame();
        sound_frame();
        ui_frame();
    }
    vis_export_cancel();
    tagjob_stop();
    artjob_stop();
    lyricjob_stop();
    lyricmany_stop();
    sound_close();
    queue_close();
    thumbs_close();
    vis_shutdown();
    picture_stop();
    M.mpv_terminate_destroy(P.mpv);   /* tells IPC clients (Conqueror) it ended */
    P.mpv = NULL;
    plat_playwin_destroy();
    tagjob_finish();   /* now no song is open */
    bare_quit();
    return 0;
}
