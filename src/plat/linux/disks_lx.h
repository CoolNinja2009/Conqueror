/* disks_lx.h: what disks.c (the list), disks_session.c (the changes) and disks_admin.c (the copy as root) share.
 * The interface for the rest of Conqueror is plat_disks.h. */
#ifndef CONQUEROR_DISKS_LX_H
#define CONQUEROR_DISKS_LX_H

#include "../plat_disks.h"
#include "dbus.h"
#include "linux.h"

#define UD_NAME  "org.freedesktop.UDisks2"
#define UD_PATH  "/org/freedesktop/UDisks2"
#define MIB      (1024u * 1024u)
#define GIB      (1024u * MIB)
#define DISK_GUID_MOVING "7061726d-6f76-4500-8000-6d6f76696e67"        /* the type of a partition in the middle of a move of disk-manage */

/* What a partition has on Linux and DiskPartInfo does not show. */
typedef struct LxPart {
    char obj[200];             /* the block object of the partition */
    char fs_obj[200];          /* the object with the file system: obj, or the open part of LUKS */
    char id[24];               /* the type of the file system as UDisks2 names it ("vfat"), "" */
    char uuid[72];             /* the UUID of the file system */
    char why[96];              /* not "": only for reading, with the reason (LVM, RAID, btrfs with more devices) */
    dev_t dev, fs_dev;         /* fs_dev: the device of fs_obj */
    uint64_t fs_size;          /* 0: not known */
    bool has_fs;               /* fs_obj has the Filesystem interface */
    bool fstab;                /* /etc/fstab or /etc/crypttab names it */
} LxPart;
typedef struct LxDisk {
    char obj[200], drive[200];
    char why[96];              /* as LxPart.why, for a disk without a partition table */
    dev_t dev;
    uint64_t seq;              /* the diskseq of the kernel: another number for each disk that arrives, also in the same place. 0: not known */
    bool loop, whole;          /* whole: a file system without a partition table. It is part 1, and there is no table to change */
    uint64_t ext_start, ext_end;       /* MBR: the extended partition, else 0 */
    LxPart *parts;             /* parallel to DiskInfo.parts */
} LxDisk;
typedef struct LxDisks { DiskList *list; LxDisk *x; } LxDisks;

/* All disks from one call of UDisks2. health: also the SMART attributes that UDisks2 has in memory. False and *err without UDisks2. */
bool lx_disks_read(LxBus *c, LxDisks *out, bool health, uint32_t *err);
bool lx_disks_sys(LxDisks *out, uint32_t *err);                        /* the map from /sys/block, without UDisks2 */
void lx_disks_free(LxDisks *d);
/* From an answer of GetManagedObjects. The tests call it too. */
bool lx_disks_of(const LxVal *objects, LxDisks *out);
void lx_disk_health(LxBus *c, const LxVal *objects, const char *drive, DiskHealth *h);     /* c NULL: only the properties */

bool lx_disk_copy(DiskInfo *to, const DiskInfo *from);
void lx_disk_clear(DiskInfo *d);
/* The same disk with the same partitions. Else why gets one sentence. A logical partition of an MBR can change its number. */
bool lx_disk_same(const DiskInfo *was, const DiskInfo *is, char *why, size_t cap);
bool lx_disk_same_head(const DiskInfo *was, const DiskInfo *is, char *why, size_t cap);    /* without the partitions */

/* The devices that the running system needs: the disks below its folders and its swap, through LUKS, LVM, RAID, btrfs and loops. */
typedef struct LxDevs { dev_t d[256]; int n; bool unknown; } LxDevs;   /* unknown: the root folder has no device that Conqueror can follow */
void lx_system_devs(LxDevs *s);
bool lx_devs_has(const LxDevs *s, dev_t d);

/* Facts of the kernel about a device number. */
bool lx_sys_text(dev_t dev, const char *file, char *out, size_t cap);  /* one line of /sys/dev/block/M:m/<file> */
bool lx_sys_dir(dev_t dev, char *out, size_t cap);
/* The serial number that the kernel has for this disk. True when it is the expected one. An expected "" is true only when there is none. */
bool lx_sys_serial_is(dev_t dev, const char *want);
bool lx_loop_serial(dev_t dev, char *out, size_t cap);                 /* a loop device: the identity of its file */

/* A reply, or NULL with name and text of the error. ms -1: no limit. The arguments are in m, which the call takes. */
LxVal *lx_ud_call(LxBus *c, LxMsg *m, int ms, char *name, size_t name_cap, char *text, size_t text_cap);
LxMsg *lx_ud_msg(const char *path, const char *iface, const char *method);
LxVal *lx_ud_objects(LxBus *c, uint32_t *err);

/* The folder before /sys, /proc and /run. "" except in the tests. */
extern const char *lx_disks_root;

/* ---- the copy as root (disks_admin.c) ---- */

/* ConquerorAdmin disks <socket>: reads one job from the socket, compares the disks with it, and runs partclone. Returns an exit code. */
int lx_disks_admin(const char *socket_path);
/* The name of the partclone program for a file system ("ext4": "partclone.ext4"). Unknown: a copy of all blocks to a device (partclone.dd) or
 * to an image (partclone.imager). */
const char *lx_partclone_for(const char *id, bool image);
/* A program of the system in a fixed list of folders. PATH does not count, because root runs it, and Debian hides sbin from users. */
bool lx_tool(const char *name, char *out, size_t cap);
/* The job of the session as one JSON line. */
typedef struct LxAdminPart { int number; uint64_t start, length; char guid[40], fs[24]; bool swap; } LxAdminPart;
typedef struct LxAdminDisk {
    char path[64], serial[128], guid[40], style[8];
    uint64_t size, seq;
    LxAdminPart *parts;
    int n;
} LxAdminDisk;
typedef struct LxAdminJob {
    char op[12];               /* "clone", "backup", "restore" */
    LxAdminDisk disk, target;  /* backup: disk is the source. restore: disk is the target. clone: both */
    int part;
} LxAdminJob;
char *lx_admin_job_write(const LxAdminJob *j);                         /* malloc */
bool lx_admin_job_read(const char *line, LxAdminJob *j);               /* false: not a valid job. Nothing is guessed */
void lx_admin_job_free(LxAdminJob *j);
bool lx_admin_disk_of(LxAdminDisk *out, const DiskInfo *d, const LxDisk *x);

/* The head of an image of partclone. False: not an image, or a version that is not known. */
typedef struct LxImage { char fs[17]; uint64_t device_size, used_blocks, blocks; uint32_t block; } LxImage;
bool lx_image_head(int fd, LxImage *out);
double lx_partclone_percent(const char *text);                         /* "Completed:  12.34%", else -1 */

/* ---- text ---- */

typedef struct LxText { char *s; size_t n, cap; bool failed; } LxText;
void lx_put(LxText *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void lx_put_json(LxText *t, const char *s);                            /* a JSON string with its quotes, or null for NULL */

#endif
