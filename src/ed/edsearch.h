/* edsearch.h: regular expressions (PCRE2), the folder search and the folder replace
 * (docs/plans/m10-code-editor.md, section 2.5).
 *
 * A match stays in one line: a pattern cannot match a line break. An empty match is not a match. */
#ifndef CONQUEROR_EDSEARCH_H
#define CONQUEROR_EDSEARCH_H

#include "edfile.h"

#include <stdbool.h>
#include <stdint.h>

/* The same values as BARE_FIND_*. */
/* ED_FIND_ANY_LENGTH: a pattern from a query file of the program, not from the user: no limit on its length. */
enum { ED_FIND_CASE = 1, ED_FIND_WORD = 2, ED_FIND_REGEX = 4, ED_FIND_ANY_LENGTH = 0x100 };

/* Limits of each EdRegex. A match that gets to a limit is "no match", and the object records "stopped". */
#define ED_RE_MATCH_LIMIT   2000000u
#define ED_RE_DEPTH_LIMIT   2000u
#define ED_RE_HEAP_KB       (16u * 1024u)
#define ED_RE_PATTERN_MAX   255u
#define ED_RE_NEST_MAX      250u

/* One compiled pattern. It belongs to one thread. */
typedef struct EdRegex EdRegex;

/* Without ED_FIND_REGEX the query is literal text. NULL when the query is not valid: err gets the reason. */
EdRegex *edregex_compile(const char *query, int flags, char *err, int cap);
void     edregex_free(EdRegex *re);
/* The first match in s[0..len) that starts at or after from. A match of 0 bytes is not a match. */
bool     edregex_match(EdRegex *re, const char *s, int len, int from, int *start, int *end);
/* The replacement text for the match that starts at start (the groups put in: $1, ${name}, \n). Without
 * ED_FIND_REGEX at the compile, with is literal text: "$" and "\" are not special. Returns the length; when the
 * text and its 0 byte do not fit in cap, out has no text, the return is the room that they need, and the caller
 * can call again with that much room. Returns -1 when there is no match at start. */
int      edregex_substitute(EdRegex *re, const char *s, int len, int start, const char *with, char *out, int cap);
/* True when a match got to a limit (match, depth, heap or time) after the last edregex_clear_stopped. */
bool     edregex_stopped(const EdRegex *re);
/* True when the time limit was the cause. */
bool     edregex_too_slow(const EdRegex *re);
void     edregex_clear_stopped(EdRegex *re);
/* A time limit for the next matches: after ms milliseconds from now, each match is "no match" and "stopped".
 * ms 0 removes the limit. */
void     edregex_time_limit(EdRegex *re, double ms);
/* The reason why the last edregex_substitute did not make a replacement (pcre2_get_error_message, for example
 * "unknown substring" for $5 with one group). False and buf "" when the last edregex_substitute had no such
 * error. */
bool     edregex_error(const EdRegex *re, char *buf, int cap);

/* ---- folder search --------------------------------------------------------------------------------------------- */

#define ED_FIND_MAX_MATCHES   50000
#define ED_FIND_FILE_MATCHES  5000
#define ED_FIND_DEPTH         64
#define ED_FIND_PREVIEW       200      /* bytes of the line that a match keeps */
#define ED_FIND_BINARY_PROBE  8192     /* a NUL in these first bytes: a binary file */

typedef struct EdFindFile {
    PlatChar *path;
    uint64_t size, written, hash;      /* as the search read the file */
    int first;                         /* index of its first match */
    int count;                         /* its matches that the search keeps (5000 at most) */
    int total;                         /* all its matches; a replace changes all of them */
} EdFindFile;

typedef struct EdFindMatch {
    int file;                          /* index of the file */
    int line;                          /* from 0 */
    int col, len;                      /* bytes, in the line without the BOM and the line ending */
    int text_col;                      /* the column of text[0] in the line (some bytes before the match) */
    int text_len;
    char text[ED_FIND_PREVIEW];        /* raw bytes of the line; the end can cut a character */
} EdFindMatch;

typedef struct EdFindProgress {
    int files;                         /* files that were searched */
    int files_with_matches;
    int matches;
    int skipped;                       /* the sum of the skipped_* counts */
    int skipped_online, skipped_large, skipped_binary, skipped_encoding, skipped_hidden, skipped_links,
        skipped_error, skipped_depth;
    int slow_lines;                    /* lines where the pattern got to a limit */
    bool limit;                        /* the match limit stopped the search */
    bool done;
    bool cancelled;
} EdFindProgress;

typedef struct EdFindSpec {
    const PlatChar *folder;
    const char *query;
    int flags;                         /* ED_FIND_* */
    bool show_hidden;                  /* false: skip hidden and system items */
} EdFindSpec;

typedef struct EdFind EdFind;

/* Starts the worker. NULL when the query is not valid (err gets the reason) or when there is no memory. wake is
 * called (on the worker thread) after a batch of results, and at the end. */
EdFind *edfind_start(const EdFindSpec *spec, void (*wake)(void *user), void *user, char *err, int cap);
void    edfind_cancel(EdFind *f);
/* Cancels the worker, joins it and frees all results. */
void    edfind_free(EdFind *f);
/* A copy of the counts that the worker published. Read files and matches below these counts only. */
void    edfind_progress(EdFind *f, EdFindProgress *out);
/* Items below the published counts. The pointers stay valid until edfind_free. */
const EdFindFile  *edfind_file(EdFind *f, int i);
const EdFindMatch *edfind_match(EdFind *f, int i);
/* Waits up to ms for the end of the worker (for tests). */
bool    edfind_wait(EdFind *f, uint32_t ms);

/* ---- folder replace -------------------------------------------------------------------------------------------- */

typedef enum EdReplaceOutcome {
    ED_REPL_PENDING,
    ED_REPL_REPLACED,                  /* count: the replacements */
    ED_REPL_SKIP_CHANGED,              /* the file changed after the search */
    ED_REPL_SKIP_OPEN,                 /* the file is open with changes that are not saved */
    ED_REPL_FAILED,                    /* err: the reason */
} EdReplaceOutcome;

typedef struct EdReplaceFile {
    const PlatChar *path;
    uint64_t size, written, hash;      /* from the search */
} EdReplaceFile;

/* Why a file failed before the save (ED_REPL_FAILED). Nothing was written to the file. */
typedef enum EdReplaceWhy {
    ED_WHY_NONE,                       /* see save and err */
    ED_WHY_REPLACEMENT,                /* a replacement is not valid (for example $5 with one group) */
    ED_WHY_SLOW,                       /* the pattern got to a limit in a line of the file */
} EdReplaceWhy;

typedef struct EdReplaceResult {
    EdReplaceOutcome outcome;
    int count;
    PlatErr err;
    EdSave save;                       /* ED_REPL_FAILED: the save result (ED_SAVE_READ_ONLY, ...) */
    EdReplaceWhy why;                  /* ED_REPL_FAILED: ED_WHY_NONE, or the reason before the save */
} EdReplaceResult;

/* The files of the documents that are open with changes that are not saved. The UI owns the set and changes it
 * while a replace job runs; the job keeps a pointer and reads it under the lock of the set. Free the set only
 * after edreplace_free of each job that uses it. */
typedef struct EdOpenEntry {
    const PlatChar *path;              /* copied by edopenset_put */
    uint64_t volume;                   /* the identity of the file (PlatFileInfo); volume 0 and id 0: not known */
    uint8_t id[16];
} EdOpenEntry;

typedef struct EdOpenSet EdOpenSet;

EdOpenSet *edopenset_new(void);
void       edopenset_free(EdOpenSet *s);
/* Replaces all entries of the set with these n entries. False when there is no memory: the old entries stay. */
bool       edopenset_put(EdOpenSet *s, const EdOpenEntry *entries, int n);
/* True when the set has path (the case of the letters is ignored), or the file with the identity of info (a
 * path with another spelling: a short name, another case, a link). info can be NULL: the path only. */
bool       edopenset_has(EdOpenSet *s, const PlatChar *path, const PlatFileInfo *info);
int        edopenset_count(EdOpenSet *s);

typedef struct EdReplaceSpec {
    const char *query;
    int flags;
    const char *with;                  /* the replacement ($1, ${name} only with ED_FIND_REGEX) */
    const EdReplaceFile *files;        /* the files that the user selected (copied by edreplace_start) */
    int file_count;
    EdOpenSet *open;                   /* files open with changes (not copied; NULL: none). The worker checks the
                                        * set before it reads a file and again immediately before the save. */
} EdReplaceSpec;

typedef struct EdReplace EdReplace;

EdReplace *edreplace_start(const EdReplaceSpec *spec, void (*wake)(void *user), void *user, char *err, int cap);
void       edreplace_cancel(EdReplace *r);
void       edreplace_free(EdReplace *r);
/* The number of files that have an outcome; equal to file_count at the end. */
int        edreplace_done_count(EdReplace *r);
bool       edreplace_finished(EdReplace *r);
EdReplaceResult edreplace_result(EdReplace *r, int i);
bool       edreplace_wait(EdReplace *r, uint32_t ms);
/* For tests only: the worker calls hook (on its thread) after it made the new bytes of a file, immediately before
 * the last check of the open set and the save. NULL removes the hook. */
void       edreplace_test_hook(void (*hook)(void *user, const PlatChar *path), void *user);

#endif
