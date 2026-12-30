/* panel.c: see panel.h. This file has the frame of the panel and the queue. */
#include "pages.h"
#include "panel.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "art.h"
#include "details.h"
#include "kit.h"
#include "lyricmany.h"
#include "queue.h"
#include "store.h"
#include "ui.h"
#include "../plat/plat_player_window.h"
#include "../plat/plat_text.h"

#define ROW 54.0f
#define EDGE 36.0f              /* near this edge of the list, a drag scrolls it */

static struct {
    Side side;
    bool hovered;
    char find[96];
    int shown[8192], nshown;    /* the items that match find */
    unsigned shown_for;
    char shown_find[96];
    /* the drag of a row */
    int64_t press, drag;        /* ids, 0: none */
    float press_y, grab;
    int to;
    int64_t cover_of;           /* the item whose cover the user chooses */
    int64_t picked;             /* the row that a selection with Shift starts from */
    int64_t followed;           /* the list scrolled to this item when it started */
} S;

void side_init(void) {
    int s = pref_int("panel", SIDE_NONE);
    S.side = s > SIDE_NONE && s <= SIDE_SOUND ? (Side)s : SIDE_NONE;
}

/* A page of the other mode becomes the queue. */
Side side_open(void) {
    if (S.side == SIDE_LYRICS && !queue_music()) return SIDE_QUEUE;
    if ((S.side == SIDE_PICTURE || S.side == SIDE_SUBS) && queue_music()) return SIDE_QUEUE;
    return S.side;
}

void side_toggle(Side s) {
    S.side = side_open() == s ? SIDE_NONE : s;
    S.followed = 0;
    pref_set_int("panel", (int)S.side);
    bare_wake();
}
void side_close(void) { if (S.side) side_toggle(side_open()); }
bool side_dragging(void) { return S.drag != 0; }
bool side_hovered(void) { return S.hovered; }   /* also in the frame of the click that closes the panel, or the click goes to the video too */
float side_width(BareVec2 size) { return side_open() && size.y >= 300 ? fminf(372, size.x - 24) : 0; }

static bool contains(const char *text, const char *find) {
    for (; *text; text++) {
        size_t i = 0;
        while (find[i] && text[i] && (text[i] | 32) == (find[i] | 32)) i++;
        if (!find[i]) return true;
    }
    return !find[0];
}

static bool matches(const PlistItem *it) {
    return contains(it->title, S.find) || contains(it->artist, S.find) || contains(it->album, S.find) || contains(kit_base_name(it->path), S.find);
}

/* ---- the selection (Ctrl+click and Shift+click) ---- */

static int picked_count(void) {
    int n = 0;
    for (int i = 0; i < Q.l.n; i++) n += Q.l.v[i].picked;
    return n;
}

static void pick_none(void) { for (int i = 0; i < Q.l.n; i++) Q.l.v[i].picked = false; S.picked = 0; }

/* True: the click selects, and it does not play. */
static bool pick(int i) {
    bool range = bare_key_down(BARE_KEY_SHIFT);
    if (!range && !bare_key_down(BARE_KEY_SHORTCUT)) { pick_none(); return false; }
    int from = range && S.picked ? queue_find(S.picked) : -1;
    if (from < 0) Q.l.v[i].picked = range || !Q.l.v[i].picked;
    for (int k = from < i ? from : i; from >= 0 && k <= (from < i ? i : from); k++)
        if (!S.find[0] || matches(&Q.l.v[k])) Q.l.v[k].picked = true;   /* only the rows that show */
    if (from < 0) S.picked = Q.l.v[i].id;
    return true;
}

/* The selected songs when the song belongs to a selection, else the song itself. The strings stay in the queue. For free(). */
static PlistItem *picked_with(int i, int *n) {
    PlistItem *v = malloc(sizeof *v * (size_t)Q.l.n);
    *n = 0;
    for (int k = 0; v && k < Q.l.n; k++)
        if (Q.l.v[i].picked ? Q.l.v[k].picked && Q.l.v[k].kind == PLIST_SONG : k == i) v[(*n)++] = Q.l.v[k];
    return v;
}

/* ---- the menus ---- */

bool side_item_menu(int64_t id) {
    int i = queue_find(id);
    if (i < 0) return true;
    const PlistItem *it = &Q.l.v[i];
    bool done = false;
    if (kit_menu_row(BARE_ID("im_play"), "Play", "", false)) { queue_play(i); done = true; }
    else if (i != Q.l.at && kit_menu_row(BARE_ID("im_next"), "Play next", "", false)) { queue_play_next(i); done = true; }
    else if (kit_menu_row(BARE_ID("im_remove"), "Remove from the queue", "", false)) { queue_remove(i); done = true; }
    else {
        if (it->kind == PLIST_VIDEO) {
            kit_separator();
            bool watched = plays_of(it->path).plays > 0;
            if (kit_menu_row(BARE_ID("im_watched"), "Watched", "", watched)) { plays_watched(it->path, !watched); done = true; }
        }
        if (!strstr(it->path, "://")) {
            kit_separator();
            if (it->kind == PLIST_SONG) {
                ArtKind art;
                art_of(it, 64, &art);
                S.cover_of = id;
                if (art == ART_GENERATED) kit_heading("GENERATED COVER");
                if (art == ART_YOUTUBE) kit_heading("COVER FROM YOUTUBE");
                if (art == ART_VIDEO) kit_heading("COVER FROM THE VIDEO");
                if (kit_menu_row(BARE_ID("im_cover"), "Choose a cover\xE2\x80\xA6", "", false)) {
                    bare_file_dialog(BARE_ID("cover_file"), BARE_FILE_OPEN, "Pictures:jpg;jpeg;png;webp;bmp", NULL);
                    return true;
                }
                if ((art == ART_ONLINE || art == ART_YOUTUBE || art == ART_VIDEO) && kit_menu_row(BARE_ID("im_wrong"), "Wrong cover", "", false)) { art_wrong(it); return true; }
                if (art == ART_OWN && kit_menu_row(BARE_ID("im_own"), "Remove my cover", "", false)) { art_remove_own(it); return true; }
            }
            if (it->kind == PLIST_SONG) {
                int picked = it->picked ? picked_count() : 1, n;
                char label[80];
                snprintf(label, sizeof label, picked > 1 ? "Get song details of %d songs\xE2\x80\xA6" : "Get song details\xE2\x80\xA6", picked);
                bool details = kit_menu_row(BARE_ID("im_details"), label, "", false);
                snprintf(label, sizeof label, picked > 1 ? "Get lyrics for %d songs" : "Get lyrics", picked);
                bool lyrics = lyricmany_can() && kit_menu_row(BARE_ID("im_lyrics"), label, "", false);
                if (details || lyrics) {
                    PlistItem *v = picked_with(i, &n);
                    if (v && details) details_open(v, n);
                    if (v && lyrics) lyricmany_start_items(v, n);
                    free(v);
                    return true;
                }
            }
            if (kit_menu_row(BARE_ID("im_folder"), "Show in folder", "", false)) {
                wchar_t w[4096];
                if (plat_utf8_to_utf16(it->path, -1, w, 4096)) plat_playwin_show_in_folder(w);
                done = true;
            }
        }
    }
    return done;
}

bool side_sort_menu(void) {
    bool done = false;
    kit_heading("SORT BY");
    static const char *const sorts[] = { "Album and track", "Title", "Artist", "File name" };
    for (int i = queue_music() ? 0 : 3; i < 4; i++)
        if (kit_menu_row(BARE_IDI("qm_sort", i), sorts[i], "", false)) { queue_sort(i); done = true; }
    return done;
}

bool side_mode_menu(void) {
    bool done = false;
    kit_heading("THIS QUEUE IS");
    static const struct { PlistMode mode; const char *name; } modes[] = { { PLIST_AUTO, "Automatic" }, { PLIST_MUSIC, "Music" }, { PLIST_VIDEOS, "Video" } };
    for (int i = 0; i < 3; i++) {
        const char *detail = modes[i].mode == PLIST_AUTO && Q.choice == PLIST_AUTO ? (queue_music() ? "Music" : "Video") : "";
        if (kit_menu_row(BARE_IDI("qm_mode", i), modes[i].name, detail, Q.choice == modes[i].mode)) { queue_set_mode(modes[i].mode); done = true; }
    }
    return done;
}

bool side_queue_menu(void) {
    bool done = false;
    if (kit_menu_row(BARE_ID("qm_add"), "Add a file\xE2\x80\xA6", "", false)) { bare_file_dialog(BARE_ID("queue_add"), BARE_FILE_OPEN, NULL, NULL); done = true; }
    if (kit_menu_row(BARE_ID("qm_folder"), "Add a folder\xE2\x80\xA6", "", false)) { bare_file_dialog(BARE_ID("queue_add"), BARE_FILE_FOLDER, NULL, NULL); done = true; }
    if (kit_menu_row(BARE_ID("qm_open"), "Open a playlist\xE2\x80\xA6", "", false)) {
        bare_file_dialog(BARE_ID("queue_open"), BARE_FILE_OPEN, "Playlists:m3u8;m3u", NULL);
        done = true;
    }
    if (kit_menu_row(BARE_ID("qm_save"), "Save as a playlist\xE2\x80\xA6", "", false)) {
        bare_file_dialog(BARE_ID("queue_save"), BARE_FILE_SAVE, "Playlists:m3u8", queue_music() ? "Music.m3u8" : "Videos.m3u8");
        done = true;
    }
    if (queue_has_last() && kit_menu_row(BARE_ID("qm_last"), "Go back to the last queue", "", false)) { queue_open_last(); done = true; }
    if (queue_music() && Q.l.n && kit_menu_row(BARE_ID("qm_details"), "Get song details\xE2\x80\xA6", "", false)) { details_open(Q.l.v, Q.l.n); done = true; }
    if (queue_music() && Q.l.n && lyricmany_can() && kit_menu_row(BARE_ID("qm_lyrics"), "Get lyrics", "", false)) { lyricmany_start_items(Q.l.v, Q.l.n); done = true; }
    int looked, all;
    if (queue_music() && Q.l.n && !art_finding(&looked, &all) && kit_menu_row(BARE_ID("qm_covers"), "Find missing covers", "", false)) { art_find_all(); done = true; }
    kit_separator();
    if (kit_menu_row(BARE_ID("qm_sorts"), "Sort by", ">", false)) ui_sort_menu();
    if (kit_menu_row(BARE_ID("qm_modes"), "This queue is", ">", false)) ui_mode_menu();
    kit_separator();
    if (!queue_music()) {
        bool on = pref_int("autoplay", 1) != 0;
        if (kit_menu_row(BARE_ID("qm_auto"), "Play the next video by itself", "", on)) { pref_set_int("autoplay", !on); done = true; }
    }
    if (kit_menu_row(BARE_ID("qm_forget"), "Clear play history", "", false)) { plays_clear(); kit_say("Play history cleared."); done = true; }
    if (kit_menu_row(BARE_ID("qm_clear"), "Clear the queue", "", false)) { queue_clear(); done = true; }
    return done;
}

void side_dialogs(void) {
    const char *f = bare_file_chosen(BARE_ID("queue_add"));
    if (f && f[0]) queue_add(&f, 1, false, -1);
    f = bare_file_chosen(BARE_ID("cover_file"));
    int song = queue_find(S.cover_of);
    if (f && f[0] && song >= 0) art_choose(&Q.l.v[song], f);
    f = bare_file_chosen(BARE_ID("queue_open"));
    if (f && f[0]) queue_open(&f, 1, -1);
    f = bare_file_chosen(BARE_ID("queue_save"));
    if (f && f[0]) kit_say(queue_save_as(f) ? "Playlist saved." : "Couldn't save the playlist. Choose a different folder.");
}

/* ---- the queue ---- */

static void filter(void) {
    if (S.shown_for == Q.changes && !strcmp(S.shown_find, S.find)) return;
    S.shown_for = Q.changes;
    snprintf(S.shown_find, sizeof S.shown_find, "%s", S.find);
    S.nshown = 0;
    if (!S.find[0]) return;
    for (int i = 0; i < Q.l.n && S.nshown < (int)(sizeof S.shown / sizeof *S.shown); i++) {
        const PlistItem *it = &Q.l.v[i];
        if (matches(it)) S.shown[S.nshown++] = i;
    }
}

static BareId row_id(const PlistItem *it, int i) { return BARE_IDI("q", (int)(it->id ? it->id : -1 - i)); }

/* gap: this row makes room above (-1) or below (1) it for the row that is dragged. */
static void row(int i, bool ghost) {
    const PlistItem *it = &Q.l.v[i];
    char title[300], sub[600], len[24] = "", name[700], value[64];
    bool now = i == Q.l.at, music = queue_music();
    queue_title(it, title, sizeof title);
    if (music) snprintf(sub, sizeof sub, "%s%s%s", it->artist, it->artist[0] && it->album[0] ? "  \xC2\xB7  " : "", it->album);
    else plist_episode_label(it, sub, sizeof sub);
    if (it->length > 0) kit_time(len, sizeof len, it->length);
    snprintf(name, sizeof name, "%s%s%s", title, music && it->artist[0] ? ", " : "", music ? it->artist : "");
    Plays p = it->kind == PLIST_VIDEO ? plays_of(it->path) : (Plays){ 0 };
    snprintf(value, sizeof value, "%s%s%s%s", it->picked && !ghost ? "Selected, " : "", it->next ? "Next, " : p.plays ? "Watched, " : "", len, p.part > 0 ? ", started" : "");
    bool taken = false;
    float pw = music ? 40.0f : 71.0f;
    bare_row(.id = ghost ? BARE_ID("ghost_row") : row_id(it, i), .width = BARE_GROW, .height = ROW - 2, .pad = { 5, 8, 5, 7 }, .gap = 10, .radius = 10, .align = BARE_CENTER,
             .color = ghost ? BARE_RGBA(52, 52, 62, 250) : now ? BARE_RGBA(72, 160, 255, 46) : it->picked ? BARE_RGBA(255, 255, 255, 30) : BARE_CLEAR, .hover = { .color = now || ghost ? BARE_CLEAR : HOVER },
             .opacity = !ghost && S.drag && S.drag == it->id ? 0.25f : 1, .shadow = ghost ? SHADOW : (BareShadow){ 0 }, .cursor = BARE_CURSOR_HAND, .focusable = !ghost,
             .passthrough = ghost, .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name, .value = value, .selected = now, .index = i + 1, .count = Q.l.n }) {
        BareState st = bare_this();
        bare_stack(.width = pw, .height = 40, .passthrough = true) {
            art_box(it, pw, 40, 6);
            if (p.part > 0) bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 37, .width = pw * (float)p.part, .height = 3, .color = ACCENT);
            if (now) {
                bare_row(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = pw, .height = 40, .radius = 6, .color = BARE_RGBA(0, 0, 0, 120), .align = BARE_CENTER,
                         .justify = BARE_CENTER) { kit_icon(P.pause || P.eof ? IC_PAUSE : IC_PLAY, 13, BARE_WHITE); }
            }
        }
        bare_column(.width = BARE_GROW, .gap = 1, .passthrough = true) {
            bare_text(title, .size = 13, .weight = now ? BARE_SEMIBOLD : BARE_REGULAR, .color = p.plays ? DIM : BARE_WHITE, .nowrap = true, .ellipsis = true, .max_lines = 1);
            if (sub[0]) bare_text(sub, .size = 11.5f, .color = FAINT, .nowrap = true, .ellipsis = true, .max_lines = 1);
        }
        if (!ghost && st.hovered && !S.drag) {
            if (!now && kit_icon_button(BARE_IDI("q_next", i), "Play next", IC_ADD, 12, 28, it->next)) { queue_play_next(i); taken = true; }
            if (!taken && kit_icon_button(BARE_IDI("q_remove", i), "Remove", IC_REMOVE, 11, 28, false)) { queue_remove(i); taken = true; }
        } else {
            if (it->next) bare_text("Next", .size = 11, .color = ACCENT, .nowrap = true);
            if (p.plays) kit_icon(IC_CHECK, 11, ACCENT);
            bare_text(len, .size = 11.5f, .color = FAINT, .nowrap = true);
        }
        if (ghost || taken) continue;
        if (st.right_clicked || ui_right_again(st)) ui_item_menu(it->id);
        else if (st.pressed && !S.press && it->id) {
            S.press = it->id;
            S.press_y = bare_mouse().y;
            S.grab = S.press_y - st.rect.y;
        } else if (((st.clicked && !S.drag && S.press >= 0) || kit_key_pressed(st)) && !pick(i)) queue_play(i);
        if (st.focused && bare_key_pressed(BARE_KEY_DELETE)) queue_remove(i);
    }
}

static void drag_step(BareState list) {
    float y = bare_mouse().y;
    int from = queue_find(S.press);
    bool held = list.pressed;
    if (S.press && !S.drag && held && from >= 0 && !S.find[0] && fabsf(y - S.press_y) > 6) S.drag = S.press;
    if (S.drag) {
        if (from < 0) { S.drag = S.press = 0; return; }
        float top = y - S.grab - list.rect.y + list.scroll.y;
        int to = (int)floorf(top / ROW + 0.5f);
        S.to = to < 0 ? 0 : to >= Q.l.n ? Q.l.n - 1 : to;
        float in = y - list.rect.y, move = in < EDGE ? in - EDGE : in > list.rect.h - EDGE ? in - list.rect.h + EDGE : 0;
        if (held && move) {
            bare_scroll_to(BARE_ID("q_list"), -1, fmaxf(list.scroll.y + move * 12 * fminf(bare_dt(), 0.05f), 0), true);
            bare_wake();
        }
        if (!held) {
            queue_move(from, S.to);
            S.drag = 0;
        }
        if (bare_key_pressed(BARE_KEY_ESCAPE)) { S.drag = 0; S.press = -1; }   /* -1: no new drag and no click until the button is up */
    }
    if (!held) S.press = 0;
}

static void queue_page(void) {
    char head[96], count[40], len[32];
    int unknown;
    double seconds = queue_length(&unknown);
    kit_count(count, sizeof count, Q.l.n, queue_music() ? "song" : "video", queue_music() ? "songs" : "videos");
    kit_time(len, sizeof len, seconds);
    snprintf(head, sizeof head, seconds > 0 ? "%s  \xC2\xB7  %s%s" : "%s", count, len, unknown ? "+" : "");
    bare_row(.width = BARE_GROW, .align = BARE_CENTER, .gap = 2, .pad = { 0, 0, 0, 6 }) {
        bare_text(Q.l.n ? head : "", .size = 12, .color = DIM, .nowrap = true);
        bare_box(.width = BARE_GROW);
        if (kit_icon_button(BARE_ID("q_add"), "Add a file", IC_ADD, 13, 30, false)) bare_file_dialog(BARE_ID("queue_add"), BARE_FILE_OPEN, NULL, NULL);
        if (kit_icon_button(BARE_ID("q_more"), "Queue options", IC_MORE, 14, 30, false)) ui_queue_menu();
    }
    int looked, all;
    if (art_finding(&looked, &all)) {
        bare_row(.width = BARE_GROW, .align = BARE_CENTER, .gap = 8, .pad = { 0, 0, 0, 6 }) {
            snprintf(head, sizeof head, "Looking for covers: %d of %d\xE2\x80\xA6", looked, all);
            bare_text(head, .size = 12, .color = DIM, .nowrap = true);
            bare_box(.width = BARE_GROW);
            if (kit_button(BARE_ID("q_covers_stop"), "Stop", false, false)) art_stop_finding();
        }
    }
    if (queue_music()) lyricmany_row(0);
    if (Q.l.n > 7 || S.find[0]) kit_field(BARE_ID("q_find"), S.find, sizeof S.find, "Find in the queue", BARE_GROW);
    filter();
    bool found = S.find[0] != 0;
    int n = found ? S.nshown : Q.l.n;
    if (!n) {
        bare_column(.width = BARE_GROW, .pad = { 40, 20, 40, 20 }, .align = BARE_CENTER) {
            bare_text(found ? "No matches." : "The queue is empty.", .size = 13, .color = DIM);
        }
    }
    BareState list = { 0 };
    bare_column(.id = BARE_ID("q_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                .a11y = { .role = BARE_ROLE_LIST, .label = queue_music() ? "Queue" : "Playlist" }) {
        list = bare_this();
        bare_visible(k, n, ROW) {
            int i = found ? S.shown[k] : k;
            bare_column(.width = BARE_GROW, .height = ROW, .pad = { 0, 10, 0, 0 }) {
                int from = S.drag ? queue_find(S.drag) : -1;
                bool mark = from >= 0 && k == S.to && from != S.to;
                bare_stack(.width = BARE_GROW, .height = ROW - 2) {
                    if (i < Q.l.n) row(i, false);
                    if (mark) bare_box(.position = BARE_ABSOLUTE, .x = 6, .y = from < S.to ? ROW - 3 : -2, .width = BARE_PERCENT(94), .height = 2, .radius = 1, .color = ACCENT);
                }
            }
        }
    }
    drag_step(list);
    const PlistItem *now = queue_now();
    if (now && now->id && S.followed != now->id && !S.drag && !found && list.rect.h > 0) {   /* the item that starts comes into view */
        float y = Q.l.at * ROW;
        if (y < list.scroll.y || y + ROW > list.scroll.y + list.rect.h) bare_scroll_to(BARE_ID("q_list"), -1, fmaxf(y - ROW * 2, 0), !S.followed);
        S.followed = now->id;
    }
}

/* ---- the panel ---- */

static void tab(Side s, const char *name) {
    if (kit_chip(BARE_IDI("side_tab", s), name, side_open() == s, BARE_ROLE_TAB) && side_open() != s) side_toggle(s);
}

void side_panel(BareVec2 size) {
    float w = side_width(size);
    S.hovered = false;
    if (w <= 0) { S.drag = S.press = 0; return; }
    bare_column(.id = BARE_ID("side"), .position = BARE_ABSOLUTE, .anchor = BARE_TOP_RIGHT, .x = -12, .y = 58, .width = w, .height = size.y - 58 - (size.y < 400 ? 12 : 126),   /* a low window: over the controls, or one row is left */
                .padding = 8, .gap = 6, .radius = 16, .color = BARE_RGBA(18, 18, 23, 251), .border = 1, .border_color = BARE_RGBA(255, 255, 255, 16), .shadow = SHADOW,
                .a11y = { .role = BARE_ROLE_PANE, .label = queue_music() ? "Music panel" : "Video panel" }) {
        S.hovered = bare_this().hovered;
        bare_row(.width = BARE_GROW, .align = BARE_CENTER, .gap = 2, .a11y = { .role = BARE_ROLE_TAB_LIST }) {
            tab(SIDE_QUEUE, queue_music() ? "Queue" : "Playlist");
            if (queue_music()) tab(SIDE_LYRICS, "Lyrics");
            else { tab(SIDE_PICTURE, "Picture"); tab(SIDE_SUBS, "Subtitles"); }
            tab(SIDE_SOUND, "Sound");
            bare_box(.width = BARE_GROW);
            if (kit_icon_button(BARE_ID("side_close"), "Close the panel", IC_CLOSE, 10, 28, false)) side_close();
        }
        kit_separator();
        switch (side_open()) {
        case SIDE_QUEUE: queue_page(); break;
        case SIDE_LYRICS: lyrics_page(); break;
        case SIDE_PICTURE: picture_page(); break;
        case SIDE_SUBS: subs_page(); break;
        case SIDE_SOUND: sound_page(); break;
        default: break;
        }
    }
    int from = S.drag ? queue_find(S.drag) : -1;
    if (from >= 0) {
        bare_column(.position = BARE_ABSOLUTE, .x = size.x - w - 6, .y = bare_mouse().y - S.grab, .width = w - 12, .passthrough = true, .scale = 1.02f) { row(from, true); }
    }
}
