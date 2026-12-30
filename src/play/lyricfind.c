/* lyricfind.c: see lyricfind.h. The cache has one file for each song: <hash>.lrc. It holds an LRC text (with "[source:youtube]" as its first
 * line when it is from there), or one word: "instrumental", "none" (LRCLIB does not know it) or "none2" (YouTube does not know it too). The
 * last two stay for 7 days. */
#include "lyricfind.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "covers.h"
#include "json.h"
#include "store.h"
#include "tagfind.h"
#include "webget.h"
#include "ytcover.h"
#include "../plat/plat_base.h"
#include "../plat/plat_file.h"
#include "../plat/plat_text.h"
#include "../plat/plat_time.h"

#define LARGE (1u << 20)
#define AGAIN_AFTER (7 * 24 * 3600.0)
#define SLACK 2.5                      /* seconds between the song and an answer: with more, the times are wrong */
#define NAMES 5
#define YOUTUBE "[source:youtube]\n"

typedef struct Name { char artist[COVERS_TEXT], title[COVERS_TEXT]; } Name;
typedef struct Find { const LyricAsk *a; bool (*stop)(void *); void *ctx; Name names[NAMES]; int n, asked; bool offline, instrumental; char *text; } Find;

void lyricfind_free(LyricAnswer *r) {
    lyrics_free(&r->l);
    free(r->text);
    *r = (LyricAnswer){ 0 };
}

bool lyricfind_beside(const char *path, wchar_t *out, int cap) {
    if (strstr(path, "://") || plat_utf8_to_utf16(path, -1, out, cap) <= 0) return false;
    size_t dot = 0, n = wcslen(out);
    for (size_t i = 0; i < n; i++) {
        if (plat_is_sep(out[i])) dot = 0;
        else if (out[i] == '.') dot = i;
    }
    if (dot) n = dot;
    if (n + 5 > (size_t)cap) return false;
    wcscpy(out + n, L".lrc");
    return true;
}

/* ---- the names ---- */

/* The title without "(Official Video)" and the like. A changed version ("slowed", "live") keeps its mark. */
static void clean_title(const char *in, char out[COVERS_TEXT]) {
    char clean[COVERS_TEXT], plain[COVERS_TEXT];
    bool changed = covers_clean(in, clean, sizeof clean);
    covers_plain(in, plain, sizeof plain);   /* with the words in brackets */
    snprintf(out, COVERS_TEXT, "%s", !changed && !covers_version(in) && clean[0] && strcmp(clean, plain) ? clean : in);
}

static void add_name(Find *f, const char *artist, const char *title) {
    Name x;
    snprintf(x.artist, sizeof x.artist, "%s", artist);
    ytcover_channel(x.artist);
    clean_title(title, x.title);
    if (!x.artist[0] || !x.title[0] || f->n == NAMES) return;
    for (int i = 0; i < f->n; i++) if (tagfind_same(f->names[i].artist, x.artist) && tagfind_same(f->names[i].title, x.title)) return;
    f->names[f->n++] = x;
}

/* "Artist - Title" in one text. */
static bool split(const char *text, bool path, CoverSong *s) {
    char name[COVERS_TEXT * 2];
    if (!path) {   /* the name of a file has an end */
        snprintf(name, sizeof name, "%.*s.x", COVERS_TEXT, text);
        for (char *c = name; *c; c++) if (plat_is_sep(*c)) *c = ' ';
    }
    return covers_song_from_name(path ? text : name, s) && s->artist[0];
}

/* The names that the tags and the name of the file give, the best first. */
static void own_names(Find *f) {
    TagWant w = { .length = f->a->length };
    CoverSong s;
    snprintf(w.have.artist, sizeof w.have.artist, "%s", f->a->artist);
    snprintf(w.have.title, sizeof w.have.title, "%s", f->a->title);
    tagfind_from_name(&w, f->a->path);
    /* the title of a video: "Artist - Title (Official Video)", and the artist is then often the channel. "Title - Live" is a title */
    if (split(w.have.title, false, &s)) {
        const char *dash = strstr(w.have.title, " - ");
        if (!dash || !covers_version(dash)) add_name(f, s.artist, s.title);
    }
    add_name(f, w.have.artist, w.have.title);
    if (split(f->a->path, true, &s)) add_name(f, s.artist, s.title);
}

/* ---- the cache ---- */

static bool cache_file(const LyricAsk *a, wchar_t *out) {
    char name[COVERS_TEXT * 4];
    uint64_t h = 0xCBF29CE484222325ull;
    const char *base = a->path;
    for (const char *c = base; *c; c++) if (plat_is_sep(*c)) base = c + 1;
    if (a->artist[0] && a->title[0]) snprintf(name, sizeof name, "%.299s|%.299s|%.0f", a->artist, a->title, a->length);
    else snprintf(name, sizeof name, "||%s|%.0f", base, a->length);
    for (const char *c = name; *c; c++) h = (h ^ (unsigned char)(*c >= 'A' && *c <= 'Z' ? *c + 32 : *c)) * 0x100000001B3ull;
    if (!a->folder) return false;
    plat_make_dirs(a->folder);
    int n = swprintf(out, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"%016llx.lrc", a->folder, (unsigned long long)h);
    return n > 0 && n < PLAT_PATH_MAX;
}

/* An answer from a text of the cache. It takes the text. */
static LyricAnswer take(char *text) {
    LyricAnswer r = { LYRIC_MISSING, LYRIC_FROM_WEB, { 0 }, NULL };
    size_t n = strlen(text), head = strlen(YOUTUBE);
    if (!strncmp(text, "instrumental", 12) && n < 16) r.state = LYRIC_INSTRUMENTAL;
    else if (strncmp(text, "none", 4) || n > 8) {
        if (!strncmp(text, YOUTUBE, head)) {
            r.from = LYRIC_FROM_YOUTUBE;
            memmove(text, text + head, n - head + 1);
            n -= head;
        }
        if (lyrics_read(&r.l, text, n)) { r.state = LYRIC_FOUND; r.text = text; return r; }
    }
    free(text);
    return r;
}

/* The answer of an earlier search. False: there is none that counts. video: YouTube can still help. */
static bool cached(const LyricAsk *a, const wchar_t *file, bool video, LyricAnswer *r) {
    size_t n = 0;
    char *text = store_read(file, LARGE, &n);
    if (!text) return false;
    bool all = !strcmp(text, "none2");
    if (all || !strcmp(text, "none")) {
        PlatStat st;
        if (a->again || !plat_stat(file, &st) || (double)(plat_time_now() - st.written) / 1e7 >= AGAIN_AFTER) { free(text); return false; }
        if (!all && video && ytcover_ready()) { free(text); return false; }   /* YouTube was not asked */
    }
    *r = take(text);
    return true;
}

/* ---- LRCLIB ---- */

/* The words of one entry, for free(). NULL: they are not of this song. */
static char *words(const Find *f, const Name *name, const JsonNode *o, bool *instrumental) {
    const char *title = json_get_str(o, "trackName"), *artist = json_get_str(o, "artistName"), *album = json_get_str(o, "albumName");
    if (!title || !artist) return NULL;
    TagWant w = { .length = f->a->length };
    TagHit h = { .length = json_get_num(o, "duration", 0) };
    snprintf(w.have.artist, sizeof w.have.artist, "%s", name->artist);
    snprintf(w.have.title, sizeof w.have.title, "%s", name->title);
    snprintf(w.have.album, sizeof w.have.album, "%s", f->a->album);
    snprintf(h.tags.artist, sizeof h.tags.artist, "%s", artist);
    snprintf(h.tags.title, sizeof h.tags.title, "%s", title);
    snprintf(h.tags.album, sizeof h.tags.album, "%s", album ? album : "");
    if (tagfind_match(&w, &h) == TAG_NONE || (w.length > 0 && h.length > 0 && fabs(w.length - h.length) > SLACK)) return NULL;
    const JsonNode *in = json_get(o, "instrumental");
    if (in && in->type == JSON_TRUE) { *instrumental = true; return NULL; }
    const char *s = json_get_str(o, "syncedLyrics");
    if (!s || !s[0]) s = json_get_str(o, "plainLyrics");
    return s && s[0] ? _strdup(s) : NULL;
}

/* Asks for the names that LRCLIB did not get yet. True: f has the words, or knows that there are none. */
static bool lrclib(Find *f) {
    char artist[COVERS_TEXT * 3], title[COVERS_TEXT * 3], album[COVERS_TEXT * 3], url[COVERS_TEXT * 10];
    for (; f->asked < f->n; f->asked++) {
        const Name *name = &f->names[f->asked];
        web_encode(name->artist, artist, sizeof artist);
        web_encode(name->title, title, sizeof title);
        web_encode(f->a->album, album, sizeof album);
        for (int step = 0; step < 2; step++) {
            if (step) snprintf(url, sizeof url, "https://lrclib.net/api/search?track_name=%s&artist_name=%s", title, artist);
            else snprintf(url, sizeof url, "https://lrclib.net/api/get?track_name=%s&artist_name=%s&album_name=%s&duration=%.0f", title, artist, album, f->a->length);
            PlatHttpResult r = { 0 };
            WebAnswer w = web_get(url, LARGE, f->stop, f->ctx, &r);
            if (w == WEB_NONE) { f->offline = true; return false; }
            JsonNode *j = w == WEB_OK ? json_parse((const char *)r.body, r.size) : NULL;
            free(r.body);
            char *plain = NULL;
            for (const JsonNode *o = j && j->type == JSON_ARRAY ? j->child : j; o && !f->text; o = j->type == JSON_ARRAY ? o->next : NULL) {
                char *t = words(f, name, o, &f->instrumental);
                const char *sync = t ? json_get_str(o, "syncedLyrics") : NULL;
                if (sync && sync[0]) f->text = t;
                else if (t && !plain) plain = t;
                else free(t);
            }
            json_free(j);
            if (!f->text) f->text = plain; else free(plain);
            if (f->text) { f->instrumental = false; return true; }
            if (f->instrumental) return true;
        }
    }
    return false;
}

/* ---- YouTube ---- */

/* The upload of this song: the one that the file names, else the one that a search proves. */
static YtAnswer upload(Find *f, YtFacts *y) {
    const LyricAsk *a = f->a;
    char id[YT_ID];
    bool later = false;
    wchar_t *path = malloc(sizeof *path * PLAT_LONG_PATH_MAX);
    bool have = path && plat_utf8_to_utf16(a->path, -1, path, PLAT_LONG_PATH_MAX) > 0 && covers_video_id(path, id);
    free(path);
    if (have) {
        YtAnswer r = ytcover_facts(id, y, f->stop, f->ctx);
        if (r == YT_STOPPED || (r == YT_FOUND && ytcover_length(a->length, y->length))) return r;
        later = r == YT_LATER;
    }
    if (later || !f->n || a->length <= 0) return later ? YT_LATER : YT_NONE;
    CoverSong s = { .duration = a->length };
    snprintf(s.artist, sizeof s.artist, "%s", f->names[0].artist);
    snprintf(s.title, sizeof s.title, "%s", f->names[0].title);
    return ytcover_upload(&s, y, f->stop, f->ctx);
}

/* True: f has an answer. later: YouTube could not tell. */
static bool youtube(Find *f, bool *subtitles, bool *later) {
    YtFacts y;
    char artist[COVERS_TEXT], title[COVERS_TEXT];
    YtAnswer r = upload(f, &y);
    *later = r == YT_LATER || r == YT_STOPPED;
    if (r != YT_FOUND) return false;
    if (ytcover_names(&y, artist, title)) add_name(f, artist, title);
    if (lrclib(f)) return true;
    if (f->offline || !f->a->folder || !(fabs(y.length - f->a->length) <= SLACK)) return false;
    char *vtt;
    r = ytcover_words(y.id, f->a->folder, &vtt, f->stop, f->ctx);
    *later = r == YT_LATER || r == YT_STOPPED;
    if (r == YT_FOUND) f->text = lyrics_from_vtt(vtt, strlen(vtt));
    free(vtt);
    *subtitles = f->text != NULL;
    return f->text != NULL;
}

/* ---- all of it ---- */

static bool beside(const LyricAsk *a, Lyrics *l) {
    wchar_t *w = malloc(sizeof *w * PLAT_LONG_PATH_MAX);
    size_t len = 0;
    char *text = w && lyricfind_beside(a->path, w, PLAT_LONG_PATH_MAX) ? store_read(w, LARGE, &len) : NULL;
    bool ok = text && lyrics_read(l, text, len);
    free(text);
    free(w);
    return ok;
}

/* own: words without times that are next to the song. Words with times are better. */
static LyricAnswer better(LyricAnswer own, LyricAnswer web) {
    LyricAnswer *lose = own.state == LYRIC_FOUND && !(web.state == LYRIC_FOUND && web.l.synced) ? &web : &own, r = lose == &web ? own : web;
    lyricfind_free(lose);
    return r;
}

LyricAnswer lyricfind(const LyricAsk *a, bool (*stop)(void *), void *ctx) {
    LyricAnswer own = { LYRIC_MISSING, LYRIC_FROM_FILE, { 0 }, NULL }, r;
    if (beside(a, &own.l)) own.state = LYRIC_FOUND;
    else if (a->tag && lyrics_read(&own.l, a->tag, strlen(a->tag))) { own.state = LYRIC_FOUND; own.from = LYRIC_FROM_TAG; }
    if (own.state == LYRIC_FOUND && !own.l.synced && !a->any && own.from == LYRIC_FROM_FILE && a->tag) {   /* the tags can have the times */
        Lyrics l;
        if (lyrics_read(&l, a->tag, strlen(a->tag)) && l.synced) { lyrics_free(&own.l); own.l = l; own.from = LYRIC_FROM_TAG; }
        else lyrics_free(&l);
    }
    if (own.state == LYRIC_FOUND && (own.l.synced || a->any)) return own;
    wchar_t file[PLAT_PATH_MAX];
    bool cache = cache_file(a, file);
    if (cache && cached(a, file, a->online && a->youtube && own.state != LYRIC_FOUND, &r)) return better(own, r);
    if (!a->online) return own;

    Find f = { .a = a, .stop = stop, .ctx = ctx };
    bool subtitles = false, later = true;
    own_names(&f);
    if (!lrclib(&f) && !f.offline && a->youtube && own.state != LYRIC_FOUND && !(stop && stop(ctx))) youtube(&f, &subtitles, &later);
    if (!f.text && !f.instrumental && (f.offline || (stop && stop(ctx)))) {
        if (own.state != LYRIC_FOUND) own.state = LYRIC_OFFLINE;
        return own;
    }
    size_t n = f.text ? strlen(f.text) : 0;
    char *keep = malloc(n + 32);
    if (!keep) { free(f.text); return own; }
    snprintf(keep, n + 32, "%s%s", subtitles ? YOUTUBE : "", f.text ? f.text : f.instrumental ? "instrumental" : later ? "none" : "none2");
    free(f.text);
    if (cache) store_write(file, keep, strlen(keep));
    return better(own, take(keep));
}
