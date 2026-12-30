/* sound.c: see sound.h.
 *
 * The bands are one filter of mpv with the label "eq", so a slider changes a running filter without a gap. The fade between two songs uses a
 * second mpv: it plays the last seconds of the song that ends, while the player already plays the next one. All changes of the volume here go
 * to "volume-gain", so the volume of the user stays as it is. */
#include "sound.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kit.h"
#include "loud.h"
#include "queue.h"
#include "store.h"
#include "ui.h"

#define READY_BEFORE 5.0       /* seconds before the fade: the second mpv opens the file */
#define SLEEP_FADE 20.0
#define NIGHT "@night:lavfi=[dynaudnorm=f=250:g=15:p=0.7:m=6:r=0.25]"

typedef enum Tail { TAIL_NONE, TAIL_OPENS, TAIL_READY, TAIL_PLAYS, TAIL_ENDS } Tail;

static struct {
    float eq[EQ_BANDS];
    bool eq_on, night, level;
    int fade;
    bool touched;              /* volume-gain is ours */
    double sent;               /* the last gain that mpv got */
    double song, song_now;     /* the gain of the song: what it must be, and what it is (it moves slowly) */
    int64_t song_id;
    bool song_known, measured;

    mpv_handle *tail;
    Tail state;
    int64_t failed;            /* the second mpv could not play this item */
    int64_t from, to;          /* the items of the fade */
    double wanted, left, last; /* its length, what is left of it, the time of the last frame */
    double tail_song;          /* the gain of the song that ends */

    int sleep;
    double sleep_at;
} S;

/* ---- the filters ---- */

static void apply_eq(void) {
    char f[1300] = "@eq:";
    if (S.eq_on && !eq_flat(S.eq)) {
        eq_filter(S.eq, f + 4, sizeof f - 4);
        mpv_cmd("af", "add", f);
    } else mpv_cmd("af", "remove", "@eq");
}

static void keep_eq(void) {
    char t[128];
    eq_text(S.eq, t, sizeof t);
    pref_set_text("eq", t);
    pref_set_int("eq-on", S.eq_on);
}

bool sound_eq_on(void) { return S.eq_on; }
const float *sound_eq(void) { return S.eq; }
void sound_eq_turn(bool on) { S.eq_on = on; keep_eq(); apply_eq(); }

void sound_eq_band(int i, float gain) {
    bool was = S.eq_on && !eq_flat(S.eq);
    S.eq[i] = roundf(gain * 2) / 2;
    S.eq_on = true;
    keep_eq();
    if (!was || eq_flat(S.eq)) { apply_eq(); return; }
    char value[24], target[24];
    snprintf(value, sizeof value, "%.1f", (double)S.eq[i]);
    snprintf(target, sizeof target, "equalizer@b%d", i);
    const char *band[] = { "af-command", "eq", "g", value, target, NULL };
    int r = M.mpv_command(P.mpv, band);
    snprintf(value, sizeof value, "%.1fdB", (double)eq_pregain(S.eq));
    const char *pre[] = { "af-command", "eq", "volume", value, "volume@pre", NULL };
    if (r < 0 || M.mpv_command(P.mpv, pre) < 0) apply_eq();
}

void sound_eq_preset(int i) {
    memcpy(S.eq, eq_presets[i].gain, sizeof S.eq);
    S.eq_on = true;
    keep_eq();
    apply_eq();
}

bool sound_night_on(void) { return S.night; }
void sound_night_turn(bool on) {
    S.night = on;
    pref_set_int("night", on);
    if (on) mpv_cmd("af", "add", NIGHT); else mpv_cmd("af", "remove", "@night");
}

/* ---- the loudness ---- */

static bool has_tag_gain(void) {
    double v;
    return M.mpv_get_property(P.mpv, "current-tracks/audio/replaygain-track-gain", MPV_FORMAT_DOUBLE, &v) >= 0;
}

static void apply_level(void) {
    bool on = S.level && queue_music();
    /* the songs of an album keep the differences that the artist wanted, but only while they play in order */
    M.mpv_set_property_string(P.mpv, "replaygain", on ? Q.shuffle == SHUFFLE_OFF || Q.shuffle == SHUFFLE_ALBUMS ? "album" : "track" : "no");
    S.song_id = 0;
}

static void level_frame(void) {
    static PlistMode mode = PLIST_AUTO;
    static ShuffleKind kind;
    if (mode != Q.mode || kind != Q.shuffle) { mode = Q.mode; kind = Q.shuffle; if (S.level) apply_level(); }
    const PlistItem *it = queue_now();
    if (!S.level || !queue_music() || !it || it->kind != PLIST_SONG || !it->size) { S.song = 0; return; }
    if (P.ntracks == 0 || P.idle) return;
    if (S.song_id != it->id) { S.song_id = it->id; S.song_known = has_tag_gain(); S.measured = false; S.song = 0; }
    if (S.song_known) return;
    double g;
    if (!loud_of(it->path, it->size, it->written, true, &g)) return;
    S.song = g;
    S.song_known = S.measured = true;
    int next = queue_next_index();
    const PlistItem *n = next >= 0 ? &Q.l.v[next] : NULL;
    if (n && n->kind == PLIST_SONG && n->read && n->size) loud_of(n->path, n->size, n->written, false, &g);   /* the next one is ready then */
}

bool sound_level_on(void) { return S.level; }
bool sound_level_now(double *gain) { *gain = S.song; return S.level && S.song_known && S.measured; }
void sound_level_turn(bool on) { S.level = on; pref_set_int("level", on); apply_level(); }

/* ---- the fade between two songs ---- */

int  sound_fade(void) { return S.fade; }
void sound_set_fade(int s) { S.fade = s; pref_set_int("fade", s); }
const char *sound_tail_file(void) {
    int i = S.tail && S.from ? queue_find(S.from) : -1;
    return i < 0 ? NULL : Q.l.v[i].path;
}
bool sound_fading(void) { return S.state == TAIL_PLAYS; }

static void tail_gain(double db) {
    double v = fmax(-96, S.tail_song + db);
    M.mpv_set_property(S.tail, "volume-gain", MPV_FORMAT_DOUBLE, &v);
}

static void end_tail(void) {
    if (!S.tail || S.state == TAIL_ENDS) return;
    const char *quit[] = { "quit", NULL };
    if (S.state == TAIL_PLAYS) tail_gain(-90);
    M.mpv_command_async(S.tail, 0, quit);   /* its end can take a moment, so the window does not wait for it */
    S.state = TAIL_ENDS;
    S.from = S.to = 0;
}

static void copy_option(const char *name) {
    char *v = M.mpv_get_property_string(P.mpv, name);
    if (v) M.mpv_set_option_string(S.tail, name, v);
    M.mpv_free(v);
}

static void wake(void *user) { (void)user; bare_wake(); }

static void open_tail(const char *path, double at) {
    S.tail = M.mpv_create();
    if (!S.tail) return;
    static const char *const fixed[][2] = { { "config", "no" }, { "terminal", "no" }, { "vid", "no" }, { "sid", "no" }, { "audio-display", "no" }, { "idle", "yes" },
        { "pause", "yes" }, { "load-scripts", "no" }, { "ytdl", "no" }, { "media-controls", "no" }, { "hr-seek", "yes" }, { "vo", "null" }, { "input-default-bindings", "no" } };
    static const char *const same[] = { "ao", "audio-device", "volume", "volume-max", "mute", "speed", "af", "replaygain", "replaygain-preamp", "replaygain-clip", "replaygain-fallback",
        "audio-pitch-correction", "audio-buffer" };
    for (size_t i = 0; i < sizeof fixed / sizeof *fixed; i++) M.mpv_set_option_string(S.tail, fixed[i][0], fixed[i][1]);
    for (size_t i = 0; i < sizeof same / sizeof *same; i++) copy_option(same[i]);
    char start[32];
    snprintf(start, sizeof start, "%.3f", at);
    M.mpv_set_option_string(S.tail, "start", start);
    M.mpv_set_wakeup_callback(S.tail, wake, NULL);
    const char *load[] = { "loadfile", path, NULL };
    S.state = TAIL_OPENS;
    if (M.mpv_initialize(S.tail) < 0 || M.mpv_command_async(S.tail, 0, load) < 0) end_tail();
}

static void tail_events(void) {
    while (S.tail) {
        mpv_event *e = M.mpv_wait_event(S.tail, 0);
        if (e->event_id == MPV_EVENT_NONE) return;
        if (e->event_id == MPV_EVENT_PLAYBACK_RESTART && S.state == TAIL_OPENS) S.state = TAIL_READY;
        else if (e->event_id == MPV_EVENT_END_FILE && S.state == TAIL_PLAYS) end_tail();
        else if (e->event_id == MPV_EVENT_END_FILE && S.state != TAIL_ENDS) { S.failed = S.from; end_tail(); }
        else if (e->event_id == MPV_EVENT_SHUTDOWN) {
            M.mpv_terminate_destroy(S.tail);
            S.tail = NULL;
            S.state = TAIL_NONE;
        }
    }
}

static FadeSong fade_song(const PlistItem *it) { return (FadeSong){ it->artist, it->album, it->album_artist, it->disc, it->track, it->length }; }

/* The gain of the player for the fade. */
static double fade_frame(void) {
    tail_events();
    const PlistItem *it = queue_now();
    double now = bare_time(), step = now - S.last;
    S.last = now;
    if (S.state == TAIL_PLAYS) {
        if (!it || (it->id != S.to && it->id != S.from) || P.idle) { end_tail(); return 0; }
        int paused = P.pause, mute = P.mute;
        double volume = P.volume;
        M.mpv_set_property(S.tail, "pause", MPV_FORMAT_FLAG, &paused);
        M.mpv_set_property(S.tail, "mute", MPV_FORMAT_FLAG, &mute);
        if (volume >= 0) M.mpv_set_property(S.tail, "volume", MPV_FORMAT_DOUBLE, &volume);
        if (!P.pause) S.left -= step;
        if (S.left <= 0) { end_tail(); return 0; }
        double out, in;
        fade_gains(1 - S.left / S.wanted, &out, &in);
        tail_gain(out);
        bare_wake_in(0.03f);
        return in;
    }
    int next = queue_next_index();
    bool can = S.fade > 0 && it && it->id != S.failed && queue_music() && it && !P.pause && !P.eof && P.dur > 0 && P.pos >= 0 && next > Q.l.at && Q.repeat != PLIST_REPEAT_ONE && !P.loop_file &&
               P.ab_b < 0 && S.sleep != SLEEP_END && it->kind == PLIST_SONG && Q.l.v[next].kind == PLIST_SONG && !strstr(it->path, "://");
    if (!can || (S.from && S.from != it->id)) { if (S.state == TAIL_OPENS || S.state == TAIL_READY) end_tail(); return 0; }
    FadeSong a = fade_song(it), b = fade_song(&Q.l.v[next]);
    a.length = P.dur;
    double length = fade_seconds(S.fade, &a, &b), left = (P.dur - P.pos) / (P.speed > 0 ? P.speed : 1);
    if (length <= 0) return 0;
    if (S.state == TAIL_NONE && left < length + READY_BEFORE && left > length + 0.3) {
        int alone = 0;
        if (M.mpv_get_property(P.mpv, "audio-exclusive", MPV_FORMAT_FLAG, &alone) >= 0 && alone) return 0;   /* two outputs cannot share the device */
        S.from = it->id;
        open_tail(it->path, P.dur - length * (P.speed > 0 ? P.speed : 1));
    } else if (S.state == TAIL_READY && left <= length) {
        int off = 0;
        S.to = Q.l.v[next].id;
        S.wanted = S.left = length;
        S.tail_song = S.song_now;
        S.song_now = 0;   /* the next song starts at its own level */
        S.song_id = 0;
        S.state = TAIL_PLAYS;
        tail_gain(0);
        M.mpv_set_property(S.tail, "pause", MPV_FORMAT_FLAG, &off);
        mpv_cmd("playlist-next", NULL, NULL);
        bare_wake();
        return -90;
    }
    if (S.state != TAIL_NONE || left < length + READY_BEFORE + 1) bare_wake_in((float)fmax(0.01, fmin(0.1, fabs(left - length))));
    return 0;
}

void sound_seeked(void) {   /* a new song also gives this event: only a move inside the song ends the fade */
    const PlistItem *it = queue_now();
    if (S.state == TAIL_PLAYS && it && it->id == S.to && P.pos > S.wanted - S.left + 2) end_tail();
    else if (S.state == TAIL_OPENS || S.state == TAIL_READY) end_tail();
}

/* ---- the sleep timer ---- */

void sound_sleep(int minutes) {
    S.sleep = minutes;
    S.sleep_at = minutes > 0 ? bare_time() + minutes * 60.0 : 0;
    queue_hold_end(minutes == SLEEP_END);
    bare_wake();
}

int sound_sleep_kind(void) { return S.sleep; }
double sound_sleep_left(void) { return S.sleep > 0 ? fmax(0, S.sleep_at - bare_time()) : -1; }
bool sound_sleeps_at_end(void) { return S.sleep == SLEEP_END; }

static double sleep_frame(void) {
    if (S.sleep == SLEEP_END) {
        if (P.loop_file && Q.repeat == PLIST_REPEAT_ONE)   /* a song that repeats has no end */
            queue_set_repeat(pref_int("repeat", 0) ? PLIST_REPEAT_ALL : PLIST_REPEAT_OFF);
        if (P.eof) { mpv_set_flag("pause", true); sound_sleep(SLEEP_OFF); kit_say("The sleep timer stopped playback."); }
        return 0;
    }
    if (S.sleep <= 0) return 0;
    double left = S.sleep_at - bare_time();
    if (left <= 0) {
        mpv_set_flag("pause", true);
        S.sleep = SLEEP_OFF;
        kit_say("The sleep timer stopped playback.");
        return 0;
    }
    bare_wake_in(left < SLEEP_FADE + 1 ? 0.1f : 1.0f);
    return P.pause ? 0 : sleep_gain(left, SLEEP_FADE);
}

/* ---- all together ---- */

void sound_init(void) {
    eq_read(pref_text("eq", ""), S.eq);
    S.eq_on = pref_int("eq-on", 0) != 0;
    S.night = pref_int("night", 0) != 0;
    S.level = pref_int("level", 0) != 0;
    S.fade = pref_int("fade", 0);
    if (S.fade < 0 || S.fade > 12) S.fade = 0;
    if (S.eq_on && !eq_flat(S.eq)) apply_eq();
    if (S.night) sound_night_turn(true);
    if (S.level) apply_level();
}

void sound_loaded(void) { S.song_id = 0; }

void sound_frame(void) {
    static double last;
    double now = bare_time(), step = fmin(0.2, now - last);
    last = now;
    level_frame();
    double fade = fade_frame(), sleep = sleep_frame();
    /* a gain that comes while the song plays moves at 6 dB each second; at the start of a song it is there at once */
    if (P.pos < 1 || P.pause) S.song_now = S.song;
    else if (S.song_now != S.song) {
        double d = S.song - S.song_now, most = 6 * step;
        S.song_now = fabs(d) <= most ? S.song : S.song_now + (d > 0 ? most : -most);
        bare_wake_in(0.03f);
    }
    double gain = fmax(-96, S.song_now + fade + sleep);
    if (fabs(gain) < 0.001 && !S.touched) return;
    if (S.touched && fabs(gain - S.sent) < 0.01) return;
    S.touched = true;
    S.sent = gain;
    mpv_set_double("volume-gain", gain);
}

void sound_close(void) {
    loud_stop();
    if (S.tail) M.mpv_terminate_destroy(S.tail);
    S.tail = NULL;
}
