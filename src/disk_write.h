/* disk_write.h: the model of a clone, a restore and a comparison (docs/plans/m24-disk-suite.md, groups D and E): the choice of the partitions, their
 * places on the target, the request for the disk writer, its plan and its end. No Bare and no system calls. The protocol is
 * docs/notes/disks-write-protocol.md. The writer examines all of it again. */
#ifndef CONQUEROR_DISK_WRITE_H
#define CONQUEROR_DISK_WRITE_H

#include "disk_images.h"
#include "disk_multi.h"

enum { WRITE_PARTS = 128, WRITE_TARGETS = 8 };
typedef enum WriteOp { WRITE_CLONE = 0, WRITE_CLONE_PART, WRITE_RESTORE, WRITE_RESTORE_PART, WRITE_COMPARE, WRITE_TABLE,
    WRITE_EDIT, WRITE_SERIAL, WRITE_CLEAR, WRITE_LAYOUT, WRITE_FAT32, WRITE_ERASE, WRITE_MEDIA, WRITE_FIX, WRITE_LOGICAL, WRITE_STICKS, WRITE_USB_WINDOWS, WRITE_OPS } WriteOp;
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

/* The changes without a source: the values of a partition, a serial number, a disk without partitions, a new layout, and FAT32. */
typedef enum WriteLayout { LAYOUT_ONE = 0, LAYOUT_EQUAL, LAYOUT_START, LAYOUT_SAVED, LAYOUTS } WriteLayout;
typedef struct WriteValues { char type[40], name[128]; bool hidden, active, read_only, required; } WriteValues;
typedef struct WriteEdit {
    int number;                    /* the partition */
    bool known;                    /* `was` has the values of the disk */
    WriteValues was, now;
    bool to_logical;               /* WRITE_LOGICAL: a primary partition becomes a logical one. Else back */
    bool new_guid;
    char serial[40];               /* "": a new one */
    bool mbr;                      /* the style of a clear and a layout */
    bool none;                     /* clear: the disk stays without a table */
    WriteLayout layout;
    int count;                     /* LAYOUT_EQUAL */
    bool plain;                    /* the partitions of a layout get no file system */
    char label[16];
    int cluster;                   /* bytes, 0: automatic */
    bool full;
} WriteEdit;

/* The erase of a disk, of a partition, or of the space without a partition. The ways from ERASE_OWN on are commands and keys, not overwrites. */
typedef enum EraseWhat { ERASE_DISK = 0, ERASE_PART, ERASE_GAPS } EraseWhat;
typedef enum EraseHow { ERASE_ZEROS = 0, ERASE_RANDOM, ERASE_TEST, ERASE_OWN, ERASE_BITLOCKER, ERASE_LUKS, ERASE_HOWS } EraseHow;
typedef enum EraseCheck { ERASE_NO_CHECK = 0, ERASE_SAMPLES, ERASE_ALL } EraseCheck;
typedef struct WriteErase { EraseWhat what; EraseHow how; int passes; EraseCheck check; } WriteErase;

/* A stick that starts a PC, from a file. info comes from the read `media_info`: uefi, bios and secure are for the way that Conqueror writes this file.
 * size is 0 when a packed file does not tell it. */
typedef enum MediaKind { MEDIA_OTHER = 0, MEDIA_WINDOWS, MEDIA_LINUX, MEDIA_PI } MediaKind;
typedef struct MediaInfo { MediaKind kind; char name[128], version[64], arch[32], label[40], persist[16], sum[65]; uint64_t size; bool uefi, bios, secure, hybrid, split, packed; char reason[200]; } MediaInfo;
typedef struct WriteMedia {
    MediaInfo info;
    bool known;
    char word[24];                     /* from the plan: the word that the user adds at the start, so the system keeps its files. "": not necessary */
    char label[16], sum[72];           /* sum: the SHA-256 that the file must have, "": none */
    bool mbr, files;                   /* files: copy the files of a Linux image in place of its bytes */
    int keep_gb;                       /* Linux: the partition for the files of the user */
    char host[64], user[33], password[128], ssid[33], psk[64], country[3];
    bool ssh;
    bool answers, local, quiet, any_pc;                /* Windows: a file with answers for its setup. local: an account on the PC with the name `user` */
} WriteMedia;
char *write_answer_file(const WriteMedia *m);          /* `autounattend.xml` for these choices, malloc. NULL: no choice. It never chooses a disk or accepts terms */

/* A repair of the first sectors of a disk or of a partition, from a copy that is on the same disk. The writer saves the old sectors in `undo` first,
 * and FIX_BACK puts them back. FIX_BASIC: a dynamic disk becomes a basic one, and only its table changes. */
typedef enum WriteFix { FIX_TABLE_ADD = 0, FIX_GPT, FIX_MBR_CODE, FIX_BOOT, FIX_BOOT_NEW, FIX_MFT, FIX_FAT, FIX_EXT4, FIX_BACK, FIX_BASIC, FIXES } WriteFix;
typedef struct WriteRepair {
    WriteFix what;
    int keep;                          /* FIX_GPT with two different good tables: 0 not chosen, 1 the main one, 2 its copy */
    bool gpt;                          /* FIX_BASIC: the disk gets a GPT in the place of its MBR */
    char fs[24], label[128];           /* FIX_TABLE_ADD: of the lost partition */
    char undo[2300];                   /* the file for the old sectors, on another disk. FIX_BACK: `file` of the ask */
} WriteRepair;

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
    bool gpt, efi;                 /* an MBR disk becomes a GPT disk on the target. efi: with a new and empty partition for the start files */
    ImageSnap snap[32]; int n_snap;
    WriteEdit edit;
    WriteErase erase;
    WriteMedia media;
    WriteRepair fix;
    WriteMulti multi;              /* WRITE_STICKS */
    WriteUsbWin usb;               /* WRITE_USB_WINDOWS, with `file` */
} WriteAsk;

void write_ask_init(WriteAsk *a, WriteOp op);
void write_ask_free(WriteAsk *a);                                      /* it also clears the password */
void write_ask_disk(WriteAsk *a, const DiskInfo *d, int part);         /* part: the number of one partition, 0: the disk */
void write_ask_table(WriteAsk *a, const char *file, const DiskInfo *d);  /* a saved partition table goes back to this disk */
bool write_ask_image(WriteAsk *a, const ImageInfo *i, const char *password, int part);
bool write_is_edit(WriteOp op);                                        /* it has no source */
void write_ask_edit(WriteAsk *a, WriteOp op, const DiskInfo *d, int part);
void write_ask_fix(WriteAsk *a, WriteFix what, const DiskInfo *d, int part);
void write_ask_lost(WriteAsk *a, const DiskInfo *d, uint64_t start, uint64_t length, const char *fs, const char *label);      /* a lost partition goes back into the table */
bool write_can_gpt(const WriteAsk *a);                                 /* the source is an MBR disk, so its copy can be a GPT disk */
bool write_can_efi(const WriteAsk *a);                                 /* and no partition that goes over is one for the start files */
bool write_fixed(const WriteAsk *a);                                   /* logical partitions keep their places. Not in a GPT copy: it has none */
bool write_other_sector(const WriteAsk *a);                            /* the target has another sector size than the source */
bool write_fix_part(WriteFix what);                                    /* it repairs one partition */
/* NULL: this repair can help here. Else why not. p: the selected partition or NULL. */
const char *write_fix_no(WriteFix what, const DiskInfo *d, const DiskPartInfo *p);
void write_ask_media(WriteAsk *a, const char *file);
bool write_media_info(WriteMedia *m, const JsonNode *done);              /* the end of the read `media_info` */
bool write_can_pause(const WriteAsk *a);                               /* false: the programs of Windows do the work, and they go on during a pause */
bool write_one_part(const WriteAsk *a);                                /* the job is about one partition of its target */
void write_values_row(WriteAsk *a, const JsonNode *row);               /* a row of the read `table` (docs/notes/disks-read-protocol.md) */
const char *write_type_name(const char *type);                         /* NULL: a type that the user does not see often */
/* The types that the sheet offers for this style. i from 0. False: there are no more. */
bool write_type_at(int i, bool mbr, const char **type, const char **name);
bool write_type_ok(const char *type, bool mbr);
/* NULL: this disk can be a target. Else a short reason, for its row. */
const char *write_target_no(const WriteAsk *a, const DiskInfo *d);
bool write_has_target(const WriteAsk *a, const DiskInfo *d);
void write_target(WriteAsk *a, const DiskInfo *d, bool on);            /* one partition and a comparison have one target */
void write_place(WriteAsk *a, uint64_t start, uint64_t length, int into);
bool write_place_here(const WriteAsk *a);                              /* the target still has the chosen partition, or the chosen free space */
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
    WriteCheck check[64]; int n_checks;
} WritePlan;
bool write_plan_read(WritePlan *p, WriteAsk *a, const JsonNode *done); /* it also puts the places and the limits of the plan into a */
void write_check_text(const WriteCheck *c, char *out, size_t cap);     /* one sentence for the user */

typedef struct WriteEnd { uint64_t written, bad, different, seconds; bool checked, same, purge; int good, failed, start_left; char why[300]; } WriteEnd;   /* start_left: start files that still have the old IDs */
void write_end_read(WriteEnd *e, const WriteAsk *a, const JsonNode *done);
void write_end_text(const WriteEnd *e, const WriteAsk *a, char *out, size_t cap);
const char *write_fail_text(const char *code, const char *message);

#endif
