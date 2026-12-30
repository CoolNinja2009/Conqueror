/* player.h: tracked playback in mpv or VLC (PRODUCT_SPEC "Video thumbnails and playback").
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
 * mpv is found from, in order: the player.mpv setting, CONQUEROR_MPV, ConquerorPlayer.exe next to Conqueror.exe
 * with its libmpv-2.dll (our own player, src/play: libmpv with mpv's command line and IPC), mpv.exe next to
 * Conqueror.exe (or in its mpv folder), PATH, winget's Links folder (its mpv package is a portable one), then
 * Windows' App Paths entry for mpv.exe (where mpv's own installer registers it).
 *
 * VLC plays in ConquerorVLC.exe (src/plat/win/apps/vlc_helper.c), a LibVLC 3 window next to Conqueror.exe that
 * serves the same IPC events on a pipe it creates, so both are followed the same way and saved as "mpv" or "vlc".
 * LibVLC is found in the vlc folder next to Conqueror.exe, then CONQUEROR_VLC_DIR, then an installed VLC
 * (VideoLAN's InstallDir key). The "player" setting ("mpv" or "vlc") picks one; when it isn't there, the other plays. */
#ifndef SPLORER_PLAYER_H
#define SPLORER_PLAYER_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#define PLAYER_SAVE_MS 5000

typedef enum PlayerResult {
    PLAYER_STARTED,
    PLAYER_MISSING,         /* neither player (or not the one asked for) is installed */
    PLAYER_FAILED,          /* it couldn't be started */
} PlayerResult;

typedef enum PlayerKind {
    PLAYER_PREFERRED,       /* the "player" setting, else whichever is installed */
    PLAYER_MPV,
    PLAYER_VLC,
} PlayerKind;

/* The mpv.exe to use, or false. */
bool player_find_mpv(wchar_t *out, int cap);
/* Saves path as the mpv executable to use (player.mpv). False if it isn't a Windows executable. */
bool player_set_mpv(const wchar_t *path);
/* True when this version of Conqueror has the VLC helper (always on Windows). Without it, no text offers VLC. */
bool player_has_vlc(void);
/* ConquerorVLC.exe and the folder with libvlc.dll, or false. */
bool player_find_vlc(wchar_t *helper, int hcap, wchar_t *vlc_dir, int dcap);
bool player_available(PlayerKind k);        /* PLAYER_MPV or PLAYER_VLC; cheap enough to ask every frame */
PlayerKind player_preferred(void);          /* PLAYER_MPV or PLAYER_VLC */
/* The player Windows opens this file's type with: PLAYER_VLC for vlc.exe, PLAYER_MPV for mpv (or our player),
   PLAYER_PREFERRED for any other app or none. */
PlayerKind player_default_app(const wchar_t *path);
void player_set_preferred(PlayerKind k);

/* True if path is an audio file (mp3, flac, wav, ...) by its extension. Conqueror Player shows a visualiser for it.
   Audio gets no watch history: only videos go in Continue watching. */
bool player_is_audio(const wchar_t *path);

/* Plays path from start_ms (0: the beginning) in the player asked for. */
PlayerResult player_play(const wchar_t *path, int64_t start_ms, PlayerKind kind);
/* The same for the video path, but the player reads the copy at from (a seed has no bytes, its source has them). */
/* Plays the songs of a list, from the song at index. details: Conqueror Player also looks for their song details (it has a sheet for them).
 * Other players get the one song: they can't start in the middle of a list. */
bool player_is_own(void);   /* the preferred player is Conqueror Player */
PlayerResult player_play_list(const wchar_t *const *paths, int n, int index, bool details);
PlayerResult player_play_from(const wchar_t *path, const wchar_t *from, int64_t start_ms, PlayerKind kind);

void player_set_wake(void (*wake)(void));   /* called after each saved checkpoint, from the player's thread */
int  player_running(void);                  /* players being followed */

/* Stops following every player (each saves where it was first); the players keep playing. Before db_close. */
void player_quit(void);

/* Tests: follow an mpv-like IPC server already listening on pipe, for file (no process, no owner check). */
bool player_follow_pipe(const wchar_t *pipe, const wchar_t *file);
/* Tests: waits up to ms for every player to finish. */
bool player_wait(int ms);
/* Tests: ends every player this run started, as a crash would. */
void player_kill(void);
/* Tests: closes every player's window, as its close button would. */
void player_close(void);

/* What Conqueror Player keeps by itself in the state folder: the songs and videos that it played, and its queue. Clear also removes the queue. */
int  player_kept_count(void);
bool player_sound_connected(void);   /* the user connected AcoustID in the player (src/play/soundid.c) */
void player_sound_disconnect(void);
void player_kept_clear(void);

#endif
