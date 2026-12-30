/* details.c: see details.h. */
#include "details.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "covers.h"
#include "kit.h"
#include "lyricmany.h"
#include "queue.h"
#include "soundid.h"
#include "sound.h"
#include "store.h"
#include "tagjob.h"
#include "ui.h"

#define ROW 50.0f

static struct { bool open, replace, online; bool chosen; int at; int undo; TagJob ran; } S;

static const char *const labels[TAG_FIELDS] = { "Title", "Artist", "Album", "Album artist", "Year", "Track", "Genre" };

void details_open(const PlistItem *items, int n) {
    if (tagjob_running() == TAGJOB_WRITE || tagjob_running() == TAGJOB_UNDO) {   /* the sheet of the change that runs or waits */
        S.open = true;
        bare_wake();
        return;
    }
    S.online = covers_enabled() && !store_is_private();
    if (!tagjob_search(items, n, S.online)) { kit_say("Wait until the tags are written."); return; }
    S.open = true;
    S.at = 0;
    S.chosen = false;
    S.undo = tagjob_undo_count();
    bare_wake();
}
bool details_is_open(void) { return S.open; }

static void changed(const char *path) { queue_reread(path); }

void details_frame(void) {
    const PlistItem *it = queue_now();
    /* mpv opens the next song early, and a fade has the last one open. With two songs that repeat, one of them must be free at some time */
    int next = queue_music() && !(Q.repeat == PLIST_REPEAT_ALL && Q.l.n <= 2) ? queue_next_index() : -1;
    bool on = it && P.path[0] && !P.idle;
    tagjob_playing((const char *const[TAGJOB_OPEN]){ on ? it->path : NULL, on && next >= 0 ? Q.l.v[next].path : NULL, sound_tail_file() });
    TagJob ran = tagjob_running();
    tagjob_poll(changed);
    static bool rested;
    if (tagjob_rests() && !rested) S.undo = tagjob_undo_count();
    rested = tagjob_rests();
    if (ran == TAGJOB_NONE || tagjob_running() != TAGJOB_NONE) return;
    char text[160], count[48];
    S.undo = tagjob_undo_count();
    if (ran == TAGJOB_UNDO) {
        int failed, n = tagjob_undone(&failed);
        kit_count(count, sizeof count, n, "song", "songs");
        if (failed) snprintf(text, sizeof text, "Restored the old tags of %s. %d couldn't be changed.", count, failed);
        else snprintf(text, sizeof text, "Restored the old tags of %s.", count);
        kit_say(text);
        S.open = false;
    } else if (ran == TAGJOB_WRITE) {
        int n, done = 0, failed = 0;
        const TagRow *r = tagjob_rows(&n);
        for (int i = 0; i < n; i++) { done += r[i].wrote == WROTE_DONE; failed += r[i].wrote > WROTE_DONE; }
        kit_count(count, sizeof count, done, "song", "songs");
        if (failed) snprintf(text, sizeof text, "Changed the tags of %s. %d couldn't be changed.", count, failed);
        else snprintf(text, sizeof text, "Changed the tags of %s.", count);
        kit_say(text);
    }
}

/* ---- the sheet ---- */

static bool check_box(BareId id, const char *name, bool on, bool can) {
    bool turned = false;
    bare_row(.id = id, .width = 20, .height = 20, .radius = 6, .align = BARE_CENTER, .justify = BARE_CENTER, .color = on && can ? ACCENT : BARE_CLEAR, .border = 1.5f,
             .border_color = on && can ? ACCENT : BARE_RGBA(255, 255, 255, can ? 110 : 40), .cursor = can ? BARE_CURSOR_HAND : BARE_CURSOR_DEFAULT, .focusable = can,
             .a11y = { .role = BARE_ROLE_CHECKBOX, .label = name, .checked = on && can, .disabled = !can }) {
        BareState st = bare_this();
        turned = can && (st.clicked || kit_key_pressed(st));
        if (on && can) kit_icon(IC_CHECK, 11, BARE_WHITE);
    }
    return turned;
}

static const char *state_text(const TagRow *r, unsigned fields, bool replace) {
    switch (r->wrote) {
    case WROTE_WAITS: return "Changes when this song ends.";
    case WROTE_DONE: return "Changed.";
    case WROTE_FAILED: return "Couldn't change this file. It might be read-only or open in another app.";
    case WROTE_NO_FIELD: return "This type of file can't hold tags.";
    case WROTE_CLOUD: return "This file is only online.";
    default: break;
    }
    switch (r->state) {
    case ROW_WAITS: return tagjob_running() == TAGJOB_SEARCH ? "Waiting\xE2\x80\xA6" : "Not checked.";
    case ROW_WEAK: return "A similar song was found, but it isn't a sure match.";
    case ROW_NONE: return "Not found.";
    case ROW_NEEDS_KEY: return "Needs your AcoustID account.";
    case ROW_OFFLINE: return "No answer. Check your connection.";
    case ROW_NO_TAGS: return "This type of file can't hold tags.";
    case ROW_CLOUD: return "This file is only online.";
    case ROW_OFF: return "Not checked.";
    default: return fields ? "" : tagfind_changes(&r->have, &r->pick, replace) ? "Turned off." : "Nothing to change.";
    }
}

static void change_text(const TagRow *r, unsigned fields, char *out, size_t cap) {
    size_t n = 0;
    out[0] = 0;
    if (fields && r->pick.source == TAG_YOUTUBE) n = (size_t)snprintf(out, cap, "From YouTube");
    if (fields && r->pick.source == TAG_ACOUSTID) n = (size_t)snprintf(out, cap, "From the sound");
    for (int i = 0; i < TAG_FIELDS && n < cap; i++) {
        char x[16];
        if (fields & (1u << i)) n += (size_t)snprintf(out + n, cap - n, "%s%s: %s", n ? "  \xC2\xB7  " : "", labels[i], tagfind_text(&r->pick.tags, 1u << i, x));
    }
}

static void song_row(int i, TagRow *r) {
    unsigned fields = tagjob_fields(r, S.replace), all = r->wrote == WROTE_NOT && r->state == ROW_FOUND ? tagfind_changes(&r->have, &r->pick, S.replace) : 0;
    char what[1200], name[400];
    const char *title = r->have.title[0] ? r->have.title : kit_base_name(r->path);
    change_text(r, fields, what, sizeof what);
    if (!what[0] || r->wrote != WROTE_NOT) snprintf(what, sizeof what, "%s", state_text(r, fields, S.replace));
    snprintf(name, sizeof name, "%s", title);
    bare_row(.id = BARE_IDI("dt_row", i), .width = BARE_GROW, .height = ROW - 2, .pad = { 0, 10, 0, 10 }, .gap = 12, .radius = 10, .align = BARE_CENTER,
             .color = S.at == i ? BARE_RGBA(72, 160, 255, 40) : BARE_CLEAR, .hover = { .color = S.at == i ? BARE_RGBA(72, 160, 255, 40) : HOVER }, .focusable = true,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name, .value = what, .selected = S.at == i }) {
        BareState st = bare_this();
        if (check_box(BARE_IDI("dt_on", i), "Change this song", !r->off, all != 0)) r->off = !r->off;
        else if (st.clicked || kit_key_pressed(st)) { S.at = i; S.chosen = true; }
        bare_column(.width = BARE_GROW, .gap = 1, .passthrough = true) {
            bare_text(title, .size = 13, .color = BARE_WHITE, .nowrap = true, .ellipsis = true, .max_lines = 1);
            bare_text(what, .size = 11.5f, .color = fields || r->wrote == WROTE_DONE ? ACCENT : FAINT, .nowrap = true, .ellipsis = true, .max_lines = 1);
        }
    }
}

/* The songs that only their sound can tell, and the way to an account. */
static void connect_row(int songs) {
    char code[24], text[200], count[48];
    LinkState s = soundid_link(code);
    if (s == LINK_DONE) { soundid_connect_stop(); tagjob_again(ROW_NEEDS_KEY); return; }
    kit_count(count, sizeof count, songs, "song isn't", "songs aren't");
    if (s == LINK_NONE) snprintf(text, sizeof text, "%s in the music databases by name. Connect AcoustID to find %s by sound.", count, songs == 1 ? "it" : "them");
    else if (s == LINK_WAITS) snprintf(text, sizeof text, "Enter the code %s on acoustid.org to connect.", code);
    else snprintf(text, sizeof text, "%s", s == LINK_ASKS ? "Asking AcoustID for a code\xE2\x80\xA6" : s == LINK_DECLINED ? "AcoustID isn't connected, because the code was declined." :
                  s == LINK_EXPIRED ? "The code is no longer valid. Connect again to get a new one." : "No answer from AcoustID. Check your connection.");
    if (s == LINK_ASKS || s == LINK_WAITS) bare_wake_in(0.3f);
    bare_row(.id = BARE_ID("dt_sound"), .width = BARE_GROW, .pad = { 8, 10, 8, 14 }, .gap = 10, .radius = 10, .align = BARE_CENTER, .color = BARE_RGBA(255, 255, 255, 10)) {
        bare_column(.width = BARE_GROW) bare_text(text, .size = 13, .color = BARE_WHITE, .max_lines = 2);
        if (s == LINK_WAITS) { if (kit_button(BARE_ID("dt_page"), "Open acoustid.org", false, false)) soundid_open_page(); }
        else if (s != LINK_ASKS && kit_button(BARE_ID("dt_connect"), "Connect", false, false)) soundid_connect();
    }
}

/* What a search sends, for the last line of the sheet. */
static const char *who_gets(void) {
    bool video = covers_youtube_enabled(), sound = soundid_on();
    return video && sound ? "Names and lengths go to iTunes, MusicBrainz and LRCLIB, video IDs to YouTube, and sound fingerprints to AcoustID." :
           sound ? "Names and lengths go to iTunes, MusicBrainz and LRCLIB, and sound fingerprints to AcoustID." :
           video ? "Names and lengths go to iTunes, MusicBrainz and LRCLIB, and video IDs to YouTube." : "Names and lengths go to iTunes, MusicBrainz and LRCLIB.";
}

/* All fields of one song: the value now, and the new one. */
static void song_fields(TagRow *r) {
    unsigned all = r->state == ROW_FOUND ? tagfind_changes(&r->have, &r->pick, S.replace) : 0;
    bool can = r->wrote == WROTE_NOT && !r->off && tagjob_running() == TAGJOB_NONE;
    bare_text(kit_base_name(r->path), .size = 12, .color = DIM, .nowrap = true, .ellipsis = true, .max_lines = 1);
    for (int i = 0; i < TAG_FIELDS; i++) {
        char x[16], y[16];
        unsigned f = 1u << i;
        const char *now = tagfind_text(&r->have, f, x), *new = tagfind_text(&r->pick.tags, f, y);
        bool change = (all & f) != 0, on = change && !(r->skip & f);
        bare_row(.width = BARE_GROW, .min_height = 44, .gap = 10, .align = BARE_CENTER) {
            if (check_box(BARE_IDI("dt_field", i), labels[i], on, change && can)) r->skip ^= f;
            bare_column(.width = BARE_GROW, .gap = 1) {
                bare_text(labels[i], .size = 11, .color = FAINT);
                if (now[0] || !on) bare_text(now[0] ? now : "Empty", .size = 13, .color = on ? FAINT : now[0] ? BARE_WHITE : FAINT, .strike = on, .nowrap = true, .ellipsis = true, .max_lines = 1);
                if (on) bare_text(new, .size = 13, .weight = BARE_SEMIBOLD, .color = BARE_WHITE, .nowrap = true, .ellipsis = true, .max_lines = 1);
            }
        }
    }
}

static void get_lyrics(const TagRow *rows, int n) {
    int64_t *ids = malloc(sizeof *ids * (size_t)n);
    for (int i = 0; ids && i < n; i++) ids[i] = rows[i].id;
    if (ids) lyricmany_start(ids, n);
    free(ids);
}

void details_sheet(BareVec2 size) {
    if (!S.open) return;
    int n, songs = 0, waits = 0, sounds = 0;
    TagRow *rows = tagjob_rows(&n);
    TagJob job = tagjob_running();
    for (int i = 0; i < n; i++) { songs += tagjob_fields(&rows[i], S.replace) != 0; waits += rows[i].wrote == WROTE_WAITS; sounds += rows[i].state == ROW_NEEDS_KEY; }
    if (S.at >= n) S.at = 0;
    for (int i = 0; !S.chosen && i < n; i++)   /* the first song with something to see */
        if (tagjob_fields(&rows[i], S.replace)) { S.at = i; S.chosen = true; }
    bool close = bare_key_pressed(BARE_KEY_ESCAPE);
    float w = fminf(size.x - 32, 860), h = fminf(size.y - 90, 640);
    bool wide = w >= 640;
    bare_stack(.id = BARE_ID("dt_shade"), .position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = size.x, .height = size.y, .color = BARE_RGBA(0, 0, 0, 150)) {
        if (bare_this().clicked) { /* the shade takes the clicks */ }
        bare_column(.id = BARE_ID("dt"), .position = BARE_ABSOLUTE, .x = (size.x - w) / 2, .y = (size.y - h) / 2 + 14, .width = w, .height = h, .padding = 18, .gap = 10,
                    .radius = 18, .color = SOLID, .border = 1, .border_color = BARE_RGBA(255, 255, 255, 18), .shadow = SHADOW,
                    .a11y = { .role = BARE_ROLE_DIALOG, .label = "Song details" }) {
            char text[200], count[48];
            bare_row(.width = BARE_GROW, .align = BARE_CENTER) {
                bare_text("Song details", .size = 18, .weight = BARE_SEMIBOLD, .color = BARE_WHITE);
                bare_box(.width = BARE_GROW);
                if (kit_icon_button(BARE_ID("dt_close"), "Close", IC_CLOSE, 11, 32, false)) close = true;
            }
            if (job == TAGJOB_SEARCH) snprintf(text, sizeof text, "Checking song %d of %d\xE2\x80\xA6", tagjob_done() + (tagjob_done() < tagjob_total()), tagjob_total());
            else if (job != TAGJOB_NONE) snprintf(text, sizeof text, tagjob_rests() ? "The last songs change when they end." : waits ? "Changing the tags\xE2\x80\xA6" : tagjob_waits() ? "The last old tags come back when their songs end." : "Restoring the old tags\xE2\x80\xA6");
            else if (!S.online) snprintf(text, sizeof text, "%s", store_is_private() ? "Private playback doesn't search online." : "Online search for music details is off in Conqueror's settings.");
            else {
                kit_count(count, sizeof count, songs, "song", "songs");
                snprintf(text, sizeof text, songs ? "New details for %s." : "No new details to write.", count);
            }
            bare_text(text, .size = 13, .color = DIM);
            if (sounds && job == TAGJOB_NONE && soundid_on()) connect_row(sounds);
            bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_GROUP, .label = "What changes" }) {
                if (kit_chip(BARE_ID("dt_fill"), "Fill empty fields", !S.replace, BARE_ROLE_RADIO)) S.replace = false;
                if (kit_chip(BARE_ID("dt_replace"), "Replace all fields", S.replace, BARE_ROLE_RADIO)) S.replace = true;
            }
            bare_row(.width = BARE_GROW, .height = BARE_GROW, .gap = 14) {
                bare_column(.id = BARE_ID("dt_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_LIST, .label = "Songs" }) {
                    bare_visible(i, n, ROW) {
                        bare_column(.width = BARE_GROW, .height = ROW, .pad = { 0, 8, 0, 0 }) { song_row(i, &rows[i]); }
                    }
                }
                if (wide && n) {
                    bare_column(.id = BARE_ID("dt_fields"), .width = 290, .height = BARE_GROW, .pad = { 10, 14, 10, 14 }, .gap = 2, .radius = 12, .color = BARE_RGBA(255, 255, 255, 10),
                                .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_GROUP, .label = "Fields" }) { song_fields(&rows[S.at]); }
                }
            }
            lyricmany_row(1);
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                bare_column(.width = BARE_GROW) bare_text(S.online ? who_gets() : " ", .size = 11.5f, .color = FAINT, .ellipsis = true, .max_lines = 2);
                if (job == TAGJOB_SEARCH) { if (kit_button(BARE_ID("dt_stop"), "Stop", false, false)) tagjob_cancel(); }
                else if (S.undo && kit_button(BARE_ID("dt_undo"), "Undo last change", false, job != TAGJOB_NONE && !tagjob_rests())) tagjob_undo();
                if (S.online && n && lyricmany_can() && kit_button(BARE_ID("dt_lyrics"), "Get lyrics", false, false)) get_lyrics(rows, n);
                kit_count(count, sizeof count, songs, "song", "songs");
                snprintf(text, sizeof text, songs ? "Change %s" : "Change songs", count);
                if (kit_button(BARE_ID("dt_write"), text, true, !songs || job != TAGJOB_NONE)) tagjob_write(S.replace);
            }
        }
    }
    if (close) {
        S.open = false;
        tagjob_cancel();
        soundid_connect_stop();
        bare_wake();
    }
}
