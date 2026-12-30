/* lyricmany.h: "Get lyrics" for many songs of the queue, and "Save as .lrc" with its Undo. For the window thread.
 *
 * One worker looks for the words, one song at a time, and puts them into the cache (lyricfind.h). A second one writes .lrc files next to the
 * songs, only when the user asks for it and never over a file. Undo removes these files again, except those that changed since. */
#ifndef PLAY_LYRICMANY_H
#define PLAY_LYRICMANY_H

#include <stdbool.h>
#include <stdint.h>
#include "plist.h"

typedef struct LyricCount {
    int total, done;
    int timed, plain;        /* found, with and without times */
    int had;                 /* in an .lrc file or in the tags already */
    int silent;              /* songs without words */
    int missing, offline;
    bool runs;
} LyricCount;

/* The songs with these ids of the queue. False: a search or a save runs, or there is no song. */
bool lyricmany_start(const int64_t *ids, int n);
bool lyricmany_start_items(const PlistItem *items, int n);
bool lyricmany_can(void);                 /* online search is on, and no job runs */
void lyricmany_cancel(void);              /* what it found stays */
bool lyricmany_count(LyricCount *c);      /* false: no search to show */
void lyricmany_row(int place);            /* draws the progress or the result. place: a different number for each place in the window */

void lyricmany_save_one(const PlistItem *it);
bool lyricmany_saved(const char *path);   /* the last save wrote the .lrc file of this song: Undo can take it back */
void lyricmany_undo(void);

void lyricmany_frame(void);
void lyricmany_stop(void);

#endif
