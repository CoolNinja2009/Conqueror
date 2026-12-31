/* spare.c: no process waits for the next start on Linux and macOS (plat_spare.h). */
#include "../plat_spare.h"

bool plat_spare_hand(void) { return false; }
bool plat_spare_claim(void) { return false; }
bool plat_spare_wait(void) { return false; }
void plat_spare_start(void) {}
void plat_spare_quit(void) {}
bool plat_spare_told_to_quit(void) { return false; }
uint64_t plat_spare_began(void) { return 0; }
