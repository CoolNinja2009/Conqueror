/* ui.h: the player's state (from mpv's properties) and its controls. */
#ifndef PLAY_UI_H
#define PLAY_UI_H

#include <windows.h>

#include <stdbool.h>
#include <stdint.h>

#include "bare.h"
#include "mpvlib.h"

#define MAX_TRACKS 64
#define MAX_CHAPTERS 256
#define MAX_PLAYLIST 512

typedef struct Track {
    int64_t id;
    char type[8];               /* video, audio, sub */
    char title[128], lang[16], codec[32];
    bool selected, external;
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
    HWND video, overlay;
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
/* The controls window shows only these rounded rectangles (logical pixels); the video takes the clicks everywhere else. */
void win_region(const BareRect *rects, const float *radii, int n);

/* Clicks on the video, from the video window (client pixels). */
enum { VIDEO_CLICK, VIDEO_DOUBLE, VIDEO_RIGHT };
void ui_video_input(int kind, int x, int y);
void ui_open_path(const char *path, int index);   /* dropped or chosen: a video, or subtitles for the one playing */

void ui_frame(void);
void ui_file_loaded(void);
bool ui_key(WPARAM vk);       /* keys the controls take before mpv (Esc closes a menu) */

#endif
