/* disk_trial.h: starts the image of a disk in a virtual PC (feature 247 of docs/plans/m24-disk-suite.md) with VirtualBox. The image never
 * changes: it is read-only for the time of the trial, and all writes go to a layer in the folder of the trial, which goes at the end.
 * No Bare. A trial outlives Conqueror: its file tells the next start what to put in order. */
#ifndef CONQUEROR_DISK_TRIAL_H
#define CONQUEROR_DISK_TRIAL_H

#include "disk_images.h"

typedef struct TrialAsk TrialAsk;
struct TrialAsk {
    char image[2300];
    bool gpt, windows;             /* UEFI or BIOS; the type of the virtual PC */
    bool network, nvme;            /* off at first: a copy of a PC must not act as that PC in the network */
    int memory_mb;
};

/* One call of VBoxManage. *out: a malloc string with its text and its errors, or NULL. The exit code, or -1 when it did not start. */
typedef int (*TrialRun)(void *ctx, const char *const *arg, int n, char **out);

typedef enum TrialFormat { TRIAL_YES = 0, TRIAL_CONVERT, TRIAL_PARTS, TRIAL_CHAIN } TrialFormat;
TrialFormat trial_format(const ImageInfo *i);      /* CONVERT: VirtualBox can't put a layer on this format */

typedef enum TrialState { TRIAL_ASLEEP = 0, TRIAL_RUNS, TRIAL_SAVED, TRIAL_OFF, TRIAL_GONE, TRIAL_UNKNOWN } TrialState;
TrialState trial_state_of(int code, const char *out);                      /* from `showvminfo --machinereadable` */
bool trial_disk_known(const char *hdds, const char *path);                 /* `list hdds` has this file */

/* The steps. `folder` is the folder of the trial. They block. why: a text for the user. */
bool trial_open(const TrialAsk *a, const char *folder, TrialRun run, void *ctx, char *why, size_t cap);
TrialState trial_look(const char *folder, TrialRun run, void *ctx);        /* ASLEEP: no trial is there */
bool trial_close(const char *folder, TrialRun run, void *ctx);             /* false: something stays, and the next call goes on */

/* The same on a worker, with the real VirtualBox. */
typedef struct DiskTrial DiskTrial;
typedef struct TrialInfo { bool runs, ended, failed; char image[2300], why[400]; } TrialInfo;
bool trial_there(void);                                                    /* VirtualBox is on this PC */
bool trial_left(void);                                                     /* an earlier trial needs a look */
DiskTrial *trial_start(const TrialAsk *a, void (*wake)(void));             /* a NULL: goes on with the earlier trial */
void trial_info(DiskTrial *t, TrialInfo *i);
void trial_free(DiskTrial *t);                                             /* the virtual PC goes on */
int trial_run_real(void *ctx, const char *const *arg, int n, char **out);

#endif
