/* edwords.h: the words of the open documents for the completion list, and how well a word fits what the user typed
 * (docs/notes/code-editor.md, "Completion"). Pure functions, no Bare. */
#ifndef CONQUEROR_EDWORDS_H
#define CONQUEROR_EDWORDS_H

#include "edfile.h"

/* A set of words. Each word is there one time, with its best rank. */
typedef struct EdWords EdWords;
EdWords *edwords_new(void);
void edwords_free(EdWords *w);
void edwords_clear(EdWords *w);

/* Adds the words of t, from the line near on and then in both directions, until budget bytes are read. The word at
 * skip_line, skip_col (the one that the user types) does not count (skip_line -1: none). rank: 0 for the document of
 * the user, more for the others. Returns the bytes that it read. */
size_t edwords_add(EdWords *w, const EdText *t, int near, int skip_line, int skip_col, size_t budget, int rank);
/* Adds one word with its kind ("function"), which the list shows. */
void edwords_put(EdWords *w, const char *word, int len, const char *kind, int rank);
int  edwords_count(const EdWords *w);

typedef struct EdWordHit {
    const char *word;                   /* valid until the next clear or free */
    const char *kind;                   /* "" for a word of the text */
    int score;
} EdWordHit;
/* The best words for typed, best first (cap at most). A word that is the same as typed is not a hit. */
int  edwords_match(const EdWords *w, const char *typed, EdWordHit *out, int cap);

/* How well word fits typed: 0 for no fit. The start of the word is best, then the starts of its parts (gW for
 * getWidth, g_w for get_width), then the letters in order. */
int  edwords_score(const char *word, const char *typed);
/* True for the bytes of a word: letters, digits, "_", "$" and all bytes of UTF-8 sequences. */
bool edwords_byte(unsigned char c);
/* The start of the word that ends at col of s. */
int  edwords_start(const char *s, int col);

#endif
