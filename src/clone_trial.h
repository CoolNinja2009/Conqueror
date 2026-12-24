/* clone_trial.h: a trial start of a copied disk in a virtual PC (feature 90 of docs/plans/m24-disk-suite.md). The disk is only read:
 * the image engine writes its used blocks into a VHD in a folder that the user chose, disk_trial.c starts that file, and the file goes
 * away at the end. VirtualBox never gets a real disk. No Bare: the checks, the names, and the note that lets the next start of
 * Conqueror remove a file that stayed. */
#ifndef CONQUEROR_CLONE_TRIAL_H
#define CONQUEROR_CLONE_TRIAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "disk_images.h"
#include "disk_trial.h"

/* The bytes that the folder needs: the used blocks, and room for the writes of the virtual PC. */
uint64_t clone_trial_need(const DiskInfo *d);
/* True and a text for the user when the trial can't start. avail: the free bytes of the folder. */
bool clone_trial_wrong(const DiskInfo *d, const char *folder, uint64_t avail, char *why, size_t cap);
/* The name of the VHD, with no ending: "Conqueror trial of <disk> <stamp>". */
void clone_trial_name(const DiskInfo *d, const char *stamp, char *out, size_t cap);
/* The path is a file that clone_trial_name made. Only such a file can be removed or go to the virtual PC. */
bool clone_trial_file(const char *path);
/* The virtual PC got the file (*given), but it writes its note only after some seconds. True: the file must stay, also for other windows.
 * noted: the trial has its note. runs: its thread works. */
bool clone_trial_waits(bool *given, bool noted, bool runs);
/* The image and the virtual PC for this disk. path: the VHD. False: the path is not one of ours. */
bool clone_trial_ask(const DiskInfo *d, const char *path, TrialAsk *out);

#endif
