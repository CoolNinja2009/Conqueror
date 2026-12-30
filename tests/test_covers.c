/* test_covers.c: the JSON reader, the rules of the cover art search, the parse of saved answers of the sources, and
 * the cache (src/covers.c). It sends no network requests. With CONQUEROR_COVERS_LIVE=1 it also asks the real
 * sources for one well-known song (a check by hand, not for each build). */
#include "test.h"

#include <stdlib.h>

#include "covers.h"
#include "json.h"
#include "plat/plat_base.h"
#include "webget.h"
#include "ytcover.h"

TEST(json_values) {
    const char *t = "{\"a\": [1, 2.5, -3e2], \"s\": \"x\\\"y\\\\z\\n\\u00e9\\ud83d\\ude00\", \"t\": true, \"n\": null,"
                    " \"o\": {\"k\": \"v\"}, \"e\": [], \"eo\": {}}";
    JsonNode *r = json_parse(t, strlen(t));
    CHECK(r != NULL);
    CHECK(r && r->type == JSON_OBJECT && r->count == 7);
    const JsonNode *a = json_get(r, "a");
    CHECK(a && a->count == 3);
    CHECK(json_num(json_at(a, 1), 0) == 2.5);
    CHECK(json_num(json_at(a, 2), 0) == -300);
    CHECK(json_at(a, 3) == NULL);
    const char *s = json_get_str(r, "s");
    CHECK(s && !strcmp(s, "x\"y\\z\n\xc3\xa9\xf0\x9f\x98\x80"));
    CHECK(json_get(r, "t")->type == JSON_TRUE);
    CHECK(json_get(r, "n")->type == JSON_NULL);
    CHECK(!strcmp(json_get_str(json_get(r, "o"), "k"), "v"));
    CHECK(json_get(r, "e")->count == 0 && json_get(r, "eo")->count == 0);
    CHECK(json_get_str(r, "missing") == NULL);
    CHECK(json_get_str(r, "a") == NULL);           /* the wrong type */
    CHECK(json_get_num(NULL, "x", 7) == 7);
    json_free(r);

    static const char *const bad[] = { "", "{", "[1,]", "{\"a\" 1}", "\"abc", "tru", "[1] x", "{\"a\":01x}",
                                       "\"\\q\"", "-", "[\"\x01\"]" };      /* no regex: the text stays as it is */
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        JsonNode *n = json_parse(bad[i], strlen(bad[i]));
        CHECK(n == NULL);
        json_free(n);
    }
    char deep[200];
    memset(deep, '[', 100);
    memset(deep + 100, ']', 100);
    CHECK(json_parse(deep, 200) == NULL);           /* deeper than 64 levels */
    JsonNode *bom = json_parse("\xEF\xBB\xBF[1]", 6);
    CHECK(bom && bom->count == 1);
    json_free(bom);
}

static bool norm_is(const char *in, const char *want) {
    char out[COVERS_TEXT];
    covers_normalise(in, out, sizeof out);
    if (strcmp(out, want)) printf("    normalise(\"%s\") = \"%s\", not \"%s\"\n", in, out, want);
    return !strcmp(out, want);
}

TEST(normalise) {
    CHECK(norm_is("Hello, World!", "hello world"));
    CHECK(norm_is("Don't Stop Me Now (Remastered 2011)", "dont stop me now"));
    CHECK(norm_is("Song [Official Video] - Live", "song live"));
    CHECK(norm_is("Beyonc\xc3\xa9", "beyonce"));
    CHECK(norm_is("Mot\xc3\xb6rhead", "motorhead"));
    CHECK(norm_is("\xc5\x81\xc3\xb3" "d\xc5\xba", "lodz"));
    CHECK(norm_is("Simon & Garfunkel", "simon and garfunkel"));
    CHECK(norm_is("Get Lucky feat. Pharrell Williams", "get lucky"));
    CHECK(norm_is("Ft. Lauderdale", "ft lauderdale"));    /* the first word stays */
    CHECK(norm_is("  many   spaces  ", "many spaces"));
    CHECK(norm_is("\xe5\xa4\x9c\xe3\x81\xab\xe9\xa7\x86\xe3\x81\x91\xe3\x82\x8b", "\xe5\xa4\x9c\xe3\x81\xab\xe9\xa7\x86\xe3\x81\x91\xe3\x82\x8b"));
    CHECK(norm_is("(only brackets)", ""));
    CHECK(norm_is("It\xe2\x80\x99s", "its"));
}

static bool name_is(const char *name, const char *artist, const char *title) {
    CoverSong s;
    bool ok = covers_song_from_name(name, &s);
    bool same = ok && !strcmp(s.artist, artist) && !strcmp(s.title, title);
    if (!same) printf("    name \"%s\": \"%s\" / \"%s\" (%d)\n", name, s.artist, s.title, ok);
    return same;
}

TEST(song_from_name) {
    CHECK(name_is("C:\\Music\\Daft Punk - Get Lucky.mp3", "Daft Punk", "Get Lucky"));
    CHECK(name_is("01 - Queen - Bohemian Rhapsody.flac", "Queen", "Bohemian Rhapsody"));
    CHECK(name_is("01. Queen - Bohemian Rhapsody.flac", "Queen", "Bohemian Rhapsody"));
    CHECK(name_is("07 Yesterday.m4a", "", "Yesterday"));
    CHECK(name_is("1-03 Artist - Song.mp3", "Artist", "Song"));
    CHECK(name_is("99 Luftballons.mp3", "", "99 Luftballons"));
    CHECK(name_is("1979 - Smashing Pumpkins.mp3", "1979", "Smashing Pumpkins"));
    CHECK(name_is("Some_Artist - Some_Song.ogg", "Some Artist", "Some Song"));
    CHECK(name_is("/home/x/Title only.opus", "", "Title only"));
    CoverSong s;
    CHECK(!covers_song_from_name("C:\\Music\\(...).mp3", &s));
}

TEST(match) {
    CoverSong want = { "Daft Punk", "Get Lucky", 248 };
    CHECK(covers_match(&want, "Daft Punk", "Get Lucky (feat. Pharrell Williams)", 248.4));
    CHECK(covers_match(&want, "Daft Punk & Pharrell Williams", "Get Lucky", 0));
    CHECK(covers_match(&want, "DAFT PUNK", "get lucky - radio edit", 250));
    CHECK(covers_match(&want, "Daft Punk", "Get Lucky", 369));           /* the album version: the same cover */
    CHECK(covers_score(&want, "Daft Punk", "Get Lucky", 250) < covers_score(&want, "Daft Punk", "Get Lucky", 369));
    CHECK(covers_score(&want, "Daft Punk", "Get Lucky", 369) < covers_score(&want, "Daft Punk", "Get Lucky Remix", 248));
    CHECK(!covers_match(&want, "Someone Else", "Get Lucky", 248));
    CHECK(!covers_match(&want, "Daft Punk", "One More Time", 248));
    CHECK(!covers_match(&want, NULL, NULL, 0));

    CoverSong title_only = { "", "Yesterday", 125 };
    CHECK(covers_match(&title_only, "The Beatles", "Yesterday", 126));
    CHECK(!covers_match(&title_only, "The Beatles", "Yesterday (Remastered)", 0));   /* no duration: no match */
    CHECK(!covers_match(&title_only, "The Beatles", "Yesterday Once More", 126));     /* a title only must be equal */
    title_only.duration = 0;
    CHECK(!covers_match(&title_only, "The Beatles", "Yesterday", 126));
}

TEST(urls) {
    CoverSong s = { "Simon & Garfunkel", "The Boxer", 0 };
    char url[1024];
    CHECK(covers_url_itunes(&s, url, sizeof url));
    CHECK(strstr(url, "https://itunes.apple.com/search?") == url);
    CHECK(strstr(url, "term=simon%20and%20garfunkel%20the%20boxer") != NULL);
    CHECK(covers_url_deezer(&s, url, sizeof url));
    CHECK(strstr(url, "q=artist%3A%22simon%20and%20garfunkel%22%20track%3A%22the%20boxer%22") != NULL);
    CHECK(covers_url_musicbrainz(&s, url, sizeof url));
    CHECK(strstr(url, "query=recording%3A%22the%20boxer%22%20AND%20artist%3A%22simon%20and%20garfunkel%22") != NULL);
    CoverSong none = { "x", "", 0 };
    CHECK(!covers_url_itunes(&none, url, sizeof url));
    CHECK(!covers_url_itunes(&s, url, 20));                           /* too small */
}

static const char itunes_answer[] =
    "{\"resultCount\":2,\"results\":[{\"artistName\":\"Other\",\"trackName\":\"Get Lucky\",\"trackTimeMillis\":248000,"
    "\"artworkUrl100\":\"https://x/other/100x100bb.jpg\"},{\"artistName\":\"Daft Punk\",\"trackName\":\"Get Lucky "
    "(feat. Pharrell Williams)\",\"trackTimeMillis\":248413,\"artworkUrl100\":\"https://is1.example/a/b/100x100bb.jpg\"}]}";
static const char deezer_answer[] =
    "{\"data\":[{\"title\":\"Get Lucky\",\"duration\":248,\"artist\":{\"name\":\"Daft Punk\"},"
    "\"album\":{\"cover_xl\":\"https://e-cdns.example/1000x1000.jpg\"}}],\"total\":1}";
static const char deezer_error[] = "{\"error\":{\"type\":\"Exception\",\"message\":\"Quota limit exceeded\",\"code\":4}}";
static const char mb_answer[] =
    "{\"recordings\":[{\"title\":\"Get Lucky\",\"length\":369000,\"artist-credit\":[{\"name\":\"Daft Punk\"}],"
    "\"releases\":[{\"release-group\":{\"id\":\"00000000-0000-0000-0000-000000000000\"}}]},"
    "{\"title\":\"Get Lucky\",\"length\":248000,\"artist-credit\":[{\"name\":\"Daft Punk\",\"joinphrase\":\" feat. \"},"
    "{\"name\":\"Pharrell Williams\"}],\"releases\":[{\"release-group\":{\"id\":\"aaaaaaaa-1111-2222-3333-bbbbbbbbbbbb\"}},"
    "{\"release-group\":{\"id\":\"aaaaaaaa-1111-2222-3333-bbbbbbbbbbbb\"}},{\"release-group\":{\"id\":\"short\"}},"
    "{\"release-group\":{\"id\":\"cccccccc-1111-2222-3333-dddddddddddd\"}}]}]}";

TEST(answers) {
    CoverSong s = { "Daft Punk", "Get Lucky", 248 };
    char pic[512];
    CHECK(covers_pick_itunes(itunes_answer, strlen(itunes_answer), &s, pic, sizeof pic) == 1);
    CHECK(!strcmp(pic, "https://is1.example/a/b/1200x1200bb.jpg"));
    static const char two_versions[] =
        "{\"results\":[{\"artistName\":\"Daft Punk\",\"trackName\":\"Get Lucky\",\"trackTimeMillis\":369000,"
        "\"artworkUrl100\":\"https://x/album/100x100bb.jpg\"},{\"artistName\":\"Daft Punk\",\"trackName\":\"Get Lucky\","
        "\"trackTimeMillis\":248000,\"artworkUrl100\":\"https://x/single/100x100bb.jpg\"}]}";
    CHECK(covers_pick_itunes(two_versions, strlen(two_versions), &s, pic, sizeof pic) == 1);
    CHECK(!strcmp(pic, "https://x/single/1200x1200bb.jpg"));   /* the nearest duration */
    CHECK(covers_pick_deezer(deezer_answer, strlen(deezer_answer), &s, pic, sizeof pic) == 1);
    CHECK(!strcmp(pic, "https://e-cdns.example/1000x1000.jpg"));
    CHECK(covers_pick_deezer(deezer_error, strlen(deezer_error), &s, pic, sizeof pic) == -1);
    CHECK(covers_pick_itunes("<html>", 6, &s, pic, sizeof pic) == -1);
    CHECK(covers_pick_itunes("{\"results\":[]}", 14, &s, pic, sizeof pic) == 0);
    char ids[3][40];
    int n = covers_pick_musicbrainz(mb_answer, strlen(mb_answer), &s, ids, 3);
    CHECK(n == 3);   /* the 248-second recording first; a repeated id and a bad id do not count */
    CHECK(n >= 1 && !strcmp(ids[0], "aaaaaaaa-1111-2222-3333-bbbbbbbbbbbb"));
    CHECK(n >= 2 && !strcmp(ids[1], "cccccccc-1111-2222-3333-dddddddddddd"));
    CHECK(n >= 3 && !strcmp(ids[2], "00000000-0000-0000-0000-000000000000"));
    CoverSong other = { "Nobody", "Nothing", 0 };
    CHECK(covers_pick_musicbrainz(mb_answer, strlen(mb_answer), &other, ids, 3) == 0);

    CHECK(covers_is_picture("\xFF\xD8\xFF\xE0", 4));
    CHECK(covers_is_picture("\x89PNG\r\n\x1a\n", 8));
    CHECK(!covers_is_picture("<html>", 6));
}

static void write_bytes(const wchar_t *path, const void *data, size_t n) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w;
    if (h == INVALID_HANDLE_VALUE) return;
    WriteFile(h, data, (DWORD)n, &w, NULL);
    CloseHandle(h);
}

static CoversState wait_for(wchar_t *picture, int cap) {
    for (int i = 0; i < 500; i++) {
        CoversState st = covers_poll(picture, cap);
        if (st != COVERS_BUSY) return st;
        Sleep(10);
    }
    return COVERS_BUSY;
}

TEST(cache) {
    wchar_t dir[MAX_PATH];
    CHECK(covers_folder(dir, MAX_PATH));
    CHECK(wcsstr(dir, fixture_root) == dir);

    CHECK(covers_enabled());
    covers_set_enabled(false);
    CHECK(!covers_enabled());
    covers_set_enabled(true);
    CHECK(covers_enabled());

    /* a song whose picture is in the cache: the search finds it with no request */
    wchar_t song_path[MAX_PATH * 2], pic[MAX_PATH * 2];
    fx_file(L"Daft Punk - Get Lucky.mp3", "not really audio");
    fx_path(song_path, L"Daft Punk - Get Lucky.mp3");
    CoverSong s = { "Daft Punk", "Get Lucky", 0 };
    _snwprintf(pic, MAX_PATH * 2, L"%ls\\k-%016llx.jpg", dir, (unsigned long long)covers_song_hash(&s));
    static const unsigned char jpeg[2048] = { 0xFF, 0xD8, 0xFF, 0xE0 };
    write_bytes(pic, jpeg, sizeof jpeg);

    wchar_t got[MAX_PATH * 2];
    CHECK(!covers_cached(song_path, 16, 1234, got, MAX_PATH * 2));   /* the player did not see the file yet */
    covers_start(song_path, 16, 1234, NULL);   /* no tags: the file name gives the song */
    CHECK(wait_for(got, MAX_PATH * 2) == COVERS_FOUND);
    CHECK_WSTR(got, pic);

    /* now the file list finds it; a changed file does not get it (the memory of a miss lasts 3 seconds) */
    wchar_t upper[MAX_PATH * 2];
    wcscpy(upper, song_path);
    _wcsupr(upper);
    Sleep(3100);
    CHECK(covers_cached(upper, 16, 1234, got, MAX_PATH * 2));   /* the case of the path does not count */
    CHECK_WSTR(got, pic);
    CHECK(!covers_cached(song_path, 17, 1234, got, MAX_PATH * 2));
    CHECK(!covers_cached(song_path, 16, 9999, got, MAX_PATH * 2));

    /* tags come first: a song with other tags in the same file */
    CoverSong tags = { "Daft Punk", "Get Lucky (Radio Edit)", 0 };
    wchar_t pic2[MAX_PATH * 2];
    _snwprintf(pic2, MAX_PATH * 2, L"%ls\\k-%016llx.jpg", dir, (unsigned long long)covers_song_hash(&tags));
    write_bytes(pic2, jpeg, sizeof jpeg);
    covers_start(song_path, 16, 5678, &tags);
    CHECK(wait_for(got, MAX_PATH * 2) == COVERS_FOUND);
    CHECK_WSTR(got, pic2);
}

#define CHECK_STR(a, b) do { if (strcmp((a), (b))) printf("    \"%s\" is not \"%s\"\n", (a), (b)); \
                             CHECK(!strcmp((a), (b))); } while (0)

/* The clean text, and loose keys (the words of the file name in any order). */
TEST(smart) {
    char out[256];
    CHECK(covers_clean("My Ordinary Life but slowed at best part", out, sizeof out));
    CHECK_STR(out, "my ordinary life");
    CHECK(covers_clean("Mask Off (Slowed + Reverb)", out, sizeof out) == false);   /* brackets go first */
    CHECK_STR(out, "mask off");
    CHECK(covers_clean("Blinding Lights - super slowed + reverb", out, sizeof out));
    CHECK_STR(out, "blinding lights");
    CHECK(covers_clean("Slowed + Reverb Heat Waves", out, sizeof out));
    CHECK_STR(out, "heat waves");
    CHECK(covers_clean("Heat Waves sped up", out, sizeof out));
    CHECK_STR(out, "heat waves");
    CHECK(covers_clean("Heat Waves nightcore version", out, sizeof out));
    CHECK_STR(out, "heat waves");
    CHECK(!covers_clean("Future - Mask Off Official Music Video", out, sizeof out));
    CHECK_STR(out, "future mask off");
    CHECK(!covers_clean("Starboy lyrics", out, sizeof out));
    CHECK_STR(out, "starboy");
    CHECK(!covers_clean("Video Games", out, sizeof out));   /* "video" only goes at the end */
    CHECK_STR(out, "video games");
    CHECK(!covers_clean("Mask Off prod Metro Boomin", out, sizeof out));
    CHECK_STR(out, "mask off");
    CHECK(!covers_clean("Lyrics", out, sizeof out));   /* nothing left: the text stays */
    CHECK_STR(out, "lyrics");

    /* the file name: a video id goes, and a loose key gets the words */
    CoverSong f;
    CHECK(covers_song_from_name("F:\\Music\\My Ordinary Life but slowed at best part [uKLSYlms_-s].mp3", &f));
    CHECK_STR(f.artist, "");
    CHECK_STR(f.title, "My Ordinary Life but slowed at best part");
    CHECK(covers_song_from_name("Mask off-Future.mp3", &f));
    CHECK_STR(f.title, "Mask off-Future");
    CHECK(covers_song_from_name("Artist \xE2\x80\x93 Song.mp3", &f));   /* an en dash */
    CHECK_STR(f.artist, "Artist");
    CHECK_STR(f.title, "Song");

    CoverSong mask = { "", "Mask off-Future", 204, true };
    CHECK(covers_match(&mask, "Future", "Mask Off", 204));
    CHECK(covers_match(&mask, "Future", "Mask Off", 300));      /* with the artist, the duration only ranks */
    CHECK(covers_match(&mask, "Future, Kendrick Lamar", "Mask Off (Remix)", 230));
    CHECK(!covers_match(&mask, "Someone", "Mask Off", 204));   /* "future" is not explained */
    CHECK(!covers_match(&mask, "Future", "Mask On", 204));
    CHECK(!covers_match(&mask, "Future", "Off", 204));         /* one word over with a title of one word */
    CHECK(covers_score(&mask, "Future", "Mask Off", 204) < covers_score(&mask, "Future", "Mask Off", 300));
    CoverSong rev = { "", "Future Mask Off", 0, true };
    CHECK(covers_match(&rev, "Future", "Mask Off", 204));       /* any order */

    CoverSong slow = { "", "My Ordinary Life but slowed at best part", 260, true };
    CHECK(covers_match(&slow, "The Living Tombstone", "My Ordinary Life", 222));   /* a changed version: no duration */
    CHECK(!covers_match(&slow, "The Living Tombstone", "My Life", 222));
    CoverSong plain = { "", "Bohemian Rhapsody", 355, true };
    CHECK(covers_match(&plain, "Queen", "Bohemian Rhapsody", 354));
    CHECK(!covers_match(&plain, "Queen", "Bohemian Rhapsody", 200));   /* title only: the duration counts */
    CoverSong one = { "", "Intro", 0, true };
    CHECK(!covers_match(&one, "Someone", "Intro", 100));   /* one word, no artist, no duration: too weak */

    /* tags of a changed version: the duration does not count */
    CoverSong tagged = { "The Living Tombstone", "My Ordinary Life (slowed)", 300, false };
    CHECK(covers_match(&tagged, "The Living Tombstone", "My Ordinary Life", 222));
    CoverSong tagged2 = { "", "My Ordinary Life slowed", 300, false };
    CHECK(covers_match(&tagged2, "The Living Tombstone", "My Ordinary Life", 222));

    /* loose URLs have the words with no field names, and a loose key has its own hash */
    char url[1024];
    CHECK(covers_url_deezer(&mask, url, sizeof url));
    CHECK(strstr(url, "q=mask%20off%20future") != NULL);
    CHECK(covers_url_itunes(&slow, url, sizeof url));
    CHECK(strstr(url, "term=my%20ordinary%20life") != NULL && !strstr(url, "slowed"));
    CoverSong strict = { "", "mask off future", 0, false };
    CoverSong loose = { "", "mask off future", 0, true };
    CHECK(covers_song_hash(&strict) != covers_song_hash(&loose));
}

/* The covers that the user chose: a copy in the cache, which wins over the cover from the internet. */
TEST(own) {
    wchar_t song[MAX_PATH * 2], other[MAX_PATH * 2], jpg[MAX_PATH * 2], png[MAX_PATH * 2], text[MAX_PATH * 2];
    wchar_t got[MAX_PATH * 2], first[MAX_PATH * 2], online[MAX_PATH * 2];
    fx_dir(L"Own");
    fx_file(L"Own\\Daft Punk - Get Lucky.mp3", "not really audio");
    fx_file(L"Own\\Other.mp3", "x");
    fx_path(song, L"Own\\Daft Punk - Get Lucky.mp3");
    fx_path(other, L"Own\\Other.mp3");
    fx_path(jpg, L"Own\\pic.jpg");
    fx_path(png, L"Own\\pic.png");
    fx_path(text, L"Own\\notes.txt");
    static const unsigned char jpeg[3000] = { 0xFF, 0xD8, 0xFF, 0xE0 };
    static const unsigned char pngb[1500] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    write_bytes(jpg, jpeg, sizeof jpeg);
    write_bytes(png, pngb, sizeof pngb);
    write_bytes(text, "hello", 5);

    CHECK(!covers_own(song, got, MAX_PATH * 2));
    CHECK(covers_set_own(song, text) == 0);   /* not a picture */
    CHECK(covers_set_own(song, L"C:\\no\\such\\picture.jpg") == -1);
    CHECK(!covers_own(song, got, MAX_PATH * 2));

    /* the song has a cover from the internet (cache test): the chosen cover wins at once */
    covers_start(song, 16, 1234, NULL);
    CHECK(wait_for(online, MAX_PATH * 2) == COVERS_FOUND);
    CHECK(covers_cached(song, 16, 1234, got, MAX_PATH * 2));
    CHECK(!covers_is_own(got));

    CHECK(covers_set_own(song, jpg) == 1);
    CHECK(covers_own(song, first, MAX_PATH * 2));
    CHECK(wcsstr(first, L"\\u-") != NULL && wcsstr(first, L".jpg") != NULL);
    CHECK(GetFileAttributesW(first) != INVALID_FILE_ATTRIBUTES);
    CHECK(covers_cached(song, 16, 1234, got, MAX_PATH * 2));
    CHECK_WSTR(got, first);
    CHECK(covers_is_own(got));
    CHECK(covers_cached(song, 99, 99, got, MAX_PATH * 2));   /* also after a change of the tags */
    CHECK(!covers_own(other, got, MAX_PATH * 2));

    /* a new picture has a new name, and the old copy goes */
    CHECK(covers_set_own(song, png) == 1);
    CHECK(covers_own(song, got, MAX_PATH * 2));
    CHECK(wcscmp(got, first) != 0);
    CHECK(wcsstr(got, L".png") != NULL);
    CHECK(GetFileAttributesW(first) == INVALID_FILE_ATTRIBUTES);
    CHECK(covers_cached(song, 16, 1234, first, MAX_PATH * 2));
    CHECK_WSTR(first, got);

    /* remove: the cover from the internet comes back */
    wchar_t copy[MAX_PATH * 2];
    wcscpy(copy, got);
    CHECK(covers_remove_own(song));
    CHECK(GetFileAttributesW(copy) == INVALID_FILE_ATTRIBUTES);
    CHECK(!covers_own(song, got, MAX_PATH * 2));
    CHECK(!covers_remove_own(song));
    CHECK(covers_cached(song, 16, 1234, got, MAX_PATH * 2));
    CHECK_WSTR(got, online);

    /* a record that names a file outside the cache folder is not used */
    wchar_t dir[MAX_PATH], record[MAX_PATH * 2];
    CHECK(covers_folder(dir, MAX_PATH));
    CHECK(covers_set_own(other, jpg) == 1);
    CHECK(covers_own(other, got, MAX_PATH * 2));
    const wchar_t *name = wcsrchr(got, L'\\') + 1;
    _snwprintf(record, MAX_PATH * 2, L"%ls\\%.18ls.txt", dir, name);   /* "u-<16 hex>" */
    write_bytes(record, "..\\..\\x.jpg\n", 12);
    CHECK(!covers_own(other, got, MAX_PATH * 2));
}

/* A 2 x 2 BMP: a format that the player cannot decode, so covers.c converts it. */
static void write_bmp(const wchar_t *path) {
    unsigned char b[70] = { 'B', 'M', 70 };
    b[10] = 54; b[14] = 40; b[18] = 2; b[22] = 2; b[26] = 1; b[28] = 24; b[34] = 16;
    for (int i = 54; i < 70; i++) b[i] = (unsigned char)(i * 37);
    write_bytes(path, b, sizeof b);
}

/* A picture next to the song, and pictures in other formats. */
TEST(beside) {
    wchar_t song[MAX_PATH * 2], side[MAX_PATH * 2], folder[MAX_PATH * 2], bmp[MAX_PATH * 2], got[MAX_PATH * 2];
    wchar_t out[MAX_PATH * 2];
    fx_dir(L"Side");
    fx_file(L"Side\\A Song.mp3", "x");
    fx_path(song, L"Side\\A Song.mp3");
    fx_path(side, L"Side\\A Song.webp");
    fx_path(folder, L"Side\\folder.png");
    fx_path(bmp, L"Side\\art.bmp");
    static const unsigned char jpeg[2000] = { 0xFF, 0xD8, 0xFF, 0xE0 };
    static const unsigned char pngb[1500] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };

    CHECK(!covers_beside(song, got, MAX_PATH * 2));
    CHECK(!covers_cached(song, 1, 1, got, MAX_PATH * 2));
    write_bytes(folder, pngb, sizeof pngb);
    CHECK(covers_beside(song, got, MAX_PATH * 2));
    CHECK_WSTR(got, folder);
    write_bytes(side, jpeg, sizeof jpeg);   /* "<song>.webp" comes before folder.png (here JPEG bytes in it) */
    CHECK(covers_beside(song, got, MAX_PATH * 2));
    CHECK_WSTR(got, side);
    CHECK(covers_cached(song, 2, 2, got, MAX_PATH * 2));
    CHECK_WSTR(got, side);
    CHECK(!covers_is_own(got));
    CHECK(covers_readable(side, out, MAX_PATH * 2));   /* JPEG bytes: the same file */
    CHECK_WSTR(out, side);

    /* another format: a JPEG copy in the cache */
    write_bmp(bmp);
    CHECK(covers_readable(bmp, out, MAX_PATH * 2));
    CHECK(wcsstr(out, L"\\t-") != NULL);
    HANDLE h = CreateFileW(out, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    unsigned char head[4] = { 0 };
    DWORD n = 0;
    if (h != INVALID_HANDLE_VALUE) { ReadFile(h, head, 4, &n, NULL); CloseHandle(h); }
    CHECK(n == 4 && covers_is_picture(head, 4));

    /* "Add cover art" with that format: a JPEG, and it wins over the picture next to the song */
    CHECK(covers_set_own(song, bmp) == 1);
    CHECK(covers_own(song, got, MAX_PATH * 2));
    CHECK(wcsstr(got, L".jpg") != NULL);
    CHECK(covers_cached(song, 2, 2, out, MAX_PATH * 2));
    CHECK_WSTR(out, got);
    CHECK(covers_remove_own(song));
}

/* ---- YouTube, with tests/ytdlp_stub.c in the place of yt-dlp and a folder of this test as its answers ---- */

static wchar_t stub_dir[MAX_PATH * 2];

static void answer(const wchar_t *name, const char *text) {
    wchar_t path[MAX_PATH * 3];
    _snwprintf(path, MAX_PATH * 3, L"%ls\\%ls", stub_dir, name);
    if (text) write_bytes(path, text, strlen(text));
    else DeleteFileW(path);
}

/* The calls since the last look. -1: one of them had a wrong option. */
static int calls(void) {
    wchar_t path[MAX_PATH * 3];
    char text[4096] = "";
    _snwprintf(path, MAX_PATH * 3, L"%ls\\calls.txt", stub_dir);
    FILE *f = _wfopen(path, L"rb");
    if (f) { text[fread(text, 1, sizeof text - 1, f)] = 0; fclose(f); }
    DeleteFileW(path);
    int n = 0;
    for (const char *c = text; *c; c++) n += *c == '\n';
    return strstr(text, "bad:") ? -1 : n;
}

/* Stops when the program runs: it writes its call first. After 20 seconds in any case. */
static bool stop_started(void *ctx) {
    wchar_t path[MAX_PATH * 3];
    _snwprintf(path, MAX_PATH * 3, L"%ls\\calls.txt", stub_dir);
    WIN32_FILE_ATTRIBUTE_DATA d;
    DWORD *at = ctx;
    bool runs = GetFileAttributesExW(path, GetFileExInfoStandard, &d) && d.nFileSizeLow;
    if (!runs && GetTickCount() - *at < 20000) return false;
    *at = GetTickCount();
    return true;
}

static void upload(const char *id, const char *title, const char *track, int length) {
    char text[1024];
    wchar_t name[32];
    snprintf(text, sizeof text, "{\"id\": \"%s\", \"title\": \"%s\", \"channel\": \"Mira Vale\", \"duration\": %d, \"description\": \"%s\", %s%s%s"
             "\"thumbnails\": [{\"url\": \"https://i.ytimg.com/vi/%s/hq720.jpg\", \"height\": 720}]}", id, title, length, track ? "Provided to YouTube by X" : "A video",
             track ? "\"artist\": \"Mira Vale\", \"album\": \"Paper Suns\", \"track\": \"" : "", track ? track : "", track ? "\", " : "", id);
    _snwprintf(name, 32, L"%hs.json", id);
    answer(name, text);
}


/* With no server for the pictures (CONQUEROR_WEB_SERVER is empty), a search stops before the picture: the records and the calls are what counts here.
 * tests/bare_player/covers_youtube.test has a server. */
TEST(youtube) {
    wchar_t exe[MAX_PATH * 2], song[MAX_PATH * 2], other[MAX_PATH * 2], pic[MAX_PATH * 2], dir[MAX_PATH], rec[MAX_PATH * 2];
    GetModuleFileNameW(NULL, exe, MAX_PATH * 2);
    wcscpy(wcsrchr(exe, L'\\') + 1, L"ytdlp_stub" PLAT_EXE);
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) { printf("  no ytdlp_stub\n"); CHECK(false); return; }
    fx_dir(L"yt");
    fx_dir(L"songs");
    fx_path(stub_dir, L"yt");
    char u8[MAX_PATH * 4];
    WideCharToMultiByte(CP_UTF8, 0, stub_dir, -1, u8, sizeof u8, NULL, NULL);
    _putenv_s("YTDLP_STUB_DIR", u8);
    SetEnvironmentVariableW(L"YTDLP_STUB_DIR", stub_dir);
    SetEnvironmentVariableW(L"CONQUEROR_YTDLP", exe);
    _putenv("BARE_TEST=x");
    fx_file(L"songs\\Mira Vale - Slow Neon.mp3", "x");
    fx_path(song, L"songs\\Mira Vale - Slow Neon.mp3");
    CoverSong tags = { "Mira Vale", "Slow Neon", 47 };
    CHECK(covers_folder(dir, MAX_PATH));

    answer(L"search.json", "{\"entries\": [{\"id\": \"aaaaaaaaaaA\", \"title\": \"Slow Neon\"}, {\"id\": \"aaaaaaaaaaE\", \"title\": \"Slow Neon (Live)\"}, {\"id\": \"aaaaaaaaaaI\", \"title\": \"Slow Neon\"}]}");
    upload("aaaaaaaaaaA", "Slow Neon", "Slow Neon", 90);      /* a wrong length; "I" is not there */

    covers_set_youtube(false);
    CHECK(!covers_youtube_enabled() && covers_enabled());
    covers_find(song, 1, 1, &tags, NULL, NULL, pic, MAX_PATH * 2);
    covers_set_youtube(true);
    covers_set_enabled(false);
    CHECK(!covers_youtube_enabled());
    covers_find(song, 1, 1, &tags, NULL, NULL, pic, MAX_PATH * 2);
    covers_set_enabled(true);
    CHECK(covers_youtube_enabled());
    CHECK(calls() == 0);                                        /* both switches */
    CHECK(covers_find(song, 1, 1, NULL, NULL, NULL, pic, MAX_PATH * 2) != COVERS_FOUND);
    CHECK(calls() == 0);                                        /* no length */

    DWORD soon = GetTickCount();
    answer(L"wait", "x");
    CHECK(covers_find(song, 1, 1, &tags, stop_started, &soon, pic, MAX_PATH * 2) == COVERS_BUSY);
    CHECK(GetTickCount() - soon < 5000);
    answer(L"wait", NULL);
    CHECK(calls() == 1);

    answer(L"offline", "x");
    CHECK(covers_find(song, 1, 1, &tags, NULL, NULL, pic, MAX_PATH * 2) != COVERS_FOUND);
    answer(L"offline", NULL);
    CHECK(calls() == 1);                                        /* no record, no pause: it asks again */
    CHECK(covers_find(song, 1, 1, &tags, NULL, NULL, pic, MAX_PATH * 2) != COVERS_FOUND);
    CHECK(calls() == 3);                                        /* the search and two uploads */
    CHECK(covers_find(song, 1, 1, &tags, NULL, NULL, pic, MAX_PATH * 2) != COVERS_FOUND);
    CHECK(calls() == 0);                                        /* "none" */

    /* the ID in the name: no search */
    upload("bbbbbbbbbbA", "Mira Vale - Glass Garden (Official Video)", NULL, 54);
    fx_file(L"songs\\Glass Garden [bbbbbbbbbbA].mp3", "x");
    fx_path(other, L"songs\\Glass Garden [bbbbbbbbbbA].mp3");
    char id[12];
    CHECK(covers_video_id(other, id) && !strcmp(id, "bbbbbbbbbbA"));
    CoverSong only = { "", "Glass Garden", 55 };
    CHECK(covers_find(other, 1, 1, &only, NULL, NULL, pic, MAX_PATH * 2) != COVERS_FOUND);   /* no server for the picture */
    CHECK(calls() == 1);
    CHECK(covers_find(other, 1, 1, &only, NULL, NULL, pic, MAX_PATH * 2) != COVERS_FOUND);
    CHECK(calls() == 0);                                        /* the data of the upload stay */

    /* a cover of YouTube that is wrong goes, and YouTube is not asked again */
    CoverSong again = { "Mira Vale", "Afterglow", 61 };
    unsigned long long h = covers_song_hash(&again);
    static const unsigned char jpeg[2048] = { 0xFF, 0xD8, 0xFF, 0xE0 };
    _snwprintf(pic, MAX_PATH * 2, L"%ls\\k-%016llx.jpg", dir, h);
    write_bytes(pic, jpeg, sizeof jpeg);
    _snwprintf(rec, MAX_PATH * 2, L"%ls\\y-%016llx.txt", dir, h);
    write_bytes(rec, "album aaaaaaaaaaM\n", 18);
    wchar_t got[MAX_PATH * 2];
    CHECK(covers_find(song, 5, 5, &again, NULL, NULL, got, MAX_PATH * 2) == COVERS_FOUND);
    CHECK(covers_source(got) == COVERS_FROM_YOUTUBE);
    covers_reject(song, 5, 5);
    CHECK(GetFileAttributesW(pic) == INVALID_FILE_ATTRIBUTES);
    CHECK(covers_find(song, 6, 6, &again, NULL, NULL, got, MAX_PATH * 2) != COVERS_FOUND);
    CHECK(calls() == 0);

    /* YouTube wants to know if this is a person: a pause for all songs */
    CoverSong third = { "Mira Vale", "Paper Suns", 40 };
    answer(L"bot", "x");
    CHECK(covers_find(song, 7, 7, &third, NULL, NULL, got, MAX_PATH * 2) != COVERS_FOUND);
    answer(L"bot", NULL);
    CHECK(calls() == 1);
    CHECK(covers_find(song, 7, 7, &third, NULL, NULL, got, MAX_PATH * 2) != COVERS_FOUND);
    CHECK(calls() == 0);
    _snwprintf(rec, MAX_PATH * 2, L"%ls\\y-pause.txt", dir);
    DeleteFileW(rec);

    /* the limit of the day */
    char text[64] = "";
    _snwprintf(rec, MAX_PATH * 2, L"%ls\\y-budget.txt", dir);
    FILE *f = _wfopen(rec, L"rb");
    CHECK(f != NULL);
    if (f) { text[fread(text, 1, 63, f)] = 0; fclose(f); }
    unsigned long long day = 0;
    int count = 0;
    CHECK(sscanf(text, "%llu %d", &day, &count) == 2 && count == 7);
    snprintf(text, sizeof text, "%llu 600\n", day);
    write_bytes(rec, text, strlen(text));
    CHECK(covers_find(song, 7, 7, &third, NULL, NULL, got, MAX_PATH * 2) != COVERS_FOUND);
    CHECK(calls() == 0);
    snprintf(text, sizeof text, "%llu 600\n", day - 1);         /* the count of yesterday */
    write_bytes(rec, text, strlen(text));
    answer(L"search.json", "an old version prints no JSON");
    CHECK(covers_find(song, 7, 7, &third, NULL, NULL, got, MAX_PATH * 2) != COVERS_FOUND);
    CHECK(calls() == 1);
    CHECK(covers_find(song, 7, 7, &third, NULL, NULL, got, MAX_PATH * 2) != COVERS_FOUND);
    CHECK(calls() == 0);                                        /* a pause too */
    SetEnvironmentVariableW(L"CONQUEROR_YTDLP", NULL);
    _putenv("BARE_TEST=");
}

/* CONQUEROR_COVERS_LIVE=youtube: the real YouTube with well-known songs, one with its ID and the others by a search. It prints what it finds. */
TEST(live_youtube) {
    char on[16] = "";
    if (!GetEnvironmentVariableA("CONQUEROR_COVERS_LIVE", on, sizeof on) || strcmp(on, "youtube")) { printf("  (skipped)\n"); return; }
    static const CoverSong songs[] = {
        { "Queen", "Bohemian Rhapsody", 354 }, { "Daft Punk", "Get Lucky", 369 }, { "Adele", "Hello", 295 }, { "Nirvana", "Come As You Are", 219 },
        { "Miles Davis", "So What", 562 }, { "Radiohead", "Creep", 238 }, { "a-ha", "Take On Me", 225 }, { "The Weeknd", "Blinding Lights", 200 },
        { "\xE5\xAE\x87\xE5\xA4\x9A\xE7\x94\xB0\xE3\x83\x92\xE3\x82\xAB\xE3\x83\xAB", "First Love", 258 }, { "Kishore Kumar", "Roop Tera Mastana", 224 },
        { "Fairuz", "Nassam Alayna El Hawa", 244 }, { "Dua Lipa", "Levitating", 203 }, { "Toto", "Africa", 100 } };   /* the last one has a wrong length */
    static const char *const said[] = { "found", "none", "later", "stopped" };
    int found = 0, n = (int)(sizeof songs / sizeof *songs);
    wchar_t pause[MAX_PATH * 2];
    fx_path(pause, L"covers\\y-pause.txt");   /* from the test before */
    DeleteFileW(pause);
    CHECK(ytcover_ready());
    for (int i = 0; i < n; i++) {
        uint64_t h = 0;
        YtAnswer a = ytcover_find("", 0, &songs[i], &h, NULL, NULL);
        printf("  %s, %s: %s k-%016llx\n", songs[i].artist, songs[i].title, said[a], (unsigned long long)h);
        found += a == YT_FOUND;
        if (i == n - 1) CHECK(a == YT_NONE);
    }
    uint64_t h = 0;
    CHECK(ytcover_find("BSTsnWoslP4", 354, NULL, &h, NULL, NULL) == YT_FOUND && ytcover_source(h) == COVERS_FROM_YOUTUBE);
    CHECK(ytcover_find("dQw4w9WgXcQ", 213, NULL, &h, NULL, NULL) == YT_FOUND && ytcover_source(h) == COVERS_FROM_VIDEO);
    wchar_t dir[MAX_PATH];
    covers_folder(dir, MAX_PATH);
    printf("  %d of %d found. The pictures are in %ls. Press Enter.\n", found, n - 1, dir);
    fflush(stdout);
    if (GetEnvironmentVariableA("CONQUEROR_COVERS_KEEP", on, sizeof on)) getchar();
}

/* CONQUEROR_COVERS_LIVE=1: the real sources. */
TEST(live) {
    char on[8];
    if (!GetEnvironmentVariableA("CONQUEROR_COVERS_LIVE", on, sizeof on) || strcmp(on, "1")) { printf("  (skipped)\n"); return; }
    wchar_t path[MAX_PATH * 2], got[MAX_PATH * 2];
    fx_dir(L"Live");
    fx_file(L"Live\\x.mp3", "x");
    fx_path(path, L"Live\\x.mp3");
    CoverSong s = { "Daft Punk", "Get Lucky", 0 };
    covers_start(path, 1, 1, &s);
    CoversState st = COVERS_BUSY;
    for (int i = 0; i < 6000 && st == COVERS_BUSY; i++) { Sleep(10); st = covers_poll(got, MAX_PATH * 2); }
    printf("  state %d, picture %ls\n", (int)st, got);
    CHECK(st == COVERS_FOUND);
    CoverSong nothing = { "Qzxv Nonexistent Band", "Wvxq Not A Song", 0 };
    covers_start(path, 2, 2, &nothing);
    st = COVERS_BUSY;
    for (int i = 0; i < 6000 && st == COVERS_BUSY; i++) { Sleep(10); st = covers_poll(got, MAX_PATH * 2); }
    printf("  state %d for a song that does not exist\n", (int)st);
    CHECK(st == COVERS_NOT_FOUND);
    /* names that need the loose key (no tags) */
    const wchar_t *names[] = { L"Live\\My Ordinary Life but slowed at best part [uKLSYlms_-s].mp3", L"Live\\Mask off-Future.mp3" };
    for (int i = 0; i < 2; i++) {
        fx_file(names[i], "x");
        fx_path(path, names[i]);
        covers_start(path, 3 + i, 3 + i, NULL);
        st = COVERS_BUSY;
        for (int j = 0; j < 6000 && st == COVERS_BUSY; j++) { Sleep(10); st = covers_poll(got, MAX_PATH * 2); }
        printf("  state %d, picture %ls for %ls\n", (int)st, got, names[i]);
        CHECK(st == COVERS_FOUND);
    }
}

static bool counted_stop(void *ctx) { ++*(int *)ctx; return true; }

/* Requests that stop at once use no turn. No request goes to the network. */
TEST(stopped_turns) {
    int asked = 0;
    for (int i = 0; i < 40; i++) {
        PlatHttpResult r;
        CHECK(web_get("https://itunes.apple.com/search", 1000, counted_stop, &asked, &r) == WEB_NONE);
    }
    CHECK(asked == 40);   /* a host with more than a minute of turns before this one is not asked */
}

int main(void) {
    fx_begin(L"covers");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", fixture_root);
    RUN(json_values);
    RUN(normalise);
    RUN(song_from_name);
    RUN(match);
    RUN(smart);
    RUN(urls);
    RUN(answers);
    RUN(cache);
    RUN(own);
    RUN(beside);
    RUN(youtube);
    RUN(stopped_turns);
    RUN(live_youtube);
    RUN(live);
    covers_shutdown();
    fx_end();
    return TEST_EXIT();
}
