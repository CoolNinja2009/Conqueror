/* doccache.h: the text of documents that a content search read (docs/plans/m23-document-search.md, section 4).
 *
 * The cache is doctext.db in the cache folder (db_cache_dir). Each row has the path, the size, the date and the text of
 * one document. Every function takes one lock, so any thread can call it. Without a usable file, a get finds nothing
 * and a put does nothing. */
#ifndef CONQUEROR_DOCCACHE_H
#define CONQUEROR_DOCCACHE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#define DOCCACHE_LIMIT (256ull << 20)      /* bytes of text */

typedef struct DocKey {
    const char *path;                      /* from doccache_path */
    uint64_t size, written;
} DocKey;

/* The path as the cache keeps it: UTF-8, and lower case on Windows. False when it does not fit. */
bool doccache_path(const wchar_t *path, char *out, int cap);

/* True when the cache has this version of the document. *text is from malloc, and NULL when there is none. */
bool doccache_get(const DocKey *k, uint32_t *status, char **text, uint32_t *len);
/* generation: from doccache_generation at the start of the search. After a clear, an older one does nothing. */
long doccache_generation(void);
void doccache_put(long generation, const DocKey *k, uint32_t status, const char *text, uint32_t len);
/* Writes what is waiting. Call it at the end of a search. */
void doccache_flush(void);
/* Removes the documents below folder (from doccache_path) that keep refuses. */
void doccache_prune(const char *folder, bool (*keep)(void *ctx, const char *path), void *ctx);

int  doccache_count(void);                 /* documents */
void doccache_clear(void);                 /* deletes the file */
void doccache_close(void);
void doccache_set_limit(uint64_t bytes);   /* for the tests. 0: DOCCACHE_LIMIT */

#endif
