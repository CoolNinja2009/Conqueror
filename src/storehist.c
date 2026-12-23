/* storehist.c: the model of the storage graph (see storehist.h). */
#include "storehist.h"
#include "util.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DAY 86400
#define GAP_S 7200                      /* a gap between recorded points gets the shape of the file dates from here */
#define MAX_POINTS 20000

/* ---- the scan ---------------------------------------------------------------------------------------------- */

StScan *st_scan_ref(StScan *s) {
    if (s) plat_atomic_inc(&s->refs);
    return s;
}

void st_scan_free(StScan *s) {
    if (!s || plat_atomic_dec(&s->refs) > 0) return;
    free(s->root);
    free(s->items);
    free(s->dirs);
    free(s->parts);
    free(s->names);
    free(s);
}

bool st_item_path(const StScan *s, const StItem *it, wchar_t *out, int cap) {
    uint32_t chain[256];
    int n = 0;
    for (uint32_t d = it->dir; d != ST_NONE && d < (uint32_t)s->dir_n && s->dirs[d].parent != ST_NONE; d = s->dirs[d].parent) {
        if (n == countof(chain)) return false;
        chain[n++] = s->dirs[d].name;
    }
    size_t len = wcslen(s->root);
    if (len + 1 > (size_t)cap) return false;
    wmemcpy(out, s->root, len + 1);
    for (int i = n - 1; i >= -1; i--) {
        uint32_t off = i >= 0 ? chain[i] : it->name;
        if (off == ST_NONE) break;
        const wchar_t *name = s->names + off;
        size_t k = wcslen(name);
        bool sep = len && out[len - 1] != PLAT_SEP;
        if (len + sep + k + 1 > (size_t)cap) return false;
        if (sep) out[len++] = PLAT_SEP;
        wmemcpy(out + len, name, k + 1);
        len += k;
    }
    return true;
}

int st_item_after(const StScan *s, int64_t t) {
    int lo = 0, hi = s->n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (s->items[mid].at <= t) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

/* ---- points ------------------------------------------------------------------------------------------------ */

double st_value(const StPoint *p, int n, double t) {
    if (n <= 0) return 0;
    if (t <= (double)p[0].at) return (double)p[0].used;
    if (t >= (double)p[n - 1].at) return (double)p[n - 1].used;
    int lo = 0, hi = n - 1;             /* p[lo].at <= t < p[hi].at */
    while (hi - lo > 1) {
        int mid = lo + (hi - lo) / 2;
        if ((double)p[mid].at <= t) lo = mid;
        else hi = mid;
    }
    double span = (double)(p[hi].at - p[lo].at);
    if (span <= 0) return (double)p[hi].used;
    double f = (t - (double)p[lo].at) / span;
    return (double)p[lo].used + ((double)p[hi].used - (double)p[lo].used) * f;
}

bool st_keep(const StPoint *last, const StPoint *now) {
    if (!last) return true;
    int64_t dt = now->at - last->at;
    if (dt <= 0) return false;
    if (now->total != last->total) return true;
    uint64_t d = now->used > last->used ? now->used - last->used : last->used - now->used;
    uint64_t floor_ = now->total ? 16000000u : 1000000u;
    uint64_t want = now->total ? now->total / 2000 : last->used / 1000;
    if (want < floor_) want = floor_;
    if (dt >= 60 && d >= want) return true;
    /* A small change waits for more, but not for ever. Without a change, one row for each day shows that it stayed. */
    return d ? dt >= 6 * 3600 : dt >= DAY;
}

typedef struct Out { StPoint *p; int n, cap; bool bad; } Out;

static void put(Out *o, int64_t at, double used, uint64_t total, uint64_t files, uint8_t src) {
    if (o->bad) return;
    if (used < 0) used = 0;
    if (o->n && at < o->p[o->n - 1].at) at = o->p[o->n - 1].at;
    if (o->n == o->cap) {
        int cap = o->cap ? o->cap * 2 : 256;
        StPoint *p = realloc(o->p, sizeof *p * (size_t)cap);
        if (!p) { o->bad = true; return; }
        o->p = p;
        o->cap = cap;
    }
    o->p[o->n++] = (StPoint){ at, (uint64_t)(used + 0.5), total, files, src };
}

/* The shape between two known values, from the files that came between them. What the files do not explain is a straight
 * line. The points a and b themselves are not written. */
static void piece(Out *o, const StScan *s, int lo, int hi, int64_t ta, double va, int64_t tb, double vb, double scale,
                  double step, uint64_t total) {
    double sum = 0;
    for (int i = lo; i < hi; i++) sum += (double)s->items[i].size;
    double rest = (vb - va) - sum * scale, span = (double)(tb - ta);
    if (span <= 0) return;
    double cum = 0, kept = 0, before = 0;
    int64_t last_at = ta;
    for (int i = lo; i < hi && o->n < MAX_POINTS; i++) {
        int64_t at = s->items[i].at;
        if (i > lo && s->items[i - 1].at != at) before = cum;
        cum += (double)s->items[i].size * scale;
        if (i + 1 < hi && s->items[i + 1].at == at) continue;      /* the files of one second are one step */
        if (cum - kept < step) continue;
        /* A file comes at one time: the line stays until the second before it, and then it steps. */
        if (at - 1 > last_at) put(o, at - 1, va + before + rest * (double)(at - 1 - ta) / span, total, 0, ST_ESTIMATE);
        put(o, at, va + cum + rest * (double)(at - ta) / span, total, 0, ST_ESTIMATE);
        kept = cum;
        last_at = at;
    }
}

int st_build(const StPoint *rec, int n, const StScan *scan, const StPoint *now, int steps, StPoint **out) {
    Out o = { 0 };
    *out = NULL;
    StPoint first = n > 0 ? rec[0] : *now;
    if (steps < 4) steps = 4;
    if (scan && scan->n) {
        int end = st_item_after(scan, first.at);
        double sum = 0;
        for (int i = 0; i < end; i++) sum += (double)scan->items[i].size;
        double anchor = (double)first.used, scale = sum > anchor && sum > 0 ? anchor / sum : 1;
        double base = anchor - sum * scale;
        if (end > 0) {
            int64_t t0 = scan->items[0].at - 1;
            put(&o, t0, base, first.total, 0, ST_ESTIMATE);
            piece(&o, scan, 0, end, t0, base, first.at, anchor, scale, sum * scale / steps, first.total);
        }
    }
    double peak = 1;
    for (int i = 0; i < n; i++) if ((double)rec[i].used > peak) peak = (double)rec[i].used;
    for (int i = 0; i < n; i++) {
        if (i && scan && rec[i].at - rec[i - 1].at > GAP_S) {
            int lo = st_item_after(scan, rec[i - 1].at), hi = st_item_after(scan, rec[i].at - 1);
            piece(&o, scan, lo, hi, rec[i - 1].at, (double)rec[i - 1].used, rec[i].at, (double)rec[i].used, 1, peak / steps,
                  rec[i].total);
        }
        put(&o, rec[i].at, (double)rec[i].used, rec[i].total, rec[i].files, ST_RECORDED);
    }
    if (now && (!n || now->at > rec[n - 1].at)) put(&o, now->at, (double)now->used, now->total, now->files, ST_RECORDED);
    if (o.bad) { free(o.p); return 0; }
    *out = o.p;
    return o.n;
}

static int by_i64(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y;
}

int st_combine(const StPoint *const *in, const int *n, int places, StPoint **out) {
    *out = NULL;
    size_t all = 0;
    for (int k = 0; k < places; k++) all += (size_t)(n[k] > 0 ? n[k] : 0);
    if (!all) return 0;
    int64_t *t = malloc(sizeof *t * all);
    StPoint *o = malloc(sizeof *o * all);
    int *at = calloc((size_t)places, sizeof *at);
    if (!t || !o || !at) { free(t); free(o); free(at); return 0; }
    size_t m = 0;
    for (int k = 0; k < places; k++) for (int i = 0; i < n[k]; i++) t[m++] = in[k][i].at;
    qsort(t, m, sizeof *t, by_i64);
    int c = 0;
    for (size_t i = 0; i < m; i++) {
        if (i && t[i] == t[i - 1]) continue;
        StPoint p = { .at = t[i], .src = ST_RECORDED };
        double used = 0;
        for (int k = 0; k < places; k++) {
            if (n[k] <= 0) continue;
            const StPoint *s = in[k];
            while (at[k] + 1 < n[k] && s[at[k] + 1].at <= t[i]) at[k]++;       /* the times only go up */
            int a = at[k];
            if (s[a].at >= t[i] || a + 1 == n[k]) used += (double)s[a].used;
            else used += (double)s[a].used + ((double)s[a + 1].used - (double)s[a].used) * (double)(t[i] - s[a].at) /
                                                 (double)(s[a + 1].at - s[a].at);
            p.total += s[n[k] - 1].total;
            const StPoint *next = s[a].at < t[i] && a + 1 < n[k] ? &s[a + 1] : &s[a];
            if (t[i] < s[0].at || s[a].src == ST_ESTIMATE || next->src == ST_ESTIMATE) p.src = ST_ESTIMATE;
        }
        p.used = (uint64_t)(used + 0.5);
        o[c++] = p;
    }
    free(t);
    free(at);
    *out = o;
    return c;
}

bool st_close(const StPoint *a, int an, const StPoint *b, int bn, double share) {
    double peak = 0;
    for (int i = 0; i < an; i++) if ((double)a[i].used > peak) peak = (double)a[i].used;
    for (int i = 0; i + 1 < an; i++) {
        /* A step has two points with nearly the same time: the middle between two points is a fair place to compare. */
        double t = ((double)a[i].at + (double)a[i + 1].at) * 0.5;
        if (fabs(st_value(a, an, t) - st_value(b, bn, t)) > peak * share) return false;
    }
    return true;
}

/* ---- the calendar ------------------------------------------------------------------------------------------ */

static int64_t floor_div(int64_t a, int64_t b) { return a / b - (a % b < 0); }

static int64_t days_from_civil(int64_t y, int m, int d) {
    y -= m <= 2;
    int64_t era = floor_div(y, 400), yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void civil_from_days(int64_t z, int64_t *y, int *m, int *d) {
    z += 719468;
    int64_t era = floor_div(z, 146097), doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = yoe + era * 400 + (*m <= 2);
}

StStep st_step_for(double span) {
    if (span <= 3.0 * DAY) return ST_HOUR;
    if (span <= 100.0 * DAY) return ST_DAY;
    if (span <= 740.0 * DAY) return ST_WEEK;
    return ST_MONTH;
}

int64_t st_step_start(int64_t t, StStep step, int utc_off) {
    int64_t l = t + utc_off;
    if (step == ST_HOUR) return floor_div(l, 3600) * 3600 - utc_off;
    int64_t day = floor_div(l, DAY);
    if (step == ST_WEEK) day -= (day + 3) - floor_div(day + 3, 7) * 7;         /* 1970-01-01 was a Thursday; Monday first */
    else if (step == ST_MONTH) {
        int64_t y;
        int m, d;
        civil_from_days(day, &y, &m, &d);
        day -= d - 1;
    }
    return day * DAY - utc_off;
}

int64_t st_step_next(int64_t start, StStep step, int utc_off) {
    if (step == ST_HOUR) return start + 3600;
    if (step == ST_DAY) return start + DAY;
    if (step == ST_WEEK) return start + 7 * DAY;
    int64_t y;
    int m, d;
    civil_from_days(floor_div(start + utc_off, DAY), &y, &m, &d);
    if (++m > 12) { m = 1; y++; }
    return days_from_civil(y, m, 1) * DAY - utc_off;
}

void st_date(char *out, int cap, int64_t t, bool hours, int utc_off) {
    int64_t l = t + utc_off, day = floor_div(l, DAY), y;
    int m, d;
    civil_from_days(day, &y, &m, &d);
    if (hours) {
        int s = (int)(l - day * DAY);
        snprintf(out, (size_t)cap, "%04d-%02d-%02d %02d:%02d", (int)y, m, d, s / 3600, s / 60 % 60);
    } else snprintf(out, (size_t)cap, "%04d-%02d-%02d", (int)y, m, d);
}

/* ---- periods ----------------------------------------------------------------------------------------------- */

/* The first recorded point. An estimate knows only the files that are still there, so it can't tell what went away. */
static int64_t recorded(const StPoint *p, int n) {
    for (int i = 0; i < n; i++) if (p[i].src == ST_RECORDED) return p[i].at;
    return INT64_MAX;
}

static void fill(StBucket *b, const StPoint *p, int n, const StScan *scan, uint64_t *by_part, int64_t rec) {
    b->start = st_value(p, n, (double)b->t0);
    b->end = st_value(p, n, (double)b->t1);
    b->added = b->removed = 0;
    b->files = 0;
    b->item = b->part = -1;
    int64_t since = rec > b->t0 ? rec : b->t0;
    double came = 0;
    if (!scan) {
        if (since < b->t1 && st_value(p, n, (double)since) > b->end) b->removed = (uint64_t)(st_value(p, n, (double)since) - b->end);
        return;
    }
    int lo = st_item_after(scan, b->t0 - 1), hi = st_item_after(scan, b->t1 - 1);
    for (int i = lo; i < hi; i++) {
        const StItem *it = &scan->items[i];
        b->added += it->size;
        b->files += it->count;
        if (it->at >= since) came += (double)it->size;
        if (it->name != ST_NONE && (b->item < 0 || it->size > scan->items[b->item].size)) b->item = i;
        if (by_part) by_part[it->part] += it->size;
    }
    for (int i = lo; by_part && i < hi; i++) {
        int k = scan->items[i].part;
        if (by_part[k] && (b->part < 0 || by_part[k] > by_part[b->part])) b->part = k;
    }
    for (int i = lo; by_part && i < hi; i++) by_part[scan->items[i].part] = 0;
    if (since >= b->t1) return;
    double r = came - (b->end - st_value(p, n, (double)since));
    /* Files that only change their size, and rounding, make a small difference: this is not a delete. */
    if (r > 1000000 && r > came * 0.01) b->removed = (uint64_t)r;
}

int st_buckets(const StPoint *p, int n, const StScan *scan, double t0, double t1, StStep step, int utc_off, StBucket *out,
               int cap) {
    if (t1 <= t0 || cap <= 0) return 0;
    int64_t t = st_step_start((int64_t)floor(t0), step, utc_off);
    /* the newest cap steps */
    int64_t len = step == ST_HOUR ? 3600 : step == ST_DAY ? DAY : step == ST_WEEK ? 7 * DAY : 31 * DAY;
    int64_t from = (int64_t)t1 - len * (int64_t)(cap - 1);
    if (from > t) t = st_step_start(from, step, utc_off);
    uint64_t *by = scan && scan->part_n ? calloc((size_t)scan->part_n, sizeof *by) : NULL;
    int64_t rec = recorded(p, n);
    int c = 0;
    while ((double)t < t1 && c < cap) {
        StBucket b = { .t0 = t, .t1 = st_step_next(t, step, utc_off) };
        t = b.t1;
        fill(&b, p, n, scan, by, rec);
        out[c++] = b;
    }
    free(by);
    return c;
}

void st_stats(const StPoint *p, int n, const StScan *scan, double t0, double t1, int utc_off, StStats *out) {
    memset(out, 0, sizeof *out);
    if (t1 <= t0) return;
    StBucket all = { .t0 = (int64_t)t0, .t1 = (int64_t)t1 };
    int64_t rec = recorded(p, n);
    fill(&all, p, n, scan, NULL, rec);
    out->start = all.start;
    out->end = all.end;
    out->added = all.added;
    out->files = all.files;
    out->high = all.start > all.end ? all.start : all.end;
    out->low = all.start < all.end ? all.start : all.end;
    for (int i = 0; i < n; i++) {
        if ((double)p[i].at < t0 || (double)p[i].at > t1) continue;
        double v = (double)p[i].used;
        if (v > out->high) out->high = v;
        if (v < out->low) out->low = v;
    }
    out->removed = all.removed;
    double days = (t1 - t0) / DAY;
    out->per_day = (all.end - all.start) / (days > 1 ? days : 1);
    /* the largest day: only the values, then the files of that day */
    int64_t t = st_step_start((int64_t)t0, ST_DAY, utc_off);
    double best = 0;
    for (double v = st_value(p, n, (double)t); (double)t < t1; t += DAY) {
        double w = st_value(p, n, (double)(t + DAY));
        if (fabs(w - v) > fabs(best)) {
            best = w - v;
            out->best.t0 = t;
            out->best.t1 = t + DAY;
        }
        v = w;
    }
    if (out->best.t1) fill(&out->best, p, n, scan, NULL, rec);
}

static int by_size_of_jump(const void *a, const void *b) {
    double x = fabs(((const StJump *)a)->delta), y = fabs(((const StJump *)b)->delta);
    return x > y ? -1 : x < y;
}
static int by_time_of_jump(const void *a, const void *b) {
    int64_t x = ((const StJump *)a)->t0, y = ((const StJump *)b)->t0;
    return x < y ? -1 : x > y;
}

int st_jumps(const StPoint *p, int n, double t0, double t1, int utc_off, StJump *out, int max) {
    if (n < 2 || t1 <= t0 || max <= 0) return 0;
    double span = t1 - t0;
    StStep step = span <= 14.0 * DAY ? ST_HOUR : span <= 4000.0 * DAY ? ST_DAY : ST_WEEK;
    int64_t t = st_step_start((int64_t)t0, step, utc_off), len = step == ST_HOUR ? 3600 : step == ST_DAY ? DAY : 7 * DAY;
    int m = (int)((t1 - (double)t) / (double)len) + 1;
    if (m > 12000) { t += (int64_t)(m - 12000) * len; m = 12000; }
    double *d = malloc(sizeof *d * (size_t)m);
    StJump *all = malloc(sizeof *all * (size_t)m);
    if (!d || !all) { free(d); free(all); return 0; }
    double v = st_value(p, n, (double)t), peak = v, sum = 0;
    int moved = 0;
    for (int i = 0; i < m; i++) {
        double w = st_value(p, n, (double)(t + (int64_t)(i + 1) * len));
        d[i] = w - v;
        v = w;
        if (w > peak) peak = w;
        if (d[i] != 0) { sum += fabs(d[i]); moved++; }
    }
    double want = peak * 0.04, usual = moved ? 3 * sum / moved : 0;
    if (moved > 3 && usual > want) want = usual;
    int c = 0;
    for (int i = 0; i < m; i++) {
        if (fabs(d[i]) < want / 3 || d[i] == 0) continue;
        StJump j = { t + (int64_t)i * len, t + (int64_t)(i + 1) * len, d[i] };
        while (i + 1 < m && fabs(d[i + 1]) >= want / 3 && (d[i + 1] > 0) == (d[i] > 0)) {
            i++;
            j.delta += d[i];
            j.t1 += len;
        }
        if (fabs(j.delta) >= want) all[c++] = j;
    }
    qsort(all, (size_t)c, sizeof *all, by_size_of_jump);
    if (c > max) c = max;
    qsort(all, (size_t)c, sizeof *all, by_time_of_jump);
    memcpy(out, all, sizeof *all * (size_t)c);
    free(d);
    free(all);
    return c;
}

static int by_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

bool st_forecast(const StPoint *p, int n, double now, uint64_t total, double *per_day, double *full_at) {
    *per_day = *full_at = 0;
    if (n < 2) return false;
    double from = now - 90.0 * DAY;
    if ((double)p[0].at > from) from = (double)p[0].at;
    int days = (int)((now - from) / DAY);
    if (days < 3) return false;
    double v[91], *s = malloc(sizeof *s * 91 * 45);
    if (!s) return false;
    if (days > 90) days = 90;
    for (int i = 0; i <= days; i++) v[i] = st_value(p, n, now - (double)(days - i) * DAY);
    int c = 0;
    for (int i = 0; i < days; i++) for (int k = i + 1; k <= days; k++) s[c++] = (v[k] - v[i]) / (k - i);
    qsort(s, (size_t)c, sizeof *s, by_double);
    *per_day = c % 2 ? s[c / 2] : (s[c / 2 - 1] + s[c / 2]) * 0.5;
    free(s);
    double used = (double)p[n - 1].used, room = (double)total - used;
    if (total && *per_day > 1000 && room > 0) {
        double left = room / *per_day;
        if (left < 20 * 365.25) *full_at = now + left * DAY;
    }
    return true;
}

/* ---- who --------------------------------------------------------------------------------------------------- */

static int by_added_(const void *a, const void *b) {
    const StGroup *x = a, *y = b;
    if (x->added != y->added) return x->added > y->added ? -1 : 1;
    return x->bytes > y->bytes ? -1 : x->bytes < y->bytes ? 1 : x->id - y->id;
}
static int by_bytes_(const void *a, const void *b) {
    const StGroup *x = a, *y = b;
    return x->bytes > y->bytes ? -1 : x->bytes < y->bytes ? 1 : x->id - y->id;
}

int st_groups(const StScan *s, bool by_type, double t0, double t1, bool by_added, StGroup *out, int cap) {
    if (!s || cap <= 0) return 0;
    int m = by_type ? ST_TYPES : s->part_n;
    if (m <= 0) return 0;
    StGroup *g = calloc((size_t)m, sizeof *g);
    if (!g) return 0;
    for (int i = 0; i < m; i++) g[i].id = i;
    for (int i = 0; i < s->n; i++) {
        const StItem *it = &s->items[i];
        int k = by_type ? it->type : it->part;
        if (k >= m) continue;
        g[k].bytes += it->size;
        g[k].files += it->count;
        if ((double)it->at < t0 || (double)it->at >= t1) continue;
        g[k].added += it->size;
        g[k].added_files += it->count;
    }
    int c = 0;
    for (int i = 0; i < m; i++) if (g[i].files) g[c++] = g[i];
    qsort(g, (size_t)c, sizeof *g, by_added ? by_added_ : by_bytes_);
    if (c > cap) c = cap;
    memcpy(out, g, sizeof *g * (size_t)c);
    free(g);
    return c;
}

int st_files(const StScan *s, double t0, double t1, int part, int type, int *out, int cap) {
    if (!s || cap <= 0) return 0;
    /* out is a heap with the smallest file at the top while it fills */
    int n = 0;
    for (int i = st_item_after(s, (int64_t)ceil(t0) - 1); i < s->n && (double)s->items[i].at < t1; i++) {
        const StItem *it = &s->items[i];
        if (it->name == ST_NONE || (part >= 0 && it->part != part) || (type >= 0 && it->type != type)) continue;
        if (n < cap) {
            int k = n++;
            for (; k > 0 && s->items[out[(k - 1) / 2]].size > it->size; k = (k - 1) / 2) out[k] = out[(k - 1) / 2];
            out[k] = i;
        } else if (it->size > s->items[out[0]].size) {
            int k = 0;
            for (;;) {
                int c = 2 * k + 1;
                if (c >= n) break;
                if (c + 1 < n && s->items[out[c + 1]].size < s->items[out[c]].size) c++;
                if (s->items[out[c]].size >= it->size) break;
                out[k] = out[c];
                k = c;
            }
            out[k] = i;
        }
    }
    for (int end = n - 1; end > 0; end--) {     /* heap sort: the smallest goes to the end */
        int v = out[end], k = 0;
        out[end] = out[0];
        for (;;) {
            int c = 2 * k + 1;
            if (c >= end) break;
            if (c + 1 < end && s->items[out[c + 1]].size < s->items[out[c]].size) c++;
            if (s->items[out[c]].size >= s->items[v].size) break;
            out[k] = out[c];
            k = c;
        }
        out[k] = v;
    }
    return n;
}

void st_stack(const StScan *s, bool by_type, const int *ids, int k, double t0, double t1, int samples, float *out) {
    if (samples <= 0) return;
    memset(out, 0, sizeof *out * (size_t)samples * (size_t)(k + 1));
    if (!s || k > 32) return;
    double sum[33] = { 0 }, step = samples > 1 ? (t1 - t0) / (samples - 1) : 0;
    int i = 0;
    for (int x = 0; x < samples; x++) {
        double t = t0 + step * x;
        for (; i < s->n && (double)s->items[i].at <= t; i++) {
            int id = by_type ? s->items[i].type : s->items[i].part, g = 0;
            while (g < k && ids[g] != id) g++;
            sum[g] += (double)s->items[i].size;
        }
        for (int g = 0; g <= k; g++) out[g * samples + x] = (float)sum[g];
    }
}

/* ---- text -------------------------------------------------------------------------------------------------- */

bool st_parse_size(const char *text, bool binary, uint64_t *out) {
    char *end;
    while (*text == ' ') text++;
    if (!((*text >= '0' && *text <= '9') || *text == '.')) return false;
    char num[40];
    size_t k = 0;
    const char *p = text;
    for (; (*p >= '0' && *p <= '9') || *p == '.' || *p == ','; p++) {
        if (k + 1 >= sizeof num) return false;
        if (*p == ',') {                /* "1,500" is a thousand and a half. "1,5" is one and a half */
            size_t d = strspn(p + 1, "0123456789");
            if (k && d == 3) continue;
        }
        num[k++] = *p == ',' ? '.' : *p;
    }
    num[k] = 0;
    double v = strtod(num, &end);
    if (*end) return false;
    while (*p == ' ') p++;
    static const char units[] = "kmgtp";
    int power = 3;                      /* GB */
    if (*p) {
        char u = (char)(*p | 32);
        const char *at = u ? strchr(units, u) : NULL;
        if (u == 'b') power = 0;
        else if (!at) return false;
        else {
            power = (int)(at - units) + 1;
            p++;
            if ((*p | 32) == 'i') p++;
        }
        if ((*p | 32) == 'b') p++;
        while (*p == ' ') p++;
        if (*p) return false;
    }
    for (int i = 0; i < power; i++) v *= binary ? 1024 : 1000;
    if (!(v >= 1) || v > 9e18) return false;
    *out = (uint64_t)v;
    return true;
}

typedef struct Text { char *s; size_t n, cap; bool bad; } Text;
static void add(Text *t, const char *fmt, ...) {
    char line[4096];
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (k < 0 || t->bad) return;
    if (k >= (int)sizeof line) k = (int)sizeof line - 1;
    if (t->n + (size_t)k + 1 > t->cap) {
        size_t cap = (t->cap ? t->cap * 2 : 8192) + (size_t)k;
        char *s = realloc(t->s, cap);
        if (!s) { t->bad = true; return; }
        t->s = s;
        t->cap = cap;
    }
    memcpy(t->s + t->n, line, (size_t)k + 1);
    t->n += (size_t)k;
}

/* A text cell. A name that starts as a formula gets a quote first, so a spreadsheet does not run it. */
static void cell(Text *t, const wchar_t *w) {
    char u[2048], q[4100];
    u8_from_w(u, sizeof u, w, -1);
    size_t k = 0;
    q[k++] = '"';
    if (strchr("=+-@\t\r", u[0]) && u[0]) q[k++] = '\'';
    for (const char *p = u; *p && k + 4 < sizeof q; p++) {
        if (*p == '"') q[k++] = '"';
        q[k++] = *p;
    }
    q[k++] = '"';
    q[k] = 0;
    add(t, "%s", q);
}

char *st_csv(const StPoint *p, int n, const StScan *scan, double t0, double t1, StStep step, int utc_off, size_t *len) {
    enum { CAP = 20000 };
    Text t = { 0 };
    StBucket *b = malloc(sizeof *b * CAP);
    if (!b) return NULL;
    int c = st_buckets(p, n, scan, t0, t1, step, utc_off, b, CAP);
    add(&t, "\xEF\xBB\xBF" "Date,Used (bytes),Change (bytes),Added (bytes),Removed (bytes),Files added,Largest file,Size of the largest file (bytes),Source\r\n");
    for (int i = 0; i < c; i++) {
        char d[32];
        st_date(d, sizeof d, b[i].t0, step == ST_HOUR, utc_off);
        bool rec = false;
        for (int k = 0; k < n && !rec; k++) rec = p[k].src == ST_RECORDED && p[k].at <= b[i].t1;
        add(&t, "%s,%.0f,%.0f,%llu,%llu,%u,", d, b[i].end, b[i].end - b[i].start, (unsigned long long)b[i].added,
            (unsigned long long)b[i].removed, b[i].files);
        if (b[i].item >= 0) {
            wchar_t *w = malloc(sizeof *w * 33000);
            if (w && st_item_path(scan, &scan->items[b[i].item], w, 33000)) cell(&t, w);
            free(w);
            add(&t, ",%llu", (unsigned long long)scan->items[b[i].item].size);
        } else add(&t, ",");
        add(&t, ",%s\r\n", rec ? "Recorded" : "Estimate");
    }
    free(b);
    if (t.bad) { free(t.s); return NULL; }
    *len = t.n;
    return t.s;
}
