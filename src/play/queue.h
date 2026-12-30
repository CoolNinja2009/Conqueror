/* queue.h: the playlist of the player. mpv has the files and their order; Q.l is a copy of it with tags. Each change goes to both.
 *
 * Music mode: songs follow each other without a gap, and shuffle works. Video mode: each video stops on its last picture, and "Up next"
 * counts down. The queue is kept in player-queue.m3u8 of the state folder, and the one before it in player-queue-last.m3u8. */
#ifndef PLAY_QUEUE_H
#define PLAY_QUEUE_H

#include "mpvlib.h"
#include "plist.h"
#include "shuffle.h"

typedef struct Queue {
    PList l;
    PlistMode choice, mode;     /* what the user chose, and what the queue is now (PLIST_MUSIC or PLIST_VIDEOS) */
    ShuffleKind shuffle;        /* the choice of the user; it works in music mode only */
    PlistRepeat repeat;
    unsigned changes;           /* a new number after each change of the list */
} Queue;
extern Queue Q;

void queue_init(void);          /* after mpv started */
void queue_start(const char *const *files, int n);   /* of the command line. Without a file, the kept queue comes back and waits */
void queue_frame(void);
void queue_close(void);
void queue_hold_end(bool on);   /* true: the player stops at the end of the item (the sleep timer) */
void queue_event(const mpv_event *e);   /* playlist changes and replies */
#define QUEUE_REPLY 0xC0DEull           /* the reply number of the commands here */

static inline bool queue_music(void) { return Q.mode == PLIST_MUSIC; }
/* The item that plays, or NULL. */
const PlistItem *queue_now(void);
/* Its title for the user, and its artist ("" when not known). */
void    queue_drop_id(char *title);   /* removes the ID of a YouTube video at the end of a name */
void queue_title(const PlistItem *it, char *out, size_t cap);

/* Opens files, folders or playlist files in place of the queue, and plays. index: which one plays first. */
void queue_open(const char *const *paths, int n, int index);
/* Puts files into the queue: next true, after the item that plays. at >= 0: at this place. */
void queue_add(const char *const *paths, int n, bool next, int at);
void queue_play(int i);
void queue_play_next(int i);    /* moves an item after the one that plays */
void queue_remove(int i);
void queue_move(int from, int to);
void queue_clear(void);         /* all but the item that plays */
void queue_step(int dir);       /* the next or the previous one */
int  queue_next_index(void);    /* what comes after the item that plays, -1: nothing */
void queue_sort(int by);        /* 0: album, disc and track, 1: title, 2: artist, 3: file name */
ShuffleKind queue_shuffle_kind(void);   /* the kind that the button turns on */
void queue_set_shuffle(ShuffleKind k);
void queue_set_repeat(PlistRepeat r);
void queue_set_mode(PlistMode choice);

bool queue_save_as(const char *path);
bool queue_has_last(void);
void queue_open_last(void);     /* the queue before this one */
double queue_length(int *unknown);   /* seconds of all items. unknown: how many have no length */
int  queue_find(int64_t id);
void queue_reread(const char *path);   /* the tags of this file changed */

#endif
