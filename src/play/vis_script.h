/* vis_script.h: visualisers that other people make (docs/plans/m34-visualizer-framework.md, docs/visualizer-sdk/README.md).
 *
 * A .cqvis file is Lua. This part runs it in a sandbox and gives the shapes of one frame. It does not draw: vis_custom.c does. No Bare code and no
 * files, so the headless test runs all of it. */
#ifndef CONQUEROR_VIS_SCRIPT_H
#define CONQUEROR_VIS_SCRIPT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vis_dsp.h"

enum {
    VIS_SCRIPT_API = 1,
    VIS_SCRIPT_MAX = 256 * 1024,      /* bytes of a file */
    VIS_SCRIPT_SETTINGS = 16,
    VIS_SCRIPT_CHOICES = 8,
    VIS_SCRIPT_SHAPES = 20000,        /* in one frame */
    VIS_SCRIPT_TEXTS = 32,
    VIS_SCRIPT_BALLS = 4,             /* each has up to VIS_BALL_SIDE x VIS_BALL_SIDE dots, which the graphics card moves (vis_ball.glsl) */
    VIS_BALL_SIDE = 322,
    VIS_SCRIPT_WAVE = 512,            /* values of audio.wave */
    VIS_SCRIPT_VALUES = 2048          /* bytes of all saved settings of one visualiser */
};

typedef enum VisSetKind { VIS_SET_NUMBER, VIS_SET_SWITCH, VIS_SET_CHOICE, VIS_SET_COLOUR } VisSetKind;
typedef struct VisSetting {
    char id[32], label[64];
    VisSetKind kind;
    double min, max, step;
    double def, value;                /* a switch: 0 or 1; a choice: its index; a colour: the index of vis_colour_name */
    uint32_t colour;                  /* the colour of the file, 0xRRGGBBAA ("Default") */
    int nchoices;
    char choices[VIS_SCRIPT_CHOICES][32];
} VisSetting;

/* One shape: five vec4 values, an instance of vis_shape.glsl. All positions are units (the shorter side of the window is 1000). */
typedef enum VisShapeKind { VIS_SHAPE_BOX, VIS_SHAPE_ARC, VIS_SHAPE_QUAD, VIS_SHAPE_SOFT, VIS_SHAPE_PICTURE, VIS_SHAPE_TEXT, VIS_SHAPE_FILL, VIS_SHAPE_BALL } VisShapeKind;
/* ball: a has the centre, the radius at the amount 1 and the amount; b has the phase, the size of a dot, the seed and the dots of one side. */
typedef struct VisShape {
    float a[4];   /* box, picture: the centre, half the size. arc: the centre, the radius, half the width. quad: corners 1 and 2 */
    float b[4];   /* box: the corner radius, the width of the line (0: filled), the cosine and the sine of the turn. arc: the middle angle, half the
                   * sweep. quad: corners 3 and 4 */
    float c1[4];  /* straight RGBA, 0 to 1 */
    float c2[4];  /* the second colour of a gradient */
    float k[4];   /* the kind, 1: add the light, the direction of the gradient (0 none, 1 along x, 2 along y, 3 from the centre), the smooth edges of a quad */
} VisShape;

typedef struct VisText {
    char text[256];
    float size, max_width;            /* units; max_width 0: no limit */
    int align;                        /* -1 left, 0 centre, 1 right */
    int shape;                        /* its VIS_SHAPE_TEXT shape: a has the place, b has the turn */
} VisText;

typedef struct VisScene {
    const VisShape *shapes;
    int nshapes;
    const VisText *texts;
    int ntexts;
    float width, height;              /* units */
    bool trail;                       /* the last picture comes first */
    float keep, zoom, turn, move_x, move_y;   /* keep: the part of the light that stays in this frame. The others are for this frame too */
    float glow;                       /* 0 to 2 */
} VisScene;

/* What one frame needs. */
typedef struct VisScriptIn {
    const VisAudio *audio;            /* NULL: silence */
    const float *samples;             /* VIS_FFT_N samples; NULL: silence */
    float aspect;                     /* width / height of the window */
    double time, position, duration;  /* seconds; position and duration are less than 0 when they are not known */
    float dt;
    bool idle;                        /* a slow made-up sound */
    bool paused, motion, cover;       /* motion: the system setting for animations. cover: there is a picture */
    const char *title, *artist;
    const VisCoverColours *colours;   /* NULL: no cover */
} VisScriptIn;

typedef struct VisScript VisScript;

/* Runs the file (not draw). name is for the messages ("rings.cqvis"). Returns NULL with the reason in error when it cannot be used. */
VisScript *vis_script_new(const char *text, size_t n, const char *name, char *error, size_t cap);
void       vis_script_free(VisScript *s);
const char *vis_script_name(const VisScript *s);
const char *vis_script_author(const VisScript *s);
int         vis_script_bands(const VisScript *s);

int               vis_script_setting_count(const VisScript *s);
const VisSetting *vis_script_setting(const VisScript *s, int i);
/* Keeps the value in the limits of the setting. */
void vis_script_set(VisScript *s, int i, double value);
void vis_script_reset(VisScript *s);
/* All values that are not the default, as "id=value" lines. */
void vis_script_values(const VisScript *s, char *out, size_t cap);
/* Sets the values of such lines. An unknown id or value is ignored. */
void vis_script_set_values(VisScript *s, const char *lines);

/* The colours that a user can choose: 0 is "Default", 1 is "Cover art". NULL after the last one. */
const char *vis_colour_name(int i);
uint32_t    vis_colour_value(int i);

/* One frame. NULL after an error: then the script does not run again, and vis_script_error has the reason. The scene is valid until the next call. */
const VisScene *vis_script_draw(VisScript *s, const VisScriptIn *in);
const char *vis_script_error(const VisScript *s);   /* "" when there is none */

/* For an author, without a window: starts the file and draws some seconds of made-up sound in a wide and a tall window. Writes the result to out.
 * True when there is no error. */
bool vis_script_check(const char *text, size_t n, const char *name, char *out, size_t cap);

#endif
