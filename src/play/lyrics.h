/* lyrics.h: the words of a song: reads LRC files and plain text, and tells which line is sung. Pure. */
#ifndef PLAY_LYRICS_H
#define PLAY_LYRICS_H

#include <stdbool.h>
#include <stddef.h>

typedef struct LyricLine { double at; char *text; } LyricLine;   /* at: seconds, -1 without times */
typedef struct Lyrics {
    LyricLine *v;
    int n;
    bool synced;
} Lyrics;

/* Reads a text (UTF-8, UTF-16 with a mark, or Windows-1252). False: it has no words, and l is empty. */
bool lyrics_read(Lyrics *l, const char *text, size_t len);
/* The text of an LRC file from WebVTT subtitles, for free(). NULL: too few lines for a song. */
char *lyrics_from_vtt(const char *text, size_t len);
void lyrics_free(Lyrics *l);
/* The line that is sung at t (the last one that started), or -1 before the first line or without times. */
int  lyrics_at(const Lyrics *l, double t);

#endif
