/* tagread.h: the tags, the length and the size of the files of the playlist, read on a worker. */
#ifndef PLAY_TAGREAD_H
#define PLAY_TAGREAD_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#include "plist.h"

typedef struct TagInfo {
    int64_t id;                 /* of tagread_add */
    char title[256], artist[256], album[256], album_artist[256], genre[128];   /* UTF-8, "" when the file has none */
    int year, disc, track, rating;
    double length, bpm;         /* 0: not known */
    uint64_t size, written;
} TagInfo;

/* Reads one file now, on the thread of the caller (it needs plat_thread_os_begin). */
void tagread_file(const wchar_t *path, PlistKind kind, TagInfo *out);

/* Asks for a file. Files that were asked for first are read first. */
void tagread_add(int64_t id, const char *path, PlistKind kind);
/* The next answer. False: none now. */
bool tagread_poll(TagInfo *out);
int  tagread_left(void);        /* files that have no answer yet */
void tagread_clear(void);       /* forgets the files that wait */
void tagread_stop(void);

#endif
