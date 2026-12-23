/* plat_vdisk.h: attach and detach a virtual disk or an ISO file (docs/notes/disks-image-protocol.md). Each call can take some seconds:
 * call it on a worker. */
#ifndef CONQUEROR_PLAT_VDISK_H
#define CONQUEROR_PLAT_VDISK_H

#include "plat_base.h"

typedef enum PlatVdiskEnd {
    PLAT_VDISK_OK = 0,
    PLAT_VDISK_BAD,            /* not a file that this system can attach */
    PLAT_VDISK_RIGHTS,         /* it needs administrator rights */
    PLAT_VDISK_IN_USE,         /* a program has a file of the virtual disk open, or uses the file of the disk */
    PLAT_VDISK_THERE,          /* it is attached already */
    PLAT_VDISK_NOT_THERE,      /* a detach of a disk that is not attached */
    PLAT_VDISK_FAILED          /* *err has the error of the system */
} PlatVdiskEnd;

/* The name can be one that this system attaches. *rights: with administrator rights only. */
bool plat_vdisk_can(const PlatChar *path, bool *rights);
/* mount: the first drive or folder of the disk, "" when there is none (UTF-8). A detach takes the volumes first, so no open file loses data. */
PlatVdiskEnd plat_vdisk_attach(const PlatChar *path, char *mount, size_t cap, uint32_t *err);
PlatVdiskEnd plat_vdisk_detach(const PlatChar *path, uint32_t *err);
/* The code of the disk protocols for an end: "in_use", "denied" and so on. NULL for PLAT_VDISK_OK. */
const char *plat_vdisk_code(PlatVdiskEnd e);

#endif
