/* engine.h: the archive engine. All policy is here: format choice, path checks, conflicts, the byte limit,
 * temporary outputs, verification, publication and the recovery journal. It calls only arc7.h. The same engine
 * runs in process (tests) and in the worker ConquerorArc.exe (worker.c). One run is one job, on one thread. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

typedef enum ArcOp {
    ARC_OP_LIST = 1, ARC_OP_TEST, ARC_OP_EXTRACT, ARC_OP_CREATE, ARC_OP_UPDATE,
    ARC_OP_INFO, ARC_OP_CONVERT, ARC_OP_REPAIR_ZIP, ARC_OP_SPLIT, ARC_OP_COMBINE,
    ARC_OP_SET_COMMENT, ARC_OP_BENCHMARK
} ArcOp;

/* What to do when an extracted file's name is taken. ARC_RULE_ASK calls the conflict callback.
 * ARC_RULE_OLDER: replace only when the archive entry is newer. ARC_RULE_FRESHEN: only replace existing older files. */
typedef enum ArcRule {
    ARC_RULE_ASK = 0, ARC_RULE_REPLACE, ARC_RULE_SKIP, ARC_RULE_KEEP_BOTH,
    ARC_RULE_OLDER, ARC_RULE_FRESHEN
} ArcRule;

typedef enum ArcKind {
    ARC_KIND_ZIP = 1, ARC_KIND_7Z, ARC_KIND_TAR, ARC_KIND_TGZ,
    ARC_KIND_TBZ2, ARC_KIND_TXZ, ARC_KIND_WIM, ARC_KIND_GZIP, ARC_KIND_BZIP2, ARC_KIND_XZ
} ArcKind;
/* The compression method. 7z: LZMA2, LZMA, PPMd, BZip2. ZIP: Deflate, Deflate64, BZip2, LZMA, PPMd. */
typedef enum ArcMethod {
    ARC_METHOD_AUTO = 0, ARC_METHOD_LZMA2, ARC_METHOD_LZMA, ARC_METHOD_PPMD, ARC_METHOD_BZIP2, ARC_METHOD_DEFLATE,
    ARC_METHOD_DEFLATE64, ARC_METHOD_ZSTD
} ArcMethod;
/* Encryption mode. DEFAULT uses AES-256 (never ZipCrypto by default). */
typedef enum ArcEncMode {
    ARC_ENC_DEFAULT = 0, ARC_ENC_AES256 = 1, ARC_ENC_AES192, ARC_ENC_AES128, ARC_ENC_ZIPCRYPTO
} ArcEncMode;
/* How paths are stored (create) or extracted (extract). */
typedef enum ArcPathMode {
    ARC_PATH_RELATIVE = 0, ARC_PATH_FLATTEN = 1, ARC_PATH_FULL = 2
} ArcPathMode;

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
    const wchar_t *comment;
    const wchar_t *link_target;
    wchar_t method[32];
    bool is_dir, encrypted, link, has_crc, has_block;
    uint64_t size, pack_size, mtime, ctime, atime, block;
    uint32_t attrib, crc;
    int check;             /* ArcPath */
} ArcEntry;

/* Archive-level metadata (from 7-Zip handler properties). */
typedef struct ArcInfo {
    wchar_t format_name[32];
    wchar_t method[96];
    const wchar_t *comment;
    uint32_t error_flags, warning_flags, volumes;
    bool has_error, solid, encrypted_headers, is_volume, split;
    uint64_t phy_size, headers_size, offset;
} ArcInfo;

typedef struct ArcSource {
    const wchar_t *disk;   /* a file or folder on disk */
    const wchar_t *name;   /* its path in the archive (folders: their items go under it) */
} ArcSource;

typedef enum ArcEdit { ARC_EDIT_ADD = 1, ARC_EDIT_RENAME, ARC_EDIT_DELETE, ARC_EDIT_MKDIR } ArcEdit;
typedef struct ArcUpdateOp {
    ArcEdit edit;
    const wchar_t *path;   /* ADD/MKDIR: the path in the archive; RENAME/DELETE: the item (a folder takes its items) */
    const wchar_t *disk;   /* ADD: the file or folder on disk */
    const wchar_t *to;     /* RENAME: the new path */
} ArcUpdateOp;

typedef struct ArcRequest {
    ArcOp op;
    const wchar_t *archive;      /* the archive; for create, the final path; for split/combine, the input */
    const wchar_t *dest;         /* extract/convert/repair/split/combine: the destination folder or file */
    const wchar_t *base;         /* extract: a folder in the archive ("a\\b"; NULL or "" = the root). Items are
                                  * written without this part of their path; items outside it are skipped. */
    const uint32_t *indices;     /* extract and test: NULL = all */
    uint32_t index_count;
    ArcRule rule;                /* extract; create: REPLACE allows replacing an existing output */
    uint64_t byte_limit;         /* extract: 0 = only the free space */
    const wchar_t *journal_dir;  /* create and update */
    uint32_t job_id;             /* for temporary names */
    /* create and convert */
    ArcKind kind;
    int level;                   /* 0..9 (Store=0, Fastest=1, Fast=3, Normal=5, Maximum=7, Ultra=9) */
    bool solid, encrypt_headers, password;   /* password: ask for one with the password callback */
    int threads;                 /* 0: 7-Zip's choice */
    ArcMethod method;            /* AUTO: the format's own choice for the level; not used at level 0 */
    int dict_log;                /* LZMA and LZMA2: the dictionary; PPMd: the model memory. A power of two (20 =
                                  * 1 MB); 0: the method's choice for the level */
    uint64_t volume_size;        /* 0: one file */
    ArcEncMode enc_mode;         /* DEFAULT: AES-256 */
    ArcPathMode path_mode;       /* RELATIVE (0), FLATTEN (1), FULL (2) */
    int word_size;               /* fb (0 = auto) */
    const wchar_t *match_finder; /* mf: "bt2", "bt3", "bt4", "hc4", NULL = auto */
    const wchar_t *solid_block;  /* "1m", "4m", "16m", "64m", "256m", "1g", "4g", "e", NULL = default */
    const wchar_t *include_mask; /* semicolon-separated wildcards, NULL = include all */
    const wchar_t *exclude_mask; /* semicolon-separated wildcards, NULL = exclude none */
    bool keep_broken;            /* extract: keep damaged files instead of deleting temp */
    bool keep_ctime, keep_atime; /* create: store creation / access times (7z tc/ta) */
    const wchar_t *comment;      /* set-comment / create: ZIP archive comment */
    const wchar_t *new_password; /* convert: the password of the new archive (NULL: the one of the source) */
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
    uint64_t comp_bps, decomp_bps; /* ARC_OP_BENCHMARK */
} ArcResult;

typedef struct ArcIO {
    void *user;
    /* A password into buf (NUL ended). false: no password (the job stops). wrong: the last one was wrong. */
    bool (*password)(void *user, bool wrong, wchar_t *buf, int cap);
    /* A taken name on extract with the rule ASK: REPLACE, SKIP or KEEP_BOTH; ASK means cancel the job. */
    ArcRule (*conflict)(void *user, const wchar_t *rel, uint64_t new_size, uint64_t new_mtime, uint64_t old_size,
                        uint64_t old_mtime, bool *for_all);
    void (*progress)(void *user, ArcPhase phase, uint64_t done, uint64_t total);
    void (*info)(void *user, const ArcInfo *info);   /* archive metadata */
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
#ifdef _WIN32
#define ARC7_LIBRARY L"7z.dll"        /* the library of 7-Zip, next to the worker */
#else
#define ARC7_LIBRARY L"7z.so"
#endif

#include "journal.h"
