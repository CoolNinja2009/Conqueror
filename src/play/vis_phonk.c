/* vis_phonk.c: the Phonk style of the visualiser (docs/plans/m32-visualiser-phonk.md).
 *
 * The videos of phonk channels come from templates of the app Avee Player. All templates use the same parts with other
 * values. This file has those parts as our own code, and the table LOOKS has the values of each look. No template, no
 * picture and no font of another person is in it: the skulls are a distance field (vis_skull.glsl), and the letters
 * are the lines of GLYPHS.
 *
 * Each frame:
 *   1. The CPU makes the outline: 96 radii from the top to the bottom. The kick is about 30 degrees from the top, so
 *      it makes two ears. The other half is the mirror image. Three older outlines are the echoes.
 *   2. vis_field.glsl gives the distance to the four outlines (a small canvas, the right half only).
 *   3. vis_phonk.glsl draws all parts into an RGBA16F canvas.
 *   4. vis_zoom.glsl blurs to the centre on a kick.
 *   5. The bloom and the last pass are those of the Particles style.
 * vis_skull.glsl runs only when the size or the kind of the background changes. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bare.h"
#include "vis_draw.h"
#include "vis_shaders.h"

#define PI_F 3.14159265f
#define N 96                 /* the radii of the half outline */
#define PAST 32              /* the older outlines that are kept */
#define PAST_DT (1.0f / 120.0f)
#define MAX_W 2560
#define MAX_H 1440
#define GLYPH_PX 64          /* one character in the glyph canvas; 8 columns, 5 rows */
#define EMBLEM_PX 320
#define RING_CHARS 56

static float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
static float smoothstepf(float a, float b, float x) {
    x = clamp01((x - a) / (b - a));
    return x * x * (3 - 2 * x);
}

/* std140: vec4 values only. */
/* The drawing of the face (vis_skull.glsl): the closed shapes, then the lines of ink. The points are x from the middle
 * and y down, in 1/860 of the height. */
enum { FACE_SHAPES = 24, FACE_POINTS = 144 };
static const struct { int count; float width, strength; } FACE_SHAPE[FACE_SHAPES] = {
    { 12, 0, 0 },   /* head */
    { 10, 0, 0 },   /* hollow of the eye */
    { 6, 0, 0 },   /* eye */
    { 7, 0, 0 },   /* nose */
    { 10, 0, 0 },   /* lip */
    { 10, 0, 0 },   /* mouth */
    { 5, 0, 0 },   /* chin */
    { 14, 0, 0 },   /* edge of the hood */
    { 18, 0, 0 },   /* light part of the hood */
    { 5, 4.5f, 0.95f },   /* ink */
    { 4, 3.2f, 0.8f },   /* ink */
    { 4, 9, 0.3f },   /* ink */
    { 3, 3, 0.65f },   /* ink */
    { 3, 7, 0.3f },   /* ink */
    { 3, 4, 0.8f },   /* ink */
    { 3, 3.6f, 0.8f },   /* ink */
    { 3, 3.4f, 0.8f },   /* ink */
    { 3, 3.2f, 0.75f },   /* ink */
    { 3, 3, 0.7f },   /* ink */
    { 3, 2.4f, 0.6f },   /* ink */
    { 3, 3, 0.7f },   /* ink */
    { 3, 3, 0.5f },   /* ink */
    { 3, 6.5f, 1 },   /* nostril */
    { 5, 2.4f, 0.35f },   /* crack */
};
static const float FACE_POINT[FACE_POINTS][2] = {
    { -60, 168 }, { 30, 168 }, { 60, 182 }, { 134, 187 }, { 214, 218 }, { 262, 300 }, { 270, 420 }, { 263, 536 }, { 246, 655 },
    { 192, 766 }, { 120, 850 }, { -60, 887 }, { 38, 250 }, { 52, 206 }, { 134, 204 }, { 200, 228 }, { 244, 290 }, { 230, 342 },
    { 165, 364 }, { 98, 354 }, { 56, 330 }, { 42, 292 }, { 100, 315 }, { 116, 292 }, { 148, 292 }, { 166, 315 }, { 148, 338 },
    { 116, 338 }, { -20, 406 }, { 26, 407 }, { 42, 426 }, { 55, 456 }, { 36, 476 }, { 14, 494 }, { -14, 494 }, { -30, 612 },
    { 60, 602 }, { 140, 566 }, { 212, 534 }, { 250, 508 }, { 262, 530 }, { 236, 606 }, { 208, 652 }, { 124, 728 }, { -30, 753 },
    { -30, 622 }, { 60, 612 }, { 144, 576 }, { 214, 546 }, { 246, 522 }, { 254, 538 }, { 230, 604 }, { 203, 646 }, { 120, 719 },
    { -30, 744 }, { -30, 790 }, { 36, 789 }, { 62, 782 }, { 42, 797 }, { -30, 799 }, { -30, 160 }, { 0, 168 }, { 18, 152 },
    { 44, 176 }, { 134, 180 }, { 218, 212 }, { 274, 300 }, { 284, 420 }, { 288, 560 }, { 276, 760 }, { 262, 1000 }, { 1100, 1000 },
    { 1100, -300 }, { -30, -300 }, { -30, 150 }, { 0, 158 }, { 34, 122 }, { 60, 98 }, { 84, 84 }, { 112, 98 }, { 136, 124 },
    { 168, 146 }, { 212, 172 }, { 264, 224 }, { 298, 290 }, { 316, 420 }, { 328, 560 }, { 326, 760 }, { 316, 1000 }, { 1100, 1000 },
    { 1100, -300 }, { -30, -300 }, { 268, 470 }, { 256, 590 }, { 214, 690 }, { 150, 752 }, { 98, 776 }, { 240, 652 }, { 204, 716 },
    { 150, 780 }, { 110, 800 }, { 262, 384 }, { 222, 410 }, { 196, 446 }, { 190, 490 }, { 120, 376 }, { 168, 392 }, { 206, 420 },
    { 150, 470 }, { 186, 500 }, { 232, 512 }, { 36, 214 }, { 24, 208 }, { 12, 226 }, { 38, 238 }, { 24, 234 }, { 9, 252 },
    { 38, 262 }, { 24, 258 }, { 10, 276 }, { 42, 286 }, { 28, 284 }, { 12, 300 }, { 48, 308 }, { 32, 308 }, { 18, 324 },
    { 112, 372 }, { 150, 384 }, { 200, 374 }, { 230, 560 }, { 180, 590 }, { 150, 600 }, { 130, -30 }, { 104, 20 }, { 88, 78 },
    { 17, 452 }, { 24, 424 }, { 42, 454 }, { 196, 356 }, { 214, 392 }, { 236, 444 }, { 258, 500 }, { 262, 540 }, { 0, 0 },
};

typedef struct SkullParams { float view[4]; float shape[FACE_SHAPES][4], box[FACE_SHAPES][4], points[FACE_POINTS / 2][4]; } SkullParams;
typedef struct FieldParams { float ext[4], rad[N][4]; } FieldParams;
typedef struct PhonkParams {
    float view[4], cam[4], env[4], glow[4], core[4], back[4], mix1[4], mix2[4], centre[4], crop[4], field[4], timer[4];
    float extra[4], back2[4], caption[4], digits[8], title[24], ring[64];
} PhonkParams;
typedef struct ZoomParams { float info[4], size[4], move[4]; } ZoomParams;
typedef struct BloomParams { float info[4]; } BloomParams;
typedef struct BlurParams { float dir[4]; } BlurParams;
typedef struct PostParams { float k[4], size[4]; } PostParams;

/* ---- the looks ------------------------------------------------------------------------------------------------- */

/* The backgrounds. The numbers are also in vis_phonk.glsl and vis_skull.glsl. */
typedef enum Back {
    BACK_SKULLS, BACK_COVER, BACK_FACE, BACK_NONE,
    BACK_WARRIOR,   /* a dark figure in front of a light */
    BACK_EYE,       /* one large eye */
    BACK_HAZE,      /* a column of light */
    BACK_NEBULA,    /* clouds of two colours and stars */
    BACK_STARE,     /* two eyes in the dark */
    BACK_BONES,     /* a pile of large skulls */
    BACK_KING       /* one large skull */
} Back;

/* The pictures in the disc. */
typedef enum Disc { DISC_NONE, DISC_ARCS, DISC_CLAWS, DISC_MEDALS, DISC_THORNS, DISC_SWIRL, DISC_RINGS } Disc;

/* How the sound moves the outline: up to four peaks on each side. u is 0 at the top and 1 at the bottom. */
typedef struct Shape {
    struct { float u, width, gain; } peak[4];
    float base;     /* how much the spectrum moves the rest of the outline */
    float gap;      /* the width of the dip at the top, 0 for none */
    float low;      /* how far the shape goes below the disc: the song time goes down */
    float swell;                    /* the whole shape grows by this on a kick */
} Shape;

typedef enum ShapeId {
    SHAPE_CAT, SHAPE_BUNNY, SHAPE_HORN, SHAPE_BAT, SHAPE_BULL, SHAPE_STAR, SHAPE_DEMON, SHAPE_FLIP, SHAPE_PLANET, SHAPE_CROWN,
    SHAPE_DIAMOND, SHAPE_RING, SHAPE_HEART, SHAPE_COUNT
} ShapeId;

static const Shape SHAPES[SHAPE_COUNT] = {
    [SHAPE_CAT]     = { { { 0.165f, 0.085f, 1.00f } }, 0.50f, 0.13f, 0 },
    [SHAPE_BUNNY]   = { { { 0.095f, 0.044f, 1.25f } }, 0.38f, 0.075f, 0 },
    [SHAPE_HORN]    = { { { 0.000f, 0.050f, 1.20f } }, 0.40f, 0, 0 },
    [SHAPE_BAT]     = { { { 0.330f, 0.075f, 1.15f }, { 0.13f, 0.035f, 0.30f } }, 0.30f, 0.10f, 0 },
    [SHAPE_BULL]    = { { { 0.240f, 0.050f, 1.15f } }, 0.38f, 0.10f, 0 },
    [SHAPE_STAR]    = { { { 0.000f, 0.045f, 0.62f }, { 0.27f, 0.05f, 0.85f }, { 0.54f, 0.05f, 0.62f }, { 0.80f, 0.05f, 0.62f } }, 0.20f, 0, 0.5f },
    [SHAPE_DEMON]   = { { { 0.150f, 0.050f, 1.05f }, { 0.46f, 0.04f, 0.35f }, { 0.86f, 0.05f, 0.62f } }, 0.28f, 0.12f, 0.6f },
    [SHAPE_FLIP]    = { { { 0.855f, 0.070f, 0.85f } }, 0.34f, 0, 0.8f },
    [SHAPE_PLANET]  = { { { 0.500f, 0.060f, 1.00f } }, 0.22f, 0, 0 },
    [SHAPE_CROWN]   = { { { 0.000f, 0.030f, 0.80f }, { 0.115f, 0.030f, 1.00f }, { 0.23f, 0.030f, 0.70f } }, 0.34f, 0, 0 },
    [SHAPE_DIAMOND] = { { { 0.000f, 0.065f, 0.90f }, { 0.50f, 0.06f, 0.75f }, { 1.00f, 0.065f, 0.62f } }, 0.18f, 0, 0.5f },
    [SHAPE_HEART]   = { { { 0.252f, 0.100f, 0.90f } }, 0.10f, 0.15f, 0, 0.45f },
    [SHAPE_RING]    = { { { 0, 0, 0 } }, 0.60f, 0.10f, 0 },
};

typedef struct Look {
    float glow[3], core[3], back[3];
    float back2[3];                 /* the second colour of the nebula, and of the light in an eye */
    Back kind;
    ShapeId shape;
    Disc disc;
    float amp;                      /* how far the kick moves the outline (units) */
    float line;                     /* the half width of the outline (units) */
    float glow_k;
    float smoke, liquid;
    float echo, echo_w;             /* the strength and the width of the echoes */
    float echo_gap;                 /* seconds between two echoes */
    float sparks, dust, text, inner;
    float stars;                    /* the throwing stars at the sides */
    float dim;                      /* 1: dark letters with a light that runs over them, and no outline in a quiet part */
    float caption;                  /* the title below the disc */
    float punch;                    /* the zoom of the camera on a kick */
    float blur;                     /* the zoom blur on a kick */
    float dark, light;              /* the light of the room in a quiet part and on a kick */
    float bloom;
} Look;

#define TONE(r, g, b, cr, cg, cb) .glow = { r, g, b }, .core = { cr, cg, cb }, .back = { (r) * 0.90f, (g) * 0.90f, (b) * 0.90f }
#define GOLD    TONE(1.00f, 0.78f, 0.05f, 1.00f, 0.95f, 0.55f)
#define GREEN   TONE(0.06f, 1.00f, 0.10f, 0.75f, 1.00f, 0.70f)
#define WHITE   TONE(0.80f, 0.84f, 0.82f, 1.00f, 1.00f, 1.00f)
#define RED     TONE(1.00f, 0.05f, 0.10f, 1.00f, 0.62f, 0.60f)
#define BLUE    TONE(0.08f, 0.22f, 1.00f, 0.66f, 0.78f, 1.00f)
#define VIOLET  TONE(0.42f, 0.12f, 1.00f, 0.86f, 0.74f, 1.00f)
#define MAGENTA TONE(1.00f, 0.05f, 0.85f, 1.00f, 0.74f, 0.98f)
#define CYAN    TONE(0.05f, 0.85f, 0.90f, 0.72f, 1.00f, 1.00f)
#define ORANGE  TONE(1.00f, 0.40f, 0.05f, 1.00f, 0.84f, 0.60f)
#define LIME    TONE(0.55f, 1.00f, 0.02f, 0.92f, 1.00f, 0.60f)
#define CREAM   TONE(1.00f, 0.74f, 0.36f, 1.00f, 0.95f, 0.82f)

/* What the videos have in common. A preset starts from one of these, and the later values of its row replace them. */
#define FLUID  .amp = 1.35f, .line = 0.012f, .glow_k = 1.0f, .smoke = 0.95f, .liquid = 1.0f, .echo = 0.75f, .echo_w = 0.020f, .echo_gap = 0.040f, \
               .sparks = 0.55f, .punch = 0.40f, .blur = 0.16f, .dark = 0.10f, .light = 0.75f, .bloom = 1.0f
#define FLOOD  .amp = 1.55f, .line = 0.028f, .glow_k = 1.9f, .smoke = 1.0f, .liquid = 0.9f, .echo = 0.85f, .echo_w = 0.045f, .echo_gap = 0.045f, \
               .sparks = 0.40f, .punch = 0.55f, .blur = 0.36f, .dark = 0.12f, .light = 1.05f, .bloom = 1.6f
#define SHARP  .amp = 1.60f, .line = 0.032f, .glow_k = 1.1f, .echo = 1.0f, .echo_w = 0.028f, .echo_gap = 0.050f, \
               .sparks = 1.6f, .punch = 0.34f, .blur = 0.08f, .dark = 0.14f, .light = 0.80f, .bloom = 0.8f
#define CALM   .shape = SHAPE_RING, .amp = 0.40f, .line = 0.010f, .glow_k = 0.8f, .smoke = 1.1f, .liquid = 1.0f, .echo = 0.20f, .echo_w = 0.018f, \
               .echo_gap = 0.050f, .sparks = 0.35f, .punch = 0.32f, .blur = 0.09f, .dark = 0.16f, .light = 1.20f, .bloom = 1.0f
#define STAGE  .amp = 1.15f, .line = 0.018f, .glow_k = 0.8f, .echo = 0.55f, .echo_w = 0.028f, .echo_gap = 0.045f, \
               .sparks = 0.45f, .dust = 0.6f, .punch = 0.28f, .blur = 0.12f, .dark = 0.24f, .light = 1.00f, .bloom = 0.8f

#ifdef __clang__
#pragma clang diagnostic ignored "-Winitializer-overrides"
#endif

static const Look LOOKS[] = {
    [VIS_PHONK_LIQUID]    = { GOLD, FLUID, .kind = BACK_SKULLS },
    [VIS_PHONK_HYPER]     = { GREEN, FLOOD, .kind = BACK_SKULLS },
    [VIS_PHONK_NEON]      = { .glow = { 1.00f, 0.10f, 0.20f }, .core = { 1, 1, 1 }, .back = { 0.85f, 0.10f, 0.14f }, SHARP, .kind = BACK_SKULLS,
                              .amp = 1.75f, .smoke = 0.3f },
    [VIS_PHONK_GRIN]      = { .glow = { 0.18f, 1.00f, 0.12f }, .core = { 0.80f, 1.00f, 0.30f }, .back = { 1.00f, 0.02f, 0.03f }, STAGE,
                              .kind = BACK_FACE, .shape = SHAPE_HEART, .disc = DISC_RINGS, .dim = 1, .amp = 1.0f, .line = 0.088f, .liquid = 0, .echo = 0.25f, .dust = 0, .sparks = 0.35f,
                              .punch = 0.11f, .blur = 0.20f, .dark = 0.08f, .light = 1.0f, .bloom = 1.1f },
    [VIS_PHONK_TEXT]      = { .glow = { 0.95f, 0.95f, 1.00f }, .core = { 1, 1, 1 }, .back = { 1, 1, 1 }, STAGE, .kind = BACK_COVER, .text = 1,
                              .sparks = 0.9f, .dark = 0.10f, .blur = 0.20f },
    [VIS_PHONK_HALO]      = { RED, CALM, .kind = BACK_NONE, .liquid = 0.45f },
    [VIS_PHONK_CHROME]    = { .glow = { 1.00f, 0.52f, 0.22f }, .core = { 1.00f, 0.94f, 0.86f }, .back = { 0.80f, 0.42f, 0.20f }, STAGE,
                              .kind = BACK_SKULLS, .disc = DISC_ARCS, .amp = 1.45f, .line = 0.055f, .glow_k = 1.4f, .dust = 0, .bloom = 1.2f, .light = 0.8f },

    /* the shapes */
    [VIS_PHONK_BUNNY]     = { GOLD, FLUID, .kind = BACK_SKULLS, .shape = SHAPE_BUNNY },
    [VIS_PHONK_GHOST]     = { WHITE, FLOOD, .kind = BACK_SKULLS, .shape = SHAPE_BUNNY },
    [VIS_PHONK_FROST]     = { WHITE, FLUID, .kind = BACK_NONE },
    [VIS_PHONK_HORN]      = { CYAN, FLUID, .kind = BACK_KING, .shape = SHAPE_HORN },
    [VIS_PHONK_BAT]       = { BLUE, FLUID, .kind = BACK_KING, .shape = SHAPE_BAT },
    [VIS_PHONK_STAR]      = { WHITE, FLUID, .kind = BACK_SKULLS, .shape = SHAPE_STAR },
    [VIS_PHONK_BULL]      = { VIOLET, FLUID, .kind = BACK_SKULLS, .shape = SHAPE_BULL },
    [VIS_PHONK_DEMON]     = { RED, FLUID, .kind = BACK_KING, .shape = SHAPE_DEMON },
    [VIS_PHONK_FLIP]      = { VIOLET, FLUID, .kind = BACK_NONE, .shape = SHAPE_FLIP },
    [VIS_PHONK_PLANET]    = { WHITE, CALM, .kind = BACK_NEBULA, .back2 = { 0.20f, 0.25f, 0.35f }, .shape = SHAPE_PLANET, .amp = 1.0f },
    [VIS_PHONK_CROWN]     = { MAGENTA, FLUID, .kind = BACK_SKULLS, .shape = SHAPE_CROWN },
    [VIS_PHONK_DIAMOND]   = { VIOLET, FLUID, .kind = BACK_NONE, .shape = SHAPE_DIAMOND },

    /* the warrior */
    [VIS_PHONK_SHADOW]    = { WHITE, STAGE, .kind = BACK_WARRIOR, .back2 = { 1.0f, 0.03f, 0.05f }, .disc = DISC_MEDALS, .stars = 1 },
    [VIS_PHONK_RONIN]     = { GOLD, STAGE, .kind = BACK_WARRIOR, .back2 = { 1.0f, 0.95f, 0.6f }, .disc = DISC_MEDALS, .stars = 1, .shape = SHAPE_BUNNY },
    [VIS_PHONK_INFERNO]   = { RED, STAGE, .kind = BACK_WARRIOR, .back2 = { 1.0f, 0.7f, 0.3f }, .disc = DISC_MEDALS, .stars = 1, .smoke = 0.6f, .glow_k = 1.3f },
    [VIS_PHONK_SPIRIT]    = { GREEN, STAGE, .kind = BACK_WARRIOR, .back2 = { 0.8f, 1.0f, 0.8f }, .disc = DISC_MEDALS, .stars = 1, .shape = SHAPE_DEMON,
                              .liquid = 0.8f },

    /* the eyes */
    [VIS_PHONK_IRIS]      = { VIOLET, STAGE, .kind = BACK_EYE, .back = { 0.72f, 0.10f, 1.0f }, .back2 = { 1.0f, 0.35f, 1.0f }, .text = 1, .dust = 1.2f },
    [VIS_PHONK_WATCHER]   = { CYAN, STAGE, .kind = BACK_EYE, .back = { 0.10f, 0.30f, 1.0f }, .back2 = { 0.10f, 1.0f, 0.40f }, .disc = DISC_CLAWS, .dust = 1.2f },
    [VIS_PHONK_STARE]     = { BLUE, STAGE, .kind = BACK_STARE, .back2 = { 0.15f, 0.75f, 1.0f }, .text = 1, .dust = 1.0f },

    /* the face in other colours */
    [VIS_PHONK_BLUEGRIN]  = { .glow = { 0.10f, 0.50f, 1.0f }, .core = { 0.70f, 0.92f, 1.0f }, .back = { 0.04f, 0.24f, 1.0f }, STAGE, .kind = BACK_FACE,
                              .disc = DISC_CLAWS, .dust = 0 },
    [VIS_PHONK_TOXICGRIN] = { GREEN, FLOOD, .kind = BACK_FACE, .shape = SHAPE_BUNNY, .smoke = 0, .liquid = 0.6f, .inner = 1, .disc = DISC_CLAWS, .blur = 0.18f },
    [VIS_PHONK_DEEPGRIN]  = { CYAN, SHARP, .kind = BACK_FACE, .back = { 0.02f, 0.42f, 0.42f }, .shape = SHAPE_DIAMOND, .amp = 0.8f, .line = 0.014f, .sparks = 0.4f,
                              .liquid = 0.7f, .inner = 1 },
    [VIS_PHONK_REDGRIN]   = { RED, STAGE, .kind = BACK_FACE, .shape = SHAPE_BULL, .disc = DISC_SWIRL, .dust = 0.8f, .line = 0.030f },

    /* the ring of thorns */
    [VIS_PHONK_THORNS]    = { ORANGE, STAGE, .kind = BACK_BONES, .disc = DISC_THORNS, .caption = 1, .line = 0.036f, .glow_k = 1.3f, .dust = 0.3f, .dark = 0.18f, .light = 0.8f },
    [VIS_PHONK_POISON]    = { LIME, STAGE, .kind = BACK_BONES, .disc = DISC_THORNS, .shape = SHAPE_RING, .caption = 1, .amp = 0.5f, .line = 0.036f, .glow_k = 1.3f, .dust = 0.3f },
    [VIS_PHONK_ICE]       = { BLUE, STAGE, .kind = BACK_BONES, .disc = DISC_THORNS, .shape = SHAPE_CROWN, .caption = 1, .line = 0.036f, .glow_k = 1.3f, .dust = 0.5f },
    [VIS_PHONK_ROSE]      = { MAGENTA, STAGE, .kind = BACK_BONES, .disc = DISC_THORNS, .shape = SHAPE_BUNNY, .caption = 1, .line = 0.036f, .glow_k = 1.3f, .dust = 0.3f },

    /* the column of light */
    [VIS_PHONK_VELVET]    = { CREAM, STAGE, .kind = BACK_HAZE, .disc = DISC_SWIRL, .shape = SHAPE_BUNNY, .caption = 1, .line = 0.040f, .dust = 1.0f, .sparks = 0.1f },
    [VIS_PHONK_FLARE]     = { CREAM, STAGE, .kind = BACK_HAZE, .disc = DISC_CLAWS, .shape = SHAPE_BULL, .line = 0.050f, .glow_k = 1.5f, .amp = 1.5f, .dust = 0.8f },
    [VIS_PHONK_LEAF]      = { GREEN, STAGE, .kind = BACK_HAZE, .disc = DISC_CLAWS, .caption = 1, .dust = 1.6f, .sparks = 0, .light = 0.6f },

    /* white lines and paper */
    [VIS_PHONK_CONFETTI]  = { GOLD, SHARP, .core = { 1, 1, 1 }, .kind = BACK_SKULLS, .shape = SHAPE_BUNNY, .smoke = 0.5f, .sparks = 2.0f },
    [VIS_PHONK_STORM]     = { WHITE, SHARP, .kind = BACK_SKULLS, .shape = SHAPE_STAR, .sparks = 2.4f },
    [VIS_PHONK_CANDY]     = { MAGENTA, SHARP, .core = { 1, 1, 1 }, .kind = BACK_BONES, .shape = SHAPE_BULL, .smoke = 0.5f, .light = 1.0f },
    [VIS_PHONK_AMETHYST]  = { VIOLET, SHARP, .core = { 1, 1, 1 }, .kind = BACK_NONE, .smoke = 0.4f, .sparks = 1.8f },

    /* two colours */
    [VIS_PHONK_NEBULA]    = { WHITE, STAGE, .kind = BACK_NEBULA, .back = { 1.0f, 0.03f, 0.10f }, .back2 = { 0.03f, 0.10f, 1.0f }, .text = 1, .shape = SHAPE_BUNNY, .dust = 1.0f },
    [VIS_PHONK_AURORA]    = { WHITE, STAGE, .kind = BACK_NEBULA, .back = { 0.02f, 0.90f, 0.20f }, .back2 = { 1.0f, 0.03f, 0.05f }, .text = 1, .shape = SHAPE_PLANET, .dust = 1.0f },
    [VIS_PHONK_GALAXY]    = { MAGENTA, STAGE, .kind = BACK_NEBULA, .back = { 0.85f, 0.05f, 0.90f }, .back2 = { 0.20f, 0.05f, 1.0f }, .text = 1, .shape = SHAPE_BAT, .dust = 1.4f },

    /* a quiet ring */
    [VIS_PHONK_EMBER]     = { ORANGE, CALM, .kind = BACK_SKULLS, .sparks = 0.9f },
    [VIS_PHONK_EMERALD]   = { GREEN, CALM, .kind = BACK_NONE, .smoke = 0, .line = 0.034f, .glow_k = 1.6f, .amp = 0.7f },
    [VIS_PHONK_OCEAN]     = { BLUE, CALM, .kind = BACK_STARE, .back2 = { 0.1f, 0.9f, 1.0f }, .smoke = 1.3f },

    [VIS_PHONK_LIME]      = { LIME, FLOOD, .kind = BACK_SKULLS, .shape = SHAPE_CAT },
    [VIS_PHONK_KING]      = { WHITE, STAGE, .kind = BACK_KING, .disc = DISC_ARCS, .dust = 1.4f, .line = 0.030f },
    [VIS_PHONK_TIGER]     = { ORANGE, FLOOD, .kind = BACK_KING, .shape = SHAPE_BAT },
    [VIS_PHONK_RAGE]      = { RED, FLOOD, .kind = BACK_SKULLS, .shape = SHAPE_CROWN },
    [VIS_PHONK_VOID]      = { VIOLET, FLOOD, .kind = BACK_NONE, .shape = SHAPE_HORN, .smoke = 1.3f },
};
#define NLOOKS ((int)(sizeof LOOKS / sizeof LOOKS[0]))
_Static_assert(sizeof LOOKS / sizeof LOOKS[0] == VIS_PHONK_COUNT, "LOOKS has a row for each preset");

/* The colours of a preset, for the picker in the tab. */
void vis_phonk_swatch(int look, float glow[3], float back[3]) {
    const Look *k = &LOOKS[look >= 0 && look < NLOOKS ? look : 0];
    memcpy(glow, k->glow, sizeof k->glow);
    memcpy(back, k->back, sizeof k->back);
}

/* With "a different preset for each song", the preset comes from the names of the song, so a song keeps its preset. */
static int look_of(const VisFrame *f) {
    int look = (int)f->opt->phonk_look;
    if (f->opt->phonk_change && ((f->title && *f->title) || (f->artist && *f->artist))) {
        uint32_t x = 2166136261u;
        for (const char *s = f->title; s && *s; s++) x = (x ^ (unsigned char)*s) * 16777619u;
        for (const char *s = f->artist; s && *s; s++) x = (x ^ (unsigned char)*s) * 16777619u;
        x ^= x >> 15;
        look = (int)(x % (uint32_t)NLOOKS);
    }
    return look >= 0 && look < NLOOKS ? look : 0;
}

/* ---- the state ------------------------------------------------------------------------------------------------- */

static struct {
    BareShader skull, field, phonk, zoom, bloom, blur, post;
    bool failed;
    BareImage back, dist, scene, blurred, half_a, half_b, quarter_a, quarter_b, out;
    int w, h, back_kind;       /* back_kind: the background in the canvas plus 1; 0: none */
    BareImage glyphs, emblem;
    char letters[8];           /* the letters in the emblem canvas */

    bool started;
    float past[PAST][N];       /* the older outlines, one for each PAST_DT */
    int past_at;
    double past_time;
    float ear, punch, room, dark, travel;
    float roll, roll_v, tilt_x, tilt_vx, tilt_y, tilt_vy, shift[2], shift_v[2];
    int beats;
    double beat_at[4];         /* the last four beats: the guard against fast flashes */
    uint32_t frame;

    float quality;             /* the size of the canvases against the window: 1, less on a slow graphics card */
    float frame_time, before;  /* the usual time of a frame now, and before the last change of quality */
    double judged;             /* seconds of play since the last change */
    bool settled;              /* a smaller picture did not help: no more changes */
} R;

static void free_canvases(void) {
    BareImage *all[] = { &R.back, &R.dist, &R.scene, &R.blurred, &R.half_a, &R.half_b, &R.quarter_a, &R.quarter_b, &R.out };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        if (*all[i]) bare_image_free(*all[i]);
        *all[i] = 0;
    }
    R.w = R.h = R.back_kind = 0;
}

static bool make_shaders(void) {
    if (R.post) return true;
    R.skull = bare_shader(&vis_skull_shader);
    R.field = bare_shader(&vis_field_shader);
    R.phonk = bare_shader(&vis_phonk_shader);
    R.zoom = bare_shader(&vis_zoom_shader);
    R.bloom = bare_shader(&vis_bloom_shader);
    R.blur = bare_shader(&vis_blur_shader);
    R.post = bare_shader(&vis_post_shader);
    return R.skull && R.field && R.phonk && R.zoom && R.bloom && R.blur && R.post;
}

static bool make_canvases(int w, int h) {
    if (w == R.w && h == R.h && R.out) return true;
    free_canvases();
    int hw = (w + 1) / 2, hh = (h + 1) / 2, qw = (w + 3) / 4, qh = (h + 3) / 4;
    R.back = bare_canvas(.width = w, .height = h);
    R.dist = bare_canvas(.width = 256, .height = 288, .format = BARE_RGBA16F);
    R.scene = bare_canvas(.width = w, .height = h, .format = BARE_RGBA16F);
    R.blurred = bare_canvas(.width = w, .height = h, .format = BARE_RGBA16F);
    R.half_a = bare_canvas(.width = hw, .height = hh, .format = BARE_RGBA16F);
    R.half_b = bare_canvas(.width = hw, .height = hh, .format = BARE_RGBA16F);
    R.quarter_a = bare_canvas(.width = qw, .height = qh, .format = BARE_RGBA16F);
    R.quarter_b = bare_canvas(.width = qw, .height = qh, .format = BARE_RGBA16F);
    R.out = bare_canvas(.width = w, .height = h);
    if (!R.back || !R.dist || !R.scene || !R.blurred || !R.half_a || !R.half_b || !R.quarter_a || !R.quarter_b || !R.out) {
        free_canvases();
        return false;
    }
    R.w = w, R.h = h;
    return true;
}

static void free_all(void) {
    free_canvases();
    BareShader *all[] = { &R.skull, &R.field, &R.phonk, &R.zoom, &R.bloom, &R.blur, &R.post };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        if (*all[i]) bare_shader_free(*all[i]);
        *all[i] = 0;
    }
    if (R.glyphs) bare_image_free(R.glyphs);
    if (R.emblem) bare_image_free(R.emblem);
    R.glyphs = R.emblem = 0;
}

bool vis_phonk_available(void) { return !R.failed; }

void vis_phonk_free(void) {
    free_all();
    memset(&R, 0, sizeof R);
}

/* ---- the letters ----------------------------------------------------------------------------------------------- */

/* The lines of each character on a grid of 4 by 6: two digits (x, y) for a point, a space between two lines. The order
 * is A to Z, 0 to 9, colon, dot (a separator). */
static const char *const GLYPHS[] = {
    "0602204246 0444", "00063645443303 0030414233", "4130100105163645", "00063645413000", "40000646 0333", "400006 0333",
    "41301001051636454323", "0006 4046 0343", "2026", "4045361605", "0006 400346", "000646", "0600234046", "06004640",
    "103041453616050110", "06003041423303", "103041453616050110 2446", "06003041423303 2346", "413010010213334445361605",
    "0040 2026", "000516364540", "002640", "0006234640", "0046 0640", "002340 2326", "00400646",
    "103041453616050110 0541", "112026", "01103041420646", "004023334445361605", "300444 3236", "400002324345361605",
    "4130100105163645443303", "004016", "103041423313020110 1304051636454433", "0516364541301001021343", "2122 2425", "2323",
};
#define GLYPH_COLON 36
#define GLYPH_DOT 37

static int glyph_index(unsigned char c) {
    if (c >= 'a' && c <= 'z') return c - 'a';
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= '0' && c <= '9') return 26 + c - '0';
    return -1;
}

typedef struct Seg { float ax, ay, bx, by; } Seg;

/* The lines of a character in the rectangle x, y, w, h. Returns the new count. */
static int glyph_lines(int g, float x, float y, float w, float h, Seg *out, int n, int cap) {
    float px = 0, py = 0;
    bool pen = false;
    for (const char *s = GLYPHS[g]; *s;) {
        if (*s == ' ') { pen = false; s++; continue; }
        float qx = x + w * (float)(s[0] - '0') / 4.0f, qy = y + h * (float)(s[1] - '0') / 6.0f;
        if (pen && n < cap) out[n++] = (Seg){ px, py, qx, qy };
        px = qx, py = qy, pen = true;
        s += 2;
    }
    return n;
}

static float seg_distance(const Seg *s, int n, float x, float y) {
    float best = 1e9f;
    for (int i = 0; i < n; i++) {
        float dx = s[i].bx - s[i].ax, dy = s[i].by - s[i].ay, qx = x - s[i].ax, qy = y - s[i].ay;
        float l = dx * dx + dy * dy, k = l > 0 ? clamp01((qx * dx + qy * dy) / l) : 0;
        qx -= dx * k, qy -= dy * k;
        best = fminf(best, qx * qx + qy * qy);
    }
    return sqrtf(best);
}

/* A distance as a byte: 0.5 is the edge, more is inside. range: the distance from 0 to 1. */
static void put_distance(uint8_t *px, float d, float range) {
    float v = clamp01(0.5f - d / range);
    px[0] = px[1] = px[2] = (uint8_t)(v * 255.0f + 0.5f);
    px[3] = 255;
}

static BareImage make_glyphs(void) {
    const int w = GLYPH_PX * 8, h = GLYPH_PX * 5;
    uint8_t *px = malloc((size_t)w * (size_t)h * 4);
    if (!px) return 0;
    for (int g = 0; g < 40; g++) {
        Seg s[16];
        int n = g < (int)(sizeof GLYPHS / sizeof GLYPHS[0]) ? glyph_lines(g, 0.24f, 0.16f, 0.52f, 0.68f, s, 0, 16) : 0;
        for (int y = 0; y < GLYPH_PX; y++)
            for (int x = 0; x < GLYPH_PX; x++) {
                float d = n ? seg_distance(s, n, ((float)x + 0.5f) / GLYPH_PX, ((float)y + 0.5f) / GLYPH_PX) - 0.068f : 1;
                put_distance(px + 4 * ((g / 8 * GLYPH_PX + y) * w + g % 8 * GLYPH_PX + x), d, 0.5f);
            }
    }
    BareImage image = bare_image_from_pixels(w, h, px);
    free(px);
    return image;
}

/* The first letters of up to two words of the artist, else of the title. "CQ" when there is no Latin letter. */
static void initials(const VisFrame *f, char out[8]) {
    const char *names[2] = { f->artist, f->title };
    int n = 0;
    for (int k = 0; k < 2 && n == 0; k++) {
        bool word = true;
        for (const char *s = names[k]; s && *s && n < 2; s++) {
            int g = glyph_index((unsigned char)*s);
            if (g >= 0 && word) out[n++] = (char)(g < 26 ? 'A' + g : '0' + g - 26);
            word = g < 0 && *s != '\'' && !((unsigned char)*s & 0x80);
        }
    }
    if (n == 0) out[n++] = 'C', out[n++] = 'Q';
    out[n] = 0;
}

/* The letters as an emblem: a crown above, and a point below as on a shield. */
static BareImage make_emblem(const char *letters) {
    uint8_t *px = malloc(EMBLEM_PX * EMBLEM_PX * 4);
    if (!px) return 0;
    Seg s[48], crown[8];
    int n = 0, count = (int)strlen(letters);
    float w = count > 1 ? 0.21f : 0.30f, gap = 0.125f, x0 = 0.5f - (count > 1 ? w + gap * 0.5f : w * 0.5f);
    for (int i = 0; i < count; i++) {
        int g = glyph_index((unsigned char)letters[i]);
        if (g >= 0) n = glyph_lines(g, x0 + (float)i * (w + gap), 0.385f, w, 0.44f, s, n, 48);
    }
    static const float c[7][2] = { { .33f, .27f }, { .30f, .13f }, { .415f, .20f }, { .50f, .09f }, { .585f, .20f }, { .70f, .13f }, { .67f, .27f } };
    for (int i = 0; i < 7; i++) {
        const float *a = c[i], *b = c[(i + 1) % 7];
        crown[i] = (Seg){ a[0], a[1], b[0], b[1] };
    }
    for (int y = 0; y < EMBLEM_PX; y++)
        for (int x = 0; x < EMBLEM_PX; x++) {
            float u = ((float)x + 0.5f) / EMBLEM_PX, v = ((float)y + 0.5f) / EMBLEM_PX;
            float d = n ? seg_distance(s, n, u, v) - 0.052f : 1;
            d = fmaxf(d, (v - 0.94f + fabsf(u - 0.5f) * 0.62f) * 0.85f);   /* the point below */
            d = fmaxf(d, 0.345f - v);
            d = fminf(d, seg_distance(crown, 7, u, v) - 0.013f);
            put_distance(px + 4 * (y * EMBLEM_PX + x), d, 0.5f);   /* the picture is 2 units wide: d * 2 */
        }
    BareImage image = bare_image_from_pixels(EMBLEM_PX, EMBLEM_PX, px);
    free(px);
    return image;
}

/* The text of the ring: the title and the artist, some times around. Returns the number of characters. */
static int ring_text(const VisFrame *f, float out[64]) {
    int one[RING_CHARS], n = 0;
    const char *names[2] = { f->title, f->artist };
    for (int k = 0; k < 2; k++) {
        int start = n;
        for (const char *s = names[k]; s && *s && n < RING_CHARS - 2; s++) {
            if (*s == '(' || *s == '[') break;   /* "(Slowed)", "[Official video]" */
            int g = glyph_index((unsigned char)*s);
            if (g >= 0) one[n++] = g;
            else if (n > start && one[n - 1] != -1) one[n++] = -1;
        }
        while (n > start && one[n - 1] == -1) n--;
        if (n > start) one[n++] = GLYPH_DOT;
    }
    if (n < 3) {
        n = 0;
        for (const char *s = "CONQUEROR"; *s; s++) one[n++] = glyph_index((unsigned char)*s);
        one[n++] = GLYPH_DOT;
    }
    int times = RING_CHARS / n, total = times * n;
    if (times < 1) times = 1, total = n;
    for (int i = 0; i < total; i++) out[i] = (float)one[i % n];
    return total;
}

/* ---- the outline ----------------------------------------------------------------------------------------------- */

static float level_at(const VisAudio *au, float t) {
    float x = clamp01(t) * (float)(au->nbands - 1);
    int i = (int)x;
    if (i >= au->nbands - 1) return au->level[au->nbands - 1];
    return au->level[i] + (au->level[i + 1] - au->level[i]) * (x - (float)i);
}

/* The ears fall in a straight line to 0 in about 0.18 s, and the light falls more slowly (measured in the videos). */
static float ear_of(float kick) {
    float e = kick > 0.001f ? 1.0f + 0.555f * logf(kick) : 0;
    return e <= 0 ? 0 : e * e * (1.6f - 0.6f * e);
}

/* The radii of this frame. u is 0 at the top and 1 at the bottom. The kick moves the peaks
 * of the shape (30 degrees for the ears of a cat), and the spectrum moves the rest: the highs are at the bottom. */
static void outline(const VisFrame *f, const Look *k, float out[N]) {
    float raw[N];
    const VisAudio *au = f->audio;
    float t = (float)fmod(f->time, 3600.0);
    const Shape *shape = &SHAPES[k->shape];
    float kick = R.ear;
    for (int i = 0; i < N; i++) {
        float u = (float)i / (N - 1), v = 0;
        if (f->idle) {
            v = 0.05f + 0.045f * sinf(u * 9.0f + t * 0.8f) * sinf(u * 4.0f - t * 0.5f);
        } else if (au && au->nbands > 1) {
            float l = level_at(au, 0.045f + fmaxf(u - 0.14f, 0) * 0.72f);
            v = powf(l, 1.9f);
            float ear = 0, tall = 0;
            for (int j = 0; j < 4 && shape->peak[j].gain > 0; j++) {
                float e = expf(-powf((u - shape->peak[j].u) / shape->peak[j].width, 2));
                if (e * shape->peak[j].gain > tall) ear = e, tall = e * shape->peak[j].gain;
            }
            v = v * shape->base * (1.0f - 0.55f * smoothstepf(0.45f, 1.0f, u)) * (1 - ear) * (0.22f + 1.0f * kick) + tall * kick * 1.12f + shape->swell * kick * (1 - 0.5f * ear);
            if (shape->gap > 0) v *= 0.42f + 0.58f * smoothstepf(0.0f, shape->gap, u);   /* the gap between the two ears */
        }
        raw[i] = v;
    }
    for (int i = 0; i < N; i++) {   /* a round tip, not a needle */
        static const float w[4] = { 0.24f, 0.20f, 0.12f, 0.06f };
        float v = 0;
        for (int j = -3; j <= 3; j++) {
            int m = i + j;
            if (m < 0) m = -m;
            if (m > N - 1) m = 2 * (N - 1) - m;
            v += w[j < 0 ? -j : j] * raw[m];
        }
        out[i] = 1.0f + k->amp * v;
    }
}

static const float *past(float seconds) {
    int back = (int)(seconds / PAST_DT + 0.5f);
    if (back > PAST - 1) back = PAST - 1;
    return R.past[(R.past_at - back + PAST * 2) % PAST];
}

/* ---- the colours ----------------------------------------------------------------------------------------------- */

static void colours(const VisFrame *f, const Look *k, float glow[3], float core[3], float back[3], float back2[3]) {
    memcpy(back2, k->back2, sizeof k->back2);
    memcpy(glow, k->glow, sizeof k->glow);
    memcpy(core, k->core, sizeof k->core);
    memcpy(back, k->back, sizeof k->back);
    static const float fixed[8][3] = {
        { 0, 0, 0 }, { 0, 0, 0 }, { 1.00f, 0.78f, 0.05f }, { 1.00f, 0.06f, 0.10f }, { 0.06f, 1.00f, 0.10f },
        { 0.08f, 0.42f, 1.00f }, { 0.62f, 0.14f, 1.00f }, { 0.92f, 0.94f, 1.00f },
    };
    int c = (int)f->opt->phonk_colour;
    float rgb[3];
    if (c == VIS_PHCOL_COVER && f->cover && f->cover->found) {
        float m = 0, lo = 1;
        for (int i = 0; i < 3; i++) rgb[i] = (float)f->cover->primary[i] / 255.0f, m = fmaxf(m, rgb[i]), lo = fminf(lo, rgb[i]);
        for (int i = 0; i < 3; i++) rgb[i] = clamp01((rgb[i] - lo * 0.7f) / fmaxf(m - lo * 0.7f, 0.05f));   /* full light, more colour */
    } else if (c > VIS_PHCOL_COVER && c < 8) {
        memcpy(rgb, fixed[c], sizeof rgb);
    } else {
        return;
    }
    for (int i = 0; i < 3; i++) {
        glow[i] = rgb[i];
        core[i] = k->core[0] >= 1 && k->core[1] >= 1 && k->core[2] >= 1 ? 1.0f : rgb[i] * 0.45f + 0.55f;
        back[i] = rgb[i] * 0.85f;
        back2[i] = k->kind == BACK_NEBULA ? rgb[(i + 1) % 3] * 0.8f + rgb[i] * 0.2f : core[i];   /* a different colour beside it */
    }
}

/* ---- the style ------------------------------------------------------------------------------------------------- */

static bool prepare(const VisFrame *f, int *w, int *h) {
    if (R.failed) return false;
    float pw = f->size.x * (f->scale > 0 ? f->scale : 1), ph = f->size.y * (f->scale > 0 ? f->scale : 1);
    if (pw < 2 || ph < 2) return false;
    float k = fminf(1.0f, fminf(MAX_W / pw, MAX_H / ph));
    if (R.quality <= 0) R.quality = 1;
    k *= R.quality;
    *w = (int)(pw * k + 0.5f), *h = (int)(ph * k + 0.5f);
    if (*w < 2 || *h < 2) return false;
    if (!R.glyphs) R.glyphs = make_glyphs();
    if (!make_shaders() || !R.glyphs || !make_canvases(*w, *h)) {
        R.failed = true;
        free_all();
        return false;
    }
    return true;
}

/* A slow graphics card gets a smaller picture: below 48 frames a second for 1.5 s, one step smaller (half at least).
 * When a step does not help (a slow screen, a different cause), it goes back and stays. */
static void judge_speed(float dt) {
    if (R.settled || dt <= 0) return;
    R.frame_time += (dt - R.frame_time) * (R.frame_time > 0 ? 0.05f : 1.0f);
    R.judged += dt;
    if (R.judged < 1.5) return;
    if (R.before > 0 && R.frame_time > R.before * 0.92f) {
        R.quality = fminf(1.0f, R.quality / 0.75f);
        R.settled = true;
    } else if (R.frame_time > 1.0f / 48.0f && R.quality > 0.5f) {
        R.before = R.frame_time;
        R.quality *= 0.75f;
    } else {
        R.before = 0;
    }
    R.judged = 0;
}

/* A spring that goes back to 0. */
static void spring(float *x, float *v, float stiff, float damp, float dt) {
    for (int i = 0; i < 4; i++) {
        float h = dt * 0.25f;
        *v += (-stiff * *x - damp * *v) * h;
        *x += *v * h;
    }
}

static float random_sign(int n, int salt) {
    uint32_t x = (uint32_t)n * 2654435761u + (uint32_t)salt * 40503u;
    x ^= x >> 13, x *= 1274126177u, x ^= x >> 16;
    return (float)(x & 1023u) / 511.5f - 1.0f;
}

void vis_phonk_draw(const VisFrame *f) {
    if (!f || !f->opt) return;
    int w, h;
    if (!prepare(f, &w, &h)) {
        if (!R.failed) return;
        VisOpts o = *f->opt;
        o.ascii_glow = false;
        VisFrame g = *f;
        g.opt = &o;
        vis_ascii_draw(&g);
        return;
    }
    const Look *k = &LOOKS[look_of(f)];
    const Shape *shape = &SHAPES[k->shape];
    const VisAudio *au = f->idle ? NULL : f->audio;
    float dt = f->dt < 0 ? 0 : f->dt > 0.1f ? 0.1f : f->dt;
    if (!f->idle && !f->paused) judge_speed(f->dt);
    bool moves = f->opt->phonk_camera && f->animations && !f->idle;

    /* 1. the outline and its past (one for each 1/120 s, so the echoes are the same at each frame rate) */
    float ear = au ? ear_of(au->kick) : 0;
    R.ear += (ear - R.ear) * (ear > R.ear ? 1.0f - expf(-dt / 0.045f) : 1.0f);
    float now[N];
    outline(f, k, now);
    if (!R.started) {
        R.started = true;
        for (int i = 0; i < PAST; i++) memcpy(R.past[i], now, sizeof now);
        R.past_time = 0;
        R.room = R.dark = k->dark;
    }
    float last[N];
    memcpy(last, R.past[R.past_at], sizeof last);
    R.past_time += dt;
    int steps = (int)(R.past_time / PAST_DT);
    R.past_time -= steps * PAST_DT;
    if (steps > PAST) steps = PAST;
    for (int s = 1; s <= steps; s++) {
        float a = (float)s / (float)steps;
        R.past_at = (R.past_at + 1) % PAST;
        for (int i = 0; i < N; i++) R.past[R.past_at][i] = last[i] + (now[i] - last[i]) * a;
    }

    /* 2. the kick: up in two or three frames of 60, down in about 0.12 s (measured in the videos) */
    float hit = R.ear;
    R.punch += (hit - R.punch) * (1.0f - expf(-dt / (hit > R.punch ? 0.012f : 0.045f)));

    /* The light of the room rises with the kick and falls more slowly. Four or more kicks in 1.2 s would flash the full
     * window more than three times a second, so then the light stays up. */
    if (au && au->kick_now) {
        R.beat_at[R.beats & 3] = f->time;
        R.beats++;
        if (moves) {
            float g = 1.0f;
            R.roll_v += random_sign(R.beats, 1) * 2.6f * g;
            R.tilt_vx += random_sign(R.beats, 2) * 6.5f * g;
            R.tilt_vy += (R.beats & 1 ? 1.0f : -1.0f) * (6.0f + 3.0f * random_sign(R.beats, 3)) * g;
            R.shift_v[0] += random_sign(R.beats, 4) * 5.0f * g;
            R.shift_v[1] += random_sign(R.beats, 5) * 5.0f * g;
        }
    }
    bool fast = R.beats >= 4 && f->time - R.beat_at[R.beats & 3] < 1.2 && f->time >= R.beat_at[R.beats & 3];
    float dark = !f->animations ? 0.55f : fast ? fmaxf(k->dark, 0.62f) : k->dark;
    R.dark += (dark - R.dark) * (1.0f - expf(-dt / 0.15f));
    float room = f->idle ? 0.30f : R.dark + (k->light - R.dark) * clamp01(2.7f * (au ? au->kick : 0));   /* full light for 0.1 s, then it falls */
    R.room += (room - R.room) * (1.0f - expf(-dt / (f->idle ? 0.17f : room > R.room ? 0.036f : 0.014f)));

    spring(&R.roll, &R.roll_v, 190, 11, dt);
    spring(&R.tilt_x, &R.tilt_vx, 34, 3.4f, dt);
    spring(&R.tilt_y, &R.tilt_vy, 30, 2.6f, dt);
    spring(&R.shift[0], &R.shift_v[0], 420, 17, dt);
    spring(&R.shift[1], &R.shift_v[1], 420, 17, dt);
    if (!moves) R.roll = R.shift[0] = R.shift[1] = 0;
    R.travel += dt * (f->idle ? 0.10f : f->paused ? 0.0f : 0.22f + 2.6f * R.punch);
    if (R.travel > 4096) R.travel -= 4096;
    R.frame++;

    /* 3. the pictures that change only with the song or the size */
    char letters[8];
    initials(f, letters);
    if (!R.emblem || strcmp(letters, R.letters)) {
        if (R.emblem) bare_image_free(R.emblem);
        R.emblem = make_emblem(letters);
        snprintf(R.letters, sizeof R.letters, "%s", letters);
    }
    BareImage pic = f->cover_image;
    BareVec2 ps = pic ? bare_image_size(pic) : (BareVec2){ 0, 0 };
    if (ps.x < 1 || ps.y < 1) pic = 0;
    Back kind = k->kind == BACK_COVER && !pic ? BACK_SKULLS : k->kind;
    if (kind != BACK_COVER && kind != BACK_NONE && R.back_kind != (int)kind + 1) {
        SkullParams sp = { { (float)w, (float)h, (float)kind, 0.31f } };
        for (int i = 0, first = 0; i < FACE_SHAPES; first += FACE_SHAPE[i++].count) {
            float *b = sp.box[i];
            b[0] = b[1] = 1e6f, b[2] = b[3] = -1e6f;
            for (int j = first; j < first + FACE_SHAPE[i].count; j++) {
                b[0] = fminf(b[0], FACE_POINT[j][0]), b[1] = fminf(b[1], FACE_POINT[j][1]);
                b[2] = fmaxf(b[2], FACE_POINT[j][0]), b[3] = fmaxf(b[3], FACE_POINT[j][1]);
            }
            sp.shape[i][0] = (float)first, sp.shape[i][1] = (float)FACE_SHAPE[i].count;
            sp.shape[i][2] = FACE_SHAPE[i].width, sp.shape[i][3] = FACE_SHAPE[i].strength;
        }
        memcpy(sp.points, FACE_POINT, sizeof FACE_POINT);
        bare_pass(.target = R.back, .shader = R.skull, BARE_PARAMS(sp));
        R.back_kind = (int)kind + 1;
    }

    /* 4. the distances */
    float unit = 0.152f * (float)(h < w ? h : w) * (h > w ? 1.40f : 1.0f);
    float zoom = moves ? 1.0f + 1.25f * k->punch * R.punch : 1.0f + 0.05f * R.punch;
    FieldParams fp;
    fp.ext[0] = 3.4f, fp.ext[1] = 3.4f, fp.ext[2] = fp.ext[3] = 0;
    const float *echo[3] = { past(k->echo_gap), past(k->echo_gap * 2), past(k->echo_gap * 3) };
    for (int i = 0; i < N; i++) {
        fp.rad[i][0] = now[i];
        for (int e = 0; e < 3; e++)   /* an echo is outside the outline, and more so at the ears */
            fp.rad[i][e + 1] = 1.0f + (fmaxf(echo[e][i], now[i]) - 1.0f) * (1.13f + 0.13f * (float)e);
    }
    bare_pass(.target = R.dist, .shader = R.field, BARE_PARAMS(fp));

    /* 5. the picture */
    float glow[3], core[3], back[3], back2[3];
    colours(f, k, glow, core, back, back2);
    PhonkParams p;
    memset(&p, 0, sizeof p);
    float t = (float)fmod(f->time, 3600.0);
#define SET(v, a, b, c, d) (p.v[0] = (a), p.v[1] = (b), p.v[2] = (c), p.v[3] = (d))
    SET(view, (float)w, (float)h, unit, t);
    SET(cam, zoom, R.roll, R.shift[0], R.shift[1] - (h < w ? 0.42f : 0.04f));   /* a place for the ears above */
    SET(env, R.punch, R.room, R.travel, 1.0f / (unit * zoom));
    SET(glow, glow[0], glow[1], glow[2], k->glow_k * (f->idle ? 0.6f : 1.0f));
    SET(core, core[0], core[1], core[2], k->line);
    SET(back, back[0], back[1], back[2], (float)kind);
    SET(mix1, f->opt->phonk_smoke ? k->smoke : 0, k->liquid, k->echo, k->echo_w);
    SET(mix2, k->sparks, k->text, (float)k->disc, k->inner);
    SET(extra, k->dust, k->stars, k->dim, 0);
    SET(back2, back2[0], back2[1], back2[2], 0);
    VisPhonkCentre centre = f->opt->phonk_centre;
    if (centre == VIS_PHCEN_COVER && !pic) centre = VIS_PHCEN_LETTERS;
    float mode = centre == VIS_PHCEN_NONE ? 0.0f : centre == VIS_PHCEN_COVER ? 2.0f : 1.0f;
    SET(centre, mode, R.tilt_y, R.tilt_x * 0.6f, mode > 1.5f ? 0.62f : k->text > 0 || k->disc != DISC_NONE ? 0.60f : 0.74f);
    p.crop[2] = p.crop[3] = 1;
    if (pic) {
        if (ps.x > ps.y) p.crop[2] = ps.y / ps.x, p.crop[0] = (1 - p.crop[2]) * 0.5f;
        else p.crop[3] = ps.x / ps.y, p.crop[1] = (1 - p.crop[3]) * 0.5f;
    }
    int chars = k->text > 0 ? ring_text(f, p.ring) : 0;
    SET(field, fp.ext[0], fp.ext[1], (float)h / unit, (float)fmod(f->time * 0.035, 1.0));
    int digits = 0;
    if (f->opt->phonk_timer && f->position >= 0) {
        char text[16];
        int s = (int)f->position, m = s / 60;
        if (m >= 60) snprintf(text, sizeof text, "%d:%02d:%02d", m / 60 % 100, m % 60, s % 60);
        else snprintf(text, sizeof text, "%d:%02d", m, s % 60);
        for (const char *c = text; *c && digits < 8; c++)
            p.digits[digits++] = *c == ':' ? (float)GLYPH_COLON : (float)glyph_index((unsigned char)*c);
    }
    int named = 0;
    if (k->caption > 0) {
        for (const char *c = f->title; c && *c && named < 24 && *c != '(' && *c != '['; c++) {
            int g = glyph_index((unsigned char)*c);
            if (g < 0 && ((unsigned char)*c & 0x80 || named == 0 || p.title[named - 1] < 0)) continue;   /* one space, and only Latin */
            p.title[named++] = (float)g;
        }
        while (named > 0 && p.title[named - 1] < 0) named--;
    }
    float below = -1.62f - shape->low;
    SET(caption, (float)named, 0.36f, below + 0.10f, 0);
    SET(timer, (float)digits, named ? 0.26f : 0.40f, named ? below - 0.36f : below, (float)chars);
#undef SET
    BareImage blue = bare_blue_noise();
    bare_pass(.target = R.scene, .shader = R.phonk,
              .inputs = { R.dist, R.back, pic ? pic : blue, R.emblem ? R.emblem : R.glyphs, R.glyphs }, BARE_PARAMS(p));

    /* 6. the zoom blur and the bloom */
    uint32_t hsh = R.frame * 2654435761u;
    float nx = (float)(hsh & 63u), ny = (float)((hsh >> 6) & 63u);
    BareImage src = R.scene;
    float blur = k->blur * R.punch;
    float mx = -R.shift_v[0] * unit / (float)w / 40.0f, my = R.shift_v[1] * unit / (float)h / 40.0f;   /* the shutter is open for 1/40 s */
    if (moves && (blur > 0.004f || mx * mx + my * my > 1e-6f)) {
        ZoomParams z = { { blur, 0.35f, 0.5f, 0.5f + (h < w ? 0.42f : 0.04f) * unit / (float)h }, { (float)w, (float)h, nx, ny }, { mx, my, 0, 0 } };
        bare_pass(.target = R.blurred, .shader = R.zoom, .inputs = { R.scene, blue }, BARE_PARAMS(z));
        src = R.blurred;
    }
    int hw = (w + 1) / 2, hh = (h + 1) / 2, qh = (h + 3) / 4;
    BloomParams bp = { { 0.5f / (float)w, 0.5f / (float)h, 0.62f, 0.35f } };
    bare_pass(.target = R.half_a, .shader = R.bloom, .inputs = { src }, BARE_PARAMS(bp));
    BlurParams b1 = { { 1.0f / (float)hw, 0, 0, 0 } }, b2 = { { 0, 1.0f / (float)hh, 0, 0 } };
    bare_pass(.target = R.half_b, .shader = R.blur, .inputs = { R.half_a }, BARE_PARAMS(b1));
    bare_pass(.target = R.half_a, .shader = R.blur, .inputs = { R.half_b }, BARE_PARAMS(b2));
    BlurParams b3 = { { 2.0f / (float)hw, 0, 0, 0 } }, b4 = { { 0, 1.0f / (float)qh, 0, 0 } };
    bare_pass(.target = R.quarter_b, .shader = R.blur, .inputs = { R.half_a }, BARE_PARAMS(b3));
    bare_pass(.target = R.quarter_a, .shader = R.blur, .inputs = { R.quarter_b }, BARE_PARAMS(b4));

    PostParams po = { { 0.45f * k->bloom, 0.75f * k->bloom, 0.50f, 4.0f / 255.0f }, { (float)w, (float)h, nx, ny } };
    bare_pass(.target = R.out, .shader = R.post, .inputs = { src, R.half_a, R.quarter_a, blue }, BARE_PARAMS(po));
    bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = f->size.x, .height = f->size.y, .image = R.out,
             .passthrough = true);
}
