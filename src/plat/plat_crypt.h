/* plat_crypt.h: unlock, lock and change of the password of an encrypted partition, as the user (docs/plans/m24-disk-suite.md, features 199
 * and 201). Linux only: linux/disks_crypt.c, through UDisks2. On Windows, BitLocker goes through the request `care` of the session.
 *
 * Each job runs on a thread of its own. It reads the disks again, and it does nothing when the partition is not the one of the list. */
#ifndef CONQUEROR_PLAT_CRYPT_H
#define CONQUEROR_PLAT_CRYPT_H

#include "plat_disks.h"

typedef enum PlatCryptStep { PLAT_CRYPT_UNLOCK, PLAT_CRYPT_LOCK, PLAT_CRYPT_PASSWORD } PlatCryptStep;
typedef struct PlatCrypt PlatCrypt;

/* part: the index in d->parts. password: for unlock, and the old one for a change. new_password: for a change. Else NULL. The job copies
 * the passwords and wipes the copies. wake: from the thread when the job ends, or NULL. NULL: no job started, and nothing changed. */
PlatCrypt *plat_crypt_start(const DiskInfo *d, int part, PlatCryptStep step, const char *password, const char *new_password, void (*wake)(void));
/* False while the job works. Then code is "" for success, or "password", "weak", "in_use", "mount" (unlocked, but not mounted), "identity",
 * "locked" (the running system uses it), "denied", "cancelled", "unsupported" or "engine". message: the text of the system, for details.
 * It never has a password. The two texts live until plat_crypt_free. */
bool plat_crypt_done(PlatCrypt *c, const char **code, const char **message);
void plat_crypt_free(PlatCrypt *c);        /* NULL-safe. A job in work goes on to its end */

#endif
