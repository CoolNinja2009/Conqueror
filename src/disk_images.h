/* disk_images.h: the model of images and virtual disks (docs/plans/m24-disk-suite.md, group E): the request for ConquerorDisk, what an image has,
 * and the texts. No Bare and no system calls. The protocol is docs/notes/disks-image-protocol.md. */
#ifndef CONQUEROR_DISK_IMAGES_H
#define CONQUEROR_DISK_IMAGES_H

#include "disks.h"
#include "json.h"

enum { IMAGE_ASK_PARTS = 128, IMAGE_RECENT = 30 };
typedef enum ImageFormat { IMAGE_CQ = 0, IMAGE_VHDX, IMAGE_VHD, IMAGE_RAW, IMAGE_WRITES, IMAGE_VMDK = IMAGE_WRITES, IMAGE_QCOW2, IMAGE_ISO, IMAGE_VDI, IMAGE_FOREIGN = IMAGE_VDI, IMAGE_EWF, IMAGE_PARTCLONE,
    IMAGE_CLONEZILLA, IMAGE_FORMATS } ImageFormat;
typedef enum ImageLevel { IMAGE_FAST = 0, IMAGE_NORMAL, IMAGE_SMALL, IMAGE_PLAIN, IMAGE_LEVELS } ImageLevel;
typedef enum ImageParts { IMAGE_ONE = 0, IMAGE_FAT, IMAGE_DVD, IMAGE_BLURAY, IMAGE_PARTS } ImageParts;
extern const char *const image_format_word[IMAGE_FORMATS];
extern const char *const image_format_end[IMAGE_FORMATS];     /* ".cqimg" */
extern const uint64_t image_part_size[IMAGE_PARTS];

typedef struct ImageSnap { int number; char path[200]; } ImageSnap;       /* a partition whose content comes from a snapshot */

typedef struct ImageAsk {
    DiskInfo *disk;                /* the source, or NULL: */
    char *file;                    /* a file */
    char file_password[128];
    bool part[IMAGE_ASK_PARTS]; /* by the place in disk->parts. None: the full disk */
    bool behind;                   /* the partition of the call is behind the last place of `part` */
    char folder[2048], name[200];  /* the target. name has no ending */
    ImageFormat format;
    bool fixed;                    /* VHD, VHDX: the full size at once */
    ImageLevel level;
    ImageParts parts;
    char password[128], again[128];
    bool all, no_check, skip_bad;
    ImageSnap snap[32]; int n_snap;
    bool live;                     /* go on when a partition can't be locked */
    char base[2300];               /* an earlier image in the same folder: the new one has only what changed. "": a full image */
} ImageAsk;
void image_ask_init(ImageAsk *a);
void image_ask_free(ImageAsk *a);  /* it also clears the passwords */
void image_ask_disk(ImageAsk *a, const DiskInfo *d, const DiskPartInfo *p);      /* p NULL: the full disk */
bool image_ask_file(ImageAsk *a, const char *path);
bool image_ask_target(const ImageAsk *a, char *out, size_t cap);                 /* the path of the first file */
bool image_ask_wrong(const ImageAsk *a, char *why, size_t cap);
char *image_ask_json(const ImageAsk *a);                                         /* the args of image_make. malloc */
uint64_t image_ask_size(const ImageAsk *a);                                      /* the most bytes that it can need, 0: not known */
bool image_ask_uses(const ImageAsk *a, int i);                                   /* this partition is a part of the image */

/* {"path":...,"password":...}, with members after it. more: `,"part":2`, or NULL. malloc */
char *image_ref_json(const char *path, const char *password, const char *more);
char *image_quote(const char *s);                                                /* a JSON string. malloc */

bool image_is(const char *path);                                                 /* a name that can be an image or a virtual disk */
bool image_can_attach(ImageFormat f);
bool image_can_grow(ImageFormat f);
ImageFormat image_format_of(const char *word);                                   /* IMAGE_FORMATS: not known */
const char *image_format_name(ImageFormat f);
const char *image_fs_name(const char *word);                                     /* "ntfs": "NTFS" */

typedef struct ImagePart { int number; uint64_t start, length, used; char fs[24], label[128]; } ImagePart;
typedef struct ImageInfo {
    char path[2048], from[300];    /* from: the disk that was the source, or "" */
    ImageFormat format;
    bool dynamic, encrypted, has_parent, is_protected;      /* protected: no rule removes it */
    char before[300];              /* the file name of the image before it in the chain, or "" */
    int chain;                     /* the images that a read needs, this one too */
    char without[600];             /* a folder of Clonezilla: the partitions that Conqueror can't read */
    uint64_t size, file_size;
    int files, sector;
    int64_t time;                  /* Unix ms, 0: not known */
    char style[8];
    ImagePart part[128]; int n_parts;
} ImageInfo;
bool image_info_part(ImageInfo *i, const JsonNode *row);
bool image_info_read(ImageInfo *i, const JsonNode *done);
/* image_diff: what changed from the image `old_path` to `path`, in the partition `number`. malloc */
char *image_diff_json(const char *old_path, const char *path, const char *password, int number);

typedef struct ImageEnd { uint64_t size, file_size, bad, seconds; int files; bool written, checked; } ImageEnd;
void image_end_read(ImageEnd *e, const JsonNode *done);
void image_end_text(const ImageEnd *e, char *out, size_t cap);
const char *image_fail_text(const char *code, const char *message);

/* The recent images: one path in each line, the newest first, at most 30. A malloc string. */
char *image_recent_add(const char *list, const char *path);
char *image_recent_drop(const char *list, const char *path);

#endif
