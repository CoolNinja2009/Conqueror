/* queue.c: see queue.h.
 *
 * Commands go to mpv without a wait, and each has a reply. While replies are open, the list of mpv can be in the middle of a change,
 * so a playlist event is not read then: after the last reply, the list is read once. */
#include "queue.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bare.h"
#include "covers.h"
#include "kit.h"
#include "libname.h"
#include "opts.h"
#include "store.h"
#include "tagread.h"
#include "taste.h"
#include "ui.h"
#include "ytcover.h"
#include "../plat/plat.h"

#define KEPT L"player-queue.m3u8"
#define KEPT_LAST L"player-queue-last.m3u8"
#define SAVE_AFTER 1.5          /* seconds without a change */
#define MAX_ADD 10000           /* items of one folder */
#define MAX_FILE (16u << 20)

Queue Q = { .l = { .at = -1 }, .mode = PLIST_VIDEOS };

static struct {
    int open;                   /* replies that did not come yet */
    bool stale;                 /* the list of mpv changed while they were open */
    bool fresh;                 /* a new queue: mpv can still add the rest of its folder */
    double fresh_at;
    bool shuffled;              /* the order now is a shuffled one */
    bool again;                 /* shuffled before the tags were known: once more when they are */
    double save_at;             /* 0: nothing to save */
    uint64_t changed_at;        /* file time of the last change */
    bool emptied;               /* the user removed the last item: the next start has no queue */
    bool reopens;               /* the kept queue opens again: it is not the last one */
    int64_t playing;            /* id of the item that plays */
    char *path;                 /* its path */
    PlistKind kind;
    double heard, pos, dur;     /* seconds that it played, and where it is */
    uint64_t tick;
    char how, how_next, end;    /* of the log (PlayEvent): of this song, of the next one when the user chose it, 0: by itself */
    uint64_t began, before;     /* the start of this song, and the song before it */
    bool step;                  /* the user went to a different one: a short play is a skip */
    PlistMode applied;          /* the options of mpv are for this mode */
    double restore_pos;
} S;

/* ---- mpv ---- */

/* mpv has room for about 1,000 answers. Commands above IN_MPV wait here, in their order: a command that is lost would lose a song. */
#define IN_MPV 400
typedef struct Later { struct Later *next; char *arg[4]; } Later;
static struct { Later *first, **last; int in_mpv; } W;

static bool give(const char *const v[4]) {
    const char *args[] = { v[0], v[1], v[2], v[3], NULL };
    int r = M.mpv_command_async(P.mpv, QUEUE_REPLY, args);
    if (r >= 0) W.in_mpv++;
    else if (r != MPV_ERROR_EVENT_QUEUE_FULL && S.open > 0) S.open--;   /* it can never run */
    return r != MPV_ERROR_EVENT_QUEUE_FULL;
}

static void give_more(void) {
    while (W.first && W.in_mpv < IN_MPV) {
        Later *l = W.first;
        if (!give((const char *const *)l->arg)) { bare_wake_in(0.05f); return; }
        W.first = l->next;
        for (int i = 0; i < 4; i++) free(l->arg[i]);
        free(l);
    }
}

static void send(const char *a, const char *b, const char *c, const char *d) {
    const char *v[4] = { a, b, c, d };
    S.open++;
    if (!W.first && W.in_mpv < IN_MPV && give(v)) return;
    Later *l = calloc(1, sizeof *l);
    if (!l) { S.open--; return; }
    for (int i = 0; i < 4 && v[i]; i++) l->arg[i] = _strdup(v[i]);
    if (!W.first) W.last = &W.first;
    *W.last = l;
    W.last = &l->next;
    bare_wake();
}

static void send_index(const char *cmd, int a, int b) {
    char x[16], y[16];
    snprintf(x, sizeof x, "%d", a);
    snprintf(y, sizeof y, "%d", b);
    send(cmd, x, b < 0 ? NULL : y, NULL);
}

static void option(const char *name, const char *value) {
    if (!opts_saved(name)) M.mpv_set_property_string(P.mpv, name, value);   /* the user's own choice stays */
}

static void changed(void) {
    if (Q.l.n) S.emptied = false;
    Q.changes++;
    S.changed_at = plat_time_now();
    S.save_at = bare_time() + SAVE_AFTER;
    bare_wake_in((float)SAVE_AFTER + 0.05f);
}

int queue_find(int64_t id) {
    static int near;   /* answers come in the order of the list */
    if (!id) return -1;
    for (int k = 0; k < Q.l.n; k++) {
        int i = (near + k) % Q.l.n;
        if (Q.l.v[i].id == id) { near = i; return i; }
    }
    return -1;
}

const PlistItem *queue_now(void) { return Q.l.at >= 0 && Q.l.at < Q.l.n ? &Q.l.v[Q.l.at] : NULL; }

void queue_drop_id(char *title) {
    char id[YT_ID];
    size_t n = strlen(title);
    if (n <= 13 || !ytcover_id(title, id)) return;
    n -= 13;
    while (n && title[n - 1] == ' ') n--;
    if (n) title[n] = 0;
}

void queue_title(const PlistItem *it, char *out, size_t cap) {
    if (it->title[0]) snprintf(out, cap, "%s", it->title);
    else { plist_name(it->path, false, out, cap); queue_drop_id(out); }
}

/* ---- the mode ---- */

static struct { bool on; char *before; } H;   /* the sleep timer holds the player at the end of the item */

void queue_hold_end(bool on) {
    if (H.on == on) return;
    H.on = on;
    if (on) {
        H.before = M.mpv_get_property_string(P.mpv, "keep-open");
        M.mpv_set_property_string(P.mpv, "keep-open", "always");
    } else {
        bool own = opts_saved("keep-open");   /* the choice of the user comes back; else the mode decides, which can be a new one */
        M.mpv_set_property_string(P.mpv, "keep-open", own && H.before ? H.before : Q.mode == PLIST_MUSIC ? "yes" : "always");
        M.mpv_free(H.before);
        H.before = NULL;
    }
}

static void apply_mode(void) {
    Q.mode = plist_mode(&Q.l, Q.choice);
    if (S.applied == Q.mode) return;
    S.applied = Q.mode;
    bool music = Q.mode == PLIST_MUSIC;
    if (!H.on) option("keep-open", music ? "yes" : "always");   /* always: "Up next" counts down on the last picture */
    option("prefetch-playlist", music ? "yes" : "no");
    option("gapless-audio", "weak");
}

/* ---- the order ---- */

static void reorder(const int *want) {
    PlistStep *steps = malloc(sizeof *steps * (size_t)(Q.l.n ? Q.l.n : 1));
    int n = steps ? plist_steps(want, Q.l.n, steps) : 0;
    for (int i = 0; i < n; i++) {   /* each step goes to a lower place, so the index of mpv is the same */
        plist_move(&Q.l, steps[i].from, steps[i].to);
        send_index("playlist-move", steps[i].from, steps[i].to);
    }
    free(steps);
    if (n > 0) changed();
}

/* rest: only the items after the one that plays. Else it goes to the start, and all the others follow. */
static void shuffle_now(bool rest) {
    int n = Q.l.n, at = Q.l.at, head = 0;
    if (n < 2) return;
    int *want = malloc(sizeof *want * (size_t)n * 3);
    ShuffleSong *songs = calloc((size_t)n, sizeof *songs);
    char (*albums)[LIBNAME_MAX * 2] = calloc((size_t)n, sizeof *albums);
    if (!want || !songs || !albums) { free(want); free(songs); free(albums); return; }
    Taste *taste = NULL;
    PlatDate date = { 0 };
    if (Q.shuffle == SHUFFLE_SMART && pref_int("shuffle-learn", 0)) {
        int events;
        const PlayEvent *log = plays_log_read(&events);
        taste = taste_build(log, events, plat_time_now());
        plat_time_to_local(plat_time_now(), &date);
    }
    int *from = want + n, *out = from + n, m = 0, next = at + 1;
    while (next > 0 && next < n && Q.l.v[next].next) next++;
    if (rest) for (int i = 0; i < at; i++) want[head++] = i;
    int first = at >= 0 ? 0 : -1;
    for (int k = at < 0 ? 0 : -1; k < n; k++) {   /* the item that plays, then the free ones */
        int i = k < 0 ? at : k;
        if (k >= 0 && (k == at || (k > at && k < next && at >= 0) || (rest && k < at))) continue;
        const PlistItem *it = &Q.l.v[i];
        Plays p = plays_of(it->path);
        size_t dir = strlen(it->path) - strlen(kit_base_name(it->path));
        if (it->album[0])
            snprintf(albums[m], sizeof albums[0], "%s/%s", it->album, it->album_artist[0] ? it->album_artist : it->artist);
        else if (dir && Q.shuffle == SHUFFLE_ALBUMS)   /* no tag: a folder is an album */
            snprintf(albums[m], sizeof albums[0], "%.*s", (int)(dir < 300 ? dir : 300), it->path + (dir < 300 ? 0 : dir - 300));
        songs[m] = (ShuffleSong){ .artist = it->artist, .album = albums[m], .title = it->title, .genre = it->genre, .year = it->year,
                                  .disc = it->disc, .track = it->track, .length = it->length, .bpm = it->bpm, .hours = p.hours,
                                  .plays = p.plays, .skips = p.skips, .rating = it->rating };
        if (taste) {
            ShuffleSong *s = &songs[m];
            s->key = plays_hash(it->path);
            TasteOf t = taste_of(taste, s->key, date.hour);
            s->has_like = true;
            s->like = t.like;
            s->hour_fit = t.hour_fit;
            s->surprise = t.surprise && (t.known || p.hours < 0 || p.hours > 180 * 24);   /* a play can be older than the log */
            memcpy(s->after, t.after, sizeof s->after);
            memcpy(s->after_cost, t.after_cost, sizeof s->after_cost);
        }
        from[m++] = i;
    }
    shuffle_order(Q.shuffle, songs, m, first, plat_perf_counter(), out);
    int k = 0;
    if (first == 0) {
        want[head++] = from[out[k++]];
        for (int i = at + 1; i < next; i++) want[head++] = i;   /* "Play next" keeps its place */
    }
    for (; k < m; k++) want[head++] = from[out[k]];
    if (head == n) reorder(want);
    S.shuffled = true;
    S.again = tagread_left() > 0;
    taste_free(taste);
    free(want);
    free(songs);
    free(albums);
}

static void unshuffle(void) {
    int *want = malloc(sizeof *want * (size_t)(Q.l.n ? Q.l.n : 1));
    if (!want) return;
    plist_unshuffled(&Q.l, want);
    reorder(want);
    free(want);
    S.shuffled = S.again = false;
}

/* The order follows the mode and the choice. */
static void check_order(void) {
    bool want = Q.mode == PLIST_MUSIC && Q.shuffle != SHUFFLE_OFF;
    if (want && !S.shuffled && Q.l.n > 1) shuffle_now(false);
    else if (!want && S.shuffled) unshuffle();
}

/* ---- the item that plays ---- */

static void log_play(void) {
    PlatDate d = { 0 };
    PlayEvent e = { .start = S.began, .song = plays_hash(S.path), .before = S.before, .heard = (int)fmin(S.heard, S.dur), .length = (int)ceil(S.dur),
                    .how = S.how, .end = S.end };
    /* no call of this file ended it: the end, a crossfade before the end, or a key of mpv */
    if (!e.end) e.end = S.pos >= S.dur - 20 || S.heard >= S.dur * 0.8 ? 'e' : 'n';
    if (plat_time_to_local(S.began, &d)) e.hour = d.hour;
    plays_log(&e);
    S.before = e.song;
}

static void leave(void) {
    if (S.path && S.kind == PLIST_SONG && S.dur > 0 && S.heard > 0 && Q.mode == PLIST_MUSIC) log_play();
    S.end = 0;
    if (S.path && S.kind == PLIST_SONG && S.dur > 0) {
        bool full = S.heard >= 30 || S.heard >= S.dur / 2;
        if (full || S.step) plays_note(S.path, !full);
    } else if (S.path && S.kind != PLIST_SONG && S.dur > 60) plays_part(S.path, S.pos / S.dur);
    free(S.path);
    S.path = NULL;
    S.playing = 0;
    S.heard = S.pos = S.dur = 0;
    S.step = false;
}

static void check_playing(void) {
    const PlistItem *it = queue_now();
    int64_t id = it ? it->id : 0;
    if (!it || !id || id == S.playing) return;
    leave();
    S.playing = id;
    S.path = _strdup(it->path);
    S.kind = it->kind;
    S.began = plat_time_now();
    S.how = S.how_next ? S.how_next : it->next ? 'h' : S.shuffled ? 's' : 'o';
    S.how_next = 0;
    Q.l.v[Q.l.at].next = false;
    changed();
}

/* ---- the list of mpv ---- */

static const mpv_node *get(const mpv_node *map, const char *key) {
    if (map->format != MPV_FORMAT_NODE_MAP) return NULL;
    for (int i = 0; i < map->u.list->num; i++)
        if (!strcmp(map->u.list->keys[i], key)) return &map->u.list->values[i];
    return NULL;
}

typedef struct Known { int64_t id; int index; } Known;
static int by_id(const void *a, const void *b) {
    int64_t x = ((const Known *)a)->id, y = ((const Known *)b)->id;
    return x < y ? -1 : x > y;
}

static void sync(const mpv_node *node) {
    int n = node->format == MPV_FORMAT_NODE_ARRAY ? node->u.list->num : 0, old = Q.l.n, at = -1, added = 0;
    PlistItem *v = calloc((size_t)n + 1, sizeof *v);
    Known *known = malloc(sizeof *known * (size_t)(old + 1));
    if (!v || !known) { free(v); free(known); return; }
    int nk = 0, wait = 0;   /* wait: the first item without an id that is not taken */
    for (int i = 0; i < old; i++)
        if (Q.l.v[i].id) known[nk++] = (Known){ Q.l.v[i].id, i };
    qsort(known, (size_t)nk, sizeof *known, by_id);
    bool same = n == old;
    for (int i = 0; i < n; i++) {
        const mpv_node *e = &node->u.list->values[i], *f = get(e, "filename"), *idn = get(e, "id"), *cur = get(e, "current"), *t = get(e, "title");
        const char *file = f && f->format == MPV_FORMAT_STRING ? f->u.string : "";
        int64_t id = idn && idn->format == MPV_FORMAT_INT64 ? idn->u.int64 : i + 1;
        if (cur && cur->format == MPV_FORMAT_FLAG && cur->u.flag) at = i;
        Known key = { id, 0 }, *k = nk ? bsearch(&key, known, (size_t)nk, sizeof key, by_id) : NULL;
        int from = k ? k->index : -1;
        if (from < 0) {
            for (int j = wait; j < old && from < 0; j++)
                if (!Q.l.v[j].id && Q.l.v[j].path && !strcmp(Q.l.v[j].path, file)) from = j;
            while (wait < old && (Q.l.v[wait].id || !Q.l.v[wait].path || wait == from)) wait++;
        }
        if (from != i) same = false;
        if (from >= 0 && Q.l.v[from].path) {
            v[i] = Q.l.v[from];
            memset(&Q.l.v[from], 0, sizeof Q.l.v[from]);
            v[i].id = id;
        } else {
            PList one = { .at = -1 };
            PlistItem *it = plist_insert(&one, 0, file);
            if (!it) continue;
            if (t && t->format == MPV_FORMAT_STRING) plist_set(&it->title, t->u.string);
            it->id = id;
            it->order = NAN;
            v[i] = *it;
            free(one.v);
            added++;
        }
    }
    for (int i = 0; i < old; i++)   /* what is left went away */
        if (Q.l.v[i].path) { PList one = { &Q.l.v[i], 1, 1, -1 }; plist_remove(&one, 0); }
    free(Q.l.v);
    free(known);
    int keep = 0;
    for (int i = 0; i < n; i++)
        if (v[i].path) { if (i == at) at = keep; v[keep++] = v[i]; }
    Q.l = (PList){ v, keep, n + 1, at };
    /* the place without shuffle of new items: after the item before them */
    double top = -1;
    for (int i = 0; i < keep; i++) if (!isnan(v[i].order)) top = fmax(top, v[i].order);
    for (int i = 0; i < keep; i++) if (isnan(v[i].order)) v[i].order = S.shuffled ? ++top : i ? v[i - 1].order + 1e-6 : -1;
    if (!S.shuffled) plist_number(&Q.l);
    /* the tags: from the item that plays, then around */
    for (int k = 0; k < keep; k++) {
        PlistItem *it = &v[((at < 0 ? 0 : at) + k) % keep];
        if (it->asked) continue;
        it->asked = true;
        if (strstr(it->path, "://")) { it->read = true; continue; }   /* a stream has no tags to wait for */
        tagread_add(it->id, it->path, it->kind);
    }
    apply_mode();
    if (added > 0 && S.fresh && S.shuffled && bare_time() - S.fresh_at < 10) S.shuffled = false;   /* the rest of the folder came */
    check_order();
    if (!same) changed();
    check_playing();
}

static void sync_now(void) {
    mpv_node n;
    S.stale = false;
    if (M.mpv_get_property(P.mpv, "playlist", MPV_FORMAT_NODE, &n) < 0) return;
    sync(&n);
    M.mpv_free_node_contents(&n);
}

void queue_event(const mpv_event *e) {
    if (e->event_id == MPV_EVENT_COMMAND_REPLY) {
        if (e->reply_userdata != QUEUE_REPLY) return;
        if (S.open > 0) S.open--;
        if (W.in_mpv > 0) W.in_mpv--;
        give_more();
        if (!S.open) sync_now();
    } else {
        const mpv_event_property *p = e->data;
        if (S.open) S.stale = true;
        else if (p->format == MPV_FORMAT_NODE) sync(p->data);
    }
}

/* ---- the files of the queue ---- */

static bool kept_file(const wchar_t *name, wchar_t *out) { return opts_state_file(name, out); }

static void save(void) {
    S.save_at = 0;
    wchar_t file[PLAT_PATH_MAX];
    if (store_is_private() || (!Q.l.n && !S.emptied) || store_cleared_after(S.changed_at) || !kept_file(KEPT, file)) return;
    PlistFile x = { .index = Q.l.at, .pos = P.eof || P.pos < 5 ? 0 : P.pos, .mode = Q.choice, .repeat = Q.repeat, .shuffle = S.shuffled ? Q.shuffle : 0 };
    size_t n = 0;
    char *text = Q.l.n ? plist_write(&Q.l, NULL, &x, &n) : NULL;
    if (text || !Q.l.n) store_write_queue(file, text, n, S.emptied);
    free(text);
}

/* The queue of the last start becomes the "last queue" when a different one takes its place. */
static void keep_last(void) {
    wchar_t file[PLAT_PATH_MAX], last[PLAT_PATH_MAX];
    if (store_is_private() || S.reopens) return;
    save();
    if (kept_file(KEPT, file) && kept_file(KEPT_LAST, last) && plat_attrs(file) != PLAT_ATTR_INVALID) plat_move(file, last, PLAT_MOVE_REPLACE);
}

/* The folder of a file, without a separator at its end. */
static void folder_of(const char *path, char *out, size_t cap) {
    size_t n = (size_t)(kit_base_name(path) - path);
    while (n > 1 && (path[n - 1] == '/' || path[n - 1] == PLAT_SEPC)) n--;
    snprintf(out, cap, "%.*s", (int)n, path);
}

static bool is_list(const char *path) {
    const char *dot = strrchr(path, '.');
    return dot && (!_stricmp(dot, ".m3u") || !_stricmp(dot, ".m3u8")) && !strstr(path, "://");
}

static bool read_list(const char *path, PList *l, PlistFile *x) {
    wchar_t *w = malloc(sizeof *w * PLAT_LONG_PATH_MAX), *full = malloc(sizeof *w * PLAT_LONG_PATH_MAX);
    char *text = NULL, *u8 = malloc(PLAT_LONG_PATH_MAX * 3);
    size_t n = 0;
    bool ok = false;
    if (w && full && u8 && plat_utf8_to_utf16(path, -1, w, PLAT_LONG_PATH_MAX) > 0 && plat_full_path(w, full, PLAT_LONG_PATH_MAX) > 0 &&
        plat_utf16_to_utf8(full, -1, u8, PLAT_LONG_PATH_MAX * 3) > 0)
        text = store_read(full, MAX_FILE, &n);
    if (text && !plist_m3u_is_stream(text, n)) {
        char *folder = malloc(strlen(u8) + 1);
        if (folder) {
            folder_of(u8, folder, strlen(u8) + 1);
            ok = plist_read(l, text, n, folder, x) > 0;
        }
        free(folder);
    }
    free(text);
    free(w);
    free(full);
    free(u8);
    return ok;
}

/* ---- folders ---- */

typedef struct Name { char *path; bool folder; uint8_t *key; int nkey; } Name;

static int by_name(const void *a, const void *b) {
    const Name *x = a, *y = b;
    if (x->folder != y->folder) return x->folder ? 1 : -1;   /* the files of a folder come before its folders */
    int both = x->nkey < y->nkey ? x->nkey : y->nkey, c = both ? memcmp(x->key, y->key, (size_t)both) : 0;
    return c ? c : x->nkey - y->nkey;
}

/* The songs and videos below a folder, in the order of their names. */
static void add_folder(PList *l, const wchar_t *dir, int depth) {
    PlatDir *d = depth < 6 ? plat_dir_open(dir, 0) : NULL;
    if (!d) return;
    Name *v = NULL;
    int n = 0, cap = 0;
    PlatDirEntry e;
    wchar_t *full = malloc(sizeof *full * PLAT_LONG_PATH_MAX);
    char *u8 = malloc(PLAT_LONG_PATH_MAX * 3);
    while (full && u8 && l->n + n < MAX_ADD && plat_dir_next(d, &e)) {
        bool folder = (e.attrs & PLAT_ATTR_DIRECTORY) != 0;
        if (e.name[0] == L'.' || (e.attrs & (PLAT_ATTR_HIDDEN | PLAT_ATTR_SYSTEM)) || (folder && (e.attrs & PLAT_ATTR_REPARSE_POINT))) continue;
        size_t dn = wcslen(dir);
        int w = swprintf(full, PLAT_LONG_PATH_MAX, dn && plat_is_sep(dir[dn - 1]) ? L"%ls%ls" : L"%ls" PLAT_SEPW L"%ls", dir, e.name);
        if (w < 0 || plat_utf16_to_utf8(full, -1, u8, PLAT_LONG_PATH_MAX * 3) <= 0 || (!folder && plist_kind(u8) == PLIST_OTHER)) continue;
        if (n == cap) {
            Name *more = realloc(v, sizeof *v * (size_t)(cap = cap ? cap * 2 : 64));
            if (!more) break;
            v = more;
        }
        v[n].path = _strdup(u8);
        v[n].folder = folder;
        int len = (int)wcslen(e.name), need = plat_sort_key(e.name, len, NULL, 0);
        v[n].key = need > 0 ? malloc((size_t)need) : NULL;
        v[n].nkey = v[n].key ? plat_sort_key(e.name, len, v[n].key, need) : 0;
        if (v[n].path) n++;
        else free(v[n].key);
    }
    plat_dir_close(d);
    if (n) qsort(v, (size_t)n, sizeof *v, by_name);
    for (int i = 0; i < n; i++) {
        if (!v[i].folder) plist_insert(l, l->n, v[i].path);
        else if (full && plat_utf8_to_utf16(v[i].path, -1, full, PLAT_LONG_PATH_MAX) > 0) add_folder(l, full, depth + 1);
        free(v[i].path);
        free(v[i].key);
    }
    free(v);
    free(full);
    free(u8);
}

/* A file, the files of a folder, or the items of a playlist file. True for a playlist file. */
static bool add_path(PList *l, const char *path, PlistFile *x) {
    if (is_list(path) && read_list(path, l, x)) return true;
    wchar_t *w = strstr(path, "://") ? NULL : malloc(sizeof *w * PLAT_LONG_PATH_MAX);
    uint32_t a = w && plat_utf8_to_utf16(path, -1, w, PLAT_LONG_PATH_MAX) > 0 ? plat_attrs(w) : PLAT_ATTR_INVALID;
    if (a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY)) add_folder(l, w, 0);
    else plist_insert(l, l->n, path);
    free(w);
    return false;
}

/* ---- the actions ---- */

/* Takes l: it becomes the queue, and the item at index plays. KEEP: mpv stays paused or not, as it is. */
typedef enum Start { WAIT, GO, KEEP } Start;
static void take(PList *l, int index, double pos, Start start) {
    S.end = 'p';
    S.how_next = 0;
    leave();
    keep_last();
    tagread_clear();
    plist_free(&Q.l);
    Q.l = *l;
    *l = (PList){ .at = -1 };
    if (index < 0 || index >= Q.l.n) index = 0;
    Q.l.at = index;
    S.fresh = true;
    S.fresh_at = bare_time();
    S.shuffled = S.again = false;
    apply_mode();
    M.mpv_set_property_string(P.mpv, "autocreate-playlist", Q.l.n == 1 ? "same" : "no");   /* one file: the rest of its folder too */
    if (pos > 0) {
        snprintf(P.start, sizeof P.start, "%.3f", pos);   /* for this file only (ui_file_loaded) */
        M.mpv_set_property_string(P.mpv, "start", P.start);
    }
    if (start != KEEP) mpv_set_flag("pause", start == WAIT);
    send("loadfile", Q.l.v[index].path, "replace", NULL);
    for (int i = index + 1; i < Q.l.n; i++) send("loadfile", Q.l.v[i].path, "append", NULL);
    for (int i = 0; i < index; i++) {
        char at[16];
        snprintf(at, sizeof at, "%d", i);
        send("loadfile", Q.l.v[i].path, "insert-at", at);
    }
    changed();
}

static void open_files(const char *const *paths, int n, int index, Start start) {
    PList l = { .at = -1 };
    PlistFile x = { .index = -1 };
    int lists = 0;
    for (int i = 0; i < n; i++)
        if (add_path(&l, paths[i], &x)) lists++;
    if (!l.n) { kit_say("Nothing to play there."); return; }
    bool one = lists == 1 && n == 1, hand = !lists && (index >= 0 || l.n == 1);
    if (one) index = x.index;
    if (Q.choice != PLIST_AUTO) Q.choice = PLIST_AUTO;   /* a new queue: look at its files again */
    if (one && x.mode != PLIST_AUTO) Q.choice = x.mode;
    /* with shuffle and no first song, a list starts with any of its songs */
    bool music = plist_mode(&l, Q.choice) == PLIST_MUSIC;
    if (index < 0) index = one && music && Q.shuffle != SHUFFLE_OFF && l.n > 1 ? (int)(plat_perf_counter() % (uint64_t)l.n) : 0;
    take(&l, index, 0, start);
    if (hand) S.how_next = 'h';
}

void queue_open(const char *const *paths, int n, int index) { open_files(paths, n, index, GO); }

void queue_add(const char *const *paths, int n, bool next, int at) {
    if (!Q.l.n) { queue_open(paths, n, 0); return; }
    PList l = { .at = -1 };
    PlistFile x = { .index = -1 };
    for (int i = 0; i < n; i++) add_path(&l, paths[i], &x);
    bool end;
    int place = next ? plist_next_place(&Q.l) : at >= 0 && at < Q.l.n ? at : Q.l.n, added = 0;
    for (int i = 0; i < l.n; i++) {
        end = place + added == Q.l.n;
        PlistItem *it = plist_insert(&Q.l, place + added, l.v[i].path);
        if (!it) break;
        plist_set(&it->title, l.v[i].title);
        plist_set(&it->artist, l.v[i].artist);
        it->length = l.v[i].length;
        it->next = next;
        char s[16];
        snprintf(s, sizeof s, "%d", place + added++);
        send("loadfile", it->path, end ? "append" : "insert-at", end ? NULL : s);
    }
    char count[48], text[96];
    bool music = plist_mode(&l, PLIST_AUTO) == PLIST_MUSIC;
    kit_count(count, sizeof count, added, music ? "song" : "video", music ? "songs" : "videos");
    snprintf(text, sizeof text, next ? "%s will play next." : "%s added.", count);
    if (added) kit_say(text);
    S.fresh = false;
    plist_free(&l);
    changed();
}

void queue_play(int i) {
    if (i < 0 || i >= Q.l.n) return;
    if (i == Q.l.at) { mpv_cmd("seek", "0", "absolute"); mpv_set_flag("pause", false); return; }
    S.step = true;
    S.end = 'p';
    S.how_next = 'h';
    const PlistItem *it = &Q.l.v[i];
    if (it->kind == PLIST_VIDEO && it->length > 60) {   /* a video that did not end goes on where it was */
        Plays p = plays_of(it->path);
        if (p.part > 0.03) {
            snprintf(P.start, sizeof P.start, "%.3f", fmax(p.part * it->length - 3, 0));
            M.mpv_set_property_string(P.mpv, "start", P.start);
        }
    }
    send_index("playlist-play-index", i, -1);
    mpv_set_flag("pause", false);
}

void queue_play_next(int i) {
    if (i < 0 || i >= Q.l.n || i == Q.l.at) return;
    int64_t id = Q.l.v[i].id;
    int place = plist_next_place(&Q.l);
    Q.l.v[i].next = true;
    queue_move(i, i < place ? place - 1 : place);
    int now = queue_find(id);
    if (now >= 0) Q.l.v[now].next = true;
}

void queue_remove(int i) {
    if (i < 0 || i >= Q.l.n) return;
    if (i == Q.l.at) { S.step = true; S.end = 'x'; }
    plist_remove(&Q.l, i);
    if (!Q.l.n) S.emptied = true;
    send_index("playlist-remove", i, -1);
    changed();
}

void queue_move(int from, int to) {
    if (from < 0 || from >= Q.l.n || to < 0 || to >= Q.l.n || from == to) return;
    plist_move(&Q.l, from, to);
    if (!S.shuffled) plist_number(&Q.l);
    S.again = false;
    /* mpv puts the entry before the one that is at the second index now */
    send_index("playlist-move", from, to > from ? to + 1 : to);
    changed();
}

void queue_clear(void) {
    bool had = Q.l.n > 0;
    for (int i = Q.l.n - 1; i >= 0; i--)
        if (i != Q.l.at) plist_remove(&Q.l, i);
    send("playlist-clear", NULL, NULL, NULL);   /* keeps the one that plays */
    if (Q.l.at < 0) { send("stop", NULL, NULL, NULL); plist_free(&Q.l); }
    if (had && !Q.l.n) S.emptied = true;
    changed();
}

int queue_next_index(void) {
    if (Q.l.at < 0 || !Q.l.n) return -1;
    if (Q.mode == PLIST_VIDEOS) {
        int i = plist_episode(&Q.l, Q.l.at, 1);
        if (i >= 0) return i;
    } else if (Q.l.at + 1 < Q.l.n) return Q.l.at + 1;
    return Q.repeat == PLIST_REPEAT_ALL && Q.l.n > 1 ? 0 : -1;
}

void queue_step(int dir) {
    if (dir < 0 && Q.mode == PLIST_MUSIC && P.pos > 3) { mpv_cmd("seek", "0", "absolute"); return; }
    int i = dir > 0 ? queue_next_index() : Q.mode == PLIST_VIDEOS ? plist_episode(&Q.l, Q.l.at, -1) : Q.l.at - 1;
    if (i < 0 && dir < 0 && Q.repeat == PLIST_REPEAT_ALL && Q.l.n > 1) i = Q.l.n - 1;
    if (i < 0) { if (dir < 0) mpv_cmd("seek", "0", "absolute"); return; }
    S.step = dir > 0;
    S.end = dir > 0 ? 'n' : 'q';   /* a step back tells nothing about this song */
    if (dir < 0) S.how_next = 'h';
    send_index("playlist-play-index", i, -1);
    mpv_set_flag("pause", false);
}

/* ---- sort ---- */

static int sort_by;
static const int *sort_year;   /* the year of the album of each item: one year for all its songs, or they do not stay together */
static int cmp_item(const void *a, const void *b) {
    const PlistItem *x = &Q.l.v[*(const int *)a], *y = &Q.l.v[*(const int *)b];
    int c = 0;
    char p[300], q[300];
    if (sort_by == 0 || sort_by == 2) {
        const char *ax = x->album_artist[0] ? x->album_artist : x->artist, *ay = y->album_artist[0] ? y->album_artist : y->artist;
        c = _stricmp(ax, ay);
        if (!c && sort_year) c = sort_year[*(const int *)a] - sort_year[*(const int *)b];
        if (!c) c = _stricmp(x->album, y->album);
        if (!c && x->disc != y->disc) c = x->disc < y->disc ? -1 : 1;
        if (!c && x->track != y->track) c = x->track < y->track ? -1 : 1;
    } else if (sort_by == 1) {
        queue_title(x, p, sizeof p);
        queue_title(y, q, sizeof q);
        c = _stricmp(p, q);
    }
    if (!c && sort_by == 3) c = _stricmp(kit_base_name(x->path), kit_base_name(y->path));
    return c ? c : *(const int *)a - *(const int *)b;
}

void queue_sort(int by) {
    int *want = malloc(sizeof *want * (size_t)(Q.l.n ? Q.l.n : 1));
    if (!want) return;
    for (int i = 0; i < Q.l.n; i++) want[i] = i;
    sort_by = by;
    sort_year = NULL;
    int *year = by == 0 || by == 2 ? calloc((size_t)(Q.l.n ? Q.l.n : 1), sizeof *year) : NULL;
    if (year) {
        qsort(want, (size_t)Q.l.n, sizeof *want, cmp_item);
        for (int i = 0, end; i < Q.l.n; i = end) {
            const PlistItem *x = &Q.l.v[want[i]];
            const char *who = x->album_artist[0] ? x->album_artist : x->artist;
            int y = 0;
            for (end = i; end < Q.l.n; end++) {
                const PlistItem *e = &Q.l.v[want[end]];
                if (_stricmp(e->album, x->album) || _stricmp(e->album_artist[0] ? e->album_artist : e->artist, who)) break;
                if (e->year && (!y || e->year < y)) y = e->year;
            }
            for (int k = i; k < end; k++) year[want[k]] = y;
        }
        sort_year = year;
    }
    qsort(want, (size_t)Q.l.n, sizeof *want, cmp_item);
    sort_year = NULL;
    free(year);
    if (Q.shuffle != SHUFFLE_OFF) { Q.shuffle = SHUFFLE_OFF; pref_set_int("shuffle", 0); }
    S.shuffled = S.again = false;
    reorder(want);
    plist_number(&Q.l);
    changed();
    free(want);
}

/* ---- shuffle, repeat, mode ---- */

void queue_set_shuffle(ShuffleKind k) {
    Q.shuffle = k;
    pref_set_int("shuffle", (int)k);
    if (k != SHUFFLE_OFF) pref_set_int("shuffle-kind", (int)k);
    if (k != SHUFFLE_OFF && S.shuffled) shuffle_now(false);   /* a different kind, or a new order */
    else check_order();
    changed();
}

ShuffleKind queue_shuffle_kind(void) {
    int k = pref_int("shuffle-kind", SHUFFLE_SMART);
    return k > SHUFFLE_OFF && k <= SHUFFLE_ALBUMS ? (ShuffleKind)k : SHUFFLE_SMART;
}

void queue_set_repeat(PlistRepeat r) {
    Q.repeat = r;
    P.loop_file = r == PLIST_REPEAT_ONE;
    pref_set_int("repeat", r == PLIST_REPEAT_ALL);   /* one song that repeats is not for the next start */
    M.mpv_set_property_string(P.mpv, "loop-playlist", r == PLIST_REPEAT_ALL ? "inf" : "no");
    M.mpv_set_property_string(P.mpv, "loop-file", r == PLIST_REPEAT_ONE ? "inf" : "no");
    changed();
}

void queue_set_mode(PlistMode choice) {
    Q.choice = choice;
    apply_mode();
    check_order();
    changed();
}

/* ---- files that the user names ---- */

bool queue_save_as(const char *path) {
    wchar_t w[PLAT_PATH_MAX];
    char folder[PLAT_PATH_MAX * 3], name[PLAT_PATH_MAX * 3];
    snprintf(name, sizeof name, "%s%s", path, is_list(path) ? "" : ".m3u8");
    folder_of(name, folder, sizeof folder);
    size_t n = 0;
    char *text = plist_write(&Q.l, folder, NULL, &n);
    bool ok = text && plat_utf8_to_utf16(name, -1, w, PLAT_PATH_MAX) > 0 && store_write(w, text, n);
    free(text);
    return ok;
}

bool queue_has_last(void) {
    wchar_t file[PLAT_PATH_MAX];
    return kept_file(KEPT_LAST, file) && plat_attrs(file) != PLAT_ATTR_INVALID;
}

static bool open_kept(const wchar_t *name, bool play) {
    wchar_t file[PLAT_PATH_MAX];
    size_t n = 0;
    char *text = kept_file(name, file) ? store_read(file, MAX_FILE, &n) : NULL;
    PList l = { .at = -1 };
    PlistFile x = { .index = -1 };
    int count = text ? plist_read(&l, text, n, NULL, &x) : 0;
    free(text);
    if (!count) { plist_free(&l); return false; }
    x.index = plist_undouble(&l, x.index);
    Q.choice = x.mode;
    take(&l, x.index, x.pos, play ? GO : WAIT);
    if (x.shuffle && x.shuffle == (int)Q.shuffle) S.shuffled = true;   /* the file has the shuffled order */
    S.fresh = false;
    return true;
}

void queue_open_last(void) {
    wchar_t last[PLAT_PATH_MAX], other[PLAT_PATH_MAX];
    if (store_is_private()) {   /* nothing on the disk changes */
        if (!open_kept(KEPT_LAST, true)) kit_say("Couldn't open the last queue.");
        return;
    }
    if (!kept_file(KEPT_LAST, last) || !kept_file(L"player-queue-open.m3u8", other)) return;
    if (!plat_move(last, other, PLAT_MOVE_REPLACE)) return;   /* take() writes the queue of now to the name of the last one */
    if (open_kept(L"player-queue-open.m3u8", true)) plat_delete_file(other);
    else {
        plat_move(other, last, PLAT_MOVE_REPLACE);
        kit_say("Couldn't open the last queue.");
    }
}

double queue_length(int *unknown) {
    double s = 0;
    *unknown = 0;
    for (int i = 0; i < Q.l.n; i++) {
        if (Q.l.v[i].length > 0) s += Q.l.v[i].length;
        else ++*unknown;
    }
    return s;
}

/* ---- the start, each frame, the end ---- */

void queue_init(void) {
    Q.shuffle = (ShuffleKind)pref_int("shuffle", SHUFFLE_OFF);
    if (Q.shuffle < SHUFFLE_OFF || Q.shuffle > SHUFFLE_ALBUMS) Q.shuffle = SHUFFLE_OFF;
    Q.repeat = pref_int("repeat", 0) ? PLIST_REPEAT_ALL : PLIST_REPEAT_OFF;
    if (Q.repeat) M.mpv_set_property_string(P.mpv, "loop-playlist", "inf");
}

void queue_start(const char *const *files, int n) {
    if (n) open_files(files, n, -1, KEEP);
    else {
        S.reopens = true;
        open_kept(KEPT, false);
        S.reopens = false;
    }
}

static void take_tags(void) {
    TagInfo t;
    bool any = false;
    int k = 0;
    for (; k < 64 && tagread_poll(&t); k++) {
        int i = queue_find(t.id);
        if (i < 0) continue;
        PlistItem *it = &Q.l.v[i];
        it->read = any = true;
        it->size = t.size;
        it->written = t.written;
        if (t.length > 0) it->length = t.length;
        if (it->kind == PLIST_SONG) {
            LibSongName name = { 0 };   /* folders are no sure sign of an artist: only the name of the file counts */
            CoverSong song = { 0 };
            if (!t.title[0] && covers_song_from_name(it->path, &song) && song.artist[0]) {
                snprintf(name.title, sizeof name.title, "%s", song.title);
                snprintf(name.artist, sizeof name.artist, "%s", song.artist);
            } else libname_song(kit_base_name(it->path), &name);
            queue_drop_id(name.title);
            plist_set(&it->title, t.title[0] ? t.title : name.title);
            plist_set(&it->artist, t.artist[0] ? t.artist : t.album_artist[0] ? t.album_artist : t.title[0] ? "" : name.artist);
            plist_set(&it->album, t.album);
            plist_set(&it->album_artist, t.album_artist);
            plist_set(&it->genre, t.genre);
            it->year = t.year;
            it->disc = t.disc;
            it->track = t.track ? t.track : name.track;
            it->rating = t.rating;
            it->bpm = t.bpm;
        } else if (!it->title[0]) {
            char label[300];
            libname_label(it->path, label, sizeof label);
            queue_drop_id(label);
            plist_set(&it->title, label);
        }
    }
    if (!any) return;
    Q.changes++;
    if (k == 64) { bare_wake(); return; }   /* more answers wait */
    if (S.again && !tagread_left()) {   /* now the artists are known */
        S.again = false;
        if (S.shuffled && Q.shuffle != SHUFFLE_RANDOM) shuffle_now(true);
    }
}

void queue_reread(const char *path) {
    for (int i = 0; i < Q.l.n; i++)
        if (!strcmp(Q.l.v[i].path, path)) tagread_add(Q.l.v[i].id, path, Q.l.v[i].kind);
}

void queue_frame(void) {
    give_more();
    take_tags();
    uint64_t tick = plat_ticks_ms();
    static bool played;
    if (played && S.tick && S.playing) S.heard += (double)(tick - S.tick) / 1000 * (P.speed > 0 ? P.speed : 1);
    S.tick = tick;
    played = !P.pause && !P.eof && !P.idle;
    if (P.pos >= 0 && S.playing) S.pos = P.eof ? P.dur : P.pos;
    if (P.dur > 0 && S.playing) S.dur = P.dur;
    if (P.loop_file != (Q.repeat == PLIST_REPEAT_ONE))   /* mpv's own key for the loop */
        Q.repeat = P.loop_file ? PLIST_REPEAT_ONE : pref_int("repeat", 0) ? PLIST_REPEAT_ALL : PLIST_REPEAT_OFF;
    if (S.save_at && bare_time() >= S.save_at) save();
}

void queue_close(void) {
    save();
    S.end = 'q';
    leave();
    store_close();
    tagread_stop();
}
