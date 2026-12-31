/* ui_vedit.c: the video editor workspace: the state, the commands, the keys, the play and the frame of the window
 * (docs/plans/m13-video-edit.md, section 2.9; docs/notes/video-editor.md, section "The window").
 *
 * The workspace is a flag, not a Tab, as the Editor tab of the code editor is: when it shows, ui_main draws it in
 * place of the folder and ui_preview draws nothing. ui_vedit.h lists the files of the editor. The core (src/vedit/)
 * holds the edit list, the keyframe index, the plan and the export. Each action is a registry command
 * (ui_commands.c): the buttons and the keys call ui_cmd, and ui_vedit_run does the work.
 *
 * Threads: one probe thread at a time (ffprobe for the source data), one keyframe scan for each source, the threads of
 * the preview and the threads of ui_vedit_media.c. The export queue (ui_vedit_export.c) has the export thread and the
 * recovery thread. The edit does not own an export: each export has its own copy of the plan, so the editor stays
 * usable while exports run. ui_vedit_quit stops and joins all threads. The texts come from docs/notes/m13-wording.md.
 *
 * The play: each clip has a deck, by its number (even or odd). The deck of the last clip that shows moves the playhead.
 * The next clip opens on the other deck before it starts, so a joint makes no pause. A clip that plays backwards has no
 * deck that can play it: the clock moves the playhead, and the deck shows one frame after the other without sound. */
#include "plat/plat_text.h"
#include "ui_vedit.h"
#include "ui_commands.h"
#include "db.h"
#include "mediatools.h"
#include "play/thumbs.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PANEL_MIN_WINDOW 1000.0f   /* the panel opens with the edit in a window of this width */
#define TITLE_US 3000000           /* the length of a new title */
#define PICTURE_US 5000000
#define IC_PAUSE_ 0xE769

/* ---- wording (docs/notes/m13-wording.md) ------------------------------------------------------------------------ */

static const char *const T_TAB = "Video editor";
static const char *const T_NO_FFMPEG = "Can't find ffmpeg. Put ffmpeg" W_EXE " and ffprobe" W_EXE " next to Conqueror "
                                       "or in a folder on PATH, then use :edit again.";
static const char *const T_ARCHIVE = "You can't edit a video in an archive. Extract it first.";
static const char *const T_NO_LIBMPV = "Install Conqueror Player to see the video here.";
static const char *const T_NO_EDIT = "Open a video with :edit first.";
static const char *const T_NO_SEL = "Select a clip first.";
static const char *const T_EMPTY_CLIP = "The editor has no clip to paste.";
static const char *const T_AT_EDGE = "The playhead is at the edge of the clip.";
static const char *const T_WAIT_KEYS = "The keyframes are still loading. Try again in a moment.";
static const char *const T_LOADING = "Reading the video\xE2\x80\xA6";
static const char *const T_LOADING_PROJECT = "Opening the project\xE2\x80\xA6";
static const char *const T_SWITCH = "Cut on keyframes";
static const char *const T_SWITCH_TIP = "On: each cut moves to a keyframe, and the export can copy the video with no "
                                        "quality loss. Off: each cut stays on the frame that you chose, and the export "
                                        "encodes the video again.";
static const char *const T_EMPTY = "Select a video and choose \"Edit video\", or enter :edit and a file name.";
static const char *const T_FULL_CLIPS = "The timeline has 256 clips at most.";
static const char *const T_FULL_VIDEOS = "The editor opens 16 videos at most.";
static const char *const T_NO_CLIPS = "The timeline has no clip.";
static const char *const T_CHANGED = "The video changed on disk. Open it again with :edit.";
static const char *const T_NO_FILTER = "This ffmpeg can't do that. Use the ffmpeg that comes with Conqueror.";

/* ---- state ------------------------------------------------------------------------------------------------------ */

VeState ve_state = { .sel = -1, .over = -1, .over_drag = -1, .fit = true, .pv_width = 960,
                     .deck = { { .source = -1, .clip = -1, .asset = -1 }, { .source = -1, .clip = -1, .asset = -1 },
                               { .source = -1, .clip = -1, .asset = -1 } } };

BareId ve_timeline_id(void) { return BARE_ID("vedit_timeline"); }

/* ---- small helpers ---------------------------------------------------------------------------------------------- */

/* m:ss.d, or h:mm:ss.d for one hour or more */
static void fmt_us(char *out, int cap, int64_t us) {
    if (us < 0) us = 0;
    long long ds = (long long)((us + 50000) / 100000);
    long long s = ds / 10, d = ds % 10, h = s / 3600, m = (s / 60) % 60, sec = s % 60;
    if (h) snprintf(out, (size_t)cap, "%lld:%02lld:%02lld.%lld", h, m, sec, d);
    else snprintf(out, (size_t)cap, "%lld:%02lld.%lld", s / 60, sec, d);
}
void ve_fmt_num(char *out, int cap, double v) {
    snprintf(out, (size_t)cap, "%.3f", v);
    char *dot = strchr(out, '.');
    if (!dot) return;
    char *e = out + strlen(out) - 1;
    while (e > dot && *e == '0') *e-- = 0;
    if (e == dot) *e = 0;
}
void vedit_fmt_time(char *out, int cap, int64_t us) { fmt_us(out, cap, us); }

/* plat_attrs through path_for_api, so a long path works too (nit c). */
static uint32_t attrs_api(const wchar_t *path) {
    wchar_t api[VEDIT_PATH + 8];
    path_for_api(api, (int)(sizeof api / sizeof api[0]), path);
    return plat_attrs(api);
}

bool ve_src_off(int s) { return s >= 0 && s < VEDIT_MAX_SOURCES && V.hold[s] != HOLD_NONE; }

bool ve_have_edit(void) { return V.list && V.list->nsources > 0; }

static int64_t length_us(void) { return V.list ? vedit_length(V.list) : 0; }

VeditClip *ve_clip(int i) { return V.list && i >= 0 && i < V.list->nclips ? &V.list->clips[i] : NULL; }

VeditOver *ve_over(void) {
    return V.list && V.pick == PICK_OVER && V.over >= 0 && V.over < V.list->novers ? &V.list->overs[V.over] : NULL;
}

bool ve_can(unsigned no) { return !V.caps_ok || !(V.caps.no_filter & no); }

static bool can_or_say(unsigned no) {
    if (ve_can(no)) return true;
    app_toast("%s", T_NO_FILTER);
    return false;
}

void ve_stop_playing(void) {
    if (!V.playing) return;
    V.playing = false;
    for (int d = 0; d < VPREV_DECKS; d++) {
        vprev_play(d, false);
        V.deck[d].play = false;
        V.deck[d].us = -1;   /* the frame at the playhead comes again, exactly */
    }
}

void ve_pick_clip(int i) {
    if (!ve_clip(i)) return;
    V.pick = PICK_CLIP;
    V.sel = i;
    vedit_mark(V.list, i, i, true);
}

void ve_after_change(void) {
    if (!V.list) return;
    VeditList *l = V.list;
    int first = -1;
    for (int i = l->nclips - 1; i >= 0; i--) if (l->clips[i].marked) first = i;
    if (!ve_clip(V.sel) || !l->clips[V.sel].marked) V.sel = first;
    if (V.pick == PICK_OVER && V.over >= l->novers) V.pick = PICK_CLIP;
    if (V.pick == PICK_MUSIC && !l->music.on) V.pick = PICK_CLIP;
    int64_t len = vedit_length(l);
    if (V.playhead > len) V.playhead = len;
    if (V.playhead < 0) V.playhead = 0;
    if (V.playing && l->changes != V.play_changes) ve_stop_playing();
}

static const char *why_text(VeditWhy w) {
    switch (w) {
    case VEDIT_WAIT_KEYS: return T_WAIT_KEYS;
    case VEDIT_WHY_AT_EDGE: case VEDIT_WHY_TOO_SHORT: return T_AT_EDGE;
    case VEDIT_WHY_EMPTY_CLIPBOARD: return T_EMPTY_CLIP;
    case VEDIT_WHY_FULL: return T_FULL_CLIPS;
    case VEDIT_WHY_NOT_MARKED: return T_NO_SEL;
    default: return NULL;
    }
}

bool ve_op_done(bool ok) {
    if (!ok) {
        const char *w = why_text(V.list->why);
        if (w) app_toast("%s", w);
    }
    ve_after_change();
    return ok;
}

/* ---- probes, scans and the open and close of an edit ------------------------------------------------------------ */

static unsigned probe_thread(void *arg) {
    VeProbe *p = arg;
    int cap = (int)sizeof p->err;
    switch (p->kind) {
    case GET_PROJECT:
        p->list = vedit_project_open(p->path, p->ffprobe, p->servers, &p->extra, &p->stop, p->err, cap);
        p->ok = p->list != NULL;
        break;
    case GET_SOUND: p->ok = vedit_probe_asset(p->ffprobe, p->path, VEDIT_ASSET_SOUND, &p->asset, &p->stop, p->err, cap); break;
    case GET_PICTURE: p->ok = vedit_probe_asset(p->ffprobe, p->path, VEDIT_ASSET_PICTURE, &p->asset, &p->stop, p->err, cap); break;
    default: p->ok = vedit_probe_source(p->ffprobe, p->path, &p->src, &p->stop, p->err, cap); break;
    }
    if (p->ok && p->ffmpeg[0]) p->caps_ok = vedit_caps(p->ffmpeg, &p->caps);   /* one time for each ffmpeg path */
    plat_atomic_set(&p->done, 1);
    bare_wake();
    return 0;
}

static bool probe_start(int kind, const wchar_t *path) {
    VeProbe *p = calloc(1, sizeof *p);
    if (!p) return false;
    p->kind = kind;
    wcscpy(p->ffprobe, V.ffprobe);
    wcscpy(p->ffmpeg, V.ffmpeg);
    wcsncpy(p->path, path, VEDIT_PATH - 1);
    if (kind == GET_PROJECT) vp_servers(p->servers, 1500);
    p->thread = plat_thread_start(probe_thread, p);
    if (!p->thread) { free(p); return false; }
    V.probe = p;
    return true;
}

static void probe_free(VeProbe *p) {
    if (!p) return;
    if (p->thread) {
        plat_atomic_set(&p->stop, 1);   /* vedit_run kills ffprobe within 30 ms */
        plat_thread_join(p->thread, PLAT_FOREVER);
        plat_thread_free(p->thread);
    }
    if (p->list) vedit_list_free(p->list);
    if (p->kind == GET_VIDEO) free(p->src.chapters);
    free(p);
}

static void queue_clear(void) {
    for (int i = 0; i < V.nqueue; i++) free(V.queue[i].path);
    V.nqueue = 0;
}

/* The drag of a title in the preview ends here: a command, or the end of the workspace, comes before the button is up. */
static void over_drag_end(void) {
    if (V.over_drag < 0) return;
    if (V.list) vedit_group_end(V.list);
    V.over_drag = -2;   /* until the button is up */
}

static void deck_off(int d) {
    if (V.deck[d].source >= 0 || V.deck[d].asset >= 0) vprev_open(d, NULL, 0);
    V.deck[d].source = V.deck[d].clip = V.deck[d].asset = -1;
    V.deck[d].play = false;
}

/* Lets go of the edit: the probe, the scans, the preview file and the frames of the timeline. The exports do not
 * stop: each one has its own plan (ui_vedit_export.c). */
void ve_edit_free(void) {
    probe_free(V.probe);
    V.probe = NULL;
    queue_clear();
    ve_drag_cancel();
    ve_panel_done();
    vp_forget();
    vm_loudness_clear();
    V.nloud = 0;
    for (int i = 0; i < VEDIT_MAX_SOURCES; i++) {
        vedit_probe_keys_stop(V.scans[i]);   /* before the list frees the keys */
        V.scans[i] = NULL;
    }
    ve_stop_playing();
    for (int d = 0; d < VPREV_DECKS; d++) deck_off(d);
    if (V.list) {
        for (int i = 0; i < V.list->nsources; i++) vm_release(V.list->sources[i].path);
        for (int i = 0; i < V.list->nassets; i++) vm_release(V.list->assets[i].path);
    }
    vedit_list_free(V.list);
    V.list = NULL;
    V.open = false;
    V.shown = false;
    V.filters = false;
    V.saved = false;
    V.over_drag = -1;
    memset(V.hold, 0, sizeof V.hold);
    memset(V.rescan, 0, sizeof V.rescan);
    if (V.sheet == SHEET_EXPORT) V.sheet = SHEET_NONE;
}

/* A file that can be opened. */
bool ve_video_ok(const wchar_t *path) {
    char name[256];
    u8_from_w(name, sizeof name, path_leaf(path), -1);
    if (wcslen(path) >= VEDIT_PATH) { app_toast("Couldn't read this video."); return false; }
    uint32_t a = attrs_api(path);
    if (a == PLAT_ATTR_INVALID) { app_toast("Can't find \"%s\".", name); return false; }
    if (a & PLAT_ATTR_DIRECTORY) { app_toast("Name a video to add it."); return false; }
    return true;
}

/* What a file is for the editor, by its extension. */
static int kind_of(const wchar_t *path) {
    static const wchar_t *const sound[] = { L".mp3", L".m4a", L".aac", L".wav", L".flac", L".ogg", L".opus", L".wma", L".aiff" };
    static const wchar_t *const picture[] = { L".png", L".jpg", L".jpeg", L".webp", L".bmp", L".tif", L".tiff" };
    const wchar_t *dot = wcsrchr(path_leaf(path), L'.');
    if (!dot) return GET_VIDEO;
    if (vedit_is_project(path)) return GET_PROJECT;
    for (size_t i = 0; i < sizeof sound / sizeof *sound; i++) if (!_wcsicmp(dot, sound[i])) return GET_SOUND;
    for (size_t i = 0; i < sizeof picture / sizeof *picture; i++) if (!_wcsicmp(dot, picture[i])) return GET_PICTURE;
    return GET_VIDEO;
}

bool ve_edit_start(const wchar_t *path) {
    if (!ve_video_ok(path)) return false;
    wchar_t ffmpeg[VEDIT_PATH], ffprobe[VEDIT_PATH];
    if (!vedit_tools(ffmpeg, ffprobe, VEDIT_PATH)) {
        char wait[300];
        app_toast("%s", media_tools_waiting(false, wait, sizeof wait) ? wait : T_NO_FFMPEG);
        return false;
    }
    int kind = kind_of(path);
    if (kind != GET_PROJECT) kind = GET_VIDEO;
    ve_edit_free();
    V.list = vedit_list_new();
    if (!V.list) { app_toast("There isn't enough memory."); return false; }
    wcscpy(V.ffmpeg, ffmpeg);
    wcscpy(V.ffprobe, ffprobe);
    V.open = true;
    V.playhead = 0;
    V.pick = PICK_CLIP;
    V.sel = V.over = -1;
    V.fit = true;
    V.scroll = 0;
    V.project[0] = 0;
    V.clean = V.list->changes;
    memset(V.names, 0, sizeof V.names);
    if (!probe_start(kind, path)) { ve_edit_free(); app_toast("Couldn't read this video."); return false; }
    V.filters = bare_window_size().x >= PANEL_MIN_WINDOW;
    ui_vedit_show(true);
    return true;
}

/* The probe runs one file at a time; the others wait. */
bool ve_get(int kind, const wchar_t *path) {
    if (!ve_video_ok(path)) return false;
    if (kind == GET_VIDEO) {
        int n = V.list->nsources + (V.probe && V.probe->kind == GET_VIDEO);
        for (int i = 0; i < V.nqueue; i++) n += V.queue[i].kind == GET_VIDEO;
        if (n >= VEDIT_MAX_SOURCES) { app_toast("%s", T_FULL_VIDEOS); return false; }
    }
    if (!V.probe) return probe_start(kind, path);
    if (V.nqueue >= (int)(sizeof V.queue / sizeof V.queue[0])) { app_toast("%s", T_FULL_VIDEOS); return false; }
    wchar_t *copy = w_dup(path);
    if (!copy) return false;
    V.queue[V.nqueue].path = copy;
    V.queue[V.nqueue++].kind = kind;
    return true;
}

static void source_ready(int i) {
    u8_from_w(V.names[i], sizeof V.names[i], path_leaf(V.list->sources[i].path), -1);
    if (vx_holding(V.list->sources[i].path)) {   /* Replace holds the file: the scan starts after it */
        V.hold[i] = HOLD_REPLACE;
        V.rescan[i] = true;
    } else {
        V.scans[i] = vedit_probe_keys_start(V.ffprobe, &V.list->sources[i], NULL, NULL);
    }
}

static void got_video(VeProbe *p) {
    bool first = V.list->nsources == 0;
    int before = V.list->nsources;
    vp_trust(p->path);
    int i = vedit_add_source(V.list, &p->src);
    if (i < 0) {
        app_toast("%s", V.list->why == VEDIT_WHY_FULL ? T_FULL_VIDEOS : "Couldn't read this video.");
        return;
    }
    if (i < before) {   /* the same file again: the list added a clip of the source that it has. The scan runs already */
        if (p->src.keys) vedit_keys_free(p->src.keys);
        free(p->src.chapters);
        p->src.chapters = NULL;
    } else {
        p->src.chapters = NULL;   /* the list owns them now */
        source_ready(i);
    }
    ve_pick_clip(V.list->nclips - 1);
    if (first) {
        V.clean = V.list->changes;   /* the open itself is not a change */
        V.playhead = 0;
        V.fit = true;
    }
    ve_after_change();
}

static void got_asset(VeProbe *p) {
    VeditList *l = V.list;
    vp_trust(p->path);
    int a = vedit_add_asset(l, &p->asset);
    if (a < 0) { app_toast("The project has too many files."); return; }
    int64_t len = vedit_length(l);
    if (len <= 0 && p->kind != GET_SOUND) { app_toast("%s", T_NO_CLIPS); return; }
    if (p->kind == GET_SOUND) {
        VeditMusic m = l->music;
        if (!m.on) {
            memset(&m, 0, sizeof m);
            m.gain_db = -6;
            m.fade_out_s = len > 6000000 ? 2 : 0;
            m.duck = ve_can(VEDIT_NO_DUCK);
        }
        m.on = 1;
        m.asset = a;
        m.in_us = 0;
        vedit_set_music(l, &m);
        V.pick = PICK_MUSIC;
    } else {
        VeditOver o = { 0 };
        o.kind = VEDIT_OVER_PICTURE;
        o.asset = a;
        o.start_us = V.playhead < len ? V.playhead : len > TITLE_US ? len - TITLE_US : 0;   /* at the end of the video: its last seconds */
        o.end_us = o.start_us + PICTURE_US < len ? o.start_us + PICTURE_US : len;
        o.size = 0.2;
        o.x = 0.87;
        o.y = 0.13;
        o.opacity = 1;
        int i = vedit_add_over(l, &o);
        if (i < 0) { app_toast("The video has 32 titles and pictures at most."); return; }
        V.pick = PICK_OVER;
        V.over = i;
    }
    V.filters = true;   /* the panel has the values of the new item */
    ve_after_change();
}

void ve_adopt(VeProbe *p) {
    vedit_list_free(V.list);
    V.list = p->list;
    p->list = NULL;
    VeditList *l = V.list;
    for (int i = 0; i < l->nsources; i++) source_ready(i);
    V.playhead = p->extra.playhead_us;
    V.fit = true;
    V.pick = PICK_CLIP;
    V.sel = -1;
    V.clean = l->changes;
    vp_adopted(p);
    for (int i = 0; i < l->nsources; i++) vp_trust(l->sources[i].path);
    for (int i = 0; i < l->nassets; i++) vp_trust(l->assets[i].path);
    if (p->extra.lost > 0) {
        V.clean = l->changes - 1;   /* the edit is not what the file has */
        app_toast("A video is shorter than before, so %d clip%s changed. Save as a new project to keep the old one.", p->extra.lost, p->extra.lost == 1 ? "" : "s");
    }
    ve_after_change();
}

/* Once a frame: a probe that ended adds its source, and the next file in the queue starts. */
static void probe_frame(void) {
    if (!V.probe || !plat_atomic_get(&V.probe->done)) return;
    VeProbe *p = V.probe;
    V.probe = NULL;
    plat_thread_join(p->thread, PLAT_FOREVER);
    plat_thread_free(p->thread);
    p->thread = NULL;
    if (p->caps_ok) { V.caps = p->caps; V.caps_ok = true; }
    if (!p->ok) app_toast("%s", p->err[0] ? p->err : "Couldn't read this video.");
    else if (V.list && p->kind == GET_PROJECT) ve_adopt(p);
    else if (V.list && p->kind == GET_VIDEO) got_video(p);
    else if (V.list) got_asset(p);
    probe_free(p);
    while (V.nqueue && !V.probe) {
        wchar_t *next = V.queue[0].path;
        int kind = V.queue[0].kind;
        memmove(&V.queue[0], &V.queue[1], (size_t)(V.nqueue - 1) * sizeof V.queue[0]);
        V.nqueue--;
        probe_start(kind, next);
        free(next);
    }
    if (!V.probe && V.list && V.list->nsources == 0) ve_edit_free();   /* the first video did not open: no edit */
}

/* 0 to 100: how much of the keyframes the scans have read; -1 when no scan runs. */
int ve_scan_percent(void) {
    if (!V.list) return -1;
    int64_t done = 0, all = 0;
    bool running = false;
    for (int i = 0; i < V.list->nsources; i++) {
        const VeditSource *s = &V.list->sources[i];
        all += s->duration_us;
        if (vedit_keys_is_done(s->keys) || vedit_probe_keys_state(V.scans[i]) != VEDIT_SCAN_RUNNING) {
            done += s->duration_us;
            continue;
        }
        running = true;
        int64_t c = vedit_keys_covered(s->keys) - s->start_us;
        if (c > 0) done += c < s->duration_us ? c : s->duration_us;
    }
    if (!running || all <= 0) return -1;
    int pc = (int)(done * 100 / all);
    return pc > 99 ? 99 : pc;
}
/* ---- hooks for the export queue (ui_vedit_export.c) --------------------------------------------------------------- */

static bool same_path(const wchar_t *a, const wchar_t *b) { return a && b && !plat_path_cmp(a, b); }

void vedit_let_go(const wchar_t *path) {
    if (!V.list) return;
    bool any = false;
    for (int i = 0; i < V.list->nsources; i++) {
        if (!same_path(V.list->sources[i].path, path)) continue;
        any = true;
        V.hold[i] = HOLD_REPLACE;
        if (V.scans[i]) {   /* ffprobe has the file open */
            V.rescan[i] = !vedit_keys_is_done(V.list->sources[i].keys);
            vedit_probe_keys_stop(V.scans[i]);
            V.scans[i] = NULL;
        }
    }
    if (!any) return;
    ve_stop_playing();
    vm_loudness_clear();   /* the measurement that runs can read the file */
    V.nloud = 0;
    for (int d = 0; d < VPREV_DECKS; d++) deck_off(d);   /* the preview mpv lets go of the file (it can also be the music) */
    vm_release(path);      /* the frames of the timeline and the waveform */
}

void vedit_source_back(const wchar_t *path, bool gone) {
    if (!V.list) return;
    for (int i = 0; i < V.list->nsources; i++) {
        if (!same_path(V.list->sources[i].path, path) || V.hold[i] != HOLD_REPLACE) continue;
        if (gone) { V.hold[i] = HOLD_GONE; continue; }   /* the "Source changed" text shows for it */
        V.hold[i] = HOLD_NONE;   /* the replace fell back: the preview opens the file again in the next frame */
        if (!V.rescan[i]) continue;
        V.rescan[i] = false;
        VeditKeys *k = vedit_keys_new();   /* a new scan needs empty keys */
        if (!k) continue;
        vedit_keys_free(V.list->sources[i].keys);
        V.list->sources[i].keys = k;
        V.scans[i] = vedit_probe_keys_start(V.ffprobe, &V.list->sources[i], NULL, NULL);
    }
}

/* Once a second while the workspace shows a source that Replace removed: when the original is back with its size
 * and write time (the Undo of Replace), the editor uses it again. */
static void gone_frame(void) {
    if (!V.list || !ui_vedit_shown()) return;
    bool any = false;
    for (int i = 0; i < V.list->nsources; i++) any = any || V.hold[i] == HOLD_GONE;
    if (!any) return;
    static double last;
    double now = bare_time();
    if (now - last < 1.0) { bare_wake_in(1.0f); return; }
    last = now;
    for (int i = 0; i < V.list->nsources; i++) {
        const VeditSource *s = &V.list->sources[i];
        if (V.hold[i] != HOLD_GONE) continue;
        wchar_t api[VEDIT_PATH + 8];
        path_for_api(api, (int)(sizeof api / sizeof api[0]), s->path);
        PlatStat st;
        if (!plat_stat(api, &st) || (st.attrs & PLAT_ATTR_DIRECTORY) || st.size != s->size || st.written != s->mtime)
            continue;
        V.hold[i] = HOLD_REPLACE;
        vedit_source_back(s->path, false);
    }
    bare_wake_in(1.0f);
}

void vedit_saved(const wchar_t *path) {
    wcsncpy(V.saved_path, path, VEDIT_PATH - 1);
    V.saved_path[VEDIT_PATH - 1] = 0;
    u8_from_w(V.saved_name, sizeof V.saved_name, path_leaf(path), -1);
    V.saved = V.open;   /* the notice shows in the workspace of an open edit */
}
/* ---- the preview and the play ------------------------------------------------------------------------------------- */

bool ve_at_playhead(int *clip, int64_t *src) {
    if (!V.list || V.list->nclips == 0) return false;
    return vedit_at(V.list, V.playhead, clip, src);
}

VeditFilters ve_shown_filters(void) {
    const VeditClip *c = ve_clip(V.sel);
    int i;
    int64_t src;
    if (!c && ve_at_playhead(&i, &src)) c = ve_clip(i);
    VeditFilters f;
    if (c) return c->fx;
    vedit_filters_reset(&f);
    return f;
}

static void deck_look(int d, const VeditClip *c) {
    char f[512] = "";
    VeditFilters fx = c->fx;
    if (!V.playing || fx.reverse) fx.steady = 0;   /* it compares each frame with the one before: only a play has them in order */
    int n = vedit_square_filter(&V.list->sources[c->source], f, (int)sizeof f);
    if (vedit_video_filters(&fx, f + n + (n > 0), (int)sizeof f - n - 1) && n) f[n] = ',';
    vprev_filters(d, f, V.pv_width);
    vprev_speed(d, vedit_clip_speed(c));
}

/* The deck shows one frame of a clip. */
static void deck_still(int d, int clip, int64_t us, bool exact) {
    const VeditClip *c = &V.list->clips[clip];
    if (ve_src_off(c->source)) { deck_off(d); return; }   /* Replace holds the file, or removed it */
    deck_look(d, c);
    if (V.deck[d].play) { vprev_play(d, false); V.deck[d].play = false; }
    if (V.deck[d].source != c->source) {
        vprev_open(d, V.list->sources[c->source].path, us);
        V.deck[d].source = c->source;
        V.deck[d].exact = true;
    } else if (us != V.deck[d].us || (exact && !V.deck[d].exact)) {
        vprev_seek(d, us, exact);
        V.deck[d].exact = exact;
    }
    V.deck[d].us = us;
    V.deck[d].clip = clip;
}

/* The deck plays a clip, from us when it did not play it yet. */
static void deck_play(int d, int clip, int64_t us, double volume) {
    vprev_volume(d, volume);
    if (V.deck[d].clip == clip && V.deck[d].play) { deck_look(d, &V.list->clips[clip]); return; }
    int64_t off = V.deck[d].us - us;
    bool there = V.deck[d].clip == clip && V.deck[d].exact && off > -150000 && off < 150000;   /* it waits at its start */
    deck_still(d, clip, there ? V.deck[d].us : us, true);
    if (V.deck[d].source < 0) return;
    vprev_play(d, true);
    V.deck[d].play = true;
}

/* How loud the music is while the video has sound, about as the export makes it (sidechaincompress in graph.c). */
static double duck_factor(const VeditMix *m, double dt) {
    static double now = 1;
    double level = 0;
    for (int j = 0; j < m->n; j++) {
        const VeditClip *c = &V.list->clips[m->clip[j]];
        const VeditSource *s = &V.list->sources[c->source];
        int n = 0;
        const uint8_t *pk = s->has_audio && !ve_src_off(c->source) ? vm_peaks(s->path, s->duration_us, &n) : NULL;
        if (!pk || m->volume[j] <= 0) continue;
        int at = (int)((m->src[j] - s->start_us) * VEDIT_PEAKS_PER_S / 1000000), top = 0;
        for (int i = at - 5; i <= at; i++) if (i >= 0 && i < n && pk[i] > top) top = pk[i];
        double v = top / 255.0 * 0.7 * m->volume[j];
        if (v > level) level = v;
    }
    double goal = level > 0.02 ? pow(level / 0.02, -0.9) : 1;
    double rate = goal < now ? dt / 0.08 : dt / 0.9;
    now += (goal - now) * (rate > 1 ? 1 : rate);
    return now;
}

static void music_play(int64_t t, const VeditMix *m, double dt) {
    double volume;
    int64_t at, pos;
    if (!vedit_music_at(V.list, t, &volume, &at)) {
        if (V.deck[VPREV_MUSIC].play) vprev_play(VPREV_MUSIC, false);
        V.deck[VPREV_MUSIC].play = false;
        return;
    }
    if (V.list->music.duck) volume *= duck_factor(m, dt);
    vprev_volume(VPREV_MUSIC, volume);
    int a = V.list->music.asset;
    static double fixed;
    if (V.deck[VPREV_MUSIC].asset != a) {
        vprev_open(VPREV_MUSIC, V.list->assets[a].path, at);
        V.deck[VPREV_MUSIC].asset = a;
        V.deck[VPREV_MUSIC].play = false;
    } else if (!V.deck[VPREV_MUSIC].play) {
        vprev_seek(VPREV_MUSIC, at, true);
    } else if (vprev_position(VPREV_MUSIC, &pos, NULL) && llabs(pos - at) > 200000 && bare_time() - fixed > 0.7) {
        vprev_seek(VPREV_MUSIC, at, true);   /* it starts again, or the video waited for a file */
        fixed = bare_time();
    }
    if (!V.deck[VPREV_MUSIC].play) vprev_play(VPREV_MUSIC, true);
    V.deck[VPREV_MUSIC].play = true;
}

/* The decks follow the playhead while it plays. */
static void play_decks(int64_t t, double dt) {
    VeditList *l = V.list;
    VeditMix m;
    vedit_mix_at(l, t, &m);
    if (m.n == 0) return;
    bool used[2] = { false, false };
    for (int j = 0; j < m.n; j++) {
        int c = m.clip[j], d = c & 1;
        used[d] = true;
        if (l->clips[c].fx.reverse) {   /* the next frame when the last one is there */
            int64_t pos;
            if (V.deck[d].clip != c || V.deck[d].source < 0 || vprev_position(d, &pos, NULL)) deck_still(d, c, m.src[j], true);
        } else deck_play(d, c, m.src[j], m.volume[j]);
    }
    V.play_clip = m.clip[m.n - 1];
    int next = V.play_clip + 1;
    for (int d = 0; d < 2; d++) {
        if (used[d]) continue;
        if (next < l->nclips && (next & 1) == d && vedit_clip_start(l, next) - t < 1500000) {
            deck_still(d, next, vedit_clip_source_time(&l->clips[next], 0), true);
        } else if (V.deck[d].play) {
            vprev_play(d, false);
            V.deck[d].play = false;
            V.deck[d].us = -1;
        }
    }
    music_play(t, &m, dt);
}

/* The preview shows the frame at the playhead (while it does not play). */
static void preview_sync(bool exact) {
    if (!vprev_ready() || V.playing) return;
    VeditMix m;
    vedit_mix_at(V.list, V.playhead, &m);
    for (int j = 0; j < m.n; j++) deck_still(m.clip[j] & 1, m.clip[j], m.src[j], exact);
    if (m.n == 0) for (int d = 0; d < 2; d++) deck_off(d);
}

static void play_start(void) {
    int64_t len = length_us();
    if (len <= 0) return;
    if (V.playhead >= len - 1000) V.playhead = 0;
    int c;
    int64_t src;
    if (!ve_at_playhead(&c, &src) || ve_src_off(V.list->clips[c].source)) return;
    V.playing = true;
    V.play_clip = c;
    V.play_changes = V.list->changes;
    V.play_clock = bare_time();
    if (vprev_ready()) play_decks(V.playhead, 0);
}

/* Once a frame while it plays: the playhead follows the deck of the clip, and the play goes through the joints. */
static void play_frame(void) {
    if (!V.playing || !V.list) return;
    VeditList *l = V.list;
    if (l->changes != V.play_changes || V.play_clip >= l->nclips) { ve_stop_playing(); return; }
    const VeditClip *c = &l->clips[V.play_clip];
    int d = V.play_clip & 1;
    double now = bare_time(), dt = now - V.play_clock;
    if (dt > 0.25) dt = 0.25;
    V.play_clock = now;
    bare_wake_in(1.0f / 60.0f);
    int64_t start = vedit_clip_start(l, V.play_clip), len = vedit_length(l), t = V.playhead;
    if (ve_src_off(c->source)) { ve_stop_playing(); return; }
    if (!vprev_ready() || c->fx.reverse || vprev_failed(d)) {   /* no deck plays it: the clock moves the playhead */
        t += (int64_t)(dt * 1e6);
    } else {
        int64_t pos;
        bool eof = false;
        if (!vprev_position(d, &pos, &eof)) return;   /* a seek or a load runs */
        t = eof ? start + vedit_clip_len(c) : start + (int64_t)((double)(pos - c->in_us) / vedit_clip_speed(c));
        if (t < V.playhead) t = V.playhead;           /* the estimate between two frames was a little too far */
    }
    if (t >= len) {
        V.playhead = len;
        ve_stop_playing();
        return;
    }
    V.playhead = t;
    V.reveal = true;
    if (vprev_ready()) play_decks(t, dt);
}

/* ---- the same loudness for all clips ------------------------------------------------------------------------------- */

static void loud_frame(void) {
    if (!V.nloud || !V.list) return;
    double lufs[VEDIT_MAX_CLIPS];
    bool ok[VEDIT_MAX_CLIPS];
    for (int i = 0; i < V.nloud; i++) {
        int s = vm_loudness_state(V.loud[i].job, &lufs[i]);
        if (s == VM_RUNS) return;
        ok[i] = s == VM_DONE;
    }
    VeditList *l = V.list;
    int n = V.nloud, done = 0;
    V.nloud = 0;
    vm_loudness_clear();
    if (l->changes != V.loud_changes) { app_toast("The edit changed, so the loudness stays as it was. Try again."); return; }
    bool marks[VEDIT_MAX_CLIPS];
    for (int i = 0; i < l->nclips; i++) marks[i] = l->clips[i].marked != 0;
    vedit_group_begin(l);
    for (int i = 0; i < n; i++) {
        if (!ok[i] || !ve_clip(V.loud[i].clip)) continue;
        VeditFilters f = l->clips[V.loud[i].clip].fx;
        f.loud_db = vedit_loud_gain(lufs[i]);
        vedit_mark(l, V.loud[i].clip, V.loud[i].clip, true);
        vedit_apply_filters(l, &f, VEDIT_FX_LOUD, false);
        done++;
    }
    vedit_group_end(l);
    for (int i = 0; i < l->nclips; i++) l->clips[i].marked = marks[i];
    ve_after_change();
    if (done == n) app_toast(n == 1 ? "The clip has the usual loudness now." : "The clips have the same loudness now.");
    else app_toast("Couldn't measure the sound of %d of %d clips.", n - done, n);
}

static bool loudness(void) {
    VeditList *l = V.list;
    if (!can_or_say(VEDIT_NO_LOUD)) return false;
    if (V.nloud) return true;   /* it runs */
    bool all = vedit_marked(l) == 0, set = false;
    for (int i = 0; i < l->nclips; i++) set = set || ((all || l->clips[i].marked) && l->clips[i].fx.loud_db != 0);
    if (set) {
        VeditFilters f;
        vedit_filters_reset(&f);
        return ve_op_done(vedit_apply_filters(l, &f, VEDIT_FX_LOUD, all));
    }
    for (int i = 0; i < l->nclips; i++) {
        const VeditClip *c = &l->clips[i];
        if ((!all && !c->marked) || !l->sources[c->source].has_audio || ve_src_off(c->source)) continue;
        int job = vm_loudness_start(&l->sources[c->source], c->in_us, c->out_us);
        if (job < 0) break;
        V.loud[V.nloud].clip = i;
        V.loud[V.nloud++].job = job;
    }
    V.loud_changes = l->changes;
    if (!V.nloud) app_toast("The clip has no sound.");
    return V.nloud > 0;
}

/* ---- public: state ---------------------------------------------------------------------------------------------- */

bool ui_vedit_shown(void) { return V.shown && !ui_coder_shown(); }

void ui_vedit_show(bool on) {
    if (on) {
        ui_coder_show(false);
        if (!V.shown) {
            V.shown = true;
            V.focus_next = 3;
            app.menu = MENU_NONE;
            app_end_edit();
        }
    } else if (V.shown) {
        V.shown = false;
        ve_stop_playing();
        over_drag_end();
        BareId f = bare_focused();
        if (f == ve_timeline_id()) bare_focus(0);
    }
}

bool ui_vedit_tab_wanted(void) { return V.open || V.shown; }

bool ui_vedit_dirty(void) { return V.list && V.list->nsources > 0 && V.list->changes != V.clean; }

bool ui_vedit_open(const wchar_t *video) {
    if (!video || !video[0]) return false;
    if (ui_vedit_dirty()) {
        if (!ve_video_ok(video)) return false;
        wcsncpy(V.then_path, video, VEDIT_PATH - 1);
        V.then_path[VEDIT_PATH - 1] = 0;
        V.sheet = SHEET_CLOSE;
        V.then = THEN_OPEN;
        ui_vedit_show(true);
        return true;
    }
    return ve_edit_start(video);
}

/* The close of the window, after the exports: the edit, then the documents of the code editor. */
void ve_window_close_edit(void) {
    if (!ui_vedit_dirty()) { ui_coder_window_close(); return; }
    ui_vedit_show(true);
    V.sheet = SHEET_CLOSE;
    V.then = THEN_WINDOW;
}

void ui_vedit_window_close(void) {
    if (ui_disks_busy()) { ui_disks_window_close(); return; }   /* a disk job first: it comes back here after its end */
    if (vx_busy()) { V.sheet = SHEET_STOP; return; }   /* "Stop the export?" first */
    ve_window_close_edit();
}

bool ui_vedit_owns_keys(void) { return ui_vedit_shown(); }

bool ui_vedit_focused(void) { return ui_vedit_shown() && bare_focused() == ve_timeline_id(); }

void ui_vedit_focus(void) {
    if (ui_vedit_shown()) bare_focus(ve_timeline_id());
}

void ui_vedit_init(void) {
    vx_init();   /* the recovery of exports that were cut off, on a thread */
    vp_init();
}

void ui_vedit_quit(void) {
    vedit_hw_shutdown();   /* the test encodes of the graphics cards */
    vp_quit();             /* before the edit goes: a session that ends keeps the changes */
    ve_edit_free();
    vm_quit();
    vx_quit();        /* stops the export and joins it: the clean-up runs */
    vprev_quit();
    thumbs_close();   /* the tiles of ui_files.c can call it again */
}

void ui_vedit_frame(void) {
    bool down = bare_key_down(BARE_KEY_ESCAPE);
    V.esc_now = down && !V.esc_prev;
    V.esc_prev = down;
    if (V.shown && ui_coder_shown()) ui_vedit_show(false);   /* the Editor tab was shown after the workspace */
    static Tab *last_tab;   /* a new or other folder tab (Ctrl+T, a link that opens a tab) hides the workspace */
    Tab *now = active_tab();
    if (V.shown && last_tab && now != last_tab) ui_vedit_show(false);
    last_tab = now;
    probe_frame();
    /* The test encodes of the graphics cards run on a thread (one time for each ffmpeg); their result goes into the
     * caps when they end. */
    if (V.caps_ok && !V.caps.hw_tested && V.ffmpeg[0] && vedit_hw_start(V.ffmpeg, bare_wake)) {
        VeditCaps c;
        if (vedit_caps(V.ffmpeg, &c) && c.hw_tested) V.caps = c;
    }
    vx_frame();       /* the export queue: the progress, the Replace hand-over, the results */
    gone_frame();
    loud_frame();
    vp_frame();
    if (V.sheet == SHEET_STOP && !vx_busy()) {   /* the exports ended while the sheet showed: close as asked */
        V.sheet = SHEET_NONE;
        ve_window_close_edit();
    }
    play_frame();
    if ((ui_vedit_shown() || V.sheet) && ve_scan_percent() >= 0) {
        bare_wake_in(0.25f);   /* the scan state */
        if (plat_test_run()) plat_sleep(4);   /* the clock of a hidden test does not wait for a thread */
    }
    if (V.open) vm_frame_end();
}

/* ---- commands --------------------------------------------------------------------------------------------------- */

static bool need_edit(void) {
    if (ve_have_edit()) return true;
    app_toast("%s", V.open ? T_LOADING : T_NO_EDIT);
    return false;
}

static bool number_in(const char *s, double lo, double hi, double *out) {
    char *end;
    double v = strtod(s, &end);
    if (end == s || *end || !(v >= lo && v <= hi)) {
        char a[24], b[24];
        ve_fmt_num(a, sizeof a, lo);
        ve_fmt_num(b, sizeof b, hi);
        app_toast("Enter a value from %s to %s.", a, b);
        return false;
    }
    *out = v;
    return true;
}

/* The filters of the groups in mask go to the selected clips; without a selection, to all clips. */
bool ve_set_filters(const VeditFilters *f, unsigned mask) {
    int c;
    int64_t src;
    bool at = ve_at_playhead(&c, &src);
    if (!vedit_apply_filters(V.list, f, mask, vedit_marked(V.list) == 0) && V.list->why != VEDIT_WHY_NOTHING) return ve_op_done(false);
    if (at && (mask & VEDIT_FX_SPEED)) {   /* the playhead stays on its picture */
        const VeditClip *k = &V.list->clips[c];
        int64_t off = k->fx.reverse ? k->out_us - src : src - k->in_us;
        V.playhead = vedit_clip_start(V.list, c) + (int64_t)((double)off / vedit_clip_speed(k));
    }
    ve_after_change();
    return true;
}

/* The width and height of the picture before the user filters (ffmpeg turns it by the rotation of the file). */
void ve_picture_size(int *w, int *h) {
    const VeditClip *c = ve_clip(V.sel);
    int i;
    int64_t src;
    if (!c && ve_at_playhead(&i, &src)) c = ve_clip(i);
    VeditFilters none;
    vedit_filters_reset(&none);
    vedit_clip_size(&V.list->sources[c ? c->source : 0], &none, w, h);
}

void ve_zoom(double factor, double at_px) {
    double w = V.track.w > 0 ? V.track.w : 800;
    double len_s = (double)length_us() / 1e6;
    double t = (at_px + V.scroll - 8) / V.pps;
    double min = len_s > 0 ? (w - 16) / len_s : 1;
    if (min > 2000) min = 2000;
    V.pps *= factor;
    if (V.pps < min) V.pps = min;
    if (V.pps > 2000) V.pps = 2000;
    V.fit = V.pps <= min * 1.0001;
    V.scroll = t * V.pps + 8 - at_px;
}

void ve_move_playhead(int64_t t) {
    int64_t len = length_us();
    if (t < 0) t = 0;
    if (t > len) t = len;
    ve_stop_playing();
    V.playhead = t;
    V.reveal = true;
}

/* One frame of the source at the playhead, exactly: the playhead goes to the start of the frame. */
static void frame_step(int n) {
    int c;
    int64_t src;
    if (!ve_at_playhead(&c, &src)) return;
    const VeditClip *k = &V.list->clips[c];
    const VeditSource *s = &V.list->sources[k->source];
    double frame = s->fps_num > 0 && s->fps_den > 0 ? 1e6 * s->fps_den / s->fps_num : 1e6 / 30;
    double speed = vedit_clip_speed(k);
    int dir = k->fx.reverse ? -n : n;
    double at = floor((double)(src - s->start_us) / frame + 0.5) + dir;
    int64_t to = s->start_us + (int64_t)llround(at * frame);
    int64_t start = vedit_clip_start(V.list, c), off = k->fx.reverse ? k->out_us - to : to - k->in_us;
    int64_t t = start + (int64_t)llround((double)off / speed);
    if (n < 0 && t < start && V.playhead > start) t = start;                          /* the first frame of the clip */
    if (n > 0 && t >= start + vedit_clip_len(k)) t = start + vedit_clip_len(k);       /* the first frame of the next one */
    if (t == V.playhead) t += n;
    ve_move_playhead(t);
}

/* A crop in the middle of the picture with this shape. */
static bool crop_shape(const char *word, VeditFilters *f) {
    int a = 0, b = 0, w, h;
    if (sscanf(word, "%d:%d", &a, &b) != 2 || a < 1 || b < 1) return false;
    ve_picture_size(&w, &h);
    int cw = w, ch = (int)((int64_t)w * b / a);
    if (ch > h) { ch = h; cw = (int)((int64_t)h * a / b); }
    f->crop_w = cw / 2 * 2;
    f->crop_h = ch / 2 * 2;
    f->crop_x = (w - f->crop_w) / 4 * 2;
    f->crop_y = (h - f->crop_h) / 4 * 2;
    if (f->crop_w >= w - 1 && f->crop_h >= h - 1) f->crop_w = f->crop_h = f->crop_x = f->crop_y = 0;
    return true;
}

/* Removes a character at the end that has not all of its bytes (a buffer was too small for the text). */
static void u8_trim_cut(char *s) {
    size_t n = strlen(s), k = n;
    while (k > 0 && ((unsigned char)s[k - 1] & 0xC0) == 0x80) k--;
    if (k == 0) return;
    unsigned char c = (unsigned char)s[k - 1];
    size_t want = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    if (n - (k - 1) < want) s[k - 1] = 0;
}

static bool new_title(const char *text) {
    if (!can_or_say(VEDIT_NO_TITLE)) return false;
    VeditList *l = V.list;
    int64_t len = vedit_length(l);
    if (len <= 0) { app_toast("%s", T_NO_CLIPS); return false; }
    VeditOver o = { 0 };
    o.kind = VEDIT_OVER_TITLE;
    o.asset = -1;
    o.start_us = V.playhead < len ? V.playhead : len > TITLE_US ? len - TITLE_US : 0;   /* at the end of the video: its last seconds */
    o.end_us = o.start_us + TITLE_US < len ? o.start_us + TITLE_US : len;
    o.x = 0.5;
    o.y = 0.85;
    o.size = 0.08;
    o.opacity = 1;
    o.color = 0xFFFFFF;
    o.fade = 1;
    o.font = VEDIT_FONT_BOLD;
    o.box = 1;
    snprintf(o.text, sizeof o.text, "%s", text && text[0] ? text : "Title");
    u8_trim_cut(o.text);
    int i = vedit_add_over(l, &o);
    if (i < 0) { app_toast("The video has 32 titles and pictures at most."); return false; }
    V.pick = PICK_OVER;
    V.over = i;
    V.filters = true;
    if (o.fade && V.playhead == o.start_us) V.playhead += 400000 < o.end_us - o.start_us ? 400000 : 0;   /* after the fade: it shows */
    ve_after_change();
    return true;
}

/* The picture at the playhead becomes a PNG file next to the first video. */
static bool save_frame(void) {
    VeditList *l = V.list;
    if (l->nclips == 0) { app_toast("%s", T_NO_CLIPS); return false; }
    VeditOptions o = { 0 };
    o.what = VEDIT_OUT_FRAME;
    int64_t len = vedit_length(l);
    o.at_us = V.playhead < len ? V.playhead : len - 1;
    VeditPlan *p = vedit_plan_new();
    if (!p) return false;
    char err[300];
    if (!vedit_plan_build(l, &o, V.caps_ok ? &V.caps : NULL, V.ffmpeg, p, err, (int)sizeof err)) {
        app_toast("%s", err);
        free(p);
        return false;
    }
    if (vx_enqueue(p, false, V.ffprobe)) return true;
    vedit_plan_free(p);
    free(p);
    return false;
}

static bool move_clips(int dir) {
    VeditList *l = V.list;
    int first = -1, last = -1;
    for (int i = 0; i < l->nclips; i++)
        if (l->clips[i].marked) { if (first < 0) first = i; last = i; }
    if (first < 0) { app_toast("%s", T_NO_SEL); return false; }
    int to = dir < 0 ? first - 1 : last + 2;
    if (to < 0 || to > l->nclips) return false;
    bool ok = vedit_move_marked(l, to);
    V.sel = -1;
    ve_op_done(ok);
    if (ok) { V.playhead = vedit_clip_start(l, V.sel); V.reveal = true; }
    return ok;
}

static bool delete_picked(void) {
    VeditList *l = V.list;
    if (V.pick == PICK_OVER && ve_over()) {
        bool ok = vedit_delete_over(l, V.over);
        V.pick = PICK_CLIP;
        return ve_op_done(ok);
    }
    if (V.pick == PICK_MUSIC && l->music.on) {
        VeditMusic m = l->music;
        m.on = 0;
        V.pick = PICK_CLIP;
        return ve_op_done(vedit_set_music(l, &m));
    }
    return ve_op_done(vedit_delete_marked(l));
}

/* A switch of the selected clips: on when the shown clip has it off. */
static bool toggle(int *field, VeditFilters *f, unsigned mask, const char *word) {
    *field = word && !_stricmp(word, "on") ? 1 : word && !_stricmp(word, "off") ? 0 : !*field;
    return ve_set_filters(f, mask);
}

bool ui_vedit_run(int id, Tab *t, const char *const *argv, int argc, const wchar_t *const *paths, int n) {
    const char *word = argc > 0 && argv ? argv[0] : NULL;
    switch (id) {
    case UC_EDIT: {
        if (paths && n > 0) {
            if (t && t->arc && attrs_api(paths[0]) == PLAT_ATTR_INVALID) { app_toast("%s", T_ARCHIVE); return false; }
            return ui_vedit_open(paths[0]);
        }
        if (V.open) { ui_vedit_show(true); return true; }
        if (t && t->arc && t->sel.count) { app_toast("%s", T_ARCHIVE); return false; }
        const FsEntry *e = t ? ui_ops_play_target(t) : NULL;
        if (e) {
            wchar_t p[ADDR_MAX];
            tab_entry_path(t, e, p, ADDR_MAX);
            return ui_vedit_open(p);
        }
        ui_vedit_show(true);   /* the empty workspace says how to open a video */
        return true;
    }
    case UC_EDIT_ADD: {
        if (!V.open) { app_toast("%s", T_NO_EDIT); return false; }
        if (!paths || n <= 0) { app_toast("Name a video to add it."); return false; }
        if (t && t->arc && attrs_api(paths[0]) == PLAT_ATTR_INVALID) { app_toast("%s", T_ARCHIVE); return false; }
        bool ok = true;
        for (int i = 0; i < n; i++) {
            int kind = kind_of(paths[i]);
            if (kind == GET_PROJECT) { app_toast("Use :edit to open a project."); ok = false; continue; }
            if (kind != GET_VIDEO && !ve_have_edit()) kind = GET_VIDEO;
            ok = ve_get(kind, paths[i]) && ok;
        }
        ui_vedit_show(true);
        return ok;
    }
    case UC_EDIT_RESTORE:
        if (ui_vedit_dirty()) {
            if (!vp_look()) { app_toast("There is no edit to restore."); return false; }   /* never a restore over this edit */
            V.sheet = SHEET_CLOSE;
            V.then = THEN_RESTORE;
            ui_vedit_show(true);
            return true;
        }
        return vp_restore();
    case UC_EDIT_STOP:   /* an export runs also without an open edit */
        return vx_stop(word && !_stricmp(word, "all"));
    default: break;
    }

    if (id == UC_EDIT_CLOSE && V.shown && !V.open) { ui_vedit_show(false); return true; }   /* the empty workspace */
    if (id == UC_EDIT_CLOSE && V.open && !ve_have_edit()) { ve_edit_free(); return true; }  /* it still loads */
    if (!need_edit()) return false;
    ve_drag_cancel();
    ve_panel_done();
    over_drag_end();
    VeditList *l = V.list;
    VeditFilters f = ve_shown_filters();
    double v;
    switch (id) {
    case UC_EDIT_SPLIT: {
        bool ok = vedit_split(l, V.playhead);
        int c;
        int64_t src;
        if (ok && ve_at_playhead(&c, &src)) ve_pick_clip(c);
        return ve_op_done(ok);
    }
    case UC_EDIT_START: case UC_EDIT_END: {
        int c;
        int64_t src;
        if (!ve_at_playhead(&c, &src)) { app_toast("%s", T_NO_CLIPS); return false; }
        bool ok = id == UC_EDIT_START ? vedit_set_start(l, c, V.playhead) : vedit_set_end(l, c, V.playhead);
        if (ok) {
            ve_pick_clip(c);
            V.playhead = id == UC_EDIT_START ? vedit_clip_start(l, c) : vedit_clip_start(l, c) + vedit_clip_len(&l->clips[c]);
        }
        return ve_op_done(ok);
    }
    case UC_EDIT_CUT: return ve_op_done(vedit_cut_marked(l));
    case UC_EDIT_COPY: return ve_op_done(vedit_copy_marked(l));
    case UC_EDIT_DELETE: return delete_picked();
    case UC_EDIT_PASTE:
        V.pick = PICK_CLIP;
        V.sel = -1;
        return ve_op_done(vedit_paste(l, V.playhead));
    case UC_EDIT_SELECT:
        V.pick = PICK_CLIP;
        if (word && !_stricmp(word, "none")) vedit_mark(l, -1, -1, true);
        else vedit_mark(l, 0, l->nclips - 1, true);
        ve_after_change();
        return true;
    case UC_EDIT_MOVE: return move_clips(word && !_stricmp(word, "left") ? -1 : 1);
    case UC_EDIT_UNDO: case UC_EDIT_REDO: {
        bool ok = id == UC_EDIT_UNDO ? vedit_undo(l) : vedit_redo(l);
        ve_after_change();
        return ok;
    }
    case UC_EDIT_PLAY:
        if (V.playing) ve_stop_playing();
        else play_start();
        ui_vedit_show(true);
        return true;
    case UC_EDIT_STEP: {
        double steps = 1;
        if (word && !number_in(word, -100000, 100000, &steps)) return false;
        frame_step((int)steps);
        return true;
    }
    case UC_EDIT_KEYFRAMES:
        l->on_keys = !l->on_keys;
        return true;
    case UC_EDIT_ZOOM: {
        const char *how = word ? word : "fit";
        double at = V.track.w > 0 ? (double)V.playhead / 1e6 * V.pps + 8 - V.scroll : 0;
        if (at < 0 || at > V.track.w) at = V.track.w / 2;
        if (!_stricmp(how, "in")) ve_zoom(1.5, at);
        else if (!_stricmp(how, "out")) ve_zoom(1 / 1.5, at);
        else { V.fit = true; V.scroll = 0; }
        V.reveal = true;
        return true;
    }
    case UC_EDIT_FILTERS:
        V.filters = !V.filters;
        ui_vedit_show(true);
        return true;
    case UC_EDIT_CROP: {
        if (argc == 0) { f.crop_w = f.crop_h = f.crop_x = f.crop_y = 0; return ve_set_filters(&f, VEDIT_FX_CROP); }
        if (argc == 1 && crop_shape(word, &f)) return ve_set_filters(&f, VEDIT_FX_CROP);
        if (argc < 4) { app_toast("Enter the width, height, left and top."); return false; }
        int pw, ph;
        ve_picture_size(&pw, &ph);
        double cw, ch, cx, cy;
        if (!number_in(argv[0], 0, pw, &cw) || !number_in(argv[1], 0, ph, &ch) || !number_in(argv[2], 0, pw, &cx) ||
            !number_in(argv[3], 0, ph, &cy))
            return false;
        if (cw == 0 && ch == 0) { f.crop_w = f.crop_h = f.crop_x = f.crop_y = 0; return ve_set_filters(&f, VEDIT_FX_CROP); }
        if (cw < 2 || ch < 2 || cx + cw > pw || cy + ch > ph) { app_toast("The crop must be inside the picture."); return false; }
        f.crop_w = (int)cw, f.crop_h = (int)ch, f.crop_x = (int)cx, f.crop_y = (int)cy;
        return ve_set_filters(&f, VEDIT_FX_CROP);
    }
    case UC_EDIT_ROTATE:
        if (argc == 0) f.rotate = (f.rotate + 90) % 360;
        else f.rotate = atoi(word);
        return ve_set_filters(&f, VEDIT_FX_ROTATE);
    case UC_EDIT_FLIP:
        if (word && !_stricmp(word, "vertical")) f.flip_v = !f.flip_v;
        else f.flip_h = !f.flip_h;
        return ve_set_filters(&f, VEDIT_FX_FLIP);
    case UC_EDIT_SPEED:
        if (argc == 0) { V.filters = true; return true; }
        if (!number_in(word, 0.25, 4, &v)) return false;
        f.speed = v;
        return ve_set_filters(&f, VEDIT_FX_SPEED);
    case UC_EDIT_COLOR: {
        if (argc == 0) { V.filters = true; return true; }
        if (argc < 3) { app_toast("Enter the brightness, contrast and saturation."); return false; }
        double b, c, s;
        if (!number_in(argv[0], -1, 1, &b) || !number_in(argv[1], 0.5, 2, &c) || !number_in(argv[2], 0, 3, &s)) return false;
        f.brightness = b, f.contrast = c, f.saturation = s;
        return ve_set_filters(&f, VEDIT_FX_COLOR);
    }
    case UC_EDIT_GAIN:
        if (argc == 0) { V.filters = true; return true; }
        if (!number_in(word, -30, 30, &v)) return false;
        f.gain_db = v;
        return ve_set_filters(&f, VEDIT_FX_GAIN);
    case UC_EDIT_FADE: {
        if (argc == 0) { V.filters = true; return true; }
        double in, out = f.fade_out_s;
        if (!number_in(argv[0], 0, 10, &in) || (argc > 1 && !number_in(argv[1], 0, 10, &out))) return false;
        f.fade_in_s = in, f.fade_out_s = out;
        return ve_set_filters(&f, VEDIT_FX_FADE);
    }
    case UC_EDIT_MUTE: return toggle(&f.mute, &f, VEDIT_FX_MUTE, word);
    case UC_EDIT_REVERSE: return can_or_say(VEDIT_NO_REVERSE) && toggle(&f.reverse, &f, VEDIT_FX_REVERSE, word);
    case UC_EDIT_STEADY: return can_or_say(VEDIT_NO_STEADY) && toggle(&f.steady, &f, VEDIT_FX_STEADY, word);
    case UC_EDIT_LOUD: return loudness();
    case UC_EDIT_RESET:
        vedit_filters_reset(&f);
        return ve_set_filters(&f, VEDIT_FX_ALL);
    case UC_EDIT_TRANS: {
        if (!can_or_say(VEDIT_NO_TRANS)) return false;
        VeditTrans kind = word && !_stricmp(word, "none") ? VEDIT_TRANS_NONE : word && !_stricmp(word, "black") ? VEDIT_TRANS_BLACK
                                                                                                             : VEDIT_TRANS_FADE;
        double secs = 1;
        if (argc > 1 && !number_in(argv[1], 0.1, 5, &secs)) return false;
        /* into the selected clips; a single first clip means the change to the next one */
        int marked = vedit_marked(l), done = 0;
        int64_t src;
        int at = -1;
        if (!marked) ve_at_playhead(&at, &src);
        vedit_group_begin(l);
        for (int i = 0; i < l->nclips; i++) {
            if (marked ? !l->clips[i].marked : i != at) continue;
            int into = i > 0 ? i : marked <= 1 ? 1 : 0;
            if (into > 0 && into < l->nclips) {
                if (argc < 2) secs = l->clips[into].trans != VEDIT_TRANS_NONE ? (double)l->clips[into].trans_us / 1e6 : 1;
                done += vedit_set_transition(l, into, kind, kind == VEDIT_TRANS_NONE ? 0 : (int64_t)(secs * 1e6)) || l->why == VEDIT_WHY_NOTHING;
            }
        }
        vedit_group_end(l);
        if (!done) app_toast("A transition needs two clips.");
        ve_after_change();
        return done > 0;
    }
    case UC_EDIT_MUSIC:
        if (paths && n > 0) return ve_get(GET_SOUND, paths[0]);
        vp_ask_music();
        return true;
    case UC_EDIT_PICTURE:
        if (paths && n > 0) return ve_get(GET_PICTURE, paths[0]);
        vp_ask_picture();
        return true;
    case UC_EDIT_TITLE: {
        char text[256] = "";
        for (int i = 0; i < argc; i++) {
            size_t at = strlen(text);
            snprintf(text + at, sizeof text - at, "%s%s", i ? " " : "", argv[i]);
        }
        return new_title(text);
    }
    case UC_EDIT_MARKER: {
        int64_t to;
        if (word && (!_stricmp(word, "next") || !_stricmp(word, "previous"))) {
            if (!vedit_next_marker(l, V.playhead, _stricmp(word, "next") ? -1 : 1, &to)) { app_toast("There is no marker there."); return false; }
            ve_move_playhead(to);
            return true;
        }
        return ve_op_done(vedit_toggle_marker(l, V.playhead, (int64_t)(4 / (V.pps > 1 ? V.pps : 1) * 1e6)));
    }
    case UC_EDIT_FRAME: return save_frame();
    case UC_EDIT_SAVE: return vp_save();
    case UC_EDIT_SAVE_AS: return vp_save_as(paths && n > 0 ? paths[0] : NULL);
    case UC_EDIT_EXPORT:
        if (l->nclips == 0) { app_toast("%s", T_NO_CLIPS); return false; }
        ve_stop_playing();
        ve_export_open();
        ui_vedit_show(true);
        return true;
    case UC_EDIT_CLOSE:
        if (ui_vedit_dirty()) {
            V.sheet = SHEET_CLOSE;
            V.then = THEN_CLOSE;
            ui_vedit_show(true);
            return true;
        }
        ve_edit_free();
        return true;
    default:
        return false;
    }
}

/* ---- keys ------------------------------------------------------------------------------------------------------- */

/* Left and Right: one frame, or one keyframe when "Cut on keyframes" is on. */
static void step(int dir) {
    int c;
    int64_t src;
    if (!ve_at_playhead(&c, &src)) return;
    const VeditClip *k = &V.list->clips[c];
    const VeditSource *s = &V.list->sources[k->source];
    if (!V.list->on_keys || !s->keys || k->fx.reverse) { frame_step(dir); return; }
    if (!vedit_keys_covers(s->keys, dir > 0 ? src + 1 : src - 1, dir > 0 ? VEDIT_SNAP_AFTER : VEDIT_SNAP_BEFORE)) { frame_step(dir); return; }   /* the scan is not there yet */
    int64_t start = vedit_clip_start(V.list, c), t, key;
    bool found = vedit_keys_snap(s->keys, dir > 0 ? src + 1 : src - 1, dir > 0 ? VEDIT_SNAP_AFTER : VEDIT_SNAP_BEFORE, &key);
    if (found && key >= k->in_us && key < k->out_us) t = start + (int64_t)((double)(key - k->in_us) / vedit_clip_speed(k));
    else t = dir > 0 ? start + vedit_clip_len(k) : (src > k->in_us ? start : start - 1);
    if (dir < 0 && t >= V.playhead) t = V.playhead - 1;
    if (dir > 0 && t <= V.playhead) t = V.playhead + 1;
    ve_move_playhead(t);
}

static void clip_step(int dir) {
    int c;
    int64_t src;
    if (!ve_at_playhead(&c, &src)) { ve_move_playhead(dir > 0 ? length_us() : 0); return; }
    int64_t start = vedit_clip_start(V.list, c);
    if (dir > 0) ve_move_playhead(c + 1 < V.list->nclips ? vedit_clip_start(V.list, c + 1) : length_us());
    else if (V.playhead > start) ve_move_playhead(start);
    else ve_move_playhead(c > 0 ? vedit_clip_start(V.list, c - 1) : 0);
}

bool ui_vedit_keys(void) {
    bool c = bare_key_down(BARE_KEY_CTRL), s = bare_key_down(BARE_KEY_SHIFT), a = bare_key_down(BARE_KEY_ALT);
    if (V.sheet) return false;
    Tab *t = active_tab();
    if (c && !a && bare_key_pressed(BARE_KEY_S)) {   /* also while a field has the focus */
        ui_cmd(s ? UC_EDIT_SAVE_AS : UC_EDIT_SAVE, t);
        return true;
    }
    if (a || ve_panel_typing()) return false;
    BareId f = bare_focused();
    int id = UC_NONE;
    const char *arg = NULL;
    static const struct { signed char ctrl, shift; short key; short id; const char *arg; } keys[] = {
        { 0, 0, BARE_KEY_S, UC_EDIT_SPLIT, NULL },       { 0, 0, BARE_KEY_I, UC_EDIT_START, NULL },
        { 0, 0, BARE_KEY_O, UC_EDIT_END, NULL },         { 1, 0, BARE_KEY_X, UC_EDIT_CUT, NULL },
        { 1, 0, BARE_KEY_C, UC_EDIT_COPY, NULL },        { 1, 0, BARE_KEY_V, UC_EDIT_PASTE, NULL },
        { 0, 0, BARE_KEY_DELETE, UC_EDIT_DELETE, NULL }, { 1, 0, BARE_KEY_Z, UC_EDIT_UNDO, NULL },
        { 1, 0, BARE_KEY_Y, UC_EDIT_REDO, NULL },        { 1, 1, BARE_KEY_Z, UC_EDIT_REDO, NULL },
        { 1, 0, BARE_KEY_A, UC_EDIT_SELECT, "all" },     { 1, 1, BARE_KEY_LEFT, UC_EDIT_MOVE, "left" },
        { 1, 1, BARE_KEY_RIGHT, UC_EDIT_MOVE, "right" }, { 0, 0, BARE_KEY_COMMA, UC_EDIT_STEP, "-1" },
        { 0, 0, BARE_KEY_PERIOD, UC_EDIT_STEP, "1" },    { 0, 0, BARE_KEY_K, UC_EDIT_KEYFRAMES, NULL },
        { 0, 0, BARE_KEY_F, UC_EDIT_FILTERS, NULL },     { 0, 0, BARE_KEY_T, UC_EDIT_TITLE, NULL },
        { 0, 0, BARE_KEY_M, UC_EDIT_MARKER, NULL },      { 0, 0, BARE_KEY_PAGE_DOWN, UC_EDIT_MARKER, "next" },
        { 0, 0, BARE_KEY_PAGE_UP, UC_EDIT_MARKER, "previous" }, { 1, 0, BARE_KEY_E, UC_EDIT_EXPORT, NULL },
        { 1, 0, BARE_KEY_W, UC_EDIT_CLOSE, NULL },       { 0, -1, BARE_KEY_EQUALS, UC_EDIT_ZOOM, "in" },
        { 0, 0, BARE_KEY_MINUS, UC_EDIT_ZOOM, "out" },   { 0, 0, BARE_KEY_0, UC_EDIT_ZOOM, "fit" },
    };
    if (!c && bare_key_pressed(BARE_KEY_SPACE) && (!f || f == ve_timeline_id())) id = UC_EDIT_PLAY;
    for (size_t i = 0; i < sizeof keys / sizeof *keys && id == UC_NONE; i++) {
        if (keys[i].ctrl != c || (keys[i].shift >= 0 && keys[i].shift != s) || !bare_key_pressed((BareKey)keys[i].key)) continue;
        id = keys[i].id;
        arg = keys[i].arg;
    }
    if (id != UC_NONE) {
        const char *words[1] = { arg };
        ui_cmd_run(id, t, arg ? words : NULL, arg ? 1 : 0, NULL, 0);
        return true;
    }
    if (V.esc_now) {
        if (ve_dragging()) { ve_drag_cancel(); return true; }
        if (V.pick != PICK_CLIP) { V.pick = PICK_CLIP; return true; }
        if (V.filters) { V.filters = false; return true; }
    }
    if (!ve_have_edit()) return false;
    /* keys that move the playhead only */
    if (bare_key_pressed(BARE_KEY_LEFT) || bare_key_pressed(BARE_KEY_RIGHT)) {
        int dir = bare_key_pressed(BARE_KEY_RIGHT) ? 1 : -1;
        if (c) clip_step(dir);
        else if (s) ve_move_playhead(V.playhead + dir * 1000000);
        else step(dir);
        return true;
    }
    if (bare_key_pressed(BARE_KEY_HOME)) { ve_move_playhead(0); return true; }
    if (bare_key_pressed(BARE_KEY_END)) { ve_move_playhead(length_us()); return true; }
    return false;
}

/* ---- drawing: shared parts --------------------------------------------------------------------------------------- */

/* The box and the text of a field, as the other fields of the app have them. */
BareBox ve_field_box(void) {
    return (BareBox){ .padding = 6, .radius = L.liquid ? 10.0f : 4.0f, .color = L.field, .border = 1,
                      .border_color = L.field_border, .focus = { .border_color = L.accent } };
}

BareTextStyle ve_field_text(void) { return (BareTextStyle){ .font = app.font, .size = 13, .color = L.text }; }

void ve_small_text(const char *text, BareColor color) {
    bare_text(text, .font = app.font, .size = 12, .color = color, .shadow = L.text_shadow);
}

bool ve_chip(BareId id, const char *label, bool on, bool enabled, int index, int count, const char *help) {
    bool hit = false;
    bare_row(.id = id, .pad = { 5, 10, 5, 10 }, .gap = 6, .align = BARE_CENTER, .radius = L.liquid ? 999.0f : 4.0f,
             .color = on ? L.accent_soft : BARE_CLEAR, .border = 1, .border_color = on ? L.accent : L.field_border,
             .hover = { .color = enabled ? (on ? L.accent_soft : L.hover) : BARE_CLEAR }, .focusable = enabled,
             .opacity = enabled ? 1.0f : 0.45f,
             .a11y = { .role = count ? BARE_ROLE_RADIO : BARE_ROLE_CHECKBOX, .label = label, .checked = on, .disabled = !enabled,
                       .index = index, .count = count, .help = help },
             .animate = L.fast) {
        BareState s = bare_this();
        hit = enabled && (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER))));
        if (on && !count) ui_icon(IC_CHECK, 11, L.accent);
        bare_text(label, .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true);
    }
    return hit;
}

/* ---- drawing: header, notice, preview ---------------------------------------------------------------------------- */

static void header(void) {
    Tab *t = active_tab();
    char name[300] = "", state[160] = "";
    if (ve_have_edit()) {
        if (V.project[0]) u8_from_w(name, sizeof name - 4, path_leaf(V.project), -1);
        else snprintf(name, sizeof name, "%s", V.names[V.list->nclips ? V.list->clips[0].source : 0]);
        char len[32];
        fmt_us(len, sizeof len, length_us());
        int n = V.list->nclips;
        snprintf(state, sizeof state, n == 1 ? "%d clip  \xC2\xB7  %s%s" : "%d clips  \xC2\xB7  %s%s", n, len,
                 ui_vedit_dirty() ? "  \xC2\xB7  Not saved" : "");
    } else {
        snprintf(name, sizeof name, "%s", T_TAB);
    }
    bool ok = ve_have_edit();
    bare_row(.id = BARE_ID("vedit_header"), .width = BARE_GROW, .height = 46, .pad = { 0, 8, 0, 12 }, .gap = 6,
             .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_TOOLBAR, .label = "Video editor" }) {
        ui_icon(IC_VIDEO, 16, L.muted);
        bare_column(.width = BARE_GROW, .gap = 1) {
            bare_text(name, .font = app.font, .size = 14, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                      .ellipsis = true, .shadow = L.text_shadow);
            if (state[0]) ve_small_text(state, L.muted);
        }
        if (ui_button(BARE_ID("ve_add"), IC_ADD, "Add clip", ok, false).clicked) {
            wchar_t dir[VEDIT_PATH];
            char u8[VEDIT_PATH * 3] = "";
            if (path_parent(V.list->sources[0].path, dir, VEDIT_PATH)) u8_from_w(u8, sizeof u8, dir, -1);
            bare_file_dialog(BARE_ID("ve_add_dialog"), BARE_FILE_OPEN,
                             "Videos:mp4;mkv;mov;m4v;avi;webm;ts;m2ts;mts;wmv;flv;mpg;mpeg", u8[0] ? u8 : NULL);
        }
        if (ui_button(BARE_ID("ve_save"), 0xE74E, "Save", ok, false).clicked) ui_cmd(UC_EDIT_SAVE, t);
        if (ui_button(BARE_ID("ve_filters"), V.filters ? IC_CHECK : IC_FILTER, "Filters", ok, false).clicked)
            ui_cmd(UC_EDIT_FILTERS, t);
        if (ui_button(BARE_ID("ve_export"), 0, "Export\xE2\x80\xA6", ok && V.list->nclips > 0, true).clicked)
            ui_cmd(UC_EDIT_EXPORT, t);
        if (ui_button(BARE_ID("ve_close"), IC_CLOSE, "Close", true, false).clicked) ui_cmd(UC_EDIT_CLOSE, t);
    }
    const char *chosen = bare_file_chosen(BARE_ID("ve_add_dialog"));
    if (chosen && chosen[0]) {
        wchar_t w[VEDIT_PATH];
        w_from_u8(w, VEDIT_PATH, chosen, -1);
        const wchar_t *one[1] = { w };
        ui_cmd_on(UC_EDIT_ADD, t, one, 1);
    }
    vp_dialogs();
}

static void notice(void) {
    if (!V.saved) return;
    Tab *t = active_tab();
    char text[300];
    snprintf(text, sizeof text, "Saved %s.", V.saved_name);
    bare_row(.width = BARE_GROW, .pad = { 4, 8, 4, 12 }, .gap = 8, .align = BARE_CENTER) {
        ui_icon(IC_CHECK, 13, L.good);
        bare_text(text, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .ellipsis = true,
                  .shadow = L.text_shadow);
        bare_box(.width = BARE_GROW);
        if (ui_button(BARE_ID("ve_show"), IC_FOLDER, "Show in folder", true, false).clicked) {
            const wchar_t *one[1] = { V.saved_path };
            ui_cmd_on(UC_LOCATE, t, one, 1);
        }
        if (ui_icon_button(BARE_ID("ve_notice_x"), IC_CLOSE, true, "Close the message").clicked) V.saved = false;
    }
}

static void center_text(const char *text) {
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER, .padding = 24) {
        bare_text(text, .font = app.font, .size = L.font, .color = BARE_RGB(200, 200, 205), .align = BARE_CENTER);
    }
}
/* The size of an item on the video, in parts of the picture. A title: about the size of its text. */
void ve_over_size(const VeditOver *o, double aspect, double *w, double *h) {
    if (o->kind == VEDIT_OVER_PICTURE) {
        const VeditAsset *a = &V.list->assets[o->asset];
        *w = o->size;
        *h = a->width > 0 ? o->size * a->height / a->width * aspect : o->size;
        return;
    }
    BareTextStyle st = { .font = app.font, .size = 100, .weight = o->font == VEDIT_FONT_BOLD ? BARE_BOLD : 0 };
    char line[256];
    double widest = 0;
    int lines = 0;
    for (const char *p = o->text; ; ) {
        size_t n = strcspn(p, "\n");
        snprintf(line, sizeof line, "%.*s", (int)n, p);
        double lw = bare_text_width(line, &st);
        if (lw > widest) widest = lw;
        lines++;
        if (!p[n]) break;
        p += n + 1;
    }
    *w = widest / 100 * o->size / aspect + o->size * 0.7 / aspect;
    *h = o->size * (1.2 * lines + 0.5);
}

/* The titles and pictures at the playhead, and the mouse that moves the selected one. */
static void overs_layer(BareRect r) {
    VeditList *l = V.list;
    double aspect = r.h > 0 ? r.w / r.h : 1;
    BareState st = bare_this();
    BareVec2 m = bare_mouse();
    double mx = (m.x - r.x) / r.w, my = (m.y - r.y) / r.h;
    if (st.pressed && V.over_drag == -1) {   /* a new press: the item that is on top under the mouse */
        V.over_drag = -2;
        for (int i = l->novers - 1; i >= 0; i--) {
            const VeditOver *o = &l->overs[i];
            double w, h;
            ve_over_size(o, aspect, &w, &h);
            bool shows = V.playhead >= o->start_us && V.playhead < o->end_us;
            if (!shows || fabs(mx - o->x) > w / 2 + 0.01 || fabs(my - o->y) > h / 2 + 0.01) continue;
            ve_stop_playing();
            ve_panel_done();   /* the value that the user typed is its own undo step */
            V.pick = PICK_OVER;
            V.over = V.over_drag = i;
            V.over_dx = o->x - mx;
            V.over_dy = o->y - my;
            vedit_group_begin(l);
            break;
        }
    } else if (st.pressed && V.over_drag >= 0 && V.over_drag < l->novers) {
        VeditOver o = l->overs[V.over_drag];
        double x = mx + V.over_dx, y = my + V.over_dy;
        if (fabs(x - 0.5) < 0.012) x = 0.5;   /* the middle holds it a little */
        if (fabs(y - 0.5) < 0.012) y = 0.5;
        o.x = x < 0 ? 0 : x > 1 ? 1 : x;
        o.y = y < 0 ? 0 : y > 1 ? 1 : y;
        if (o.x != l->overs[V.over_drag].x || o.y != l->overs[V.over_drag].y) vedit_set_over(l, V.over_drag, &o);
    } else if (!st.pressed && V.over_drag != -1) {
        if (V.over_drag >= 0) vedit_group_end(l);
        V.over_drag = -1;
    }
    int pw = V.pv_width, ph = (int)(pw / aspect / 2) * 2;
    for (int i = 0; i < l->novers; i++) {
        const VeditOver *o = &l->overs[i];
        double op = vedit_over_opacity(o, V.playhead), w, h;
        bool sel = V.pick == PICK_OVER && V.over == i && V.playhead >= o->start_us && V.playhead < o->end_us;
        ve_over_size(o, aspect, &w, &h);
        if (op > 0 && o->kind == VEDIT_OVER_TITLE && ph >= 2) {
            BareImage img = vm_title(i, o, pw, ph);
            if (img) bare_box(.position = BARE_ABSOLUTE, .x = (float)((o->x - 0.5) * r.w), .y = (float)((o->y - 0.5) * r.h),
                              .width = r.w, .height = r.h, .image = img, .opacity = (float)op, .passthrough = true);
        } else if (op > 0) {
            const VeditAsset *a = &l->assets[o->asset];
            int iw = (int)(o->size * pw + 0.5), ih = a->width > 0 ? (int)((double)iw * a->height / a->width + 0.5) : iw;
            BareImage img = vm_picture(a->path, iw, ih);
            if (img) bare_box(.position = BARE_ABSOLUTE, .x = (float)((o->x - w / 2) * r.w), .y = (float)((o->y - h / 2) * r.h),
                              .width = (float)(w * r.w), .height = (float)(h * r.h), .image = img, .opacity = (float)op,
                              .passthrough = true);
        }
        if (sel) bare_box(.position = BARE_ABSOLUTE, .x = (float)((o->x - w / 2) * r.w), .y = (float)((o->y - h / 2) * r.h),
                          .width = (float)(w * r.w), .height = (float)(h * r.h), .border = 1.5f, .border_color = L.accent, .radius = 3,
                          .passthrough = true);
    }
}

static void preview_area(void) {
    VeditMix m;
    vedit_mix_at(V.list, V.playhead, &m);
    int hold = HOLD_NONE;
    bool failed = false;
    for (int j = 0; j < m.n; j++) {
        int s = V.list->clips[m.clip[j]].source;
        if (V.hold[s] > hold) hold = V.hold[s];
        failed = failed || vprev_failed(m.clip[j] & 1);
    }
    const char *say = hold == HOLD_GONE ? T_CHANGED : hold != HOLD_REPLACE && failed ? "Couldn't read this video." : "Preview";
    bare_stack(.id = BARE_ID("vedit_preview"), .width = BARE_GROW, .height = BARE_GROW, .clip = true,
               .radius = L.liquid ? 10.0f : 2.0f, .color = BARE_RGB(12, 12, 14), .align = BARE_CENTER,
               .justify = BARE_CENTER, .a11y = { .role = BARE_ROLE_IMAGE, .label = say }) {
        BareRect r = bare_this().rect;
        if (r.w > 0) V.pv_width = r.w < 700 ? 640 : 960;
        if (hold == HOLD_GONE) center_text(T_CHANGED);   /* Replace removed the file */
        else if (hold == HOLD_REPLACE) {}                /* Replace holds the file: no frame */
        else if (!vprev_ready()) {
            char wait[300];
            center_text(media_tools_waiting(true, wait, sizeof wait) ? wait : T_NO_LIBMPV);
        }
        else if (failed) center_text("Couldn't read this video.");
        else if (r.w > 0 && r.h > 0 && m.n > 0) {
            int cw, ch;
            vedit_canvas(V.list, &cw, &ch);
            float sc = r.w / (float)cw < r.h / (float)ch ? r.w / (float)cw : r.h / (float)ch;
            float w = floorf((float)cw * sc), h = floorf((float)ch * sc);
            bare_stack(.id = BARE_ID("vedit_canvas"), .width = w, .height = h, .clip = true, .color = BARE_RGB(0, 0, 0),
                       .align = BARE_CENTER, .justify = BARE_CENTER) {
                for (int j = 0; j < m.n; j++) {
                    int iw = 0, ih = 0;
                    BareImage img = vprev_frame(m.clip[j] & 1, &iw, &ih);
                    if (!img || iw <= 0 || ih <= 0 || m.opacity[j] <= 0) continue;
                    float f = w / (float)iw < h / (float)ih ? w / (float)iw : h / (float)ih;
                    float bw = (float)iw * f, bh = (float)ih * f;
                    bare_box(.position = BARE_ABSOLUTE, .x = (w - bw) / 2, .y = (h - bh) / 2, .width = bw, .height = bh, .image = img,
                             .opacity = (float)m.opacity[j], .passthrough = true);
                }
                overs_layer((BareRect){ bare_this().rect.x, bare_this().rect.y, w, h });
            }
        }
    }
}

/* ---- drawing: transport and tools -------------------------------------------------------------------------------- */

static void run_word(int id, const char *word) {
    const char *w[1] = { word };
    ui_cmd_run(id, active_tab(), w, 1, NULL, 0);
}

static void transport(void) {
    Tab *t = active_tab();
    char pos[32], len[32], time[80];
    fmt_us(pos, sizeof pos, V.playhead);
    fmt_us(len, sizeof len, length_us());
    snprintf(time, sizeof time, "%s / %s", pos, len);
    bool any = V.list->nclips > 0;
    bare_row(.id = BARE_ID("vedit_transport"), .width = BARE_GROW, .height = 42, .pad = { 0, 8, 0, 8 }, .gap = 6,
             .align = BARE_CENTER) {
        if (ui_icon_button(BARE_ID("ve_prev"), 0xE76B, any, "Previous frame").clicked) run_word(UC_EDIT_STEP, "-1");
        if (ui_button(BARE_ID("ve_play"), V.playing ? IC_PAUSE_ : IC_PLAY, V.playing ? "Pause" : "Play", any, false).clicked)
            ui_cmd(UC_EDIT_PLAY, t);
        if (ui_icon_button(BARE_ID("ve_next"), 0xE76C, any, "Next frame").clicked) run_word(UC_EDIT_STEP, "1");
        bare_text(time, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
        bare_box(.width = BARE_GROW);
        if (V.nloud) ve_small_text("Measuring the sound\xE2\x80\xA6", L.muted);
        int pc = ve_scan_percent();
        if (pc >= 0) {
            char scan[80];
            snprintf(scan, sizeof scan, "Reading the keyframes: %d%%", pc);
            ve_small_text(scan, L.muted);
        }
        bool on = V.list->on_keys;
        bare_row(.id = BARE_ID("ve_keys"), .pad = { 4, 8, 4, 8 }, .gap = 8, .align = BARE_CENTER,
                 .radius = L.liquid ? 10.0f : 4.0f, .hover = { .color = L.hover }, .focusable = true,
                 .focus = { .border_color = L.accent }, .border = 1, .border_color = BARE_CLEAR,
                 .a11y = { .role = BARE_ROLE_CHECKBOX, .label = T_SWITCH, .help = T_SWITCH_TIP, .checked = on,
                           .keys = "K" },
                 .animate = L.fast) {
            BareState s = bare_this();
            if (s.clicked || (s.focused && bare_key_pressed(BARE_KEY_ENTER))) ui_cmd(UC_EDIT_KEYFRAMES, t);
            bare_text(T_SWITCH, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
            bare_stack(.width = 36, .height = 20, .radius = 10, .color = on ? L.accent : L.track, .border = on ? 0.0f : 1.0f,
                       .border_color = L.field_border, .passthrough = true, .animate = L.fast) {
                bare_box(.position = BARE_ABSOLUTE, .x = on ? 19.0f : 3.0f, .y = 3, .width = 14, .height = 14, .radius = 7,
                         .color = on ? L.on_accent : L.muted, .passthrough = true, .animate = L.fast);
            }
            if (s.hovered) {   /* the tooltip */
                bare_column(.position = BARE_ABSOLUTE, .anchor = BARE_TOP_RIGHT, .x = 0, .y = -84, .width = 360,
                            .padding = 10, .radius = 8, .color = L.liquid ? L.window : L.bar, .border = 1,
                            .border_color = L.hairline, .shadow = L.float_shadow, .passthrough = true) {
                    bare_text(T_SWITCH_TIP, .font = app.font, .size = 12, .color = L.text);
                }
            }
        }
    }
}
static void line(void) { bare_box(.width = 1, .height = 22, .color = L.hairline); }

static void tools(void) {
    Tab *t = active_tab();
    VeditList *l = V.list;
    bool any = l->nclips > 0, sel = vedit_marked(l) > 0, item = sel || V.pick != PICK_CLIP;
    bool tight = V.track.w > 0 && V.track.w < 1040, tiny = V.track.w > 0 && V.track.w < 700;   /* a small window: icons in place of the words */
    bare_row(.id = BARE_ID("vedit_tools"), .width = BARE_GROW, .height = 42, .pad = { 0, 8, 0, 8 }, .gap = 4,
             .align = BARE_CENTER, .clip = true, .a11y = { .role = BARE_ROLE_TOOLBAR, .label = "Video editor tools" }) {
        static const struct { const char *label; uint32_t icon; int cmd; } cut[] = {
            { "Split", IC_CUT, UC_EDIT_SPLIT }, { "Set start", IC_BACK, UC_EDIT_START }, { "Set end", IC_FORWARD, UC_EDIT_END },
        };
        for (int i = 0; i < 3; i++) {
            BareId id = BARE_IDI("ve_split", i);
            bool hit = tiny ? ui_icon_button(id, cut[i].icon, any, cut[i].label).clicked
                            : ui_button(id, i ? 0 : cut[i].icon, cut[i].label, any, false).clicked;
            if (hit) ui_cmd(cut[i].cmd, t);
        }
        line();
        if (ui_icon_button(BARE_ID("ve_cut"), IC_CUT, sel, "Cut").clicked) ui_cmd(UC_EDIT_CUT, t);
        if (ui_icon_button(BARE_ID("ve_copy"), IC_COPY, sel, "Copy").clicked) ui_cmd(UC_EDIT_COPY, t);
        if (ui_icon_button(BARE_ID("ve_paste"), IC_PASTE, l->nclipboard > 0, "Paste").clicked) ui_cmd(UC_EDIT_PASTE, t);
        if (ui_icon_button(BARE_ID("ve_delete"), IC_DELETE, item, "Delete").clicked) ui_cmd(UC_EDIT_DELETE, t);
        line();
        if (ui_icon_button(BARE_ID("ve_undo"), 0xE7A7, true, "Undo").clicked) ui_cmd(UC_EDIT_UNDO, t);
        if (ui_icon_button(BARE_ID("ve_redo"), 0xE7A6, true, "Redo").clicked) ui_cmd(UC_EDIT_REDO, t);
        line();
        static const struct { const char *label; uint32_t icon; int cmd; unsigned no; } add[] = {
            { "Title", 0xE8D2, UC_EDIT_TITLE, VEDIT_NO_TITLE }, { "Picture", 0xE8B9, UC_EDIT_PICTURE, 0 },
            { "Music", 0xE8D6, UC_EDIT_MUSIC, 0 }, { "Marker", 0xE718, UC_EDIT_MARKER, 0 },
            { "Save frame", 0xE722, UC_EDIT_FRAME, 0 },
        };
        for (int i = 0; i < 5; i++) {
            if (!ve_can(add[i].no)) continue;
            BareId id = BARE_IDI("ve_more", i);
            bool hit = tight ? ui_icon_button(id, add[i].icon, any, add[i].label).clicked
                             : ui_button(id, add[i].icon, add[i].label, any, false).clicked;
            if (hit) ui_cmd(add[i].cmd, t);
        }
        bare_box(.width = BARE_GROW);
        if (ui_icon_button(BARE_ID("ve_zoom_out"), 0xE738, any, "Show more time").clicked) run_word(UC_EDIT_ZOOM, "out");
        if (ui_icon_button(BARE_ID("ve_zoom_fit"), 0xE9A6, any, "Show the whole edit").clicked) run_word(UC_EDIT_ZOOM, "fit");
        if (ui_icon_button(BARE_ID("ve_zoom_in"), IC_ADD, any, "Show less time").clicked) run_word(UC_EDIT_ZOOM, "in");
    }
}

/* ---- the workspace ----------------------------------------------------------------------------------------------- */

static void empty_body(void) {
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 12,
                .padding = 24) {
        ui_icon(IC_VIDEO, 30, L.faint);
        const char *text = !V.open ? T_EMPTY : V.probe && V.probe->kind == GET_PROJECT ? T_LOADING_PROJECT : T_LOADING;
        bare_text(text, .font = app.font, .size = L.font, .color = L.muted, .align = BARE_CENTER, .shadow = L.text_shadow);
        if (!V.open && vp_recoverable() > 0) {
            bare_text("Conqueror closed before you saved your last edit.", .font = app.font, .size = L.font, .color = L.text,
                      .align = BARE_CENTER, .shadow = L.text_shadow);
            if (ui_button(BARE_ID("ve_restore"), 0xE81C, "Restore the edit", true, true).clicked) ui_cmd(UC_EDIT_RESTORE, active_tab());
        }
    }
}

static void workspace_body(void) {
    if (V.focus_next > 0 && ve_have_edit()) {   /* before the timeline is declared, as F6 does it */
        bare_focus(ve_timeline_id());
        V.focus_next--;
    }
    header();
    vx_strip();   /* the progress of the export, while one runs or waits */
    notice();
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    if (!ve_have_edit()) {
        empty_body();
    } else {
        bare_row(.width = BARE_GROW, .height = BARE_GROW, .gap = 8, .pad = { 8, 8, 0, 8 }) {
            preview_area();
            if (V.filters) ve_panel();
        }
        transport();
        tools();
        ve_timeline();
        preview_sync(!V.scrubbing);
    }
}

void ui_vedit_workspace(void) {
    if (!L.liquid) {
        bare_column(.id = BARE_ID("vedit_ws"), .width = BARE_GROW, .height = BARE_GROW, .color = L.panel,
                    .a11y = { .role = BARE_ROLE_PANE, .label = T_TAB }) {
            workspace_body();
        }
        return;
    }
    bare_column(.id = BARE_ID("vedit_ws"), .width = BARE_GROW, .height = BARE_GROW, .radius = L.radius, .clip = true,
                .glass = L.glass_panel, .color = L.panel, .border = 1, .border_color = L.panel_edge,
                .shadow = L.float_shadow, .animate = L.panel_anim, .pad = { 6, 4, 4, 4 },
                .a11y = { .role = BARE_ROLE_PANE, .label = T_TAB }) {
        workspace_body();
    }
}
