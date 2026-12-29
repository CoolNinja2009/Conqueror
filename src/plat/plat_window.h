/* plat_window.h: the place of the main window on the screen (see plat_base.h).
 *
 * The tab bar uses these functions when a tab moves to a new window or to another Conqueror window: the new
 * window opens where the user released the tab. Screen pixels are physical pixels. Logical pixels are the
 * window's own pixels before the display scale. All functions run on the window's thread. */
#ifndef CONQUEROR_PLAT_WINDOW_H
#define CONQUEROR_PLAT_WINDOW_H

#include "plat_base.h"

/* The pointer on the screen, in screen pixels. */
void plat_window_cursor(int *sx, int *sy);

/* Moves the main window so that its point (lx, ly), in logical pixels, is at the screen point (sx, sy). A
 * maximized window is restored first. The window stays on the monitor that holds the point. */
void plat_window_place(int sx, int sy, float lx, float ly);

/* Puts the main window in front of the other windows. True when it is the active window now (false: no visible
 * main window yet, or Windows refused). */
bool plat_window_front(void);

/* F11: switches full screen (the whole monitor, no frame) on or off. Returns true when it is on now. */
bool plat_window_fullscreen(void);
bool plat_window_fullscreen_on(void);     /* only tells */

/* True when the PC has more than one graphics card (an integrated and a dedicated one). The first call asks the system. */
bool plat_window_two_gpus(void);

/* Makes the main window an owned window of owner (a window of another process) and centres it on it. With owner 0 the
 * window goes to the middle of the monitor of the pointer. The window can still be hidden. */
void plat_window_own(int64_t owner);

/* A window of another program that shows again later: the hidden Windows dialog behind the picker (win/apps/dialog_catch.c).
 * plat_window_hide_other makes it transparent and marks it. False when Windows refuses, for example for a program that runs as
 * administrator. plat_window_hidden: 0 no mark, 1 hidden, 2 given back. plat_window_give_back shows and enables a hidden one
 * again, and does nothing for each other window. The window is an HWND. Linux and macOS: nothing. */
bool plat_window_hide_other(int64_t window);
int  plat_window_hidden(int64_t window);
void plat_window_give_back(int64_t window);

/* Hides all visible windows of this thread at once (the main window and the windows that it owns). Call it when
 * the frame loop ends: the window leaves the screen while the quit steps still run. */
void plat_window_hide(void);
#ifdef __linux__
/* The window could not open: tells the user why, on the screen and on the standard error. */
void plat_window_failed(const char *app);
#endif

#endif
