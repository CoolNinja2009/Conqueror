/* shuffle.c: see shuffle.h. */
#include "shuffle.h"

#include <ctype.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define TRIES 40          /* orders that compete */
#define NEAR 8            /* songs of one artist this near cost something */
#define HARD 1500         /* above this, the first songs get the good order and the rest stays spread */

/* splitmix64 */
static uint64_t next(uint64_t *s) {
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static double unit(uint64_t *s) { return (double)(next(s) >> 11) / 9007199254740992.0; }
static int below(uint64_t *s, int n) { return (int)(unit(s) * n); }

double shuffle_skip_rate(int plays, int skips) {
    if (plays < 0) plays = 0;
    if (skips < 0) skips = 0;
    return (skips + 1.0) / (plays + skips + 4.0);
}

double shuffle_start_cost(const ShuffleSong *s) {
    double c = s->has_like ? fmax(-2, fmin(4, 1.0 - 0.35 * s->like)) - 0.5 * s->hour_fit : 4 * shuffle_skip_rate(s->plays, s->skips);
    if (s->hours >= 0) c += 6 * exp(-s->hours / 72);
    else if (s->plays <= 0 && s->skips <= 0) c -= 0.7;
    if (s->rating >= 63) c -= 1.5;            /* 4 or 5 stars */
    else if (s->rating > 0 && s->rating <= 37) c += 1.5;   /* 1 or 2 stars */
    return c;
}

/* ---- the songs as numbers ---- */

typedef struct Song {
    int artist, album, title, genre;     /* the number of a text, -1: not known */
    int year;
    int8_t surprise;                     /* the cost at a place for a surprise */
    bool near;                           /* log->after[] has a song */
    double beat;                         /* log2 of the tempo, moved into one octave, below 0: not known */
    double early;                        /* the cost at the start of the order. It goes to 0 at the end */
    const ShuffleSong *log;              /* its key and after[], NULL without a log */
} Song;

typedef struct Name { const char *s; int i; } Name;

/* The text without case. Texts in other scripts compare by their bytes. */
static int cmp_text(const char *a, const char *b) {
    for (;; a++, b++) {
        int x = tolower((unsigned char)*a), y = tolower((unsigned char)*b);
        if (x != y || !x) return x - y;
    }
}
static int cmp_name(const void *a, const void *b) { return cmp_text(((const Name *)a)->s, ((const Name *)b)->s); }

/* One title without a note in brackets at its end: "Song (Live)" is "Song". */
static bool same_title(const char *a, const char *b) {
    for (;; a++, b++) {
        bool ea = !*a || (*a == ' ' && (a[1] == '(' || a[1] == '[')), eb = !*b || (*b == ' ' && (b[1] == '(' || b[1] == '['));
        if (ea || eb) return ea && eb;
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
    }
}

static int cmp_title(const void *a, const void *b) {
    const char *x = ((const Name *)a)->s, *y = ((const Name *)b)->s;
    return same_title(x, y) ? 0 : cmp_text(x, y);
}

static void number(Name *names, int n, int (*cmp)(const void *, const void *), Song *songs, size_t field) {
    qsort(names, (size_t)n, sizeof *names, cmp);
    for (int i = 0, id = -1; i < n; i++) {
        if (!names[i].s[0]) { *(int *)(void *)((char *)&songs[names[i].i] + field) = -1; continue; }
        if (i == 0 || !names[i - 1].s[0] || cmp(&names[i - 1], &names[i])) id = i;
        *(int *)(void *)((char *)&songs[names[i].i] + field) = id;
    }
}

static Song *numbers(const ShuffleSong *in, int n) {
    Song *s = calloc((size_t)n, sizeof *s);
    Name *names = malloc(sizeof *names * (size_t)n);
    if (!s || !names) { free(s); free(names); return NULL; }
#define NUMBER(f, cmp) \
    for (int i = 0; i < n; i++) names[i] = (Name){ in[i].f ? in[i].f : "", i }; \
    number(names, n, cmp, s, offsetof(Song, f))
    NUMBER(artist, cmp_name);
    NUMBER(album, cmp_name);
    NUMBER(title, cmp_title);
    NUMBER(genre, cmp_name);
#undef NUMBER
    free(names);
    for (int i = 0; i < n; i++) {
        s[i].year = in[i].year;
        s[i].beat = -1;
        if (in[i].bpm >= 20 && in[i].bpm < 400) {
            double b = log2(in[i].bpm / 80);
            s[i].beat = b - floor(b);
        }
        s[i].early = shuffle_start_cost(&in[i]);
        if (!in[i].has_like) continue;
        s[i].surprise = in[i].surprise ? -2 : 1;
        s[i].log = &in[i];
        for (int k = 0; k < 4; k++) s[i].near |= in[i].after[k] != 0;
    }
    return s;
}

/* ---- the cost ---- */

/* The places 4, 12, 20 and so on are for songs that the user did not hear for a long time. */
static double own_cost(const Song *s, int p, int n) { return s->early * (1 - (double)p / n) + ((p & 7) == 4 ? s->surprise : 0); }

/* a, and b at distance d after it */
static double pair(const Song *a, const Song *b, int d) {
    double c = 0;
    if (a->artist >= 0 && a->artist == b->artist) c += 8.0 / d;
    if (a->album >= 0 && a->album == b->album) c += 5.0 / d;
    if (a->title >= 0 && a->title == b->title) c += 10.0 / d;
    if (d > 1) return c;
    if (a->near && b->log)
        for (int i = 0; i < 4; i++) if (a->log->after[i] && a->log->after[i] == b->log->key) c += a->log->after_cost[i];
    /* a smooth step to the next song */
    if (a->genre >= 0 && b->genre >= 0 && a->genre != b->genre) c += 0.8;
    if (a->year > 0 && b->year > 0) c += 0.6 * fmin(1, abs(a->year - b->year) / 25.0);
    if (a->beat >= 0 && b->beat >= 0) {
        double k = fabs(a->beat - b->beat);
        if (k > 0.5) k = 1 - k;                         /* 159 and 81 are near */
        c += 1.5 * fmin(1, k / 0.25);
    }
    return c;
}

/* the cost of the song at place p with the songs near it */
static double at_place(const Song *s, const int *o, int n, int p) {
    double c = own_cost(&s[o[p]], p, n);
    for (int d = 1; d <= NEAR; d++) {
        if (p - d >= 0) c += pair(&s[o[p - d]], &s[o[p]], d);
        if (p + d < n) c += pair(&s[o[p]], &s[o[p + d]], d);
    }
    return c;
}

static double cost(const Song *s, const int *o, int n) {
    double c = 0;
    for (int p = 0; p < n; p++) {
        c += own_cost(&s[o[p]], p, n);
        for (int d = 1; d <= NEAR && p + d < n; d++) c += pair(&s[o[p]], &s[o[p + d]], d);
    }
    return c;
}

double shuffle_cost(const ShuffleSong *songs, const int *order, int n) {
    Song *s = n > 0 ? numbers(songs, n) : NULL;
    double c = s ? cost(s, order, n) : 0;
    free(s);
    return c;
}

/* ---- the orders ---- */

typedef struct Place { double at; int i, group, sub; } Place;

static int cmp_place(const void *a, const void *b) {
    const Place *x = a, *y = b;
    return x->at < y->at ? -1 : x->at > y->at ? 1 : x->i - y->i;
}
static int cmp_group(const void *a, const void *b) {
    const Place *x = a, *y = b;
    if (x->group != y->group) return x->group < y->group ? -1 : 1;
    return cmp_place(a, b);
}

static void random_order(int *o, int n, uint64_t *seed) {
    for (int i = n - 1; i > 0; i--) {
        int j = below(seed, i + 1), t = o[i];
        o[i] = o[j];
        o[j] = t;
    }
}

/* The songs of each group get places with equal steps and a little noise over the whole order (Fiedler). */
static void spread_group(Place *p, int n, uint64_t *seed) {
    qsort(p, (size_t)n, sizeof *p, cmp_group);
    for (int a = 0, b; a < n; a = b) {
        for (b = a + 1; b < n && p[b].group == p[a].group && p[a].group >= 0;) b++;
        double step = 1.0 / (b - a), start = unit(seed) * step;
        for (int i = a; i < b; i++) p[i].at = start + (i - a) * step + (unit(seed) - 0.5) * 0.2 * step;
    }
}

/* First the albums in each artist, then the artists. */
static void spread(const Song *s, int *o, int n, Place *p, uint64_t *seed) {
    for (int i = 0; i < n; i++) p[i] = (Place){ unit(seed), o[i], s[o[i]].album, 0 };
    spread_group(p, n, seed);
    for (int i = 0; i < n; i++) p[i].group = s[p[i].i].artist;
    spread_group(p, n, seed);
    qsort(p, (size_t)n, sizeof *p, cmp_place);
    for (int i = 0; i < n; i++) o[i] = p[i].i;
}

static void albums(const ShuffleSong *in, const Song *s, int *o, int n, Place *p, uint64_t *seed) {
    /* one random number for each album; in it disc, track, then the order of the list */
    double *at = malloc(sizeof *at * (size_t)n);
    if (!at) return;
    for (int i = 0; i < n; i++) at[i] = unit(seed);
    for (int i = 0; i < n; i++) {
        int k = s[i].album;                 /* the number of an album is an index below n */
        p[i] = (Place){ (double)in[i].disc * 1000 + in[i].track, i, k >= 0 ? k : n + i, 0 };
    }
    qsort(p, (size_t)n, sizeof *p, cmp_group);
    for (int a = 0, b; a < n; a = b) {      /* the albums change place as blocks: the block gets a number and its songs follow it */
        for (b = a + 1; b < n && p[b].group == p[a].group;) b++;
        double block = floor(at[a] * 1e9);
        for (int i = a; i < b; i++) p[i].at = block + (double)(i - a) / (b - a + 1), p[i].sub = 0;
    }
    qsort(p, (size_t)n, sizeof *p, cmp_place);
    for (int i = 0; i < n; i++) o[i] = p[i].i;
    free(at);
}

static void to_front(int *o, int n, int first) {
    for (int i = 0; i < n; i++) {
        if (o[i] != first) continue;
        memmove(o + 1, o, sizeof *o * (size_t)i);
        o[0] = first;
        return;
    }
}

bool shuffle_order(ShuffleKind kind, const ShuffleSong *songs, int n, int first, uint64_t seed, int *out) {
    for (int i = 0; i < n; i++) out[i] = i;
    if (kind == SHUFFLE_OFF || n < 2) return true;
    if (kind == SHUFFLE_RANDOM) {
        random_order(out, n, &seed);
        if (first >= 0) to_front(out, n, first);
        return true;
    }
    Song *s = numbers(songs, n);
    Place *p = malloc(sizeof *p * (size_t)n);
    int *o = malloc(sizeof *o * (size_t)n);
    bool ok = s && p && o;
    if (ok && kind == SHUFFLE_ALBUMS) {
        albums(songs, s, out, n, p, &seed);
        if (first >= 0) {   /* the album that plays comes first, from the song that plays */
            int k = s[first].album, m = 0;
            bool after = false;
            for (int pass = 0; pass < 3; pass++) {   /* from the song on; the other albums; the songs before it */
                after = false;
                for (int i = 0; i < n; i++) {
                    bool mine = out[i] == first || (k >= 0 && s[out[i]].album == k);
                    if (out[i] == first) after = true;
                    if (pass == 0 ? mine && after : pass == 1 ? !mine : mine && !after) o[m++] = out[i];
                }
            }
            memcpy(out, o, sizeof *o * (size_t)n);
        }
    } else if (ok) {
        double best = INFINITY;
        int part = n < HARD ? n : HARD, tries = n > HARD ? 12 : TRIES;
        for (int t = 0; t < tries; t++) {
            for (int i = 0; i < n; i++) o[i] = i;
            random_order(o, n, &seed);
            spread(s, o, n, p, &seed);
            if (first >= 0) to_front(o, n, first);
            double c = cost(s, o, part);
            if (c < best) { best = c; memcpy(out, o, sizeof *o * (size_t)n); }
        }
        /* swaps that make it better. The first song stays when it plays. */
        int low = first >= 0 ? 1 : 0, room = part - low;
        for (int k = 0; room > 1 && k < part * 12 && k < 12000; k++) {
            int a = low + below(&seed, room), b = low + below(&seed, n - low);
            if (a == b) continue;
            double was = at_place(s, out, n, a) + at_place(s, out, n, b);
            int x = out[a];
            out[a] = out[b];
            out[b] = x;
            if (at_place(s, out, n, a) + at_place(s, out, n, b) < was - 1e-9) continue;
            out[b] = out[a];
            out[a] = x;
        }
    }
    free(s);
    free(p);
    free(o);
    return ok;
}
