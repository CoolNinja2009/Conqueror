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
#define MAX_PLAYLIST 512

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

typedef struct PlaylistEntry {
    char file[1024], title[256];
} PlaylistEntry;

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
    PlaylistEntry playlist[MAX_PLAYLIST];
    int nplaylist;
    int64_t plpos, plcount;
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

void ui_open_path(const char *path, int index);   /* dropped or chosen: a video, or subtitles for the one playing */

void ui_frame(void);
void ui_file_loaded(void);
bool ui_key(PlatPlayKey key);       /* keys the controls take before mpv (Esc closes a menu) */
bool ui_wants_key(PlatPlayKey key);  /* Bare takes it: Tab walks the controls, Enter and Space press the focused one */
bool ui_over_controls(void);  /* the mouse is on a control, a menu or the options panel: its clicks aren't mpv's */

#endif
