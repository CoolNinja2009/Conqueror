/* edl.c: the edit list (docs/plans/m13-video-edit.md, section 2.2). Pure: no file access, no process. */
#include "../plat/plat_text.h"
#include "vedit.h"

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

typedef struct Snapshot {
    VeditClip   *clips;
    int          n;
    VeditFilters filters;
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
    return f->crop_w > 0 || f->crop_h > 0 || f->rotate != 0 || (f->speed != 1.0 && f->speed != 0.0) ||
           f->brightness != 0.0 || f->contrast != 1.0 || f->saturation != 1.0 || f->gain_db != 0.0 || f->fade_in_s > 0.0 ||
           f->fade_out_s > 0.0;
}

/* ---- snapshots ------------------------------------------------------------------------------------------------- */

static bool snap_take(const VeditList *l, Snapshot *s) {
    s->n = l->nclips;
    s->filters = l->filters;
    s->clips = NULL;
    if (l->nclips > 0) {
        s->clips = malloc((size_t)l->nclips * sizeof *s->clips);
        if (!s->clips) return false;
        memcpy(s->clips, l->clips, (size_t)l->nclips * sizeof *s->clips);
    }
    return true;
}

static void snap_free(Snapshot *s) {
    free(s->clips);
    s->clips = NULL;
    s->n = 0;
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
    l->filters = s->filters;
    s->clips = NULL;
    s->n = 0;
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
    vedit_filters_reset(&l->filters);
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
    for (int i = 0; i < l->nsources; i++) vedit_keys_free(l->sources[i].keys);
    free(l->clips);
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
    if (same >= 0) {
        const VeditSource *o = &l->sources[same];
        VeditClip c = { same, o->start_us, o->start_us + o->duration_us };
        insert_clip(l, l->nclips, c);
        l->changes++;
        return same;
    }
    int idx = l->nsources++;
    l->sources[idx] = *s;
    l->sources[idx].keys = keys;
    VeditClip c = { idx, s->start_us, s->start_us + s->duration_us };
    insert_clip(l, l->nclips, c);
    l->changes++;
    return idx;
}

/* ---- time mapping ---------------------------------------------------------------------------------------------- */

int64_t vedit_length(const VeditList *l) {
    int64_t n = 0;
    for (int i = 0; i < l->nclips; i++) n += l->clips[i].out_us - l->clips[i].in_us;
    return n;
}

int64_t vedit_clip_start(const VeditList *l, int clip) {
    int64_t n = 0;
    for (int i = 0; i < clip && i < l->nclips; i++) n += l->clips[i].out_us - l->clips[i].in_us;
    return n;
}

int64_t vedit_min_clip_us(const VeditSource *s) {
    if (s->fps_num > 0 && s->fps_den > 0) return (1000000ll * s->fps_den + s->fps_num - 1) / s->fps_num;
    return 33334;
}

static bool locate(const VeditList *l, int64_t t, int *idx, int64_t *off) {
    int64_t pos = 0;
    if (t < 0) return false;
    for (int i = 0; i < l->nclips; i++) {
        int64_t len = l->clips[i].out_us - l->clips[i].in_us;
        if (t >= pos && t < pos + len) { *idx = i; *off = t - pos; return true; }
        pos += len;
    }
    return false;
}

bool vedit_at(const VeditList *l, int64_t t, int *clip, int64_t *source_us) {
    int i;
    int64_t off;
    if (l->nclips == 0 || t < 0) return false;
    if (locate(l, t, &i, &off)) {
        if (clip) *clip = i;
        if (source_us) *source_us = l->clips[i].in_us + off;
        return true;
    }
    if (t == vedit_length(l)) {
        if (clip) *clip = l->nclips - 1;
        if (source_us) *source_us = l->clips[l->nclips - 1].out_us;
        return true;
    }
    return false;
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

bool vedit_split(VeditList *l, int64_t t) {
    int i;
    int64_t off;
    if (!locate(l, t, &i, &off)) return fail(l, l->nclips ? VEDIT_WHY_AT_EDGE : VEDIT_WHY_BAD_ARG);
    VeditClip c = l->clips[i];
    const VeditSource *src = &l->sources[c.source];
    int64_t s;
    if (!snap_cut(l, src, c.in_us + off, &s)) return false;
    if (s <= c.in_us || s >= c.out_us) return fail(l, VEDIT_WHY_AT_EDGE);
    int64_t min = vedit_min_clip_us(src);
    if (s - c.in_us < min || c.out_us - s < min) return fail(l, VEDIT_WHY_TOO_SHORT);
    if (l->nclips >= VEDIT_MAX_CLIPS) return fail(l, VEDIT_WHY_FULL);
    if (!reserve(l, l->nclips + 1) || !push_undo(l)) return fail(l, VEDIT_WHY_MEMORY);
    VeditClip tail = { c.source, s, c.out_us };
    l->clips[i].out_us = s;
    insert_clip(l, i + 1, tail);
    l->changes++;
    return true;
}

/* Moves one edge to the source time s (already moved to a cut point). */
static bool move_edge(VeditList *l, int clip, VeditEdge which, int64_t s) {
    VeditClip c = l->clips[clip];
    const VeditSource *src = &l->sources[c.source];
    int64_t min = vedit_min_clip_us(src);
    int64_t lo = src->start_us, hi = src->start_us + src->duration_us;
    if (which == VEDIT_EDGE_START) {
        if (s == c.in_us) return fail(l, VEDIT_WHY_AT_EDGE);
        if (s < lo || s > c.out_us - min) return fail(l, s < lo ? VEDIT_WHY_BAD_ARG : VEDIT_WHY_TOO_SHORT);
        if (!push_undo(l)) return false;
        l->clips[clip].in_us = s;
    } else {
        if (s == c.out_us) return fail(l, VEDIT_WHY_AT_EDGE);
        if (s > hi || s < c.in_us + min) return fail(l, s > hi ? VEDIT_WHY_BAD_ARG : VEDIT_WHY_TOO_SHORT);
        if (!push_undo(l)) return false;
        l->clips[clip].out_us = s;
    }
    l->changes++;
    return true;
}

static bool set_edge(VeditList *l, int clip, VeditEdge which, int64_t t) {
    if (!clip_ok(l, clip)) return false;
    VeditClip c = l->clips[clip];
    int64_t cs = vedit_clip_start(l, clip);
    int64_t len = c.out_us - c.in_us;
    if (t < cs || t > cs + len) return fail(l, VEDIT_WHY_BAD_ARG);
    int64_t s;
    if (!snap_cut(l, &l->sources[c.source], c.in_us + (t - cs), &s)) return false;
    /* A cut point outside the clip is an edge: the clip does not grow with these two operations. */
    if (which == VEDIT_EDGE_START ? s <= c.in_us : s >= c.out_us) return fail(l, VEDIT_WHY_AT_EDGE);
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

bool vedit_delete(VeditList *l, int clip) {
    if (!clip_ok(l, clip)) return false;
    if (!push_undo(l)) return false;
    memmove(&l->clips[clip], &l->clips[clip + 1], (size_t)(l->nclips - clip - 1) * sizeof l->clips[0]);
    l->nclips--;
    l->changes++;
    return true;
}

bool vedit_copy(VeditList *l, int clip) {
    if (!clip_ok(l, clip)) return false;
    l->clipboard = l->clips[clip];
    l->has_clipboard = true;
    return true;
}

bool vedit_cut(VeditList *l, int clip) {
    if (!clip_ok(l, clip)) return false;
    VeditClip keep = l->clips[clip];
    if (!vedit_delete(l, clip)) return false;
    l->clipboard = keep;
    l->has_clipboard = true;
    return true;
}

bool vedit_paste(VeditList *l, int64_t t) {
    if (!l->has_clipboard) return fail(l, VEDIT_WHY_EMPTY_CLIPBOARD);
    if (l->nclips >= VEDIT_MAX_CLIPS - 1) return fail(l, VEDIT_WHY_FULL);
    int i = 0, at;
    int64_t off = 0, s = 0;
    bool split = false;
    if (t <= 0 || l->nclips == 0) at = 0;
    else if (!locate(l, t, &i, &off)) at = l->nclips;
    else if (off == 0) at = i;
    else {
        VeditClip c = l->clips[i];
        const VeditSource *src = &l->sources[c.source];
        if (!snap_cut(l, src, c.in_us + off, &s)) return false;
        int64_t min = vedit_min_clip_us(src);
        if (s <= c.in_us || s - c.in_us < min) at = i;
        else if (s >= c.out_us || c.out_us - s < min) at = i + 1;
        else { at = i + 1; split = true; }
    }
    if (!reserve(l, l->nclips + 2) || !push_undo(l)) return fail(l, VEDIT_WHY_MEMORY);
    if (split) {
        VeditClip c = l->clips[i];
        VeditClip tail = { c.source, s, c.out_us };
        l->clips[i].out_us = s;
        insert_clip(l, i + 1, tail);
    }
    insert_clip(l, at, l->clipboard);
    l->changes++;
    return true;
}

bool vedit_set_filters(VeditList *l, const VeditFilters *f) {
    if (memcmp(&l->filters, f, sizeof *f) == 0) return fail(l, VEDIT_WHY_NOTHING);
    if (!push_undo(l)) return false;
    l->filters = *f;
    l->changes++;
    return true;
}
