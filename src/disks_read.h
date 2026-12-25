/* disks_read.h: the reads of the Disks view (docs/notes/disks-read-protocol.md, docs/plans/m24-disk-suite.md, stage 1). No Bare and no
 * system calls.
 *
 * Two sessions can exist: one without rights (ConquerorDisk, started by Conqueror) and one with administrator rights. On Windows the
 * second one is also the session of the changes (disks_job.c), so there is one question for all work while the Disks view is open.
 * A DiskRead is one read. The UI thread takes its rows and frees it. */
#ifndef CONQUEROR_DISKS_READ_H
#define CONQUEROR_DISKS_READ_H

#include "disks.h"
#include "json.h"

typedef enum DiskReadState { DISK_READ_ASKING = 0, DISK_READ_RUNNING, DISK_READ_DONE, DISK_READ_STOPPED, DISK_READ_FAILED } DiskReadState;
/* ASKING: the session is not open yet, so the question of the system can be on the screen. */

typedef struct DiskRead DiskRead;
typedef struct DiskReadInfo {
    DiskReadState state;
    char phase[24];
    uint64_t done, total, rate;
    uint64_t left_ms;          /* a copy: the time that is left, 0: not known, */
    uint64_t files;            /* the files that are complete, */
    char file[600];            /* and the file in work */
    uint64_t rescued, bad, failed, untried, errors;      /* a rescue (docs/notes/disks-rescue-protocol.md) */
    char code[24];             /* FAILED: the code of the protocol, or "cancelled" */
    char message[300];         /* English, for "More details" */
    char check[16];            /* a pool (docs/notes/disks-pools-protocol.md): "first" or "later", else "" */
} DiskReadInfo;

/* args: a JSON object, or NULL. admin: the operation needs rights. NULL: not enough memory. A session that does not start gives FAILED. */
DiskRead *disk_read_start(const char *op, const DiskInfo *d, const DiskPartInfo *p, const char *args, bool admin, void *owner, void (*wake)(void));
/* The safe copy (docs/notes/disks-copy-protocol.md): its own program without more rights. It goes on when the Disks view closes. */
DiskRead *disk_copy_start(const char *op, const char *args, void (*wake)(void));
/* Images and virtual disks (docs/notes/disks-image-protocol.md), without more rights. It goes on when the Disks view closes. */
DiskRead *disk_image_start(const char *op, const char *args, void (*wake)(void));
void disk_read_say(DiskRead *r, const char *word, uint64_t value);     /* to a running copy: "pause", "resume", "first", "limit" */
/* Samples and tests: the lines of an answer in the place of a session. One line each `ms`, as if it came from the disk. */
DiskRead *disk_read_canned(const char *const *lines, int n, uint32_t ms, void (*wake)(void));
JsonNode *disk_read_row(DiskRead *r);                /* the next row, or NULL. The caller frees it */
void disk_read_info(DiskRead *r, DiskReadInfo *out);
const JsonNode *disk_read_result(DiskRead *r);       /* the event `done`, after DISK_READ_DONE. It lives as long as r */
void disk_read_stop(DiskRead *r);
void disk_read_free(DiskRead *r);                    /* also stops it */

bool disks_can_read(bool admin);                     /* the program is here */
bool disks_have_rights(void);                        /* the session with rights is open, or this system asks for none: no question comes */
bool disks_can_write_now(void);                      /* the same for write_plan and write_apply. Linux has another session for them */
void disks_session_keep(bool on);                    /* the Disks view is open. Without it, a session ends when nobody uses it */
void disks_session_hold(bool on);                    /* the same for a tab that shows a drive (rodrives.h) */
void disks_session_end(uint32_t wait_ms);            /* the end of the program */

/* The JSON line of a read. A malloc string, NULL when the request is not valid. */
char *disk_read_json(const char *op, const DiskInfo *d, const DiskPartInfo *p, const char *args, int id);

#endif
