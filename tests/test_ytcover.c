/* test_ytcover.c: the rules of the covers from YouTube (src/ytcover.c). No network and no yt-dlp. */
#include "test.h"

#include <stdlib.h>

#include "ytcover.h"

TEST(names) {
    char id[YT_ID];
    CHECK(ytcover_id("Made Up Song [dQw4w9WgXcQ].mp3", id) && !strcmp(id, "dQw4w9WgXcQ"));
    CHECK(ytcover_id("C:\\Music\\a.b [uKLSYlms_-s].opus", id) && !strcmp(id, "uKLSYlms_-s"));
    CHECK(ytcover_id("\xE6\xB5\xB7\xE3\x81\xAE\xE3\x81\x86\xE3\x81\x9F [dQw4w9WgXcQ].m4a", id));
    CHECK(ytcover_id("Song [Live] [dQw4w9WgXcQ].mp3", id));
    CHECK(ytcover_id("Song [dQw4w9WgXcQ]", id));
    static const char *const none[] = { "Song.mp3", "Song [dQw4w9WgXc].mp3", "Song [dQw4w9WgXcQQ].mp3", "Song [Remastered1].mp3", "Song [dQw4w9WgXcQ] x.mp3",
                                        "[dQw4w9WgXc!].mp3", "Song (dQw4w9WgXcQ).mp3", "", ".mp3", "Song [Remasters 1].mp3", "Song [Instrumental].mp3" };
    for (int i = 0; i < (int)(sizeof none / sizeof *none); i++) CHECK(!ytcover_id(none[i], id) && !id[0]);
    CHECK(ytcover_id_link("https://www.youtube.com/watch?v=dQw4w9WgXcQ", id) && !strcmp(id, "dQw4w9WgXcQ"));
    CHECK(ytcover_id_link("from https://youtu.be/dQw4w9WgXcQ?t=1", id));
    CHECK(!ytcover_id_link("https://www.youtube.com/watch?v=dQw4w9WgXcQQ", id));
    CHECK(!ytcover_id_link("https://example.com/watch?v=dQw4w9WgXcQ", id));
    CHECK(!ytcover_id_link("a note", id));
}

TEST(search) {
    char url[2048];
    CoverSong s = { "Mira Vale", "Slow Neon (Official Audio)", 47 };
    CHECK(ytcover_search(&s, url, sizeof url));
    CHECK(!strcmp(url, "https://music.youtube.com/search?q=mira%20vale%20slow%20neon#songs"));
    CHECK(ytcover_search(&(CoverSong){ "Mira Vale", "Slow Neon (Live)", 47 }, url, sizeof url) && strstr(url, "live"));
    CHECK(!ytcover_search(&(CoverSong){ "Mira Vale", "Slow Neon", 0 }, url, sizeof url));
    CHECK(!ytcover_search(&(CoverSong){ "", "Slow Neon", 47 }, url, sizeof url));
    CHECK(!ytcover_search(&(CoverSong){ "Mira Vale", "Slow Neon slowed", 47 }, url, sizeof url));
    CHECK(!ytcover_search(&(CoverSong){ "Mira Vale", "Slow Neon", 47, true }, url, sizeof url));
}

static int pick(const char *title, const char *json, char ids[3][YT_ID]) {
    CoverSong s = { "Mira Vale", "", 47 };
    snprintf(s.title, sizeof s.title, "%s", title);
    return ytcover_pick(json, strlen(json), &s, ids, 3);
}

TEST(results) {
    /* the shape of an answer of YouTube Music: no channel and no length */
    static const char *json = "{\"entries\": ["
        "{\"id\": \"aaaaaaaaaaA\", \"title\": \"Slow Neon (Live)\", \"channel\": null, \"duration\": null},"
        "{\"id\": \"aaaaaaaaaaE\", \"title\": \"Slow Neon (2011 Remaster)\"},"
        "{\"id\": \"aaaaaaaaaaI\", \"title\": \"Slow Neon - 2011 Remaster\"},"
        "{\"id\": \"aaaaaaaaaaM\", \"title\": \"Slow Neon Nights\"},"
        "{\"id\": \"UCaaaaaaaaaaaaaaaaaaaaaa\", \"title\": \"Slow Neon\"}, {\"title\": \"Slow Neon\"},"
        "{\"id\": \"aaaaaaaaaaQ\", \"title\": \"Slow Neon (feat. Oskar Lindqvist)\"}]}";
    char ids[3][YT_ID];
    CHECK(pick("Slow Neon", json, ids) == 3);
    CHECK(!strcmp(ids[0], "aaaaaaaaaaE") && !strcmp(ids[1], "aaaaaaaaaaQ") && !strcmp(ids[2], "aaaaaaaaaaI"));
    CHECK(pick("Slow Neon [Live]", json, ids) == 1 && !strcmp(ids[0], "aaaaaaaaaaA"));
    CHECK(pick("Slow", json, ids) == 0);
    CHECK(pick("Slow Neon", "{\"entries\": []}", ids) == 0);
    CHECK(pick("Slow Neon", "{}", ids) == -1);
    CHECK(pick("Slow Neon", "<html>", ids) == -1);
}

static const char album_track[] = "{\"id\": \"aaaaaaaaaaE\", \"title\": \"Slow Neon\", \"channel\": \"Mira Vale\", \"duration\": 47, \"release_year\": 2019,"
    "\"description\": \"Provided to YouTube by Made Up Records\\n\\nSlow Neon\", \"artist\": \"Mira Vale, Oskar Lindqvist\", \"track\": \"Slow Neon\", \"album\": \"Paper Suns\","
    "\"thumbnails\": [{\"url\": \"https://i.ytimg.com/vi/aaaaaaaaaaE/hq720.jpg?sqp=x\", \"height\": 720}, {\"url\": \"https://i.ytimg.com/vi_webp/aaaaaaaaaaE/maxresdefault.webp\", \"height\": 1080},"
    "{\"url\": \"https://i.ytimg.com/vi/aaaaaaaaaaE/maxresdefault.jpg\"}, {\"url\": \"https://example.com/a.jpg\", \"height\": 2000}, {\"url\": \"https://i.ytimg.com/vi/aaaaaaaaaaE/3.jpg\", \"height\": 90}]}";

TEST(proof) {
    YtFacts f;
    CHECK(ytcover_read(album_track, sizeof album_track - 1, &f));
    CHECK(f.album && f.length == 47 && f.year == 2019 && !strcmp(f.release, "Paper Suns"));
    CHECK(!strcmp(f.picture, "https://i.ytimg.com/vi/aaaaaaaaaaE/hq720.jpg?sqp=x"));
    CHECK(ytcover_proof(&(CoverSong){ "Mira Vale", "Slow Neon", 51 }, &f));
    CHECK(ytcover_proof(&(CoverSong){ "Mira Vale", "Slow Neon", 47, false, "Paper Suns (Deluxe)" }, &f));
    CHECK(!ytcover_proof(&(CoverSong){ "Mira Vale", "Slow Neon", 47, false, "Low Tide" }, &f));
    CHECK(!ytcover_proof(&(CoverSong){ "Mira Vale", "Slow Neon", 53 }, &f));
    CHECK(!ytcover_proof(&(CoverSong){ "Mira Vale", "Slow Neon", 0 }, &f));
    CHECK(!ytcover_proof(&(CoverSong){ "Mira Valentine", "Slow Neon", 47 }, &f));    /* a part of a word is not a name */
    CHECK(!ytcover_proof(&(CoverSong){ "Some Cover Band", "Slow Neon", 47 }, &f));
    CHECK(!ytcover_proof(&(CoverSong){ "Mira Vale", "Slow Neon (Live)", 47 }, &f));
    CHECK(!ytcover_proof(&(CoverSong){ "Mira Vale", "Slow", 47 }, &f));
    f.album = false;
    CHECK(!ytcover_proof(&(CoverSong){ "Mira Vale", "Slow Neon", 47 }, &f));
    static const char video[] = "{\"id\": \"aaaaaaaaaaI\", \"title\": \"Mira Vale - Slow Neon (Official Video)\", \"duration\": 60, \"description\": \"The video\", \"artist\": null}";
    CHECK(ytcover_read(video, sizeof video - 1, &f) && !f.album && !f.artist[0] && !f.picture[0]);
    CHECK(!ytcover_read("[]", 2, &f) && !ytcover_read("no", 2, &f));
}

static unsigned char *paint(int w, int h) {
    unsigned char *px = malloc((size_t)w * (size_t)h * 4);
    unsigned seed = 7;
    for (int i = 0; i < w * h * 4; i++) { seed = seed * 1103515245u + 12345u; px[i] = i % 4 == 3 ? 255 : (unsigned char)(seed >> 16); }
    return px;
}
static void box(unsigned char *px, int w, int x0, int y0, int x1, int y1) {
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) for (int c = 0; c < 3; c++) px[(y * w + x) * 4 + c] = (unsigned char)(40 + c * 9);
}

TEST(square) {
    int x, y, s;
    unsigned char *px = paint(1280, 720);
    CHECK(ytcover_square(px, 1280, 720, &x, &y, &s) == YT_CENTRE && x == 280 && y == 0 && s == 720);
    box(px, 1280, 0, 0, 280, 720);
    CHECK(ytcover_square(px, 1280, 720, &x, &y, &s) == YT_CENTRE);        /* one bar is not enough */
    box(px, 1280, 1000, 0, 1280, 720);
    CHECK(ytcover_square(px, 1280, 720, &x, &y, &s) == YT_COVER && x == 280 && y == 0 && s == 720);
    box(px, 1280, 0, 0, 1280, 720);
    CHECK(ytcover_square(px, 1280, 720, &x, &y, &s) == YT_NO_SQUARE);     /* blank */
    free(px);
    px = paint(480, 360);
    CHECK(ytcover_square(px, 480, 360, &x, &y, &s) == YT_CENTRE && s == 360 && x == 60 && y == 0);
    box(px, 480, 0, 0, 480, 45);
    box(px, 480, 0, 315, 480, 360);
    CHECK(ytcover_square(px, 480, 360, &x, &y, &s) == YT_CENTRE && s == 270 && x == 105 && y == 45);
    CHECK(ytcover_square(px, 480, 480 * 3 / 4, &x, &y, &s) != YT_COVER);
    CHECK(ytcover_square(px, 320, 320, &x, &y, &s) == YT_COVER && s == 320 && x == 0);
    CHECK(ytcover_square(px, 100, 100, &x, &y, &s) == YT_NO_SQUARE);
    CHECK(ytcover_square(px, 480, 270, &x, &y, &s) == YT_CENTRE);         /* bars or not: too small to be sure */
    free(px);
}

int main(void) {
    RUN(names);
    RUN(search);
    RUN(results);
    RUN(proof);
    RUN(square);
    return TEST_EXIT();
}
