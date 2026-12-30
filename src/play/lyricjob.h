/* lyricjob.h: finds the words of the song that plays: next to the file, in its tags, in the cache, then at LRCLIB. */
#ifndef PLAY_LYRICJOB_H
#define PLAY_LYRICJOB_H

#include <stdbool.h>
#include "lyrics.h"
#include "plist.h"

typedef enum LyricState { LYRIC_NONE, LYRIC_LOOKS, LYRIC_FOUND, LYRIC_MISSING, LYRIC_INSTRUMENTAL, LYRIC_OFFLINE } LyricState;
typedef enum LyricFrom { LYRIC_FROM_FILE, LYRIC_FROM_TAG, LYRIC_FROM_WEB } LyricFrom;

/* Asks for a song. tag: the words in its tags, or NULL. again: also when an earlier search found nothing. online: LRCLIB may be asked. */
void lyricjob_ask(const PlistItem *it, const char *tag, bool online, bool again);
/* The answer for the song that was asked last. l belongs to the job, until the next call of ask or poll. */
LyricState lyricjob_poll(const Lyrics **l, LyricFrom *from);
void lyricjob_stop(void);

#endif
