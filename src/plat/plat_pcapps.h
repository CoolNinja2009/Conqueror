/* plat_pcapps.h: the installed apps, the startup apps and the disk files of WSL and Docker of this PC (../pcapps.h). Windows only: on the other
 * systems the lists are empty (posix/pcapps.c). The lists are malloc arrays. Call the reads on a worker. */
#ifndef CONQUEROR_PLAT_PCAPPS_H
#define CONQUEROR_PLAT_PCAPPS_H

#include "../pcapps.h"
#include "plat_base.h"
#include "plat_proc.h"
#include "plat_sync.h"

/* Entries that Windows Settings hides (parts of the system, updates) are not in the list. */
PcApp *plat_pc_apps(int *n);
/* The entry is still there: the app is installed. */
bool plat_pc_app_there(const char *id);
/* An entry has this name: the app is installed, also with a new key after an update. */
bool plat_pc_name_there(const char *name);
/* The bytes of the files below a folder. It reads names only and never goes into a link. *stop ends it (the result is then 0). */
uint64_t plat_pc_folder_bytes(const char *folder, PlatAtomic *stop);
/* The bytes of the downloads of Windows Update (SoftwareDistribution\Download), as above. */
uint64_t plat_pc_update_bytes(PlatAtomic *stop);
/* The own uninstaller of the app, as the user starts it in Settings: with its windows, and with the prompt of Windows when it asks for one. NULL and
 * *err on failure (PLAT_ERR_CANCELLED when the user said no). */
PlatProc *plat_pc_uninstall(const PcApp *a, void *owner, uint32_t *err);

PcStart *plat_pc_starts(int *n);
/* The switch of Task Manager, for an entry of this user only (`mine`). The entry itself does not change. Returns 0 or an error. */
uint32_t plat_pc_start_set(const PcStart *s, bool on);

PcDisk *plat_pc_disks(int *n);
/* The programs that this user started from Explorer, the taskbar or the Start menu: the name of the shortcut (without .lnk), the .exe or the app ID,
 * and the time of the last start in seconds since 1970. Call it on a worker. */
void plat_pc_app_uses(void (*each)(void *user, const char *name, int64_t when), void *user);

#endif
