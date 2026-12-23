/* library.h: the media library: the folders that the user added, the scan worker, the cache and the watches.
 *
 * One worker with low priority does all reads. It loads the cache, reads the folders, reads the tags and the lengths of new and
 * changed files only, and then watches the folders. It publishes a LibSnap (libgroup.h) that does not change, so the UI thread
 * never waits for the disk. Nothing here writes to a media file. An online-only file is never opened.
 *
 * Settings: library.folders (one path in each line). The cache is library.cache in db_cache_dir. */
#ifndef CONQUEROR_LIBRARY_H
#define CONQUEROR_LIBRARY_H

#include "libgroup.h"

enum { LIB_FOLDERS_MAX = 16, LIB_PATH = 1024 };

/* After db_open. It reads the folders from the settings and starts no worker. wake: the UI thread has something new. */
void library_load(void (*wake)(void));
void library_free(void);                          /* before db_close: stops the worker. A read that hangs does not stop the exit */

/* The view opened: starts the worker, or lets it look for the folders that were away. */
void library_open(void);
void library_rescan(void);                        /* reads all folders again (the tags of files that did not change stay) */

typedef enum LibAdd { LIB_ADD_OK, LIB_ADD_THERE, LIB_ADD_FULL, LIB_ADD_BAD } LibAdd;
LibAdd library_add_folder(const wchar_t *path);   /* LIB_ADD_THERE: a folder of the library has it already */
void   library_remove_folder(int i);
int    library_folders(void);
bool   library_folder(int i, wchar_t out[LIB_PATH], bool *away);   /* away: the last read could not open it */

/* The last result, with a reference for the caller (lib_snap_drop), or NULL before the first one. */
LibSnap *library_take(void);
uint32_t library_version(void);                   /* changes with each result, folder change and status change */

typedef struct LibStatus {
    bool loading;                                 /* no result yet */
    bool reading;                                 /* the worker reads folders or files */
    int  done, total;                             /* of the files whose tags and length are not read yet; total 0: none */
} LibStatus;
LibStatus library_status(void);

/* For tests: ms without changes before an update, and how many files the worker read (tags and length). */
void library_test_quiet_ms(uint32_t ms);
int  library_test_reads(void);

#endif
