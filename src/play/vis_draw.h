/* vis_draw.h: the renderers of the visualiser (docs/plans/m4-audio-visualiser.md, sections 2.5 and 2.6).
 *
 * The library conq_vis_draw draws with Bare. It does not read mpv: the player (vis.c) and the tool vis_demo give it
 * one VisFrame for each frame. Call the draw functions inside a Bare container of the size f->size. */
#ifndef CONQUEROR_VIS_DRAW_H
#define CONQUEROR_VIS_DRAW_H

#include <stdbool.h>

#include "bare.h"
#include "vis_dsp.h"
#include "vis_opts.h"

struct VisScript;

typedef struct VisFrame {
    const VisAudio *audio;            /* the analysis of this frame; NULL: silence */
    const float *wide;                /* VIS_WIDE_N samples around the play position (vis_ring); NULL: silence */
    const float *samples;             /* VIS_FFT_N samples around the play position, for a visualiser of the user; NULL: silence */
    struct VisScript *script;         /* the visualiser of the user (vis_script.h, vis_custom.h) */
    const VisOpts *opt;
    BareVec2 size;                    /* logical pixels */
    float scale;                      /* physical pixels for each logical pixel */
    double time;                      /* seconds: the sparkle and the idle animation */
    float dt;                         /* seconds since the last frame */
    bool idle;                        /* the idle animation (a slow made-up spectrum) */
    const VisCoverColours *cover;     /* NULL: no cover */
    BareImage cover_image;            /* 0: no cover picture */
    BareImage face;                   /* the picture of the user for the background (vis_face.h); 0: none */
    bool face_wait;                   /* it loads now: show nothing in its place */
    bool animations;                  /* the system setting for animations */
    const char *title, *artist;       /* the names of the song for the Phonk style; NULL or "": not known */
    double position;                  /* the time in the song (seconds), less than 0: not known */
    double duration;                  /* of the song (seconds), 0: not known */
    bool paused;                      /* mpv does not play: the particles stop (not in the idle animation) */
    bool offline;                     /* fixed frame rate, independent of the speed of the GPU */
} VisFrame;

/* The number of bands that the chosen style needs for this size (vis_analyse). */
int  vis_draw_bands(const VisOpts *opt, BareVec2 size);
/* The ASCII style: rows of characters, and the glow behind them. */
void vis_ascii_draw(const VisFrame *f);
/* The Particles style: particles that move to the camera, a ring, a disc, bloom (vis_particles.c). When a canvas or a
 * shader cannot be made, it draws the ASCII style with no glow. */
void vis_particles_draw(const VisFrame *f);
/* False after the Particles style could not make a canvas or a shader on this device. */
bool vis_particles_available(void);
/* Frees the canvases and the shaders of the Particles style (vis_draw_free calls it). */
void vis_particles_free(void);
/* The Phonk style: the presets of vis_looks.h (vis_phonk.c). The same fallback as the Particles style. */
void vis_phonk_draw(const VisFrame *f);
bool vis_phonk_available(void);
void vis_phonk_swatch(int look, float glow[3], float back[3]);   /* the colours of a preset, 0 to 1 */
int  vis_phonk_place(const VisFrame *f);   /* the background that a picture can replace now (VisPlace) */
int  vis_phonk_look(const VisFrame *f);    /* also resolves the preset for each song */
int  vis_phonk_place_of(int look);
float vis_phonk_zoom(const VisOpts *o);    /* how much larger the picture of a face is (phonk-picture-size) */
void vis_phonk_free(void);
/* False when no font has the glyphs of this character set with one advance (Blocks and Dots). Needs the window. */
bool vis_ascii_chars_available(VisChars chars);
/* Frees the canvases, the textures and the shaders. */
void vis_draw_free(void);

#endif
