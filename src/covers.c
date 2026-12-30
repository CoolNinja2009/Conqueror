/* covers.c: see covers.h. */
#include "covers.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "covers_int.h"
#include "json.h"
#include "webget.h"
#include "ytcover.h"
#include "plat/plat.h"
#include "plat/plat_http.h"
#include "plat/plat_file.h"
#include "plat/plat_paths.h"
#include "plat/plat_quick.h"

#define PATH_CAP COVERS_PATH
#define ANSWER_MAX (2u << 20)          /* a JSON answer */
#define PICTURE_MAX COVERS_PICTURE_MAX
#define PICTURE_MIN COVERS_PICTURE_MIN
#define NOT_FOUND_FOR (7ull * 24 * 3600 * 10000000)   /* 7 days, in FILETIME units */
#define DURATION_SLACK 10.0

/* ---- the rules ------------------------------------------------------------------------------------------------- */

/* U+00C0 to U+017F without the accent; 0 for a letter that is not a letter in ASCII (a space). */
static const char latin1[] = "aaaaaaaceeeeiiiidnooooo ouuuuytsaaaaaaaceeeeiiiidnooooo ouuuuyty";
static const char latin_a[] = "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiIiJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoOo"
                              "RrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";

/* The next code point of s (and its length in bytes in *n); U+FFFD for a bad byte. */
static unsigned next_cp(const unsigned char *s, int *n) {
    unsigned c = s[0];
    int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (!len) { *n = 1; return 0xFFFD; }
    for (int i = 1; i < len; i++)
        if ((s[i] & 0xC0) != 0x80) { *n = 1; return 0xFFFD; }
    *n = len;
    if (len == 1) return c;
    if (len == 2) return (c & 0x1F) << 6 | (s[1] & 0x3F);
    if (len == 3) return (c & 0x0F) << 12 | (s[1] & 0x3F) << 6 | (s[2] & 0x3F);
    return (c & 0x07) << 18 | (s[1] & 0x3F) << 12 | (s[2] & 0x3F) << 6 | (s[3] & 0x3F);
}

void covers_normalise(const char *in, char *out, size_t cap) {
    if (!cap) return;
    char *tmp = malloc(strlen(in) * 5 + 8);   /* "&" gives " and ": 5 bytes for 1 */
    if (!tmp) { out[0] = 0; return; }
    size_t t = 0;
    int depth = 0;
    const unsigned char *p = (const unsigned char *)in;
    while (*p) {
        int n;
        unsigned c = next_cp(p, &n);
        if (c == '(' || c == '[' || c == '{') depth++;
        else if (c == ')' || c == ']' || c == '}') { if (depth) depth--; c = ' '; }
        if (depth) { p += n; continue; }
        if (c >= 0xC0 && c <= 0xFF) c = (unsigned char)latin1[c - 0xC0];
        else if (c >= 0x100 && c <= 0x17F) c = (unsigned char)latin_a[c - 0x100];
        if (c < 0x80) {
            if (c >= 'A' && c <= 'Z') tmp[t++] = (char)(c + 32);
            else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) tmp[t++] = (char)c;
            else if (c == '\'') { /* "don't" is "dont" */ }
            else if (c == '&') { memcpy(tmp + t, " and ", 5); t += 5; }
            else tmp[t++] = ' ';
        } else if (c == 0x2019) {
            /* the typographic apostrophe, as ' */
        } else {
            memcpy(tmp + t, p, (size_t)n);   /* other scripts stay as they are */
            t += (size_t)n;
        }
        p += n;
    }
    tmp[t] = 0;
    /* the words, one space between them; "feat" / "ft" / "featuring" (not first) ends the text */
    size_t o = 0;
    int words = 0;
    for (char *w = tmp; *w;) {   /* not strtok: two threads use this function */
        while (*w == ' ') w++;
        if (!*w) break;
        char *e = w;
        while (*e && *e != ' ') e++;
        size_t len = (size_t)(e - w);
        char *next = *e ? e + 1 : e;
        *e = 0;
        if (words && (!strcmp(w, "feat") || !strcmp(w, "ft") || !strcmp(w, "featuring"))) break;
        if (o + (o ? 1 : 0) + len + 1 > cap) break;
        if (o) out[o++] = ' ';
        memcpy(out + o, w, len);
        o += len;
        words++;
        w = next;
    }
    out[o] = 0;
    free(tmp);
}

static void trim(char *s) {
    size_t n = strlen(s), a = 0;
    while (a < n && (s[a] == ' ' || s[a] == '\t')) a++;
    while (n > a && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    memmove(s, s + a, n - a);
    s[n - a] = 0;
}

static void copy(char *dst, size_t cap, const char *src, size_t n) {
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

/* ---- the clean text of a song: no "slowed", "official audio" and other words that are not the song ---- */

#define MAX_WORDS 64

/* The words of s (changed: spaces become ends of words). */
static int split_words(char *s, char *w[], int max) {
    int n = 0;
    while (*s && n < max) {
        while (*s == ' ') s++;
        if (!*s) break;
        w[n++] = s;
        while (*s && *s != ' ') s++;
        if (*s) *s++ = 0;
    }
    return n;
}

static void join_words(char *const w[], int n, char *out, size_t cap) {
    size_t o = 0;
    out[0] = 0;
    for (int i = 0; i < n; i++) {
        size_t len = strlen(w[i]);
        if (o + (o ? 1 : 0) + len + 1 > cap) break;
        if (o) out[o++] = ' ';
        memcpy(out + o, w[i], len);
        o += len;
    }
    out[o] = 0;
}

static bool word_in(const char *w, const char *const *list) {
    for (; *list; list++)
        if (!strcmp(w, *list)) return true;
    return false;
}

/* The count of words of phrase ("sped up") at w[i], or 0. */
static int phrase_at(char *const w[], int n, int i, const char *phrase) {
    int k = 0;
    for (const char *p = phrase; *p; k++) {
        const char *e = strchr(p, ' ');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (i + k >= n || strlen(w[i + k]) != len || strncmp(w[i + k], p, len)) return 0;
        p += len;
        while (*p == ' ') p++;
    }
    return k;
}

static int phrase_in(char *const w[], int n, int i, const char *const *list) {
    for (; *list; list++) {
        int k = phrase_at(w, n, i, *list);
        if (k) return k;
    }
    return 0;
}

static void remove_words(char *w[], int *n, int at, int count) {
    memmove(w + at, w + at + count, sizeof *w * (size_t)(*n - at - count));
    *n -= count;
}

/* A changed version of the song: the words from the first one are a note about the file, not the song. */
static const char *const variant_marks[] = {
    "slowed", "slowedreverb", "sped up", "speed up", "speeded up", "spedup", "nightcore", "daycore", "reverb",
    "reverbed", "8d", "bass boosted", "pitched", "chopped", "screwed", "tiktok version", "tik tok version", NULL };
/* Words between the song and a variant mark ("... but it s slowed", "... super slowed"). */
static const char *const joins[] = {
    "but", "its", "it", "s", "is", "and", "x", "with", "plus", "n", "version", "edit", "super", "ultra",
    "perfectly", "very", "too", "so", "bit", "a", NULL };
/* Not the song, at any place. */
static const char *const noise_phrases[] = {
    "official music video", "official lyric video", "official lyrics video", "official visualizer",
    "official visualiser", "official video", "official audio", "lyric video", "lyrics video", "music video",
    "full song", "full version", "with lyrics", "free download", "audio only", NULL };
/* Not the song at the end. */
static const char *const noise_tail[] = {
    "official", "audio", "video", "lyrics", "lyric", "hd", "hq", "4k", "1080p", "720p", "mv", "visualizer",
    "visualiser", "explicit", "remastered", "remaster", "mp3", "clip", "out now", NULL };

/* Removes the words that are not the song from a normalised text. True for a changed version (slowed, sped up,
 * reverb, nightcore, ...): its duration is not the duration of the song. */
static bool clean_words(char *w[], int *n) {
    for (int i = 1; i < *n; i++)   /* "prod" (producer) ends the song, as "feat" does in covers_normalise */
        if (!strcmp(w[i], "prod")) { *n = i; break; }
    for (int i = 0; i < *n;) {
        int k = phrase_in(w, *n, i, noise_phrases);
        if (k) remove_words(w, n, i, k);
        else i++;
    }
    bool variant = false;
    for (;;) {   /* marks at the start ("Slowed + Reverb - ..."): remove them */
        int k = *n ? phrase_in(w, *n, 0, variant_marks) : 0;
        if (k) { variant = true; remove_words(w, n, 0, k); continue; }
        if (variant && *n && word_in(w[0], joins)) { remove_words(w, n, 0, 1); continue; }
        break;
    }
    for (int i = 1; i < *n; i++)   /* a mark after the song: the rest is a note about the file */
        if (phrase_in(w, *n, i, variant_marks)) { *n = i; variant = true; break; }
    for (bool more = true; more && *n > 1;) {
        more = false;
        if (variant && word_in(w[*n - 1], joins)) { (*n)--; more = true; }
        else if (word_in(w[*n - 1], noise_tail)) { (*n)--; more = true; }
        else if (*n > 2 && phrase_at(w, *n, *n - 2, "out now")) { *n -= 2; more = true; }
    }
    return variant;
}

/* The words of a name, also those in brackets. */
void covers_plain(const char *in, char *out, size_t cap) {
    char open[COVERS_TEXT * 2];
    size_t n = 0;
    for (; in && *in && n + 1 < sizeof open; in++) open[n++] = strchr("()[]{}", *in) ? ' ' : *in;
    open[n] = 0;
    covers_normalise(open, out, cap);
}

/* Words that make a different recording. They must be in both titles or in none. */
static const char *const versions[] = {
    "live", "remix", "acoustic", "karaoke", "cover", "demo", "sped up", "slowed", "nightcore", "instrumental", "radio edit", "extended",
    "unplugged", "reprise", "tribute", "8d", "orchestral", "a cappella", "acapella", "mix",
};
unsigned covers_version(const char *name) {
    char p[COVERS_TEXT * 2 + 4], t[COVERS_TEXT * 2] = "";
    covers_plain(name, t, sizeof t);
    char *plain_mix = strstr(t, "original mix");   /* the normal version of a dance track */
    if (plain_mix) memset(plain_mix, ' ', 12);
    snprintf(p, sizeof p, " %s ", t);
    unsigned m = 0;
    for (size_t i = 0; i < sizeof versions / sizeof *versions; i++) {
        char w[24];
        snprintf(w, sizeof w, " %s ", versions[i]);
        if (strstr(p, w)) m |= 1u << i;
    }
    return m;
}

/* covers_normalise, then clean_words. When nothing is left, the normalised text. */
static bool clean(const char *in, char *out, size_t cap) {
    char norm[COVERS_TEXT * 2];
    covers_normalise(in ? in : "", norm, sizeof norm);
    char copy_[COVERS_TEXT * 2];
    memcpy(copy_, norm, sizeof norm);
    char *w[MAX_WORDS];
    int n = split_words(copy_, w, MAX_WORDS);
    bool variant = clean_words(w, &n);
    if (n) join_words(w, n, out, cap);
    else snprintf(out, cap, "%s", norm);
    return variant;
}

bool covers_clean(const char *in, char *out, size_t cap) { return clean(in, out, cap); }

bool covers_song_from_name(const char *name, CoverSong *out) {
    memset(out, 0, sizeof *out);
    const char *base = name;
    for (const char *q = name; *q; q++)
        if (plat_is_sep(*q)) base = q + 1;
    char s[COVERS_TEXT * 2];
    copy(s, sizeof s, base, strlen(base));
    char *dot = strrchr(s, '.');
    if (dot && dot > s && strlen(dot) <= 6) *dot = 0;
    for (char *open = strchr(s, '['); open; open = strchr(open, '[')) {   /* "[uKLSYlms_-s]": a video id */
        char *close = strchr(open, ']');
        if (!close) break;
        memmove(open, close + 1, strlen(close + 1) + 1);
    }
    for (char *q = s; *q; q++)
        if (*q == '_') *q = ' ';
    trim(s);

    /* a track number: "01 ", "01. ", "01 - ", "1-01 ", "3. " (not "99 Luftballons" or "1979 - ...") */
    const char *q = s;
    int digits = 0;
    while (q[digits] >= '0' && q[digits] <= '9') digits++;
    if (digits >= 1 && digits <= 3) {
        const char *r = q + digits;
        bool disc = false;
        if (*r == '-' && r[1] >= '0' && r[1] <= '9') {   /* disc-track */
            r++;
            while (*r >= '0' && *r <= '9') r++;
            disc = true;
        }
        bool sep = *r == '.' || *r == ')' || !strncmp(r, " - ", 3) || *r == '-' || ((q[0] == '0' || disc) && *r == ' ');
        if (sep) {
            while (*r == ' ' || *r == '.' || *r == '-' || *r == ')') r++;
            if (*r) memmove(s, r, strlen(r) + 1);
        }
    }

    const char *dash = strstr(s, " - ");
    size_t dlen = 3;
    if (!dash && (dash = strstr(s, " \xE2\x80\x93 ")) == NULL) dash = strstr(s, " \xE2\x80\x94 ");   /* en and em dash */
    if (dash && dash[1] != '-') dlen = 5;
    if (dash) {
        copy(out->artist, sizeof out->artist, s, (size_t)(dash - s));
        copy(out->title, sizeof out->title, dash + dlen, strlen(dash + dlen));
    } else {
        copy(out->title, sizeof out->title, s, strlen(s));
    }
    trim(out->artist);
    trim(out->title);
    char probe[COVERS_TEXT];
    covers_normalise(out->title, probe, sizeof probe);
    return probe[0] != 0;
}

static bool contains_either(const char *a, const char *b) {
    if (!a[0] || !b[0]) return false;
    if (!strcmp(a, b)) return true;
    return strstr(a, b) || strstr(b, a);
}

/* The first artist of a credit ("Future, Drake", "A & B", "A x B", "A feat. B"), normalised. */
static void first_artist(const char *artist, char *out, size_t cap) {
    char raw[COVERS_TEXT];
    snprintf(raw, sizeof raw, "%s", artist ? artist : "");
    static const char *const cuts[] = { ",", "&", ";", "/", " x ", " X ", " feat", " Feat", " FEAT", " ft.", " Ft.",
                                        " with ", " and ", " vs", NULL };
    for (const char *const *c = cuts; *c; c++) {
        char *at = strstr(raw, *c);
        if (at && at > raw) *at = 0;
    }
    covers_normalise(raw, out, cap);
}

/* Marks the words of part in the words of the name (each word of the name once). False when a word is not there;
 * then nothing is marked. */
static bool mark_words(char *const name[], int n, bool used[], char *const part[], int np) {
    bool now[MAX_WORDS] = { 0 };
    for (int i = 0; i < np; i++) {
        int at = -1;
        for (int j = 0; j < n && at < 0; j++)
            if (!used[j] && !now[j] && !strcmp(name[j], part[i])) at = j;
        if (at < 0) return false;
        now[at] = true;
    }
    for (int j = 0; j < n; j++) used[j] |= now[j];
    return np > 0;
}

/* A loose key: the words of the name in any order. The result's title words must all be in the name. Then its
 * artist words explain the rest of the name (one word more is allowed), or the title is all of the name. */
static double loose_score(const CoverSong *want, const char *artist, const char *title, double duration) {
    char q[COVERS_TEXT * 2], t[COVERS_TEXT * 2], a[COVERS_TEXT * 2], fa[COVERS_TEXT * 2];
    bool variant = clean(want->title, q, sizeof q);
    clean(title, t, sizeof t);
    first_artist(artist, a, sizeof a);
    covers_normalise(artist ? artist : "", fa, sizeof fa);
    char *qw[MAX_WORDS], *tw[MAX_WORDS], *aw[MAX_WORDS], *fw[MAX_WORDS];
    int nq = split_words(q, qw, MAX_WORDS), nt = split_words(t, tw, MAX_WORDS);
    int na = split_words(a, aw, MAX_WORDS), nf = split_words(fa, fw, MAX_WORDS);
    bool used[MAX_WORDS] = { 0 };
    if (!nq || !nt || !mark_words(qw, nq, used, tw, nt)) return -1;
    bool by = mark_words(qw, nq, used, fw, nf) || mark_words(qw, nq, used, aw, na);
    int left = 0;
    for (int j = 0; j < nq; j++) left += !used[j];
    bool durations = !variant && want->duration > 0 && duration > 0;
    double off = durations ? fabs(want->duration - duration) : 60.0;
    if (by) return left > 1 || (left == 1 && nt < 2) ? -1 : left * 1000.0 + off;
    if (left) return -1;
    /* the title alone: a changed version, a near duration, or a title of two words or more when no duration is known */
    if (variant) return 50000.0;
    if (want->duration > 0 && duration > 0) return off <= DURATION_SLACK ? 50000.0 + off : -1;
    return nt >= 2 ? 50060.0 : -1;
}

double covers_score(const CoverSong *want, const char *artist, const char *title, double duration) {
    if (want->loose) return loose_score(want, artist, title, duration);
    char wa[COVERS_TEXT], wt[COVERS_TEXT], ra[COVERS_TEXT], rt[COVERS_TEXT];
    clean(want->artist, wa, sizeof wa);
    bool variant = clean(want->title, wt, sizeof wt);
    covers_normalise(artist ? artist : "", ra, sizeof ra);
    clean(title, rt, sizeof rt);
    if (!wt[0] || !rt[0]) return -1;
    bool durations = !variant && want->duration > 0 && duration > 0;
    double off = durations ? fabs(want->duration - duration) : 0;
    if (!wa[0]) {
        if (strcmp(wt, rt)) return -1;
        if (variant) return 60.0;
        return durations && off <= DURATION_SLACK ? off : -1;
    }
    if (!contains_either(wa, ra) || !contains_either(wt, rt)) return -1;
    /* the same title first, then the nearest duration (an unknown duration is between near and far) */
    return (strcmp(wt, rt) ? 100000.0 : 0.0) + (durations ? off : 60.0);
}

bool covers_match(const CoverSong *want, const char *artist, const char *title, double duration) {
    return covers_score(want, artist, title, duration) >= 0;
}

/* ---- the URLs and the answers ---------------------------------------------------------------------------------- */

static void normalised(const CoverSong *s, char artist[COVERS_TEXT], char title[COVERS_TEXT]) {
    if (s->loose) artist[0] = 0;
    else clean(s->artist, artist, COVERS_TEXT);
    clean(s->title, title, COVERS_TEXT);
}

bool covers_url_itunes(const CoverSong *s, char *url, size_t cap) {
    char a[COVERS_TEXT], t[COVERS_TEXT], term[COVERS_TEXT * 2 + 2], enc[COVERS_TEXT * 6 + 8];
    normalised(s, a, t);
    if (!t[0]) return false;
    snprintf(term, sizeof term, "%s%s%s", a, a[0] ? " " : "", t);
    web_encode(term, enc, sizeof enc);
    int n = snprintf(url, cap, "https://itunes.apple.com/search?media=music&entity=song&limit=10&term=%s", enc);
    return n > 0 && (size_t)n < cap;
}

bool covers_url_deezer(const CoverSong *s, char *url, size_t cap) {
    char a[COVERS_TEXT], t[COVERS_TEXT], q[COVERS_TEXT * 2 + 32], enc[COVERS_TEXT * 6 + 100];
    normalised(s, a, t);
    if (!t[0]) return false;
    if (s->loose) snprintf(q, sizeof q, "%s", t);   /* the words in any order */
    else if (a[0]) snprintf(q, sizeof q, "artist:\"%s\" track:\"%s\"", a, t);
    else snprintf(q, sizeof q, "track:\"%s\"", t);
    web_encode(q, enc, sizeof enc);
    int n = snprintf(url, cap, "https://api.deezer.com/search?limit=10&q=%s", enc);
    return n > 0 && (size_t)n < cap;
}

bool covers_url_musicbrainz(const CoverSong *s, char *url, size_t cap) {
    char a[COVERS_TEXT], t[COVERS_TEXT], q[COVERS_TEXT * 2 + 40], enc[COVERS_TEXT * 6 + 120];
    normalised(s, a, t);
    if (!t[0]) return false;
    if (s->loose) snprintf(q, sizeof q, "%s", t);
    else if (a[0]) snprintf(q, sizeof q, "recording:\"%s\" AND artist:\"%s\"", t, a);
    else snprintf(q, sizeof q, "recording:\"%s\"", t);
    web_encode(q, enc, sizeof enc);
    int n = snprintf(url, cap, "https://musicbrainz.org/ws/2/recording?fmt=json&limit=10&query=%s", enc);
    return n > 0 && (size_t)n < cap;
}

int covers_pick_itunes(const char *json, size_t len, const CoverSong *s, char *picture_url, size_t cap) {
    JsonNode *root = json_parse(json, len);
    const JsonNode *results = json_get(root, "results");
    if (!results || results->type != JSON_ARRAY) { json_free(root); return -1; }
    int found = 0;
    double best = -1;
    for (const JsonNode *r = results->child; r; r = r->next) {
        const char *art = json_get_str(r, "artworkUrl100");
        double ms = json_get_num(r, "trackTimeMillis", 0);
        double score = art ? covers_score(s, json_get_str(r, "artistName"), json_get_str(r, "trackName"), ms / 1000.0) : -1;
        if (score < 0 || (found && score >= best)) continue;
        const char *small = strstr(art, "100x100bb");
        int n = small ? snprintf(picture_url, cap, "%.*s1200x1200bb%s", (int)(small - art), art, small + 9)
                      : snprintf(picture_url, cap, "%s", art);
        if (n > 0 && (size_t)n < cap) { found = 1; best = score; }
    }
    json_free(root);
    return found;
}

int covers_pick_deezer(const char *json, size_t len, const CoverSong *s, char *picture_url, size_t cap) {
    JsonNode *root = json_parse(json, len);
    const JsonNode *data = json_get(root, "data");
    if (!data || data->type != JSON_ARRAY) { json_free(root); return -1; }   /* also {"error": ...} */
    int found = 0;
    double best = -1;
    for (const JsonNode *r = data->child; r; r = r->next) {
        const JsonNode *album = json_get(r, "album");
        const char *art = json_get_str(album, "cover_xl");
        if (!art || !art[0]) art = json_get_str(album, "cover_big");
        if (!art || !art[0]) continue;
        double score = covers_score(s, json_get_str(json_get(r, "artist"), "name"), json_get_str(r, "title"),
                                    json_get_num(r, "duration", 0));
        if (score < 0 || (found && score >= best)) continue;
        int n = snprintf(picture_url, cap, "%s", art);
        if (n > 0 && (size_t)n < cap) { found = 1; best = score; }
    }
    json_free(root);
    return found;
}

int covers_pick_musicbrainz(const char *json, size_t len, const CoverSong *s, char ids[][40], int max) {
    JsonNode *root = json_parse(json, len);
    const JsonNode *recs = json_get(root, "recordings");
    if (!recs || recs->type != JSON_ARRAY) { json_free(root); return -1; }
    /* the recordings that match, best first (insertion sort of at most 100) */
    const JsonNode *order[100];
    double scores[100];
    int n = 0;
    for (const JsonNode *r = recs->child; r && n < 100; r = r->next) {
        char artist[COVERS_TEXT] = "";
        size_t o = 0;
        const JsonNode *credit = json_get(r, "artist-credit");
        for (const JsonNode *c = credit ? credit->child : NULL; c; c = c->next) {
            const char *name = json_get_str(c, "name"), *join = json_get_str(c, "joinphrase");
            o += (size_t)snprintf(artist + o, sizeof artist - o, "%s%s", name ? name : "", join ? join : "");
            if (o >= sizeof artist) { o = sizeof artist - 1; break; }
        }
        double score = covers_score(s, artist, json_get_str(r, "title"), json_num(json_get(r, "length"), 0) / 1000.0);
        if (score < 0) continue;
        int at = n++;
        while (at > 0 && scores[at - 1] > score) { order[at] = order[at - 1]; scores[at] = scores[at - 1]; at--; }
        order[at] = r;
        scores[at] = score;
    }
    int count = 0;
    for (int i = 0; i < n && count < max; i++) {
        const JsonNode *releases = json_get(order[i], "releases");
        for (const JsonNode *rel = releases ? releases->child : NULL; rel && count < max; rel = rel->next) {
            const char *id = json_get_str(json_get(rel, "release-group"), "id");
            if (!id || strlen(id) != 36) continue;
            bool dup = false;
            for (int j = 0; j < count; j++) dup |= !strcmp(ids[j], id);
            if (!dup) snprintf(ids[count++], 40, "%s", id);
        }
    }
    json_free(root);
    return count;
}

bool covers_is_picture(const void *data, size_t len) {
    const unsigned char *b = data;
    if (len >= 3 && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF) return true;
    return len >= 8 && !memcmp(b, "\x89PNG\r\n\x1a\n", 8);
}

/* ---- the cache ------------------------------------------------------------------------------------------------- */

static uint64_t fnv(const void *data, size_t n, uint64_t h) {
    const unsigned char *p = data;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}
#define FNV_START 0xCBF29CE484222325ull

uint64_t covers_song_hash(const CoverSong *s) {
    char a[COVERS_TEXT], t[COVERS_TEXT];
    normalised(s, a, t);
    uint64_t h = fnv(a, strlen(a), FNV_START);
    if (s->loose) h = fnv("\x1eloose", 6, h);   /* a loose key is not the same key as a title alone */
    h = fnv("\x1f", 1, h);
    return fnv(t, strlen(t), h);
}

static uint64_t path_hash(const wchar_t *path) {
    size_t n = wcslen(path);
    wchar_t *low = malloc(sizeof(wchar_t) * (n + 1));
    if (!low) return 0;
    memcpy(low, path, sizeof(wchar_t) * (n + 1));
    plat_lower(low, (int)n);
    uint64_t h = fnv(low, sizeof(wchar_t) * n, FNV_START);
    free(low);
    return h;
}

/* The folder is found once for each process (the file list asks for it on each frame). */
static PlatLock folder_lock;
static wchar_t folder[PATH_CAP];

bool covers_folder(wchar_t *out, int cap) {
    plat_lock(&folder_lock);
    if (!folder[0]) {
        wchar_t base[PATH_CAP];
        int n = plat_env_get(L"CONQUEROR_STATE_DIR", base, PATH_CAP);
        if (n <= 0 || n >= PATH_CAP) {
            wchar_t *local = plat_known_folder(PLAT_FOLDER_LOCAL_APPDATA, 0);
            n = local ? swprintf(base, PATH_CAP, L"%ls" PLAT_SEPW PLAT_APP_FOLDER, local) : -1;
            free(local);
        }
        if (n > 0 && swprintf(folder, PATH_CAP, L"%ls" PLAT_SEPW L"covers", base) > 0) {
            if (plat_attrs(folder) == PLAT_ATTR_INVALID) plat_make_dirs(folder);
        } else {
            folder[0] = 0;
        }
    }
    int n = folder[0] ? swprintf(out, (size_t)cap, L"%ls", folder) : -1;
    plat_unlock(&folder_lock);
    return n > 0 && n < cap;
}

/* A file of the cache folder: "<prefix><hash><suffix>". */
bool covers_file(wchar_t *out, int cap, const wchar_t *prefix, uint64_t hash, const wchar_t *suffix) {
    wchar_t dir[PATH_CAP];
    if (!covers_folder(dir, PATH_CAP)) return false;
    int n = swprintf(out, (size_t)cap, L"%ls" PLAT_SEPW L"%ls%016llx%ls", dir, prefix, (unsigned long long)hash, suffix);
    return n > 0 && n < cap;
}

bool covers_exists(const wchar_t *path) {
    uint32_t a = plat_attrs(path);
    return a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY);
}

/* A small text file into buf (NUL-terminated); false when it is not there. */
bool covers_read_small(const wchar_t *path, char *buf, size_t cap) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return false;
    uint32_t got = 0;
    bool ok = plat_file_read(f, buf, (uint32_t)(cap - 1), &got);
    plat_file_close(f);
    buf[ok ? got : 0] = 0;
    return ok;
}

/* Writes data to a temporary file next to path, then puts it in place, so that a reader never sees half a file. */
bool covers_write_file(const wchar_t *path, const void *data, size_t n) {
    wchar_t tmp[PATH_CAP];
    if (swprintf(tmp, PATH_CAP, L"%ls.%u.tmp", path, (unsigned)plat_process_id()) < 0) return false;
    PlatFile *f = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    if (!f) return false;
    bool ok = plat_file_write_all(f, data, n);
    plat_file_close(f);
    if (ok) ok = plat_move(tmp, path, PLAT_MOVE_REPLACE);
    if (!ok) plat_delete_file(tmp);
    return ok;
}

static PlatLock settings_lock;
static struct { bool known, on, youtube; uint64_t at; } settings;

static bool settings_path(wchar_t *out) {
    wchar_t dir[PATH_CAP];
    return covers_folder(dir, PATH_CAP) && swprintf(out, PATH_CAP, L"%ls" PLAT_SEPW L"settings.txt", dir) > 0;
}

/* Reads the switches again after a second: the other process can change them. Under settings_lock. */
static void read_settings(void) {
    uint64_t now = plat_ticks_ms();
    if (settings.known && now - settings.at <= 1000) return;
    wchar_t path[PATH_CAP];
    char text[256] = "";
    if (!settings_path(path) || !covers_read_small(path, text, sizeof text)) text[0] = 0;
    settings.on = !strstr(text, "find=off");
    settings.youtube = !strstr(text, "youtube=off");
    settings.known = true;
    settings.at = now;
}

bool covers_enabled(void) {
    plat_lock(&settings_lock);
    read_settings();
    bool on = settings.on;
    plat_unlock(&settings_lock);
    return on;
}

bool covers_youtube_enabled(void) {
    plat_lock(&settings_lock);
    read_settings();
    bool on = settings.on && settings.youtube;
    plat_unlock(&settings_lock);
    return on;
}

static void set(bool find, bool on) {
    wchar_t path[PATH_CAP];
    char text[64];
    if (!settings_path(path)) return;
    plat_lock(&settings_lock);
    read_settings();
    if (find) settings.on = on;
    else settings.youtube = on;
    snprintf(text, sizeof text, "find=%s\nyoutube=%s\n", settings.on ? "on" : "off", settings.youtube ? "on" : "off");
    covers_write_file(path, text, strlen(text));
    settings.at = plat_ticks_ms();
    plat_unlock(&settings_lock);
}

void covers_set_enabled(bool on) { set(true, on); }
void covers_set_youtube(bool on) { set(false, on); }

/* The song of a file, from its f- record, when its size and time are the same. */
static bool file_record(uint64_t ph, uint64_t size, uint64_t mtime, uint64_t *song) {
    wchar_t path[PATH_CAP];
    char text[128];
    if (!covers_file(path, PATH_CAP, L"f-", ph, L".txt") || !covers_read_small(path, text, sizeof text)) return false;
    unsigned long long s = 0, m = 0, k = 0;
    if (sscanf(text, "%llu %llu %llx", &s, &m, &k) != 3) return false;
    if (s != size || m != mtime) return false;
    *song = k;
    return true;
}

static void write_file_record(uint64_t ph, uint64_t size, uint64_t mtime, uint64_t song) {
    wchar_t path[PATH_CAP];
    char text[128];
    if (!covers_file(path, PATH_CAP, L"f-", ph, L".txt")) return;
    int n = snprintf(text, sizeof text, "%llu %llu %016llx\n", (unsigned long long)size, (unsigned long long)mtime,
                     (unsigned long long)song);
    if (n > 0) covers_write_file(path, text, (size_t)n);
}

/* ---- other picture formats ---- */

#define COVER_SIDE COVERS_SIDE

/* The first bytes of a file are a JPEG or PNG picture. */
static bool file_is_picture(const wchar_t *path) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return false;
    unsigned char head[8];
    uint32_t got = 0;
    bool ok = plat_file_read(f, head, sizeof head, &got) && covers_is_picture(head, got);   /* 3 bytes for a JPEG */
    plat_file_close(f);
    return ok;
}

/* Any picture that Windows can read (WebP, BMP, TIFF, HEIC, ...) as a JPEG of COVER_SIDE pixels or less. */
static bool to_jpeg(const wchar_t *src, const wchar_t *dst) {
    int w = 0, h = 0;
    if (!plat_image_size(src, &w, &h) || w <= 0 || h <= 0) return false;
    if (w > COVER_SIDE || h > COVER_SIDE) {
        double k = (double)COVER_SIDE / (w > h ? w : h);
        w = (int)(w * k + 0.5);
        h = (int)(h * k + 0.5);
        if (w < 1) w = 1;
        if (h < 1) h = 1;
    }
    return plat_image_write(src, dst, PLAT_IMG_JPEG, w, h, 90);
}

/* to_jpeg with COM on this thread (the player calls it on its window thread). */
static bool to_jpeg_com(const wchar_t *src, const wchar_t *dst) {
    bool com = plat_thread_os_begin(PLAT_APARTMENT_UI);   /* false: COM is there already, in another mode */
    bool ok = to_jpeg(src, dst);
    if (com) plat_thread_os_end();
    return ok;
}

/* ---- a picture next to the song ---- */

/* "<song>.jpg" (yt-dlp --write-thumbnail), then the picture of the album folder. */
static const wchar_t *const beside_names[] = { NULL, L"cover", L"folder", L"front", L"album" };
static const wchar_t *const beside_exts[] = { L"jpg", L"jpeg", L"png", L"webp" };
#define BESIDE_COUNT (5 * 4)

/* The path of the candidate i (0 to BESIDE_COUNT - 1) of a song. */
static bool beside_path(const wchar_t *song, int i, wchar_t *out, int cap) {
    const wchar_t *slash = wcsrchr(song, PLAT_SEP);
    if (!slash) return false;
    const wchar_t *name = beside_names[i / 4], *ext = beside_exts[i % 4];
    int n;
    if (name) {
        n = swprintf(out, (size_t)cap, L"%.*ls" PLAT_SEPW L"%ls.%ls", (int)(slash - song), song, name, ext);
    } else {
        const wchar_t *dot = wcsrchr(slash, L'.');
        int len = dot ? (int)(dot - song) : (int)wcslen(song);
        n = swprintf(out, (size_t)cap, L"%.*ls.%ls", len, song, ext);
    }
    return n > 0 && n < cap;
}

/* The index of the first candidate that is there, or -1. */
static int beside_find(const wchar_t *song) {
    wchar_t path[PATH_CAP];
    for (int i = 0; i < BESIDE_COUNT; i++)
        if (beside_path(song, i, path, PATH_CAP) && wcscmp(path, song) && covers_exists(path)) return i;
    return -1;
}

bool covers_beside(const wchar_t *song, wchar_t *picture, int cap) {
    int i = beside_find(song);
    return i >= 0 && beside_path(song, i, picture, cap);
}

bool covers_readable(const wchar_t *picture, wchar_t *out, int cap) {
    if (file_is_picture(picture)) return swprintf(out, (size_t)cap, L"%ls", picture) > 0;
    return covers_file(out, cap, L"t-", path_hash(picture), L".jpg") && to_jpeg_com(picture, out);
}

/* ---- the covers that the user chose ---- */

#define OWN_NAME 48   /* "u-<16 hex>-<16 hex>.jpg" */

/* The full path of a file of the cache folder from its name. */
static bool cache_named(const char *name, wchar_t *out, int cap) {
    wchar_t dir[PATH_CAP];
    if (!covers_folder(dir, PATH_CAP)) return false;
    int n = swprintf(out, (size_t)cap, L"%ls" PLAT_SEPW, dir);
    if (n <= 0 || n + (int)strlen(name) >= cap) return false;
    for (const char *c = name; *c; c++) out[n++] = (wchar_t)(unsigned char)*c;
    out[n] = 0;
    return true;
}

/* The name of the picture in the u- record of a file, when the picture is there. The record holds a name of the
 * cache folder only (no folder parts). */
static bool own_name(uint64_t ph, char name[OWN_NAME]) {
    wchar_t path[PATH_CAP];
    char text[128];
    if (!covers_file(path, PATH_CAP, L"u-", ph, L".txt") || !covers_read_small(path, text, sizeof text)) return false;
    size_t n = strcspn(text, "\r\n");
    text[n] = 0;
    if (n < 3 || n >= OWN_NAME || strncmp(text, "u-", 2)) return false;
    for (size_t i = 0; i < n; i++)
        if (!strchr("0123456789abcdefgjnpu-.", text[i]) || (text[i] == '.' && text[i + 1] == '.')) return false;
    memcpy(name, text, n + 1);
    return cache_named(name, path, PATH_CAP) && covers_exists(path);
}

#define MEMO 512
static PlatLock memo_lock;
static struct Memo {
    uint64_t ph, size, mtime, song, at;
    bool used, found;
    char own[OWN_NAME];   /* the cover that the user chose, or "" */
    int beside;           /* else a picture next to the song (beside_path), or -1: the cover from the internet */
} memo[MEMO];

/* The memory of a file is not correct after a change of its own cover. */
static void forget(uint64_t ph) {
    plat_lock(&memo_lock);
    if (memo[ph % MEMO].ph == ph) memo[ph % MEMO].used = false;
    plat_unlock(&memo_lock);
}

bool covers_own(const wchar_t *song, wchar_t *picture, int cap) {
    char name[OWN_NAME];
    return own_name(path_hash(song), name) && cache_named(name, picture, cap);
}

int covers_set_own(const wchar_t *song, const wchar_t *picture) {
    PlatFile *f = plat_file_open(picture, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return -1;
    uint64_t size = 0;
    bool sized = plat_file_size(f, &size);
    if (!sized || size == 0) { plat_file_close(f); return sized ? 0 : -1; }
    unsigned char *bytes = NULL;
    bool ok = true;
    if (size <= PICTURE_MAX) {   /* a JPEG or PNG is copied; another format is converted (to_jpeg) */
        bytes = malloc((size_t)size);
        ok = bytes && plat_file_read_all(f, bytes, (size_t)size);
    }
    plat_file_close(f);
    if (!ok) { free(bytes); return -1; }
    bool copy_bytes = bytes && covers_is_picture(bytes, (size_t)size);

    /* a new name each time: Bare keeps a picture by its path, so the same name would show the old picture */
    uint64_t ph = path_hash(song), stamp = plat_time_now();
    const char *ext = copy_bytes && bytes[0] != 0xFF ? "png" : "jpg";
    char name[OWN_NAME], old[OWN_NAME];
    wchar_t path[PATH_CAP], record[PATH_CAP];
    bool had = own_name(ph, old);
    do {
        snprintf(name, sizeof name, "u-%016llx-%016llx.%s", (unsigned long long)ph, (unsigned long long)stamp++, ext);
        ok = cache_named(name, path, PATH_CAP);
    } while (ok && covers_exists(path));
    if (!ok) { free(bytes); return -1; }
    if (copy_bytes) ok = covers_write_file(path, bytes, (size_t)size);
    else if (!to_jpeg_com(picture, path)) { free(bytes); return 0; }   /* not a picture that Windows can read */
    free(bytes);
    char text[OWN_NAME + 2];
    int n = snprintf(text, sizeof text, "%s\n", name);
    if (ok) ok = covers_file(record, PATH_CAP, L"u-", ph, L".txt") && covers_write_file(record, text, (size_t)n);
    if (!ok) { plat_delete_file(path); return -1; }
    if (had && strcmp(old, name) && cache_named(old, path, PATH_CAP)) plat_delete_file(path);
    forget(ph);
    return 1;
}

bool covers_is_own(const wchar_t *picture) {
    const wchar_t *name = wcsrchr(picture, PLAT_SEP);
    name = name ? name + 1 : picture;
    return name[0] == L'u' && name[1] == L'-';
}

bool covers_remove_own(const wchar_t *song) {
    uint64_t ph = path_hash(song);
    char name[OWN_NAME];
    wchar_t path[PATH_CAP];
    bool had = own_name(ph, name);
    if (had && cache_named(name, path, PATH_CAP)) plat_delete_file(path);
    if (covers_file(path, PATH_CAP, L"u-", ph, L".txt")) plat_delete_file(path);
    forget(ph);
    return had;
}

bool covers_cached(const wchar_t *path, uint64_t size, uint64_t mtime, wchar_t *picture, int cap) {
    uint64_t ph = path_hash(path), now = plat_ticks_ms();
    plat_lock(&memo_lock);
    struct Memo *m = &memo[ph % MEMO];
    bool fresh = m->used && m->ph == ph && m->size == size && m->mtime == mtime &&
                 now - m->at < (m->found ? 30000u : 3000u);   /* the player can add a cover at any time */
    if (!fresh) {
        uint64_t song = 0;
        wchar_t pic[PATH_CAP];
        struct Memo fill = { ph, size, mtime, 0, now, true, false, { 0 }, -1 };
        if (own_name(ph, fill.own)) fill.found = true;   /* the cover that the user chose wins */
        else if ((fill.beside = beside_find(path)) >= 0) fill.found = true;
        else fill.found = file_record(ph, size, mtime, &song) && song && covers_file(pic, PATH_CAP, L"k-", song, L".jpg") &&
                          covers_exists(pic);
        fill.song = song;
        *m = fill;
    }
    bool found = m->found;
    uint64_t song = m->song;
    char own[OWN_NAME];
    memcpy(own, m->own, sizeof own);
    int beside = m->beside;
    plat_unlock(&memo_lock);
    if (!found) return false;
    if (own[0]) return cache_named(own, picture, cap);
    if (beside >= 0) return beside_path(path, beside, picture, cap);
    return covers_file(picture, cap, L"k-", song, L".jpg");
}

/* ---- the search ------------------------------------------------------------------------------------------------ */

static struct {
    PlatLock lock;
    PlatCond wake;
    PlatThread *thread;
    bool quit, pending;
    unsigned gen;                  /* of the newest request */
    wchar_t path[PATH_CAP];
    uint64_t size, mtime;
    CoverSong tags;
    bool have_tags;
    CoversState state;
    wchar_t picture[PATH_CAP];
} W;

static bool stale(unsigned gen) {
    plat_lock(&W.lock);
    bool s = W.quit || W.gen != gen;
    plat_unlock(&W.lock);
    return s;
}

/* Who can stop a search. */
typedef struct Stop { bool (*f)(void *ctx); void *ctx; } Stop;
static bool stopped(const Stop *q) { return q->f && q->f(q->ctx); }
static bool newer(void *ctx) { return stale(*(const unsigned *)ctx); }

/* Downloads a picture into the cache as the picture of the song. 1 saved, 0 no picture there, -1 no answer. */
static int save_picture(const char *url, uint64_t song, const Stop *q) {
    PlatHttpResult res;
    int r = web_get(url, PICTURE_MAX, q->f, q->ctx, &res);
    if (r <= 0) return r;
    int ok = 0;
    wchar_t path[PATH_CAP];
    if (res.size >= PICTURE_MIN && covers_is_picture(res.body, res.size) && covers_file(path, PATH_CAP, L"k-", song, L".jpg"))
        ok = covers_write_file(path, res.body, res.size) ? 1 : -1;
    if (ok > 0) ytcover_forget(song);
    free(res.body);
    return ok;
}

/* ---- the cover of the album, when no source has the song ---- */

/* The words of two names are the same, or one has only some words more in brackets. */
static bool same_name(const char *a, const char *b) {
    char x[COVERS_TEXT], y[COVERS_TEXT];
    covers_normalise(a ? a : "", x, sizeof x);
    covers_normalise(b ? b : "", y, sizeof y);
    return x[0] && !strcmp(x, y);
}

int covers_pick_album(const char *json, size_t len, const char *artist, const char *album, char *url, size_t cap) {
    JsonNode *root = json_parse(json, len);
    const JsonNode *groups = json_get(root, "release-groups"), *results = json_get(root, "results");
    int n = groups || results ? 0 : -1;
    for (const JsonNode *r = groups ? groups->child : NULL; r && n <= 0; r = r->next) {   /* MusicBrainz */
        const char *id = json_get_str(r, "id");
        const JsonNode *credit = json_get(r, "artist-credit");
        if (id && strlen(id) == 36 && same_name(json_get_str(r, "title"), album) && credit && same_name(json_get_str(credit->child, "name"), artist))
            n = snprintf(url, cap, "https://coverartarchive.org/release-group/%s/front-1200", id);
    }
    for (const JsonNode *r = results ? results->child : NULL; r && n <= 0; r = r->next) {   /* iTunes */
        const char *art = json_get_str(r, "artworkUrl100"), *name = json_get_str(r, "collectionName"), *small = art ? strstr(art, "100x100bb") : NULL;
        char title[COVERS_TEXT];
        snprintf(title, sizeof title, "%s", name ? name : "");
        char *tail = strstr(title, " - Single");
        if (!tail) tail = strstr(title, " - EP");
        if (tail) *tail = 0;
        if (small && same_name(title, album) && same_name(json_get_str(r, "artistName"), artist))
            n = snprintf(url, cap, "%.*s1200x1200bb%s", (int)(small - art), art, small + 9);
    }
    json_free(root);
    return n > 0 && (size_t)n < cap ? 1 : n < 0 ? -1 : 0;
}

/* The picture of an album becomes the picture of the song. 1, 0 or -1 as web_get. */
static int search_album(const CoverSong *s, uint64_t song, const Stop *q) {
    char a[COVERS_TEXT], b[COVERS_TEXT], term[COVERS_TEXT * 2 + 48], enc[COVERS_TEXT * 6 + 160], url[2048], pic[2048];
    covers_normalise(s->artist, a, sizeof a);
    covers_normalise(s->album, b, sizeof b);
    if (!a[0] || !b[0]) return 0;
    int answer = 0;
    for (int source = 0; source < 2; source++) {
        if (source) snprintf(term, sizeof term, "releasegroup:\"%s\" AND artist:\"%s\"", b, a);
        else snprintf(term, sizeof term, "%s %s", a, b);
        web_encode(term, enc, sizeof enc);
        snprintf(url, sizeof url, source ? "https://musicbrainz.org/ws/2/release-group?fmt=json&limit=10&query=%s"
                                         : "https://itunes.apple.com/search?media=music&entity=album&limit=10&term=%s", enc);
        PlatHttpResult res;
        int r = web_get(url, ANSWER_MAX, q->f, q->ctx, &res);
        if (r > 0) {
            r = covers_pick_album(res.body, res.size, s->artist, s->album, pic, sizeof pic);
            free(res.body);
            if (r > 0) r = save_picture(pic, song, q);
        }
        if (r > 0) return 1;
        if (r < 0) answer = -1;
    }
    return answer;
}

typedef enum { KEY_FOUND, KEY_NOT_FOUND, KEY_OFFLINE, KEY_STOPPED } KeyResult;

static KeyResult search_song(const CoverSong *s, const Stop *q) {
    uint64_t song = covers_song_hash(s);
    wchar_t path[PATH_CAP];
    if (covers_file(path, PATH_CAP, L"k-", song, L".jpg") && covers_exists(path)) return KEY_FOUND;
    char text[64];
    if (covers_file(path, PATH_CAP, L"n-", song, L".txt") && covers_read_small(path, text, sizeof text)) {
        unsigned long long at = strtoull(text, NULL, 10);
        if (at && plat_time_now() - at < NOT_FOUND_FOR) return KEY_NOT_FOUND;
    }

    bool answered = false, failed = false;
    char url[2048], pic[2048];
    for (int source = 0; source < 3; source++) {
        if (stopped(q)) return KEY_STOPPED;
        bool made = source == 0 ? covers_url_itunes(s, url, sizeof url)
                  : source == 1 ? covers_url_deezer(s, url, sizeof url) : covers_url_musicbrainz(s, url, sizeof url);
        if (!made) continue;
        PlatHttpResult res;
        int r = web_get(url, ANSWER_MAX, q->f, q->ctx, &res);
        if (r < 0) { failed = true; continue; }
        if (r == 0) { answered = true; continue; }
        int got;
        if (source < 2) {
            got = source == 0 ? covers_pick_itunes(res.body, res.size, s, pic, sizeof pic)
                              : covers_pick_deezer(res.body, res.size, s, pic, sizeof pic);
            /* Deezer gives an empty list for every search where it is not open (India): that says nothing */
            bool empty = source == 1 && got == 0 && strstr(res.body, "\"data\":[]");
            free(res.body);
            if (got < 0) { failed = true; continue; }
            if (empty) continue;
            answered = true;
            if (got) {
                int saved = save_picture(pic, song, q);
                if (saved > 0) return KEY_FOUND;
                if (saved < 0) failed = true;
            }
        } else {
            char ids[3][40];
            got = covers_pick_musicbrainz(res.body, res.size, s, ids, 3);
            free(res.body);
            if (got < 0) { failed = true; continue; }
            answered = true;
            for (int i = 0; i < got; i++) {
                if (stopped(q)) return KEY_STOPPED;
                snprintf(pic, sizeof pic, "https://coverartarchive.org/release-group/%s/front-1200", ids[i]);
                int saved = save_picture(pic, song, q);
                if (saved > 0) return KEY_FOUND;
                if (saved < 0) failed = true;
            }
        }
    }
    if (answered && !failed && covers_file(path, PATH_CAP, L"n-", song, L".txt")) {
        int n = snprintf(text, sizeof text, "%llu\n", (unsigned long long)plat_time_now());
        if (n > 0) covers_write_file(path, text, (size_t)n);
    }
    return answered ? KEY_NOT_FOUND : KEY_OFFLINE;
}

static void add_key(CoverSong keys[4], int *n, const CoverSong *k) {
    char a[COVERS_TEXT], t[COVERS_TEXT];
    normalised(k, a, t);
    if (!t[0] || *n >= 4) return;
    uint64_t h = covers_song_hash(k);
    for (int i = 0; i < *n; i++)
        if (covers_song_hash(&keys[i]) == h) return;
    keys[(*n)++] = *k;
}

static CoversState search(const wchar_t *file, uint64_t size, uint64_t mtime, const CoverSong *tags, const Stop *q,
                          wchar_t *picture) {
    uint64_t ph = path_hash(file), song = 0;
    if (file_record(ph, size, mtime, &song) && !song) return COVERS_NOT_FOUND;   /* the user said that the cover was wrong (covers_reject) */
    if (song && covers_file(picture, PATH_CAP, L"k-", song, L".jpg") && covers_exists(picture))
        return COVERS_FOUND;

    /* the keys, the most exact first: the tags; "Artist - Title" in the file name; then the words of the file name
     * in any order ("Mask off-Future"), and the words of the title tag */
    CoverSong keys[4], k;
    int nkeys = 0;
    double duration = tags ? tags->duration : 0;
    if (tags && tags->title[0]) add_key(keys, &nkeys, tags);
    char name[PATH_CAP * 3];
    plat_utf16_to_utf8(file, -1, name, sizeof name);
    CoverSong from_name;
    if (covers_song_from_name(name, &from_name)) {
        from_name.duration = duration;
        if (from_name.artist[0]) add_key(keys, &nkeys, &from_name);
        k = (CoverSong){ .duration = duration, .loose = true };
        snprintf(k.title, sizeof k.title, "%s%s%s", from_name.artist, from_name.artist[0] ? " " : "", from_name.title);
        add_key(keys, &nkeys, &k);
    }
    if (tags && tags->title[0]) {
        k = (CoverSong){ .duration = duration, .loose = true };
        snprintf(k.title, sizeof k.title, "%s", tags->title);
        add_key(keys, &nkeys, &k);
    }

    bool not_found = false;
    for (int i = 0; i < nkeys; i++) {
        KeyResult r = search_song(&keys[i], q);
        if (r == KEY_STOPPED) return COVERS_BUSY;
        if (r == KEY_FOUND) {
            song = covers_song_hash(&keys[i]);
            write_file_record(ph, size, mtime, song);
            forget(ph);
            return covers_file(picture, PATH_CAP, L"k-", song, L".jpg") ? COVERS_FOUND : COVERS_NOT_FOUND;
        }
        if (r == KEY_NOT_FOUND) not_found = true;
    }
    if (stopped(q)) return COVERS_BUSY;
    if (nkeys && tags && tags->album[0]) {
        char text[64];
        song = covers_song_hash(&keys[0]);
        wchar_t none[PATH_CAP];
        bool known = covers_file(none, PATH_CAP, L"a-", song, L".txt") && covers_read_small(none, text, sizeof text) &&
                     plat_time_now() - strtoull(text, NULL, 10) < NOT_FOUND_FOR;
        int r = known ? 0 : search_album(tags, song, q);
        if (r > 0) {
            write_file_record(ph, size, mtime, song);
            forget(ph);
            return covers_file(picture, PATH_CAP, L"k-", song, L".jpg") ? COVERS_FOUND : COVERS_NOT_FOUND;
        }
        if (!r && !known) {
            int n = snprintf(text, sizeof text, "%llu\n", (unsigned long long)plat_time_now());
            if (n > 0) covers_write_file(none, text, (size_t)n);
        }
        if (stopped(q)) return COVERS_BUSY;
    }
    if (covers_youtube_enabled()) {
        const CoverSong *exact = NULL;
        for (int i = 0; i < nkeys && !exact; i++) if (!keys[i].loose && keys[i].artist[0]) exact = &keys[i];
        char id[YT_ID];
        covers_video_id(file, id);
        YtAnswer a = ytcover_find(id, duration, exact, &song, q->f, q->ctx);
        if (a == YT_STOPPED) return COVERS_BUSY;
        if (a == YT_FOUND) {
            write_file_record(ph, size, mtime, song);
            forget(ph);
            return covers_file(picture, PATH_CAP, L"k-", song, L".jpg") ? COVERS_FOUND : COVERS_NOT_FOUND;
        }
    }
    return not_found || !nkeys ? COVERS_NOT_FOUND : COVERS_OFFLINE;
}

bool covers_video_id(const wchar_t *file, char id[12]) {
    char *text = malloc(PATH_CAP * 3);
    bool found = text && plat_utf16_to_utf8(file, -1, text, PATH_CAP * 3) > 0 && ytcover_id(text, id);
    PlatStat st;
    /* the comment of the file: yt-dlp writes the address there. A file that is only online stays online */
    if (text && !found && plat_stat(file, &st) && !(st.attrs & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS))) {
        bool com = plat_thread_os_begin(PLAT_APARTMENT_UI);
        PlatProps *p = plat_props_open(file, false);
        found = p && plat_props_get(p, "System.Comment", text, PATH_CAP * 3) && ytcover_id_link(text, id);
        if (p) plat_props_close(p);
        if (com) plat_thread_os_end();
    }
    if (!found) id[0] = 0;
    free(text);
    return found;
}

void covers_reject(const wchar_t *path, uint64_t size, uint64_t mtime) {
    uint64_t ph = path_hash(path), song = 0;
    if (file_record(ph, size, mtime, &song) && song) ytcover_reject(song);
    write_file_record(ph, size, mtime, 0);
    forget(ph);
}

bool covers_is_cache(const wchar_t *picture) {
    wchar_t dir[PATH_CAP];
    const wchar_t *name = wcsrchr(picture, PLAT_SEP);
    return name && name[1] == L'k' && name[2] == L'-' && covers_folder(dir, PATH_CAP) && !wcsncmp(dir, picture, wcslen(dir));
}

CoversSource covers_source(const wchar_t *picture) {
    const wchar_t *name = wcsrchr(picture, PLAT_SEP);
    if (!name || !covers_is_cache(picture)) return COVERS_FROM_DATABASE;
    return ytcover_source(wcstoull(name + 3, NULL, 16));
}

CoversState covers_find(const wchar_t *path, uint64_t size, uint64_t mtime, const CoverSong *tags, bool (*stop)(void *ctx), void *ctx, wchar_t *picture, int cap) {
    wchar_t *found = calloc(PATH_CAP, sizeof *found);
    if (!found) return COVERS_OFFLINE;
    Stop q = { stop, ctx };
    CoversState st = search(path, size, mtime, tags, &q, found);
    if (picture && cap > 0) swprintf(picture, (size_t)cap, L"%ls", st == COVERS_FOUND ? found : L"");
    free(found);
    return st;
}

bool covers_keep(const wchar_t *path, uint64_t size, uint64_t mtime, const CoverSong *song, const char *url, bool (*stop)(void *ctx), void *ctx) {
    Stop q = { stop, ctx };
    uint64_t h = covers_song_hash(song);
    if (save_picture(url, h, &q) <= 0) return false;
    write_file_record(path_hash(path), size, mtime, h);
    return true;
}

void covers_moved(const wchar_t *path, uint64_t old_size, uint64_t old_mtime, uint64_t size, uint64_t mtime) {
    uint64_t ph = path_hash(path), song = 0;
    if (file_record(ph, old_size, old_mtime, &song)) write_file_record(ph, size, mtime, song);
}

static unsigned worker(void *arg) {
    (void)arg;
    wchar_t *path = malloc(sizeof(wchar_t) * PATH_CAP), *picture = malloc(sizeof(wchar_t) * PATH_CAP);
    if (!path || !picture) { free(path); free(picture); return 1; }
    plat_lock(&W.lock);
    for (;;) {
        while (!W.pending && !W.quit) plat_cond_wait(&W.wake, &W.lock, PLAT_FOREVER);
        if (W.quit) break;
        W.pending = false;
        unsigned gen = W.gen;
        wcscpy(path, W.path);
        uint64_t size = W.size, mtime = W.mtime;
        CoverSong tags = W.tags;
        bool have_tags = W.have_tags;
        plat_unlock(&W.lock);

        picture[0] = 0;
        Stop q = { newer, &gen };
        CoversState st = search(path, size, mtime, have_tags ? &tags : NULL, &q, picture);

        plat_lock(&W.lock);
        if (W.gen == gen && st != COVERS_BUSY) {
            W.state = st;
            wcscpy(W.picture, st == COVERS_FOUND ? picture : L"");
        }
    }
    plat_unlock(&W.lock);
    free(path);
    free(picture);
    return 0;
}

void covers_start(const wchar_t *path, uint64_t size, uint64_t mtime, const CoverSong *tags) {
    plat_lock(&W.lock);
    if (!W.thread && !W.quit) W.thread = plat_thread_start(worker, NULL);
    W.gen++;
    W.pending = true;
    swprintf(W.path, PATH_CAP, L"%ls", path);
    W.size = size;
    W.mtime = mtime;
    W.have_tags = tags != NULL;
    if (tags) W.tags = *tags;
    W.state = W.thread ? COVERS_BUSY : COVERS_OFFLINE;
    W.picture[0] = 0;
    plat_cond_wake(&W.wake);
    plat_unlock(&W.lock);
}

CoversState covers_poll(wchar_t *picture, int cap) {
    plat_lock(&W.lock);
    CoversState st = W.state;
    if (picture && cap > 0) swprintf(picture, (size_t)cap, L"%ls", W.picture);
    plat_unlock(&W.lock);
    return st;
}

void covers_shutdown(void) {
    plat_lock(&W.lock);
    W.quit = true;
    plat_cond_wake(&W.wake);
    PlatThread *t = W.thread;
    W.thread = NULL;
    plat_unlock(&W.lock);
    if (t) {
        plat_thread_join(t, 200);   /* a request that runs ends with the process */
        plat_thread_free(t);
    }
}
