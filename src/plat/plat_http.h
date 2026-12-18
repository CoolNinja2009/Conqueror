/* plat_http.h: a simple HTTPS GET (see plat_base.h). The cover art search of the player uses it (src/covers.c).
 * Windows: WinHTTP. The call blocks: use it on a worker thread only. */
#ifndef CONQUEROR_PLAT_HTTP_H
#define CONQUEROR_PLAT_HTTP_H

#include "plat_base.h"

typedef struct PlatHttpResult {
    int status;            /* the HTTP status code (200, 404, ...); 0 when no server answered */
    char *body;            /* the body with a NUL after it; free with free(). NULL when status is 0. */
    size_t size;           /* the bytes in body, without the NUL */
} PlatHttpResult;

/* Gets url (UTF-8, http or https) with the given User-Agent. Redirects are followed. timeout_ms applies to each
 * step (resolve, connect, send, receive). A body longer than max_bytes stops the read: the call then fails.
 * Returns false when no server answered or the body was too long (out->status is 0 then, the last error says why).
 * Returns true for every answer, also 404: check out->status. */
bool plat_http_get(const char *url, const char *user_agent, uint32_t timeout_ms, size_t max_bytes,
                   PlatHttpResult *out);

#endif
