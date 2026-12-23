/* care.c: the care of plat_care.h is for Windows. Linux has none of it: the view shows no tile for it. */
#include "../plat_care.h"

#include <stdio.h>

int plat_disk_seek(int number) { (void)number; return -1; }
PlatWeekly plat_weekly_optimize(const char *mount) { (void)mount; return PLAT_WEEKLY_UNKNOWN; }
void plat_kept_space(PlatKept *out) { *out = (PlatKept){ 0 }; out->hibernate_on = -1; }
int plat_disks_sleep(void) { return -1; }
bool plat_disks_sleep_set(int minutes) { (void)minutes; return false; }
bool plat_care_page(PlatCarePage page) { (void)page; return false; }
bool plat_pack_can(const PlatChar *folder, char *why, size_t cap) {
    (void)folder;
    if (why && cap) snprintf(why, cap, "This isn't available on this system.");
    return false;
}
PlatPackJob *plat_pack_start(const PlatChar *folder, PlatPack how, void (*wake)(void)) { (void)folder; (void)how; (void)wake; return NULL; }
void plat_pack_info(PlatPackJob *j, PlatPackInfo *out) { (void)j; *out = (PlatPackInfo){ .state = PLAT_PACK_FAILED }; }
void plat_pack_stop(PlatPackJob *j) { (void)j; }
void plat_pack_free(PlatPackJob *j) { (void)j; }
#ifdef CONQUEROR_DEV_TOOLS
void plat_pack_test_fault(const PlatChar *name) { (void)name; }
#endif
