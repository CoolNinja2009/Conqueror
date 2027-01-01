/* shapes.h: the library of shapes of Swarm. A shape is a cloud of points that the processor makes once; swarm_move.glsl moves it with the sound.
 * Pure C. shapes.c has the kit, shapes_math.c, shapes_life.c and shapes_things.c have the shapes. README.md tells how to add one. */
#ifndef SHAPES_H
#define SHAPES_H

#include <stdbool.h>
#include <stdint.h>

enum { SHAPE_POINTS = 262144, SHAPE_PARTS = 3000 };

typedef struct V { float x, y, z; } V;
/* ear: the frequency that the point hears (0 to 1). nx, ny, nz: the direction in which the sound pushes it. limb: a whole number (the phase of a leg or
 * an arm) and, after the point, how far along it. In a shape of four dimensions nx is the fourth. */
typedef struct ShapePoint { float x, y, z, ear, nx, ny, nz, limb; } ShapePoint;

/* How a shape moves. 0: not at all. The order is the order in swarm_move.glsl. */
typedef struct ShapeStyle {
    float push;        /* the sound pushes the points out */
    float fat;         /* points are a rope of this thickness */
    float stream;      /* points each second along a curve */
    float loop;        /* points of one closed curve (0: all) */
    float spin;        /* turns on its own axis (y) */
    float flap;        /* wings: the two sides in x */
    float swim;        /* a wave from the head (+z) to the tail */
    float sway;        /* as a plant in the wind */
    float twist, eq;   /* turns with the height; the height follows the sound */
    float orbit;       /* near points go around faster */
    float gait;        /* legs walk (limb) */
    float n, four;     /* the number of points; turns in four dimensions */
    float pulse, roll; /* light that runs along ear; turns around z, as a wheel */
    float low, wave;   /* the lowest point; arms that float (limb) */
    float fall, beat;  /* points fall and come back at the top; the size follows the kick */
} ShapeStyle;

typedef struct Kit Kit;
typedef struct ShapeDef {
    const char *name;
    void (*make)(Kit *k, const float *arg);
    float arg[8];
} ShapeDef;
typedef struct ShapeGroup { const char *name; const ShapeDef *shape; int n; } ShapeGroup;

typedef struct Cloud {
    ShapePoint *p;
    int n;
    ShapeStyle style;
    float pitch, far;       /* the camera */
    bool flat;              /* the camera stays in front */
} Cloud;

int shapes_count(void);
int shapes_built(void);               /* without the shapes of the user, which are the last ones (shapes_own.h) */
const char *shapes_name(int i);
int shapes_groups(void);
const char *shapes_group(int g, int *first, int *n);
/* Makes the points. The same shape always gets the same points. false: no memory. */
bool shapes_make(int i, Cloud *out);
void shapes_free(Cloud *c);

/* ---- the kit ------------------------------------------------------------------------------------------------------ */

struct Kit {
    ShapePoint *p;
    int n, cap;
    ShapeStyle s;
    float pitch, far, size;
    bool flat, whole;       /* whole: do not move or scale the points at the end */
    uint32_t seed;
    /* the next parts */
    float m[12];            /* three rows: x, y, z and the place */
    float stack[24][12];
    int depth;
    float ear0, ear1;       /* the ear goes from ear0 to ear1 along a part; ear0 < 0: from the place */
    float weight;           /* points for each area */
    float limb;             /* a phase, or -1 */
    bool mirror;            /* each part also on the other side of x */
    bool open;              /* points inside other parts stay */
    bool merge;             /* tubes get round ends and hide what is in them: a body without seams */
    bool soft;              /* the corners of lathe and cut become curves */
    struct Part *part;
    int nparts;
    float *arena;
    int used, room;
};

float kit_rnd(Kit *k);                       /* 0 to 1 */
float kit_gauss(Kit *k);
V     kit_dir(Kit *k);                       /* a direction */
static inline V v3(float x, float y, float z) { V v = { x, y, z }; return v; }
V     v_add(V a, V b);
V     v_sub(V a, V b);
V     v_mul(V a, float s);
V     v_cross(V a, V b);
float v_dot(V a, V b);
float v_len(V a);
V     v_unit(V a);
float kit_noise(float x, float y, float z);  /* -1 to 1 */

void push(Kit *k);
void pop(Kit *k);
void move(Kit *k, float x, float y, float z);
void turn(Kit *k, char axis, float degrees);
void grow(Kit *k, float x, float y, float z);
void ears(Kit *k, float a, float b);

void dot(Kit *k, V p, V normal, float ear);                              /* one point, in the space of the parts */
void ball(Kit *k, float x, float y, float z, float rx, float ry, float rz);
void box(Kit *k, float x, float y, float z, float hx, float hy, float hz);   /* half sizes */
void wirebox(Kit *k, float x, float y, float z, float hx, float hy, float hz, float r);
void tube(Kit *k, int n, const float (*xyzr)[4]);                        /* a smooth line through points, each with a radius */
void rod(Kit *k, float x0, float y0, float z0, float x1, float y1, float z1, float r0, float r1);
void lathe(Kit *k, int n, const float (*ry)[2]);                         /* a line (radius, height) turned around y */
void ring(Kit *k, float x, float y, float z, float R, float r, char axis);
void cut(Kit *k, int n, const float (*xy)[2], float thick);              /* a shape cut from a plate, with its edge */
typedef V (*SurfFn)(float u, float v, const float *arg);                 /* u, v: 0 to 1 */
void sheet(Kit *k, SurfFn f, const float *arg);
typedef V (*CurveFn)(float s, const float *arg);                         /* s: 0 to 1 */
void curve(Kit *k, CurveFn f, const float *arg, int n);                  /* points in order, for .stream */
typedef float (*FieldFn)(V p, const float *arg);
void field(Kit *k, FieldFn f, const float *arg, float reach, int n);     /* the surface where f is 0, in a ball (reach > 0) or a cube (reach < 0) */

extern const ShapeGroup SHAPES_MATH[], SHAPES_LIFE[], SHAPES_THINGS[];
extern const int SHAPES_MATH_N, SHAPES_LIFE_N, SHAPES_THINGS_N;

#endif
