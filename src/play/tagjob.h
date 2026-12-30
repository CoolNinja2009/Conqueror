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

typedef enum RowState { ROW_WAITS, ROW_FOUND, ROW_WEAK, ROW_NONE, ROW_OFFLINE, ROW_NO_TAGS, ROW_CLOUD, ROW_OFF, ROW_NEEDS_KEY } RowState;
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

bool    tagjob_search(const PlistItem *items, int n, bool online);   /* the songs of a list. False: a write runs. online: false reads the files only */
bool    tagjob_again(RowState which);                   /* searches the rows with this state again. False: a job runs, or there is none */
TagRow *tagjob_rows(int *n);
TagJob  tagjob_running(void);
int     tagjob_done(void);                              /* how many rows of the job have an answer */
int     tagjob_total(void);
void    tagjob_poll(void (*changed)(const char *path)); /* each frame. changed: this file has new tags */
unsigned tagjob_fields(const TagRow *r, bool replace);  /* what a write changes */
void    tagjob_write(bool replace);
int     tagjob_undo_count(void);                        /* files that the last write changed, also before a restart */
bool    tagjob_rests(void);                             /* a write that did all songs except those that the player has open */
void    tagjob_undo(void);                              /* the songs of such a write that wait stay as they are */
int     tagjob_waits(void);                             /* the songs that an undo changes when the player closed them */
int     tagjob_undone(int *failed);                     /* of the last undo, -1: none ended since the last call */
#define TAGJOB_OPEN 3
void    tagjob_playing(const char *const path[TAGJOB_OPEN]);   /* the files that the player has open now, or NULL */
void    tagjob_cancel(void);                            /* ends a search. The answers so far stay */
void    tagjob_stop(void);                              /* ends a search */
void    tagjob_finish(void);                            /* after the player closed its files: the changes that wait run now */

#endif
