/* ui_vedit.c: the video editor workspace (docs/plans/m13-video-edit.md, section 2.9).
 *
 * The workspace is a flag, not a Tab, as the Editor tab of the code editor is: when it shows, ui_main draws it in
 * place of the folder and ui_preview draws nothing. It has a header, the preview (ui_vedit_preview.c), the filter
 * panel, the transport, the tools and the timeline. The core (src/vedit/) holds the edit list, the keyframe index,
 * the plan and the export. Each action is a registry command (ui_commands.c): the buttons and the keys call ui_cmd,
 * and ui_vedit_run does the work.
 *
 * Threads: one probe thread at a time (ffprobe for the source data), one keyframe scan for each source and the
 * preview thread. The export queue (ui_vedit_export.c) has the export thread and the recovery thread. The edit does
 * not own an export: each export has its own copy of the plan, so the editor stays usable while exports run.
 * ui_vedit_quit stops and joins all threads. The texts come from docs/notes/m13-wording.md. */
#include "plat/plat_text.h"
#include "ui_vedit.h"
#include "ui_commands.h"
#include "db.h"
#include "play/thumbs.h"
#include "plat/plat_sync.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TIMELINE_H 96.0f
#define PANEL_W ui_edge_w(UI_EDGE_VEDIT)   /* the user drags its left edge (ui_edges.c) */
#define TRACK_PAD 8.0f      /* the space before the first clip and after the last one */
#define EDGE_PX 6.0f        /* a press this near to a clip edge trims the clip */
#define MAX_QUEUE 16
#define IC_PAUSE_ 0xE769
#define IC_FILTER_ 0xE71C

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
static const char *const T_SWITCH = "Cut on keyframes";
static const char *const T_SWITCH_TIP = "On: each cut moves to a keyframe, and the export can copy the video with no "
                                        "quality loss. Off: each cut stays on the frame that you chose, and the export "
                                        "encodes the video again.";
static const char *const T_PANEL_NOTE = "The preview shows the crop, the rotation, the color and the speed.";
static const char *const T_EMPTY = "Select a video and choose \"Edit video\", or enter :edit and a file name.";
static const char *const T_FULL_CLIPS = "The timeline has 256 clips at most.";
static const char *const T_FULL_VIDEOS = "The editor opens 16 videos at most.";
static const char *const T_NO_CLIPS = "The timeline has no clip.";
static const char *const T_ORIGINAL = "The original file doesn't change.";
static const char *const T_CHANGED = "The video changed on disk. Open it again with :edit.";
static const char *const T_REPLACE_NOTE = "The original goes to the " W_BIN ". Undo puts it back.";
static const char *const T_STOP_TITLE = "Stop the export?";
static const char *const T_STOP_BODY = "An export is running. If you close the window, it stops and no file is made.";

/* ---- state ------------------------------------------------------------------------------------------------------ */

/* One ffprobe run for the source data, on a thread. */
typedef struct Probe {
    wchar_t ffprobe[VEDIT_PATH], ffmpeg[VEDIT_PATH], path[VEDIT_PATH];
    VeditSource src;
    VeditCaps caps;
    bool ok, caps_ok;
    char err[256];
    PlatAtomic stop, done;
    PlatThread *thread;
} Probe;

enum { SHEET_NONE, SHEET_EXPORT, SHEET_CLOSE, SHEET_STOP };
enum { HOLD_NONE, HOLD_REPLACE, HOLD_GONE };   /* a source that Replace holds, or that Replace removed */
enum { THEN_NONE, THEN_CLOSE, THEN_OPEN, THEN_WINDOW };
enum { DRAG_NONE, DRAG_SCRUB, DRAG_EDGE };
/* the fields of the filter panel, and their groups (a group is applied as one command) */
enum { F_CW, F_CH, F_CX, F_CY, F_SPEED, F_BRI, F_CON, F_SAT, F_GAIN, F_FIN, F_FOUT, F_COUNT };
enum { G_CROP, G_SPEED, G_COLOR, G_GAIN, G_FADE, G_COUNT };
static const int group_of[F_COUNT] = { G_CROP, G_CROP, G_CROP, G_CROP, G_SPEED, G_COLOR, G_COLOR, G_COLOR,
                                       G_GAIN, G_FADE, G_FADE };

static struct {
    bool open;                      /* an edit is open (the first probe can still run) */
    bool shown;                     /* the workspace shows (when the Editor tab does not) */
    VeditList *list;
    wchar_t ffmpeg[VEDIT_PATH], ffprobe[VEDIT_PATH];
    VeditCaps caps;
    bool caps_ok;
    VeditScan *scans[VEDIT_MAX_SOURCES];
    char names[VEDIT_MAX_SOURCES][256];   /* the file name of each source, UTF-8 */
    Probe *probe;
    wchar_t *queue[MAX_QUEUE];      /* videos that wait for the probe (:edit add) */
    int nqueue;
    uint32_t clean;                 /* list->changes when the edit had no change */
    int64_t playhead;               /* on the timeline */
    int sel;                        /* the selected clip, or -1 */
    bool reveal;                    /* scroll the timeline to the playhead */
    /* play */
    bool playing;
    int play_clip;
    uint32_t play_changes;
    double play_clock;              /* without libmpv: the time of the last frame */
    /* what the preview shows */
    int pv_source;                  /* -1: no file */
    int64_t pv_us;
    bool pv_exact;
    int pv_width;
    double pv_speed;
    char pv_filters[512];
    /* the timeline */
    double pps;                     /* pixels for one second */
    double scroll;                  /* pixels */
    bool fit;                       /* the zoom follows the width */
    BareRect track;                 /* last frame */
    int drag;
    int drag_clip;
    VeditEdge drag_edge;
    int64_t drag_at_us, drag_orig_us;
    bool thumbs_on;                 /* thumbs has a file of the editor */
    /* the panel, the sheets, the keys */
    bool filters;
    char field[F_COUNT][24];
    bool group_was[G_COUNT];
    int sheet, then;
    wchar_t then_path[VEDIT_PATH];
    bool esc_now, esc_prev;
    int focus_next;                 /* frames that give the focus to the timeline (other code can take it first) */
    /* Replace (ui_vedit_export.c): the editor lets go of a source while the export replaces it */
    int hold[VEDIT_MAX_SOURCES];    /* HOLD_ */
    bool rescan[VEDIT_MAX_SOURCES]; /* the keyframe scan stopped before its end: it starts again after the hold */
    /* the result of the last export */
    bool saved;                     /* the notice "Saved {name}." shows */
    char saved_name[256];
    wchar_t saved_path[VEDIT_PATH];
} V = { .sel = -1, .pv_source = -1, .fit = true, .pv_width = 960, .pv_speed = 1.0 };

/* The export sheet. */
static struct {
    bool encode;
    bool replace;                   /* Where: Replace the original */
    int preset;
    char size_mb[16];
    char name[512];
    bool name_edited;
    char folder[NAME_MAX_U8];
    char estimate[64];
    char ext_note[96];              /* "The name ends in {ext}, ..." */
    int codec;                      /* Format: VeditCodec */
    bool no_gpu;                    /* Encoder: Processor (no graphics card) */
    char enc_note[200];             /* "Encoder: NVIDIA NVENC (graphics card)" */
    char err[300];
    VeditCopyCheck check;
    VeditReplaceCheck replace_check;
    uint64_t built_for;             /* the hash of the options of the last estimate */
    uint64_t built_scan;            /* the hash of the keyframe state of the last estimate */
    double built_at;
} X;

static BareId timeline_id(void) { return BARE_ID("vedit_timeline"); }

/* ---- small helpers ---------------------------------------------------------------------------------------------- */

/* m:ss.d, or h:mm:ss.d for one hour or more */
static void fmt_us(char *out, int cap, int64_t us) {
    if (us < 0) us = 0;
    long long ds = (long long)((us + 50000) / 100000);
    long long s = ds / 10, d = ds % 10, h = s / 3600, m = (s / 60) % 60, sec = s % 60;
    if (h) snprintf(out, (size_t)cap, "%lld:%02lld:%02lld.%lld", h, m, sec, d);
    else snprintf(out, (size_t)cap, "%lld:%02lld.%lld", s / 60, sec, d);
}

static void fmt_num(char *out, int cap, double v) {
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

/* True when the editor must not open source s now (Replace holds it, or Replace removed it). */
static bool src_off(int s) { return s >= 0 && s < VEDIT_MAX_SOURCES && V.hold[s] != HOLD_NONE; }

static bool have_edit(void) { return V.list && V.list->nsources > 0; }

static int64_t length_us(void) { return V.list ? vedit_length(V.list) : 0; }

static VeditClip *clip_at(int i) { return V.list && i >= 0 && i < V.list->nclips ? &V.list->clips[i] : NULL; }

static void stop_playing(void) {
    if (!V.playing) return;
    V.playing = false;
    vprev_play(false);
}

/* After each change: the selection and the playhead stay inside the timeline. */
static void after_change(void) {
    if (!V.list) return;
    if (V.sel >= V.list->nclips) V.sel = V.list->nclips - 1;
    int64_t len = vedit_length(V.list);
    if (V.playhead > len) V.playhead = len;
    if (V.playhead < 0) V.playhead = 0;
    if (V.playing && V.list->changes != V.play_changes) stop_playing();
}

static const char *why_text(VeditWhy w) {
    switch (w) {
    case VEDIT_WAIT_KEYS: return T_WAIT_KEYS;
    case VEDIT_WHY_AT_EDGE: case VEDIT_WHY_TOO_SHORT: return T_AT_EDGE;
    case VEDIT_WHY_EMPTY_CLIPBOARD: return T_EMPTY_CLIP;
    case VEDIT_WHY_FULL: return T_FULL_CLIPS;
    default: return NULL;
    }
}

/* The result of an operation: a message when it changed nothing for a reason that the user can act on. */
static bool op_done(bool ok) {
    if (!ok) {
        const char *w = why_text(V.list->why);
        if (w) app_toast("%s", w);
    }
    after_change();
    return ok;
}

/* ---- probes, scans and the open and close of an edit ------------------------------------------------------------ */

static unsigned probe_thread(void *arg) {
    Probe *p = arg;
    p->ok = vedit_probe_source(p->ffprobe, p->path, &p->src, &p->stop, p->err, (int)sizeof p->err);
    if (p->ok && p->ffmpeg[0]) p->caps_ok = vedit_caps(p->ffmpeg, &p->caps);   /* one time for each ffmpeg path */
    plat_atomic_set(&p->done, 1);
    bare_wake();
    return 0;
}

static bool probe_start(const wchar_t *path) {
    Probe *p = calloc(1, sizeof *p);
    if (!p) return false;
    wcscpy(p->ffprobe, V.ffprobe);
    wcscpy(p->ffmpeg, V.ffmpeg);
    wcsncpy(p->path, path, VEDIT_PATH - 1);
    p->thread = plat_thread_start(probe_thread, p);
    if (!p->thread) { free(p); return false; }
    V.probe = p;
    return true;
}

static void probe_free(Probe *p) {
    if (!p) return;
    plat_atomic_set(&p->stop, 1);   /* vedit_run kills ffprobe within 30 ms */
    plat_thread_join(p->thread, PLAT_FOREVER);
    plat_thread_free(p->thread);
    free(p);
}

static void queue_clear(void) {
    for (int i = 0; i < V.nqueue; i++) free(V.queue[i]);
    V.nqueue = 0;
}

/* Lets go of the edit: the probe, the scans, the preview file and the frames of the timeline. The exports do not
 * stop: each one has its own plan (ui_vedit_export.c). */
static void edit_free(void) {
    probe_free(V.probe);
    V.probe = NULL;
    queue_clear();
    for (int i = 0; i < VEDIT_MAX_SOURCES; i++) {
        vedit_probe_keys_stop(V.scans[i]);   /* before the list frees the keys */
        V.scans[i] = NULL;
    }
    vedit_list_free(V.list);
    V.list = NULL;
    stop_playing();
    if (V.pv_source >= 0) vprev_open(NULL, 0);
    V.pv_source = -1;
    if (V.thumbs_on) thumbs_open("");
    V.thumbs_on = false;
    V.open = false;
    V.shown = false;
    V.filters = false;
    V.saved = false;
    V.drag = DRAG_NONE;
    memset(V.hold, 0, sizeof V.hold);
    memset(V.rescan, 0, sizeof V.rescan);
    if (V.sheet == SHEET_EXPORT) V.sheet = SHEET_NONE;
}

/* A video that can be opened: a file that is there. */
static bool video_ok(const wchar_t *path) {
    char name[256];
    u8_from_w(name, sizeof name, path_leaf(path), -1);
    if (wcslen(path) >= VEDIT_PATH) { app_toast("Couldn't read this video."); return false; }
    uint32_t a = attrs_api(path);
    if (a == PLAT_ATTR_INVALID) { app_toast("Can't find \"%s\".", name); return false; }
    if (a & PLAT_ATTR_DIRECTORY) { app_toast("Name a video to add it."); return false; }
    return true;
}

static bool edit_start(const wchar_t *path) {
    if (!video_ok(path)) return false;
    wchar_t ffmpeg[VEDIT_PATH], ffprobe[VEDIT_PATH];
    if (!vedit_tools(ffmpeg, ffprobe, VEDIT_PATH)) { app_toast("%s", T_NO_FFMPEG); return false; }
    edit_free();
    V.list = vedit_list_new();
    if (!V.list) { app_toast("There isn't enough memory."); return false; }
    wcscpy(V.ffmpeg, ffmpeg);
    wcscpy(V.ffprobe, ffprobe);
    V.open = true;
    V.playhead = 0;
    V.sel = -1;
    V.fit = true;
    V.scroll = 0;
    V.clean = V.list->changes;
    memset(V.names, 0, sizeof V.names);
    if (!probe_start(path)) { edit_free(); app_toast("Couldn't read this video."); return false; }
    ui_vedit_show(true);
    return true;
}

/* :edit add: the probe runs one video at a time; the others wait. */
static bool edit_add(const wchar_t *path) {
    if (!video_ok(path)) return false;
    if (V.list->nsources + V.nqueue + (V.probe ? 1 : 0) >= VEDIT_MAX_SOURCES) { app_toast("%s", T_FULL_VIDEOS); return false; }
    if (!V.probe) return probe_start(path);
    if (V.nqueue >= MAX_QUEUE) { app_toast("%s", T_FULL_VIDEOS); return false; }
    wchar_t *copy = w_dup(path);
    if (!copy) return false;
    V.queue[V.nqueue++] = copy;
    return true;
}

/* Once a frame: a probe that ended adds its source, and the next video in the queue starts. */
static void probe_frame(void) {
    if (!V.probe || !plat_atomic_get(&V.probe->done)) return;
    Probe *p = V.probe;
    V.probe = NULL;
    plat_thread_join(p->thread, PLAT_FOREVER);
    plat_thread_free(p->thread);
    p->thread = NULL;
    if (p->caps_ok) { V.caps = p->caps; V.caps_ok = true; }
    if (p->ok && V.list) {
        bool first = V.list->nsources == 0;
        int before = V.list->nsources;
        int i = vedit_add_source(V.list, &p->src);
        if (i < 0) {
            app_toast("%s", V.list->why == VEDIT_WHY_FULL ? T_FULL_VIDEOS : "Couldn't read this video.");
        } else if (i < before) {
            /* The same file again: the list added a clip of the source that it has. The scan runs already. */
            if (p->src.keys) vedit_keys_free(p->src.keys);
            after_change();
        } else {
            u8_from_w(V.names[i], sizeof V.names[i], path_leaf(V.list->sources[i].path), -1);
            if (vx_holding(V.list->sources[i].path)) {   /* Replace holds the file: the scan starts after it */
                V.hold[i] = HOLD_REPLACE;
                V.rescan[i] = true;
            } else {
                V.scans[i] = vedit_probe_keys_start(V.ffprobe, &V.list->sources[i], NULL, NULL);
            }
            if (first) {
                V.clean = V.list->changes;   /* the open itself is not a change */
                V.playhead = 0;
                V.sel = 0;
                V.fit = true;
            }
            after_change();
        }
    } else if (!p->ok) {
        app_toast("%s", p->err[0] ? p->err : "Couldn't read this video.");
    }
    free(p);
    while (V.nqueue && !V.probe) {
        wchar_t *next = V.queue[0];
        memmove(&V.queue[0], &V.queue[1], (size_t)(V.nqueue - 1) * sizeof V.queue[0]);
        V.nqueue--;
        probe_start(next);
        free(next);
    }
    if (!V.probe && V.list && V.list->nsources == 0) edit_free();   /* the first video did not open: no edit */
}

/* 0 to 100: how much of the keyframes the scans have read; -1 when no scan runs. */
static int scan_percent(void) {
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
    stop_playing();
    vprev_open(NULL, 0);   /* the preview mpv lets go of the file */
    V.pv_source = -1;
    thumbs_open("");       /* the frames of the timeline */
    V.thumbs_on = false;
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

/* ---- the preview ------------------------------------------------------------------------------------------------ */

/* The clip and the source time at the playhead. */
static bool at_playhead(int *clip, int64_t *src) {
    if (!V.list || V.list->nclips == 0) return false;
    return vedit_at(V.list, V.playhead, clip, src);
}

/* The filters of the selected clip, or of the first clip. */
static const VeditFilters *shown_filters(void) {
    static VeditFilters none;
    const VeditClip *c = clip_at(V.sel);
    if (!c) c = clip_at(0);
    if (c) return &c->fx;
    vedit_filters_reset(&none);
    return &none;
}

/* The filters and the speed go to the preview. */
static void preview_filters(void) {
    if (!V.list) return;
    char f[512] = "";
    int c;
    int64_t src;
    if (!at_playhead(&c, &src)) return;
    vedit_video_filters(&V.list->clips[c].fx, f, (int)sizeof f);
    vprev_filters(f, V.pv_width);
    vprev_speed(vedit_clip_speed(&V.list->clips[c]));
}

/* The preview shows the frame at the playhead (while it does not play). */
static void preview_sync(bool exact) {
    if (!vprev_ready()) return;
    preview_filters();
    int c;
    int64_t src;
    if (!at_playhead(&c, &src)) {
        if (V.pv_source >= 0) vprev_open(NULL, 0);
        V.pv_source = -1;
        return;
    }
    int s = V.list->clips[c].source;
    if (src_off(s)) {   /* Replace holds the file, or removed it */
        if (V.pv_source >= 0) vprev_open(NULL, 0);
        V.pv_source = -1;
        stop_playing();
        return;
    }
    if (V.playing) return;
    if (s != V.pv_source) {
        vprev_open(V.list->sources[s].path, src);
        V.pv_source = s;
        V.pv_us = src;
        V.pv_exact = true;
    } else if (src != V.pv_us || (exact && !V.pv_exact)) {
        vprev_seek(src, exact);
        V.pv_us = src;
        V.pv_exact = exact;
    }
}

/* Shows clip c from source time us in the preview. */
static void preview_go(int c, int64_t us) {
    int s = V.list->clips[c].source;
    if (s != V.pv_source) vprev_open(V.list->sources[s].path, us);
    else vprev_seek(us, true);
    V.pv_source = s;
    V.pv_us = us;
    V.pv_exact = true;
}

static void play_start(void) {
    int64_t len = length_us();
    if (len <= 0) return;
    if (V.playhead >= len) V.playhead = 0;
    int c;
    int64_t src;
    if (!at_playhead(&c, &src) || src_off(V.list->clips[c].source)) return;
    V.playing = true;
    V.play_clip = c;
    V.play_changes = V.list->changes;
    V.play_clock = bare_time();
    if (vprev_ready()) {
        preview_filters();
        preview_go(c, src);
        vprev_play(true);
    }
}

/* Once a frame while it plays: the playhead follows the preview, and the play goes through the joints. */
static void play_frame(void) {
    if (!V.playing || !V.list) return;
    if (V.list->changes != V.play_changes || V.play_clip >= V.list->nclips) { stop_playing(); return; }
    VeditClip *c = &V.list->clips[V.play_clip];
    int64_t start = vedit_clip_start(V.list, V.play_clip);
    if (!vprev_ready()) {   /* no preview: the clock moves the playhead */
        double now = bare_time();
        V.playhead += (int64_t)((now - V.play_clock) * 1e6);
        V.play_clock = now;
        int64_t len = vedit_length(V.list);
        if (V.playhead >= len) { V.playhead = len; stop_playing(); return; }
        int ci;
        int64_t src;
        if (vedit_at(V.list, V.playhead, &ci, &src)) V.play_clip = ci;
        bare_wake_in(1.0f / 30.0f);
        return;
    }
    int64_t pos;
    bool eof = false;
    if (!vprev_position(&pos, &eof)) return;   /* a seek or a load runs */
    const VeditSource *s = &V.list->sources[c->source];
    if (pos >= c->out_us - vedit_min_clip_us(s) / 2 || eof) {
        int next = V.play_clip + 1;
        if (next >= V.list->nclips) {
            V.playhead = vedit_length(V.list);
            stop_playing();
            V.pv_us = -1;   /* show the last frame exactly */
            return;
        }
        V.play_clip = next;
        V.playhead = vedit_clip_start(V.list, next);
        if (src_off(V.list->clips[next].source)) { stop_playing(); return; }
        preview_go(next, V.list->clips[next].in_us);
        vprev_play(true);
        return;
    }
    if (pos < c->in_us) pos = c->in_us;
    V.playhead = start + (int64_t)((double)(pos - c->in_us) / vedit_clip_speed(c));
    V.pv_us = pos;
    V.reveal = true;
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
        stop_playing();
        BareId f = bare_focused();
        if (f == timeline_id()) bare_focus(0);
    }
}

bool ui_vedit_tab_wanted(void) { return V.open || V.shown; }

bool ui_vedit_dirty(void) { return V.list && V.list->changes != V.clean; }

bool ui_vedit_open(const wchar_t *video) {
    if (!video || !video[0]) return false;
    if (ui_vedit_dirty()) {
        if (!video_ok(video)) return false;
        wcsncpy(V.then_path, video, VEDIT_PATH - 1);
        V.then_path[VEDIT_PATH - 1] = 0;
        V.sheet = SHEET_CLOSE;
        V.then = THEN_OPEN;
        ui_vedit_show(true);
        return true;
    }
    return edit_start(video);
}

/* The close of the window, after the exports: the edit, then the documents of the code editor. */
static void window_close_edit(void) {
    if (!ui_vedit_dirty()) { ui_coder_window_close(); return; }
    ui_vedit_show(true);
    V.sheet = SHEET_CLOSE;
    V.then = THEN_WINDOW;
}

void ui_vedit_window_close(void) {
    if (ui_disks_busy()) { ui_disks_window_close(); return; }   /* a disk job first: it comes back here after its end */
    if (vx_busy()) { V.sheet = SHEET_STOP; return; }   /* "Stop the export?" first */
    window_close_edit();
}

bool ui_vedit_owns_keys(void) { return ui_vedit_shown(); }

bool ui_vedit_focused(void) { return ui_vedit_shown() && bare_focused() == timeline_id(); }

void ui_vedit_focus(void) {
    if (ui_vedit_shown()) bare_focus(timeline_id());
}

void ui_vedit_init(void) { vx_init(); }   /* the recovery of exports that were cut off, on a thread */

void ui_vedit_quit(void) {
    vedit_hw_shutdown();   /* the test encodes of the graphics cards */
    edit_free();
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
    if (V.sheet == SHEET_STOP && !vx_busy()) {   /* the exports ended while the sheet showed: close as asked */
        V.sheet = SHEET_NONE;
        window_close_edit();
    }
    play_frame();
    if ((ui_vedit_shown() || V.sheet) && scan_percent() >= 0) bare_wake_in(0.25f);   /* the scan state */
}

/* ---- commands --------------------------------------------------------------------------------------------------- */

static bool need_edit(void) {
    if (have_edit()) return true;
    app_toast("%s", V.open ? T_LOADING : T_NO_EDIT);
    return false;
}

static bool number_in(const char *s, double lo, double hi, double *out) {
    char *end;
    double v = strtod(s, &end);
    if (end == s || *end || !(v >= lo && v <= hi)) {
        char a[24], b[24];
        fmt_num(a, sizeof a, lo);
        fmt_num(b, sizeof b, hi);
        app_toast("Enter a value from %s to %s.", a, b);
        return false;
    }
    *out = v;
    return true;
}

static bool set_filters(const VeditFilters *f) {
    if (!vedit_set_filters(V.list, f) && V.list->why != VEDIT_WHY_NOTHING) return op_done(false);
    after_change();
    return true;
}

/* The width and height of the picture before the user filters (ffmpeg turns it by the rotation of the file). */
static void picture_size(int *w, int *h) {
    const VeditSource *s = V.list->nclips ? &V.list->sources[V.list->clips[0].source] : &V.list->sources[0];
    int r = ((s->rotation % 360) + 360) % 360;
    bool turned = r == 90 || r == 270;
    *w = turned ? s->height : s->width;
    *h = turned ? s->width : s->height;
}

static void zoom(double factor, double at_px) {
    double w = V.track.w > 0 ? V.track.w : 800;
    double len_s = (double)length_us() / 1e6;
    double t = (at_px + V.scroll - TRACK_PAD) / V.pps;
    double min = len_s > 0 ? (w - 2 * TRACK_PAD) / len_s : 1;
    if (min > 2000) min = 2000;
    V.pps *= factor;
    if (V.pps < min) V.pps = min;
    if (V.pps > 2000) V.pps = 2000;
    V.fit = V.pps <= min * 1.0001;
    V.scroll = t * V.pps + TRACK_PAD - at_px;
}

bool ui_vedit_run(int id, Tab *t, const char *const *argv, int argc, const wchar_t *const *paths, int n) {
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
        for (int i = 0; i < n; i++) ok = edit_add(paths[i]) && ok;
        ui_vedit_show(true);
        return ok;
    }
    case UC_EDIT_STOP:   /* an export runs also without an open edit */
        return vx_stop(argc > 0 && argv[0] && !_stricmp(argv[0], "all"));
    default: break;
    }

    if (id == UC_EDIT_CLOSE && V.shown && !V.open) { ui_vedit_show(false); return true; }   /* the empty workspace */
    if (!need_edit()) return false;
    VeditList *l = V.list;
    VeditFilters f = *shown_filters();
    double v;
    switch (id) {
    case UC_EDIT_SPLIT:
        return op_done(vedit_split(l, V.playhead));
    case UC_EDIT_START: case UC_EDIT_END: {
        int c;
        int64_t src;
        if (!at_playhead(&c, &src)) { app_toast("%s", T_NO_CLIPS); return false; }
        bool ok = id == UC_EDIT_START ? vedit_set_start(l, c, V.playhead) : vedit_set_end(l, c, V.playhead);
        if (ok) {
            V.sel = c;
            V.playhead = id == UC_EDIT_START ? vedit_clip_start(l, c) : vedit_clip_start(l, c) +
                                                                          vedit_clip_len(&l->clips[c]);
        }
        return op_done(ok);
    }
    case UC_EDIT_CUT: case UC_EDIT_COPY: case UC_EDIT_DELETE: {
        if (!clip_at(V.sel)) { app_toast("%s", T_NO_SEL); return false; }
        bool ok = id == UC_EDIT_CUT ? vedit_cut(l, V.sel) : id == UC_EDIT_COPY ? vedit_copy(l, V.sel) : vedit_delete(l, V.sel);
        return op_done(ok);
    }
    case UC_EDIT_PASTE:
        return op_done(vedit_paste(l, V.playhead));
    case UC_EDIT_UNDO: case UC_EDIT_REDO: {
        bool ok = id == UC_EDIT_UNDO ? vedit_undo(l) : vedit_redo(l);
        after_change();
        return ok;
    }
    case UC_EDIT_PLAY:
        if (V.playing) stop_playing();
        else play_start();
        ui_vedit_show(true);
        return true;
    case UC_EDIT_KEYFRAMES:
        l->on_keys = !l->on_keys;
        return true;
    case UC_EDIT_ZOOM: {
        const char *how = argc > 0 ? argv[0] : "fit";
        double at = V.track.w > 0 ? (double)(V.playhead / 1e6) * V.pps + TRACK_PAD - V.scroll : 0;
        if (at < 0 || at > V.track.w) at = V.track.w / 2;
        if (!_stricmp(how, "in")) zoom(1.5, at);
        else if (!_stricmp(how, "out")) zoom(1 / 1.5, at);
        else { V.fit = true; V.scroll = 0; }
        V.reveal = true;
        return true;
    }
    case UC_EDIT_FILTERS:
        V.filters = !V.filters;
        ui_vedit_show(true);
        return true;
    case UC_EDIT_CROP: {
        if (argc == 0) { f.crop_w = f.crop_h = f.crop_x = f.crop_y = 0; return set_filters(&f); }
        if (argc < 4) { app_toast("Enter the width, height, left and top."); return false; }
        int pw, ph;
        picture_size(&pw, &ph);
        double cw, ch, cx, cy;
        if (!number_in(argv[0], 0, pw, &cw) || !number_in(argv[1], 0, ph, &ch) || !number_in(argv[2], 0, pw, &cx) ||
            !number_in(argv[3], 0, ph, &cy))
            return false;
        if (cw == 0 && ch == 0) { f.crop_w = f.crop_h = f.crop_x = f.crop_y = 0; return set_filters(&f); }
        if (cw < 2 || ch < 2 || cx + cw > pw || cy + ch > ph) { app_toast("The crop must be inside the picture."); return false; }
        f.crop_w = (int)cw, f.crop_h = (int)ch, f.crop_x = (int)cx, f.crop_y = (int)cy;
        return set_filters(&f);
    }
    case UC_EDIT_ROTATE:
        if (argc == 0) { V.filters = true; return true; }
        f.rotate = atoi(argv[0]);
        return set_filters(&f);
    case UC_EDIT_SPEED:
        if (argc == 0) { V.filters = true; return true; }
        if (!number_in(argv[0], 0.25, 4, &v)) return false;
        f.speed = v;
        return set_filters(&f);
    case UC_EDIT_COLOR: {
        if (argc == 0) { V.filters = true; return true; }
        if (argc < 3) { app_toast("Enter the brightness, contrast and saturation."); return false; }
        double b, c, s;
        if (!number_in(argv[0], -1, 1, &b) || !number_in(argv[1], 0.5, 2, &c) || !number_in(argv[2], 0, 3, &s)) return false;
        f.brightness = b, f.contrast = c, f.saturation = s;
        return set_filters(&f);
    }
    case UC_EDIT_GAIN:
        if (argc == 0) { V.filters = true; return true; }
        if (!number_in(argv[0], -30, 30, &v)) return false;
        f.gain_db = v;
        return set_filters(&f);
    case UC_EDIT_FADE: {
        if (argc == 0) { V.filters = true; return true; }
        double in, out = f.fade_out_s;
        if (!number_in(argv[0], 0, 10, &in) || (argc > 1 && !number_in(argv[1], 0, 10, &out))) return false;
        f.fade_in_s = in, f.fade_out_s = out;
        return set_filters(&f);
    }
    case UC_EDIT_RESET:
        vedit_filters_reset(&f);
        return set_filters(&f);
    case UC_EDIT_EXPORT:
        if (l->nclips == 0) { app_toast("%s", T_NO_CLIPS); return false; }
        stop_playing();
        memset(&X, 0, sizeof X);
        X.check = vedit_copy_check(l);
        X.encode = X.check != VEDIT_COPY_OK;
        X.preset = VEDIT_BALANCED;
        snprintf(X.size_mb, sizeof X.size_mb, "50");
        X.built_for = ~0ull;
        V.sheet = SHEET_EXPORT;
        ui_vedit_show(true);
        return true;
    case UC_EDIT_CLOSE:
        if (ui_vedit_dirty()) {
            V.sheet = SHEET_CLOSE;
            V.then = THEN_CLOSE;
            ui_vedit_show(true);
            return true;
        }
        edit_free();
        return true;
    default:
        return false;
    }
}

/* ---- keys ------------------------------------------------------------------------------------------------------- */

static bool field_focused(void) {
    BareId f = bare_focused();
    if (!f) return false;
    for (int i = 0; i < F_COUNT; i++)
        if (f == BARE_IDI("vedit_f", i)) return true;
    return false;
}

/* The playhead goes to t (on the timeline); the preview follows. */
static void move_playhead(int64_t t) {
    int64_t len = length_us();
    if (t < 0) t = 0;
    if (t > len) t = len;
    stop_playing();
    V.playhead = t;
    V.reveal = true;
}

/* Left and Right: one frame, or one keyframe when "Cut on keyframes" is on. */
static void step(int dir) {
    int c;
    int64_t src;
    if (!at_playhead(&c, &src)) return;
    VeditClip k = V.list->clips[c];
    const VeditSource *s = &V.list->sources[k.source];
    int64_t start = vedit_clip_start(V.list, c), t = V.playhead;
    if (V.list->on_keys && s->keys) {
        int64_t key;
        bool found = vedit_keys_snap(s->keys, dir > 0 ? src + 1 : src - 1, dir > 0 ? VEDIT_SNAP_AFTER : VEDIT_SNAP_BEFORE, &key);
        if (found && key >= k.in_us && key < k.out_us) t = start + (int64_t)((double)(key - k.in_us) / vedit_clip_speed(&k));
        else t = dir > 0 ? start + vedit_clip_len(&k) : (src > k.in_us ? start : start - 1);
        if (dir < 0 && t >= V.playhead) t = V.playhead - 1;
    } else {
        t += dir * vedit_min_clip_us(s);
    }
    move_playhead(t);
}

static void clip_step(int dir) {
    int c;
    int64_t src;
    if (!at_playhead(&c, &src)) { move_playhead(dir > 0 ? length_us() : 0); return; }
    int64_t start = vedit_clip_start(V.list, c);
    if (dir > 0) move_playhead(c + 1 < V.list->nclips ? vedit_clip_start(V.list, c + 1) : length_us());
    else if (V.playhead > start) move_playhead(start);
    else move_playhead(c > 0 ? vedit_clip_start(V.list, c - 1) : 0);
}

bool ui_vedit_keys(void) {
    bool c = bare_key_down(BARE_KEY_CTRL), s = bare_key_down(BARE_KEY_SHIFT), a = bare_key_down(BARE_KEY_ALT);
    if (a || field_focused()) return false;
    Tab *t = active_tab();
    BareId f = bare_focused();
    int id = UC_NONE;
    const char *arg = NULL;
    if (!c && bare_key_pressed(BARE_KEY_SPACE) && (!f || f == timeline_id())) id = UC_EDIT_PLAY;
    else if (!c && !s && bare_key_pressed(BARE_KEY_S)) id = UC_EDIT_SPLIT;
    else if (!c && !s && bare_key_pressed(BARE_KEY_I)) id = UC_EDIT_START;
    else if (!c && !s && bare_key_pressed(BARE_KEY_O)) id = UC_EDIT_END;
    else if (c && !s && bare_key_pressed(BARE_KEY_X)) id = UC_EDIT_CUT;
    else if (c && !s && bare_key_pressed(BARE_KEY_C)) id = UC_EDIT_COPY;
    else if (c && !s && bare_key_pressed(BARE_KEY_V)) id = UC_EDIT_PASTE;
    else if (!c && !s && bare_key_pressed(BARE_KEY_DELETE)) id = UC_EDIT_DELETE;
    else if (c && !s && bare_key_pressed(BARE_KEY_Z)) id = UC_EDIT_UNDO;
    else if (c && !s && bare_key_pressed(BARE_KEY_Y)) id = UC_EDIT_REDO;
    else if (!c && !s && bare_key_pressed(BARE_KEY_K)) id = UC_EDIT_KEYFRAMES;
    else if (!c && !s && bare_key_pressed(BARE_KEY_F)) id = UC_EDIT_FILTERS;
    else if (c && !s && bare_key_pressed(BARE_KEY_E)) id = UC_EDIT_EXPORT;
    else if (c && !s && bare_key_pressed(BARE_KEY_W)) id = UC_EDIT_CLOSE;
    else if (!c && bare_key_pressed(BARE_KEY_EQUALS)) id = UC_EDIT_ZOOM, arg = "in";
    else if (!c && !s && bare_key_pressed(BARE_KEY_MINUS)) id = UC_EDIT_ZOOM, arg = "out";
    else if (!c && !s && bare_key_pressed(BARE_KEY_0)) id = UC_EDIT_ZOOM, arg = "fit";
    if (id != UC_NONE) {
        const char *words[1] = { arg };
        ui_cmd_run(id, t, arg ? words : NULL, arg ? 1 : 0, NULL, 0);
        return true;
    }
    if (V.esc_now && V.filters) { V.filters = false; return true; }
    if (!have_edit()) return false;
    /* keys that move the playhead only */
    if (bare_key_pressed(BARE_KEY_LEFT) || bare_key_pressed(BARE_KEY_RIGHT)) {
        int dir = bare_key_pressed(BARE_KEY_RIGHT) ? 1 : -1;
        if (c) clip_step(dir);
        else if (s) move_playhead(V.playhead + dir * 1000000);
        else step(dir);
        return true;
    }
    if (bare_key_pressed(BARE_KEY_HOME)) { move_playhead(0); return true; }
    if (bare_key_pressed(BARE_KEY_END)) { move_playhead(length_us()); return true; }
    return false;
}

/* ---- drawing: header, notice, preview ---------------------------------------------------------------------------- */

/* The box and the text of a field, as the other fields of the app have them. */
static BareBox field_box(void) {
    return (BareBox){ .padding = 6, .radius = L.liquid ? 10.0f : 4.0f, .color = L.field, .border = 1,
                      .border_color = L.field_border, .focus = { .border_color = L.accent } };
}

static BareTextStyle field_text(void) { return (BareTextStyle){ .font = app.font, .size = 13, .color = L.text }; }

static void small_text(const char *text, BareColor color) {
    bare_text(text, .font = app.font, .size = 12, .color = color, .shadow = L.text_shadow);
}

static void header(void) {
    Tab *t = active_tab();
    char name[300] = "", state[96] = "";
    if (have_edit()) {
        snprintf(name, sizeof name, "%s", V.names[V.list->nclips ? V.list->clips[0].source : 0]);
        char len[32];
        fmt_us(len, sizeof len, length_us());
        int n = V.list->nclips;
        snprintf(state, sizeof state, n == 1 ? "%d clip  \xC2\xB7  %s" : "%d clips  \xC2\xB7  %s", n, len);
    } else {
        snprintf(name, sizeof name, "%s", T_TAB);
    }
    bool ok = have_edit();
    bare_row(.id = BARE_ID("vedit_header"), .width = BARE_GROW, .height = 46, .pad = { 0, 8, 0, 12 }, .gap = 6,
             .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_TOOLBAR, .label = "Video editor" }) {
        ui_icon(IC_VIDEO, 16, L.muted);
        bare_column(.width = BARE_GROW, .gap = 1) {
            bare_text(name, .font = app.font, .size = 14, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                      .ellipsis = true, .shadow = L.text_shadow);
            if (state[0]) small_text(state, L.muted);
        }
        if (ui_button(BARE_ID("ve_add"), IC_ADD, "Add clip", V.open, false).clicked) {
            wchar_t dir[VEDIT_PATH];
            char u8[VEDIT_PATH * 3] = "";
            if (have_edit() && path_parent(V.list->sources[0].path, dir, VEDIT_PATH)) u8_from_w(u8, sizeof u8, dir, -1);
            bare_file_dialog(BARE_ID("ve_add_dialog"), BARE_FILE_OPEN,
                             "Videos:mp4;mkv;mov;m4v;avi;webm;ts;m2ts;mts;wmv;flv;mpg;mpeg", u8[0] ? u8 : NULL);
        }
        if (ui_button(BARE_ID("ve_filters"), V.filters ? IC_CHECK : IC_FILTER_, "Filters", ok, false).clicked)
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

static void preview_area(void) {
    bare_stack(.id = BARE_ID("vedit_preview"), .width = BARE_GROW, .height = BARE_GROW, .clip = true,
               .radius = L.liquid ? 10.0f : 2.0f, .color = BARE_RGB(12, 12, 14), .align = BARE_CENTER,
               .justify = BARE_CENTER, .a11y = { .role = BARE_ROLE_IMAGE, .label = "Preview" }) {
        BareRect r = bare_this().rect;
        if (r.w > 0) V.pv_width = r.w < 700 ? 640 : 960;
        int pc;
        int64_t psrc;
        int ps = at_playhead(&pc, &psrc) ? V.list->clips[pc].source : -1;
        if (!have_edit()) center_text(T_LOADING);
        else if (ps >= 0 && V.hold[ps] == HOLD_GONE) center_text(T_CHANGED);   /* Replace removed the file */
        else if (ps >= 0 && V.hold[ps] == HOLD_REPLACE) {}                     /* Replace holds the file: no frame */
        else if (!vprev_ready()) center_text(T_NO_LIBMPV);
        else if (vprev_failed()) center_text("Couldn't read this video.");
        else {
            int w = 0, h = 0;
            BareImage img = vprev_frame(&w, &h);
            if (img && w > 0 && h > 0 && r.w > 0 && r.h > 0) {
                float sc = r.w / (float)w < r.h / (float)h ? r.w / (float)w : r.h / (float)h;
                bare_box(.width = floorf(w * sc), .height = floorf(h * sc), .image = img);
            }
        }
    }
}

/* ---- drawing: the filter panel ----------------------------------------------------------------------------------- */

static void field_value(int i, char *out, int cap) {
    const VeditFilters *f = shown_filters();
    double v = 0;
    switch (i) {
    case F_CW: v = f->crop_w; break;
    case F_CH: v = f->crop_h; break;
    case F_CX: v = f->crop_x; break;
    case F_CY: v = f->crop_y; break;
    case F_SPEED: v = f->speed; break;
    case F_BRI: v = f->brightness; break;
    case F_CON: v = f->contrast; break;
    case F_SAT: v = f->saturation; break;
    case F_GAIN: v = f->gain_db; break;
    case F_FIN: v = f->fade_in_s; break;
    default: v = f->fade_out_s; break;
    }
    fmt_num(out, cap, v);
}

/* One number field with its label. True when Enter was pressed in it. */
static bool field(int i, const char *label, float width) {
    bool submitted = false;
    bare_column(.width = width, .gap = 3) {
        small_text(label, L.muted);
        BareBox box = field_box();
        BareTextStyle ts = field_text();
        BareState s = bare_input(V.field[i], sizeof V.field[i], .id = BARE_IDI("vedit_f", i), .label = label,
                                 .style = &box, .text_style = &ts, .caret = L.accent, .width = width);
        submitted = s.submitted;
    }
    return submitted;
}

static void section(const char *title) {
    bare_text(title, .font = app.font, .size = 12.5f, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
}

/* The command of a group, with the words of its fields. */
static void apply_group(int g) {
    Tab *t = active_tab();
    const char *w[4];
    int n = 0;
    for (int i = 0; i < F_COUNT; i++)
        if (group_of[i] == g) w[n++] = V.field[i];
    for (int i = 0; i < n; i++)
        if (!w[i][0]) w[i] = "0";
    int id = g == G_CROP ? UC_EDIT_CROP : g == G_SPEED ? UC_EDIT_SPEED : g == G_COLOR ? UC_EDIT_COLOR
           : g == G_GAIN ? UC_EDIT_GAIN : UC_EDIT_FADE;
    if (g == G_CROP && atof(w[0]) == 0 && atof(w[1]) == 0) n = 0;   /* no crop */
    ui_cmd_run(id, t, w, n, NULL, 0);
}

static void filter_panel(void) {
    Tab *t = active_tab();
    BareId f = bare_focused();
    bool focus[G_COUNT] = { 0 }, submit[G_COUNT] = { 0 };
    for (int i = 0; i < F_COUNT; i++)
        if (f && f == BARE_IDI("vedit_f", i)) focus[group_of[i]] = true;
    for (int g = 0; g < G_COUNT; g++) {
        bool left = V.group_was[g] && !focus[g];
        if (!focus[g] && !left)   /* the fields show the filters while no field of the group has the focus */
            for (int i = 0; i < F_COUNT; i++)
                if (group_of[i] == g) field_value(i, V.field[i], (int)sizeof V.field[i]);
    }
    const VeditFilters *fl = shown_filters();
    float half = (PANEL_W - 2 * 14 - 8) / 2;
    float third = (PANEL_W - 2 * 14 - 16) / 3;
    bare_column(.id = BARE_ID("vedit_panel"), .width = PANEL_W, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                .padding = 14, .gap = 10, .radius = L.liquid ? 10.0f : 2.0f, .color = L.card,
                .border = 1, .border_color = L.hairline, .a11y = { .role = BARE_ROLE_GROUP, .label = "Filters" }) {
        ui_edge_panel(UI_EDGE_VEDIT, bare_this().rect, 8);
        section("Crop");
        bare_row(.gap = 8) {
            if (field(F_CW, "Width", half)) submit[G_CROP] = true;
            if (field(F_CH, "Height", half)) submit[G_CROP] = true;
        }
        bare_row(.gap = 8) {
            if (field(F_CX, "Left", half)) submit[G_CROP] = true;
            if (field(F_CY, "Top", half)) submit[G_CROP] = true;
        }
        section("Rotate");
        bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Rotate" }) {
            static const char *const deg[4] = { "0", "90", "180", "270" };
            static const char *const label[4] = { "0\xC2\xB0", "90\xC2\xB0", "180\xC2\xB0", "270\xC2\xB0" };
            for (int i = 0; i < 4; i++) {
                bool on = fl->rotate == i * 90;
                bare_row(.id = BARE_IDI("ve_rot", i), .pad = { 5, 10, 5, 10 }, .radius = L.liquid ? 999.0f : 4.0f,
                         .color = on ? L.accent_soft : BARE_CLEAR, .border = 1, .border_color = on ? L.accent : L.field_border,
                         .hover = { .color = on ? L.accent_soft : L.hover }, .focusable = true,
                         .a11y = { .role = BARE_ROLE_RADIO, .label = label[i], .checked = on, .index = i + 1, .count = 4 },
                         .animate = L.fast) {
                    BareState s = bare_this();
                    if (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER)))) {
                        const char *w[1] = { deg[i] };
                        ui_cmd_run(UC_EDIT_ROTATE, t, w, 1, NULL, 0);
                    }
                    bare_text(label[i], .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true);
                }
            }
        }
        section("Speed");
        if (field(F_SPEED, "Speed", half)) submit[G_SPEED] = true;
        section("Color");
        bare_row(.gap = 8) {
            if (field(F_BRI, "Brightness", third)) submit[G_COLOR] = true;
            if (field(F_CON, "Contrast", third)) submit[G_COLOR] = true;
            if (field(F_SAT, "Saturation", third)) submit[G_COLOR] = true;
        }
        section("Sound");
        bare_row(.gap = 8) {
            if (field(F_GAIN, "Gain", third)) submit[G_GAIN] = true;
            if (field(F_FIN, "Fade in", third)) submit[G_FADE] = true;
            if (field(F_FOUT, "Fade out", third)) submit[G_FADE] = true;
        }
        if (ui_button(BARE_ID("ve_reset"), IC_REFRESH, "Reset filters", vedit_filters_active(fl), false).clicked)
            ui_cmd(UC_EDIT_RESET, t);
        bare_text(T_PANEL_NOTE, .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow);
    }
    for (int g = 0; g < G_COUNT; g++) {
        bool left = V.group_was[g] && !focus[g];
        if (left || submit[g]) apply_group(g);
        V.group_was[g] = focus[g];
    }
}

/* ---- drawing: transport and tools -------------------------------------------------------------------------------- */

static void transport(void) {
    Tab *t = active_tab();
    char pos[32], len[32], time[80];
    fmt_us(pos, sizeof pos, V.playhead);
    fmt_us(len, sizeof len, length_us());
    snprintf(time, sizeof time, "%s / %s", pos, len);
    bool on = V.list->on_keys;
    bare_row(.id = BARE_ID("vedit_transport"), .width = BARE_GROW, .height = 42, .pad = { 0, 8, 0, 8 }, .gap = 10,
             .align = BARE_CENTER) {
        if (ui_button(BARE_ID("ve_play"), V.playing ? IC_PAUSE_ : IC_PLAY, V.playing ? "Pause" : "Play",
                      V.list->nclips > 0, false).clicked)
            ui_cmd(UC_EDIT_PLAY, t);
        bare_text(time, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
        bare_box(.width = BARE_GROW);
        int pc = scan_percent();
        if (pc >= 0) {
            char scan[80];
            snprintf(scan, sizeof scan, "Reading the keyframes: %d%%", pc);
            small_text(scan, L.muted);
        }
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

static void tools(void) {
    Tab *t = active_tab();
    VeditList *l = V.list;
    bool any = l->nclips > 0, sel = clip_at(V.sel) != NULL;
    bare_row(.id = BARE_ID("vedit_tools"), .width = BARE_GROW, .height = 42, .pad = { 0, 8, 0, 8 }, .gap = 4,
             .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_TOOLBAR, .label = "Video editor tools" }) {
        if (ui_button(BARE_ID("ve_split"), IC_CUT, "Split", any, false).clicked) ui_cmd(UC_EDIT_SPLIT, t);
        if (ui_button(BARE_ID("ve_start"), IC_BACK, "Set start", any, false).clicked) ui_cmd(UC_EDIT_START, t);
        if (ui_button(BARE_ID("ve_end"), IC_FORWARD, "Set end", any, false).clicked) ui_cmd(UC_EDIT_END, t);
        bare_box(.width = 1, .height = 22, .color = L.hairline);
        if (ui_button(BARE_ID("ve_cut"), IC_CUT, "Cut", sel, false).clicked) ui_cmd(UC_EDIT_CUT, t);
        if (ui_button(BARE_ID("ve_copy"), IC_COPY, "Copy", sel, false).clicked) ui_cmd(UC_EDIT_COPY, t);
        if (ui_button(BARE_ID("ve_paste"), IC_PASTE, "Paste", l->nclipboard > 0, false).clicked) ui_cmd(UC_EDIT_PASTE, t);
        if (ui_button(BARE_ID("ve_delete"), IC_DELETE, "Delete", sel, false).clicked) ui_cmd(UC_EDIT_DELETE, t);
        bare_box(.width = 1, .height = 22, .color = L.hairline);
        if (ui_button(BARE_ID("ve_undo"), IC_BACK, "Undo", true, false).clicked) ui_cmd(UC_EDIT_UNDO, t);
        if (ui_button(BARE_ID("ve_redo"), IC_FORWARD, "Redo", true, false).clicked) ui_cmd(UC_EDIT_REDO, t);
    }
}

/* ---- drawing: the timeline --------------------------------------------------------------------------------------- */

/* The index of the first key with a PTS at or after t. */
static int key_index(VeditKeys *k, int64_t t) {
    int lo = 0, hi = vedit_keys_count(k);
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        VeditKey key;
        if (!vedit_keys_get(k, mid, &key)) break;
        if (key.pts_us < t) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

/* The clip edge under the mouse x (track coordinates): the clip and which edge, or -1. */
static int edge_at(double x, VeditEdge *which) {
    VeditList *l = V.list;
    int64_t at = 0;
    for (int i = 0; i < l->nclips; i++) {
        int64_t len = vedit_clip_len(&l->clips[i]);
        double x0 = TRACK_PAD + at / 1e6 * V.pps - V.scroll, x1 = x0 + len / 1e6 * V.pps;
        if (x1 - x0 >= 3 * EDGE_PX) {   /* a clip too narrow for a drag gives no edge */
            if (fabs(x - x0) <= EDGE_PX && x >= x0) { *which = VEDIT_EDGE_START; return i; }
            if (fabs(x - x1) <= EDGE_PX && x <= x1) { *which = VEDIT_EDGE_END; return i; }
        }
        at += len;
    }
    return -1;
}

static int64_t time_at(double x) {
    double t = (x - TRACK_PAD + V.scroll) / V.pps * 1e6;
    int64_t len = length_us();
    if (t < 0) t = 0;
    if (t > (double)len) t = (double)len;
    return (int64_t)t;
}

/* The mouse on the timeline: a click moves the playhead and selects the clip, a drag scrubs, a drag of a clip edge
 * trims the clip (one undo step), the wheel scrolls and Ctrl+wheel zooms. */
static void timeline_input(BareState st) {
    VeditList *l = V.list;
    BareVec2 m = bare_mouse();
    double x = m.x - st.rect.x;
    bool inside = m.x >= st.rect.x && m.x < st.rect.x + st.rect.w && m.y >= st.rect.y && m.y < st.rect.y + st.rect.h;
    if (inside) {
        BareVec2 wh = bare_wheel();
        if (bare_key_down(BARE_KEY_CTRL) && wh.y != 0) zoom(pow(1.25, -wh.y / 100.0), x);
        else if (wh.x != 0 || wh.y != 0) V.scroll += wh.x != 0 ? wh.x : wh.y;
    }
    if (st.pressed) {
        int64_t t = time_at(x);
        if (V.drag == DRAG_NONE) {
            VeditEdge which;
            int c = edge_at(x, &which);
            stop_playing();
            if (c >= 0) {
                V.drag = DRAG_EDGE;
                V.drag_clip = c;
                V.drag_edge = which;
                V.drag_at_us = t;
                V.drag_orig_us = which == VEDIT_EDGE_START ? l->clips[c].in_us : l->clips[c].out_us;
                V.sel = c;
                vedit_group_begin(l);
            } else {
                V.drag = DRAG_SCRUB;
                V.playhead = t;
                int ci;
                int64_t src;
                if (vedit_at(l, t, &ci, &src)) V.sel = ci;
            }
        } else if (V.drag == DRAG_SCRUB) {
            V.playhead = t;
        } else if (V.drag_clip < l->nclips) {
            vedit_trim_edge(l, V.drag_clip, V.drag_edge, V.drag_orig_us + (int64_t)((double)(t - V.drag_at_us) * vedit_clip_speed(&l->clips[V.drag_clip])));
            after_change();
        }
    } else if (V.drag != DRAG_NONE) {
        if (V.drag == DRAG_EDGE) vedit_group_end(l);
        V.drag = DRAG_NONE;
        after_change();
    }
    float v;
    if (bare_a11y_value(timeline_id(), &v)) move_playhead((int64_t)(v * 1e6));
}

static void clip_box(int i, double x0, double w, float h, int thumb_source) {
    VeditList *l = V.list;
    VeditClip c = l->clips[i];
    const VeditSource *s = &l->sources[c.source];
    bool sel = i == V.sel;
    char start[32], len[32], label[400];
    fmt_us(start, sizeof start, vedit_clip_start(l, i));
    fmt_us(len, sizeof len, vedit_clip_len(&c));
    snprintf(label, sizeof label, "Clip %d of %d, %s, starts at %s, %s", i + 1, l->nclips, V.names[c.source], start, len);
    float bw = (float)(w > 2 ? w : 2);
    bare_stack(.id = BARE_IDI("vedit_clip", i), .position = BARE_ABSOLUTE, .x = (float)x0, .y = 14, .width = bw,
               .height = h, .radius = 5, .clip = true, .color = L.dark ? BARE_RGB(52, 58, 72) : BARE_RGB(196, 206, 224),
               .passthrough = true, .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = label, .selected = sel,
                                               .index = i + 1, .count = l->nclips }) {
        double tw = 0;
        if (c.source == thumb_source && s->width > 0 && s->height > 0) {
            int r = ((s->rotation % 360) + 360) % 360;
            double aspect = (r == 90 || r == 270) ? (double)s->height / s->width : (double)s->width / s->height;
            tw = h * aspect;
        }
        if (tw >= 8) {   /* the frames of thumbs (the source under the playhead) */
            double view = V.track.w;
            for (int j = 0; j * tw < w && j < 400; j++) {
                double tx = x0 + j * tw;
                if (tx + tw < 0 || tx > view) continue;
                double mid = (j * tw + tw / 2) / V.pps * 1e6 * vedit_clip_speed(&c) + (double)c.in_us;
                if (mid >= (double)c.out_us) mid = (double)c.out_us - 1;
                double frac = s->duration_us > 0 ? (mid - (double)s->start_us) / (double)s->duration_us : 0;
                BareImage img = thumbs_at(frac);
                bare_box(.position = BARE_ABSOLUTE, .x = (float)(j * tw), .y = 0, .width = (float)tw + 1, .height = h,
                         .image = img, .image_fit = BARE_FIT_COVER, .passthrough = true);
            }
        }
        if (tw < 8 && w > 40)
            bare_text(V.names[c.source], .font = app.font, .size = 11.5f, .color = L.text, .nowrap = true,
                      .ellipsis = true, .position = BARE_ABSOLUTE, .x = 6, .y = 6);
        bare_box(.position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW, .radius = 5,
                 .border = sel ? 2.0f : 1.0f, .border_color = sel ? L.accent : L.hairline, .passthrough = true);
    }
}

static void key_ticks(int i, double x0, double w, float y) {
    VeditList *l = V.list;
    VeditClip c = l->clips[i];
    VeditKeys *k = l->sources[c.source].keys;
    if (!k) return;
    int a = key_index(k, c.in_us), b = key_index(k, c.out_us);
    if (b <= a || w / (b - a) < 6) return;   /* ticks 6 pixels apart or more */
    double view = V.track.w;
    for (int j = a; j < b; j++) {
        VeditKey key;
        if (!vedit_keys_get(k, j, &key)) break;
        double x = x0 + (key.pts_us - c.in_us) / 1e6 * V.pps / vedit_clip_speed(&c);
        if (x < 0) continue;
        if (x > view) break;
        bare_box(.position = BARE_ABSOLUTE, .x = (float)x, .y = y, .width = 1, .height = 7, .color = L.muted,
                 .passthrough = true);
    }
}

static void timeline(void) {
    VeditList *l = V.list;
    int64_t len = vedit_length(l);
    double len_s = len / 1e6;
    char pos[32], total[32], value[96];
    fmt_us(pos, sizeof pos, V.playhead);
    fmt_us(total, sizeof total, len);
    snprintf(value, sizeof value, "%s of %s", pos, total);
    /* the source under the playhead gets the frames of thumbs (it holds one file) */
    int thumb_source = -1, pc;
    int64_t psrc;
    if (vprev_ready() && vedit_at(l, V.playhead < len ? V.playhead : len, &pc, &psrc) &&
        !src_off(l->clips[pc].source)) {
        thumb_source = l->clips[pc].source;
        char u8[VEDIT_PATH * 3];
        u8_from_w(u8, sizeof u8, l->sources[thumb_source].path, -1);
        thumbs_open(u8);   /* each frame: the tiles of ui_files.c can open another file */
        V.thumbs_on = true;
    }
    float w = V.track.w;
    if (w > 0) {
        double fit = len_s > 0 ? (w - 2 * TRACK_PAD) / len_s : 50;
        if (V.fit || V.pps <= 0 || V.pps < fit) { V.pps = fit; V.fit = true; }
        double content = len_s * V.pps + 2 * TRACK_PAD;
        if (V.reveal) {
            double px = TRACK_PAD + V.playhead / 1e6 * V.pps - V.scroll;
            if (px < TRACK_PAD) V.scroll += px - TRACK_PAD;
            else if (px > w - TRACK_PAD) V.scroll += px - (w - TRACK_PAD);
        }
        if (V.scroll > content - w) V.scroll = content - w;
        if (V.scroll < 0) V.scroll = 0;
    }
    if (V.pps <= 0) V.pps = 50;
    V.reveal = false;
    VeditEdge hover_edge;
    BareVec2 m = bare_mouse();
    bool near_edge = V.drag == DRAG_EDGE ||
                     (m.y >= V.track.y && m.y < V.track.y + V.track.h && edge_at(m.x - V.track.x, &hover_edge) >= 0);
    float h = TIMELINE_H;
    bare_column(.width = BARE_GROW, .pad = { 2, 8, 8, 8 }) {
        bare_stack(.id = timeline_id(), .width = BARE_GROW, .height = h, .clip = true, .radius = L.liquid ? 10.0f : 3.0f,
                   .color = L.dark ? BARE_RGB(24, 26, 32) : BARE_RGB(232, 235, 241), .border = 1,
                   .border_color = L.hairline, .focusable = true, .focus = { .border_color = L.accent },
                   .cursor = near_edge ? BARE_CURSOR_RESIZE_EW : BARE_CURSOR_DEFAULT,
                   .a11y = { .role = BARE_ROLE_SLIDER, .label = "Timeline", .value = value, .now = (float)(V.playhead / 1e6),
                             .min = 0, .max = (float)len_s, .help = "Left and Right move the playhead. S splits the clip." }) {
            BareState st = bare_this();
            V.track = st.rect;
            timeline_input(st);
            int64_t at = 0;
            for (int i = 0; i < l->nclips; i++) {
                int64_t clen = vedit_clip_len(&l->clips[i]);
                double x0 = TRACK_PAD + at / 1e6 * V.pps - V.scroll, cw = clen / 1e6 * V.pps;
                clip_box(i, x0, cw, h - 30, thumb_source);
                if (x0 + cw >= 0 && x0 <= V.track.w) key_ticks(i, x0, cw, h - 12);
                at += clen;
            }
            double px = TRACK_PAD + V.playhead / 1e6 * V.pps - V.scroll;
            bare_box(.position = BARE_ABSOLUTE, .x = (float)px - 1, .y = 0, .width = 2, .height = h, .color = L.accent,
                     .passthrough = true);
            bare_box(.position = BARE_ABSOLUTE, .x = (float)px - 5, .y = 0, .width = 10, .height = 8, .radius = 3,
                     .color = L.accent, .passthrough = true);
        }
    }
}

/* ---- the workspace ----------------------------------------------------------------------------------------------- */

static void empty_body(void) {
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 12,
                .padding = 24) {
        ui_icon(IC_VIDEO, 30, L.faint);
        bare_text(V.open ? T_LOADING : T_EMPTY, .font = app.font, .size = L.font, .color = L.muted, .align = BARE_CENTER,
                  .shadow = L.text_shadow);
    }
}

static void workspace_body(void) {
    if (V.focus_next > 0 && have_edit()) {   /* before the timeline is declared, as F6 does it */
        bare_focus(timeline_id());
        V.focus_next--;
    }
    header();
    vx_strip();   /* the progress of the export, while one runs or waits */
    notice();
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    if (!have_edit()) {
        empty_body();
    } else {
        bare_row(.width = BARE_GROW, .height = BARE_GROW, .gap = 8, .pad = { 8, 8, 0, 8 }) {
            preview_area();
            if (V.filters) filter_panel();
        }
        transport();
        tools();
        timeline();
        preview_sync(V.drag != DRAG_SCRUB);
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

/* ---- the sheets -------------------------------------------------------------------------------------------------- */

bool ui_vedit_sheet_open(void) { return V.sheet != SHEET_NONE; }

/* NULL when the name is good. Otherwise the message for the sheet. */
static const char *bad_name(const char *s) {
    static const char *const reserved[] = { "con", "prn", "aux", "nul" };
    if (!s[0]) return PLAT_ROOT_LEN == 1 ? "Enter a name without the character /" : "A name can't have these characters: \\ / : * ? \" < > |";
    for (const char *p = s; *p; p++)
        if (strchr(PLAT_NAME_BAD, *p)) return PLAT_ROOT_LEN == 1 ? "A name can't have the character /" : "A name can't have these characters: \\ / : * ? \" < > |";
    bool any_name = PLAT_ROOT_LEN == 1;      /* Linux has no names of devices */
    if (any_name) return NULL;
    /* The stem is the text before the first dot. Windows does not allow a device name as a stem. */
    size_t stem = strcspn(s, ".");
    while (stem > 0 && s[stem - 1] == ' ') stem--;
    for (size_t i = 0; i < sizeof reserved / sizeof *reserved; i++)
        if (stem == 3 && !_strnicmp(s, reserved[i], 3)) return W_OS " doesn't allow this name. Use another name.";
    if (stem == 4 && (!_strnicmp(s, "com", 3) || !_strnicmp(s, "lpt", 3)) && s[3] >= '1' && s[3] <= '9')
        return W_OS " doesn't allow this name. Use another name.";
    /* The extension and a number can go after the name: keep room for them in the 255 units of a leaf. */
    int units = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if ((*p & 0xC0) == 0x80) continue;
        units += *p >= 0xF0 ? 2 : 1;
    }
    if (units > 240) return "The name is too long. Use 240 characters or fewer.";
    return NULL;
}

/* The source of all clips (Replace needs one source). */
static int replace_source(void) { return V.list->nclips ? V.list->clips[0].source : 0; }

/* The options of the sheet as VeditOptions. name: the buffer for the typed name, or NULL for a free name. folder:
 * the buffer for the folder of a Replace (the folder of the source). With Replace the plan takes a free "(edited)"
 * name in that folder: the export uses it when the original can not go to the Recycle Bin. */
static VeditOptions sheet_options(wchar_t *name, int cap, wchar_t *folder, int fcap) {
    VeditOptions o = { 0 };
    o.encode = X.encode;
    o.preset = (VeditPreset)X.preset;
    o.size_mb = atoi(X.size_mb);
    if (o.size_mb < 1) o.size_mb = 1;
    o.codec = (VeditCodec)X.codec;
    o.no_hardware = X.no_gpu;
    if (X.replace) {
        if (folder && path_parent(V.list->sources[replace_source()].path, folder, fcap)) o.folder = folder;
        return o;
    }
    if (name && X.name_edited && X.name[0]) {
        w_from_u8(name, cap, X.name, -1);
        o.name = name;
    }
    return o;
}

/* FNV-1a (nit a): the estimate is made again when a hash changes. */
#define FNV_START 14695981039346656037ull
static uint64_t fnv(uint64_t h, const void *data, size_t n) {
    const unsigned char *b = data;
    for (size_t i = 0; i < n; i++) {
        h ^= b[i];
        h *= 1099511628211ull;
    }
    return h;
}

/* The name, the folder, the estimate and the checks, again when the options, the typed name or the keyframes
 * change. A change of the keyframes only (a scan runs) makes the estimate again 4 times in a second at most. */
static void sheet_estimate(void) {
    VeditList *l = V.list;
    uint64_t key = FNV_START, scan = FNV_START;
    int size = atoi(X.size_mb);
    key = fnv(key, &X.encode, sizeof X.encode);
    key = fnv(key, &X.replace, sizeof X.replace);
    key = fnv(key, &X.preset, sizeof X.preset);
    key = fnv(key, &size, sizeof size);
    key = fnv(key, &X.codec, sizeof X.codec);
    key = fnv(key, &X.no_gpu, sizeof X.no_gpu);
    key = fnv(key, &V.caps.hw_tested, sizeof V.caps.hw_tested);
    key = fnv(key, &X.name_edited, sizeof X.name_edited);
    if (X.name_edited) key = fnv(key, X.name, strlen(X.name));
    key = fnv(key, &l->changes, sizeof l->changes);
    key = fnv(key, &l->on_keys, sizeof l->on_keys);
    for (int i = 0; i < l->nsources; i++) {
        int n = vedit_keys_count(l->sources[i].keys);
        bool done = vedit_keys_is_done(l->sources[i].keys);
        scan = fnv(scan, &n, sizeof n);
        scan = fnv(scan, &done, sizeof done);
    }
    if (key == X.built_for && scan == X.built_scan) return;
    if (key == X.built_for && bare_time() - X.built_at < 0.25) { bare_wake_in(0.25f); return; }
    X.built_for = key;
    X.built_scan = scan;
    X.built_at = bare_time();
    X.check = vedit_copy_check(l);
    if (X.check != VEDIT_COPY_OK) X.encode = true;
    X.replace_check = vedit_replace_check(l, X.encode);
    if (X.replace_check != VEDIT_REPLACE_OK) X.replace = false;
    /* A format with no encoder (HEVC with no card, or with Processor) goes back to H.264. While the cards are
     * tested, HEVC stays: the test can find an encoder. */
    VeditEnc pick[2];
    bool testing = V.caps_ok && !V.caps.hw_tested && !X.no_gpu;
    if (V.caps_ok && !testing && X.codec != VEDIT_H264 &&
        vedit_pick_encoders(&V.caps, (VeditCodec)X.codec, !X.no_gpu, pick, 2) == 0)
        X.codec = VEDIT_H264;
    VeditPlan *p = vedit_plan_new();
    if (!p) return;
    wchar_t name[512], folder[VEDIT_PATH];
    VeditOptions o = sheet_options(name, 512, folder, VEDIT_PATH);   /* the typed name too (nit b) */
    char err[300];
    X.ext_note[0] = 0;
    if (vedit_plan_build(l, &o, V.caps_ok ? &V.caps : NULL, V.ffmpeg, p, err, (int)sizeof err)) {
        if (!X.name_edited && !X.replace) u8_from_w(X.name, sizeof X.name, path_leaf(p->final_path), -1);
        wchar_t dir[VEDIT_PATH];
        if (path_parent(p->final_path, dir, VEDIT_PATH)) u8_from_w(X.folder, sizeof X.folder, dir, -1);
        char sz[32];
        fmt_size(sz, sizeof sz, p->estimated_bytes);
        snprintf(X.estimate, sizeof X.estimate, "About %s", sz);
        if (p->ext_changed && !X.replace) {
            const wchar_t *leaf = path_leaf(p->final_path), *dot = wcsrchr(leaf, L'.');
            char ext[32];
            u8_from_w(ext, sizeof ext, dot ? dot : L"", -1);
            snprintf(X.ext_note, sizeof X.ext_note, "The name ends in %s, because the video format needs it.", ext);
        }
        X.err[0] = 0;
        X.enc_note[0] = 0;
        if (!p->copy && p->nsteps) {
            char enc[96];
            vx_enc_text(p->steps[0].enc, enc, sizeof enc);
            if (testing) snprintf(X.enc_note, sizeof X.enc_note, "Encoder: %s. Testing the graphics card\xE2\x80\xA6",
                                  enc);
            else if (p->steps[0].alt) {
                const VeditEncInfo *next = vedit_enc_info(p->steps[0].alt->enc);
                snprintf(X.enc_note, sizeof X.enc_note, "Encoder: %s. If it fails, %s takes over.", enc,
                         next ? next->label : "the next encoder");
            } else snprintf(X.enc_note, sizeof X.enc_note, "Encoder: %s.", enc);
        }
        vedit_plan_free(p);
    } else {
        /* HEVC or AV1 while the cards are tested: the test can still find an encoder. */
        if (testing && X.encode && X.codec != VEDIT_H264)
            snprintf(X.err, sizeof X.err, "The graphics card test is still running. Try again in a moment.");
        else snprintf(X.err, sizeof X.err, "%s", err);
        X.estimate[0] = 0;
        X.enc_note[0] = 0;
    }
    free(p);
}

/* Export: the plan goes to the queue (ui_vedit_export.c) and the sheet closes at once. */
static void export_start(void) {
    const char *name_err = X.replace ? NULL : bad_name(X.name);
    if (name_err) {
        snprintf(X.err, sizeof X.err, "%s", name_err);
        return;
    }
    wchar_t name[512], folder[VEDIT_PATH];
    VeditOptions o = sheet_options(name, 512, folder, VEDIT_PATH);
    VeditPlan *p = vedit_plan_new();
    if (!p) { app_toast("There isn't enough memory."); return; }
    char err[300];
    if (!vedit_plan_build(V.list, &o, V.caps_ok ? &V.caps : NULL, V.ffmpeg, p, err, (int)sizeof err)) {
        snprintf(X.err, sizeof X.err, "%s", err);
        free(p);
        return;
    }
    if (!vx_enqueue(p, X.replace, V.ffprobe)) {   /* the queue is full: the message tells it */
        vedit_plan_free(p);
        free(p);
        return;
    }
    V.saved = false;
    X.err[0] = 0;
    V.sheet = SHEET_NONE;
    V.focus_next = 3;
}

/* A choice chip; true when it was chosen. */
static bool chip(BareId id, const char *label, bool on, bool enabled, int index, int count, const char *help) {
    bool hit = false;
    bare_row(.id = id, .pad = { 6, 12, 6, 12 }, .gap = 6, .align = BARE_CENTER, .radius = L.liquid ? 999.0f : 4.0f,
             .color = on ? L.accent_soft : BARE_CLEAR, .border = 1, .border_color = on ? L.accent : L.field_border,
             .hover = { .color = enabled ? (on ? L.accent_soft : L.hover) : BARE_CLEAR }, .focusable = enabled,
             .opacity = enabled ? 1.0f : 0.45f,
             .a11y = { .role = BARE_ROLE_RADIO, .label = label, .checked = on, .disabled = !enabled, .index = index,
                       .count = count, .help = help },
             .animate = L.fast) {
        BareState s = bare_this();
        hit = enabled && (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER))));
        if (on) ui_icon(IC_CHECK, 11, L.accent);
        bare_text(label, .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true);
    }
    return hit;
}

static void export_sheet(void) {
    sheet_estimate();
    int pressed = 0;   /* 1 Export, 2 Cancel */
    if (V.esc_now) pressed = 2;
    bare_stack(.id = BARE_ID("vedit_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Export video" }, .align = BARE_CENTER,
               .justify = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("vedit_sheet"), .width = 520, .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            bare_text("Export video", .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text,
                      .shadow = L.text_shadow);
            bool copy_ok = X.check == VEDIT_COPY_OK;
            const char *why = copy_ok ? NULL : vedit_copy_check_text(X.check);
            bare_row(.gap = 8, .a11y = { .role = BARE_ROLE_GROUP, .label = "How" }) {
                if (chip(BARE_ID("ve_how_copy"), "Copy (no quality loss)", !X.encode, copy_ok, 1, 2, why)) {
                    X.encode = false;
                    if (!X.name_edited) X.built_for = ~0ull;
                }
                if (chip(BARE_ID("ve_how_encode"), "Encode again", X.encode, true, 2, 2, NULL)) X.encode = true;
            }
            if (why && why[0]) bare_text(why, .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow);
            if (X.encode) {
                static const char *const presets[4] = { "High quality", "Balanced", "Small file", "Fit a size" };
                bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Quality" }) {
                    for (int i = 0; i < 4; i++)
                        if (chip(BARE_IDI("ve_preset", i), presets[i], X.preset == i, true, i + 1, 4, NULL)) X.preset = i;
                }
                /* Format and encoder (docs/notes/video-editor.md, section "Hardware export") */
                bool testing = V.caps_ok && !V.caps.hw_tested;
                static const char *const formats[VEDIT_CODECS] = { "H.264", "HEVC", "AV1" };
                bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Format" }) {
                    for (int i = 0; i < VEDIT_CODECS; i++) {
                        VeditEnc pk[2];
                        bool can = !V.caps_ok || vedit_pick_encoders(&V.caps, (VeditCodec)i, !X.no_gpu, pk, 2) > 0 ||
                                   (testing && !X.no_gpu);
                        const char *help = can ? NULL : X.no_gpu ? "The processor has no encoder for this format."
                                                                 : W_PC " has no encoder for this format.";
                        if (chip(BARE_IDI("ve_codec", i), formats[i], X.codec == i, can, i + 1, VEDIT_CODECS, help))
                            X.codec = i;
                    }
                }
                VeditEnc hw[2];
                bool gpu_ok = V.caps_ok && V.caps.hw_tested &&
                              vedit_pick_encoders(&V.caps, (VeditCodec)X.codec, true, hw, 1) == 1 && vedit_enc_hardware(hw[0]);
                const char *gpu_why = gpu_ok ? NULL : testing ? "Testing the graphics card\xE2\x80\xA6"
                                                              : "This PC has no graphics card that can encode this format.";
                bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Encoder" }) {
                    if (chip(BARE_ID("ve_gpu_on"), "Graphics card", !X.no_gpu && gpu_ok, gpu_ok, 1, 2, gpu_why))
                        X.no_gpu = false;
                    if (chip(BARE_ID("ve_gpu_off"), "Processor", X.no_gpu || !gpu_ok, true, 2, 2, NULL)) X.no_gpu = true;
                }
                if (X.enc_note[0]) small_text(X.enc_note, L.muted);
                if (X.preset == VEDIT_SIZE) {
                    bare_column(.gap = 3) {
                        small_text("Size (MB)", L.muted);
                        BareBox box = field_box();
                        BareTextStyle ts = field_text();
                        bare_input(X.size_mb, sizeof X.size_mb, .id = BARE_ID("ve_size"), .label = "Size (MB)",
                                   .style = &box, .text_style = &ts, .caret = L.accent, .width = 120);
                    }
                }
            }
            /* Where: a new file, or in place of the original (docs/plans/m13-export.md, section 2.6) */
            bool replace_ok = X.replace_check == VEDIT_REPLACE_OK;
            const char *rwhy = replace_ok ? NULL : vedit_replace_check_text(X.replace_check);
            bare_row(.gap = 8, .a11y = { .role = BARE_ROLE_GROUP, .label = "Where" }) {
                if (chip(BARE_ID("ve_where_new"), "Save as a new file", !X.replace, true, 1, 2, NULL)) X.replace = false;
                if (chip(BARE_ID("ve_where_replace"), "Replace the original", X.replace, replace_ok, 2, 2, rwhy))
                    X.replace = true;
            }
            if (rwhy && rwhy[0]) bare_text(rwhy, .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow);
            bare_column(.width = BARE_GROW, .gap = 3) {
                small_text("Name", L.muted);
                BareBox box = field_box();
                if (X.replace) {   /* the name of the original; it can not be changed */
                    char orig[256];
                    u8_from_w(orig, sizeof orig, path_leaf(V.list->sources[replace_source()].path), -1);
                    bare_row(.width = 476, .padding = box.padding, .radius = box.radius, .color = L.field, .border = 1,
                             .border_color = L.field_border, .opacity = 0.7f,
                             .a11y = { .role = BARE_ROLE_TEXT, .label = "Name", .value = orig }) {
                        bare_text(orig, .font = app.font, .size = 13, .color = L.text, .nowrap = true, .ellipsis = true);
                    }
                } else {
                    BareTextStyle ts = field_text();
                    BareState s = bare_input(X.name, sizeof X.name, .id = BARE_ID("ve_name"), .label = "Name",
                                             .style = &box, .text_style = &ts, .caret = L.accent, .width = 476);
                    if (s.changed) X.name_edited = true;
                    if (s.submitted) pressed = 1;
                }
            }
            if (X.ext_note[0]) small_text(X.ext_note, L.muted);
            char folder[NAME_MAX_U8 + 16];
            snprintf(folder, sizeof folder, "Folder: %s", X.folder);
            bare_text(folder, .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow, .nowrap = true,
                      .ellipsis = true);
            if (X.estimate[0]) small_text(X.estimate, L.muted);
            small_text(X.replace ? T_REPLACE_NOTE : T_ORIGINAL, L.text);
            if (X.err[0]) bare_text(X.err, .font = app.font, .size = 12, .color = L.danger, .shadow = L.text_shadow);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (ui_button(BARE_ID("ve_cancel"), 0, "Cancel", true, false).clicked) pressed = 2;
                if (ui_button(BARE_ID("ve_go"), 0, "Export", true, true).clicked) pressed = 1;
            }
        }
    }
    if (pressed == 1) export_start();
    else if (pressed == 2) { V.sheet = SHEET_NONE; V.focus_next = 3; }
}

/* "Stop the export?": the window closes while exports run or wait. */
static void stop_sheet(void) {
    int pressed = 0;   /* 1 Stop and close, 2 Keep exporting */
    if (V.esc_now) pressed = 2;
    bare_stack(.id = BARE_ID("vedit_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = T_STOP_TITLE }, .align = BARE_CENTER,
               .justify = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("vedit_stop_sheet"), .width = 460, .padding = 22, .gap = 14,
                    .radius = L.liquid ? 26.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                    .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge,
                    .shadow = L.float_shadow, .animate = L.ui) {
            ui_icon(IC_WARN, 20, L.accent);
            bare_text(T_STOP_TITLE, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text,
                      .shadow = L.text_shadow);
            bare_text(T_STOP_BODY, .font = app.font, .size = L.font, .color = L.muted, .shadow = L.text_shadow);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (ui_button(BARE_ID("ve_keep_export"), 0, "Keep exporting", true, true).clicked) pressed = 2;
                if (ui_button(BARE_ID("ve_stop_close"), 0, "Stop and close", true, false).clicked) pressed = 1;
            }
        }
    }
    if (!pressed) return;
    V.sheet = SHEET_NONE;
    if (pressed == 2) return;
    if (vx_busy()) vx_stop(true);   /* the window closes; ui_vedit_quit joins the export and its clean-up */
    window_close_edit();
}

static void close_sheet(void) {
    int pressed = 0;   /* 1 Close editor, 2 Keep editing */
    if (V.esc_now) pressed = 2;
    bare_stack(.id = BARE_ID("vedit_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Close the video editor?" }, .align = BARE_CENTER,
               .justify = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("vedit_close_sheet"), .width = 460, .padding = 22, .gap = 14,
                    .radius = L.liquid ? 26.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                    .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge,
                    .shadow = L.float_shadow, .animate = L.ui) {
            ui_icon(IC_WARN, 20, L.accent);
            bare_text("Close the video editor?", .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text,
                      .shadow = L.text_shadow);
            bare_text("The edit is not saved. The video files don't change.", .font = app.font, .size = L.font,
                      .color = L.muted, .shadow = L.text_shadow);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (ui_button(BARE_ID("ve_keep"), 0, "Keep editing", true, false).clicked) pressed = 2;
                if (ui_button(BARE_ID("ve_close_go"), 0, "Close editor", true, true).clicked) pressed = 1;
            }
        }
    }
    if (!pressed) return;
    int then = V.then;
    V.sheet = SHEET_NONE;
    V.then = THEN_NONE;
    if (pressed == 2) { V.focus_next = 3; return; }
    edit_free();
    if (then == THEN_OPEN) edit_start(V.then_path);
    else if (then == THEN_WINDOW) ui_coder_window_close();   /* the documents of the code editor ask next */
}

void ui_vedit_sheet(void) {
    if (V.sheet == SHEET_EXPORT && have_edit()) export_sheet();
    else if (V.sheet == SHEET_CLOSE) close_sheet();
    else if (V.sheet == SHEET_STOP) stop_sheet();
    else V.sheet = SHEET_NONE;
}
