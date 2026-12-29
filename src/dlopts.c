/* dlopts.c: see dlopts.h. */
#include "dlopts.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat/plat_compat.h"

typedef struct Out { char *p; int cap, n; bool full; } Out;

static void put(Out *o, const char *key, const char *value) {
    if (!value || !value[0] || o->full) return;
    int k = snprintf(o->p + o->n, (size_t)(o->cap - o->n), "%s=%s\n", key, value);
    if (k < 0 || k >= o->cap - o->n) { o->full = true; return; }
    for (char *c = o->p + o->n + strlen(key) + 1; c[0] && c[1]; c++)   /* a tab or a line end from a paste */
        if ((unsigned char)*c < 32) *c = ' ';
    o->n += k;
}

static void trim(const char *s, char *out, int cap) {
    while (*s == ' ') s++;
    snprintf(out, (size_t)cap, "%s", s);
    size_t n = strlen(out);
    while (n && out[n - 1] == ' ') out[--n] = 0;
}

static void put_trim(Out *o, const char *key, const char *value) {
    char t[1100];
    trim(value, t, sizeof t);
    put(o, key, t);
}

/* A list that the user typed with spaces or ";" gets commas. */
static void put_list(Out *o, const char *key, const char *value) {
    char t[1100];
    int n = 0;
    for (const char *s = value; *s && n < (int)sizeof t - 1; s++) {
        char c = *s == ' ' || *s == ';' || *s == '\n' ? ',' : *s;
        if (c == ',' && (!n || t[n - 1] == ',')) continue;
        t[n++] = c;
    }
    while (n && t[n - 1] == ',') n--;
    t[n] = 0;
    put(o, key, t);
}

bool dlopts_build(const DlForm *f, char *out, int cap) {
    Out o = { out, cap, 0, false };
    out[0] = 0;
    if (f->audio) put(&o, "sound", f->sound);
    else {
        put(&o, "quality", f->quality);
        put(&o, "container", f->container);
        put_list(&o, "subs", f->subs);
        if (f->subs[0] && f->autosubs) put(&o, "autosubs", "1");
        if (f->sponsor) put(&o, "sponsor", "1");
    }
    if (f->meta) put(&o, "meta", "1");
    if (f->playlist) {
        put_list(&o, "items", f->items);
        if (!f->items[0]) put(&o, "items", "all");
    }
    put_trim(&o, "cut", f->cut);
    put(&o, "browser", f->browser);
    put_trim(&o, "cookiefile", f->cookies);
    put_trim(&o, "name", f->name);
    char h[160];
    trim(f->hash, h, sizeof h);
    const char *colon = strrchr(h, ':');                /* "sha256:abc..." */
    put(&o, "hash", colon ? colon + 1 : h);
    if (f->user[0]) {
        put(&o, "user", f->user);
        put(&o, "pass", f->pass);
    }
    put_trim(&o, "header", f->header);
    put_trim(&o, "ratio", f->ratio);
    put_list(&o, "trackers", f->trackers);
    if (f->pick) put(&o, "pick", "1");
    if (o.full) out[0] = 0;
    return !o.full;
}

int dlopts_minutes(const char *s) {
    int h, m;
    char tail;
    while (*s == ' ') s++;
    if (sscanf(s, "%d:%d%c", &h, &m, &tail) != 2 || h < 0 || h > 23 || m < 0 || m > 59) return -1;
    return h * 60 + m;
}

bool dlopts_slow_now(int now, int from, int to) {
    if (from == to) return true;
    return from < to ? now >= from && now < to : now >= from || now < to;
}

int64_t dlopts_start(const char *s, time_t now) {
    while (*s == ' ') s++;
    if (!*s) return 0;
    int y, mo, d, h, mi;
    char tail;
    struct tm tm;
    if (*s == '+') {
        long m = strtol(s + 1, (char **)&s, 10);
        while (*s == ' ') s++;
        if (*s || m <= 0 || m > 60 * 24 * 366) return -1;
        return ((int64_t)now + m * 60) * 1000;
    }
    if (localtime_s(&tm, &now)) return -1;
    bool day = sscanf(s, "%d-%d-%d %d:%d%c", &y, &mo, &d, &h, &mi, &tail) == 5;
    if (day) {
        if (y < 2020 || y > 2200 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59) return -1;
        tm.tm_year = y - 1900;
        tm.tm_mon = mo - 1;
        tm.tm_mday = d;
    } else {
        int m = dlopts_minutes(s);
        if (m < 0) return -1;
        h = m / 60;
        mi = m % 60;
    }
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = 0;
    tm.tm_isdst = -1;
    time_t at = mktime(&tm);
    if (day && (tm.tm_mday != d || at <= now)) return -1;   /* 31 February, or a time in the past */
    if (at <= now) {
        tm.tm_mday++;
        tm.tm_isdst = -1;
        at = mktime(&tm);
    }
    return (int64_t)at * 1000;
}

/* ---- the order ----------------------------------------------------------------------------------------------- */

static const RemoteDlEvent *sort_rows;   /* the UI thread only */
static DlSort sort_by;
static bool sort_down;

static double part(const RemoteDlEvent *e) {
    if (e->state == REMOTE_DL_FINISHED || e->state == REMOTE_DL_SEEDING) return 1;
    return e->total ? (double)e->done / (double)e->total : 0;
}

static double left(const RemoteDlEvent *e) {
    if (e->state != REMOTE_DL_ACTIVE || !e->down || e->done >= e->total) return 1e30;
    return (double)(e->total - e->done) / (double)e->down;
}

static int num(double a, double b) { return a < b ? -1 : a > b; }

static int by(const void *pa, const void *pb) {
    int ia = *(const int *)pa, ib = *(const int *)pb;
    const RemoteDlEvent *a = &sort_rows[ia], *b = &sort_rows[ib];
    int r = 0;
    switch (sort_by) {
    case DL_BY_NAME: r = _stricmp(a->name, b->name); break;
    case DL_BY_SIZE: r = num((double)a->total, (double)b->total); break;
    case DL_BY_PROGRESS: r = num(part(a), part(b)); break;
    case DL_BY_STATE: r = num(a->state, b->state); break;
    case DL_BY_DOWN: r = num((double)a->down, (double)b->down); break;
    case DL_BY_UP: r = num((double)a->up, (double)b->up); break;
    case DL_BY_LEFT: r = num(left(a), left(b)); break;
    case DL_BY_PEERS: r = num(a->peers, b->peers); break;
    case DL_BY_ADDED: r = num((double)a->added, (double)b->added); break;
    default: break;
    }
    if (r) return sort_down ? -r : r;
    return ia - ib;
}

void dlopts_order(const RemoteDlEvent *rows, int n, DlSort key, bool down, int *out) {
    for (int i = 0; i < n; i++) out[i] = i;
    if (key == DL_BY_QUEUE) return;
    sort_rows = rows;
    sort_by = key;
    sort_down = down;
    qsort(out, (size_t)n, sizeof *out, by);
}

/* The pattern: its start and end in the link, the two numbers and the digits of the first one. */
static bool pattern(const char *s, const char **a, const char **b, int *from, int *to, int *digits) {
    for (const char *p = strchr(s, '['); p; p = strchr(p + 1, '[')) {
        int n = 0, m = 0;
        if (sscanf(p, "[%6d-%6d%n", from, to, &n) != 2 || p[n] != ']' || p[1] == '-' || p[1] == '+' || p[1] == ' ') continue;
        while (p[1 + m] != '-') m++;
        if (*to < *from || *to - *from >= 1000) continue;
        *a = p;
        *b = p + n + 1;
        *digits = m;
        return true;
    }
    return false;
}

int dlopts_batch(const char *link) {
    /* The name in a magnet link and the path of a torrent file can have such a part: they are one download. */
    if (_strnicmp(link, "http://", 7) && _strnicmp(link, "https://", 8) && _strnicmp(link, "ftp://", 6) && _strnicmp(link, "sftp://", 7)) return 1;
    const char *a, *b;
    int from, to, digits;
    return pattern(link, &a, &b, &from, &to, &digits) ? to - from + 1 : 1;
}

bool dlopts_batch_link(const char *link, int i, char *out, int cap) {
    const char *a, *b;
    int from, to, digits, n;
    if (pattern(link, &a, &b, &from, &to, &digits)) n = snprintf(out, (size_t)cap, "%.*s%0*d%s", (int)(a - link), link, digits, from + i, b);
    else n = snprintf(out, (size_t)cap, "%s", link);
    return n >= 0 && n < cap;
}

bool dlopts_links(const char *s) {
    static const char *const good[] = { "http://", "https://", "ftp://", "sftp://", "magnet:?" };
    int links = 0;
    for (;;) {
        s += strspn(s, " \t\r\n");
        if (!*s) return links > 0;
        size_t n = strcspn(s, " \t\r\n");
        bool ok = false;
        for (int i = 0; i < 5; i++) {
            size_t k = strlen(good[i]);
            ok |= n > k && !_strnicmp(s, good[i], k);
        }
        if (!ok) return false;
        links++;
        s += n;
    }
}
