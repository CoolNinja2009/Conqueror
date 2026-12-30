/* plist.h: what a playlist is. The items, music or video, the order, "Play next", episodes, and M3U8 files.
 *
 * Pure: no mpv, no Bare, no files, no threads (tests/test_plist.c). queue.c keeps one PList equal to the playlist of mpv. All text is
 * UTF-8. A path is a local path of the system or an address with "://". */
#ifndef CONQUEROR_PLIST_H
#define CONQUEROR_PLIST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum PlistKind { PLIST_OTHER, PLIST_SONG, PLIST_VIDEO } PlistKind;
typedef enum PlistMode { PLIST_AUTO, PLIST_MUSIC, PLIST_VIDEOS } PlistMode;
typedef enum PlistRepeat { PLIST_REPEAT_OFF, PLIST_REPEAT_ALL, PLIST_REPEAT_ONE } PlistRepeat;

typedef struct PlistItem {
    int64_t id;                 /* the entry of mpv; 0: not in mpv yet */
    double  order;              /* the place without shuffle */
    char   *path;               /* never NULL */
    char   *title, *artist, *album, *album_artist, *genre;   /* never NULL, "" when not known */
    int     year, disc, track;  /* 0: not known */
    double  length;             /* seconds, 0: not known */
    int     rating;             /* 0 to 99, as the tag keeps it */
    double  bpm;                /* 0: not known */
    uint64_t size, written;     /* of the file, 0: not known */
    bool    asked, read;        /* the tags of the file: their read was asked for, and it ended */
    bool    next;               /* "Play next" put it here, and it did not play yet */
    bool    picked;             /* the user selected it in the queue */
    PlistKind kind;
} PlistItem;

typedef struct PList {
    PlistItem *v;
    int n, cap;
    int at;                     /* the item that plays, -1: none */
} PList;

/* A song or a video by its extension. An address without a known extension is PLIST_OTHER. */
PlistKind plist_kind(const char *path);
/* The name of the file without its folder (and without its extension when ext is false). out has cap bytes. */
void plist_name(const char *path, bool ext, char *out, size_t cap);

/* More than half of the songs and videos are songs: music. A tie, or no known file: the kind of the item that plays decides, and
 * without it video. choice other than PLIST_AUTO wins. */
PlistMode plist_mode(const PList *l, PlistMode choice);

void plist_free(PList *l);
/* Puts an item with this path at index (or at the end for a larger one). NULL without memory. The order is after the item before it. */
PlistItem *plist_insert(PList *l, int index, const char *path);
void plist_remove(PList *l, int index);
/* A queue that autoload.lua doubled (up to 1.0.5): almost each file is there two times. Removes the second ones and gives the new index
 * of the item at index. A list with only some files two times stays as it is. */
int plist_undouble(PList *l, int index);
/* The item moves from its index to the index `to` in the list without it. at follows the item that plays. */
void plist_move(PList *l, int from, int to);
/* Sets a text of an item ("" for NULL). */
void plist_set(char **field, const char *text);
/* Where "Play next" puts an item: after the item that plays and after the other items that "Play next" put there. */
int  plist_next_place(const PList *l);
/* The items by their order without shuffle: out gets the indexes (n of them). */
void plist_unshuffled(const PList *l, int *out);
/* After a new order: the place without shuffle of each item becomes its index. */
void plist_number(PList *l);

/* One step of a change from one order to another. */
typedef struct PlistStep { int from, to; } PlistStep;
/* The moves (as plist_move) that turn the order 0..n-1 into want[]. steps has room for n. Returns the count, -1 without memory. */
int plist_steps(const int *want, int n, PlistStep *steps);

/* The next (dir 1) or previous (-1) episode of the series of the item, by season and number, else the neighbour in the list. -1: none. */
int plist_episode(const PList *l, int from, int dir);
/* "S2 E5  ·  The Bridge" for an episode, else "". */
void plist_episode_label(const PlistItem *it, char *out, size_t cap);

/* ---- M3U8 ---- */

typedef struct PlistFile {
    int    index;               /* the item that played, -1: not in the file */
    double pos;                 /* its position in seconds */
    PlistMode mode;
    PlistRepeat repeat;
    int    shuffle;             /* ShuffleKind of shuffle.h */
} PlistFile;

/* True for a text that is a stream of HLS and not a playlist of files: mpv must open it. */
bool plist_m3u_is_stream(const char *text, size_t len);
/* Adds the items of a playlist file to l. folder: the folder of the file, for relative paths, without a separator at its end. A line that is
 * not a local path, http or https is not taken. A text that is not UTF-8 is read as Windows-1252. extra (or NULL) gets the values that
 * plist_write kept. Returns the number of items. */
int plist_read(PList *l, const char *text, size_t len, const char *folder, PlistFile *extra);
/* The text of a playlist file, for free(). folder: paths below it become relative, or NULL. extra: NULL for a file for other programs. */
char *plist_write(const PList *l, const char *folder, const PlistFile *extra, size_t *len);

#endif
