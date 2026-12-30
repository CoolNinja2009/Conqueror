/* http.c: an HTTPS GET with the libcurl of the system, loaded at the first use (plat_http.h). */
#include "linux.h"

#include <dlfcn.h>

#include "../plat_http.h"

/* The part of curl.h that this file uses: the numbers are a part of the interface of libcurl.so.4. */
enum { OPT_WRITEDATA = 10001, OPT_URL = 10002, OPT_USERAGENT = 10018, OPT_WRITEFUNCTION = 20011, OPT_FOLLOWLOCATION = 52, OPT_MAXREDIRS = 68,
       OPT_NOSIGNAL = 99, OPT_TIMEOUT_MS = 155, OPT_CONNECTTIMEOUT_MS = 156, OPT_LOW_SPEED_LIMIT = 19, OPT_LOW_SPEED_TIME = 20, OPT_PROTOCOLS = 181,
       OPT_ACCEPT_ENCODING = 10102, OPT_REDIR_PROTOCOLS = 182, OPT_HTTPHEADER = 10023, OPT_COPYPOSTFIELDS = 10165, OPT_HEADERDATA = 10029, OPT_HEADERFUNCTION = 20079,
       INFO_RESPONSE_CODE = 0x200002 };
static struct {
    void *(*init)(void);
    int (*set)(void *c, int opt, ...);
    int (*perform)(void *c);
    int (*info)(void *c, int what, ...);
    void (*cleanup)(void *c);
    int (*global)(long flags);
    void *(*append)(void *list, const char *text);
    void (*free_all)(void *list);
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
            (*(void **)&C.cleanup = dlsym(h, "curl_easy_cleanup")) &&
            (*(void **)&C.append = dlsym(h, "curl_slist_append")) && (*(void **)&C.free_all = dlsym(h, "curl_slist_free_all")) && (*(void **)&C.global = dlsym(h, "curl_global_init")) && !C.global(3)) state = 1;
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

/* form: a POST of it, with the lines of headers. NULL: a GET. */
static bool whole(const char *url, const char *agent, void *headers, const char *form, uint32_t timeout_ms, size_t max_bytes, PlatHttpResult *out) {
    memset(out, 0, sizeof *out);
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) return px_fail(PLAT_ERR_INVALID_PARAMETER);
    if (!load()) return px_fail(PLAT_ERR_MOD_NOT_FOUND);
    void *c = C.init();
    if (!c) return px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY);
    Body b = { .max = max_bytes };
    long seconds = (long)(timeout_ms + 999) / 1000;
    C.set(c, OPT_URL, url);
    C.set(c, OPT_USERAGENT, agent);
    C.set(c, OPT_FOLLOWLOCATION, form ? 0L : 1L);
    C.set(c, OPT_MAXREDIRS, 10L);
    if (form) C.set(c, OPT_COPYPOSTFIELDS, form);      /* the type of a form is the default */
    if (headers) C.set(c, OPT_HTTPHEADER, headers);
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

bool plat_http_get(const char *url, const char *agent, uint32_t timeout_ms, size_t max_bytes, PlatHttpResult *out) {
    return whole(url, agent, NULL, NULL, timeout_ms, max_bytes, out);
}

bool plat_http_post_form(const char *url, const char *agent, const char *headers, const char *form, uint32_t timeout_ms, size_t max_bytes, PlatHttpResult *out) {
    memset(out, 0, sizeof *out);
    if (strncmp(url, "https://", 8) && strncmp(url, "http://127.0.0.1:", 17)) return px_fail(PLAT_ERR_INVALID_PARAMETER);
    if (!load()) return px_fail(PLAT_ERR_MOD_NOT_FOUND);
    void *list = NULL;
    for (const char *at = headers, *end; (end = strstr(at, "\r\n")) != NULL; at = end + 2) {
        char line[400];
        if (end - at <= 0 || end - at >= (long)sizeof line) continue;
        memcpy(line, at, (size_t)(end - at));
        line[end - at] = 0;
        list = C.append(list, line);
    }
    bool ok = whole(url, agent, list, form, timeout_ms, max_bytes, out);
    if (list) C.free_all(list);
    return ok;
}

static size_t drop(char *data, size_t size, size_t count, void *user) { (void)data; (void)user; return size * count; }
bool plat_http_post_json(const char *url, const char *agent, const char *json, uint32_t timeout_ms, int *status) {
    *status = 0;
    if (strncmp(url, "https://", 8)) return px_fail(PLAT_ERR_INVALID_PARAMETER);
    if (!load()) return px_fail(PLAT_ERR_MOD_NOT_FOUND);
    void *c = C.init();
    if (!c) return px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY);
    void *headers = C.append(NULL, "Content-Type: application/json");
    long code = 0;
    C.set(c, OPT_URL, url);
    C.set(c, OPT_USERAGENT, agent);
    C.set(c, OPT_FOLLOWLOCATION, 0L);
    C.set(c, OPT_NOSIGNAL, 1L);
    C.set(c, OPT_CONNECTTIMEOUT_MS, (long)timeout_ms);
    C.set(c, OPT_TIMEOUT_MS, (long)timeout_ms * 3);
    C.set(c, OPT_PROTOCOLS, 2L);                       /* https */
    C.set(c, OPT_HTTPHEADER, headers);
    C.set(c, OPT_COPYPOSTFIELDS, json);
    C.set(c, OPT_WRITEFUNCTION, drop);
    int r = C.perform(c);
    C.info(c, INFO_RESPONSE_CODE, &code);
    C.cleanup(c);
    C.free_all(headers);
    *status = (int)code;
    if (r || !code) return px_fail(r == 28 ? PLAT_ERR_WAIT_TIMEOUT : r == 6 ? PLAT_ERR_BAD_NETPATH : PLAT_ERR_UNEXP_NET_ERR);
    return code >= 200 && code < 300;
}

typedef struct Stream {
    void *c;
    PlatHttpHead *head;
    uint64_t from, got, left;
    bool (*take)(void *user, const void *bytes, uint32_t n);
    void *user;
    PlatAtomic *cancel;
    bool begun, stopped, wrong;
    uint64_t range_from, range_all;
    bool range;
} Stream;

static size_t stream_header(char *data, size_t size, size_t count, void *user) {
    Stream *s = user;
    const size_t n = size * count;
    char line[600];
    snprintf(line, sizeof line, "%.*s", (int)(n < sizeof line ? n : sizeof line - 1), data);
    line[strcspn(line, "\r\n")] = 0;
    if (!strncmp(line, "HTTP/", 5)) { s->left = 0; s->range = false; s->head->etag[0] = 0; }     /* also each answer before a redirect */
    else if (!strncasecmp(line, "content-length:", 15)) s->left = strtoull(line + 15, NULL, 10);
    else if (!strncasecmp(line, "etag:", 5)) {
        const char *t = line + 5 + strspn(line + 5, " ");
        if (*t == '"' && strlen(t) < sizeof s->head->etag) strcpy(s->head->etag, t);
    } else if (!strncasecmp(line, "content-range:", 14)) {
        const char *t = line + 14 + strspn(line + 14, " "), *slash = strchr(t, '/');
        s->range = !strncasecmp(t, "bytes ", 6);
        s->range_from = s->range ? strtoull(t + 6, NULL, 10) : 0;
        s->range_all = slash ? strtoull(slash + 1, NULL, 10) : 0;
    }
    return n;
}

static bool stream_begin(Stream *s) {
    long code = 0;
    s->begun = true;
    C.info(s->c, INFO_RESPONSE_CODE, &code);
    s->head->status = (int)code;
    s->head->length = code == 206 ? s->range_all : s->left;
    s->head->from = code == 206 ? s->from : 0;
    if (code == 206 && (!s->range || s->range_from != s->from)) s->wrong = true;
    return !s->wrong;
}

static size_t stream_take(char *data, size_t size, size_t count, void *user) {
    Stream *s = user;
    const size_t n = size * count;
    if (!s->begun && !stream_begin(s)) return 0;
    if (s->head->status != 200 && s->head->status != 206) return n;        /* the page of an error */
    if ((s->cancel && plat_atomic_get(s->cancel)) || !s->take(s->user, data, (uint32_t)n)) { s->stopped = true; return 0; }
    s->got += n;
    return n;
}

bool plat_http_stream(const char *url, const char *agent, uint32_t timeout_ms, uint64_t from, const char *etag,
                      bool (*take_fn)(void *user, const void *bytes, uint32_t n), void *user, PlatAtomic *cancel, PlatHttpHead *head) {
    memset(head, 0, sizeof *head);
    const bool secure = !strncmp(url, "https://", 8);
    if (!secure && strncmp(url, "http://", 7)) return px_fail(PLAT_ERR_INVALID_PARAMETER);
    if (!load()) return px_fail(PLAT_ERR_MOD_NOT_FOUND);
    void *c = C.init(), *list = NULL;
    if (!c) return px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY);
    Stream s = { .c = c, .head = head, .from = from, .take = take_fn, .user = user, .cancel = cancel };
    char line[400];
    const long seconds = (long)(timeout_ms + 999) / 1000;
    if (from) { snprintf(line, sizeof line, "Range: bytes=%llu-", (unsigned long long)from); list = C.append(list, line); }
    if (from && etag && etag[0] && strlen(etag) < 300) { snprintf(line, sizeof line, "If-Range: %s", etag); list = C.append(list, line); }
    C.set(c, OPT_URL, url);
    C.set(c, OPT_USERAGENT, agent);
    C.set(c, OPT_FOLLOWLOCATION, 1L);
    C.set(c, OPT_MAXREDIRS, 10L);
    C.set(c, OPT_NOSIGNAL, 1L);
    C.set(c, OPT_CONNECTTIMEOUT_MS, (long)timeout_ms);
    C.set(c, OPT_LOW_SPEED_LIMIT, 1L);
    C.set(c, OPT_LOW_SPEED_TIME, seconds > 0 ? seconds : 1L);
    C.set(c, OPT_PROTOCOLS, 3L);
    C.set(c, OPT_REDIR_PROTOCOLS, secure ? 2L : 3L);
    if (list) C.set(c, OPT_HTTPHEADER, list);
    C.set(c, OPT_HEADERFUNCTION, stream_header);
    C.set(c, OPT_HEADERDATA, &s);
    C.set(c, OPT_WRITEFUNCTION, stream_take);
    C.set(c, OPT_WRITEDATA, &s);
    const int r = C.perform(c);
    if (!r && !s.begun) stream_begin(&s);                    /* an empty file */
    C.cleanup(c);
    if (list) C.free_all(list);
    if (s.stopped) return px_fail(PLAT_ERR_CANCELLED);
    if (s.wrong) return px_fail(PLAT_ERR_INVALID_DATA);
    if (r) return px_fail(r == 28 ? PLAT_ERR_WAIT_TIMEOUT : r == 6 ? PLAT_ERR_BAD_NETPATH : r == 18 ? PLAT_ERR_NETNAME_DELETED : PLAT_ERR_UNEXP_NET_ERR);
    return true;
}
