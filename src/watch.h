/* watch.h: watch history, how far each video has been played (migration 6, docs/notes/schema.md section 7).
 *
 * A video is known by its volume and file ID, so a rename or move on the same volume keeps its progress; where
 * there's no ID (a search result, some network shares) by its path. Either way its size and modification time
 * must still match: a file replaced under the same name or ID starts again rather than inheriting progress.
 *
 * Everything is kept in memory (watch_find never touches the disk, so the file list can ask every frame) and
 * written on the database's writer thread. Players report through sessions: watch_begin gives each playback a
 * number, newer than any before, and a checkpoint from an older session than the video's latest is ignored, so a
 * player closing late can't overwrite a newer one. Mark watched and Clear progress count as the newest session.
 * Private playback (watch_set_private) writes nothing. All of it may be called from any thread. */
#ifndef SPLORER_WATCH_H
#define SPLORER_WATCH_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#define WATCH_PATH 1024

typedef struct WatchKey {
    wchar_t path[WATCH_PATH];   /* the full path as shown */
    uint32_t volume;            /* volume serial number */
    uint64_t file_id;
    bool has_id;                /* volume and file_id are real (not a search result's name hash) */
    uint64_t size, mtime;       /* bytes; FILETIME (UTC): the fingerprint */
} WatchKey;

typedef struct WatchInfo {
    int64_t position_ms;
    int64_t duration_ms;        /* -1: unknown */
    bool completed;             /* played to the end, or marked watched */
    int64_t watched_at;         /* Unix ms */
} WatchInfo;

typedef enum WatchEvent {
    WATCH_PROGRESS,             /* a regular checkpoint, a pause, a seek, a close */
    WATCH_ENDED,                /* played to the end on its own */
} WatchEvent;

/* ext: the extension without its dot, UTF-8, any capitals. */
bool watch_is_video(const char *ext, int len);

/* Fills a key by opening the file (attributes only). False if it can't be opened. */
bool watch_identify(const wchar_t *path, WatchKey *k);

void watch_load(void);          /* after db_open */
void watch_free(void);

/* What's kept for the video, from memory. False: nothing, or the file was replaced since. A rename the key
 * reveals (same ID, new path) is remembered. */
bool watch_find(const WatchKey *k, WatchInfo *out);
uint64_t watch_revision(void);                          /* changes to playback history during this run */
bool watch_has_progress(const WatchInfo *w);           /* a bar to draw: some position, or watched */
int64_t watch_resume_ms(const WatchInfo *w);           /* where Resume starts: 0 once watched */
float watch_fraction(const WatchInfo *w);              /* 0..1, or -1 when the duration is unknown */
void watch_label(const WatchInfo *w, char *out, int cap);   /* "24 of 90 minutes", "Watched", "24 minutes in" */

/* A playback starting. player: "mpv" or "vlc". Returns its session, or 0 when playback is private. */
int64_t watch_begin(const WatchKey *k, const char *player);
void    watch_checkpoint(int64_t session, const WatchKey *k, int64_t position_ms, int64_t duration_ms, WatchEvent ev);

void watch_mark(const WatchKey *k);     /* Mark watched */
void watch_clear(const WatchKey *k);    /* Clear progress */
void watch_clear_all(void);             /* Clear playback history */
int  watch_count(void);                 /* videos with progress or watched */
/* The videos with progress or watched, and how many of them were played to the end. Either can be NULL. */
void watch_stats(int *videos, int *completed);

/* Continue watching (Home): an unfinished video. key.path is the saved path, in lower case on Windows. */
typedef struct WatchItem {
    int64_t id;
    WatchKey key;
    WatchInfo info;
} WatchItem;

/* True when a video belongs in Continue watching on Home: at least 30 seconds or 5% played, less than 95% played, and
 * not watched to the end. */
bool watch_worth_resuming(const WatchInfo *w);
/* The unfinished videos from memory, the last watched first, without the ones that the user removed. Returns how many. */
int  watch_unfinished(WatchItem *out, int max);
/* Remove from Continue watching: the position stays, and a new playback of the video brings it back. */
void watch_hide(int64_t id);

void watch_set_private(bool on);
bool watch_private(void);

#endif
