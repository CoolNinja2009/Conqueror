/* rgline.h: reads the lines of "rg --json" (docs/notes/ripgrep.md). The content search of files (fs.c) and of documents
 * (docsearch.c) use it. */
#ifndef CONQUEROR_RGLINE_H
#define CONQUEROR_RGLINE_H

#include <stdbool.h>

typedef struct RgMatch {
    char *line;                 /* the whole matching line (UTF-8), from malloc. NULL: none */
    int line_len, start, stop;  /* the first match in it, in bytes */
    long line_no;
} RgMatch;

/* Reads the value of {"text": ...} or {"bytes": ...} after key, in [p, end), into out as UTF-8. Returns the position
 * after it, or NULL. */
const char *rg_text_field(const char *p, const char *end, const char *key, char *out, int cap, int *len);

/* Reads a "match" line of n bytes (NUL after it) into m, and its path when path is not NULL. The caller frees m->line. */
bool rg_line_match(const char *s, int n, char *path, int path_cap, int *path_len, RgMatch *m);

#endif
