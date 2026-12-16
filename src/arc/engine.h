/* engine.h: the archive engine. All policy is here: format choice, path checks, conflicts, the byte limit,
 * temporary outputs, verification, publication and the recovery journal. It calls only arc7.h. The same engine
 * runs in process (tests) and in the worker ConquerorArc.exe (worker.c). One run is one job, on one thread. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

typedef enum ArcOp { ARC_OP_LIST = 1, ARC_OP_TEST, ARC_OP_EXTRACT, ARC_OP_CREATE, ARC_OP_UPDATE } ArcOp;

/* What to do when an extracted file's name is taken. ARC_RULE_ASK calls the conflict callback. */
typedef enum ArcRule { ARC_RULE_ASK = 0, ARC_RULE_REPLACE, ARC_RULE_SKIP, ARC_RULE_KEEP_BOTH } ArcRule;

typedef enum ArcKind { ARC_KIND_ZIP = 1, ARC_KIND_7Z, ARC_KIND_TAR, ARC_KIND_TGZ } ArcKind;
/* The compression method. 7z: LZMA2, LZMA, PPMd, BZip2. ZIP: Deflate, Deflate64, BZip2, LZMA, PPMd. */
typedef enum ArcMethod {
    ARC_METHOD_AUTO = 0, ARC_METHOD_LZMA2, ARC_METHOD_LZMA, ARC_METHOD_PPMD, ARC_METHOD_BZIP2, ARC_METHOD_DEFLATE,
    ARC_METHOD_DEFLATE64
} ArcMethod;

typedef enum ArcStatus {
    ARC_OK = 0,
    ARC_PARTIAL,           /* done, but some items were refused, skipped or failed */
    ARC_CANCELLED,
    ARC_WRONG_PASSWORD,
    ARC_NO_PASSWORD,       /* a password was needed and none was given */
    ARC_BROKEN,            /* damaged, incomplete or a volume is missing */
    ARC_NOT_ARCHIVE,
    ARC_LIMIT,             /* more data than the byte limit */
    ARC_DISK_FULL,
    ARC_REFUSED,           /* the operation is not possible for this archive (see ArcRefusal) */
    ARC_EXISTS,            /* the output exists and replace was not given */
    ARC_IO,                /* a Windows error (ArcResult.error) */
    ARC_NOT_AVAILABLE,     /* built without the archive engine, or 7z.dll did not load */
    ARC_WORKER_STOPPED,    /* host only: the worker ended without a result */
    ARC_PROTOCOL           /* host or worker: a bad frame */
} ArcStatus;

typedef enum ArcRefusal {
    ARC_REFUSE_NONE = 0, ARC_REFUSE_FORMAT, ARC_REFUSE_STREAM, ARC_REFUSE_SPLIT, ARC_REFUSE_ERRORS,
    ARC_REFUSE_CHANGED, ARC_REFUSE_DEST
} ArcRefusal;

typedef enum ArcItemState { ARC_ITEM_DONE = 1, ARC_ITEM_SKIPPED, ARC_ITEM_REFUSED, ARC_ITEM_FAILED } ArcItemState;

/* Why an item was refused or failed. detail: the ArcPath value, the 7-Zip result or the Windows error. */
typedef enum ArcWhy {
    ARC_WHY_NONE = 0, ARC_WHY_PATH, ARC_WHY_LINK, ARC_WHY_ALT_STREAM, ARC_WHY_ANTI, ARC_WHY_OUTSIDE,
    ARC_WHY_DATA, ARC_WHY_WIN32, ARC_WHY_NOT_A_FOLDER
} ArcWhy;

typedef enum ArcPhase { ARC_PHASE_READ = 1, ARC_PHASE_COMPRESS, ARC_PHASE_VERIFY, ARC_PHASE_PUBLISH } ArcPhase;

/* One entry of a list. path is the name in the archive; check is the arc_path_check result for it. */
typedef struct ArcEntry {
    uint32_t index;
    const wchar_t *path;
    bool is_dir, encrypted, link;
    uint64_t size, pack_size, mtime;
    uint32_t attrib;
    int check;             /* ArcPath */
} ArcEntry;

typedef struct ArcSource {
    const wchar_t *disk;   /* a file or folder on disk */
    const wchar_t *name;   /* its path in the archive (folders: their items go under it) */
} ArcSource;

typedef enum ArcEdit { ARC_EDIT_ADD = 1, ARC_EDIT_RENAME, ARC_EDIT_DELETE } ArcEdit;
typedef struct ArcUpdateOp {
    ArcEdit edit;
    const wchar_t *path;   /* ADD: the path in the archive; RENAME and DELETE: the item (a folder takes its items) */
    const wchar_t *disk;   /* ADD: the file or folder on disk */
    const wchar_t *to;     /* RENAME: the new path */
} ArcUpdateOp;

typedef struct ArcRequest {
    ArcOp op;
    const wchar_t *archive;      /* the archive; for create, the final path */
    const wchar_t *dest;         /* extract: the destination folder */
    const wchar_t *base;         /* extract: a folder in the archive ("a\\b"; NULL or "" = the root). Items are
                                  * written without this part of their path; items outside it are skipped. */
    const uint32_t *indices;     /* extract and test: NULL = all */
    uint32_t index_count;
    ArcRule rule;                /* extract; create: REPLACE allows replacing an existing output */
    uint64_t byte_limit;         /* extract: 0 = only the free space */
    const wchar_t *journal_dir;  /* create and update */
    uint32_t job_id;             /* for temporary names */
    /* create */
    ArcKind kind;
    int level;                   /* 0, 1, 5, 9 (Store, Fast, Normal, Ultra) */
    bool solid, encrypt_headers, password;   /* password: ask for one with the password callback */
    int threads;                 /* 0: 7-Zip's choice */
    ArcMethod method;            /* AUTO: the format's own choice for the level; not used at level 0 */
    int dict_log;                /* LZMA and LZMA2: the dictionary; PPMd: the model memory. A power of two (20 =
                                  * 1 MB); 0: the method's choice for the level */
    uint64_t volume_size;        /* 0: one file */
    const ArcSource *sources;
    int source_count;
    /* update */
    const ArcUpdateOp *edits;
    int edit_count;
    uint64_t expect_size, expect_mtime;   /* 0: not checked */
} ArcRequest;

typedef struct ArcResult {
    ArcStatus status;
    ArcRefusal refusal;
    uint32_t error;              /* ARC_IO: the Windows error */
    uint32_t done, skipped, refused, failed;
    uint64_t bytes_in, bytes_out;
} ArcResult;

typedef struct ArcIO {
    void *user;
    /* A password into buf (NUL ended). false: no password (the job stops). wrong: the last one was wrong. */
    bool (*password)(void *user, bool wrong, wchar_t *buf, int cap);
    /* A taken name on extract with the rule ASK: REPLACE, SKIP or KEEP_BOTH; ASK means cancel the job. */
    ArcRule (*conflict)(void *user, const wchar_t *rel, uint64_t new_size, uint64_t new_mtime, uint64_t old_size,
                        uint64_t old_mtime, bool *for_all);
    void (*progress)(void *user, ArcPhase phase, uint64_t done, uint64_t total);
    void (*entry)(void *user, const ArcEntry *e);    /* list */
    void (*item)(void *user, uint32_t index, const wchar_t *path, ArcItemState state, ArcWhy why, uint32_t detail);
    bool (*cancelled)(void *user);
    void (*after_item)(void *user, uint32_t index);  /* tests only: after each extracted item */
} ArcIO;

/* Loads 7z.dll by full path (once). */
bool arc_engine_load(const wchar_t *dll_path);
/* Runs one job. A wrong password ends with ARC_WRONG_PASSWORD: run it again with wrong_password set, so that the
 * password callback says so. */
void arc_engine_run(const ArcRequest *r, const ArcIO *io, bool wrong_password, ArcResult *out);

/* The recovery journal: arc_recover, arc_recover_job and arc_journal_write. */
#include "journal.h"
