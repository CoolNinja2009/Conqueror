/* plat_spare.h: the process that is ready before the user starts Conqueror (see plat_base.h, docs/plans/m30-fast-start.md).
 *
 * The graphics driver needs about 200 ms to make a device, so no start of a new process can be fast. A "spare" is a Conqueror process
 * without a window on the screen that has the device, the hidden window and the fonts. The next start gives its command line to the
 * spare and ends. The spare reads the saved state only then, so nothing in it is old. One spare exists for each program file, state
 * folder and set of CONQUEROR_ and BARE_ variables. Linux and macOS: no spare, all functions do nothing. */
#ifndef CONQUEROR_PLAT_SPARE_H
#define CONQUEROR_PLAT_SPARE_H

#include "plat_base.h"

/* The first thing in main: gives the command line and the current folder of this process to a spare. True: a spare took them, and this
 * process must end. False: no spare, or this start must not use one (an administrator, a capture or a test). */
bool plat_spare_hand(void);

/* In the spare. claim: false when a spare is there already (end the process). wait: returns true when a start came. The arguments and the
 * current folder of that start are the ones of this process then. False: the system or plat_spare_quit wants the spare to end. */
bool plat_spare_claim(void);
bool plat_spare_wait(void);

/* Starts a spare without a wait, if there is none. */
void plat_spare_start(void);

/* Ends the waiting spares of this program file (an update, the end of the setting). */
void plat_spare_quit(void);

/* For a process without a window that works on its own (--get-media). True: setup or plat_spare_quit wants it to end, as a waiting spare.
 * The first call makes the hidden window, so call it often and always on the same thread. */
bool plat_spare_told_to_quit(void);

/* The time (plat_time_now) at which the start that the spare got began, or 0. */
uint64_t plat_spare_began(void);

#endif
