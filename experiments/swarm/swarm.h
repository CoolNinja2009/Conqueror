/* swarm.h: the parts of Swarm, a test program (README.md). swarm.c has the window and the sound, swarm_gpu.c the particles and the picture. */
#ifndef SWARM_H
#define SWARM_H

#include <stdbool.h>
#include <stdint.h>

#include "bare.h"
#include "settings.h"

enum { SWARM_FORMS = 9, SWARM_WORDS = 65536, SWARM_SKINS = 8 };    /* a form from SWARM_FORMS on is a shape of shapes.h */
typedef enum SwarmForm { FORM_STAR, FORM_GALAXY, FORM_OCEAN, FORM_KNOT, FORM_HELIX, FORM_FLOWER, FORM_BEING, FORM_COVER, FORM_NAME } SwarmForm;

typedef enum SwarmBuild { BUILD_HOLE, BUILD_STRING, BUILD_CRYSTAL, BUILD_STORM, BUILD_SHELL, BUILD_TUNNEL, BUILD_ORBS, BUILD_WALL, BUILD_KINDS } SwarmBuild;

typedef struct SwarmIn {
    int w, h;                     /* pixels of the picture */
    int side_x, side_y;           /* particles */
    float dt;
    double time;                  /* seconds of movement: it stops with the song */
    const float *level, *peak;    /* 64 bands */
    float bass, kick, beat, loud, treble;
    int form;                     /* SwarmForm, or SWARM_FORMS + a shape; a change starts a flow of some seconds */
    int next;                     /* the form that comes after it: its points are made before they are needed */
    bool wait;                    /* wait for the points of a shape (the checks) */
    bool fast;                    /* the change comes with an explosion */
    bool quick;                   /* the user selected the form: a shorter change */
    bool again;                   /* put all particles into the form at once (a seek) */
    float seed;
    float hole;                   /* 0 to 1: how near the drop is */
    int build, burst;             /* what comes before the drop (SwarmBuild), and how the last one explodes (0 to 4) */
    float since, force;           /* seconds since the last explosion, its force */
    float room;                   /* seconds from the last explosion to the next one: the form must be back before it */
    float punch;                  /* 0 to 1: how far and how fast the last explosion goes */
    float yaw, pitch, far;        /* the camera: angles, and how far (1: normal) */
    float mouse_x, mouse_y;       /* -1 to 1 */
    float pull;                   /* the force of the mouse; less than 0 pushes */
    int skin;                     /* the colours, 0 to SWARM_SKINS - 1: six themes, the cover, and the colours of the user */
    const Settings *set;
    const float (*cover_colours)[3];   /* 4 colours, or NULL */
    BareImage cover;
    const float (*words)[4];      /* points of the name; NULL: no change */
    int nwords;
} SwarmIn;

/* One step and one picture. 0: the graphics card cannot do it. */
BareImage swarm_gpu_frame(const SwarmIn *in);
int swarm_gpu_form(void);         /* the form on the screen: a shape needs a moment */
void swarm_gpu_forget_own(void);  /* before the shapes of the user change: no worker and no form uses one after it */
void swarm_gpu_free(void);

#endif
