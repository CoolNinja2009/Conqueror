/* http.c: an HTTPS GET with the libcurl of the system, loaded at the first use (plat_http.h). */
#include "linux.h"

#include <dlfcn.h>

#include "../plat_http.h"

/* The part of curl.h that this file uses: the numbers are a part of the interface of libcurl.so.4. */
enum { OPT_WRITEDATA = 10001, OPT_URL = 10002, OPT_USERAGENT = 10018, OPT_WRITEFUNCTION = 20011, OPT_FOLLOWLOCATION = 52, OPT_MAXREDIRS = 68,
       OPT_NOSIGNAL = 99, OPT_TIMEOUT_MS = 155, OPT_CONNECTTIMEOUT_MS = 156, OPT_LOW_SPEED_LIMIT = 19, OPT_LOW_SPEED_TIME = 20, OPT_PROTOCOLS = 181,
       OPT_ACCEPT_ENCODING = 10102, INFO_RESPONSE_CODE = 0x200002 };
static struct {
    void *(*init)(void);
    int (*set)(void *c, int opt, ...);
    int (*perform)(void *c);
    int (*info)(void *c, int what, ...);
    void (*cleanup)(void *c);
    int (*global)(long flags);
} C;
static PlatLock lock = PLAT_LOCK_INIT;

static bool load(void) {
    static int state;
    plat_lock(&lock);
    if (!state) {
        static const char *const name[] = { "libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so" };
        void *h = NULL;
        for (int i = 0; i < 3 && !h; i++) h = dlopen(name[i], RTLD_NOW | RTLD_LOCAL);
        state = -1;
        if (h && (*(void **)&C.init = dlsym(h, "curl_easy_init")) && (*(void **)&C.set = dlsym(h, "curl_easy_setopt")) &&
            (*(void **)&C.perform = dlsym(h, "curl_easy_perform")) && (*(void **)&C.info = dlsym(h, "curl_easy_getinfo")) &&
            (*(void **)&C.cleanup = dlsym(h, "curl_easy_cleanup")) && (*(void **)&C.global = dlsym(h, "curl_global_init")) && !C.global(3)) state = 1;
    }
    plat_unlock(&lock);
    return state > 0;
}

typedef struct Body { char *p; size_t n, cap, max; bool over; } Body;
static size_t take(char *data, size_t size, size_t count, void *user) {
    Body *b = user;
    size_t n = size * count;
    if (n > b->max - b->n) { b->over = true; return 0; }
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 16384;
        while (cap < b->n + n + 1) cap *= 2;
        char *m = realloc(b->p, cap);
        if (!m) return 0;
        b->p = m;
        b->cap = cap;
    }
    memcpy(b->p + b->n, data, n);
    b->n += n;
    return n;
}

bool plat_http_get(const char *url, const char *agent, uint32_t timeout_ms, size_t max_bytes, PlatHttpResult *out) {
    memset(out, 0, sizeof *out);
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) return px_fail(PLAT_ERR_INVALID_PARAMETER);
    if (!load()) return px_fail(PLAT_ERR_MOD_NOT_FOUND);
    void *c = C.init();
    if (!c) return px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY);
    Body b = { .max = max_bytes };
    long seconds = (long)(timeout_ms + 999) / 1000;
    C.set(c, OPT_URL, url);
    C.set(c, OPT_USERAGENT, agent);
    C.set(c, OPT_FOLLOWLOCATION, 1L);
    C.set(c, OPT_MAXREDIRS, 10L);
    C.set(c, OPT_NOSIGNAL, 1L);
    C.set(c, OPT_CONNECTTIMEOUT_MS, (long)timeout_ms);
    C.set(c, OPT_LOW_SPEED_LIMIT, 1L);                 /* no byte in this time ends the call */
    C.set(c, OPT_LOW_SPEED_TIME, seconds > 0 ? seconds : 1L);
    C.set(c, OPT_PROTOCOLS, 3L);                       /* http and https, also after a redirect */
    C.set(c, OPT_ACCEPT_ENCODING, "");
    C.set(c, OPT_WRITEFUNCTION, take);
    C.set(c, OPT_WRITEDATA, &b);
    int r = C.perform(c);
    long code = 0;
    C.info(c, INFO_RESPONSE_CODE, &code);
    C.cleanup(c);
    if (r || !code) {
        free(b.p);
        return px_fail(b.over ? PLAT_ERR_MORE_DATA : r == 28 ? PLAT_ERR_WAIT_TIMEOUT : r == 6 ? PLAT_ERR_BAD_NETPATH : PLAT_ERR_UNEXP_NET_ERR);
    }
    if (!b.p && !(b.p = malloc(1))) return px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY);
    b.p[b.n] = 0;
    out->status = (int)code;
    out->body = b.p;
    out->size = b.n;
    return true;
}
