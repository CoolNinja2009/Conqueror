/* copy_jobs.h: the model of the safe copies (docs/plans/m24-disk-suite.md, group C): what the user chose, its JSON for ConquerorDisk
 * (docs/notes/disks-copy-protocol.md), the jobs of the list and their texts. No Bare and no system calls, except for the time zone. */
#ifndef CONQUEROR_COPY_JOBS_H
#define CONQUEROR_COPY_JOBS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "json.h"

#define COPY_TARGETS 8
#define COPY_SOURCES 10000

typedef enum CopyMode { COPY_COPY = 0, COPY_MOVE, COPY_CHANGES, COPY_MIRROR, COPY_CARD, COPY_MODES } CopyMode;
typedef enum CopyCheck { COPY_READ_BACK = 0, COPY_WRITE, COPY_NONE, COPY_CHECKS } CopyCheck;
typedef enum CopyClash { CLASH_SKIP = 0, CLASH_NEWER, CLASH_DIFFERENT, CLASH_REPLACE, CLASH_BOTH, CLASHES } CopyClash;
typedef enum CopyHash { HASH_SHA256 = 0, HASH_XXH64, HASH_SHA1, HASH_MD5, HASHES } CopyHash;
extern const char *const copy_mode_word[COPY_MODES], *const copy_check_word[COPY_CHECKS], *const copy_clash_word[CLASHES], *const copy_hash_word[HASHES];

typedef struct CopyAsk {
    char **source;             /* full paths */
    int n_sources, cap;
    char *target[COPY_TARGETS];
    int n_targets;
    CopyMode mode;
    CopyCheck check;
    CopyClash clash;
    bool clash_chosen;                 /* the user picked `clash`: a camera card has another start value */
    CopyHash hash;
    bool hash_file, fill, rights, eject;
    char only[200], leave[200];        /* masks, with a semicolon or a comma between two */
    char least[24], most[24];          /* sizes: "10 MB" */
    char after[16], before[16];        /* dates: "2026-12-23", in the time zone of the user */
    char folders[80];                  /* the pattern of a camera card */
    char limit[24];                    /* "80 MB": bytes for each second. Empty: no limit */
} CopyAsk;

void copy_ask_init(CopyAsk *a);
void copy_ask_free(CopyAsk *a);
bool copy_ask_source(CopyAsk *a, const char *path);        /* false: it is there, or there is no room */
void copy_ask_no_source(CopyAsk *a, int i);
bool copy_ask_target(CopyAsk *a, const char *path);
void copy_ask_no_target(CopyAsk *a, int i);
/* What stops the start, as one sentence. False: nothing. */
bool copy_ask_wrong(const CopyAsk *a, char *out, size_t cap);
void copy_ask_title(const CopyAsk *a, char *out, size_t cap);      /* "Photos", "Photos and 3 more" */
char *copy_ask_json(const CopyAsk *a);                             /* the args of copy_plan. malloc */
CopyClash copy_ask_clash(const CopyAsk *a);                        /* the rule for files with the same name that counts */

/* "10 MB", "1.5g", "4096": bytes. A number without a unit is in MB. False: not a size. */
bool copy_size(const char *s, uint64_t *out);
/* A local date: Unix milliseconds of its start, or of its end. */
bool copy_date(const char *s, bool end, int64_t *out);

typedef enum CopyState { CJ_PLANNED = 0, CJ_WAITING, CJ_RUNNING, CJ_PAUSED, CJ_INTERRUPTED, CJ_STOPPED, CJ_DONE, CJ_STATES } CopyState;

typedef struct CopyJob {
    char id[24];
    char title[200];
    CopyMode mode;
    CopyState state;
    char *to;                          /* all targets, for the line below the title */
    char **source, **target;
    int sources, targets;
    uint64_t files, bytes, done_files, done_bytes, failed, in_use, deletes;
    int64_t made, ended;               /* Unix ms */
    bool eject;
    CopyAsk ask;                       /* the choices of the request, without the sources and the targets */
} CopyJob;
typedef struct CopyJobs { CopyJob *v; int n; } CopyJobs;

bool copy_job_row(CopyJobs *l, const JsonNode *row);      /* a row of copy_jobs, also one with a part of a long list. False: it is not one */
void copy_job_drop(CopyJobs *l, int i);
void copy_jobs_free(CopyJobs *l);
bool copy_id_ok(const char *id);                          /* 16 hexadecimal digits: nothing else goes into a request or a path */

typedef struct CopyPlan {
    char job[24];
    uint64_t files, folders, bytes, same, clashes, deletes, delete_folders, delete_bytes, errors;
    struct { char *path, *fs; char disk[80]; uint64_t space, needs; bool removable; } target[COPY_TARGETS];
    int n_targets;
} CopyPlan;
bool copy_plan_read(CopyPlan *p, const JsonNode *done);
void copy_plan_free(CopyPlan *p);

typedef struct CopyEnd { uint64_t copied, checked, bytes, skipped, same, failed, in_use, deletes, kept; double seconds; } CopyEnd;
void copy_end_read(CopyEnd *e, const JsonNode *done);

/* Texts */
void copy_plan_text(const CopyPlan *p, CopyMode m, char *out, size_t cap);     /* "1,204 files (38 GB). 12 are already there." */
void copy_job_text(const CopyJob *j, char *out, size_t cap);                   /* the state of a job that does not run */
void copy_end_text(const CopyEnd *e, CopyMode m, CopyCheck c, char *out, size_t cap);
/* The end of the removes of a mirror: moved to the Recycle Bin, removed for good (a drive without one), and still there. */
void copy_bin_text(uint64_t binned, uint64_t removed, uint64_t stayed, char *out, size_t cap);
void copy_left_text(uint64_t ms, char *out, size_t cap);                       /* "about 4 min left", or "" */
bool copy_is_hash_file(const wchar_t *path);                                   /* a file with hashes, by its name */
const char *copy_code_text(const char *code);                                  /* the reason why one file failed */

#endif
