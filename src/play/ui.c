/* ui.c: the player's controls, drawn by Bare over the video. They fade in when the mouse moves or a key is pressed,
 * stay while paused, at the end, over a menu or while dragging, and fade out (cursor too) after a moment. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "opts.h"
#include "picture.h"
#include "thumbs.h"
#include "ui.h"
#include "vis.h"
#include "../plat/plat_text.h"
#include "../plat/plat_time.h"

#define ACCENT BARE_RGB(72, 160, 255)
#define PANEL BARE_RGBA(14, 14, 18, 205)
#define DIM BARE_RGBA(255, 255, 255, 165)
#define HOVER BARE_RGBA(255, 255, 255, 34)
#define SHADOW ((BareShadow){ 0, 8, 32, 0, BARE_RGBA(0, 0, 0, 120) })
#define FADE play_fade()
#define HIDE_AFTER 2.2

/* The player's one animation: Conqueror's feedback timing (look.c), and instant when Windows' Animation effects
 * are off. The player has no Motion setting of its own; it reads Windows' setting again once a second. */
static BareAnim play_fade(void) {
    static uint64_t next;
    static bool calm;
    uint64_t now = plat_ticks_ms();
    if (now >= next) {
        calm = !plat_playwin_animations();
        next = now + 1000;
    }
    return calm ? BARE_INSTANT : BARE_EASE(0.14f, BARE_EASE_OUT);
}

enum { IC_PLAY = 0xE768, IC_PAUSE = 0xE769, IC_PREV = 0xE892, IC_NEXT = 0xE893, IC_VOLUME = 0xE767, IC_MUTE = 0xE74F,
       IC_FULL = 0xE740, IC_UNFULL = 0xE73F, IC_SUBS = 0xE7F0, IC_AUDIO = 0xE8D6, IC_SPEED = 0xEC4A, IC_PIP = 0xE8A7,
       IC_MIN = 0xE921, IC_MAX = 0xE922, IC_RESTORE = 0xE923, IC_CLOSE = 0xE8BB, IC_CHECK = 0xE73E, IC_REPLAY = 0xE72C,
       IC_MORE = 0xE712, IC_SETTINGS = 0xE713, IC_OPEN = 0xE8E5, IC_LIST = 0xE8FD, IC_CHEVRON = 0xE76C, IC_BACK = 0xE72B };

typedef enum Menu { MENU_NONE, MENU_AUDIO, MENU_SUBS, MENU_SPEED, MENU_CONTEXT, MENU_PLAYLIST } Menu;

static struct {
    Menu menu;
    BareVec2 menu_at;            /* context menu: where it opened */
    BareVec2 mouse;
    bool dragging, remaining;
    double drag_t, drag_sent_at;
    double click_at;             /* a single click waits to see if it's a double click */
    bool panel_hover;
    double upnext_at;            /* when the end was reached (0: not at the end) */
    bool upnext_cancelled;
    float volume;
    bool volume_drag;
    bool over_ui;                /* the mouse is on a control: clicks there aren't the video's */
    /* The keyboard: Tab walks the controls (kbd), and the focused control takes Enter and Space. */
    bool kbd;                    /* the last focus move was Tab; a mouse move ends it */
    BareId focus;                /* Bare's focus at the last frame */
    BareId opener;               /* the control that opened the menu from the keyboard */
    BareId refocus;              /* focus this next frame (0: none) */
    bool blur, focus_menu;       /* blur next frame; focus the first row of the menu that opens */
    Menu last_menu;
} U;

static void volume_control(void);

/* Enter or Space on a focused control: the same as a click. */
static bool key_pressed(BareState st) {
    return st.focused && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE));
}

#define MARK() do { if (bare_this().hovered) U.over_ui = true; } while (0)

/* ---- small pieces ---- */

static void icon(uint32_t cp, float size, BareColor color) {
    char u8[8] = { 0 };
    if (cp < 0x800) { u8[0] = (char)(0xC0 | (cp >> 6)); u8[1] = (char)(0x80 | (cp & 63)); }
    else { u8[0] = (char)(0xE0 | (cp >> 12)); u8[1] = (char)(0x80 | ((cp >> 6) & 63)); u8[2] = (char)(0x80 | (cp & 63)); }
    bare_text(u8, .font = P.icons, .size = size, .color = color, .nowrap = true);
}

/* name: what a screen reader calls it */
static bool icon_button(BareId id, const char *name, uint32_t cp, float size, float box, bool on) {
    bool clicked = false;
    bare_row(.id = id, .width = box, .height = box, .radius = box * 0.3f, .align = BARE_CENTER, .justify = BARE_CENTER,
             .a11y = { .role = BARE_ROLE_BUTTON, .label = name }, .focusable = true,
             .color = on ? BARE_RGBA(72, 160, 255, 70) : BARE_CLEAR, .hover = { .color = HOVER },
             .press = { .scale = 0.9f }, .cursor = BARE_CURSOR_HAND, .animate = FADE) {
        clicked = bare_this().clicked || key_pressed(bare_this());
        icon(cp, size, BARE_WHITE);
    }
    return clicked;
}

static void fmt_time(char *out, size_t cap, double s) {
    if (s < 0 || !isfinite(s)) s = 0;
    long long t = (long long)s, h = t / 3600, m = t / 60 % 60;
    if (h) snprintf(out, cap, "%lld:%02lld:%02lld", h, m, t % 60);
    else snprintf(out, cap, "%lld:%02lld", m, t % 60);
}

static const char *base_name(const char *path) {
    const char *a = strrchr(path, PLAT_SEPC), *b = strrchr(path, '/');
    const char *s = a > b ? a : b;
    return s ? s + 1 : path;
}

static double now(void) { return bare_time(); }

/* ---- menus ---- */

static bool menu_row(BareId id, const char *label, const char *detail, bool checked) {
    bool clicked = false;
    bare_row(.id = id, .width = BARE_GROW, .pad = { 7, 12, 7, 8 }, .gap = 8, .radius = 8, .align = BARE_CENTER,
             .a11y = { .role = BARE_ROLE_MENU_ITEM, .label = label, .help = detail, .checked = checked }, .focusable = true,
             .hover = { .color = HOVER }, .cursor = BARE_CURSOR_HAND, .animate = FADE) {
        clicked = bare_this().clicked || key_pressed(bare_this());
        if (U.focus_menu) { bare_focus(id); U.focus_menu = false; }   /* a menu opened from the keyboard */
        bare_row(.width = 16, .justify = BARE_CENTER) {
            if (checked) icon(IC_CHECK, 12, ACCENT);
        }
        bare_text(label, .size = 13, .color = BARE_WHITE, .nowrap = true, .ellipsis = true, .max_lines = 1);
        if (detail && detail[0]) {
            bare_box(.width = BARE_GROW, .min_width = 12);
            bare_text(detail, .size = 12, .color = DIM, .nowrap = true);
        }
    }
    return clicked;
}

static void menu_heading(const char *text) {
    bare_text(text, .size = 11, .weight = BARE_SEMIBOLD, .color = DIM, .letter_spacing = 0.4f);
}

static void separator(void) { bare_box(.width = BARE_GROW, .height = 1, .color = BARE_RGBA(255, 255, 255, 22)); }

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
    if (!strcmp(type, "sub") && menu_row(BARE_ID("off"), "Off", "", !any_selected)) {
        mpv_cmd("set", prop, "no");
        U.menu = MENU_NONE;
    }
    for (int i = 0; i < P.ntracks; i++) {
        const Track *t = &P.tracks[i];
        if (strcmp(t->type, type)) continue;
        char label[192], id[24];
        track_label(t, ++n, label, sizeof label);
        if (menu_row(BARE_IDI("track", t->id * 4 + (type[0] == 'a')), label, t->external ? "file" : t->codec, t->selected)) {
            snprintf(id, sizeof id, "%lld", (long long)t->id);
            mpv_cmd("set", prop, id);
            U.menu = MENU_NONE;
        }
    }
    if (!n && strcmp(type, "sub")) menu_row(BARE_ID("none"), "None", "", false);
    if (!strcmp(type, "sub")) {
        separator();
        if (menu_row(BARE_ID("load"), "Load subtitles\xE2\x80\xA6", "", false)) {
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
        if (menu_row(BARE_IDI("speed", (int)i), label, "", fabs(P.speed - speeds[i]) < 0.001)) {
            mpv_set_double("speed", speeds[i]);
            U.menu = MENU_NONE;
        }
    }
}

static void playlist_menu(void) {
    menu_heading("UP NEXT IN THIS FOLDER");
    int first = (int)(P.plpos > 3 ? P.plpos - 3 : 0);
    for (int i = first; i < P.nplaylist && i < first + 14; i++) {
        const PlaylistEntry *e = &P.playlist[i];
        if (menu_row(BARE_IDI("pl", i), e->title[0] ? e->title : base_name(e->file), "", i == P.plpos)) {
            char n[16];
            snprintf(n, sizeof n, "%d", i);
            mpv_cmd("playlist-play-index", n, NULL);
            U.menu = MENU_NONE;
        }
    }
}

static void context_menu(void) {
    if (menu_row(BARE_ID("cx_pause"), P.pause ? "Play" : "Pause", "Space", false)) { mpv_cmd("cycle", "pause", NULL); U.menu = MENU_NONE; }
    if (menu_row(BARE_ID("cx_full"), "Full screen", "F", P.fullscreen)) { mpv_cmd("cycle", "fullscreen", NULL); U.menu = MENU_NONE; }
    if (menu_row(BARE_ID("cx_pip"), "Picture in picture", "Alt+P", P.pip)) { win_pip(!P.pip); U.menu = MENU_NONE; }
    separator();
    if (menu_row(BARE_ID("cx_audio"), "Audio", ">", false)) U.menu = MENU_AUDIO;
    if (menu_row(BARE_ID("cx_subs"), "Subtitles", ">", false)) U.menu = MENU_SUBS;
    char sp[16];
    snprintf(sp, sizeof sp, "%gx", P.speed > 0 ? P.speed : 1.0);
    if (menu_row(BARE_ID("cx_speed"), "Speed", sp, false)) U.menu = MENU_SPEED;
    if (P.plcount > 1 && menu_row(BARE_ID("cx_list"), "Playlist", ">", false)) U.menu = MENU_PLAYLIST;
    separator();
    const char *ab = P.ab_a < 0 ? "Set loop start" : P.ab_b < 0 ? "Set loop end" : "Clear A-B loop";
    if (menu_row(BARE_ID("cx_ab"), ab, "L", P.ab_a >= 0 && P.ab_b >= 0)) { mpv_cmd("ab-loop", NULL, NULL); U.menu = MENU_NONE; }
    if (menu_row(BARE_ID("cx_loop"), "Repeat this video", "", P.loop_file)) {
        mpv_cmd("cycle-values", "loop-file", P.loop_file ? "no" : "inf");
        U.menu = MENU_NONE;
    }
    if (menu_row(BARE_ID("cx_shot"), "Screenshot to Desktop", "S", false)) { mpv_cmd("screenshot", NULL, NULL); U.menu = MENU_NONE; }
    if (menu_row(BARE_ID("cx_opts"), "All mpv options, commands and keys", "Ctrl+,", opts_open())) { opts_toggle(); U.menu = MENU_NONE; }
    if (menu_row(BARE_ID("cx_stats"), "Statistics", "I", false)) {
        mpv_cmd("script-binding", "stats/display-stats-toggle", NULL);
        U.menu = MENU_NONE;
    }
    separator();
    if (P.path[0] && menu_row(BARE_ID("cx_folder"), "Show in folder", "", false)) {
        wchar_t w[2048];
        if (plat_utf8_to_utf16(P.path, -1, w, 2048)) plat_playwin_show_in_folder(w);
        U.menu = MENU_NONE;
    }
    if (menu_row(BARE_ID("cx_open"), "Open a file\xE2\x80\xA6", "", false)) {
        bare_file_dialog(BARE_ID("openfile"), BARE_FILE_OPEN, NULL, NULL);
        U.menu = MENU_NONE;
    }
    if (menu_row(BARE_ID("cx_close"), "Close", "Q", false)) mpv_cmd("quit", NULL, NULL);
}

/* The open menu as a floating panel; true while it's open. */
static void menu_panel(BareVec2 size) {
    if (U.menu == MENU_NONE) return;
    float w = U.menu == MENU_CONTEXT ? 250.0f : U.menu == MENU_PLAYLIST ? 340.0f : 280.0f;
    float x, y;
    if (U.menu == MENU_CONTEXT) {
        x = fminf(U.menu_at.x, size.x - w - 8);
        y = U.menu_at.y;
    } else {
        x = size.x - w - 24;
        y = -1;   /* above the controls: anchored at the bottom */
    }
    bare_column(.id = BARE_ID("menu"), .position = BARE_ABSOLUTE, .anchor = y < 0 ? BARE_BOTTOM_LEFT : BARE_TOP_LEFT,
                .x = x, .y = y < 0 ? -112 : fminf(y, size.y - 40), .width = w, .max_height = size.y - 140,
                .scroll = BARE_SCROLL_Y, .padding = 6, .gap = 1, .radius = 14, .color = BARE_RGBA(22, 22, 28, 240),
                .border = 1, .border_color = BARE_RGBA(255, 255, 255, 18), .shadow = SHADOW,
                .a11y = { .role = BARE_ROLE_MENU, .label = U.menu == MENU_AUDIO ? "Audio" : U.menu == MENU_SUBS ? "Subtitles" :
                                                           U.menu == MENU_SPEED ? "Speed" : U.menu == MENU_PLAYLIST ? "Playlist" :
                                                           "Player" }) {
        MARK();
        switch (U.menu) {
        case MENU_AUDIO:
            if (size.x < 560) {   /* a narrow window has no room for Volume in the controls */
                menu_heading("VOLUME");
                if (U.focus_menu) { bare_focus(BARE_ID("mute")); U.focus_menu = false; }   /* the menu's first control */
                bare_row(.width = BARE_GROW, .pad = { 0, 8, 4, 4 }, .gap = 4, .align = BARE_CENTER) { volume_control(); }
            }
            menu_heading("AUDIO");
            tracks_menu("audio", "aid");
            break;
        case MENU_SUBS: menu_heading("SUBTITLES"); tracks_menu("sub", "sid"); break;
        case MENU_SPEED: menu_heading("SPEED"); speed_menu(); break;
        case MENU_PLAYLIST: playlist_menu(); break;
        case MENU_CONTEXT: context_menu(); break;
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
    fmt_time(at_a, sizeof at_a, U.dragging ? U.drag_t : P.pos);
    fmt_time(at_b, sizeof at_b, dur);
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
            fmt_time(label, sizeof label, t);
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
            bare_text(P.title[0] ? P.title : "Conqueror Player", .size = 13, .weight = BARE_SEMIBOLD, .color = BARE_WHITE,
                      .nowrap = true, .ellipsis = true, .max_lines = 1);
        }
        bare_box(.width = BARE_GROW, .height = 1, .passthrough = true);
        bare_row(.radius = 12, .color = PANEL, .padding = 2, .gap = 2) {
            MARK();
            if (icon_button(BARE_ID("w_pip"), "Picture in picture", IC_PIP, 13, 34, P.pip)) win_pip(!P.pip);
            if (!P.fullscreen && icon_button(BARE_ID("w_min"), "Minimize", IC_MIN, 11, 34, false)) win_minimize();
            if (P.fullscreen) {
                if (icon_button(BARE_ID("w_unfull"), "Exit full screen", IC_UNFULL, 12, 34, false)) mpv_set_flag("fullscreen", false);
            } else if (icon_button(BARE_ID("w_max"), plat_playwin_maximized() ? "Restore" : "Maximize", plat_playwin_maximized() ? IC_RESTORE : IC_MAX, 11, 34, false)) {
                bare_window_maximize();
            }
            if (icon_button(BARE_ID("w_close"), "Close", IC_CLOSE, 11, 34, false)) mpv_cmd("quit", NULL, NULL);
        }
    }
}

static void volume_control(void) {
    if (icon_button(BARE_ID("mute"), P.mute || P.volume <= 0 ? "Unmute" : "Mute", P.mute || P.volume <= 0 ? IC_MUTE : IC_VOLUME, 15, 36, false)) mpv_cmd("cycle", "mute", NULL);
    if (!U.volume_drag) U.volume = (float)P.volume;
    float v = U.volume;
    if (bare_slider(&v, 0, 100, .id = BARE_ID("volume"), .width = 84, .a11y = { .label = "Volume" })) {
        U.volume = v;
        mpv_set_double("volume", v);
        if (P.mute) mpv_set_flag("mute", false);
    }
    U.volume_drag = bare_this().pressed;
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
                if (P.plcount > 1 && icon_button(BARE_ID("prev"), "Previous", IC_PREV, 14, 36, false)) mpv_cmd("playlist-prev", NULL, NULL);
                if (icon_button(BARE_ID("play"), P.pause || P.eof ? "Play" : "Pause", P.pause || P.eof ? IC_PLAY : IC_PAUSE, 18, 40, false)) {
                    if (P.eof) mpv_cmd("seek", "0", "absolute");
                    mpv_set_flag("pause", !(P.pause && !P.eof) ? true : false);
                    if (P.eof) mpv_set_flag("pause", false);
                }
                if (P.plcount > 1 && icon_button(BARE_ID("next"), "Next", IC_NEXT, 14, 36, false)) mpv_cmd("playlist-next", NULL, NULL);
                char a[24], b[24], t[64];
                fmt_time(a, sizeof a, U.dragging ? U.drag_t : P.pos);
                fmt_time(b, sizeof b, U.remaining && P.dur > 0 ? P.dur - (P.pos > 0 ? P.pos : 0) : P.dur);
                snprintf(t, sizeof t, P.dur > 0 ? (U.remaining ? "%s / -%s" : "%s / %s") : "%s", a, b);
                bare_row(.id = BARE_ID("time"), .pad = { 4, 8, 4, 8 }, .radius = 8, .hover = { .color = HOVER },
                         .cursor = BARE_CURSOR_HAND, .focusable = true,
                         .a11y = { .role = BARE_ROLE_BUTTON, .label = t,
                                   .help = U.remaining ? "Show the length" : "Show the time left" }) {
                    if (bare_this().clicked || key_pressed(bare_this())) U.remaining = !U.remaining;
                    bare_text(t, .size = 13, .color = BARE_WHITE, .nowrap = true);
                }
                const char *chap;
                chapter_at(P.pos, &chap);
                if (!compact && chap && chap[0]) bare_text(chap, .size = 12, .color = DIM, .nowrap = true, .ellipsis = true, .max_lines = 1);
                bare_box(.width = BARE_GROW);
                if (!compact) {
                    char sp[16];
                    snprintf(sp, sizeof sp, "%gx", P.speed > 0 ? P.speed : 1.0);
                    char sp_name[32];
                    snprintf(sp_name, sizeof sp_name, "Speed %s", sp);
                    bare_row(.id = BARE_ID("speed_btn"), .height = 32, .pad = { 0, 8, 0, 8 }, .radius = 9, .align = BARE_CENTER,
                             .a11y = { .role = BARE_ROLE_BUTTON, .label = sp_name },
                             .color = fabs(P.speed - 1) > 0.001 ? BARE_RGBA(72, 160, 255, 70) : BARE_CLEAR,
                             .hover = { .color = HOVER }, .cursor = BARE_CURSOR_HAND, .focusable = true) {
                        if (bare_this().clicked || key_pressed(bare_this())) U.menu = U.menu == MENU_SPEED ? MENU_NONE : MENU_SPEED;
                        bare_text(sp, .size = 12, .weight = BARE_SEMIBOLD, .color = BARE_WHITE, .nowrap = true);
                    }
                    if (P.plcount > 1 && icon_button(BARE_ID("list"), "Playlist", IC_LIST, 14, 36, U.menu == MENU_PLAYLIST))
                        U.menu = U.menu == MENU_PLAYLIST ? MENU_NONE : MENU_PLAYLIST;
                }
                if (icon_button(BARE_ID("audio"), "Audio track", IC_AUDIO, 14, 36, U.menu == MENU_AUDIO)) U.menu = U.menu == MENU_AUDIO ? MENU_NONE : MENU_AUDIO;
                if (icon_button(BARE_ID("subs"), "Subtitles", IC_SUBS, 15, 36, U.menu == MENU_SUBS)) U.menu = U.menu == MENU_SUBS ? MENU_NONE : MENU_SUBS;
                if (!compact) volume_control();
                if (icon_button(BARE_ID("settings"), "Options", IC_SETTINGS, 15, 36, opts_open())) opts_toggle();
                if (icon_button(BARE_ID("full"), P.fullscreen ? "Exit full screen" : "Full screen", P.fullscreen ? IC_UNFULL : IC_FULL, 14, 36, false)) mpv_cmd("cycle", "fullscreen", NULL);
            }
        }
    }
}

/* The next file in the playlist, as a card near the end, playing by itself after a few seconds. */
static void up_next(BareVec2 size) {
    if (!P.eof || P.plpos < 0 || P.plpos + 1 >= P.plcount || P.plpos + 1 >= P.nplaylist) { U.upnext_at = 0; U.upnext_cancelled = false; return; }
    if (U.upnext_at == 0) U.upnext_at = now();
    if (U.upnext_cancelled) return;
    double left = 8 - (now() - U.upnext_at);
    if (left <= 0) {
        U.upnext_at = 0;
        mpv_cmd("playlist-next", NULL, NULL);
        mpv_set_flag("pause", false);
        return;
    }
    bare_wake_in(0.25f);
    const PlaylistEntry *e = &P.playlist[P.plpos + 1];
    bare_column(.position = BARE_ABSOLUTE, .anchor = BARE_BOTTOM_RIGHT, .x = -24, .y = -120, .width = fminf(320, size.x - 48), .padding = 14,
                .gap = 8, .radius = 16, .color = BARE_RGBA(22, 22, 28, 235), .shadow = SHADOW,
                .a11y = { .role = BARE_ROLE_GROUP, .label = "Up next" }) {
        MARK();
        char head[48];
        snprintf(head, sizeof head, "UP NEXT IN %d", (int)ceil(left));
        menu_heading(head);
        bare_text(e->title[0] ? e->title : base_name(e->file), .size = 14, .weight = BARE_SEMIBOLD, .color = BARE_WHITE, .max_lines = 2,
                  .ellipsis = true);
        bare_row(.gap = 8) {
            bare_row(.pad = { 7, 14, 7, 12 }, .gap = 6, .radius = 10, .color = ACCENT, .align = BARE_CENTER, .press = { .scale = 0.95f },
                     .cursor = BARE_CURSOR_HAND, .a11y = { BARE_ROLE_BUTTON }, .focusable = true) {
                if (bare_this().clicked || key_pressed(bare_this())) { U.upnext_at = 0; mpv_cmd("playlist-next", NULL, NULL); mpv_set_flag("pause", false); }
                icon(IC_PLAY, 11, BARE_WHITE);
                bare_text("Play now", .size = 13, .weight = BARE_SEMIBOLD, .color = BARE_WHITE);
            }
            bare_row(.pad = { 7, 14, 7, 14 }, .radius = 10, .color = HOVER, .press = { .scale = 0.95f }, .cursor = BARE_CURSOR_HAND,
                     .a11y = { BARE_ROLE_BUTTON }, .focusable = true) {
                if (bare_this().clicked || key_pressed(bare_this())) U.upnext_cancelled = true;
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
            icon(IC_OPEN, 34, DIM);
            bare_text("Drop a video here", .size = 18, .weight = BARE_SEMIBOLD, .color = BARE_WHITE);
            bare_row(.pad = { 9, 18, 9, 18 }, .radius = 12, .color = ACCENT, .press = { .scale = 0.95f }, .cursor = BARE_CURSOR_HAND,
                     .a11y = { BARE_ROLE_BUTTON }, .focusable = true) {
                if (bare_this().clicked || key_pressed(bare_this())) bare_file_dialog(BARE_ID("openfile"), BARE_FILE_OPEN, NULL, NULL);
                bare_text("Open a file", .size = 14, .weight = BARE_SEMIBOLD, .color = BARE_WHITE);
            }
        }
        return;
    }
    bool replay = P.eof && !(P.plpos >= 0 && P.plpos + 1 < P.plcount);
    if (!(P.pause || replay) || U.dragging || P.idle) return;
    float d = size.x < 500 ? 56.0f : 76.0f;
    bare_row(.id = BARE_ID("big"), .position = BARE_ABSOLUTE, .anchor = BARE_MIDDLE, .x = 0, .y = 0, .width = d, .height = d, .radius = d / 2,
             .align = BARE_CENTER, .justify = BARE_CENTER, .color = BARE_RGBA(10, 10, 14, 150), .hover = { .color = BARE_RGBA(72, 160, 255, 200) },
             .press = { .scale = 0.92f }, .opacity = show || P.pause ? 1 : BARE_ZERO, .cursor = BARE_CURSOR_HAND, .animate = FADE,
             .shadow = SHADOW, .a11y = { .role = BARE_ROLE_BUTTON, .label = replay ? "Play again" : "Play" }) {
        MARK();
        if (bare_this().clicked) {
            if (replay) mpv_cmd("seek", "0", "absolute");
            mpv_set_flag("pause", false);
        }
        bare_box(.width = replay ? 0 : d * 0.06f);   /* the play triangle looks centred a little to the right */
        icon(replay ? IC_REPLAY : IC_PLAY, d * 0.36f, BARE_WHITE);
    }
}

static void pip_controls(BareVec2 size, bool show) {
    bare_row(.position = BARE_ABSOLUTE, .anchor = BARE_TOP_RIGHT, .x = -6, .y = 6, .gap = 2, .radius = 10, .color = PANEL, .padding = 2,
             .opacity = show ? 1 : BARE_ZERO, .passthrough = !show, .animate = FADE) {
        MARK();
        if (icon_button(BARE_ID("pip_back"), "Back to the full window", IC_BACK, 12, 30, false)) win_pip(false);
        if (icon_button(BARE_ID("pip_close"), "Close", IC_CLOSE, 10, 30, false)) mpv_cmd("quit", NULL, NULL);
    }
    bare_row(.position = BARE_ABSOLUTE, .anchor = BARE_MIDDLE, .x = 0, .y = 0, .opacity = show ? 1 : BARE_ZERO, .passthrough = !show,
             .animate = FADE, .radius = 24, .color = PANEL, .padding = 2) {
        MARK();
        if (icon_button(BARE_ID("pip_play"), P.pause ? "Play" : "Pause", P.pause ? IC_PLAY : IC_PAUSE, 18, 44, false)) mpv_cmd("cycle", "pause", NULL);
    }
    float f = P.dur > 0 && P.pos >= 0 ? (float)fmin(P.pos / P.dur, 1) : 0;
    bare_box(.position = BARE_ABSOLUTE, .anchor = BARE_BOTTOM_LEFT, .x = 0, .y = 0, .width = BARE_PERCENT(f * 100), .height = 3, .color = ACCENT,
             .passthrough = true);
    (void)size;
}

/* ---- each frame ---- */

void ui_file_loaded(void) {
    U.upnext_at = 0;
    U.upnext_cancelled = false;
    if (P.start[0]) {   /* --start was for the file Conqueror asked for, not the rest of the folder */
        P.start[0] = 0;
        M.mpv_set_property_string(P.mpv, "start", "none");
    }
    thumbs_open(P.path);
}

bool ui_key(PlatPlayKey vk) {
    bool ctrl = plat_playwin_held(PLAT_PLAYMOD_CTRL);
    if (vk == PLAT_PLAYKEY_COMMA && ctrl) { opts_toggle(); return true; }
    if (vk == PLAT_PLAYKEY_ESCAPE && opts_open()) { opts_toggle(); return true; }
    if (vk == PLAT_PLAYKEY_ESCAPE && U.menu != MENU_NONE) { U.menu = MENU_NONE; bare_wake(); return true; }
    if (vk == PLAT_PLAYKEY_ESCAPE && U.kbd && U.focus) { U.blur = true; bare_wake(); return true; }   /* back to the video's keys */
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
    if (!U.kbd || !U.focus) return false;
    if (vk == PLAT_PLAYKEY_RETURN || vk == PLAT_PLAYKEY_SPACE) return true;
    bool arrow = vk == PLAT_PLAYKEY_LEFT || vk == PLAT_PLAYKEY_RIGHT || vk == PLAT_PLAYKEY_UP || vk == PLAT_PLAYKEY_DOWN ||
                 vk == PLAT_PLAYKEY_HOME || vk == PLAT_PLAYKEY_END;
    return arrow && U.focus == BARE_ID("volume");
}

bool ui_over_controls(void) { return U.over_ui || U.menu != MENU_NONE || opts_open(); }

static void open_chosen(void) {
    const char *f = bare_file_chosen(BARE_ID("openfile"));
    if (f && f[0]) { mpv_cmd("loadfile", f, "replace"); mpv_set_flag("pause", false); }
    f = bare_file_chosen(BARE_ID("subfile"));
    if (f && f[0]) mpv_cmd("sub-add", f, "select");
    for (int i = 0; i < 64; i++) {
        const char *d = bare_file_dropped();
        if (!d) break;
        ui_open_path(d, i);
    }
}

void ui_open_path(const char *d, int index) {
    const char *dot = strrchr(d, '.');
    bool sub = dot && (!_stricmp(dot, ".srt") || !_stricmp(dot, ".ass") || !_stricmp(dot, ".vtt") || !_stricmp(dot, ".ssa") ||
                       !_stricmp(dot, ".sub"));
    if (sub && P.path[0]) mpv_cmd("sub-add", d, "select");
    else {
        mpv_cmd("loadfile", d, index == 0 ? "replace" : "append");
        /* a new file plays, also when the one before ended or was paused */
        if (index == 0) mpv_set_flag("pause", false);
    }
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
    open_chosen();
    BareVec2 size = bare_window_size(), m = bare_mouse();
    bool inside = plat_playwin_mouse_inside();
    if (m.x != U.mouse.x || m.y != U.mouse.y) { U.mouse = m; U.kbd = false; if (inside) P.last_input = now(); }
    if (U.blur) { bare_focus(0); U.blur = false; U.kbd = false; }
    if (U.refocus) { bare_focus(U.refocus); U.refocus = 0; }
    U.focus = bare_focused();
    if (U.menu != U.last_menu) {   /* a menu opened or closed from the keyboard: focus moves into it and back */
        if (U.kbd && U.menu != MENU_NONE && U.last_menu == MENU_NONE) { U.opener = U.focus; U.focus_menu = true; }
        if (U.kbd && U.menu == MENU_NONE && U.opener) { U.refocus = U.opener; U.opener = 0; bare_wake(); }
        U.last_menu = U.menu;
    }
    double idle_for = now() - P.last_input;
    bool show = (inside && idle_for < HIDE_AFTER) || P.pause || P.eof || P.idle || U.menu != MENU_NONE || U.dragging ||
                U.panel_hover || U.volume_drag || opts_open() || (U.kbd && U.focus);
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
    bare_stack(.id = BARE_ID("root"), .width = BARE_GROW, .height = BARE_GROW, .window_drag = P.pip,
               .image = vis_active() ? 0 : picture_image((int)(size.x * bare_pixel_scale() + 0.5f), (int)(size.y * bare_pixel_scale() + 0.5f))) {
        vis_view(size);   /* the visualiser of an audio-only file: below all controls */
        if (P.pip) {
            pip_controls(size, show);
        } else {
            centre(size, show);
            up_next(size);
            top_bar(size, show);
            if (!(P.idle && !P.path[0])) bottom_panel(size, show);
            menu_panel(size);
            bare_stack(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = size.x, .height = size.y, .passthrough = true) {
                opts_panel(size);
            }
            if (opts_hovered()) U.over_ui = true;
        }
        /* the video itself: what's left of the clicks */
        BareState root = bare_this();
        if (!U.over_ui) {
            if (root.double_clicked) { U.click_at = 0; if (P.pip) win_pip(false); else mpv_cmd("cycle", "fullscreen", NULL); }
            else if (root.clicked) {
                if (U.menu != MENU_NONE) U.menu = MENU_NONE;
                else if (opts_open()) opts_toggle();
                else if (!P.idle && !P.pip) U.click_at = now();
            }
            if (root.right_clicked) { U.menu = MENU_CONTEXT; U.menu_at = m; }
            /* the wheel over the video goes to mpv from the window's messages (play.c) */
        }
    }
}
