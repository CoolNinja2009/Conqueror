/* swarm.h: the parts of Swarm, a test program (README.md). swarm.c has the window and the sound, swarm_gpu.c the particles and the picture. */
#ifndef SWARM_H
#define SWARM_H

#include <stdbool.h>
#include <stdint.h>

#include "bare.h"

enum { SWARM_FORMS = 9, SWARM_WORDS = 65536, SWARM_SKINS = 7 };
typedef enum SwarmForm { FORM_STAR, FORM_GALAXY, FORM_OCEAN, FORM_KNOT, FORM_HELIX, FORM_FLOWER, FORM_BEING, FORM_COVER, FORM_NAME } SwarmForm;

typedef struct SwarmIn {
    int w, h;                     /* pixels of the picture */
    int side_x, side_y;           /* particles */
    float dt;
    double time;                  /* seconds of movement: it stops with the song */
    const float *level, *peak;    /* 64 bands */
    float bass, kick, beat, loud, treble;
    int form;                     /* SwarmForm; a change starts a flow of some seconds */
    bool fast;                    /* the change comes with an explosion */
    bool again;                   /* put all particles into the form at once (a seek) */
    float seed;
    float hole;                   /* 0 to 1: the black hole before a drop */
    float since, force;           /* seconds since the last explosion, its force */
    float yaw, pitch, far;        /* the camera: angles, and how far (1: normal) */
    float mouse_x, mouse_y;       /* -1 to 1 */
    float pull;                   /* the force of the mouse; less than 0 pushes */
    int skin;                     /* the colours, 0 to SWARM_SKINS - 1; the last one is the cover */
    const float (*cover_colours)[3];   /* 4 colours, or NULL */
    BareImage cover;
    const float (*words)[4];      /* points of the name; NULL: no change */
    int nwords;
} SwarmIn;

/* One step and one picture. 0: the graphics card cannot do it. */
BareImage swarm_gpu_frame(const SwarmIn *in);
void swarm_gpu_free(void);

#endif
