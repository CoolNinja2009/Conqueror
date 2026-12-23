/* libgroup.h: the items of the media library, and their groups: films, series with seasons, artists with albums.
 * Pure: no files, no worker, no UI (tests/test_library.c). library.c makes the items on its worker, and the UI thread reads a
 * LibSnap that does not change. All text for the user is UTF-8. */
#ifndef CONQUEROR_LIBGROUP_H
#define CONQUEROR_LIBGROUP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#include "libname.h"
#include "plat/plat_sync.h"

#define LIB_FILM_MS (40 * 60000LL)      /* a video with a plain name and at least this length is a film */

/* The tags of a song. An empty text or 0: the file has no such tag. */
typedef struct LibTags {
    char title[LIBNAME_MAX], artist[LIBNAME_MAX], album_artist[LIBNAME_MAX], album[LIBNAME_MAX];
    int  year, disc, track;
} LibTags;

/* The fields of LibItem.tagged: their value comes from the file, not from its name. */
enum { LIB_T_TITLE = 1, LIB_T_ARTIST = 2, LIB_T_ALBUM_ARTIST = 4, LIB_T_ALBUM = 8, LIB_T_YEAR = 16, LIB_T_DISC = 32, LIB_T_TRACK = 64 };

/* One media file. It does not change after lib_item_new; each owner has a reference. */
typedef struct LibItem {
    PlatAtomic  refs;
    bool        song, read;             /* read: the tags and the length are read, or the file has none */
    uint8_t     tagged;                 /* LIB_T_* */
    uint8_t     kind;                   /* LibVideoKind of a video name */
    uint32_t    attrs;
    uint64_t    size, mtime;
    int64_t     length_ms;              /* -1: not known */
    int         year, season, episode, episode_to, disc, track;
    const char *title;                  /* the film, the series or the song */
    const char *part;                   /* videos: the title of the episode, or "" */
    const char *artist, *album_artist, *album;   /* songs, or "" */
    int         root;                   /* the characters of the path that are the folder of the library */
    wchar_t     path[1];                /* the full path; the texts follow in the same block */
} LibItem;

/* path = folder of root characters, a separator and the rest. tags NULL: not read. NULL when the library does not want the file
 * (a sample or a trailer), or without memory. */
LibItem *lib_item_new(const wchar_t *path, int root, bool song, uint64_t size, uint64_t mtime, uint32_t attrs,
                      const LibTags *tags, int64_t length_ms, bool read);
LibItem *lib_item_keep(LibItem *it);
void     lib_item_drop(LibItem *it);
void     lib_item_tags(const LibItem *it, LibTags *out);   /* only the values that come from the file */

typedef struct LibSeason { int number, first, count; } LibSeason;   /* first: in LibSnap.episodes */
typedef struct LibSeries {
    const char *title;
    int      year, first_season, seasons;
    int      first, count;              /* in LibSnap.episodes: all seasons */
    uint64_t newest;                    /* the time of its newest file */
} LibSeries;
typedef struct LibAlbum {
    const char *title, *artist;         /* "" : songs without an album */
    int      year, first, count;        /* first: in LibSnap.songs */
    int64_t  length_ms;                 /* 0: not known */
    uint64_t newest;
} LibAlbum;
typedef struct LibArtist {
    const char *name;
    int      first_album, albums, songs;
    uint64_t newest;
} LibArtist;

typedef struct LibSnap {
    PlatAtomic refs;
    LibItem  **items;                   /* all items, with a reference */
    int        count;
    const LibItem **films, **clips, **episodes, **songs;   /* films and clips: by name. The others: in the order of their groups */
    int        film_count, clip_count, episode_count, song_count;
    LibSeries *series;                  /* by name */
    int        series_count;
    LibSeason *seasons;
    int        season_count;
    LibAlbum  *albums;                  /* by artist, then year */
    int        album_count;
    LibArtist *artists;                 /* by name */
    int        artist_count;
    int       *films_new, *clips_new, *series_new, *artists_new;   /* the same lists, newest first */
} LibSnap;

/* Takes a reference of each item. NULL without memory. For a worker: it sorts. */
LibSnap *lib_snap_new(LibItem *const *items, int n);
LibSnap *lib_snap_keep(LibSnap *s);
void     lib_snap_drop(LibSnap *s);

#endif
