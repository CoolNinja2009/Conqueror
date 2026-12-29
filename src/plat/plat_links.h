/* plat_links.h: magnet links and .torrent files of other programs open in Conqueror (see plat_base.h). The user turns it
 * on in Settings > Files. Only values of this user change, and no choice that the user made in Windows. */
#ifndef CONQUEROR_PLAT_LINKS_H
#define CONQUEROR_PLAT_LINKS_H

#include "plat_base.h"

bool plat_links_can(void);        /* false: this system has no code for it */
bool plat_links_on(void);         /* on, for this copy of the program */
/* Windows uses Conqueror at once when no other program has these links. Else it asks at the next click, or the user selects
 * Conqueror in plat_links_choose. Off removes only what on wrote. */
bool plat_links_set(bool on);
void plat_links_choose(void);     /* the page Default apps of the system */

#endif
