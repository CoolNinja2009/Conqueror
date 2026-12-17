/* goz.h: a client for goz (https://github.com/mustafaahci/goz), the NTFS index service, over its named pipe.
 * Protocol notes: docs/notes/goz.md. No UI here.
 *
 * A connection says Hello once, then runs one query at a time: never two in flight on one pipe (goz stops noticing
 * a closed pipe while a second request is queued, so cancelling would stop working). Cancelling is closing the
 * pipe; goz_cancel may be called from another thread and makes a blocked goz_next return at once. A connection
 * whose query ran to the end goes back to a pool of one with goz_give, so the next search skips connecting.
 *
 * Before sending anything the client checks who owns the pipe: SYSTEM or the Administrators group, as goz's own
 * client does, so a program squatting on the name can't feed results. */
#ifndef SPLORER_GOZ_H
#define SPLORER_GOZ_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

typedef struct GozConn GozConn;

typedef struct GozHello {
    bool ready;             /* every indexed volume is complete */
    bool columns;           /* the "columns" feature: attributes can be asked for */
    char server[64];
} GozHello;

typedef struct GozItem {
    const char *path;       /* WTF-8, not NUL-terminated: decode with goz_path */
    int path_len;
    bool is_dir, has_size, has_mtime, has_attrib;
    uint64_t size, mtime;   /* bytes; FILETIME (UTC) */
    uint32_t attrib;        /* FILE_ATTRIBUTE_* */
} GozItem;

typedef struct GozPage {
    uint64_t total;         /* matches across volumes, before offset and limit */
    bool more;              /* another page of this query follows */
    bool incomplete;        /* a volume is still being indexed, offline or failed */
    int count;
    GozItem *items;         /* valid until the next goz_next or goz_close */
} GozPage;

/* True when the "goz" Windows service is registered (running or not). Asks the service manager only, so it's quick
 * and needs no rights. */
bool goz_service_installed(void);

/* Tests: another pipe name, owned by the current user rather than SYSTEM or Administrators. NULL: goz's own. */
void goz_set_pipe(const wchar_t *name);

/* Connects and says Hello. NULL if goz isn't running, the pipe's owner isn't trusted, or it doesn't speak
 * protocol 1; *err (may be NULL) gets the Win32 error, or ERROR_ACCESS_DENIED for an untrusted owner. */
GozConn *goz_open(GozHello *hello, uint32_t *err);
void     goz_close(GozConn *c);
void     goz_cancel(GozConn *c);                       /* any thread: the pending and later reads fail */
const GozHello *goz_hello(const GozConn *c);

/* A connection from the pool (said Hello within the last few seconds' use) or a new one; goz_give returns one
 * whose last query ended (its last page had more = false) for the next caller, and closes it otherwise. */
GozConn *goz_take(uint32_t *err);
void     goz_give(GozConn *c, bool finished);

/* Sends a query. text: goz's (Everything) syntax, UTF-8. scope: a folder to search below, or NULL for every
 * volume. limit 0: all matches. Asks for size, modification time and, when goz has the "columns" feature,
 * attributes. */
bool goz_query(GozConn *c, const char *text, const wchar_t *scope, uint32_t offset, uint32_t limit);

/* Reads the next page of the query. 1: a page; 0: failed or cancelled (err gets goz's message, or a short
 * reason). */
int goz_next(GozConn *c, GozPage *page, char *err, int err_cap);

/* A WTF-8 path to UTF-16, unpaired surrogates included, so every name Windows allows comes through. Returns the
 * length, or -1 if it doesn't fit or isn't WTF-8. */
int goz_path(const char *s, int n, wchar_t *out, int cap);

#endif
