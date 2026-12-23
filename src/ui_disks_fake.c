/* ui_disks_fake.c: TEMPORARY. The functions of plat_disks.h that src/plat/ does not have yet, so the Disks view links. A session never
 * opens, so nothing can change a disk. The merge with the sessions of each system removes this file. */
#include "plat/plat_disks.h"

bool plat_disks_can_change(char *missing, int cap) { if (cap > 0) missing[0] = 0; return false; }
PlatDiskSession *plat_disks_session(void *owner, uint32_t *err) { (void)owner; if (err) *err = PLAT_ERR_NOT_SUPPORTED; return NULL; }
bool plat_disks_send(PlatDiskSession *s, const char *line) { (void)s; (void)line; return false; }
int plat_disks_receive(PlatDiskSession *s, char *buf, int cap, uint32_t ms) { (void)s; (void)buf; (void)cap; (void)ms; return -1; }
void plat_disks_close(PlatDiskSession *s) { (void)s; }

#ifndef _WIN32
DiskList *plat_disks_read(uint32_t *err) { if (err) *err = PLAT_ERR_NOT_SUPPORTED; return NULL; }
void plat_disks_free(DiskList *list) { (void)list; }
uint32_t plat_disks_revision(void) { return 0; }
#endif
