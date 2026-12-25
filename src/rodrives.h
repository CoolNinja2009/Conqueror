/* rodrives.h: drives that the system can't open (APFS, HFS+, ext4, XFS, Btrfs), as read-only locations with the path "drive://<key>/a/b".
 *
 * The UI thread gives the list of disks (rodrives_set). remote.c sends each call for such a location here, so tabs, search, open and copy use
 * the code of the remote locations. ConquerorDisk reads the partition (fs_list and fs_read, docs/notes/disks-read-protocol.md), and nothing here
 * can write to it.
 *
 * A read of a disk needs administrator rights. The question of the system comes only after rodrives_allow, which the UI calls for a click of the
 * user. Without it and without open rights, a call gives REMOTE_E_NEEDS_RIGHTS. No Bare and no system calls. */
#ifndef CONQUEROR_RODRIVES_H
#define CONQUEROR_RODRIVES_H

#include "disks_read.h"
#include "remote.h"

#define RODRIVE_LOC 0x80000000u              /* this bit in a location id: a drive, not a location of ConquerorRemote */
enum { RODRIVES_MAX = 24 };

typedef struct RoDrive {
    char url[64];                            /* "drive://<key>": the partition GUID, or a hash for MBR. It stays the same after a new connection */
    char name[160], fs[24];                  /* "Photos", "APFS". "Linux" until the first read tells the file system */
    char note[300];                          /* what the reader could not show, "" for nothing */
    uint64_t size;
    bool removable;
} RoDrive;

/* UI thread. The list can go away after the call. True when a drive came or went. */
bool rodrives_set(const DiskList *l);
bool rodrives_known(void);                   /* a list came */
int  rodrives_get(RoDrive *out, int cap);
bool rodrives_find(const char *url, RoDrive *out);
void rodrives_allow(void *owner);            /* the user opens a drive: the next open can show the question of the system */
void rodrives_quit(void);                    /* the calls that wait end */

/* True when Conqueror shows this partition as a drive. type: its name for the user until the first read. */
bool rodrives_wanted(const DiskInfo *d, const DiskPartInfo *p, const char **type);

/* The calls of remote.h. They block, so call them on a worker. */
bool rodrive_url(const char *url);
int  rodrive_open(const char *url, RemoteOpened *out, RemoteError *err);
int  rodrive_list(uint32_t loc, const char *path, RemoteListing *out, RemoteError *err);
int  rodrive_stat(uint32_t loc, const char *path, RemoteEntry *out, char *name, int name_cap, RemoteError *err);
int  rodrive_read(uint32_t loc, const char *path, uint64_t offset, uint64_t len, RemoteSink sink, void *user, RemoteError *err);
int  rodrive_refuse(RemoteError *err);       /* each change: REMOTE_E_READ_ONLY */

/* Tests and captures: other functions in the place of disk_read_start and disks_have_rights. NULL: the real ones. */
typedef DiskRead *(*RoReader)(const char *op, const DiskInfo *d, const DiskPartInfo *p, const char *args, void *owner);
void rodrives_reader(RoReader reader, bool (*rights)(void));

#endif
