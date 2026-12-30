/* webget.h: polite requests to the public music databases (iTunes, MusicBrainz, Cover Art Archive, LRCLIB, Deezer, AcoustID).
 *
 * All searches of a program share the pause between two requests to one server, so covers, song details and lyrics together stay below its
 * limit. A server that is busy gets no request for a while. The requests hold names of songs or a
 * fingerprint of the sound, never a path. */
#ifndef CONQUEROR_WEBGET_H
#define CONQUEROR_WEBGET_H

#include <stdbool.h>
#include <stddef.h>

#include "plat/plat_http.h"

typedef enum WebAnswer {
    WEB_NONE = -1,   /* offline, busy or an error: ask again later */
    WEB_NO = 0,      /* the server answered: it has nothing for this address */
    WEB_OK = 1,      /* res->body holds the answer. free() it */
} WebAnswer;

/* stop (or NULL) is asked while the call waits for its turn. A hidden test has no network. With CONQUEROR_WEB_SERVER=http://127.0.0.1:<port>
 * it asks this server for "/<host>/<path>". */
WebAnswer web_get(const char *url, size_t max, bool (*stop)(void *ctx), void *ctx, PlatHttpResult *res);
/* The same with a form (web_encode), and more lines for the head (plat_http_post_form). A key belongs into the head, never into an address.
 * WEB_NO: the server refused, and res->body can hold its reason. free() it. */
WebAnswer web_post(const char *url, const char *headers, const char *form, size_t max, bool (*stop)(void *ctx), void *ctx, PlatHttpResult *res);
/* The same words in an address ("a b" gives "a%20b"). */
void web_encode(const char *in, char *out, size_t cap);

#endif
