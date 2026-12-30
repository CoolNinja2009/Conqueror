/* vis_dsp.h: the analysis of the visualiser (docs/plans/m4-audio-visualiser.md, section 2.2).
 *
 * The FFT, the bands, the smoothing, the peaks, the auto gain, the bass, the beat, the layouts, the cell grid of the
 * ASCII style, the cover colours and the clock model. No Bare, no Windows headers: the headless test links it.
 * The FFT and the band logic are a port of ..\Bare\examples\ascii.c (fft, analyse, draw_sound). */
#ifndef CONQUEROR_VIS_DSP_H
#define CONQUEROR_VIS_DSP_H

#include <stdbool.h>
#include <stdint.h>

#include "vis_opts.h"

#define VIS_FFT_N 2048          /* samples in one analysis window */
#define VIS_RATE 44100          /* the sample rate of the feed */
#define VIS_MAX_BANDS 320
#define VIS_MAX_COLS 320
#define VIS_MAX_ROWS 140
#define VIS_LOW_HZ 40.0f
#define VIS_HIGH_HZ 16000.0f

/* ---- spectrum and bands ---------------------------------------------------------------------------------------- */

/* In place, radix 2. n is a power of 2. */
void vis_fft(float *re, float *im, int n);

typedef struct VisSpectrum {
    float win[VIS_FFT_N];         /* the samples times the Hann window */
    float mag[VIS_FFT_N / 2];     /* the magnitude of each bin: a full-scale sine on a bin reads 1.0 */
} VisSpectrum;
/* samples: VIS_FFT_N values from -1 to 1. */
void vis_spectrum(const float *samples, VisSpectrum *s);

/* The edges of band b of nbands (log spaced from 40 Hz to 16 kHz). */
void vis_band_edges(int nbands, int b, float *f0, float *f1);
/* The level of each band in dB (0 dB: a full-scale sine), plus 3 dB for each octave above 1 kHz (minus below). A
 * band that is narrower than one bin reads the windowed spectrum at its centre frequency (between two bins), with the
 * tilt of the stronger of these two bins. A wider band takes the largest bin whose centre is in the band, with the
 * tilt of its centre frequency. nbands: 1 to VIS_MAX_BANDS. */
void vis_band_db(const VisSpectrum *s, int rate, int nbands, float *db_out);

/* ---- the ring of the Phonk style -------------------------------------------------------------------------------- */

#define VIS_WIDE_N 8832         /* samples in the longest window of the ring (0.2 s at 44,100 Hz) */
#define VIS_RING_N 96           /* points of the ring */
#define VIS_RING_WINDOWS 4      /* windows of 0.100, 0.131, 0.151 and 0.200 s, all with the same middle */
/* The magnitude at VIS_RING_N frequencies from lo to hi (Hz, equal steps) for each window. A full-scale sine reads 1.
 * samples: VIS_WIDE_N values at VIS_RATE with the play position in the middle. A short window follows a hit sooner and
 * has wider peaks, so the difference of two windows is a line that is thick on a hit and thin on a held note. */
void vis_ring(const float *samples, float lo, float hi, float out[VIS_RING_WINDOWS][VIS_RING_N]);

/* ---- the analyser ---------------------------------------------------------------------------------------------- */

typedef struct VisAudio {
    float level[VIS_MAX_BANDS];   /* 0 to 1, smoothed */
    float peak[VIS_MAX_BANDS];    /* level <= peak <= 1 */
    int nbands;
    float bass;                   /* 0 to 1 */
    float beat;                   /* 1 at the start of a beat, then it falls */
    bool beat_now;                /* a beat started in this frame */
    float kick;                   /* a hit of the drums or the bass: up in 0.03 s, then down to 0 also when the bass goes on */
    bool kick_now;                /* a hit started in this frame */
    float rms;                    /* of the raw samples */
    float gain_db;                /* the gain in use */
} VisAudio;

typedef struct VisAnalyser {
    float level[VIS_MAX_BANDS], peak[VIS_MAX_BANDS];
    int nbands;
    float ref_db;                 /* auto gain: the reference level */
    bool ref_known;
    float avg_db[VIS_MAX_BANDS];  /* the recent level of each band (dB), for the motion of the bars */
    bool avg_known;
    float bass_env, bass_max;     /* the bass envelope and its slow maximum */
    float energy_prev, flux_avg, since_beat, beat;
    bool energy_known;
    int beats;                    /* beats since the reset */
    float low_max, mid_max;       /* the slow maximum of the two parts of a hit */
    float hit_e[24], hit_t[24];   /* the last energies and their times */
    int hit_n;
    float hit_time, hit_ref, hit_last, hit_since, hit_to, kick;
    bool hit_over;                /* the rise of the last hit ended */
} VisAnalyser;

void vis_analyser_reset(VisAnalyser *a);
/* One frame. samples: VIS_FFT_N values with the play position in the middle (NULL: silence). dt: seconds since the
 * last frame (0 sets the levels at once). opt: sensitivity, ascii_fall and particles_bass. When playing is false the
 * levels fall and the gain, the bass and the beat do not follow the sound. */
void vis_analyse(VisAnalyser *a, const float *samples, int rate, int nbands, float dt, const VisOpts *opt,
                 bool playing, VisAudio *out);

/* ---- layouts --------------------------------------------------------------------------------------------------- */

/* The bass in the middle, the highs to the two edges. ncols 2 to VIS_MAX_COLS. Column 0 and column ncols - 1 are
 * exactly 0, and column i equals column ncols - 1 - i. */
void  vis_layout_symmetric(const float *level, int nbands, float *out, int ncols);
/* One band for each column, the lows on the left. */
void  vis_layout_linear(const float *level, int nbands, float *out, int ncols);
/* The band for an angle in radians. 0 is the top, the angle goes clockwise. The bass is at the top, the highs at the
 * bottom, and the two halves are mirror images. */
float vis_layout_ring(const float *level, int nbands, float angle);
/* The taper of the symmetric layout at u (0 in the middle, 1 at the edges). */
float vis_taper(float u);

/* ---- the cell grid of the ASCII style -------------------------------------------------------------------------- */

typedef struct VisCellsIn {
    const float *level, *peak;    /* the bands (VisAudio); not used when idle */
    int nbands;
    int cols, rows;               /* 2 to VIS_MAX_COLS, 2 to VIS_MAX_ROWS */
    VisLayout layout;
    VisChars chars;
    bool mirror;                  /* no effect in the layout Ring */
    bool peaks;                   /* show the peak marks */
    bool idle;                    /* a slow made-up spectrum */
    float time;                   /* seconds: the sparkle and the idle animation */
} VisCellsIn;

typedef struct VisCell {
    uint32_t ch;                  /* a Unicode code point; ' ' is empty */
    uint8_t shade;                /* 0 dim, 1 middle, 2 bright */
    uint8_t pos;                  /* 0 to 255: the place on the spectrum (for the colour gradient) */
} VisCell;

/* Fills out[rows * cols], row by row. The logic of draw_sound in ascii.c, for the three layouts. */
void vis_ascii_cells(const VisCellsIn *in, VisCell *out);
/* The UTF-8 bytes of a code point (1 to 4). */
int  vis_utf8(uint32_t cp, char *out);

/* ---- cover colours --------------------------------------------------------------------------------------------- */

typedef struct VisCoverColours {
    bool found;                   /* false for a grey picture */
    uint8_t primary[3], secondary[3];
} VisCoverColours;
/* rgba: w * h pixels of 4 bytes. */
void vis_cover_colours(const uint8_t *rgba, int w, int h, VisCoverColours *out);

/* ---- the clock model (decision 4) ------------------------------------------------------------------------------ */

typedef struct VisClock {
    double pos;                   /* the estimate, in seconds */
    double last_read;             /* the last reading of mpv */
    double since;                 /* media seconds since the reading changed */
    bool valid;
} VisClock;
void   vis_clock_jump(VisClock *c, double pos);
/* mpv_pos < 0: no reading in this frame. Returns the estimate. */
double vis_clock_step(VisClock *c, double mpv_pos, bool paused, double speed, double dt);

#endif
