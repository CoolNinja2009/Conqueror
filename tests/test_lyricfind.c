/* test_lyricfind.c: where the words of a song come from (src/play/lyricfind.c), with a small web server in the place of LRCLIB and
 * tests/ytdlp_stub.c in the place of yt-dlp. No request leaves the computer, and all songs are made up.
 * CONQUEROR_LYRICS_LIVE=1: the real LRCLIB and YouTube with known songs. */
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include "test.h"

#include <stdlib.h>

#include "covers.h"
#include "ytcover.h"
#include "play/lyricfind.h"
#include "play/opts.h"
#include "plat/plat.h"
#include "plat/plat_sync.h"
#include "plat/plat_text.h"

#ifdef _WIN32
#define closesocket_ closesocket
typedef SOCKET Sock;
#else
#define closesocket_ close
typedef int Sock;
#endif

bool opts_state_file(const wchar_t *name, wchar_t *out) { return swprintf(out, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"%ls", fixture_root, name) > 0; }

/* ---- the server: the first answer whose words are all in the address ---- */

typedef struct Reply { const char *has[3], *json; } Reply;
static const Reply *replies;
static PlatLock lock;
static int asked, port;
static char last[2048];

static void decode(char *s) {
    char *o = s;
    for (; *s; s++) {
        if (*s == '%' && s[1] && s[2]) { char x[3] = { s[1], s[2], 0 }; *o++ = (char)strtol(x, NULL, 16); s += 2; }
        else *o++ = *s == '+' ? ' ' : *s >= 'A' && *s <= 'Z' ? (char)(*s + 32) : *s;
    }
    *o = 0;
}

static unsigned serve(void *arg) {
    Sock l = *(Sock *)arg;
    for (;;) {
        Sock c = accept(l, NULL, NULL);
        char q[4096], head[256];
        int n = 0, k;
        while (n < (int)sizeof q - 1 && (k = (int)recv(c, q + n, (int)sizeof q - 1 - n, 0)) > 0) { n += k; q[n] = 0; if (strstr(q, "\r\n\r\n")) break; }
        q[n > 0 ? n : 0] = 0;
        q[strcspn(q, "\r\n")] = 0;
        decode(q);
        plat_lock(&lock);
        asked++;
        snprintf(last, sizeof last, "%s", q);
        const char *body = NULL;
        for (const Reply *r = replies; r && r->json && !body; r++) {
            bool all = true;
            for (int i = 0; i < 3; i++) all &= !r->has[i] || strstr(q, r->has[i]) != NULL;
            if (all) body = r->json;
        }
        plat_unlock(&lock);
        k = snprintf(head, sizeof head, "HTTP/1.1 %s\r\nContent-Type: application/json\r\nContent-Length: %d\r\nConnection: close\r\n\r\n", body ? "200 OK" : "404 Not Found", body ? (int)strlen(body) : 0);
        send(c, head, k, 0);
        if (body) send(c, body, (int)strlen(body), 0);
        closesocket_(c);
    }
}

static int requests(void) { plat_lock(&lock); int n = asked; asked = 0; plat_unlock(&lock); return n; }

static void server(bool on) {
    wchar_t w[64] = L"";
    if (on) swprintf(w, 64, L"http://127.0.0.1:%d", port);
    SetEnvironmentVariableW(L"CONQUEROR_WEB_SERVER", w);
}

/* ---- the false yt-dlp ---- */

static void answer(const char *name, const char *text) {
    wchar_t rel[128];
    swprintf(rel, 128, L"yt" FX_SEP L"%hs", name);
    wchar_t path[MAX_PATH * 2];
    fx_path(path, rel);
    if (text) fx_file(rel, text);
    else DeleteFileW(path);
}

/* The calls since the last look. */
static char *calls(void) {
    static char text[4096];
    wchar_t path[MAX_PATH * 2];
    fx_path(path, L"yt" FX_SEP L"calls.txt");
    FILE *f = _wfopen(path, L"rb");
    text[f ? fread(text, 1, sizeof text - 1, f) : 0] = 0;
    if (f) fclose(f);
    DeleteFileW(path);
    return text;
}
static int count(const char *s) { int n = 0; for (; *s; s++) n += *s == '\n'; return n; }

/* ---- the songs ---- */

static wchar_t folder[MAX_PATH * 2];
static bool youtube = true, online = true, again, any;
static const char *tag;

static LyricAnswer find(const char *name, const char *artist, const char *title, double length) {
    char path[2048], root[1024];
    plat_utf16_to_utf8(fixture_root, -1, root, sizeof root);
    snprintf(path, sizeof path, "%s%c%s", root, PLAT_SEPC, name);
    LyricAsk a = { .path = path, .artist = (char *)artist, .title = (char *)title, .album = (char *)"", .tag = (char *)tag, .length = length, .online = online, .youtube = youtube,
                   .again = again, .any = any, .folder = folder };
    return lyricfind(&a, NULL, NULL);
}

static bool is(LyricAnswer r, LyricState state, LyricFrom from, const char *first) {
    bool ok = r.state == state && (state != LYRIC_FOUND || (r.from == from && r.l.n && !strcmp(r.l.v[0].text, first)));
    if (!ok) printf("  state %d, from %d, %s\n", r.state, r.from, r.l.n ? r.l.v[0].text : "no words");
    lyricfind_free(&r);
    return ok;
}

#define NEON "{\"trackName\": \"Slow Neon\", \"artistName\": \"Mira Vale\", \"duration\": 47, \"plainLyrics\": \"One\", \"syncedLyrics\": \"[00:01.00]One\\n[00:03.00]Two\"}"
static const Reply songs[] = {
    { { "track_name=slow neon", "artist_name=mira vale" }, NEON },
    { { "track_name=glass garden", "artist_name=mira vale" }, "[{\"trackName\": \"Glass Garden\", \"artistName\": \"Mira Vale\", \"duration\": 90, \"syncedLyrics\": \"[00:01.00]Wrong\"},"
      "{\"trackName\": \"Glass Garden (Karaoke)\", \"artistName\": \"Karaoke Stars\", \"duration\": 54, \"syncedLyrics\": \"[00:01.00]Wrong\"},"
      "{\"trackName\": \"Glass Garden\", \"artistName\": \"Mira Vale\", \"duration\": 55, \"plainLyrics\": \"Plain\"}]" },
    { { "track_name=still water" }, "{\"trackName\": \"Still Water\", \"artistName\": \"Mira Vale\", \"duration\": 30, \"instrumental\": true}" },
    { { 0 }, NULL } };

TEST(own_words) {
    fx_file(L"Beside.lrc", "[00:01.00]From the file");
    fx_file(L"Plain.lrc", "Only text");
    CHECK(is(find("Beside.mp3", "Mira Vale", "Slow Neon", 47), LYRIC_FOUND, LYRIC_FROM_FILE, "From the file"));
    tag = "[00:01.00]From the tag";
    CHECK(is(find("Tagged.mp3", "Mira Vale", "Slow Neon", 47), LYRIC_FOUND, LYRIC_FROM_TAG, "From the tag"));
    CHECK(is(find("Plain.mp3", "Mira Vale", "Slow Neon", 47), LYRIC_FOUND, LYRIC_FROM_TAG, "From the tag"));
    tag = NULL;
    any = true;
    CHECK(is(find("Plain.mp3", "Mira Vale", "Slow Neon", 47), LYRIC_FOUND, LYRIC_FROM_FILE, "Only text"));
    any = false;
    CHECK(requests() == 0);
    CHECK(is(find("Plain.mp3", "Mira Vale", "Slow Neon", 47), LYRIC_FOUND, LYRIC_FROM_WEB, "One"));       /* words with times are better */
    CHECK(is(find("Plain.mp3", "Mira Vale", "Nothing", 47), LYRIC_FOUND, LYRIC_FROM_FILE, "Only text"));
    CHECK(count(calls()) == 0);                                                                           /* and YouTube is not asked */
    CHECK(requests() == 3);
}

TEST(names) {
    CHECK(is(find("a.mp3", "Mira Vale", "Slow Neon", 47.4), LYRIC_FOUND, LYRIC_FROM_WEB, "One"));
    CHECK(requests() == 0);                                                                               /* the cache of the test before */
    CHECK(is(find("b.mp3", "MiraValeVEVO", "Mira Vale - Slow Neon (Official Video)", 47), LYRIC_FOUND, LYRIC_FROM_WEB, "One"));
    CHECK(requests() == 1);
    CHECK(is(find("c.mp3", "Mira Vale - Topic", "Slow Neon", 47), LYRIC_FOUND, LYRIC_FROM_WEB, "One"));
    CHECK(is(find("Mira Vale - Slow Neon (Official Video) [abcdefghijk].mp3", "", "", 47), LYRIC_FOUND, LYRIC_FROM_WEB, "One"));
    CHECK(requests() == 2);
    CHECK(is(find("Mira Vale - Slow Neon (Official Video) [abcdefghijk].mp3", "", "", 47), LYRIC_FOUND, LYRIC_FROM_WEB, "One"));
    CHECK(requests() == 0);                                                                               /* a song without tags has a cache too */
    if (strstr(last, "official")) printf("  %s\n", last);
    CHECK(!strstr(last, "official") && !strstr(last, "abcdef") && !strstr(last, ".mp3"));
    CHECK(is(find("d.mp3", "Mira Vale", "Glass Garden", 54), LYRIC_FOUND, LYRIC_FROM_WEB, "Plain"));      /* the length and the artist decide */
    youtube = false;
    CHECK(is(find("e.mp3", "Mira Vale", "Slow Neon", 60), LYRIC_MISSING, 0, ""));
    CHECK(is(find("f.mp3", "Mira Vale", "Slow Neon (Live)", 47), LYRIC_MISSING, 0, ""));
    CHECK(is(find("g.mp3", "Mira Vale", "Still Water", 30), LYRIC_INSTRUMENTAL, 0, ""));
    requests();
    CHECK(is(find("g.mp3", "Mira Vale", "Still Water", 30), LYRIC_INSTRUMENTAL, 0, ""));
    CHECK(is(find("e.mp3", "Mira Vale", "Slow Neon", 60), LYRIC_MISSING, 0, ""));
    CHECK(requests() == 0);
    again = true;
    CHECK(is(find("e.mp3", "Mira Vale", "Slow Neon", 60), LYRIC_MISSING, 0, ""));
    CHECK(requests() == 2);
    again = false;
    youtube = true;
}

TEST(no_network) {
    server(false);
    CHECK(is(find("h.mp3", "Mira Vale", "Afterglow", 61), LYRIC_OFFLINE, 0, ""));
    CHECK(count(calls()) == 0);
    server(true);
    online = false;
    CHECK(is(find("h.mp3", "Mira Vale", "Afterglow", 61), LYRIC_MISSING, 0, ""));
    CHECK(requests() == 0 && count(calls()) == 0);                                                         /* the switch, and private playback */
    online = true;
    youtube = false;
    CHECK(is(find("h.mp3", "Mira Vale", "Afterglow", 61), LYRIC_MISSING, 0, ""));                         /* "offline" did not stay */
    CHECK(requests() == 2 && count(calls()) == 0);
    youtube = true;
}

#define VTT "WEBVTT\n\n00:00:01.000 --> 00:00:03.000\n\xE2\x99\xAA First \xE2\x99\xAA\n\n00:00:04.000 --> 00:00:06.000\nSecond\nThird\n\n00:00:07.000 --> 00:00:09.000\nFourth\n"
#define CLIP(id, title, seconds, more) "{\"id\": \"" id "\", \"title\": \"" title "\", \"channel\": \"Some Label\", \"duration\": " #seconds ", \"description\": \"A video\"" more "}"

TEST(video) {
    /* the title of the video has better names than the file */
    answer("aaaaaaaaaaA.json", CLIP("aaaaaaaaaaA", "Mira Vale - Slow Neon (Official Video)", 47, ""));
    CHECK(is(find("clip 7 [aaaaaaaaaaA].mp3", "Some Label", "clip 7", 47), LYRIC_FOUND, LYRIC_FROM_WEB, "One"));
    CHECK(count(calls()) == 1);
    /* the subtitles of a person, in the language of the song */
    answer("bbbbbbbbbbE.json", CLIP("bbbbbbbbbbE", "Mira Vale - Deep Water", 33, ", \"language\": \"en\", \"automatic_captions\": {\"en\": []}, \"subtitles\": {\"de\": [], \"live_chat\": [], \"en-GB\": []}"));
    answer("bbbbbbbbbbE.en-GB.vtt", VTT);
    answer("bbbbbbbbbbE.de.vtt", "WEBVTT\n\n00:00:01.000 --> 00:00:03.000\nFalsch\n");
    LyricAnswer r = find("Deep Water [bbbbbbbbbbE].mp3", "", "", 33);
    CHECK(r.text && !strncmp(r.text, "[00:01.00]First\n[00:04.00]Second\n[00:05.00]Third\n", 49));
    CHECK(is(r, LYRIC_FOUND, LYRIC_FROM_YOUTUBE, "First"));
    char *c = calls();
    CHECK(count(c) == 2 && strstr(c, "words en-GB https://www.youtube.com/watch?v=bbbbbbbbbbE\n") && !strstr(c, "bad"));
    requests();
    CHECK(is(find("Deep Water [bbbbbbbbbbE].mp3", "", "", 33), LYRIC_FOUND, LYRIC_FROM_YOUTUBE, "First"));  /* the cache knows the source */
    CHECK(count(calls()) == 0 && requests() == 0);
    /* a wrong length, only a translation, and only automatic captions */
    CHECK(is(find("Deeper [bbbbbbbbbbE].mp3", "", "", 60), LYRIC_MISSING, 0, ""));
    CHECK(count(calls()) == 0);
    answer("ccccccccccI.json", CLIP("ccccccccccI", "Mira Vale - Far", 33, ", \"language\": \"en\", \"subtitles\": {\"de\": []}"));
    answer("ccccccccccI.de.vtt", VTT);
    CHECK(is(find("Far [ccccccccccI].mp3", "", "", 33), LYRIC_MISSING, 0, ""));
    answer("ddddddddddM.json", CLIP("ddddddddddM", "Mira Vale - Near", 33, ", \"language\": \"en\", \"automatic_captions\": {\"en\": []}, \"subtitles\": {}"));
    CHECK(is(find("Near [ddddddddddM].mp3", "", "", 33), LYRIC_MISSING, 0, ""));
    CHECK(!strstr(calls(), "words "));
    CHECK(is(find("Near [ddddddddddM].mp3", "", "", 33), LYRIC_MISSING, 0, ""));
    CHECK(count(calls()) == 0);                                                                            /* both said no, for 7 days */
    /* without an ID: a search, and only a sure match */
    answer("search.json", "{\"entries\": [{\"id\": \"eeeeeeeeeeQ\", \"title\": \"Tin Roof\"}]}");
    answer("eeeeeeeeeeQ.json", "{\"id\": \"eeeeeeeeeeQ\", \"title\": \"Tin Roof\", \"duration\": 41, \"description\": \"Provided to YouTube by X\", \"artist\": \"Mira Vale\", \"track\": \"Tin Roof\","
           "\"album\": \"Paper Suns\", \"subtitles\": {\"en\": []}}");
    answer("eeeeeeeeeeQ.en.vtt", VTT);
    CHECK(is(find("i.mp3", "Mira Vale", "Tin Roof", 41), LYRIC_FOUND, LYRIC_FROM_YOUTUBE, "First"));
    CHECK(count(calls()) == 3);
    CHECK(is(find("j.mp3", "Oskar Lindqvist", "Tin Roof", 41), LYRIC_MISSING, 0, ""));
    /* YouTube has no answer: it is asked again the next time */
    calls();
    answer("offline", "x");
    CHECK(is(find("Quay [fffffffffgU].mp3", "", "", 33), LYRIC_MISSING, 0, ""));
    answer("offline", NULL);
    CHECK(count(calls()) == 1);
    CHECK(is(find("Quay [fffffffffgU].mp3", "", "", 33), LYRIC_MISSING, 0, ""));
    CHECK(count(calls()) >= 1);
    /* no file of the subtitles stays */
    wchar_t w[MAX_PATH * 3];
    WIN32_FIND_DATAW fd;
    swprintf(w, MAX_PATH * 3, L"%ls" FX_SEP L"*.vtt", folder);
    HANDLE h = FindFirstFileW(w, &fd);
    CHECK(h == INVALID_HANDLE_VALUE);
}

TEST(beside_name) {
    wchar_t w[300];
    CHECK(lyricfind_beside("C:/a.b/song", w, 300) && !wcscmp(w, L"C:/a.b/song.lrc"));
    CHECK(lyricfind_beside("C:/a.b/song.x.mp3", w, 300) && !wcscmp(w, L"C:/a.b/song.x.lrc"));
    CHECK(!lyricfind_beside("https://example.com/a.mp3", w, 300) && !lyricfind_beside("C:/song.mp3", w, 11));
}

TEST(live) {
    char on[8];
    if (!GetEnvironmentVariableA("CONQUEROR_LYRICS_LIVE", on, sizeof on)) { printf("  (skipped)\n"); return; }
    _putenv("BARE_TEST=");
    SetEnvironmentVariableW(L"CONQUEROR_YTDLP", NULL);
    static const struct { const char *file, *artist, *title; double length; } known[] = {
        { "a.mp3", "Queen", "Bohemian Rhapsody", 354 }, { "b.mp3", "QueenVEVO", "a-ha - Take On Me (Official Video) [4K]", 225 }, { "c.mp3", "Adele", "Hello", 295 },
        { "Rick Astley - Never Gonna Give You Up (Official Video) [dQw4w9WgXcQ].mp3", "", "", 213 }, { "clip [dQw4w9WgXcQ].mp3", "", "", 213 }, { "d.mp3", "Queen", "Bohemian Rhapsody", 777 } };
    for (int i = 0; i < 6; i++) {
        LyricAnswer r = find(known[i].file, known[i].artist, known[i].title, known[i].length);
        printf("  %s %s: state %d, from %d, %d lines, times %d\n", known[i].file, known[i].title, r.state, r.from, r.l.n, r.l.synced);
        CHECK(i == 5 ? r.state != LYRIC_FOUND : r.state == LYRIC_FOUND);
        lyricfind_free(&r);
    }
    char *vtt = NULL;
    CHECK(ytcover_words("dQw4w9WgXcQ", folder, &vtt, NULL, NULL) == YT_FOUND);
    char *lrc = vtt ? lyrics_from_vtt(vtt, strlen(vtt)) : NULL;
    printf("  subtitles: %d lines\n", lrc ? count(lrc) : -1);
    CHECK(lrc && count(lrc) > 30);
    free(vtt);
    free(lrc);
}

int main(void) {
#ifdef _WIN32
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    static Sock s;
    struct sockaddr_in at = { .sin_family = AF_INET };
    socklen_t size = sizeof at;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    s = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(!bind(s, (struct sockaddr *)&at, sizeof at) && !listen(s, 8) && !getsockname(s, (struct sockaddr *)&at, &size));
    port = ntohs(at.sin_port);
    replies = songs;
    CHECK(plat_thread_start(serve, &s) != NULL);

    fx_begin(L"lyric%find$x");             /* a sign that a template of yt-dlp reads */
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", fixture_root);
    fx_dir(L"yt");
    fx_path(folder, L"lyrics");
    wchar_t w[MAX_PATH * 2];
    char u8[MAX_PATH * 4];
    fx_path(w, L"yt");
    WideCharToMultiByte(CP_UTF8, 0, w, -1, u8, sizeof u8, NULL, NULL);
    _putenv_s("YTDLP_STUB_DIR", u8);
    SetEnvironmentVariableW(L"YTDLP_STUB_DIR", w);
    GetModuleFileNameW(NULL, w, MAX_PATH * 2);
    wcscpy(wcsrchr(w, PLAT_SEP) + 1, L"ytdlp_stub" PLAT_EXE);
    CHECK(GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES);
    SetEnvironmentVariableW(L"CONQUEROR_YTDLP", w);
    _putenv("BARE_TEST=x");
    server(true);
    RUN(beside_name);
    RUN(own_words);
    RUN(names);
    RUN(no_network);
    RUN(video);
    RUN(live);
    covers_shutdown();
    fx_end();
    return TEST_EXIT();
}
