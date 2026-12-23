/* ui_disks_sample.h: made-up disks and a made-up job for captures of the Disks view (only with CONQUEROR_DEV_TOOLS).
 *
 * CONQUEROR_DISKS_SAMPLE=<words> turns it on. Then ui_disks.c reads no disk and opens no session. The words, separated by spaces:
 *   normal, many, empty, error, loading   the list
 *   left, unreadable, unknown             an unfinished job: with a record, with a bad record, on a disk that is not known
 *   noengine                              no engine on this PC
 *   fail                                  the plan has checks that fail
 *   ioerror, lost                         the job stops with an error, or its session ends without an answer
 *   slow                                  the job stays at 42%
 *   seeds                                 seeds on other drives need files of the drive that is erased */
#ifndef CONQUEROR_UI_DISKS_SAMPLE_H
#define CONQUEROR_UI_DISKS_SAMPLE_H

#include "disks.h"

bool      disks_sample_on(void);
bool      disks_sample_has(const char *word);
DiskList *disks_sample_list(uint32_t *err);             /* free with disks_sample_free */
void      disks_sample_free(DiskList *list);
bool      disks_sample_left(DiskLeft *out);
DiskHealth disks_sample_health(void);

/* The job: the same calls as disks_job_*. There is only one. */
void     disks_sample_plan(const DiskRequest *r, double now);
void     disks_sample_apply(double now);
void     disks_sample_stop(double now);
uint32_t disks_sample_revision(double now);
void     disks_sample_view(DiskJobView *out, double now);
void     disks_sample_end(void);

#endif
