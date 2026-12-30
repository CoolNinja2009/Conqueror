/* ui.h: the player's state (from mpv's properties) and its controls. */
#ifndef PLAY_UI_H
#define PLAY_UI_H

#include <stdbool.h>
#include <stdint.h>

#include "bare.h"
#include "mpvlib.h"
#include "../plat/plat_player_window.h"

#define MAX_TRACKS 64
#define MAX_CHAPTERS 256

typedef struct Track {
    int64_t id;
    char type[8];               /* video, audio, sub */
    char title[128], lang[16], codec[32];
    bool selected, external;
    bool albumart, image;       /* a video track: cover art (not a real video), a still picture */
} Track;

typedef struct Chapter {
    double time;
    char title[96];
} Chapter;

typedef struct Player {
    mpv_handle *mpv;
    BareFont icons;
    bool quit;

    /* from mpv */
    bool pause, mute, eof, idle, loop_file;
    double pos, dur, volume, speed, cache;   /* seconds; pos -1 / cache -1: unknown */
    double ab_a, ab_b;                       /* -1: not set */
    int dw, dh, chapter;
    char title[512], path[2048], start[32];
    Track tracks[MAX_TRACKS];
    int ntracks;
    Chapter chapters[MAX_CHAPTERS];
    int nchapters;
    double loaded_at;

    /* window */
    bool fullscreen, pip, fitted, hide_cursor;
    double last_input;
} Player;

extern Player P;

void mpv_cmd(const char *a, const char *b, const char *c);
void mpv_cmd4(const char *a, const char *b, const char *c, const char *d);
void mpv_set_double(const char *name, double v);
void mpv_set_flag(const char *name, bool v);

void win_title(const char *title);
void win_fit_video(void);
void win_fullscreen(bool on);
void win_pip(bool on);
void win_minimize(void);
/* Direct mode for the visualiser (vis.c): Bare's window shows its frames itself on an opaque black background, and
 * the video and face windows are hidden. Off: the frames go to the face window over the video again. */
void win_direct(bool on);

void ui_item_menu(int64_t id);      /* the menu of an item of the queue, at the mouse */
bool ui_right_again(BareState s);   /* a right click closed a menu, and it was on s */
void ui_queue_menu(void);
void ui_sort_menu(void);          /* the submenus of the queue menu */
void ui_mode_menu(void);
void ui_want_details(void);         /* open the song details as soon as the queue is there */

void ui_init(void);
void ui_frame(void);
void ui_message(int argc, const char **argv);   /* "script-message conqueror <words>": the keys of the player use it */
bool ui_typing(void);               /* a text field has the keyboard */
void ui_file_loaded(void);
void ui_start_done(void);   /* the next file starts at its begin */
bool ui_key(PlatPlayKey key);       /* keys the controls take before mpv (Esc closes a menu) */
bool ui_wants_key(PlatPlayKey key);  /* Bare takes it: Tab walks the controls, Enter and Space press the focused one */
bool ui_over_controls(void);  /* the mouse is on a control, a menu or the options panel: its clicks aren't mpv's */

#endif
