/* instant.h: instant files. A copy shows all its files in the target folder at once, programs can open them, and the
 * bytes follow. The design is docs/plans/m22-instant-files.md, the measurements are docs/notes/instant-files.md.
 *
 * Conqueror looks through the sources (instant_scan) and writes a job into <state folder>/instant/<id>/. The program
 * ConquerorInstant does the job (instant_serve), so a copy continues when Conqueror closes. The two talk only through
 * files in the job folder:
 *
 *   job      the items, written one time by Conqueror
 *   status   the present state, written about each 100 ms by the helper
 *   done     the numbers of the items that need no more work, so that a job can continue
 *   roots    the file ids of the folders that show the items, so that a renamed folder is found
 *   moves    items that a program moved before they were complete (Linux)
 *   stop     a request of Conqueror to stop
 *
 * The file <state folder>/instant/end asks the helper itself to end (instant_end_helper).
 *
 * Any problem that instant_scan finds makes an ordinary copy of the job. All code here is portable: the part that the
 * system does is in plat/plat_instant.h. */
#ifndef CONQUEROR_INSTANT_H
#define CONQUEROR_INSTANT_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#include "fastcopy.h"
#include "plat/plat_base.h"
#include "plat/plat_sync.h"

typedef enum InstantState {
    INSTANT_NONE,
    INSTANT_STARTING,      /* the helper makes the items */
    INSTANT_COPYING,       /* all items are there, and the bytes follow */
    INSTANT_NO_SOURCE,     /* as COPYING, but the drive of the source is away */
    INSTANT_NO_TARGET,     /* the drive of the target is away */
    INSTANT_DISK_FULL,     /* as COPYING, but the target has no space */
    INSTANT_FINISHING,     /* all bytes are there. The last items become ordinary files */
    INSTANT_DONE,          /* only ordinary files are left, and the helper needs the source no longer */
    INSTANT_STOPPED,       /* as DONE after a stop: only the items that were complete are left */
    INSTANT_REFUSED,       /* the system did not take the job. Nothing was made: make an ordinary copy */
} InstantState;
static inline bool instant_ended(uint32_t s) { return s >= INSTANT_DONE; }

typedef struct InstantStatus {
    uint32_t magic, state;
    uint32_t error;                /* PLAT_ERR_: why the job was refused, or the last problem */
    uint32_t pid;                  /* the helper */
    uint64_t when;                 /* the time of this record (file time) */
    uint64_t bytes, total;
    uint32_t files, files_total;   /* complete files, all files */
    uint32_t failed;               /* files that could not be copied. They are not in the target */
    wchar_t  failed_name[128];     /* the first one */
    uint32_t sum;
} InstantStatus;

/* ---- the job, in Conqueror --------------------------------------------------------------------------------------- */

typedef struct InstantPlan InstantPlan;
typedef struct InstantTotals { uint64_t bytes, largest; uint32_t files, folders; bool slow_source; } InstantTotals;

/* Looks through the items from[0..n) for a copy into the folder dest. Each item keeps its name, and dest has no item with
 * one of these names. NULL when an ordinary copy must do the job; *why (can be NULL) then has the reason. It reads the
 * disk, so call it on a worker thread. cancel can be NULL. */
InstantPlan  *instant_scan(const wchar_t *const *from, int n, const wchar_t *dest, PlatAtomic *cancel, PlatErr *why);
InstantTotals instant_totals(const InstantPlan *p);
/* Whether the user gains something: a copy that is ready in a moment stays an ordinary copy. */
bool          instant_worth(const InstantTotals *t);
/* Writes the job for the helper. */
bool          instant_submit(InstantPlan *p, const wchar_t *state_dir, uint64_t *id);
void          instant_plan_free(InstantPlan *p);

/* Starts the helper exe for state_dir. A second helper ends at once. */
bool instant_launch(const wchar_t *exe, const wchar_t *state_dir);
/* The jobs on the disk. Returns their number, up to cap. */
int  instant_jobs(const wchar_t *state_dir, uint64_t *ids, int cap);
/* False when the job was removed (instant_forget). */
bool instant_exists(const wchar_t *state_dir, uint64_t id);
bool instant_status(const wchar_t *state_dir, uint64_t id, InstantStatus *out);
/* Some of the files that the helper copies at this time. */
bool instant_now(const wchar_t *state_dir, uint64_t id, FastFile now[FASTCOPY_LANES]);
bool instant_stop(const wchar_t *state_dir, uint64_t id);
/* Removes a job that has ended. It does nothing to a job that has not. */
bool instant_forget(const wchar_t *state_dir, uint64_t id);
/* The target folder of a job, the paths of its top items (from and to) and the time of its start (file time). free() each
 * string and both lists. */
typedef struct InstantItems { wchar_t *dest, **from, **to; int n; uint64_t begun; } InstantItems;
bool instant_items(const wchar_t *state_dir, uint64_t id, InstantItems *out);
void instant_items_free(InstantItems *it);

/* ---- the helper --------------------------------------------------------------------------------------------------- */

typedef struct InstantOptions {
    uint32_t limit_kb;             /* for tests and demonstrations: reads of the source per second, 0 = no limit */
    uint32_t idle_ms;              /* ends when no job is left for this time (0: 3 seconds) */
    const wchar_t *exe;            /* this program, for the start at sign-in. NULL: no start at sign-in */
    PlatAtomic *quit;              /* ends early when it is not 0. The jobs can continue later. Can be NULL */
} InstantOptions;
/* Does the jobs in state_dir until none is left. Returns at once when another helper works on this folder. */
int instant_serve(const wchar_t *state_dir, const InstantOptions *o);

/* ---- for the setup program ---------------------------------------------------------------------------------------- */

/* The number of jobs that have not ended. */
int  instant_unended(const wchar_t *state_dir);
/* Ends the helper, so that its program file can be replaced. The jobs continue when a helper starts again, and until then
 * no program can open the files that have no bytes. False when the helper still runs after wait_ms. */
bool instant_end_helper(const wchar_t *state_dir, uint32_t wait_ms);
/* Stops all jobs and does the work of the stop. The complete files stay. Returns the number of jobs that could not end in
 * wait_ms, for example because the drive of the target is away. */
int  instant_stop_all(const wchar_t *state_dir, const InstantOptions *o, uint32_t wait_ms);

#endif
