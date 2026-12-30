/* taste.c: see taste.h. */
#include "taste.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define DAY 864000000000.0     /* in file time */
#define LEAST -6.0
#define MOST 9.0
#define HOUR_EVENTS 5          /* liked events before the hour counts */
#define PAIR_EVENTS 3
#define OLD_DAYS 180.0         /* not heard for so long: a surprise */
#define FORGIVE_DAYS 60.0      /* so long after the last skip, a song gets a new chance */

typedef struct Song {
    uint64_t id;
    double like, last, skipped;      /* days before now. skipped: the last early skip, below 0: never */
    double hours[24];                /* the liked value in each hour of the day */
    int liked;
    uint64_t after[TASTE_NEAR];
    float after_cost[TASTE_NEAR];
} Song;

struct Taste {
    Song *v;                         /* by id */
    int n;
    double hours[24], all;
};

bool taste_early_skip(const PlayEvent *e) {
    return (e->end == 'n' || e->end == 'p') && (e->heard < 20 || e->heard < e->length * 0.15);
}

bool taste_liked(const PlayEvent *e) {
    return e->how == 'h' ? e->heard >= 30 || e->heard >= e->length * 0.5 : e->heard >= e->length * 0.8;
}

/* The value of an event and the days until it counts half. */
static double value(const PlayEvent *e, double *half) {
    bool hand = e->how == 'h';
    *half = 90;
    if (taste_early_skip(e)) { *half = 30; return hand ? -0.5 : -2; }   /* by hand: a wrong click */
    return taste_liked(e) ? hand ? 3 : 1 : 0;
}

static int by_song(const void *a, const void *b) {
    const PlayEvent *x = *(const PlayEvent *const *)a, *y = *(const PlayEvent *const *)b;
    if (x->song != y->song) return x->song < y->song ? -1 : 1;
    return x->start < y->start ? -1 : x->start > y->start;
}

static int by_pair(const void *a, const void *b) {
    const PlayEvent *x = *(const PlayEvent *const *)a, *y = *(const PlayEvent *const *)b;
    if (x->before != y->before) return x->before < y->before ? -1 : 1;
    return x->song < y->song ? -1 : x->song > y->song;
}

static Song *find(const Taste *t, uint64_t id) {
    int lo = 0, hi = t->n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (t->v[mid].id < id) lo = mid + 1;
        else hi = mid;
    }
    return lo < t->n && t->v[lo].id == id ? &t->v[lo] : NULL;
}

/* Songs that the user starts directly after a different one, or skips there. */
static void partners(Taste *t, const PlayEvent **v, int n) {
    qsort(v, (size_t)n, sizeof *v, by_pair);
    for (int a = 0, b; a < n; a = b) {
        int hand = 0, skip = 0;
        for (b = a; b < n && v[b]->before == v[a]->before && v[b]->song == v[a]->song; b++) {
            hand += v[b]->how == 'h' && !taste_early_skip(v[b]);
            skip += v[b]->how != 'h' && taste_early_skip(v[b]);
        }
        float cost = (hand >= PAIR_EVENTS ? -1.0f : 0) + (skip >= PAIR_EVENTS ? 0.5f : 0);
        Song *s = v[a]->before && v[a]->before != v[a]->song && cost != 0 ? find(t, v[a]->before) : NULL;
        if (!s) continue;
        int at = 0;   /* a free place, else the weakest one */
        for (int i = 1; i < TASTE_NEAR; i++) if (fabsf(s->after_cost[i]) < fabsf(s->after_cost[at])) at = i;
        if (fabsf(s->after_cost[at]) >= fabsf(cost)) continue;
        s->after[at] = v[a]->song;
        s->after_cost[at] = cost;
    }
}

Taste *taste_build(const PlayEvent *v, int n, uint64_t now) {
    if (n < TASTE_EVENTS) return NULL;
    Taste *t = calloc(1, sizeof *t);
    const PlayEvent **order = malloc(sizeof *order * (size_t)n);
    if (t) t->v = calloc((size_t)n, sizeof *t->v);
    if (!t || !t->v || !order) { free((void *)order); taste_free(t); return NULL; }
    for (int i = 0; i < n; i++) order[i] = &v[i];
    qsort((void *)order, (size_t)n, sizeof *order, by_song);
    Song *s = NULL;
    for (int i = 0; i < n; i++) {
        const PlayEvent *e = order[i];
        if (!s || s->id != e->song) {
            s = &t->v[t->n++];
            s->id = e->song;
            s->skipped = -1;
        }
        double days = now > e->start ? (double)(now - e->start) / DAY : 0, half, x = value(e, &half);
        x *= exp2(-days / half);
        s->like += x;
        s->last = days;
        if (taste_early_skip(e)) s->skipped = days;
        if (x > 0) {
            int h = e->hour & 31;
            if (h > 23) h = 0;
            s->hours[h] += x;
            s->liked++;
            t->hours[h] += x;
            t->all += x;
        }
    }
    partners(t, order, n);
    free((void *)order);
    return t;
}

/* The part of the value within 2 hours of this hour. */
static double part(const double hours[24], double all, int hour) {
    double x = 0;
    for (int d = -2; d <= 2; d++) x += hours[(hour + d + 24) % 24];
    return all > 0 ? x / all : 0;
}

TasteOf taste_of(const Taste *t, uint64_t song, int hour) {
    TasteOf o = { .surprise = true };
    const Song *s = find(t, song);
    if (!s) return o;
    o.known = true;
    o.like = fmax(LEAST, fmin(MOST, s->like));
    o.surprise = s->last > OLD_DAYS || (o.like < 0 && s->skipped > FORGIVE_DAYS);
    memcpy(o.after, s->after, sizeof o.after);
    memcpy(o.after_cost, s->after_cost, sizeof o.after_cost);
    if (s->liked >= HOUR_EVENTS && hour >= 0 && hour < 24) {
        double mine = 0;
        for (int i = 0; i < 24; i++) mine += s->hours[i];
        double a = part(s->hours, mine, hour), b = part(t->hours, t->all, hour);
        o.hour_fit = a >= b ? b < 1 ? (a - b) / (1 - b) : 0 : (a - b) / b;
    }
    return o;
}

void taste_free(Taste *t) {
    if (t) free(t->v);
    free(t);
}
