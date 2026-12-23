/* games_online.c: see games_online.h. One thread does all disk and network work. The window thread reads the table in memory. */
#include "games_online.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "covers.h"
#include "json.h"
#include "plat/plat.h"
#include "plat/plat_http.h"
#include "util.h"

#define PATH_CAP 2048
#define URL_CAP 1024
#define USER_AGENT "Conqueror/1.0 (game cover search)"
#define TIMEOUT_MS 8000
#define ANSWER_MAX (1u << 20)
#define PICTURE_MAX (6u << 20)
#define GAP_MS 300                /* between two requests */
#define BACKOFF_MS 60000          /* after a failed request */
#define TRIES_MAX 5               /* failed requests of one game */
#define HITS_MAX 20
#define BUCKETS 512
#define AGAIN_AFTER (30ull * 24 * 3600 * 10000000)   /* 30 days, as a file time */
#define ASSETS "https://shared.akamai.steamstatic.com/store_item_assets/"

/* ---- text ------------------------------------------------------------------------------------------------------ */

static bool ascii_alnum(unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }
static char ascii_low(unsigned char c) { return (char)(c >= 'A' && c <= 'Z' ? c + 32 : c); }

/* The bytes of the UTF-8 character at s. A bad or cut character counts as one byte. */
static int char_len(const unsigned char *s) {
    int len = s[0] < 0xC0 ? 1 : s[0] < 0xE0 ? 2 : s[0] < 0xF0 ? 3 : 4;
    for (int i = 1; i < len; i++)
        if ((s[i] & 0xC0) != 0x80) return 1;
    return len;
}

/* A mark for a trademark, a registered name or copyright, or a dash or quotation mark of typography, at s: its length, else 0. */
static int sign_len(const unsigned char *s) {
    if (s[0] == 0xC2 && (s[1] == 0xAE || s[1] == 0xA9)) return 2;
    if (s[0] == 0xE2 && s[1] == 0x84 && s[2] == 0xA2) return 3;
    if (s[0] == 0xE2 && s[1] == 0x80 && s[2] >= 0x90 && s[2] <= 0x9F) return 3;
    if (s[0] != '(') return 0;
    if ((s[1] | 32) == 't' && (s[2] | 32) == 'm' && s[3] == ')') return 4;
    if (((s[1] | 32) == 'r' || (s[1] | 32) == 'c') && s[2] == ')') return 3;
    return 0;
}

int games_online_plain(const char *name, char *out, int cap) {
    if (cap <= 0) return 0;
    const unsigned char *s = (const unsigned char *)(name ? name : "");
    int n = 0;
    while (*s) {
        int k = sign_len(s);
        if (k) { s += k; continue; }
        k = char_len(s);
        if (*s >= 0x80 || ascii_alnum(*s)) {
            if (n + k >= cap) break;
            if (k == 1) out[n++] = ascii_low(*s);
            else { memcpy(out + n, s, (size_t)k); n += k; }
        }
        s += k;
    }
    out[n] = 0;
    return n;
}

/* a is b and one edition name after it. */
static bool with_edition(const char *a, const char *b) {
    static const char *const editions[] = { "definitiveedition", "gameoftheyearedition", "goty", "gotyedition", "anniversaryedition", "remastered", "completeedition",
                                            "enhancededition", "deluxeedition", "specialedition" };
    size_t n = strlen(b);
    if (strncmp(a, b, n)) return false;
    for (int i = 0; i < countof(editions); i++)
        if (!strcmp(a + n, editions[i])) return true;
    return false;
}

int games_online_pick(const char *name, const GameHit *hits, int n) {
    char want[256], have[256];
    if (!games_online_plain(name, want, sizeof want)) return -1;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n; i++) {
            if (!games_online_plain(hits[i].name, have, sizeof have)) continue;
            if (pass == 0 ? !strcmp(want, have) : with_edition(have, want) || with_edition(want, have)) return i;
        }
    }
    return -1;
}

/* One line from src: control characters become spaces, the end is cut between two characters. html: decode the entities. */
static void copy_line(char *out, size_t cap, const char *src, bool html) {
    static const struct { const char *from; char to; } entities[] = {
        { "&amp;", '&' }, { "&quot;", '"' }, { "&#39;", '\'' }, { "&lt;", '<' }, { "&gt;", '>' } };
    const unsigned char *s = (const unsigned char *)(src ? src : "");
    size_t n = 0;
    while (*s) {
        size_t k = (size_t)char_len(s), used = k;
        char one = 0;
        if (*s < 32 || *s == 127) one = ' ';
        else if (s[0] == 0xC2 && k == 2 && s[1] < 0xA0) one = ' ';
        else if (html && *s == '&')
            for (int i = 0; i < countof(entities); i++)
                if (!strncmp((const char *)s, entities[i].from, strlen(entities[i].from))) {
                    one = entities[i].to;
                    used = strlen(entities[i].from);
                    break;
                }
        size_t add = one ? 1 : k;
        if (n + add >= cap) break;
        if (one == ' ' && !n) { s += used; continue; }
        if (one) out[n] = one;
        else memcpy(out + n, s, k);
        n += add;
        s += used;
    }
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
}

/* ---- the addresses and the answers ----------------------------------------------------------------------------- */

static bool url_add(char *url, size_t cap, size_t *n, const char *text, bool encode) {
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        bool plain = !encode || ascii_alnum(*p) || strchr("-_.~", *p);
        if (*n + (plain ? 1 : 3) >= cap) return false;
        if (plain) url[(*n)++] = (char)*p;
        else {
            url[(*n)++] = '%';
            url[(*n)++] = hex[*p >> 4];
            url[(*n)++] = hex[*p & 15];
        }
    }
    url[*n] = 0;
    return true;
}

bool games_online_search_url(const char *name, char *url, size_t cap) {
    char plain[8];
    size_t n = 0;
    if (!cap) return false;
    url[0] = 0;
    return name && games_online_plain(name, plain, sizeof plain) &&
           url_add(url, cap, &n, "https://store.steampowered.com/api/storesearch/?term=", false) && url_add(url, cap, &n, name, true) &&
           url_add(url, cap, &n, "&l=english&cc=US", false);
}

bool games_online_item_url(uint32_t app, char *url, size_t cap) {
    char json[256];
    size_t n = 0;
    if (!cap) return false;
    url[0] = 0;
    if (!app) return false;
    snprintf(json, sizeof json,
             "{\"ids\":[{\"appid\":%u}],\"context\":{\"language\":\"english\",\"country_code\":\"US\"},"
             "\"data_request\":{\"include_assets\":true,\"include_basic_info\":true,\"include_release\":true}}", (unsigned)app);
    return url_add(url, cap, &n, "https://api.steampowered.com/IStoreBrowseService/GetItems/v1/?input_json=", false) &&
           url_add(url, cap, &n, json, true);
}

/* A Steam number from a JSON number, or 0. */
static uint32_t app_number(const JsonNode *node) {
    double d = json_num(node, 0);
    return d >= 1 && d <= 4294967295.0 && d == (double)(uint32_t)d ? (uint32_t)d : 0;
}

/* The word (small letters) is one of the words of text. */
static bool has_word(const char *text, const char *word) {
    size_t len = strlen(word);
    for (const char *p = text; *p;) {
        if (!ascii_alnum((unsigned char)*p)) { p++; continue; }
        size_t n = 0;
        bool same = true;
        while (ascii_alnum((unsigned char)p[n])) {
            if (n >= len || ascii_low((unsigned char)p[n]) != word[n]) same = false;
            n++;
        }
        if (same && n == len) return true;
        p += n;
    }
    return false;
}

int games_online_read_search(const char *json, size_t len, const char *name, GameHit *out, int max) {
    JsonNode *root = json_parse(json, len);
    const JsonNode *items = json_get(root, "items");
    if (!items || items->type != JSON_ARRAY) { json_free(root); return -1; }
    if (!name) name = "";
    int n = 0;
    for (const JsonNode *it = items->child; it && n < max; it = it->next) {
        const char *type = json_get_str(it, "type"), *title = json_get_str(it, "name");
        uint32_t app = app_number(json_get(it, "id"));
        if (!app || !title || !type || strcmp(type, "app")) continue;
        if ((has_word(title, "soundtrack") && !has_word(name, "soundtrack")) || (has_word(title, "ost") && !has_word(name, "ost")))
            continue;
        out[n].app = app;
        copy_line(out[n].name, sizeof out[n].name, title, false);
        if (out[n].name[0]) n++;
    }
    json_free(root);
    return n;
}

static int year_of(double unix_time) {
    if (!(unix_time > 0 && unix_time < 1e11)) return 0;
    long long days = (long long)(unix_time / 86400);
    int year = 1970;
    for (;;) {
        int len = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0 ? 366 : 365;
        if (days < len) return year;
        days -= len;
        year++;
    }
}

/* A part of the cover address that cannot leave the folder of the store. */
static bool safe_part(const char *s) {
    if (!s || !s[0] || s[0] == '/' || strstr(s, "..") || strstr(s, "://")) return false;
    for (; *s; s++)
        if ((unsigned char)*s <= 32 || *s == 127 || *s == 92) return false;   /* 92: a backslash */
    return true;
}

static void cover_address(const JsonNode *assets, char *cover, size_t cap) {
    const char *format = json_get_str(assets, "asset_url_format"), *file = json_get_str(assets, "library_capsule");
    if (!safe_part(format) || !safe_part(file)) return;
    const char *at = strstr(format, "${FILENAME}");
    if (!at) return;
    int n = snprintf(cover, cap, ASSETS "%.*s%s%s", (int)(at - format), format, file, at + strlen("${FILENAME}"));
    if (n < 0 || (size_t)n >= cap) cover[0] = 0;
}

bool games_online_read_item(const char *json, size_t len, uint32_t app, GameFacts *out, char *cover, size_t cap) {
    memset(out, 0, sizeof *out);
    if (cap) cover[0] = 0;
    JsonNode *root = json_parse(json, len);
    const JsonNode *items = json_get(json_get(root, "response"), "store_items");
    bool ok = false;
    for (const JsonNode *it = items && items->type == JSON_ARRAY ? items->child : NULL; it && !ok; it = it->next) {
        uint32_t id = app_number(json_get(it, "appid"));
        if (!id) id = app_number(json_get(it, "id"));
        const char *title = json_get_str(it, "name");
        if (!app || id != app || json_get_num(it, "success", 0) != 1 || !title) continue;
        const JsonNode *info = json_get(it, "basic_info");
        out->app = app;
        copy_line(out->name, sizeof out->name, title, false);
        copy_line(out->developer, sizeof out->developer, json_get_str(json_at(json_get(info, "developers"), 0), "name"), false);
        copy_line(out->about, sizeof out->about, json_get_str(info, "short_description"), true);
        out->year = year_of(json_get_num(json_get(it, "release"), "steam_release_date", 0));
        if (cap) cover_address(json_get(it, "assets"), cover, cap);
        ok = true;
    }
    json_free(root);
    return ok;
}

/* A correct answer of the item service, also when the store does not have the item. */
static bool is_item_answer(const char *json, size_t len) {
    JsonNode *root = json_parse(json, len);
    const JsonNode *response = json_get(root, "response");
    bool ok = response && response->type == JSON_OBJECT;
    json_free(root);
    return ok;
}

/* ---- the cache ------------------------------------------------------------------------------------------------- */

static uint64_t fnv(const char *s) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 0x100000001B3ull;
    return h;
}

static bool app_file(wchar_t *out, const wchar_t *dir, uint32_t app, const wchar_t *suffix) {
    wchar_t leaf[64];
    swprintf(leaf, countof(leaf), L"a-%u%ls", (unsigned)app, suffix);
    return path_join(out, PATH_CAP, dir, leaf);
}

static bool name_file(wchar_t *out, const wchar_t *dir, const char *plain) {
    wchar_t leaf[64];
    swprintf(leaf, countof(leaf), L"s-%016llx.txt", (unsigned long long)fnv(plain));
    return path_join(out, PATH_CAP, dir, leaf);
}

static bool is_file(const wchar_t *path) {
    uint32_t a = plat_attrs(path);
    return a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY);
}

static bool read_text(const wchar_t *path, char *buf, size_t cap) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return false;
    uint32_t got = 0;
    bool ok = plat_file_read(f, buf, (uint32_t)(cap - 1), &got);
    plat_file_close(f);
    buf[ok ? got : 0] = 0;
    return ok;
}

/* A temporary file, then a move, so that a reader never sees a part of a file. */
static bool write_cache(const wchar_t *dir, const wchar_t *path, const void *data, size_t n) {
    wchar_t tmp[PATH_CAP];
    if (swprintf(tmp, PATH_CAP, L"%ls.%u.tmp", path, (unsigned)plat_process_id()) < 0) return false;
    if (plat_attrs(dir) == PLAT_ATTR_INVALID) plat_make_dirs(dir);
    PlatFile *f = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    if (!f) return false;
    bool ok = plat_file_write_all(f, data, n);
    plat_file_close(f);
    if (ok) ok = plat_move(tmp, path, PLAT_MOVE_REPLACE);
    if (!ok) plat_delete_file(tmp);
    return ok;
}

/* A time record that is not 30 days old. */
static bool fresh(unsigned long long at) {
    uint64_t now = plat_time_now();
    return at && (at > now || now - at < AGAIN_AFTER);
}

static void write_none(const wchar_t *dir, uint32_t app) {
    wchar_t path[PATH_CAP];
    char text[32];
    int n = snprintf(text, sizeof text, "%llu\n", (unsigned long long)plat_time_now());
    if (app_file(path, dir, app, L".none")) write_cache(dir, path, text, (size_t)n);
}

static void write_facts(const wchar_t *dir, const GameFacts *f) {
    wchar_t path[PATH_CAP];
    char text[2048];
    int n = snprintf(text, sizeof text, "%s\n%s\n%d\n%s\n", f->name, f->developer, f->year, f->about);
    if (n > 0 && (size_t)n < sizeof text && app_file(path, dir, f->app, L".txt")) write_cache(dir, path, text, (size_t)n);
}

static bool read_facts(const wchar_t *dir, uint32_t app, GameFacts *out) {
    wchar_t path[PATH_CAP];
    char text[2048], *line[4], *p = text;
    if (!app_file(path, dir, app, L".txt") || !read_text(path, text, sizeof text)) return false;
    for (int i = 0; i < 4; i++) {
        char *end = strchr(p, '\n');
        if (!end) return false;
        *end = 0;
        line[i] = p;
        p = end + 1;
    }
    memset(out, 0, sizeof *out);
    out->app = app;
    copy_line(out->name, sizeof out->name, line[0], false);
    copy_line(out->developer, sizeof out->developer, line[1], false);
    out->year = atoi(line[2]);
    copy_line(out->about, sizeof out->about, line[3], false);
    return true;
}

/* ---- the table of games ---------------------------------------------------------------------------------------- */

/* What is known of one game. The thread works on a copy of it. */
typedef struct State {
    char name[200];
    uint32_t want_app;          /* the item that the caller gave, or 0 */
    uint32_t app;               /* the item that the name gave */
    bool facts;                 /* the caller wants the details */
    bool no_game, have_facts, item_done, no_cover;
    int tries;
    GameFacts f;
    char url[600];              /* the address of the cover */
    char cover[PATH_CAP];       /* the file of the cover */
} State;

enum { IN_NONE, IN_CACHE, IN_NET };

typedef struct Entry {
    struct Entry *next_hash, *next;
    char *key;
    uint64_t hash;
    unsigned gen;
    int queue;
    State st;
} Entry;

typedef struct Queue { Entry *first, *last; } Queue;
typedef struct Start { unsigned epoch; wchar_t dir[PATH_CAP]; } Start;

static struct {
    PlatLock lock;
    PlatCond cond;
    PlatThread *thread;
    void (*wake)(void);
    unsigned epoch;              /* a thread stops when this is not its own number */
    bool enabled;
    Entry *table[BUCKETS];
    Queue cache, net;
    uint64_t last_request, wait_until;
    char search_text[200];
    unsigned search_gen;
    bool search_pending;
    int search_state, search_count;
    GameHit hits[HITS_MAX];
} G;

static void push(Entry *e, int which) {
    Queue *q = which == IN_CACHE ? &G.cache : &G.net;
    e->next = NULL;
    e->queue = which;
    if (q->last) q->last->next = e;
    else q->first = e;
    q->last = e;
}

/* The same, before all others: the next request is for the same game. */
static void push_front(Entry *e, Queue *q) {
    e->queue = IN_NET;
    e->next = q->first;
    q->first = e;
    if (!q->last) q->last = e;
}

static Entry *pop(Queue *q) {
    Entry *e = q->first;
    q->first = e->next;
    if (!q->first) q->last = NULL;
    e->queue = IN_NONE;
    return e;
}

static void unlink_net(Entry *e) {
    Entry *before = NULL;
    for (Entry *i = G.net.first; i; before = i, i = i->next) {
        if (i != e) continue;
        if (before) before->next = e->next;
        else G.net.first = e->next;
        if (G.net.last == e) G.net.last = before;
        e->queue = IN_NONE;
        return;
    }
}

/* ---- the work of one game -------------------------------------------------------------------------------------- */

typedef enum Need { NEED_NONE, NEED_SEARCH, NEED_ITEM, NEED_PICTURE } Need;
typedef enum Result { REQ_OK, REQ_FAILED, REQ_REFUSED } Result;

static bool set_cover(State *s, const wchar_t *path) {
    u8_from_w(s->cover, sizeof s->cover, path, -1);
    return s->cover[0] != 0;
}

/* Reads what the cache has, then gives the next request that is necessary. It sends nothing. */
static Need advance(const wchar_t *dir, State *s) {
    wchar_t path[PATH_CAP];
    char text[64], plain[256];
    uint32_t app = s->want_app ? s->want_app : s->app;
    if (!app) {
        if (s->no_game) return NEED_NONE;
        if (!games_online_plain(s->name, plain, sizeof plain)) { s->no_game = true; return NEED_NONE; }
        unsigned long long found = 0, at = 0;
        if (!name_file(path, dir, plain) || !read_text(path, text, sizeof text) || sscanf(text, "%llu %llu", &found, &at) != 2 ||
            found > 0xFFFFFFFFull)
            return NEED_SEARCH;
        if (!found) {
            if (!fresh(at)) return NEED_SEARCH;
            s->no_game = true;
            return NEED_NONE;
        }
        app = s->app = (uint32_t)found;
    }
    if (!s->have_facts) s->have_facts = read_facts(dir, app, &s->f);
    if (!s->cover[0] && !s->no_cover) {
        if (app_file(path, dir, app, L".jpg") && is_file(path)) set_cover(s, path);
        else if (app_file(path, dir, app, L".none") && read_text(path, text, sizeof text)) s->no_cover = fresh(strtoull(text, NULL, 10));
    }
    if (!s->cover[0] && !s->no_cover) {
        if (s->url[0]) return NEED_PICTURE;
        if (!s->item_done) return NEED_ITEM;
        s->no_cover = true;
    }
    /* No details and no cover: the store did not have the item. A good item writes the details first. */
    return s->facts && !s->have_facts && !s->item_done && !s->no_cover ? NEED_ITEM : NEED_NONE;
}

static Result fetch(const char *url, size_t max, PlatHttpResult *res) {
    if (!plat_http_get(url, USER_AGENT, TIMEOUT_MS, max, res)) return REQ_FAILED;
    if (res->status == 200) return REQ_OK;
    free(res->body);
    res->body = NULL;
    return res->status == 429 || res->status == 403 || res->status >= 500 ? REQ_FAILED : REQ_REFUSED;
}

static Result request_search(const wchar_t *dir, State *s) {
    char url[URL_CAP], plain[256], text[64];
    wchar_t path[PATH_CAP];
    PlatHttpResult res;
    if (!games_online_search_url(s->name, url, sizeof url)) return REQ_REFUSED;
    Result r = fetch(url, ANSWER_MAX, &res);
    if (r != REQ_OK) return r;
    GameHit *hits = malloc(sizeof *hits * HITS_MAX);
    int n = hits ? games_online_read_search(res.body, res.size, s->name, hits, HITS_MAX) : -1;
    free(res.body);
    if (n < 0) { free(hits); return REQ_FAILED; }
    int at = games_online_pick(s->name, hits, n);
    s->app = at < 0 ? 0 : hits[at].app;
    s->no_game = at < 0;
    free(hits);
    games_online_plain(s->name, plain, sizeof plain);
    int len = snprintf(text, sizeof text, "%u %llu\n", (unsigned)s->app, (unsigned long long)plat_time_now());
    if (name_file(path, dir, plain)) write_cache(dir, path, text, (size_t)len);
    return REQ_OK;
}

static Result request_item(const wchar_t *dir, State *s) {
    uint32_t app = s->want_app ? s->want_app : s->app;
    char url[URL_CAP];
    PlatHttpResult res;
    if (!games_online_item_url(app, url, sizeof url)) return REQ_REFUSED;
    Result r = fetch(url, ANSWER_MAX, &res);
    if (r != REQ_OK) return r;
    GameFacts facts;
    if (games_online_read_item(res.body, res.size, app, &facts, s->url, sizeof s->url)) {
        s->f = facts;
        s->have_facts = true;
        write_facts(dir, &s->f);
    } else if (!is_item_answer(res.body, res.size)) {
        r = REQ_FAILED;
    }
    free(res.body);
    if (r != REQ_OK) return r;
    s->item_done = true;
    if (!s->url[0] && !s->cover[0]) {
        s->no_cover = true;
        write_none(dir, app);
    }
    return REQ_OK;
}

static Result request_picture(const wchar_t *dir, State *s) {
    uint32_t app = s->want_app ? s->want_app : s->app;
    PlatHttpResult res;
    if (!plat_http_get(s->url, USER_AGENT, TIMEOUT_MS, PICTURE_MAX, &res)) return REQ_FAILED;
    wchar_t path[PATH_CAP];
    Result r = REQ_OK;
    if (res.status == 200 && covers_is_picture(res.body, res.size)) {
        if (!app_file(path, dir, app, L".jpg") || !write_cache(dir, path, res.body, res.size) || !set_cover(s, path)) s->no_cover = true;
    } else if (res.status == 200 || res.status == 404) {
        s->no_cover = true;
        write_none(dir, app);
    } else {
        r = res.status == 429 || res.status == 403 || res.status >= 500 ? REQ_FAILED : REQ_REFUSED;
    }
    free(res.body);
    return r;
}

/* ---- the thread ------------------------------------------------------------------------------------------------ */

/* The new state of an entry. The caller holds the lock. False when the entry started again in the meantime. */
static bool store(Entry *e, unsigned gen, const State *s, bool *news) {
    if (e->gen != gen) return false;
    *news = e->st.have_facts != s->have_facts || strcmp(e->st.cover, s->cover) || e->st.no_game != s->no_game ||
            e->st.no_cover != s->no_cover;
    bool facts = e->st.facts;
    e->st = *s;
    e->st.facts = facts;
    return true;
}

/* The search that the user started. Called and left with the lock held. */
static void run_search(unsigned epoch, void (*wake)(void)) {
    char text[200], url[URL_CAP];
    memcpy(text, G.search_text, sizeof text);
    unsigned gen = G.search_gen;
    G.search_pending = false;
    plat_unlock(&G.lock);

    GameHit *hits = malloc(sizeof *hits * HITS_MAX);
    int n = -1;
    Result r = REQ_REFUSED;
    PlatHttpResult res;
    if (hits && games_online_search_url(text, url, sizeof url)) {
        r = fetch(url, ANSWER_MAX, &res);
        if (r == REQ_OK) {
            n = games_online_read_search(res.body, res.size, text, hits, HITS_MAX);
            free(res.body);
            if (n < 0) r = REQ_FAILED;
        }
    }

    plat_lock(&G.lock);
    if (G.epoch == epoch) {
        G.last_request = plat_ticks_ms();
        if (r == REQ_FAILED) G.wait_until = G.last_request + BACKOFF_MS;
        if (G.search_gen == gen) {
            G.search_state = n < 0 ? 3 : 2;
            G.search_count = n < 0 ? 0 : n;
            if (n > 0) memcpy(G.hits, hits, sizeof *hits * (size_t)n);
            plat_unlock(&G.lock);
            if (wake) wake();
            plat_lock(&G.lock);
        }
    }
    free(hits);
}

/* One game: the cache, and at most one request. Called and left with the lock held. */
static void run_game(unsigned epoch, const wchar_t *dir, Entry *e, State *s, bool from_net, void (*wake)(void)) {
    unsigned gen = e->gen;
    *s = e->st;
    bool enabled = G.enabled;
    plat_unlock(&G.lock);

    Need need = advance(dir, s);
    Result r = REQ_OK;
    bool sent = from_net && enabled && need != NEED_NONE;
    if (sent) {
        r = need == NEED_SEARCH ? request_search(dir, s) : need == NEED_ITEM ? request_item(dir, s) : request_picture(dir, s);
        if (r == REQ_OK) need = advance(dir, s);
        else if (r == REQ_FAILED) s->tries++;
    }

    plat_lock(&G.lock);
    if (G.epoch != epoch) return;
    if (sent) {
        G.last_request = plat_ticks_ms();
        if (r == REQ_FAILED) G.wait_until = G.last_request + BACKOFF_MS;
    }
    bool news = false;
    if (!store(e, gen, s, &news)) return;   /* the caller put it in the queue again */
    /* A caller that asked for the details during this work put the entry in the queue again. */
    if (e->queue == IN_NONE && need != NEED_NONE && r != REQ_REFUSED && s->tries < TRIES_MAX) {
        if (sent && r == REQ_OK) push_front(e, &G.net);
        else push(e, IN_NET);
    }
    if (news && wake) {
        plat_unlock(&G.lock);
        wake();
        plat_lock(&G.lock);
    }
}

static unsigned worker(void *arg) {
    Start *start = arg;
    State *s = malloc(sizeof *s);
    plat_lock(&G.lock);
    while (s && G.epoch == start->epoch) {
        uint64_t now = plat_ticks_ms();
        uint64_t gap = G.last_request ? G.last_request + GAP_MS : 0;
        uint64_t auto_at = gap > G.wait_until ? gap : G.wait_until;
        if (G.search_pending && now >= gap) {
            run_search(start->epoch, G.wake);
        } else if (G.cache.first) {
            run_game(start->epoch, start->dir, pop(&G.cache), s, false, G.wake);
        } else if (!G.search_pending && G.net.first && G.enabled && now >= auto_at) {
            run_game(start->epoch, start->dir, pop(&G.net), s, true, G.wake);
        } else {
            uint32_t ms = PLAT_FOREVER;
            if (G.search_pending) ms = (uint32_t)(gap - now);
            else if (G.net.first && G.enabled) ms = (uint32_t)(auto_at - now);
            plat_cond_wait(&G.cond, &G.lock, ms);
        }
    }
    plat_unlock(&G.lock);
    free(s);
    free(start);
    return 0;
}

/* ---- the calls of the window thread ----------------------------------------------------------------------------- */

void games_online_start(const wchar_t *folder, void (*wake)(void)) {
    Start *start = malloc(sizeof *start);
    if (!start || !folder) { free(start); return; }
    plat_lock(&G.lock);
    if (G.thread) {
        free(start);
    } else {
        start->epoch = ++G.epoch;
        swprintf(start->dir, PATH_CAP, L"%ls", folder);
        G.wake = wake;
        G.thread = plat_thread_start(worker, start);
        if (!G.thread) free(start);
    }
    plat_unlock(&G.lock);
}

void games_online_quit(void) {
    plat_lock(&G.lock);
    PlatThread *t = G.thread;
    G.thread = NULL;
    G.epoch++;
    plat_cond_wake_all(&G.cond);
    plat_unlock(&G.lock);
    if (t) {
        plat_thread_join(t, 2000);   /* a thread that still waits for the store does not read the table again */
        plat_thread_free(t);
    }
    plat_lock(&G.lock);
    for (int i = 0; i < BUCKETS; i++) {
        for (Entry *e = G.table[i], *next; e; e = next) {
            next = e->next_hash;
            free(e->key);
            free(e);
        }
        G.table[i] = NULL;
    }
    G.cache = G.net = (Queue){ 0 };
    G.wake = NULL;
    G.last_request = G.wait_until = 0;
    G.search_pending = false;
    G.search_state = G.search_count = 0;
    plat_unlock(&G.lock);
}

void games_online_set_enabled(bool on) {
    plat_lock(&G.lock);
    G.enabled = on;
    if (!on && G.search_pending) {
        G.search_pending = false;
        G.search_state = 3;
    }
    plat_cond_wake(&G.cond);
    plat_unlock(&G.lock);
}

bool games_online_get(const char *key, const char *name, uint32_t app, bool facts, GameFacts *out, char *cover, size_t cap) {
    if (out) memset(out, 0, sizeof *out);
    if (cover && cap) cover[0] = 0;
    if (!key) return false;
    if (!name) name = "";
    char kept[sizeof ((State *)0)->name];
    snprintf(kept, sizeof kept, "%s", name);
    uint64_t hash = fnv(key);
    bool known = false;

    plat_lock(&G.lock);
    if (G.thread) {
        Entry **head = &G.table[hash % BUCKETS], *e = *head;
        while (e && (e->hash != hash || strcmp(e->key, key))) e = e->next_hash;
        bool start = false;
        if (!e) {
            e = calloc(1, sizeof *e);
            size_t n = strlen(key) + 1;
            if (e && (e->key = malloc(n)) != NULL) {
                memcpy(e->key, key, n);
                e->hash = hash;
                e->next_hash = *head;
                *head = e;
                start = true;
            } else {
                free(e);
                e = NULL;
            }
        } else if (e->st.want_app != app || strcmp(e->st.name, kept)) {
            start = true;
        }
        if (e) {
            if (start) {
                memset(&e->st, 0, sizeof e->st);
                memcpy(e->st.name, kept, sizeof kept);
                e->st.want_app = app;
                e->gen++;
                if (e->queue == IN_NET) unlink_net(e);
            }
            bool more = facts && !e->st.facts;
            e->st.facts |= facts;
            if (e->queue == IN_NONE && (start || (more && !e->st.have_facts))) {
                push(e, IN_CACHE);
                plat_cond_wake(&G.cond);
            }
            const State *s = &e->st;
            known = s->have_facts || s->cover[0];
            if (known && out) {
                if (s->have_facts) *out = s->f;
                else out->app = s->want_app ? s->want_app : s->app;
            }
            if (cover && cap && strlen(s->cover) < cap) memcpy(cover, s->cover, strlen(s->cover) + 1);
        }
    }
    plat_unlock(&G.lock);
    return known;
}

void games_online_search(const char *text) {
    plat_lock(&G.lock);
    snprintf(G.search_text, sizeof G.search_text, "%s", text ? text : "");
    G.search_gen++;
    G.search_count = 0;
    char plain[8];
    bool any = games_online_plain(G.search_text, plain, sizeof plain) > 0;
    G.search_pending = any && G.enabled && G.thread;
    G.search_state = !any ? 0 : G.search_pending ? 1 : 3;
    plat_cond_wake(&G.cond);
    plat_unlock(&G.lock);
}

int games_online_results(GameHit *out, int max, int *state) {
    plat_lock(&G.lock);
    int n = G.search_count < max ? G.search_count : max;
    if (n < 0) n = 0;
    if (n) memcpy(out, G.hits, sizeof *out * (size_t)n);
    if (state) *state = G.search_state;
    plat_unlock(&G.lock);
    return n;
}
