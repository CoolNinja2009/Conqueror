/* artjob.h: looks for the covers of many songs on a worker, one after the other (covers.c). */
#ifndef PLAY_ARTJOB_H
#define PLAY_ARTJOB_H

#include <stdbool.h>
#include "plist.h"

/* Asks for a song. front: before the others (a row that the user sees). A song is asked for once in each run. */
void artjob_add(const PlistItem *it, bool front);
int  artjob_left(void);
int  artjob_found(void);         /* since the last call of artjob_reset */
void artjob_reset(void);
bool artjob_news(void);          /* a cover came since the last call */
void artjob_cancel(void);        /* forgets the songs that wait */
void artjob_stop(void);

#endif
