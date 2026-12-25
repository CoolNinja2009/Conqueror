/* plat_explorer.h: the process of the Windows taskbar and desktop: its memory, what it does now, and a restart (see plat_base.h,
 * docs/plans/m26-explorer-relief.md). Windows only. Nothing here needs an administrator. */
#ifndef CONQUEROR_PLAT_EXPLORER_H
#define CONQUEROR_PLAT_EXPLORER_H

#include "plat_base.h"

typedef struct PlatExplorer {
    uint32_t pid;
    uint64_t ram;                /* the RAM that only this process uses. 0: this Windows doesn't tell */
    uint64_t bytes;              /* its private memory, also outside the RAM */
    uint32_t threads, handles;
    uint64_t cpu_ms;
    int64_t age;                 /* seconds since its start */
} PlatExplorer;
/* False when there is no taskbar process, or Windows doesn't give the values. */
bool plat_explorer_read(PlatExplorer *out);

typedef struct PlatExplorerNow {
    bool screen_free;            /* no full-screen program and no presentation */
    bool folder_window, copy_window;
    uint64_t io;                 /* bytes read and written in 2 seconds */
} PlatExplorerNow;
/* What it does now. This waits for 2 seconds, so call it on a worker. */
bool plat_explorer_now(PlatExplorerNow *out);

/* Closes the process and starts it again. This waits, up to about a minute, so call it on a worker.
 *   force false: only asks it to close. When it does not close in 10 seconds, nothing changes and the result is PLAT_ERR_TIMEOUT.
 *   force true: then ends the process. The user asked for the restart.
 * PLAT_ERR_NOT_READY: the taskbar didn't come back. PLAT_ERR_ACCESS_DENIED: Conqueror runs as an administrator, and a new File Explorer
 * would have its rights too. PLAT_ERR_BUSY: a restart is already in work. */
PlatErr plat_explorer_restart(bool force);

#endif
