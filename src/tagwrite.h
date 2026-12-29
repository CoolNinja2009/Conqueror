/* tagwrite.h: writes tags to songs, with a journal that can take the change back, also after a restart.
 *
 * The journal is a text file: one line for each changed field, with the path, the property, the old and the new value. A line is on the disk
 * before the file of the song changes. An undo puts an old value back only where the new value is still in the file. The calls need
 * plat_thread_os_begin on their thread. */
#ifndef CONQUEROR_TAGWRITE_H
#define CONQUEROR_TAGWRITE_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#include "tagfind.h"

typedef enum TagWrite {
    TAGW_OK,
    TAGW_FAILED,     /* read-only, open in another program, or the disk said no */
    TAGW_NO_FIELD,   /* this type of file can't hold a tag */
    TAGW_CLOUD,      /* the file is only online: a write would download it */
} TagWrite;

/* The tags of a file now. False when it has no readable tags. */
bool tagwrite_read(const wchar_t *path, TagSet *out);
/* Starts a new change: its first song that gets new tags replaces the journal of the change before. Without this call, the next songs join
 * that change. False: no write must follow. */
bool tagwrite_begin(const wchar_t *journal);
/* Writes the fields of new_tags to a file. The last journal of tagwrite_begin gets the old values. */
TagWrite tagwrite_file(const wchar_t *journal, const wchar_t *path, unsigned fields, const TagSet *new_tags);
/* How many files the journal can take back. */
int  tagwrite_undo_count(const wchar_t *journal);
/* Puts the old values back, tells each file to done, and removes the journal when no file failed or waits. busy (or NULL): this file must
 * not change now. waits: how many of these there are; call again for them. Returns the files that changed. */
int  tagwrite_undo(const wchar_t *journal, int *failed, int *waits, bool (*busy)(const char *path), void (*done)(void *ctx, const wchar_t *path), void *ctx);

#endif
