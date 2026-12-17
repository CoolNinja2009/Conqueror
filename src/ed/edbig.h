/* edbig.h: the reader of the large-file view (docs/plans/m10-safe-saving.md, section 2.7).
 *
 * The view shows a file that is larger than ED_TEXT_MAX, or that has a line longer than ED_LINE_MAX, as read-only
 * text. The text is never in a BareDoc. Each view has one EdBig, and each EdBig has one worker thread:
 *  1. It reads the first 64 KB and finds the encoding with the rules of edfile_classify (on the sample only). A
 *     sample with U+0000 is binary: the view shows the hex view.
 *  2. It makes a sparse line index: the byte offset of the start of each 1,024th line, with the split of the
 *     editor (LF, CRLF and a lone CR). It reads 1 MB parts and checks the cancel flag between the parts. It
 *     publishes the bytes read and the lines found. Lines that the index does not reach yet are not known.
 *  3. It serves the lines that the UI wants (edbig_want) before it does find or index work. It reads 64 KB blocks
 *     and keeps 16 of them. It opens the file for each read and closes it again, so no handle stops a rename.
 *  4. Find: a plain text search forward from the start of a line, in the encoding of the file. Match case is on or
 *     off for the ASCII letters only. It publishes its progress and stops on edbig_find_stop.
 *
 * The UI never waits for the worker. edbig_line gives a line when the worker has it, else ED_BIG_WAIT; the worker
 * calls the wake function when it has new lines or new progress. Close cancels the work and joins the thread.
 *
 * This module has no Bare and no Windows header. Paths are PlatChar paths, as the platform layer takes them. */
#ifndef CONQUEROR_EDBIG_H
#define CONQUEROR_EDBIG_H

#include "edfile.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ED_BIG_BLOCK    (64u * 1024u)        /* a block of the cache, and the sample for the encoding */
#define ED_BIG_BLOCKS   16                   /* blocks in the cache */
#define ED_BIG_PART     (1024u * 1024u)      /* the index and the find read parts of this size */
#define ED_BIG_STEP     1024                 /* the index keeps the start of each 1,024th line */
#define ED_BIG_TEXT     4096                 /* the UTF-8 bytes of a line for display, at most */
#define ED_BIG_COPY_MAX (1024u * 1024u)      /* the UTF-8 bytes of a copied line, at most */
#define ED_BIG_WANT_MAX 200                  /* lines that the UI can want at one time */

/* edbig_line results that are not a length. */
#define ED_BIG_WAIT   (-1)                   /* the worker does not have the line yet */
#define ED_BIG_FAILED (-2)                   /* the line could not be read */

typedef enum EdBigFind {
    ED_BIG_FIND_NONE,
    ED_BIG_FIND_RUNNING,
    ED_BIG_FIND_FOUND,                       /* find_line has the line of the first match */
    ED_BIG_FIND_NOT_FOUND,                   /* no match from find_from to the end of the file */
    ED_BIG_FIND_STOPPED,                     /* edbig_find_stop */
    ED_BIG_FIND_FAILED,                      /* a read failed: err */
} EdBigFind;

typedef struct EdBigInfo {
    bool ready;                              /* the sample was read: the encoding is known */
    bool binary;                             /* the sample has U+0000 (or the encoding cannot show it) */
    bool done;                               /* the index reached the end of the file: lines is the total */
    bool failed;                             /* a read of the index failed: err */
    PlatErr err;
    EdEncoding encoding;
    uint32_t code_page;                      /* ED_ENC_ANSI: the code page; else 0 */
    bool bom;
    EdEol eol;                               /* the styles found until now; ED_EOL_MIXED: more than one */
    EdEol new_eol;                           /* the most frequent style until now */
    uint64_t size;                           /* the size of the file when the view opened */
    uint64_t scanned;                        /* the bytes that the index read */
    uint64_t lines;                          /* the lines found until now (from 1 when ready) */
    EdBigFind find;
    uint64_t find_from;                      /* the line where the find started */
    uint64_t find_start, find_pos;           /* the byte where the find started, and where it is now */
    uint64_t find_line;                      /* ED_BIG_FIND_FOUND: the line of the match */
    uint32_t find_seq;                       /* the number of the find (edbig_find returns it) */
} EdBigInfo;

typedef struct EdBig EdBig;

/* Starts the worker for the file. wake is called on the worker thread when there is something new. NULL when there
 * is no memory or no thread. A file that cannot be read gives an EdBig with info.failed. */
EdBig *edbig_open(const PlatChar *path, void (*wake)(void *user), void *user);
/* Cancels the work, joins the thread and frees all. */
void   edbig_close(EdBig *b);
void   edbig_info(EdBig *b, EdBigInfo *out);
/* The lines on the screen: [first, first + count). count is cut to ED_BIG_WANT_MAX. Call it in each frame; only a
 * change wakes the worker. */
void   edbig_want(EdBig *b, uint64_t first, int count);
/* The UTF-8 text of a line (from 0), at most ED_BIG_TEXT bytes and never a part of a character, with a 0 after it.
 * cap must be ED_BIG_TEXT + 1 or more. *full_len (can be NULL) gets the UTF-8 length of the whole line. Returns the
 * length, ED_BIG_WAIT or ED_BIG_FAILED. Characters that the encoding cannot decode show as U+FFFD. */
int    edbig_line(EdBig *b, uint64_t line, char *out, int cap, uint64_t *full_len);
/* Starts a find of query (UTF-8, one line) from the start of the line from_line. A new find replaces the old one.
 * Returns the number of the find (EdBigInfo.find_seq), 0 when the query is empty or has a line ending. */
uint32_t edbig_find(EdBig *b, const char *query, bool match_case, uint64_t from_line);
void   edbig_find_stop(EdBig *b);
/* Asks for the text of a line for the clipboard (at most ED_BIG_COPY_MAX bytes). edbig_take_copy gives it later. */
void   edbig_copy(EdBig *b, uint64_t line);
/* The text of the last edbig_copy when it is ready (the caller frees it), else NULL. *cut: the line is longer than
 * the text. *failed: the line could not be read (the result is NULL then). */
char  *edbig_take_copy(EdBig *b, size_t *len, uint64_t *line, bool *cut, bool *failed);

#endif
