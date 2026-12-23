/* disks_fake.c: the session functions of plat_disks.h for tests/test_disks_job.c, while src/plat/ has none for this system.
 * A session never opens: it answers as a user who says no to the administrator prompt. */
#include "plat/plat_disks.h"

PlatDiskSession *plat_disks_session(void *owner, uint32_t *err) {
    (void)owner;
    if (err) *err = PLAT_ERR_CANCELLED;
    return NULL;
}
bool plat_disks_send(PlatDiskSession *s, const char *line) { (void)s; (void)line; return false; }
int plat_disks_receive(PlatDiskSession *s, char *buf, int cap, uint32_t ms) { (void)s; (void)buf; (void)cap; (void)ms; return -1; }
void plat_disks_close(PlatDiskSession *s) { (void)s; }
