/* libname.h: what the names of files say about films, episodes and songs.
 * Pure text: no files, no worker, no UI (tests/test_libname.c). All text is UTF-8. A path is relative to the folder that
 * the user added to the library, and a slash and a backslash both separate its parts. */
#ifndef CONQUEROR_LIBNAME_H
#define CONQUEROR_LIBNAME_H

#include <stdbool.h>

enum { LIBNAME_MAX = 192 };

typedef enum LibVideoKind {
    LIB_OTHER,     /* no episode number, no year and no release tag: a clip, or a film with a plain name */
    LIB_FILM,      /* a year or a release tag (1080p, BluRay, x264 ...) */
    LIB_EPISODE,   /* a season and an episode number, or only an episode number in a series folder */
} LibVideoKind;

typedef struct LibVideoName {
    LibVideoKind kind;
    char title[LIBNAME_MAX];     /* the film, or the name of the series. Never empty */
    int  year;                   /* of the film or the series; 0: not known */
    int  season;                 /* episodes: 0 is Specials; 1 when the name gives no season */
    int  episode, episode_to;    /* 0: none. S01E03-E04 gives 3 and 4; one episode gives the same number two times */
    char part[LIBNAME_MAX];      /* the title of the episode, or empty */
} LibVideoName;

/* Reads a video name. False when the file is not for the library: a sample, a trailer or an extra. */
bool libname_video(const char *rel, LibVideoName *out);

/* One line for a card: "Paper Moons (2021)" or "Tidewater S01E02". A clip or an extra gives the name of its file without the
 * extension. path can be a full path. */
void libname_label(const char *path, char *out, int cap);

typedef struct LibSongName {
    char title[LIBNAME_MAX];     /* never empty */
    char artist[LIBNAME_MAX];    /* empty: not known */
    char album[LIBNAME_MAX];     /* empty: not known */
    int  disc, track;            /* 0: not known */
} LibSongName;

/* Reads a song name, for a file without tags: "Artist/Album/01 - Title.mp3", "Artist - Album/1-03 Title.flac". */
void libname_song(const char *rel, LibSongName *out);

/* The text that decides if two names are the same series, artist or album: lower case, without
 * accents (é is e), punctuation or a first "the", with one space between words. A name of punctuation only gives its own text. */
void libname_key(const char *name, char *out, int cap);

/* "7/12" gives 7; "A3" and "" give 0. For the track and disc tags. */
int  libname_number(const char *text);

#endif
