/* libname.c: the pure parser of film, episode and song names (see libname.h).
 * A part of a path goes into a bounded buffer (valid UTF-8, one kind of space), then splits into words with their
 * offsets. The parser finds the marks (year, release tag, episode number) in the words. A title is a slice of the
 * buffer before the first mark. All work is linear, because a name can be hostile. */
#include "libname.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "plat/plat_base.h"

enum { NB = 1024, MAXT = 128, DEPTH = 4, YEAR_MAX = 2045 };   /* a larger number is a part of the title: "Blade Runner 2049" */

typedef struct Span { const char *p; size_t n; } Span;
typedef struct Tok { int off, len; } Tok;
typedef struct Name {
    char s[NB];
    int  len, n;
    Tok  t[MAXT];
    bool tag_in_brackets;     /* a dropped [group] held a release tag */
} Name;
typedef struct Mark { int tok, season, ep, to, part; } Mark;   /* season -1: the name gives none; part: offset in s */

/* ---- Characters ---- */

static bool is_sep(char c) { return c == '/' || c == PLAT_SEPC; }
static bool digit(char c) { return c >= '0' && c <= '9'; }
static int  low(char c) { return c >= 'A' && c <= 'Z' ? c + 32 : (unsigned char)c; }
static bool alnum(char c) { return digit(c) || (low(c) >= 'a' && low(c) <= 'z') || (unsigned char)c >= 0x80; }

/* The length of the valid UTF-8 character at p, or 0. */
static int u8_next(const char *p, size_t n, uint32_t *cp) {
    const unsigned char *u = (const unsigned char *)p;
    if (!n) return 0;
    if (u[0] < 0x80) { *cp = u[0]; return 1; }
    int len = u[0] >= 0xF0 ? 4 : u[0] >= 0xE0 ? 3 : 2;
    if (u[0] < 0xC2 || u[0] > 0xF4 || (size_t)len > n) return 0;
    uint32_t c = u[0] & (0x7F >> len);
    for (int i = 1; i < len; i++) {
        if ((u[i] & 0xC0) != 0x80) return 0;
        c = (c << 6) | (u[i] & 0x3F);
    }
    if ((len == 3 && (c < 0x800 || (c >= 0xD800 && c <= 0xDFFF))) || (len == 4 && (c < 0x10000 || c > 0x10FFFF))) return 0;
    *cp = c;
    return len;
}

/* Copies whole characters only. A bad byte becomes '?', a control character becomes a space. */
static int u8_copy(char *out, int cap, const char *p, size_t n) {
    int len = 0;
    for (size_t i = 0; i < n; ) {
        uint32_t cp = 0;
        int k = u8_next(p + i, n - i, &cp), w = k ? k : 1;
        if (len + w >= cap) break;
        if (!k) out[len] = '?';
        else if (cp < 0x20 || cp == 0x7F) out[len] = ' ';
        else memcpy(out + len, p + i, (size_t)w);
        len += w;
        i += (size_t)w;
    }
    out[len] = 0;
    return len;
}

/* ---- Words ---- */

static bool word_is(const char *p, int n, const char *lit) {
    int i = 0;
    for (; i < n && lit[i]; i++) if (low(p[i]) != lit[i]) return false;
    return i == n && !lit[i];
}
static bool is(const Name *x, int i, const char *lit) {
    return i >= 0 && i < x->n && word_is(x->s + x->t[i].off, x->t[i].len, lit);
}
static bool in_list(const char *p, int n, const char *const *list) {
    for (; *list; list++) if (word_is(p, n, *list)) return true;
    return false;
}

/* Reads at most max digits at *i. Gives the number of digits, or 0 when there are none or more than max. */
static int num(const char *p, int n, int *i, int max, int *v) {
    int k = 0, r = 0;
    while (*i < n && digit(p[*i]) && k <= max) { r = r * 10 + (p[*i] - '0'); (*i)++; k++; }
    if (k > max) return 0;
    *v = r;
    return k;
}
static bool tok_num(const Name *x, int i, int max, int *v) {
    int at = 0;
    return i >= 0 && i < x->n && num(x->s + x->t[i].off, x->t[i].len, &at, max, v) && at == x->t[i].len;
}
static int year_at(const Name *x, int i) {
    int v;
    if (i < 0 || i >= x->n || x->t[i].len != 4 || !tok_num(x, i, 4, &v)) return 0;
    return v >= 1900 && v <= YEAR_MAX ? v : 0;
}

/* 2: a release tag. 1: a word that is a tag only next to a year or a sure tag. */
static int tag_word(const char *p, int n) {
    static const char *const sure[] = { "480p", "576p", "720p", "1080p", "1080i", "2160p", "4k", "uhd", "hdr10", "hdr10+",
        "dovi", "10bit", "bluray", "blu-ray", "brrip", "bdrip", "bdremux", "remux", "web-dl", "webrip", "hdtv", "dvdrip",
        "hdrip", "x264", "x265", "h264", "h.264", "h265", "h.265", "hevc", "avc", "av1", "xvid", "divx", "aac", "aac2",
        "aac2.0", "ac3", "eac3", "dd5.1", "ddp5.1", "dts", "dts-hd", "truehd", "flac", "mp3", NULL };
    static const char *const weak[] = { "web", "hdr", "dv", "sdr", "dvd", "cam", "atmos", "5.1", "7.1", "2.0", "proper",
        "repack", "extended", "unrated", "remastered", "imax", "multi", "dual", "subbed", "dubbed", "amzn", "nf", NULL };
    while (n && (p[n - 1] == '.' || p[n - 1] == ',')) n--;
    if (in_list(p, n, sure)) return 2;
    if (in_list(p, n, weak)) return 1;
    const char *dash = memchr(p, '-', (size_t)n);      /* "x264-GROUP" */
    return dash && in_list(p, (int)(dash - p), sure) ? 2 : 0;
}

static void split(Name *x) {
    x->n = 0;
    for (int i = 0; i < x->len && x->n < MAXT; ) {
        while (i < x->len && strchr(" ()", x->s[i])) i++;
        int a = i;
        while (i < x->len && !strchr(" ()", x->s[i])) i++;
        if (i > a) x->t[x->n++] = (Tok){ a, i - a };
    }
}

/* Fills x from one part of a path. brackets: drop [groups] and {groups}. */
static void load(Name *x, Span in, bool brackets) {
    x->len = u8_copy(x->s, NB, in.p, in.n);
    x->tag_in_brackets = false;
    char *s = x->s;
    int spaces = 0, joins = 0;
    for (int i = 0; i < x->len; i++) {
        if (s[i] == ' ') spaces++;
        if (s[i] == '_') s[i] = ' ';
    }
    /* A dot is a space when the name uses dots for that. "5.1" and "2.0" stay. */
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < x->len; i++) {
            if (s[i] != '.' || s[i + 1] == ' ') continue;
            bool version = i > 0 && digit(s[i - 1]) && digit(s[i + 1]) && !(i > 1 && digit(s[i - 2])) && !digit(s[i + 2]);
            if (version) continue;
            if (pass) s[i] = ' ';
            else if (i > 0 && s[i - 1] != ' ' && s[i + 1]) joins++;
        }
        if (joins <= spaces) break;
    }
    if (brackets) {
        char kept[NB];
        int open[32], from[32], depth = 0, n = 0;
        for (int i = 0; i < x->len; i++) {
            char c = s[i];
            if ((c == '[' || c == '{') && depth < 32) { open[depth] = n; from[depth++] = i + 1; }
            if ((c == ']' || c == '}') && depth) {
                depth--;
                int a = from[depth], len = i - a, at = 0, y = 0;
                n = open[depth];
                if (num(s + a, len, &at, 4, &y) == 4 && at == len && y >= 1900 && y <= YEAR_MAX) {   /* "[2014]" is a year */
                    kept[n++] = '(';
                    memcpy(kept + n, s + a, 4);
                    n += 4;
                    kept[n++] = ')';
                } else {
                    for (int j = a, w = a; j <= i; j++)
                        if (j == i || s[j] == ' ') { if (tag_word(s + w, j - w) == 2) x->tag_in_brackets = true; w = j + 1; }
                    kept[n++] = ' ';
                }
                continue;
            }
            kept[n++] = c;
        }
        bool text = false;
        for (int i = 0; i < n; i++) if (alnum(kept[i])) text = true;
        if (text) { memcpy(s, kept, (size_t)n); s[n] = 0; x->len = n; }
    }
    split(x);
}

/* ---- Titles ---- */

/* Removes double spaces, unmatched and empty brackets and the separators at the two ends. */
static void clean(char *s) {
    int open[LIBNAME_MAX], depth = 0, n = 0;
    bool drop[LIBNAME_MAX] = { false };
    int len = (int)strlen(s);
    for (int i = 0; i < len; i++) {
        if (s[i] == '(' || s[i] == '[') open[depth++] = i;
        else if (s[i] == ')' || s[i] == ']') {
            if (depth && s[open[depth - 1]] == (s[i] == ')' ? '(' : '[')) {
                if (open[--depth] == i - 1) drop[i] = drop[i - 1] = true;
            } else drop[i] = true;
        }
    }
    while (depth) drop[open[--depth]] = true;
    for (int i = 0; i < len; i++) {
        if (drop[i] || (s[i] == ' ' && (!n || s[n - 1] == ' '))) continue;
        s[n++] = s[i];
    }
    while (n && strchr(" -,", s[n - 1])) n--;
    s[n] = 0;
    int a = 0;
    while (s[a] && strchr(" -,", s[a])) a++;
    memmove(s, s + a, (size_t)(n - a) + 1);
}

static void put(char *out, const char *p, int n) {
    u8_copy(out, LIBNAME_MAX, p, n > 0 ? (size_t)n : 0);
    clean(out);
}
/* The text of x from the word a up to the word b. */
static void slice(char *out, const Name *x, int a, int b) {
    int from = a < x->n ? x->t[a].off : x->len, to = b < x->n ? x->t[b].off : x->len;
    if (a == 0) from = 0;
    put(out, x->s + from, to - from);
}
/* A title is never empty: the raw name, then the file name, then "?". */
static void fallback(char *title, Span stem, Span file) {
    if (!title[0]) put(title, stem.p, (int)(stem.n < NB ? stem.n : NB));
    if (!title[0]) u8_copy(title, LIBNAME_MAX, file.p, file.n);
    if (!title[0]) strcpy(title, "?");
}

/* ---- Paths ---- */

typedef struct Path { Span file, stem, dir[DEPTH]; int dirs; bool skip; } Path;   /* dir[0] is the parent */

/* inner: the folder is below another one. "Film/Other" has extras, and "Other" at the top is a folder of the user. */
static bool extra_folder(Span d, bool inner) {
    static const char *const names[] = { "sample", "samples", "trailer", "trailers", "extras", "featurettes",
        "behind the scenes", "deleted scenes", NULL };
    static const char *const inners[] = { "interviews", "shorts", "scenes", "other", NULL };
    char b[24];
    if (d.n >= sizeof b) return false;
    for (size_t i = 0; i < d.n; i++) b[i] = strchr("._-", d.p[i]) ? ' ' : d.p[i];
    return in_list(b, (int)d.n, names) || (inner && in_list(b, (int)d.n, inners));
}

static void split_path(const char *rel, Path *out) {
    memset(out, 0, sizeof *out);
    out->file = (Span){ "", 0 };
    int below = 0;
    for (const char *p = rel ? rel : ""; *p; ) {
        while (is_sep(*p)) p++;
        const char *a = p;
        while (*p && !is_sep(*p)) p++;
        if (p == a) break;
        if (out->file.n) {
            memmove(out->dir + 1, out->dir, (DEPTH - 1) * sizeof(Span));
            out->dir[0] = out->file;
            if (out->dirs < DEPTH) out->dirs++;
            if (extra_folder(out->file, below++ > 0)) out->skip = true;
        }
        out->file = (Span){ a, (size_t)(p - a) };
    }
    out->stem = out->file;
    for (size_t i = out->file.n; i-- > 1 && out->file.n - i <= 6; ) {
        if (out->file.p[i] == '.') { if (out->file.n - i > 1) out->stem.n = i; break; }
        if (!alnum(out->file.p[i])) break;
    }
}

/* The last word of the name is "sample" or "trailer". A year after the word keeps a film. */
static bool sample_name(Span s) {
    size_t e = s.n;
    while (e && strchr(" ._-()[]", s.p[e - 1])) e--;
    size_t a = e;
    while (a && !strchr(" ._-()[]", s.p[a - 1])) a--;
    return e - a < 16 && (word_is(s.p + a, (int)(e - a), "sample") || word_is(s.p + a, (int)(e - a), "trailer"));
}

/* ---- Marks ---- */

/* The season of a season folder, or -1. */
static int season_folder(const Name *x) {
    int v, at = 1;
    if (!x->n) return -1;
    const char *p = x->s + x->t[0].off;
    int n = x->t[0].len;
    if (x->n == 1 && is(x, 0, "specials")) return 0;
    if (x->n == 1 && low(p[0]) == 's' && num(p, n, &at, 2, &v) && at == n) return v;
    if ((is(x, 0, "season") || is(x, 0, "series")) && tok_num(x, 1, 2, &v)) {
        for (int i = 2; i < x->n; i++)
            if (!year_at(x, i) && tag_word(x->s + x->t[i].off, x->t[i].len) == 0) return -1;
        return v;
    }
    at = 6;
    if (x->n == 1 && n > 6 && (word_is(p, 6, "season") || word_is(p, 6, "series")) && num(p, n, &at, 2, &v) && at == n) return v;
    return -1;
}

/* "-E03", "E03", "-03" or "-1x03" after the first episode number. */
static void more_episodes(const char *p, int n, int *at, bool cross, Mark *m) {
    for (;;) {
        int i = *at, v, w;
        bool dash = i < n && p[i] == '-';
        if (dash) i++;
        bool e = i < n && low(p[i]) == 'e';
        if (e) i++;
        if ((!dash && !e) || !num(p, n, &i, 3, &v)) return;
        if (cross && !e && i < n && low(p[i]) == 'x') {
            i++;
            if (!num(p, n, &i, 3, &w)) return;
            v = w;
        }
        if (i < n && alnum(p[i])) return;
        if (v > m->ep) m->to = v;
        *at = i;
    }
}

/* A mark with a season: S01E02, "S01 E02", 1x02, "Season 1 Episode 2". */
static bool full_mark(const Name *x, int i, Mark *m) {
    const char *p = x->s + x->t[i].off;
    int n = x->t[i].len, at = 0, season, ep, next = i;
    bool cross = false;
    if (is(x, i, "season") && tok_num(x, i + 1, 2, &season) && is(x, i + 2, "episode") && tok_num(x, i + 3, 3, &ep)) {
        *m = (Mark){ i, season, ep, ep, x->t[i + 3].off + x->t[i + 3].len };
        return true;
    }
    if (low(p[0]) == 's') {
        at = 1;
        if (!num(p, n, &at, 2, &season)) return false;
        if (at < n && p[at] == '.') at++;
        if (at == n) {                              /* "S01 E02" */
            if (++next >= x->n) return false;
            p = x->s + x->t[next].off;
            n = x->t[next].len;
            at = 0;
        }
        if (at >= n || low(p[at]) != 'e') return false;
        at++;
        if (!num(p, n, &at, 3, &ep)) return false;
    } else {
        if (!num(p, n, &at, 2, &season) || at >= n || low(p[at]) != 'x') return false;
        at++;
        if (num(p, n, &at, 3, &ep) < 2) return false;      /* "16x9" is a shape */
        cross = true;
    }
    if (at < n && alnum(p[at]) && low(p[at]) != 'e') return false;
    *m = (Mark){ i, season, ep, ep, 0 };
    more_episodes(p, n, &at, cross, m);
    m->part = x->t[next].off + at;
    return true;
}

/* A mark with an episode number only. in_season: the parent is a season folder. */
static bool short_mark(const Name *x, int i, bool in_season, Mark *m) {
    const char *p = x->s + x->t[i].off;
    int n = x->t[i].len, at = 0, ep, k;
    if ((is(x, i, "episode") || is(x, i, "ep")) && tok_num(x, i + 1, 3, &ep)) {
        for (int j = i + 2; j < x->n && !in_season; j++)
            if (year_at(x, j)) return false;                /* "... Episode 1 (1999)" is a film */
        *m = (Mark){ i, -1, ep, ep, x->t[i + 1].off + x->t[i + 1].len };
        return true;
    }
    if (low(p[0]) == 'e') {
        at = n > 1 && low(p[1]) == 'p' ? 2 : 1;
        k = num(p, n, &at, 3, &ep);
        if (k >= 2 && (at == n || !alnum(p[at]) || low(p[at]) == 'e')) {
            *m = (Mark){ i, -1, ep, ep, 0 };
            more_episodes(p, n, &at, false, m);
            m->part = x->t[i].off + at;
            return true;
        }
        return false;
    }
    k = num(p, n, &at, 3, &ep);
    if (!k) return false;
    if (in_season && i == 0 && (at == n || p[at] == '.' || p[at] == '-')) {       /* "02 - Title" */
        if (at + 1 < n && p[at] == '.' && digit(p[at + 1])) return false;
        *m = (Mark){ i, -1, ep, ep, 0 };
        more_episodes(p, n, &at, false, m);
        m->part = x->t[i].off + at + (at < n && p[at] == '.');
        return true;
    }
    if (at + 1 < n && low(p[at]) == 'v' && digit(p[at + 1])) at += 2;              /* "05v2" */
    if (k < 2 || at != n || i < 2 || !is(x, i - 1, "-")) return false;            /* "Show Name - 05" */
    if (i + 1 < x->n && !is(x, i + 1, "-") && !tag_word(x->s + x->t[i + 1].off, x->t[i + 1].len)) return false;
    *m = (Mark){ i, -1, ep, ep, x->t[i].off + n };
    return true;
}

/* Sets tag[i] for each word that is a release tag. Gives the first one, or x->n. */
static int find_tags(const Name *x, bool *tag) {
    char cls[MAXT];
    bool year = false;
    for (int i = 0; i < x->n; i++) cls[i] = (char)tag_word(x->s + x->t[i].off, x->t[i].len);
    for (int i = 0; i + 1 < x->n; i++) {
        if ((is(x, i, "h") && (is(x, i + 1, "264") || is(x, i + 1, "265"))) || (is(x, i, "web") && is(x, i + 1, "dl")) ||
            (is(x, i, "blu") && is(x, i + 1, "ray"))) cls[i] = cls[i + 1] = 2;
        if ((is(x, i, "directors") || is(x, i, "director's")) && is(x, i + 1, "cut")) cls[i] = cls[i + 1] = 1;
    }
    for (int i = 0; i < x->n; i++) {
        tag[i] = cls[i] == 2 || (cls[i] == 1 && (year || (i && tag[i - 1])));
        if (i && year_at(x, i)) year = true;
    }
    for (int i = x->n - 2; i >= 0; i--) if (cls[i] && tag[i + 1]) tag[i] = true;
    for (int i = 0; i < x->n; i++) if (tag[i]) return i;
    return x->n;
}

/* The last year that has a title before it and is not the start of a date. Gives the word, or -1. */
static int find_year(const Name *x) {
    for (int i = x->n - 1; i > 0; i--) {
        int month, day;
        if (!year_at(x, i)) continue;
        if (i + 2 < x->n && x->t[i + 1].len == 2 && x->t[i + 2].len == 2 && tok_num(x, i + 1, 2, &month) &&
            tok_num(x, i + 2, 2, &day) && month >= 1 && month <= 12 && day >= 1 && day <= 31) continue;
        for (int j = 0; j < i; j++) if (!is(x, j, "-")) return i;
    }
    return -1;
}

/* The name and year of a series from the words before the word end. */
static void series_name(const Name *x, int end, char *title, int *year) {
    bool tag[MAXT];
    int cut = find_tags(x, tag), v;
    if (cut > end || cut == 0) cut = end;
    for (int i = 1; i < cut; i++) {
        Mark m;
        const char *p = x->s + x->t[i].off;
        int at = 1;
        bool season = low(p[0]) == 's' && num(p, x->t[i].len, &at, 2, &v) && at == x->t[i].len;
        if (season || ((is(x, i, "season") || is(x, i, "series")) && tok_num(x, i + 1, 2, &v)) || full_mark(x, i, &m))
            cut = i;
    }
    for (int i = cut - 1; i > 0; i--) {
        if (!year_at(x, i)) continue;
        *year = year_at(x, i);
        cut = i;
        break;
    }
    slice(title, x, 0, cut);
}

/* ---- Videos ---- */

bool libname_video(const char *rel, LibVideoName *out) {
    Path path;
    memset(out, 0, sizeof *out);
    split_path(rel, &path);
    Name x, dir;
    load(&x, path.stem, true);
    int folder_season = -1;
    if (path.dirs) { load(&dir, path.dir[0], true); folder_season = season_folder(&dir); }

    Mark m = { 0 };
    bool found = false;
    for (int i = 0; i < x.n && !found; i++) found = full_mark(&x, i, &m);
    for (int i = 0; i < x.n && !found; i++) found = short_mark(&x, i, folder_season >= 0, &m);

    if (found) {
        out->kind = LIB_EPISODE;
        out->season = m.season >= 0 ? m.season : folder_season >= 0 ? folder_season : 1;
        out->episode = m.ep;
        out->episode_to = m.to;
        series_name(&x, m.tok, out->title, &out->year);
        /* The folder of the series is the first one that is not a season folder. */
        int first = 0;
        for (int d = 0; d < path.dirs; d++) {
            load(&dir, path.dir[d], true);
            if (season_folder(&dir) < 0) continue;
            first = d + 1;
            break;
        }
        for (int d = first; d < path.dirs; d++) {
            load(&dir, path.dir[d], true);
            if (season_folder(&dir) >= 0) continue;
            char title[LIBNAME_MAX], a[LIBNAME_MAX], b[LIBNAME_MAX];
            int year = 0;
            series_name(&dir, dir.n, title, &year);
            libname_key(title, a, sizeof a);
            libname_key(out->title, b, sizeof b);
            if (!out->title[0]) memcpy(out->title, title, sizeof title);
            else if (strcmp(a, b)) year = 0;
            if (!out->year) out->year = year;
            break;
        }
        /* The title of the episode ends at the first release tag. */
        bool tag[MAXT];
        find_tags(&x, tag);
        int end = x.len;
        for (int i = 0; i < x.n; i++)
            if (tag[i] && x.t[i].off >= m.part) { end = x.t[i].off; break; }
        if (end > m.part) put(out->part, x.s + m.part, end - m.part);
    } else {
        bool tag[MAXT];
        int cut = find_tags(&x, tag), y = find_year(&x);
        bool film = cut < x.n || x.tag_in_brackets || y >= 0;
        if (y >= 0) { out->year = year_at(&x, y); if (y < cut) cut = y; }
        slice(out->title, &x, 0, cut);
        if (y < 0 && path.dirs) {                    /* the folder "Title (Year)" */
            int fy = find_year(&dir);
            if (fy > 0 && dir.s[dir.t[fy].off - 1] == '(') {
                char title[LIBNAME_MAX];
                slice(title, &dir, 0, fy);
                if (title[0]) {
                    memcpy(out->title, title, sizeof title);
                    out->year = year_at(&dir, fy);
                    film = true;
                }
            }
        }
        out->kind = film ? LIB_FILM : LIB_OTHER;
    }
    fallback(out->title, path.stem, path.file);
    return !path.skip && !sample_name(path.stem);
}

void libname_label(const char *path, char *out, int cap) {
    LibVideoName v;
    bool ok = libname_video(path, &v);
    if (ok && v.kind == LIB_FILM && v.year) snprintf(out, (size_t)cap, "%s (%d)", v.title, v.year);
    else if (ok && v.kind == LIB_FILM) snprintf(out, (size_t)cap, "%s", v.title);
    else if (ok && v.kind == LIB_EPISODE && v.episode_to > v.episode)
        snprintf(out, (size_t)cap, "%s S%02dE%02d-E%02d", v.title, v.season, v.episode, v.episode_to);
    else if (ok && v.kind == LIB_EPISODE) snprintf(out, (size_t)cap, "%s S%02dE%02d", v.title, v.season, v.episode);
    else {
        Path p;
        split_path(path, &p);
        u8_copy(out, cap, p.stem.p, p.stem.n);
    }
}

/* ---- Songs ---- */

static int disc_folder(const Name *x) {
    static const char *const words[] = { "cd", "disc", "disk", NULL };
    int v;
    if (x->n == 2 && in_list(x->s + x->t[0].off, x->t[0].len, words) && tok_num(x, 1, 2, &v)) return v;
    if (x->n != 1) return 0;
    const char *p = x->s + x->t[0].off;
    for (int i = 0; words[i]; i++) {
        int at = (int)strlen(words[i]), n = x->t[0].len;
        if (n > at && word_is(p, at, words[i]) && num(p, n, &at, 2, &v) && at == n) return v;
    }
    return 0;
}

/* Finds " - " and gives the text after it, or NULL. Cuts s before it. */
static char *dash_split(char *s) {
    char *d = strstr(s, " - ");
    if (!d) return NULL;
    *d = 0;
    return d + 3;
}

/* "2004 - Album", "Album (2004)" and "[2004] Album" give "Album". */
static void drop_year(char *s) {
    int n = (int)strlen(s), at = 0, v;
    if (n > 7 && num(s, n, &at, 4, &v) == 4 && v >= 1900 && v <= YEAR_MAX && !strncmp(s + at, " - ", 3))
        memmove(s, s + 7, (size_t)n - 6);
    for (int i = 0; s[i]; i++) {
        if ((s[i] != '(' && s[i] != '[') || !(i == 0 || s[i - 1] == ' ')) continue;
        at = i + 1;
        if (num(s, (int)strlen(s), &at, 4, &v) != 4 || v < 1900 || v > YEAR_MAX || (s[at] != ')' && s[at] != ']')) continue;
        if (i == 0 && !s[at + 1]) break;                   /* the album is a year */
        memmove(s + i, s + at + 1, strlen(s + at + 1) + 1);
        break;
    }
    clean(s);
}

static bool same_name(const char *a, const char *b) {
    char ka[LIBNAME_MAX], kb[LIBNAME_MAX];
    libname_key(a, ka, sizeof ka);
    libname_key(b, kb, sizeof kb);
    return !strcmp(ka, kb);
}

void libname_song(const char *rel, LibSongName *out) {
    Path path;
    Name x;
    char tmp[NB];
    memset(out, 0, sizeof *out);
    split_path(rel, &path);

    int first = 0;
    if (path.dirs) {
        load(&x, path.dir[0], false);
        out->disc = disc_folder(&x);
        if (out->disc) first = 1;
    }
    bool album_folder = false;
    if (path.dirs - first >= 2) {
        load(&x, path.dir[first], false);
        put(out->album, x.s, x.len);
        drop_year(out->album);
        load(&x, path.dir[first + 1], false);
        put(out->artist, x.s, x.len);
        memcpy(tmp, out->album, LIBNAME_MAX);
        char *rest = dash_split(tmp);
        if (rest && same_name(tmp, out->artist)) { put(out->album, rest, (int)strlen(rest)); drop_year(out->album); }
        album_folder = true;
    } else if (path.dirs - first == 1) {
        load(&x, path.dir[first], false);
        put(tmp, x.s, x.len);
        char *rest = dash_split(tmp);
        put(out->artist, tmp, (int)strlen(tmp));
        if (rest) {
            put(out->album, rest, (int)strlen(rest));
            drop_year(out->album);
            album_folder = true;
        }
    }

    load(&x, path.stem, false);
    const char *p = x.s;
    while (*p == ' ') p++;
    int n = (int)strlen(p), at = 0, v = 0, track = 0, k = num(p, n, &at, 2, &v), skip = 0;
    if (k == 1 && at + 2 < n && p[at] == '-' && digit(p[at + 1]) && digit(p[at + 2]) &&
        (at + 3 == n || strchr(" .-", p[at + 3]))) {                          /* "1-03 Title" */
        out->disc = v;
        track = (p[at + 1] - '0') * 10 + (p[at + 2] - '0');
        skip = at + 3;
    } else if (k) {
        bool sep = at == n || ((p[at] == '.' || p[at] == '-' || p[at] == ')') && !digit(p[at + 1])) ||
                   !strncmp(p + at, " - ", 3);
        if (sep || (k == 2 && p[at] == ' ' && album_folder)) { track = v; skip = at; }
    }
    while (skip && skip < n && strchr(" .-)", p[skip])) skip++;
    out->track = track;
    put(tmp, p + skip, n - skip);

    char *rest = dash_split(tmp);
    const char *title = tmp;
    if (rest) {
        static const char *const various[] = { "various artists", "various", "va", "compilations", NULL };
        bool mixed = in_list(out->artist, (int)strlen(out->artist), various);
        if (!out->artist[0] || mixed || same_name(tmp, out->artist)) {
            if (!out->artist[0] || mixed) put(out->artist, tmp, (int)strlen(tmp));
            title = rest;
        } else rest[-3] = ' ';                     /* "Title - Live": one title */
    }
    put(out->title, title, (int)strlen(title));
    fallback(out->title, path.stem, path.file);
}

/* ---- Keys ---- */

static uint32_t lower_cp(uint32_t c) {
    if (c < 0x80) return (uint32_t)low((char)c);
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177)) return c | 1;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return c & 1 ? c + 1 : c;
    if (c == 0x178) return 0xFF;
    if (c >= 0x391 && c <= 0x3AB && c != 0x3A2) return c + 32;
    if (c == 0x386) return 0x3AC;
    if (c >= 0x388 && c <= 0x38A) return c + 37;
    if (c == 0x38C) return 0x3CC;
    if (c == 0x38E || c == 0x38F) return c + 63;
    if (c == 0x3C2) return 0x3C3;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    return c;
}

/* The ASCII letters of an accented lower case letter, or NULL. */
static const char *base_letters(uint32_t c, char one[2]) {
    static const char latin1[] = "aaaaaa.ceeeeiiiidnooooo.ouuuuy.y";               /* U+00E0 to U+00FF */
    static const char ext_a[] = "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiii..jjkkk"   /* U+0100 to U+017F */
                                "llllllllllnnnnnnnnnoooooo..rrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
    if (c == 0xDF) return "ss";
    if (c == 0xE6) return "ae";
    if (c == 0xFE) return "th";
    if (c == 0x132 || c == 0x133) return "ij";
    if (c == 0x152 || c == 0x153) return "oe";
    char b = c >= 0xE0 && c <= 0xFF ? latin1[c - 0xE0] : c >= 0x100 && c <= 0x17F ? ext_a[c - 0x100] : '.';
    if (b == '.') return NULL;
    one[0] = b;
    one[1] = 0;
    return one;
}

/* Adds text of whole characters, or nothing when it does not fit. */
static void key_add(char *out, int cap, int *len, bool *space, const char *s, int n) {
    if (*space && *len) {
        if (*len == 3 && !memcmp(out, "the", 3)) *len = 0;       /* a first "the", with more words after it */
        else if (*len + 1 + n < cap) out[(*len)++] = ' ';
        else return;
    }
    *space = false;
    if (*len + n < cap) { memcpy(out + *len, s, (size_t)n); *len += n; }
}

void libname_key(const char *name, char *out, int cap) {
    if (!out || cap <= 0) return;
    if (!name) name = "";
    size_t n = strlen(name);
    int len = 0;
    bool space = false;
    for (size_t i = 0; i < n; ) {
        uint32_t c = 0;
        int k = u8_next(name + i, n - i, &c);
        if (!k) { space = true; i++; continue; }
        const char *at = name + i;
        i += (size_t)k;
        if (c == '\'' || c == '`' || c == 0xB4 || c == 0x2BC || c == 0x2018 || c == 0x2019 || (c >= 0x300 && c <= 0x36F))
            continue;
        if (c == '&') {
            space = true;
            key_add(out, cap, &len, &space, "and", 3);
            space = true;
            continue;
        }
        if ((c < 0x80 && !alnum((char)c)) || (c >= 0x80 && c <= 0xBF) || c == 0xD7 || c == 0xF7 ||
            (c >= 0x2000 && c <= 0x206F) || (c >= 0x3000 && c <= 0x303F)) { space = true; continue; }
        uint32_t l = c == 0x130 ? 'i' : lower_cp(c);
        char one[2], enc[4];
        const char *base = base_letters(l, one);
        if (base) { key_add(out, cap, &len, &space, base, (int)strlen(base)); continue; }
        if (l == c) { key_add(out, cap, &len, &space, at, k); continue; }
        if (l < 0x80) { enc[0] = (char)l; k = 1; }
        else { enc[0] = (char)(0xC0 | (l >> 6)); enc[1] = (char)(0x80 | (l & 0x3F)); k = 2; }
        key_add(out, cap, &len, &space, enc, k);
    }
    out[len] = 0;
    if (!len) u8_copy(out, cap, name, n);
}

int libname_number(const char *text) {
    if (!text) return 0;
    while (*text == ' ') text++;
    int v = 0;
    for (; digit(*text) && v < 100000000; text++) v = v * 10 + (*text - '0');
    return v;
}
