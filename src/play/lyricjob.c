/* lyricjob.c: see lyricjob.h. The cache is the folder "lyrics" of the state folder: <hash>.lrc, or a file with one word for a song that has no
 * words ("instrumental") or that LRCLIB does not know ("none", for 7 days). LRCLIB gets the names and the length of the song, nothing else. */
#include "lyricjob.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bare.h"
#include "covers.h"
#include "json.h"
#include "opts.h"
#include "store.h"
#include "tagfind.h"
#include "webget.h"
#include "../plat/plat.h"
#include "../plat/plat_paths.h"
#include "../plat/plat_sync.h"
#include "../plat/plat_text.h"
#include "../plat/plat_time.h"

#define LARGE (1u << 20)
#define AGAIN_AFTER (7 * 24 * 3600.0)

typedef struct Ask { char *path, *tag, artist[300], title[300], album[300]; double length; bool online, again, keep; } Ask;
typedef struct Answer { LyricState state; LyricFrom from; Lyrics l; } Answer;

static struct {
    PlatLock lock;
    PlatCond wake;
    PlatThread *thread;
    Ask *next;
    unsigned gen, running;     /* of the newest request, and of the one that runs */
    bool fresh;                /* answer is new */
    Answer answer;
    PlatAtomic quit;
    Answer now;                /* of the window */
} J;

static void drop(Ask *a) { if (a) { free(a->path); free(a->tag); free(a); } }

static bool old(void *ctx) {
    (void)ctx;
    if (plat_atomic_get(&J.quit)) return true;
    plat_lock(&J.lock);
    bool o = J.running != J.gen;
    plat_unlock(&J.lock);
    return o;
}

static bool cache_file(const Ask *a, wchar_t *out) {
    char name[COVERS_TEXT * 3];
    uint64_t h = 0xCBF29CE484222325ull;
    snprintf(name, sizeof name, "%s|%s|%.0f", a->artist, a->title, a->length);
    for (const char *c = name; *c; c++) h = (h ^ (unsigned char)(*c >= 'A' && *c <= 'Z' ? *c + 32 : *c)) * 0x100000001B3ull;
    wchar_t dir[PLAT_PATH_MAX];
    if (!a->keep || !opts_state_file(L"lyrics", dir)) return false;
    plat_make_dirs(dir);
    int n = swprintf(out, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"%016llx.lrc", dir, (unsigned long long)h);
    return n > 0 && n < PLAT_PATH_MAX;
}

static LyricState take(Lyrics *l, const char *text, size_t n) {
    if (!strncmp(text, "instrumental", 12) && n < 16) return LYRIC_INSTRUMENTAL;
    return lyrics_read(l, text, n) ? LYRIC_FOUND : LYRIC_MISSING;
}

static bool beside(const Ask *a, Lyrics *l) {
    size_t n = strlen(a->path) + 8, len = 0;
    char *p = malloc(n);
    wchar_t *w = malloc(sizeof *w * n);
    char *text = NULL;
    if (p && w) {
        snprintf(p, n, "%s", a->path);
        char *dot = strrchr(p, '.'), *sep = strrchr(p, PLAT_SEPC);
        if (dot && dot > sep) *dot = 0;
        snprintf(p + strlen(p), n - strlen(p), ".lrc");
        if (plat_utf8_to_utf16(p, -1, w, (int)n) > 0) text = store_read(w, LARGE, &len);
    }
    bool ok = text && lyrics_read(l, text, len);
    free(text);
    free(p);
    free(w);
    return ok;
}

/* The words of one entry of LRCLIB, for free(). NULL: they are not of this song. */
static char *words(const Ask *a, const JsonNode *o, bool *instrumental) {
    const char *title = json_get_str(o, "trackName"), *artist = json_get_str(o, "artistName");
    double length = json_get_num(o, "duration", 0);
    if (!title || !artist || !tagfind_same(title, a->title) || !tagfind_same(artist, a->artist)) return NULL;
    if (a->length > 0 && length > 0 && fabs(length - a->length) > 2.5) return NULL;
    const JsonNode *in = json_get(o, "instrumental");
    if (in && in->type == JSON_TRUE) { *instrumental = true; return NULL; }
    const char *s = json_get_str(o, "syncedLyrics");
    if (!s || !s[0]) s = json_get_str(o, "plainLyrics");
    return s && s[0] ? _strdup(s) : NULL;
}

/* 1 found, 0 not known, -1 no answer. */
static int online(const Ask *a, char **text, bool *instrumental) {
    char artist[COVERS_TEXT * 3], title[COVERS_TEXT * 3], album[COVERS_TEXT * 3], url[COVERS_TEXT * 10];
    web_encode(a->artist, artist, sizeof artist);
    web_encode(a->title, title, sizeof title);
    web_encode(a->album, album, sizeof album);
    for (int step = 0; step < 2; step++) {
        if (step) snprintf(url, sizeof url, "https://lrclib.net/api/search?track_name=%s&artist_name=%s", title, artist);
        else snprintf(url, sizeof url, "https://lrclib.net/api/get?track_name=%s&artist_name=%s&album_name=%s&duration=%.0f", title, artist, album, a->length);
        PlatHttpResult r = { 0 };
        WebAnswer w = web_get(url, LARGE, old, NULL, &r);
        if (w == WEB_NONE) return -1;
        JsonNode *j = w == WEB_OK ? json_parse((const char *)r.body, r.size) : NULL;
        free(r.body);
        char *plain = NULL;
        for (const JsonNode *o = j && j->type == JSON_ARRAY ? j->child : j; o && !*text && !*instrumental; o = j->type == JSON_ARRAY ? o->next : NULL) {
            char *t = words(a, o, instrumental);
            const char *sync = t ? json_get_str(o, "syncedLyrics") : NULL;
            if (sync && sync[0]) *text = t;
            else if (t && !plain) plain = t;
            else free(t);
        }
        json_free(j);
        if (!*text) *text = plain; else free(plain);
        if (*text || *instrumental) return 1;
    }
    return 0;
}

static Answer find(const Ask *a) {
    Answer r = { LYRIC_MISSING, LYRIC_FROM_FILE, { 0 } };
    if (beside(a, &r.l)) { r.state = LYRIC_FOUND; if (r.l.synced) return r; }
    if (r.state != LYRIC_FOUND && a->tag && lyrics_read(&r.l, a->tag, strlen(a->tag))) { r.state = LYRIC_FOUND; r.from = LYRIC_FROM_TAG; if (r.l.synced) return r; }
    if (!a->artist[0] || !a->title[0]) return r;
    /* words without times are kept, and words with times are better */
    wchar_t file[PLAT_PATH_MAX];
    bool cache = cache_file(a, file);
    size_t n = 0;
    char *text = cache ? store_read(file, LARGE, &n) : NULL;
    if (text) {
        bool none = !strcmp(text, "none");
        PlatStat st;
        bool fresh = !none || (!a->again && plat_stat(file, &st) && (double)(plat_time_now() - st.written) / 1e7 < AGAIN_AFTER);
        Lyrics l = { 0 };
        LyricState s = none ? LYRIC_MISSING : take(&l, text, n);
        free(text);
        if (fresh) {
            if (r.state == LYRIC_FOUND && !(s == LYRIC_FOUND && l.synced)) { lyrics_free(&l); return r; }
            lyrics_free(&r.l);
            return (Answer){ s, LYRIC_FROM_WEB, l };
        }
        lyrics_free(&l);
    }
    if (!a->online) return r;
    bool instrumental = false;
    text = NULL;
    int got = online(a, &text, &instrumental);
    if (got < 0) { if (r.state != LYRIC_FOUND) r.state = LYRIC_OFFLINE; return r; }
    const char *keep = instrumental ? "instrumental" : text ? text : "none";
    if (cache) store_write(file, keep, strlen(keep));
    Lyrics l = { 0 };
    LyricState s = !got ? LYRIC_MISSING : take(&l, keep, strlen(keep));
    free(text);
    if (r.state == LYRIC_FOUND && !(s == LYRIC_FOUND && l.synced)) { lyrics_free(&l); return r; }
    lyrics_free(&r.l);
    return (Answer){ s, LYRIC_FROM_WEB, l };
}

static unsigned run(void *arg) {
    (void)arg;
    plat_lock(&J.lock);
    while (!plat_atomic_get(&J.quit)) {
        Ask *a = J.next;
        if (!a) { plat_cond_wait(&J.wake, &J.lock, PLAT_FOREVER); continue; }
        J.next = NULL;
        J.running = J.gen;
        plat_unlock(&J.lock);
        Answer r = find(a);
        drop(a);
        plat_lock(&J.lock);
        if (J.running == J.gen) {
            if (J.fresh) lyrics_free(&J.answer.l);
            J.answer = r;
            J.fresh = true;
            bare_wake();
        } else lyrics_free(&r.l);
    }
    plat_unlock(&J.lock);
    return 0;
}

void lyricjob_ask(const PlistItem *it, const char *tag, bool on, bool again) {
    Ask *a = calloc(1, sizeof *a);
    if (!a || (a->path = _strdup(it->path)) == NULL) { drop(a); return; }
    a->tag = tag && tag[0] ? _strdup(tag) : NULL;
    snprintf(a->artist, sizeof a->artist, "%s", it->artist);
    snprintf(a->title, sizeof a->title, "%s", it->title);
    snprintf(a->album, sizeof a->album, "%s", it->album);
    a->length = it->length;
    a->online = on && !store_is_private();
    a->keep = !store_is_private();
    a->again = again;
    lyrics_free(&J.now.l);
    J.now = (Answer){ .state = LYRIC_LOOKS };
    plat_lock(&J.lock);
    drop(J.next);
    J.next = a;
    J.gen++;
    if (J.fresh) { lyrics_free(&J.answer.l); J.fresh = false; }
    if (!J.thread) J.thread = plat_thread_start(run, NULL);
    plat_cond_wake(&J.wake);
    plat_unlock(&J.lock);
}

LyricState lyricjob_poll(const Lyrics **l, LyricFrom *from) {
    plat_lock(&J.lock);
    if (J.fresh) {
        lyrics_free(&J.now.l);
        J.now = J.answer;
        J.answer = (Answer){ 0 };
        J.fresh = false;
    }
    plat_unlock(&J.lock);
    *l = &J.now.l;
    *from = J.now.from;
    return J.now.state;
}

void lyricjob_stop(void) {
    plat_atomic_set(&J.quit, 1);
    plat_lock(&J.lock);
    plat_cond_wake(&J.wake);
    PlatThread *t = J.thread;
    J.thread = NULL;
    plat_unlock(&J.lock);
    if (t) { plat_thread_join(t, 200); plat_thread_free(t); }
}
