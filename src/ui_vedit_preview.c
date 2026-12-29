/* ui_vedit_preview.c: the preview of the video editor (see ui_vedit.h).
 *
 * Three decks: two for the videos and one for the music. Each deck is one hidden mpv and one thread, on the model of
 * src/play/thumbs.c. The UI thread writes what it wants (a file, a seek, play or pause, the speed, the volume, the
 * filters) under the lock and wakes the thread. The thread gives the commands
 * to mpv, takes the frame with screenshot-raw (after each seek, and 30 times in a second at most while it plays),
 * and calls bare_wake. The UI thread makes the BareImage. Only the thread calls mpv functions on the handle, so the
 * event queue has one reader. */
#include "ui_vedit.h"
#include "play/mpvlib.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PLAY_FRAME_MS 33   /* 30 frames in a second at most */

typedef struct Deck {
    PlatLock lock;
    PlatCond cv;
    PlatThread *thread;
    mpv_handle *mpv;            /* made and used by the thread */
    /* what the UI wants */
    char path[VEDIT_PATH * 3];  /* UTF-8; "" no file */
    int path_gen;
    int64_t seek_us;
    bool seek_exact;
    int seek_gen;
    bool play;
    double speed, volume;
    char vf[1200];
    int vf_gen;
    bool stop;
    /* what the thread gives */
    unsigned char *px;          /* a new frame (rgba), until the UI takes it */
    int px_w, px_h;
    int64_t pos_us;
    double pos_at;              /* when pos_us was read, in ms */
    bool pos_ok, pos_play, eof;
    int pos_path_gen, pos_seek_gen;
    int failed_gen;             /* the path_gen of a file that did not open */
    bool dead;                  /* the mpv handle could not be made */
    /* the UI thread only */
    BareImage image;
    int image_w, image_h;
} Deck;
#define DECK { .lock = PLAT_LOCK_INIT, .cv = PLAT_COND_INIT, .speed = 1.0, .volume = 1.0, .failed_gen = -1, .pos_path_gen = -1, \
               .pos_seek_gen = -1 }
static Deck decks[VPREV_DECKS] = { DECK, DECK, DECK };
static int lib;                 /* libmpv: 0 not tried, 1 loaded, -1 not there (the UI thread only) */

static mpv_handle *make_mpv(const char *vf, bool sound_only) {
    mpv_handle *h = M.mpv_create();
    if (!h) return NULL;
    /* as make_mpv of thumbs.c, with sound, exact seeks and the timestamps of the source */
    static const char *const opts[][2] = {
        { "config", "no" }, { "load-scripts", "no" }, { "osc", "no" }, { "ytdl", "no" }, { "vo", "null" },
        { "aid", "auto" }, { "sid", "no" }, { "sub-auto", "no" }, { "audio-file-auto", "no" }, { "hwdec", "no" },
        { "pause", "yes" }, { "keep-open", "always" }, { "idle", "yes" }, { "hr-seek", "yes" },
        { "rebase-start-time", "no" }, { "demuxer", "lavf" }, { "demuxer-max-bytes", "32MiB" },
        { "terminal", "no" }, { "input-default-bindings", "no" }, { "autoload-files", "no" },
    };
    for (size_t i = 0; i < sizeof opts / sizeof opts[0]; i++) M.mpv_set_option_string(h, opts[i][0], opts[i][1]);
    M.mpv_set_option_string(h, "volume-max", "1000");
    if (plat_test_run()) M.mpv_set_option_string(h, "ao", "null");   /* a hidden test makes no sound */
    if (sound_only) M.mpv_set_option_string(h, "vid", "no");
    else M.mpv_set_option_string(h, "vf", vf);
    if (M.mpv_initialize(h) < 0) { M.mpv_terminate_destroy(h); return NULL; }
    return h;
}

/* Waits for an event; false on a timeout, a shutdown or (for a load) the end of the file. */
static bool wait_for(Deck *P, mpv_handle *h, mpv_event_id id, double secs) {
    double until = plat_ticks_ms() / 1000.0 + secs;
    bool started = false;   /* a load also ends the file before it: only an end after the start of the new file is a failure */
    for (;;) {
        double left = until - plat_ticks_ms() / 1000.0;
        if (left <= 0) return false;
        mpv_event *e = M.mpv_wait_event(h, left);
        if (e->event_id == id) return true;
        if (e->event_id == MPV_EVENT_START_FILE) started = true;
        if (e->event_id == MPV_EVENT_SHUTDOWN || (e->event_id == MPV_EVENT_END_FILE && id == MPV_EVENT_FILE_LOADED && started))
            return false;
        plat_lock_shared(&P->lock);
        bool stop = P->stop;
        plat_unlock_shared(&P->lock);
        if (stop) return false;
    }
}

static void drain(mpv_handle *h) {
    while (M.mpv_wait_event(h, 0)->event_id != MPV_EVENT_NONE) {}
}

/* The frame now, bgr0 to rgba. */
static bool grab(mpv_handle *h, int *w, int *hh, unsigned char **rgba) {
    const char *shot[] = { "screenshot-raw", "video", NULL };
    mpv_node r;
    if (M.mpv_command_ret(h, shot, &r) < 0) return false;
    bool ok = false;
    double fw = 0, fh = 0, stride = 0;
    const mpv_byte_array *data = NULL;
    if (r.format == MPV_FORMAT_NODE_MAP) {
        for (int i = 0; i < r.u.list->num; i++) {
            const char *k = r.u.list->keys[i];
            const mpv_node *v = &r.u.list->values[i];
            double n = v->format == MPV_FORMAT_INT64 ? (double)v->u.int64 : 0;
            if (!strcmp(k, "w")) fw = n;
            else if (!strcmp(k, "h")) fh = n;
            else if (!strcmp(k, "stride")) stride = n;
            else if (!strcmp(k, "data") && v->format == MPV_FORMAT_BYTE_ARRAY) data = v->u.ba;
        }
    }
    if (data && fw > 0 && fh > 0 && stride >= fw * 4 && data->size >= (size_t)(stride * fh)) {
        int W = (int)fw, H = (int)fh;
        unsigned char *px = malloc((size_t)W * H * 4);
        if (px) {
            for (int y = 0; y < H; y++) {
                const unsigned char *s = (const unsigned char *)data->data + (size_t)(stride * y);
                unsigned char *d = px + (size_t)y * W * 4;
                for (int x = 0; x < W; x++) { d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = 255; d += 4; s += 4; }
            }
            *w = W;
            *hh = H;
            *rgba = px;
            ok = true;
        }
    }
    M.mpv_free_node_contents(&r);
    return ok;
}

static void seek(Deck *P, mpv_handle *h, int64_t us, bool exact) {
    char at[40];
    snprintf(at, sizeof at, "%.6f", (double)us / 1e6);
    const char *cmd[] = { "seek", at, exact ? "absolute+exact" : "absolute+keyframes", NULL };
    drain(h);
    if (M.mpv_command(h, cmd) >= 0) wait_for(P, h, MPV_EVENT_PLAYBACK_RESTART, 3);
}

static unsigned worker(void *arg) {
    Deck *P = arg;
    bool sound_only = P == &decks[VPREV_MUSIC];
    double volume_set = 1.0;
    int loaded = -1, seek_done = -1, vf_done = -1;
    bool has_file = false, playing = false;
    double speed_set = 1.0;
    for (;;) {
        plat_lock(&P->lock);
        for (;;) {
            if (P->stop) break;
            bool work = P->path_gen != loaded || P->vf_gen != vf_done ||
                        (has_file && (P->seek_gen != seek_done || P->play != playing || P->speed != speed_set || P->volume != volume_set));
            if (work) break;
            if (playing) { plat_cond_wait(&P->cv, &P->lock, PLAY_FRAME_MS); break; }
            plat_cond_wait(&P->cv, &P->lock, PLAT_FOREVER);
        }
        if (P->stop) { plat_unlock(&P->lock); break; }
        int path_gen = P->path_gen, seek_gen = P->seek_gen, vf_gen = P->vf_gen;
        char path[sizeof P->path], vf[sizeof P->vf];
        snprintf(path, sizeof path, "%s", P->path);
        snprintf(vf, sizeof vf, "%s", P->vf);
        int64_t seek_us = P->seek_us;
        bool exact = P->seek_exact, play = P->play;
        double speed = P->speed, volume = P->volume;
        plat_unlock(&P->lock);

        if (!P->mpv) {
            mpv_handle *h = make_mpv(vf, sound_only);
            plat_lock(&P->lock);
            P->mpv = h;
            if (!h) P->dead = true;
            plat_unlock(&P->lock);
            if (!h) { bare_wake(); break; }
            vf_done = vf_gen;
        }
        mpv_handle *h = P->mpv;
        bool fresh = false;   /* take a frame now */
        bool reseek = false;
        if (vf_gen != vf_done) {
            if (!sound_only) M.mpv_set_property_string(h, "vf", vf);
            vf_done = vf_gen;
            reseek = has_file;   /* a paused mpv shows the new filters after a seek */
        }
        if (path_gen != loaded) {
            loaded = path_gen;
            has_file = false;
            if (playing) { M.mpv_set_property_string(h, "pause", "yes"); playing = false; }
            if (!path[0]) {
                const char *stop[] = { "stop", NULL };
                M.mpv_command(h, stop);   /* the file is not held open */
                continue;
            }
            const char *load[] = { "loadfile", path, "replace", NULL };
            drain(h);
            if (M.mpv_command(h, load) < 0 || !wait_for(P, h, MPV_EVENT_FILE_LOADED, 8)) {
                plat_lock(&P->lock);
                P->failed_gen = path_gen;
                plat_unlock(&P->lock);
                bare_wake();
                continue;
            }
            has_file = true;
            seek_done = -1;   /* the seek of vprev_open comes next */
        }
        if (!has_file) continue;
        if (speed != speed_set) {
            M.mpv_set_property(h, "speed", MPV_FORMAT_DOUBLE, &speed);
            speed_set = speed;
        }
        if (volume != volume_set) {
            double pc = cbrt(volume) * 100;   /* the volume of mpv is cubic */
            M.mpv_set_property(h, "volume", MPV_FORMAT_DOUBLE, &pc);
            volume_set = volume;
        }
        if (seek_gen != seek_done) {
            seek(P, h, seek_us, exact);
            seek_done = seek_gen;
            fresh = true;
        } else if (reseek && !playing) {
            double now = 0;
            if (M.mpv_get_property(h, "time-pos", MPV_FORMAT_DOUBLE, &now) >= 0) seek(P, h, (int64_t)(now * 1e6 + 0.5), true);
            fresh = true;
        }
        if (play != playing) {
            M.mpv_set_property_string(h, "pause", play ? "no" : "yes");
            playing = play;
        }
        if (!playing && !fresh) continue;
        if (playing) drain(h);
        int w = 0, hh = 0;
        unsigned char *px = NULL;
        bool got = !sound_only && grab(h, &w, &hh, &px);
        double pos = 0;
        bool pos_ok = M.mpv_get_property(h, "time-pos", MPV_FORMAT_DOUBLE, &pos) >= 0;
        int eof = 0;
        M.mpv_get_property(h, "eof-reached", MPV_FORMAT_FLAG, &eof);
        plat_lock(&P->lock);
        if (got) {
            free(P->px);
            P->px = px;
            P->px_w = w;
            P->px_h = hh;
        }
        P->pos_ok = pos_ok;
        P->pos_us = (int64_t)(pos * 1e6 + (pos >= 0 ? 0.5 : -0.5));
        P->pos_at = (double)plat_ticks_ms();
        P->pos_play = playing;
        P->eof = eof != 0;
        P->pos_path_gen = loaded;
        P->pos_seek_gen = seek_done;
        plat_unlock(&P->lock);
        bare_wake();
    }
    return 0;
}

bool vprev_ready(void) {
    if (!lib) lib = mpvlib_load(NULL) ? 1 : -1;
    if (lib < 0) return false;
    Deck *P = &decks[VPREV_A];
    plat_lock_shared(&P->lock);
    bool dead = P->dead;
    plat_unlock_shared(&P->lock);
    return !dead;
}

void vprev_open(int deck, const wchar_t *path, int64_t us) {
    Deck *P = &decks[deck];
    char u8[sizeof P->path];
    u8[0] = 0;
    if (path) u8_from_w(u8, sizeof u8, path, -1);
    plat_lock(&P->lock);
    snprintf(P->path, sizeof P->path, "%s", u8);
    P->path_gen++;
    P->seek_us = us;
    P->seek_exact = true;
    P->seek_gen++;
    P->play = false;
    plat_cond_wake(&P->cv);
    plat_unlock(&P->lock);
    if (u8[0] && !P->thread && vprev_ready()) P->thread = plat_thread_start(worker, P);
}

void vprev_seek(int deck, int64_t us, bool exact) {
    Deck *P = &decks[deck];
    plat_lock(&P->lock);
    P->seek_us = us;
    P->seek_exact = exact;
    P->seek_gen++;
    plat_cond_wake(&P->cv);
    plat_unlock(&P->lock);
}

void vprev_play(int deck, bool on) {
    Deck *P = &decks[deck];
    plat_lock(&P->lock);
    if (P->play != on) {
        P->play = on;
        plat_cond_wake(&P->cv);
    }
    plat_unlock(&P->lock);
}

void vprev_speed(int deck, double speed) {
    Deck *P = &decks[deck];
    if (!(speed >= 0.25 && speed <= 4)) speed = 1;
    plat_lock(&P->lock);
    if (P->speed != speed) {
        P->speed = speed;
        plat_cond_wake(&P->cv);
    }
    plat_unlock(&P->lock);
}

void vprev_volume(int deck, double factor) {
    Deck *P = &decks[deck];
    if (!(factor > 0)) factor = 0;
    if (factor > 100) factor = 100;
    plat_lock(&P->lock);
    if (fabs(P->volume - factor) > 0.002 || (factor == 0) != (P->volume == 0)) {
        P->volume = factor;
        plat_cond_wake(&P->cv);
    }
    plat_unlock(&P->lock);
}

void vprev_filters(int deck, const char *filters, int width) {
    Deck *P = &decks[deck];
    char vf[sizeof P->vf];
    /* lavfi=[...]: mpv gives the text to libavfilter as it is (the commas do not separate mpv filters) */
    if (filters && filters[0]) snprintf(vf, sizeof vf, "lavfi=[%s,scale=w=%d:h=-2]", filters, width);
    else snprintf(vf, sizeof vf, "lavfi=[scale=w=%d:h=-2]", width);
    plat_lock(&P->lock);
    if (strcmp(vf, P->vf)) {
        snprintf(P->vf, sizeof P->vf, "%s", vf);
        P->vf_gen++;
        plat_cond_wake(&P->cv);
    }
    plat_unlock(&P->lock);
}

bool vprev_position(int deck, int64_t *us, bool *eof) {
    Deck *P = &decks[deck];
    plat_lock_shared(&P->lock);
    bool ok = P->pos_ok && P->path[0] && P->pos_path_gen == P->path_gen && P->pos_seek_gen == P->seek_gen;
    if (ok) {
        *us = P->pos_us;
        if (P->pos_play && P->play && !P->eof) {   /* the thread reads the position 30 times in a second: count on from it */
            double ms = (double)plat_ticks_ms() - P->pos_at;
            if (ms > 0) *us += (int64_t)((ms < 100 ? ms : 100) * 1000 * P->speed);
        }
        if (eof) *eof = P->eof;
    }
    plat_unlock_shared(&P->lock);
    return ok;
}

bool vprev_failed(int deck) {
    Deck *P = &decks[deck];
    plat_lock_shared(&P->lock);
    bool f = P->failed_gen == P->path_gen && P->path[0];
    plat_unlock_shared(&P->lock);
    return f;
}

BareImage vprev_frame(int deck, int *w, int *h) {
    Deck *P = &decks[deck];
    plat_lock(&P->lock);
    unsigned char *px = P->px;
    int pw = P->px_w, ph = P->px_h;
    P->px = NULL;
    bool none = !P->path[0];
    plat_unlock(&P->lock);
    if (px) {
        if (P->image && pw == P->image_w && ph == P->image_h) bare_image_update(P->image, px);
        else {
            if (P->image) bare_image_free(P->image);
            P->image = bare_image_from_pixels(pw, ph, px);
            P->image_w = pw;
            P->image_h = ph;
        }
        free(px);
    }
    if (none && P->image) {   /* no file: no picture */
        bare_image_free(P->image);
        P->image = 0;
    }
    if (w) *w = P->image_w;
    if (h) *h = P->image_h;
    return P->image;
}

void vprev_quit(void) {
    for (int i = 0; i < VPREV_DECKS; i++) {   /* all threads get the word first */
        Deck *P = &decks[i];
        if (!P->thread) continue;
        plat_lock(&P->lock);
        P->stop = true;
        mpv_handle *h = P->mpv;
        plat_cond_wake(&P->cv);
        plat_unlock(&P->lock);
        if (h) M.mpv_wakeup(h);   /* ends a wait for an event */
    }
    for (int i = 0; i < VPREV_DECKS; i++) {
        Deck *P = &decks[i];
        if (P->thread) {
            bool ended = plat_thread_join(P->thread, 3000);
            plat_thread_free(P->thread);
            P->thread = NULL;
            if (ended && P->mpv) M.mpv_terminate_destroy(P->mpv);   /* a thread that did not end can still use it */
            P->mpv = NULL;
        }
        free(P->px);
        P->px = NULL;
        if (P->image) bare_image_free(P->image);
        P->image = 0;
    }
}
