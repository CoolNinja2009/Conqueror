/* plat_session.h: the end of the session of the user, and a hold on it while a backup must run first (see plat_base.h). The hold never
 * stops a forced or critical end. All functions run on the window's thread.
 *
 * plat_session_end is the only call that ends a session for the jobs of "Back up, then turn off". The app gives it to shutjobs.c as a
 * function, so that a test gives a false one. */
#ifndef CONQUEROR_PLAT_SESSION_H
#define CONQUEROR_PLAT_SESSION_H

#include <stdint.h>

#include "plat_base.h"

typedef enum PlatEnd { PLAT_END_OFF = 0, PLAT_END_RESTART, PLAT_END_SIGNOUT } PlatEnd;

/* Asks the system to turn off, to restart or to sign out, without force. True when it starts to. */
bool plat_session_end(PlatEnd how);

/* why (UTF-8): from now on the system asks the user before the session ends, and shows this text. NULL: no hold.
 * wake: called after the user tried to end the session during a hold. */
void plat_session_hold(const char *why, void (*wake)(void));

/* True one time after a try to end the session during a hold. *how: PLAT_END_SIGNOUT for a sign-out, else PLAT_END_OFF (Windows does
 * not tell a restart from a shut down). */
bool plat_session_tried(PlatEnd *how);

/* True while the system turns off, restarts or signs the user out. */
bool plat_session_is_ending(void);

/* The flags of WM_QUERYENDSESSION. False for a critical end and for an end by the Restart Manager: these must not wait. */
static inline bool plat_session_may_hold(uint64_t flags) { return !(flags & (0x40000000ull | 0x00000001ull)); }

#endif
