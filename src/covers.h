/* covers.h: cover art from the internet for songs that have none.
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
 *   a-<hash of the song>.txt   the same for the album of the song
 *   u-<hash of the path>.txt   the name of the picture that the user chose for a file:
 *   u-<hash of the path>-<time>.jpg or .png (a new name for each change)
 *   t-<hash of the path>.jpg  a JPEG copy of a picture next to a song in another format (covers_readable)
 *   settings.txt              "find=off" when the user turned the search off, "youtube=off" for YouTube only
 *   i-, y-                    of the search on YouTube (ytcover.h) */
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
    bool loose;                                     /* title holds the words of artist and title in any order */
    char album[COVERS_TEXT];                        /* "" when not known: then no search for the cover of the album */
} CoverSong;

/* ---- the rules (no network, no files) ---- */

/* Lower case, Latin accents removed, text in brackets and "feat. ..." removed, punctuation removed, one space
 * between words. */
void covers_normalise(const char *in, char *out, size_t cap);
/* covers_normalise, then the words that are not the song are removed: "official audio", "lyrics" at the end, "prod
 * ...", and a variant mark ("slowed", "sped up", "reverb", "nightcore", "8d", ...) with all the words after it.
 * True for such a changed version: its duration does not count. */
bool covers_clean(const char *in, char *out, size_t cap);
/* The words of a name, also those in brackets. */
void covers_plain(const char *in, char *out, size_t cap);
/* The words of a title that make a different recording (live, remix, acoustic, ...), one bit for each. */
unsigned covers_version(const char *name);
/* The song in a file name (UTF-8, with or without its folder): "Artist - Title.mp3". A track number at the start
 * ("01 ", "01. ", "01 - ", "1-01 ") is removed. No " - ": a title only. False when no title is left. */
bool covers_song_from_name(const char *name, CoverSong *out);
/* A result of a source is the song: the clean artists and titles are equal, or one contains the other. With no
 * artist, the titles must be equal and the durations must be known and within 10 seconds (no duration check for a
 * changed version). A loose key: all the title words of the result are in the text, and the artist words of the
 * result explain the other words (one word more is allowed); or the title is all of the text, with the duration
 * check (a title of two words or more passes when a duration is not known). */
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
/* The front cover of an album in an answer of MusicBrainz (release groups) or iTunes (albums): both names must be equal. */
int covers_pick_album(const char *json, size_t len, const char *artist, const char *album, char *picture_url, size_t cap);
/* The name of a song in the cache (a hash of the normalised artist and title). */
uint64_t covers_song_hash(const CoverSong *s);
/* True for the start of a JPEG or a PNG file. */
bool covers_is_picture(const void *data, size_t len);

/* ---- the cache and the setting ---- */

/* The cache folder (made when it is not there). out holds cap characters. */
bool covers_folder(wchar_t *out, int cap);
/* "Find cover art and lyrics online": on unless the user turned it off. */
bool covers_enabled(void);
void covers_set_enabled(bool on);
/* "Find covers, names and lyrics on YouTube": on with covers_enabled, unless the user turned it off. */
bool covers_youtube_enabled(void);
void covers_set_youtube(bool on);
/* The cached picture of a file, when the player found one for it and the file has the same size and last-write
 * time (FILETIME) now. For the file list: no network, and a small memory of recent answers, so it is fast enough
 * for each frame. */
bool covers_cached(const wchar_t *path, uint64_t size, uint64_t mtime, wchar_t *picture, int cap);

/* A picture next to a song: "<song name>.jpg" (also .jpeg, .png, .webp; yt-dlp writes it), then cover, folder,
 * front or album with these extensions, in the folder of the song. covers_cached gives it before a cover from the
 * internet. The player uses the cover in the file first. */
bool covers_beside(const wchar_t *song, wchar_t *picture, int cap);
/* A picture as a JPEG or PNG file: the same path, or a JPEG copy in the cache (t-<hash of the path>.jpg) for WebP and
 * the other formats that Windows can read. For the player, which decodes JPEG and PNG only. */
bool covers_readable(const wchar_t *picture, wchar_t *out, int cap);

/* ---- the covers that the user chose ("Add cover art" in the right-click menu of a song) ---- */

/* The picture that the user chose for a song. It wins over the cover in the file and over a cover from the
 * internet, also when the search is off. covers_cached gives it too. */
bool covers_own(const wchar_t *song, wchar_t *picture, int cap);
/* Keeps a copy of a picture as the cover of a song: 1 done, 0 not a picture, -1 the picture could not be read or
 * saved. A JPEG or PNG of 8 MB or less is copied; another format (WebP, ...) becomes a JPEG of 1200 pixels or less.
 * It replaces the last picture of the song. */
int covers_set_own(const wchar_t *song, const wchar_t *picture);
/* Removes the cover that the user chose. False when the song had none. */
bool covers_remove_own(const wchar_t *song);
/* True when a picture of covers_cached is a cover that the user chose (not one from the internet). */
bool covers_is_own(const wchar_t *picture);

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
/* The same search on the thread of the caller, for many songs one after the other. stop (or NULL) can end it: the answer is
 * then COVERS_BUSY. After the song itself, it looks for the album of the tags. */
CoversState covers_find(const wchar_t *path, uint64_t size, uint64_t mtime, const CoverSong *tags, bool (*stop)(void *ctx),
                        void *ctx, wchar_t *picture, int cap);
/* Keeps the picture of an address as the cover of a file. */
bool covers_keep(const wchar_t *path, uint64_t size, uint64_t mtime, const CoverSong *song, const char *url,
                 bool (*stop)(void *ctx), void *ctx);
/* The tags of a file changed, so its size and time did too: the cover stays. */
void covers_moved(const wchar_t *path, uint64_t old_size, uint64_t old_mtime, uint64_t size, uint64_t mtime);
/* The found cover of a file is wrong: it goes, and no search looks for this file again (until its tags change). */
void covers_reject(const wchar_t *path, uint64_t size, uint64_t mtime);
/* True for a picture from the internet (a name of covers_cached). */
bool covers_is_cache(const wchar_t *picture);
/* Where such a picture comes from. */
typedef enum CoversSource { COVERS_FROM_DATABASE, COVERS_FROM_YOUTUBE, COVERS_FROM_VIDEO } CoversSource;   /* VIDEO: the picture of the video of this file */
CoversSource covers_source(const wchar_t *picture);
/* The ID of the video that a song comes from: in its name ("Title [ID].mp3") or in its comment. */
bool covers_video_id(const wchar_t *path, char id[12]);
/* Stops the worker (it does not wait for a request that runs: the process can end). */
void covers_shutdown(void);

#endif
