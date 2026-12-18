/* query.h: search queries, parsed once and matched against many names.
 *
 * Syntax (terms separated by spaces, all must match):
 *   report          the name contains "report" (case-insensitive)
 *   "annual report" a quoted phrase, spaces included
 *   -draft          exclusion: any term can be negated with a leading '-'
 *   *.jp?g  a?c     wildcards: '*' and '?' match the whole name
 *   src\ui          a term with '\' or '/' matches the path below the search root
 *   ext:jpg;png     extensions (files only), separated by ';' or ','
 *   size:>10mb      size: N, >N, >=N, <N, <=N, A..B, or empty, tiny, small, medium, large, huge
 *   date:today      modified: today, yesterday, week, month, year, YYYY-MM-DD, with > < >= <= or A..B
 *   folder:  file:  only folders, only files (also kind:folder, kind:file)
 *   regex:^img_\d+  a regular expression over the name: . [] [^] \d \w \s * + ? ^ $ |
 *   tag:work        the item has the tag (tags.h); tag: with no name, any tag
 *   label:red       the item has the color label; label: with no color, any label
 *
 * Matching is on UTF-16, so the search worker never converts names it rejects. */
#ifndef SPLORER_QUERY_H
#define SPLORER_QUERY_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

typedef struct Query Query;

/* What the matcher looks at: one directory entry. */
typedef struct QueryItem {
    const wchar_t *name;
    int name_len;
    const wchar_t *rel;     /* path below the search root, ending with the name ("src\ui.c") */
    int rel_len;
    uint32_t attrs;         /* FILE_ATTRIBUTE_* */
    uint64_t size;
    uint64_t mtime;         /* FILETIME (UTC) */
    const wchar_t *dir;     /* the full path of the folder of the item, for tag: and label: (NULL: no tags) */
    int dir_len;
} QueryItem;

/* Lower ranks first: the name is the query, starts with it, has it at a word start, or anywhere. */
enum { QUERY_RANK_EXACT = 0, QUERY_RANK_PREFIX = 1, QUERY_RANK_WORD = 2, QUERY_RANK_OTHER = 3 };

/* Parses a UTF-8 query. now is the current time as a FILETIME (UTC), for relative dates. On a syntax
 * error, returns NULL and describes it in err. */
Query *query_parse(const char *text, uint64_t now, char *err, int err_cap);
void   query_free(Query *q);
bool   query_empty(const Query *q);     /* nothing but spaces: matches everything */
bool   query_match(const Query *q, const QueryItem *it, int *rank);
bool   query_path_candidate(const Query *q, const QueryItem *it); /* match terms that need only the name and path */
/* The query in goz's syntax, finding everything q matches and maybe more (see query.c). False if it doesn't fit. */
bool   query_goz_text(const Query *q, char *out, int cap);

#endif
