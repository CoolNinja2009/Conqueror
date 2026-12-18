/* covers.c: see covers.h. */
#include "covers.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "plat/plat.h"
#include "plat/plat_http.h"
#include "plat/plat_paths.h"

#define PATH_CAP 2048
#define USER_AGENT "ConquerorPlayer/1.0 (cover art search)"
#define TIMEOUT_MS 10000
#define ANSWER_MAX (2u << 20)          /* a JSON answer */
#define PICTURE_MAX (8u << 20)         /* a picture */
#define PICTURE_MIN 1024
#define NOT_FOUND_FOR (7ull * 24 * 3600 * 10000000)   /* 7 days, in FILETIME units */
#define DURATION_SLACK 10.0

/* ---- the rules ------------------------------------------------------------------------------------------------- */

/* U+00C0 to U+017F without the accent; 0 for a letter that is not a letter in ASCII (a space). */
static const char latin1[] = "aaaaaaaceeeeiiiidnooooo ouuuuytsaaaaaaaceeeeiiiidnooooo ouuuuyty";
static const char latin_a[] = "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiIiJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoOo"
                              "RrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";

/* The next code point of s (and its length in bytes in *n); U+FFFD for a bad byte. */
static unsigned next_cp(const unsigned char *s, int *n) {
    unsigned c = s[0];
    int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (!len) { *n = 1; return 0xFFFD; }
    for (int i = 1; i < len; i++)
        if ((s[i] & 0xC0) != 0x80) { *n = 1; return 0xFFFD; }
    *n = len;
    if (len == 1) return c;
    if (len == 2) return (c & 0x1F) << 6 | (s[1] & 0x3F);
    if (len == 3) return (c & 0x0F) << 12 | (s[1] & 0x3F) << 6 | (s[2] & 0x3F);
    return (c & 0x07) << 18 | (s[1] & 0x3F) << 12 | (s[2] & 0x3F) << 6 | (s[3] & 0x3F);
}

void covers_normalise(const char *in, char *out, size_t cap) {
    if (!cap) return;
    char *tmp = malloc(strlen(in) * 5 + 8);   /* "&" gives " and ": 5 bytes for 1 */
    if (!tmp) { out[0] = 0; return; }
    size_t t = 0;
    int depth = 0;
    const unsigned char *p = (const unsigned char *)in;
    while (*p) {
        int n;
        unsigned c = next_cp(p, &n);
        if (c == '(' || c == '[' || c == '{') depth++;
        else if (c == ')' || c == ']' || c == '}') { if (depth) depth--; c = ' '; }
        if (depth) { p += n; continue; }
        if (c >= 0xC0 && c <= 0xFF) c = (unsigned char)latin1[c - 0xC0];
        else if (c >= 0x100 && c <= 0x17F) c = (unsigned char)latin_a[c - 0x100];
        if (c < 0x80) {
            if (c >= 'A' && c <= 'Z') tmp[t++] = (char)(c + 32);
            else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) tmp[t++] = (char)c;
            else if (c == '\'') { /* "don't" is "dont" */ }
            else if (c == '&') { memcpy(tmp + t, " and ", 5); t += 5; }
            else tmp[t++] = ' ';
        } else if (c == 0x2019) {
            /* the typographic apostrophe, as ' */
        } else {
            memcpy(tmp + t, p, (size_t)n);   /* other scripts stay as they are */
            t += (size_t)n;
        }
        p += n;
    }
    tmp[t] = 0;
    /* the words, one space between them; "feat" / "ft" / "featuring" (not first) ends the text */
    size_t o = 0;
    int words = 0;
    for (char *w = tmp; *w;) {   /* not strtok: two threads use this function */
        while (*w == ' ') w++;
        if (!*w) break;
        char *e = w;
        while (*e && *e != ' ') e++;
        size_t len = (size_t)(e - w);
        char *next = *e ? e + 1 : e;
        *e = 0;
        if (words && (!strcmp(w, "feat") || !strcmp(w, "ft") || !strcmp(w, "featuring"))) break;
        if (o + (o ? 1 : 0) + len + 1 > cap) break;
        if (o) out[o++] = ' ';
        memcpy(out + o, w, len);
        o += len;
        words++;
        w = next;
    }
    out[o] = 0;
    free(tmp);
}

static void trim(char *s) {
    size_t n = strlen(s), a = 0;
    while (a < n && (s[a] == ' ' || s[a] == '\t')) a++;
    while (n > a && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    memmove(s, s + a, n - a);
    s[n - a] = 0;
}

static void copy(char *dst, size_t cap, const char *src, size_t n) {
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

bool covers_song_from_name(const char *name, CoverSong *out) {
    memset(out, 0, sizeof *out);
    const char *base = name;
    for (const char *q = name; *q; q++)
        if (*q == '\\' || *q == '/') base = q + 1;
    char s[COVERS_TEXT * 2];
    copy(s, sizeof s, base, strlen(base));
    char *dot = strrchr(s, '.');
    if (dot && dot > s && strlen(dot) <= 6) *dot = 0;
    for (char *q = s; *q; q++)
        if (*q == '_') *q = ' ';
    trim(s);

    /* a track number: "01 ", "01. ", "01 - ", "1-01 ", "3. " (not "99 Luftballons" or "1979 - ...") */
    const char *q = s;
    int digits = 0;
    while (q[digits] >= '0' && q[digits] <= '9') digits++;
    if (digits >= 1 && digits <= 3) {
        const char *r = q + digits;
        bool disc = false;
        if (*r == '-' && r[1] >= '0' && r[1] <= '9') {   /* disc-track */
            r++;
            while (*r >= '0' && *r <= '9') r++;
            disc = true;
        }
        bool sep = *r == '.' || *r == ')' || !strncmp(r, " - ", 3) || *r == '-' || ((q[0] == '0' || disc) && *r == ' ');
        if (sep) {
            while (*r == ' ' || *r == '.' || *r == '-' || *r == ')') r++;
            if (*r) memmove(s, r, strlen(r) + 1);
        }
    }

    const char *dash = strstr(s, " - ");
    if (dash) {
        copy(out->artist, sizeof out->artist, s, (size_t)(dash - s));
        copy(out->title, sizeof out->title, dash + 3, strlen(dash + 3));
    } else {
        copy(out->title, sizeof out->title, s, strlen(s));
    }
    trim(out->artist);
    trim(out->title);
    char probe[COVERS_TEXT];
    covers_normalise(out->title, probe, sizeof probe);
    return probe[0] != 0;
}

static bool contains_either(const char *a, const char *b) {
    if (!a[0] || !b[0]) return false;
    if (!strcmp(a, b)) return true;
    return strstr(a, b) || strstr(b, a);
}

double covers_score(const CoverSong *want, const char *artist, const char *title, double duration) {
    char wa[COVERS_TEXT], wt[COVERS_TEXT], ra[COVERS_TEXT], rt[COVERS_TEXT];
    covers_normalise(want->artist, wa, sizeof wa);
    covers_normalise(want->title, wt, sizeof wt);
    covers_normalise(artist ? artist : "", ra, sizeof ra);
    covers_normalise(title ? title : "", rt, sizeof rt);
    if (!wt[0] || !rt[0]) return -1;
    bool durations = want->duration > 0 && duration > 0;
    double off = durations ? fabs(want->duration - duration) : 0;
    if (!wa[0]) return durations && off <= DURATION_SLACK && !strcmp(wt, rt) ? off : -1;
    if (!contains_either(wa, ra) || !contains_either(wt, rt)) return -1;
    /* the same title first, then the nearest duration (an unknown duration is between near and far) */
    return (strcmp(wt, rt) ? 100000.0 : 0.0) + (durations ? off : 60.0);
}

bool covers_match(const CoverSong *want, const char *artist, const char *title, double duration) {
    return covers_score(want, artist, title, duration) >= 0;
}

/* ---- the URLs and the answers ---------------------------------------------------------------------------------- */

static void url_encode(const char *in, char *out, size_t cap) {
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 4 < cap; p++) {
        unsigned char c = *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    out[o] = 0;
}

static void normalised(const CoverSong *s, char artist[COVERS_TEXT], char title[COVERS_TEXT]) {
    covers_normalise(s->artist, artist, COVERS_TEXT);
    covers_normalise(s->title, title, COVERS_TEXT);
}

bool covers_url_itunes(const CoverSong *s, char *url, size_t cap) {
    char a[COVERS_TEXT], t[COVERS_TEXT], term[COVERS_TEXT * 2 + 2], enc[COVERS_TEXT * 6 + 8];
    normalised(s, a, t);
    if (!t[0]) return false;
    snprintf(term, sizeof term, "%s%s%s", a, a[0] ? " " : "", t);
    url_encode(term, enc, sizeof enc);
    int n = snprintf(url, cap, "https://itunes.apple.com/search?media=music&entity=song&limit=10&term=%s", enc);
    return n > 0 && (size_t)n < cap;
}

bool covers_url_deezer(const CoverSong *s, char *url, size_t cap) {
    char a[COVERS_TEXT], t[COVERS_TEXT], q[COVERS_TEXT * 2 + 32], enc[COVERS_TEXT * 6 + 100];
    normalised(s, a, t);
    if (!t[0]) return false;
    if (a[0]) snprintf(q, sizeof q, "artist:\"%s\" track:\"%s\"", a, t);
    else snprintf(q, sizeof q, "track:\"%s\"", t);
    url_encode(q, enc, sizeof enc);
    int n = snprintf(url, cap, "https://api.deezer.com/search?limit=10&q=%s", enc);
    return n > 0 && (size_t)n < cap;
}

bool covers_url_musicbrainz(const CoverSong *s, char *url, size_t cap) {
    char a[COVERS_TEXT], t[COVERS_TEXT], q[COVERS_TEXT * 2 + 40], enc[COVERS_TEXT * 6 + 120];
    normalised(s, a, t);
    if (!t[0]) return false;
    if (a[0]) snprintf(q, sizeof q, "recording:\"%s\" AND artist:\"%s\"", t, a);
    else snprintf(q, sizeof q, "recording:\"%s\"", t);
    url_encode(q, enc, sizeof enc);
    int n = snprintf(url, cap, "https://musicbrainz.org/ws/2/recording?fmt=json&limit=10&query=%s", enc);
    return n > 0 && (size_t)n < cap;
}

int covers_pick_itunes(const char *json, size_t len, const CoverSong *s, char *picture_url, size_t cap) {
    JsonNode *root = json_parse(json, len);
    const JsonNode *results = json_get(root, "results");
    if (!results || results->type != JSON_ARRAY) { json_free(root); return -1; }
    int found = 0;
    double best = -1;
    for (const JsonNode *r = results->child; r; r = r->next) {
        const char *art = json_get_str(r, "artworkUrl100");
        double ms = json_get_num(r, "trackTimeMillis", 0);
        double score = art ? covers_score(s, json_get_str(r, "artistName"), json_get_str(r, "trackName"), ms / 1000.0) : -1;
        if (score < 0 || (found && score >= best)) continue;
        const char *small = strstr(art, "100x100bb");
        int n = small ? snprintf(picture_url, cap, "%.*s1200x1200bb%s", (int)(small - art), art, small + 9)
                      : snprintf(picture_url, cap, "%s", art);
        if (n > 0 && (size_t)n < cap) { found = 1; best = score; }
    }
    json_free(root);
    return found;
}

int covers_pick_deezer(const char *json, size_t len, const CoverSong *s, char *picture_url, size_t cap) {
    JsonNode *root = json_parse(json, len);
    const JsonNode *data = json_get(root, "data");
    if (!data || data->type != JSON_ARRAY) { json_free(root); return -1; }   /* also {"error": ...} */
    int found = 0;
    double best = -1;
    for (const JsonNode *r = data->child; r; r = r->next) {
        const JsonNode *album = json_get(r, "album");
        const char *art = json_get_str(album, "cover_xl");
        if (!art || !art[0]) art = json_get_str(album, "cover_big");
        if (!art || !art[0]) continue;
        double score = covers_score(s, json_get_str(json_get(r, "artist"), "name"), json_get_str(r, "title"),
                                    json_get_num(r, "duration", 0));
        if (score < 0 || (found && score >= best)) continue;
        int n = snprintf(picture_url, cap, "%s", art);
        if (n > 0 && (size_t)n < cap) { found = 1; best = score; }
    }
    json_free(root);
    return found;
}

int covers_pick_musicbrainz(const char *json, size_t len, const CoverSong *s, char ids[][40], int max) {
    JsonNode *root = json_parse(json, len);
    const JsonNode *recs = json_get(root, "recordings");
    if (!recs || recs->type != JSON_ARRAY) { json_free(root); return -1; }
    /* the recordings that match, best first (insertion sort of at most 100) */
    const JsonNode *order[100];
    double scores[100];
    int n = 0;
    for (const JsonNode *r = recs->child; r && n < 100; r = r->next) {
        char artist[COVERS_TEXT] = "";
        size_t o = 0;
        const JsonNode *credit = json_get(r, "artist-credit");
        for (const JsonNode *c = credit ? credit->child : NULL; c; c = c->next) {
            const char *name = json_get_str(c, "name"), *join = json_get_str(c, "joinphrase");
            o += (size_t)snprintf(artist + o, sizeof artist - o, "%s%s", name ? name : "", join ? join : "");
            if (o >= sizeof artist) { o = sizeof artist - 1; break; }
        }
        double score = covers_score(s, artist, json_get_str(r, "title"), json_num(json_get(r, "length"), 0) / 1000.0);
        if (score < 0) continue;
        int at = n++;
        while (at > 0 && scores[at - 1] > score) { order[at] = order[at - 1]; scores[at] = scores[at - 1]; at--; }
        order[at] = r;
        scores[at] = score;
    }
    int count = 0;
    for (int i = 0; i < n && count < max; i++) {
        const JsonNode *releases = json_get(order[i], "releases");
        for (const JsonNode *rel = releases ? releases->child : NULL; rel && count < max; rel = rel->next) {
            const char *id = json_get_str(json_get(rel, "release-group"), "id");
            if (!id || strlen(id) != 36) continue;
            bool dup = false;
            for (int j = 0; j < count; j++) dup |= !strcmp(ids[j], id);
            if (!dup) snprintf(ids[count++], 40, "%s", id);
        }
    }
    json_free(root);
    return count;
}

bool covers_is_picture(const void *data, size_t len) {
    const unsigned char *b = data;
    if (len >= 3 && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF) return true;
    return len >= 8 && !memcmp(b, "\x89PNG\r\n\x1a\n", 8);
}

/* ---- the cache ------------------------------------------------------------------------------------------------- */

static uint64_t fnv(const void *data, size_t n, uint64_t h) {
    const unsigned char *p = data;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}
#define FNV_START 0xCBF29CE484222325ull

uint64_t covers_song_hash(const CoverSong *s) {
    char a[COVERS_TEXT], t[COVERS_TEXT];
    normalised(s, a, t);
    uint64_t h = fnv(a, strlen(a), FNV_START);
    h = fnv("\x1f", 1, h);
    return fnv(t, strlen(t), h);
}

static uint64_t path_hash(const wchar_t *path) {
    size_t n = wcslen(path);
    wchar_t *low = malloc(sizeof(wchar_t) * (n + 1));
    if (!low) return 0;
    memcpy(low, path, sizeof(wchar_t) * (n + 1));
    plat_lower(low, (int)n);
    uint64_t h = fnv(low, sizeof(wchar_t) * n, FNV_START);
    free(low);
    return h;
}

/* The folder is found once for each process (the file list asks for it on each frame). */
static PlatLock folder_lock;
static wchar_t folder[PATH_CAP];

bool covers_folder(wchar_t *out, int cap) {
    plat_lock(&folder_lock);
    if (!folder[0]) {
        wchar_t base[PATH_CAP];
        int n = plat_env_get(L"CONQUEROR_STATE_DIR", base, PATH_CAP);
        if (n <= 0 || n >= PATH_CAP) {
            wchar_t *local = plat_known_folder(PLAT_FOLDER_LOCAL_APPDATA, 0);
            n = local ? swprintf(base, PATH_CAP, L"%ls\\Conqueror", local) : -1;
            free(local);
        }
        if (n > 0 && swprintf(folder, PATH_CAP, L"%ls\\covers", base) > 0) {
            if (plat_attrs(folder) == PLAT_ATTR_INVALID) plat_make_dirs(folder);
        } else {
            folder[0] = 0;
        }
    }
    int n = folder[0] ? swprintf(out, (size_t)cap, L"%ls", folder) : -1;
    plat_unlock(&folder_lock);
    return n > 0 && n < cap;
}

/* A file of the cache folder: "<prefix><hash><suffix>". */
static bool cache_file(wchar_t *out, int cap, const wchar_t *prefix, uint64_t hash, const wchar_t *suffix) {
    wchar_t dir[PATH_CAP];
    if (!covers_folder(dir, PATH_CAP)) return false;
    int n = swprintf(out, (size_t)cap, L"%ls\\%ls%016llx%ls", dir, prefix, (unsigned long long)hash, suffix);
    return n > 0 && n < cap;
}

static bool exists(const wchar_t *path) {
    uint32_t a = plat_attrs(path);
    return a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY);
}

/* A small text file into buf (NUL-terminated); false when it is not there. */
static bool read_small(const wchar_t *path, char *buf, size_t cap) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return false;
    uint32_t got = 0;
    bool ok = plat_file_read(f, buf, (uint32_t)(cap - 1), &got);
    plat_file_close(f);
    buf[ok ? got : 0] = 0;
    return ok;
}

/* Writes data to a temporary file next to path, then puts it in place, so that a reader never sees half a file. */
static bool write_file(const wchar_t *path, const void *data, size_t n) {
    wchar_t tmp[PATH_CAP];
    if (swprintf(tmp, PATH_CAP, L"%ls.%u.tmp", path, (unsigned)plat_process_id()) < 0) return false;
    PlatFile *f = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    if (!f) return false;
    bool ok = plat_file_write_all(f, data, n);
    plat_file_close(f);
    if (ok) ok = plat_move(tmp, path, PLAT_MOVE_REPLACE);
    if (!ok) plat_delete_file(tmp);
    return ok;
}

static PlatLock settings_lock;
static struct { bool known, on; uint64_t at; } settings;

static bool settings_path(wchar_t *out) {
    wchar_t dir[PATH_CAP];
    return covers_folder(dir, PATH_CAP) && swprintf(out, PATH_CAP, L"%ls\\settings.txt", dir) > 0;
}

bool covers_enabled(void) {
    plat_lock(&settings_lock);
    uint64_t now = plat_ticks_ms();
    if (!settings.known || now - settings.at > 1000) {   /* the other process can change it */
        wchar_t path[PATH_CAP];
        char text[256];
        settings.on = !(settings_path(path) && read_small(path, text, sizeof text) && strstr(text, "find=off"));
        settings.known = true;
        settings.at = now;
    }
    bool on = settings.on;
    plat_unlock(&settings_lock);
    return on;
}

void covers_set_enabled(bool on) {
    wchar_t path[PATH_CAP];
    if (!settings_path(path)) return;
    const char *text = on ? "find=on\n" : "find=off\n";
    write_file(path, text, strlen(text));
    plat_lock(&settings_lock);
    settings.known = true;
    settings.on = on;
    settings.at = plat_ticks_ms();
    plat_unlock(&settings_lock);
}

/* The song of a file, from its f- record, when its size and time are the same. */
static bool file_record(uint64_t ph, uint64_t size, uint64_t mtime, uint64_t *song) {
    wchar_t path[PATH_CAP];
    char text[128];
    if (!cache_file(path, PATH_CAP, L"f-", ph, L".txt") || !read_small(path, text, sizeof text)) return false;
    unsigned long long s = 0, m = 0, k = 0;
    if (sscanf(text, "%llu %llu %llx", &s, &m, &k) != 3) return false;
    if (s != size || m != mtime) return false;
    *song = k;
    return true;
}

static void write_file_record(uint64_t ph, uint64_t size, uint64_t mtime, uint64_t song) {
    wchar_t path[PATH_CAP];
    char text[128];
    if (!cache_file(path, PATH_CAP, L"f-", ph, L".txt")) return;
    int n = snprintf(text, sizeof text, "%llu %llu %016llx\n", (unsigned long long)size, (unsigned long long)mtime,
                     (unsigned long long)song);
    if (n > 0) write_file(path, text, (size_t)n);
}

#define MEMO 512
static PlatLock memo_lock;
static struct Memo { uint64_t ph, size, mtime, song, at; bool used, found; } memo[MEMO];

bool covers_cached(const wchar_t *path, uint64_t size, uint64_t mtime, wchar_t *picture, int cap) {
    uint64_t ph = path_hash(path), now = plat_ticks_ms();
    plat_lock(&memo_lock);
    struct Memo *m = &memo[ph % MEMO];
    bool fresh = m->used && m->ph == ph && m->size == size && m->mtime == mtime &&
                 now - m->at < (m->found ? 30000u : 3000u);   /* the player can add a cover at any time */
    if (!fresh) {
        uint64_t song = 0;
        wchar_t pic[PATH_CAP];
        bool found = file_record(ph, size, mtime, &song) && cache_file(pic, PATH_CAP, L"k-", song, L".jpg") &&
                     exists(pic);
        *m = (struct Memo){ ph, size, mtime, song, now, true, found };
    }
    bool found = m->found;
    uint64_t song = m->song;
    plat_unlock(&memo_lock);
    return found && cache_file(picture, cap, L"k-", song, L".jpg");
}

/* ---- the search ------------------------------------------------------------------------------------------------ */

static struct {
    PlatLock lock;
    PlatCond wake;
    PlatThread *thread;
    bool quit, pending;
    unsigned gen;                  /* of the newest request */
    wchar_t path[PATH_CAP];
    uint64_t size, mtime;
    CoverSong tags;
    bool have_tags;
    CoversState state;
    wchar_t picture[PATH_CAP];
    uint64_t mb_at;                /* the time of the last MusicBrainz request (one each second) */
} W;

static bool stale(unsigned gen) {
    plat_lock(&W.lock);
    bool s = W.quit || W.gen != gen;
    plat_unlock(&W.lock);
    return s;
}

/* 1: an answer with status 200; 0: the server answered "no" (404, 400); -1: no answer (offline, busy, an error). */
static int fetch(const char *url, size_t max, PlatHttpResult *res) {
    if (!plat_http_get(url, USER_AGENT, TIMEOUT_MS, max, res)) return -1;
    if (res->status == 503) {   /* MusicBrainz sheds load with 503 and "Retry-After: 1": one more try */
        free(res->body);
        plat_sleep(1500);
        if (!plat_http_get(url, USER_AGENT, TIMEOUT_MS, max, res)) return -1;
    }
    if (res->status == 200) return 1;
    free(res->body);
    res->body = NULL;
    return res->status == 404 || res->status == 400 ? 0 : -1;
}

/* Downloads a picture into the cache as the picture of the song. 1 saved, 0 no picture there, -1 no answer. */
static int save_picture(const char *url, uint64_t song) {
    PlatHttpResult res;
    int r = fetch(url, PICTURE_MAX, &res);
    if (r <= 0) return r;
    int ok = 0;
    wchar_t path[PATH_CAP];
    if (res.size >= PICTURE_MIN && covers_is_picture(res.body, res.size) && cache_file(path, PATH_CAP, L"k-", song, L".jpg"))
        ok = write_file(path, res.body, res.size) ? 1 : -1;
    free(res.body);
    return ok;
}

typedef enum { KEY_FOUND, KEY_NOT_FOUND, KEY_OFFLINE, KEY_STOPPED } KeyResult;

static KeyResult search_song(const CoverSong *s, unsigned gen) {
    uint64_t song = covers_song_hash(s);
    wchar_t path[PATH_CAP];
    if (cache_file(path, PATH_CAP, L"k-", song, L".jpg") && exists(path)) return KEY_FOUND;
    char text[64];
    if (cache_file(path, PATH_CAP, L"n-", song, L".txt") && read_small(path, text, sizeof text)) {
        unsigned long long at = strtoull(text, NULL, 10);
        if (at && plat_time_now() - at < NOT_FOUND_FOR) return KEY_NOT_FOUND;
    }

    bool answered = false, failed = false;
    char url[2048], pic[2048];
    for (int source = 0; source < 3; source++) {
        if (stale(gen)) return KEY_STOPPED;
        bool made = source == 0 ? covers_url_itunes(s, url, sizeof url)
                  : source == 1 ? covers_url_deezer(s, url, sizeof url) : covers_url_musicbrainz(s, url, sizeof url);
        if (!made) continue;
        if (source == 2) {   /* MusicBrainz: one request each second */
            uint64_t since = plat_ticks_ms() - W.mb_at;
            if (W.mb_at && since < 1100) plat_sleep((uint32_t)(1100 - since));
            W.mb_at = plat_ticks_ms();
        }
        PlatHttpResult res;
        int r = fetch(url, ANSWER_MAX, &res);
        if (r < 0) { failed = true; continue; }
        if (r == 0) { answered = true; continue; }
        int got;
        if (source < 2) {
            got = source == 0 ? covers_pick_itunes(res.body, res.size, s, pic, sizeof pic)
                              : covers_pick_deezer(res.body, res.size, s, pic, sizeof pic);
            /* Deezer gives an empty list for every search where it is not open (India): that says nothing */
            bool empty = source == 1 && got == 0 && strstr(res.body, "\"data\":[]");
            free(res.body);
            if (got < 0) { failed = true; continue; }
            if (empty) continue;
            answered = true;
            if (got) {
                int saved = save_picture(pic, song);
                if (saved > 0) return KEY_FOUND;
                if (saved < 0) failed = true;
            }
        } else {
            char ids[3][40];
            got = covers_pick_musicbrainz(res.body, res.size, s, ids, 3);
            free(res.body);
            if (got < 0) { failed = true; continue; }
            answered = true;
            for (int i = 0; i < got; i++) {
                if (stale(gen)) return KEY_STOPPED;
                snprintf(pic, sizeof pic, "https://coverartarchive.org/release-group/%s/front-1200", ids[i]);
                int saved = save_picture(pic, song);
                if (saved > 0) return KEY_FOUND;
                if (saved < 0) failed = true;
            }
        }
    }
    if (answered && !failed && cache_file(path, PATH_CAP, L"n-", song, L".txt")) {
        int n = snprintf(text, sizeof text, "%llu\n", (unsigned long long)plat_time_now());
        if (n > 0) write_file(path, text, (size_t)n);
    }
    return answered ? KEY_NOT_FOUND : KEY_OFFLINE;
}

static CoversState search(const wchar_t *file, uint64_t size, uint64_t mtime, const CoverSong *tags, unsigned gen,
                          wchar_t *picture) {
    uint64_t ph = path_hash(file), song = 0;
    if (file_record(ph, size, mtime, &song) && cache_file(picture, PATH_CAP, L"k-", song, L".jpg") && exists(picture))
        return COVERS_FOUND;

    CoverSong keys[2];
    int nkeys = 0;
    if (tags && tags->title[0]) keys[nkeys++] = *tags;
    char name[PATH_CAP * 3];
    plat_utf16_to_utf8(file, -1, name, sizeof name);
    CoverSong from_name;
    if (covers_song_from_name(name, &from_name)) {
        from_name.duration = tags ? tags->duration : 0;
        if (!nkeys || covers_song_hash(&from_name) != covers_song_hash(&keys[0])) keys[nkeys++] = from_name;
    }

    bool not_found = false;
    for (int i = 0; i < nkeys; i++) {
        KeyResult r = search_song(&keys[i], gen);
        if (r == KEY_STOPPED) return COVERS_BUSY;
        if (r == KEY_FOUND) {
            song = covers_song_hash(&keys[i]);
            write_file_record(ph, size, mtime, song);
            return cache_file(picture, PATH_CAP, L"k-", song, L".jpg") ? COVERS_FOUND : COVERS_NOT_FOUND;
        }
        if (r == KEY_NOT_FOUND) not_found = true;
    }
    return not_found || !nkeys ? COVERS_NOT_FOUND : COVERS_OFFLINE;
}

static unsigned worker(void *arg) {
    (void)arg;
    wchar_t *path = malloc(sizeof(wchar_t) * PATH_CAP), *picture = malloc(sizeof(wchar_t) * PATH_CAP);
    if (!path || !picture) { free(path); free(picture); return 1; }
    plat_lock(&W.lock);
    for (;;) {
        while (!W.pending && !W.quit) plat_cond_wait(&W.wake, &W.lock, PLAT_FOREVER);
        if (W.quit) break;
        W.pending = false;
        unsigned gen = W.gen;
        wcscpy(path, W.path);
        uint64_t size = W.size, mtime = W.mtime;
        CoverSong tags = W.tags;
        bool have_tags = W.have_tags;
        plat_unlock(&W.lock);

        picture[0] = 0;
        CoversState st = search(path, size, mtime, have_tags ? &tags : NULL, gen, picture);

        plat_lock(&W.lock);
        if (W.gen == gen && st != COVERS_BUSY) {
            W.state = st;
            wcscpy(W.picture, st == COVERS_FOUND ? picture : L"");
        }
    }
    plat_unlock(&W.lock);
    free(path);
    free(picture);
    return 0;
}

void covers_start(const wchar_t *path, uint64_t size, uint64_t mtime, const CoverSong *tags) {
    plat_lock(&W.lock);
    if (!W.thread && !W.quit) W.thread = plat_thread_start(worker, NULL);
    W.gen++;
    W.pending = true;
    swprintf(W.path, PATH_CAP, L"%ls", path);
    W.size = size;
    W.mtime = mtime;
    W.have_tags = tags != NULL;
    if (tags) W.tags = *tags;
    W.state = W.thread ? COVERS_BUSY : COVERS_OFFLINE;
    W.picture[0] = 0;
    plat_cond_wake(&W.wake);
    plat_unlock(&W.lock);
}

CoversState covers_poll(wchar_t *picture, int cap) {
    plat_lock(&W.lock);
    CoversState st = W.state;
    if (picture && cap > 0) swprintf(picture, (size_t)cap, L"%ls", W.picture);
    plat_unlock(&W.lock);
    return st;
}

void covers_shutdown(void) {
    plat_lock(&W.lock);
    W.quit = true;
    plat_cond_wake(&W.wake);
    PlatThread *t = W.thread;
    W.thread = NULL;
    plat_unlock(&W.lock);
    if (t) {
        plat_thread_join(t, 200);   /* a request that runs ends with the process */
        plat_thread_free(t);
    }
}
