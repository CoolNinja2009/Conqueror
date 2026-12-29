/* links.c: plat_links.h without code for this system: the desktop file of the package can have these types. */
#include "posix.h"

#include "../plat_links.h"

bool plat_links_can(void) { return false; }
bool plat_links_on(void) { return false; }
bool plat_links_set(bool on) { (void)on; return false; }
void plat_links_choose(void) {}
