/* keys.c: the keyframe index of one source (docs/plans/m13-video-edit.md, section 2.3).
 *
 * The scan thread feeds the text of ffprobe. The UI thread reads. One lock protects all fields. */
#include "vedit.h"
#include "plat_sync.h"

#include <stdlib.h>
#include <string.h>

#define LINE_MAX_LEN 160

struct VeditKeys {
    PlatLock lock;
    VeditKey *k;
    int       n, cap;
    int64_t   covered_us;
    bool      done, seen_covered;
    char      line[LINE_MAX_LEN];
    int       linelen;
    bool      overflow;
    bool      any;          /* a packet was seen */
    bool      have_dts;     /* the last packet had a DTS */
    int64_t   last_dts;
};

VeditKeys *vedit_keys_new(void) {
    VeditKeys *k = calloc(1, sizeof *k);
    return k;
}

void vedit_keys_free(VeditKeys *k) {
    if (!k) return;
    free(k->k);
    free(k);
}

static void add_key(VeditKeys *k, const VeditKey *key) {
    if (k->n == k->cap) {
        int nc = k->cap ? k->cap * 2 : 256;
        VeditKey *p = realloc(k->k, (size_t)nc * sizeof *p);
        if (!p) return;
        k->k = p;
        k->cap = nc;
    }
    int i = k->n;
    while (i > 0 && k->k[i - 1].pts_us > key->pts_us) i--;
    if (i > 0 && k->k[i - 1].pts_us == key->pts_us) return;   /* the same key twice */
    memmove(&k->k[i + 1], &k->k[i], (size_t)(k->n - i) * sizeof k->k[0]);
    k->k[i] = *key;
    k->n++;
}

/* One line: "pts_time,dts_time,flags". An older ffprobe can write "packet," first. */
static void process_line(VeditKeys *k, char *line) {
    char *f[4] = { 0 };
    int nf = 0;
    char *p = line;
    while (nf < 4) {
        f[nf++] = p;
        char *c = strchr(p, ',');
        if (!c) break;
        *c = 0;
        p = c + 1;
    }
    int o = 0;
    if (nf > 0 && strcmp(f[0], "packet") == 0) o = 1;
    if (nf - o < 3) return;
    int64_t pts = 0, dts = 0;
    bool pts_ok = vedit_parse_time_us(f[o], &pts);
    bool dts_ok = vedit_parse_time_us(f[o + 1], &dts);
    bool is_key = strchr(f[o + 2], 'K') != NULL;

    if (pts_ok && (!k->seen_covered || pts > k->covered_us)) { k->covered_us = pts; k->seen_covered = true; }
    if (is_key && pts_ok) {
        VeditKey key;
        key.pts_us = pts;
        key.dts_us = dts_ok ? dts : 0;
        if (!k->any) {
            key.prev_dts_us = key.dts_us;
            key.has_dts = dts_ok;
        } else {
            key.prev_dts_us = k->have_dts ? k->last_dts : 0;
            key.has_dts = dts_ok && k->have_dts;
        }
        add_key(k, &key);
    }
    k->any = true;
    k->have_dts = dts_ok;
    k->last_dts = dts_ok ? dts : 0;
}

static void end_line(VeditKeys *k) {
    if (!k->overflow && k->linelen > 0) {
        k->line[k->linelen] = 0;
        if (k->line[k->linelen - 1] == '\r') k->line[k->linelen - 1] = 0;
        process_line(k, k->line);
    }
    k->linelen = 0;
    k->overflow = false;
}

void vedit_keys_feed(VeditKeys *k, const char *text, size_t n) {
    if (!k || !text) return;
    plat_lock(&k->lock);
    for (size_t i = 0; i < n; i++) {
        char c = text[i];
        if (c == '\n') { end_line(k); continue; }
        if (k->linelen < LINE_MAX_LEN - 1) k->line[k->linelen++] = c;
        else k->overflow = true;
    }
    plat_unlock(&k->lock);
}

void vedit_keys_done(VeditKeys *k, int64_t end_us) {
    if (!k) return;
    plat_lock(&k->lock);
    end_line(k);   /* a last line without a line ending */
    k->done = true;
    if (!k->seen_covered || end_us > k->covered_us) k->covered_us = end_us;
    k->seen_covered = true;
    plat_unlock(&k->lock);
}

int vedit_keys_count(VeditKeys *k) {
    plat_lock(&k->lock);
    int n = k->n;
    plat_unlock(&k->lock);
    return n;
}

bool vedit_keys_get(VeditKeys *k, int index, VeditKey *out) {
    bool ok = false;
    plat_lock(&k->lock);
    if (index >= 0 && index < k->n) { *out = k->k[index]; ok = true; }
    plat_unlock(&k->lock);
    return ok;
}

int64_t vedit_keys_covered(VeditKeys *k) {
    plat_lock(&k->lock);
    int64_t v = k->seen_covered ? k->covered_us : 0;
    plat_unlock(&k->lock);
    return v;
}

bool vedit_keys_is_done(VeditKeys *k) {
    plat_lock(&k->lock);
    bool d = k->done;
    plat_unlock(&k->lock);
    return d;
}

/* The index of the first key with pts >= t (n when none). The lock is held. */
static int lower_bound(const VeditKeys *k, int64_t t) {
    int lo = 0, hi = k->n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (k->k[mid].pts_us < t) lo = mid + 1; else hi = mid;
    }
    return lo;
}

static bool covers_locked(const VeditKeys *k, int64_t t, VeditSnap mode) {
    if (k->done) return true;
    if (!k->seen_covered || t > k->covered_us) return false;
    if (mode == VEDIT_SNAP_BEFORE) return true;
    return lower_bound(k, t) < k->n;   /* a key at or after t is known */
}

bool vedit_keys_covers(VeditKeys *k, int64_t t_us, VeditSnap mode) {
    plat_lock(&k->lock);
    bool ok = covers_locked(k, t_us, mode);
    plat_unlock(&k->lock);
    return ok;
}

bool vedit_keys_snap(VeditKeys *k, int64_t t_us, VeditSnap mode, int64_t *out_us) {
    bool ok = false;
    plat_lock(&k->lock);
    if (covers_locked(k, t_us, mode)) {
        int lb = lower_bound(k, t_us);                  /* first key >= t */
        int after = lb;                                 /* first key >= t */
        int before = (lb < k->n && k->k[lb].pts_us == t_us) ? lb : lb - 1;   /* last key <= t */
        switch (mode) {
        case VEDIT_SNAP_BEFORE:
            if (before >= 0) { *out_us = k->k[before].pts_us; ok = true; }
            break;
        case VEDIT_SNAP_AFTER:
            if (after < k->n) { *out_us = k->k[after].pts_us; ok = true; }
            break;
        default:
            if (before >= 0 && after < k->n) {
                int64_t db = t_us - k->k[before].pts_us, da = k->k[after].pts_us - t_us;
                *out_us = (da < db) ? k->k[after].pts_us : k->k[before].pts_us;
                ok = true;
            } else if (before >= 0) { *out_us = k->k[before].pts_us; ok = true; }
            else if (after < k->n) { *out_us = k->k[after].pts_us; ok = true; }
            break;
        }
    }
    plat_unlock(&k->lock);
    return ok;
}

bool vedit_keys_find(VeditKeys *k, int64_t pts_us, int64_t tol_us, VeditKey *out) {
    bool ok = false;
    plat_lock(&k->lock);
    int lb = lower_bound(k, pts_us);
    int best = -1;
    int64_t bd = tol_us + 1;
    for (int i = lb - 1; i <= lb; i++) {
        if (i < 0 || i >= k->n) continue;
        int64_t d = k->k[i].pts_us - pts_us;
        if (d < 0) d = -d;
        if (d <= tol_us && d < bd) { bd = d; best = i; }
    }
    if (best >= 0) { *out = k->k[best]; ok = true; }
    plat_unlock(&k->lock);
    return ok;
}
