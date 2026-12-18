/* plat_safety.h: safety and recovery (docs/plans/m14-locked-files.md): the programs that use a file (Windows: the
 * Restart Manager), the Recycle Bin folders, the snapshots of a volume (shadow copies), the start of the elevated
 * helper and the cloud pin state. The purge of a Recycle Bin item is in plat_fileop.h, next to its restore. */
#ifndef CONQUEROR_PLAT_SAFETY_H
#define CONQUEROR_PLAT_SAFETY_H

#include "plat_base.h"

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

/* ---- the Recycle Bin folders --------------------------------------------------------------------------------- */

/* The Recycle Bin folders of this user: "<drive>:\$Recycle.Bin\<SID>" for each local drive that has one. A malloc
 * array of malloc strings (free each and the array). Returns the count. */
int plat_recycle_bins(PlatChar ***out);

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

/* True when this process runs as an administrator (elevated). */
bool plat_is_elevated(void);

/* ---- cloud files --------------------------------------------------------------------------------------------- */

/* True when path is in the folder of a cloud provider (Windows: a sync root of the cloud files API, OneDrive and
 * others). */
bool plat_cloud_root(const PlatChar *path);

/* Sets the pin state of a cloud file or folder (with all its items). keep: "Always keep on this device" (the
 * provider downloads it). Not keep: "Free up space" (the provider removes the local copy and keeps it online).
 * Returns 0 or a Win32 error (ERROR_CLOUD_FILE_NOT_IN_SYNC_ROOT: not a cloud item). Windows: CfSetPinState. */
uint32_t plat_cloud_pin(const PlatChar *path, bool keep);

#endif
