/* The core of the visualiser of Conqueror Player (src/play/vis_dsp.c, vis_feed.c, vis_opts.c), with no ffmpeg
 * (docs/plans/m4-audio-visualiser.md, step 1).
 *
 * The feed tests use a made-up source: sample i has a value that tells i, so each window can be checked. The option
 * files go in the fixture folder %TEMP%\conq-vis-<process id>, and the test removes it at the end. */
#include "test.h"
#include "vis_dsp.h"
#include "vis_feed.h"
#include "vis_opts.h"

#include <math.h>
#include <stdlib.h>

#define N VIS_FFT_N
#define RATE VIS_RATE
#define PI 3.14159265358979323846

static uint32_t rng_state = 12345;
static uint32_t rnd(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}
static float rndf(void) { return (float)(rnd() >> 8) / 16777216.0f; }

/* N samples of sig with time t in the middle. */
typedef double (*Signal)(double t);
static void frame_at(Signal sig, double t, float *out) {
    for (int i = 0; i < N; i++) out[i] = (float)sig(t + (double)(i - N / 2) / RATE);
}

static VisOpts fixed_opts(void) {
    VisOpts o;
    vis_opts_defaults(&o);
    o.sensitivity = VIS_SENS_NORMAL;
    return o;
}

static int band_of(int nbands, float hz) {
    for (int b = 0; b < nbands; b++) {
        float f0, f1;
        vis_band_edges(nbands, b, &f0, &f1);
        if (hz >= f0 && hz < f1) return b;
    }
    return -1;
}

static double g_hz, g_amp;
static double sine_sig(double t) { return g_amp * sin(2 * PI * g_hz * t); }
static double silence_sig(double t) { (void)t; return 0; }

/* A kick at 120 beats each minute: a 60 Hz burst that falls in 80 ms, each 0.5 s. */
static double kick_sig(double t) {
    if (t < 0) return 0;
    double tb = floor(t / 0.5) * 0.5, u = t - tb;
    return u < 0.3 ? 0.9 * sin(2 * PI * 60 * u) * exp(-u / 0.08) : 0;
}

/* ---- FFT and bands ----------------------------------------------------------------------------------------------- */

TEST(fft_impulse_and_sine) {
    static float x[N];
    static VisSpectrum s;
    memset(x, 0, sizeof x);
    x[N / 2] = 1;
    vis_spectrum(x, &s);
    float lo = 1e9f, hi = 0;
    for (int k = 0; k < N / 2; k++) lo = fminf(lo, s.mag[k]), hi = fmaxf(hi, s.mag[k]);
    CHECK(lo > 0 && hi / lo < 1.001f);   /* flat */

    static const int bins[] = { 10, 100, 500, 900 };
    for (int j = 0; j < 4; j++) {
        int k = bins[j];
        for (int i = 0; i < N; i++) x[i] = (float)sin(2 * PI * k * i / N);
        vis_spectrum(x, &s);
        int arg = 0;
        for (int b = 0; b < N / 2; b++) if (s.mag[b] > s.mag[arg]) arg = b;
        printf("  full-scale sine on bin %d: peak %.4f on bin %d\n", k, s.mag[arg], arg);
        CHECK(arg == k);
        CHECK(fabsf(s.mag[k] - 1.0f) < 0.02f);
    }
}

TEST(bands) {
    static const int counts[] = { 1, 64, 128, 320 };
    for (int j = 0; j < 4; j++) {
        int nb = counts[j];
        float prev = 0, f0, f1;
        bool rising = true;
        for (int b = 0; b < nb; b++) {
            vis_band_edges(nb, b, &f0, &f1);
            if (!(f0 >= prev * 0.9999f && f1 > f0)) rising = false;
            if (b > 0 && fabsf(f0 - prev) > prev * 1e-4f) rising = false;
            prev = f1;
        }
        vis_band_edges(nb, 0, &f0, &f1);
        CHECK(fabsf(f0 - 40) < 0.05f);
        vis_band_edges(nb, nb - 1, &f0, &f1);
        CHECK(fabsf(f1 - 16000) < 16);
        CHECK(rising);
    }

    /* The sines give their largest value in the correct band. */
    static float x[N];
    static VisSpectrum s;
    float db[VIS_MAX_BANDS];
    static const double hzs[] = { 100, 1000, 10000 };
    for (int j = 1; j < 4; j++) {
        int nb = counts[j];
        for (int h = 0; h < 3; h++) {
            g_hz = hzs[h], g_amp = 0.5;
            frame_at(sine_sig, 1.0, x);
            vis_spectrum(x, &s);
            vis_band_db(&s, RATE, nb, db);
            int arg = 0;
            for (int b = 0; b < nb; b++) if (db[b] > db[arg]) arg = b;
            int want = band_of(nb, (float)hzs[h]);
            printf("  %3d bands, %5.0f Hz: largest in band %d (correct: %d)\n", nb, hzs[h], arg, want);
            CHECK(arg == want);
        }
    }
    /* A sweep of 60 sines from 45 Hz to 15 kHz: the largest value is in the correct band or the band next to it. */
    for (int j = 1; j < 4; j++) {
        int nb = counts[j], exact = 0, close_by = 0;
        for (int h = 0; h < 60; h++) {
            g_hz = 45 * pow(15000.0 / 45, h / 59.0), g_amp = 0.5;
            frame_at(sine_sig, 1.0, x);
            vis_spectrum(x, &s);
            vis_band_db(&s, RATE, nb, db);
            int arg = 0;
            for (int b = 0; b < nb; b++) if (db[b] > db[arg]) arg = b;
            int want = band_of(nb, (float)g_hz);
            if (arg == want) exact++;
            if (abs(arg - want) <= 1) close_by++;
        }
        printf("  %3d bands, a sweep of 60 sines: %d in the correct band, %d in it or the next band\n", nb, exact, close_by);
        CHECK(close_by == 60);
    }

    /* The tilt: a flat spectrum (an impulse) reads 3 dB more for each octave. */
    memset(x, 0, sizeof x);
    x[N / 2] = 1;
    vis_spectrum(x, &s);
    for (int j = 1; j < 4; j++) {
        int nb = counts[j], first_wide = -1;
        vis_band_db(&s, RATE, nb, db);
        float f0, f1, lo = 1e9f, hi = -1e9f, ref = 20 * log10f(s.mag[100]);
        bool narrow_ok = true;
        for (int b = 0; b < nb; b++) {
            vis_band_edges(nb, b, &f0, &f1);
            float fc = sqrtf(f0 * f1), flat = db[b] - 3.0f * log2f(fc / 1000.0f);
            float bins = (f1 - f0) * N / RATE, at = fc * N / RATE;
            if (bins >= 1) {   /* the tilt of the centre frequency */
                if (first_wide < 0) first_wide = b;
                lo = fminf(lo, flat), hi = fmaxf(hi, flat);
            } else if (fabsf(flat - ref) > 3.0f * log2f((at + 1) / (at - 1)) + 0.01f) {   /* the tilt of a bin next to it */
                narrow_ok = false;
            }
        }
        CHECK(hi - lo < 0.05f);
        CHECK(narrow_ok);
        float a0, a1, b0, b1;
        vis_band_edges(nb, first_wide, &a0, &a1);
        vis_band_edges(nb, nb - 1, &b0, &b1);
        float per_octave = (db[nb - 1] - db[first_wide]) / log2f(sqrtf(b0 * b1) / sqrtf(a0 * a1));
        if (j == 3) printf("  tilt: %.3f dB for each octave\n", per_octave);
        CHECK(fabsf(per_octave - 3.0f) < 0.02f);
    }

    /* No NaN for 1 band and 320 bands, for noise and silence. */
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < N; i++) x[i] = pass ? rndf() * 2 - 1 : 0;
        vis_spectrum(x, &s);
        for (int j = 0; j < 4; j += 3) {
            vis_band_db(&s, RATE, counts[j], db);
            bool finite = true;
            for (int b = 0; b < counts[j]; b++) if (!isfinite(db[b])) finite = false;
            CHECK(finite);
        }
    }
}

/* ---- smoothing, peaks, gain ------------------------------------------------------------------------------------ */

static float top_level(const VisAudio *a) {
    float m = 0;
    for (int b = 0; b < a->nbands; b++) m = fmaxf(m, a->level[b]);
    return m;
}

TEST(smoothing_and_peaks) {
    static float x[N], z[N];
    static VisAnalyser a;
    static VisAudio out;
    VisOpts o = fixed_opts();
    g_hz = 1000, g_amp = 0.5;
    frame_at(sine_sig, 1.0, x);
    memset(z, 0, sizeof z);

    /* dt == 0 sets the level at once. */
    vis_analyser_reset(&a);
    vis_analyse(&a, x, RATE, 64, 0, &o, true, &out);
    float target = top_level(&out);
    int band = 0;
    for (int b = 0; b < 64; b++) if (out.level[b] > out.level[band]) band = b;
    CHECK(target > 0.5f);

    /* A fast rise: 90% in 0.1 s. */
    vis_analyser_reset(&a);
    for (int i = 0; i < 6; i++) vis_analyse(&a, x, RATE, 64, 1.0f / 60, &o, true, &out);
    CHECK(out.level[band] >= 0.9f * target);

    /* The three fall speeds, and the peaks above the levels. */
    static const VisFall falls[] = { VIS_FALL_FAST, VIS_FALL_NORMAL, VIS_FALL_SLOW };
    static const float ks[] = { 20, 12, 6 };
    float after[3];
    bool peak_ok = true;
    for (int j = 0; j < 3; j++) {
        o.ascii_fall = falls[j];
        vis_analyser_reset(&a);
        vis_analyse(&a, x, RATE, 64, 0, &o, true, &out);
        float start = out.level[band];
        for (int i = 0; i < 12; i++) {
            vis_analyse(&a, z, RATE, 64, 1.0f / 60, &o, true, &out);
            for (int b = 0; b < 64; b++) if (out.peak[b] < out.level[b]) peak_ok = false;
        }
        after[j] = out.level[band] / start;
        float want = expf(-0.2f * ks[j]);
        printf("  fall k=%.1f: %.3f of the level after 0.2 s (expected %.3f)\n", ks[j], after[j], want);
        CHECK(fabsf(after[j] - want) < 0.02f);
        CHECK(out.peak[band] > out.level[band]);
    }
    CHECK(after[0] < after[1] && after[1] < after[2]);
    CHECK(peak_ok);

    /* Pause: the levels fall. */
    o.ascii_fall = VIS_FALL_NORMAL;
    vis_analyser_reset(&a);
    vis_analyse(&a, x, RATE, 64, 0, &o, true, &out);
    for (int i = 0; i < 60; i++) vis_analyse(&a, x, RATE, 64, 1.0f / 60, &o, false, &out);
    CHECK(top_level(&out) < 0.01f);
}

TEST(auto_gain) {
    static float x[N];
    static VisAnalyser a;
    static VisAudio out;
    VisOpts o;
    vis_opts_defaults(&o);
    CHECK(o.sensitivity == VIS_SENS_AUTO);

    /* A sine at -30 dB reaches a top level of 0.5 or more in 3 s (a steady sound reads 0.6 of its shape). */
    vis_analyser_reset(&a);
    g_hz = 1000, g_amp = pow(10, -30 / 20.0);
    float best = 0;
    for (int i = 0; i < 180; i++) {
        frame_at(sine_sig, i / 60.0 + 1, x);
        vis_analyse(&a, x, RATE, 64, 1.0f / 60, &o, true, &out);
        best = fmaxf(best, top_level(&out));
    }
    printf("  -30 dB sine: top level %.3f, gain %.1f dB\n", best, out.gain_db);
    CHECK(best >= 0.5f);

    /* Silence keeps the gain in its range. */
    bool in_range = true;
    for (int i = 0; i < 600; i++) {
        frame_at(silence_sig, 0, x);
        vis_analyse(&a, x, RATE, 64, 1.0f / 60, &o, true, &out);
        if (out.gain_db < -12 || out.gain_db > 24) in_range = false;
    }
    CHECK(in_range);
    CHECK(top_level(&out) < 0.05f);

    /* A full-scale signal stays at 1.0 or less. */
    g_hz = 200, g_amp = 1;
    bool at_most_one = true;
    for (int i = 0; i < 120; i++) {
        frame_at(sine_sig, i / 60.0, x);
        vis_analyse(&a, x, RATE, 64, 1.0f / 60, &o, true, &out);
        for (int b = 0; b < 64; b++) if (out.level[b] > 1 || out.peak[b] > 1) at_most_one = false;
        if (out.gain_db < -12 || out.gain_db > 24) in_range = false;
    }
    CHECK(at_most_one);
    CHECK(in_range);
}

/* The motion: a small change of the volume moves the bar much, and a steady sound settles in the middle. */
TEST(motion) {
    static float x[N];
    static VisAnalyser a;
    static VisAudio out;
    VisOpts o = fixed_opts();
    int band = band_of(64, 1000);
    vis_analyser_reset(&a);
    g_hz = 1000, g_amp = pow(10, -12 / 20.0);
    for (int i = 0; i < 120; i++) {
        frame_at(sine_sig, i / 60.0, x);
        vis_analyse(&a, x, RATE, 64, 1.0f / 60, &o, true, &out);
    }
    float steady = out.level[band];
    g_amp = pow(10, -9 / 20.0);   /* 3 dB more */
    float up = 0;
    for (int i = 0; i < 6; i++) {
        frame_at(sine_sig, 2 + i / 60.0, x);
        vis_analyse(&a, x, RATE, 64, 1.0f / 60, &o, true, &out);
        up = fmaxf(up, out.level[band]);
    }
    for (int i = 0; i < 180; i++) {
        frame_at(sine_sig, 2.1 + i / 60.0, x);
        vis_analyse(&a, x, RATE, 64, 1.0f / 60, &o, true, &out);
    }
    float settled = out.level[band];
    printf("  1 kHz sine: steady %.3f, 3 dB more %.3f, after 3 s %.3f\n", steady, up, settled);
    CHECK(steady > 0.4f && steady < 0.75f);
    CHECK(up - steady >= 0.2f);
    CHECK(fabsf(settled - steady) < 0.1f);
}

static int count_beats(Signal sig, float dt, double seconds, float *max_bass) {
    static float x[N];
    static VisAnalyser a;
    static VisAudio out;
    VisOpts o = fixed_opts();
    vis_analyser_reset(&a);
    int beats = 0;
    *max_bass = 0;
    /* 0.2 s before the first kick, so that the first kick has a frame before it. */
    int frames = (int)((seconds + 0.2) / dt + 0.5);
    for (int i = 0; i < frames; i++) {
        frame_at(sig, i * (double)dt - 0.2, x);
        vis_analyse(&a, x, RATE, 64, dt, &o, true, &out);
        if (out.beat_now) beats++;
        if (out.bass < 0 || out.bass > 1) *max_bass = 99;
        else *max_bass = fmaxf(*max_bass, out.bass);
    }
    return beats;
}

/* The kicks, and a bass that never stops, as in phonk. */
static double held_bass_sig(double t) { return 0.35 * sin(2 * 3.14159265358979 * 55 * t) + 0.6 * kick_sig(t); }

TEST(kick_over_a_held_bass) {
    static float x[N];
    static VisAnalyser a;
    static VisAudio out;
    VisOpts o = fixed_opts();
    static const float dts[] = { 1.0f / 60, 1.0f / 144, 1.0f / 30 };
    for (int k = 0; k < 3; k++) {
        vis_analyser_reset(&a);
        int hits = 0, low = 0, frames = (int)(10 / dts[k]);
        float top = 0;
        bool range = true;
        for (int i = 0; i < frames; i++) {
            frame_at(held_bass_sig, i * (double)dts[k] - 0.2, x);
            vis_analyse(&a, x, RATE, 64, dts[k], &o, true, &out);
            hits += out.kick_now;
            low += out.kick < 0.2f;
            top = fmaxf(top, out.kick);
            if (!(out.kick >= 0 && out.kick <= 1)) range = false;
        }
        printf("  held bass at %.0f frames each second: %d hits, up to %.2f, quiet %.0f%% of the time\n", 1 / dts[k], hits, top, 100.0 * low / frames);
        CHECK(range);
        CHECK(hits >= 18 && hits <= 22);
        CHECK(top > 0.8f);
        CHECK(low > frames / 3);   /* it goes down between the hits */
    }
}

TEST(bass_and_beat) {
    float bass = 0;
    int b60 = count_beats(kick_sig, 1.0f / 60, 10, &bass);
    printf("  kick at 120 beats each minute, 10 s: %d beats at 60 frames each second (bass up to %.2f)\n", b60, bass);
    CHECK(b60 >= 19 && b60 <= 21);
    CHECK(bass > 0.5f && bass <= 1);
    int b30 = count_beats(kick_sig, 1.0f / 30, 10, &bass);
    printf("  kick at 120 beats each minute, 10 s: %d beats at 30 frames each second\n", b30);
    CHECK(b30 >= 19 && b30 <= 21);
    CHECK(count_beats(silence_sig, 1.0f / 60, 10, &bass) == 0);
    CHECK(bass == 0);
    g_hz = 80, g_amp = 0.5;
    int bs = count_beats(sine_sig, 1.0f / 60, 10, &bass);
    printf("  constant 80 Hz sine: %d beats\n", bs);
    CHECK(bs <= 1);
    CHECK(bass <= 1);
}

/* ---- layouts ----------------------------------------------------------------------------------------------------- */

/* The ring of the Phonk style: a note is at its frequency, a short window has a wider peak, and silence is 0. */
TEST(ring) {
    static float wide[VIS_WIDE_N], out[VIS_RING_WINDOWS][VIS_RING_N];
    const float lo = 30, hi = 125;
    for (float hz = 45; hz <= 110; hz += 13) {
        for (int i = 0; i < VIS_WIDE_N; i++) wide[i] = 0.5f * sinf(2 * 3.14159265f * hz * (float)i / VIS_RATE);
        vis_ring(wide, lo, hi, out);
        int width[VIS_RING_WINDOWS];
        for (int w = 0; w < VIS_RING_WINDOWS; w++) {
            int best = 0;
            for (int i = 0; i < VIS_RING_N; i++) if (out[w][i] > out[w][best]) best = i;
            CHECK(fabsf(lo + (hi - lo) * (float)best / (VIS_RING_N - 1) - hz) < 2.0f);
            CHECK(out[w][best] > 0.45f && out[w][best] < 0.53f);
            width[w] = 0;
            for (int i = 0; i < VIS_RING_N; i++) width[w] += out[w][i] > out[w][best] * 0.5f;
        }
        CHECK(width[0] > width[3]);
    }
    /* A hit now: the short window has more of it than the long one. A hit 85 ms ago: only the long window has it. */
    for (int late = 0; late < 2; late++) {
        int mid = VIS_WIDE_N / 2 - (late ? VIS_RATE * 85 / 1000 : 0), half = VIS_RATE * 12 / 1000;
        for (int i = 0; i < VIS_WIDE_N; i++)
            wide[i] = abs(i - mid) < half ? sinf(2 * 3.14159265f * 80 * (float)i / VIS_RATE) : 0;
        vis_ring(wide, lo, hi, out);
        float top[2] = { 0, 0 };
        for (int i = 0; i < VIS_RING_N; i++) top[0] = fmaxf(top[0], out[0][i]), top[1] = fmaxf(top[1], out[3][i]);
        CHECK(late ? top[1] > top[0] : top[0] > top[1] * 1.5f);
    }
    /* 1,300 Hz: one of 32 samples would move this note into the bass without the filter. */
    for (int i = 0; i < VIS_WIDE_N; i++) wide[i] = sinf(2 * 3.14159265f * 1300 * (float)i / VIS_RATE);
    vis_ring(wide, lo, hi, out);
    for (int i = 0; i < VIS_RING_N; i++) CHECK(out[0][i] < 0.02f);
    memset(wide, 0, sizeof wide);
    vis_ring(wide, lo, hi, out);
    for (int i = 0; i < VIS_RING_N; i++) CHECK(out[3][i] == 0);
}

TEST(layouts) {
    static const int cols[] = { 2, 3, 80, 81, 320 };
    float ones[64], noise[64], bass[64], out[VIS_MAX_COLS];
    for (int b = 0; b < 64; b++) ones[b] = 1, noise[b] = rndf(), bass[b] = b == 0 ? 1.0f : 0.0f;
    const float *inputs[] = { ones, noise, bass };
    printf("  symmetric layout, column 0 and the last column:");
    for (int j = 0; j < 5; j++) {
        int n = cols[j];
        bool edges = true, mirror = true;
        for (int k = 0; k < 3; k++) {
            vis_layout_symmetric(inputs[k], 64, out, n);
            if (out[0] != 0.0f || out[n - 1] != 0.0f) edges = false;
            for (int i = 0; i < n; i++) if (out[i] != out[n - 1 - i]) mirror = false;
            if (k == 2 && n >= 3) {   /* bass only: the largest value in the middle */
                int arg = 0;
                for (int i = 0; i < n; i++) if (out[i] > out[arg]) arg = i;
                CHECK(arg == (n - 1) / 2 || arg == n / 2);
            }
            if (k == 0 && n >= 80) {   /* a smooth taper */
                float bound = 3.1416f / 0.6f * 2.0f / (float)(n - 1) * 1.1f, worst = 0;
                for (int i = 1; i < n; i++) worst = fmaxf(worst, fabsf(out[i] - out[i - 1]));
                CHECK(worst <= bound);
            }
        }
        vis_layout_symmetric(noise, 64, out, n);
        printf(" %d columns: %g and %g;", n, out[0], out[n - 1]);
        CHECK(edges);
        CHECK(mirror);
    }
    printf("\n");

    /* Linear equals the bands. */
    vis_layout_linear(noise, 64, out, 64);
    CHECK(!memcmp(out, noise, sizeof noise));

    /* Ring: the same value on both sides of the top and of the bottom. */
    bool ring_ok = true;
    for (int i = 1; i < 50; i++) {
        float e = (float)i * 0.01f;
        if (fabsf(vis_layout_ring(noise, 64, e) - vis_layout_ring(noise, 64, -e)) > 1e-4f) ring_ok = false;
        if (fabsf(vis_layout_ring(noise, 64, (float)PI - e) - vis_layout_ring(noise, 64, (float)PI + e)) > 1e-4f)
            ring_ok = false;
    }
    CHECK(ring_ok);
    CHECK(fabsf(vis_layout_ring(noise, 64, 0) - noise[0]) < 1e-5f);
    CHECK(fabsf(vis_layout_ring(noise, 64, (float)PI) - noise[63]) < 1e-3f);
}

/* ---- ASCII cells ------------------------------------------------------------------------------------------------- */

static bool in_set(VisChars set, uint32_t ch) {
    static const char DENSE[] = " .`'^\",:;Il!i~+_-?][}{1)(|/tfjrxnuvczXYUJCLQ0OZmwqpdbkhao*#MW&8%B@$";
    static const char SIMPLE[] = " .:-=+*#%@";
    switch (set) {
    case VIS_CHARS_DENSE: return ch < 128 && ch && strchr(DENSE, (int)ch);
    case VIS_CHARS_SIMPLE: return ch < 128 && ch && strchr(SIMPLE, (int)ch);
    case VIS_CHARS_BLOCKS:
        return ch == ' ' || (ch >= 0x2591 && ch <= 0x2593) || ch == 0x2588 || (ch >= 0x2581 && ch <= 0x2587) ||
               ch == 0x2580 || ch == 0x2594 || ch == 0x2500 || ch == 0x00B7;
    case VIS_CHARS_DOTS: return ch == ' ' || (ch >= 0x2801 && ch <= 0x28FF);
    }
    return false;
}

TEST(ascii_cells) {
    static VisCell cells[VIS_MAX_ROWS * VIS_MAX_COLS];
    float level[64], peak[64];
    bool sets_ok = true, mirror_ok = true, centre_ok = true, utf8_ok = true;
    int drawn = 0;
    for (int trial = 0; trial < 6; trial++) {
        for (int b = 0; b < 64; b++) {
            level[b] = rndf() * 0.9f;
            peak[b] = fminf(1, level[b] + rndf() * 0.2f);
        }
        for (int set = 0; set < 4; set++) {
            for (int layout = 0; layout < 3; layout++) {
                for (int m = 0; m < 2; m++) {
                    VisCellsIn in = { level, peak, 64, 80, 40, (VisLayout)layout, (VisChars)set, m == 1, true,
                                      trial == 5, 1.25f * trial };
                    if (trial == 4) in.rows = 41, in.cols = 81;
                    vis_ascii_cells(&in, cells);
                    for (int i = 0; i < in.rows * in.cols; i++) {
                        if (!in_set((VisChars)set, cells[i].ch)) {
                            if (sets_ok) printf("  set %d: U+%04X is not in the set\n", set, cells[i].ch);
                            sets_ok = false;
                        }
                        if (cells[i].ch != ' ') drawn++;
                        if (cells[i].shade > 2) sets_ok = false;
                        char u[4];
                        int len = vis_utf8(cells[i].ch, u);
                        if (len < 1 || len > 3) utf8_ok = false;
                    }
                    if (layout != VIS_LAYOUT_RING && m == 1) {   /* the rows are mirror images */
                        for (int r = 0; r < in.rows; r++) {
                            for (int c = 0; c < in.cols; c++) {
                                const VisCell *a = &cells[r * in.cols + c], *b = &cells[(in.rows - 1 - r) * in.cols + c];
                                bool same = set == VIS_CHARS_DENSE || set == VIS_CHARS_SIMPLE
                                                ? a->ch == b->ch && a->shade == b->shade
                                                : (a->ch == ' ') == (b->ch == ' ');
                                if (!same) mirror_ok = false;
                            }
                        }
                    }
                    if (layout == VIS_LAYOUT_RING) {   /* the centre is empty */
                        for (int r = in.rows / 2 - 3; r <= in.rows / 2 + 3; r++)
                            for (int c = in.cols / 2 - 4; c <= in.cols / 2 + 4; c++)
                                if (cells[r * in.cols + c].ch != ' ') centre_ok = false;
                    }
                }
            }
        }
    }
    CHECK(sets_ok);
    CHECK(mirror_ok);
    CHECK(centre_ok);
    CHECK(utf8_ok);
    CHECK(drawn > 1000);

    char u[4];
    CHECK(vis_utf8(0x2588, u) == 3 && (unsigned char)u[0] == 0xE2 && (unsigned char)u[1] == 0x96 &&
          (unsigned char)u[2] == 0x88);
    CHECK(vis_utf8('A', u) == 1 && u[0] == 'A');

    /* Silence: only the base line. */
    float zero[64] = { 0 };
    VisCellsIn in = { zero, zero, 64, 60, 20, VIS_LAYOUT_SYMMETRIC, VIS_CHARS_DENSE, true, true, false, 0 };
    vis_ascii_cells(&in, cells);
    int marks = 0;
    for (int r = 0; r < 20; r++)
        for (int c = 0; c < 60; c++)
            if (cells[r * 60 + c].ch != ' ') {
                marks++;
                if (r != 9 && r != 10) centre_ok = false;
            }
    CHECK(marks > 0 && centre_ok);
}

/* ---- the clock --------------------------------------------------------------------------------------------------- */

TEST(vis_clock) {
    VisClock c = { 0 };
    double dt = 1.0 / 60, t = 3.0, worst = 0;
    /* mpv's reading moves in steps of 50 ms. */
    for (int i = 0; i < 600; i++) {
        double reading = floor(t / 0.05) * 0.05;
        double pos = vis_clock_step(&c, reading, false, 1, dt);
        if (i > 120) worst = fmax(worst, fabs(pos - t));
        t += dt;
    }
    printf("  steps of 50 ms: the largest error %.1f ms\n", worst * 1000);
    CHECK(worst < 0.020);

    /* A seek jumps. */
    vis_clock_jump(&c, 60);
    CHECK(c.pos == 60);
    double pos = vis_clock_step(&c, 120.0, false, 1, dt);
    CHECK(fabs(pos - 120) < 1e-9);

    /* Pause holds. */
    double held = vis_clock_step(&c, 120.0, true, 1, dt);
    for (int i = 0; i < 60; i++) pos = vis_clock_step(&c, 120.0, true, 1, dt);
    CHECK(pos == held);

    /* Speed 2: slope 2. */
    vis_clock_jump(&c, 10);
    t = 10;
    double p1 = 0, p2 = 0;
    for (int i = 0; i < 600; i++) {
        t += dt * 2;
        pos = vis_clock_step(&c, floor(t / 0.05) * 0.05, false, 2, dt);
        if (i == 200) p1 = pos;
        if (i == 500) p2 = pos;
    }
    double slope = (p2 - p1) / (300 * dt);
    printf("  speed 2: slope %.3f\n", slope);
    CHECK(fabs(slope - 2) < 0.05);
}

/* ---- cover colours ----------------------------------------------------------------------------------------------- */

TEST(cover_colours) {
    enum { W = 64, H = 48 };
    static uint8_t px[W * H * 4];
    VisCoverColours cc;
    for (int i = 0; i < W * H; i++) px[i * 4] = 220, px[i * 4 + 1] = 20, px[i * 4 + 2] = 30, px[i * 4 + 3] = 255;
    vis_cover_colours(px, W, H, &cc);
    CHECK(cc.found && cc.primary[0] > 200 && cc.primary[1] < 40 && cc.primary[2] < 50);

    for (int i = 0; i < W * H; i++) px[i * 4] = px[i * 4 + 1] = px[i * 4 + 2] = (uint8_t)(i % 200), px[i * 4 + 3] = 255;
    vis_cover_colours(px, W, H, &cc);
    CHECK(!cc.found);

    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint8_t *p = &px[(y * W + x) * 4];
            bool red = x < W * 6 / 10;
            p[0] = red ? 230 : 30, p[1] = red ? 30 : 60, p[2] = red ? 30 : 220, p[3] = 255;
        }
    vis_cover_colours(px, W, H, &cc);
    printf("  two colours: primary %d,%d,%d secondary %d,%d,%d\n", cc.primary[0], cc.primary[1], cc.primary[2],
           cc.secondary[0], cc.secondary[1], cc.secondary[2]);
    CHECK(cc.found && cc.primary[0] > 200 && cc.primary[2] < 60);
    CHECK(cc.secondary[2] > 200 && cc.secondary[0] < 60);
}

/* ---- options ----------------------------------------------------------------------------------------------------- */

#ifdef _WIN32
static wchar_t g_dir[MAX_PATH];

static void write_bytes(const wchar_t *path, const void *data, DWORD n) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w;
    WriteFile(h, data, n, &w, NULL);
    CloseHandle(h);
}

static bool all_valid(const VisOpts *o) {
    for (int k = 0; k < vis_opts_key_count(); k++)
        if (!vis_opts_get(o, vis_opts_key(k))) return false;
    return true;
}

TEST(options) {
    VisOpts o, p;
    vis_opts_defaults(&o);
    CHECK(o.style == VIS_STYLE_ASCII && o.sensitivity == VIS_SENS_AUTO && o.idle && o.ascii_mirror &&
          o.ascii_peaks && o.ascii_glow && o.particles_shake && o.ascii_layout == VIS_LAYOUT_SYMMETRIC &&
          o.particles_colour == VIS_PCOL_COVER && o.particles_ring == VIS_RING_LINE && o.phonk_look == VIS_PHONK_LIQUID && o.phonk_timer && o.phonk_smoke &&
          o.phonk_camera && !o.phonk_change);
    CHECK(vis_opts_key_count() == 25);
    for (int k = 0; k < vis_opts_key_count(); k++)
        CHECK(!strcmp(vis_opts_get(&o, vis_opts_key(k)), vis_opts_value_name(k, 0)));

    /* Each value of each key, through format and parse. */
    char text[4096];
    bool round = true;
    for (int k = 0; k < vis_opts_key_count(); k++) {
        for (int v = 0; v < vis_opts_value_count(k); v++) {
            vis_opts_defaults(&o);
            if (!vis_opts_set(&o, vis_opts_key(k), vis_opts_value_name(k, v))) round = false;
            int n = vis_opts_format(&o, text, (int)sizeof text);
            vis_opts_defaults(&p);
            if (vis_opts_parse(&p, text, (size_t)n) != vis_opts_key_count()) round = false;
            if (strcmp(vis_opts_get(&p, vis_opts_key(k)), vis_opts_value_name(k, v))) round = false;
            if (memcmp(&o, &p, sizeof o)) round = false;
        }
    }
    CHECK(round);

    /* Unknown keys and values, garbage, long lines, CR LF and a BOM. */
    vis_opts_defaults(&o);
    CHECK(!vis_opts_set(&o, "colour", "red"));
    CHECK(!vis_opts_set(&o, "style", "Particles"));
    const char *bad = "foo=bar\nstyle=nope\n=ascii\nstyle\n# style=off\n\n   \n";
    CHECK(vis_opts_parse(&o, bad, strlen(bad)) == 0);
    vis_opts_defaults(&p);
    CHECK(!memcmp(&o, &p, sizeof o));
    char lng[400];
    memset(lng, ' ', sizeof lng);
    memcpy(lng, "style=off", 9);
    lng[sizeof lng - 1] = '\n';
    CHECK(vis_opts_parse(&o, lng, sizeof lng) == 0 && o.style == VIS_STYLE_ASCII);
    const char *crlf = "\xEF\xBB\xBFstyle = off\r\nidle=no\r\n  ascii-chars=dots  \r\nparticles-ring=bars";
    CHECK(vis_opts_parse(&o, crlf, strlen(crlf)) == 4);
    CHECK(o.style == VIS_STYLE_OFF && !o.idle && o.ascii_chars == VIS_CHARS_DOTS && o.particles_ring == VIS_RING_BARS);
    static char junk[8192];
    for (size_t i = 0; i < sizeof junk; i++) junk[i] = (char)(rnd() & 0xFF);
    vis_opts_parse(&o, junk, sizeof junk);
    CHECK(all_valid(&o));

    /* Save and load in the fixture folder. */
    wchar_t file[MAX_PATH * 2], missing[MAX_PATH * 2], big[MAX_PATH * 2];
    _snwprintf(file, MAX_PATH * 2, L"%ls\\player-visualiser.conf", g_dir);
    _snwprintf(missing, MAX_PATH * 2, L"%ls\\missing.conf", g_dir);
    _snwprintf(big, MAX_PATH * 2, L"%ls\\big.conf", g_dir);
    vis_opts_defaults(&o);
    vis_opts_set(&o, "style", "particles");
    vis_opts_set(&o, "ascii-glow", "no");
    vis_opts_set(&o, "particles-colour", "violet");
    CHECK(vis_opts_save(&o, file));
    vis_opts_set(&o, "sensitivity", "high");
    CHECK(vis_opts_save(&o, file));   /* replaces the file */
    CHECK(vis_opts_load(&p, file));
    CHECK(!memcmp(&o, &p, sizeof o));
    WIN32_FIND_DATAW fd;
    wchar_t pat[MAX_PATH * 2];
    _snwprintf(pat, MAX_PATH * 2, L"%ls\\*.tmp", g_dir);
    HANDLE fh = FindFirstFileW(pat, &fd);
    CHECK(fh == INVALID_HANDLE_VALUE);   /* no temporary file stays */
    if (fh != INVALID_HANDLE_VALUE) FindClose(fh);

    CHECK(!vis_opts_load(&p, missing));
    vis_opts_defaults(&o);
    CHECK(!memcmp(&o, &p, sizeof o));

    /* 1 MB of garbage, with a valid line at the start and one after 64 KB. */
    enum { MB = 1024 * 1024 };
    char *g = malloc(MB);
    for (int i = 0; i < MB; i++) g[i] = (char)(rnd() & 0xFF);
    memcpy(g, "\nstyle=off\n", 11);
    memcpy(g + 70000, "\nidle=no\n", 9);
    write_bytes(big, g, MB);
    free(g);
    DWORD t0 = GetTickCount();
    CHECK(vis_opts_load(&p, big));
    CHECK(GetTickCount() - t0 < 1000);
    CHECK(all_valid(&p));
    CHECK(p.style == VIS_STYLE_OFF && p.idle);   /* only 64 KB is read */
}

/* ---- the feed ---------------------------------------------------------------------------------------------------- */

typedef struct Fake {
    int64_t pos, length;        /* samples; length < 0: no end */
    int mode;                   /* 0: normal, 1: read never returns (until release is set), 2: open fails, 3: the first read waits for release */
    volatile LONG opens, closes, frees, cancelled;
    HANDLE release;
} Fake;

static int16_t value_of(int64_t i) {
    uint64_t h = (uint64_t)i * 0x9E3779B97F4A7C15ull;
    return (int16_t)(uint16_t)(h >> 48);
}

static bool fake_open(void *self, double start) {
    Fake *k = self;
    InterlockedIncrement(&k->opens);
    k->cancelled = 0;
    k->pos = (int64_t)(start * RATE + 0.5);
    return k->mode != 2;
}
static int fake_read(void *self, int16_t *out, int max) {
    Fake *k = self;
    if (k->mode == 1) {
        WaitForSingleObject(k->release, INFINITE);
        return -1;
    }
    if (k->mode == 3) WaitForSingleObject(k->release, INFINITE);
    if (k->cancelled) return -1;
    int n = max;
    if (k->length >= 0 && k->pos + n > k->length) n = (int)(k->length - k->pos);
    if (n <= 0) return 0;
    for (int i = 0; i < n; i++) out[i] = value_of(k->pos + i);
    k->pos += n;
    return n;
}
static void fake_cancel(void *self) { ((Fake *)self)->cancelled = 1; }
static void fake_close(void *self) { InterlockedIncrement(&((Fake *)self)->closes); }
static void fake_free(void *self) { InterlockedIncrement(&((Fake *)self)->frees); }

static VisSource fake_source(Fake *k) {
    VisSource s = { fake_open, fake_read, fake_cancel, fake_close, fake_free, k };
    return s;
}

/* The window at t: real samples where the ring has them, and each one is the sample of its index. */
static int check_window(VisFeed *f, double t, int64_t length, bool *values_ok) {
    static float w[N];
    int real = vis_feed_window(f, t, w, N);
    int64_t start = (int64_t)(t * RATE + 0.5) - N / 2;
    for (int i = 0; i < N; i++) {
        int64_t idx = start + i;
        if (w[i] == 0) continue;
        if (idx < 0 || (length >= 0 && idx >= length) || w[i] != (float)value_of(idx) / 32768.0f) *values_ok = false;
    }
    return real;
}

static VisFeed *feed_with(Fake *k, double t) {
    VisFeed *f = vis_feed_new(RATE);
    vis_feed_set_time(f, t);
    vis_feed_open(f, fake_source(k));
    return f;
}

static void wait_full(VisFeed *f, double ahead_to) {
    for (int i = 0; i < 400 && vis_feed_info(f).ring_end < ahead_to; i++) Sleep(5);
}

TEST(feed_windows_and_seeks) {
    Fake k = { 0, -1, 0 };
    VisFeed *f = feed_with(&k, 0.5);
    bool ok = true, full = true;
    for (double t = 0.5; t < 3.0; t += 1.0 / 60) {
        vis_feed_set_time(f, t);
        if (!vis_feed_wait(f, t, 2000)) full = false;
        if (check_window(f, t, -1, &ok) != N) full = false;
    }
    CHECK(ok && full);
    CHECK(vis_feed_info(f).opens == 1);
    CHECK(vis_feed_info(f).state == VIS_FEED_RUNNING);

    /* A short seek forward: no new start. */
    wait_full(f, 3.0 + VIS_FEED_AHEAD - 0.1);
    vis_feed_set_time(f, 8.0);
    CHECK(vis_feed_wait(f, 8.0, 2000));
    CHECK(check_window(f, 8.0, -1, &ok) == N && ok);
    CHECK(vis_feed_info(f).opens == 1);

    /* A far seek forward and a seek back: one start each. */
    vis_feed_set_time(f, 100.0);
    CHECK(vis_feed_wait(f, 100.0, 2000));
    CHECK(check_window(f, 100.0, -1, &ok) == N && ok);
    CHECK(vis_feed_info(f).opens == 2);
    VisFeedInfo i = vis_feed_info(f);
    CHECK(i.ring_start <= 100.0 - VIS_FEED_LEAD + 0.001 && i.ring_start >= 100.0 - VIS_FEED_LEAD - 0.001);
    vis_feed_set_time(f, 10.0);
    CHECK(vis_feed_wait(f, 10.0, 2000));
    CHECK(check_window(f, 10.0, -1, &ok) == N && ok);
    CHECK(vis_feed_info(f).opens == 3);
    CHECK(vis_feed_info(f).restarts == 2);
    vis_feed_free(f);
    CHECK(k.opens == k.closes && k.frees == 1);
}

TEST(feed_end) {
    Fake k = { 0, (int64_t)(3.2 * RATE), 0 };
    VisFeed *f = feed_with(&k, 1.0);
    bool ok = true;
    CHECK(vis_feed_wait(f, 1.0, 2000));
    vis_feed_set_time(f, 5.0);
    CHECK(vis_feed_wait(f, 5.0, 2000));
    CHECK(check_window(f, 5.0, k.length, &ok) == 0);
    CHECK(vis_feed_info(f).state == VIS_FEED_ENDED);
    /* The window at the end has the last samples, then zeros. */
    int real = check_window(f, 3.2, k.length, &ok);
    CHECK(real >= N / 2 - 1 && real <= N / 2 + 1);
    vis_feed_set_time(f, 0.5);
    CHECK(vis_feed_wait(f, 0.5, 2000));
    CHECK(check_window(f, 0.5, k.length, &ok) == N);
    CHECK(ok);
    vis_feed_free(f);
    CHECK(k.opens == k.closes);
}

TEST(feed_long_source) {
    Fake k = { 0, (int64_t)3 * 3600 * RATE, 0 };
    VisFeed *f = feed_with(&k, 0.5);
    bool ok = true, full = true;
    int64_t limit = (int64_t)(VIS_FEED_AHEAD * RATE) + VIS_FEED_CHUNK;
    for (double t = 0.5; t < 3 * 3600; t += 637.3) {
        vis_feed_set_time(f, t);
        if (!vis_feed_wait(f, t, 3000)) full = false;
        if (check_window(f, t, k.length, &ok) != N) full = false;
        /* Play on for one second in frames, then let the reader catch up. */
        for (int j = 0; j < 60; j++) vis_feed_set_time(f, t + j / 60.0);
        wait_full(f, t + 1 + VIS_FEED_AHEAD - 0.1);
        VisFeedInfo i = vis_feed_info(f);
        if (i.ring_size != VIS_FEED_RING || (i.ring_end - i.ring_start) * RATE > VIS_FEED_RING + 0.5) full = false;
        if (i.max_ahead > limit) full = false;
    }
    VisFeedInfo i = vis_feed_info(f);
    printf("  3-hour source: ring %d samples, at most %.3f s read after the play position (limit %.3f s), %d starts\n",
           i.ring_size, (double)i.max_ahead / RATE, (double)limit / RATE, i.opens);
    CHECK(ok && full);
    CHECK(i.ring_size == 524288);
    CHECK(i.max_ahead <= limit);
    vis_feed_free(f);
}

TEST(feed_pause) {
    Fake k = { 0, -1, 0 };
    VisFeed *f = feed_with(&k, 1.0);
    CHECK(vis_feed_wait(f, 1.0, 2000));
    vis_feed_pause(f, true);
    Sleep(50);
    int64_t before = vis_feed_info(f).samples_read;
    for (int j = 0; j < 30; j++) {
        vis_feed_set_time(f, 1.0 + j * 0.1);
        Sleep(10);
    }
    CHECK(vis_feed_info(f).samples_read == before);
    CHECK(vis_feed_info(f).paused);
    vis_feed_pause(f, false);
    CHECK(vis_feed_wait(f, 4.0, 2000));
    CHECK(vis_feed_info(f).samples_read > before);
    vis_feed_free(f);
}

TEST(feed_blocked_and_failed) {
    /* A source whose read never returns: vis_feed_free returns in 2 s. */
    Fake k = { 0, -1, 1 };
    k.release = CreateEventW(NULL, TRUE, FALSE, NULL);
    VisFeed *f = feed_with(&k, 0.5);
    Sleep(200);
    DWORD t0 = GetTickCount();
    vis_feed_free(f);
    DWORD took = GetTickCount() - t0;
    printf("  vis_feed_free with a blocked source returned in %lu ms\n", took);
    CHECK(took < 2000);
    SetEvent(k.release);
    for (int i = 0; i < 200 && !k.frees; i++) Sleep(10);   /* the worker ends and frees the feed */
    CHECK(k.frees == 1);
    CloseHandle(k.release);

    /* A source whose open fails: FAILED, and 10 opens or fewer in 1 s of seeks. */
    Fake e = { 0, -1, 2 };
    f = feed_with(&e, 0.5);
    DWORD start = GetTickCount();
    while (GetTickCount() - start < 1000) {
        vis_feed_set_time(f, (double)(rnd() % 600));
        Sleep(10);
    }
    VisFeedInfo i = vis_feed_info(f);
    int opens_in_1s = i.opens;
    Sleep(300);   /* the last start ends */
    i = vis_feed_info(f);
    i.opens = opens_in_1s;
    printf("  a source that cannot open: %d opens in 1 s of seeks\n", i.opens);
    CHECK(i.state == VIS_FEED_FAILED);
    CHECK(i.opens >= 1 && i.opens <= 10);
    vis_feed_free(f);
    CHECK(e.opens == e.closes);
}

/* A busy PC: the first samples come 15 s late. The song plays on, no second start stops the reader, and then the sound is there. */
TEST(feed_late_source) {
    Fake k = { 0, -1, 3 };
    k.release = CreateEventW(NULL, TRUE, FALSE, NULL);
    VisFeed *f = feed_with(&k, 0);
    bool ok = true;
    for (int i = 0; i <= 15 * 60; i++) {
        vis_feed_set_time(f, i / 60.0);
        if (i % 60 == 0) Sleep(5);
    }
    CHECK(vis_feed_info(f).opens == 1 && vis_feed_info(f).restarts == 0);
    SetEvent(k.release);
    CHECK(vis_feed_wait(f, 15.0, 2000));
    for (int i = 15 * 60; i < 17 * 60; i++) vis_feed_set_time(f, i / 60.0);
    CHECK(vis_feed_wait(f, 17.0, 2000));
    CHECK(check_window(f, 17.0, -1, &ok) == N && ok);
    CHECK(vis_feed_info(f).opens == 1);
    vis_feed_free(f);
    CHECK(k.opens == k.closes);
    CloseHandle(k.release);
}

TEST(feed_random_seeks) {
    Fake k = { 0, -1, 0 };
    VisFeed *f = feed_with(&k, 0.5);
    for (int j = 0; j < 200; j++) {
        double t = (double)(rnd() % 60000) / 100.0;
        vis_feed_set_time(f, t);
        if (j % 20 == 0) vis_feed_wait(f, t, 2000);
        else Sleep(rnd() % 4);
    }
    VisFeedInfo i = vis_feed_info(f);
    vis_feed_free(f);
    printf("  200 seeks: %d starts asked for, %d opens and %d closes in the feed; the source: %ld opens, %ld closes\n",
           i.restarts, i.opens, i.closes, k.opens, k.closes);
    CHECK(i.opens == i.closes + 1);
    CHECK(k.opens == k.closes);
    CHECK(k.frees == 1);

    /* A new file replaces the old one: the old source is closed and freed. */
    Fake a = { 0, -1, 0 }, b = { 0, -1, 0 };
    f = feed_with(&a, 1.0);
    CHECK(vis_feed_wait(f, 1.0, 2000));
    vis_feed_open(f, fake_source(&b));
    CHECK(vis_feed_wait(f, 1.0, 2000));
    bool ok = true;
    CHECK(check_window(f, 1.0, -1, &ok) == N && ok);
    CHECK(a.opens == a.closes && a.frees == 1);
    VisSource none = { 0 };
    vis_feed_open(f, none);
    for (int j = 0; j < 100 && vis_feed_info(f).state != VIS_FEED_NONE; j++) Sleep(5);
    CHECK(vis_feed_info(f).state == VIS_FEED_NONE);
    CHECK(b.opens == b.closes && b.frees == 1);
    vis_feed_free(f);
}

#endif
int main(void) {
#ifdef _WIN32
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf(g_dir, MAX_PATH, L"%lsconq-vis-%lu", tmp, GetCurrentProcessId());
    fx_remove_tree(g_dir);
    CreateDirectoryW(g_dir, NULL);
#endif

    RUN(fft_impulse_and_sine);
    RUN(bands);
    RUN(smoothing_and_peaks);
    RUN(auto_gain);
    RUN(motion);
    RUN(bass_and_beat);
    RUN(kick_over_a_held_bass);
    RUN(ring);
    RUN(layouts);
    RUN(ascii_cells);
    RUN(vis_clock);
    RUN(cover_colours);
#ifdef _WIN32
    RUN(options);
    RUN(feed_windows_and_seeks);
    RUN(feed_end);
    RUN(feed_long_source);
    RUN(feed_pause);
    RUN(feed_blocked_and_failed);
    RUN(feed_late_source);
    RUN(feed_random_seeks);

    fx_remove_tree(g_dir);
    CHECK(GetFileAttributesW(g_dir) == INVALID_FILE_ATTRIBUTES);
#endif
    return TEST_EXIT();
}
