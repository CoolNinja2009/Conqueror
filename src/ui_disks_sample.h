/* ui_disks_sample.h: made-up disks and a made-up job for captures of the Disks view (only with CONQUEROR_DEV_TOOLS).
 *
 * CONQUEROR_DISKS_SAMPLE=<words> turns it on. Then ui_disks.c reads no disk and opens no session. The words, separated by spaces:
 *   normal, many, empty, error, loading   the list
 *   left, unreadable, unknown             an unfinished job: with a record, with a bad record, on a disk that is not known
 *   noengine                              no engine on this PC
 *   fail                                  the plan has checks that fail
 *   ioerror, lost                         the job stops with an error, or its session ends without an answer
 *   slow                                  the job stays at 42%
 *   ask                                   the session has no rights, so the tools ask for them
 *   dynamic                               one more disk: a dynamic one that is offline
 *   mac                                   two more disks: APFS and ext4, which Conqueror opens as read-only drives
 *   nopools                               no storage pool
 *   seeds                                 seeds on other drives need files of the drive that is erased */
#ifndef CONQUEROR_UI_DISKS_SAMPLE_H
#define CONQUEROR_UI_DISKS_SAMPLE_H

#include "disks.h"
#include "disks_hist.h"
#include "disks_read.h"

bool      disks_sample_on(void);
bool      disks_sample_has(const char *word);
DiskList *disks_sample_list(uint32_t *err);             /* free with disks_sample_free */
void      disks_sample_free(DiskList *list);
bool      disks_sample_left(DiskLeft *out);
/* A made-up answer for each read of docs/notes/disks-read-protocol.md, and points for the graphs of Health. */
DiskRead *disks_sample_read(const char *op, const DiskInfo *d, const DiskPartInfo *p, const char *args, void (*wake)(void));
DiskHealthPoint *disks_sample_points(int *n);           /* malloc */

/* The job: the same calls as disks_job_*. There is only one. */
void     disks_sample_plan(const DiskRequest *r, double now);
void     disks_sample_apply(double now);
void     disks_sample_stop(double now);
uint32_t disks_sample_revision(double now);
void     disks_sample_view(DiskJobView *out, double now);
void     disks_sample_end(void);

#endif
