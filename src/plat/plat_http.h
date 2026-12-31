/* plat_http.h: a simple HTTPS GET, and a POST of JSON for backup jobs (see plat_base.h). The cover art search of the player uses it (src/covers.c).
 * Windows: WinHTTP. The call blocks: use it on a worker thread only. */
#ifndef CONQUEROR_PLAT_HTTP_H
#define CONQUEROR_PLAT_HTTP_H

#include "plat_base.h"
#include "plat_sync.h"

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

/* Sends a JSON text to an https address and waits for the answer. A redirect gives its status and is not followed, so the text goes only to
 * the server that the user chose. status: 0 when no server answered. False: it did not arrive (the last error says why). */
bool plat_http_post_json(const char *url, const char *user_agent, const char *json, uint32_t timeout_ms, int *status);

/* Sends a form (application/x-www-form-urlencoded) and gets the answer as plat_http_get does. headers: more lines for the head, each with
 * "\r\n" at its end, or "". A redirect is not followed. Only https, or http to 127.0.0.1 (a test). */
bool plat_http_post_form(const char *url, const char *user_agent, const char *headers, const char *form, uint32_t timeout_ms, size_t max_bytes,
                         PlatHttpResult *out);

/* The answer of a server before its first byte. */
typedef struct PlatHttpHead {
    int status;            /* 200 or 206 when bytes come */
    uint64_t from;         /* the place of the first byte: from of the call, or 0 when the server gives the file from its start */
    uint64_t length;       /* the bytes of the whole file, 0 when the server does not say it */
    char etag[256];        /* a strong ETag, else "" */
} PlatHttpHead;

/* Gets a large file in pieces. from: the place to start. etag (can be NULL): when the file on the server has a different version now,
 * the server gives it from its start. head is complete before the first call of take. take gives false to stop. cancel can be NULL.
 * A page with an error (404 and others) gives true, its status in head, and no call of take. A link that starts with https never
 * goes to http. False: no server answered, the connection ended too early, or take stopped (PLAT_ERR_CANCELLED). */
bool plat_http_stream(const char *url, const char *user_agent, uint32_t timeout_ms, uint64_t from, const char *etag,
                      bool (*take)(void *user, const void *bytes, uint32_t n), void *user, PlatAtomic *cancel, PlatHttpHead *head);

/* The connection to the internet costs money for the data, or has a limit (Windows only). False when the system does not know it. */
bool plat_http_metered(void);

#endif
