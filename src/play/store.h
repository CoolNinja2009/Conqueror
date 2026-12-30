/* store.h: small files of the player in its state folder: whole files, the choices (player-prefs.conf) and which songs played
 * (player-plays.txt: "<hash of the path> <plays> <skips> <file time of the last play> <part of a video that played, of 1000>" on each line). For the window thread. */
#ifndef PLAY_STORE_H
#define PLAY_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

/* The bytes of a file with a zero after them, for free(). NULL: it is not there, it cannot be read, or it is larger than max. */
char *store_read(const wchar_t *path, size_t max, size_t *len);
/* Writes a new file and puts it in the place of the old one, so that a stop at any time leaves one of the two. */
bool store_write(const wchar_t *path, const void *data, size_t len);
/* The queue of the next start. text NULL: there are no items. The file goes away only when the user emptied the queue. A queue that is
 * empty because the file was not read yet, or could not be read, changes nothing. */
bool store_write_queue(const wchar_t *path, const char *text, size_t len, bool emptied);

/* Two windows can write the same files, so each write reads the file again and puts only its own changes on top. */

/* The choices. A test or private playback without a state folder keeps them in memory only. */
int  pref_int(const char *key, int def);
void pref_set_int(const char *key, int value);
const char *pref_text(const char *key, const char *def);   /* valid until the next pref call */
void pref_set_text(const char *key, const char *value);

typedef struct Plays {
    int plays, skips;
    double hours;      /* since the last play, below 0: never */
    double part;       /* a video that did not play to its end: how far it is, from 0 to 1 */
} Plays;
Plays plays_of(const char *path);
void  plays_note(const char *path, bool skipped);
/* A video stopped here: from 0.9 it is watched. */
void  plays_part(const char *path, double part);
void  plays_watched(const char *path, bool on);   /* the user marks a video */

/* One start of a song in music mode, for the shuffle. player-log.txt has a line for each: "<start, file time, hex> <hash of the path>
 * <how> <seconds heard> <seconds> <end> <local hour> <hash of the song before, or 0>". */
typedef struct PlayEvent {
    uint64_t start, song, before;
    int  heard, length;      /* seconds */
    int  hour;               /* local, 0 to 23 */
    char how;                /* h by hand, s the shuffle chose it, o the next in order */
    char end;                /* e the song ended, n Next, p the user chose a different song, q the player closed or went back, x removed */
} PlayEvent;
uint64_t plays_hash(const char *path);
void  plays_log(const PlayEvent *e);
const PlayEvent *plays_log_read(int *n);   /* all lines and the ones of this window, by time. Valid until the next call of this file */
unsigned plays_log_changes(void);          /* a new number after each change */

/* Forgets all plays, and the log. */
void  plays_clear(void);
/* The user cleared the playback history in Conqueror after this file time, while this player ran. */
bool  store_cleared_after(uint64_t t);
/* Private playback: nothing is written from now on. */
void  store_private(bool on);
bool  store_is_private(void);
void  store_close(void);   /* writes what is not written yet */

#endif
