/* tagfind.c: see tagfind.h. */
#include "tagfind.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "covers.h"
#include "json.h"
#include "webget.h"
#include "plat/plat_base.h"

#define N 256
#define COUNT(a) ((int)(sizeof(a) / sizeof *(a)))

/* A text that does not fit is no text: a cut name must never go into a file. */
static void copy(char *out, size_t cap, const char *in) {
    size_t n = in ? strlen(in) : 0;
    if (n >= cap) n = 0;
    memcpy(out, n ? in : "", n);
    out[n] = 0;
}

/* ---- names ---- */

/* A title that is a word of the list itself ("Live", "Cover Me"): the word counts in brackets or after " - " only. */
static unsigned version_mark(const char *title) {
    const char *b = strpbrk(title, "([");
    const char *d = strstr(title, " - ");
    if (d && (!b || d < b)) b = d;
    return b && b != title ? covers_version(b) : 0;
}

bool tagfind_same(const char *a, const char *b) {
    char x[N], y[N];
    covers_normalise(a, x, sizeof x);
    covers_normalise(b, y, sizeof y);
    return x[0] ? !strcmp(x, y) : !y[0] && !strcmp(a, b);
}

/* The title without " - Live at ...", " - 2011 Remaster". */
static void title_key(const char *in, char *out, size_t cap) {
    char t[N];
    copy(t, sizeof t, in);
    char *d = strstr(t, " - ");
    if (d && d > t) {
        char tail[N];
        covers_plain(d, tail, sizeof tail);
        if (covers_version(d) || strstr(tail, "remaster") || strstr(tail, "single version") || strstr(tail, "album version") || strstr(tail, "mono") || strstr(tail, "stereo")) *d = 0;
    }
    covers_normalise(t, out, cap);
}

/* 1 for equal names, 0 for nothing in common (Levenshtein). */
static double similar(const char *a, const char *b) {
    size_t n = strlen(a), m = strlen(b);
    if (!n || !m || n >= N || m >= N) return 0;
    int row[N + 1];
    for (size_t j = 0; j <= m; j++) row[j] = (int)j;
    for (size_t i = 1; i <= n; i++) {
        int diag = row[0];
        row[0] = (int)i;
        for (size_t j = 1; j <= m; j++) {
            int up = row[j], c = diag + (a[i - 1] != b[j - 1]);
            if (up + 1 < c) c = up + 1;
            if (row[j - 1] + 1 < c) c = row[j - 1] + 1;
            diag = up;
            row[j] = c;
        }
    }
    return 1 - (double)row[m] / (double)(n > m ? n : m);
}

static void first_artist(const char *in, char *out, size_t cap) {
    static const char *const joins[] = { ", ", "; ", " & ", " x ", " feat", " ft", " with ", " and ", " / ", ";" };
    copy(out, cap, in);
    for (int i = 0; i < COUNT(joins); i++) {
        char *p = strstr(out, joins[i]);
        if (p && p > out) *p = 0;
    }
}

static bool same_artist(const char *a, const char *b) {
    char x[N], y[N], p[N], q[N];
    covers_normalise(a, x, sizeof x);
    covers_normalise(b, y, sizeof y);
    if (!x[0] || !y[0]) return false;
    const char *u = !strncmp(x, "the ", 4) ? x + 4 : x, *v = !strncmp(y, "the ", 4) ? y + 4 : y;
    if (!strcmp(u, v) || (strlen(u) > 5 && strlen(v) > 5 && similar(u, v) >= 0.9)) return true;
    first_artist(a, p, sizeof p);
    first_artist(b, q, sizeof q);
    bool joined = strcmp(p, a) || strcmp(q, b);
    return joined && tagfind_same(p, q);
}

static bool empty_name(const char *s) {
    static const char *const none[] = { "", "unknown", "unknown artist", "unknown album", "unknown genre", "various", "untitled", "other", "music", "no artist", "n a", "none" };
    char x[N];
    covers_normalise(s, x, sizeof x);
    for (int i = 0; i < COUNT(none); i++) if (!strcmp(x, none[i])) return i ? true : !s[0];
    int number;
    char rest;
    return sscanf(x, "track %d%c", &number, &rest) == 1 || sscanf(x, "audiotrack %d%c", &number, &rest) == 1;
}

bool tagfind_from_name(TagWant *w, const char *path) {
    if (empty_name(w->have.artist)) w->have.artist[0] = 0;
    if (empty_name(w->have.album)) w->have.album[0] = 0;
    if (empty_name(w->have.genre)) w->have.genre[0] = 0;
    if (empty_name(w->have.title)) w->have.title[0] = 0;
    if (w->have.title[0] && w->have.artist[0]) return false;
    CoverSong s;
    if (!covers_song_from_name(path, &s)) return false;
    bool title = !w->have.title[0];
    if (title) copy(w->have.title, sizeof w->have.title, s.title);
    if (!w->have.artist[0] && (title || tagfind_same(w->have.title, s.title))) copy(w->have.artist, sizeof w->have.artist, s.artist);
    return title;
}

/* The title is a word for no name, with or without a number. */
static bool no_title(const char *s) {
    static const char *const words[] = { "track", "audio", "aud", "song", "rec", "recording", "voice", "file", "untitled", "unknown", "new recording", "vid", "img", "ptt",
                                         "audio track", "voice recording", "unknown track", "piste", "titel" };
    char t[N], word[N];
    copy(t, sizeof t, s);
    size_t n = 0, letters = 0, others = 0, hex = 0, digits = 0, dashes = 0, all = strlen(t);
    for (const unsigned char *c = (const unsigned char *)t; *c; c++) {
        if (*c >= 0x80) others++;
        else if (isalpha(*c)) { letters++; hex += isxdigit(*c) != 0; }
        else if (isdigit(*c)) digits++;
        else if (*c == '-') dashes++;
    }
    if (others) return false;                                             /* a name in a different script can be short */
    if (letters <= 2) return true;                                        /* also digits and signs only */
    if (hex == letters && digits && hex + digits >= 12 && hex + digits + dashes == all) return true;   /* a hash or a UUID */
    /* the letters before the first digit, without signs at the end; after the digits no other word than a mark such as WA0007 */
    for (const char *c = t; *c && !isdigit((unsigned char)*c) && n + 1 < sizeof word; c++) word[n++] = (char)(*c == '_' || *c == '-' || *c == '.' ? ' ' : tolower((unsigned char)*c));
    while (n && (word[n - 1] == ' ' || word[n - 1] == '(' || word[n - 1] == '#')) n--;
    word[n] = 0;
    bool known = false;
    for (int i = 0; i < COUNT(words); i++) known |= !strcmp(word, words[i]);
    if (!known) return false;
    int rest = 0;
    for (const char *c = strpbrk(t, "0123456789"); c && *c; c++) rest += isalpha((unsigned char)*c) != 0;
    return rest <= 2;                                                     /* WA, or the T of a time */
}

bool tagfind_useless(const TagSet *have, const char *path) {
    if (have->artist[0] && !empty_name(have->artist)) return false;
    if (have->title[0] && !empty_name(have->title)) return no_title(have->title);
    const char *a = strrchr(path, '/'), *b = strrchr(path, PLAT_SEPC), *s = a > b ? a : b;
    char name[N];
    s = s ? s + 1 : path;
    const char *dot = strrchr(s, '.');
    size_t n = dot && dot > s ? (size_t)(dot - s) : strlen(s);
    if (n >= sizeof name) return false;
    memcpy(name, s, n);
    name[n] = 0;
    return no_title(name);
}

/* ---- the requests ---- */

bool tagfind_url(TagSource s, const TagWant *w, char *url, size_t cap) {
    char artist[N], title[N], term[N * 3], enc[N * 9];
    title_key(w->have.title, title, sizeof title);
    first_artist(w->have.artist, term, sizeof artist);
    covers_normalise(term, artist, sizeof artist);
    if (!title[0] || !artist[0]) return false;   /* a title alone never gives a strong match */
    int n;
    if (s == TAG_ITUNES) {
        snprintf(term, sizeof term, "%s %s", artist, title);
        web_encode(term, enc, sizeof enc);
        n = snprintf(url, cap, "https://itunes.apple.com/search?media=music&entity=song&limit=25&term=%s", enc);
    } else {
        snprintf(term, sizeof term, "recording:\"%s\" AND artist:\"%s\"", title, artist);
        web_encode(term, enc, sizeof enc);
        n = snprintf(url, cap, "https://musicbrainz.org/ws/2/recording?fmt=json&limit=25&query=%s", enc);
    }
    return n > 0 && (size_t)n < cap;
}

bool tagfind_url_album(long long id, char *url, size_t cap) {
    int n = snprintf(url, cap, "https://itunes.apple.com/lookup?entity=song&limit=200&id=%lld", id);
    return id > 0 && n > 0 && (size_t)n < cap;
}

/* ---- the answers ---- */

static bool cut_tail(char *s, const char *tail) {
    size_t n = strlen(s), m = strlen(tail);
    if (n <= m || strcmp(s + n - m, tail)) return false;
    s[n - m] = 0;
    return true;
}

static int year_of(const char *date) {
    int y = date ? atoi(date) : 0;
    return y >= 1000 && y <= 9999 ? y : 0;
}

static int read_itunes(const JsonNode *root, TagHit *out, int max) {
    const JsonNode *results = json_get(root, "results");
    if (!results || results->type != JSON_ARRAY) return -1;
    int n = 0;
    for (const JsonNode *r = results->child; r && n < max; r = r->next) {
        const char *title = json_get_str(r, "trackName"), *kind = json_get_str(r, "kind"), *art = json_get_str(r, "artworkUrl100");
        if (!title || !kind || strcmp(kind, "song")) continue;
        TagHit *h = &out[n++];
        *h = (TagHit){ .source = TAG_ITUNES };
        copy(h->tags.title, N, title);
        copy(h->tags.artist, N, json_get_str(r, "artistName"));
        if (!h->tags.title[0] || !h->tags.artist[0]) { n--; continue; }
        copy(h->tags.album, N, json_get_str(r, "collectionName"));
        copy(h->tags.album_artist, N, json_get_str(r, "collectionArtistName"));
        if (cut_tail(h->tags.album, " - Single")) h->kind = TAG_KIND_SINGLE;
        else if (tagfind_same(h->tags.album_artist, "Various Artists") || (covers_version(h->tags.album) & 1)) h->kind = TAG_KIND_OTHER;
        cut_tail(h->tags.album, " - EP");
        if (!h->tags.album_artist[0]) copy(h->tags.album_artist, N, h->tags.artist);
        copy(h->tags.genre, sizeof h->tags.genre, json_get_str(r, "primaryGenreName"));
        h->tags.year = year_of(json_get_str(r, "releaseDate"));
        h->tags.track = (int)json_get_num(r, "trackNumber", 0);
        h->length = json_get_num(r, "trackTimeMillis", 0) / 1000;
        h->album_id = (long long)json_get_num(r, "collectionId", 0);
        const char *small = art ? strstr(art, "100x100bb") : NULL;
        if (small) snprintf(h->picture, sizeof h->picture, "%.*s1200x1200bb%s", (int)(small - art), art, small + 9);
    }
    return n;
}

static void credit(const JsonNode *list, char *out, size_t cap) {
    size_t o = 0;
    out[0] = 0;
    for (const JsonNode *c = list ? list->child : NULL; c && o < cap; c = c->next) {
        const char *name = json_get_str(c, "name"), *join = json_get_str(c, "joinphrase");
        o += (size_t)snprintf(out + o, cap - o, "%s%s", name ? name : "", join ? join : "");
    }
    if (o >= cap) out[0] = 0;   /* does not fit */
}

static int read_musicbrainz(const JsonNode *root, TagHit *out, int max) {
    const JsonNode *recs = json_get(root, "recordings");
    if (!recs || recs->type != JSON_ARRAY) return -1;
    int n = 0;
    for (const JsonNode *r = recs->child; r && n < max; r = r->next) {
        const char *title = json_get_str(r, "title"), *note = json_get_str(r, "disambiguation");
        const JsonNode *releases = json_get(r, "releases");
        int from = n;
        for (const JsonNode *rel = releases ? releases->child : NULL; title && rel && n < max; rel = rel->next) {
            const JsonNode *group = json_get(rel, "release-group"), *media = json_get(rel, "media");
            const char *status = json_get_str(rel, "status"), *type = json_get_str(group, "primary-type"), *id = json_get_str(group, "id");
            if (status && strcmp(status, "Official")) continue;
            TagHit h = { .source = TAG_MUSICBRAINZ, .length = json_get_num(r, "length", 0) / 1000, .kind = TAG_KIND_OTHER };
            const JsonNode *second = json_get(group, "secondary-types");
            if (!second || !second->child) h.kind = type && !strcmp(type, "Single") ? TAG_KIND_SINGLE : TAG_KIND_ALBUM;
            unsigned v = note ? covers_version(note) : 0;
            if (v && !version_mark(title)) {   /* "live, 1998-06-01": a different recording */
                if (snprintf(h.tags.title, N, "%s (%s)", title, note) >= N) continue;
            }
            else copy(h.tags.title, N, title);
            credit(json_get(r, "artist-credit"), h.tags.artist, N);
            if (!h.tags.title[0] || !h.tags.artist[0]) continue;
            copy(h.tags.album, N, json_get_str(rel, "title"));
            credit(json_get(rel, "artist-credit"), h.tags.album_artist, N);
            if (!h.tags.album_artist[0]) copy(h.tags.album_artist, N, h.tags.artist);
            h.tags.year = year_of(json_get_str(rel, "date"));
            const JsonNode *track = media && media->child ? json_get(media->child, "track") : NULL;
            if (track && track->child) h.tags.track = atoi(json_get_str(track->child, "number") ? json_get_str(track->child, "number") : "");
            if (id && strlen(id) == 36) snprintf(h.picture, sizeof h.picture, "https://coverartarchive.org/release-group/%s/front-1200", id);
            int same = from;   /* one album has many releases: the first year counts */
            while (same < n && !(out[same].kind == h.kind && tagfind_same(out[same].tags.album, h.tags.album))) same++;
            if (same == n) out[n++] = h;
            else if (h.tags.year && (!out[same].tags.year || h.tags.year < out[same].tags.year)) out[same].tags.year = h.tags.year;
        }
    }
    return n;
}

int tagfind_read(TagSource s, const char *json, size_t len, TagHit *out, int max) {
    JsonNode *root = json_parse(json, len);
    int n = root ? s == TAG_ITUNES ? read_itunes(root, out, max) : read_musicbrainz(root, out, max) : -1;
    json_free(root);
    return n;
}

/* ---- the match ---- */

TagMatch tagfind_match(const TagWant *w, const TagHit *h) {
    char a[N], b[N];
    title_key(w->have.title, a, sizeof a);
    title_key(h->tags.title, b, sizeof b);
    if (!a[0] || strcmp(a, b)) return TAG_NONE;
    if (version_mark(w->have.title) != version_mark(h->tags.title)) return TAG_NONE;
    static const char *const fakes[] = { "karaoke", "tribute", "made famous", "in the style of" };
    char names[N * 3], want[N * 3];
    snprintf(names, sizeof names, "%s %s", h->tags.artist, h->tags.album);
    snprintf(want, sizeof want, "%s %s", w->have.artist, w->have.album);
    covers_plain(names, names, sizeof names);
    covers_plain(want, want, sizeof want);
    for (int i = 0; i < COUNT(fakes); i++) if (strstr(names, fakes[i]) && !strstr(want, fakes[i])) return TAG_NONE;
    if (!same_artist(w->have.artist, h->tags.artist)) {
        if (w->have.artist[0]) return TAG_NONE;
        return w->length > 0 && h->length > 0 && fabs(w->length - h->length) <= 3 ? TAG_WEAK : TAG_NONE;
    }
    bool album = w->have.album[0] && tagfind_same(w->have.album, h->tags.album);
    if (w->length <= 0 || h->length <= 0) return album ? TAG_STRONG : TAG_WEAK;
    double d = fabs(w->length - h->length);
    if (d > 10) return TAG_NONE;
    if ((covers_version(h->tags.album) & 1) && !album) return TAG_WEAK;   /* from a concert */
    return d <= 3 || album ? TAG_STRONG : TAG_WEAK;
}

bool tagfind_vote(const TagWant *wants, int songs, const TagHit *hits, const int *song, int n, char *album, size_t cap) {
    int best = 0, kind = 9;
    album[0] = 0;
    for (int i = 0; i < n; i++) {
        if (tagfind_same(hits[i].tags.album, album) && best) continue;
        if (!hits[i].tags.album[0] || tagfind_match(&wants[song[i]], &hits[i]) != TAG_STRONG) continue;
        int count = 0, last = -1;
        for (int k = 0; k < n; k++)   /* the hits of a song are together */
            if (song[k] != last && tagfind_same(hits[k].tags.album, hits[i].tags.album) && tagfind_match(&wants[song[k]], &hits[k]) == TAG_STRONG) {
                count++;
                last = song[k];
            }
        if (count > best || (count == best && (int)hits[i].kind < kind)) {
            best = count;
            kind = (int)hits[i].kind;
            copy(album, cap, hits[i].tags.album);
        }
    }
    if (best >= 2 && best * 2 >= songs) return true;
    album[0] = 0;
    return false;
}

void tagfind_choose(const TagWant *w, const TagHit *hits, int n, const char *album, TagPick *out) {
    *out = (TagPick){ 0 };
    int best = -1, albums = 0;
    double best_score = -1e9;
    char first[N] = "";
    for (int i = 0; i < n; i++) {
        const TagHit *h = &hits[i];
        TagMatch m = tagfind_match(w, h);
        if (m == TAG_NONE) continue;
        double s = m == TAG_STRONG ? 1000 : 0;
        if (w->have.album[0] && tagfind_same(w->have.album, h->tags.album)) s += 200;
        if (album[0] && tagfind_same(album, h->tags.album)) s += 120;
        for (int k = 0; k < n; k++)
            if (hits[k].source != h->source && tagfind_same(hits[k].tags.album, h->tags.album) && tagfind_match(w, &hits[k]) == m) { s += 60; break; }
        s += h->kind == TAG_KIND_ALBUM ? 30 : h->kind == TAG_KIND_SINGLE ? 15 : 0;
        if (h->tags.year) s -= (h->tags.year - 1900) * 0.05;   /* the first album, not a later collection */
        else s -= 8;
        if (w->length > 0 && h->length > 0) s -= fabs(w->length - h->length);
        if (h->source == TAG_ITUNES) s += 1;   /* it has the genre and the track */
        if (m == TAG_STRONG && h->tags.album[0] && !tagfind_same(first, h->tags.album)) {
            albums++;
            copy(first, sizeof first, h->tags.album);
        }
        if (s > best_score) { best_score = s; best = i; }
    }
    if (best < 0) return;
    const TagHit *b = &hits[best];
    out->match = tagfind_match(w, b);
    out->tags = b->tags;
    out->source = b->source;
    copy(out->picture, sizeof out->picture, b->picture);
    if (out->match != TAG_STRONG) return;
    bool agree = false;
    for (int k = 0; k < n; k++) {
        const TagHit *h = &hits[k];
        if (tagfind_match(w, h) != TAG_STRONG || !tagfind_same(h->tags.album, b->tags.album)) {
            if (!out->tags.genre[0] && h->tags.genre[0] && tagfind_match(w, h) == TAG_STRONG) copy(out->tags.genre, sizeof out->tags.genre, h->tags.genre);
            continue;
        }
        if (h->source != b->source) agree = true;
        if (h->tags.genre[0] && !b->tags.genre[0]) copy(out->tags.genre, sizeof out->tags.genre, h->tags.genre);
        if (h->tags.year && (!out->tags.year || h->tags.year < out->tags.year)) out->tags.year = h->tags.year;
        if (!out->tags.track) out->tags.track = h->tags.track;
        if (!out->picture[0]) copy(out->picture, sizeof out->picture, h->picture);
        if (h->album_id && !out->album_id) out->album_id = h->album_id;
    }
    out->sure = TAG_TITLE | TAG_ARTIST | TAG_GENRE;
    /* the album: only when the file, the folder, both databases or the lack of another one say so */
    bool own = w->have.album[0] != 0;
    if (own ? tagfind_same(w->have.album, b->tags.album) : (album[0] && tagfind_same(album, b->tags.album)) || agree || albums == 1)
        out->sure |= TAG_ALBUM | TAG_ALBUM_ARTIST | TAG_YEAR | TAG_TRACK;
    else out->album_id = 0;
}

/* ---- the change ---- */

const char *tagfind_text(const TagSet *t, unsigned field, char number[16]) {
    number[0] = 0;
    switch (field) {
    case TAG_TITLE: return t->title;
    case TAG_ARTIST: return t->artist;
    case TAG_ALBUM: return t->album;
    case TAG_ALBUM_ARTIST: return t->album_artist;
    case TAG_GENRE: return t->genre;
    case TAG_YEAR: if (t->year) snprintf(number, 16, "%d", t->year); return number;
    case TAG_TRACK: if (t->track) snprintf(number, 16, "%d", t->track); return number;
    default: return number;
    }
}

unsigned tagfind_changes(const TagSet *have, const TagPick *pick, bool replace) {
    unsigned m = 0;
    if (pick->match != TAG_STRONG) return 0;
    for (int i = 0; i < TAG_FIELDS; i++) {
        unsigned f = 1u << i;
        char x[16], y[16];
        const char *a = tagfind_text(have, f, x), *b = tagfind_text(&pick->tags, f, y);
        if (!(pick->sure & f) || (have->unread & f) || !b[0] || !strcmp(a, b)) continue;
        if (empty_name(a) || replace) m |= f;
    }
    return m;
}
