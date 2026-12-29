/* tagjob.h: finds the details of many songs in the music databases, and writes them to the files after the user said yes.
 *
 * One worker does one job at a time: search, write or undo. The rows belong to the window; the worker sends its answers, and tagjob_poll
 * puts them into the rows. The song that plays is written when it ends, because the player reads its file. */
#ifndef PLAY_TAGJOB_H
#define PLAY_TAGJOB_H

#include <stdbool.h>
#include <stdint.h>

#include "plist.h"
#include "tagfind.h"

typedef enum RowState { ROW_WAITS, ROW_FOUND, ROW_WEAK, ROW_NONE, ROW_OFFLINE, ROW_NO_TAGS } RowState;
typedef enum RowWrite { WROTE_NOT, WROTE_WAITS, WROTE_DONE, WROTE_FAILED, WROTE_NO_FIELD, WROTE_CLOUD } RowWrite;

typedef struct TagRow {
    int64_t id;              /* of the queue */
    char *path;
    TagSet have;
    TagPick pick;
    RowState state;
    RowWrite wrote;
    bool off;                /* the user does not want this song to change */
    unsigned skip;           /* fields that the user turned off */
} TagRow;

typedef enum TagJob { TAGJOB_NONE, TAGJOB_SEARCH, TAGJOB_WRITE, TAGJOB_UNDO } TagJob;

bool    tagjob_search(const PlistItem *items, int n);   /* the songs of a list. False: a write runs */
TagRow *tagjob_rows(int *n);
TagJob  tagjob_running(void);
int     tagjob_done(void);                              /* how many rows of the job have an answer */
int     tagjob_total(void);
void    tagjob_poll(void (*changed)(const char *path)); /* each frame. changed: this file has new tags */
unsigned tagjob_fields(const TagRow *r, bool replace);  /* what a write changes */
void    tagjob_write(bool replace);
int     tagjob_undo_count(void);                        /* files that the last write changed, also before a restart */
void    tagjob_undo(void);
int     tagjob_undone(int *failed);                     /* of the last undo, -1: none ended since the last call */
void    tagjob_playing(const char *path);               /* the file that the player reads now, or NULL */
void    tagjob_cancel(void);                            /* ends a search. The answers so far stay */
void    tagjob_stop(void);

#endif
