/* song.c: see song.h.
 *
 *   1. Each half second gets 24 values: the level of 24 parts of the sound in dB, without the loudness, and the loudness itself.
 *   2. A checkerboard along the diagonal of the self-similarity of these values gives the change at each time. Its peaks are the borders of parts.
 *   3. A part that is near to an earlier part (in the mean values) gets its kind.
 *   4. A drop is a time where the bass goes up strongly after a quieter moment. Its exact time is the strongest hit near it.
 *   5. Each peak of the loudness explodes, and each drop. */
#include "song.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/play/vis_dsp.h"

enum { BANDS = 24, VALUES = BANDS + 2, STEPS = 10 };   /* STEPS: fine steps in half a second */
#define STEP 0.05

typedef struct Half { float v[VALUES]; } Half;

static float distance(const Half *a, const Half *b) {
    float d = 0;
    for (int i = 0; i < VALUES; i++) { float e = a->v[i] - b->v[i]; d += e * e; }
    return sqrtf(d / VALUES);
}

static int by_time(const void *a, const void *b) {
    double d = ((const SongDrop *)a)->at - ((const SongDrop *)b)->at;
    return d < 0 ? -1 : d > 0;
}

static void find_drops(const float *bass, const float *hit, int nf, double duration, SongMap *m) {
    float top = 1e-6f;
    for (int i = 0; i < nf; i++) top = fmaxf(top, bass[i]);
    enum { BEFORE = 50, AFTER = 60 };   /* 2.5 s and 3 s */
    float *rise = calloc((size_t)nf + 1, sizeof *rise);
    double *sum = calloc((size_t)nf + 1, sizeof *sum);
    if (rise && sum) {
        for (int i = 0; i < nf; i++) sum[i + 1] = sum[i] + bass[i];
        for (int i = 20; i + AFTER < nf; i++) {
            int a = i > BEFORE ? i - BEFORE : 0;
            float before = (float)((sum[i] - sum[a]) / (i - a)) / top, after = (float)((sum[i + AFTER] - sum[i]) / AFTER) / top;
            rise[i] = after > 0.12f && after > before * 1.7f ? after - before : 0;
        }
        while (m->ndrops < SONG_DROPS) {
            int best = 0;
            for (int i = 1; i < nf; i++) if (rise[i] > rise[best]) best = i;
            if (rise[best] < 0.10f) break;
            int at = best;
            for (int i = best > 16 ? best - 16 : 0; i < best + 24 && i < nf; i++) if (hit[i] * (1 - 0.015f * (float)abs(i - best)) > hit[at] * (1 - 0.015f * (float)abs(at - best))) at = i;
            double t = at * STEP;
            if (t > 1.0 && t < duration - 2) m->drop[m->ndrops++] = (SongDrop){ t, fminf(rise[best] * 2.5f, 1), fminf(fmaxf((rise[best] - 0.14f) / 0.34f, 0), 1) };
            for (int i = best - 160 > 0 ? best - 160 : 0; i < best + 160 && i < nf; i++) rise[i] = 0;   /* 8 s without another one */
        }
        float most = 0.01f;                    /* the hardest drop of a song is near to full, the others keep their distance to it */
        for (int i = 0; i < m->ndrops; i++) most = fmaxf(most, m->drop[i].punch);
        for (int i = 0; i < m->ndrops; i++) m->drop[i].punch *= 1 + 0.35f * (fminf(1 / most, 1.6f) - 1);
        qsort(m->drop, (size_t)m->ndrops, sizeof m->drop[0], by_time);
    }
    free(rise);
    free(sum);
}

static int blast_by_time(const void *a, const void *b) {
    double d = ((const SongBlast *)a)->at - ((const SongBlast *)b)->at;
    return d < 0 ? -1 : d > 0;
}
static int by_size(const void *a, const void *b) { float d = *(const float *)a - *(const float *)b; return d < 0 ? -1 : d > 0; }

/* Each peak of the loudness explodes. A peak goes up fast and is near to the loudest moment around it, so a quiet part has its own small peaks. */
static void find_blasts(const float *mono, int n, int rate, SongMap *m) {
    enum { NEAR = 11, RISE = 25, AROUND = 150, GAP = 28 };      /* in steps of 10 ms */
    const double fine = 0.01;
    for (int i = 0; i < m->ndrops; i++) m->blast[m->nblasts++] = (SongBlast){ m->drop[i].at, m->drop[i].force, fmaxf(m->drop[i].punch, 0.55f) };
    int ne = (int)(m->duration / fine);
    float *env = calloc((size_t)ne + 1, sizeof *env), *order = malloc(((size_t)ne + 1) * sizeof *order);
    if (env && order && ne > 0) {
        for (int i = 0; i < ne; i++) {                          /* the loudness of 20 ms */
            int from = (int)(i * fine * rate), to = from + rate / 50;
            float e = 0;
            for (int k = from; k < to && k < n; k++) e += mono[k] * mono[k];
            env[i] = sqrtf(e / (float)(rate / 50));
        }
        memcpy(order, env, (size_t)ne * sizeof *order);
        qsort(order, (size_t)ne, sizeof *order, by_size);
        float loud = order[(int)((double)ne * 0.98)];
        int last = -GAP;
        bool have = false;
        for (int i = RISE; i < ne - 100 && loud > 1e-3f; i++) {
            float low = env[i], most = 0;
            bool top = env[i] > 0.15f * loud;
            for (int k = i - NEAR; top && k <= i + NEAR; k++) top = k == i || (k < i ? env[k] < env[i] : env[k] <= env[i]);
            if (!top) continue;
            for (int k = i - RISE; k < i; k++) low = fminf(low, env[k]);
            for (int k = i > AROUND ? i - AROUND : 0; k < i + AROUND && k < ne; k++) most = fmaxf(most, env[k]);
            if (low > env[i] * 0.72f || env[i] < most * 0.62f) continue;
            double t = i * fine;
            bool free_time = true;                              /* something builds up before a drop, and a drop has one second for itself */
            for (int d = 0; d < m->ndrops; d++) free_time = free_time && !(t > m->drop[d].at - 1.9 && t < m->drop[d].at + 1.0);
            if (!free_time) continue;
            float size = fminf(env[i] / loud, 1);
            SongBlast b = { t, 0.6f, 0.30f + 0.50f * size * size };
            if (have && i - last < GAP) {                       /* two peaks that are too near: the harder one */
                if (b.punch > m->blast[m->nblasts - 1].punch) m->blast[m->nblasts - 1] = b, last = i;
                continue;
            }
            if (m->nblasts == SONG_BLASTS) break;
            m->blast[m->nblasts++] = b, last = i, have = true;
        }
    }
    free(env);
    free(order);
    qsort(m->blast, (size_t)m->nblasts, sizeof m->blast[0], blast_by_time);
}

static void find_parts(const Half *h, int nh, SongMap *m) {
    enum { K = 14 };                    /* 7 s to each side */
    float *change = calloc((size_t)nh + 1, sizeof *change);
    int border[SONG_PARTS + 1], n = 0;
    border[n++] = 0;
    if (change) {
        float mean = 0;
        int have = 0;
        for (int i = 4; i < nh - 4; i++) {
            float in = 0, across = 0;
            int ni = 0, na = 0;
            for (int a = -K; a < K; a += 1)
                for (int b = a + 1; b < K; b += 2) {
                    if (i + a < 0 || i + b >= nh) continue;
                    float d = distance(&h[i + a], &h[i + b]);
                    if ((a < 0) == (b < 0)) in += d, ni++;
                    else across += d, na++;
                }
            change[i] = ni && na ? fmaxf(across / (float)na - in / (float)ni, 0) : 0;
            mean += change[i], have++;
        }
        mean /= (float)(have ? have : 1);
        while (n < SONG_PARTS) {
            int best = 0;
            for (int i = 1; i < nh; i++) if (change[i] > change[best]) best = i;
            if (change[best] < 0.35f || change[best] < mean * 1.15f) break;
            bool near = best < 12 || best > nh - 12;
            if (!near) border[n++] = best;
            for (int i = best - 18 > 0 ? best - 18 : 0; i < best + 18 && i < nh; i++) change[i] = 0;   /* a part has 9 s or more */
        }
    }
    free(change);
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && border[j] < border[j - 1]; j--) { int t = border[j]; border[j] = border[j - 1], border[j - 1] = t; }
    border[n] = nh;
    static Half mean[SONG_PARTS];
    float low = 1e9f, high = -1e9f;
    for (int p = 0; p < n; p++) {
        memset(&mean[p], 0, sizeof mean[p]);
        for (int i = border[p]; i < border[p + 1]; i++) for (int k = 0; k < VALUES; k++) mean[p].v[k] += h[i].v[k] / (float)(border[p + 1] - border[p]);
        low = fminf(low, mean[p].v[BANDS]), high = fmaxf(high, mean[p].v[BANDS]);
        int kind = m->nkinds;
        float nearest = 0.62f;
        for (int q = 0; q < p - 1; q++) {        /* not the part before: a border is between them */
            float d = distance(&mean[p], &mean[q]);
            if (d < nearest) nearest = d, kind = m->part[q].kind;
        }
        if (kind == m->nkinds) m->nkinds++;
        m->part[p] = (SongPart){ border[p] * 0.5, kind, 0 };
    }
    for (int p = 0; p < n; p++) m->part[p].power = high - low > 0.2f ? (mean[p].v[BANDS] - low) / (high - low) : 0.6f;
    m->nparts = n;
}

bool song_map(const float *mono, int n, int rate, SongMap *m) {
    memset(m, 0, sizeof *m);
    m->duration = (double)n / rate;
    int nf = (int)(m->duration / STEP), nh = nf / STEPS;
    if (nh < 30) {                                  /* a short sound: one part */
        m->nparts = m->nkinds = 1;
        m->part[0].power = 0.6f;
        return true;
    }
    float *bass = calloc((size_t)nf, sizeof *bass), *hit = calloc((size_t)nf, sizeof *hit);
    Half *h = calloc((size_t)nh, sizeof *h);
    VisSpectrum *sp = malloc(sizeof *sp);
    bool ok = bass && hit && h && sp;
    float last = 0;
    for (int i = 0; ok && i < nf; i++) {
        float win[VIS_FFT_N], db[BANDS], mean = 0, e = 0;
        int64_t at = (int64_t)((double)i * STEP * rate) - VIS_FFT_N / 2;
        for (int k = 0; k < VIS_FFT_N; k++) win[k] = at + k >= 0 && at + k < n ? mono[at + k] : 0;
        vis_spectrum(win, sp);
        vis_band_db(sp, rate, BANDS, db);
        for (int k = 0; k < BANDS; k++) db[k] = fmaxf(db[k], -72), mean += db[k] / BANDS;
        for (int k = 1; k < 7; k++) e += sp->mag[k] * sp->mag[k];
        e = sqrtf(e);
        bass[i] = e;
        hit[i] = fmaxf(e - last, 0);
        last = e;
        if (i / STEPS < nh) {
            Half *o = &h[i / STEPS];
            for (int k = 0; k < BANDS; k++) o->v[k] += (db[k] - mean) / STEPS / 8;       /* 8 dB is one unit */
            o->v[BANDS] += mean / STEPS / 4;
            o->v[BANDS + 1] += 20 * log10f(e + 1e-4f) / STEPS / 5;
        }
    }
    if (ok) {
        find_drops(bass, hit, nf, m->duration, m);
        find_blasts(mono, n, rate, m);
        find_parts(h, nh, m);
        /* A drop near a border is that border: the form changes in the explosion. */
        for (int p = 1; p < m->nparts; p++)
            for (int d = 0; d < m->ndrops; d++)
                if (fabs(m->part[p].start - m->drop[d].at) < 3.5) m->part[p].start = m->drop[d].at;
    }
    free(bass);
    free(hit);
    free(h);
    free(sp);
    return ok;
}

int song_part_at(const SongMap *m, double t) {
    int p = 0;
    while (p + 1 < m->nparts && m->part[p + 1].start <= t) p++;
    return p;
}
const SongDrop *song_next_drop(const SongMap *m, double t) {
    for (int i = 0; i < m->ndrops; i++) if (m->drop[i].at >= t) return &m->drop[i];
    return NULL;
}
const SongBlast *song_last_blast(const SongMap *m, double t) {
    const SongBlast *b = NULL;
    for (int i = 0; i < m->nblasts && m->blast[i].at <= t; i++) b = &m->blast[i];
    return b;
}
