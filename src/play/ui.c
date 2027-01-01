/* ui.c: the player's controls, drawn by Bare over the video. They fade in when the mouse moves or a key is pressed,
 * stay while paused, at the end, over a menu or while dragging, and fade out (cursor too) after a moment. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "art.h"
#include "details.h"
#include "kit.h"
#include "lyricmany.h"
#include "opts.h"
#include "panel.h"
#include "pages.h"
#include "picture.h"
#include "queue.h"
#include "sound.h"
#include "store.h"
#include "thumbs.h"
#include "ui.h"
#include "vis.h"
#include "vis_export.h"
#include "../plat/plat_text.h"
#include "../plat/plat_time.h"

#define HIDE_AFTER 2.2

typedef enum Menu { MENU_NONE, MENU_AUDIO, MENU_SUBS, MENU_SPEED, MENU_CONTEXT, MENU_ITEM, MENU_QUEUE, MENU_SORT, MENU_MODE, MENU_SHUFFLE, MENU_EXPORT } Menu;

static struct {
    Menu menu;
    BareVec2 menu_at;            /* a menu at the mouse: where it opened */
    float menu_h;                /* its height at the last frame */
    int64_t menu_item;           /* MENU_ITEM: the item of the queue */
    BareVec2 mouse;
    bool dragging, remaining;
    double drag_t, drag_sent_at;
    double click_at;             /* a single click waits to see if it's a double click */
    bool panel_hover;
    double upnext_at;            /* when the end was reached (0: not at the end) */
    bool upnext_cancelled;
    float volume;
    bool volume_drag;
    int right_again;             /* frames left for a right click that closed a menu: what is under it opens its own menu */
    bool over_ui;                /* the mouse is on a control: clicks there aren't the video's */
    /* The keyboard: Tab walks the controls (kbd), and the focused control takes Enter and Space. */
    bool kbd;                    /* the last focus move was Tab; a mouse move ends it */
    BareId focus;                /* Bare's focus at the last frame */
    BareId opener;               /* the control that opened the menu from the keyboard */
    BareId refocus;              /* focus this next frame (0: none) */
    bool blur;                   /* blur next frame */
    Menu last_menu;
} U;

static void volume_control(void);

#define MARK() do { if (bare_this().hovered) U.over_ui = true; } while (0)

/* ---- small pieces ---- */

static double now(void) { return bare_time(); }

/* ---- menus ---- */

static void track_label(const Track *t, int n, char *out, size_t cap) {
    char extra[64] = "";
    if (t->lang[0] && t->title[0]) snprintf(extra, sizeof extra, " (%s)", t->lang);
    if (t->title[0]) snprintf(out, cap, "%s%s", t->title, extra);
    else if (t->lang[0]) snprintf(out, cap, "%s", t->lang);
    else snprintf(out, cap, "Track %d", n);
}

static void tracks_menu(const char *type, const char *prop) {
    int n = 0;
    bool any_selected = false;
    for (int i = 0; i < P.ntracks; i++)
        if (!strcmp(P.tracks[i].type, type) && P.tracks[i].selected) any_selected = true;
    if (!strcmp(type, "sub") && kit_menu_row(BARE_ID("off"), "Off", "", !any_selected)) {
        mpv_cmd("set", prop, "no");
        U.menu = MENU_NONE;
    }
    for (int i = 0; i < P.ntracks; i++) {
        const Track *t = &P.tracks[i];
        if (strcmp(t->type, type)) continue;
        char label[192], id[24];
        track_label(t, ++n, label, sizeof label);
        if (kit_menu_row(BARE_IDI("track", t->id * 4 + (type[0] == 'a')), label, t->external ? "file" : t->codec, t->selected)) {
            snprintf(id, sizeof id, "%lld", (long long)t->id);
            mpv_cmd("set", prop, id);
            U.menu = MENU_NONE;
        }
    }
    if (!n && strcmp(type, "sub")) kit_menu_row(BARE_ID("none"), "None", "", false);
    if (!strcmp(type, "sub")) {
        kit_separator();
        if (kit_menu_row(BARE_ID("load"), "Load subtitles\xE2\x80\xA6", "", false)) {
            bare_file_dialog(BARE_ID("subfile"), BARE_FILE_OPEN, "Subtitles:srt;ass;ssa;vtt;sub;sup|Any file:*", NULL);
            U.menu = MENU_NONE;
        }
    }
}

static void speed_menu(void) {
    static const double speeds[] = { 0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0, 3.0 };
    for (size_t i = 0; i < sizeof speeds / sizeof speeds[0]; i++) {
        char label[16];
        snprintf(label, sizeof label, speeds[i] == 1.0 ? "Normal" : "%gx", speeds[i]);
        if (kit_menu_row(BARE_IDI("speed", (int)i), label, "", fabs(P.speed - speeds[i]) < 0.001)) {
            mpv_set_double("speed", speeds[i]);
            U.menu = MENU_NONE;
        }
    }
}

/* The menus of the panel (panel.c). They open at the mouse. */
static void open_menu(Menu m) {
    U.menu = m;
    U.menu_at = bare_mouse();
    U.menu_h = 0;
    bare_wake();
}
void ui_item_menu(int64_t id) { U.menu_item = id; open_menu(MENU_ITEM); }
bool ui_right_again(BareState s) {
    if (!U.right_again || U.menu != MENU_NONE || !s.hovered) return false;
    U.right_again = 0;
    return true;
}
void ui_queue_menu(void) { open_menu(MENU_QUEUE); }
static void sub_menu(Menu m) { U.menu = m; U.menu_h = 0; kit_focus_first = U.kbd; bare_wake(); }   /* at the place of the menu before it */
void ui_sort_menu(void) { sub_menu(MENU_SORT); }
void ui_mode_menu(void) { sub_menu(MENU_MODE); }

static bool want_details;
void ui_want_details(void) { want_details = true; }

static void context_menu(void) {
    if (kit_menu_row(BARE_ID("cx_pause"), P.pause ? "Play" : "Pause", "Space", false)) { mpv_cmd("cycle", "pause", NULL); U.menu = MENU_NONE; }
    if (kit_menu_row(BARE_ID("cx_full"), "Full screen", "F", P.fullscreen)) { mpv_cmd("cycle", "fullscreen", NULL); U.menu = MENU_NONE; }
    if (kit_menu_row(BARE_ID("cx_pip"), "Picture in picture", "Alt+P", P.pip)) { win_pip(!P.pip); U.menu = MENU_NONE; }
    if (vis_export_busy()) {
        if (kit_menu_row(BARE_ID("cx_cancel_export"), "Cancel export", "", false)) { vis_export_cancel(); U.menu = MENU_NONE; }
    } else if (vis_audio_only() && kit_menu_row(BARE_ID("cx_export"), "Export", ">", false)) {
        sub_menu(vis_export_open() ? MENU_EXPORT : MENU_NONE);
    }
    kit_separator();
    if (kit_menu_row(BARE_ID("cx_audio"), "Audio", ">", false)) U.menu = MENU_AUDIO;
    if (kit_menu_row(BARE_ID("cx_subs"), "Subtitles", ">", false)) U.menu = MENU_SUBS;
    char sp[16];
    snprintf(sp, sizeof sp, "%gx", P.speed > 0 ? P.speed : 1.0);
    if (kit_menu_row(BARE_ID("cx_speed"), "Speed", sp, false)) U.menu = MENU_SPEED;
    if (kit_menu_row(BARE_ID("cx_list"), queue_music() ? "Queue" : "Playlist", "Ctrl+L", side_open() == SIDE_QUEUE)) { side_toggle(SIDE_QUEUE); U.menu = MENU_NONE; }
    if (queue_music() && kit_menu_row(BARE_ID("cx_lyrics"), "Lyrics", "", side_open() == SIDE_LYRICS)) { side_toggle(SIDE_LYRICS); U.menu = MENU_NONE; }
    if (!queue_music() && kit_menu_row(BARE_ID("cx_picture"), "Picture and playback", "", side_open() == SIDE_PICTURE)) { side_toggle(SIDE_PICTURE); U.menu = MENU_NONE; }
    if (kit_menu_row(BARE_ID("cx_sound"), "Equalizer and sleep timer", "", side_open() == SIDE_SOUND)) { side_toggle(SIDE_SOUND); U.menu = MENU_NONE; }
    kit_separator();
    const char *ab = P.ab_a < 0 ? "Set loop start" : P.ab_b < 0 ? "Set loop end" : "Clear A-B loop";
    if (kit_menu_row(BARE_ID("cx_ab"), ab, "L", P.ab_a >= 0 && P.ab_b >= 0)) { mpv_cmd("ab-loop", NULL, NULL); U.menu = MENU_NONE; }
    if (kit_menu_row(BARE_ID("cx_loop"), queue_music() ? "Repeat this song" : "Repeat this video", "", P.loop_file)) {
        mpv_cmd("cycle-values", "loop-file", P.loop_file ? "no" : "inf");
        U.menu = MENU_NONE;
    }
    if (kit_menu_row(BARE_ID("cx_shot"), "Screenshot to Desktop", "S", false)) { mpv_cmd("screenshot", NULL, NULL); U.menu = MENU_NONE; }
    if (kit_menu_row(BARE_ID("cx_opts"), "All mpv options, commands and keys", "Ctrl+,", opts_open())) { opts_toggle(); U.menu = MENU_NONE; }
    if (kit_menu_row(BARE_ID("cx_stats"), "Statistics", "I", false)) {
        mpv_cmd("script-binding", "stats/display-stats-toggle", NULL);
        U.menu = MENU_NONE;
    }
    kit_separator();
    if (P.path[0] && !strstr(P.path, "://") && kit_menu_row(BARE_ID("cx_folder"), "Show in folder", "", false)) {
        wchar_t w[2048];
        if (plat_utf8_to_utf16(P.path, -1, w, 2048)) plat_playwin_show_in_folder(w);
        U.menu = MENU_NONE;
    }
    if (kit_menu_row(BARE_ID("cx_open"), "Open a file\xE2\x80\xA6", "", false)) {
        bare_file_dialog(BARE_ID("openfile"), BARE_FILE_OPEN, NULL, NULL);
        U.menu = MENU_NONE;
    }
    if (kit_menu_row(BARE_ID("cx_close"), "Close", "Q", false)) mpv_cmd("quit", NULL, NULL);
}

/* The open menu as a floating panel; true while it's open. */
static bool shuffle_menu(void) {
    static const char *const names[] = { "Off", "Smart", "Random", "Albums" }, *const help[] = { "", "No repeats of an artist", "Any order", "One after the other" };
    bool done = false;
    kit_heading("SHUFFLE");
    for (int i = SHUFFLE_OFF; i <= SHUFFLE_ALBUMS; i++)
        if (kit_menu_row(BARE_IDI("sh_kind", i), names[i], help[i], Q.shuffle == (ShuffleKind)i)) { queue_set_shuffle((ShuffleKind)i); done = true; }
    if (Q.shuffle != SHUFFLE_OFF) {
        kit_separator();
        if (kit_menu_row(BARE_ID("sh_again"), "Shuffle again", "", false)) { queue_set_shuffle(Q.shuffle); done = true; }
    }
    if (Q.shuffle == SHUFFLE_SMART) {
        bool on = pref_int("shuffle-learn", 0) != 0;
        if (kit_menu_row(BARE_ID("sh_learn"), "Learn from my plays", "", on)) { pref_set_int("shuffle-learn", !on); queue_set_shuffle(Q.shuffle); done = true; }
    }
    return done;
}

static void menu_panel(BareVec2 size) {
    if (U.menu == MENU_NONE) return;
    /* a click next to the menu closes it and does nothing else, also on the panel and the buttons */
    bool outside = false, right = false;
    bare_stack(.id = BARE_ID("menu_outside"), .position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = size.x, .height = size.y) {
        MARK();
        right = bare_this().right_clicked;
        outside = bare_this().clicked || right;
    }
    if (outside || bare_key_pressed(BARE_KEY_ESCAPE)) { U.menu = MENU_NONE; U.right_again = right ? 4 : 0; bare_wake(); return; }
    bool at_mouse = U.menu == MENU_CONTEXT || U.menu == MENU_ITEM || U.menu == MENU_QUEUE || U.menu == MENU_SORT || U.menu == MENU_MODE || U.menu == MENU_SHUFFLE || U.menu == MENU_EXPORT;
    float w = at_mouse ? 250.0f : 280.0f;
    float x, y;
    if (at_mouse) {
        x = fminf(U.menu_at.x, size.x - w - 8);
        y = fmaxf(fminf(U.menu_at.y, size.y - fminf(U.menu_h, size.y - 16) - 8), 8);
    } else {
        x = size.x - w - 24;
        y = -1;   /* above the controls: anchored at the bottom */
    }
    bare_column(.id = BARE_ID("menu"), .position = BARE_ABSOLUTE, .anchor = y < 0 ? BARE_BOTTOM_LEFT : BARE_TOP_LEFT,
                .x = x, .y = y < 0 ? -112 : y, .width = w, .max_height = at_mouse ? size.y - 16 : size.y - 140,
                .scroll = BARE_SCROLL_Y, .padding = 6, .gap = 1, .radius = 14, .color = BARE_RGBA(22, 22, 28, 240),
                .border = 1, .border_color = BARE_RGBA(255, 255, 255, 18), .shadow = SHADOW,
                .a11y = { .role = BARE_ROLE_MENU, .label = U.menu == MENU_AUDIO ? "Audio" : U.menu == MENU_SUBS ? "Subtitles" :
                                                           U.menu == MENU_SPEED ? "Speed" : U.menu == MENU_SHUFFLE ? "Shuffle" : U.menu == MENU_QUEUE ? "Queue options" : U.menu == MENU_SORT ? "Sort by" : U.menu == MENU_MODE ? "This queue is" : U.menu == MENU_ITEM ? "Item" :
                                                           U.menu == MENU_EXPORT ? "Export" : "Player" }) {
        MARK();
        if (bare_this().rect.h > 0 && U.menu_h != bare_this().rect.h) { U.menu_h = bare_this().rect.h; bare_wake(); }
        switch (U.menu) {
        case MENU_AUDIO:
            if (size.x < 560) {   /* a narrow window has no room for Volume in the controls */
                kit_heading("VOLUME");
                if (kit_focus_first) { bare_focus(BARE_ID("mute")); kit_focus_first = false; }   /* the menu's first control */
                bare_row(.width = BARE_GROW, .pad = { 0, 8, 4, 4 }, .gap = 4, .align = BARE_CENTER) { volume_control(); }
            }
            kit_heading("AUDIO");
            tracks_menu("audio", "aid");
            break;
        case MENU_SUBS: kit_heading("SUBTITLES"); tracks_menu("sub", "sid"); break;
        case MENU_SPEED: kit_heading("SPEED"); speed_menu(); break;
        case MENU_ITEM: if (side_item_menu(U.menu_item)) U.menu = MENU_NONE; break;
        case MENU_SHUFFLE: if (shuffle_menu()) U.menu = MENU_NONE; break;
        case MENU_SORT: if (side_sort_menu()) U.menu = MENU_NONE; break;
        case MENU_MODE: if (side_mode_menu()) U.menu = MENU_NONE; break;
        case MENU_QUEUE: if (side_queue_menu()) U.menu = MENU_NONE; break;
        case MENU_CONTEXT: context_menu(); break;
        case MENU_EXPORT: if (vis_export_menu()) U.menu = MENU_NONE; break;
        default: break;
        }
    }
}

/* ---- the timeline ---- */

static double chapter_at(double t, const char **title) {
    *title = NULL;
    double start = 0;
    for (int i = 0; i < P.nchapters; i++)
        if (P.chapters[i].time <= t) { *title = P.chapters[i].title; start = P.chapters[i].time; }
    return start;
}

static void timeline(void) {
    double dur = P.dur > 0 ? P.dur : 0;
    BareState s = bare_box(.id = BARE_ID("seek_probe"), .width = BARE_GROW, .height = 0);
    (void)s;
    char at_text[64], at_a[24], at_b[24];
    kit_time(at_a, sizeof at_a, U.dragging ? U.drag_t : P.pos);
    kit_time(at_b, sizeof at_b, dur);
    snprintf(at_text, sizeof at_text, "%s of %s", at_a, at_b);
    bare_stack(.id = BARE_ID("seek"), .width = BARE_GROW, .height = 22, .align = BARE_CENTER, .cursor = dur > 0 ? BARE_CURSOR_HAND : 0,
               .focusable = dur > 0,   /* the arrow keys seek (mpv's keys) */
               .a11y = { .role = BARE_ROLE_SLIDER, .label = "Position", .value = at_text, .read_only = dur <= 0,
                         .now = (float)(P.pos > 0 ? P.pos : 0), .max = (float)dur }) {
        BareState st = bare_this();
        float said;
        if (dur > 0 && bare_a11y_value(0, &said)) {   /* a screen reader set the position */
            char t[32];
            snprintf(t, sizeof t, "%.3f", (double)said);
            mpv_cmd("seek", t, "absolute+exact");
        }
        float w = st.rect.w > 0 ? st.rect.w : 1;
        float mx = bare_mouse().x - st.rect.x;
        double hover_t = dur * fmin(fmax(mx / w, 0), 1);
        if (st.pressed && dur > 0) {
            U.dragging = true;
            U.drag_t = hover_t;
            if (now() - U.drag_sent_at > 0.08) {
                char t[32];
                snprintf(t, sizeof t, "%.3f", hover_t);
                mpv_cmd("seek", t, "absolute+keyframes");
                U.drag_sent_at = now();
            }
        } else if (U.dragging) {
            U.dragging = false;
            char t[32];
            snprintf(t, sizeof t, "%.3f", U.drag_t);
            mpv_cmd("seek", t, "absolute+exact");
        }
        bool big = st.hovered || U.dragging;
        float th = big ? 6.0f : 4.0f;
        double at = U.dragging ? U.drag_t : P.pos;
        float f = dur > 0 && at >= 0 ? (float)fmin(at / dur, 1) : 0;
        float cache = dur > 0 && P.cache > 0 ? (float)fmin(P.cache / dur, 1) : 0;
        /* track, buffered, played */
        bare_stack(.width = BARE_GROW, .height = th, .radius = th / 2, .color = BARE_RGBA(255, 255, 255, 46), .clip = true,
                   .animate_layout = FADE) {
            if (cache > f) bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = BARE_PERCENT(cache * 100), .height = BARE_GROW,
                                    .color = BARE_RGBA(255, 255, 255, 40));
            if (P.ab_a >= 0 && dur > 0) {
                double b = P.ab_b >= 0 ? P.ab_b : (P.pos > P.ab_a ? P.pos : P.ab_a);
                bare_box(.position = BARE_ABSOLUTE, .x = (float)(P.ab_a / dur) * w, .y = 0, .width = (float)((b - P.ab_a) / dur) * w + 2,
                         .height = BARE_GROW, .color = BARE_RGBA(255, 196, 60, 150));
            }
            bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = BARE_PERCENT(f * 100), .height = BARE_GROW, .color = ACCENT);
            for (int i = 0; i < P.nchapters && dur > 0; i++) {   /* chapter marks: small gaps */
                if (P.chapters[i].time <= 0.5) continue;
                bare_box(.position = BARE_ABSOLUTE, .x = (float)(P.chapters[i].time / dur) * w - 1, .y = 0, .width = 2,
                         .height = BARE_GROW, .color = BARE_RGBA(10, 10, 14, 220));
            }
        }
        /* the knob. Its position is instant: it moves with the clock in each frame, and an animated position never
         * settles, so each frame asked for one more frame (about 200 frames each second, also while minimized). */
        bare_box(.position = BARE_ABSOLUTE, .x = f * w - 7, .y = 4, .width = 14, .height = 14, .radius = 7, .color = BARE_WHITE,
                 .scale = big ? 1.0f : BARE_ZERO, .shadow = { 0, 1, 4, 0, BARE_RGBA(0, 0, 0, 120) }, .animate = FADE,
                 .animate_layout = BARE_INSTANT, .passthrough = true);
        /* hovering: the time there, its chapter and a picture from it */
        if ((st.hovered || U.dragging) && dur > 0) {
            double t = U.dragging ? U.drag_t : hover_t;
            const char *chap;
            chapter_at(t, &chap);
            char label[32];
            kit_time(label, sizeof label, t);
            BareImage pic = thumbs_at(t / dur);
            BareVec2 ps = pic ? bare_image_size(pic) : (BareVec2){ 0, 0 };
            float pw = pic && ps.x > 0 ? 192.0f : 0.0f, ph = pic && ps.x > 0 ? 192.0f * ps.y / ps.x : 0.0f;
            float boxw = pw > 0 ? pw + 8 : 96;
            float x = fminf(fmaxf(mx - boxw / 2, -st.rect.x + 8), w - boxw);
            bare_column(.position = BARE_ABSOLUTE, .anchor = BARE_BOTTOM_LEFT, .x = x, .y = -30, .width = boxw, .padding = 4, .gap = 4,
                        .radius = 12, .color = BARE_RGBA(14, 14, 18, 235), .shadow = SHADOW, .align = BARE_CENTER, .passthrough = true) {
                MARK();
                if (pw > 0) bare_box(.width = pw, .height = ph, .radius = 8, .image = pic);
                if (chap && chap[0]) bare_text(chap, .size = 12, .color = DIM, .nowrap = true, .ellipsis = true, .max_lines = 1);
                bare_text(label, .size = 13, .weight = BARE_SEMIBOLD, .color = BARE_WHITE, .nowrap = true);
            }
        }
    }
}

/* ---- the parts of the screen ---- */

static void top_bar(BareVec2 size, bool show) {
    bare_row(.id = BARE_ID("top"), .position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = size.x, .height = 52, .pad = { 10, 10, 0, 16 },
             .gap = 4, .align = BARE_START, .opacity = show ? 1 : BARE_ZERO, .passthrough = !show, .animate = FADE,
             .window_drag = !P.fullscreen) {
        bare_row(.pad = { 7, 14, 7, 14 }, .radius = 12, .color = PANEL, .max_width = size.x * 0.6f, .passthrough = true) {
            MARK();
            const PlistItem *it = queue_now();
            char song[620];
            if (it && it->kind == PLIST_SONG && it->artist[0]) snprintf(song, sizeof song, "%.300s \xE2\x80\x93 %.300s", it->artist, it->title);
            else if (it && it->kind == PLIST_SONG && !strstr(it->path, "://")) queue_title(it, song, sizeof song);
            else snprintf(song, sizeof song, "%s", P.title[0] ? P.title : "Conqueror Player");
            bare_text(song, .size = 13, .weight = BARE_SEMIBOLD, .color = BARE_WHITE,
                      .nowrap = true, .ellipsis = true, .max_lines = 1);
        }
        bare_box(.width = BARE_GROW, .height = 1, .passthrough = true);
        bare_row(.radius = 12, .color = PANEL, .padding = 2, .gap = 2) {
            MARK();
            if (kit_icon_button(BARE_ID("w_pip"), "Picture in picture", IC_PIP, 13, 34, P.pip)) win_pip(!P.pip);
            if (!P.fullscreen && kit_icon_button(BARE_ID("w_min"), "Minimize", IC_MIN, 11, 34, false)) win_minimize();
            if (P.fullscreen) {
                if (kit_icon_button(BARE_ID("w_unfull"), "Exit full screen", IC_UNFULL, 12, 34, false)) mpv_set_flag("fullscreen", false);
            } else if (kit_icon_button(BARE_ID("w_max"), plat_playwin_maximized() ? "Restore" : "Maximize", plat_playwin_maximized() ? IC_RESTORE : IC_MAX, 11, 34, false)) {
                bare_window_maximize();
            }
            if (kit_icon_button(BARE_ID("w_close"), "Close", IC_CLOSE, 11, 34, false)) mpv_cmd("quit", NULL, NULL);
        }
    }
}

static void volume_control(void) {
    if (kit_icon_button(BARE_ID("mute"), P.mute || P.volume <= 0 ? "Unmute" : "Mute", P.mute || P.volume <= 0 ? IC_MUTE : IC_VOLUME, 15, 36, false)) mpv_cmd("cycle", "mute", NULL);
    if (!U.volume_drag) U.volume = (float)P.volume;
    float v = U.volume;
    if (bare_slider(&v, 0, 100, .id = BARE_ID("volume"), .width = 84, .a11y = { .label = "Volume" })) {
        U.volume = v;
        mpv_set_double("volume", v);
        if (P.mute) mpv_set_flag("mute", false);
    }
    U.volume_drag = bare_this().pressed;
}

static void play_button(float size, float box) {
    bool stopped = P.pause || P.eof;
    if (!kit_icon_button(BARE_ID("play"), stopped ? "Play" : "Pause", stopped ? IC_PLAY : IC_PAUSE, size, box, false)) return;
    if (P.eof) mpv_cmd("seek", "0", "absolute");
    mpv_set_flag("pause", !stopped);
}

static void time_text(void) {
    char a[24], b[24], t[64];
    kit_time(a, sizeof a, U.dragging ? U.drag_t : P.pos);
    kit_time(b, sizeof b, U.remaining && P.dur > 0 ? P.dur - (P.pos > 0 ? P.pos : 0) : P.dur);
    snprintf(t, sizeof t, P.dur > 0 ? (U.remaining ? "%s / -%s" : "%s / %s") : "%s", a, b);
    bare_row(.id = BARE_ID("time"), .pad = { 4, 8, 4, 8 }, .radius = 8, .hover = { .color = HOVER },
             .cursor = BARE_CURSOR_HAND, .focusable = true,
             .a11y = { .role = BARE_ROLE_BUTTON, .label = t, .help = U.remaining ? "Show the length" : "Show the time left" }) {
        if (bare_this().clicked || kit_key_pressed(bare_this())) U.remaining = !U.remaining;
        bare_text(t, .size = 13, .color = BARE_WHITE, .nowrap = true);
    }
}

static void full_button(void) {
    if (kit_icon_button(BARE_ID("full"), P.fullscreen ? "Exit full screen" : "Full screen", P.fullscreen ? IC_UNFULL : IC_FULL, 14, 36, false)) mpv_cmd("cycle", "fullscreen", NULL);
}

static void video_buttons(bool compact) {
    bool more = Q.l.n > 1;
    if (more && kit_icon_button(BARE_ID("prev"), "Previous", IC_PREV, 14, 36, false)) queue_step(-1);
    play_button(18, 40);
    if (more && kit_icon_button(BARE_ID("next"), "Next", IC_NEXT, 14, 36, false)) queue_step(1);
    time_text();
    const char *chap;
    chapter_at(P.pos, &chap);
    if (!compact && chap && chap[0]) bare_text(chap, .size = 12, .color = DIM, .nowrap = true, .ellipsis = true, .max_lines = 1);
    bare_box(.width = BARE_GROW);
    if (!compact) {
        char sp[16], sp_name[32];
        snprintf(sp, sizeof sp, "%gx", P.speed > 0 ? P.speed : 1.0);
        snprintf(sp_name, sizeof sp_name, "Speed %s", sp);
        bare_row(.id = BARE_ID("speed_btn"), .height = 32, .pad = { 0, 8, 0, 8 }, .radius = 9, .align = BARE_CENTER,
                 .a11y = { .role = BARE_ROLE_BUTTON, .label = sp_name },
                 .color = fabs(P.speed - 1) > 0.001 ? BARE_RGBA(72, 160, 255, 70) : BARE_CLEAR,
                 .hover = { .color = HOVER }, .cursor = BARE_CURSOR_HAND, .focusable = true) {
            if (bare_this().clicked || kit_key_pressed(bare_this())) U.menu = U.menu == MENU_SPEED ? MENU_NONE : MENU_SPEED;
            bare_text(sp, .size = 12, .weight = BARE_SEMIBOLD, .color = BARE_WHITE, .nowrap = true);
        }
        if (sound_sleep_kind() && kit_icon_button(BARE_ID("sleep_on"), "Sleep timer", IC_TIMER, 14, 36, true)) side_toggle(SIDE_SOUND);
        if (kit_icon_button(BARE_ID("list"), "Playlist", IC_LIST, 14, 36, side_open() == SIDE_QUEUE)) side_toggle(SIDE_QUEUE);
    }
    if (kit_icon_button(BARE_ID("audio"), "Audio track", IC_AUDIO, 14, 36, U.menu == MENU_AUDIO)) U.menu = U.menu == MENU_AUDIO ? MENU_NONE : MENU_AUDIO;
    if (kit_icon_button(BARE_ID("subs"), "Subtitles", IC_SUBS, 15, 36, U.menu == MENU_SUBS)) U.menu = U.menu == MENU_SUBS ? MENU_NONE : MENU_SUBS;
    if (!compact) volume_control();
    if (kit_icon_button(BARE_ID("settings"), "Options", IC_SETTINGS, 15, 36, opts_open())) opts_toggle();
    full_button();
}

static bool shuffle_icon(void) {
    static const char *const names[] = { "Shuffle: off", "Shuffle: smart", "Shuffle: random", "Shuffle: albums" };
    return kit_icon_button(BARE_ID("shuffle"), names[Q.shuffle], IC_SHUFFLE, 14, 36, Q.shuffle != SHUFFLE_OFF);
}

static void shuffle_button(void) {
    bool turn = false;
    bare_row(.id = BARE_ID("shuffle_box")) {
        if (bare_this().right_clicked || ui_right_again(bare_this())) open_menu(MENU_SHUFFLE);
        turn = shuffle_icon();
    }
    if (turn) queue_set_shuffle(Q.shuffle == SHUFFLE_OFF ? queue_shuffle_kind() : SHUFFLE_OFF);
}

static void repeat_button(void) {
    static const char *const names[] = { "Repeat: off", "Repeat: all", "Repeat: one" };
    if (kit_icon_button(BARE_ID("repeat"), names[Q.repeat], Q.repeat == PLIST_REPEAT_ONE ? IC_REPEAT_ONE : IC_REPEAT, 14, 36, Q.repeat != PLIST_REPEAT_OFF))
        queue_set_repeat(Q.repeat == PLIST_REPEAT_OFF ? PLIST_REPEAT_ALL : Q.repeat == PLIST_REPEAT_ALL ? PLIST_REPEAT_ONE : PLIST_REPEAT_OFF);
}

/* Cover and names, the transport in the middle, and the rest at the right. */
static void music_buttons(BareVec2 size, bool compact) {
    const PlistItem *it = queue_now();
    bool wide = size.x >= 760;
    if (it && !compact) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
            char title[300], sub[600];
            queue_title(it, title, sizeof title);
            snprintf(sub, sizeof sub, "%s%s%s", it->artist, it->artist[0] && it->album[0] ? "  \xC2\xB7  " : "", it->album);
            art_box(it, 44, 44, 8);
            bare_column(.width = BARE_GROW, .gap = 1) {
                bare_text(title, .id = BARE_ID("now_title"), .size = 13.5f, .weight = BARE_SEMIBOLD, .color = BARE_WHITE, .nowrap = true, .ellipsis = true, .max_lines = 1);
                if (sub[0]) bare_text(sub, .size = 12, .color = DIM, .nowrap = true, .ellipsis = true, .max_lines = 1);
            }
        }
    }
    bare_row(.gap = 2, .align = BARE_CENTER) {
        shuffle_button();
        if (kit_icon_button(BARE_ID("prev"), "Previous", IC_PREV, 15, 38, false)) queue_step(-1);
        play_button(20, 44);
        if (kit_icon_button(BARE_ID("next"), "Next", IC_NEXT, 15, 38, false)) queue_step(1);
        repeat_button();
    }
    bare_row(.width = BARE_GROW, .gap = 2, .align = BARE_CENTER, .justify = BARE_END) {
        if (!compact) time_text();
        if (sound_sleep_kind() && kit_icon_button(BARE_ID("sleep_on"), "Sleep timer", IC_TIMER, 14, 36, true)) side_toggle(SIDE_SOUND);
        if (!compact && kit_icon_button(BARE_ID("lyrics"), "Lyrics", IC_LYRICS, 14, 36, side_open() == SIDE_LYRICS)) side_toggle(SIDE_LYRICS);
        if (kit_icon_button(BARE_ID("list"), "Queue", IC_LIST, 14, 36, side_open() == SIDE_QUEUE)) side_toggle(SIDE_QUEUE);
        if (wide) volume_control();
        if (kit_icon_button(BARE_ID("settings"), "Options", IC_SETTINGS, 15, 36, opts_open())) opts_toggle();
        if (wide) full_button();
    }
}

/* The file has no video and no cover: what mpv drew last is of the file before it. */
static bool no_picture(void) {
    for (int i = 0; i < P.ntracks; i++) if (!strcmp(P.tracks[i].type, "video")) return false;
    return P.ntracks > 0;
}

/* A song without a picture in its file, and no visualizer: the cover in the middle of the window. */
static void big_cover(BareVec2 size) {
    const PlistItem *it = queue_now();
    if (!it || it->kind != PLIST_SONG || !queue_music() || P.idle || vis_active() || size.x < 420 || size.y < 420) return;
    double since = bare_time() - P.loaded_at;   /* mpv adds a picture that is next to the song a moment after the load */
    if (!no_picture()) return;   /* mpv shows it */
    if (since < 0.4) { bare_wake_in(0.4f); return; }
    float room = size.x - side_width(size), s = fminf(fminf(room * 0.7f, size.y - 260), 460);
    bare_column(.position = BARE_ABSOLUTE, .x = (room - s) / 2, .y = (size.y - 110 - s) / 2, .width = s, .gap = 10, .align = BARE_CENTER, .passthrough = true) {
        const char *label = art_label(art_box(it, s, s, 14));
        if (label[0]) bare_text(label, .size = 11.5f, .color = FAINT, .nowrap = true);
    }
}

static void bottom_panel(BareVec2 size, bool show) {
    bool compact = size.x < 560;
    bare_row(.position = BARE_ABSOLUTE, .anchor = BARE_BOTTOM_LEFT, .x = 0, .y = 0, .width = size.x, .pad = { 0, 16, 16, 16 },
             .justify = BARE_CENTER, .opacity = show ? 1 : BARE_ZERO, .passthrough = !show, .animate = FADE) {
        bare_column(.id = BARE_ID("panel"), .width = BARE_GROW, .max_width = 1100, .pad = { 8, 14, 8, 14 }, .gap = 4,
                    .radius = 18, .color = PANEL, .shadow = SHADOW, .border = 1, .border_color = BARE_RGBA(255, 255, 255, 14)) {
            U.panel_hover = bare_this().hovered;
            MARK();
            timeline();
            bare_row(.width = BARE_GROW, .gap = 2, .align = BARE_CENTER) {
                if (queue_music()) music_buttons(size, compact);
                else video_buttons(compact);
            }
        }
    }
}

/* The next file in the playlist, as a card near the end, playing by itself after a few seconds. */
static void up_next(BareVec2 size) {
    int next = P.eof && !queue_music() ? queue_next_index() : -1;
    if (next < 0) { U.upnext_at = 0; U.upnext_cancelled = false; return; }
    if (U.upnext_at == 0) U.upnext_at = now();
    if (U.upnext_cancelled || sound_sleeps_at_end()) return;
    bool hand = !pref_int("autoplay", 1);
    double left = 8 - (now() - U.upnext_at);
    if (left <= 0) {
        U.upnext_at = 0;
        queue_play(next);
        return;
    }
    if (hand) U.upnext_at = now();   /* the card waits */
    else bare_wake_in(0.25f);
    const PlistItem *e = &Q.l.v[next];
    char title[300];
    queue_title(e, title, sizeof title);
    bare_column(.position = BARE_ABSOLUTE, .anchor = BARE_BOTTOM_RIGHT, .x = -24 - side_width(size), .y = -120, .width = fminf(320, size.x - 48 - side_width(size)), .padding = 14,
                .gap = 8, .radius = 16, .color = BARE_RGBA(22, 22, 28, 235), .shadow = SHADOW,
                .a11y = { .role = BARE_ROLE_GROUP, .label = "Up next" }) {
        MARK();
        char head[48];
        if (hand) snprintf(head, sizeof head, "UP NEXT");
        else snprintf(head, sizeof head, "UP NEXT IN %d", (int)ceil(left));
        kit_heading(head);
        bare_text(title, .size = 14, .weight = BARE_SEMIBOLD, .color = BARE_WHITE, .max_lines = 2,
                  .ellipsis = true);
        bare_row(.gap = 8) {
            bare_row(.pad = { 7, 14, 7, 12 }, .gap = 6, .radius = 10, .color = ACCENT, .align = BARE_CENTER, .press = { .scale = 0.95f },
                     .cursor = BARE_CURSOR_HAND, .a11y = { BARE_ROLE_BUTTON }, .focusable = true) {
                if (bare_this().clicked || kit_key_pressed(bare_this())) { U.upnext_at = 0; queue_play(next); }
                kit_icon(IC_PLAY, 11, BARE_WHITE);
                bare_text("Play now", .size = 13, .weight = BARE_SEMIBOLD, .color = BARE_WHITE);
            }
            bare_row(.pad = { 7, 14, 7, 14 }, .radius = 10, .color = HOVER, .press = { .scale = 0.95f }, .cursor = BARE_CURSOR_HAND,
                     .a11y = { BARE_ROLE_BUTTON }, .focusable = true) {
                if (bare_this().clicked || kit_key_pressed(bare_this())) U.upnext_cancelled = true;
                bare_text("Cancel", .size = 13, .color = BARE_WHITE);
            }
        }
    }
}

static void centre(BareVec2 size, bool show) {
    if (P.idle && !P.path[0]) {   /* nothing loaded */
        bare_column(.position = BARE_ABSOLUTE, .anchor = BARE_MIDDLE, .x = 0, .y = 0, .gap = 14, .align = BARE_CENTER, .padding = 28,
                    .radius = 22, .color = PANEL) {
            MARK();
            kit_icon(IC_OPEN, 34, DIM);
            bare_text("Drop videos or songs here", .size = 18, .weight = BARE_SEMIBOLD, .color = BARE_WHITE);
            bare_row(.pad = { 9, 18, 9, 18 }, .radius = 12, .color = ACCENT, .press = { .scale = 0.95f }, .cursor = BARE_CURSOR_HAND,
                     .a11y = { BARE_ROLE_BUTTON }, .focusable = true) {
                if (bare_this().clicked || kit_key_pressed(bare_this())) bare_file_dialog(BARE_ID("openfile"), BARE_FILE_OPEN, NULL, NULL);
                bare_text("Open a file", .size = 14, .weight = BARE_SEMIBOLD, .color = BARE_WHITE);
            }
        }
        return;
    }
    bool replay = P.eof && queue_next_index() < 0;
    if (!(P.pause || replay) || U.dragging || P.idle) return;
    float d = size.x < 500 ? 56.0f : 76.0f;
    bare_row(.id = BARE_ID("big"), .position = BARE_ABSOLUTE, .anchor = BARE_MIDDLE, .x = 0, .y = 0, .width = d, .height = d, .radius = d / 2,
             .align = BARE_CENTER, .justify = BARE_CENTER, .color = BARE_RGBA(10, 10, 14, 150), .hover = { .color = BARE_RGBA(72, 160, 255, 200) },
             .press = { .scale = 0.92f }, .opacity = show || P.pause ? 1 : BARE_ZERO, .cursor = BARE_CURSOR_HAND, .animate = FADE,
             .shadow = SHADOW, .a11y = { .role = BARE_ROLE_BUTTON, .label = replay ? "Play again" : "Play" }) {
        MARK();
        if (bare_this().right_clicked) open_menu(MENU_CONTEXT);
        if (bare_this().clicked) {
            if (replay) mpv_cmd("seek", "0", "absolute");
            mpv_set_flag("pause", false);
        }
        bare_box(.width = replay ? 0 : d * 0.06f);   /* the play triangle looks centred a little to the right */
        kit_icon(replay ? IC_REPLAY : IC_PLAY, d * 0.36f, BARE_WHITE);
    }
}

static void pip_controls(BareVec2 size, bool show) {
    bare_row(.position = BARE_ABSOLUTE, .anchor = BARE_TOP_RIGHT, .x = -6, .y = 6, .gap = 2, .radius = 10, .color = PANEL, .padding = 2,
             .opacity = show ? 1 : BARE_ZERO, .passthrough = !show, .animate = FADE) {
        MARK();
        if (kit_icon_button(BARE_ID("pip_back"), "Back to the full window", IC_BACK, 12, 30, false)) win_pip(false);
        if (kit_icon_button(BARE_ID("pip_close"), "Close", IC_CLOSE, 10, 30, false)) mpv_cmd("quit", NULL, NULL);
    }
    bare_row(.position = BARE_ABSOLUTE, .anchor = BARE_MIDDLE, .x = 0, .y = 0, .opacity = show ? 1 : BARE_ZERO, .passthrough = !show,
             .animate = FADE, .radius = 24, .color = PANEL, .padding = 2) {
        MARK();
        if (kit_icon_button(BARE_ID("pip_play"), P.pause ? "Play" : "Pause", P.pause ? IC_PLAY : IC_PAUSE, 18, 44, false)) mpv_cmd("cycle", "pause", NULL);
    }
    float f = P.dur > 0 && P.pos >= 0 ? (float)fmin(P.pos / P.dur, 1) : 0;
    bare_box(.position = BARE_ABSOLUTE, .anchor = BARE_BOTTOM_LEFT, .x = 0, .y = 0, .width = BARE_PERCENT(f * 100), .height = 3, .color = ACCENT,
             .passthrough = true);
    (void)size;
}

/* ---- each frame ---- */

void ui_start_done(void) {
    if (!P.start[0]) return;   /* --start was for the file Conqueror asked for, not the rest of the folder */
    P.start[0] = 0;
    M.mpv_set_property_string(P.mpv, "start", "none");
}

void ui_file_loaded(void) {
    sound_loaded();
    U.upnext_at = 0;
    U.upnext_cancelled = false;
    ui_start_done();
    thumbs_open(P.path);
}

bool ui_key(PlatPlayKey vk) {
    bool ctrl = plat_playwin_held(PLAT_PLAYMOD_CTRL);
    if (vk == PLAT_PLAYKEY_COMMA && ctrl) { opts_toggle(); return true; }
    if (vk == PLAT_PLAYKEY_ESCAPE && opts_open()) { opts_toggle(); return true; }
    if (vk == PLAT_PLAYKEY_ESCAPE && U.menu != MENU_NONE) { U.menu = MENU_NONE; bare_wake(); return true; }
    if (vk == PLAT_PLAYKEY_ESCAPE && ((U.kbd && U.focus) || kit_typing())) { U.blur = true; bare_wake(); return true; }   /* back to the video's keys */
    if (vk == PLAT_PLAYKEY_ESCAPE && P.pip) { win_pip(false); return true; }
    /* Alt+P: mpv keeps P (pause) and Shift+P */
    if (vk == PLAT_PLAYKEY_P && plat_playwin_held(PLAT_PLAYMOD_ALT) && !ctrl && !plat_playwin_held(PLAT_PLAYMOD_SHIFT)) {
        win_pip(!P.pip);
        return true;
    }
    return false;
}

bool ui_wants_key(PlatPlayKey vk) {
    if (plat_playwin_held(PLAT_PLAYMOD_CTRL) || plat_playwin_held(PLAT_PLAYMOD_ALT)) return false;
    if (vk == PLAT_PLAYKEY_TAB) { U.kbd = true; bare_wake(); return true; }
    if (vk == PLAT_PLAYKEY_ESCAPE && U.menu == MENU_NONE && !opts_open() && (details_is_open() || side_dragging())) return true;
    if (vk == PLAT_PLAYKEY_ESCAPE && U.menu == MENU_NONE && !opts_open() && vis_has_panel()) return true;
    if (!U.kbd || !U.focus) return false;
    if (vk == PLAT_PLAYKEY_RETURN || vk == PLAT_PLAYKEY_SPACE) return true;
    if (vk == PLAT_PLAYKEY_DELETE) return side_open() == SIDE_QUEUE;
    bool arrow = vk == PLAT_PLAYKEY_LEFT || vk == PLAT_PLAYKEY_RIGHT || vk == PLAT_PLAYKEY_UP || vk == PLAT_PLAYKEY_DOWN ||
                 vk == PLAT_PLAYKEY_HOME || vk == PLAT_PLAYKEY_END;
    return arrow && (vis_has_keys() || U.focus == BARE_ID("volume") || kit_is_slider(U.focus));
}

bool ui_over_controls(void) { return U.over_ui || U.menu != MENU_NONE || opts_open(); }
bool ui_typing(void) { return opts_typing() || vis_typing() || kit_typing() || details_is_open(); }

void ui_init(void) {
    side_init();
    sound_init();
    pages_init();
}

/* The words of "script-message conqueror". Keys of the player (play.c) and input.conf of the user can send them. */
void ui_message(int argc, const char **argv) {
    const char *a = argc > 0 ? argv[0] : "";
    if (!strcmp(a, "queue")) side_toggle(SIDE_QUEUE);
    else if (!strcmp(a, "lyrics")) side_toggle(SIDE_LYRICS);
    else if (!strcmp(a, "sound")) side_toggle(SIDE_SOUND);
    else if (!strcmp(a, "swarm") && argc > 1) vis_command(argv[1]);
    else if (!strcmp(a, "next")) queue_step(1);
    else if (!strcmp(a, "previous")) queue_step(-1);
    else if (!strcmp(a, "shuffle")) {
        queue_set_shuffle(Q.shuffle == SHUFFLE_OFF ? queue_shuffle_kind() : SHUFFLE_OFF);
        kit_say(Q.shuffle == SHUFFLE_OFF ? "Shuffle is off." : "Shuffle is on.");
    } else if (!strcmp(a, "mode") && argc > 1) queue_set_mode(!strcmp(argv[1], "music") ? PLIST_MUSIC : !strcmp(argv[1], "video") ? PLIST_VIDEOS : PLIST_AUTO);
}

static bool is_subtitle(const char *f) {
    static const char *const exts[] = { ".srt", ".ass", ".vtt", ".ssa", ".sub", ".sup" };
    const char *dot = strrchr(f, '.');
    for (size_t i = 0; dot && i < sizeof exts / sizeof *exts; i++)
        if (!_stricmp(dot, exts[i])) return true;
    return false;
}

static void open_chosen(void) {
    const char *f = bare_file_chosen(BARE_ID("openfile"));
    if (f && f[0]) queue_open(&f, 1, -1);
    f = bare_file_chosen(BARE_ID("subfile"));
    if (f && f[0]) mpv_cmd("sub-add", f, "select");
    side_dialogs();
    /* dropped files: on the panel they join the queue, elsewhere they replace it. Bare gives one of them for each frame. */
    static char *many[1024];
    static int n;
    static bool add;
    f = bare_file_dropped();
    if (f) {
        if (!n && vis_drop(f)) { bare_wake(); return; }
        if (!n) add = side_hovered() && Q.l.n > 0;
        if (is_subtitle(f) && P.path[0]) mpv_cmd("sub-add", f, "select");
        else if (n < (int)(sizeof many / sizeof *many) && (many[n] = _strdup(f)) != NULL) n++;
        bare_wake();
        return;
    }
    if (!n) return;
    if (add) queue_add((const char *const *)many, n, false, -1);
    else queue_open((const char *const *)many, n, -1);
    while (n) free(many[--n]);
}

/* High contrast: Bare's widgets take the system colours, and the focus ring always shows. The rest of the
 * Player's colours are fixed (dark panels with white text). */
static void follow_contrast(void) {
    static double next;
    static BareContrast last;
    static BareTheme normal;
    static bool have_normal;
    if (now() < next) return;
    next = now() + 1.0;
    bool first = !have_normal;
    if (first) { normal = *bare_theme(); have_normal = true; }
    BareContrast c;
    bare_system_contrast(&c);
    if (!first && !memcmp(&c, &last, sizeof c)) return;
    last = c;
    if (c.on) {
        BareTheme t = normal;
        t.background = t.surface = c.window;
        t.text = t.muted = c.text;
        t.accent = c.hot;
        t.border = c.text;
        t.selection = c.highlight;
        bare_set_theme(&t);
        bare_set_focus_ring((BareFocusRing){ c.text, 2, 1, true });
    } else {
        bare_set_theme(&normal);
        bare_set_focus_ring((BareFocusRing){ ACCENT, 2, 1, false });
    }
}

void ui_frame(void) {
    follow_contrast();
    kit_frame();
    if (want_details && Q.l.n) { want_details = false; details_open(Q.l.v, Q.l.n); }
    details_frame();
    art_frame();
    pages_frame();
    lyricmany_frame();
    open_chosen();
    BareVec2 size = bare_window_size(), m = bare_mouse();
    bool inside = plat_playwin_mouse_inside();
    if (m.x != U.mouse.x || m.y != U.mouse.y) { U.mouse = m; U.kbd = false; if (inside) P.last_input = now(); }
    if (U.blur) { bare_focus(0); U.blur = false; U.kbd = false; }
    if (U.refocus) { bare_focus(U.refocus); U.refocus = 0; }
    U.focus = bare_focused();
    if (U.menu != U.last_menu) {   /* a menu opened or closed from the keyboard: focus moves into it and back */
        if (U.kbd && U.menu != MENU_NONE && U.last_menu == MENU_NONE) { U.opener = U.focus; kit_focus_first = true; }
        if (U.kbd && U.menu == MENU_NONE && U.opener) { U.refocus = U.opener; U.opener = 0; bare_wake(); }
        U.last_menu = U.menu;
    }
    double idle_for = now() - P.last_input;
    bool show = (inside && idle_for < HIDE_AFTER) || P.pause || P.eof || P.idle || U.menu != MENU_NONE || U.dragging ||
                U.panel_hover || U.volume_drag || opts_open() || side_hovered() || vis_hovered() || details_is_open() || (U.kbd && U.focus);
    if (inside && !show) P.hide_cursor = true;
    else P.hide_cursor = false;
    if (show && !P.pause && !P.eof && U.menu == MENU_NONE) bare_wake_in((float)(HIDE_AFTER - idle_for + 0.05));
    /* the time and the bar move: a few frames a second while they show (play.c reads the clock each frame) */
    if (!P.pause && !P.idle && (show || P.pip)) bare_wake_in(show ? 0.25f : 0.5f);
    plat_playwin_hide_cursor(P.hide_cursor);
    plat_playwin_keep_awake(!P.pause && !P.eof && !P.idle);

    /* a single click pauses once it's clear it wasn't the first of a double click */
    if (U.click_at > 0 && now() - U.click_at > 0.24) {
        U.click_at = 0;
        mpv_cmd("cycle", "pause", NULL);
    }
    if (U.click_at > 0) bare_wake_in(0.25f);

    U.over_ui = false;
    if (U.right_again) { U.right_again--; bare_wake(); }
    bare_stack(.id = BARE_ID("root"), .width = BARE_GROW, .height = BARE_GROW, .window_drag = P.pip,
               .image = vis_active() || P.idle || no_picture() ? 0 : picture_image((int)(size.x * bare_pixel_scale() + 0.5f), (int)(size.y * bare_pixel_scale() + 0.5f))) {
        vis_view(size);   /* the visualiser of an audio-only file: below all controls */
        vis_export_frame(U.menu == MENU_EXPORT);
        if (P.pip) {
            pip_controls(size, show);
        } else {
            centre(size, show);
            up_next(size);
            top_bar(size, show);
            big_cover(size);
            if (show && vis_cover_generated())
                bare_row(.position = BARE_ABSOLUTE, .x = 18, .y = 50, .passthrough = true) bare_text("Generated cover", .size = 11.5f, .color = FAINT, .nowrap = true);
            if (!(P.idle && !P.path[0])) bottom_panel(size, show);
            vis_panels(size, 46, 118, side_width(size));
            if (vis_hovered()) U.over_ui = true;
            side_panel(size);
            if (side_hovered()) U.over_ui = true;
            kit_message(size);
            menu_panel(size);
            details_sheet(size);
            bare_stack(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = size.x, .height = size.y, .passthrough = true) {
                opts_panel(size);
            }
            if (opts_hovered()) U.over_ui = true;
        }
        /* the video itself: what's left of the clicks */
        BareState root = bare_this();
        bool free_mouse = !U.over_ui && U.menu == MENU_NONE && !opts_open() && !P.pip;
        bool dragged = vis_mouse(free_mouse && root.pressed, free_mouse && root.right_pressed);
        if (!U.over_ui) {
            if (root.double_clicked) { U.click_at = 0; if (P.pip) win_pip(false); else mpv_cmd("cycle", "fullscreen", NULL); }
            else if (root.clicked && !dragged) {
                if (opts_open()) opts_toggle();
                else if (!P.idle && !P.pip) U.click_at = now();
            }
            if ((root.right_clicked && !dragged) || (U.right_again == 1 && ui_right_again(root))) {   /* the last frame: a row or a button comes first */ U.menu = MENU_CONTEXT; U.menu_at = m; }
            /* the wheel over the video goes to mpv from the window's messages (play.c) */
        }
    }
}
