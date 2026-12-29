/* plat_taskbar.h: the button of the main window in the taskbar, and the sleep of the PC (see plat_base.h). All functions
 * run on the thread of the window. In a hidden test they do nothing. */
#ifndef CONQUEROR_PLAT_TASKBAR_H
#define CONQUEROR_PLAT_TASKBAR_H

#include "plat_base.h"

typedef enum PlatTaskbar { PLAT_TASKBAR_NONE, PLAT_TASKBAR_BUSY, PLAT_TASKBAR_NORMAL, PLAT_TASKBAR_ERROR } PlatTaskbar;

/* The progress on the button: 0 to 1000. BUSY has no amount. Linux: nothing. */
void plat_taskbar_progress(PlatTaskbar state, int permille);

/* Marks the button when the window is not in front, until the user looks at it. */
void plat_taskbar_attention(void);

/* on: the PC does not sleep by itself while the window runs. The screen can turn off. */
void plat_taskbar_keep_awake(bool on);

#endif
