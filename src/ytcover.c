/* ytcover.c: see ytcover.h. */
#include "ytcover.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "covers_int.h"
#include "json.h"
#include "runout.h"
#include "toolfind.h"
#include "webget.h"
#include "plat/plat_base.h"
#include "plat/plat_file.h"
#include "plat/plat_proc.h"
#include "plat/plat_quick.h"
#include "plat/plat_sync.h"
#include "plat/plat_text.h"
#include "plat/plat_time.h"

#define SLACK 5.0                                        /* seconds between the song and the upload */
#define SECOND 10000000ull                               /* in FILETIME units */
#define DAY (24 * 3600 * SECOND)
#define NONE_FOR (30 * DAY)
#define PAUSE_FOR (6 * 3600 * SECOND)
#define CALLS_A_DAY 600
#define GAP_MS 4000
#define CALL_MS 30000
#define ANSWER_MAX (8u << 20)

/* ---- the ID ---- */

static bool id_char(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; }

/* An ID is a number of 64 bits, so its last character has 2 bits that are always 0. Most words of 11 letters fail here. */
static bool take_id(const char *s, char id[YT_ID]) {
    for (int i = 0; i < 11; i++) if (!id_char(s[i])) return false;
    if (!strchr("AEIMQUYcgkosw048", s[10])) return false;
    memcpy(id, s, 11);
    id[11] = 0;
    return true;
}

bool ytcover_id(const char *name, char id[YT_ID]) {
    const char *end = strrchr(name, '.');
    if (!end || strchr(end, ']')) end = name + strlen(name);   /* a name without an extension */
    id[0] = 0;
    return end - name >= 13 && end[-1] == ']' && end[-13] == '[' && take_id(end - 12, id);
}

bool ytcover_id_link(const char *text, char id[YT_ID]) {
    static const char *const marks[] = { "youtube.com/watch?v=", "youtube.com/shorts/", "youtu.be/" };
    id[0] = 0;
    for (int i = 0; i < 3; i++) {
        const char *at = strstr(text, marks[i]);
        if (at && take_id(at + strlen(marks[i]), id) && !id_char(at[strlen(marks[i]) + 11])) return true;
    }
    return false;
}

/* ---- the match ---- */

bool ytcover_length(double song, double upload) { return song > 0 && upload > 0 && fabs(song - upload) <= SLACK; }

/* The words of one name are in the other one, side by side. */
static bool words_in(const char *a, const char *b) {
    char x[COVERS_TEXT + 3], y[COVERS_TEXT + 3];
    if (!a[0] || !b[0]) return false;
    snprintf(x, sizeof x, " %s ", a);
    snprintf(y, sizeof y, " %s ", b);
    return strstr(x, y) || strstr(y, x);
}

/* The rest of a title that names the same recording: "2011 remaster", "album version". */
static bool same_recording(const char *rest) {
    static const char *const words[] = { "remaster", "remastered", "version", "single", "album", "mono", "stereo", "original", "digital" };
    while (*rest) {
        size_t n = strcspn(rest, " ");
        bool ok = n == 0;
        for (size_t i = 0; !ok && i < sizeof words / sizeof *words; i++) ok = strlen(words[i]) == n && !strncmp(rest, words[i], n);
        if (!ok && strspn(rest, "0123456789") < n) return false;
        rest += n + (rest[n] == ' ');
    }
    return true;
}

/* 2 for the same title, 1 for the same title with a note about the recording, 0 for a different one. */
static int same_title(const char *a, const char *b) {
    char x[COVERS_TEXT], y[COVERS_TEXT];
    if (covers_version(a) != covers_version(b)) return 0;
    covers_clean(a, x, sizeof x);
    covers_clean(b, y, sizeof y);
    if (!x[0] || !y[0]) return 0;
    if (!strcmp(x, y)) return 2;
    const char *s = strlen(x) < strlen(y) ? x : y, *l = s == x ? y : x;
    size_t n = strlen(s);
    return !strncmp(s, l, n) && l[n] == ' ' && same_recording(l + n + 1) ? 1 : 0;
}

bool ytcover_search(const CoverSong *s, char *url, size_t cap) {
    char artist[COVERS_TEXT], title[COVERS_TEXT], term[COVERS_TEXT * 2 + 2], enc[COVERS_TEXT * 6 + 8];
    if (s->loose || s->duration <= 0) return false;
    covers_clean(s->artist, artist, sizeof artist);
    if (covers_clean(s->title, title, sizeof title) || !artist[0] || !title[0]) return false;
    if (covers_version(s->title)) covers_plain(s->title, title, sizeof title);   /* "live" is in brackets, and the search needs it */
    snprintf(term, sizeof term, "%s %s", artist, title);
    web_encode(term, enc, sizeof enc);
    int n = snprintf(url, cap, "https://music.youtube.com/search?q=%s#songs", enc);
    return n > 0 && (size_t)n < cap;
}

int ytcover_pick(const char *json, size_t len, const CoverSong *s, char ids[][YT_ID], int max) {
    JsonNode *root = json_parse(json, len);
    const JsonNode *entries = json_get(root, "entries");
    int n = entries && entries->type == JSON_ARRAY ? 0 : -1;
    for (int want = 2; n >= 0 && want; want--)
        for (const JsonNode *e = entries->child; e && n < max; e = e->next) {
            const char *id = json_get_str(e, "id"), *title = json_get_str(e, "title");
            if (id && title && strlen(id) == 11 && same_title(s->title, title) == want && take_id(id, ids[n])) n++;
        }
    json_free(root);
    return n;
}

/* A text on one line. */
static void line(char *out, size_t cap, const char *in) {
    size_t n = 0;
    for (; in && *in && n + 1 < cap; in++) out[n++] = (unsigned char)*in < ' ' ? ' ' : *in;
    while (n && ((unsigned char)out[n - 1] & 0xC0) == 0x80 && in && *in) n--;   /* no half of a character at the end */
    if (in && *in && n && (unsigned char)out[n - 1] >= 0xC0) n--;
    out[n] = 0;
}

void ytcover_channel(char *name) {
    static const char *const ends[] = { " - Topic", "VEVO", " Official" };
    for (int i = 0; i < 3; i++) {
        size_t n = strlen(name), m = strlen(ends[i]);
        if (n > m && !strcmp(name + n - m, ends[i])) name[n - m] = 0;
    }
}

bool ytcover_names(const YtFacts *f, char artist[COVERS_TEXT], char title[COVERS_TEXT]) {
    if (f->album) {
        snprintf(title, COVERS_TEXT, "%s", f->track);
        snprintf(artist, COVERS_TEXT, "%s", f->artist);
        return true;
    }
    char name[COVERS_TEXT + 4], clean[COVERS_TEXT];
    CoverSong s;
    snprintf(name, sizeof name, "%s.x", f->title);                 /* the name of a file has an end */
    for (char *c = name; *c; c++) if (plat_is_sep(*c)) *c = ' ';
    if (!covers_song_from_name(name, &s)) return false;
    if (!s.artist[0]) {
        snprintf(s.artist, sizeof s.artist, "%s", f->channel);
        ytcover_channel(s.artist);
    }
    covers_clean(s.title, clean, sizeof clean);
    snprintf(title, COVERS_TEXT, "%s", covers_version(s.title) ? s.title : clean);   /* "live" can be in brackets */
    snprintf(artist, COVERS_TEXT, "%s", s.artist);
    return true;
}

/* The subtitles of a person in the language of the song. A translation is not what is sung. Without a language, only a single one counts. */
static void pick_words(const JsonNode *root, char out[24]) {
    const JsonNode *all = json_get(root, "subtitles");
    const char *lang = json_get_str(root, "language"), *only = NULL, *same = NULL;
    size_t len = lang ? strcspn(lang, "-") : 0;
    int n = 0;
    for (const JsonNode *c = all && all->type == JSON_OBJECT ? all->child : NULL; c; c = c->next) {
        const char *k = c->key;
        if (!k || !k[0] || k[0] == '-' || strlen(k) > 23 || !strcmp(k, "live_chat") || strspn(k, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != strlen(k)) continue;
        n++;
        only = k;
        if (len && strcspn(k, "-") == len && !strncmp(k, lang, len) && (!same || !strcmp(k, lang))) same = k;
    }
    snprintf(out, 24, "%s", same ? same : n == 1 && !len ? only : "-");
}

bool ytcover_read(const char *json, size_t len, YtFacts *f) {
    *f = (YtFacts){ 0 };
    JsonNode *root = json_parse(json, len);
    const char *id = json_get_str(root, "id"), *about = json_get_str(root, "description");
    bool ok = id && strlen(id) == 11 && take_id(id, f->id);
    if (ok) {
        f->length = json_get_num(root, "duration", 0);
        f->year = (int)json_get_num(root, "release_year", 0);
        line(f->title, sizeof f->title, json_get_str(root, "title"));
        line(f->channel, sizeof f->channel, json_get_str(root, "channel"));
        line(f->artist, sizeof f->artist, json_get_str(root, "artist"));
        line(f->track, sizeof f->track, json_get_str(root, "track"));
        line(f->release, sizeof f->release, json_get_str(root, "album"));
        f->album = about && !strncmp(about, "Provided to YouTube by", 22) && f->artist[0] && f->track[0];
        pick_words(root, f->words);
        const JsonNode *list = json_get(root, "thumbnails");
        double best = 0;
        for (const JsonNode *t = list ? list->child : NULL; t; t = t->next) {
            const char *url = json_get_str(t, "url"), *jpg = url ? strstr(url, ".jpg") : NULL;
            double h = json_get_num(t, "height", 0);   /* a size without a height is a guess: the file can be missing */
            if (!jpg || (jpg[4] && jpg[4] != '?') || strncmp(url, "https://i.ytimg.com/", 20) || strlen(url) >= sizeof f->picture || h < best || h <= 0) continue;
            best = h;
            snprintf(f->picture, sizeof f->picture, "%s", url);
        }
    }
    json_free(root);
    return ok;
}

bool ytcover_proof(const CoverSong *s, const YtFacts *f) {
    char a[COVERS_TEXT], b[COVERS_TEXT];
    if (!f->album || !ytcover_length(s->duration, f->length) || !same_title(s->title, f->track)) return false;
    covers_clean(s->artist, a, sizeof a);
    covers_normalise(f->artist, b, sizeof b);
    if (!words_in(a, b)) return false;
    covers_normalise(s->album, a, sizeof a);
    covers_normalise(f->release, b, sizeof b);
    return !a[0] || !strcmp(a, b);
}

/* ---- the square ---- */

/* The part x0..x1, y0..y1 has one colour: the deviation of each channel is below limit. */
static bool flat(const unsigned char *px, int w, int x0, int y0, int x1, int y1, double limit) {
    double sum[3] = { 0 }, square[3] = { 0 }, n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++, n++) {
            const unsigned char *p = px + ((size_t)y * (size_t)w + (size_t)x) * 4;
            for (int c = 0; c < 3; c++) { sum[c] += p[c]; square[c] += (double)p[c] * p[c]; }
        }
    for (int c = 0; n && c < 3; c++) if (square[c] / n - sum[c] / n * (sum[c] / n) >= limit * limit) return false;
    return n > 0;
}

YtSquare ytcover_square(const unsigned char *px, int w, int h, int *x, int *y, int *side) {
    if (w < 120 || h < 120) return YT_NO_SQUARE;
    int s = w < h ? w : h, top = 0, room = h;
    YtSquare kind = YT_CENTRE;
    double shape = (double)w / h;
    if (fabs(shape - 1) <= 0.02) kind = YT_COVER;
    else if (shape >= 1.7 && shape <= 1.8 && h >= 480) {
        int bar = (w - h) / 2;
        if (flat(px, w, 0, 0, bar - 3, h, 6) && flat(px, w, w - bar + 3, 0, w, h, 6)) kind = YT_COVER;
    } else if (shape >= 1.3 && shape <= 1.36) {   /* the picture of a wide video, with a bar above and below it */
        int bar = h / 8;
        if (flat(px, w, 0, 0, w, bar - 3, 6) && flat(px, w, 0, h - bar + 3, w, h, 6)) { top = bar; room = h - bar * 2; s = room; }
    }
    *side = s;
    *x = (w - s) / 2;
    *y = top + (room - s) / 2;
    return flat(px, w, *x, *y, *x + s, *y + s, 4) ? YT_NO_SQUARE : kind;
}

/* ---- the records ---- */

static uint64_t id_hash(const char *id) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (const char *p = "youtube\x1f"; *p; p++) h = (h ^ (unsigned char)*p) * 0x100000001B3ull;
    for (; *id; id++) h = (h ^ (unsigned char)*id) * 0x100000001B3ull;
    return h;
}

/* The sources of the covers that the queue showed: the window asks for them in each frame. */
#define KNOWN 1024
static PlatLock known_lock;
static struct { uint64_t hash; CoversSource source; } known[KNOWN];

static void remember(uint64_t hash, CoversSource source) {
    plat_lock(&known_lock);
    known[hash % KNOWN].hash = hash;
    known[hash % KNOWN].source = source;
    plat_unlock(&known_lock);
}

/* One word and what follows it: "album dQw4w9WgXcQ". */
static bool read_record(uint64_t hash, char word[16], char value[32]) {
    wchar_t path[COVERS_PATH];
    char text[64];
    word[0] = value[0] = 0;
    return covers_file(path, COVERS_PATH, L"y-", hash, L".txt") && covers_read_small(path, text, sizeof text) && sscanf(text, "%15s %31s", word, value) == 2;
}

static void write_record(uint64_t hash, const char *word, const char *value) {
    wchar_t path[COVERS_PATH];
    char text[64];
    int n = snprintf(text, sizeof text, "%s %s\n", word, value);
    if (covers_file(path, COVERS_PATH, L"y-", hash, L".txt")) covers_write_file(path, text, (size_t)n);
    remember(hash, !strcmp(word, "album") ? COVERS_FROM_YOUTUBE : !strcmp(word, "video") ? COVERS_FROM_VIDEO : COVERS_FROM_DATABASE);
}

CoversSource ytcover_source(uint64_t hash) {
    plat_lock(&known_lock);
    bool have = known[hash % KNOWN].hash == hash;
    CoversSource s = known[hash % KNOWN].source;
    plat_unlock(&known_lock);
    if (have) return s;
    char word[16], value[32];
    read_record(hash, word, value);
    s = !strcmp(word, "album") ? COVERS_FROM_YOUTUBE : !strcmp(word, "video") ? COVERS_FROM_VIDEO : COVERS_FROM_DATABASE;
    remember(hash, s);
    return s;
}

bool ytcover_reject(uint64_t hash) {
    char word[16], value[32];
    wchar_t path[COVERS_PATH];
    if (!read_record(hash, word, value) || (strcmp(word, "album") && strcmp(word, "video"))) return false;
    write_record(hash, "wrong", value);
    if (covers_file(path, COVERS_PATH, L"k-", hash, L".jpg")) plat_delete_file(path);
    return true;
}

void ytcover_forget(uint64_t hash) {
    char word[16], value[32];
    wchar_t path[COVERS_PATH];
    if (read_record(hash, word, value) && strcmp(word, "wrong") && covers_file(path, COVERS_PATH, L"y-", hash, L".txt")) plat_delete_file(path);
    remember(hash, COVERS_FROM_DATABASE);
}

static bool young(const char *time, uint64_t life) {
    uint64_t at = strtoull(time, NULL, 10), now = plat_time_now();
    return at && at <= now && now - at < life;
}

/* The data of an upload. 1: there, 0: YouTube has no such upload, -1: not known. */
static int read_facts(const char *id, YtFacts *f) {
    wchar_t path[COVERS_PATH];
    char *text = malloc(4096), *s = text;
    int found = -1;
    *f = (YtFacts){ 0 };
    if (text && covers_file(path, COVERS_PATH, L"i-", id_hash(id), L".txt") && covers_read_small(path, text, 4096))
        for (char *end; *s; s = end) {
            end = s + strcspn(s, "\n");
            if (*end) *end++ = 0;
            char *v = strchr(s, ' ');
            if (!v) continue;
            *v++ = 0;
            if (!strcmp(s, "id")) { if (strcmp(v, id)) { found = -1; break; } snprintf(f->id, sizeof f->id, "%s", v); }
            else if (!strcmp(s, "ok")) found = 1;
            else if (!strcmp(s, "none")) found = young(v, NONE_FOR) ? 0 : -1;
            else if (!strcmp(s, "length")) f->length = atof(v);
            else if (!strcmp(s, "year")) f->year = atoi(v);
            else if (!strcmp(s, "track-of-album")) f->album = v[0] == '1';
            else if (!strcmp(s, "title")) snprintf(f->title, sizeof f->title, "%s", v);
            else if (!strcmp(s, "channel")) snprintf(f->channel, sizeof f->channel, "%s", v);
            else if (!strcmp(s, "artist")) snprintf(f->artist, sizeof f->artist, "%s", v);
            else if (!strcmp(s, "track")) snprintf(f->track, sizeof f->track, "%s", v);
            else if (!strcmp(s, "album")) snprintf(f->release, sizeof f->release, "%s", v);
            else if (!strcmp(s, "picture")) snprintf(f->picture, sizeof f->picture, "%s", v);
            else if (!strcmp(s, "words")) snprintf(f->words, sizeof f->words, "%s", v);
        }
    free(text);
    return f->id[0] ? found : -1;
}

static void write_facts(const char *id, const YtFacts *f) {
    wchar_t path[COVERS_PATH];
    char *text = malloc(4096);
    int n = 0;
    if (text && f)
        n = snprintf(text, 4096, "id %s\nok 1\nlength %.0f\nyear %d\ntrack-of-album %d\ntitle %s\nchannel %s\nartist %s\ntrack %s\nalbum %s\npicture %s\nwords %s\n", id, f->length, f->year,
                     f->album, f->title, f->channel, f->artist, f->track, f->release, f->picture, f->words);
    else if (text) n = snprintf(text, 4096, "id %s\nnone %llu\n", id, (unsigned long long)plat_time_now());
    if (n > 0 && n < 4096 && covers_file(path, COVERS_PATH, L"i-", id_hash(id), L".txt")) covers_write_file(path, text, (size_t)n);
    free(text);
}

/* ---- the calls of yt-dlp ---- */

static PlatLock call_lock;
static bool call_busy;
static uint64_t call_next;

static bool own_file(const wchar_t *name, wchar_t *out) {
    wchar_t dir[COVERS_PATH];
    return covers_folder(dir, COVERS_PATH) && swprintf(out, COVERS_PATH, L"%ls" PLAT_SEPW L"%ls", dir, name) > 0;
}

static bool paused(void) {
    wchar_t path[COVERS_PATH];
    char text[64];
    return own_file(L"y-pause.txt", path) && covers_read_small(path, text, sizeof text) && young(text, PAUSE_FOR);
}

static void pause_now(void) {
    wchar_t path[COVERS_PATH];
    char text[64];
    int n = snprintf(text, sizeof text, "%llu\n", (unsigned long long)plat_time_now());
    if (own_file(L"y-pause.txt", path)) covers_write_file(path, text, (size_t)n);
}

/* One more call today. False at the limit. */
static bool spend(void) {
    wchar_t path[COVERS_PATH];
    char text[64] = "";
    unsigned long long today = plat_time_now() / DAY, day = 0;
    int calls = 0;
    if (!own_file(L"y-budget.txt", path)) return false;
    if (covers_read_small(path, text, sizeof text) && (sscanf(text, "%llu %d", &day, &calls) != 2 || day != today)) calls = 0;
    if (calls >= CALLS_A_DAY) return false;
    int n = snprintf(text, sizeof text, "%llu %d\n", today, calls + 1);
    return covers_write_file(path, text, (size_t)n);
}

/* One call at a time, also for the song details. False when stop said so. */
static bool begin_call(bool (*stop)(void *), void *ctx) {
    for (;;) {
        plat_lock(&call_lock);
        bool mine = !call_busy && plat_ticks_ms() >= call_next;
        if (mine) call_busy = true;
        plat_unlock(&call_lock);
        if (mine) return true;
        if (stop && stop(ctx)) return false;
        plat_sleep(50);
    }
}

static void end_call(void) {
    plat_lock(&call_lock);
    call_busy = false;
    call_next = plat_ticks_ms() + (plat_test_run() ? 0 : GAP_MS);
    plat_unlock(&call_lock);
}

static bool find_tool(wchar_t *out) { return tool_find(L"yt-dlp", L"CONQUEROR_YTDLP", out, COVERS_PATH); }
bool ytcover_ready(void) { wchar_t exe[COVERS_PATH]; return find_tool(exe); }

typedef struct Words { const wchar_t *lang, *to; } Words;   /* the subtitles to write, and the template of their file */

/* The JSON of one address, for free(). With words, YT_FOUND only tells that yt-dlp had no error. Call it between begin_call and end_call. */
static YtAnswer call(const char *url, bool list, const Words *words, char **json, size_t *len, bool (*stop)(void *), void *ctx) {
    wchar_t exe[COVERS_PATH], *wide = malloc(sizeof *wide * COVERS_PATH);
    *json = NULL;
    if (!wide || paused() || !find_tool(exe) || plat_utf8_to_utf16(url, -1, wide, COVERS_PATH) <= 0 || !spend()) { free(wide); return YT_LATER; }
    const wchar_t *args[28];
    int n = 0;
    args[n++] = exe;
    args[n++] = L"--ignore-config";       /* no file of the user, so no cookies */
    args[n++] = L"--no-cache-dir";
    args[n++] = L"--no-warnings";
    if (list) { args[n++] = L"--flat-playlist"; args[n++] = L"--playlist-items"; args[n++] = L"1-8"; }
    else { args[n++] = L"--skip-download"; args[n++] = L"--ignore-no-formats-error"; args[n++] = L"--no-playlist"; }
    if (words) {   /* never --write-auto-subs: a program made those */
        args[n++] = L"--quiet";
        args[n++] = L"--write-subs";
        args[n++] = L"--sub-langs";
        args[n++] = words->lang;
        args[n++] = L"--sub-format";
        args[n++] = L"vtt";
        args[n++] = L"-o";
        args[n++] = words->to;
    } else args[n++] = L"-J";
    args[n++] = L"--encoding";
    args[n++] = L"utf-8";
    args[n++] = L"--socket-timeout";
    args[n++] = L"15";
    args[n++] = L"--";
    args[n++] = wide;
    RunOut out;
    RunEnd end = run_output(args, n, ANSWER_MAX, CALL_MS, stop, ctx, &out);
    free(wide);
    const char *e = out.errors;
    YtAnswer a = YT_LATER;
    if (end == RUN_STOPPED) a = YT_STOPPED;
    else if (end != RUN_ENDED) a = YT_LATER;
    else if (!out.code && (words || (out.size && out.text[0] == '{'))) a = YT_FOUND;
    else if (!out.code || out.code == 2 || strstr(e, "not a bot") || strstr(e, "HTTP Error 429") || strstr(e, "HTTP Error 403")) pause_now();   /* 2: an old yt-dlp */
    else if (strstr(e, "unavailable") || strstr(e, "not available") || strstr(e, "Private video") || strstr(e, "removed") || strstr(e, "confirm your age") ||
             strstr(e, "members-only") || strstr(e, "Incomplete YouTube ID") || strstr(e, "is not a valid URL")) a = YT_NONE;
    if (a == YT_FOUND) { *json = out.text; *len = out.size; }
    else free(out.text);
    return a;
}

/* words: data without the languages of the subtitles are too old. */
static int kept_facts(const char *id, YtFacts *out, bool words) {
    int have = read_facts(id, out);
    return have > 0 && words && !out->words[0] ? -1 : have;
}

static YtAnswer facts(const char *id, YtFacts *out, bool words, bool (*stop)(void *), void *ctx) {
    int have = kept_facts(id, out, words);
    if (have >= 0) return have ? YT_FOUND : YT_NONE;
    if (paused() || !ytcover_ready()) return YT_LATER;
    if (!begin_call(stop, ctx)) return YT_STOPPED;
    have = kept_facts(id, out, words);   /* the other worker asked for it while this one waited */
    YtAnswer a = have > 0 ? YT_FOUND : YT_NONE;
    if (have < 0) {
        char url[64], *json;
        size_t len = 0;
        snprintf(url, sizeof url, "https://www.youtube.com/watch?v=%s", id);
        a = call(url, false, NULL, &json, &len, stop, ctx);
        if (a == YT_FOUND && !ytcover_read(json, len, out)) { pause_now(); a = YT_LATER; }
        if (a == YT_FOUND || a == YT_NONE) write_facts(id, a == YT_FOUND ? out : NULL);
        free(json);
    }
    end_call();
    return a;
}

YtAnswer ytcover_facts(const char *id, YtFacts *out, bool (*stop)(void *), void *ctx) { return facts(id, out, false, stop, ctx); }

YtAnswer ytcover_words(const char *id, const wchar_t *folder, char **vtt, bool (*stop)(void *), void *ctx) {
    enum { ROOM = 1 << 18 };
    YtFacts f;
    *vtt = NULL;
    YtAnswer a = facts(id, &f, true, stop, ctx);
    if (a != YT_FOUND || !strcmp(f.words, "-")) return a == YT_FOUND ? YT_NONE : a;
    wchar_t to[COVERS_PATH], form[COVERS_PATH * 2], file[COVERS_PATH + 40], lang[24];
    int n = swprintf(to, COVERS_PATH, L"%ls" PLAT_SEPW L"words-%016llx.%u", folder, (unsigned long long)id_hash(id), (unsigned)plat_process_id()), k = 0;
    if (n <= 0 || plat_utf8_to_utf16(f.words, -1, lang, 24) <= 0) return YT_LATER;
    for (const wchar_t *c = to; *c; c++) {   /* "%" has a meaning in a template of yt-dlp */
        if (*c == '%') form[k++] = *c;
        form[k++] = *c;
    }
    form[k] = 0;
    swprintf(file, COVERS_PATH + 40, L"%ls.%ls.vtt", to, lang);
    if (paused() || !ytcover_ready()) return YT_LATER;
    if (!begin_call(stop, ctx)) return YT_STOPPED;
    char url[64], *none = NULL, *text = malloc(ROOM);
    size_t len = 0;
    snprintf(url, sizeof url, "https://www.youtube.com/watch?v=%s", id);
    a = text ? call(url, false, &(Words){ lang, form }, &none, &len, stop, ctx) : YT_LATER;
    end_call();
    if (a == YT_FOUND) {
        free(none);
        if (covers_read_small(file, text, ROOM)) { *vtt = text; text = NULL; }
        else a = YT_NONE;
    }
    plat_delete_file(file);
    free(text);
    return a;
}

/* ---- the picture ---- */

/* The square of a thumbnail becomes k-<hash>.jpg. any: the centre of a video picture is good too. */
static YtAnswer save_square(const YtFacts *f, uint64_t hash, bool any, YtSquare *kind, bool (*stop)(void *), void *ctx) {
    char spare[80];
    snprintf(spare, sizeof spare, "https://i.ytimg.com/vi/%s/hqdefault.jpg", f->id);
    PlatHttpResult res = { 0 };
    WebAnswer w = f->picture[0] ? web_get(f->picture, COVERS_PICTURE_MAX, stop, ctx, &res) : WEB_NO;
    if (w == WEB_NO && any) w = web_get(spare, COVERS_PICTURE_MAX, stop, ctx, &res);
    if (w != WEB_OK) return stop && stop(ctx) ? YT_STOPPED : w == WEB_NO ? YT_NONE : YT_LATER;
    wchar_t raw[COVERS_PATH], cut[COVERS_PATH], to[COVERS_PATH], end[32];
    swprintf(end, 32, L".%u.tmp.jpg", (unsigned)plat_process_id());
    YtAnswer a = YT_NONE;
    if (res.size >= COVERS_PICTURE_MIN && covers_is_picture(res.body, res.size) && covers_file(raw, COVERS_PATH, L"y-raw-", hash, end) &&
        covers_file(cut, COVERS_PATH, L"y-cut-", hash, end) && covers_file(to, COVERS_PATH, L"k-", hash, L".jpg") && covers_write_file(raw, res.body, res.size)) {
        bool com = plat_thread_os_begin(PLAT_APARTMENT_UI);   /* false: this thread has it already */
        int width = 0, height = 0, x = 0, y = 0, side = 0;
        unsigned char *px = plat_image_pixels(raw, &width, &height);
        *kind = px ? ytcover_square(px, width, height, &x, &y, &side) : YT_NO_SQUARE;
        free(px);
        if (*kind == YT_COVER || (*kind == YT_CENTRE && any)) {
            plat_delete_file(cut);
            if (plat_image_crop(raw, cut, x, y, side, side < COVERS_SIDE ? side : COVERS_SIDE, 90) && plat_move(cut, to, PLAT_MOVE_REPLACE)) a = YT_FOUND;
            else { plat_delete_file(cut); a = YT_LATER; }
        }
        if (com) plat_thread_os_end();
        plat_delete_file(raw);
    }
    free(res.body);
    return a;
}

/* What is known about a cover of YouTube: YT_FOUND, YT_NONE, or YT_LATER when it must be asked. */
static YtAnswer known_cover(uint64_t hash, bool *wrong) {
    char word[16], value[32];
    wchar_t path[COVERS_PATH];
    *wrong = false;
    if (!read_record(hash, word, value)) return YT_LATER;
    if (!strcmp(word, "wrong")) { *wrong = true; return YT_NONE; }
    if (!strcmp(word, "none")) return young(value, NONE_FOR) ? YT_NONE : YT_LATER;
    return covers_file(path, COVERS_PATH, L"k-", hash, L".jpg") && covers_exists(path) ? YT_FOUND : YT_LATER;
}

static YtAnswer find_id(const char *id, double length, uint64_t hash, bool (*stop)(void *), void *ctx) {
    YtFacts f;
    YtSquare kind = YT_NO_SQUARE;
    YtAnswer a = ytcover_facts(id, &f, stop, ctx);
    if (a != YT_FOUND) return a;
    if (!ytcover_length(length, f.length)) return YT_NONE;
    a = save_square(&f, hash, true, &kind, stop, ctx);
    if (a == YT_FOUND) write_record(hash, f.album && kind == YT_COVER ? "album" : "video", f.id);
    return a;
}

/* The uploads of a search that can be the song: n of them. */
static YtAnswer uploads(const CoverSong *s, char ids[3][YT_ID], int *count, bool (*stop)(void *), void *ctx) {
    char url[2048], *json;
    size_t len = 0;
    int n = 0;
    *count = 0;
    if (!ytcover_search(s, url, sizeof url)) return YT_NONE;
    if (paused() || !ytcover_ready()) return YT_LATER;
    if (!begin_call(stop, ctx)) return YT_STOPPED;
    YtAnswer a = call(url, true, NULL, &json, &len, stop, ctx);
    if (a == YT_FOUND && (n = ytcover_pick(json, len, s, ids, 3)) < 0) { pause_now(); a = YT_LATER; }
    free(json);
    end_call();
    if (a == YT_FOUND) *count = n;
    return a;
}

static void no_upload(uint64_t hash) {
    char now[32];
    snprintf(now, sizeof now, "%llu", (unsigned long long)plat_time_now());
    write_record(hash, "none", now);
}

YtAnswer ytcover_upload(const CoverSong *s, YtFacts *f, bool (*stop)(void *), void *ctx) {
    char word[16], value[32], ids[3][YT_ID];
    uint64_t hash = covers_song_hash(s);
    int n;
    if (read_record(hash, word, value)) {   /* the search for a cover knows it */
        if (!strcmp(word, "wrong") || (!strcmp(word, "none") && young(value, NONE_FOR))) return YT_NONE;
        if (!strcmp(word, "album") && ytcover_facts(value, f, stop, ctx) == YT_FOUND && ytcover_proof(s, f)) return YT_FOUND;
    }
    YtAnswer a = uploads(s, ids, &n, stop, ctx);
    if (a != YT_FOUND) return a;
    bool later = false;
    for (int i = 0; i < n; i++) {
        a = ytcover_facts(ids[i], f, stop, ctx);
        if (a == YT_STOPPED || (a == YT_FOUND && ytcover_proof(s, f))) return a;
        later = later || a == YT_LATER;
    }
    if (later) return YT_LATER;
    if (!word[0] || !strcmp(word, "none")) no_upload(hash);
    return YT_NONE;
}

static YtAnswer search(const CoverSong *s, uint64_t hash, bool (*stop)(void *), void *ctx) {
    char ids[3][YT_ID];
    int n;
    YtAnswer a = uploads(s, ids, &n, stop, ctx);
    if (a != YT_FOUND) return a;
    bool later = false;
    for (int i = 0; i < n; i++) {
        YtFacts f;
        YtSquare kind;
        a = ytcover_facts(ids[i], &f, stop, ctx);
        if (a == YT_FOUND && !ytcover_proof(s, &f)) a = YT_NONE;
        if (a == YT_FOUND) a = save_square(&f, hash, false, &kind, stop, ctx);
        if (a == YT_FOUND) write_record(hash, "album", f.id);
        if (a == YT_FOUND || a == YT_STOPPED) return a;
        later = later || a == YT_LATER;
    }
    if (later) return YT_LATER;
    no_upload(hash);
    return YT_NONE;
}

YtAnswer ytcover_find(const char *id, double length, const CoverSong *s, uint64_t *hash, bool (*stop)(void *ctx), void *ctx) {
    bool wrong = false, later = false;
    if (id[0]) {
        *hash = id_hash(id);
        YtAnswer a = known_cover(*hash, &wrong);
        if (a == YT_LATER) a = find_id(id, length, *hash, stop, ctx);
        if (a == YT_FOUND || a == YT_STOPPED || wrong) return a;
        later = a == YT_LATER;
    }
    if (!s || later) return later ? YT_LATER : YT_NONE;
    *hash = covers_song_hash(s);
    YtAnswer a = known_cover(*hash, &wrong);
    return a == YT_LATER ? search(s, *hash, stop, ctx) : a;
}
