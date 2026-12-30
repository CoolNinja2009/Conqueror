/* ui_history.c: the Clear history sheet (More > Clear history..., or Ctrl+K). One Clear button per list, each
 * asking first; Cancel changes nothing. The wording follows docs/notes/state-wording.md. Clearing a list never
 * touches pinned folders, saved views or open tabs. Clear thumbnails empties Conqueror's own cache of video lengths;
 * the posters themselves are Windows' thumbnail cache, which Explorer shares, so it stays. */
#include <stdio.h>
#include <string.h>
#include "app.h"
#include "player.h"
#include "posters.h"
#include "repos.h"

#include "doccache.h"
#include "storescan.h"

typedef struct Item {
    const char *title, *help;
    const char *ask, *ask_body, *done;
    const char *one, *many;            /* how many are kept */
} Item;

enum { IT_LOCATIONS, IT_SEARCHES, IT_CLOSED, IT_COMMANDS, IT_PLAYBACK, IT_THUMBNAILS, IT_DOCUMENTS, IT_STORAGE, IT_COUNT };

static const Item items[IT_COUNT] = {
    { "Clear recent locations",
      "Removes recent locations and the repositories on Home but keeps pinned folders.",
      "Clear recent locations?",
      "Removes all recent locations and the repositories on Home. Pinned folders and open tabs stay.",
      "Recent locations cleared.", "1 location", "%d locations" },
    { "Clear searches",
      "Removes recent searches but keeps pinned searches.",
      "Clear searches?", "Removes all recent searches. Pinned searches stay.",
      "Searches cleared.", "1 search", "%d searches" },
    { "Clear closed tabs",
      "Removes the Ctrl+Shift+T list but keeps open tabs.",
      "Clear closed tabs?", "Removes the closed-tab list, so you can't reopen those tabs. Open tabs stay.",
      "Closed tabs cleared.", "1 closed tab", "%d closed tabs" },
    { "Clear command history",
      "Removes entered commands but keeps folders and tabs.",
      "Clear command history?", "Removes all entered commands. Your folders and tabs stay.",
      "Command history cleared.", "1 command", "%d commands" },
    { "Clear playback history",
      "Removes positions, watched status and plays but keeps the files.",
      "Clear playback history?", "Removes saved positions, watched status, the plays of songs and the queue of the player. The files and thumbnails stay.",
      "Playback history cleared.", "1 item", "%d items" },
    { "Clear thumbnails",
      "Removes saved video lengths and posters but keeps playback history.",
      "Clear thumbnails?", "Removes saved video lengths and posters. They're read again when shown.",
      "Thumbnails cleared.", "1 video length", "%d video lengths" },
    { "Clear document text",
      "Removes the text kept for searches inside documents but keeps the documents.",
      "Clear document text?", "Removes the text kept from your documents. It's read again when you search.",
      "Document text cleared.", "1 document", "%d documents" },
    { "Clear storage history",
      "Removes the recorded sizes of folders and drives but keeps your limits and notes.",
      "Clear storage history?", "Removes the recorded sizes. The storage graph starts again with an estimate.",
      "Storage history cleared.", "1 place", "%d places" },
};

static bool open_;
static int asking = -1;                /* the item whose confirmation shows, or -1 for the list */

static int player_kept;                /* what the player keeps by itself, read when the sheet opens */
static int saved_closed;               /* closed tabs that are saved and not loaded here, read when the sheet opens */

void ui_history_open(void) {
    saved_closed = session_saved_closed();
    player_kept = player_kept_count();
    open_ = true;
    asking = -1;
    app.menu = MENU_NONE;
}

bool ui_history_sheet_open(void) { return open_; }

static int kept(int i) {
    switch (i) {
    case IT_LOCATIONS: return history_count(HIST_LOCATION);
    case IT_SEARCHES: return history_count(HIST_SEARCH);
    case IT_CLOSED: return saved_closed + app.closed_count;
    case IT_PLAYBACK: return watch_count() + player_kept;
    case IT_THUMBNAILS: return media_count() + photo_count();
    case IT_DOCUMENTS: return doccache_count();
    case IT_STORAGE: return store_count();
    default: return history_count(HIST_COMMAND);
    }
}

static void clear(int i) {
    switch (i) {
    case IT_LOCATIONS: history_clear(HIST_LOCATION); repos_clear(); break;
    case IT_SEARCHES: history_clear(HIST_SEARCH); break;
    case IT_CLOSED: history_clear_closed(); saved_closed = 0; break;
    case IT_PLAYBACK: watch_clear_all(); player_kept_clear(); player_kept = 0; break;
    case IT_THUMBNAILS: media_clear(); photo_clear(); posters_clear(); break;
    case IT_DOCUMENTS: doccache_clear(); break;
    case IT_STORAGE: store_clear(); break;
    default: history_clear(HIST_COMMAND); break;
    }
    app_toast("%s", items[i].done);
}

static void title_row(const char *text) {
    bare_row(.gap = 10, .align = BARE_CENTER) {
        ui_icon(IC_HISTORY, 18, L.accent);
        bare_text(text, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
    }
}

static void para(const char *text, float size, BareColor c) {
    bare_text(text, .font = app.font, .size = size, .color = c, .shadow = L.text_shadow);
}

/* A small check box with its label; returns true when clicked. */
static bool check_row(BareId id, const char *label, bool on) {
    bool clicked = false;
    bare_row(.id = id, .gap = 8, .align = BARE_CENTER, .pad = { 2, 6, 2, 2 }, .radius = L.liquid ? 8.0f : 3.0f,
             .hover = { .color = L.hover }, .animate = L.fast) {
        clicked = bare_this().clicked;
        bare_stack(.width = 16, .height = 16, .radius = L.liquid ? 5.0f : 2.0f, .align = BARE_CENTER,
                   .color = on ? L.accent : L.field, .border = on ? 0.0f : 1.0f, .border_color = L.field_border) {
            if (on) ui_icon(IC_CHECK, 10, L.on_accent);
        }
        bare_text(label, .font = app.font, .size = 12, .color = L.text, .nowrap = true);
    }
    return clicked;
}

static void list_view(void) {
    title_row("Clear history");
    para("Clearing a list keeps your files, pinned folders and saved views.", L.font, L.muted);
    for (int i = 0; i < IT_COUNT; i++) {
        int n = kept(i);
        char count[64];
        if (n == 0) snprintf(count, sizeof count, "Nothing kept");
        else if (n == 1) snprintf(count, sizeof count, "%s", items[i].one);
        else snprintf(count, sizeof count, items[i].many, n);
        bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
        bare_row(.id = BARE_IDI("hist_row", (uint32_t)i), .width = BARE_GROW, .gap = 14, .align = BARE_CENTER) {
            bare_column(.width = BARE_GROW, .gap = 3) {
                bare_text(items[i].title, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text,
                          .shadow = L.text_shadow);
                para(items[i].help, 12, L.muted);
                para(count, 11.5f, L.faint);
                if (i == IT_COMMANDS && check_row(BARE_ID("hist_keep_cmd"), "Remember commands I run",
                                                  history_keeps_commands()))
                    history_keep_commands(!history_keeps_commands());
            }
            char name[96];
            snprintf(name, sizeof name, "%s", items[i].title);
            if (ui_button_named(BARE_IDI("hist_clear", (uint32_t)i), 0, "Clear", name, n > 0, false).clicked) asking = i;
        }
    }
    bare_row(.width = BARE_GROW, .justify = BARE_END, .pad = { 6, 0, 0, 0 }) {
        if (ui_button(BARE_ID("hist_done"), 0, "Done", true, true).clicked) open_ = false;

    }
}

static void ask_view(void) {
    const Item *it = &items[asking];
    title_row(it->ask);
    para(it->ask_body, L.font, L.muted);
    bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
        bool cancel = ui_button(BARE_ID("hist_cancel"), 0, "Cancel", true, false).clicked;
        bool go = ui_button(BARE_ID("hist_ok"), 0, "Clear", true, true).clicked;   /* a click: it can't be undone */
        if (cancel) asking = -1;
        else if (go) {
            clear(asking);
            asking = -1;
            open_ = false;
        }
    }
}

void ui_history_sheet(void) {
    if (!open_) return;
    if (asking >= 0 && kept(asking) == 0) asking = -1;   /* emptied meanwhile (closed tabs reopened) */
    if (bare_key_pressed(BARE_KEY_ESCAPE)) {
        if (asking >= 0) asking = -1;
        else { open_ = false; return; }
    }
    bare_stack(.id = BARE_ID("hist_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Clear history" },
               .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("hist_sheet"), .width = asking >= 0 ? 440.0f : 540.0f, .padding = 22, .gap = 12,
                    .radius = L.liquid ? 26.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                    .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,
                    .shadow = L.float_shadow, .animate = L.ui) {
            if (asking >= 0) ask_view();
            else list_view();
        }
    }
}
