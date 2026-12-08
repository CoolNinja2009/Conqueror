/* player.h: tracked playback in mpv (PRODUCT_SPEC "Video thumbnails and playback").
 *
 * player_play starts mpv as a child with a JSON IPC server on a named pipe whose name is random for each launch, and
 * talks to it only once the pipe's server is that mpv process. It observes path, time-pos, duration, pause and
 * eof-reached, and the file-loaded, seek, playback-restart, end-file and shutdown events, and reports to watch
 * history (watch.h) as one session per file: every 5 s while playing, at once on pause, after a committed seek, when
 * the file ends (end-file "eof" or eof-reached: watched), when it changes to another file, and when mpv quits or
 * the pipe breaks (a crash keeps the latest position). The start position is given on mpv's command line
 * (--start), so it applies to the file asked for once it has loaded; nothing is reported until mpv's first
 * playback-restart for a file, so a 0:00 before that seek can't wipe saved progress. --resume-playback=no keeps
 * mpv's own watch-later positions out of it.
 *
 * mpv is found from, in order: the player.mpv setting, BARESPLORER_MPV, mpv.exe next to BareSplorer.exe (or in its
 * mpv folder), PATH, then Windows' App Paths entry for mpv.exe (where mpv's own installer registers it). */
#ifndef SPLORER_PLAYER_H
#define SPLORER_PLAYER_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#define PLAYER_SAVE_MS 5000

typedef enum PlayerResult {
    PLAYER_STARTED,
    PLAYER_NO_MPV,          /* no mpv.exe found */
    PLAYER_FAILED,          /* mpv couldn't be started */
} PlayerResult;

/* The mpv.exe to use, or false. */
bool player_find_mpv(wchar_t *out, int cap);

/* Plays path from start_ms (0: the beginning). */
PlayerResult player_play(const wchar_t *path, int64_t start_ms);

void player_set_wake(void (*wake)(void));   /* called after each saved checkpoint, from the player's thread */
int  player_running(void);                  /* players being followed */

/* Stops following every player (each saves where it was first); mpv itself keeps playing. Before db_close. */
void player_quit(void);

/* Tests: follow an mpv-like IPC server already listening on pipe, for file (no process, no owner check). */
bool player_follow_pipe(const wchar_t *pipe, const wchar_t *file);
/* Tests: waits up to ms for every player to finish. */
bool player_wait(int ms);
/* Tests: ends every mpv this run started, as a crash would. */
void player_kill(void);

#endif
