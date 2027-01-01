/* show.h: Swarm without its window and its sound. swarm.c (the test program) and src/play/vis_swarm.c (Conqueror Player) show it.
 *
 * All functions run on the thread of Bare. The map of a song needs about one second on a worker. Before it, the swarm only reacts to the samples. */
#ifndef SWARM_SHOW_H
#define SWARM_SHOW_H

#include <stdbool.h>
#include <stdint.h>

#include "bare.h"
#include "panel.h"
#include "song.h"
#include "../../src/plat/plat.h"

enum { SHOW_NAME = 400 };

typedef struct Song {
    int16_t *pcm;                 /* stereo at VIS_RATE. In the player: NULL, and no mono */
    float *mono;
    int n;
    SongMap map;
    char title[SHOW_NAME], error[200];
    void *cover;
    int cover_size;
} Song;

typedef struct ShowIn {
    BareVec2 size;
    float dt;
    double t;                     /* seconds in the song */
    bool paused, silent;          /* silent: a check, which waits for the points of each shape */
    const float *samples;         /* VIS_FFT_N samples with t in the middle. NULL: from the song */
    bool pressed, right;          /* the mouse buttons on the picture, not on a control */
    bool hovered;
    float top, bottom, side;      /* space for the controls of the player at the edges */
} ShowIn;

/* folder: the files of the user (panel.h), or NULL. alone: the test program, with the sound, the cover and its own hints. changed: called before the old
 * song goes, with the new one or NULL; the thread of the sound must not use the old one after it. */
void show_start(const PlatChar *folder, bool alone, void (*changed)(const Song *s));
void show_end(void);

/* The show as it is now, for a video of the whole song that another process makes. */
typedef struct ShowCopy {
    char settings[USER_TEXT], folder[USER_PATH], title[SHOW_NAME], form[100];      /* form: what the user selected, or "" */
    unsigned seed;
    float yaw, pitch, far;
} ShowCopy;
bool show_copy(ShowCopy *out);
void show_start_copy(const ShowCopy *in);   /* in the place of show_start. Then show_open. It writes no files */

/* stream: the number of the stream in the file, or -1. title: NULL for the name of the file. path NULL: no file. */
void show_open(const PlatChar *path, int stream, const char *title);
bool show_loading(void);
bool show_ready(void);             /* the load ended: the next frame takes the song */
/* The cover of the player. id: another number for another picture. */
void show_cover(BareImage image, const uint8_t *rgba, int w, int h, int id);

/* In each frame: the picture (it fills the box around it), then the panels above all other things. False: this graphics card can't do it. */
bool show_frame(const ShowIn *in);
void show_panels(const ShowIn *in);
bool show_moves(const ShowIn *in);  /* the picture moves, also in a pause */

typedef enum ShowKey { SHOW_HELP, SHOW_SETTINGS, SHOW_SHAPES, SHOW_MODE, SHOW_AUTO, SHOW_COLORS, SHOW_NEXT, SHOW_BACK, SHOW_NEW, SHOW_COUNT, SHOW_UNDO, SHOW_KEYS } ShowKey;
void show_key(ShowKey key);
void show_form(const char *name);   /* now, or when the file of this shape is there. A number: a form from 0 on */
bool show_escape(void);             /* the Escape key goes down in this frame. Call it once in each frame */
bool show_close(void);              /* closes one panel. False: none was open */
bool show_drop(const char *path);   /* a file that the user dropped: true when it is a shape */
bool show_dragged(void);            /* the last press of a mouse button was a drag, not a click */
bool show_hovered(void);            /* the mouse is over a panel of Swarm */
bool show_has_panel(void);
bool show_typing(void);             /* a text field of Swarm has the keyboard */
bool show_has_keys(void);           /* a control of Swarm has it */
int  show_mode(void);               /* SettingMode, or -1 */
void show_set_mode(int mode);
void show_stats(void);              /* prints the map and the plan */
const char *show_form_now(void);

#endif
