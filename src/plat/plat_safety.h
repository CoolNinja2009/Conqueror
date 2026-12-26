/* plat_safety.h: safety and recovery (docs/plans/m14-locked-files.md): the programs that use a file (Windows: the
 * Restart Manager), the Recycle Bin folders, the snapshots of a volume (shadow copies), the start of the elevated
 * helper and the cloud pin state. The purge of a Recycle Bin item is in plat_fileop.h, next to its restore. */
#ifndef CONQUEROR_PLAT_SAFETY_H
#define CONQUEROR_PLAT_SAFETY_H

#include "plat_base.h"
#include "plat_file.h"
#include "plat_proc.h"
#include "plat_sync.h"

/* ---- the programs that use a file ------------------------------------------------------------------------------ */

typedef enum PlatLockerKind {
    PLAT_LOCKER_OTHER = 0,
    PLAT_LOCKER_WINDOW,       /* a program with a main window */
    PLAT_LOCKER_SERVICE,      /* a Windows service */
    PLAT_LOCKER_EXPLORER,     /* Windows Explorer */
    PLAT_LOCKER_CONSOLE,      /* a console program */
    PLAT_LOCKER_CRITICAL      /* a part of Windows that must not be closed */
} PlatLockerKind;

typedef struct PlatLocker {
    uint32_t pid;
    uint64_t started;         /* the start time of the process (FILETIME): with pid, it names one process */
    PlatLockerKind kind;
    bool self;                /* this process */
    char name[256];           /* UTF-8: the name of the program, as Windows gives it */
} PlatLocker;

/* The programs that have one of the files open. Writes at most cap of them to out and returns how many there are,
 * or -1 and the last error on failure. Windows: RmStartSession, RmRegisterResources, RmGetList, RmEndSession. */
int plat_lockers(const PlatChar *const *paths, int n, PlatLocker *out, int cap);

/* Brings the main window of the process to the front. False when the process is not the same (pid and start
 * time) or has no visible window. */
bool plat_locker_front(uint32_t pid, uint64_t started);

/* Asks the process to close, as a shutdown of Windows does: the program can ask to save its work, and it can
 * refuse. It never ends the process by force. Blocks until the program has closed or refused (up to some 30 s):
 * call it on a worker thread. Returns 0, or a Win32 error (ERROR_FAIL_SHUTDOWN: the program did not close). */
uint32_t plat_locker_close(uint32_t pid, uint64_t started);

/* Asks all processes with one of these program names ("brave.exe") to close, as the close button of their windows does,
 * and then as a shutdown of Windows does. Never by force, never this process. Waits until they are gone, at most
 * wait_ms, or until *stop is not 0: a program can ask the user to save. Returns how many names still run. Blocks. */
int plat_apps_close(const char *const *names, int n, uint32_t wait_ms, PlatAtomic *stop);

/* ---- the Recycle Bin folders --------------------------------------------------------------------------------- */

/* The Recycle Bin folders of this user: "<drive>:\$Recycle.Bin\<SID>" for each local drive that has one. A malloc
 * array of malloc strings (free each and the array). Returns the count. */
int plat_recycle_bins(PlatChar ***out);

/* One item of a trash that has no "$I" records. */
typedef struct PlatRecycled {
    const PlatChar *recycled, *original;    /* where it is now, and where it was before the delete */
    uint64_t size, deleted;                 /* bytes, and the time of the delete (FILETIME, UTC) */
    bool dir;
} PlatRecycled;
/* Gives each item of a folder of plat_recycle_bins to fn (return false to stop). Returns the count, or -1 when the
 * folder has "$I" records, which recover.c reads itself. Windows: always -1. Linux: a trash folder with files/ and info/. */
typedef bool (*PlatRecycledFn)(void *user, const PlatRecycled *item);
int plat_recycle_list(const PlatChar *bin, PlatRecycledFn fn, void *user);
/* Tells the shell that the Recycle Bin changed (its icon on the desktop). */
void plat_recycle_changed(void);

/* ---- snapshots ----------------------------------------------------------------------------------------------- */

/* The roots of the snapshots of the volume that holds path, each with a separator at the end (Windows:
 * "\\?\GLOBALROOT\Device\HarddiskVolumeShadowCopy3\", the shadow copies with the serial number of that volume).
 * The root of the volume itself goes to volume (cap characters). A malloc array of malloc strings. Returns the
 * count (0 when there are none, or when this user cannot list them). */
int plat_snapshot_roots(const PlatChar *path, PlatChar *volume, int cap, PlatChar ***out);

/* Copies one file (a version in a snapshot) to a new file, with no replace. Returns 0 or a Win32 error. */
uint32_t plat_copy_version(const PlatChar *from, const PlatChar *to);

/* ---- the elevated helper ------------------------------------------------------------------------------------- */

/* Starts exe with params as an administrator (Windows: ShellExecuteExW with the verb "runas", so UAC asks), waits
 * until it ends and gives its exit code. Blocks: call it on a worker thread. owner: the window for the prompt, or
 * NULL. Returns 0 when the program ran, PLAT_ERR_CANCELLED when the user said no, or another error. */
uint32_t plat_run_elevated(const PlatChar *exe, const PlatChar *params, void *owner, uint32_t *exit_code);

/* The same start, with no wait: the process, or NULL and *err (PLAT_ERR_CANCELLED when the user said no). The call
 * blocks while the prompt shows. plain: start it with no prompt and no new rights (tests). */
PlatProc *plat_start_elevated(const PlatChar *exe, const PlatChar *params, void *owner, bool plain, uint32_t *err);
/* One end of a pipe for a helper that cannot inherit handles (an elevated process). Conqueror is the server: this
 * process reads (host_reads) or only holds the write end. One client only, on this PC only. plat_admin_pipe_ready
 * gives 1 when the process pid is the client, 0 while no client is there, and -1 when another process connected or
 * the pipe failed. After 1, plat_pipe_available, plat_file_read and plat_file_close work as for plat_pipe. */
PlatFile *plat_admin_pipe(const PlatChar *name, bool host_reads);
int plat_admin_pipe_ready(PlatFile *pipe, uint32_t pid);
/* In the helper: opens the client end as an inheritable handle. It fails with PLAT_ERR_ACCESS_DENIED when the server
 * is a process of a different user (an administrator account that is not the account of the user). */
PlatFile *plat_admin_pipe_open(const PlatChar *name, bool host_reads);
/* True when this process runs as an administrator (elevated). */
bool plat_is_elevated(void);

/* ---- cloud files --------------------------------------------------------------------------------------------- */

/* True when path is in the folder of a cloud provider (Windows: a sync root of the cloud files API, OneDrive and
 * others). The folders of instant files and of seeds are not such a folder. */
bool plat_cloud_root(const PlatChar *path);

/* Sets the pin state of a cloud file or folder (with all its items). keep: "Always keep on this device" (the
 * provider downloads it). Not keep: "Free up space" (the provider removes the local copy and keeps it online).
 * Returns 0 or a Win32 error (ERROR_CLOUD_FILE_NOT_IN_SYNC_ROOT: not a cloud item). Windows: CfSetPinState. */
uint32_t plat_cloud_pin(const PlatChar *path, bool keep);

#endif
