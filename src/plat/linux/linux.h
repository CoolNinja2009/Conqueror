/* linux.h: what the files of src/plat/linux/ share. */
#ifndef CONQUEROR_PLAT_LINUX_H
#define CONQUEROR_PLAT_LINUX_H

#include "../posix/posix.h"

/* One line of the mount table. */
typedef struct LxMount {
    dev_t dev;
    bool read_only;
    char type[40];
    char root[1024];                  /* the folder of the file system that is mounted ("/" for all of it) */
    char path[1024];                  /* where it is mounted */
    char source[1024];                /* the device or the server */
} LxMount;
int            lx_mounts(LxMount **out);                               /* free the table with free() */
int            lx_mounts_of(const char *file, LxMount **out);          /* the same from a copy of mountinfo (tests) */
const LxMount *lx_mount_of(const LxMount *m, int n, const char *path);
bool           lx_mount_at(const char *path, LxMount *out);            /* from a table that is at most one second old */
bool           lx_is_network(const char *type);
bool           lx_disk_dir(const LxMount *m, char *out, size_t cap);   /* "/sys/devices/.../block/sda" */
bool           lx_label(const LxMount *m, wchar_t *out, int cap);      /* the label of the volume */

#endif
