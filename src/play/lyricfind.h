/* lyricfind.h: where the words of one song come from: the .lrc file next to it, its tags, the cache, LRCLIB, and at last the subtitles of its
 * video on YouTube. For a worker: a search takes seconds.
 *
 * LRCLIB gets the names, the album and the length of the song. YouTube gets the ID of the video, or the names. Without online, nothing goes
 * out, and without folder, nothing stays. No names and no words are in a log. */
#ifndef PLAY_LYRICFIND_H
#define PLAY_LYRICFIND_H

#include <stdbool.h>
#include <wchar.h>

#include "lyrics.h"

typedef enum LyricState { LYRIC_NONE, LYRIC_LOOKS, LYRIC_FOUND, LYRIC_MISSING, LYRIC_INSTRUMENTAL, LYRIC_OFFLINE } LyricState;
typedef enum LyricFrom { LYRIC_FROM_FILE, LYRIC_FROM_TAG, LYRIC_FROM_WEB, LYRIC_FROM_YOUTUBE } LyricFrom;

typedef struct LyricAsk {
    char *path, *artist, *title, *album;   /* never NULL */
    char *tag;                  /* the words in the tags, or NULL */
    double length;              /* seconds, 0: not known */
    bool online, youtube;       /* LRCLIB and YouTube may be asked */
    bool again;                 /* also when an earlier search found nothing */
    bool any;                   /* words without times next to the file or in its tags are enough */
    const wchar_t *folder;      /* of the cache, or NULL */
} LyricAsk;

typedef struct LyricAnswer {
    LyricState state;
    LyricFrom from;
    Lyrics l;
    char *text;                 /* the text of an LRC file, when the words are from LRCLIB or YouTube */
} LyricAnswer;

LyricAnswer lyricfind(const LyricAsk *a, bool (*stop)(void *ctx), void *ctx);
void lyricfind_free(LyricAnswer *r);

/* The .lrc file next to a song: its path into out (cap characters). False for an address or a path that is too long. */
bool lyricfind_beside(const char *path, wchar_t *out, int cap);

#endif
