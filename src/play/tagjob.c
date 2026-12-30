/* tagjob.c: see tagjob.h. */
#include "tagjob.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bare.h"
#include "covers.h"
#include "kit.h"
#include "opts.h"
#include "soundid.h"
#include "tagwrite.h"
#include "webget.h"
#include "ytcover.h"
#include "../plat/plat_file.h"
#include "../plat/plat_media.h"
#include "../plat/plat_sync.h"
#include "../plat/plat_text.h"
#include "../plat/plat_time.h"

#define JOURNAL L"player-tags-undo.txt"
#define ANSWER (4u << 20)
#define HITS 200

/* An answer of the worker for one row. */
typedef struct Note { int row; bool tags; TagSet have; bool found; TagPick pick; RowState state; RowWrite wrote; struct Note *next; } Note;
typedef struct Todo { int row; char *path; double length; unsigned fields; TagSet tags; } Todo;

static struct {
    TagRow *rows;            /* of the window */
    int n;
    TagJob job;
    PlatThread *thread;
    /* the worker reads these without the lock: they do not change during a job */
    Todo *todo;
    int ntodo;
    PlatAtomic quit, ended, rests;
    /* under the lock */
    PlatLock lock;
    Note *first, **last;
    char *playing[TAGJOB_OPEN];
    int waits;               /* of an undo: songs that the player has open */
    char **changed;
    int nchanged;
    int undone, undo_failed;
    int done;                /* of the window */
    bool online, join_last;  /* join_last: this write belongs to the change before it */
    Todo *next;              /* the search that starts when the one before ended, which can take as long as a request */
    int nnext;
    bool pending, next_online;
} J = { .undone = -1 };

static bool quitting(void *ctx) { (void)ctx; return plat_atomic_get(&J.quit) != 0; }

static void send_note(const Note *n) {
    Note *copy = malloc(sizeof *copy);
    if (!copy) return;
    *copy = *n;
    copy->next = NULL;
    plat_lock(&J.lock);
    if (!J.first) J.last = &J.first;
    *J.last = copy;
    J.last = &copy->next;
    plat_unlock(&J.lock);
    bare_wake();
}

static bool wide(const char *path, wchar_t *out) { return plat_utf8_to_utf16(path, -1, out, PLAT_LONG_PATH_MAX) > 0; }

/* ---- the search ---- */

/* The hits of the songs of one folder. Hits that match no song are not kept. */
typedef struct Hits { TagHit *v; int *song; int n, cap; } Hits;

static void keep_hit(Hits *h, const TagHit *hit, int song) {
    if (h->n == h->cap) {
        int cap = h->cap ? h->cap * 2 : 64;
        TagHit *v = realloc(h->v, sizeof *v * (size_t)cap);
        if (v) h->v = v;
        int *s = realloc(h->song, sizeof *s * (size_t)cap);
        if (s) h->song = s;
        if (!v || !s) return;
        h->cap = cap;
    }
    /* the hits of one song stay together: tagfind_choose gets a part of the array */
    int at = h->n;
    while (at > 0 && h->song[at - 1] > song) at--;
    memmove(h->v + at + 1, h->v + at, sizeof *h->v * (size_t)(h->n - at));
    memmove(h->song + at + 1, h->song + at, sizeof *h->song * (size_t)(h->n - at));
    h->v[at] = *hit;
    h->song[at] = song;
    h->n++;
}

static void choose(const Hits *h, const TagWant *w, int song, const char *album, TagPick *out) {
    int a = 0, b;
    while (a < h->n && h->song[a] < song) a++;
    for (b = a; b < h->n && h->song[b] == song;) b++;
    tagfind_choose(w, h->v + a, b - a, album, out);
}

/* Asks one address. Hits go to the song, or with song < 0 to all songs of the folder. */
static WebAnswer ask(TagSource source, const char *url, const TagWant *w, int from, int to, Hits *h, TagHit *room) {
    PlatHttpResult res;
    WebAnswer a = web_get(url, ANSWER, quitting, NULL, &res);
    if (a != WEB_OK) return a;
    int n = tagfind_read(source, res.body, res.size, room, HITS);
    free(res.body);
    if (n < 0) return WEB_NONE;
    for (int s = from; s < to; s++)
        for (int i = 0; i < n; i++)
            if (tagfind_match(&w[s], &room[i]) != TAG_NONE) keep_hit(h, &room[i], s);
    return WEB_OK;
}

static size_t folder_len(const char *path) { return strlen(path) - strlen(kit_base_name(path)); }
static bool same_folder(const char *a, const char *b) {
    size_t n = folder_len(a);
    return n == folder_len(b) && !strncmp(a, b, n);
}

static int by_folder(const void *a, const void *b) {
    const Todo *x = a, *y = b;
    size_t n = folder_len(x->path), m = folder_len(y->path);
    int c = strncmp(x->path, y->path, n < m ? n : m);
    return c ? c : n != m ? (n < m ? -1 : 1) : x->row - y->row;
}

static bool only_online(const PlatStat *st) { return (st->attrs & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)) != 0; }

/* Asks the databases for song i. answered: one of them knew an answer. offline: one gave none. */
static void ask_all(const TagWant *w, int i, Hits *hits, TagHit *room, TagPick *pick, bool *answered, bool *offline) {
    char url[2048];
    for (int s = TAG_ITUNES; s <= TAG_MUSICBRAINZ && !quitting(NULL); s++) {
        if (!tagfind_url((TagSource)s, &w[i], url, sizeof url)) { *answered = true; break; }
        WebAnswer a = ask((TagSource)s, url, w, i, i + 1, hits, room);
        if (a == WEB_NONE) *offline = true;
        else *answered = true;
        choose(hits, &w[i], i, "", pick);
        if (s == TAG_ITUNES && pick->album_id && w[i].have.album[0]) break;   /* the album of the file, with all its values */
    }
}

/* The names of the video that a file comes from, as a better question for the databases. */
static void names_of_video(TagWant *w, const YtFacts *f) {
    if (f->album) {
        snprintf(w->have.title, sizeof w->have.title, "%s", f->track);
        snprintf(w->have.artist, sizeof w->have.artist, "%s", f->artist);
        if (!w->have.album[0]) snprintf(w->have.album, sizeof w->have.album, "%s", f->release);
        return;
    }
    char name[COVERS_TEXT + 4], title[COVERS_TEXT];
    CoverSong s;
    snprintf(name, sizeof name, "%s.x", f->title);                 /* the name of a file has an end */
    for (char *c = name; *c; c++) if (plat_is_sep(*c)) *c = ' ';
    if (!covers_song_from_name(name, &s)) return;
    if (!s.artist[0]) {
        snprintf(s.artist, sizeof s.artist, "%s", f->channel);
        static const char *const ends[] = { " - Topic", "VEVO", " Official" };
        for (int i = 0; i < 3; i++) {
            size_t n = strlen(s.artist), m = strlen(ends[i]);
            if (n > m && !strcmp(s.artist + n - m, ends[i])) s.artist[n - m] = 0;
        }
    }
    covers_clean(s.title, title, sizeof title);
    snprintf(w->have.title, sizeof w->have.title, "%s", covers_version(s.title) ? s.title : title);   /* "live" can be in brackets */
    snprintf(w->have.artist, sizeof w->have.artist, "%s", s.artist);
}

/* The databases did not know the names of the file, but its name or comment tells the video. */
static void ask_video(const char *file, TagWant *w, int i, Hits *hits, TagHit *room, wchar_t *path, TagPick *pick, bool *answered, bool *offline) {
    char id[YT_ID];
    YtFacts f;
    if (!covers_youtube_enabled() || !wide(file, path) || !covers_video_id(path, id)) return;
    YtAnswer a = ytcover_facts(id, &f, quitting, NULL);
    if (a == YT_NONE) *answered = true;
    if (a != YT_FOUND || !ytcover_length(w[i].length, f.length)) return;
    *answered = true;
    TagWant was = w[i];
    TagPick better = { 0 };
    names_of_video(&w[i], &f);
    choose(hits, &w[i], i, "", &better);
    if (better.match != TAG_STRONG) ask_all(w, i, hits, room, &better, answered, offline);
    if (better.match != TAG_STRONG && f.album) {   /* the label gave these names to YouTube */
        better = (TagPick){ .match = TAG_STRONG, .source = TAG_YOUTUBE, .sure = TAG_TITLE | TAG_ARTIST };
        snprintf(better.tags.title, sizeof better.tags.title, "%s", f.track);
        snprintf(better.tags.artist, sizeof better.tags.artist, "%s", f.artist);
        if (f.release[0] && (!was.have.album[0] || tagfind_same(was.have.album, f.release))) {
            snprintf(better.tags.album, sizeof better.tags.album, "%s", f.release);
            better.tags.year = f.year;
            better.sure |= TAG_ALBUM | TAG_YEAR;
        }
    }
    if (better.match == TAG_STRONG) *pick = better;
    else w[i] = was;
}

/* The names from the sound. The databases then know the album, the year and the track. True: the user must connect an account first. */
static bool ask_sound(const char *file, TagWant *w, int i, bool useless, Hits *hits, TagHit *room, wchar_t *path, TagPick *pick, bool *answered, bool *offline) {
    AidFound f;
    if (!wide(file, path)) return false;
    SoundAnswer a = soundid_ask(path, w[i].length, useless ? "" : w[i].have.title, &f, quitting, NULL);
    if (a == SOUND_NEEDS_USER) return true;
    if (a == SOUND_OFFLINE) *offline = true;
    if (a != SOUND_FOUND) return false;
    *answered = true;
    TagWant was = w[i];
    TagPick better = { 0 };
    if (f.match == TAG_STRONG) {
        bool more = false;                       /* the databases only add to a sure name */
        snprintf(w[i].have.title, sizeof w[i].have.title, "%s", f.title);
        snprintf(w[i].have.artist, sizeof w[i].have.artist, "%s", f.artist);
        choose(hits, &w[i], i, "", &better);
        if (better.match != TAG_STRONG) ask_all(w, i, hits, room, &better, answered, &more);
    }
    if (better.match != TAG_STRONG) {
        better = (TagPick){ .match = f.match, .source = TAG_ACOUSTID, .sure = TAG_TITLE | TAG_ARTIST };
        snprintf(better.tags.title, sizeof better.tags.title, "%s", f.title);
        snprintf(better.tags.artist, sizeof better.tags.artist, "%s", f.artist);
    }
    if (f.match != TAG_STRONG) w[i] = was;
    *pick = better;
    return false;
}

static void search_folder(const Todo *t, int n, TagHit *room, wchar_t *path) {
    TagWant *w = calloc((size_t)n, sizeof *w);
    RowState *state = calloc((size_t)n, sizeof *state);
    bool *named = calloc((size_t)n, sizeof *named);
    Hits hits = { 0 };
    long long albums[8];
    int nalbums = 0;
    char album[256] = "";
    if (!w || !state || !named) goto end;
    for (int i = 0; i < n && !quitting(NULL); i++) {
        Note a = { .row = t[i].row, .tags = true };
        PlatStat st;
        bool here = wide(t[i].path, path) && plat_stat(path, &st);
        if (here && only_online(&st)) {   /* a read would download it */
            state[i] = a.state = ROW_CLOUD;
            send_note(&a);
            continue;
        }
        if (!here || !tagwrite_read(path, &a.have)) state[i] = a.state = ROW_NO_TAGS;
        else if (!J.online) state[i] = a.state = ROW_OFF;
        w[i].have = a.have;
        named[i] = !tagfind_useless(&a.have, t[i].path);
        w[i].length = t[i].length > 0 ? t[i].length : here ? (double)plat_media_duration_ms(path, false) / 1000 : 0;
        tagfind_from_name(&w[i], t[i].path);
        send_note(&a);
    }
    for (int i = 0; i < n && !quitting(NULL); i++) {
        if (state[i] != ROW_WAITS) continue;
        char url[2048];
        TagPick pick;
        choose(&hits, &w[i], i, "", &pick);   /* an album of an earlier song can have this one too */
        bool answered = pick.match == TAG_STRONG && (pick.sure & TAG_ALBUM), offline = false;
        bool sound = soundid_on() && w[i].length >= SOUNDID_SHORTEST, useless = sound && !named[i], needs = false;
        if (!answered && !useless) ask_all(w, i, &hits, room, &pick, &answered, &offline);
        if (pick.match != TAG_STRONG && !quitting(NULL)) ask_video(t[i].path, w, i, &hits, room, path, &pick, &answered, &offline);
        if (sound && pick.match == TAG_NONE && !quitting(NULL)) needs = ask_sound(t[i].path, w, i, useless, &hits, room, path, &pick, &answered, &offline);
        if (useless && pick.match == TAG_NONE && !quitting(NULL)) ask_all(w, i, &hits, room, &pick, &answered, &offline);
        if (quitting(NULL)) break;
        if (pick.match == TAG_STRONG && pick.album_id && n > 1 && nalbums < 8) {   /* all songs of the album with one request */
            int k = 0;
            while (k < nalbums && albums[k] != pick.album_id) k++;
            if (k == nalbums && i + 1 < n) {
                albums[nalbums++] = pick.album_id;
                if (tagfind_url_album(pick.album_id, url, sizeof url)) ask(TAG_ITUNES, url, w, i + 1, n, &hits, room);
            }
        }
        state[i] = pick.match == TAG_STRONG ? ROW_FOUND : pick.match == TAG_WEAK ? ROW_WEAK : needs ? ROW_NEEDS_KEY : answered && !offline ? ROW_NONE : ROW_OFFLINE;
        send_note(&(Note){ .row = t[i].row, .found = true, .pick = pick, .state = state[i] });
    }
    /* the folder as a whole can tell the album */
    if (tagfind_vote(w, n, hits.v, hits.song, hits.n, album, sizeof album))
        for (int i = 0; i < n; i++) {
            if (state[i] != ROW_FOUND) continue;
            TagPick pick;
            choose(&hits, &w[i], i, album, &pick);
            if (pick.match != TAG_STRONG) continue;   /* the names of YouTube or of the sound stay */
            send_note(&(Note){ .row = t[i].row, .found = true, .pick = pick, .state = state[i] });
        }
end:
    free(w);
    free(state);
    free(named);
    free(hits.v);
    free(hits.song);
}

/* ---- the writes ---- */

static void tell_changed(const char *path) {
    plat_lock(&J.lock);
    char **more = realloc(J.changed, sizeof *more * (size_t)(J.nchanged + 1));
    if (more) {
        J.changed = more;
        if ((more[J.nchanged] = _strdup(path)) != NULL) J.nchanged++;
    }
    plat_unlock(&J.lock);
    bare_wake();
}

static bool plays_now(const char *path) {
    plat_lock(&J.lock);
    bool yes = false;
    for (int i = 0; i < TAGJOB_OPEN; i++) yes = yes || (J.playing[i] && !strcmp(J.playing[i], path));
    plat_unlock(&J.lock);
    return yes;
}

static void write_one(const wchar_t *journal, const Todo *t, wchar_t *path) {
    PlatStat before = { 0 }, after;
    TagWrite r = wide(t->path, path) && plat_stat(path, &before) ? tagwrite_file(journal, path, t->fields, &t->tags) : TAGW_FAILED;
    if (r == TAGW_OK) {
        if (plat_stat(path, &after)) covers_moved(path, before.size, before.written, after.size, after.written);
        tell_changed(t->path);
    }
    send_note(&(Note){ .row = t->row, .wrote = r == TAGW_OK ? WROTE_DONE : r == TAGW_NO_FIELD ? WROTE_NO_FIELD : r == TAGW_CLOUD ? WROTE_CLOUD : WROTE_FAILED });
}

static void write_all(const wchar_t *journal, wchar_t *path) {
    bool *late = calloc((size_t)J.ntodo + 1, 1);
    int left = 0;
    if (!late || (!J.join_last && !tagwrite_begin(journal))) {
        for (int i = 0; i < J.ntodo; i++) send_note(&(Note){ .row = J.todo[i].row, .wrote = WROTE_FAILED });
        free(late);
        return;
    }
    for (int i = 0; i < J.ntodo && !quitting(NULL); i++) {
        if (plays_now(J.todo[i].path)) { late[i] = true; left++; }
        else write_one(journal, &J.todo[i], path);
    }
    if (left) { plat_atomic_set(&J.rests, 1); bare_wake(); }
    while (left && !quitting(NULL)) {
        for (int i = 0; i < J.ntodo; i++)
            if (late[i] && !plays_now(J.todo[i].path)) { late[i] = false; left--; write_one(journal, &J.todo[i], path); }
        if (left) plat_sleep(150);
    }
    free(late);
}

static void undone(void *ctx, const wchar_t *path) {
    char *u8 = ctx;
    if (plat_utf16_to_utf8(path, -1, u8, PLAT_LONG_PATH_MAX * 3) > 0) tell_changed(u8);
}

/* ---- the worker ---- */

static unsigned run(void *arg) {
    TagJob job = (TagJob)(intptr_t)arg;
    bool os = plat_thread_os_begin(PLAT_APARTMENT_SINGLE);
    plat_quiet_errors_begin();
    wchar_t *path = malloc(sizeof *path * PLAT_LONG_PATH_MAX), journal[PLAT_PATH_MAX];
    if (path && job == TAGJOB_SEARCH) {
        TagHit *room = malloc(sizeof *room * HITS);
        qsort(J.todo, (size_t)J.ntodo, sizeof *J.todo, by_folder);
        for (int i = 0, k; room && i < J.ntodo && !quitting(NULL); i = k) {
            for (k = i + 1; k < J.ntodo && k - i < 200 && same_folder(J.todo[i].path, J.todo[k].path);) k++;
            search_folder(J.todo + i, k - i, room, path);
        }
        free(room);
    } else if (path && opts_state_file(JOURNAL, journal)) {
        if (job == TAGJOB_WRITE) write_all(journal, path);
        else {
            char *u8 = malloc(PLAT_LONG_PATH_MAX * 3);
            int failed = 0, waits = 0, n = u8 ? tagwrite_undo(journal, &failed, &waits, plays_now, undone, u8) : 0;
            while (waits && !quitting(NULL)) {
                plat_lock(&J.lock);
                J.waits = waits;
                plat_unlock(&J.lock);
                bare_wake();
                int before = waits;
                while (waits == before && !quitting(NULL)) {   /* the journal has the same lines, so each call does what is possible now */
                    plat_sleep(500);
                    n += tagwrite_undo(journal, &failed, &waits, plays_now, undone, u8);
                }
            }
            plat_lock(&J.lock);
            J.waits = 0;
            J.undone = n;
            J.undo_failed = failed;
            plat_unlock(&J.lock);
            free(u8);
        }
    }
    free(path);
    if (os) plat_thread_os_end();
    plat_atomic_set(&J.ended, 1);
    bare_wake();
    return 0;
}

static void free_todo(void) {
    for (int i = 0; i < J.ntodo; i++) free(J.todo[i].path);
    free(J.todo);
    J.todo = NULL;
    J.ntodo = 0;
}

static void join(void) {
    if (!J.thread) return;
    plat_thread_join(J.thread, PLAT_FOREVER);
    plat_thread_free(J.thread);
    J.thread = NULL;
    J.job = TAGJOB_NONE;
    free_todo();
}

static void free_next(void) {
    for (int i = 0; i < J.nnext; i++) free(J.next[i].path);
    free(J.next);
    J.next = NULL;
    J.nnext = 0;
    J.pending = false;
}

static bool start(TagJob job) {
    plat_atomic_set(&J.quit, 0);
    plat_atomic_set(&J.ended, 0);
    plat_atomic_set(&J.rests, 0);
    J.done = 0;
    J.job = job;
    J.thread = plat_thread_start(run, (void *)(intptr_t)job);
    if (!J.thread) { J.job = TAGJOB_NONE; free_todo(); }
    return J.thread != NULL;
}

/* ---- the window ---- */

TagRow *tagjob_rows(int *n) { *n = J.n; return J.rows; }
TagJob tagjob_running(void) { return J.job; }
int tagjob_done(void) { return J.done; }
int tagjob_total(void) { return J.ntodo; }

static void drop_notes(void) {
    plat_lock(&J.lock);
    while (J.first) { Note *n = J.first; J.first = n->next; free(n); }
    plat_unlock(&J.lock);
}

static bool start_next(void) {
    J.todo = J.next;
    J.ntodo = J.nnext;
    J.online = J.next_online;
    J.next = NULL;
    J.nnext = 0;
    J.pending = false;
    drop_notes();   /* of the search before: their rows are gone */
    return start(TAGJOB_SEARCH);
}

bool tagjob_search(const PlistItem *items, int n, bool online) {
    if (J.job == TAGJOB_WRITE || J.job == TAGJOB_UNDO) return false;
    plat_atomic_set(&J.quit, 1);
    free_next();
    if (J.thread && plat_atomic_get(&J.ended)) join();
    for (int i = 0; i < J.n; i++) free(J.rows[i].path);
    free(J.rows);
    J.n = 0;
    J.rows = calloc((size_t)n + 1, sizeof *J.rows);
    J.next = calloc((size_t)n + 1, sizeof *J.next);
    for (int i = 0; J.rows && J.next && i < n; i++) {
        if (items[i].kind != PLIST_SONG || strstr(items[i].path, "://")) continue;
        TagRow *r = &J.rows[J.n];
        r->id = items[i].id;
        r->path = _strdup(items[i].path);
        char *path = _strdup(items[i].path);
        if (!r->path || !path) { free(r->path); free(path); break; }
        J.next[J.nnext++] = (Todo){ .row = J.n++, .path = path, .length = items[i].length };
    }
    J.pending = true;
    J.next_online = online;
    return J.thread ? true : start_next();
}

bool tagjob_again(RowState which) {
    if (J.thread || J.pending) return false;
    J.next = calloc((size_t)J.n + 1, sizeof *J.next);
    for (int i = 0; J.next && i < J.n; i++) {
        char *path = J.rows[i].state == which ? _strdup(J.rows[i].path) : NULL;
        if (!path) continue;
        J.rows[i].state = ROW_WAITS;
        J.next[J.nnext++] = (Todo){ .row = i, .path = path };
    }
    if (!J.nnext) { free_next(); return false; }
    J.next_online = true;
    return start_next();
}

void tagjob_poll(void (*changed)(const char *path)) {
    bool ended = J.thread && plat_atomic_get(&J.ended);
    if (J.pending) drop_notes();
    plat_lock(&J.lock);
    Note *n = J.first;
    J.first = NULL;
    char **files = J.changed;
    int nfiles = J.nchanged;
    J.changed = NULL;
    J.nchanged = 0;
    plat_unlock(&J.lock);
    while (n) {
        Note *next = n->next;
        if (n->row >= 0 && n->row < J.n) {
            TagRow *r = &J.rows[n->row];
            if (n->tags) {
                r->have = n->have;
                if (n->state != ROW_WAITS) { r->state = n->state; J.done++; }
            } else if (n->found) {
                if (r->state == ROW_WAITS) J.done++;
                r->pick = n->pick;
                r->state = n->state;
            } else {
                r->wrote = n->wrote;
                J.done++;
            }
        }
        free(n);
        n = next;
    }
    for (int i = 0; i < nfiles; i++) { changed(files[i]); free(files[i]); }
    free(files);
    if (ended) join();
    if (ended && J.pending) start_next();
}

unsigned tagjob_fields(const TagRow *r, bool replace) {
    if (r->off || r->state != ROW_FOUND || r->wrote == WROTE_DONE) return 0;
    return tagfind_changes(&r->have, &r->pick, replace) & ~r->skip;
}

void tagjob_write(bool replace) {
    if (J.job != TAGJOB_NONE) return;
    J.join_last = false;
    for (int i = 0; i < J.n; i++) J.join_last = J.join_last || J.rows[i].wrote == WROTE_DONE;   /* once more for the songs that failed */
    J.todo = calloc((size_t)J.n + 1, sizeof *J.todo);
    for (int i = 0; J.todo && i < J.n; i++) {
        TagRow *r = &J.rows[i];
        unsigned f = tagjob_fields(r, replace);
        char *path = f ? _strdup(r->path) : NULL;
        if (!path) continue;
        r->wrote = WROTE_WAITS;
        J.todo[J.ntodo++] = (Todo){ .row = i, .path = path, .fields = f, .tags = r->pick.tags };
    }
    if (J.ntodo) start(TAGJOB_WRITE);
    else free_todo();
}

bool tagjob_rests(void) { return J.job == TAGJOB_WRITE && plat_atomic_get(&J.rests) != 0; }

int tagjob_undo_count(void) {
    wchar_t journal[PLAT_PATH_MAX];
    return (J.job == TAGJOB_WRITE && !tagjob_rests()) || !opts_state_file(JOURNAL, journal) ? 0 : tagwrite_undo_count(journal);
}

void tagjob_undo(void) {
    if (tagjob_rests()) {
        plat_atomic_set(&J.quit, 1);
        join();   /* it sleeps, or it writes one song */
        for (int i = 0; i < J.n; i++) if (J.rows[i].wrote == WROTE_WAITS) J.rows[i].wrote = WROTE_NOT;
    }
    if (J.job == TAGJOB_NONE) start(TAGJOB_UNDO);
}

int tagjob_undone(int *failed) {
    plat_lock(&J.lock);
    int n = J.undone;
    *failed = J.undo_failed;
    J.undone = -1;
    plat_unlock(&J.lock);
    return n;
}

void tagjob_playing(const char *const path[TAGJOB_OPEN]) {
    plat_lock(&J.lock);
    for (int i = 0; i < TAGJOB_OPEN; i++)
        if (!path[i] || !J.playing[i] || strcmp(path[i], J.playing[i])) {
            free(J.playing[i]);
            J.playing[i] = path[i] ? _strdup(path[i]) : NULL;
        }
    plat_unlock(&J.lock);
}

int tagjob_waits(void) { plat_lock(&J.lock); int n = J.waits; plat_unlock(&J.lock); return n; }

void tagjob_cancel(void) {
    free_next();
    if (J.job == TAGJOB_SEARCH) plat_atomic_set(&J.quit, 1);
}

void tagjob_stop(void) {
    free_next();
    if (J.job != TAGJOB_SEARCH) return;
    plat_atomic_set(&J.quit, 1);
    if (J.thread && !plat_thread_join(J.thread, 300)) return;   /* a request that runs ends with the process */
    join();
}

void tagjob_finish(void) {
    if (!J.thread || J.job == TAGJOB_SEARCH) return;
    tagjob_playing((const char *const[TAGJOB_OPEN]){ NULL });
    if (!plat_thread_join(J.thread, 30000)) {   /* a share that is slow: the song that is written now can still end */
        plat_atomic_set(&J.quit, 1);
        if (!plat_thread_join(J.thread, 30000)) return;
    }
    join();
}
