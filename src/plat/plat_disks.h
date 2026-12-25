/* plat_disks.h: the disks of the PC and the sessions that change them (docs/plans/m23-disk-manager.md).
 *
 * plat_disks_read needs no administrator rights and never writes. A change goes through a session, which speaks the line protocol
 * of docs/notes/disks-protocol.md. Text is UTF-8. All sizes and offsets are bytes. */
#ifndef CONQUEROR_PLAT_DISKS_H
#define CONQUEROR_PLAT_DISKS_H

#include "plat_base.h"

typedef enum DiskStyle { DISK_BLANK = 0, DISK_MBR, DISK_GPT, DISK_OTHER } DiskStyle;   /* OTHER: dynamic, Storage Spaces, RAID: only for reading */
typedef enum DiskBus { DISK_BUS_OTHER = 0, DISK_BUS_SATA, DISK_BUS_NVME, DISK_BUS_USB, DISK_BUS_SD, DISK_BUS_VIRTUAL } DiskBus;
typedef enum DiskPartKind {
    DISK_PART_DATA = 0, DISK_PART_EFI, DISK_PART_MSR, DISK_PART_RECOVERY, DISK_PART_SWAP, DISK_PART_MOVING, DISK_PART_OTHER
} DiskPartKind;
typedef enum DiskLevel { DISK_HEALTH_NONE = 0, DISK_HEALTH_GOOD, DISK_HEALTH_WATCH, DISK_HEALTH_FAILING } DiskLevel;

typedef struct DiskPartInfo {
    int number;                /* from 1, as the system counts */
    uint64_t start, length;
    DiskPartKind kind;
    char guid[40];             /* GPT: the partition GUID, lower case, no braces; else "" */
    char type[40];             /* GPT: the type GUID; MBR: "0x07" */
    char name[128];            /* the GPT name */
    char label[128], fs[24];   /* "NTFS", "exFAT", "ext4"; "" when not known */
    char mount[260];           /* Windows: "C:"; Linux: the first mount point; "" when none */
    uint64_t used, free;       /* both 0 when has_space is false */
    bool has_space, encrypted, locked;   /* locked: encrypted and not open */
    char crypt[12];            /* Linux, when encrypted: "LUKS" or "BitLocker" */
    bool system;               /* the running system starts from it or runs on it */
    bool logical;              /* MBR: in the extended partition */
} DiskPartInfo;

typedef struct DiskHealth {
    DiskLevel level;
    bool detailed;             /* the values below come from the disk. false: only the level of the system */
    bool needs_admin;          /* more details with administrator rights */
    int celsius;               /* -1: not known; also for each value below */
    int wear_percent;          /* 0 new, 100 at the end of the planned life */
    int64_t hours, bad_sectors, media_errors, unsafe_stops, bytes_written;
    char reason[160];          /* English, for WATCH and FAILING */
} DiskHealth;

typedef struct DiskInfo {
    int number;                /* Windows: PhysicalDrive number; Linux: the order in the list */
    char path[64];             /* "\\.\PhysicalDrive4", "/dev/sdb" */
    char model[128], serial[128], guid[40];
    uint64_t size;
    uint32_t sector, physical_sector;
    DiskBus bus;
    DiskStyle style;
    bool system, removable, read_only, offline;
    bool raw_volume;           /* Windows: no partition table, and a volume without a file system that Windows knows */
    uint64_t usable_start, usable_end;   /* where a partition can be */
    DiskHealth health;
    uint32_t error;            /* not 0: the disk is there but it cannot be read; the members after size can be empty */
    DiskPartInfo *parts;       /* in the order of start */
    int n_parts;
} DiskInfo;

typedef struct DiskList { DiskInfo *disks; int count; } DiskList;

/* Reads all disks. Slow with a disk that sleeps or fails: call it on a worker. NULL and *err when no disk can be listed at all. */
DiskList *plat_disks_read(uint32_t *err);
void plat_disks_free(DiskList *list);
/* A number that changes when a disk or a volume arrives or goes. Cheap: the UI thread calls it in each frame. */
uint32_t plat_disks_revision(void);

/* True when a session can start on this PC. Else why gets one English sentence for the log, and missing the program or package. */
bool plat_disks_can_change(char *missing, int cap);

typedef struct PlatDiskSession PlatDiskSession;
/* Starts the engine side. Windows: the UAC prompt, so it blocks: call it on a worker. NULL and *err (PLAT_ERR_CANCELLED: the user said no). */
PlatDiskSession *plat_disks_session(void *owner, uint32_t *err);
bool plat_disks_send(PlatDiskSession *s, const char *line);                /* one JSON object, without the end of the line */
/* The next line into buf, without its end. 1: a line. 0: none in ms. -1: the session ended. */
int plat_disks_receive(PlatDiskSession *s, char *buf, int cap, uint32_t ms);
void plat_disks_close(PlatDiskSession *s);                                 /* a job in work stops at a safe place. It does not wait for it */

#endif
