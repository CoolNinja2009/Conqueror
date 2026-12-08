/* media.h: video durations for the file list, read from the Windows property system (System.Media.Duration, what
 * Explorer's Length column shows) on a background thread, kept in memory and in the media_cache table.
 *
 * The list asks for the rows it draws, every frame: media_duration never touches the disk. What isn't known yet
 * is queued, newest first; a request not asked for since the last frame (scrolled away) is dropped before it is
 * read, and the queue holds at most MEDIA_QUEUE. An online-only file is never opened: only what the property
 * system has without reading it (often nothing). A read that takes longer than MEDIA_TIMEOUT_MS is given up: that
 * file counts as having no duration and a fresh thread carries on with the rest.
 *
 * A cached duration is used only while the file's size and modification time match. The cache is disposable
 * (Clear thumbnails empties it) and never holds watch history. */
#ifndef SPLORER_MEDIA_H
#define SPLORER_MEDIA_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#define MEDIA_QUEUE 64
#define MEDIA_TIMEOUT_MS 10000
#define MEDIA_KEEP 20000          /* rows kept in media_cache; the least recently read go first */

void media_load(void);            /* after db_open */
void media_free(void);            /* before db_close: stops the reader */
void media_set_wake(void (*wake)(void));   /* called from the reader when a duration arrives */

/* Once a frame, before the list asks: what wasn't asked for in the last frame leaves the queue. */
void media_frame(void);

/* The video's length in ms, from memory: true when known. False while it's being read or when there is none; a
 * read is queued if needed. attrs: the file's attributes (online-only files are never opened). */
bool media_duration(const wchar_t *path, uint64_t size, uint64_t mtime, uint32_t attrs, int64_t *ms);

int  media_count(void);           /* durations kept */
int  media_waiting(void);         /* requests queued or being read */
void media_clear(void);           /* Clear thumbnails: forget them all, here and on disk */

/* The property read itself, on the calling thread (tests). -1: none. */
int64_t media_read_duration(const wchar_t *path, bool online_only);

#endif
