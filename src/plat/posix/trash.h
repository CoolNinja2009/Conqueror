/* trash.h: the system's trash, for the file operation engine (linux/trash.c, later mac/). */
#ifndef CONQUEROR_PX_TRASH_H
#define CONQUEROR_PX_TRASH_H

#include "posix.h"

/* Moves an item to the trash. *made: its path there, from malloc. 0 or an errno value. */
int px_trash(const char *path, PlatAtomic *cancel, void (*on_bytes)(void *user, uint64_t n), void *user, char **made);
/* Copies an item with all its items to a new name, for a trash on another file system. */
int px_copy_tree(const char *from, const char *to, PlatAtomic *cancel, void (*on_bytes)(void *user, uint64_t n), void *user);

#endif
