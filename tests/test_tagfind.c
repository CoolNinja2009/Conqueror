/* test_tagfind.c: the rules for tags from the music databases (src/tagfind.c). No requests. */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "tagfind.h"

static TagWant want(const char *artist, const char *title, const char *album, double length) {
    TagWant w = { .length = length };
    snprintf(w.have.artist, sizeof w.have.artist, "%s", artist);
    snprintf(w.have.title, sizeof w.have.title, "%s", title);
    snprintf(w.have.album, sizeof w.have.album, "%s", album);
    return w;
}
static TagHit hit(TagSource source, const char *artist, const char *title, const char *album, double length, int year) {
    TagHit h = { .source = source, .length = length };
    snprintf(h.tags.artist, sizeof h.tags.artist, "%s", artist);
    snprintf(h.tags.title, sizeof h.tags.title, "%s", title);
    snprintf(h.tags.album, sizeof h.tags.album, "%s", album);
    snprintf(h.tags.album_artist, sizeof h.tags.album_artist, "%s", artist);
    h.tags.year = year;
    return h;
}
static TagMatch match(const char *a, const char *t, double len, const char *ha, const char *ht, double hlen) {
    TagWant w = want(a, t, "", len);
    TagHit h = hit(TAG_ITUNES, ha, ht, "Album", hlen, 2000);
    return tagfind_match(&w, &h);
}

TEST(a_strong_match_needs_names_and_length) {
    CHECK(match("Mira Vale", "Paper Suns", 200, "Mira Vale", "Paper Suns", 201) == TAG_STRONG);
    CHECK(match("mira  vale", "paper suns!", 200, "Mira Vale", "Paper Suns", 201) == TAG_STRONG);
    CHECK(match("Mira Vale", "Paper Suns", 200, "Mira Vale", "Paper Suns", 207) == TAG_WEAK);
    CHECK(match("Mira Vale", "Paper Suns", 200, "Mira Vale", "Paper Suns", 240) == TAG_NONE);
    CHECK(match("Mira Vale", "Paper Suns", 0, "Mira Vale", "Paper Suns", 240) == TAG_WEAK);
    CHECK(match("Mira Vale", "Paper Suns", 200, "Mira Vale", "Paper Sun", 200) == TAG_NONE);
    CHECK(match("Mira Vale", "Go", 200, "Mira Vale", "Go On", 200) == TAG_NONE);
    CHECK(match("Mira Vale", "Paper Suns", 200, "Other Band", "Paper Suns", 200) == TAG_NONE);
    CHECK(match("", "Paper Suns", 200, "Other Band", "Paper Suns", 200) == TAG_WEAK);
    CHECK(match("", "Paper Suns", 0, "Other Band", "Paper Suns", 200) == TAG_NONE);
}

TEST(artists_in_other_forms) {
    CHECK(match("Quiet Harbour", "Low Tide", 100, "The Quiet Harbour", "Low Tide", 100) == TAG_STRONG);
    CHECK(match("Mira Vale feat. Oskar", "Low Tide", 100, "Mira Vale", "Low Tide", 100) == TAG_STRONG);
    CHECK(match("Mira Vale", "Low Tide", 100, "Mira Vale & Oskar", "Low Tide", 100) == TAG_STRONG);
    CHECK(match("Beyonc\xC3\xA9", "Low Tide", 100, "Beyonce", "Low Tide", 100) == TAG_STRONG);
    CHECK(match("Simon", "Low Tide", 100, "Simone", "Low Tide", 100) == TAG_NONE);
}

TEST(another_version_is_another_song) {
    CHECK(match("A Band", "Low Tide", 100, "A Band", "Low Tide (Live)", 100) == TAG_NONE);
    CHECK(match("A Band", "Low Tide (Live)", 100, "A Band", "Low Tide", 100) == TAG_NONE);
    CHECK(match("A Band", "Low Tide (Live)", 100, "A Band", "Low Tide - Live at Home", 100) == TAG_STRONG);
    CHECK(match("A Band", "Low Tide", 100, "A Band", "Low Tide (Acoustic)", 100) == TAG_NONE);
    CHECK(match("A Band", "Low Tide (Slowed + Reverb)", 120, "A Band", "Low Tide", 120) == TAG_NONE);
    CHECK(match("A Band", "Low Tide", 100, "A Band", "Low Tide (2011 Remaster)", 100) == TAG_STRONG);
    CHECK(match("A Band", "Low Tide - 2011 Remaster", 100, "A Band", "Low Tide", 100) == TAG_STRONG);
    CHECK(match("A Band", "Low Tide (Original Mix)", 100, "A Band", "Low Tide", 100) == TAG_STRONG);
    CHECK(match("A Band", "Live Forever", 100, "A Band", "Live Forever", 100) == TAG_STRONG);
    CHECK(match("A Band", "Low Tide", 100, "A Band Karaoke", "Low Tide", 100) == TAG_NONE);
    TagWant w = want("A Band", "Low Tide", "", 100);
    TagHit h = hit(TAG_ITUNES, "A Band", "Low Tide", "A Tribute to A Band", 100, 2000);
    CHECK(tagfind_match(&w, &h) == TAG_NONE);
    h = hit(TAG_ITUNES, "A Band", "Low Tide", "Live in Rome", 100, 2000);
    CHECK(tagfind_match(&w, &h) == TAG_WEAK);
}

TEST(names_of_files) {
    TagWant w = want("", "", "", 100);
    CHECK(tagfind_from_name(&w, "C:\\Music\\03 Mira Vale - Paper Suns.mp3"));
    CHECK(!strcmp(w.have.artist, "Mira Vale") && !strcmp(w.have.title, "Paper Suns"));
    w = want("Unknown Artist", "Track 03", "Unknown Album", 100);
    CHECK(tagfind_from_name(&w, "C:\\Music\\Paper Suns.mp3"));
    CHECK(!w.have.artist[0] && !w.have.album[0] && !strcmp(w.have.title, "Paper Suns"));
    char url[2048];
    CHECK(!tagfind_url(TAG_ITUNES, &w, url, sizeof url));   /* a title alone is too little */
    w = want("Mira Vale", "Paper Suns", "", 100);
    CHECK(!tagfind_from_name(&w, "C:\\Private\\Someone - Else.mp3"));
    CHECK(tagfind_url(TAG_ITUNES, &w, url, sizeof url) && strstr(url, "term=mira%20vale%20paper%20suns") && !strstr(url, "Private"));
    CHECK(tagfind_url(TAG_MUSICBRAINZ, &w, url, sizeof url) && strstr(url, "recording%3A%22paper%20suns%22"));
}

TEST(the_album_must_be_clear) {
    TagPick p;
    TagWant w = want("Mira Vale", "Slow Neon", "", 200);
    TagHit h[4];
    h[0] = hit(TAG_ITUNES, "Mira Vale", "Slow Neon", "Paper Suns", 200, 2019);
    snprintf(h[0].tags.genre, sizeof h[0].tags.genre, "Electronic");
    h[0].tags.track = 2;
    tagfind_choose(&w, h, 1, "", &p);
    CHECK(p.match == TAG_STRONG && (p.sure & TAG_ALBUM) && p.tags.track == 2 && p.tags.year == 2019);
    /* two albums, one database: the title and the genre are sure, the album is not */
    h[1] = hit(TAG_ITUNES, "Mira Vale", "Slow Neon", "Best of", 200, 2022);
    tagfind_choose(&w, h, 2, "", &p);
    CHECK(p.match == TAG_STRONG && !(p.sure & TAG_ALBUM) && (p.sure & TAG_GENRE) && !(p.sure & TAG_YEAR));
    /* both databases agree */
    h[2] = hit(TAG_MUSICBRAINZ, "Mira Vale", "Slow Neon", "Paper Suns", 201, 2018);
    tagfind_choose(&w, h, 3, "", &p);
    CHECK((p.sure & TAG_ALBUM) && !strcmp(p.tags.album, "Paper Suns") && p.tags.year == 2018 && !strcmp(p.tags.genre, "Electronic"));
    /* the folder is the other album */
    tagfind_choose(&w, h, 2, "Best Of", &p);
    CHECK((p.sure & TAG_ALBUM) && !strcmp(p.tags.album, "Best of"));
    /* the file has an album that nobody knows: it stays, and so do year and track */
    w = want("Mira Vale", "Slow Neon", "My Mix", 200);
    tagfind_choose(&w, h, 3, "", &p);
    CHECK(p.match == TAG_STRONG && !(p.sure & (TAG_ALBUM | TAG_YEAR | TAG_TRACK)));
    CHECK(!(tagfind_changes(&w.have, &p, true) & TAG_ALBUM));
}

TEST(only_empty_fields_change_without_replace) {
    TagPick p;
    TagWant w = want("mira vale", "Slow Neon", "", 200);
    TagHit h = hit(TAG_ITUNES, "Mira Vale", "Slow Neon", "Paper Suns", 200, 2019);
    tagfind_choose(&w, &h, 1, "", &p);
    CHECK(tagfind_changes(&w.have, &p, false) == (TAG_ALBUM | TAG_ALBUM_ARTIST | TAG_YEAR));
    CHECK(tagfind_changes(&w.have, &p, true) == (TAG_ALBUM | TAG_ALBUM_ARTIST | TAG_YEAR | TAG_ARTIST));
    h.length = 207;   /* weak: nothing, also with replace */
    tagfind_choose(&w, &h, 1, "", &p);
    CHECK(p.match == TAG_WEAK && !tagfind_changes(&w.have, &p, true) && !p.sure);
    tagfind_choose(&w, NULL, 0, "", &p);
    CHECK(p.match == TAG_NONE && !tagfind_changes(&w.have, &p, true));
}

TEST(a_folder_votes_for_one_album) {
    TagWant w[3] = { want("Mira Vale", "One", "", 100), want("Mira Vale", "Two", "", 110), want("Mira Vale", "Three", "", 120) };
    TagHit h[5];
    int song[5] = { 0, 0, 1, 1, 2 };
    h[0] = hit(TAG_ITUNES, "Mira Vale", "One", "Best of", 100, 2020);
    h[1] = hit(TAG_ITUNES, "Mira Vale", "One", "Paper Suns", 100, 2019);
    h[2] = hit(TAG_ITUNES, "Mira Vale", "Two", "Paper suns", 110, 2019);
    h[3] = hit(TAG_ITUNES, "Mira Vale", "Two", "Hits", 110, 2021);
    h[4] = hit(TAG_ITUNES, "Mira Vale", "Three", "Paper Suns", 120, 2019);
    char album[256];
    CHECK(tagfind_vote(w, 3, h, song, 5, album, sizeof album) && tagfind_same(album, "Paper Suns"));
    CHECK(!tagfind_vote(w, 1, h, song, 2, album, sizeof album) && !album[0]);
}

TEST(answers) {
    static const char itunes[] =
        "{\"resultCount\":2,\"results\":[{\"wrapperType\":\"track\",\"kind\":\"song\",\"trackName\":\"Slow Neon\",\"artistName\":\"Mira Vale\","
        "\"collectionName\":\"Slow Neon - Single\",\"primaryGenreName\":\"Electronic\",\"releaseDate\":\"2018-03-02T08:00:00Z\",\"trackNumber\":1,"
        "\"trackTimeMillis\":200500,\"collectionId\":77,\"artworkUrl100\":\"https://x.example/a/100x100bb.jpg\"},{\"wrapperType\":\"collection\"}]}";
    static const char mb[] =
        "{\"recordings\":[{\"title\":\"Slow Neon\",\"length\":201000,\"artist-credit\":[{\"name\":\"Mira Vale\",\"joinphrase\":\" & \"},{\"name\":\"Oskar\"}],"
        "\"releases\":[{\"title\":\"Paper Suns\",\"status\":\"Official\",\"date\":\"2021\",\"release-group\":{\"id\":\"01234567-0123-0123-0123-0123456789ab\","
        "\"primary-type\":\"Album\"},\"media\":[{\"track\":[{\"number\":\"2\"}]}]},{\"title\":\"Paper Suns\",\"status\":\"Official\",\"date\":\"2019-05-01\","
        "\"release-group\":{\"primary-type\":\"Album\"}},{\"title\":\"Fake\",\"status\":\"Bootleg\"},{\"title\":\"Summer\",\"release-group\":{\"primary-type\":\"Album\","
        "\"secondary-types\":[\"Compilation\"]}}]},{\"title\":\"Slow Neon\",\"disambiguation\":\"live, 2020\",\"artist-credit\":[{\"name\":\"Mira Vale\"}],\"releases\":[{\"title\":\"Tour\"}]}]}";
    TagHit h[8];
    int n = tagfind_read(TAG_ITUNES, itunes, strlen(itunes), h, 8);
    CHECK(n == 1);
    CHECK(!strcmp(h[0].tags.album, "Slow Neon") && h[0].kind == TAG_KIND_SINGLE && h[0].tags.year == 2018 && h[0].album_id == 77 && h[0].length == 200.5);
    CHECK(!strcmp(h[0].picture, "https://x.example/a/1200x1200bb.jpg"));
    n = tagfind_read(TAG_MUSICBRAINZ, mb, strlen(mb), h, 8);
    CHECK(n == 3);
    CHECK(!strcmp(h[0].tags.artist, "Mira Vale & Oskar") && h[0].tags.year == 2019 && h[0].tags.track == 2 && h[0].kind == TAG_KIND_ALBUM);
    CHECK(strstr(h[0].picture, "release-group/01234567") != NULL);
    CHECK(h[1].kind == TAG_KIND_OTHER);
    CHECK(strstr(h[2].tags.title, "live") != NULL);
    /* a name that does not fit is not cut: the song or the field goes */
    char big[400], json[1400];
    memset(big, 'x', 299);
    big[299] = 0;
    n = snprintf(json, sizeof json, "{\"results\":[{\"kind\":\"song\",\"trackName\":\"%s\",\"artistName\":\"Mira Vale\"},"
                 "{\"kind\":\"song\",\"trackName\":\"One\",\"artistName\":\"Mira Vale\",\"collectionName\":\"%s\"}]}", big, big);
    CHECK(tagfind_read(TAG_ITUNES, json, (size_t)n, h, 8) == 1 && !strcmp(h[0].tags.title, "One") && !h[0].tags.album[0]);
    CHECK(tagfind_read(TAG_ITUNES, "<html>", 6, h, 8) == -1);
    CHECK(tagfind_read(TAG_ITUNES, "{\"error\":1}", 11, h, 8) == -1);
}

static bool useless(const char *path) { TagSet t = { 0 }; return tagfind_useless(&t, path); }

TEST(names_that_tell_nothing) {
    static const char *const no[] = { "track03.mp3", "Track 3.mp3", "Track_03.mp3", "01.mp3", "0012 - 3.mp3", "AUD-20240113-WA0007.mp3", "AUD_20240113_WA0007.m4a", "VID_20240113_101112.m4a",
        "Audio.mp3", "audio (2).mp3", "song.mp3", "Song 12.mp3", "rec001.wav", "Recording.m4a", "Recording (14).m4a", "New Recording 7.m4a", "voice-004.mp3", "file12.mp3", "Untitled.mp3",
        "unknown.mp3", "d41d8cd98f00b204e9800998ecf8427e.mp3", "123e4567-e89b-12d3-a456-426614174000.mp3", "___.mp3", "ab.mp3", "Unknown Track 5.mp3", "music/PTT-20240113-WA0001.opus" };
    static const char *const yes[] = { "Low Tide.mp3", "03 Low Tide.mp3", "Track of My Tears.mp3", "Song 2 Blur.mp3", "Voices.mp3", "The Quiet Harbour - 25.mp3", "Audioslave.mp3", "Recorder Song.mp3",
        "\xE6\xB5\xB7.mp3", "\xD9\x86.mp3", "facade.mp3", "Unknown Pleasures 1979 Side.mp3", "deadbeefcafe.mp3", "Untitled Love.mp3" };
    for (size_t i = 0; i < sizeof no / sizeof *no; i++) { if (!useless(no[i])) printf("  %s\n", no[i]); CHECK(useless(no[i])); }
    for (size_t i = 0; i < sizeof yes / sizeof *yes; i++) { if (useless(yes[i])) printf("  %s\n", yes[i]); CHECK(!useless(yes[i])); }
    TagSet t = want("Mira Vale", "", "", 0).have;
    CHECK(!tagfind_useless(&t, "track03.mp3"));                 /* an artist is something */
    t = want("", "Track 3", "", 0).have;
    CHECK(!tagfind_useless(&t, "Low Tide.mp3") && tagfind_useless(&t, "track03.mp3"));   /* the name of the file counts */
    t = want("", "AUD-20240113-WA0007", "", 0).have;
    CHECK(tagfind_useless(&t, "Low Tide.mp3"));
    t = want("", "Low Tide", "", 0).have;
    CHECK(!tagfind_useless(&t, "track03.mp3"));
}

int main(void) {
    RUN(a_strong_match_needs_names_and_length);
    RUN(artists_in_other_forms);
    RUN(another_version_is_another_song);
    RUN(names_of_files);
    RUN(the_album_must_be_clear);
    RUN(only_empty_fields_change_without_replace);
    RUN(a_folder_votes_for_one_album);
    RUN(answers);
    RUN(names_that_tell_nothing);
    return TEST_EXIT();
}
