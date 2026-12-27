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
 *   rating:>=4      the star rating of a photo or a song: 0 to 5 or none, as size:; rating: with no value, any rating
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
    int stars;              /* for rating:. 0: query_stars reads the file; 1 to 6: 0 to 5 stars; or QUERY_STARS_UNKNOWN */
} QueryItem;
#define QUERY_STARS_UNKNOWN (-1)   /* not read yet: a term with rating: does not match, also not with '-' */

/* The stars of an item (0 to 5) from its file, or -1 for an item that can't have a rating. It can wait for the read, so
 * it runs on the search worker only. NULL: no item has a rating. Set it one time, at the start. */
extern int (*query_stars)(const QueryItem *it);

/* Lower ranks first: the name is the query, starts with it, has it at a word start, or anywhere. */
enum { QUERY_RANK_EXACT = 0, QUERY_RANK_PREFIX = 1, QUERY_RANK_WORD = 2, QUERY_RANK_OTHER = 3 };

/* Parses a UTF-8 query. now is the current time as a FILETIME (UTC), for relative dates. On a syntax
 * error, returns NULL and describes it in err. */
Query *query_parse(const char *text, uint64_t now, char *err, int err_cap);
void   query_free(Query *q);
bool   query_needs_stars(const Query *q);   /* it has a rating: term */
bool   query_empty(const Query *q);     /* nothing but spaces: matches everything */
/* A copy for another thread: query_match writes into its query. It uses the texts of q, so it ends before q, with free(). */
Query *query_share(const Query *q);
bool   query_match(const Query *q, const QueryItem *it, int *rank);
bool   query_path_candidate(const Query *q, const QueryItem *it); /* match terms that need only the name and path */
/* For an index that has only names (nameindex.h). query_names: a term needs a certain name, so names alone can leave most
 * folders out. query_name_candidate: match the terms that need only the name, the path and the kind of the item (attrs).
 * query_needs_path: the terms read QueryItem.rel. query_needle: the longest ASCII text, in lower case, that each result has in
 * its name, or 0. */
bool   query_names(const Query *q);
bool   query_name_candidate(const Query *q, const QueryItem *it);
bool   query_needs_path(const Query *q);
int    query_needle(const Query *q, char *out, int cap);
/* The query in goz's syntax, finding everything q matches and maybe more (see query.c). False if it doesn't fit. */
bool   query_goz_text(const Query *q, char *out, int cap);

#endif
