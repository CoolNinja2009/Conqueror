/* lyricjob.h: the words of the song that plays, on a worker (lyricfind.h). For the window thread. */
#ifndef PLAY_LYRICJOB_H
#define PLAY_LYRICJOB_H

#include <stdbool.h>
#include "lyricfind.h"
#include "plist.h"

/* Asks for a song. tag: the words in its tags, or NULL. again: also when an earlier search found nothing. The switches for online search and
 * private playback decide what is asked. */
void lyricjob_ask(const PlistItem *it, const char *tag, bool again);
/* The answer for the song that was asked last. l belongs to the job, until the next call of ask or poll. */
LyricState lyricjob_poll(const Lyrics **l, LyricFrom *from);
void lyricjob_stop(void);

/* A question for an item of the queue, only with its names. NULL without memory. */
LyricAsk *lyricjob_new(const PlistItem *it);
void lyricjob_drop(LyricAsk *a);
const wchar_t *lyricjob_folder(void);   /* the cache. NULL in private playback */

#endif
