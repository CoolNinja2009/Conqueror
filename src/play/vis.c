/* vis.c: see vis.h. The controller of the visualiser (docs/plans/m4-audio-visualiser.md, decisions 1 to 8 and 12,
 * section 2.4).
 *
 * Each frame of an active visualiser:
 *   1. The clock: mpv's audio-pts (time-pos when it is not available) through VisClock (vis_dsp.h).
 *   2. The feed (vis_feed.h) gets the position and gives the window of samples around it.
 *   3. vis_analyse with the number of bands of the style, then the renderer (vis_draw.h).
 *   4. bare_continuous only while the window shows and the picture moves. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "covergen_ui.h"
#include "covers.h"
#include "queue.h"
#include "opts.h"
#include "ui.h"
#include "vis.h"
#include "vis_draw.h"
#include "vis_export.h"
#include "vis_dsp.h"
#include "store.h"
#include "vis_custom.h"
#include "vis_face.h"
#include "vis_feed.h"
#include "vis_list.h"
#include "vis_swarm.h"
#include "../plat/plat.h"

#define FILE_CAP VIS_FILE_CAP
#define COVER_MAX VIS_COVER_MAX
#define IDLE_AFTER 1.0         /* seconds of pause before the idle animation */
#define ONLINE_AFTER 0.3       /* seconds after a load before the cover art search reads the tags */

static struct {
    VisOpts opt;
    PlatChar conf[PLAT_PATH_MAX];
    bool have_conf;
    VisFeed *feed;
    bool ffmpeg_found;

    bool audio_only;           /* from the last track list that was not empty */
    bool active;               /* the visualiser shows: direct mode */
    int load_id;               /* MPV_EVENT_FILE_LOADED count */
    bool feed_open;            /* the feed has a source (or was told that there is none) */
    int feed_id;               /* the load_id of the file in the feed */
    int64_t feed_aid;          /* the audio track in the feed */
    bool feed_local;           /* the feed has a local file */
    PlatChar file[FILE_CAP];
    int stream;

    VisClock clock;
    VisAnalyser an;
    VisAudio audio;
    float samples[VIS_FFT_N], wide[VIS_WIDE_N];
    int real_wide;
    int real;                  /* real samples in the last window */
    double paused_at;          /* when the pause started (0: playing) */
    bool animations;
    double animations_at;

    int cover_id, cover_tries; /* for which load, and how many times screenshot-raw was tried */
    BareImage cover;
    unsigned char *rgba;
    int width, height;
    VisCoverColours colours;
    bool cover_failed;         /* no picture from mpv: bare_picture of the file */
    int online_id;             /* the load_id of the last cover art search (covers.h) */
    int own_id;                /* the load_id of the last check for a cover that the user chose */
    bool online_wait;          /* that search runs */
    bool generated;            /* the cover is drawn from the names (covergen.c) */

    bool fit_pending;          /* the visualiser ended: fit the window to the video when its size is known */
    int fit_dw, fit_dh;        /* the size of the picture when it ended (it can be the old file's) */
    double fit_at;

    /* statistics (CONQUEROR_VIS_STATS) */
    FILE *stats;
    double stats_at;
    float dts[1024];
    int frames;
    double ana_ms, draw_ms, clock_err;
    double seek_at, full_after;
} V;

static double now(void) { return bare_time(); }

static double ms_since(uint64_t t0) {
    return (double)(plat_perf_counter() - t0) * 1000.0 / (double)plat_perf_frequency();
}

/* ---- the options ----------------------------------------------------------------------------------------------- */

static void save_options(void) {
    if (V.have_conf) vis_opts_save(&V.opt, V.conf);
}

const VisOpts *vis_options(void) { return &V.opt; }

static void update(void);

bool vis_set_option(const char *key, const char *value) {
    if (!key || !value) return false;
    VisOpts o = V.opt;
    if (!vis_opts_set(&o, key, value)) return false;
    V.opt = o;
    save_options();
    update();
    bare_wake();
    return true;
}

void vis_turn(bool on) {
    static const char *const names[] = { "ascii", "particles", "phonk", "custom", "swarm" };
    if (!on) {
        vis_list_remember(V.opt.style < VIS_STYLE_OFF ? names[V.opt.style] : "");
        vis_set_option("style", "off");
    } else if (!vis_set_option("style", vis_list_last())) vis_set_option("style", names[0]);
}

void vis_reset_options(void) {
    vis_opts_defaults(&V.opt);
    save_options();
    update();
    bare_wake();
}

void vis_message(int argc, const char **argv) {
    if (argc >= 2) vis_set_option(argv[0], argv[1]);
    else if (argc == 1 && !strcmp(argv[0], "reset")) vis_reset_options();
}

bool vis_chars_available(VisChars chars) { return vis_ascii_chars_available(chars); }

const char *vis_feed_state_text(void) {
    if (!V.ffmpeg_found) return "ffmpeg wasn't found. The visualizer can't follow the sound.";
    if (V.active && V.feed_open && (!V.feed_local || vis_feed_info(V.feed).state == VIS_FEED_FAILED))
        return "The visualizer can't follow this source.";
    return NULL;
}

/* ---- mpv ------------------------------------------------------------------------------------------------------- */

static const mpv_node *node_get(const mpv_node *map, const char *key) {
    if (map->format != MPV_FORMAT_NODE_MAP) return NULL;
    for (int i = 0; i < map->u.list->num; i++)
        if (!strcmp(map->u.list->keys[i], key)) return &map->u.list->values[i];
    return NULL;
}

static int64_t node_int(const mpv_node *map, const char *key) {
    const mpv_node *v = node_get(map, key);
    if (!v) return 0;
    if (v->format == MPV_FORMAT_INT64) return v->u.int64;
    if (v->format == MPV_FORMAT_DOUBLE) return (int64_t)v->u.double_;
    return 0;
}

/* audio-pts (it includes the delay of the audio device), or time-pos. -1 when mpv has neither. */
static double mpv_position(void) {
    double d;
    if (!P.mpv || P.idle) return -1;
    if (M.mpv_get_property(P.mpv, "audio-pts", MPV_FORMAT_DOUBLE, &d) >= 0 && isfinite(d) && d >= 0) return d;
    return P.pos;   /* also at the start of a file, where audio-pts can be below 0 (the delay of the device) */
}

static int64_t selected_audio(void) {
    for (int i = 0; i < P.ntracks; i++)
        if (P.tracks[i].selected && !strcmp(P.tracks[i].type, "audio")) return P.tracks[i].id;
    return -1;
}

static bool cover_track(void) {
    for (int i = 0; i < P.ntracks; i++)
        if (P.tracks[i].selected && P.tracks[i].albumart && !strcmp(P.tracks[i].type, "video")) return true;
    return false;
}

/* ---- the feed -------------------------------------------------------------------------------------------------- */

static bool is_url(const char *s) { return strstr(s, "://") != NULL; }

/* The UTF-8 path of mpv as an absolute local path (relative paths are in working-directory). */
static bool local_file(const char *path, PlatChar *out, int cap) {
    if (!path || !path[0] || is_url(path)) return false;
    PlatChar *w = malloc(sizeof(PlatChar) * FILE_CAP);
    if (!w) return false;
    bool ok = plat_utf8_to_utf16(path, -1, w, FILE_CAP) > 0;
    bool absolute = ok && (plat_is_abs(w) || (plat_is_sep(w[0]) && plat_is_sep(w[1])));
    if (ok && absolute) ok = (int)wcslen(w) < cap && swprintf(out, (size_t)cap, L"%ls", w) >= 0;
    else if (ok) {
        char *wd = M.mpv_get_property_string(P.mpv, "working-directory");
        PlatChar *dir = malloc(sizeof(PlatChar) * FILE_CAP);
        ok = wd && dir && plat_utf8_to_utf16(wd, -1, dir, FILE_CAP) > 0;
        if (ok && plat_is_sep(w[0])) dir[2] = 0;   /* \x: the root of the drive of the folder */
        if (ok) {
            size_t n = wcslen(dir);
            bool slash = n && plat_is_sep(dir[n - 1]);
            int r = swprintf(out, (size_t)cap, slash || plat_is_sep(w[0]) ? L"%ls%ls" : L"%ls" PLAT_SEPW L"%ls", dir, w);
            ok = r > 0 && r < cap;
        }
        if (wd) M.mpv_free(wd);
        free(dir);
    }
    free(w);
    if (!ok) return false;
    uint32_t a = plat_attrs(out);
    return a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY);
}

static void close_feed(void) {
    if (V.feed_open) vis_feed_open(V.feed, (VisSource){ 0 });
    V.feed_open = false;
    V.feed_local = false;
}

/* A new source for the file and the audio track that mpv plays now. */
static void open_feed(void) {
    V.feed_open = true;
    V.feed_id = V.load_id;
    V.feed_aid = selected_audio();
    V.feed_local = false;
    PlatChar *file = V.file;
    char *path = M.mpv_get_property_string(P.mpv, "path");
    char *ext = M.mpv_get_property_string(P.mpv, "current-tracks/audio/external-filename");
    int64_t index = -1;
    bool ok = false;
    if (ext && ext[0]) ok = local_file(ext, file, FILE_CAP);   /* an external audio file: its first stream */
    else if (path) {
        ok = local_file(path, file, FILE_CAP);
        if (M.mpv_get_property(P.mpv, "current-tracks/audio/ff-index", MPV_FORMAT_INT64, &index) < 0) index = -1;
    }
    VisSource src = { 0 };
    if (ok && vis_ffmpeg_source(file, (int)index, VIS_RATE, &src)) {
        vis_feed_set_time(V.feed, V.clock.valid ? V.clock.pos : fmax(mpv_position(), 0));
        vis_feed_open(V.feed, src);
        V.feed_local = true;
        V.stream = (int)index;
    } else {
        vis_feed_open(V.feed, (VisSource){ 0 });
    }
    if (path) M.mpv_free(path);
    if (ext) M.mpv_free(ext);
}

static void on_ffmpeg(void *user, uint32_t pid) {
    (void)user;
    if (V.stats) {
        fprintf(V.stats, "ffmpeg_pid=%u\n", (unsigned)pid);
        fflush(V.stats);
    }
}

/* ---- the cover art --------------------------------------------------------------------------------------------- */

static void free_cover(void) {
    if (V.cover) bare_image_free(V.cover);
    free(V.rgba);
    V.rgba = NULL;
    V.cover = 0;
    memset(&V.colours, 0, sizeof V.colours);
    V.cover_failed = false;
}

/* The cover from 4-byte pixels (BGR or RGB, the 4th byte not used), reduced to COVER_MAX pixels on its long side. */
static bool set_cover(const unsigned char *src, int64_t w, int64_t h, int64_t stride, bool bgr) {
    bool ok = false;
    {
        double s = (double)(w > h ? w : h) > COVER_MAX ? COVER_MAX / (double)(w > h ? w : h) : 1.0;
        int nw = (int)(w * s + 0.5), nh = (int)(h * s + 0.5);
        if (nw < 1) nw = 1;
        if (nh < 1) nh = 1;
        unsigned char *rgba = malloc((size_t)nw * (size_t)nh * 4);
        if (rgba) {
            for (int y = 0; y < nh; y++) {   /* the mean of the source pixels under each pixel */
                int y0 = (int)(y * h / nh), y1 = (int)((y + 1) * h / nh);
                if (y1 <= y0) y1 = y0 + 1;
                for (int x = 0; x < nw; x++) {
                    int x0 = (int)(x * w / nw), x1 = (int)((x + 1) * w / nw);
                    if (x1 <= x0) x1 = x0 + 1;
                    unsigned sum[3] = { 0, 0, 0 }, n = 0;
                    for (int yy = y0; yy < y1 && yy < h; yy++) {
                        const unsigned char *p = src + (size_t)yy * (size_t)stride + (size_t)x0 * 4;
                        for (int xx = x0; xx < x1 && xx < w; xx++, p += 4) sum[0] += p[0], sum[1] += p[1], sum[2] += p[2], n++;
                    }
                    unsigned char *d = rgba + ((size_t)y * (size_t)nw + (size_t)x) * 4;
                    if (!n) n = 1;
                    d[0] = (unsigned char)(sum[bgr ? 2 : 0] / n);
                    d[1] = (unsigned char)(sum[1] / n);
                    d[2] = (unsigned char)(sum[bgr ? 0 : 2] / n);
                    d[3] = 255;
                }
            }
            free_cover();
            V.cover = bare_image_from_pixels(nw, nh, rgba);
            vis_cover_colours(rgba, nw, nh, &V.colours);
            V.rgba = rgba;
            V.width = nw;
            V.height = nh;
            ok = true;
        }
    }
    return ok;
}

/* One "screenshot-raw video": the picture of the cover track. */
static bool grab_cover(void) {
    const char *args[] = { "screenshot-raw", "video", NULL };
    mpv_node out;
    if (M.mpv_command_ret(P.mpv, args, &out) < 0) return false;
    bool ok = false;
    int64_t w = node_int(&out, "w"), h = node_int(&out, "h"), stride = node_int(&out, "stride");
    const mpv_node *fmt = node_get(&out, "format"), *data = node_get(&out, "data");
    const char *f = fmt && fmt->format == MPV_FORMAT_STRING ? fmt->u.string : "";
    bool bgr = !strcmp(f, "bgr0") || !strcmp(f, "bgra"), rgb = !strcmp(f, "rgb0") || !strcmp(f, "rgba");
    if (w > 0 && h > 0 && w < 65536 && h < 65536 && stride >= w * 4 && (bgr || rgb) && data &&
        data->format == MPV_FORMAT_BYTE_ARRAY && data->u.ba->size >= (size_t)(stride * (h - 1) + w * 4))
        ok = set_cover(data->u.ba->data, w, h, stride, bgr);
    M.mpv_free_node_contents(&out);
    return ok;
}

/* After a new file: try screenshot-raw in 3 frames. */
static void cover_step(void) {
    if (V.cover_id != V.load_id) {
        free_cover();
        V.cover_id = V.load_id;
        V.cover_tries = 0;
    }
    if (V.cover_tries >= 3 || !cover_track() || P.dw <= 0) return;
    if (grab_cover()) V.cover_tries = 3;
    else if (++V.cover_tries >= 3) V.cover_failed = true;
    else bare_wake();
}

/* ---- the cover art from the internet (covers.h) ---------------------------------------------------------------- */

/* A tag of mpv's metadata, by its name in any case (ID3 gives "artist", Vorbis comments give "ARTIST"). */
static void tag(const mpv_node *map, const char *name, char *out, size_t cap) {
    out[0] = 0;
    if (map->format != MPV_FORMAT_NODE_MAP) return;
    for (int i = 0; i < map->u.list->num; i++) {
        const mpv_node *v = &map->u.list->values[i];
        if (!_stricmp(map->u.list->keys[i], name) && v->format == MPV_FORMAT_STRING) {
            snprintf(out, cap, "%s", v->u.string);
            return;
        }
    }
}

/* The cached picture of the search into the cover. */
static bool load_found(const wchar_t *picture) {
    PlatFile *f = plat_file_open(picture, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    uint64_t size = 0;
    if (!f || !plat_file_size(f, &size) || size == 0 || size > (16u << 20)) { plat_file_close(f); return false; }
    unsigned char *bytes = malloc((size_t)size);
    bool ok = bytes && plat_file_read_all(f, bytes, (size_t)size);
    plat_file_close(f);
    int w = 0, h = 0;
    unsigned char *rgba = ok ? bare_image_decode(bytes, (int)size, &w, &h) : NULL;
    free(bytes);
    ok = rgba && w > 0 && h > 0 && set_cover(rgba, w, h, (int64_t)w * 4, false);
    free(rgba);
    return ok;
}

/* Until a search finds a cover, and when none does: one from the names. */
static void draw_cover(void) {
    const PlistItem *it = queue_now();
    if (!it || it->kind != PLIST_SONG) return;
    char title[300];
    queue_title(it, title, sizeof title);
    unsigned char *px = covergen_pixels(it->artist, it->album, title, 512);
    V.generated = px && set_cover(px, 512, 512, 512 * 4, false);
    free(px);
    bare_wake();
}

/* The user changed the cover of a song. */
void vis_cover_changed(const char *path) {
    if (strcmp(path, P.path)) return;
    V.own_id = V.online_id = V.cover_id = 0;
    V.generated = false;
    bare_wake();
}
bool vis_cover_generated(void) { return V.active && V.cover && V.generated; }

/* A local song with no cover: ask covers.c once for each load, then show what it finds. */
static void online_step(void) {
    if (V.load_id == 0 || !V.audio_only || P.idle || !P.path[0]) return;
    if (V.online_id != V.load_id) {
        V.online_wait = false;
        if (V.cover_id != V.load_id) {   /* as cover_step: the cover of the last file goes (also with no visualiser) */
            free_cover();
            V.generated = false;
            V.cover_id = V.load_id;
            V.cover_tries = 0;
        }
        if (strstr(P.path, "://")) { V.online_id = V.load_id; return; }   /* a stream */
        if (V.own_id != V.load_id) {   /* a cover that the user chose wins over the cover in the file */
            V.own_id = V.load_id;
            wchar_t *wpath = malloc(sizeof(wchar_t) * FILE_CAP), *full = malloc(sizeof(wchar_t) * FILE_CAP);
            wchar_t *own = malloc(sizeof(wchar_t) * FILE_CAP);
            bool shown = wpath && full && own && plat_utf8_to_utf16(P.path, -1, wpath, FILE_CAP) > 0 &&
                         plat_full_path(wpath, full, FILE_CAP) > 0 && covers_own(full, own, FILE_CAP) && load_found(own);
            free(wpath);
            free(full);
            free(own);
            if (shown) {
                V.cover_tries = 3;   /* cover_step does not replace it */
                V.online_id = V.load_id;
                bare_wake();
                return;
            }
        }
        if (cover_track()) { V.online_id = V.load_id; return; }   /* the cover in the file */
        if (bare_time() - P.loaded_at < ONLINE_AFTER) { bare_wake_in((float)ONLINE_AFTER); return; }
        V.online_id = V.load_id;
        wchar_t *wpath = malloc(sizeof(wchar_t) * FILE_CAP), *full = malloc(sizeof(wchar_t) * FILE_CAP);
        wchar_t *side = malloc(sizeof(wchar_t) * FILE_CAP), *readable = malloc(sizeof(wchar_t) * FILE_CAP);
        bool named = wpath && full && side && readable && plat_utf8_to_utf16(P.path, -1, wpath, FILE_CAP) > 0 &&
                     plat_full_path(wpath, full, FILE_CAP) > 0;
        /* a picture next to the song ("<song>.jpg", cover.jpg, folder.jpg): no search */
        bool beside = named && covers_beside(full, side, FILE_CAP) && covers_readable(side, readable, FILE_CAP) &&
                      load_found(readable);
        free(side);
        free(readable);
        if (beside) bare_wake();
        else draw_cover();
        PlatStat st;
        if (!beside && covers_enabled() && !store_is_private() && named && plat_stat(full, &st)) {
            CoverSong song = { .duration = P.dur > 0 ? P.dur : 0 };
            mpv_node meta;
            if (M.mpv_get_property(P.mpv, "metadata", MPV_FORMAT_NODE, &meta) >= 0) {
                tag(&meta, "artist", song.artist, sizeof song.artist);
                if (!song.artist[0]) tag(&meta, "album_artist", song.artist, sizeof song.artist);
                tag(&meta, "title", song.title, sizeof song.title);
                M.mpv_free_node_contents(&meta);
            }
            covers_start(full, st.size, st.written, &song);
            V.online_wait = true;
        }
        free(wpath);
        free(full);
    }
    if (!V.online_wait) return;
    wchar_t picture[FILE_CAP];
    CoversState st = covers_poll(picture, FILE_CAP);
    if (st == COVERS_BUSY) { bare_wake_in(0.25f); return; }
    V.online_wait = false;
    if (st == COVERS_FOUND && (!V.cover || V.generated) && load_found(picture)) { V.generated = false; bare_wake(); }
}

/* ---- the active state ------------------------------------------------------------------------------------------ */

/* Decision 1 and section 2.4: audio-only by the streams of the file, the style is not Off, mpv is not idle.
 * update only reads P.idle: in a batch of mpv events P.idle can be older than the track list.
 * vis_idle_changed clears audio_only. */
static void update(void) {
    bool want = V.audio_only && V.opt.style != VIS_STYLE_OFF && !P.idle;
    if (want == V.active) return;
    V.active = want;
    if (want) {
        vis_analyser_reset(&V.an);
        memset(&V.audio, 0, sizeof V.audio);
        V.clock.valid = false;
    } else {
        close_feed();
        bare_continuous(false);
    }
    win_direct(want);
    if (!want) {   /* a video that came while the visualiser showed: fit to it when its size comes */
        V.fit_pending = true;
        V.fit_dw = P.dw;
        V.fit_dh = P.dh;
        V.fit_at = now();
    }
}

void vis_tracks_changed(void) {
    if (P.ntracks > 0) {   /* an empty list comes between two files: keep the old state until the new list */
        int audio = 0, video = 0;
        for (int i = 0; i < P.ntracks; i++) {
            if (!strcmp(P.tracks[i].type, "audio")) audio++;
            else if (!strcmp(P.tracks[i].type, "video") && !P.tracks[i].albumart) video++;   /* a real video */
        }
        V.audio_only = audio > 0 && video == 0;
    }
    update();
}

/* idle-active changed. mpv can give the track list of a new file before it gives idle-active = no (the two changes
 * in one batch of events), so the track list alone must not decide: this call decides again with the new P.idle. */
void vis_idle_changed(void) {
    if (P.idle) V.audio_only = false;   /* mpv has no file: the last track list is not valid for the next file */
    update();
}

void vis_file_loaded(void) {
    V.load_id++;
    V.clock.valid = false;
    V.seek_at = now();   /* the statistics: the time to the first full window */
    V.full_after = -1;
    update();
}

void vis_seeked(void) {
    if (!V.active) return;
    double pos = mpv_position();
    if (pos >= 0) vis_clock_jump(&V.clock, pos);
    V.seek_at = now();
    V.full_after = -1;
}

bool vis_active(void) { return V.active; }
bool vis_audio_only(void) { return V.audio_only && !P.idle; }

int vis_look_now(void) {
    char title[300];
    const PlistItem *song = queue_now();
    VisFrame f = { .opt = &V.opt, .title = P.title };
    if (song) {
        queue_title(song, title, sizeof title);
        f.title = title;
        f.artist = song->artist;
    }
    return vis_phonk_look(&f);
}

bool vis_export_snapshot(VisExport *job) {
    if (!V.active || !V.feed_local || V.feed_id != V.load_id || V.feed_aid < 0 || V.feed_aid != selected_audio()) return false;
    job->opt = V.opt;
    job->animations = V.animations;
    job->duration = P.dur;
    job->stream = V.stream;
    wcscpy(job->file, V.file);
    const PlistItem *song = queue_now();
    if (song) {
        queue_title(song, job->title, 300);
        snprintf(job->artist, sizeof job->artist, "%s", song->artist);
    } else snprintf(job->title, sizeof job->title, "%s", P.title);
    if (V.opt.style == VIS_STYLE_PHONK) {
        VisFrame f = { .opt = &V.opt, .title = job->title, .artist = song ? song->artist : NULL };
        job->opt.phonk_look = (VisPhonkLook)vis_phonk_look(&f);
        job->opt.phonk_change = false;
    }
    if (V.opt.style == VIS_STYLE_CUSTOM) {
        job->script_len = (int)vis_list_copy(job->script, job->script_file, sizeof job->script_file, job->script_values);
        if (!job->script_len) return false;
    }
    if (V.opt.style == VIS_STYLE_SWARM && !vis_swarm_copy(&job->swarm)) return false;
    if (V.rgba && V.cover_id == V.load_id) {
        job->width = V.width;
        job->height = V.height;
        memcpy(job->rgba, V.rgba, (size_t)V.width * (size_t)V.height * 4);
    }
    return true;
}

/* ---- statistics ------------------------------------------------------------------------------------------------ */

static int cmp_float(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

static const char *state_name(VisFeedState s) {
    static const char *const names[] = { "none", "starting", "running", "ended", "failed" };
    return (unsigned)s < 5 ? names[s] : "?";
}

static void stats_frame(float dt, double ana, double draw, bool shown) {
    if (!V.stats) return;
    if (V.frames < (int)(sizeof V.dts / sizeof *V.dts)) V.dts[V.frames] = dt * 1000.0f;
    V.frames++;
    V.ana_ms += ana;
    V.draw_ms += draw;
    double t = now();
    if (V.stats_at == 0) V.stats_at = t;
    if (t - V.stats_at < 1.0) return;
    int n = V.frames < (int)(sizeof V.dts / sizeof *V.dts) ? V.frames : (int)(sizeof V.dts / sizeof *V.dts);
    double sum = 0;
    for (int i = 0; i < n; i++) sum += V.dts[i];
    qsort(V.dts, (size_t)n, sizeof *V.dts, cmp_float);
    VisFeedInfo fi = vis_feed_info(V.feed);
    fprintf(V.stats,
            "t=%.2f active=%d shown=%d frames=%d dt_mean_ms=%.2f dt_p95_ms=%.2f dt_max_ms=%.2f ana_ms=%.3f draw_ms=%.3f "
            "state=%s real=%d clock_err_ms=%.1f restarts=%d opens=%d closes=%d full_after_seek_ms=%.0f pos=%.3f "
            "paused=%d speed=%.2f\n",
            t, V.active, shown, V.frames, n ? sum / n : 0.0, n ? V.dts[(int)(n * 0.95) < n ? (int)(n * 0.95) : n - 1] : 0.0,
            n ? V.dts[n - 1] : 0.0, V.frames ? V.ana_ms / V.frames : 0.0, V.frames ? V.draw_ms / V.frames : 0.0,
            state_name(fi.state), V.real, V.clock_err * 1000.0, fi.restarts, fi.opens, fi.closes,
            V.full_after >= 0 ? V.full_after * 1000.0 : -1.0, V.clock.pos, P.pause, P.speed);
    fflush(V.stats);
    V.stats_at = t;
    V.frames = 0;
    V.ana_ms = V.draw_ms = V.clock_err = 0;
}

/* ---- init, each frame ------------------------------------------------------------------------------------------ */

void vis_init(void) {
    vis_opts_defaults(&V.opt);
    V.have_conf = opts_state_file(L"player-visualiser.conf", V.conf);
    if (V.have_conf) vis_opts_load(&V.opt, V.conf);
    PlatChar *buf = malloc(sizeof(PlatChar) * FILE_CAP);
    if (buf) {
        V.ffmpeg_found = vis_find_ffmpeg(buf, FILE_CAP);
        if (plat_env_get(L"CONQUEROR_VIS_STATS", buf, FILE_CAP) > 0) V.stats = _wfopen(buf, L"ab");
        free(buf);
    }
    vis_ffmpeg_on_start(on_ffmpeg, NULL);
    V.feed = vis_feed_new(VIS_RATE);
    V.full_after = -1;
    vis_analyser_reset(&V.an);
}

void vis_shutdown(void) {
    covers_shutdown();
    vis_feed_free(V.feed);   /* ends the worker and its ffmpeg */
    V.feed = NULL;
    free_cover();
    vis_draw_free();
    vis_swarm_free();
    vis_list_free();
    if (V.stats) fclose(V.stats);
    V.stats = NULL;
}

/* Why the visualiser of the user does not show, or why its new version does not. */
static void custom_message(BareVec2 size) {
    const char *why = vis_list_error();
    if (!why[0]) return;
    float w = size.x - 48 < 620 ? size.x - 48 : 620;
    if (w < 80) return;
    bare_column(.position = BARE_ABSOLUTE, .x = (size.x - w) / 2, .y = 56, .width = w, .pad = { 10, 14, 10, 14 }, .gap = 3, .radius = 10, .color = BARE_RGBA(22, 22, 28, 235), .passthrough = true) {
        bare_text("This visualizer has an error", .size = 13, .weight = BARE_SEMIBOLD, .color = BARE_RGBA(255, 196, 60, 255));
        bare_text(why, .size = 12.5f, .color = BARE_WHITE, .max_lines = 4, .ellipsis = true);
    }
}

/* The size of the picture changes after the track list of the new file, or it stays (the same size, or no video). */
static void fit_step(void) {
    if (!V.fit_pending) return;
    if (P.dw != V.fit_dw || P.dh != V.fit_dh) {   /* a new size: wait until the width and the height both came */
        V.fit_dw = P.dw;
        V.fit_dh = P.dh;
        V.fit_at = now() - 0.3;
    }
    if (now() - V.fit_at < 0.5) {   /* 0.2 s after a new size, 0.5 s when the size stays */
        bare_wake_in(0.1f);
        return;
    }
    V.fit_pending = false;
    win_fit_video();
}

/* Swarm reads the whole song for its map. */
static void swarm_song(void) {
    static int id;
    static int64_t aid;
    if (!V.feed_open || (vis_swarm_has_song() && id == V.feed_id && aid == V.feed_aid)) return;
    id = V.feed_id, aid = V.feed_aid;
    char title[300], all[640];
    const PlistItem *song = queue_now();
    if (song) queue_title(song, title, sizeof title);
    snprintf(all, sizeof all, "%s%s%s", song && song->artist ? song->artist : "", song && song->artist && song->artist[0] ? " - " : "", song ? title : P.title);
    vis_swarm_song(V.feed_local ? V.file : NULL, V.stream, all);
}

static bool swarm_shows(void) { return V.active && V.opt.style == VIS_STYLE_SWARM && vis_swarm_has_song(); }
void vis_panels(BareVec2 size, float top, float bottom, float side) { if (swarm_shows()) vis_swarm_panels(size, top, bottom, side); }
bool vis_mouse(bool left, bool right) { return swarm_shows() && vis_swarm_mouse(left, right); }
bool vis_hovered(void) { return swarm_shows() && vis_swarm_hovered(); }
bool vis_typing(void) { return swarm_shows() && vis_swarm_typing(); }
bool vis_has_keys(void) { return swarm_shows() && vis_swarm_has_keys(); }
bool vis_has_panel(void) { return swarm_shows() && vis_swarm_has_panel(); }
void vis_command(const char *word) { if (swarm_shows()) vis_swarm_command(word); }
bool vis_drop(const char *path) { return swarm_shows() && vis_swarm_drop(path); }

void vis_view(BareVec2 size) {
    update();
    online_step();
    if (V.active) V.fit_pending = false;
    else fit_step();
    if (!V.active) return;
    double t = now();
    float dt = bare_dt();
    if (dt < 0) dt = 0;
    if (dt > 0.25f) dt = 0.25f;
    if (t >= V.animations_at) {   /* the system setting, read again once a second */
        V.animations = plat_playwin_animations();
        V.animations_at = t + 1.0;
    }
    bool shown = plat_playwin_shown(), custom = V.opt.style == VIS_STYLE_CUSTOM;
    if (custom) vis_list_step();
    VisScript *script = custom ? vis_list_script() : NULL;
    bool swarm = V.opt.style == VIS_STYLE_SWARM && vis_swarm_built();
    if (!swarm) vis_swarm_free();
    vis_feed_pause(V.feed, !shown);
    if (V.load_id > 0 && (!V.feed_open || V.feed_id != V.load_id || V.feed_aid != selected_audio())) open_feed();
    cover_step();
    if (swarm) swarm_song();

    /* 1. the clock */
    bool paused = P.pause || P.eof;
    double reading = mpv_position();
    double pos = vis_clock_step(&V.clock, reading, paused, P.speed > 0 ? P.speed : 1.0, dt);
    if (reading >= 0 && fabs(pos - reading) > V.clock_err) V.clock_err = fabs(pos - reading);
    if (paused) { if (V.paused_at == 0) V.paused_at = t; }
    else V.paused_at = 0;

    /* 2. the samples and 3. the analysis (not when the window does not show) */
    uint64_t t0 = plat_perf_counter();
    if (shown) {
        vis_feed_set_time(V.feed, pos);
        V.real = vis_feed_window(V.feed, pos, V.samples, VIS_FFT_N);
        V.real_wide = V.opt.style == VIS_STYLE_PHONK ? vis_feed_window(V.feed, pos, V.wide, VIS_WIDE_N) : 0;
        if (V.full_after < 0 && V.seek_at > 0 && V.real == VIS_FFT_N) V.full_after = t - V.seek_at;
        int nbands = script ? vis_script_bands(script) : vis_draw_bands(&V.opt, size);
        vis_analyse(&V.an, V.real > 0 ? V.samples : NULL, VIS_RATE, nbands, dt, &V.opt, !paused, &V.audio);
    }
    double ana = ms_since(t0);

    VisFeedState st = vis_feed_info(V.feed).state;
    bool no_source = !V.feed_local || st == VIS_FEED_FAILED;
    bool idle = V.opt.idle && V.animations && ((paused && t - V.paused_at > IDLE_AFTER) || (!paused && no_source));
    float top = 0;
    for (int i = 0; i < V.audio.nbands; i++) top = fmaxf(top, fmaxf(V.audio.level[i], V.audio.peak[i]));

    t0 = plat_perf_counter();
    bare_stack(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = size.x, .height = size.y, .passthrough = true,
               .clip = true, .a11y = { .role = BARE_ROLE_IMAGE, .label = "Visualizer" }) {
        const PlistItem *song = V.opt.style == VIS_STYLE_PHONK || custom ? queue_now() : NULL;
        char title[300];
        VisFrame f = {
            .audio = &V.audio, .opt = &V.opt, .size = size, .scale = bare_pixel_scale(), .time = t, .dt = dt,
            .idle = idle, .cover = &V.colours, .cover_image = V.cover, .animations = V.animations,
            .wide = V.real_wide > 0 && !paused ? V.wide : NULL, .paused = paused, .title = P.title, .artist = song ? song->artist : NULL, .position = P.dur > 0 ? pos : -1,
            .duration = P.dur > 0 ? P.dur : 0, .samples = V.real > 0 && !paused ? V.samples : NULL, .script = script,
        };
        if (song) {
            queue_title(song, title, sizeof title);
            f.title = title;
        }
        if (!shown) {
            /* Nothing shows: draw nothing, so that no element changes and asks for more frames. */
        } else if (swarm) {
            vis_swarm_cover(V.cover, V.rgba, V.width, V.height, V.cover_id * 2 + V.generated);
            vis_swarm_draw(size, dt, pos, paused, V.real > 0 ? V.samples : NULL);
        } else if (V.opt.style == VIS_STYLE_PARTICLES) {
            if (!f.cover_image && V.cover_failed && P.path[0]) f.cover_image = bare_picture(P.path, .poster = true);
            vis_particles_draw(&f);
        } else if (V.opt.style == VIS_STYLE_PHONK) {
            if (!f.cover_image && V.cover_failed && P.path[0]) f.cover_image = bare_picture(P.path, .poster = true);
            float k = f.scale * vis_phonk_zoom(&V.opt);
            f.face = vis_face_picture((VisPlace)vis_phonk_place(&f), size.x * k, size.y * k, &f.face_wait);
            vis_phonk_draw(&f);
        } else if (custom) {
            if (!f.cover_image && V.cover_failed && P.path[0]) f.cover_image = bare_picture(P.path, .poster = true);
            vis_custom_draw(&f);
        } else {
            vis_ascii_draw(&f);
        }
    }
    if (custom && shown) custom_message(size);
    double draw = ms_since(t0);

    /* 4. frames only while the picture moves and the window shows */
    if (!shown) bare_continuous(false);
    else if (!paused) bare_continuous(true);
    else if (swarm && V.opt.idle && V.animations && t - V.paused_at < 600 && vis_swarm_moves()) bare_continuous(true);
    else if (idle) { bare_continuous(false); bare_wake_in(1.0f / 30.0f); }
    else if (top > 0.002f) bare_continuous(true);
    else {
        bare_continuous(false);
        if (V.opt.idle && V.animations && t - V.paused_at <= IDLE_AFTER) bare_wake_in((float)(IDLE_AFTER - (t - V.paused_at)) + 0.02f);
    }
    stats_frame(dt, ana, draw, shown);
}
