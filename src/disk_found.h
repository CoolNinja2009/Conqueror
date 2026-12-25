/* disk_found.h: the files that a recovery found on a damaged disk, a lost partition or an image (docs/plans/m24-disk-suite.md, features 161 to 163,
 * 169 and 170): the list, its filter, its order, the marks, and the requests to save them. No Bare and no system calls except the sort key.
 * The rows come from the read `find_files` (docs/notes/disks-read-protocol.md). */
#ifndef CONQUEROR_DISK_FOUND_H
#define CONQUEROR_DISK_FOUND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "json.h"

typedef enum FoundState { FOUND_COMPLETE = 0, FOUND_PARTLY, FOUND_GONE, FOUND_UNKNOWN, FOUND_STATES } FoundState;
typedef enum FoundKind { FOUND_PICTURES = 0, FOUND_VIDEOS, FOUND_SOUNDS, FOUND_DOCUMENTS, FOUND_ARCHIVES, FOUND_OTHER, FOUND_KINDS } FoundKind;
typedef enum FoundSort { FOUND_BY_NAME = 0, FOUND_BY_FOLDER, FOUND_BY_SIZE, FOUND_BY_DATE, FOUND_BY_STATE } FoundSort;
enum { FOUND_MAX = 2000000 };

typedef struct FoundFile {
    uint64_t size;
    int64_t modified;              /* ms since 1970, INT64_MIN: not known */
    uint32_t id, path, name;       /* places in the text */
    uint8_t state, kind;
    bool lost, on;                 /* lost: its folder is not known. on: marked */
} FoundFile;

typedef struct Found {
    FoundFile *file; int n, cap;
    char *text; size_t len, room;
    bool full;                     /* more files than the list takes */
    /* the filter and the order */
    char query[200], wrong[160];   /* wrong: what the query has that Conqueror doesn't understand */
    unsigned kinds, states;        /* bits. 0: all */
    FoundSort sort; bool down;
    int *view; int n_view;         /* the files that show, in order */
    int marked; uint64_t marked_bytes;
} Found;

void found_free(Found *f);
/* A row of the read. False: no row of files. The view does not change until found_view. */
bool found_row(Found *f, const JsonNode *row);
void found_view(Found *f, uint64_t now);           /* now: a file time, for `date:today` */
const char *found_str(const Found *f, uint32_t at);
void found_mark(Found *f, int i, bool on);         /* i: a place in file[] */
void found_mark_view(Found *f, bool on);           /* all that show */
bool found_view_marked(const Found *f);            /* all that show have the mark, and there is one */
/* The args of `recover_files` for at most `most` marked files from file[*next] on, and at most 48 KB, because one line of the protocol has a limit.
 * NULL: no more. head: the members before `items`, without braces. */
char *found_ask(const Found *f, int *next, int most, const char *head);
FoundKind found_kind(const char *name);
/* The members of a search by type: the formats of these kinds, and the filter, because one format can be more than one kind (a ZIP and a DOCX).
 * kinds: bits. False: no kind that a format has. */
bool found_types(unsigned kinds, char *out, size_t cap);

/* ---- a lost partition (`find_partitions`) ---- */

typedef struct LostPart { uint64_t start, length; char fs[24], label[128], why[200]; int score; bool in_table; } LostPart;      /* in_table: a partition of the table has this place now */
bool lost_part_read(LostPart *p, const JsonNode *row);

/* ---- the rescue of a damaged disk (docs/notes/disks-rescue-protocol.md) ---- */

typedef enum RescueDepth { RESCUE_QUICK = 0, RESCUE_CAREFUL, RESCUE_ALL } RescueDepth;
typedef struct RescueAsk {
    char target[2300];             /* the image file */
    RescueDepth depth;
    bool only_used, reverse, cool; /* cool: pause when the disk is hot */
    char first[3][1024]; int n_first;     /* folders on the disk that come first, "/Users/Ann" */
} RescueAsk;
bool rescue_first(RescueAsk *a, const char *text);       /* folders with ";" between them, also as "D:/Photos". False: more than 3, or one is too long */
char *rescue_args(const RescueAsk *a);                   /* the args of `rescue`. malloc */
typedef struct RescueEnd { uint64_t size, rescued, bad, failed, untried; char ended[24]; } RescueEnd;
void rescue_end_read(RescueEnd *e, const JsonNode *done);
void rescue_end_text(const RescueEnd *e, char *out, size_t cap);
/* The answer of `rescue_report`: a table of the files with a bad place, and one sentence for its head. */
struct DiskDoc;
void rescue_report_row(struct DiskDoc *d, const JsonNode *row);
void rescue_report_end(const JsonNode *done, char *out, size_t cap);
bool rescue_end_good(const RescueEnd *e);                /* every byte is in the image */
const char *recover_fail_text(const char *code, const char *message);     /* of a rescue and of a recovery */

/* The file or the folder is on this disk, as its drives tell. */
struct DiskInfo;
bool disk_holds(const struct DiskInfo *d, const char *path);
/* True: this folder is on the drive that is open at mount ("D:", "C:\\Drives\\Data"), also through another letter or a share of this PC. */
bool disk_same_drive(const char *mount, const wchar_t *folder);

#endif
