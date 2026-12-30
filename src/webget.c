/* webget.c: see webget.h. */
#include "webget.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat/plat_base.h"
#include "plat/plat_proc.h"
#include "plat/plat_sync.h"
#include "plat/plat_text.h"
#include "plat/plat_time.h"

#define USER_AGENT "ConquerorPlayer/1.0 (music details)"
#define TIMEOUT_MS 15000
#define BUSY_MS 30000
#define BUSY_AGAIN_MS 300000

typedef struct Host { const char *name; uint32_t gap; uint64_t next; } Host;
static PlatLock lock;
static Host hosts[] = {
    { "itunes.apple.com", 3100, 0 },      /* about 20 requests a minute */
    { "musicbrainz.org", 1100, 0 },       /* one a second */
    { "coverartarchive.org", 300, 0 },
    { "lrclib.net", 500, 0 },
    { "api.deezer.com", 200, 0 },
    { "i.ytimg.com", 500, 0 },
    { "api.acoustid.org", 400, 0 },       /* not more than 3 a second */
};

void web_encode(const char *in, char *out, size_t cap) {
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 4 < cap; p++) {
        unsigned char c = *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') out[o++] = (char)c;
        else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    if (cap) out[o] = 0;
}

static Host *host_of(const char *url) {
    const char *h = strstr(url, "://");
    for (size_t i = 0; h && i < sizeof hosts / sizeof *hosts; i++) {
        size_t n = strlen(hosts[i].name);
        if (!strncmp(h + 3, hosts[i].name, n) && (h[3 + n] == '/' || !h[3 + n])) return &hosts[i];
    }
    return NULL;
}

/* Waits for the turn of this request. False when stop said so, or when the server wants a long pause: the caller then tells "try later". */
static bool turn(Host *h, bool (*stop)(void *), void *ctx) {
    plat_lock(&lock);
    uint64_t now = plat_ticks_ms(), at = h->next > now ? h->next : now;
    if (at - now > 60000) { plat_unlock(&lock); return false; }
    h->next = at + h->gap;
    plat_unlock(&lock);
    bool stopped = stop && stop(ctx);
    while (!stopped && (now = plat_ticks_ms()) < at) {
        plat_sleep((uint32_t)(at - now < 100 ? at - now : 100));
        stopped = stop && stop(ctx);
    }
    if (!stopped) return true;
    plat_lock(&lock);
    if (h->next == at + h->gap) h->next = at;   /* the turn was not used: else a few fast changes of the song block the host for a minute */
    plat_unlock(&lock);
    return false;
}

static WebAnswer ask(const char *url, const char *headers, const char *form, size_t max, bool (*stop)(void *ctx), void *ctx, PlatHttpResult *res) {
    char local[4096];
    *res = (PlatHttpResult){ 0 };
    Host *h = host_of(url);
    if (plat_test_run()) {
        wchar_t w[128];
        char base[256];
        const char *rest = strstr(url, "://");
        if (plat_env_get(L"CONQUEROR_WEB_SERVER", w, 128) <= 0 || plat_utf16_to_utf8(w, -1, base, sizeof base) <= 0 || !rest) return WEB_NONE;
        if (snprintf(local, sizeof local, "%s/%s", base, rest + 3) >= (int)sizeof local) return WEB_NONE;
        url = local;
        h = NULL;
    }
    for (int tries = 0;; tries++) {
        if (h ? !turn(h, stop, ctx) : stop && stop(ctx)) return WEB_NONE;
        if (form ? !plat_http_post_form(url, USER_AGENT, headers, form, TIMEOUT_MS, max, res) : !plat_http_get(url, USER_AGENT, TIMEOUT_MS, max, res)) return WEB_NONE;
        if (res->status == 200) return WEB_OK;
        int status = res->status;
        if (form && status >= 400 && status < 500 && status != 429) return WEB_NO;   /* its body tells the reason */
        free(res->body);
        *res = (PlatHttpResult){ .status = status };
        if (status == 404 || status == 400) return WEB_NO;
        if (status == 503 && !tries) { plat_sleep(1500); continue; }   /* MusicBrainz sheds load with 503: one more try */
        if (h && (status == 429 || status == 403 || status == 503)) {
            plat_lock(&lock);
            uint64_t until = plat_ticks_ms() + (form && tries ? BUSY_AGAIN_MS : BUSY_MS);
            if (h->next < until) h->next = until;
            plat_unlock(&lock);
            if (form && status == 429 && !tries) continue;   /* waits for its turn after the pause */
        }
        return WEB_NONE;
    }
}

WebAnswer web_get(const char *url, size_t max, bool (*stop)(void *ctx), void *ctx, PlatHttpResult *res) { return ask(url, "", NULL, max, stop, ctx, res); }
WebAnswer web_post(const char *url, const char *headers, const char *form, size_t max, bool (*stop)(void *ctx), void *ctx, PlatHttpResult *res) {
    return ask(url, headers, form, max, stop, ctx, res);
}
