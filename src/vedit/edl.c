/* edl.c: the edit list (docs/plans/m13-video-edit.md, section 2.2). Pure: no file access, no process. */
#include "../plat/plat_text.h"
#include "vedit.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

typedef struct Snapshot {
    VeditClip  *clips;
    int         n;
    VeditOver  *overs;
    int         novers;
    VeditMusic  music;
    int64_t     markers[VEDIT_MAX_MARKERS];
    int         nmarkers;
} Snapshot;

struct VeditUndo {
    Snapshot undo[VEDIT_UNDO_STEPS];
    int      nundo;
    Snapshot redo[VEDIT_UNDO_STEPS];
    int      nredo;
};

/* ---- filters --------------------------------------------------------------------------------------------------- */

void vedit_filters_reset(VeditFilters *f) {
    memset(f, 0, sizeof *f);
    f->speed = 1.0;
    f->contrast = 1.0;
    f->saturation = 1.0;
}

bool vedit_filters_active(const VeditFilters *f) {
    return f->crop_w > 0 || f->crop_h > 0 || f->rotate != 0 || f->flip_h || f->flip_v || f->mute || f->reverse || f->steady ||
           (f->speed != 1.0 && f->speed != 0.0) || f->brightness != 0.0 || f->contrast != 1.0 || f->saturation != 1.0 ||
           f->gain_db != 0.0 || f->fade_in_s > 0.0 || f->fade_out_s > 0.0 || f->loud_db != 0.0;
}

/* ---- snapshots ------------------------------------------------------------------------------------------------- */

static void snap_free(Snapshot *s) {
    free(s->clips);
    free(s->overs);
    memset(s, 0, sizeof *s);
}

static bool snap_take(const VeditList *l, Snapshot *s) {
    memset(s, 0, sizeof *s);
    s->n = l->nclips;
    s->novers = l->novers;
    s->music = l->music;
    s->nmarkers = l->nmarkers;
    memcpy(s->markers, l->markers, sizeof s->markers);
    if (l->nclips > 0) {
        s->clips = malloc((size_t)l->nclips * sizeof *s->clips);
        if (!s->clips) return false;
        memcpy(s->clips, l->clips, (size_t)l->nclips * sizeof *s->clips);
    }
    if (l->novers > 0) {
        s->overs = malloc((size_t)l->novers * sizeof *s->overs);
        if (!s->overs) { snap_free(s); return false; }
        memcpy(s->overs, l->overs, (size_t)l->novers * sizeof *s->overs);
    }
    return true;
}

static void clear_redo(VeditUndo *u) {
    for (int i = 0; i < u->nredo; i++) snap_free(&u->redo[i]);
    u->nredo = 0;
}

static bool fail(VeditList *l, VeditWhy why) {
    l->why = why;
    return false;
}

/* Called after the checks and before the change. One undo step for each change (or for each group). */
static bool push_undo(VeditList *l) {
    if (l->group > 0 && l->group_pushed) return true;
    VeditUndo *u = l->undo;
    Snapshot s;
    if (!snap_take(l, &s)) return fail(l, VEDIT_WHY_MEMORY);
    if (u->nundo == VEDIT_UNDO_STEPS) {
        snap_free(&u->undo[0]);
        memmove(&u->undo[0], &u->undo[1], (size_t)(VEDIT_UNDO_STEPS - 1) * sizeof u->undo[0]);
        u->nundo--;
    }
    u->undo[u->nundo++] = s;
    clear_redo(u);
    if (l->group > 0) l->group_pushed = 1;
    return true;
}

/* A snapshot goes back into the list. The list takes its clips. */
static void restore(VeditList *l, Snapshot *s) {
    free(l->clips);
    l->clips = s->clips;
    l->nclips = s->n;
    l->cap = s->n;
    l->novers = s->novers;
    if (s->novers > 0) memcpy(l->overs, s->overs, (size_t)s->novers * sizeof *l->overs);
    l->music = s->music;
    l->nmarkers = s->nmarkers;
    memcpy(l->markers, s->markers, sizeof l->markers);
    s->clips = NULL;
    snap_free(s);
    l->changes++;
}

bool vedit_undo(VeditList *l) {
    VeditUndo *u = l->undo;
    if (u->nundo == 0) return fail(l, VEDIT_WHY_NOTHING);
    Snapshot cur;
    if (!snap_take(l, &cur)) return fail(l, VEDIT_WHY_MEMORY);
    if (u->nredo == VEDIT_UNDO_STEPS) {
        snap_free(&u->redo[0]);
        memmove(&u->redo[0], &u->redo[1], (size_t)(VEDIT_UNDO_STEPS - 1) * sizeof u->redo[0]);
        u->nredo--;
    }
    u->redo[u->nredo++] = cur;
    Snapshot *s = &u->undo[--u->nundo];
    restore(l, s);
    return true;
}

bool vedit_redo(VeditList *l) {
    VeditUndo *u = l->undo;
    if (u->nredo == 0) return fail(l, VEDIT_WHY_NOTHING);
    Snapshot cur;
    if (!snap_take(l, &cur)) return fail(l, VEDIT_WHY_MEMORY);
    if (u->nundo == VEDIT_UNDO_STEPS) {
        snap_free(&u->undo[0]);
        memmove(&u->undo[0], &u->undo[1], (size_t)(VEDIT_UNDO_STEPS - 1) * sizeof u->undo[0]);
        u->nundo--;
    }
    u->undo[u->nundo++] = cur;
    Snapshot *s = &u->redo[--u->nredo];
    restore(l, s);
    return true;
}

void vedit_group_begin(VeditList *l) {
    if (l->group++ == 0) l->group_pushed = 0;
}

void vedit_group_end(VeditList *l) {
    if (l->group > 0) l->group--;
    if (l->group == 0) l->group_pushed = 0;
}

/* ---- the list -------------------------------------------------------------------------------------------------- */

VeditList *vedit_list_new(void) {
    VeditList *l = calloc(1, sizeof *l);
    if (!l) return NULL;
    l->undo = calloc(1, sizeof *l->undo);
    if (!l->undo) { free(l); return NULL; }
    l->on_keys = true;
    return l;
}

void vedit_list_free(VeditList *l) {
    if (!l) return;
    if (l->undo) {
        for (int i = 0; i < l->undo->nundo; i++) snap_free(&l->undo->undo[i]);
        clear_redo(l->undo);
        free(l->undo);
    }
    for (int i = 0; i < l->nsources; i++) {
        vedit_keys_free(l->sources[i].keys);
        free(l->sources[i].chapters);
    }
    free(l->clips);
    free(l->clipboard);
    free(l);
}

static bool reserve(VeditList *l, int n) {
    if (n <= l->cap) return true;
    int nc = l->cap ? l->cap * 2 : 8;
    while (nc < n) nc *= 2;
    VeditClip *p = realloc(l->clips, (size_t)nc * sizeof *p);
    if (!p) return false;
    l->clips = p;
    l->cap = nc;
    return true;
}

static void insert_clip(VeditList *l, int at, VeditClip c) {   /* the space is reserved */
    memmove(&l->clips[at + 1], &l->clips[at], (size_t)(l->nclips - at) * sizeof l->clips[0]);
    l->clips[at] = c;
    l->nclips++;
}

static VeditClip new_clip(int source, int64_t in, int64_t out) {
    VeditClip c;
    memset(&c, 0, sizeof c);
    c.source = source;
    c.in_us = in;
    c.out_us = out;
    vedit_filters_reset(&c.fx);
    return c;
}

int vedit_add_source(VeditList *l, const VeditSource *s) {
    if (l->nsources >= VEDIT_MAX_SOURCES || l->nclips >= VEDIT_MAX_CLIPS) { fail(l, VEDIT_WHY_FULL); return -1; }
    if (s->duration_us <= 0) { fail(l, VEDIT_WHY_BAD_ARG); return -1; }
    /* The same file again is not a second source: the new clip uses the source that is in the list. */
    int same = -1;
    for (int i = 0; i < l->nsources; i++)
        if (!plat_path_cmp(l->sources[i].path, s->path)) { same = i; break; }
    VeditKeys *keys = same >= 0 ? NULL : (s->keys ? s->keys : vedit_keys_new());
    /* No undo step when the list has no clip: an undo to an empty timeline is not useful (decision 11). */
    if ((same < 0 && !keys) || !reserve(l, l->nclips + 1) || (l->nclips > 0 && !push_undo(l))) {
        if (keys && keys != s->keys) vedit_keys_free(keys);
        l->why = VEDIT_WHY_MEMORY;
        return -1;
    }
    if (l->nclips == 0) clear_redo(l->undo);   /* push_undo does this in the other case */
    int idx = same;
    if (same < 0) {
        idx = l->nsources++;
        l->sources[idx] = *s;
        l->sources[idx].keys = keys;
    }
    const VeditSource *o = &l->sources[idx];
    insert_clip(l, l->nclips, new_clip(idx, o->start_us, o->start_us + o->duration_us));
    l->changes++;
    return idx;
}

int vedit_add_asset(VeditList *l, const VeditAsset *a) {
    for (int i = 0; i < l->nassets; i++)
        if (l->assets[i].kind == a->kind && !plat_path_cmp(l->assets[i].path, a->path)) { l->assets[i] = *a; return i; }
    if (l->nassets >= VEDIT_MAX_ASSETS) { fail(l, VEDIT_WHY_FULL); return -1; }
    l->assets[l->nassets] = *a;
    return l->nassets++;
}

/* ---- time mapping ---------------------------------------------------------------------------------------------- */

double vedit_clip_speed(const VeditClip *c) {
    double s = c->fx.speed;
    if (!(s > 0)) return 1.0;
    return s < 0.25 ? 0.25 : s > 4.0 ? 4.0 : s;
}

int64_t vedit_clip_len(const VeditClip *c) {
    double s = vedit_clip_speed(c);
    int64_t n = c->out_us - c->in_us;
    return s == 1.0 ? n : (int64_t)llround((double)n / s);
}

int64_t vedit_trans_len(const VeditList *l, int i) {
    if (i <= 0 || i >= l->nclips || l->clips[i].trans == VEDIT_TRANS_NONE) return 0;
    int64_t t = l->clips[i].trans_us, a = vedit_clip_len(&l->clips[i - 1]) / 2, b = vedit_clip_len(&l->clips[i]) / 2;
    if (t > a) t = a;
    if (t > b) t = b;
    return t > 0 ? t : 0;
}

int64_t vedit_clip_start(const VeditList *l, int clip) {
    int64_t n = 0;
    for (int i = 0; i < clip && i < l->nclips; i++) n += vedit_clip_len(&l->clips[i]) - vedit_trans_len(l, i + 1);
    return n;
}

int64_t vedit_length(const VeditList *l) { return vedit_clip_start(l, l->nclips); }

int64_t vedit_clip_source_time(const VeditClip *c, int64_t off) {
    double s = vedit_clip_speed(c);
    int64_t d = s == 1.0 ? off : (int64_t)llround((double)off * s);
    int64_t t = c->fx.reverse ? c->out_us - d : c->in_us + d;
    return t < c->in_us ? c->in_us : t > c->out_us ? c->out_us : t;
}

int64_t vedit_min_clip_us(const VeditSource *s) {
    if (s->fps_num > 0 && s->fps_den > 0) return (1000000ll * s->fps_den + s->fps_num - 1) / s->fps_num;
    return 33334;
}

/* The last clip that started at t (a transition belongs to the clip that comes in), and the offset in it. */
static bool locate(const VeditList *l, int64_t t, int *idx, int64_t *off) {
    int64_t pos = 0;
    if (t < 0) return false;
    bool found = false;
    for (int i = 0; i < l->nclips; i++) {
        int64_t len = vedit_clip_len(&l->clips[i]);
        if (t < pos) break;
        if (t < pos + len) { *idx = i; *off = t - pos; found = true; }
        pos += len - vedit_trans_len(l, i + 1);
    }
    return found;
}

bool vedit_at(const VeditList *l, int64_t t, int *clip, int64_t *source_us) {
    int i;
    int64_t off;
    if (l->nclips == 0 || t < 0) return false;
    if (!locate(l, t, &i, &off)) {
        if (t != vedit_length(l)) return false;
        i = l->nclips - 1;
        off = vedit_clip_len(&l->clips[i]);
    }
    if (clip) *clip = i;
    if (source_us) *source_us = vedit_clip_source_time(&l->clips[i], off);
    return true;
}

static double db(double v) { return v == 0.0 ? 1.0 : pow(10.0, v / 20.0); }

/* 0 to 1: the fades of a thing of length len at the offset off. */
static double fades(int64_t off, int64_t len, double in_s, double out_s) {
    double k = 1.0, a = (double)off / 1e6, b = (double)(len - off) / 1e6;
    if (in_s > 0 && a < in_s) k = a / in_s;
    if (out_s > 0 && b < out_s) k *= b / out_s;
    return k < 0 ? 0 : k > 1 ? 1 : k;
}

void vedit_mix_at(const VeditList *l, int64_t t, VeditMix *m) {
    memset(m, 0, sizeof *m);
    int i;
    int64_t off;
    if (l->nclips == 0 || t < 0) return;
    if (!locate(l, t, &i, &off)) {
        if (t != vedit_length(l)) return;
        i = l->nclips - 1;
        off = vedit_clip_len(&l->clips[i]);
    }
    int64_t tr = vedit_trans_len(l, i);
    int first = off < tr ? i - 1 : i;
    for (int c = first; c <= i; c++) {
        const VeditClip *k = &l->clips[c];
        int64_t len = vedit_clip_len(k), o = c == i ? off : len - tr + off;
        m->clip[m->n] = c;
        m->src[m->n] = vedit_clip_source_time(k, o);
        double f = fades(o, len, k->fx.fade_in_s, k->fx.fade_out_s);
        m->opacity[m->n] = f;
        m->volume[m->n] = k->fx.mute ? 0 : f * db(k->fx.gain_db + k->fx.loud_db);
        m->n++;
    }
    if (m->n == 2) {
        double p = 1.0 - (double)off / (double)tr;   /* as xfade counts it: 1 at the start, 0 at the end */
        double wa = p, wb = 1 - p;                   /* the parts of the two pictures */
        if (l->clips[i].trans == VEDIT_TRANS_BLACK) {   /* the first goes to black, then the second comes from black */
            wa = p > 0.5 ? 2 * p - 1 : 0;
            wb = p > 0.5 ? 0 : 1 - 2 * p;
        }
        m->volume[0] *= p;
        m->volume[1] *= 1 - p;
        wa *= m->opacity[0];
        wb *= m->opacity[1];
        m->opacity[1] = wb;                          /* the second picture is on top of the first */
        m->opacity[0] = wb < 1 ? wa / (1 - wb) : 0;
        if (m->opacity[0] > 1) m->opacity[0] = 1;
    }
}

bool vedit_music_at(const VeditList *l, int64_t t, double *volume, int64_t *file_us) {
    const VeditMusic *m = &l->music;
    if (!m->on || m->asset < 0 || m->asset >= l->nassets) return false;
    int64_t len = vedit_length(l), dur = l->assets[m->asset].duration_us - m->in_us, off = t - m->at_us;
    if (off < 0 || t >= len || dur <= 0) return false;
    int64_t play = len - m->at_us;
    if (!m->loop && play > dur) play = dur;
    if (off >= play) return false;
    if (volume) *volume = fades(off, play, m->fade_in_s, m->fade_out_s) * db(m->gain_db);
    if (file_us) *file_us = m->in_us + off % dur;
    return true;
}

double vedit_over_opacity(const VeditOver *o, int64_t t) {
    if (t < o->start_us || t >= o->end_us) return 0;
    double k = o->opacity;
    if (o->kind == VEDIT_OVER_TITLE && o->fade) k *= fades(t - o->start_us, o->end_us - o->start_us, VEDIT_TITLE_FADE_S, VEDIT_TITLE_FADE_S);
    return k;
}

void vedit_canvas(const VeditList *l, int *w, int *h) {
    *w = 1280;
    *h = 720;
    if (l->nclips == 0) return;
    const VeditClip *c = &l->clips[0];
    vedit_clip_size(&l->sources[c->source], &c->fx, w, h);
    *w = *w < 2 ? 2 : *w & ~1;
    *h = *h < 2 ? 2 : *h & ~1;
}

void vedit_clip_size(const VeditSource *s, const VeditFilters *f, int *w, int *h) {
    int a = s->width, b = s->height;
    if (s->rotation == 90 || s->rotation == 270) { int t = a; a = b; b = t; }
    if (f->crop_w > 0 && f->crop_h > 0) { a = f->crop_w; b = f->crop_h; }
    if (f->rotate == 90 || f->rotate == 270) { int t = a; a = b; b = t; }
    *w = a;
    *h = b;
}

/* ---- cut points ------------------------------------------------------------------------------------------------ */

/* The cut time s of a source, moved to the nearest keyframe, the start of the source or the end of it. */
static bool snap_cut(VeditList *l, const VeditSource *src, int64_t s, int64_t *out) {
    if (!l->on_keys) { *out = s; return true; }
    if (!src->keys || !vedit_keys_covers(src->keys, s, VEDIT_SNAP_NEAREST)) return fail(l, VEDIT_WAIT_KEYS);
    int64_t end = src->start_us + src->duration_us;
    int64_t best = src->start_us;
    int64_t bd = s > best ? s - best : best - s;
    int64_t cand[2] = { end, 0 };
    int ncand = 1;
    int64_t k;
    if (vedit_keys_snap(src->keys, s, VEDIT_SNAP_NEAREST, &k)) { cand[1] = k; ncand = 2; }
    for (int i = 0; i < ncand; i++) {
        int64_t d = s > cand[i] ? s - cand[i] : cand[i] - s;
        if (d < bd || (d == bd && cand[i] < best)) { bd = d; best = cand[i]; }
    }
    *out = best;
    return true;
}

static bool clip_ok(VeditList *l, int clip) {
    if (clip < 0 || clip >= l->nclips) return fail(l, VEDIT_WHY_BAD_ARG);
    return true;
}

/* Cuts clip i at the source time s. The space is reserved. The fades and the transition stay at the outer edges. */
static void cut_clip(VeditList *l, int i, int64_t s) {
    VeditClip a = l->clips[i], b = a;
    if (a.fx.reverse) { a.in_us = s; b.out_us = s; }
    else { a.out_us = s; b.in_us = s; }
    a.fx.fade_out_s = 0;
    b.fx.fade_in_s = 0;
    b.trans = VEDIT_TRANS_NONE;
    b.trans_us = 0;
    l->clips[i] = a;
    insert_clip(l, i + 1, b);
}

bool vedit_split(VeditList *l, int64_t t) {
    int i;
    int64_t off;
    if (!locate(l, t, &i, &off)) return fail(l, l->nclips ? VEDIT_WHY_AT_EDGE : VEDIT_WHY_BAD_ARG);
    VeditClip c = l->clips[i];
    const VeditSource *src = &l->sources[c.source];
    int64_t s;
    if (!snap_cut(l, src, vedit_clip_source_time(&c, off), &s)) return false;
    if (s <= c.in_us || s >= c.out_us) return fail(l, VEDIT_WHY_AT_EDGE);
    int64_t min = vedit_min_clip_us(src);
    if (s - c.in_us < min || c.out_us - s < min) return fail(l, VEDIT_WHY_TOO_SHORT);
    if (l->nclips >= VEDIT_MAX_CLIPS) return fail(l, VEDIT_WHY_FULL);
    if (!reserve(l, l->nclips + 1) || !push_undo(l)) return fail(l, VEDIT_WHY_MEMORY);
    cut_clip(l, i, s);
    l->changes++;
    return true;
}

/* Moves one edge to the source time s (already moved to a cut point). */
static bool move_edge(VeditList *l, int clip, VeditEdge which, int64_t s) {
    VeditClip c = l->clips[clip];
    const VeditSource *src = &l->sources[c.source];
    int64_t min = vedit_min_clip_us(src);
    int64_t lo = src->start_us, hi = src->start_us + src->duration_us;
    bool in = (which == VEDIT_EDGE_START) != (c.fx.reverse != 0);   /* the edge at the start of the source range */
    if (s == (in ? c.in_us : c.out_us)) return fail(l, VEDIT_WHY_AT_EDGE);
    if (s < lo || s > hi) return fail(l, VEDIT_WHY_BAD_ARG);
    if (in ? s > c.out_us - min : s < c.in_us + min) return fail(l, VEDIT_WHY_TOO_SHORT);
    if (!push_undo(l)) return false;
    if (in) l->clips[clip].in_us = s;
    else l->clips[clip].out_us = s;
    l->changes++;
    return true;
}

static bool set_edge(VeditList *l, int clip, VeditEdge which, int64_t t) {
    if (!clip_ok(l, clip)) return false;
    VeditClip c = l->clips[clip];
    int64_t cs = vedit_clip_start(l, clip);
    if (t < cs || t > cs + vedit_clip_len(&c)) return fail(l, VEDIT_WHY_BAD_ARG);
    int64_t s;
    if (!snap_cut(l, &l->sources[c.source], vedit_clip_source_time(&c, t - cs), &s)) return false;
    /* A cut point outside the clip is an edge: the clip does not grow with these two operations. */
    bool in = (which == VEDIT_EDGE_START) != (c.fx.reverse != 0);
    if (in ? s <= c.in_us : s >= c.out_us) return fail(l, VEDIT_WHY_AT_EDGE);
    return move_edge(l, clip, which, s);
}

bool vedit_set_start(VeditList *l, int clip, int64_t t) { return set_edge(l, clip, VEDIT_EDGE_START, t); }
bool vedit_set_end(VeditList *l, int clip, int64_t t) { return set_edge(l, clip, VEDIT_EDGE_END, t); }

bool vedit_trim_edge(VeditList *l, int clip, VeditEdge which, int64_t source_us) {
    if (!clip_ok(l, clip)) return false;
    const VeditSource *src = &l->sources[l->clips[clip].source];
    int64_t lo = src->start_us, hi = src->start_us + src->duration_us;
    if (source_us < lo) source_us = lo;
    if (source_us > hi) source_us = hi;
    int64_t s;
    if (!snap_cut(l, src, source_us, &s)) return false;
    return move_edge(l, clip, which, s);
}

/* ---- the marked clips ------------------------------------------------------------------------------------------- */

int vedit_marked(const VeditList *l) {
    int n = 0;
    for (int i = 0; i < l->nclips; i++) n += l->clips[i].marked != 0;
    return n;
}

void vedit_mark(VeditList *l, int from, int to, bool only) {
    if (from > to) { int t = from; from = to; to = t; }
    for (int i = 0; i < l->nclips; i++) {
        if (i >= from && i <= to) l->clips[i].marked = 1;
        else if (only) l->clips[i].marked = 0;
    }
}

/* Only clip is marked during op; then the marks of the other clips come back. */
static bool with_one(VeditList *l, int clip, bool (*op)(VeditList *)) {
    if (!clip_ok(l, clip)) return false;
    unsigned char was[VEDIT_MAX_CLIPS];
    int n = l->nclips;
    for (int i = 0; i < n; i++) was[i] = (unsigned char)(l->clips[i].marked != 0);
    vedit_mark(l, clip, clip, true);
    bool ok = op(l);
    for (int i = 0; i < l->nclips; i++) l->clips[i].marked = was[l->nclips < n && i >= clip ? i + 1 : i];
    return ok;
}

bool vedit_delete_marked(VeditList *l) {
    if (!vedit_marked(l)) return fail(l, VEDIT_WHY_NOT_MARKED);
    if (!push_undo(l)) return false;
    int n = 0;
    for (int i = 0; i < l->nclips; i++)
        if (!l->clips[i].marked) l->clips[n++] = l->clips[i];
    l->nclips = n;
    l->changes++;
    return true;
}

bool vedit_copy_marked(VeditList *l) {
    int n = vedit_marked(l);
    if (!n) return fail(l, VEDIT_WHY_NOT_MARKED);
    VeditClip *c = malloc((size_t)n * sizeof *c);
    if (!c) return fail(l, VEDIT_WHY_MEMORY);
    n = 0;
    for (int i = 0; i < l->nclips; i++)
        if (l->clips[i].marked) c[n++] = l->clips[i];
    free(l->clipboard);
    l->clipboard = c;
    l->nclipboard = n;
    return true;
}

bool vedit_cut_marked(VeditList *l) { return vedit_copy_marked(l) && vedit_delete_marked(l); }

bool vedit_delete(VeditList *l, int clip) { return with_one(l, clip, vedit_delete_marked); }
bool vedit_copy(VeditList *l, int clip) { return with_one(l, clip, vedit_copy_marked); }
bool vedit_cut(VeditList *l, int clip) { return with_one(l, clip, vedit_cut_marked); }

bool vedit_move_marked(VeditList *l, int to) {
    int n = l->nclips, m = vedit_marked(l);
    if (!m) return fail(l, VEDIT_WHY_NOT_MARKED);
    if (to < 0 || to > n) return fail(l, VEDIT_WHY_BAD_ARG);
    VeditClip *c = malloc((size_t)n * sizeof *c);
    if (!c) return fail(l, VEDIT_WHY_MEMORY);
    int k = 0;
    for (int i = 0; i < to; i++) if (!l->clips[i].marked) c[k++] = l->clips[i];
    for (int i = 0; i < n; i++) if (l->clips[i].marked) c[k++] = l->clips[i];
    for (int i = to; i < n; i++) if (!l->clips[i].marked) c[k++] = l->clips[i];
    bool same = !memcmp(c, l->clips, (size_t)n * sizeof *c);
    if (same || !push_undo(l)) { free(c); return same ? fail(l, VEDIT_WHY_NOTHING) : false; }
    memcpy(l->clips, c, (size_t)n * sizeof *c);
    free(c);
    l->changes++;
    return true;
}

bool vedit_paste(VeditList *l, int64_t t) {
    int nb = l->nclipboard;
    if (nb <= 0) return fail(l, VEDIT_WHY_EMPTY_CLIPBOARD);
    if (l->nclips + nb >= VEDIT_MAX_CLIPS) return fail(l, VEDIT_WHY_FULL);
    int i = 0, at;
    int64_t off = 0, s = 0;
    bool split = false;
    if (t <= 0 || l->nclips == 0) at = 0;
    else if (!locate(l, t, &i, &off)) at = l->nclips;
    else if (off == 0) at = i;
    else {
        VeditClip c = l->clips[i];
        const VeditSource *src = &l->sources[c.source];
        if (!snap_cut(l, src, vedit_clip_source_time(&c, off), &s)) return false;
        int64_t min = vedit_min_clip_us(src);
        bool rev = c.fx.reverse != 0;
        if (s - c.in_us < min) at = rev ? i + 1 : i;
        else if (c.out_us - s < min) at = rev ? i : i + 1;
        else { at = i + 1; split = true; }
    }
    if (!reserve(l, l->nclips + nb + 1) || !push_undo(l)) return fail(l, VEDIT_WHY_MEMORY);
    if (split) cut_clip(l, i, s);
    vedit_mark(l, -1, -1, true);
    for (int k = 0; k < nb; k++) {
        insert_clip(l, at + k, l->clipboard[k]);
        l->clips[at + k].marked = 1;
    }
    l->changes++;
    return true;
}

/* ---- filters, transitions, titles, pictures, music and markers --------------------------------------------------- */

static void copy_groups(VeditFilters *d, const VeditFilters *f, unsigned mask) {
    if (mask & VEDIT_FX_CROP) { d->crop_w = f->crop_w; d->crop_h = f->crop_h; d->crop_x = f->crop_x; d->crop_y = f->crop_y; }
    if (mask & VEDIT_FX_ROTATE) d->rotate = f->rotate;
    if (mask & VEDIT_FX_FLIP) { d->flip_h = f->flip_h; d->flip_v = f->flip_v; }
    if (mask & VEDIT_FX_SPEED) d->speed = f->speed;
    if (mask & VEDIT_FX_COLOR) { d->brightness = f->brightness; d->contrast = f->contrast; d->saturation = f->saturation; }
    if (mask & VEDIT_FX_GAIN) d->gain_db = f->gain_db;
    if (mask & VEDIT_FX_MUTE) d->mute = f->mute;
    if (mask & VEDIT_FX_FADE) { d->fade_in_s = f->fade_in_s; d->fade_out_s = f->fade_out_s; }
    if (mask & VEDIT_FX_REVERSE) d->reverse = f->reverse;
    if (mask & VEDIT_FX_STEADY) d->steady = f->steady;
    if (mask & VEDIT_FX_LOUD) d->loud_db = f->loud_db;
}

/* A crop that is outside the picture (the clips can have different sizes, and a project can be damaged) gets smaller. */
void vedit_fit_crop(const VeditSource *s, VeditFilters *f) {
    int w = s->width, h = s->height;
    if (f->crop_w <= 0 || f->crop_h <= 0) { f->crop_w = f->crop_h = f->crop_x = f->crop_y = 0; return; }
    if (w <= 0 || h <= 0) return;
    if (s->rotation == 90 || s->rotation == 270) { int t = w; w = h; h = t; }
    if (f->crop_w > w) f->crop_w = w;
    if (f->crop_h > h) f->crop_h = h;
    if (f->crop_x < 0) f->crop_x = 0;
    if (f->crop_y < 0) f->crop_y = 0;
    if (f->crop_x > w - f->crop_w) f->crop_x = w - f->crop_w;
    if (f->crop_y > h - f->crop_h) f->crop_y = h - f->crop_h;
    if (f->crop_w == w && f->crop_h == h) f->crop_w = f->crop_h = f->crop_x = f->crop_y = 0;
}

bool vedit_apply_filters(VeditList *l, const VeditFilters *f, unsigned mask, bool all) {
    if (!all && !vedit_marked(l)) return fail(l, VEDIT_WHY_NOT_MARKED);
    bool any = false;
    for (int i = 0; i < l->nclips && !any; i++) {
        if (!all && !l->clips[i].marked) continue;
        VeditFilters n = l->clips[i].fx;
        copy_groups(&n, f, mask);
        vedit_fit_crop(&l->sources[l->clips[i].source], &n);
        any = memcmp(&n, &l->clips[i].fx, sizeof n) != 0;
    }
    if (!any) return fail(l, VEDIT_WHY_NOTHING);
    if (!push_undo(l)) return false;
    for (int i = 0; i < l->nclips; i++)
        if (all || l->clips[i].marked) {
            copy_groups(&l->clips[i].fx, f, mask);
            vedit_fit_crop(&l->sources[l->clips[i].source], &l->clips[i].fx);
        }
    l->changes++;
    return true;
}

bool vedit_set_filters(VeditList *l, const VeditFilters *f) { return vedit_apply_filters(l, f, VEDIT_FX_ALL, true); }

bool vedit_set_transition(VeditList *l, int clip, VeditTrans kind, int64_t us) {
    if (clip < 1 || clip >= l->nclips || kind < 0 || kind >= VEDIT_TRANS_COUNT) return fail(l, VEDIT_WHY_BAD_ARG);
    if (kind == VEDIT_TRANS_NONE) us = 0;
    else if (us < 100000) us = 100000;
    else if (us > 5000000) us = 5000000;
    if (l->clips[clip].trans == (int)kind && l->clips[clip].trans_us == us) return fail(l, VEDIT_WHY_NOTHING);
    if (!push_undo(l)) return false;
    l->clips[clip].trans = kind;
    l->clips[clip].trans_us = us;
    l->changes++;
    return true;
}

static bool over_ok(const VeditList *l, const VeditOver *o) {
    if (o->end_us <= o->start_us || o->start_us < 0) return false;
    if (o->kind == VEDIT_OVER_TITLE) return true;
    return o->asset >= 0 && o->asset < l->nassets && l->assets[o->asset].kind == VEDIT_ASSET_PICTURE;
}

int vedit_add_over(VeditList *l, const VeditOver *o) {
    if (!over_ok(l, o)) { fail(l, VEDIT_WHY_BAD_ARG); return -1; }
    if (l->novers >= VEDIT_MAX_OVERS) { fail(l, VEDIT_WHY_FULL); return -1; }
    if (!push_undo(l)) return -1;
    l->overs[l->novers++] = *o;
    l->changes++;
    return l->novers - 1;
}

bool vedit_set_over(VeditList *l, int i, const VeditOver *o) {
    if (i < 0 || i >= l->novers || !over_ok(l, o)) return fail(l, VEDIT_WHY_BAD_ARG);
    if (!memcmp(&l->overs[i], o, sizeof *o)) return fail(l, VEDIT_WHY_NOTHING);
    if (!push_undo(l)) return false;
    l->overs[i] = *o;
    l->changes++;
    return true;
}

bool vedit_delete_over(VeditList *l, int i) {
    if (i < 0 || i >= l->novers) return fail(l, VEDIT_WHY_BAD_ARG);
    if (!push_undo(l)) return false;
    memmove(&l->overs[i], &l->overs[i + 1], (size_t)(l->novers - i - 1) * sizeof l->overs[0]);
    l->novers--;
    l->changes++;
    return true;
}

bool vedit_set_music(VeditList *l, const VeditMusic *m) {
    if (m->on && (m->asset < 0 || m->asset >= l->nassets || l->assets[m->asset].kind != VEDIT_ASSET_SOUND || m->at_us < 0 ||
                  m->in_us < 0 || m->in_us >= l->assets[m->asset].duration_us))
        return fail(l, VEDIT_WHY_BAD_ARG);
    if (!memcmp(&l->music, m, sizeof *m)) return fail(l, VEDIT_WHY_NOTHING);
    if (!push_undo(l)) return false;
    l->music = *m;
    l->changes++;
    return true;
}

bool vedit_toggle_marker(VeditList *l, int64_t t, int64_t near_us) {
    if (t < 0) return fail(l, VEDIT_WHY_BAD_ARG);
    for (int i = 0; i < l->nmarkers; i++) {
        int64_t d = l->markers[i] - t;
        if ((d < 0 ? -d : d) > near_us) continue;
        if (!push_undo(l)) return false;
        memmove(&l->markers[i], &l->markers[i + 1], (size_t)(l->nmarkers - i - 1) * sizeof l->markers[0]);
        l->nmarkers--;
        l->changes++;
        return true;
    }
    if (l->nmarkers >= VEDIT_MAX_MARKERS) return fail(l, VEDIT_WHY_FULL);
    if (!push_undo(l)) return false;
    int i = l->nmarkers++;
    while (i > 0 && l->markers[i - 1] > t) { l->markers[i] = l->markers[i - 1]; i--; }
    l->markers[i] = t;
    l->changes++;
    return true;
}

bool vedit_next_marker(const VeditList *l, int64_t t, int dir, int64_t *out) {
    if (dir > 0) {
        for (int i = 0; i < l->nmarkers; i++)
            if (l->markers[i] > t) { *out = l->markers[i]; return true; }
    } else {
        for (int i = l->nmarkers - 1; i >= 0; i--)
            if (l->markers[i] < t) { *out = l->markers[i]; return true; }
    }
    return false;
}
