/* fusefs.h: what the two file systems of Conqueror share: instant files (instant.c) and seeds (seed.c). Both speak the protocol of
 * the kernel (linux/fuse.h) and need no library, only the program fusermount3 or fusermount. */
#ifndef CONQUEROR_PLAT_LINUX_FUSEFS_H
#define CONQUEROR_PLAT_LINUX_FUSEFS_H

#include "linux.h"

#include <linux/fuse.h>
#include <sys/stat.h>

#define NO_FLUSH (1u << 5)              /* FOPEN_NOFLUSH (Linux 5.16): a close does not wait for this process, so this process can end */

/* These files speak version 7.31 of the protocol (Linux 5.4), and each later kernel accepts it. The kernel refuses a reply
 * with another size, and linux/fuse.h of a later version has longer records. So the sizes of version 7.31 are here: new fields
 * always come at the end of a record. IN: the records before a name or before data. */
enum {
    MINOR = 31,
    OUT_ENTRY = 128, OUT_ATTR = 104, OUT_OPEN = 16, OUT_WRITE = 8, OUT_STATFS = 80, OUT_XATTR = 8, OUT_INIT = 64,
    OUT_INVAL_INODE = 24, OUT_INVAL_ENTRY = 16,
    IN_HEADER = 40, IN_CREATE = 16, IN_MKDIR = 8, IN_MKNOD = 16, IN_LINK = 8, IN_RENAME = 8, IN_RENAME2 = 16, IN_WRITE = 40,
    IN_SETXATTR = 8, IN_GETXATTR = 8, IN_FORGETS = 8
};
#define HOLDS(type, n) _Static_assert(sizeof(struct type) >= (n), "linux/fuse.h is older than version 7.31")
HOLDS(fuse_entry_out, OUT_ENTRY);
HOLDS(fuse_attr_out, OUT_ATTR);
HOLDS(fuse_open_out, OUT_OPEN);
HOLDS(fuse_statfs_out, OUT_STATFS);
HOLDS(fuse_init_out, OUT_INIT);
HOLDS(fuse_write_in, IN_WRITE);

void fuse_to_attr(const struct stat *s, struct fuse_attr *a);
bool fuse_program(char *out, int cap);
bool fuse_is_dead(const char *path);                 /* a mount whose program ended */
bool fuse_unmount(const char *path);
/* fusermount has the right to mount, and it gives the descriptor through a socket. With watch (auto_unmount) it waits and takes the
 * mount away when this process ends in any way. *comm is then the socket. 0 or an errno value. */
int  fuse_mount(const char *exe, const char *path, bool watch, int *dev, int *comm);

#endif
