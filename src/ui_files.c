/* ui_files.c: what's in the location. Details (sortable, resizable columns)
 * and tiles (thumbnails through bare_picture, stills only so an idle window
 * stays idle), Home and This PC, the distinct empty / denied / unavailable /
 * missing states, and keyboard selection.
 *
 * Only the rows on screen are declared (bare_visible), keyed by file
 * identity, so a recycled row never carries another file's hover or fade.
 *
 * Resting the mouse on a video's tile scrubs it: across the picture, a frame
 * from that far into the film (play/thumbs.c, libmpv from the player that
 * ships with Conqueror; nothing without it, and never an online-only file). */
#include <math.h>
#include <stdlib.h>
#include "app.h"
#include "nexus_art.h"
#include "cardfacts.h"
#include "covers.h"
#include "sizes.h"
#include "ed/edfile.h"
#include "icons.h"
#include "arcview.h"
#include "play/mpvlib.h"
#include "pics.h"
#include "play/thumbs.h"
#include "ui_pics.h"
#include "ui_commands.h"
#include "ui_tags.h"
#include "ui_continue.h"
#include "ui_profiles.h"
#include "ui_git.h"
#include "ui_repos.h"
#include "ui_plugins.h"
#include "ui_safety.h"
#include "db.h"

#include <stdio.h>
#include <string.h>

static BareRect focus_rect[2]; /* where the focused item of each pane was last drawn: a menu from the keys opens there */
/* Thumbnails come in three icon sizes (app.icon_size): Medium, Large and Extra large. TK scales the picture of a
 * tile; the name under it keeps its size. tiles() sets TK each frame. */
static float TK = 1.0f;
#define CARDS (L.part[TP_TILES] == 1)     /* folders as large pictures and files as cards (Nexus) */
#define TILE_W ((CARDS ? 144.0f : 172.0f) * TK)
#define TILE_H ((CARDS ? 62.0f : 104.0f) + PIC_H)
#define PIC_W (CARDS ? TILE_W - 16.0f : 156.0f * TK)
#define PIC_H ((CARDS ? 96.0f : 124.0f) * TK)
#define TEXT_W (CARDS ? PIC_W : 148.0f * TK)
#define TILE_GAP_X (CARDS ? 10.0f : 16.0f)
#define TILE_GAP_Y (CARDS ? 10.0f : 14.0f)
#define TILE_HEAD (CARDS ? 32.0f : 0.0f)

/* A partial folder row has empty cells before the first file. Keep those cells
 * out of the model, selection, scroll targets and arrow-key navigation. */
static int tile_break(Tab *t, int n) {
    if (!CARDS || tab_searching(t) || t->group != GROUP_NONE || t->last_watched) return n;   /* folders are not first there */
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        const FsEntry *e = tab_at(t, mid);
        if (e && fs_is_dir(e)) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static int tile_gap(int split, int n, int cols) {
    return split < n ? (cols - split % cols) % cols : 0;
}

/* The top of a row of tiles in the content of the list, with its heading. Nexus has a heading over the first row and over the
 * first row of files; the other rows have none. row can be the number of rows: then it is the end of the last one. */
static bool tile_headed(int row, int split, int n, int cols) {
    return CARDS && (!row || (split < n && row == (split + cols - 1) / cols));
}

static float tile_top(int row, int split, int n, int cols) {
    int heads = !CARDS || !row ? 0 : 1 + (split > 0 && split < n && row > (split + cols - 1) / cols);
    return 10 + ui_list_top + (float)row * (TILE_H + TILE_GAP_Y) + (float)heads * TILE_HEAD;
}

float ui_list_top;             /* see app.h */

static bool kb_focus;          /* show the focus ring: the keyboard moved it */

bool ui_files_focus_shown(void) { return kb_focus; }

/* Drag to select (see band_update) */
static struct {
    bool down;            /* a press on this list is going on */
    bool armed;           /* it began where a band may start */
    bool active;          /* it moved far enough: the band shows and selects */
    const Tab *tab;       /* the list it belongs to (compared, never read) */
    uint32_t pane;
    double seen;          /* the time of the last frame that drew that list */
    BareVec2 from;        /* content coordinates */
    bool ctrl, shift;
    uint64_t *base;       /* what was selected when it began (Ctrl/Shift) */
    int base_n, base_cap;
} band;
static bool band_under, band_under_name;   /* this frame: the pointer is over an item; in Details, over its name */

static bool band_mine(const Tab *t) { return band.tab == t && band.pane == ui_pane; }
static bool band_busy(const Tab *t) { return band_mine(t) && band.active; }
static double pulse_at;

/* ---- shared ------------------------------------------------------------------------------------ */

/* Both panes of a split can show the same folder: their element IDs differ by pane (pane 0 keeps the plain ones). */
static BareId PID(const char *n) { return ui_pane ? bare_id_index(n, 0x5A11u) : bare_id(n); }
static BareId PIDI(const char *n, uint32_t i) { return bare_id_index(n, ui_pane ? i ^ 0x9E3779B1u : i); }

static BareId row_id(const char *kind, uint64_t id) { return PIDI(kind, (uint32_t)(id ^ (id >> 32))); }

static bool is_picture_ext(const char *ext) {
    PicClass c = pics_class(ext);
    return c == PIC_PLAIN || c == PIC_RAW || (c == PIC_MADE && pics_by_ffmpeg(ext));
}

/* Songs whose file has no picture: the try of the Windows picture failed. Bare tries a failed picture again each
 * 5 seconds while it is asked for; then the tile would show the icon for a moment and Windows would read the song
 * again. So a failed song is not asked for again until its size or time changes. */
#define NO_ART 2048
static uint64_t no_art[NO_ART];   /* key of the song (never 0), at key % NO_ART */

static uint64_t art_key(const char *song8, uint64_t size, uint64_t mtime, int width, int height) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (const unsigned char *c = (const unsigned char *)song8; *c; c++) h = (h ^ *c) * 0x100000001B3ull;
    uint64_t more[3] = { size, mtime, (uint64_t)(uint32_t)width << 32 | (uint32_t)height };
    for (int i = 0; i < 3; i++) h = (h ^ more[i]) * 0x100000001B3ull;
    return h ? h : 1;
}

BareImage ui_song_picture(const wchar_t *song, uint64_t size, uint64_t mtime, bool cloud, int width, int height) {
    wchar_t cover[2048];
    char cover8[3 * countof(cover)], song8[ADDR_MAX * 3];
    bool have = covers_cached(song, size, mtime, cover, countof(cover));
    if (have) u8_from_w(cover8, sizeof cover8, cover, -1);
    if (have && covers_is_own(cover)) return bare_picture(cover8, .width = width, .height = height, .still = true);
    u8_from_w(song8, sizeof song8, song, -1);
    uint64_t key = art_key(song8, size, mtime, width, height) ^ (cloud ? 1u : 0u);   /* a song that is on this PC now gets a new try */
    if (!key) key = 1;
    if (no_art[key % NO_ART] != key) {
        BarePictureOptions options = { .width = width, .height = height, .still = true, .poster = true,
                                       .cached_only = cloud };
        BareImage img = bare_picture_(song8, options);
        if (img) return img;
        if (!bare_picture_failed(song8, options)) return 0;   /* Windows still reads it */
        no_art[key % NO_ART] = key;
    }
    return have ? bare_picture(cover8, .width = width, .height = height, .still = true) : 0;
}

static bool is_audio_ext(const char *ext) {
    static const char *x[] = { "mp3", "m4a", "aac", "flac", "wav", "ogg", "oga", "opus", "wma", "aif", "aiff", "alac",
                               "ape", "wv", "mka" };
    for (int i = 0; i < countof(x); i++) if (_stricmp(ext, x[i]) == 0) return true;
    return false;
}

static void entry_u8_path(const Tab *t, const FsEntry *e, char *out, int cap) {
    wchar_t p[ADDR_MAX];
    tab_entry_path(t, e, p, countof(p));
    u8_from_w(out, cap, p, -1);
}

/* A search result's folder, as the Folder column shows it: below the searched folder, or its name. */
static const char *result_folder(const Tab *t, const FsEntry *e) { return e->dir && e->dir[0] ? e->dir : t->title; }

static void searching_dots(const char *label) {
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 12) {
        double ph = bare_time() - pulse_at;
        bare_row(.gap = 7) {
            for (int i = 0; i < 3; i++) {
                float k = (float)((int)(ph * 3 + 3 - i) % 3 == 0);
                bare_box(.id = PIDI("dot", i), .width = 8, .height = 8, .radius = 4, .color = L.accent,
                         .opacity = 0.3f + 0.7f * k, .scale = 0.8f + 0.3f * k, .animate = L.ui);
            }
        }
        bare_text(label, .font = app.font, .size = L.font, .color = L.muted, .shadow = L.text_shadow);
    }
    bare_wake_in(0.33f);
}

static void click_select(Tab *t, const FsEntry *e, int pos) {
    bool ctrl = bare_key_down(BARE_KEY_CTRL), shift = bare_key_down(BARE_KEY_SHIFT);
    kb_focus = false;
    if (shift) {
        if (!ctrl) tab_select_none(t);
        tab_select_range(t, t->anchor, pos);
    } else if (ctrl) {
        tab_select(t, e->id, !tab_selected(t, e->id));
        t->anchor = pos;
    } else {
        tab_select_none(t);
        tab_select(t, e->id, true);
        t->anchor = pos;
    }
    t->focus = e->id;
    app_end_edit();
}

/* ---- states -------------------------------------------------------------------------------------- */

static void state_card(uint32_t glyph, const char *title, const char *detail, int *action, const char *a1,
                       const char *a2) {
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .pad = { ui_list_top, 0, 0, 0 }, .align = BARE_CENTER, .justify = BARE_CENTER) {
        bare_column(.id = PID("state"), .max_width = 440, .pad = { 28, 32, 26, 32 }, .gap = 10,
                    .align = BARE_CENTER, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid && !L.glassy ? L.glass_knob : (BareGlass){ 0 },
                    .color = L.glassy ? BARE_CLEAR : L.liquid ? BARE_RGBA(255, 255, 255, L.dark ? 10 : 60) : BARE_CLEAR,
                    .border = L.liquid && !L.glassy ? 1.0f : 0, .border_color = L.edge, .animate = L.ui) {
            ui_icon(glyph, 34, L.muted);
            bare_box(.height = 2);
            bare_text(title, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text,
                      .align = BARE_CENTER, .shadow = L.text_shadow);
            if (detail) bare_text(detail, .font = app.font, .size = L.font, .color = L.muted, .align = BARE_CENTER,
                                  .shadow = L.text_shadow);
            if (a1 || a2) {
                bare_box(.height = 6);
                bare_row(.gap = 8) {
                    if (a1 && ui_button(PID("state_a1"), 0, a1, true, true).clicked) *action = 1;
                    if (a2 && ui_button(PID("state_a2"), 0, a2, true, false).clicked) *action = 2;
                }
            }
        }
    }
}

/* An archive that couldn't be listed: why, and what to do. False for the states a folder has too. */
static bool archive_state(Tab *t, const FsSnap *s) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    if (!arcview_split(t->path, archive, ADDR_MAX, inner, ADDR_MAX)) return false;
    char name[NAME_MAX_U8], detail[NAME_MAX_U8 + 300];
    u8_from_w(name, sizeof name, path_leaf(archive), -1);
    int action = 0;
    bool retry = true;
    switch (s->error) {
    case PLAT_ERR_INVALID_PASSWORD:
        snprintf(detail, sizeof detail, "Enter the password to see the files in \"%s\".", name);
        state_card(IC_LOCK, "Encrypted archive", detail, &action, "Enter password", NULL);
        break;
    case PLAT_ERR_BAD_FORMAT:
        snprintf(detail, sizeof detail, "\"%s\" isn't a ZIP, 7z, tar.gz or other archive Conqueror can open. Check the "
                 "file type, or open it with another app.", name);
        state_card(IC_WARN, "This isn't an archive", detail, &action, NULL, "Close");
        retry = false;
        break;
    case PLAT_ERR_FILE_CORRUPT:
        snprintf(detail, sizeof detail, "\"%s\" is damaged, incomplete or not a supported archive. Copy or download it "
                 "again, or open it with a newer 7-Zip.", name);
        state_card(IC_WARN, "Can't open this archive", detail, &action, "Retry", "Close");
        break;
    case PLAT_ERR_MOD_NOT_FOUND:
        state_card(IC_WARN, "Archive engine missing", "7-Zip is missing from this copy of Conqueror. "
                   "Install Conqueror again.", &action, "Retry", "Close");
        break;
    case PLAT_ERR_PROCESS_ABORTED:
        snprintf(detail, sizeof detail, "7-Zip stopped while reading \"%s\". Try again.", name);
        state_card(IC_WARN, "Can't open this archive", detail, &action, "Retry", "Close");
        break;
    case PLAT_ERR_PATH_NOT_FOUND:
        snprintf(detail, sizeof detail, "It may have been renamed or deleted in \"%s\".", name);
        state_card(IC_WARN, "This folder isn't in the archive", detail, &action, "Go up", "Close");
        if (action == 1) tab_up(t);
        if (action != 2) return true;
        retry = false;
        break;
    default:
        return false;
    }
    if (action == 1 && retry) ui_arc_enter_password(t);
    else if (action == 2) {   /* Close: the folder with the archive, the archive selected */
        wchar_t parent[ADDR_MAX];
        char leaf[NAME_MAX_U8];
        u8_from_w(leaf, sizeof leaf, path_leaf(archive), -1);
        if (path_parent(archive, parent, ADDR_MAX)) tab_go(t, LOC_DIR, parent, leaf);
    }
    return true;
}

/* A folder with no rows has its own menu too: New, Paste, Properties. Call it inside the element of the state. */
static void folder_menu_click(Tab *t) {
    if (bare_this().right_clicked && t->kind == LOC_DIR && !ui_dnd_swallow()) { tab_select_none(t); ui_ctx_space(); }
}

/* True when a state was shown instead of the items. */
static bool folder_state(Tab *t) {
    FsSnap *s = &t->snap;
    int action = 0;
    char detail[600];
    /* search: a query that can't run, nothing yet, or nothing at all */
    if (t->filter[0] && t->search_err[0] && !strcmp(t->filter, t->search_q)) {
        state_card(IC_SEARCH, "This search can't run", t->search_err, &action, "Clear search", NULL);
        if (action == 1) t->filter[0] = 0;
        return true;
    }
    bool searching = tab_searching(t);
    /* inside files: the folder's own rows say nothing about the text, so wait for the results */
    if (t->content && t->filter[0] && !searching && t->kind == LOC_DIR && tab_search_pending(t)) {
        searching_dots("Searching inside files");
        return true;
    }
    if (t->kind != LOC_DIR && !searching) {   /* Home and This PC have no folder of their own to show meanwhile */
        bool pc = t->kind == LOC_THISPC;
        if (tab_search_pending(t)) searching_dots(pc ? "Searching your drives" : "Searching selected folders");
        else state_card(IC_SEARCH, pc ? "Search your drives" : "Search selected folders", "Enter part of a name, or use filters like ext:pdf or size:>10mb.",
                        &action, NULL, NULL);
        return true;
    }
    if (tab_count(t) == 0 && t->continue_watching && (s->status == FS_READY || searching)) {
        if (tab_search_pending(t)) { searching_dots(t->content ? "Searching inside files" : "Searching"); return true; }
        state_card(IC_PLAY, "No videos to continue", "Videos you started and haven't finished appear here.",
                   &action, "Show all items", NULL);
        if (action == 1) tab_watch_filter(t, false);
        return true;
    }
    if (tab_count(t) == 0 && t->filter[0] && (s->status == FS_READY || searching)) {
        if (tab_search_pending(t)) { searching_dots(t->content ? "Searching inside files" : "Searching"); return true; }
        int k;
        if (tab_content_shown(t))
            k = snprintf(detail, sizeof detail, "No file in %s or its subfolders contains \"%s\".", t->title, t->filter);
        else
            k = t->kind == LOC_HOME ? snprintf(detail, sizeof detail, "Nothing in your selected folders matches \"%s\".", t->filter)
              : t->kind == LOC_THISPC ? snprintf(detail, sizeof detail, "Nothing on your drives matches \"%s\".", t->filter)
              : snprintf(detail, sizeof detail, searching ? "Nothing in %s or its subfolders matches \"%s\"."
                                                          : "Nothing in %s has \"%s\" in its name.", t->title, t->filter);
        if (tab_content_shown(t) && t->progress.cloud && k > 0 && k < (int)sizeof detail)
            snprintf(detail + k, sizeof detail - (size_t)k,
                     t->progress.cloud == 1 ? " 1 online-only file wasn't searched."
                                            : " %d online-only files weren't searched.", t->progress.cloud);
        k = (int)strlen(detail);
        if (tab_content_shown(t) && t->progress.documents_unread && k < (int)sizeof detail)
            snprintf(detail + k, sizeof detail - (size_t)k,
                     t->progress.documents_unread == 1 ? " 1 document couldn't be fully read."
                                                       : " %d documents couldn't be fully read.", t->progress.documents_unread);
        bool cloud = tab_content_shown(t) && t->progress.cloud;
        bare_stack(.id = PID("nomatch_search"), .width = BARE_GROW, .height = BARE_GROW) {
            folder_menu_click(t);
            state_card(IC_SEARCH, "No matches", detail, &action, "Clear search", cloud ? "Search online-only files" : NULL);
        }
        if (action == 1) t->filter[0] = 0;
        else if (action == 2) ui_ops_search_cloud(t);
        return true;
    }
    if (tab_count(t) == 0 && t->qf_query && s->count > 0 && s->status != FS_LOADING) {   /* the folder filter */
        snprintf(detail, sizeof detail, "Nothing that %s shows matches the filter \"%s\".", t->title, t->qf);
        bare_stack(.id = PID("nomatch_filter"), .width = BARE_GROW, .height = BARE_GROW) {
            folder_menu_click(t);
            state_card(IC_SEARCH, "No matches", detail, &action, "Remove the filter", NULL);
        }
        if (action == 1) ui_cmd(UC_FILTER_CLEAR, t);
        return true;
    }
    /* Views that match the content: no row shows before its view is known, so the list never jumps. */
    if (t->view_fit == VIEW_FIT_WAIT && !searching && (s->count || s->status == FS_LOADING)) {
        if (now_ms() - t->opened_at < 250) { bare_box(.width = BARE_GROW, .height = BARE_GROW); return true; }
        searching_dots("Loading");
        return true;
    }
    if (s->status == FS_LOADING && s->count == 0) {
        /* nothing for a moment (most folders arrive within it), then a quiet pulse */
        double wait = (double)(now_ms() - t->opened_at) / 1000.0;
        if (wait < 0.25) {
            bare_wake_in(0.26f - (float)wait);
            bare_box(.width = BARE_GROW, .height = BARE_GROW);     /* the status bar stays at the bottom */
            return true;
        }
        searching_dots(searching ? "Searching" : "Loading");
        return true;
    }
    if (t->arc && s->status != FS_READY && archive_state(t, s)) return true;
    switch (s->status) {
    case FS_DENIED:
        state_card(IC_LOCK, "You don't have permission to open this folder",
                   W_OS " denied access. Ask the owner, or open it with an account that has access.", &action,
                   "Try again", "Go up");
        break;
    case FS_NOT_READY:
        state_card(IC_DRIVE, "This location isn't available",
                   "The drive has no disc or card, or the network share is disconnected. Reconnect it and try again.",
                   &action, "Try again", W_PC);
        break;
    case FS_NOT_FOUND:
        state_card(IC_WARN, "This folder doesn't exist", "It may have been moved, renamed or deleted.", &action,
                   "Go up", "Home");
        if (action) action += 10;
        break;
    case FS_FAILED:
        snprintf(detail, sizeof detail, W_OS " couldn't read it (" W_ERR_TEXT ").", W_ERR_ARG(s->error));
        state_card(IC_WARN, "This folder couldn't be read", detail, &action, "Try again", "Go up");
        break;
    case FS_READY:
        if (s->count == 0) {
            /* the whole empty view takes drops, as the list does when it has items */
            bare_stack(.id = PID("empty_drop"), .width = BARE_GROW, .height = BARE_GROW) {
                if (t->kind == LOC_DIR && t->path && (!t->arc || ui_arc_can_change(t)) && !tab_searching(t))
                    ui_dnd_zone(tab_list_id(t), bare_this().rect, t->path);
                folder_menu_click(t);
                state_card(IC_FOLDER, "This folder is empty",
                           "New files and folders appear here as soon as they're created.", &action, NULL, NULL);
            }
            break;
        }
        return false;
    default:
        return false;
    }
    if (action == 1) tab_reload(t, false);
    else if (action == 2 && s->status == FS_NOT_READY) tab_go(t, LOC_THISPC, NULL, NULL);
    else if (action == 2 || action == 11) tab_up(t);
    else if (action == 12) tab_go(t, LOC_HOME, NULL, NULL);
    return true;
}

/* ---- details --------------------------------------------------------------------------------------- */

static const char *col_names[COL_COUNT] = { "Name", "Date modified", "Type", "Size", "Length", "Tags", "Git",
                                              "Rating", "Dimensions", "Date taken" };
static const FsSort col_sort[COL_COUNT] = { [COL_NAME] = FS_SORT_NAME, [COL_MODIFIED] = FS_SORT_DATE, [COL_TYPE] = FS_SORT_TYPE,
                                            [COL_SIZE] = FS_SORT_SIZE, [COL_RATING] = FS_SORT_RATING, [COL_DIMS] = FS_SORT_DIMS,
                                            [COL_TAKEN] = FS_SORT_TAKEN };
/* search results show where each one is in place of its type */
static const char *col_name(const Tab *t, int c) { return c == 2 && tab_searching(t) ? "Folder" : col_names[c]; }
static FsSort col_order(const Tab *t, int c) { return c == 2 && tab_searching(t) ? FS_SORT_FOLDER : col_sort[c]; }

/* Length and Tags show when they are on (and Tags when one or more items have a tag or a label). Git shows when the
 * folder is in a repository (ui_git.c). */
/* The name as the list shows it: without the extension when "File name extensions" is off (folders and names
 * such as ".gitignore" keep theirs). */
static const char *shown_name(const FsEntry *e, char *buf, size_t cap) {
    if (app.show_ext || fs_is_dir(e) || e->ext <= 1 || e->ext >= e->name_len || (size_t)e->ext > cap) return name_for_view(e->name, buf, cap);
    char part[NAME_MAX_U8];
    if ((size_t)e->ext > sizeof part) return name_for_view(e->name, buf, cap);
    memcpy(part, e->name, (size_t)e->ext - 1);
    part[e->ext - 1] = 0;
    if (name_for_view(part, buf, cap) == part) memcpy(buf, part, (size_t)e->ext);
    return buf;
}

static bool col_shown(const Tab *t, int c) {
    if (c != COL_NAME && c < 32 && (app.col_hidden & (1u << c))) return false;   /* hidden from the header's menu */
    return c == COL_LENGTH ? app.show_length : c == COL_TAGS ? ui_tags_column_shown() : c == COL_GIT ? ui_git_column_shown(t) : true;
}
static bool col_right(int c) { return c == COL_SIZE || c == COL_LENGTH; }

/* The order of the columns: Name, then the columns that the user can drag in the order of app.col_seq, then Tags and
 * Git. Saved as the digits of one number ("columns.order", cols.h). */
void ui_files_load_columns(void) {
    cols_order_read(db_get_int("columns.order", 0), app.col_seq);
}

static int col_list(int out[COL_COUNT]) {
    int n = 0;
    out[n++] = COL_NAME;
    for (int k = 0; k < COLS_MOVABLE; k++) out[n++] = app.col_seq[k];
    out[n++] = COL_TAGS;
    out[n++] = COL_GIT;
    return n;
}

/* Moves column c to place k of app.col_seq, and saves the order. */
static void col_move(int c, int k) {
    if (cols_order_move(app.col_seq, c, k)) db_set_int("columns.order", cols_order_write(app.col_seq));
}

/* Shows or hides a column, in all folders. */
void ui_files_column_toggle(int c) {
    app.col_hidden ^= 1u << c;
    db_set_int("columns.hidden", cols_hidden_write(app.col_hidden));   /* the columns of older versions */
    db_set_int("columns.extra", cols_extra_write(app.col_hidden));
}

/* ---- photo columns (photo.h) ---- */

/* The stars of a rating, from the icon font. all: also the empty ones, so that the ratings of a column are easy to compare. */
static void stars(int n, float size, float gap, BareColor on, BareColor off, bool all) {
    char label[24];
    photo_stars_text(n, label, sizeof label);
    bare_row(.gap = gap, .align = BARE_CENTER, .passthrough = true, .a11y = { .role = BARE_ROLE_TEXT, .label = label })
        for (int i = 0; i < (all ? 5 : n); i++) ui_icon(i < n ? IC_STAR_FULL : IC_STAR, size, i < n ? on : off);
}

/* The text of Dimensions or Date taken: "" when it is not known. */
static const char *photo_text(const PhotoInfo *p, int c, char *buf, int cap) {
    buf[0] = 0;
    if (c == COL_DIMS) photo_dims_text(p, buf, cap);
    else if (c == COL_TAKEN && p->taken) fmt_time(buf, cap, p->taken);
    return buf;
}

/* ---- item check boxes ---- */

/* View > Item check boxes: a box on each item. A click on it selects or clears that item and keeps the others, as
 * Ctrl+click does. box_press: the item whose box the mouse pressed, so that its row does not take the click too. */
static uint64_t box_press;

static void item_box(Tab *t, const FsEntry *e, bool sel, bool show, float x, float y, bool absolute) {
    bare_stack(.id = PIDI("ibox", (uint32_t)(e->id ^ (e->id >> 32))), .position = absolute ? BARE_ABSOLUTE : BARE_POSITION_FLOW,
               .x = x, .y = y, .width = 16, .height = 16, .radius = 3, .align = BARE_CENTER, .justify = BARE_CENTER,
               .border = 1.5f, .border_color = sel ? L.accent : show ? L.muted : BARE_CLEAR,
               .color = sel ? L.accent : show && absolute ? L.field : BARE_CLEAR,
               .a11y = { .role = BARE_ROLE_CHECKBOX, .label = e->name, .checked = sel }) {
        BareState b = bare_this();
        if (b.pressed) box_press = e->id;
        if (b.clicked) {
            tab_select(t, e->id, !sel);
            t->focus = e->id;
            kb_focus = false;
            int p = tab_find(t, e->id);
            if (p >= 0) t->anchor = p;
        }
        if (sel) ui_icon(IC_CHECK, 10, L.on_accent);
    }
}

/* The quick filter button of a column (ui_tags.c): shows on a hovered header, or while the column filters. Its
 * press is noted, so the click that it gets does not also sort. */
static int qf_press[2] = { -1, -1 };   /* one for each pane */
static void column_filter(Tab *t, int c, bool hovered) {
    if (!ui_tags_column_filters(c)) return;
    bool active = ui_tags_column_active(t, c);
    if (!active && !hovered) return;
    if (!col_right(c)) bare_box(.width = BARE_GROW);
    char label[64];
    snprintf(label, sizeof label, "Filter by %s", col_name(t, c));
    bare_stack(.id = PIDI("col_qf", c), .width = 20, .height = 20, .radius = 10, .align = BARE_CENTER,
               .color = active ? L.accent_soft : BARE_CLEAR, .hover = { .color = L.hover }, .animate = L.fast,
               .a11y = { .role = BARE_ROLE_BUTTON, .label = label, .checked = active }) {
        BareState f = bare_this();
        if (f.pressed || f.clicked) qf_press[ui_pane & 1] = c;
        if (f.clicked) {
            ui_ctx_place(f.rect.x, f.rect.y + f.rect.h + 2);
            ui_ctx_column(c);
        }
        ui_icon(IC_FILTER, 10, active ? L.accent : L.muted);
    }
}

/* A double-click on a column's edge: the column gets the width of its widest text in this folder (up to 4000 items). */
static void fit_column(Tab *t, int c) {
    BareTextStyle st = { .font = app.font, .size = L.font };
    float w = bare_text_width(col_name(t, c), &(BareTextStyle){ .font = app.font, .size = L.liquid ? 10.5f : 12.0f }) + 40;
    int n = tab_count(t);
    if (n > 4000) n = 4000;
    for (int i = 0; i < n; i++) {
        const FsEntry *e = tab_at(t, i);
        if (!e) continue;
        char buf[NAME_MAX_U8 + 32];
        const char *s = buf;
        buf[0] = 0;
        float more = 0;
        if (c == COL_NAME) {
            s = shown_name(e, buf, sizeof buf);
            if (app.check_boxes) more = 26;
        }
        else if (c == COL_MODIFIED) fmt_time(buf, sizeof buf, e->mtime);
        else if (c == COL_TYPE) s = e->dir ? result_folder(t, e) : shell_type_name(e);
        else if (c == COL_SIZE && !fs_is_dir(e)) fmt_size(buf, sizeof buf, e->size);
        else if (c == COL_SIZE) ui_sizes_cell(t, e, buf, sizeof buf);
        else if (c == COL_RATING) more = 5 * 12 + 4 * 3;
        else if (c == COL_TAGS) {   /* each tag is a chip of its own (ui_tags_cell) */
            TagInfo tag;
            if (!ui_tags_of(t, e, &tag) || !tag.tags[0]) continue;
            snprintf(buf, sizeof buf, "%s", tag.tags);
            more = 14;
            for (char *p = buf; *p; p++) if (*p == ';') { *p = ' '; more += 14 + 4; }
        }
        else if (c == COL_DIMS || c == COL_TAKEN) {   /* what is read already */
            PhotoInfo p;
            tab_photo(t, e, false, &p);
            photo_text(&p, c, buf, sizeof buf);
        } else continue;
        float x = bare_text_width(s, &st) + (c == COL_NAME ? 38.0f + 24.0f : c == COL_SIZE ? 30.0f : 20.0f) + more;
        if (x > w) w = x;
    }
    t->col_w[c] = w < 60 ? 60 : w > 1200 ? 1200 : w;
    app.col_w[c] = t->col_w[c];
    views_changed(t);
}

/* The name column gives up space when the pane is too narrow for all columns: Size does not go out of sight. */
static float name_w(const Tab *t) {
    float w = t->col_w[COL_NAME], room = t->view_w;
    if (!L.glassy || room <= 0 || w != 320) return w;   /* 320: the user did not drag it (main.c) */
    room -= 16;
    for (int c = 0; c < COL_COUNT; c++)
        if (c != COL_NAME && col_shown(t, c)) room -= t->col_w[c];
    if (w > room) w = room > 180 ? room : w > 180 ? 180 : w;
    return w;
}

static void header(Tab *t) {
    static int drag_col = -1;
    static float drag_x, drag_w;
    static uint32_t drag_pane, move_pane;   /* the pane of the drag: the header of the other pane does not end it */
    if (!app.split && drag_pane != ui_pane) { drag_col = -1; drag_pane = ui_pane; }   /* the second pane closed during its drag */
    int qf_before = qf_press[ui_pane & 1];
    qf_press[ui_pane & 1] = -1;
    bare_row(.id = PID("header"), .width = BARE_GROW, .height = L.compact ? 22.0f : 30.0f, .pad = { 0, 8, 0, 8 }, .align = BARE_CENTER,
             .clip = true, .a11y = { .role = BARE_ROLE_HEADER, .label = "Columns" }) {
        int order[COL_COUNT], nc = col_list(order);
        static int move_col = -1;            /* the header that the user drags to a new place */
        static float move_x;                 /* where the press began */
        static bool moved;                   /* the drag went far enough: the release is no click */
        float edge_x[COL_COUNT + 1];         /* the left edge of each column that can move, and the end */
        int edge_k[COL_COUNT + 1], edges = 0;
        float right_edge = 0;
        bool any_pressed = false;
        for (int o = 0; o < nc; o++) {
            int c = order[o];
            if (!col_shown(t, c)) continue;
            bool sortable = c == COL_NAME || col_sort[c] != FS_SORT_NAME;
            bool on = sortable && !t->last_watched && tab_sort(t) == col_order(t, c);
            bare_row(.id = PIDI("col", c), .width = c == COL_NAME ? name_w(t) : t->col_w[c], .height = L.compact ? 20.0f : 28.0f, .align = BARE_CENTER,
                     .a11y = { .role = BARE_ROLE_HEADER_ITEM, .label = col_name(t, c), .disabled = !sortable,
                               .status = on ? (tab_desc(t) ? "Sorted descending" : "Sorted ascending") : NULL },
                     .pad = { 0, 0, 0, c == 0 ? (app.check_boxes ? 64.0f : 38.0f) : 8.0f }, .radius = L.liquid ? 8.0f : 0.0f,
                     .opacity = moved && move_col == c && move_pane == ui_pane ? 0.5f : 1.0f,
                     .justify = col_right(c) ? BARE_END : BARE_START,
                     .hover = { .color = sortable ? L.hover : BARE_CLEAR }, .animate = L.fast) {
                BareState cell = bare_this();
                bool cell_hovered = cell.hovered;
                bool movable = cols_movable(c);
                if (movable) {
                    edge_x[edges] = cell.rect.x;
                    edge_k[edges++] = o - 1;
                    right_edge = cell.rect.x + cell.rect.w;
                }
                if (movable && cell.pressed && drag_col < 0 && qf_before != c) {
                    any_pressed = true;
                    if (move_col != c || move_pane != ui_pane) { move_col = c; move_pane = ui_pane; move_x = bare_mouse().x; moved = false; }
                    if (fabsf(bare_mouse().x - move_x) > 8) moved = true;
                }
                if (sortable && cell.clicked && drag_col < 0 && qf_before != c && !(moved && move_col == c && move_pane == ui_pane))
                    tab_set_sort(t, col_order(t, c), on ? !tab_desc(t) : c == COL_RATING);   /* the best first */
                if (c == COL_NAME && app.check_boxes) {   /* select all, or none */
                    int n = tab_count(t);
                    bool all = n > 0 && t->sel.count >= n;
                    bare_stack(.id = PID("ibox_all"), .position = BARE_ABSOLUTE, .x = 10, .y = 6, .width = 16, .height = 16,
                               .radius = 3, .align = BARE_CENTER, .justify = BARE_CENTER, .border = 1.5f,
                               .border_color = all ? L.accent : L.muted, .color = all ? L.accent : BARE_CLEAR,
                               .a11y = { .role = BARE_ROLE_CHECKBOX, .label = "Select all", .checked = all }) {
                        if (bare_this().clicked) {
                            qf_press[ui_pane & 1] = COL_NAME;   /* the header cell gets this click too: no sort */
                            if (all) tab_select_none(t);
                            else ui_cmd(UC_SELECT_ALL, t);
                        }
                        if (all) ui_icon(IC_CHECK, 10, L.on_accent);
                    }
                }
                /* Liquid: quiet small capitals, so the names below carry the page */
                bare_text(col_name(t, c), .font = app.font, .size = L.compact ? 10.5f : L.glassy ? 11.5f : L.liquid ? 10.5f : 12.0f,
                          .color = on ? L.text : L.liquid ? L.faint : L.muted, .nowrap = true, .ellipsis = true,
                          .weight = L.liquid ? BARE_SEMIBOLD : BARE_REGULAR,
                          .transform = L.liquid && !L.glassy ? BARE_UPPERCASE : BARE_TRANSFORM_NONE,
                          .letter_spacing = L.liquid && !L.glassy ? 0.7f : 0, .shadow = L.text_shadow);
                if (on) { bare_box(.width = 6); ui_icon(tab_desc(t) ? IC_CHEVRON_D : IC_CHEVRON_U, 8, L.muted); }
                if (col_right(c) && ui_tags_column_filters(c)) bare_box(.width = 4);
                column_filter(t, c, cell_hovered);
                if (col_right(c)) bare_box(.width = 10);
                /* the resize grip on the column's right edge */
                BareState g = bare_box(.id = PIDI("grip", c), .position = BARE_ABSOLUTE, .anchor = BARE_RIGHT,
                                       .width = 8, .height = 28, .cursor = BARE_CURSOR_RESIZE_EW);
                if (g.double_clicked) fit_column(t, c);
                if (g.pressed) {
                    if (drag_col != c || drag_pane != ui_pane) { drag_col = c; drag_pane = ui_pane; drag_x = bare_mouse().x; drag_w = c == COL_NAME ? name_w(t) : t->col_w[c]; }
                    float w = drag_w + bare_mouse().x - drag_x;
                    t->col_w[c] = w < 60 ? 60 : w > 1200 ? 1200 : w;
                    app.col_w[c] = t->col_w[c];   /* what new tabs start with */

                } else if (drag_col == c && drag_pane == ui_pane) {
                    drag_col = -1;
                    views_changed(t);   /* on release: a folder with its own view keeps the width */
                }
            }
        }
        /* a header that the user drags: an accent line shows its new place; the release moves it */
        if (move_col >= 0 && move_pane == ui_pane && moved && edges) {
            float mx = bare_mouse().x, line = right_edge;
            int place = COLS_MOVABLE;
            for (int i = 0; i < edges; i++)
                if (mx < edge_x[i] + (i + 1 < edges ? edge_x[i + 1] - edge_x[i] : right_edge - edge_x[i]) / 2) {
                    line = edge_x[i];
                    place = edge_k[i];
                    break;
                }
            BareRect hr = bare_this().rect;
            if (any_pressed) {
                bare_box(.position = BARE_ABSOLUTE, .x = line - hr.x - 1, .y = 4, .width = 2, .height = 22, .color = L.accent,
                         .passthrough = true);
            } else {
                col_move(move_col, place);
                move_col = -1;
                moved = false;
            }
        } else if (!any_pressed && move_col >= 0 && move_pane == ui_pane && !moved) {
            move_col = -1;
        }
        ui_plugins_header(t);   /* the columns of plugins, after Git (ui_plugins.c) */
        if (bare_this().right_clicked) {   /* which columns show, as in Explorer */
            BareVec2 m = bare_mouse();
            ui_ctx_place(m.x, m.y);
            ui_ctx_columns();
        }
    }
    if (!L.liquid) bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
}

#define SNIPPET_H 18.0f
/* Matches inside files take a second line for the text they matched. */
#define CONTENT_H 58.0f   /* a row of the Content view: the name and the type, with the date and size at the right */
static float row_height(const Tab *t) {
    return t->mode == VIEW_CONTENT ? CONTENT_H : tab_content_shown(t) ? L.row_h + SNIPPET_H : L.row_h;
}

float ui_files_row_step(const Tab *t) { return t->mode == VIEW_TILES ? 0 : row_height(t); }

/* "12  â€¦the budget for 2027", under the name: the line number, then the line with the match marked. */
/* A piece of the line, with spaces at its ends made no-break so they survive between the pieces. */
static void snippet_piece(char *out, int cap, const char *s, int n) {
    int k = 0;
    for (int i = 0; i < n && k < cap - 3; i++) {
        bool edge = s[i] == ' ' && (i == 0 || i == n - 1);
        if (edge) { out[k++] = '\xC2'; out[k++] = '\xA0'; }
        else out[k++] = s[i];
    }
    out[k] = 0;
}

static void snippet_line(const FsEntry *e) {
    char ln[300], pre[512], hit[512], post[1024], more[40] = "";
    const char *s = e->snippet;
    int n = (int)strlen(s), a = e->hit < n ? e->hit : n, b = a + e->hit_len < n ? a + e->hit_len : n;
    if (e->place) snprintf(ln, sizeof ln, "%s", e->place);   /* a document: "Page 3" */
    else snprintf(ln, sizeof ln, "%u", e->line);
    snippet_piece(pre, sizeof pre, s, a);
    snippet_piece(hit, sizeof hit, s + a, b - a);
    snippet_piece(post, sizeof post, s + b, n - b);
    if (e->hits > 1 && e->place)
        snprintf(more, sizeof more, e->hits >= FS_CONTENT_HITS ? "+%d or more matches" : e->hits == 2 ? "+1 more match"
                                                                                            : "+%d more matches", e->hits - 1);
    else if (e->hits > 1)
        snprintf(more, sizeof more, e->hits >= FS_CONTENT_HITS ? "+%d or more lines" : e->hits == 2 ? "+1 more line"
                                                                                         : "+%d more lines",
                 e->hits - 1);
    float indent = 10 + (L.liquid ? 24.0f : 20.0f) + 10;   /* under the name, past the icon */
    bare_row(.width = BARE_GROW, .height = SNIPPET_H, .pad = { 0, 18, 4, indent }, .align = BARE_CENTER, .clip = true) {
        BareTextStyle st = { .font = app.font, .size = L.font - 1.5f, .color = L.muted, .nowrap = true,
                             .shadow = L.text_shadow };
        if (ln[0]) {
            bare_text(ln, .style = &st, .color = L.faint);
            bare_box(.width = 10);
        }
        if (pre[0]) bare_text(pre, .style = &st);
        if (hit[0]) bare_text(hit, .style = &st, .color = L.text, .weight = BARE_SEMIBOLD, .background = L.sel);
        if (post[0]) bare_text(post, .style = &st, .ellipsis = true);
        if (more[0]) {
            bare_box(.width = 12);
            bare_text(more, .style = &st, .color = L.faint);
        }
    }
}

#define SPRING_SECS 1.0   /* a drag rests this long on a folder: the folder opens */
static BareId spring_id;          /* the folder zone that the drag rests on */
static double spring_since;       /* when the rest began */
static Tab *spring_tab;           /* set when the time is over: the tab to open spring_path in */
static wchar_t spring_path[ADDR_MAX];

/* A row or tile: a drag starts once the pointer moves a little with the button down on it (selecting it first
 * when it isn't), and a folder is somewhere to drop. */
static void drag_source(Tab *t, const FsEntry *e, int pos, BareState s, BareId id) {
    if ((s.pressed || s.clicked || s.right_clicked) && app.split && app.pane != (int)ui_pane) ui_focus_pane((int)ui_pane);
    if (ui_dnd_press(id, (s.pressed || s.right_pressed) && !(band_mine(t) && band.armed), s.rect)) {
        if (!tab_selected(t, e->id)) click_select(t, e, pos);
        if (s.right_pressed) ui_dnd_start_right(t);   /* the drop asks: Move here, Copy here, ... */
        else ui_dnd_start(t);   /* archive entries: copied out, extracted when they are dropped */
    }
    if (t->arc) return;   /* a folder in an archive isn't a drop target on its own */
    if (fs_is_dir(e)) {
        wchar_t p[ADDR_MAX];
        tab_entry_path(t, e, p, ADDR_MAX);
        ui_dnd_zone(id, s.rect, p);
        if (s.middle_clicked) app_new_tab(LOC_DIR, p, false);   /* a middle click opens the folder in a new tab */
        /* Spring-loaded folder: a drag that rests 1 s on a folder opens it. The open waits until the list is drawn. */
        if (ui_dnd_hot(id)) {
            double now = bare_time();
            if (spring_id != id) { spring_id = id; spring_since = now; }
            if (now - spring_since >= SPRING_SECS) {
                spring_id = 0;
                spring_tab = t;
                wcsncpy(spring_path, p, ADDR_MAX - 1);
                spring_path[ADDR_MAX - 1] = 0;
            } else bare_wake_in((float)(SPRING_SECS - (now - spring_since)) + 0.02f);
        } else if (spring_id == id) spring_id = 0;
    } else {
        const char *ext = e->name + e->ext;
        if (s.middle_clicked && !t->remote && !_stricmp(ext, "lnk")) {   /* a shortcut to a folder, as a folder */
            wchar_t p[ADDR_MAX], folder[ADDR_MAX];
            tab_entry_path(t, e, p, ADDR_MAX);
            if (tab_link_folder(p, folder, ADDR_MAX)) app_new_tab(LOC_DIR, folder, false);
        }
        if (!_stricmp(ext, "exe") || !_stricmp(ext, "com") ||
            !_stricmp(ext, "bat") || !_stricmp(ext, "cmd")) {
            wchar_t p[ADDR_MAX];
            tab_entry_path(t, e, p, ADDR_MAX);
            ui_dnd_exec_zone(id, s.rect, p);
        }
    }
}

/* ---- watch progress -------------------------------------------------------------------------------- */

static bool is_video(const FsEntry *e) { return !fs_is_dir(e) && watch_is_video(e->name + e->ext, e->name_len - e->ext); }

/* A video's length from its properties (media.c), read in the background: false while it's read or if it has none. */
static bool video_length(Tab *t, const FsEntry *e, int64_t *ms) {
    if (!is_video(e)) return false;
    wchar_t p[ADDR_MAX];
    tab_entry_path(t, e, p, countof(p));
    return p[0] && media_duration(p, e->size, e->mtime, e->attrs, ms);
}

/* What watch history keeps for a video in the list: false for anything else, or nothing to show. A length the
 * players haven't told comes from the file's properties. */
static bool watch_of(Tab *t, const FsEntry *e, WatchInfo *w, int64_t length_ms) {
    static WatchKey k;   /* big: kept off the stack */
    if (!tab_watch_key(t, e, &k) || !watch_find(&k, w) || !watch_has_progress(w)) return false;
    if (w->duration_ms <= 0 && length_ms > 0) w->duration_ms = length_ms;
    return true;
}

/* "4:05", "1:30:00" */
static void fmt_length(char *out, int cap, int64_t ms) {
    int64_t s = (ms + 500) / 1000;
    if (s >= 3600) snprintf(out, (size_t)cap, "%d:%02d:%02d", (int)(s / 3600), (int)(s / 60 % 60), (int)(s % 60));
    else snprintf(out, (size_t)cap, "%d:%02d", (int)(s / 60), (int)(s % 60));
}

/* The thin bar: watched position over duration (full once watched; NULL or an unknown duration: the empty track). */
static void watch_bar(const WatchInfo *w, float width, float height) {
    float f = w ? watch_fraction(w) : 0;
    bare_stack(.width = width, .height = height, .radius = height / 2, .color = app.dark ? BARE_RGBA(255, 255, 255, 46) : BARE_RGBA(0, 0, 0, 38)) {
        if (f > 0) bare_box(.width = width * f < height ? height : width * f, .height = height, .radius = height / 2, .color = L.accent);
    }
}

/* What a screen reader says after an item's name: its kind, size, date, length and progress. */
static void spoken_details(Tab *t, const FsEntry *e, const WatchInfo *w, bool played, char *out, int cap) {
    char when[64], size[96] = "", watched[64] = "";
    fmt_time(when, sizeof when, e->mtime);
    if (!fs_is_dir(e)) fmt_size(size, sizeof size, e->size);
    else ui_sizes_spoken(t, e, size, sizeof size);   /* ", 12.4 GB" */
    if (played) watch_label(w, watched, sizeof watched);
    snprintf(out, (size_t)cap, "%s%s%s, modified %s%s%s", fs_is_dir(e) ? "Folder" : shell_type_name(e),
             size[0] && !fs_is_dir(e) ? ", " : "", size, when, watched[0] ? ", " : "", watched);
    if (tab_searching(t) && e->dir && e->dir[0]) {
        size_t n = strlen(out);
        snprintf(out + n, (size_t)cap - n, ", in %s", result_folder(t, e));
    }
}

/* The list's own keyboard focus: the current item, when no field or button has Bare's focus. */
static bool item_has_focus(const Tab *t, const FsEntry *e) { return t->focus == e->id && !bare_focused(); }

/* The line icon of an item, by its extension. */
uint32_t ui_line_icon(const FsEntry *e) {
    static const struct { uint32_t icon; const char *ext; } kinds[] = {      /* pictures, songs and videos have lists of their own */
        { IC_ZIP, " zip 7z rar tar gz tgz xz zst bz2 cab iso jar " },
        { 0xE943 /* Code */, " c h cpp hpp cc cs rs go py js ts tsx jsx java kt swift lua rb php html css scss json xml yaml yml toml sql sh bat ps1 cmake " },
        { 0xE74C /* AllApps */, " exe msi appx msix com " }, { IC_LINK, " lnk url " },
    };
    if (fs_is_dir(e)) return IC_FOLDER;
    const char *ext = e->name + e->ext;
    if (is_video(e)) return IC_VIDEO;
    if (is_audio_ext(ext)) return IC_MUSIC;
    if (is_picture_ext(ext)) return IC_PICTURES;
    char word[16];
    int n = 0;
    word[n++] = ' ';
    for (const char *p = ext; *p && n < 14; p++) word[n++] = *p >= 'A' && *p <= 'Z' ? (char)(*p + 32) : *p;
    word[n++] = ' ';
    word[n] = 0;
    for (int i = 0; n > 2 && i < countof(kinds); i++) if (strstr(kinds[i].ext, word)) return kinds[i].icon;
    return IC_DOC;
}

/* The size line: as long as the item is large, next to the largest item of the folder. The Size column has the figures. */
static void size_line(Tab *t, const FsEntry *e, bool sel, float x, float y, float width) {
    float share = ui_sizes_share(t, e);
    if (share <= 0 || width < 8) return;     /* not known, or empty */
    bare_box(.position = BARE_ABSOLUTE, .x = x, .y = y, .width = fmaxf(1, width * share), .height = 1, .color = sel ? L.accent : L.faint,
             .passthrough = true);
}

static void detail_row(Tab *t, int pos, bool *row_clicked) {
    const FsEntry *e = tab_at(t, pos);
    if (!e) return;
    float rh = row_height(t);
    bool details = t->mode == VIEW_DETAILS, content = t->mode == VIEW_CONTENT;
    bool sel = tab_selected(t, e->id), foc = kb_focus && t->focus == e->id;
    ShellType *ty = shell_type(e);
    char when[64], size[96] = "", length[32] = "", size_help[768] = "";
    if (details || content) {
        fmt_time(when, sizeof when, e->mtime);
        if (!fs_is_dir(e)) fmt_size(size, sizeof size, e->size);
    }
    if (fs_is_dir(e)) {   /* folder sizes (ui_sizes.c): the Size cell in Details, beside the name in List */
        ui_sizes_cell(t, e, size, sizeof size);
        ui_sizes_help(t, e, size_help, sizeof size_help);
    }
    int64_t len = -1;
    if (is_video(e)) video_length(t, e, &len);
    WatchInfo w;
    bool played = watch_of(t, e, &w, len);
    TagInfo tag;
    bool tagged = ui_tags_of(t, e, &tag);
    if (details && app.show_length && (len > 0 || (played && w.duration_ms > 0)))
        fmt_length(length, sizeof length, played && w.duration_ms > 0 ? w.duration_ms : len);
    bool hidden = (e->attrs & (FS_ATTR_HIDDEN | FS_ATTR_SYSTEM)) != 0;
    bool open = false;
    BareId rid = row_id("row", e->id);
    bool hot = ui_dnd_hot(rid);
    PhotoInfo photo = { 0 };
    if (details && (col_shown(t, COL_RATING) || col_shown(t, COL_DIMS) || col_shown(t, COL_TAKEN))) tab_photo(t, e, true, &photo);
    char spoken[512];
    spoken_details(t, e, &w, played, spoken, sizeof spoken);
    bare_column(.id = rid, .width = BARE_GROW, .height = rh, .justify = BARE_CENTER,
                .a11y = { .role = details ? BARE_ROLE_ROW : BARE_ROLE_LIST_ITEM, .label = e->name, .value = spoken,
                          .help = size_help[0] ? size_help : NULL,
                          .selected = sel, .focused = item_has_focus(t, e), .index = pos + 1, .count = tab_count(t) },
                .radius = L.liquid ? L.r_control : 4.0f, .color = hot ? L.accent_soft : sel ? L.sel : CARDS && !fs_is_dir(e) ? L.card : BARE_CLEAR, .border = 1,
                .border_color = hot ? L.accent : sel ? L.sel_border : foc ? L.accent : CARDS && !fs_is_dir(e) ? L.hairline : BARE_CLEAR,
                .shadow = CARDS && sel ? (BareShadow){0,0,15,0,L.sel_glow} : (BareShadow){0},
                .hover = { .color = sel ? L.sel_hover : L.hover }, .opacity = ui_xfer_is_cut(t, e) ? 0.45f : hidden ? 0.6f : 1.0f, .animate = L.fast,
                .animate_layout = BARE_INSTANT) {
        BareState s = bare_this();
        if (e->id == t->focus) focus_rect[ui_pane & 1] = s.rect;
        if (size_help[0] && item_has_focus(t, e)) ui_sizes_tip(e->id, s, true, size_help);
        if (s.hovered) { band_under = true; band_under_name = !details || bare_mouse().x < s.rect.x + name_w(t); }
        drag_source(t, e, pos, s, rid);
        if (s.clicked && (band_busy(t) || ui_dnd_swallow() || box_press == e->id)) *row_clicked = true;
        else if (s.clicked) { *row_clicked = true; click_select(t, e, pos); }
        if (s.right_clicked && !ui_dnd_swallow()) {   /* not the end of a right drag */
            *row_clicked = true;
            if (!tab_selected(t, e->id)) click_select(t, e, pos);
            ui_ctx_selection();
        }
        if (s.double_clicked && box_press != e->id) open = true;
        if (box_press == e->id && !s.pressed && !s.clicked) box_press = 0;
        /* Liquid: the accent rail marks a selected row, as it marks the current place in the sidebar */
        if (sel && L.liquid && !L.glassy)
            bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = rh / 2 - 8, .width = 3, .height = 16, .radius = 1.5f,
                     .color = L.rail, .passthrough = true);
        if (L.size_lines) {
            float x = 10 + (content ? 40.0f : L.compact ? 16.0f : L.glassy || !L.liquid ? 20.0f : 24.0f) + 10 + (app.check_boxes ? 26.0f : 0);
            size_line(t, e, sel, x, (rh > L.row_h && !content ? L.row_h - 6 : rh) - 4, (details ? name_w(t) : s.rect.w) - x - 12);
        }
        bare_row(.width = BARE_GROW, .height = content ? rh : rh > L.row_h ? L.row_h - 6 : L.row_h, .align = BARE_CENTER) {
            bare_row(.width = details ? name_w(t) : BARE_GROW, .gap = 10,
                     .pad = { 0, 8, 0, 10 }, .align = BARE_CENTER, .a11y = { .role = details ? BARE_ROLE_CELL : 0 }) {
                if (app.check_boxes) item_box(t, e, sel, sel || s.hovered, 0, 0, false);
                float is = content ? 40.0f : L.compact ? 16.0f : L.liquid && !L.glassy ? 24.0f : 20.0f;
                BareImage folder = icons_for_entry(t, e, is), art = 0;
                if (content && !fs_is_dir(e) && is_audio_ext(e->name + e->ext)) {   /* Content: the cover of a song */
                    wchar_t song[ADDR_MAX];
                    tab_entry_path(t, e, song, countof(song));
                    bool cloud = (e->attrs & (FS_ATTR_OFFLINE | FS_ATTR_RECALL | PLAT_ATTR_RECALL_ON_OPEN)) != 0;
                    int px = (int)(is * bare_pixel_scale());
                    if (!t->arc && !t->remote) art = ui_song_picture(song, e->size, e->mtime, cloud, px, px);
                }
                if (art) bare_box(.width = is, .height = is, .radius = L.r_chip, .image = art, .image_fit = BARE_FIT_COVER);
                else if (folder) bare_box(.width = is, .height = is, .image = folder);
                else if (ty->icon && !L.lines) bare_box(.width = is, .height = is, .image = ty->icon);
                else if (L.lines) bare_stack(.width = is, .height = is, .align = BARE_CENTER)
                    ui_icon(ui_line_icon(e), content ? 24.0f : L.compact ? 13.0f : 15.0f, L.muted);
                else ui_icon(fs_is_dir(e) ? IC_FOLDER : IC_DOC, 16, L.muted);
                char nbuf[NAME_MAX_U8];
                if (content)   /* Content: the type under the name */
                    bare_column(.width = BARE_GROW, .gap = 3) {
                        bare_text(shown_name(e, nbuf, sizeof nbuf), .font = app.font, .size = L.font, .color = L.text,
                                  .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
                        bare_text(e->dir ? result_folder(t, e) : shell_type_name(e), .font = app.font, .size = L.font - 1, .color = L.muted,
                                  .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
                    }
                else
                bare_text(shown_name(e, nbuf, sizeof nbuf), .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .ellipsis = true,
                          .shadow = L.text_shadow);
                if (tagged) ui_tags_dot(tag.label, 8);
                ui_safety_cloud_mark(t, e);   /* cloud files: online only, on this PC, always keep, waiting to sync */
                if (!details && !content && size[0])
                    bare_row() {
                        bare_text(size, .font = app.font, .size = 11.5f, .color = L.muted, .nowrap = true,
                                  .ellipsis = true, .shadow = L.text_shadow);
                        ui_sizes_tip(e->id, bare_this(), false, size_help);
                    }
                if (played) {
                    if (watch_fraction(&w) >= 0) watch_bar(&w, 40, 4);
                    else {
                        char label[48];
                        watch_label(&w, label, sizeof label);
                        bare_text(label, .font = app.font, .size = 11.5f, .color = L.muted, .nowrap = true);
                    }
                }
            }
            if (content)   /* Content: the date and the size at the right */
                bare_column(.width = 230, .pad = { 0, 14, 0, 8 }, .gap = 3) {
                    char line[128];
                    snprintf(line, sizeof line, "Date modified: %s", when);
                    bare_text(line, .font = app.font, .size = L.font - 1, .color = L.muted, .nowrap = true, .ellipsis = true,
                              .shadow = L.text_shadow);
                    if (size[0]) {
                        snprintf(line, sizeof line, "Size: %s", size);
                        bare_text(line, .font = app.font, .size = L.font - 1, .color = L.muted, .nowrap = true, .ellipsis = true,
                                  .shadow = L.text_shadow);
                        if (size_help[0]) ui_sizes_tip(e->id, bare_this(), false, size_help);
                    }
                }
            if (details) {
                for (int k = 0; k < COLS_MOVABLE; k++) {   /* in the order of the header (app.col_seq) */
                    int c = app.col_seq[k];
                    if (!col_shown(t, c)) continue;
                    if (c == COL_MODIFIED)
                    bare_row(.width = t->col_w[COL_MODIFIED], .pad = { 0, 8, 0, 8 }, .a11y = { BARE_ROLE_CELL }) {
                        bare_text(when, .font = app.font, .size = L.font, .color = L.muted, .nowrap = true, .ellipsis = true,
                                  .shadow = L.text_shadow);
                    }
                    if (c == COL_TYPE)
                    bare_row(.width = t->col_w[COL_TYPE], .pad = { 0, 8, 0, 8 }, .a11y = { BARE_ROLE_CELL }) {
                        bare_text(e->dir ? result_folder(t, e) : shell_type_name(e), .font = app.font, .size = L.font, .color = L.muted,
                                  .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
                    }
                    if (c == COL_SIZE)
                    bare_row(.width = t->col_w[COL_SIZE], .pad = { 0, 18, 0, 8 }, .justify = BARE_END,
                             .a11y = { BARE_ROLE_CELL }) {
                        bare_text(size, .font = app.font, .size = L.font, .color = L.muted, .nowrap = true, .ellipsis = true,
                                  .shadow = L.text_shadow);
                        if (size_help[0]) ui_sizes_tip(e->id, bare_this(), false, size_help);
                    }
                    if (c == COL_LENGTH)
                    bare_row(.width = t->col_w[COL_LENGTH], .pad = { 0, 18, 0, 8 }, .justify = BARE_END,
                             .a11y = { BARE_ROLE_CELL }) {
                        bare_text(length, .font = app.font, .size = L.font, .color = L.muted, .nowrap = true,
                                  .shadow = L.text_shadow);
                    }
                    if (c == COL_RATING)
                    bare_row(.width = t->col_w[c], .pad = { 0, 8, 0, 8 }, .clip = true, .align = BARE_CENTER, .a11y = { BARE_ROLE_CELL })
                        if (photo.stars) stars(photo.stars, 12, 3, L.warn, L.faint, true);
                    if (c == COL_DIMS || c == COL_TAKEN)
                    bare_row(.width = t->col_w[c], .pad = { 0, 8, 0, 8 }, .a11y = { BARE_ROLE_CELL }) {
                        char fact[64];
                        bare_text(photo_text(&photo, c, fact, sizeof fact), .font = app.font, .size = L.font, .color = L.muted,
                                  .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
                    }
                }
                if (ui_tags_column_shown()) ui_tags_cell(tagged ? tag.tags : "", t->col_w[COL_TAGS]);
                if (ui_git_column_shown(t)) ui_git_cell(ui_git_of(t, e), t->col_w[COL_GIT]);
                ui_plugins_cells(t, e);
            }
        }
        if (rh > L.row_h && !content) {
            if (e->snippet) snippet_line(e);
            else bare_box(.height = SNIPPET_H);
        }
    }
    if (open) tab_open(t, e);
}

static const float list_pad = 4;

/* ---- Group by: a heading row over each group (Details and List) ---- */

static int groups_shown(const Tab *t) { return t->mode != VIEW_TILES && t->group != GROUP_NONE ? t->group_count : 0; }

/* The list row r: an item position, or -1 for the heading of group *g. */
static int row_item(const Tab *t, int r, int *g) {
    int lo = 0, hi = groups_shown(t) - 1, k = -1;
    while (lo <= hi) {   /* the last group whose heading row is at r or above */
        int mid = (lo + hi) / 2;
        if (t->group_start[mid] + mid <= r) { k = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    *g = k;
    if (k < 0) return r;
    return t->group_start[k] + k == r ? -1 : r - (k + 1);
}

/* The list row of item position p. */
static int item_row(const Tab *t, int p) {
    int k = 0, n = groups_shown(t);
    while (k < n && t->group_start[k] <= p) k++;
    return p + k;
}

static void group_heading(Tab *t, int g, float h, bool *row_clicked) {
    char label[160];
    int first = tab_group_label(t, g, label, sizeof label);
    int end = g + 1 < t->group_count ? t->group_start[g + 1] : tab_count(t);
    if (!label[0]) {   /* Group by type: the type name of the group's first file */
        const FsEntry *e = tab_at(t, first);
        snprintf(label, sizeof label, "%s", e && e->ext > 1 ? shell_type_name(e) : "File");
    }
    char text[200];
    snprintf(text, sizeof text, "%s (%d)", label, end - first);
    bare_row(.id = PIDI("ghead", (uint32_t)g), .width = BARE_GROW, .height = h, .pad = { 6, 8, 0, 10 }, .gap = 10,
             .align = BARE_CENTER, .radius = 4, .hover = { .color = L.hover }, .animate = L.fast, .animate_layout = BARE_INSTANT,
             .a11y = { .role = BARE_ROLE_BUTTON, .label = text, .help = "Selects the items of this group." }) {
        if (bare_this().clicked && !band_busy(t) && !ui_dnd_swallow()) {   /* as in Explorer: the group's items */
            *row_clicked = true;   /* the list gets this click too, and would clear the selection */
            if (!bare_key_down(BARE_KEY_CTRL)) tab_select_none(t);
            for (int i = first; i < end; i++) {
                const FsEntry *e = tab_at(t, i);
                if (e) tab_select(t, e->id, true);
            }
            const FsEntry *f = tab_at(t, first);
            if (f) t->focus = f->id;
            t->anchor = first;
        }
        bare_text(text, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.accent, .nowrap = true,
                  .shadow = L.text_shadow);
        bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    }
}
#define DOCK_CLEAR (L.liquid && L.part[TP_DOCK] != 2 ? 76.0f : 0.0f)   /* Liquid: the last rows scroll up clear of the dock */

static void reveal(Tab *t, float item_y, float item_h) {
    if (!t->reveal) return;
    if (t->view_h <= 0) return;   /* not laid out yet (the first frame of a new window): the next frame reveals */
    t->reveal = false;
    float top = t->scroll_y + ui_list_top, bottom = t->scroll_y + t->view_h - DOCK_CLEAR;   /* Liquid: not under the dock */
    if (item_y < top) bare_scroll_to(tab_list_id(t), -1, item_y - list_pad - ui_list_top, false);
    else if (item_y + item_h > bottom)
        bare_scroll_to(tab_list_id(t), -1, item_y + item_h - t->view_h + DOCK_CLEAR + list_pad, false);
}


/* ---- drag to select ------------------------------------------------------------------------------- */

/* A press on the list's empty space (in Details, also on a row outside its name, as in Explorer) and a drag draws
 * a band; whatever it touches is selected. Ctrl toggles against what was selected, Shift adds to it. Near the
 * list's top or bottom edge it scrolls. The band is kept in content coordinates, so scrolling keeps its start. */

/* Each item touched by the content rectangle r: first..last item positions (Details and List), or a grid (tiles). */
static void band_hits(Tab *t, BareRect r, int n, int cols, int *first, int *last) {
    *first = n, *last = -1;
    {
        if (t->mode == VIEW_TILES) {
            int split = tile_break(t, n), gap = tile_gap(split, n, cols);
            int r0 = (int)floorf((r.y - ui_list_top - 10 - 2 * TILE_HEAD) / (TILE_H + TILE_GAP_Y)), r1 = (int)floorf((r.y + r.h - ui_list_top - 10) / (TILE_H + TILE_GAP_Y));
            if (r0 < 0) r0 = 0;
            for (int row = r0; row <= r1; row++) {
                float ty = tile_top(row, split, n, cols) + (tile_headed(row, split, n, cols) ? TILE_HEAD : 0);
                if (ty >= r.y + r.h || ty + TILE_H <= r.y) continue;
                for (int c = 0; c < cols; c++) {
                    int i = row * cols + c;
                    if (i >= split && i < split + gap) continue;
                    if (i >= split) i -= gap;
                    if (i >= n) break;
                    float tx = 12 + c * (TILE_W + TILE_GAP_X);
                    if (tx >= r.x + r.w || tx + TILE_W <= r.x) continue;
                    const FsEntry *e = tab_at(t, i);
                    if (!e) continue;
                    tab_select(t, e->id, band.ctrl ? !tab_selected(t, e->id) : true);
                    if (i < *first) *first = i;
                    if (i > *last) *last = i;
                }
            }
        } else {
            float rh = row_height(t);
            int a = (int)floorf((r.y - list_pad - ui_list_top) / rh), b = (int)floorf((r.y + r.h - list_pad - ui_list_top) / rh);
            if (a < 0) a = 0;
            if (b > n + groups_shown(t) - 1) b = n + groups_shown(t) - 1;
            for (int row = a; row <= b; row++) {
                int g, i = row_item(t, row, &g);
                if (i < 0 || i >= n) continue;   /* a group heading */
                const FsEntry *e = tab_at(t, i);
                if (!e) continue;
                tab_select(t, e->id, band.ctrl ? !tab_selected(t, e->id) : true);
                if (i < *first) *first = i;
                if (i > *last) *last = i;
            }
        }
    }
}

/* Once a frame at the end of the list's block, with the list's state: starts, follows and ends the band.
 * content_h: the height of what the list holds. The band never reaches past it (it's drawn inside the scroll box,
 * so a band past the end would make the content taller, scroll further and grow again), nor past the visible
 * width, and the edge scrolling stops at the end. */
static void band_update(Tab *t, BareState s, int n, int cols, float content_h) {
    BareVec2 m = bare_mouse();
    if (band_mine(t)) band.seen = bare_time();
    if (!s.pressed) {
        if (band_mine(t) && band.down) band.down = band.armed = band.active = false;
        return;
    }
    if (band.down && !band_mine(t)) {
        if (band.seen + bare_dt() + 0.001 >= bare_time()) return;   /* the other pane's press */
        band.down = false;   /* its list went away with the button down: a file drag opened a different tab */
    }
    float right = s.scroll.x + s.rect.w - 1, bottom_c = content_h > s.rect.h ? content_h : s.rect.h;
    BareVec2 at = { m.x - s.rect.x + s.scroll.x, m.y - s.rect.y + s.scroll.y };
    at.x = at.x < 0 ? 0 : at.x > right ? right : at.x;
    at.y = at.y < 0 ? 0 : at.y > bottom_c - 1 ? bottom_c - 1 : at.y;
    if (!band.down) {   /* the press begins */
        band.down = true;
        band.tab = t;
        band.pane = ui_pane;
        band.seen = bare_time();
        bool inside = m.x >= s.rect.x && m.y >= s.rect.y && m.x < s.rect.x + s.rect.w - 14 &&
                      m.y < s.rect.y + s.rect.h - (t->mode == VIEW_DETAILS ? 14.0f : 0.0f);   /* not on a scroll bar */
        band.armed = inside && !ui_dnd_active() && (!band_under || (t->mode == VIEW_DETAILS && !band_under_name));
        band.active = false;
        band.from = at;
        band.ctrl = bare_key_down(BARE_KEY_CTRL);
        band.shift = bare_key_down(BARE_KEY_SHIFT);
        band.base_n = 0;
        if (band.armed && (band.ctrl || band.shift)) {
            for (int i = 0; i < tab_count(t); i++) {
                const FsEntry *e = tab_at(t, i);
                if (!e || !tab_selected(t, e->id)) continue;
                if (band.base_n == band.base_cap) {
                    int cap = band.base_cap ? band.base_cap * 2 : 256;
                    uint64_t *grown = realloc(band.base, sizeof *grown * (size_t)cap);
                    if (!grown) break;
                    band.base = grown, band.base_cap = cap;
                }
                band.base[band.base_n++] = e->id;
            }
        }
        return;
    }
    if (!band.armed) return;
    float dx = at.x - band.from.x, dy = at.y - band.from.y;
    if (!band.active) {
        if (dx * dx + dy * dy < 25.0f) return;
        band.active = true;
        kb_focus = false;
        app_end_edit();
        if (app.split && app.pane != (int)ui_pane) ui_focus_pane((int)ui_pane);
    }
    /* near an edge: scroll that way, faster the further out */
    float top = s.rect.y + ui_list_top + 28, bottom = s.rect.y + s.rect.h - 28 - DOCK_CLEAR * 0.5f, step = 0;
    if (m.y < top) step = -(top - m.y) * 0.4f - 4;
    else if (m.y > bottom) step = (m.y - bottom) * 0.4f + 4;
    if (step != 0) {
        float most = content_h - s.rect.h > 0 ? content_h - s.rect.h : 0, to = s.scroll.y + step;
        to = to < 0 ? 0 : to > most ? most : to;
        if (to != s.scroll.y) {
            bare_scroll_to(tab_list_id(t), -1, to, true);
            bare_wake_in(1.0f / 60.0f);
        }
    }
    BareRect r = { band.from.x < at.x ? band.from.x : at.x, band.from.y < at.y ? band.from.y : at.y,
                   fabsf(dx), fabsf(dy) };
    tab_select_none(t);
    for (int i = 0; i < band.base_n; i++) tab_select(t, band.base[i], true);
    int first, last;
    band_hits(t, r, n, cols, &first, &last);
    if (last >= 0) {
        const FsEntry *e = tab_at(t, at.y < band.from.y ? first : last);
        if (e) t->focus = e->id;
        t->anchor = at.y < band.from.y ? last : first;
    }
    bare_box(.id = PID("band"), .position = BARE_ABSOLUTE, .x = r.x, .y = r.y, .width = r.w, .height = r.h,
             .radius = L.liquid ? 4.0f : 0.0f, .color = BARE_RGBA(L.accent.r, L.accent.g, L.accent.b, 46), .border = 1,
             .border_color = L.accent, .passthrough = true);
}

/* While files are dragged over the list, near its top or bottom edge: scroll that way, faster nearer the edge. */
static void drag_autoscroll(Tab *t, BareState s, float content_h) {
    BareVec2 at;
    if (!ui_dnd_pointer(&at)) return;
    if (at.x < s.rect.x || at.x >= s.rect.x + s.rect.w || at.y < s.rect.y || at.y >= s.rect.y + s.rect.h) return;
    float top = s.rect.y + ui_list_top + 28, bottom = s.rect.y + s.rect.h - 28, step = 0;
    if (at.y < top) step = -(top - at.y) * 0.4f - 3;
    else if (at.y > bottom) step = (at.y - bottom) * 0.4f + 3;
    if (step == 0) return;
    float most = content_h - s.rect.h > 0 ? content_h - s.rect.h : 0, to = s.scroll.y + step;
    to = to < 0 ? 0 : to > most ? most : to;
    if (to != s.scroll.y) {
        bare_scroll_to(tab_list_id(t), -1, to, true);
        bare_wake_in(0.016f);
    }
}

/* Ctrl and the wheel over the list change the view as in Explorer: up is bigger (List, Details, Thumbnails), down
 * is smaller. One step for each turn. Bare does not scroll while Ctrl is down. */
static void ctrl_wheel(Tab *t, BareState s) {
    static double last;
    if (!bare_key_down(BARE_KEY_CTRL)) return;
    BareVec2 m = bare_mouse(), w = bare_wheel();
    if (w.y == 0 || m.x < s.rect.x || m.x >= s.rect.x + s.rect.w || m.y < s.rect.y || m.y >= s.rect.y + s.rect.h) return;
    double now = bare_time();
    if (now - last < 0.15) return;
    last = now;
    /* List, Details, then Thumbnails in Medium, Large and Extra large icons */
    int rank = t->mode == VIEW_LIST ? 0 : t->mode == VIEW_DETAILS || t->mode == VIEW_CONTENT ? 1 : 2 + app.icon_size;
    rank += w.y < 0 ? 1 : -1;
    if (rank < 0 || rank > 4) return;
    static const UiCmd to[5] = { UC_VIEW_LIST, UC_VIEW_DETAILS, UC_ICONS_MEDIUM, UC_ICONS_LARGE, UC_ICONS_EXTRA_LARGE };
    ui_cmd(to[rank], t);
}

/* Once a frame after the list: opens the folder that a drag rested on. */
static void spring_flush(Tab *t) {
    if (spring_tab != t) return;
    spring_tab = NULL;
    tab_go(t, LOC_DIR, spring_path, NULL);
}

static bool columns_over;

static void details(Tab *t) {
    bool columns = t->mode == VIEW_DETAILS;
    if (columns && ui_list_top > 0) columns_over = true;   /* ui_folder_bars draws them, over the rows */
    else if (columns) header(t);
    int n = tab_count(t);
    bool row_clicked = false;
    bare_column(.id = tab_list_id(t), .width = BARE_GROW, .height = BARE_GROW,
                .a11y = { .role = columns ? BARE_ROLE_TABLE : BARE_ROLE_LIST, .label = t->title, .multiple = true },
                .scroll = columns ? BARE_SCROLL_BOTH : BARE_SCROLL_Y,
                .pad = { list_pad + ui_list_top, 8, list_pad + 4 + DOCK_CLEAR, 8 }) {
        BareState s = bare_this();
        t->scroll_y = s.scroll.y;
        t->view_h = s.rect.h;
        t->view_w = s.rect.w;
        if (t->kind == LOC_DIR && t->path && (!t->arc || ui_arc_can_change(t)) && !tab_searching(t))
            ui_dnd_zone(tab_list_id(t), s.rect, t->path);
        ui_dnd_clip(s.rect);
        band_under = band_under_name = false;
        int rows = n + groups_shown(t);   /* the items, and a heading over each group */
        bare_visible(r, rows, row_height(t)) {
            int g, i = row_item(t, r, &g);
            if (i < 0) group_heading(t, g, row_height(t), &row_clicked);
            else detail_row(t, i, &row_clicked);
        }
        ui_dnd_unclip();
        bool banded = band_busy(t);
        band_update(t, s, n, 1, ui_list_top + list_pad + rows * row_height(t) + list_pad + 4 + DOCK_CLEAR);
        drag_autoscroll(t, s, ui_list_top + list_pad + rows * row_height(t) + list_pad + 4 + DOCK_CLEAR);
        ctrl_wheel(t, s);
        if (s.clicked && !row_clicked && !banded && !ui_dnd_swallow()) { tab_select_none(t); kb_focus = false; }
        if (s.right_clicked && !row_clicked && t->kind == LOC_DIR) { tab_select_none(t); ui_ctx_space(); }
    }
    if (t->reveal) {
        int p = tab_find(t, t->focus);
        if (p >= 0) reveal(t, ui_list_top + list_pad + item_row(t, p) * row_height(t), row_height(t));
        else t->reveal = false;
    }
}

/* ---- tiles ------------------------------------------------------------------------------------------- */


#define SCRUB_AFTER 0.35   /* resting this long on a video's picture starts scrubbing */
#define SCRUB_KEEP 1.5     /* the file is let go of this long after the mouse leaves */

static struct {
    uint64_t id;           /* the tile being rested on */
    double since, last;    /* when the rest began; when a tile was last scrubbed */
    bool open;             /* the preview mpv has a file */
    int lib;               /* libmpv: 0 not tried, 1 loaded, -1 missing */
} scrub;

/* The frame under the mouse on a hovered video's picture (rect: the picture), or 0. */
static BareImage scrub_frame(Tab *t, const FsEntry *e, BareRect rect, float *frac) {
    double now = bare_time();
    BareVec2 m = bare_mouse();
    if (rect.w <= 0 || m.x < rect.x || m.x >= rect.x + rect.w || m.y < rect.y || m.y >= rect.y + rect.h) return 0;
    if (scrub.id != e->id) { scrub.id = e->id; scrub.since = now; }
    scrub.last = now;
    if (now - scrub.since < SCRUB_AFTER) { bare_wake_in((float)(SCRUB_AFTER - (now - scrub.since)) + 0.02f); return 0; }
    if (!scrub.lib) scrub.lib = mpvlib_load(NULL) ? 1 : -1;
    if (scrub.lib < 0) return 0;
    char p[ADDR_MAX * 3];
    entry_u8_path(t, e, p, sizeof p);
    thumbs_open(p);
    scrub.open = true;
    *frac = (m.x - rect.x) / rect.w;
    return thumbs_at(*frac);
}

/* Once a frame: let go of the file when no tile has been scrubbed for a while. */
static void scrub_idle(void) {
    if (!scrub.open) return;
    double idle = bare_time() - scrub.last;
    if (idle < SCRUB_KEEP) { bare_wake_in((float)(SCRUB_KEEP - idle) + 0.05f); return; }
    thumbs_open("");
    scrub.open = false;
    scrub.id = 0;
}

/* A separate editor queue keeps card reads out of the interactive preview.
 * Retain only the first few lines. Evict old tickets as the viewport moves. */
typedef struct NexusSnippet {
    uint64_t id, mtime, size, ticket, age;
    double frame;
    uint32_t volume;
    char line[6][96];
    int lines;
} NexusSnippet;
static NexusSnippet snippets[64];
static EdLoader *snippet_loader;

static void snippet_wake(void *user) { (void)user; app_wake(); }

static NexusSnippet *snippet_for(Tab *t, const FsEntry *e) {
    if (!t->list || !t->path || t->remote || t->arc || tab_searching(t) || !e->id ||
        !e->size || e->size > 128 * 1024 || (e->attrs & (FS_ATTR_OFFLINE | FS_ATTR_RECALL |
        PLAT_ATTR_RECALL_ON_OPEN | FS_ATTR_REPARSE))) return NULL;
    uint32_t volume = fs_volume(t->list);
    if (!volume) return NULL;
    static uint64_t tick;
    double frame = bare_time();
    NexusSnippet *s = snippets;
    for (int i = 0; i < countof(snippets); i++) {
        NexusSnippet *p = &snippets[i];
        if (p->id == e->id && p->volume == volume && p->mtime == e->mtime && p->size == e->size) {
            p->age = ++tick;
            p->frame = frame;
            if (!p->ticket) return p;
            EdLoad *r = edload_take(snippet_loader, p->ticket);
            if (!r) return NULL;
            p->ticket = 0;
            if (r->text && r->info.kind == ED_KIND_TEXT) {
                const char *a = r->text, *end = a + r->len;
                for (int j = 0; j < countof(p->line) && a < end; j++) {
                    const char *b = memchr(a, '\n', (size_t)(end - a));
                    if (!b) b = end;
                    size_t len = (size_t)(b - a);
                    if (len >= sizeof p->line[j]) {
                        len = sizeof p->line[j] - 1;
                        while (len && (a[len] & 0xc0) == 0x80) len--;
                    }
                    memcpy(p->line[j], a, len);
                    a = b < end ? b + 1 : end;
                }
                p->lines = 1;
                for (size_t j = 0; j + 1 < r->len; j++) if (r->text[j] == '\n') p->lines++;
            }
            edload_free(r);
            return p;
        }
        if (p->age < s->age) s = p;
    }
    /* Do not evict visible cards when a large window has more cards than slots. */
    if ((s->id && s->frame == frame) || sizes_place(t->path) != SIZE_PLACE_LOCAL) return NULL;
    if (!snippet_loader) snippet_loader = edload_start(snippet_wake, NULL);
    if (!snippet_loader) return NULL;
    if (s->ticket) edload_cancel(snippet_loader, s->ticket);
    wchar_t path[ADDR_MAX], api[ADDR_MAX];
    tab_entry_path(t, e, path, countof(path));
    path_for_api(api, countof(api), path);
    *s = (NexusSnippet){ .id = e->id, .volume = volume, .mtime = e->mtime, .size = e->size, .frame = frame,
                          .ticket = edload_request(snippet_loader, api, 0), .age = ++tick };
    return NULL;
}

void ui_files_quit(void) {
    if (snippet_loader) edload_stop(snippet_loader);
    if (scrub.lib > 0) thumbs_close();
}

/* One button on a poster: icon and label on a dark pill, the accent on hover. True when clicked. */
static bool poster_button(BareId id, uint32_t icon, const char *label) {
    bool clicked = false;
    bare_row(.id = id, .pad = { 5, 11, 5, 9 }, .radius = 14, .gap = 6, .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, 175),
             .hover = { .color = L.accent }, .press = { .scale = 0.94f }, .animate = L.fast) {
        clicked = bare_this().clicked;
        ui_icon(icon, 11, BARE_RGB(255, 255, 255));
        bare_text(label, .font = app.font, .size = 12, .weight = BARE_SEMIBOLD, .color = BARE_RGB(255, 255, 255), .nowrap = true);
    }
    return clicked;
}

/* Hovering or focusing a video's tile shows Play, or Resume with Start over (top left). 1 Play/Resume, 2 Start over. */
static int play_buttons(Tab *t, const FsEntry *e) {
    int hit = 0;
    bool resume = ui_ops_can_resume(t, e);
    bare_row(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = PIC_W, .height = PIC_H, .align = BARE_CENTER, .justify = BARE_CENTER) {
        if (poster_button(row_id("tplay", e->id), IC_PLAY, resume ? "Resume" : "Play")) hit = 1;
    }
    if (resume) {
        bare_row(.position = BARE_ABSOLUTE, .x = 8, .y = 8) {
            if (poster_button(row_id("tover", e->id), IC_START_OVER, "Start over")) hit = 2;
        }
    }
    return hit;
}

/* The open folder of the Nexus style (nexus_art.h): one picture for each colour, made again when the size of a tile changes.
 * A colour or a picture that the user chose for the folder (Change icon) wins over the colour of its kind. */
static void nexus_folder(Tab *t, const FsEntry *e) {
    static const int glyphs[NEXUS_KINDS] = { IC_COLOR, 0xE943, IC_PICTURES, 0xF158, IC_MUSIC, IC_LIST, IC_VIDEO, IC_DOWNLOAD,
                                             0xE7FC, IC_ZIP, 0xE81E };
    static const int kinds[NEXUS_KINDS - 1] = { 0, 1, 2, 3, 4, 5, 6, 1, 0, 4 };
    static struct { uint32_t rgb; int w, h; BareImage img; } faces[24];
    int k = nexus_folder_kind(e->name), pw = (int)(PIC_W * bare_pixel_scale() + 0.5f), ph = (int)(PIC_H * bare_pixel_scale() + 0.5f);
    const uint8_t *c = nexus_colours[k < NEXUS_KINDS - 1 ? kinds[k] : nexus_name_colour(e->name)];
    uint8_t own[3];
    wchar_t path[ADDR_MAX];
    char spec[ADDR_MAX];
    tab_entry_path(t, e, path, countof(path));
    if (icons_get(path, spec, sizeof spec)) {
        if (!strncmp(spec, "file:", 5) || !strncmp(spec, "win:", 4)) {
            BareImage pic = icons_spec(spec, PIC_H);
            if (pic) { bare_box(.width = PIC_H, .height = PIC_H, .image = pic); return; }
        }
        for (int i = 0; !strncmp(spec, "lib:", 4) && i < icons_colour_count(); i++) {
            const IconColour *ic = icons_colour(i);
            size_t n = strlen(ic->key);
            if (strncmp(spec + 4, ic->key, n) || (spec[4 + n] && spec[4 + n] != '/')) continue;
            for (int j = 0; j < 3; j++) own[j] = (uint8_t)(ic->front >> (16 - 8 * j));
            c = own;
            break;
        }
    }
    uint32_t rgb = (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | c[2];
    int slot = -1;
    for (int i = 0; i < countof(faces) && slot < 0; i++)
        if (faces[i].img && faces[i].rgb == rgb && faces[i].w == pw && faces[i].h == ph) slot = i;
    if (slot < 0 && pw > 0 && ph > 0) {
        for (int i = 0; i < countof(faces) && slot < 0; i++)   /* a free slot, else one of an old size, else the last */
            if (!faces[i].img || faces[i].w != pw || faces[i].h != ph) slot = i;
        if (slot < 0) slot = countof(faces) - 1;
        uint8_t *px = malloc((size_t)pw * (size_t)ph * 4);
        if (!px) return;
        nexus_folder_pixels(px, pw, ph, c);
        if (faces[slot].img) bare_image_free(faces[slot].img);
        faces[slot].img = bare_image_from_pixels(pw, ph, px);
        faces[slot].rgb = rgb;
        faces[slot].w = pw;
        faces[slot].h = ph;
        free(px);
    }
    float ex, ey, es;
    nexus_emblem_place(pw, ph, &ex, &ey, &es);
    es *= PIC_H;
    float left = 3 - PIC_W * nexus_folder_inset(pw, ph);   /* the folder starts at the left, over its name */
    bare_stack(.width = PIC_W, .height = PIC_H) {
        bare_box(.position = BARE_ABSOLUTE, .x = left, .y = 0, .width = PIC_W, .height = PIC_H, .image = faces[slot < 0 ? 0 : slot].img);
        bare_stack(.position = BARE_ABSOLUTE, .x = left + PIC_W * ex - es, .y = PIC_H * ey - es, .width = 2 * es, .height = 2 * es,
                   .align = BARE_CENTER, .justify = BARE_CENTER)
            ui_icon(glyphs[k], es * 0.86f, BARE_RGB(148 + c[0] * 105 / 255, 148 + c[1] * 105 / 255, 148 + c[2] * 105 / 255));
    }
}

static int nexus_document(Tab *t, const FsEntry *e) {
    const char *ext = e->name + e->ext;
    bool json = !_stricmp(ext, "json"), audio = is_audio_ext(ext);
    bool zip = !_stricmp(ext, "zip") || !_stricmp(ext, "7z") || !_stricmp(ext, "tar");
    bool code = !_stricmp(ext, "c") || !_stricmp(ext, "cpp") || !_stricmp(ext, "py") ||
                !_stricmp(ext, "tsx") || !_stricmp(ext, "js") || !_stricmp(ext, "rs");
    NexusSnippet *snippet = code || json || !_stricmp(ext, "md") || !_stricmp(ext, "txt") ||
        !_stricmp(ext, "css") || !_stricmp(ext, "html") || !_stricmp(ext, "ts") || !_stricmp(ext, "h")
        ? snippet_for(t, e) : NULL;
    if (snippet && snippet->lines) {
        bare_column(.width = PIC_W, .height = PIC_H, .padding = 8, .gap = 3, .radius = 9,
                    .clip = true, .color = L.panel, .border = 1, .border_color = L.hairline) {
            for (int i = 0; i < countof(snippet->line); i++) {
                const char *line = snippet->line[i];
                if (!*line) continue;
                bool heading = *line == '#';
                bare_text(line, .font = app.font, .size = heading ? 12.0f : 10.0f,
                          .color = heading ? L.text : json ? L.warn : code ? (i%2 ? L.accent : L.field_border) : L.muted,
                          .nowrap = true, .ellipsis = true);
            }
        }
        return snippet->lines;
    }
    CardKind kind = card_kind(ext);
    const CardFacts *facts = NULL;
    if (kind != CARD_NOTHING && t->list && t->path && !t->remote && !t->arc && sizes_place(t->path) == SIZE_PLACE_LOCAL &&
        !(e->attrs & (FS_ATTR_OFFLINE | FS_ATTR_RECALL | PLAT_ATTR_RECALL_ON_OPEN | FS_ATTR_REPARSE))) {
        wchar_t p[ADDR_MAX];
        tab_entry_path(t, e, p, ADDR_MAX);
        facts = cardfacts(p, e->mtime, e->size, kind);
    }
    if (facts && facts->has && kind == CARD_SOUND) {   /* the wave of the sound */
        bare_row(.width = PIC_W, .height = PIC_H, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 2 * TK, .radius = 9,
                 .color = L.panel, .border = 1, .border_color = L.hairline) {
            for (int i = 0; i < CARD_BARS; i++) {
                float m = i / (CARD_BARS - 1.0f);
                BareColor a = L.hue[4], b = L.warn;
                bare_box(.width = 2 * TK, .height = 3 + facts->bar[i] * PIC_H * 0.0062f, .radius = TK,
                         .color = BARE_RGB((int)(a.r + (b.r - a.r) * m), (int)(a.g + (b.g - a.g) * m), (int)(a.b + (b.b - a.b) * m)));
            }
        }
        return 0;
    }
    if (facts && facts->has && kind == CARD_ARCHIVE && facts->names) {   /* the first things in the archive */
        char more[40];
        bare_column(.width = PIC_W, .height = PIC_H, .padding = 9, .gap = 4 * TK, .radius = 9, .clip = true, .color = L.panel,
                    .border = 1, .border_color = L.hairline) {
            int fit = (int)((PIC_H - 34 * TK) / (16 * TK));
            for (int i = 0; i < facts->names && i < fit; i++)
                bare_row(.width = BARE_GROW, .gap = 5, .align = BARE_CENTER) {
                    ui_icon(IC_DOC, 9, L.hue[2]);
                    bare_text(facts->name[i], .font = app.font, .size = 10.5f, .color = L.muted, .nowrap = true, .ellipsis = true);
                }
            snprintf(more, sizeof more, facts->count >= 4000 ? "%d or more items" : facts->count == 1 ? "%d item" : "%d items", facts->count);
            bare_text(more, .font = app.font, .size = 11, .color = L.faint, .nowrap = true);
        }
        return 0;
    }
    BareColor ink = json ? L.warn : audio ? L.hue[4] : code ? L.accent : L.hue[2];
    bare_column(.width = PIC_W, .height = PIC_H, .align = BARE_CENTER, .justify = BARE_CENTER,
                .gap = 6, .radius = 9, .color = L.panel, .border = 1, .border_color = L.hairline) {
        if (json || code) bare_text(json ? "{ }" : "</>", .font = app.display, .size = 28*TK, .color = ink);
        else ui_icon(audio ? IC_MUSIC : zip ? IC_ZIP : IC_DOC, 27*TK, ink);
        if (*ext) bare_text(ext, .font = app.font, .size = 11, .letter_spacing = 1, .color = L.muted,
                            .nowrap = true, .ellipsis = true);
    }
    return 0;
}

static void tile(Tab *t, int pos, bool *row_clicked) {
    const FsEntry *e = tab_at(t, pos);
    if (!e) return;
    bool sel = tab_selected(t, e->id), foc = kb_focus && t->focus == e->id;
    bool open = false;
    BareId rid = row_id("tile", e->id);
    bool hot = ui_dnd_hot(rid);
    WatchInfo spoken_w;
    int64_t spoken_len = -1;
    if (is_video(e)) video_length(t, e, &spoken_len);
    char spoken[512];
    spoken_details(t, e, &spoken_w, watch_of(t, e, &spoken_w, spoken_len), spoken, sizeof spoken);
    bare_column(.id = rid, .width = TILE_W, .height = TILE_H, .padding = 8, .gap = CARDS ? 3.0f : 8.0f,
                .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = e->name, .value = spoken, .selected = sel,
                          .focused = item_has_focus(t, e), .index = pos + 1, .count = tab_count(t) },
                .align = BARE_CENTER, .radius = L.liquid ? 16.0f : 6.0f, .color = hot ? L.accent_soft : sel ? L.sel : CARDS && !fs_is_dir(e) ? L.card : BARE_CLEAR, .border = 1,
                .border_color = hot ? L.accent : sel ? L.sel_border : foc ? L.accent : CARDS && !fs_is_dir(e) ? L.hairline : BARE_CLEAR,
                .shadow = CARDS && sel ? (BareShadow){0,0,15,0,L.sel_glow} : (BareShadow){0},
                .hover = { .color = sel ? L.sel_hover : L.hover }, .press = { .scale = L.liquid ? 0.97f : 0 },
                .opacity = ui_xfer_is_cut(t, e) ? 0.45f : 1.0f, .animate = L.fast, .animate_layout = BARE_INSTANT) {
        BareState s = bare_this();
        if (e->id == t->focus) focus_rect[ui_pane & 1] = s.rect;
        if (s.hovered) band_under = band_under_name = true;
        drag_source(t, e, pos, s, rid);
        int lines = 0;
        int play = 0;   /* 1 Play or Resume, 2 Start over: a button on the picture took the click */
        BareImage img = 0;
        const char *ext = e->name + e->ext;
        PicClass pc = fs_is_dir(e) ? PIC_NONE : pics_class(ext);
        bool video = is_video(e), whole = pc == PIC_MADE || pc == PIC_DOC;   /* a cover or a drawing shows whole, a photo fills the tile */
        if (video && !t->arc && !t->remote) {   /* the thumbnail of the system, else a poster (ui_continue.c) */
            wchar_t source[ADDR_MAX];
            tab_entry_path(t, e, source, countof(source));
            float k = bare_pixel_scale();
            img = ui_video_picture(source, e->size, e->mtime, e->attrs, (int)(PIC_W * k), (int)(PIC_H * k));
        } else if (pc != PIC_NONE && !t->arc && !t->remote) {   /* an online-only file is never read, which would download it */
            wchar_t source[ADDR_MAX];
            tab_entry_path(t, e, source, countof(source));
            float k = bare_pixel_scale();
            ui_file_picture(source, e->size, e->mtime, e->attrs, (int)(PIC_W * k), whole ? 0 : (int)(PIC_H * k), &img);
        } else if (!fs_is_dir(e) && !t->arc && !t->remote && is_audio_ext(e->name + e->ext)) {
            /* a song: the cover art that the user chose; else the cover in the file (the picture Explorer shows);
             * else a picture next to the song, or the cover that the player found online (covers.h) */
            wchar_t source[ADDR_MAX];
            tab_entry_path(t, e, source, countof(source));
            float k = bare_pixel_scale();
            bool cloud = (e->attrs & (FS_ATTR_OFFLINE | FS_ATTR_RECALL | PLAT_ATTR_RECALL_ON_OPEN)) != 0;
            img = ui_song_picture(source, e->size, e->mtime, cloud, (int)(PIC_W * k), (int)(PIC_H * k));
        }
        int64_t len = -1;
        if (video) video_length(t, e, &len);
        WatchInfo w;
        bool watched = watch_of(t, e, &w, len);
        bare_stack(.width = PIC_W, .height = PIC_H, .align = BARE_CENTER) {
            bool cloud = (e->attrs & (FS_ATTR_OFFLINE | FS_ATTR_RECALL | PLAT_ATTR_RECALL_ON_OPEN)) != 0;
            float frac = 0;
            BareImage frame = video && !cloud && !t->arc && !t->remote && s.hovered ? scrub_frame(t, e, bare_this().rect, &frac) : 0;
            if (frame) img = frame;
            if (img && whole) {
                ui_pic_whole(img, PIC_W, PIC_H, ext, L.liquid ? 6.0f : 3.0f);
            } else if (img) {
                bare_box(.width = PIC_W, .height = PIC_H, .radius = L.liquid ? 10.0f : 4.0f, .image = img,
                         .image_fit = BARE_FIT_COVER, .border = 1, .border_color = L.hairline,
                         .shadow = { 0, 4, 12, 0, BARE_RGBA(0, 0, 0, L.sheet ? 0 : 70) });
                if (frame) {   /* where in the film: a line across the bottom of the picture */
                    bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = PIC_H - 3, .width = PIC_W, .height = 3, .color = BARE_RGBA(0, 0, 0, 120),
                             .passthrough = true);
                    bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = PIC_H - 3, .width = PIC_W * frac, .height = 3, .color = L.accent,
                             .passthrough = true);
                }
            } else if (CARDS) {
                if (fs_is_dir(e)) nexus_folder(t, e);
                else lines = nexus_document(t, e);
            } else {
                BareImage big = fs_is_dir(e) ? icons_for_entry(t, e, 96) : 0;
                if (!big) big = shell_big_icon(e);
                if (big) bare_box(.width = 96 * TK, .height = 96 * TK, .image = big);
                else ui_icon(ui_line_icon(e), (L.lines ? 34 : 56) * TK, L.muted);
            }
            if (len > 0 && !(watched && w.completed) && !frame) {   /* the length, bottom right */
                char l[24];
                fmt_length(l, sizeof l, len);
                bare_row(.position = BARE_ABSOLUTE, .x = PIC_W - 10 - 52, .y = PIC_H - 10 - 20.0f, .width = 52,
                         .justify = BARE_END, .passthrough = true) {
                    bare_row(.pad = { 2, 6, 2, 6 }, .radius = 8, .color = BARE_RGBA(0, 0, 0, 150)) {
                        bare_text(l, .font = app.font, .size = 11, .color = BARE_RGB(255, 255, 255), .nowrap = true);
                    }
                }
            }
            if (watched && (w.completed || watch_fraction(&w) < 0) && !frame) {   /* Watched, or how far in when the length isn't known */
                char label[48];
                watch_label(&w, label, sizeof label);
                bare_row(.position = BARE_ABSOLUTE, .x = 10, .y = PIC_H - 10 - 20.0f, .pad = { 2, 7, 2, 7 }, .radius = 8, .gap = 4,
                         .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, 150), .passthrough = true) {
                    if (w.completed) ui_icon(IC_CHECK, 10, BARE_RGB(255, 255, 255));
                    bare_text(label, .font = app.font, .size = 11, .color = BARE_RGB(255, 255, 255), .nowrap = true);
                }
            }
            if (frame) {   /* the time there, where the length was */
                char at[24];
                double secs = thumbs_length() * frac;
                fmt_length(at, sizeof at, (int64_t)(secs * 1000));
                bare_row(.position = BARE_ABSOLUTE, .x = 10, .y = PIC_H - 10 - 22.0f, .pad = { 2, 7, 2, 7 }, .radius = 8,
                         .color = BARE_RGBA(0, 0, 0, 160), .passthrough = true) {
                    bare_text(at, .font = app.font, .size = 11, .weight = BARE_SEMIBOLD, .color = BARE_RGB(255, 255, 255), .nowrap = true);
                }
            }
            PhotoInfo rated;
            if (!video && !fs_is_dir(e) && photo_kind_u8(e->name + e->ext) != PHOTO_AUDIO && tab_photo(t, e, true, &rated) && rated.stars)
                /* a rated picture: its stars, bottom left. A picture without a rating shows nothing. */
                bare_row(.position = BARE_ABSOLUTE, .x = 6, .y = PIC_H - 6 - 18.0f, .height = 18, .pad = { 0, 6, 0, 6 }, .radius = 9,
                         .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, 150), .passthrough = true)
                    stars(rated.stars, 9, 2, BARE_RGB(255, 205, 80), BARE_CLEAR, false);
            TagInfo tag;
            if (ui_tags_of(t, e, &tag) && tag.label)   /* the color label, top left */
                bare_box(.position = BARE_ABSOLUTE, .x = 8, .y = 8, .width = 12, .height = 12, .radius = 6,
                         .color = ui_tags_color(tag.label), .border = 1.5f, .border_color = BARE_RGBA(255, 255, 255, 220),
                         .passthrough = true, .a11y = { .role = BARE_ROLE_TEXT, .label = tags_label_title(tag.label) });
            if (video && (s.hovered || foc)) play = play_buttons(t, e);
        }
        if (play && band_busy(t)) play = 0;   /* the end of a band, not a click on Play */
        if (play) {
            *row_clicked = true;
            ui_ops_play(t, e, play == 1, PLAYER_PREFERRED);
        } else {   /* the tile's own click, once its buttons have had theirs (a click reaches both) */
            if (s.clicked && (band_busy(t) || ui_dnd_swallow() || box_press == e->id)) *row_clicked = true;
            else if (s.clicked) { *row_clicked = true; click_select(t, e, pos); }
            if (s.right_clicked && !ui_dnd_swallow()) {
                *row_clicked = true;
                if (!tab_selected(t, e->id)) click_select(t, e, pos);
                ui_ctx_selection();
            }
            if (s.double_clicked && box_press != e->id) open = true;
            if (box_press == e->id && !s.pressed && !s.clicked) box_press = 0;
        }
        /* under the picture: every video has its bar (the empty track until it's played); other tiles keep the space so
         * names line up */
        if (L.size_lines) size_line(t, e, sel, (TILE_W - PIC_W) / 2, PIC_H + 13, PIC_W);     /* between the picture and the name */
        if (app.check_boxes) item_box(t, e, sel, sel || s.hovered, TILE_W - 26, 10, true);
        if (video) watch_bar(watched ? &w : NULL, PIC_W, 4);
        else bare_box(.width = PIC_W, .height = 4);
        /* Keep captions inside their tile and cut at word boundaries when possible. */
        char tile_size[96] = "", tile_help[768] = "";
        if (fs_is_dir(e)) {   /* folder sizes (ui_sizes.c) */
            ui_sizes_cell(t, e, tile_size, sizeof tile_size);
            ui_sizes_help(t, e, tile_help, sizeof tile_help);
            if (!CARDS && item_has_focus(t, e)) ui_sizes_tip(e->id, s, true, tile_help);
        }
        if (CARDS) {
            SizeInfo info;
            if (lines) snprintf(tile_size, sizeof tile_size, "%d %s", lines, lines == 1 ? "line" : "lines");
            else if (!fs_is_dir(e)) fmt_size(tile_size, sizeof tile_size, e->size);
            else if (ui_sizes_info(t, e, &info) && info.has_total && !info.skipped) {
                unsigned long long total = (unsigned long long)(info.files + info.folders);
                snprintf(tile_size, sizeof tile_size, "%llu %s", total, total == 1 ? "item" : "items");
            }
        }
        bare_column(.width = TEXT_W, .height = CARDS ? 36.0f : 68.0f, .clip = true, .align = CARDS ? BARE_START : BARE_CENTER) {
            char nbuf[NAME_MAX_U8];
            bare_text(shown_name(e, nbuf, sizeof nbuf), .font = app.font, .size = 12.5f, .color = L.text,
                      .weight = CARDS ? BARE_SEMIBOLD : 0, .nowrap = CARDS,
                      .max_lines = CARDS ? 1 : tile_size[0] ? 3 : 4,
                      .ellipsis = true, .word_ellipsis = !CARDS,
                      .align = CARDS ? BARE_START : BARE_CENTER, .shadow = L.text_shadow);
            if (tile_size[0])
                bare_row(.width = TEXT_W, .justify = CARDS ? BARE_START : BARE_CENTER) {
                    bare_text(tile_size, .font = app.font, .size = 11.5f, .color = L.muted, .nowrap = true,
                              .ellipsis = true, .align = BARE_CENTER, .shadow = L.text_shadow);
                    if (fs_is_dir(e)) ui_sizes_tip(e->id, bare_this(), false, tile_help);
                }
        }
    }
    if (open) tab_open(t, e);
}

static void tiles(Tab *t) {
    scrub_idle();
    TK = app.icon_size == ICONS_MEDIUM ? 0.75f : app.icon_size == ICONS_EXTRA_LARGE ? 1.5f : 1.0f;
    int n = tab_count(t);
    float w = t->view_w > 0 ? t->view_w - 24 : app.win.x - 400;
    if (CARDS) {   /* the tiles fill the row: the smallest width for each icon size, then the rest of the row is divided */
        float least = app.icon_size == ICONS_MEDIUM ? 122.0f : app.icon_size == ICONS_EXTRA_LARGE ? 190.0f : 146.0f;
        int across = (int)((w + TILE_GAP_X) / (least + TILE_GAP_X));
        TK = across > 0 ? fminf(least * 1.2f, (w + TILE_GAP_X) / (float)across - TILE_GAP_X) / 144 : least / 144;
    }
    int cols = (int)((w + 0.01f + TILE_GAP_X) / (TILE_W + TILE_GAP_X));
    if (cols < 1) cols = 1;
    t->tile_cols = cols;
    int split = tile_break(t, n), gap = tile_gap(split, n, cols);
    int rows = (n + gap + cols - 1) / cols;
    bool row_clicked = false;
    bare_column(.id = tab_list_id(t), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                .a11y = { .role = BARE_ROLE_LIST, .label = t->title, .multiple = true },
                .pad = { 10 + ui_list_top, 12, 12 + DOCK_CLEAR, 12 }) {
        BareState s = bare_this();
        t->scroll_y = s.scroll.y;
        t->view_h = s.rect.h;
        t->view_w = s.rect.w;
        if (t->kind == LOC_DIR && t->path && (!t->arc || ui_arc_can_change(t)) && !tab_searching(t))
            ui_dnd_zone(tab_list_id(t), s.rect, t->path);
        ui_dnd_clip(s.rect);
        band_under = band_under_name = false;
        /* only the rows on the screen, and one more on each side. The rows with a heading are higher. */
        float unit = TILE_H + TILE_GAP_Y, seen = s.rect.h > 0 ? s.rect.h : app.win.y;
        int r0 = (int)((s.scroll.y - ui_list_top - 10 - 2 * TILE_HEAD) / unit) - 1, r1 = (int)((s.scroll.y + seen - ui_list_top) / unit) + 2;
        if (r1 > rows) r1 = rows;
        if (r0 > r1) r0 = r1;
        if (r0 < 0) r0 = 0;
        if (r0) bare_box(.height = tile_top(r0, split, n, cols) - 10 - ui_list_top);
        for (int r = r0; r < r1; r++) {
            bool headed = tile_headed(r, split, n, cols);
            int first = r * cols;
            if (first >= split + gap) first -= gap;
            int end = first < split ? split : n;
            bare_column(.id = PIDI("trow", (uint32_t)r), .width = BARE_GROW, .height = unit + (headed ? TILE_HEAD : 0)) {
                if (headed) bare_row(.height = TILE_HEAD, .width = BARE_GROW, .align = BARE_CENTER, .gap = 10) {
                    {
                        const char *title = tab_searching(t) ? "Search results" : t->group != GROUP_NONE || t->last_watched ? "Items" :
                                            first < split ? "Folders" : "Files";
                        char total[24];
                        snprintf(total, sizeof total, "%d", end - first);
                        bare_text(title, .font = app.display, .size = 17, .color = L.text, .nowrap = true);
                        bare_text(total, .font = app.font, .size = 12, .color = L.accent);
                        bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
                    }
                }
                bare_row(.height = TILE_H, .gap = TILE_GAP_X) {
                    for (int c = 0; c < cols && first + c < end; c++) tile(t, first + c, &row_clicked);
                }
            }
        }
        float total_h = tile_top(rows, split, n, cols) + 12 + DOCK_CLEAR;
        if (r1 < rows) bare_box(.height = tile_top(rows, split, n, cols) - tile_top(r1, split, n, cols));
        ui_dnd_unclip();
        bool banded = band_busy(t);
        band_update(t, s, n, cols, total_h);
        drag_autoscroll(t, s, total_h);
        ctrl_wheel(t, s);
        if (s.clicked && !row_clicked && !banded && !ui_dnd_swallow()) { tab_select_none(t); kb_focus = false; }
        if (s.right_clicked && !row_clicked && t->kind == LOC_DIR) { tab_select_none(t); ui_ctx_space(); }
    }
    if (t->reveal) {
        int p = tab_find(t, t->focus);
        int row = p >= 0 ? (p + (p >= split ? gap : 0)) / cols : 0;
        if (p >= 0) reveal(t, tile_top(row, split, n, cols), TILE_H + (tile_headed(row, split, n, cols) ? TILE_HEAD : 0));
        else t->reveal = false;
    }
}

void ui_folder(Tab *t);
void ui_folder(Tab *t) {
    ui_tags_tick();
    ui_git_tick();   /* new git results (ui_git.c) */
    columns_over = false;
    if (t->view_w <= 0) t->view_w = bare_this().rect.w;   /* the first frame of a list: the panel has a width, the list not yet */
    if (ui_list_top <= 0) ui_tags_filter_bar(t);   /* the folder filter (ui_tags.c) */
    if (folder_state(t)) return;
    if (t->mode == VIEW_TILES) tiles(t);
    else details(t);
    spring_flush(t);
}

void ui_folder_bars(Tab *t) {
    ui_tags_filter_bar(t);
    if (columns_over) header(t);
}

/* ---- Home and This PC ------------------------------------------------------------------------------------ */

static void drive_card(Tab *t, const Drive *d, int i, float w) {
    BareId id = PIDI("drive_card", (uint32_t)i);
    bool ring = ui_nav_page_ring(id);
    char spoken[128] = "Not ready";
    if (d->ready && d->total) {
        char fa[32], fb[32];
        fmt_size(fa, sizeof fa, d->free);
        fmt_size(fb, sizeof fb, d->total);
        snprintf(spoken, sizeof spoken, "%s free of %s", fa, fb);
    } else if (d->ready) spoken[0] = 0;
    bool hot = d->ready && ui_dnd_hot(id);   /* a drag that would drop on this drive */
    bare_row(.id = id, .width = w, .height = 84, .pad = { 0, 16, 0, 14 }, .gap = 14,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = d->label, .value = spoken, .focused = ring },
             .align = BARE_CENTER, .radius = L.liquid ? 20.0f : 6.0f,
             .glass = L.liquid && !L.glassy ? L.glass_knob : (BareGlass){ 0 },
             .color = hot ? L.accent_soft : (L.glassy || L.sheet ? L.card : L.liquid ? BARE_RGBA(255, 255, 255, L.dark ? 8 : 50) : BARE_CLEAR),
             .border = ring || hot ? 2.0f : 1.0f, .border_color = ring || hot ? L.accent : L.sheet ? L.card_border : L.liquid ? L.hairline : BARE_CLEAR,
             .hover = { .color = L.hover, .offset = { 0, L.liquid ? -2.0f : 0 } },
             .press = { .scale = L.liquid ? 0.98f : 0 }, .animate = L.ui, .animate_layout = BARE_INSTANT) {
        NavState ns = ui_nav_page(id, bare_this().rect);
        if (d->ready) ui_dnd_zone(id, bare_this().rect, d->root);
        if (bare_this().middle_clicked && d->ready) app_new_tab(LOC_DIR, d->root, false);
        if ((bare_this().right_clicked || ns.menu) && d->root[0]) ui_ctx_path(d->root, true);
        if (bare_this().double_clicked || (L.liquid && bare_this().clicked) || ns.activate) {
            if (d->ready) tab_go(t, LOC_DIR, d->root, NULL);
            else app_toast("%s isn't ready", d->label);
        } else if (d->ready && ui_dnd_rested(id, false, DND_REST_FOLDER)) {
            ui_dnd_log("a rest opens the place %ls", d->root);
            tab_go(t, LOC_DIR, d->root, NULL);
        }
        BareImage img = icons_for_drive(d->root, (int)d->type, 48);
        if (img) bare_box(.width = 48, .height = 48, .image = img);
        else ui_icon(IC_DRIVE, 30, L.muted);
        bare_column(.width = BARE_GROW, .gap = 6) {
            bare_text(d->label, .font = app.font, .size = L.font + 0.5f, .weight = BARE_SEMIBOLD, .color = L.text,
                      .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
            if (d->ready && d->total) {
                float used = 1.0f - (float)((double)d->free / (double)d->total);
                bool full = used > 0.9f;
                float h = L.size_lines ? 1.0f : 6.0f;
                bare_stack(.width = BARE_GROW, .height = h, .radius = 3,
                           .color = L.size_lines ? L.track : L.liquid ? BARE_RGBA(255, 255, 255, L.dark ? 30 : 90) : L.field_border) {
                    bare_box(.id = PIDI("drive_bar", (uint32_t)i), .width = BARE_PERCENT(used * 100), .height = h,
                             .radius = 3, .color = L.size_lines ? ui_fill_color(used) : full ? L.danger : L.accent, .animate = L.panel_anim);
                }
                char a[32], b[32], line[96];
                fmt_size(a, sizeof a, d->free);
                fmt_size(b, sizeof b, d->total);
                snprintf(line, sizeof line, "%s free of %s", a, b);
                bare_text(line, .font = app.font, .size = 11.5f, .color = L.muted, .nowrap = true,
                          .shadow = L.text_shadow);
            } else {
                bare_text(d->ready ? "" : "Not ready", .font = app.font, .size = 11.5f, .color = L.faint, .nowrap = true);
            }
        }
    }
}

static void place_card(Tab *t, const Place *p, int i, float w) {
    BareId id = PIDI("place_card", (uint32_t)i);
    bool ring = ui_nav_page_ring(id), hot = ui_dnd_hot(id);
    char spoken_path[PLAT_PATH_MAX * 3];
    u8_from_w(spoken_path, sizeof spoken_path, p->path, -1);
    bare_row(.id = id, .width = w, .height = 64, .pad = { 0, 14, 0, 12 }, .gap = 12,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = p->name, .value = spoken_path, .focused = ring },
             .align = BARE_CENTER, .radius = L.liquid ? 18.0f : 6.0f,
             .glass = L.liquid && !L.glassy ? L.glass_knob : (BareGlass){ 0 },
             .color = hot ? L.accent_soft : L.glassy || L.sheet ? L.card : L.liquid ? BARE_RGBA(255, 255, 255, L.dark ? 8 : 50) : BARE_CLEAR,
             .border = ring || hot ? 2.0f : 1.0f, .border_color = ring || hot ? L.accent : L.sheet ? L.card_border : L.liquid ? L.hairline : BARE_CLEAR,
             .hover = { .color = L.hover, .offset = { 0, L.liquid ? -2.0f : 0 } },
             .press = { .scale = L.liquid ? 0.98f : 0 }, .animate = L.ui, .animate_layout = BARE_INSTANT) {
        NavState ns = ui_nav_page(id, bare_this().rect);
        ui_dnd_zone(id, bare_this().rect, p->path);
        bool rested = ui_dnd_rested(id, false, DND_REST_FOLDER);
        if (rested) ui_dnd_log("a rest opens the place %ls", p->path);
        if (bare_this().double_clicked || (L.liquid && bare_this().clicked) || ns.activate || rested) tab_go(t, LOC_DIR, p->path, NULL);
        if (bare_this().right_clicked || ns.menu) ui_ctx_path(p->path, true);
        BareImage img = icons_for_folder(p->path, 40);
        if (img) bare_box(.width = 40, .height = 40, .image = img);
        else ui_icon(p->glyph, 24, L.muted);
        bare_column(.width = BARE_GROW, .gap = 2) {
            bare_text(p->name, .font = app.font, .size = L.font + 0.5f, .weight = BARE_SEMIBOLD, .color = L.text,
                      .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
            char path[PLAT_PATH_MAX * 3];
            u8_from_w(path, sizeof path, p->path, -1);
            bare_text(path, .font = app.font, .size = 11, .color = L.faint, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
        }
    }
}

static void heading(const char *text) {
    bare_text(text, .font = app.font, .size = 13, .weight = BARE_SEMIBOLD, .color = L.muted, .nowrap = true,
              .shadow = L.text_shadow);
}

/* The cards of the drives, or of the known folders. */
static void place_grid(Tab *t, const Drive *d, int dn, float w, bool do_drives) {
    heading(do_drives ? "Drives" : (t->kind == LOC_HOME ? "Quick access" : "Folders"));
    /* both sections share one grid, so their cards line up; they grow to fill the row */
    float gap = 12;
    int cols = (int)((w + gap) / (280 + gap));
    if (cols < 1) cols = 1;
    float cw = (w - gap * (float)(cols - 1)) / (float)cols;
    int count = do_drives ? dn : app.place_count;
    for (int r = 0; r * cols < count; r++) {
        bare_row(.id = PIDI(do_drives ? "drow" : "prow", (uint32_t)r), .gap = gap) {
            for (int c = 0; c < cols && r * cols + c < count; c++) {
                int i = r * cols + c;
                if (do_drives) drive_card(t, &d[i], i, cw);
                else place_card(t, &app.places[i], i, cw);
            }
        }
    }
    if (do_drives && dn == 0) bare_text("Reading drives", .font = app.font, .size = L.font, .color = L.faint);
    bare_box(.height = 6);
}

void ui_places(Tab *t);
void ui_places(Tab *t) {
    static Drive d[DRIVES_MAX];
    int dn = shell_drives(d, 26);
    BareId places_id = PIDI("places", t->uid * 4096u + (t->nav & 4095u));
    bare_column(.id = places_id, .width = BARE_GROW, .height = BARE_GROW,
                .scroll = BARE_SCROLL_Y, .pad = { L.liquid ? 4.0f : 18.0f, 24, 24 + DOCK_CLEAR, 24 }, .gap = 14) {
        ui_nav_reveal(NAV_PAGE + (int)ui_pane, places_id);
        float w = bare_this().rect.w - 48;
        if (w < 200) w = app.win.x - 400;
        if (!L.liquid)   /* Liquid's header already names it */
            bare_text(t->kind == LOC_HOME ? "Home" : W_PC, .font = app.font, .size = L.title,
                      .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
        if (t->kind == LOC_THISPC) {
            place_grid(t, d, dn, w, true);
            place_grid(t, d, dn, w, false);
        } else {   /* Home: the blocks in the order of the profiles (ui_profiles.c) */
            HomeBlock order[HB_COUNT];
            ui_home_order(order);
            for (int i = 0; i < HB_COUNT; i++) {
                switch (order[i]) {
                case HB_QUICK: place_grid(t, d, dn, w, false); break;
                case HB_DRIVES: place_grid(t, d, dn, w, true); break;
                case HB_TOOLS: ui_home_tools(t, w); break;
                case HB_CONTINUE: ui_continue_home(t, w); break;   /* ui_continue.c */
                case HB_REPOS: ui_repos_home(t, w); break;
                case HB_GAMES: ui_games_home(t, w); break;         /* nothing when there are no games */
                case HB_RECENT: ui_home_recent(t, w); break;
                default: break;
                }
            }
        }
    }
}

/* ---- keyboard ------------------------------------------------------------------------------------------------ */

static void type_ahead(Tab *t, char c) {
    if (ui_tags_typing_filters()) { ui_tags_type(t, c); return; }   /* the setting: typing filters the folder */
    double now = bare_time();
    size_t len = strlen(app.type_ahead);
    if (now - app.type_ahead_at > 1.0 || len + 1 >= sizeof app.type_ahead) len = 0;
    app.type_ahead[len] = c;
    app.type_ahead[len + 1] = 0;
    app.type_ahead_at = now;
    int n = tab_count(t), at = tab_find(t, t->focus);
    /* The same letter again moves on to the next match: when no name starts with "aaa", "a" does from the next item. */
    bool same = true;
    for (size_t i = 0; i <= len; i++) if (app.type_ahead[i] != c) same = false;
    char one[2] = { c, 0 };
    for (int pass = 0; pass < (same && len ? 2 : 1); pass++) {
        const char *prefix = pass ? one : app.type_ahead;
        int start = at < 0 ? 0 : pass || !len ? at + 1 : at;
        for (int k = 0; k < n; k++) {
            int i = (start + k) % n;
            const FsEntry *e = tab_at(t, i);
            if (u8_starts_with_ci(e->name, prefix)) {
                tab_select_none(t);
                tab_select(t, e->id, true);
                t->focus = e->id;
                t->anchor = i;
                t->reveal = true;
                kb_focus = true;
                return;
            }
        }
    }
}

void ui_files_keys(void) {
    if (ui_dnd_active()) return;   /* Esc ends the drag, nothing else */
    Tab *t = active_tab();
    if (!t || !tab_lists(t)) {
        if (t && bare_key_pressed(BARE_KEY_BACKSPACE)) tab_back(t);
        return;
    }
    bool ctrl = bare_key_down(BARE_KEY_CTRL), shift = bare_key_down(BARE_KEY_SHIFT), alt = bare_key_down(BARE_KEY_ALT);
    if (alt && bare_key_pressed(BARE_KEY_ENTER) && t->sel.count) { ui_ctx_properties(); return; }
    if (alt) return;
    if (bare_key_pressed(BARE_KEY_BACKSPACE)) { tab_back(t); return; }
    if (bare_key_pressed(BARE_KEY_F2)) { ui_ops_rename(t); return; }
    if ((shift && bare_key_pressed(BARE_KEY_F10)) || ui_menu_key()) {   /* at the focused item, or the folder's own */
        BareRect at = focus_rect[app.pane & 1];
        if (t->sel.count) {
            if (at.w > 0) ui_ctx_place(at.x + 32, at.y + at.h - 4);
            ui_ctx_selection();
        } else if (t->kind == LOC_DIR) {
            if (at.w > 0) ui_ctx_place(at.x + 32, at.y + at.h - 4);
            ui_ctx_space();
        }
        return;
    }
    if (bare_key_pressed(BARE_KEY_DELETE)) { ui_ops_delete(t, shift); return; }   /* Shift: permanently, after asking */
    if (ctrl && !shift && bare_key_pressed(BARE_KEY_V)) { ui_xfer_paste(t); return; }
    if (ctrl && !shift && bare_key_pressed(BARE_KEY_C)) { ui_xfer_copy(t, false); return; }
    if (ctrl && !shift && bare_key_pressed(BARE_KEY_X)) { ui_xfer_copy(t, true); return; }
    int n = tab_count(t);
    if (n == 0) return;
    if (ctrl && bare_key_pressed(BARE_KEY_A)) { tab_select_all(t); return; }
    if (ctrl && shift && bare_key_pressed(BARE_KEY_C)) {   /* Copy as path, as Explorer */
        /* The paths go with the command: with no selection it takes the folder, and in an archive it refuses the selection. */
        wchar_t **list = NULL;
        int k = t->sel.count ? ui_xfer_selection(t, &list) : 0;
        if (k) ui_cmd_on(UC_COPY_PATH, t, (const wchar_t *const *)list, k);
        for (int i = 0; i < k; i++) free(list[i]);
        free(list);
        return;
    }
    if (bare_key_pressed(BARE_KEY_ENTER)) {
        if (ctrl && tab_searching(t)) {   /* the result's folder, with it selected */
            int p = tab_find(t, t->focus);
            if (p >= 0) tab_reveal(t, tab_at(t, p));
        } else {
            tab_open_selection(t);
        }
        return;
    }
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { tab_select_none(t); return; }

    int cur = tab_find(t, t->focus);
    int page = t->mode == VIEW_TILES ? (int)((t->view_h - ui_list_top - DOCK_CLEAR) / (TILE_H + TILE_GAP_Y)) : (int)(t->view_h / row_height(t)) - 1;
    int cols = t->mode == VIEW_TILES ? (t->tile_cols > 0 ? t->tile_cols : 1) : 1;
    if (page < 1) page = 1;
    int to = -2;
    if (bare_key_pressed(BARE_KEY_DOWN)) to = cur < 0 ? 0 : cur + cols;
    else if (bare_key_pressed(BARE_KEY_UP)) to = cur < 0 ? 0 : cur - cols;
    else if (t->mode == VIEW_TILES && bare_key_pressed(BARE_KEY_RIGHT)) to = cur + 1;
    else if (t->mode == VIEW_TILES && bare_key_pressed(BARE_KEY_LEFT)) to = cur - 1;
    else if (bare_key_pressed(BARE_KEY_PAGE_DOWN)) to = cur + page * cols;
    else if (bare_key_pressed(BARE_KEY_PAGE_UP)) to = cur - page * cols;
    else if (bare_key_pressed(BARE_KEY_HOME)) to = 0;
    else if (bare_key_pressed(BARE_KEY_END)) to = n - 1;
    if (CARDS && t->mode == VIEW_TILES && cur >= 0) {
        int split = tile_break(t, n), gap = tile_gap(split, n, cols);
        if (gap && (bare_key_pressed(BARE_KEY_DOWN) || bare_key_pressed(BARE_KEY_PAGE_DOWN)) && cur < split && to >= split)
            to = to - gap < split ? split : to - gap;
        if (gap && (bare_key_pressed(BARE_KEY_UP) || bare_key_pressed(BARE_KEY_PAGE_UP)) && cur >= split) {
            if (to < split) to = to + gap >= split ? split - 1 : to + gap;
        }
    }
    if (to != -2) {
        if (to < 0) to = cur < 0 ? 0 : (cur % cols);
        if (to >= n) to = n - 1;
        const FsEntry *e = tab_at(t, to);
        if (shift) {
            if (!ctrl) tab_select_none(t);
            tab_select_range(t, t->anchor, to);
        } else if (!ctrl) {
            tab_select_none(t);
            tab_select(t, e->id, true);
            t->anchor = to;
        }
        t->focus = e->id;
        t->reveal = true;
        kb_focus = true;
        return;
    }
    if (bare_key_pressed(BARE_KEY_SPACE) && cur >= 0) {
        uint64_t id = tab_at(t, cur)->id;
        if (!ctrl) {   /* Space: Quick look on the item with the focus (ui_quick.c); Ctrl+Space selects */
            kb_focus = true;
            ui_cmd(UC_QUICK, t);
            return;
        }
        tab_select(t, id, !tab_selected(t, id));
        kb_focus = true;
        return;
    }
    if (ctrl) return;
    for (int k = 0; k < 26; k++)
        if (bare_key_pressed((BareKey)(BARE_KEY_A + k))) { type_ahead(t, (char)('a' + k)); return; }
    for (int k = 0; k < 10; k++)
        if (bare_key_pressed((BareKey)(BARE_KEY_0 + k))) { type_ahead(t, (char)('0' + k)); return; }
    if (bare_key_pressed(BARE_KEY_PERIOD)) type_ahead(t, '.');
}
