/* pages.c: see pages.h. */
#include "pages.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "covers.h"
#include "kit.h"
#include "loud.h"
#include "lyricjob.h"
#include "lyricmany.h"
#include "panel.h"
#include "queue.h"
#include "sound.h"
#include "store.h"
#include "ui.h"

#define HAND 4.0        /* seconds after a turn of the wheel until the words follow the song again */
#define LINES 1500
#define EARLY 2.0       /* seconds that a song is there before its words are looked for while the page is closed */

/* ---- lyrics ---- */

static struct {
    int64_t song;
    int64_t waits;           /* the song that is there since `since` */
    double since;
    bool read;               /* the tags of the song were there when the words were asked for */
    int active;
    double hand_until;
    float scroll;            /* where the page put the list */
    float top[LINES], height[LINES];   /* of each line, in the list, at the last frame */
    double shift;            /* seconds that the user moved the words. Above 0: later */
    char key[40];
} Y;

static uint64_t name_hash(const char *s) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 0x100000001B3ull;
    return h;
}

/* The words in the tags of the file that plays, for free(). */
static char *tag_words(void) {
    mpv_node m;
    char *out = NULL;
    if (M.mpv_get_property(P.mpv, "metadata", MPV_FORMAT_NODE, &m) < 0) return NULL;
    for (int i = 0; m.format == MPV_FORMAT_NODE_MAP && i < m.u.list->num; i++) {
        const char *k = m.u.list->keys[i];
        const mpv_node *v = &m.u.list->values[i];
        bool words = !_strnicmp(k, "lyrics", 6) || !_stricmp(k, "unsyncedlyrics") || !_stricmp(k, "syncedlyrics");
        if (!words || v->format != MPV_FORMAT_STRING || !v->u.string[0]) continue;
        if (out && _stricmp(k, "syncedlyrics")) continue;
        free(out);
        out = _strdup(v->u.string);
    }
    M.mpv_free_node_contents(&m);
    return out;
}

static void ask(const PlistItem *it, bool again) {
    char *tag = tag_words();
    lyricjob_ask(it, tag, again);
    free(tag);
}

void pages_frame(void) {
    const PlistItem *it = queue_now();
    if (!queue_music() || !it || it->kind != PLIST_SONG || P.idle || P.ntracks == 0) return;
    if (Y.song == it->id && (Y.read || !it->read)) return;
    if (side_open() != SIDE_LYRICS) {   /* a user who goes through the songs asks for none of them */
        if (!it->read) return;
        if (Y.waits != it->id) { Y.waits = it->id; Y.since = bare_time(); }
        double left = Y.since + EARLY - bare_time();
        if (left > 0) { bare_wake_in((float)left + 0.01f); return; }
    }
    Y.song = it->id;
    Y.read = it->read;
    Y.active = -1;
    Y.hand_until = 0;
    snprintf(Y.key, sizeof Y.key, "words-%016llx", (unsigned long long)name_hash(it->path));
    Y.shift = pref_int(Y.key, 0) / 1000.0;
    if (it->read) ask(it, false);
    bare_scroll_to(BARE_ID("ly_list"), -1, 0, true);
    Y.scroll = 0;
}

void pages_ask_words(void) {
    const PlistItem *it = queue_now();
    if (it && Y.song == it->id && Y.read) ask(it, false);
}

static void shift_by(double d) {
    Y.shift = round((Y.shift + d) * 10) / 10;
    pref_set_int(Y.key, (int)round(Y.shift * 1000));
}

static void note(const char *text, const char *button, bool *pressed) {
    bare_column(.width = BARE_GROW, .pad = { 40, 20, 40, 20 }, .gap = 14, .align = BARE_CENTER) {
        bare_text(text, .size = 13, .color = DIM, .align = BARE_CENTER);
        if (button && kit_button(BARE_ID("ly_do"), button, false, false)) *pressed = true;
    }
}

void lyrics_page(void) {
    const PlistItem *it = queue_now();
    const Lyrics *l;
    LyricFrom from;
    LyricState st = lyricjob_poll(&l, &from);
    bool again = false;
    if (!it || it->kind != PLIST_SONG || !it->read) { note(it ? "Reading the song\xE2\x80\xA6" : "Play a song to see its lyrics.", NULL, &again); return; }
    if (st == LYRIC_NONE || st == LYRIC_LOOKS) { note("Looking for lyrics\xE2\x80\xA6", NULL, &again); bare_wake_in(0.25f); return; }
    if (st == LYRIC_INSTRUMENTAL) { note("This song has no words.", NULL, &again); return; }
    if (st != LYRIC_FOUND) {
        note(st == LYRIC_OFFLINE ? "Lyrics need the internet, and it isn't there now." :
             !it->artist[0] || !it->title[0] ? "The search needs the artist and the title of the song. Get its song details first." :
             !covers_enabled() ? "Online search for music details is off in Conqueror's settings." : "No lyrics found for this song.",
             st == LYRIC_OFFLINE || (covers_enabled() && it->artist[0] && it->title[0]) ? "Search again" : NULL, &again);
        if (again) ask(it, true);
        return;
    }
    int n = l->n < LINES ? l->n : LINES, active = l->synced ? lyrics_at(l, P.pos - Y.shift) : -1;
    if (active >= n) active = n - 1;
    BareState list = { 0 };
    bare_column(.id = BARE_ID("ly_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 10, 10, 20, 10 }, .gap = 2,
                .a11y = { .role = BARE_ROLE_LIST, .label = "Lyrics" }) {
        list = bare_this();
        for (int i = 0; i < n; i++) {
            const char *text = l->v[i].text[0] ? l->v[i].text : l->synced ? "\xE2\x99\xAA" : " ";
            bool on = i == active;
            bare_row(.id = BARE_IDI("ly", i), .width = BARE_GROW, .pad = { 5, 8, 5, 8 }, .radius = 8, .hover = { .color = l->synced ? HOVER : BARE_CLEAR },
                     .cursor = l->synced ? BARE_CURSOR_HAND : BARE_CURSOR_DEFAULT, .focusable = l->synced,
                     .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = text, .selected = on }) {
                BareState s = bare_this();
                Y.top[i] = s.rect.y - list.rect.y + list.scroll.y;
                Y.height[i] = s.rect.h;
                if (l->synced && (s.clicked || kit_key_pressed(s))) {
                    char at[32];
                    snprintf(at, sizeof at, "%.3f", fmax(0, l->v[i].at + Y.shift));
                    mpv_cmd("seek", at, "absolute+exact");
                    Y.hand_until = 0;
                }
                bare_text(text, .size = 16, .weight = on ? BARE_SEMIBOLD : BARE_REGULAR, .line_height = 1.3f,
                          .color = on ? BARE_WHITE : !l->synced ? DIM : i < active ? BARE_RGBA(255, 255, 255, 95) : BARE_RGBA(255, 255, 255, 135));
            }
        }
        if (l->synced) bare_box(.height = 240);   /* the last line can come to the upper third too. Not padding: that can't shrink in a low window */
    }
    /* the line that is sung stays in the upper third, unless the user reads somewhere else */
    float moved = bare_wheel().y;
    if (list.hovered && moved != 0) Y.hand_until = bare_time() + HAND;
    if (l->synced && bare_time() >= Y.hand_until && list.rect.h > 0) {
        if (active != Y.active || Y.hand_until > 0) {
            float y = active < 0 ? 0 : fmaxf(0, Y.top[active] + Y.height[active] / 2 - list.rect.h * 0.33f);
            if (active < 0 || Y.height[active] > 0) { bare_scroll_to(BARE_ID("ly_list"), -1, y, false); Y.active = active; Y.hand_until = 0; }
        }
        if (!P.pause && active + 1 < n) bare_wake_in((float)fmax(0.02, fmin(1, l->v[active + 1].at + Y.shift - P.pos)));
    } else if (Y.hand_until > 0) bare_wake_in((float)fmax(0.02, Y.hand_until - bare_time()));
    kit_separator();
    bare_row(.width = BARE_GROW, .align = BARE_CENTER, .gap = 2, .pad = { 0, 0, 0, 6 }) {
        static const char *const names[] = { [LYRIC_FROM_FILE] = "From the .lrc file", [LYRIC_FROM_TAG] = "From the song file", [LYRIC_FROM_WEB] = "Lyrics from LRCLIB",
            [LYRIC_FROM_YOUTUBE] = "From YouTube" };
        bare_row(.pad = { 0, 8, 0, 0 }) bare_text(names[from], .size = 11.5f, .color = FAINT, .nowrap = true);
        if (from == LYRIC_FROM_FILE && lyricmany_saved(it->path)) { if (kit_button(BARE_ID("ly_undo"), "Undo", false, false)) lyricmany_undo(); }
        else if ((from == LYRIC_FROM_WEB || from == LYRIC_FROM_YOUTUBE) && lyricjob_folder() && kit_button(BARE_ID("ly_save"), "Save as .lrc", false, false)) lyricmany_save_one(it);
        bare_box(.width = BARE_GROW);
        if (l->synced) {
            char text[24];
            snprintf(text, sizeof text, fabs(Y.shift) < 0.05 ? "On time" : "%+.1f s", Y.shift);
            if (kit_icon_button(BARE_ID("ly_sooner"), "Lyrics sooner", IC_LEFT, 10, 26, false)) shift_by(-0.5);
            bare_text(text, .size = 11.5f, .color = DIM, .nowrap = true);
            if (kit_icon_button(BARE_ID("ly_later"), "Lyrics later", IC_CHEVRON, 10, 26, false)) shift_by(0.5);
        }
    }
}

/* ---- parts of the other pages ---- */

static double prop(const char *name, double def) {
    double v;
    return M.mpv_get_property(P.mpv, name, MPV_FORMAT_DOUBLE, &v) >= 0 ? v : def;
}

/* A slider for a number of mpv. */
static bool number(const char *key, const char *label, const char *name, float lo, float hi, float step, float def, const char *form) {
    float v = (float)prop(name, def);
    char text[24];
    snprintf(text, sizeof text, form, (double)v);
    if (!kit_slider(BARE_ID(key), label, text, &v, lo, hi, step, def)) return false;
    mpv_set_double(name, v);
    return true;
}

static void head(const char *text) {
    bare_row(.pad = { 10, 6, 4, 6 }) kit_heading(text);
}

/* Rows of chips: per of them in each row, i goes from 0 to n - 1. */
#define FLOW(i, n, per) \
    for (int r_ = 0; r_ < (n); r_ += (per)) \
        bare_row(.width = BARE_GROW, .gap = 2) for (int i = r_; i < (n) && i < r_ + (per); i++)

static const char *loud_help(void) {
    return loud_can() ? "Uses the ReplayGain tags, and measures songs without them." : "Uses the ReplayGain tags of the songs.";
}

#define PAGE(id_) bare_column(.id = BARE_ID(id_), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 0, 8, 12, 0 })

static void tracks(const char *type, const char *setting, bool second) {
    bool any = false;
    int n = 0;
    double chosen = -1;
    if (second) chosen = prop(setting, -1);
    for (int i = 0; i < P.ntracks; i++) if (!strcmp(P.tracks[i].type, type)) { n++; any = any || (second ? (double)P.tracks[i].id == chosen : P.tracks[i].selected); }
    if (!strcmp(type, "sub") && kit_menu_row(BARE_IDI("pg_off", second), second ? "No second subtitles" : "Off", "", !any)) mpv_cmd("set", setting, "no");
    int k = 0;
    for (int i = 0; i < P.ntracks; i++) {
        const Track *t = &P.tracks[i];
        if (strcmp(t->type, type)) continue;
        char label[192], id[24];
        k++;
        if (t->title[0] && t->lang[0]) snprintf(label, sizeof label, "%s (%s)", t->title, t->lang);
        else if (t->title[0] || t->lang[0]) snprintf(label, sizeof label, "%s", t->title[0] ? t->title : t->lang);
        else snprintf(label, sizeof label, "Track %d", k);
        bool on = second ? (double)t->id == chosen : t->selected;
        if (second && t->selected && !on) continue;   /* it shows already as the first one */
        if (kit_menu_row(BARE_IDI("pg_track", t->id * 8 + second * 2 + (type[0] == 'a')), label, t->external ? "file" : t->codec, on)) {
            snprintf(id, sizeof id, "%lld", (long long)t->id);
            mpv_cmd("set", setting, id);
        }
    }
    if (!n && type[0] == 'a') bare_row(.pad = { 6, 6, 6, 6 }) bare_text("This file has no sound.", .size = 12.5f, .color = FAINT);
}

/* ---- sound ---- */

static void equalizer(void) {
    bare_row(.width = BARE_GROW, .align = BARE_CENTER) {
        if (kit_switch(BARE_ID("eq_on"), "Equalizer", NULL, sound_eq_on())) sound_eq_turn(!sound_eq_on());
    }
    const float *g = sound_eq();
    int now = eq_find(g);
    bare_column(.width = BARE_GROW, .gap = 2, .opacity = sound_eq_on() ? 1 : 0.6f) {
        FLOW(i, eq_preset_count, 4)
            if (kit_chip(BARE_IDI("eq_preset", i), eq_presets[i].name, sound_eq_on() && i == now, BARE_ROLE_BUTTON)) sound_eq_preset(i);
    }
    bare_column(.width = BARE_GROW, .opacity = sound_eq_on() ? 1 : 0.6f) {
        for (int i = 0; i < EQ_BANDS; i++) {
            char label[24], text[16];
            float v = g[i];
            snprintf(label, sizeof label, eq_hz[i] < 1000 ? "%d Hz" : "%d kHz", eq_hz[i] < 1000 ? eq_hz[i] : eq_hz[i] / 1000);
            snprintf(text, sizeof text, v == 0 ? "0 dB" : "%+.1f dB", (double)v);
            if (kit_slider(BARE_IDI("eq_band", i), label, text, &v, -EQ_MAX, EQ_MAX, 0.5f, 0)) sound_eq_band(i, v);
        }
    }
}

static void sleep_part(void) {
    static const int minutes[] = { SLEEP_OFF, 15, 30, 45, 60, 90, SLEEP_END };
    head("SLEEP TIMER");
    bare_column(.width = BARE_GROW, .gap = 2) {
        FLOW(i, 7, 5) {
            char label[32];
            if (minutes[i] > 0) snprintf(label, sizeof label, "%d min", minutes[i]);
            else snprintf(label, sizeof label, "%s", minutes[i] == SLEEP_OFF ? "Off" : queue_music() ? "End of song" : "End of video");
            if (kit_chip(BARE_IDI("sleep", i), label, sound_sleep_kind() == minutes[i], BARE_ROLE_BUTTON)) sound_sleep(minutes[i]);
        }
    }
    double left = sound_sleep_left();
    if (left >= 0) {
        char t[32], text[80];
        kit_time(t, sizeof t, left);
        snprintf(text, sizeof text, "Playback stops in %s.", t);
        bare_row(.pad = { 4, 6, 4, 6 }) bare_text(text, .size = 12, .color = DIM);
    }
}

void sound_page(void) {
    PAGE("sound_page") {
        if (!queue_music()) {
            head("AUDIO TRACK");
            tracks("audio", "aid", false);
            number("a_delay", "Delay", "audio-delay", -5, 5, 0.05f, 0, "%+.2f s");
            if (kit_switch(BARE_ID("night"), "Night sound", "Makes quiet voices louder and loud scenes quieter.", sound_night_on())) sound_night_turn(!sound_night_on());
        } else {
            head("BETWEEN SONGS");
            if (kit_switch(BARE_ID("level"), "Same loudness for all songs", loud_help(), sound_level_on())) sound_level_turn(!sound_level_on());
            double gain;
            if (sound_level_now(&gain)) {
                char line[64];
                snprintf(line, sizeof line, "This song plays %.1f dB %s.", fabs(gain), gain < 0 ? "quieter" : "louder");
                bare_row(.pad = { 0, 6, 4, 6 }) bare_text(line, .id = BARE_ID("level_now"), .size = 12, .color = DIM);
            }
            float v = (float)sound_fade();
            char text[24];
            snprintf(text, sizeof text, sound_fade() ? "%d s" : "Off", sound_fade());
            if (kit_slider(BARE_ID("fade"), "Crossfade", text, &v, 0, 12, 1, 0)) sound_set_fade((int)roundf(v));
            if (sound_fading()) bare_row(.pad = { 0, 6, 4, 6 }) bare_text("Fading between two songs\xE2\x80\xA6", .size = 12, .color = DIM);
            bare_row(.pad = { 0, 6, 4, 6 }) bare_text("Songs that follow each other on an album play without a gap and without a fade.", .size = 11.5f, .color = FAINT);
        }
        kit_separator();
        equalizer();
        kit_separator();
        sleep_part();
    }
}

/* ---- picture ---- */

static void chips(const char *key, const char *setting, const char *const (*v)[2], int n) {
    char *now = M.mpv_get_property_string(P.mpv, setting);
    double have = now ? strtod(now, NULL) : 0;
    char *slash = now ? strchr(now, ':') : NULL;
    if (slash && strtod(slash + 1, NULL) > 0) have /= strtod(slash + 1, NULL);
    bare_column(.width = BARE_GROW, .gap = 2) {
        FLOW(i, n, 6) {
            double want = strtod(v[i][0], NULL);
            const char *c = strchr(v[i][0], ':');
            if (c) want /= strtod(c + 1, NULL);
            if (kit_chip(BARE_IDI(key, i), v[i][1], want <= 0 ? have <= 0 : fabs(have - want) < 0.005, BARE_ROLE_BUTTON)) mpv_cmd("set", setting, v[i][0]);
        }
    }
    M.mpv_free(now);
}

/* Without a window of its own, mpv draws into the memory and does not turn the picture there: a filter does it. */
static int turned;
static void turn(int i) {
    static const char *const filters[] = { "", "@turn:lavfi=[transpose=clock]", "@turn:lavfi=[hflip,vflip]", "@turn:lavfi=[transpose=cclock]" };
    turned = i;
    if (i) mpv_cmd("vf", "add", filters[i]); else mpv_cmd("vf", "remove", "@turn");
}

void picture_page(void) {
    static const char *const shapes[][2] = { { "-1", "Original" }, { "16:9", "16:9" }, { "4:3", "4:3" }, { "2.35:1", "2.35:1" }, { "1:1", "1:1" }, { "9:16", "9:16" } };
    static const char *const turns[][2] = { { "0", "0\xC2\xB0" }, { "90", "90\xC2\xB0" }, { "180", "180\xC2\xB0" }, { "270", "270\xC2\xB0" } };
    PAGE("picture_page") {
        head("SHAPE");
        chips("shape", "video-aspect-override", shapes, 6);
        bool fill = prop("panscan", 0) > 0.5;
        if (kit_switch(BARE_ID("fill"), "Fill the window", "Cuts the black bars and a part of the picture.", fill)) mpv_set_double("panscan", fill ? 0 : 1);
        number("zoom", "Zoom", "video-zoom", -1, 2, 0.05f, 0, "%+.2f");
        head("ROTATE");
        if (plat_playwin_video_id()) chips("turn", "video-rotate", turns, 4);
        else bare_row(.width = BARE_GROW, .gap = 2) {
            for (int i = 0; i < 4; i++) if (kit_chip(BARE_IDI("turn", i), turns[i][1], turned == i, BARE_ROLE_BUTTON)) turn(i);
        }
        head("COLOR");
        number("bright", "Brightness", "brightness", -100, 100, 1, 0, "%+.0f");
        number("contrast", "Contrast", "contrast", -100, 100, 1, 0, "%+.0f");
        number("satur", "Saturation", "saturation", -100, 100, 1, 0, "%+.0f");
        number("gamma", "Gamma", "gamma", -100, 100, 1, 0, "%+.0f");
        head("PLAYBACK");
        number("speed", "Speed", "speed", 0.25f, 3, 0.05f, 1, "%.2fx");
        bare_row(.width = BARE_GROW, .gap = 6, .pad = { 6, 0, 6, 0 }) {
            if (kit_button(BARE_ID("frame_back"), "Previous frame", false, false)) mpv_cmd("frame-back-step", NULL, NULL);
            if (kit_button(BARE_ID("frame_next"), "Next frame", false, false)) mpv_cmd("frame-step", NULL, NULL);
        }
        char text[96], a[24], b[24];
        kit_time(a, sizeof a, P.ab_a);
        kit_time(b, sizeof b, P.ab_b);
        if (P.ab_a < 0) snprintf(text, sizeof text, "Repeats a part of the video.");
        else if (P.ab_b < 0) snprintf(text, sizeof text, "Starts at %s. Now set the end.", a);
        else snprintf(text, sizeof text, "Repeats %s to %s.", a, b);
        bare_row(.width = BARE_GROW, .align = BARE_CENTER, .gap = 10) {
            if (kit_button(BARE_ID("ab"), P.ab_a < 0 ? "Set loop start" : P.ab_b < 0 ? "Set loop end" : "Clear loop", false, false)) mpv_cmd("ab-loop", NULL, NULL);
            bare_text(text, .size = 12, .color = DIM);
        }
        bare_row(.width = BARE_GROW, .gap = 6, .pad = { 6, 0, 6, 0 }) {
            if (kit_button(BARE_ID("shot"), "Take a screenshot", false, false)) { mpv_cmd("screenshot", NULL, NULL); kit_say("Screenshot saved to the desktop."); }
            if (kit_button(BARE_ID("shot_clean"), "Without subtitles", false, false)) { mpv_cmd("screenshot", "video", NULL); kit_say("Screenshot saved to the desktop."); }
        }
        if (kit_button(BARE_ID("pip"), "Picture in picture", false, false)) win_pip(true);
        if (P.nchapters > 0) {
            head("CHAPTERS");
            for (int i = 0; i < P.nchapters; i++) {
                char name[120], id[16];
                if (P.chapters[i].title[0]) snprintf(name, sizeof name, "%s", P.chapters[i].title);
                else snprintf(name, sizeof name, "Chapter %d", i + 1);
                kit_time(a, sizeof a, P.chapters[i].time);
                snprintf(id, sizeof id, "%d", i);
                if (kit_menu_row(BARE_IDI("chapter", i), name, a, i == P.chapter)) mpv_cmd("set", "chapter", id);
            }
        }
        bare_row(.pad = { 12, 0, 0, 0 }) {
            if (kit_button(BARE_ID("pic_reset"), "Reset the picture", false, false)) {
                static const char *const zero[] = { "panscan", "video-zoom", "video-rotate", "brightness", "contrast", "saturation", "gamma", "video-pan-x", "video-pan-y" };
                for (size_t i = 0; i < sizeof zero / sizeof *zero; i++) mpv_cmd("set", zero[i], "0");   /* as text: video-rotate does not take a number with a point */
                mpv_cmd("set", "video-aspect-override", "-1");
                mpv_set_double("speed", 1);
                if (turned) turn(0);
            }
        }
    }
}

/* ---- subtitles ---- */

void subs_page(void) {
    int n = 0;
    for (int i = 0; i < P.ntracks; i++) n += !strcmp(P.tracks[i].type, "sub");
    PAGE("subs_page") {
        head("SUBTITLES");
        tracks("sub", "sid", false);
        bare_row(.pad = { 6, 0, 6, 0 }) {
            if (kit_button(BARE_ID("sub_add"), "Open a subtitle file\xE2\x80\xA6", false, false)) bare_file_dialog(BARE_ID("subfile"), BARE_FILE_OPEN, "Subtitles:srt;ass;ssa;vtt;sub;sup|Any file:*", NULL);
        }
        number("s_delay", "Delay", "sub-delay", -10, 10, 0.1f, 0, "%+.1f s");
        if (number("s_size", "Size", "sub-scale", 0.5f, 2.5f, 0.05f, 1, "%.2fx")) pref_set_int("sub-scale", (int)roundf((float)prop("sub-scale", 1) * 100));
        if (number("s_pos", "Position", "sub-pos", 0, 100, 1, 100, "%.0f%%")) pref_set_int("sub-pos", (int)roundf((float)prop("sub-pos", 100)));
        if (n > 1) {
            head("SECOND SUBTITLES");
            tracks("sub", "secondary-sid", true);
        }
    }
}

void pages_init(void) {
    int size = pref_int("sub-scale", 100), pos = pref_int("sub-pos", 100);
    if (size != 100) mpv_set_double("sub-scale", size / 100.0);
    if (pos != 100) mpv_set_double("sub-pos", pos);
}
