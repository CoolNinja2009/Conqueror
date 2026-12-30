/* thumbs.c: see thumbs.h. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "thumbs.h"
#include "mpvlib.h"
#include "../plat/plat_sync.h"
#include "../plat/plat_time.h"

#define GRID 200          /* pictures across the whole film */
#define THUMB_W 256

typedef struct Slot {
    int key;              /* grid index; -1 empty */
    int w, h;
    unsigned char *rgba;  /* from the thread, until uploaded */
    BareImage image;
    double used;
} Slot;

static struct {
    PlatLock lock;
    PlatCond cv;
    PlatThread *thread;
    mpv_handle *mpv;
    char path[2048];
    int generation;       /* bumped per file: the thread drops stale work */
    double dur;
    int want;             /* grid index wanted; -1 none */
    bool stop;
    Slot slots[64];
} T = { .lock = PLAT_LOCK_INIT, .cv = PLAT_COND_INIT, .want = -1 };

static mpv_handle *make_mpv(void) {
    mpv_handle *h = M.mpv_create();
    if (!h) return NULL;
    static const char *const opts[][2] = {
        { "config", "no" }, { "load-scripts", "no" }, { "osc", "no" }, { "ytdl", "no" }, { "vo", "null" }, { "ao", "null" },
        { "aid", "no" }, { "sid", "no" }, { "audio", "no" }, { "sub-auto", "no" }, { "hwdec", "no" }, { "pause", "yes" },
        { "keep-open", "always" }, { "idle", "yes" }, { "hr-seek", "no" }, { "cache", "no" }, { "demuxer-readahead-secs", "0" },
        { "demuxer-max-bytes", "8MiB" }, { "vd-lavc-skiploopfilter", "all" }, { "vd-lavc-fast", "yes" }, { "vd-lavc-threads", "2" },
        { "vf", "scale=w=256:h=-2" }, { "terminal", "no" }, { "input-default-bindings", "no" }, { "autoload-files", "no" },
    };
    for (size_t i = 0; i < sizeof opts / sizeof opts[0]; i++) M.mpv_set_option_string(h, opts[i][0], opts[i][1]);
    if (M.mpv_initialize(h) < 0) { M.mpv_terminate_destroy(h); return NULL; }
    return h;
}

/* Waits for an event (playback-restart after a seek, file-loaded after a load); false on timeout or shutdown. */
static bool wait_for(mpv_handle *h, mpv_event_id id, double secs) {
    double until = plat_ticks_ms() / 1000.0 + secs;
    bool started = false;   /* before the start of the new file, the end is that of the file before */
    for (;;) {
        double left = until - plat_ticks_ms() / 1000.0;
        if (left <= 0) return false;
        mpv_event *e = M.mpv_wait_event(h, left);
        if (e->event_id == id) return true;
        if (e->event_id == MPV_EVENT_START_FILE) started = true;
        if (e->event_id == MPV_EVENT_SHUTDOWN || (e->event_id == MPV_EVENT_END_FILE && started && id == MPV_EVENT_FILE_LOADED)) return false;
    }
}

static bool grab(mpv_handle *h, double t, int *w, int *hh, unsigned char **rgba) {
    char at[32];
    snprintf(at, sizeof at, "%.3f", t);
    const char *seek[] = { "seek", at, "absolute+keyframes", NULL };
    if (M.mpv_command(h, seek) < 0) return false;
    if (!wait_for(h, MPV_EVENT_PLAYBACK_RESTART, 3)) return false;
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
            for (int y = 0; y < H; y++) {   /* bgr0 to rgba */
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

static unsigned worker(void *arg) {
    (void)arg;
    int loaded_gen = -1;
    for (;;) {
        plat_lock(&T.lock);
        /* work: a picture wanted, or no file any more while one is open (let go of it) */
        while (!T.stop && (T.want < 0 || !T.path[0]) && !(!T.path[0] && loaded_gen != T.generation))
            plat_cond_wait(&T.cv, &T.lock, PLAT_FOREVER);
        if (T.stop) { plat_unlock(&T.lock); break; }
        int key = T.want, gen = T.generation;
        T.want = -1;
        char path[2048];
        snprintf(path, sizeof path, "%s", T.path);
        plat_unlock(&T.lock);
        if (!path[0]) {   /* closed: the file isn't held open, so it can be renamed or deleted */
            if (T.mpv) {
                const char *stop[] = { "stop", NULL };
                M.mpv_command(T.mpv, stop);
            }
            loaded_gen = gen;
            continue;
        }

        if (!T.mpv) T.mpv = make_mpv();
        if (!T.mpv) break;
        if (loaded_gen != gen) {
            const char *load[] = { "loadfile", path, "replace", NULL };
            while (M.mpv_wait_event(T.mpv, 0)->event_id != MPV_EVENT_NONE) {}
            M.mpv_command(T.mpv, load);
            if (!wait_for(T.mpv, MPV_EVENT_FILE_LOADED, 8)) { loaded_gen = gen; continue; }
            double d = 0;
            M.mpv_get_property(T.mpv, "duration", MPV_FORMAT_DOUBLE, &d);
            plat_lock(&T.lock);
            if (gen == T.generation) T.dur = d;
            plat_unlock(&T.lock);
            loaded_gen = gen;
        }
        double dur = T.dur;
        if (dur <= 0) continue;
        int w = 0, h = 0;
        unsigned char *px = NULL;
        if (!grab(T.mpv, (key + 0.5) * dur / GRID, &w, &h, &px)) continue;
        plat_lock(&T.lock);
        if (gen != T.generation) { free(px); plat_unlock(&T.lock); continue; }
        Slot *slot = NULL;   /* an empty slot, else the least recently used */
        for (int i = 0; i < 64; i++) {
            Slot *s = &T.slots[i];
            if (s->key < 0 && !s->rgba && !s->image) { slot = s; break; }
            if (!s->rgba && (!slot || s->used < slot->used)) slot = s;
        }
        if (slot) {
            free(slot->rgba);
            slot->rgba = px;   /* uploaded (and the old image freed) on the UI thread */
            slot->w = w;
            slot->h = h;
            slot->key = key;
            slot->used = plat_ticks_ms() / 1000.0;
        } else free(px);
        plat_unlock(&T.lock);
        bare_wake();
    }
    return 0;
}

void thumbs_open(const char *path) {
    plat_lock(&T.lock);
    if (!path) path = "";
    if (strcmp(path, T.path)) {
        snprintf(T.path, sizeof T.path, "%s", path);
        T.generation++;
        T.dur = 0;
        T.want = -1;
        for (int i = 0; i < 64; i++) {
            free(T.slots[i].rgba);
            T.slots[i].rgba = NULL;
            T.slots[i].key = -1;   /* images are freed on the UI thread in thumbs_at */
        }
    }
    if (!T.thread && path[0]) T.thread = plat_thread_start(worker, NULL);
    plat_cond_wake(&T.cv);
    plat_unlock(&T.lock);
}

double thumbs_length(void) {
    plat_lock_shared(&T.lock);
    double d = T.dur;
    plat_unlock_shared(&T.lock);
    return d;
}

BareImage thumbs_at(double frac) {
    if (!(frac >= 0)) frac = 0;   /* NaN too */
    int key = (int)(frac * GRID);
    if (key < 0) key = 0;
    if (key >= GRID) key = GRID - 1;
    BareImage best = 0;
    int best_d = 1 << 30;
    bool have = false;
    plat_lock(&T.lock);
    for (int i = 0; i < 64; i++) {
        Slot *s = &T.slots[i];
        if (s->key < 0 && s->image) { bare_image_free(s->image); s->image = 0; }   /* from an earlier file */
        if (s->rgba) {
            if (s->image) bare_image_free(s->image);
            s->image = bare_image_from_pixels(s->w, s->h, s->rgba);
            free(s->rgba);
            s->rgba = NULL;
        }
        if (s->key < 0 || !s->image) continue;
        int d = abs(s->key - key);
        if (d == 0) { have = true; s->used = plat_ticks_ms() / 1000.0; }
        if (d < best_d) { best_d = d; best = s->image; }
    }
    if (!have && T.want != key) {
        T.want = key;
        plat_cond_wake(&T.cv);
    }
    plat_unlock(&T.lock);
    return best;
}

/* It does nothing when the thread never started, and a second call does nothing (the tiles of ui_files.c and the
 * video editor both call it at quit). */
void thumbs_close(void) {
    if (!T.thread) return;
    plat_lock(&T.lock);
    T.stop = true;
    plat_cond_wake(&T.cv);
    plat_unlock(&T.lock);
    if (T.mpv) M.mpv_wakeup(T.mpv);
    bool ended = plat_thread_join(T.thread, 3000);
    plat_thread_free(T.thread);
    T.thread = NULL;
    if (ended && T.mpv) M.mpv_terminate_destroy(T.mpv);   /* a thread that did not end can still use it */
    T.mpv = NULL;
}
