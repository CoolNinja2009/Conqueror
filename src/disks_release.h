/* disks_release.h: a build that only looks at disks (CONQUEROR_DISK_WRITES=OFF in CMakeLists.txt). No system calls.
 *
 * Such a build has no program that writes to a disk. Three places also refuse each change: disk_can() for the view, disks_read.c before a
 * request goes out, and ConquerorAdmin for each request that comes in. The list below has the reads. All other operations are changes. */
#ifndef CONQUEROR_DISKS_RELEASE_H
#define CONQUEROR_DISKS_RELEASE_H

#include <stdbool.h>
#include <string.h>

#define DISKS_LOOK_TEXT "This version of Conqueror shows disks but doesn't change them."

static inline bool disks_look_only(void) {
#ifdef CONQUEROR_DISKS_LOOK_ONLY
    return true;
#else
    return false;
#endif
}

/* The operation reads and changes nothing. */
static inline bool disks_look_op(const char *op) {
    static const char *const reads[] = { "facts", "identify", "fs_list", "fs_read", "fs_extract", "table", "boot", "sectors", "map", "who", "file", "scan",
                                         "speed", "speed_file", "smart", "selftest", "check", "events", "start_entries", "users" };
    for (size_t i = 0; op && i < sizeof reads / sizeof *reads; i++) if (!strcmp(op, reads[i])) return true;
    return false;
}

#endif
