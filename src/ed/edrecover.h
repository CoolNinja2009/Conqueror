/* edrecover.h: copies of text that is not saved, for the time after a crash (docs/notes/code-editor.md, "Crash
 * recovery").
 *
 * The copies are in one folder of the state folder, never next to the file of the user. Each run of the app has a
 * session with a lock file "<session>.lock" that it keeps open, and a file "<session>-<key>.cqr" for each document
 * with changes. A lock file that nobody has open belongs to a run that ended: its copies are free to take. One worker
 * thread writes and deletes the files. It writes a new file and then renames it, and each file has a hash, so half a
 * copy is never read. Nothing here writes to the file of the user. No Bare. */
#ifndef CONQUEROR_EDRECOVER_H
#define CONQUEROR_EDRECOVER_H

#include "edfile.h"

typedef struct EdRecord {
    PlatChar *path;                    /* the file of the document (heap); "" for a new document */
    char name[260];                    /* the name that the editor shows, UTF-8 */
    EdFileInfo info;                   /* the format for the next save, and the file on disk as the editor knew it */
    int line, col;                     /* the caret */
    uint64_t time;                     /* when the copy was made (a file time) */
    char *text;                        /* the lines, joined by "\n" (heap) */
    size_t len;
    PlatChar *file;                    /* a record of edrecover_take: its file (heap), else NULL */
} EdRecord;
void edrecord_free(EdRecord *r);

/* The bytes of a record, and back (pure functions). The caller frees the result. NULL: no memory, or bytes that are
 * not a complete record. */
uint8_t  *edrecord_pack(const EdRecord *r, size_t *n);
EdRecord *edrecord_unpack(const uint8_t *b, size_t n);

typedef struct EdRecover EdRecover;
/* Makes the folder, the lock file and the worker. NULL on failure (the editor then works without copies). */
EdRecover *edrecover_start(const PlatChar *dir);
/* The copy of the document `key` becomes r (it owns r now). When r->file is set, that file of an earlier run is
 * deleted after the new copy is on the disk. Returns at once. */
void edrecover_put(EdRecover *e, uint32_t key, EdRecord *r);
/* True one time after a copy that could not be written (a full disk): put it again later. */
bool edrecover_failed(EdRecover *e);
/* The document has no changes now: its copy goes. */
void edrecover_drop(EdRecover *e, uint32_t key);
/* The user does not want a record of an earlier run. */
void edrecover_forget(EdRecover *e, const EdRecord *r);
/* Waits until the worker has nothing to do. False after ms. */
bool edrecover_flush(EdRecover *e, uint32_t ms);
/* The records of the runs that ended, the newest first (a heap array of heap records). Returns their number. Their
 * files stay until edrecover_put or edrecover_forget, also when this run ends without them. */
int  edrecover_take(EdRecover *e, EdRecord ***out);
/* Ends the work and the thread. keep: the copies stay for the next run; else they go. */
void edrecover_stop(EdRecover *e, bool keep);

#endif
