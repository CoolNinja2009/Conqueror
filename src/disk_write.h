/* disk_write.h: the model of a clone, a restore and a comparison (docs/plans/m24-disk-suite.md, groups D and E): the choice of the partitions, their
 * places on the target, the request for the disk writer, its plan and its end. No Bare and no system calls. The protocol is
 * docs/notes/disks-write-protocol.md. The writer examines all of it again. */
#ifndef CONQUEROR_DISK_WRITE_H
#define CONQUEROR_DISK_WRITE_H

#include "disk_images.h"

enum { WRITE_PARTS = 128, WRITE_TARGETS = 8 };
typedef enum WriteOp { WRITE_CLONE = 0, WRITE_CLONE_PART, WRITE_RESTORE, WRITE_RESTORE_PART, WRITE_COMPARE, WRITE_TABLE, WRITE_OPS } WriteOp;
extern const char *const write_op_word[WRITE_OPS];

typedef struct WritePart {
    int number;
    uint64_t start, length, used;  /* on the source. used 0: not known */
    uint64_t min;                  /* the smallest length that can work */
    char fs[24], label[128], mount[260];
    bool on;                       /* it goes to the target */
    uint64_t to, size;             /* its place on the target, from write_layout */
    uint64_t want;                 /* the size that the user set, 0: none */
} WritePart;

typedef struct WriteAsk {
    WriteOp op;
    DiskInfo *disk;                /* the source, or NULL: */
    char file[2300];               /* an image, or a saved table */
    ImageFormat format;
    char password[128], from[300];
    uint64_t size;                 /* of the source disk */
    uint32_t sector;
    DiskStyle style;
    WritePart part[WRITE_PARTS]; int n;
    bool more;                     /* the source has more partitions than fit in `part`: no job */
    bool fixed;                    /* the table has logical partitions: all go, and none gets another size */
    DiskInfo *target[WRITE_TARGETS]; int n_targets;
    uint64_t place, room;          /* one partition: its range on the target */
    int into;                      /* the number of the partition that is there, 0: free space */
    int grow;                      /* the number of the partition that gets the rest, 0: none */
    bool all, clean, new_ids, no_check, delta, skip_bad, eject;
    ImageSnap snap[32]; int n_snap;
} WriteAsk;

void write_ask_init(WriteAsk *a, WriteOp op);
void write_ask_free(WriteAsk *a);                                      /* it also clears the password */
void write_ask_disk(WriteAsk *a, const DiskInfo *d, int part);         /* part: the number of one partition, 0: the disk */
void write_ask_table(WriteAsk *a, const char *file, const DiskInfo *d);  /* a saved partition table goes back to this disk */
bool write_ask_image(WriteAsk *a, const ImageInfo *i, const char *password, int part);
/* NULL: this disk can be a target. Else a short reason, for its row. */
const char *write_target_no(const WriteAsk *a, const DiskInfo *d);
bool write_has_target(const WriteAsk *a, const DiskInfo *d);
void write_target(WriteAsk *a, const DiskInfo *d, bool on);            /* one partition and a comparison have one target */
void write_place(WriteAsk *a, uint64_t start, uint64_t length, int into);
/* The places of all partitions on the smallest target. False: they do not fit. */
bool write_layout(WriteAsk *a);
uint64_t write_room(const WriteAsk *a);                                /* the end of the last partition can be here. 0: no target */
uint64_t write_least(const WriteAsk *a);                               /* the smallest disk that can work */
void write_resize(WriteAsk *a, int i, uint64_t size);                  /* the user drags the end of partition i */
uint64_t write_most(const WriteAsk *a, int i);                         /* the largest size of partition i with all others as they are */
bool write_can_resize(const WriteAsk *a, int i);
int write_grower(const WriteAsk *a);                                   /* the number of the partition that is the best to grow, 0: none */
bool write_ask_wrong(const WriteAsk *a, char *why, size_t cap);
char *write_ask_json(const WriteAsk *a);                               /* the args of write_plan. malloc */
DiskInfo *write_after(const WriteAsk *a);                              /* the target as it is after the job, for its bar. NULL: no layout */

typedef struct WriteCheck { char id[24]; DiskCheckStatus status; char text[400], fix[200]; } WriteCheck;
typedef struct WritePlan {
    int number;                    /* for write_apply */
    bool can_apply, loses_data;
    uint64_t least, bytes;
    WriteCheck check[24]; int n_checks;
} WritePlan;
bool write_plan_read(WritePlan *p, WriteAsk *a, const JsonNode *done); /* it also puts the places and the limits of the plan into a */
void write_check_text(const WriteCheck *c, char *out, size_t cap);     /* one sentence for the user */

typedef struct WriteEnd { uint64_t written, bad, different, seconds; bool checked, same; int good, failed, start_left; char why[300]; } WriteEnd;   /* start_left: start files that still have the old IDs */
void write_end_read(WriteEnd *e, const WriteAsk *a, const JsonNode *done);
void write_end_text(const WriteEnd *e, const WriteAsk *a, char *out, size_t cap);
const char *write_fail_text(const char *code, const char *message);

#endif
