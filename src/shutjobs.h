/* shutjobs.h: "Back up, then turn off" (feature 245 of docs/plans/m24-disk-suite.md): which jobs run, one after the other, the countdown,
 * and the end of the session. A job that is not good keeps the PC on. No Bare and no system calls: the caller runs the jobs, gives the
 * time and gives the function that ends the session, so that tests give a false one. */
#ifndef CONQUEROR_SHUTJOBS_H
#define CONQUEROR_SHUTJOBS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "disk_tasks.h"
#include "plat/plat_session.h"

enum { SHUT_COUNT_SECONDS = 60, SHUT_LATE_SECONDS = 30 };
typedef enum ShutState {
    SHUT_IDLE = 0,
    SHUT_ASK,             /* the user tried to turn off the PC: nothing starts before a yes */
    SHUT_RUN, SHUT_COUNT,
    SHUT_ENDED,           /* the system got the request */
    SHUT_FAILED,          /* the PC stays on: `why` tells the reason */
    SHUT_CANCELLED
} ShutState;

typedef struct ShutFlow {
    ShutState state;
    PlatEnd how;
    char id[TASK_MOST][17];
    int n, at;                 /* at: the job in work */
    double deadline;           /* SHUT_COUNT: the clock of the caller, in seconds. 0: not set yet */
    char why[400];
} ShutFlow;

typedef bool (*ShutEnd)(PlatEnd how);

/* The word of the command: "off" (also "" and NULL), "restart" or "signout". False: another word. */
bool shut_how(const char *word, PlatEnd *how);
/* The jobs that are due before the PC turns off. ask: wait for a yes before the first one. */
void shut_begin(ShutFlow *f, const DiskTasks *l, PlatEnd how, bool ask, int64_t now);
void shut_yes(ShutFlow *f);                               /* SHUT_ASK: go on */
const char *shut_job(const ShutFlow *f);                  /* SHUT_RUN: the ID of the job that runs now, else NULL */
void shut_done(ShutFlow *f);                              /* the job of shut_job ended well */
void shut_fail(ShutFlow *f, const char *name, const char *why);      /* it did not: the PC stays on */
/* why: a change of a disk or a copy is in work, so the countdown ends and the PC stays on. NULL: nothing is in work. */
void shut_block(ShutFlow *f, const char *why);
/* Each frame in SHUT_COUNT. It calls end one time when the countdown is over. A frame that comes much too late (the PC was asleep)
 * keeps the PC on. Returns the seconds that are left. */
int shut_tick(ShutFlow *f, double clock, ShutEnd end);
void shut_cancel(ShutFlow *f);
bool shut_active(const ShutFlow *f);                      /* SHUT_RUN or SHUT_COUNT */

const char *shut_title(PlatEnd how);                      /* "Back up, then turn off" */
const char *shut_count_text(PlatEnd how);                 /* "This PC turns off" */

#endif
