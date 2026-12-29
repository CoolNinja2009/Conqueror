/* ui_library.c: the Library view (see ui_library.h). library.c has the data, on its worker: this file only reads a snapshot.
 *
 * A page is a list of rows of different heights (headings, rows of cards, episodes, songs). The rows are made again when the
 * snapshot, the search, the sort or the width changes, and only the rows on the screen are declared. */
#include "ui_library.h"
#include "ui_seeds.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "covergen_ui.h"
#include "db.h"
#include "library.h"
#include "picker.h"
#include "player.h"
#include "ui_openalways.h"
#include "ui_continue.h"
#include "ui_safety.h"
#include "watch.h"
#include "plat/plat.h"
#include "plat/plat_paths.h"
#include "plat/plat_ui.h"

#define PID(name, i) BARE_IDI(name, (uint32_t)(i))
#define IC_LIBRARY 0xE8F1u
#define IC_FILMS   0xE8B2u
#define ELL "\xE2\x80\xA6"
#define DOT "  \xC2\xB7  "
#define CLOUD (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)
#define GAP 14.0f
#define PAD 16.0f

typedef enum RowKind { R_HEAD, R_FILMS, R_CLIPS, R_SERIES, R_ARTISTS, R_ALBUMS, R_EPISODE, R_ALBUM, R_SONG, R_HERO } RowKind;
typedef struct Row {
    RowKind kind;
    int a, n;                           /* cards: the first one and how many. Others: the index in the snapshot */
    const char *text;                   /* R_HEAD */
    float y, h;
} Row;

static struct {
    bool open, sheet, loaded, dirty;
    uint32_t tab, nav;                  /* the tab of the view; it closes when the tab goes or navigates */
    uint32_t version, drives;
    LibSnap *snap;
    LibPage page;
    bool newest;                        /* the sort: newest first, else by name */
    char filter[128];
    bool in;                            /* a series or an artist is open */
    char in_key[LIBNAME_MAX * 2];
    int in_year, in_at;                 /* in_at: its index in this snapshot */
    Row *row;
    int rows, row_cap;
    int *pick[3];                       /* what the cards of the page show: indexes in the snapshot */
    int picks[3];
    float w, h, tall, scroll;           /* of the list in the last frame */
    float back;                         /* the scroll position of the page behind an open series or artist */
    float want_scroll;                  /* -1: none */
    int cols;
    int next;                           /* the episode that Continue plays, -1: none */
    bool next_part;                     /* it has a saved position */
    uint64_t next_revision;
} U = { .want_scroll = -1 };

/* ---- the state -------------------------------------------------------------------------------------------------- */


static void set_page(LibPage p) {
    if (U.page != p || U.in) U.want_scroll = 0;
    U.page = p, U.in = false, U.dirty = true;
    db_set_int("library.page", p);
}

bool ui_library_open(Tab *t, LibPage page) {
    if (!t || picker_active()) return false;
    if (!U.loaded) {
        U.loaded = true;
        int64_t p = db_get_int("library.page", 0);
        U.page = p >= 0 && p < LIB_PAGES ? (LibPage)p : LIB_PAGE_FILMS;
        U.newest = db_get_int("library.sort", 0) == 1;
    }
    if (t == active_tab()) app_show_files();   /* the Editor, the Video editor or Downloads would hide the view */
    ui_clean_close(t);
    ui_games_close(t);
    ui_seeds_close(t);
    ui_safety_close(t);
    ui_disks_close(t);
    U.open = true, U.sheet = false, U.dirty = true;
    U.tab = t->uid, U.nav = t->nav;
    if (page != LIB_PAGE_LAST) set_page(page);
    app_end_edit();
    app.nav_side = false;
    library_open();
    return true;
}

void ui_library_open_folders(Tab *t) { if (ui_library_open(t, LIB_PAGE_LAST)) U.sheet = true; }

static void close_view(void) {
    U.open = U.sheet = false;
    U.filter[0] = 0;
    U.in = false;
}

bool ui_library_on(const Tab *t) { return U.open && t && t->uid == U.tab; }
void ui_library_close(const Tab *t) { if (ui_library_on(t)) close_view(); }
bool ui_library_shown(void) { return ui_library_on(active_tab()); }
bool ui_library_sheet_open(void) { return ui_library_shown() && U.sheet; }

void ui_library_frame(void) {
    if (!U.open) return;
    Tab *t = app_tab_by_uid(U.tab);
    if (!t || t->nav != U.nav) { close_view(); return; }
    uint32_t drives = plat_drive_mask();
    if (drives != U.drives) {           /* a drive came: a folder of the library can be on it */
        if (U.drives) library_open();
        U.drives = drives;
    }
    uint32_t v = library_version();
    if (v == U.version) return;
    U.version = v;
    LibSnap *s = library_take();
    if (s != U.snap) { LibSnap *old = U.snap; U.snap = s; s = old; U.dirty = true; }
    lib_snap_drop(s);
}

void ui_library_quit(void) {
    lib_snap_drop(U.snap);
    free(U.row);
    for (int i = 0; i < countof(U.pick); i++) free(U.pick[i]);
    memset(&U, 0, sizeof U);
}

static void go_in(const char *name, int year) {
    libname_key(name, U.in_key, sizeof U.in_key);
    U.in_year = year;
    U.in = true, U.dirty = true;
    U.back = U.scroll;
    U.want_scroll = 0;
    U.next_revision = UINT64_MAX;
}

static void go_back(void) {
    if (!U.in) { close_view(); return; }
    U.in = false, U.dirty = true;
    U.want_scroll = U.back;
}

/* ---- the rows --------------------------------------------------------------------------------------------------- */

static void add_row(RowKind kind, int a, int n, float h, const char *text) {
    if (U.rows == U.row_cap) {
        int cap = U.row_cap ? U.row_cap * 2 : 256;
        Row *p = realloc(U.row, (size_t)cap * sizeof *p);
        if (!p) return;
        U.row = p, U.row_cap = cap;
    }
    U.row[U.rows++] = (Row){ kind, a, n, text, U.tall, h };
    U.tall += h;
}

static float card_w(void) { return floorf((U.w - 2 * PAD - GAP * (float)(U.cols - 1)) / (float)U.cols); }
static float pic_h(RowKind k) { return k == R_ARTISTS || k == R_ALBUMS ? card_w() : floorf(card_w() * 9 / 16); }

static void add_cards(RowKind kind, int n) {
    for (int i = 0; i < n; i += U.cols) add_row(kind, i, n - i < U.cols ? n - i : U.cols, pic_h(kind) + 54 + GAP, NULL);
}

static int *pick_room(int k, int n) {
    free(U.pick[k]);
    U.picks[k] = 0;
    return U.pick[k] = malloc(((size_t)n + 1) * sizeof(int));
}

static bool match(const char *text) { return !U.filter[0] || u8_contains_ci(text, (int)strlen(text), U.filter, (int)strlen(U.filter)); }

static void pick_items(int k, const LibItem *const *it, const int *newest, int n) {
    int *p = pick_room(k, n);
    for (int i = 0; p && i < n; i++) {
        int at = U.newest && newest ? newest[i] : i;
        if (match(it[at]->title)) p[U.picks[k]++] = at;
    }
}

static void find_open(void) {
    char key[LIBNAME_MAX * 2];
    const LibSnap *s = U.snap;
    int n = U.page == LIB_PAGE_SERIES ? s->series_count : U.page == LIB_PAGE_MUSIC ? s->artist_count : 0;
    for (int i = 0; i < n; i++) {
        libname_key(U.page == LIB_PAGE_SERIES ? s->series[i].title : s->artists[i].name, key, sizeof key);
        if (strcmp(key, U.in_key) || (U.page == LIB_PAGE_SERIES && s->series[i].year != U.in_year)) continue;
        U.in_at = i;
        return;
    }
    U.in = false;                       /* its last file is gone */
}

static const char *season_name(int number, char *buf, int cap) {
    if (!number) return "Specials";
    snprintf(buf, (size_t)cap, "Season %d", number);
    return buf;
}

static void make_rows(void) {
    U.dirty = false;
    U.rows = 0, U.tall = 0;
    const LibSnap *s = U.snap;
    if (!s) return;
    if (U.in) find_open();
    float want = U.page == LIB_PAGE_MUSIC ? 150.0f : 190.0f;
    U.cols = (int)((U.w - 2 * PAD + GAP) / (want + GAP));
    if (U.cols < 1) U.cols = 1;
    if (U.in && U.page == LIB_PAGE_SERIES) {
        const LibSeries *g = &s->series[U.in_at];
        add_row(R_HERO, 0, 0, 70, NULL);
        for (int i = g->first_season; i < g->first_season + g->seasons; i++) {
            add_row(R_HEAD, i, 1, 40, NULL);
            for (int k = 0; k < s->seasons[i].count; k++) add_row(R_EPISODE, s->seasons[i].first + k, 0, 66, NULL);
        }
        U.next_revision = UINT64_MAX;
        return;
    }
    if (U.in) {
        const LibArtist *g = &s->artists[U.in_at];
        add_row(R_HERO, 0, 0, 70, NULL);
        for (int i = g->first_album; i < g->first_album + g->albums; i++) {
            add_row(R_ALBUM, i, 0, 92, NULL);
            for (int k = 0; k < s->albums[i].count; k++) add_row(R_SONG, s->albums[i].first + k, 0, 34, NULL);
        }
        return;
    }
    bool find = U.filter[0] != 0;
    if (U.page == LIB_PAGE_FILMS) {
        pick_items(0, s->films, s->films_new, s->film_count);
        pick_items(1, s->clips, s->clips_new, s->clip_count);
        add_cards(R_FILMS, U.picks[0]);
        if (U.picks[1]) add_row(R_HEAD, 0, 0, 40, "Other videos");
        add_cards(R_CLIPS, U.picks[1]);
    } else if (U.page == LIB_PAGE_SERIES) {
        int *p = pick_room(0, s->series_count);
        for (int i = 0; p && i < s->series_count; i++) {
            int at = U.newest ? s->series_new[i] : i;
            if (match(s->series[at].title)) p[U.picks[0]++] = at;
        }
        add_cards(R_SERIES, U.picks[0]);
        bool first = true;
        for (int i = 0; find && i < s->episode_count; i++) {
            if (!s->episodes[i]->part[0] || !match(s->episodes[i]->part)) continue;
            if (first) add_row(R_HEAD, 0, 0, 40, "Episodes");
            first = false;
            add_row(R_EPISODE, i, 1, 66, NULL);
        }
    } else {
        int *p = pick_room(0, s->artist_count);
        for (int i = 0; p && i < s->artist_count; i++) {
            int at = U.newest ? s->artists_new[i] : i;
            if (match(s->artists[at].name)) p[U.picks[0]++] = at;
        }
        add_cards(R_ARTISTS, U.picks[0]);
        if (!find) return;
        p = pick_room(1, s->album_count);
        for (int i = 0; p && i < s->album_count; i++)
            if (s->albums[i].title[0] && match(s->albums[i].title)) p[U.picks[1]++] = i;
        if (U.picks[1]) add_row(R_HEAD, 0, 0, 40, "Albums");
        add_cards(R_ALBUMS, U.picks[1]);
        bool first = true;
        for (int i = 0; i < s->song_count; i++) {
            if (!match(s->songs[i]->title)) continue;
            if (first) add_row(R_HEAD, 0, 0, 40, "Songs");
            first = false;
            add_row(R_SONG, i, 1, 34, NULL);
        }
    }
}

/* ---- small parts ------------------------------------------------------------------------------------------------ */

static void text(const char *s, float size, BareColor c, bool bold) {
    bare_text(s, .font = app.font, .size = size, .weight = bold ? BARE_SEMIBOLD : 0, .color = c, .nowrap = true, .ellipsis = true,
              .shadow = L.text_shadow);
}

static void film_length(char *out, int cap, int64_t ms) {      /* "1 h 44 min" */
    int min = (int)((ms + 30000) / 60000);
    if (ms <= 0) out[0] = 0;
    else if (min >= 60 && min % 60) snprintf(out, (size_t)cap, "%d h %d min", min / 60, min % 60);
    else if (min >= 60) snprintf(out, (size_t)cap, "%d h", min / 60);
    else snprintf(out, (size_t)cap, "%d min", min < 1 ? 1 : min);
}

static void song_length(char *out, int cap, int64_t ms) {      /* "3:05" */
    int s = (int)((ms + 500) / 1000);
    if (ms <= 0) out[0] = 0;
    else if (s >= 3600) snprintf(out, (size_t)cap, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else snprintf(out, (size_t)cap, "%d:%02d", s / 60, s % 60);
}

/* Puts the parts that are not empty in one line. */
static void join(char *out, size_t cap, const char *a, const char *b, const char *c) {
    const char *part[3] = { a, b, c };
    out[0] = 0;
    for (int i = 0; i < 3; i++) {
        if (!part[i] || !part[i][0]) continue;
        size_t n = strlen(out);
        snprintf(out + n, cap - n, "%s%s", n ? DOT : "", part[i]);
    }
}

static void count_of(char *out, size_t cap, int n, const char *one, const char *many) {
    snprintf(out, cap, "%d %s", n, n == 1 ? one : many);
}

static bool watched(const LibItem *it, WatchInfo *w) {
    static WatchKey k;                  /* only the UI thread */
    size_t n = wcslen(it->path);
    if (n >= WATCH_PATH) return false;
    memcpy(k.path, it->path, (n + 1) * sizeof *k.path);
    k.size = it->size, k.mtime = it->mtime, k.has_id = false;
    if (!watch_find(&k, w)) return false;
    if (w->duration_ms <= 0) w->duration_ms = it->length_ms;
    return watch_has_progress(w);
}

/* "S01E03", "S01E03-E04" */
static void episode_mark(char *out, size_t cap, const LibItem *it) {
    if (it->episode_to > it->episode) snprintf(out, cap, "S%02dE%02d-E%02d", it->season, it->episode, it->episode_to);
    else snprintf(out, cap, "S%02dE%02d", it->season, it->episode);
}

static void picture(const LibItem *it, float w, float h, float radius, uint32_t glyph) {
    float k = bare_pixel_scale();
    BareImage img = !it ? 0 : it->song ? ui_song_picture(it->path, it->size, it->mtime, (it->attrs & CLOUD) != 0, (int)(w * k), (int)(h * k))
                                       : ui_video_picture(it->path, it->size, it->mtime, it->attrs, (int)(w * k), (int)(h * k));
    bare_stack(.width = w, .height = h, .radius = radius, .clip = true, .align = BARE_CENTER, .justify = BARE_CENTER, .color = L.track,
               .passthrough = true) {
        if (img) bare_box(.width = w, .height = h, .image = img, .image_fit = BARE_FIT_COVER);
        else if (it && it->song && h > 40 && (img = covergen_image(it->artist, it->album, it->title, (int)(w * k))) != 0) {   /* no cover known: one from the names */
            bare_box(.width = w, .height = h, .image = img, .image_fit = BARE_FIT_COVER);
        } else ui_icon(glyph, h > 80 ? 28.0f : 18.0f, L.faint);
    }
}

/* The bar of the saved position, or the mark of a watched video, over a picture. */
static void progress(const WatchInfo *w, float pw, float ph) {
    if (w->completed) {
        bare_stack(.position = BARE_ABSOLUTE, .x = pw - 28, .y = 8, .width = 20, .height = 20, .radius = 10, .align = BARE_CENTER,
                   .justify = BARE_CENTER, .color = L.accent, .passthrough = true) ui_icon(IC_CHECK, 11, L.on_accent);
        return;
    }
    float f = watch_fraction(w);
    if (f < 0) return;
    bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = ph - 4, .width = pw, .height = 4, .color = BARE_RGBA(0, 0, 0, 130), .passthrough = true);
    bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = ph - 4, .width = pw * f, .height = 4, .color = L.accent, .passthrough = true);
}

/* ---- cards ------------------------------------------------------------------------------------------------------ */

/* One card. it: the file of its picture. Returns 1 for a click and 2 for its menu. */
static int card(BareId id, const LibItem *it, const char *name, const char *line, uint32_t glyph, bool play, bool square, int index) {
    float w = card_w(), h = square ? w : floorf(w * 9 / 16);
    bool ring = ui_nav_page_ring(id);
    int res = 0;
    WatchInfo wi = { 0 };
    bool seen = play && it && watched(it, &wi);
    char left[48] = "", below[160];
    if (seen && wi.completed) snprintf(left, sizeof left, "Watched");
    else if (seen && watch_fraction(&wi) >= 0) ui_time_left(left, sizeof left, wi.duration_ms - wi.position_ms);
    join(below, sizeof below, seen ? left : line, NULL, NULL);
    bare_column(.id = id, .width = w, .height = h + 54, .radius = L.liquid ? L.r_card : 6.0f, .color = L.card, .border = ring ? 2.0f : 1.0f,
                .border_color = ring ? L.accent : L.card_border, .clip = true,
                .hover = { .color = L.card_hover, .offset = { 0, L.liquid ? -1.5f : 0 } }, .press = { .scale = L.liquid ? 0.985f : 0 },
                .animate = L.ui, .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name, .value = below, .focused = ring, .index = index + 1 }) {
        BareState s = bare_this();
        NavState ns = ui_nav_page(id, s.rect);
        bare_stack(.width = w, .height = h, .align = BARE_CENTER, .justify = BARE_CENTER, .passthrough = true) {
            picture(it, w, h, 0, glyph);
            if (play && (s.hovered || ring))
                bare_stack(.width = 42, .height = 42, .radius = 21, .align = BARE_CENTER, .justify = BARE_CENTER,
                           .color = BARE_RGBA(0, 0, 0, 160), .passthrough = true) ui_icon(IC_PLAY, 17, BARE_RGB(255, 255, 255));
            if (seen) progress(&wi, w, h);
        }
        bare_column(.width = BARE_GROW, .pad = { 9, 12, 0, 12 }, .gap = 2, .passthrough = true) {
            text(name, 13, L.text, true);
            text(below[0] ? below : " ", 11.5f, L.muted, false);
        }
        if (s.clicked || ns.activate) res = 1;
        else if (s.right_clicked || ns.menu) res = 2;
    }
    return res;
}

static void cards(const Row *r) {
    const LibSnap *s = U.snap;
    char a[64], b[64], line[160];
    bare_row(.width = BARE_GROW, .gap = GAP) for (int i = r->a; i < r->a + r->n; i++) {
        if (r->kind == R_FILMS || r->kind == R_CLIPS) {
            const LibItem *it = r->kind == R_FILMS ? s->films[U.pick[0][i]] : s->clips[U.pick[1][i]];
            snprintf(a, sizeof a, it->year ? "%d" : "", it->year);
            film_length(b, sizeof b, it->length_ms);
            join(line, sizeof line, a, b, NULL);
            int hit = card(PID(r->kind == R_FILMS ? "lib_film" : "lib_clip", i), it, it->title, line, IC_VIDEO, true, false, i);
            if (hit == 1) ui_play_checked(it->path);
            else if (hit == 2) ui_ctx_path(it->path, false);
        } else if (r->kind == R_SERIES) {
            const LibSeries *g = &s->series[U.pick[0][i]];
            count_of(a, sizeof a, g->seasons, "season", "seasons");
            count_of(b, sizeof b, g->count, "episode", "episodes");
            join(line, sizeof line, a, b, NULL);
            if (card(PID("lib_series", i), s->episodes[g->first], g->title, line, IC_VIDEO, false, false, i) == 1) go_in(g->title, g->year);
        } else if (r->kind == R_ARTISTS) {
            const LibArtist *g = &s->artists[U.pick[0][i]];
            const LibAlbum *al = &s->albums[g->first_album];
            count_of(a, sizeof a, g->albums - (s->albums[g->first_album + g->albums - 1].title[0] == 0), "album", "albums");
            count_of(b, sizeof b, g->songs, "song", "songs");
            join(line, sizeof line, a[0] == '0' ? "" : a, b, NULL);
            if (card(PID("lib_artist", i), s->songs[al->first], g->name[0] ? g->name : "Unknown artist", line, IC_MUSIC, false, true, i) == 1)
                go_in(g->name, 0);
        } else {
            const LibAlbum *al = &s->albums[U.pick[1][i]];
            if (card(PID("lib_album", i), s->songs[al->first], al->title, al->artist, IC_MUSIC, false, true, i) == 1) go_in(al->artist, 0);
        }
    }
}

/* ---- the page of a series and of an artist ---------------------------------------------------------------------- */

/* The episode to continue: the last one that played, or the one after it when it is watched, or the first. */
static void find_next(void) {
    uint64_t rev = watch_revision();
    if (rev == U.next_revision) return;
    U.next_revision = rev;
    const LibSeries *g = &U.snap->series[U.in_at];
    int64_t last = -1;
    U.next = g->first, U.next_part = false;
    for (int i = g->first; i < g->first + g->count; i++) {
        WatchInfo w;
        if (!watched(U.snap->episodes[i], &w) || w.watched_at <= last) continue;
        last = w.watched_at;
        U.next = !w.completed ? i : i + 1 < g->first + g->count ? i + 1 : g->first;
    }
    WatchInfo w;
    U.next_part = watched(U.snap->episodes[U.next], &w) && !w.completed;
}

static void hero(void) {
    const LibSnap *s = U.snap;
    char a[64], b[64], line[160];
    bare_row(.width = BARE_GROW, .height = 60, .gap = 12, .align = BARE_CENTER) {
        if (ui_icon_button(BARE_ID("lib_back"), IC_BACK, true, U.page == LIB_PAGE_SERIES ? "Back to Series" : "Back to Music").clicked) {
            go_back();
            continue;
        }
        bare_column(.width = BARE_GROW, .gap = 2) {
            if (U.page == LIB_PAGE_SERIES) {
                const LibSeries *g = &s->series[U.in_at];
                count_of(a, sizeof a, g->seasons, "season", "seasons");
                count_of(b, sizeof b, g->count, "episode", "episodes");
                char year[16] = "";
                if (g->year) snprintf(year, sizeof year, "%d", g->year);
                join(line, sizeof line, year, a, b);
                text(g->title, 20, L.text, true);
            } else {
                const LibArtist *g = &s->artists[U.in_at];
                count_of(a, sizeof a, g->albums - (s->albums[g->first_album + g->albums - 1].title[0] == 0), "album", "albums");
                count_of(b, sizeof b, g->songs, "song", "songs");
                join(line, sizeof line, a[0] == '0' ? "" : a, b, NULL);
                text(g->name[0] ? g->name : "Unknown artist", 20, L.text, true);
            }
            text(line, 12, L.muted, false);
        }
        if (U.page == LIB_PAGE_SERIES) {
            find_next();
            const LibItem *it = s->episodes[U.next];
            char mark[32], label[64];
            episode_mark(mark, sizeof mark, it);
            snprintf(label, sizeof label, "%s %s", U.next_part ? "Continue" : "Play", mark);
            if (ui_button(BARE_ID("lib_next"), IC_PLAY, label, true, true).clicked) ui_play_checked(it->path);
        }
    }
}

static void episode_row(const Row *r) {
    const LibItem *it = U.snap->episodes[r->a];
    BareId id = PID("lib_ep", r->a);
    char name[LIBNAME_MAX * 2 + 40], mark[32], len[32], left[48] = "", line[160];
    episode_mark(mark, sizeof mark, it);
    if (r->n) snprintf(name, sizeof name, "%s, %s: %s", it->title, mark, it->part);   /* a search result: with its series */
    else if (it->part[0]) snprintf(name, sizeof name, "%d. %s", it->episode, it->part);
    else snprintf(name, sizeof name, "Episode %d", it->episode);
    film_length(len, sizeof len, it->length_ms);
    WatchInfo w;
    bool seen = watched(it, &w), ring = ui_nav_page_ring(id);
    if (seen && w.completed) snprintf(left, sizeof left, "Watched");
    else if (seen && watch_fraction(&w) >= 0) ui_time_left(left, sizeof left, w.duration_ms - w.position_ms);
    join(line, sizeof line, len, left, NULL);
    bare_row(.id = id, .width = BARE_GROW, .height = 62, .pad = { 4, 12, 4, 6 }, .gap = 12, .align = BARE_CENTER, .radius = L.liquid ? 12.0f : 4.0f,
             .border = 2, .border_color = ring ? L.accent : BARE_CLEAR, .hover = { .color = L.hover }, .animate = L.fast,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name, .value = line, .focused = ring }) {
        BareState s = bare_this();
        NavState ns = ui_nav_page(id, s.rect);
        bare_stack(.width = 90, .height = 50, .radius = 6, .clip = true, .passthrough = true) {
            picture(it, 90, 50, 6, IC_VIDEO);
            if (seen && !w.completed) progress(&w, 90, 50);
        }
        bare_column(.width = BARE_GROW, .gap = 2, .passthrough = true) {
            text(name, L.font, L.text, false);
            text(line[0] ? line : " ", 11.5f, L.muted, false);
        }
        if (seen && w.completed) ui_icon(IC_CHECK, 13, L.accent);
        if (s.hovered || ring) ui_icon(IC_PLAY, 14, L.text);
        if (s.clicked || ns.activate) ui_play_checked(it->path);
        else if (s.right_clicked || ns.menu) ui_ctx_path(it->path, false);
    }
}

/* Plays the songs of an album from one of them, in the order of the album. details: the player opens its sheet "Song details" too. */
static void play_songs(int first, int count, int at, bool details) {
    const wchar_t *paths[500];
    int from = at - first >= 500 ? at - 499 : first, n = 0;
    for (int i = from; i < first + count && n < 500; i++) paths[n++] = U.snap->songs[i]->path;
    if (n < 2 && !details) { ui_play_checked(U.snap->songs[at]->path); return; }
    if (!details && ui_openalways_start(U.snap->songs[at]->path)) return;
    if (player_play_list(paths, n, at - from, details) != PLAYER_STARTED) ui_play_checked(U.snap->songs[at]->path);
}

static void play_song(int at) {
    for (int i = 0; i < U.snap->album_count; i++) {
        const LibAlbum *al = &U.snap->albums[i];
        if (at >= al->first && at < al->first + al->count) { play_songs(al->first, al->count, at, false); return; }
    }
    ui_play_checked(U.snap->songs[at]->path);
}

/* The sheet for song details is a part of Conqueror Player. */
static bool own_player(void) {
    wchar_t exe[1024];
    static uint64_t asked;
    static bool own;
    if (!asked || plat_ticks_ms() - asked > 5000) {
        own = player_preferred() == PLAYER_MPV && player_find_mpv(exe, 1024) && wcsstr(exe, L"ConquerorPlayer") != NULL;
        asked = plat_ticks_ms();
    }
    return own;
}

static void album_row(const Row *r) {
    const LibAlbum *al = &U.snap->albums[r->a];
    const LibItem *it = U.snap->songs[al->first];
    char year[16] = "", n[32], len[32], line[160];
    if (al->year && al->title[0]) snprintf(year, sizeof year, "%d", al->year);
    count_of(n, sizeof n, al->count, "song", "songs");
    film_length(len, sizeof len, al->length_ms);
    join(line, sizeof line, year, n, len);
    const char *title = al->title[0] ? al->title : "Songs without an album";
    bare_row(.width = BARE_GROW, .height = 88, .gap = 14, .align = BARE_CENTER, .pad = { 8, 0, 8, 6 }) {
        picture(it, 72, 72, L.liquid ? 10.0f : 4.0f, IC_MUSIC);
        bare_column(.width = BARE_GROW, .gap = 3) {
            text(title, 15, L.text, true);
            text(line, 12, L.muted, false);
        }
        char name[LIBNAME_MAX + 8];
        snprintf(name, sizeof name, "Play %s", title);
        if (ui_button_named(PID("lib_play", r->a), IC_PLAY, "Play", name, true, false).clicked) play_songs(al->first, al->count, al->first, false);
        snprintf(name, sizeof name, "Get song details of %s", title);
        if (own_player() && ui_button_named(PID("lib_details", r->a), IC_TAG, "Details", name, true, false).clicked) play_songs(al->first, al->count, al->first, true);
    }
}

static void song_row(const Row *r) {
    const LibItem *it = U.snap->songs[r->a];
    BareId id = PID("lib_song", r->a);
    char num[16] = "", len[32];
    if (it->track && !r->n) snprintf(num, sizeof num, "%d", it->track);
    song_length(len, sizeof len, it->length_ms);
    bool ring = ui_nav_page_ring(id);
    /* the artist when it tells something: a song with a guest, and a search result */
    const char *who = r->n || (U.in && strcmp(it->artist, U.snap->artists[U.in_at].name)) ? it->artist : "";
    bare_row(.id = id, .width = BARE_GROW, .height = 32, .pad = { 0, 12, 0, 6 }, .gap = 12, .align = BARE_CENTER, .radius = L.liquid ? 10.0f : 4.0f,
             .border = 2, .border_color = ring ? L.accent : BARE_CLEAR, .hover = { .color = L.hover },
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = it->title, .value = len, .focused = ring }) {
        BareState s = bare_this();
        NavState ns = ui_nav_page(id, s.rect);
        bare_row(.width = 26, .justify = BARE_END, .align = BARE_CENTER, .passthrough = true) {
            if (s.hovered || ring) ui_icon(IC_PLAY, 12, L.text);
            else text(num[0] ? num : " ", 12, L.muted, false);
        }
        bare_row(.width = BARE_GROW, .clip = true, .gap = 10, .align = BARE_CENTER, .passthrough = true) {
            text(it->title, L.font, L.text, false);
            if (who[0]) text(who, 12, L.muted, false);
        }
        text(len, 12, L.muted, false);
        if (s.clicked || ns.activate) play_song(r->a);
        else if (s.right_clicked || ns.menu) ui_ctx_path(it->path, false);
    }
}

/* ---- the frame around the list ----------------------------------------------------------------------------------- */

static void add_folder(const wchar_t *path) {
    switch (library_add_folder(path)) {
    case LIB_ADD_OK: break;
    case LIB_ADD_THERE: app_toast("The library has that folder already."); break;
    case LIB_ADD_FULL: app_toast("The library can have %d folders. Remove one first.", LIB_FOLDERS_MAX); break;
    case LIB_ADD_BAD: app_toast("Choose a folder on this computer or on your network."); break;
    }
}

static void choose_folder(void) {
    static wchar_t path[ADDR_MAX];
    if (picker_one(NULL, true, L"Add a folder to the library", NULL, 0, path, ADDR_MAX)) add_folder(path);
}

/* "Add Videos" and "Add Music": the folders of the user that the library does not have. */
static void known_buttons(bool first_primary) {
    static const struct { PlatKnownFolder id; const char *label; } known[] = { { PLAT_FOLDER_VIDEOS, "Add Videos" }, { PLAT_FOLDER_MUSIC, "Add Music" } };
    static wchar_t *path[2];
    static bool asked;
    if (!asked) { asked = true; for (int i = 0; i < 2; i++) path[i] = plat_known_folder(known[i].id, 0); }
    for (int i = 0; i < 2; i++) {
        if (!path[i] || !path[i][0]) continue;
        bool have = false;
        wchar_t has[LIB_PATH];
        for (int k = 0; k < library_folders() && !have; k++) {
            size_t n = library_folder(k, has, NULL) ? wcslen(has) : 0;
            have = n && !plat_path_ncmp(path[i], has, n) && (!path[i][n] || plat_is_sep(path[i][n]));
        }
        if (!have && ui_button(PID("lib_known", i), i ? IC_MUSIC : IC_VIDEO, known[i].label, true, first_primary).clicked) add_folder(path[i]);
    }
}

static void tab_button(LibPage p, uint32_t glyph, const char *name, int count) {
    bool on = U.page == p;
    char label[64];
    snprintf(label, sizeof label, "%s, %d", name, count);
    bare_row(.id = PID("lib_tab", p), .height = 32, .pad = { 0, 14, 0, 12 }, .gap = 8, .align = BARE_CENTER, .radius = L.liquid ? 10.0f : 4.0f,
             .color = on ? L.accent : BARE_CLEAR, .hover = { .color = on ? L.accent : L.hover }, .animate = L.fast, .focusable = true,
             .a11y = { .role = BARE_ROLE_TAB, .label = label, .selected = on }) {
        BareState s = bare_this();
        if (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE)))) set_page(p);
        ui_icon(glyph, 14, on ? L.on_accent : L.muted);
        bare_text(name, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = on ? L.on_accent : L.text, .nowrap = true);
        if (U.snap) {
            snprintf(label, sizeof label, "%d", count);
            bare_text(label, .font = app.font, .size = 12, .color = on ? L.on_accent : L.muted, .nowrap = true);
        }
    }
}

static void top(void) {
    const LibSnap *s = U.snap;
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .pad = { 8, 10, 4, 14 }) {
        ui_icon(IC_LIBRARY, 18, L.accent);
        bare_row(.width = BARE_GROW, .clip = true) text("Library", 16, L.text, true);
        if (library_folders()) {
            if (ui_button(BARE_ID("lib_folders"), IC_FOLDER, "Folders", true, false).clicked) U.sheet = true;
            if (ui_icon_button(BARE_ID("lib_scan"), IC_REFRESH, !library_status().reading, "Read the folders again (F5)").clicked) library_rescan();
        }
        if (ui_icon_button(BARE_ID("lib_close"), IC_CLOSE, true, "Close").clicked) close_view();
    }
    if (!library_folders()) return;
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .pad = { 2, 14, 8, 14 }) {
        bare_row(.gap = 2, .pad = { 2, 2, 2, 2 }, .radius = L.liquid ? 12.0f : 5.0f, .color = L.field, .border = 1, .border_color = L.hairline,
                 .a11y = { .role = BARE_ROLE_TAB_LIST, .label = "Library" }) {
            tab_button(LIB_PAGE_FILMS, IC_FILMS, "Films", s ? s->film_count + s->clip_count : 0);
            tab_button(LIB_PAGE_SERIES, IC_VIDEO, "Series", s ? s->series_count : 0);
            tab_button(LIB_PAGE_MUSIC, IC_MUSIC, "Music", s ? s->artist_count : 0);
        }
        if (U.in) continue;             /* the page of a series or an artist shows all of it, in its own order */
        BareBox fb = { .padding = 8, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline };
        bare_row(.width = BARE_GROW, .align = BARE_CENTER) {
            BareState f = bare_input(U.filter, sizeof U.filter, .id = BARE_ID("lib_filter"), .style = &fb, .width = BARE_GROW, .caret = L.accent,
                                     .placeholder = "Search the library (Ctrl+F)", .label = "Search the library");
            if (f.changed) U.dirty = true, U.want_scroll = 0;
        }
        if (U.filter[0] && ui_icon_button(BARE_ID("lib_filter_x"), IC_CLOSE, true, "Clear the search").clicked) U.filter[0] = 0, U.dirty = true;
        if (ui_button_named(BARE_ID("lib_sort"), IC_SORT, U.newest ? "Newest first" : "By name", U.newest ? "Sort: newest first" : "Sort: by name",
                            true, false).clicked) {
            U.newest = !U.newest, U.dirty = true, U.want_scroll = 0;
            db_set_int("library.sort", U.newest);
        }
    }
}

/* What the worker does, and the folders that are away. */
static void status(void) {
    LibStatus st = library_status();
    char line[200] = "";
    int away = 0;
    wchar_t p[LIB_PATH];
    for (int i = 0; i < library_folders(); i++) {
        bool a = false;
        if (library_folder(i, p, &a) && a) away++;
    }
    if (st.reading && st.total) snprintf(line, sizeof line, st.total == 1 ? "Reading tags and lengths: %d of %d file" ELL
                                                                        : "Reading tags and lengths: %d of %d files" ELL, st.done, st.total);
    else if (st.reading && !st.loading) snprintf(line, sizeof line, "Looking for new files" ELL);
    else if (away) snprintf(line, sizeof line, away == 1 ? "%d folder isn't connected. Its files come back with it." :
                                                          "%d folders aren't connected. Their files come back with them.", away);
    if (!line[0]) return;
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .pad = { 0, 16, 8, 16 }) {
        ui_icon(st.reading ? IC_REFRESH : IC_INFO, 12, L.muted);
        text(line, 12, L.muted, false);
    }
    if (st.reading && st.total)
        bare_stack(.width = BARE_GROW, .height = 2, .color = L.track)
            bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = U.w * (float)st.done / (float)st.total, .height = 2, .color = L.accent);
}

static void message(uint32_t glyph, const char *title, const char *body, bool buttons) {
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 10, .pad = { 20, 40, 60, 40 }) {
        ui_icon(glyph, 40, L.faint);
        bare_text(title, .font = app.font, .size = 18, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
        if (body) bare_column(.width = 440, .align = BARE_CENTER)
            bare_text(body, .font = app.font, .size = L.font, .color = L.muted, .align = BARE_CENTER, .shadow = L.text_shadow);
        if (buttons) bare_row(.gap = 8, .pad = { 8, 0, 0, 0 }) {
            known_buttons(true);
            if (ui_button(BARE_ID("lib_choose"), IC_FOLDER, "Choose a folder" ELL, true, false).clicked) choose_folder();
        }
    }
}

static void empty_page(void) {
    char line[200];
    if (U.filter[0]) {
        snprintf(line, sizeof line, "No matches for \"%s\"", U.filter);
        message(IC_SEARCH, line, NULL, false);
    } else if (U.page == LIB_PAGE_FILMS) {
        message(IC_FILMS, "No films in your folders", "A film has a year in its name, such as \"Paper Moons (2021).mp4\", or lasts 40 minutes or more.", false);
    } else if (U.page == LIB_PAGE_SERIES) {
        message(IC_VIDEO, "No series in your folders", "An episode has its season and number in its name, such as \"Night Desk S01E02.mkv\".", false);
    } else {
        message(IC_MUSIC, "No music in your folders", "Songs are grouped by the artist and the album in their tags.", false);
    }
}

static void list(void) {
    BareId id = BARE_ID("lib_list");
    if (U.want_scroll >= 0) { bare_scroll_to(id, -1, U.want_scroll, true); U.want_scroll = -1; }
    bare_column(.id = id, .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 12, PAD, 0, PAD },
                .a11y = { .role = BARE_ROLE_LIST, .label = U.page == LIB_PAGE_FILMS ? "Films" : U.page == LIB_PAGE_SERIES ? "Series" : "Music" }) {
        BareState s = bare_this();
        if (s.rect.w > 0 && fabsf(s.rect.w - U.w) > 0.5f) U.w = s.rect.w, U.dirty = true;
        U.h = s.rect.h, U.scroll = s.scroll.y;
        if (U.dirty && U.w > 0) make_rows();
        int lo = 0, hi = U.rows;        /* the first row on the screen */
        while (lo < hi) { int mid = (lo + hi) / 2; if (U.row[mid].y + U.row[mid].h < U.scroll - 200) lo = mid + 1; else hi = mid; }
        if (lo < U.rows && U.row[lo].y > 0) bare_box(.width = 1, .height = U.row[lo].y);
        int i = lo;
        for (; i < U.rows && U.row[i].y < U.scroll + U.h + 200; i++) {
            Row r = U.row[i];           /* a click can make the rows again */
            bare_column(.id = PID("lib_row", i), .width = BARE_GROW, .height = r.h) {
                char buf[32];
                switch (r.kind) {
                case R_HEAD:
                    bare_column(.width = BARE_GROW, .height = r.h, .justify = BARE_END, .pad = { 0, 0, 8, 2 })
                        text(r.n ? season_name(U.snap->seasons[r.a].number, buf, sizeof buf) : r.text, 13, L.muted, true);
                    break;
                case R_HERO: hero(); break;
                case R_EPISODE: episode_row(&r); break;
                case R_ALBUM: album_row(&r); break;
                case R_SONG: song_row(&r); break;
                default: cards(&r); break;
                }
            }
            if (U.dirty) { i++; break; }
        }
        float below = i < U.rows ? U.tall - U.row[i].y : 0;
        bare_box(.width = 1, .height = below + (L.liquid ? 90.0f : 16.0f));    /* Liquid: the dock covers the end */
        ui_nav_reveal(NAV_PAGE + (int)ui_pane, id);
    }
}

static void body(void) {
    top();
    if (!library_folders()) {
        message(IC_LIBRARY, "Your films, series and music in one place",
                "Add the folders that hold them. Conqueror groups the files by their names and tags, and never changes them.", true);
        return;
    }
    status();
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    if (!U.snap || (library_status().loading && !U.snap->count)) { message(IC_REFRESH, "Reading your folders" ELL, NULL, false); return; }
    bool any = U.dirty || U.rows > 0 || U.w <= 0;
    if (any) list();
    else empty_page();
}

void ui_library_view(void) {
    if (!L.liquid) {
        bare_column(.id = BARE_ID("lib_ws"), .width = BARE_GROW, .height = BARE_GROW, .color = L.panel,
                    .a11y = { .role = BARE_ROLE_PANE, .label = "Library" }) body();
        return;
    }
    bare_column(.id = BARE_ID("lib_ws"), .width = BARE_GROW, .height = BARE_GROW, .radius = L.radius, .clip = true, .glass = L.glass_panel,
                .color = L.panel, .border = 1, .border_color = L.panel_edge, .shadow = L.panel_shadow, .animate = L.panel_anim,
                .pad = { 6, 4, 4, 4 }, .a11y = { .role = BARE_ROLE_PANE, .label = "Library" }) body();
}

/* ---- the keys --------------------------------------------------------------------------------------------------- */

bool ui_library_keys(void) {
    if (!ui_library_shown() || U.sheet) return false;
    bool ctrl = bare_key_down(BARE_KEY_CTRL), alt = bare_key_down(BARE_KEY_ALT);
    if (bare_mouse_back() || (alt && bare_key_pressed(BARE_KEY_LEFT))) { go_back(); return true; }
    if (app.menu) return false;
    BareId f = bare_focused();
    if (f == BARE_ID("lib_filter")) {   /* the field has the keys, also Ctrl+Z. Its Esc leaves the field (Bare) */
        if (bare_key_pressed(BARE_KEY_DOWN)) { bare_focus(0); ui_nav_enter(NAV_PAGE + app.pane, 0); return true; }
        return ctrl && bare_key_pressed(BARE_KEY_Z);
    }
    if (f && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE))) return false;   /* a button that Tab reached */
    if (f && (bare_key_pressed(BARE_KEY_UP) || bare_key_pressed(BARE_KEY_DOWN) || bare_key_pressed(BARE_KEY_LEFT) ||
              bare_key_pressed(BARE_KEY_RIGHT)))
        bare_focus(0);                  /* an arrow hands the keys back to the list */
    if (app.nav_side) {
        if (bare_key_pressed(BARE_KEY_ESCAPE)) { app.nav_side = false; return true; }
        return ui_nav_keys(NAV_SIDE);
    }
    if (bare_key_pressed(BARE_KEY_ESCAPE) && !U.in && U.filter[0]) { U.filter[0] = 0, U.dirty = true; return true; }   /* the search first */
    if (bare_key_pressed(BARE_KEY_ESCAPE) || (!ctrl && !alt && U.in && bare_key_pressed(BARE_KEY_BACKSPACE))) { go_back(); return true; }
    if (bare_key_pressed(BARE_KEY_F5)) { library_rescan(); return true; }
    if (ctrl && bare_key_pressed(BARE_KEY_F)) {
        if (U.in) go_back();
        bare_focus(BARE_ID("lib_filter"));
        return true;
    }
    if (ctrl || alt) return false;
    BareId id = BARE_ID("lib_list");
    if (bare_key_pressed(BARE_KEY_HOME)) { bare_scroll_to(id, -1, 0, false); return true; }
    if (bare_key_pressed(BARE_KEY_END)) { bare_scroll_to(id, -1, U.tall + 200, false); return true; }
    if (bare_key_pressed(BARE_KEY_PAGE_DOWN)) { bare_scroll_to(id, -1, U.scroll + U.h * 0.85f, false); return true; }
    if (bare_key_pressed(BARE_KEY_PAGE_UP)) { bare_scroll_to(id, -1, fmaxf(0, U.scroll - U.h * 0.85f), false); return true; }
    return ui_nav_keys(NAV_PAGE + app.pane);
}

/* ---- the folder sheet ------------------------------------------------------------------------------------------- */

void ui_library_sheet(void) {
    if (!ui_library_sheet_open()) return;
    static bool was_down;
    bool down = bare_key_down(BARE_KEY_ESCAPE), close = down && !was_down;
    was_down = down;
    int gone = -1;
    bare_stack(.id = BARE_ID("lib_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Library folders" }, .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110))
        bare_column(.id = BARE_ID("lib_sheet"), .width = 560, .padding = 22, .gap = 10, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1,
                    .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            bare_row(.gap = 10, .align = BARE_CENTER) {
                ui_icon(IC_LIBRARY, 18, L.accent);
                bare_text("Library folders", .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
            }
            bare_text("The library shows the videos and songs in these folders. When you remove a folder here, its files stay.",
                      .font = app.font, .size = L.font, .color = L.muted, .shadow = L.text_shadow);
            int n = library_folders();
            if (n) bare_column(.id = BARE_ID("lib_flist"), .width = BARE_GROW, .height = (float)(n < 7 ? n : 7) * 48, .scroll = BARE_SCROLL_Y,
                               .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline,
                               .a11y = { .role = BARE_ROLE_LIST, .label = "Library folders" })
                for (int i = 0; i < n; i++) {
                    wchar_t p[LIB_PATH];
                    char path[LIB_PATH * 3], name[LIB_PATH * 3 + 16];
                    bool away = false;
                    if (!library_folder(i, p, &away)) break;
                    u8_for_view(path, sizeof path, p);
                    snprintf(name, sizeof name, "Remove %s", path);
                    bare_row(.id = PID("lib_f", i), .width = BARE_GROW, .height = 48, .gap = 10, .align = BARE_CENTER, .pad = { 0, 8, 0, 12 },
                             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = path }) {
                        ui_icon(IC_FOLDER, 15, away ? L.faint : L.muted);
                        bare_column(.width = BARE_GROW, .clip = true, .gap = 1) {      /* the name first: a long path loses its end */
                            char leaf[LIB_PATH * 3];
                            u8_for_view(leaf, sizeof leaf, path_leaf(p));
                            text(leaf[0] ? leaf : path, L.font, away ? L.faint : L.text, false);
                            text(path, 11, L.muted, false);
                        }
                        if (away) text("Not connected", 12, L.muted, false);
                        if (ui_button_named(PID("lib_fx", i), 0, "Remove", name, true, false).clicked) gone = i;
                    }
                }
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                known_buttons(false);
                if (ui_button(BARE_ID("lib_choose2"), IC_FOLDER, "Choose a folder" ELL, true, false).clicked) choose_folder();
                bare_box(.width = BARE_GROW, .height = 1);
                if (ui_button(BARE_ID("lib_sheet_close"), 0, "Close", true, true).clicked) close = true;
            }
        }
    if (gone >= 0) library_remove_folder(gone);
    if (close) U.sheet = false;
}
