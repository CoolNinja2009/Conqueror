/* plat_link.h: shortcut files (.lnk on Windows) that the user makes (see plat_base.h).
 *
 * Create shortcut, Paste shortcut and a drop with Alt use this function. plat_shell.h reads the target of a
 * shortcut. */
#ifndef CONQUEROR_PLAT_LINK_H
#define CONQUEROR_PLAT_LINK_H

#include "plat_base.h"

/* Makes the shortcut file lnk (a full path that does not exist yet) that opens target. Returns 0, or an error
 * code (PLAT_ERR_* or the system's code). */
uint32_t plat_link_create(const PlatChar *lnk, const PlatChar *target);

/* Makes name a second name of the file existing. Returns 0 or an error code. */
uint32_t plat_link_hard(const PlatChar *name, const PlatChar *existing);

#endif
