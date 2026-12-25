/* disks_engine.h: the elevated side of the disk manager on Windows (docs/plans/m23-disk-manager.md, sections 5 and 6). Only
 * src/plat/win/disks_*.c and their tests include it. ConquerorAdmin.exe is the only program that runs this code.
 *
 *   disks_proto.c   pure: requests, identities, the lines of partmove.exe and ssdclone.exe, command lines, MBR tables
 *   disks_smart.c   the health of SATA and USB disks (SMART); its interpretation is pure
 *   disks_native.c  the disks themselves: handles, identities, and the writes that the engine cannot do (MBR, blank disks)
 *   disks_users.c   who uses a volume, and the release of a volume that no file needs
 *   disks_reader.c  the reads: it starts ConquerorDisk.exe and moves the lines (docs/notes/disks-read-protocol.md)
 *   disks_writer.c  the clones and restores: it makes the requests for ConquerorDiskWrite.exe and starts it
 *   disks_admin.c   the session with Conqueror, the plans, the jobs, the journal folder and the processes of the engine */
#ifndef CONQUEROR_DISKS_ENGINE_H
#define CONQUEROR_DISKS_ENGINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#include "../../disks_release.h"
#include "../../disks.h"        /* the words and the rules that both sides share (no system calls) */
#include "../../json.h"

#define WD_LINE_CAP (1 << 20)   /* one answer of the protocol, with its end: DISK_LINE_CAP of disks_sess.h */
#define WD_ASK_CAP 65536        /* one request */
#define WD_ENTRIES 256          /* the most table entries of a disk that this code changes */

/* An error of the protocol: its code, and one English sentence. code NULL: no error. */
typedef struct WdErr { const char *code; char text[400], check[24]; } WdErr;   /* check: the check that refused a job before its first change */
bool wd_fail(WdErr *e, const char *code, const char *fmt, ...);       /* always false */

/* ---- requests ---------------------------------------------------------------------------------------------------- */

typedef enum WdReqKind { WD_PLAN = 0, WD_APPLY, WD_STOP, WD_RESUME, WD_STATUS, WD_HEALTH, WD_CLOSE } WdReqKind;

typedef struct WdDiskRef { int number; uint64_t size; DiskStyle style; char serial[128], model[256], guid[40]; } WdDiskRef;
typedef struct WdPartRef { int number; uint64_t start, length; char guid[40]; } WdPartRef;

typedef struct WdReq {
    WdReqKind kind;
    int id, plan;
    DiskOp op;
    bool has_part;
    WdDiskRef disk, target;       /* target: clone */
    WdPartRef part;
    char fs[8], label[128];
    char letter[8];               /* "E", "auto", "none" */
    DiskStyle style;              /* setup, convert */
    char file[1024];
    uint64_t offset, size;        /* size 0 for a resize: only the range */
    int from;                     /* allocate, merge: the second partition. Its number alone is not sure: Windows counts again after a delete */
    uint64_t from_start;
    uint32_t cluster;             /* format (0: Windows selects it), cluster */
    char stage[1024];             /* cluster, convert_fs to FAT32 */
    char folders[DISK_FOLDERS][256];
    int n_folders;                /* split */
    bool full, grow, accept_loss;
} WdReq;

/* Only the requests and members of the protocol, each one time and with its type. out->id is set when the line has one. */
bool wd_parse_request(const char *line, WdReq *out, WdErr *e);

/* ---- identities -------------------------------------------------------------------------------------------------- */

typedef struct WdEntry {
    uint32_t number;
    uint64_t start, length;
    uint8_t type[16], id[16];     /* MBR: type[0], and id is 0 */
    bool active;
} WdEntry;

/* Who a disk is, read from one open handle. entries: all entries with a length, in the order of the table. */
typedef struct WdId {
    int number;
    uint64_t size;
    uint32_t sector;
    char serial[128], model[128], guid[40];
    char path[400];               /* the device interface: also the place where the disk is connected. "": Windows did not tell it */
    DiskStyle style;              /* DISK_OTHER: this code must not write to it */
    DiskStyle table;              /* the kind of its partition table, also when `style` is DISK_OTHER */
    uint32_t signature;           /* MBR */
    int n;
    WdEntry e[WD_ENTRIES];
} WdId;

/* From the bytes of a STORAGE_DEVICE_DESCRIPTOR and a DRIVE_LAYOUT_INFORMATION_EX. */
bool wd_id_from(int number, uint64_t size, uint32_t sector, const uint8_t *desc, size_t desc_len, const uint8_t *layout,
                size_t layout_len, WdId *out);
/* NULL: the same. Else the English name of the first difference. The number is not a part of the identity. */
const char *wd_id_diff(const WdId *a, const WdId *b);
const char *wd_id_diff_ref(const WdId *id, const WdDiskRef *ref);
/* False: the disk has no serial number, no GUID and no place, so nothing makes it different from another disk of its model. */
bool wd_id_known(const WdId *id);
const WdEntry *wd_id_part(const WdId *id, const WdPartRef *part);     /* the entry with all values of the request, or NULL */
/* The value of --expect-device and --expect-source. False: too long for cap. */
bool wd_expect(const WdId *id, char *out, size_t cap);
/* The member "target" or "source" of a plan of the engine against the identity that this process read. */
const char *wd_id_diff_json(const WdId *id, const JsonNode *target);

/* ---- the command lines of the engine ------------------------------------------------------------------------------ */

typedef struct WdPaths { const wchar_t *exe, *journal, *log; } WdPaths;
/* apply false: the dry run. id: the disk of the request; target: the target of a clone. system: the disk (clone: the source) has the
 * running Windows. used_target: a dry run of a clone whose target has partitions. A malloc string, NULL on a value that must not
 * go to a command line. It never gives --force-system. */
wchar_t *wd_command(const WdReq *r, const WdPaths *p, bool apply, const WdId *id, const WdId *target, bool system,
                    bool alloc_journal, bool used_target);
wchar_t *wd_command_check(const WdReq *r, const WdPaths *p, const WdId *id);   /* the check of a file system that only reads */

/* ---- JSON output -------------------------------------------------------------------------------------------------- */

typedef struct WdBuf { char *s; size_t n, cap; bool bad; } WdBuf;
void wd_put(WdBuf *b, const char *fmt, ...);                          /* plain text */
void wd_str(WdBuf *b, const char *text, size_t max);                  /* a JSON string of at most max bytes of text */
void wd_buf_free(WdBuf *b);
bool wd_buf_ok(const WdBuf *b);                                       /* complete, and it fits in one line */

typedef struct WdChecks { WdBuf json; int count; bool failed; } WdChecks;
void wd_check(WdChecks *c, const char *id, DiskCheckStatus status, const char *detail, const char *fix);
void wd_step(WdBuf *steps, int *n, const char *kind, int part, uint64_t from, uint64_t to, uint64_t length);
void wd_error_line(WdBuf *b, int id, const WdErr *e);
void wd_health_line(WdBuf *b, int id, const DiskHealth *h);

/* ---- the lines of the engine -------------------------------------------------------------------------------------- */

typedef struct WdRun {
    DiskOp op;
    int id;                       /* of the request */
    bool dry;
    const WdReq *req;             /* a dry run: the request, */
    const WdId *disk, *target;    /* and the disks that the plan must name. A job: its disks, for the release of a volume */
    /* results */
    bool has_plan, has_dry_run, has_done, has_stopped, resumable, broken;
    WdErr error;                  /* of the engine, or a plan that does not agree with the request */
    WdChecks checks;
    WdBuf steps;
    int n_steps, step, steps_of;
    uint64_t min, max, seconds;
    uint64_t files, bytes;        /* what a job with files moves, from its plan */
    int verdict;                  /* a check of the file system, from its last line: WD_NO_VERDICT or a WdVerdict */
    char summary[400];            /* and what Windows said */
    int busy;                     /* N of \Device\HarddiskVolumeN that the engine cannot lock now. The reader sets it back to 0 */
} WdRun;
/* 1 and higher, so that a WdRun of zeros has none. ERRORS: errors stay, or the check did not run to its end. */
typedef enum WdVerdict { WD_NO_VERDICT = 0, WD_CLEAN, WD_REPAIRED, WD_CLEANUP, WD_ERRORS } WdVerdict;
/* One line of the engine. True: out has a line for Conqueror (progress, warning). The last events wait for the end of the process. */
bool wd_run_line(WdRun *r, const char *line, WdBuf *out);
/* The end of a job after the process ended: done, stopped or error. */
void wd_run_end(WdRun *r, uint32_t exit_code, WdBuf *out);
void wd_run_free(WdRun *r);
const char *wd_code_of(const char *message);                          /* the code of the protocol for an error text of the engine */

/* ---- the journal ------------------------------------------------------------------------------------------------- */

/* FILES: a split or a merge. STAGE: a new cluster size or FAT32. Then the only copy of some files can be in a folder on another disk. */
typedef enum WdJournalKind { WD_JOURNAL_OTHER = 0, WD_JOURNAL_MOVE, WD_JOURNAL_ALLOC, WD_JOURNAL_FILES, WD_JOURNAL_STAGE } WdJournalKind;
typedef struct WdJournal { WdJournalKind kind; DiskOp op; int disk; char guid[40]; uint64_t done, total; } WdJournal;   /* op: RESUME for a move */
bool wd_journal_parse(const char *text, WdJournal *out);
/* The same journal for another disk number. A malloc string. */
char *wd_journal_renumber(const char *text, int disk);

/* ---- tables of MBR disks (the bytes of a DRIVE_LAYOUT_INFORMATION_EX) ----------------------------------------------- */

/* Adds a primary partition in a free slot, or removes one. Only the changed entry gets RewritePartition. */
size_t wd_mbr_places(uint8_t *layout, size_t len, size_t cap);      /* the new length */
bool wd_mbr_add(uint8_t *layout, size_t len, uint64_t disk_size, uint32_t sector, uint64_t start, uint64_t length, uint8_t type, WdErr *e);
bool wd_mbr_remove(uint8_t *layout, size_t len, const WdPartRef *part, WdErr *e);
uint8_t wd_mbr_type(const char *fs);

/* ---- health ------------------------------------------------------------------------------------------------------- */

/* data: the 512 bytes of SMART READ DATA. thresholds: of SMART READ THRESHOLDS, or NULL. status: 1 the disk says that it fails, 0 it
 * does not, -1 not known. False: the bytes are not SMART data. */
bool wd_smart_parse(const uint8_t *data, const uint8_t *thresholds, int status, bool ssd, DiskHealth *out);
bool wd_smart_read(int disk, DiskBus bus, DiskHealth *out);

/* ---- the disks (disks_native.c) ---------------------------------------------------------------------------------- */

/* Tests without administrator rights: a JSON file with disks in the place of the real ones (CONQUEROR_DISKS_FIXTURE). Writes only add
 * a line to <file>.log. An elevated process never reads the variable. */
void wd_fixture_init(void);
bool wd_fixture(void);

DiskList *wd_list(uint32_t *err);

/* Where a volume is. errors are Win32 errors, 0 for a call that worked. open_err: the open of the volume. extents_err: the query of its
 * places. number_err, type, number: the query of its device, the answer for a drive without a disk in it. WD_VOLUME_UNKNOWN stops each
 * job that must lock the volumes of a disk: an unknown volume can be on that disk. */
typedef enum WdVolume { WD_VOLUME_PLACED = 0, WD_VOLUME_ELSEWHERE, WD_VOLUME_UNKNOWN } WdVolume;
WdVolume wd_volume_where(uint32_t open_err, uint32_t extents_err, uint32_t number_err, uint32_t type, uint32_t number, int disk);
/* The number of volumes on a disk, or -1 and *e when Windows does not tell the place of each volume. It changes nothing. */
int wd_volume_count(int disk, WdErr *e);
/* fn gets the name "\\?\Volume{...}\" of each volume on a disk. */
void wd_each_volume(int disk, void (*fn)(void *user, const wchar_t *name), void *user);
bool wd_volume_gone(const wchar_t *name);                             /* the name "\\?\Volume{...}\" leads to a device that does not exist. false: not sure */

/* An open disk. While it is open, Windows gives its number to no other disk. */
typedef struct WdDisk WdDisk;
WdDisk *wd_open(int number, bool write, WdErr *e);
void wd_close(WdDisk *d);
bool wd_read_id(WdDisk *d, WdId *out, WdErr *e);
/* Reads the identity again and compares it. On a difference: the code "identity". Each write below does this first. */
bool wd_prove(WdDisk *d, const WdId *want, WdErr *e);

typedef void (*WdProgress)(void *user, const char *phase, uint64_t done, uint64_t total);
bool wd_label(WdDisk *d, const WdId *want, const WdPartRef *p, const char *label, WdErr *e);
bool wd_letter(WdDisk *d, const WdId *want, const WdPartRef *p, const char *letter, WdErr *e);        /* "E", "auto", "none" */
bool wd_letter_free(char letter);
bool wd_thin(WdDisk *d);   /* a full NTFS format is not possible on this disk */
bool wd_format(WdDisk *d, const WdId *want, const WdPartRef *p, const char *fs, const char *label, bool full, uint32_t cluster, WdProgress fn,
               void *user, WdErr *e);
/* chkdsk of Windows on the volume of a partition of an MBR disk, which the engine does not take. repair false: it only reads. The volume needs a
 * drive letter. A repair has no stop. lock: chkdsk keeps the lock of the job. cancel: ends only a check that reads, NULL: nothing does. */
bool wd_chkdsk(WdDisk *d, const WdId *want, const WdPartRef *p, bool repair, void *lock, const volatile bool *cancel, WdVerdict *verdict, WdErr *e);
/* False: a program has files open on the volume. For the programs of Windows that take a volume away from all others (chkdsk /x, convert /x). */
bool wd_quiet(WdDisk *d, const WdId *want, const WdPartRef *p, WdErr *e);
WdVerdict wd_verdict_of(uint32_t chkdsk_exit);
/* A folder of a request: it is there, it is not a link, and it is on this partition. empty: it must have nothing in it. On an error: the code
 * "check". path: "E:\\Stage"; or only a name in the root of the volume. */
bool wd_folder(int disk, const WdPartRef *p, const char *path, bool empty, WdErr *e);
bool wd_delete(WdDisk *d, const WdId *want, const WdPartRef *p, WdErr *e);
bool wd_create(WdDisk *d, const WdId *want, uint64_t start, uint64_t length, const char *fs, const char *label, const char *letter,
               WdProgress fn, void *user, WdErr *e);
bool wd_resize_range(WdDisk *d, const WdId *want, const WdPartRef *p, uint64_t *min, uint64_t *max, WdErr *e);
bool wd_resize(WdDisk *d, const WdId *want, const WdPartRef *p, uint64_t size, WdErr *e);
/* A new empty table in the place of all that the disk has. now: the new identity. */
bool wd_erase(WdDisk *d, const WdId *want, DiskStyle style, WdId *now, WdErr *e);
bool wd_grow_ntfs(int disk, uint64_t start, uint64_t length, uint32_t sector, WdErr *e);       /* the NTFS of a new copy gets all of its partition */
void wd_wake_volumes(int disk);                                       /* volumes of the disk that are offline come online. No write */
bool wd_setup(WdDisk *d, const WdId *want, DiskStyle style, const char *fs, const char *label, WdProgress fn, void *user, WdErr *e);

/* ---- the programs of the engine ------------------------------------------------------------------------------------ */

/* The SHA-256 of the two programs, from the build (cmake/disks.cmake makes the file with wd_engine_hashes, and only ConquerorAdmin.exe
 * has it). All 0: this build has no engine. */
typedef struct WdHashes { uint8_t partmove[32], ssdclone[32]; } WdHashes;
extern const WdHashes wd_engine_hashes;
/* A normal process can write to the folder of a per-user installation, so the file is compared right before each start. The handle
 * permits no write, no rename and no removal of the file: close it after the program ended. run: the path of the file behind the
 * handle, without links. NULL (*e says why): do not start it. */
void *wd_engine_open(const wchar_t *path, const uint8_t want[32], wchar_t *run, int cap, WdErr *e);

wchar_t *wd_engine_env(void);                 /* the environment of a program of this helper. A malloc block */

/* ---- reads (disks_reader.c) ------------------------------------------------------------------------------------------ */

extern const uint8_t wd_reader_hash[32];      /* the SHA-256 of ConquerorDisk.exe, from cmake/disk_reader.cmake. All 0: this build has none */
void wd_reader_init(const uint8_t hash[32], const uint8_t disk_writer[32], const wchar_t *dir, void (*emit)(WdBuf *));
/* A request `read`, `read_stop` or `read_say`. line: the text that o comes from. busy_disk: a job works on this disk, -1: none, -2: on an unknown one.
 * The answers go to emit. */
void wd_reader_request(const JsonNode *o, const char *line, int busy_disk);
bool wd_reader_uses(int disk);                /* a read of this disk is in work */
void wd_reader_end(void);                     /* the end of the session: all reads stop */
/* ---- shadow copies (disks_shadow.c) ---- */
void wd_shadow_init(const wchar_t *dir, void (*emit)(WdBuf *), bool (*forget)(int));
bool wd_shadow_start(int id, const JsonNode *args, WdErr *e);
bool wd_shadow_stop(int id);                  /* false: this read makes no shadow copy */
void wd_shadow_end(void);                     /* waits until all are gone */
bool wd_shadow_id(const wchar_t *s);
int wd_shadow_letters(const JsonNode *volumes, char out[26]);

/* ---- clones and restores (disks_writer.c) ---- */
extern const uint8_t wd_writer_hash[32];      /* the SHA-256 of ConquerorDiskWrite.exe, from the same file */
void wd_writer_init(const uint8_t hash[32], void (*emit)(WdBuf *), bool (*forget)(int));
bool wd_writer_start(int id, bool apply, const char *line, WdErr *e);   /* `write_plan` and `write_apply`. line: the request */
bool wd_writer_stop(int id);                  /* false: this read is no clone */
bool wd_writer_say(int id, const char *word);
bool wd_writer_writes(void);                  /* a job of the writer is in work: no other job and no read may start */
void wd_writer_end(void);                     /* stops the job at a safe place, and waits for its end */
bool wd_shadow_path(const char *s);
/* The rules that all jobs share (disks_admin.c). */
bool wd_same_disk(const DiskList *l, const WdDiskRef *ref, const DiskInfo **info, WdId *id, WdErr *e);
bool wd_can(DiskWhyNot why, WdErr *e);
bool wd_no_twin(const DiskList *l, const DiskInfo *mine, WdErr *e);
bool wd_no_journal(const WdId *id, WdErr *e);
const wchar_t *wd_job_folder(void);           /* the folder of the journal; only administrators write there */
const WdErr *wd_store_error(void);            /* why the folder of the journal can't be used, or NULL */
void *wd_job_lock(WdErr *e);                  /* the one job on this PC. INVALID_HANDLE_VALUE: *e says why */
bool wd_battery_low(int *percent);
bool wd_ref_read(const JsonNode *o, WdDiskRef *d, WdErr *e);

/* The session of ConquerorAdmin.exe: pipe is the name without "-in" and "-out". The exit code. */
uint32_t wd_session(const wchar_t *pipe, const WdHashes *hashes, const uint8_t reader[32], const uint8_t disk_writer[32]);

/* ---- who uses a volume (disks_users.c) ----------------------------------------------------------------------------- */

/* files: files, mapped files and handles that can write. watchers: handles that only read the volume or its root folder. */
typedef struct WdProgram { uint32_t pid; int files, watchers; char name[128]; } WdProgram;
typedef struct WdUsers {
    int files, watchers;
    char who[128];                /* the program of the first of the files */
    WdProgram program[32];        /* the first ones that use the volume */
    int n;
} WdUsers;
/* volume: "\Device\HarddiskVolumeN" (a test: any folder, as Windows names it). False: not known. */
bool wd_volume_users(const wchar_t *volume, WdUsers *u);
/* The same with all programs: wd_volume_users ends its search at the first file. */
bool wd_volume_programs(const wchar_t *volume, WdUsers *u);
/* Dismounts \Device\HarddiskVolume<number> on this disk, so handles that only watch it become invalid. False with a reason: a
 * file of it is in use. The caller then takes its lock at once, with a new handle. */
bool wd_release_volume(int number, int disk, WdErr *e);
int wd_volume_number(const wchar_t *name);                            /* of "\?\Volume{...}\". 0: no such volume */

/* ---- the care of a disk (disks_care.c) ---------------------------------------------------------------------------- */

typedef enum WdCareDo { WD_CARE_TRIM, WD_CARE_STATE, WD_CARE_SLEEP, WD_CARE_POWER, WD_CARE_FOLDER, WD_CARE_DEFRAG, WD_CARE_CACHE, WD_CARE_HIBERNATE, WD_CARE_KEEPS, WD_CARE_DEVDRIVE, WD_CARE_BITLOCKER } WdCareDo;

/* BitLocker of one drive (disks_bitlocker.c) */
enum { WD_BL_KEYS = 8, WD_BL_ID = 64, WD_BL_SECRET = 260 };
typedef enum WdBlStep { WD_BL_READ = 0, WD_BL_KEY, WD_BL_UNLOCK, WD_BL_LOCK, WD_BL_PREPARE, WD_BL_CANCEL, WD_BL_ENCRYPT, WD_BL_DECRYPT, WD_BL_PAUSE, WD_BL_RESUME } WdBlStep;
typedef struct WdBl {
    WdBlStep step;
    char secret[WD_BL_SECRET * 3], want[WD_BL_ID];      /* the password or the recovery key; the ID of the key that the user saved */
    bool full;                                          /* also the free space */
    /* the answer */
    int type;                                           /* 0 Windows, 1 fixed, 2 removable */
    uint32_t conversion, percent;                       /* 0 off, 1 on, 2 encrypting, 3 decrypting, 4 and 5 the same but stopped */
    bool locked, protects, restart, tpm, password;      /* restart: BitLocker starts after the next start of Windows */
    int n_keys, n_all;
    wchar_t id[WD_BL_KEYS][WD_BL_ID], key[WD_BL_KEYS][WD_BL_ID];
} WdBl;
typedef enum WdBlKind { WD_BL_NUMBER = 0, WD_BL_TEXT, WD_BL_FLAG, WD_BL_LIST } WdBlKind;
typedef struct WdBlArg { const wchar_t *name; WdBlKind kind; bool out; uint32_t number; wchar_t *text; int cap; wchar_t (*list)[WD_BL_ID]; } WdBlArg;      /* LIST: number is the count */
typedef struct WdBlVol WdBlVol;
struct WdBlVol { void *self; int type; uint32_t (*call)(WdBlVol *, const wchar_t *method, WdBlArg *a, int n); };      /* a method of Win32_EncryptableVolume. 0: good */
bool wd_bl_read(const JsonNode *args, WdBl *b, WdErr *e);
bool wd_bl_work(WdBlVol *v, WdBl *b, WdErr *e);
bool wd_bl_run(const wchar_t *volume, WdBl *b, WdErr *e);      /* on the drive of Windows with this name, "\\\\?\\Volume{...}\\" */
void wd_bl_answer(WdBuf *out, const WdBl *b);
int wd_bl_numbers(const char *text, char out[56]);             /* 1: a recovery key, 0: another text, -1: a key with a wrong digit */
typedef struct WdCare {
    WdCareDo what;
    WdDiskRef disk;
    WdPartRef part;               /* trim, folder, defrag, devdrive */
    int offline, read_only, on;   /* -1: not in the request */
    char label[40];               /* devdrive */
    uint64_t used, most;          /* keeps, the answer: the restore points. most UINT64_MAX: no limit */
    int apm, aam;                 /* -1: only read. 0: off */
    char folder[256];
    WdBl bl;
} WdCare;
bool wd_care_read(const JsonNode *request, WdCare *c, WdErr *e);
void wd_care_levels(const uint8_t identify[512], int *apm, int *aam);      /* -1: the disk has no such level */
void wd_care_init(void (*emit)(WdBuf *), bool (*forget)(int));
bool wd_care_start(int id, const JsonNode *request, WdErr *e);
bool wd_care_stop(int id);                                                 /* false: this request is no care */
bool wd_care_writes(void);                                                 /* a care that no job may run next to */
/* Why this care is not for this disk, or NULL. seek: wd_disk_seek. */
const char *wd_defrag_why(const DiskInfo *d, const DiskPartInfo *p, int seek);
const char *wd_devdrive_why(const DiskInfo *d, const DiskPartInfo *p);
bool wd_drive_label_ok(const char *label);                                 /* of a Dev Drive: 1 to 32 letters, digits, spaces, "-" and "_" */
/* The command line of the program of Windows for this care, with its full path in dir (the system folder). False: none. */
bool wd_care_command(const WdCare *c, char letter, const wchar_t *dir, wchar_t *exe, wchar_t *cmd, int cap);
int wd_defrag_percent(const char *text);                                   /* the last progress in this output, -1: none */
/* Runs a console program without a window. stop: an event that ends it as Ctrl+C does, or NULL: it is never ended. */
bool wd_tool_run(const wchar_t *exe, const wchar_t *cmd, void *stop, void (*part)(const char *text, void *user), void *user, uint32_t *code, WdErr *e);
void wd_care_end(void);
bool wd_volume_at(WdDisk *d, const WdPartRef *p, wchar_t out[64], WdErr *e);
void wd_fixture_log(const char *text);                                     /* a test: what would have been done */
int wd_disk_seek(int number);                                              /* 1: a hard disk, 0: no seek time, -1: not known */
bool wd_cache(WdDisk *d, const WdId *want, int set, int *now, WdErr *e);
bool wd_format_ready(WdDisk *d, const WdId *want, const WdPartRef *p, char letter, WdErr *e);
bool wd_state(WdDisk *d, const WdId *want, int offline, int read_only, WdErr *e);

#endif
