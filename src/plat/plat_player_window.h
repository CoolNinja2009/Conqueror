/* plat_player_window.h: the windows of Conqueror Player (src/play) and its other system calls (see plat_base.h).
 *
 * Bare makes the player's main window (the overlay): it takes every click, key, drag, resize and drop, and draws
 * the controls. plat_playwin_attach finds it and adds two windows that it owns and that the mouse goes through: the
 * video window, where libmpv draws, and the face window, which shows Bare's frames over the video with per-pixel
 * alpha. The layer also turns the overlay's keys, wheel and Ctrl+drag into mpv key names, and gives them to the
 * player through its hooks. All of it runs on the thread of Bare's window. */
#ifndef CONQUEROR_PLAT_PLAYER_WINDOW_H
#define CONQUEROR_PLAT_PLAYER_WINDOW_H

#include "plat_base.h"

typedef struct PlatPlayRect { int left, top, right, bottom; } PlatPlayRect;

/* The keys that the player's controls look at. Each other key is PLAT_PLAYKEY_OTHER. */
typedef enum PlatPlayKey {
    PLAT_PLAYKEY_OTHER, PLAT_PLAYKEY_ESCAPE, PLAT_PLAYKEY_TAB, PLAT_PLAYKEY_RETURN, PLAT_PLAYKEY_SPACE,
    PLAT_PLAYKEY_LEFT, PLAT_PLAYKEY_RIGHT, PLAT_PLAYKEY_UP, PLAT_PLAYKEY_DOWN, PLAT_PLAYKEY_HOME, PLAT_PLAYKEY_END,
    PLAT_PLAYKEY_COMMA, PLAT_PLAYKEY_P, PLAT_PLAYKEY_DELETE,
} PlatPlayKey;

typedef enum PlatPlayMod { PLAT_PLAYMOD_SHIFT, PLAT_PLAYMOD_CTRL, PLAT_PLAYMOD_ALT } PlatPlayMod;
/* True while the modifier key is down (for the key message that is processed now). */
bool plat_playwin_held(PlatPlayMod m);

/* What the window layer asks of the player. Each hook runs on the window's thread. */
typedef struct PlatPlayHooks {
    bool (*ready)(void);                                            /* mpv runs: commands can go to it */
    void (*command)(const char *a, const char *b, const char *c);   /* an mpv command (b, c may be NULL) */
    bool (*key)(PlatPlayKey key);         /* the controls take this key before mpv (Esc closes a menu) */
    bool (*wants_key)(PlatPlayKey key);   /* Bare takes this key: Tab, and Enter or Space on a focused control */
    bool (*typing)(void);                 /* a text field of the controls has the keyboard */
    bool (*over_controls)(void);          /* the mouse is on a control: the clicks and the wheel are not mpv's */
    void (*input)(void);                  /* a key or the wheel came: the controls show */
    void (*close)(void);                  /* the system asked the video window to close */
} PlatPlayHooks;

/* Finds Bare's window on this thread, takes its messages, and makes and shows the video and face windows. The hooks
 * must stay valid. False when a window is missing. */
bool     plat_playwin_attach(const PlatPlayHooks *hooks);
/* Closes the video and face windows. */
void     plat_playwin_destroy(void);
/* The video window as a number, for mpv's "wid" option. 0: there is none, and the player draws the picture itself. */
intptr_t plat_playwin_video_id(void);
/* Shows a frame that Bare drew (premultiplied alpha, top-down rows) in the face window. A frame of another size
 * than the window (mid-resize) is not shown. */
void     plat_playwin_show_frame(const void *pixels, int w, int h, int pitch, bool bgra);
/* mpv's own child windows in the video window: disabled, so that they never take the mouse. */
void     plat_playwin_disable_video_children(void);

/* Bare's window: true when it was found. */
bool         plat_playwin_ready(void);
bool         plat_playwin_rect(PlatPlayRect *r);          /* on the screen, frame included */
PlatPlayRect plat_playwin_monitor(bool work_area);       /* the monitor of the window: all of it or its work area */
bool         plat_playwin_maximized(void);
void         plat_playwin_minimize(void);
/* Moves and sizes the window, and does not make it active. */
typedef enum PlatPlayZ {
    PLAT_PLAYZ_KEEP,          /* the same place in the window order */
    PLAT_PLAYZ_TOP,           /* above the other normal windows */
    PLAT_PLAYZ_TOPMOST,       /* above all windows */
    PLAT_PLAYZ_NOT_TOPMOST,   /* a normal window again */
} PlatPlayZ;
void plat_playwin_place(const PlatPlayRect *r, PlatPlayZ z);
/* Square corners (full screen) or round corners (the system's style for a window without a frame). */
void plat_playwin_square_corners(bool square);
/* Picture in picture: the window stays above all windows when Bare moves it, and Ctrl+drag does not pan. */
void plat_playwin_set_pip(bool on);
/* Hides the mouse pointer over the window (or shows it again). */
void plat_playwin_hide_cursor(bool hide);
/* The screen stays on while this is true. (On Windows, mpv does this for its own window.) */
void plat_playwin_keep_awake(bool on);
/* True when the mouse pointer is on the window or on the video, and no other window covers it there. */
bool plat_playwin_mouse_inside(void);
/* Direct mode (the visualiser): on hides the video window and the face window, so that Bare's window shows its own
 * frames. Off shows the video window at once, and the face window after the next frame from
 * plat_playwin_show_frame, so that the face never shows an old frame. The two windows follow Bare's window in the
 * two modes. */
void plat_playwin_set_direct(bool on);
/* False when Bare's window is minimized, not visible, or cloaked (for example on another virtual desktop). A window
 * that other windows fully cover is not detected. */
bool plat_playwin_shown(void);

/* ---- other system calls of the player ---- */

/* Makes the process aware of the DPI of each monitor (before the first window). */
void plat_playwin_dpi_aware(void);
/* Shows a warning message box with the title "Conqueror Player". */
void plat_playwin_warn(const PlatChar *text);
/* Opens the folder of path in the file manager of the system, with the file selected. */
void plat_playwin_show_in_folder(const PlatChar *path);
/* True when the system setting for animations in windows is on. */
bool plat_playwin_animations(void);
/* The folder for the user's roaming application data (Windows: %APPDATA%). out holds PLAT_PATH_MAX characters. */
bool plat_playwin_app_data(PlatChar *out);

#endif
