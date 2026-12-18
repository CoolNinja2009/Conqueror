/* covers.h: cover art from the internet for songs that have none (docs/superpowers/specs/2026-12-18-cover-art-design.md).
 *
 * The player (src/play/vis.c) starts a search for a song with no cover. A worker thread asks iTunes, Deezer and
 * MusicBrainz with the Cover Art Archive, in this order, and keeps the found picture in the cache folder
 * (CONQUEROR_STATE_DIR\covers, or %LOCALAPPDATA%\Conqueror\covers). Conqueror's file list then shows the cached
 * picture as the thumbnail of the song (covers_cached). Music files are never changed.
 *
 * Cache folder:
 *   k-<hash of the song>.jpg   the picture of a song (normalised artist and title)
 *   f-<hash of the path>.txt   "<size> <last-write time> <hash of the song>": which song a file is
 *   n-<hash of the song>.txt   no source had the song, at this time (FILETIME); kept for 7 days
 *   settings.txt               "find=off" when the user turned the search off */
#ifndef CONQUEROR_COVERS_H
#define CONQUEROR_COVERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#define COVERS_TEXT 256

typedef struct CoverSong {
    char artist[COVERS_TEXT], title[COVERS_TEXT];   /* UTF-8; artist can be empty */
    double duration;                                /* seconds; 0 when not known */
} CoverSong;

/* ---- the rules (no network, no files) ---- */

/* Lower case, Latin accents removed, text in brackets and "feat. ..." removed, punctuation removed, one space
 * between words. */
void covers_normalise(const char *in, char *out, size_t cap);
/* The song in a file name (UTF-8, with or without its folder): "Artist - Title.mp3". A track number at the start
 * ("01 ", "01. ", "01 - ", "1-01 ") is removed. No " - ": a title only. False when no title is left. */
bool covers_song_from_name(const char *name, CoverSong *out);
/* A result of a source is the song: the normalised artists and titles are equal, or one contains the other. With no
 * artist, the titles must be equal and the durations must be known and within 10 seconds. */
bool covers_match(const CoverSong *want, const char *artist, const char *title, double duration);
/* -1 when the result is not the song (covers_match); else lower is better: the same title first, then the nearest
 * duration. The pick functions take the result with the lowest score. */
double covers_score(const CoverSong *want, const char *artist, const char *title, double duration);

/* The request URLs, and the picture in an answer. The pick functions return 1 for a match, 0 when no result
 * matches, and -1 when the answer is not a valid answer of the source (not JSON, or an error object). */
bool covers_url_itunes(const CoverSong *s, char *url, size_t cap);
bool covers_url_deezer(const CoverSong *s, char *url, size_t cap);
bool covers_url_musicbrainz(const CoverSong *s, char *url, size_t cap);
int covers_pick_itunes(const char *json, size_t len, const CoverSong *s, char *picture_url, size_t cap);
int covers_pick_deezer(const char *json, size_t len, const CoverSong *s, char *picture_url, size_t cap);
/* The release groups of the matching recordings (up to max ids, 36 characters each), the first match first: the
 * count, 0 for no match, or -1 as above. */
int covers_pick_musicbrainz(const char *json, size_t len, const CoverSong *s, char ids[][40], int max);
/* The name of a song in the cache (a hash of the normalised artist and title). */
uint64_t covers_song_hash(const CoverSong *s);
/* True for the start of a JPEG or a PNG file. */
bool covers_is_picture(const void *data, size_t len);

/* ---- the cache and the setting ---- */

/* The cache folder (made when it is not there). out holds cap characters. */
bool covers_folder(wchar_t *out, int cap);
/* "Find cover art online": on unless the user turned it off. */
bool covers_enabled(void);
void covers_set_enabled(bool on);
/* The cached picture of a file, when the player found one for it and the file has the same size and last-write
 * time (FILETIME) now. For the file list: no network, and a small memory of recent answers, so it is fast enough
 * for each frame. */
bool covers_cached(const wchar_t *path, uint64_t size, uint64_t mtime, wchar_t *picture, int cap);

/* ---- the search (the player) ---- */

typedef enum CoversState {
    COVERS_IDLE,          /* no search was started */
    COVERS_BUSY,
    COVERS_FOUND,         /* picture holds the path of the cached picture */
    COVERS_NOT_FOUND,     /* at least one source answered, and none had the song */
    COVERS_OFFLINE,       /* no source answered */
} CoversState;

/* Starts the search for a file (it replaces a search that runs). tags: the song in the tags of the file, or NULL;
 * its title can be empty. The file name is the second key. */
void covers_start(const wchar_t *path, uint64_t size, uint64_t mtime, const CoverSong *tags);
/* The state of the last search. picture: cap characters, or NULL. */
CoversState covers_poll(wchar_t *picture, int cap);
/* Stops the worker (it does not wait for a request that runs: the process can end). */
void covers_shutdown(void);

#endif
