/* vis_dsp.c: the analysis of the visualiser (docs/plans/m4-audio-visualiser.md, section 2.2).
 *
 * fft, the band logic and the cell logic are a port of ..\Bare\examples\ascii.c (the owner's own code). All time
 * constants use dt, so 30 and 60 frames each second give the same result. */
#include "vis_dsp.h"

#include <math.h>
#include <string.h>

#define PI_F 3.14159265358979f
#define PI_D 3.14159265358979323846

static float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
static float clampf(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }

static float hash3(uint32_t a, uint32_t b, uint32_t c) {
    uint32_t h = a * 0x9E3779B1u ^ b * 0x85EBCA77u ^ c * 0xC2B2AE3Du;
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
    return (float)(h >> 8) / 16777216.0f;
}

/* ---- spectrum and bands ---------------------------------------------------------------------------------------- */

void vis_fft(float *re, float *im, int n) {
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        float a = -2 * PI_F / (float)len, wr = cosf(a), wi = sinf(a);
        for (int i = 0; i < n; i += len) {
            float cr = 1, ci = 0;
            for (int k = 0; k < len / 2; k++) {
                float *ur = &re[i + k], *ui = &im[i + k], *vr = &re[i + k + len / 2], *vi = &im[i + k + len / 2];
                float tr = *vr * cr - *vi * ci, ti = *vr * ci + *vi * cr;
                *vr = *ur - tr, *vi = *ui - ti;
                *ur += tr, *ui += ti;
                float ncr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr, cr = ncr;
            }
        }
    }
}

void vis_spectrum(const float *samples, VisSpectrum *s) {
    float re[VIS_FFT_N], im[VIS_FFT_N];
    for (int i = 0; i < VIS_FFT_N; i++) {
        float w = 0.5f - 0.5f * cosf(2 * PI_F * (float)i / (VIS_FFT_N - 1));   /* Hann */
        s->win[i] = (samples ? samples[i] : 0) * w;
        re[i] = s->win[i];
        im[i] = 0;
    }
    vis_fft(re, im, VIS_FFT_N);
    for (int i = 0; i < VIS_FFT_N / 2; i++) s->mag[i] = sqrtf(re[i] * re[i] + im[i] * im[i]) * 4.0f / VIS_FFT_N;
}

void vis_ring(const float *samples, float lo, float hi, float out[VIS_RING_WINDOWS][VIS_RING_N]) {
    /* First 1 of 32 samples after a triangle filter (its first zero is at 1,378 Hz): the ring needs less than 600 Hz. */
    enum { STEP = 32, M = VIS_WIDE_N / STEP };
    static const float seconds[VIS_RING_WINDOWS] = { 0.100f, 0.131f, 0.151f, 0.200f };
    float y[M];
    for (int m = 0; m < M; m++) {
        float sum = 0;
        for (int j = -STEP + 1; j < STEP; j++) {
            int i = m * STEP + STEP / 2 + j;
            if (i >= 0 && i < VIS_WIDE_N) sum += samples[i] * (float)(STEP - (j < 0 ? -j : j));
        }
        y[m] = sum / (STEP * STEP);
    }
    float rate = (float)VIS_RATE / STEP;
    for (int w = 0; w < VIS_RING_WINDOWS; w++) {
        int n = (int)(seconds[w] * rate), first = (M - n) / 2;
        float v[M], all = 0;
        for (int i = 0; i < n; i++) {
            float h = 0.5f - 0.5f * cosf(2 * PI_F * ((float)i + 0.5f) / (float)n);
            v[i] = y[first + i] * h;
            all += h;
        }
        for (int k = 0; k < VIS_RING_N; k++) {
            float f = lo + (hi - lo) * (float)k / (VIS_RING_N - 1), a = 2 * PI_F * f / rate;
            float cs = cosf(a), sn = sinf(a), c = 1, s = 0, re = 0, im = 0;
            for (int i = 0; i < n; i++) {
                re += v[i] * c;
                im += v[i] * s;
                float next = c * cs - s * sn;
                s = s * cs + c * sn;
                c = next;
            }
            out[w][k] = sqrtf(re * re + im * im) * 2 / all;
        }
    }
}

void vis_band_edges(int nbands, int b, float *f0, float *f1) {
    if (nbands < 1) nbands = 1;
    float lo = logf(VIS_LOW_HZ), hi = logf(VIS_HIGH_HZ);
    *f0 = expf(lo + (hi - lo) * (float)b / (float)nbands);
    *f1 = expf(lo + (hi - lo) * (float)(b + 1) / (float)nbands);
}

/* The windowed spectrum at a fractional bin (one Goertzel pass over the windowed samples), on the scale of mag. */
static float spectrum_at(const float *win, double bin) {
    double w = 2 * PI_D * bin / VIS_FFT_N, coeff = 2 * cos(w), s1 = 0, s2 = 0;
    for (int i = 0; i < VIS_FFT_N; i++) {
        double s0 = win[i] + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    double p = s1 * s1 + s2 * s2 - coeff * s1 * s2;
    return (float)(sqrt(p > 0 ? p : 0) * 4.0 / VIS_FFT_N);
}

void vis_band_db(const VisSpectrum *s, int rate, int nbands, float *db_out) {
    if (rate <= 0) rate = VIS_RATE;
    if (nbands < 1) nbands = 1;
    if (nbands > VIS_MAX_BANDS) nbands = VIS_MAX_BANDS;
    float per_hz = (float)VIS_FFT_N / (float)rate;
    for (int b = 0; b < nbands; b++) {
        float f0, f1;
        vis_band_edges(nbands, b, &f0, &f1);
        float fc = sqrtf(f0 * f1), b0 = f0 * per_hz, b1 = f1 * per_hz, m = 0, tilt_hz = fc;
        if (b1 - b0 < 1) {   /* narrower than a bin: read between bins */
            float at = fc * per_hz;
            m = spectrum_at(s->win, (double)at);
            /* The tilt of the stronger of the two bins on each side. Thus all the bands in the lobe of one sine get
             * the same tilt, and the tilt does not move the largest band away from the sine. */
            int i = (int)at, j = i + 1 < VIS_FFT_N / 2 ? i + 1 : i;
            int k = s->mag[j] > s->mag[i] ? j : i;
            if (k > 0) tilt_hz = (float)k / per_hz;
        } else {
            int i0 = (int)ceilf(b0), i1 = (int)ceilf(b1) - 1;
            if (i1 > VIS_FFT_N / 2 - 1) i1 = VIS_FFT_N / 2 - 1;
            for (int i = i0; i <= i1; i++) m = fmaxf(m, s->mag[i]);
        }
        db_out[b] = 20 * log10f(m + 1e-9f) + 3.0f * log2f(tilt_hz / 1000.0f);   /* +3 dB an octave: highs read */
    }
}

/* ---- the analyser ---------------------------------------------------------------------------------------------- */

void vis_analyser_reset(VisAnalyser *a) {
    memset(a, 0, sizeof *a);
    a->bass_max = 1e-3f;
    a->hit_since = 9;
    a->hit_over = true;
}

/* Linear interpolation in v[0 .. n-1] at pos. */
static float sample_at(const float *v, int n, float pos) {
    if (n <= 1) return v[0];
    if (pos <= 0) return v[0];
    if (pos >= (float)(n - 1)) return v[n - 1];
    int i = (int)pos;
    float f = pos - (float)i;
    return v[i] * (1 - f) + v[i + 1] * f;
}

static void resample(float *v, int from, int to) {
    float old[VIS_MAX_BANDS];
    memcpy(old, v, sizeof(float) * (size_t)from);
    for (int b = 0; b < to; b++)
        v[b] = to > 1 ? sample_at(old, from, (float)b * (float)(from - 1) / (float)(to - 1)) : old[0];
}

void vis_analyse(VisAnalyser *a, const float *samples, int rate, int nbands, float dt, const VisOpts *opt,
                 bool playing, VisAudio *out) {
    if (rate <= 0) rate = VIS_RATE;
    if (nbands < 1) nbands = 1;
    if (nbands > VIS_MAX_BANDS) nbands = VIS_MAX_BANDS;
    if (!(dt > 0)) dt = 0;
    if (nbands != a->nbands) {
        if (a->nbands > 0) {
            resample(a->level, a->nbands, nbands);
            resample(a->peak, a->nbands, nbands);
            if (a->avg_known) resample(a->avg_db, a->nbands, nbands);
        } else {
            memset(a->level, 0, sizeof a->level);
            memset(a->peak, 0, sizeof a->peak);
        }
        a->nbands = nbands;
    }

    static const float zeros[VIS_FFT_N] = { 0 };
    if (!samples) samples = zeros;
    VisSpectrum s;
    vis_spectrum(samples, &s);
    float db[VIS_MAX_BANDS], maxdb = -1000;
    vis_band_db(&s, rate, nbands, db);
    for (int b = 0; b < nbands; b++) maxdb = fmaxf(maxdb, db[b]);
    double sum = 0;
    for (int i = 0; i < VIS_FFT_N; i++) sum += (double)samples[i] * samples[i];

    /* Gain: fixed, or a reference that follows the loudest band (rise in 0.2 s, fall 4 dB each second). The fast fall
     * keeps the reference near the sound of the last seconds, so a small change of the volume moves the bars. */
    VisSensitivity sens = opt ? opt->sensitivity : VIS_SENS_AUTO;
    float gain = 0;
    if (sens == VIS_SENS_LOW) gain = -6;
    else if (sens == VIS_SENS_HIGH) gain = 6;
    else if (sens == VIS_SENS_AUTO) {
        if (playing && maxdb > -65) {   /* silence does not change the gain */
            if (!a->ref_known) {
                a->ref_db = maxdb;
                a->ref_known = true;
            } else if (maxdb > a->ref_db) {
                a->ref_db += (maxdb - a->ref_db) * (dt > 0 ? 1 - expf(-dt / 0.2f) : 1);
            } else {
                a->ref_db = fmaxf(maxdb, a->ref_db - 4.0f * dt);
            }
        }
        gain = a->ref_known ? clampf(-10 - a->ref_db, -12, 24) : 0;
    }

    /* Levels: v = shape * (0.6 + 0.6 * motion), so a steady sound reads 0.6 of its shape.
     *   shape: the band in a 36 dB window under the reference. The window is wide, so the quiet bands do not drop to
     *          zero and the shape stays joined.
     *   motion: the band against its own level of the last 0.5 s, from -1 (6 dB below) to 1 (6 dB above), smoothed
     *          over 5 bands. Thus 3 dB more lifts a bar by half of its shape, and 6 dB more fills it.
     * The levels rise at once and fall fast; the peaks fall slower. */
    float mot[VIS_MAX_BANDS], raw[VIS_MAX_BANDS];
    bool set_avg = !a->avg_known || dt == 0;
    float follow = dt > 0 ? 1 - expf(-dt / 0.5f) : 1;
    for (int b = 0; b < nbands; b++) {
        float d = fmaxf(db[b], -100);
        if (set_avg) a->avg_db[b] = d;
        raw[b] = clampf((d - a->avg_db[b]) / 6, -1, 1);
        if (playing) a->avg_db[b] += (d - a->avg_db[b]) * follow;   /* a pause keeps the averages */
    }
    a->avg_known = true;
    for (int b = 0; b < nbands; b++) {
        static const float w5[5] = { 1, 2, 3, 2, 1 };
        float sm = 0, ws = 0;
        for (int j = -2; j <= 2; j++) {
            int c = b + j;
            if (c < 0 || c >= nbands) continue;
            sm += w5[j + 2] * raw[c];
            ws += w5[j + 2];
        }
        mot[b] = sm / ws;
    }
    VisFall fall = opt ? opt->ascii_fall : VIS_FALL_NORMAL;
    float k = fall == VIS_FALL_FAST ? 20.0f : fall == VIS_FALL_SLOW ? 6.0f : 12.0f;
    float rise = fminf(1, dt * 60), keep = expf(-dt * k);
    for (int b = 0; b < nbands; b++) {
        float shape = clamp01((db[b] + 42 + gain) / 36);
        float v = playing ? clamp01(shape * (0.6f + 0.6f * mot[b])) : 0;
        float *L = &a->level[b];
        if (dt == 0) *L = v;
        else if (v > *L) *L += (v - *L) * rise;
        else *L = fmaxf(v, *L * keep);
        a->peak[b] = fmaxf(a->peak[b] - dt * 1.0f, *L);
    }

    /* Bass: the mean magnitude from 40 Hz to 150 Hz, an envelope, divided by its slow maximum. */
    int i0 = (int)ceilf(VIS_LOW_HZ * VIS_FFT_N / (float)rate), i1 = (int)floorf(150.0f * VIS_FFT_N / (float)rate);
    if (i1 < i0) i1 = i0;
    float x = 0;
    for (int i = i0; i <= i1; i++) x += s.mag[i];
    x = playing ? x / (float)(i1 - i0 + 1) : 0;
    if (dt == 0) a->bass_env = x;
    else a->bass_env += (x - a->bass_env) * (1 - expf(-dt / (x > a->bass_env ? 0.010f : 0.150f)));
    a->bass_max = fmaxf(fmaxf(a->bass_env, a->bass_max * expf(-dt / 1.5f)), 1e-3f);
    VisBass bs = opt ? opt->particles_bass : VIS_BASS_NORMAL;
    float bass_sens = bs == VIS_BASS_LOW ? 0.7f : bs == VIS_BASS_HIGH ? 1.4f : 1.0f;

    /* Beat: the positive change of the bass energy against its 1-second average. */
    bool beat_now = false;
    float e = x / a->bass_max;
    e *= e;
    if (dt > 0) {
        a->since_beat += dt;
        if (a->energy_known && playing) {
            float flux = fmaxf(0, e - a->energy_prev) / dt;
            if (flux > 1.5f * a->flux_avg + 3.0f && a->since_beat >= 0.12f && x > 1e-3f) {
                beat_now = true;
                a->since_beat = 0;
                a->beat = 1;
                a->beats++;
            }
            a->flux_avg += (flux - a->flux_avg) * (1 - expf(-dt / 1.0f));
        }
        if (!beat_now) a->beat *= expf(-6 * dt);
        a->energy_prev = e;
        a->energy_known = true;
    }

    /* The kick: the rise of the energy against its least value of the last 0.12 s. The bass of phonk does not stop between
     * the hits, so its level says nothing about them. */
    int j0 = i1 + 1, j1 = (int)floorf(2500.0f * VIS_FFT_N / (float)rate);
    if (j1 > VIS_FFT_N / 2 - 1) j1 = VIS_FFT_N / 2 - 1;
    float mid = 0;
    for (int i = j0; i <= j1; i++) mid += s.mag[i];
    mid = playing && j1 >= j0 ? mid / (float)(j1 - j0 + 1) : 0;
    bool kick_now = false;
    if (dt > 0) {
        float keep_max = expf(-dt / 2.5f);
        a->low_max = fmaxf(fmaxf(x, a->low_max * keep_max), 1e-3f);
        a->mid_max = fmaxf(fmaxf(mid, a->mid_max * keep_max), 2e-4f);
        float energy = 0.65f * x / a->low_max + 0.35f * mid / a->mid_max, least = energy;
        a->hit_time += dt;
        for (int i = 0; i < 24 && i < a->hit_n; i++)
            if (a->hit_time - a->hit_t[i] < 0.12f) least = fminf(least, a->hit_e[i]);
        a->hit_e[a->hit_n % 24] = energy;
        a->hit_t[a->hit_n % 24] = a->hit_time;
        if (++a->hit_n >= 48) a->hit_n -= 24;
        float jump = playing ? energy - least : 0;
        a->hit_ref = fmaxf(jump, a->hit_ref + (0.05f - a->hit_ref) * (1 - expf(-dt / 2.0f)));
        float strong = jump / fmaxf(a->hit_ref, 0.12f);
        a->hit_since += dt;
        if (strong < 0.30f) a->hit_over = true;   /* one hit is one kick, also when its attack has two parts */
        if (strong > (a->hit_since > 0.30f ? 0.45f : 0.62f) && (a->hit_over || a->hit_since > 0.30f) && strong >= a->hit_last && a->hit_since > 0.16f) {
            kick_now = true;
            a->hit_over = false;
            a->hit_since = 0;
            a->hit_to = 0;
        }
        if (a->hit_since < 0.05f) {   /* the rest of the attack can be stronger than its first frame */
            a->hit_to = fmaxf(a->hit_to, fminf(1, 0.35f + 0.75f * strong));
            a->kick += (fmaxf(a->hit_to, a->kick) - a->kick) * (1 - expf(-dt / 0.016f));
        } else {
            a->kick *= expf(-dt / 0.10f);
        }
        a->hit_last = strong;
    }

    if (out) {
        memcpy(out->level, a->level, sizeof(float) * (size_t)nbands);
        memcpy(out->peak, a->peak, sizeof(float) * (size_t)nbands);
        out->nbands = nbands;
        out->bass = clamp01(a->bass_env / a->bass_max * bass_sens);
        out->beat = a->beat;
        out->beat_now = beat_now;
        out->kick = a->kick;
        out->kick_now = kick_now;
        out->rms = (float)sqrt(sum / VIS_FFT_N);
        out->gain_db = gain;
    }
}

/* ---- layouts --------------------------------------------------------------------------------------------------- */

float vis_taper(float u) {
    if (u <= 0.70f) return 1;
    if (u >= 1) return 0;
    float c = cosf((u - 0.70f) / 0.30f * PI_F * 0.5f);
    return c * c;
}

void vis_layout_symmetric(const float *level, int nbands, float *out, int ncols) {
    if (ncols < 1) return;
    if (ncols > VIS_MAX_COLS) ncols = VIS_MAX_COLS;
    if (ncols == 1) { out[0] = 0; return; }
    if (nbands < 1) nbands = 1;
    int half = (ncols + 1) / 2;   /* the left columns, and the middle column when ncols is odd */
    float raw[VIS_MAX_COLS], u[VIS_MAX_COLS];
    for (int c = 0; c < half; c++) {
        u[c] = (float)((ncols - 1) - 2 * c) / (float)(ncols - 1);
        raw[c] = sample_at(level, nbands, u[c] * (float)(nbands - 1));
    }
    for (int c = 0; c < half; c++) {
        float left = raw[c > 0 ? c - 1 : 0];
        int rc = c + 1 < half ? c + 1 : ncols - 2 - c;   /* the right neighbour, or its mirror image */
        float right = raw[rc];
        float v = (0.5f * raw[c] + 0.25f * (left + right)) * vis_taper(u[c]);
        out[c] = v;
        out[ncols - 1 - c] = v;
    }
}

void vis_layout_linear(const float *level, int nbands, float *out, int ncols) {
    if (ncols < 1) return;
    if (ncols > VIS_MAX_COLS) ncols = VIS_MAX_COLS;
    if (nbands < 1) nbands = 1;
    if (ncols == nbands) {
        memcpy(out, level, sizeof(float) * (size_t)ncols);
        return;
    }
    for (int c = 0; c < ncols; c++)
        out[c] = ncols > 1 ? sample_at(level, nbands, (float)c * (float)(nbands - 1) / (float)(ncols - 1)) : level[0];
}

/* 0 at the top, 1 at the bottom, the same on the two sides. */
static float ring_t(float angle) {
    float a = fmodf(angle, 2 * PI_F);
    if (a < 0) a += 2 * PI_F;
    return a <= PI_F ? a / PI_F : (2 * PI_F - a) / PI_F;
}

float vis_layout_ring(const float *level, int nbands, float angle) {
    if (nbands < 1) nbands = 1;
    return sample_at(level, nbands, ring_t(angle) * (float)(nbands - 1));
}

/* ---- the cell grid --------------------------------------------------------------------------------------------- */

static const char RAMP_DENSE[] = " .`'^\",:;Il!i~+_-?][}{1)(|/tfjrxnuvczXYUJCLQ0OZmwqpdbkhao*#MW&8%B@$";
static const char RAMP_SIMPLE[] = " .:-=+*#%@";

typedef struct Geo {
    int cols, rows;
    bool ring, mirror;
    float half, r0, amp, unit;
} Geo;

/* The distance d from the base (0) to the full bar (1) at a point of the grid (rows and columns, continuous). For
 * the ring, *angle is the angle of the point. */
static float geo_d(const Geo *g, float rf, float cf, float *angle) {
    if (g->ring) {
        float x = (cf - (float)g->cols * 0.5f) * 0.6f, y = rf - (float)g->rows * 0.5f;
        if (angle) *angle = atan2f(x, -y);
        return (sqrtf(x * x + y * y) - g->r0) / g->amp;
    }
    if (g->mirror) return fabsf(rf - g->half) / g->half;
    return ((float)g->rows - rf) / (float)g->rows;
}

static void idle_bands(float t, float *v, int n) {
    for (int b = 0; b < n; b++) {
        float x = (float)b / (float)(n - 1);
        float val = 0.18f + 0.12f * sinf(x * 9 + t * 1.3f) * sinf(x * 23 - t * 0.7f) + 0.08f * sinf(x * 51 + t * 2.1f);
        v[b] = clamp01(val * (1 - 0.6f * x));
    }
}

static uint8_t shade_of(float k) { return (uint8_t)(k > 0.7f ? 2 : k > 0.45f ? 1 : 0); }

static float density(float d, float L, float h) {
    float u = (L - d) / fmaxf(L, 1e-3f);
    return clamp01(0.18f + 0.55f * u + 0.35f * L + 0.18f * (h - 0.5f));
}

/* One cell of the sets Dense, Simple and Blocks. grow_up: the bar grows to the top of the cell. */
static void pick(const VisCellsIn *in, const Geo *g, float d, float L, float P, float h, bool grow_up, VisCell *cell) {
    float unit = g->unit;
    bool base = fabsf(d) <= 0.5f * unit * 1.001f && h < 0.5f;
    bool peak = in->peaks && P > 0.02f && fabsf(d - P) < 0.5f * unit;
    cell->ch = ' ';
    cell->shade = 0;
    if (in->chars == VIS_CHARS_BLOCKS) {
        /* The part of the cell (from d - unit/2 to d + unit/2) that the bar (from 0 to L) fills. A middle cell of
         * the mirror also gets the bar of the other side. */
        float lo = d - 0.5f * unit, hi = d + 0.5f * unit, f = 0;
        if (L > 0.0005f) {
            f = fmaxf(0, fminf(L, hi) - fmaxf(0, lo));
            if (lo < 0 && !g->ring) f += fminf(L, -lo);
            f = clamp01(f / unit);
        }
        if (f >= 0.999f) {
            float k = density(d, L, h);
            cell->ch = k > 0.7f ? 0x2588 : k > 0.45f ? 0x2593 : 0x2592;   /* full, dark shade, medium shade */
            cell->shade = shade_of(k);
        } else if (f > 0.0625f) {
            if (g->ring) cell->ch = f > 0.5f ? 0x2592 : 0x2591;
            else if (grow_up) {
                int e = (int)(f * 8 + 0.5f);
                cell->ch = e >= 8 ? 0x2588 : 0x2580 + (uint32_t)(e < 1 ? 1 : e);   /* lower eighths */
            } else {
                cell->ch = f < 0.375f ? 0x2594 : f < 0.75f ? 0x2580 : 0x2588;   /* upper eighth, upper half */
            }
            cell->shade = 1;
        } else if (peak) {
            cell->ch = 0x2500;
            cell->shade = 1;
        } else if (base) {
            cell->ch = 0x00B7;
        }
        return;
    }
    const char *ramp = in->chars == VIS_CHARS_SIMPLE ? RAMP_SIMPLE : RAMP_DENSE;
    int n = (int)strlen(ramp);
    if (d >= 0 && d < L) {   /* inside the bar: densest at the base */
        float k = density(d, L, h);
        cell->ch = (uint8_t)ramp[1 + (int)(k * (float)(n - 2))];
        cell->shade = shade_of(k);
    } else if (d >= 0 && d < L + unit && h < 0.6f) {
        cell->ch = h < 0.3f ? '.' : ':';
    } else if (peak) {
        cell->ch = '-';
        cell->shade = 1;
    } else if (base) {
        cell->ch = '.';   /* the base line, also in silence */
    }
}

void vis_ascii_cells(const VisCellsIn *in, VisCell *out) {
    int cols = in->cols < 2 ? 2 : in->cols > VIS_MAX_COLS ? VIS_MAX_COLS : in->cols;
    int rows = in->rows < 2 ? 2 : in->rows > VIS_MAX_ROWS ? VIS_MAX_ROWS : in->rows;
    Geo g = { cols, rows, in->layout == VIS_LAYOUT_RING, in->mirror && in->layout != VIS_LAYOUT_RING, 0, 0, 1, 1 };
    g.half = (float)rows * 0.5f;
    if (g.ring) {
        float rmax = fmaxf(0.5f * fminf((float)cols * 0.6f, (float)rows) - 0.5f, 2.0f);
        g.r0 = 0.42f * rmax;
        g.amp = rmax - g.r0;
        g.unit = 1 / g.amp;
    } else {
        g.unit = g.mirror ? 1 / g.half : 1 / (float)rows;
    }

    const float *level = in->level, *peak = in->peak;
    int nbands = in->nbands;
    float idle[64];
    if (in->idle || !level || !peak || nbands < 1) {
        idle_bands(in->idle ? in->time : 0, idle, 64);
        if (!in->idle) memset(idle, 0, sizeof idle);
        level = peak = idle;
        nbands = 64;
    }
    float L[VIS_MAX_COLS], P[VIS_MAX_COLS];
    if (in->layout == VIS_LAYOUT_SYMMETRIC) {
        vis_layout_symmetric(level, nbands, L, cols);
        vis_layout_symmetric(peak, nbands, P, cols);
    } else if (in->layout == VIS_LAYOUT_LINEAR) {
        vis_layout_linear(level, nbands, L, cols);
        vis_layout_linear(peak, nbands, P, cols);
    }
    uint32_t tick = (uint32_t)(in->time * 15);
    for (int r = 0; r < rows; r++) {
        int hr = g.mirror && rows - 1 - r < r ? rows - 1 - r : r;   /* the same sparkle in the mirror row */
        bool grow_up = !g.mirror || (float)r + 0.5f < g.half;
        for (int c = 0; c < cols; c++) {
            VisCell *cell = &out[r * cols + c];
            float angle = 0, d = geo_d(&g, (float)r + 0.5f, (float)c + 0.5f, &angle);
            float Lc, Pc;
            if (g.ring) {
                Lc = vis_layout_ring(level, nbands, angle);
                Pc = vis_layout_ring(peak, nbands, angle);
                cell->pos = (uint8_t)(ring_t(angle) * 255 + 0.5f);
            } else {
                Lc = L[c], Pc = P[c];
                float x = in->layout == VIS_LAYOUT_SYMMETRIC ? fabsf((float)(2 * c - (cols - 1))) / (float)(cols - 1)
                                                             : (float)c / (float)(cols - 1);
                cell->pos = (uint8_t)(x * 255 + 0.5f);
            }
            float h = hash3((uint32_t)c, (uint32_t)hr, tick);
            if (in->chars != VIS_CHARS_DOTS) {
                pick(in, &g, d, Lc, Pc, h, grow_up, cell);
                continue;
            }
            /* Dots: 2 by 4 braille dots in each cell. */
            unsigned bits = 0;
            static const unsigned BIT[2][4] = { { 0x01, 0x02, 0x04, 0x40 }, { 0x08, 0x10, 0x20, 0x80 } };
            for (int dy = 0; dy < 4; dy++) {
                int gdot = r * 4 + dy, mdot = rows * 4 - 1 - gdot;
                int hdot = g.mirror && mdot < gdot ? mdot : gdot;
                for (int dx = 0; dx < 2; dx++) {
                    float da = 0, dd = geo_d(&g, (float)r + ((float)dy + 0.5f) / 4, (float)c + ((float)dx + 0.5f) / 2, &da);
                    float Ld = Lc, Pd = Pc;
                    if (g.ring) {
                        Ld = vis_layout_ring(level, nbands, da);
                        Pd = vis_layout_ring(peak, nbands, da);
                    }
                    bool on = (dd >= 0 && dd < Ld) || (in->peaks && Pd > 0.02f && fabsf(dd - Pd) < 0.125f * g.unit) ||
                              (fabsf(dd) < 0.13f * g.unit && hash3((uint32_t)(c * 2 + dx), (uint32_t)hdot, tick) < 0.5f);
                    if (on) bits |= BIT[dx][dy];
                }
            }
            cell->ch = bits ? 0x2800 + bits : ' ';
            cell->shade = d >= 0 && d < Lc ? shade_of(density(d, Lc, h)) : 1;
        }
    }
}

int vis_utf8(uint32_t cp, char *out) {
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* ---- cover colours --------------------------------------------------------------------------------------------- */

void vis_cover_colours(const uint8_t *rgba, int w, int h, VisCoverColours *out) {
    memset(out, 0, sizeof *out);
    if (!rgba || w <= 0 || h <= 0) return;
    enum { GRID = 32, HUES = 12 };
    double weight[HUES] = { 0 }, sum[HUES][3] = { { 0 } };
    int gw = w < GRID ? w : GRID, gh = h < GRID ? h : GRID;
    for (int gy = 0; gy < gh; gy++) {
        int y0 = gy * h / gh, y1 = (gy + 1) * h / gh;
        if (y1 <= y0) y1 = y0 + 1;
        for (int gx = 0; gx < gw; gx++) {
            int x0 = gx * w / gw, x1 = (gx + 1) * w / gw;
            if (x1 <= x0) x1 = x0 + 1;
            double acc[3] = { 0, 0, 0 };
            int n = 0;
            for (int y = y0; y < y1 && y < h; y++) {
                const uint8_t *p = rgba + ((size_t)y * (size_t)w + (size_t)x0) * 4;
                for (int x = x0; x < x1 && x < w; x++, p += 4) acc[0] += p[0], acc[1] += p[1], acc[2] += p[2], n++;
            }
            if (!n) continue;
            double r = acc[0] / n, g = acc[1] / n, b = acc[2] / n;
            double mx = fmax(r, fmax(g, b)), mn = fmin(r, fmin(g, b));
            if (mx <= 0) continue;
            double s = (mx - mn) / mx, v = mx / 255.0, hue = 0, c = mx - mn;
            if (c <= 0) continue;
            if (mx == r) hue = fmod((g - b) / c + 6, 6);
            else if (mx == g) hue = (b - r) / c + 2;
            else hue = (r - g) / c + 4;
            int bin = (int)(hue * 2) % HUES;
            double wt = s * v;
            weight[bin] += wt;
            sum[bin][0] += r * wt, sum[bin][1] += g * wt, sum[bin][2] += b * wt;
        }
    }
    double total = 0;
    int best = 0;
    for (int i = 0; i < HUES; i++) {
        total += weight[i];
        if (weight[i] > weight[best]) best = i;
    }
    if (total / (double)(gw * gh) < 0.04 || weight[best] <= 0) return;   /* grey */
    int second = -1;
    for (int i = 0; i < HUES; i++) {
        int dist = i > best ? i - best : best - i;
        if (dist > HUES / 2) dist = HUES - dist;
        if (dist < 2 || weight[i] < weight[best] * 0.05) continue;
        if (second < 0 || weight[i] > weight[second]) second = i;
    }
    out->found = true;
    for (int k = 0; k < 3; k++) {
        double p = sum[best][k] / weight[best];
        out->primary[k] = (uint8_t)(p > 255 ? 255 : p + 0.5);
        double q = second >= 0 ? sum[second][k] / weight[second] : p * 0.5;
        out->secondary[k] = (uint8_t)(q > 255 ? 255 : q + 0.5);
    }
}

/* ---- the clock model ------------------------------------------------------------------------------------------- */

#define CLOCK_JUMP 0.05   /* a larger error jumps */
#define CLOCK_PULL 0.1    /* the part of a small error that each fresh reading corrects */

void vis_clock_jump(VisClock *c, double pos) {
    c->pos = pos;
    c->last_read = pos;
    c->since = 0;
    c->valid = true;
}

double vis_clock_step(VisClock *c, double mpv_pos, bool paused, double speed, double dt) {
    if (!c->valid) {
        if (mpv_pos >= 0) vis_clock_jump(c, mpv_pos);
        return c->pos;
    }
    if (!(dt > 0)) dt = 0;
    if (!(speed > 0)) speed = 0;
    if (paused) {   /* the clock holds; a seek during the pause moves it */
        if (mpv_pos >= 0 && fabs(mpv_pos - c->pos) > CLOCK_JUMP) vis_clock_jump(c, mpv_pos);
        return c->pos;
    }
    c->pos += dt * speed;
    if (mpv_pos < 0) return c->pos;
    if (mpv_pos != c->last_read) {   /* a fresh reading */
        double err = mpv_pos - c->pos;
        if (fabs(err) > CLOCK_JUMP) vis_clock_jump(c, mpv_pos);
        else c->pos += err * CLOCK_PULL;
        c->last_read = mpv_pos;
        c->since = 0;
    } else {
        /* The same reading again: the media time is from last_read to last_read + since. */
        c->since += dt * speed;
        if (c->pos < c->last_read - CLOCK_JUMP || c->pos > c->last_read + c->since + CLOCK_JUMP) {
            double since = c->since;
            vis_clock_jump(c, c->last_read);
            c->since = since;
        }
    }
    return c->pos;
}
