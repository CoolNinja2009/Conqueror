/* plat_fileop.h: copy, move and delete through the system's file operation engine (Windows: the shell's
 * IFileOperation, with the Recycle Bin), and helpers for single items (see plat_base.h).
 *
 * The engine runs on the calling thread and calls the sink while it works. The caller keeps the state of each item;
 * this layer only gives the engine the items and passes on what it reports. */
#ifndef CONQUEROR_PLAT_FILEOP_H
#define CONQUEROR_PLAT_FILEOP_H

#include "plat_base.h"
#include "plat_file.h"
#include "plat_sync.h"

/* The error code in a PlatResult: the Win32 code when the result holds one (facility 7). The errors of the shell's
 * copy engine (Windows: COPYENGINE_E_*, facility 0x27) for "in use", "access denied" (also "needs elevation"), "not
 * found", "cancelled" and "path too long" become their Win32 codes. Then the UI can show the programs that use an
 * item, or offer elevation. Any other result stays as it is. */
static inline uint32_t plat_fileop_err_of(PlatResult r) {
    uint32_t u = (uint32_t)r;
    if (((u >> 16) & 0x1FFFu) == 7u) return u & 0xFFFFu;
    switch (u) {
    case 0x80270000u: case 0x80270001u: return 1223u;   /* USER_CANCELLED, CANCELLED: ERROR_CANCELLED */
    case 0x8027001Du: case 0x8027001Eu: return 206u;    /* PATH_TOO_DEEP: ERROR_FILENAME_EXCED_RANGE */
    case 0x80270002u: case 0x80270021u: case 0x80270022u: case 0x8027003Fu:
        return 5u;                                      /* REQUIRES_ELEVATION, ACCESS_DENIED: ERROR_ACCESS_DENIED */
    case 0x80270023u: case 0x80270024u: return 3u;      /* PATH_NOT_FOUND: ERROR_PATH_NOT_FOUND */
    case 0x80270027u: case 0x80270028u: return 32u;     /* SHARING_VIOLATION: ERROR_SHARING_VIOLATION */
    default: return u;
    }
}

/* ---- single items ---------------------------------------------------------------------------------------------- */

/* The identity of an open item as the classic system call gives it (Windows: GetFileInformationByHandle): the
 * 32-bit volume serial number, the 64-bit file index and the attributes. Any pointer may be NULL. Stored
 * identities (OpsId) use this form; plat_file_info can give a 64-bit volume serial number instead. */
bool plat_fileop_index(PlatFile *f, uint64_t *volume, uint64_t *index, uint32_t *attrs);

/* UTF-16 to UTF-8 that fails on a bad surrogate (Windows: WC_ERR_INVALID_CHARS). The counts are those of the
 * system call: len -1 converts and counts the NUL too; out NULL gives the size the result needs. Returns 0 and sets
 * the last error on failure. */
int plat_fileop_utf8_strict(const wchar_t *w, int len, char *out, int cap);

/* ---- the Recycle Bin ------------------------------------------------------------------------------------------- */

/* Moves an item from the Recycle Bin back to `to`, with no replace, and deletes the "$I" file of the same item.
 * recycled must be a full path "<volume root>$Recycle.Bin\<SID>\$R..." (as ops_item gives it after a delete to the
 * Recycle Bin). The function refuses all other paths, and it does not copy between volumes. Give `to` in the form
 * that path_for_api (util.h) gives, so that a path of 260 characters or more works. Returns 0 or a Win32
 * error: ERROR_INVALID_PARAMETER for a refused path, ERROR_ALREADY_EXISTS when `to` is taken, ERROR_FILE_NOT_FOUND
 * when the item is not in the Recycle Bin. */
uint32_t plat_recycle_restore(const PlatChar *recycled, const PlatChar *to);

/* Deletes an item of the Recycle Bin for good: the "$R" item (a folder with all its items) and its "$I" record.
 * recycled must be a path that plat_recycle_restore takes. Returns 0 or a Win32 error (ERROR_INVALID_PARAMETER
 * for a refused path, ERROR_FILE_NOT_FOUND when neither part is there). */
uint32_t plat_recycle_purge(const PlatChar *recycled);

/* Puts items into the Recycle Bin with one rename each, also a folder with many files (Windows, src/plat/win/bin.c). Only the
 * drives where that is the same as what the shell engine does. The caller gives all other items to plat_fileop_run.
 * open: root is "C:\". NULL: the shell engine must do this drive. fits: the bin has space for so many bytes more. leaves: the
 * items of this folder belong to a cloud program (below: also those of a folder in it). put: path is the plain form ("C:\x"), size is the sum of its files, and now (cap
 * at least 260) gets its place in the bin. Returns 0 or an error, and then the item did not move. close: tells the other programs. */
typedef struct PlatBin PlatBin;
PlatBin *plat_bin_open(const PlatChar *root);
bool     plat_bin_fits(const PlatBin *b, uint64_t bytes);
bool     plat_bin_leaves(const PlatChar *dir, bool below);
uint32_t plat_bin_put(PlatBin *b, const PlatChar *path, uint64_t size, bool folder, PlatChar *now, int cap);
void     plat_bin_close(PlatBin *b);

/* True when both folders give the same permissions to the items in them. After a rename an item keeps the permissions of its old
 * folder. The shell engine gives it those of the new one, so only the shell may move between folders that are different. */
bool plat_move_same_access(const PlatChar *from_dir, const PlatChar *to_dir);
/* Tells the other programs (Explorer) that an item has a new place. Plain paths. */
void plat_move_tell(const PlatChar *from, const PlatChar *to, bool folder);

/* ---- the file operation engine ---------------------------------------------------------------------------------- */

typedef enum PlatFileOpKind { PLAT_FILEOP_DELETE, PLAT_FILEOP_COPY, PLAT_FILEOP_MOVE } PlatFileOpKind;

typedef struct PlatFileOpItem {
    const PlatChar *path;       /* the item */
    const PlatChar *dir;        /* copy, move: the folder it goes into */
    const PlatChar *name;       /* copy, move: its new name, NULL: its own name */
    bool skip;                  /* do not give this item to the engine */
    bool alone;                 /* Windows: without the page or the folder that the shell connects to it ("page.htm", "page_files"). It
                                 * counts for all items of the call */
} PlatFileOpItem;

/* The item that the engine made, valid only during an "after" call. */
typedef struct PlatFileOpMade PlatFileOpMade;

/* The figures of a copy or a move. The totals are without the files that failed. */
typedef struct PlatFileOpFigures {
    uint64_t bytes, bytes_total;
    uint32_t files, files_total, failed;
    PlatChar file[96];                  /* the file that goes now, "": none */
    uint64_t size, done;                /* of that file */
    PlatChar failed_name[96];           /* the first file that failed */
} PlatFileOpFigures;

typedef struct PlatFileOpSink {
    void *user;
    /* Nonzero: the engine stops. The notifications that the sink does not handle return PLAT_RESULT_CANCELLED
     * then, and the engine does not start when it is set before the start. */
    PlatAtomic *cancel;
    /* Item i went into the engine's queue (hr succeeded), or could not (hr failed). */
    void (*queued)(void *user, int i, PlatResult hr);
    /* The engine starts on an item: its path, or NULL when the engine gives no path. Items inside a folder come
     * here too. A failure result refuses the item; PLAT_RESULT_CANCELLED stops the engine. */
    PlatResult (*before)(void *user, const PlatChar *path);
    /* The engine finished an item: its path (as for before), the result, and the new item (NULL: none). */
    PlatResult (*after)(void *user, const PlatChar *path, PlatResult hr, PlatFileOpMade *made);
    /* The engine's own measure of the work. */
    void (*progress)(void *user, uint32_t total, uint32_t done);
    /* Can be NULL. Directly before progress. The shell of Windows does not give figures, and a job that only renames has none. */
    void (*figures)(void *user, const PlatFileOpFigures *f);
} PlatFileOpSink;

/* The path of the item the engine made, from malloc (free with free()), or NULL. */
PlatChar *plat_fileop_made_path(PlatFileOpMade *made);

/* Runs one operation on the calling thread (COM must be ready on it: plat_thread_os_begin(PLAT_APARTMENT_UI)).
 * The engine asks nothing and shows no error dialogs: each failure goes to the sink. Delete with recycle sends the
 * items to the Recycle Bin, and the engine still warns (with owner as the window) when an item is too large for it.
 * Copy and move: keep_both gives a free name ("name (2)") on a name conflict, else the item there is replaced.
 * owner: the window for the engine's own dialogs, or NULL. *aborted is set when the engine says whether it stopped
 * early (and to true when the cancel flag is set at the end). Returns the result of the operation as a whole. */
PlatResult plat_fileop_run(PlatFileOpKind kind, bool recycle, bool keep_both, void *owner, const PlatFileOpItem *items,
                           int count, const PlatFileOpSink *sink, bool *aborted);

#endif
