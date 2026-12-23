/* test_libname.c: the names of films, episodes and songs (libname.h). Tables of names, then hostile input. */
#include "test.h"
#include "libname.h"

#include <stdlib.h>

#define O LIB_OTHER
#define F LIB_FILM
#define E LIB_EPISODE

typedef struct Video { const char *rel; int kind; const char *title; int year, season, ep, to; const char *part; } Video;

static const Video videos[] = {
    /* Films */
    { "Quiet Harbor (2014).mkv", F, "Quiet Harbor", 2014, 0, 0, 0, "" },
    { "Quiet.Harbor.2014.1080p.BluRay.x264-GRP.mkv", F, "Quiet Harbor", 2014, 0, 0, 0, "" },
    { "Quiet_Harbor_2014_720p.mp4", F, "Quiet Harbor", 2014, 0, 0, 0, "" },
    { "2001 A Space Odyssey (1968).mkv", F, "2001 A Space Odyssey", 1968, 0, 0, 0, "" },
    { "1917 (2019).mkv", F, "1917", 2019, 0, 0, 0, "" },
    { "1917.2019.1080p.mkv", F, "1917", 2019, 0, 0, 0, "" },
    { "Blade Runner 2049.mkv", O, "Blade Runner 2049", 0, 0, 0, 0, "" },
    { "Blade Runner 2049 (2017).mkv", F, "Blade Runner 2049", 2017, 0, 0, 0, "" },
    { "2012.mkv", O, "2012", 0, 0, 0, 0, "" },
    { "Charlotte's Web.mkv", O, "Charlotte's Web", 0, 0, 0, 0, "" },
    { "The Extended Family.mkv", O, "The Extended Family", 0, 0, 0, 0, "" },
    { "Cam.mkv", O, "Cam", 0, 0, 0, 0, "" },
    { "The Dual.avi", O, "The Dual", 0, 0, 0, 0, "" },
    { "Harbor Web 1080p.mkv", F, "Harbor", 0, 0, 0, 0, "" },
    { "Harbor.EXTENDED.REPACK.1080p.mkv", F, "Harbor", 0, 0, 0, 0, "" },
    { "Harbor 2010 Directors Cut.mkv", F, "Harbor", 2010, 0, 0, 0, "" },
    { "Harbor.WEB-DL.DDP5.1.H.264.mkv", F, "Harbor", 0, 0, 0, 0, "" },
    { "Harbor [1080p] [1A2B3C4D].mkv", F, "Harbor", 0, 0, 0, 0, "" },
    { "[Group] Harbor [2011].mkv", F, "Harbor", 2011, 0, 0, 0, "" },
    { "Harbor (1080p BluRay).mkv", F, "Harbor", 0, 0, 0, 0, "" },
    { "Tool 2.0.mp4", O, "Tool 2.0", 0, 0, 0, 0, "" },
    { "Mr. Quiet.mkv", O, "Mr. Quiet", 0, 0, 0, 0, "" },
    { "Harbor (Again) (2001).mkv", F, "Harbor (Again)", 2001, 0, 0, 0, "" },
    { "Heat Wave (1995)/movie.mkv", F, "Heat Wave", 1995, 0, 0, 0, "" },
    { "films\\Heat Wave (1995)\\hw-1080p.mkv", F, "Heat Wave", 1995, 0, 0, 0, "" },
    { "The Sample (2014).mkv", F, "The Sample", 2014, 0, 0, 0, "" },
    { "Trailer Park Nights (2006).mkv", F, "Trailer Park Nights", 2006, 0, 0, 0, "" },
    { "VID_20240611_181500.mp4", O, "VID 20240611 181500", 0, 0, 0, 0, "" },
    { "2024-06-11.mp4", O, "2024-06-11", 0, 0, 0, 0, "" },
    { "Party 2024.06.11.mp4", O, "Party 2024 06 11", 0, 0, 0, 0, "" },
    { "Screen 1920x1080.mp4", O, "Screen 1920x1080", 0, 0, 0, 0, "" },
    { "Screen 1280x720 x264.mp4", F, "Screen 1280x720", 0, 0, 0, 0, "" },
    { "Space Saga Episode 1 (1999).mkv", F, "Space Saga Episode 1", 1999, 0, 0, 0, "" },
    { "1080p.BluRay.x264.mkv", F, "1080p.BluRay.x264", 0, 0, 0, 0, "" },
    { "noextension", O, "noextension", 0, 0, 0, 0, "" },
    /* Episodes */
    { "Night Desk S01E02.mkv", E, "Night Desk", 0, 1, 2, 2, "" },
    { "night.desk.s1e2.720p.mkv", E, "night desk", 0, 1, 2, 2, "" },
    { "Night.Desk.S01.E02.mkv", E, "Night Desk", 0, 1, 2, 2, "" },
    { "Night Desk S01 E02.mkv", E, "Night Desk", 0, 1, 2, 2, "" },
    { "Night Desk S01.E02.mkv", E, "Night Desk", 0, 1, 2, 2, "" },
    { "Night Desk S01E02E03.mkv", E, "Night Desk", 0, 1, 2, 3, "" },
    { "Night Desk S01E02-E03.mkv", E, "Night Desk", 0, 1, 2, 3, "" },
    { "Night Desk S01E02-03.mkv", E, "Night Desk", 0, 1, 2, 3, "" },
    { "Night Desk 1x02.mkv", E, "Night Desk", 0, 1, 2, 2, "" },
    { "Night Desk 1x02-1x03.mkv", E, "Night Desk", 0, 1, 2, 3, "" },
    { "Night Desk Season 1 Episode 2.mkv", E, "Night Desk", 0, 1, 2, 2, "" },
    { "Night.Desk.S02E05.The.Long.Call.1080p.WEB.h264-GRP.mkv", E, "Night Desk", 0, 2, 5, 5, "The Long Call" },
    { "Night Desk - S02E05 - The Long Call.mkv", E, "Night Desk", 0, 2, 5, 5, "The Long Call" },
    { "Night Desk 2015 S01E01.mkv", E, "Night Desk", 2015, 1, 1, 1, "" },
    { "Night Desk (2015)/Season 1/S01E01.mkv", E, "Night Desk", 2015, 1, 1, 1, "" },
    { "Night Desk (2015)/Season 1/Night Desk S01E01.mkv", E, "Night Desk", 2015, 1, 1, 1, "" },
    { "Night Desk/S01/E02 - Alarm.mkv", E, "Night Desk", 0, 1, 2, 2, "Alarm" },
    { "Night Desk/S03/02 - Alarm.mkv", E, "Night Desk", 0, 3, 2, 2, "Alarm" },
    { "Night Desk/Season 2/07.mkv", E, "Night Desk", 0, 2, 7, 7, "" },
    { "Night Desk/Season 2/02. Alarm.mkv", E, "Night Desk", 0, 2, 2, 2, "Alarm" },
    { "Night Desk/Specials/Episode 3.mkv", E, "Night Desk", 0, 0, 3, 3, "" },
    { "Night Desk\\Series 2\\Ep05.mkv", E, "Night Desk", 0, 2, 5, 5, "" },
    { "Night.Desk.S01.1080p.WEB/S01E04.mkv", E, "Night Desk", 0, 1, 4, 4, "" },
    { "Night Desk Episode 5.mkv", E, "Night Desk", 0, 1, 5, 5, "" },
    { "Night Desk Ep05.mkv", E, "Night Desk", 0, 1, 5, 5, "" },
    { "Night Desk E05.mkv", E, "Night Desk", 0, 1, 5, 5, "" },
    { "[Group] Show Name - 05 [1080p].mkv", E, "Show Name", 0, 1, 5, 5, "" },
    { "Show Name - 05v2.mkv", E, "Show Name", 0, 1, 5, 5, "" },
    { "Show.US.S01E01.mkv", E, "Show US", 0, 1, 1, 1, "" },
    { "Mr. Quiet S01E01.mkv", E, "Mr. Quiet", 0, 1, 1, 1, "" },
    { "1923 S01E01.mkv", E, "1923", 0, 1, 1, 1, "" },
    { "S01E01.mkv", E, "S01E01", 0, 1, 1, 1, "" },
    { "07 Lucky.mkv", O, "07 Lucky", 0, 0, 0, 0, "" },
};

static const char *const skipped[] = {
    "film-sample.mkv", "sample.mkv", "Film-trailer.mp4", "Harbor (2001)/Sample/harbor.mkv", "Harbor/Trailers/one.mkv",
    "Harbor/Extras/making.mkv", "Harbor\\Featurettes\\a.mkv", "Harbor/Behind The Scenes/a.mkv",
    "Harbor/Deleted Scenes/a.mkv", "Harbor/Interviews/a.mkv", "Harbor/Shorts/a.mkv", "Harbor/Scenes/a.mkv",
    "Harbor/Other/a.mkv", "Harbor.2001.sample.mkv",
};

TEST(video_names) {
    for (size_t i = 0; i < sizeof videos / sizeof *videos; i++) {
        const Video *v = &videos[i];
        LibVideoName n;
        int before = test_failures;
        CHECK(libname_video(v->rel, &n));
        CHECK((int)n.kind == v->kind);
        CHECK(!strcmp(n.title, v->title));
        CHECK(n.year == v->year);
        CHECK(n.season == v->season);
        CHECK(n.episode == v->ep && n.episode_to == v->to);
        CHECK(!strcmp(n.part, v->part));
        if (test_failures != before)
            printf("  in \"%s\": kind %d \"%s\" year %d s %d e %d-%d part \"%s\"\n", v->rel, n.kind, n.title, n.year,
                   n.season, n.episode, n.episode_to, n.part);
    }
    for (size_t i = 0; i < sizeof skipped / sizeof *skipped; i++) {
        LibVideoName n;
        int before = test_failures;
        CHECK(!libname_video(skipped[i], &n));
        if (test_failures != before) printf("  in \"%s\"\n", skipped[i]);
    }
}

typedef struct Song { const char *rel, *artist, *album, *title; int disc, track; } Song;

static const Song songs[] = {
    { "Ada Vale/Low Tide/01 - Harbor.mp3", "Ada Vale", "Low Tide", "Harbor", 0, 1 },
    { "Ada Vale/Low Tide/01 Harbor.mp3", "Ada Vale", "Low Tide", "Harbor", 0, 1 },
    { "Ada Vale/Low Tide/1-03 Harbor.flac", "Ada Vale", "Low Tide", "Harbor", 1, 3 },
    { "Ada Vale/Low Tide/CD 2/03. Harbor.mp3", "Ada Vale", "Low Tide", "Harbor", 2, 3 },
    { "Ada Vale/Low Tide/CD1/04 Harbor.mp3", "Ada Vale", "Low Tide", "Harbor", 1, 4 },
    { "Ada Vale/Low Tide/Disc 2/05 Harbor.mp3", "Ada Vale", "Low Tide", "Harbor", 2, 5 },
    { "Ada Vale\\Low Tide\\Disk 2\\06 Harbor.mp3", "Ada Vale", "Low Tide", "Harbor", 2, 6 },
    { "Ada Vale - Low Tide (2004)/03 Harbor.mp3", "Ada Vale", "Low Tide", "Harbor", 0, 3 },
    { "Ada Vale/2004 - Low Tide/03 Harbor.mp3", "Ada Vale", "Low Tide", "Harbor", 0, 3 },
    { "Ada Vale/Low Tide [2004]/03_Harbor.mp3", "Ada Vale", "Low Tide", "Harbor", 0, 3 },
    { "Ada Vale - Harbor.mp3", "Ada Vale", "", "Harbor", 0, 0 },
    { "03 - Ada Vale - Harbor.mp3", "Ada Vale", "", "Harbor", 0, 3 },
    { "Harbor.mp3", "", "", "Harbor", 0, 0 },
    { "99 Problems.mp3", "", "", "99 Problems", 0, 0 },
    { "1979.mp3", "", "", "1979", 0, 0 },
    { "7 Years.mp3", "", "", "7 Years", 0, 0 },
    { "Ada Vale/99 Problems.mp3", "Ada Vale", "", "99 Problems", 0, 0 },
    { "Ada Vale/Low Tide/7 Years.mp3", "Ada Vale", "Low Tide", "7 Years", 0, 0 },
    { "Ada Vale/Low Tide/1979.mp3", "Ada Vale", "Low Tide", "1979", 0, 0 },
    { "Ada Vale/Low Tide/02 - Ada Vale - Harbor.mp3", "Ada Vale", "Low Tide", "Harbor", 0, 2 },
    { "Ada Vale/Low Tide/02 - Harbor - Live.mp3", "Ada Vale", "Low Tide", "Harbor - Live", 0, 2 },
    { "Various Artists/Summer/02 - Ben Ode - Harbor.mp3", "Ben Ode", "Summer", "Harbor", 0, 2 },
    { "Ada Vale/Low Tide/01.mp3", "Ada Vale", "Low Tide", "01", 0, 1 },
};

TEST(song_names) {
    for (size_t i = 0; i < sizeof songs / sizeof *songs; i++) {
        const Song *s = &songs[i];
        LibSongName n;
        int before = test_failures;
        libname_song(s->rel, &n);
        CHECK(!strcmp(n.artist, s->artist));
        CHECK(!strcmp(n.album, s->album));
        CHECK(!strcmp(n.title, s->title));
        CHECK(n.disc == s->disc && n.track == s->track);
        if (test_failures != before)
            printf("  in \"%s\": \"%s\" / \"%s\" / \"%s\" disc %d track %d\n", s->rel, n.artist, n.album, n.title,
                   n.disc, n.track);
    }
}

TEST(keys) {
    static const char *const keys[][2] = {
        { "The Harbor", "harbor" }, { "The", "the" }, { "Theory", "theory" },
        { "Am\xC3\xA9lie", "amelie" }, { "\xC3\x89mile  Zola!", "emile zola" },
        { "Simon & Sons", "simon and sons" }, { "Simon and Sons", "simon and sons" },
        { "Don't", "dont" }, { "Don\xE2\x80\x99t", "dont" },
        { "Show.US - (2015)", "show us 2015" }, { "\xC5\x81\xC3\xB3""d\xC5\xBA", "lodz" }, { "Stra\xC3\x9F""e", "strasse" },
        { "\xD0\x9C\xD0\x98\xD0\xA0", "\xD0\xBC\xD0\xB8\xD1\x80" }, { "\xCE\x91\xCE\x92", "\xCE\xB1\xCE\xB2" },
        { "\xE6\x9D\xB1\xE4\xBA\xAC", "\xE6\x9D\xB1\xE4\xBA\xAC" }, { "!!!", "!!!" }, { "", "" },
    };
    for (size_t i = 0; i < sizeof keys / sizeof *keys; i++) {
        char out[64];
        int before = test_failures;
        libname_key(keys[i][0], out, sizeof out);
        CHECK(!strcmp(out, keys[i][1]));
        if (test_failures != before) printf("  in \"%s\": \"%s\"\n", keys[i][0], out);
    }
    char tiny[4];
    libname_key("ab\xC3\x97 \xE6\x9D\xB1", tiny, sizeof tiny);
    CHECK(!strcmp(tiny, "ab"));
    libname_key("abc", tiny, 1);
    CHECK(!tiny[0]);
}

TEST(numbers) {
    CHECK(libname_number("7/12") == 7);
    CHECK(libname_number("03") == 3);
    CHECK(libname_number("A3") == 0);
    CHECK(libname_number("") == 0);
    CHECK(libname_number("99999999999999999999") > 0);
}

/* No byte of a result can be a part of a character. */
static bool valid_utf8(const char *s) {
    const unsigned char *u = (const unsigned char *)s;
    while (*u) {
        int n = *u < 0x80 ? 1 : *u >= 0xF0 ? 4 : *u >= 0xE0 ? 3 : *u >= 0xC2 ? 2 : 0;
        if (!n) return false;
        for (int i = 1; i < n; i++) if ((u[i] & 0xC0) != 0x80) return false;
        u += n;
    }
    return true;
}

static void hostile_one(const char *rel) {
    LibVideoName v;
    LibSongName s;
    int before = test_failures;
    libname_video(rel, &v);
    libname_song(rel, &s);
    CHECK(v.title[0] && s.title[0]);
    CHECK(strlen(v.title) < LIBNAME_MAX && strlen(v.part) < LIBNAME_MAX);
    CHECK(strlen(s.title) < LIBNAME_MAX && strlen(s.artist) < LIBNAME_MAX && strlen(s.album) < LIBNAME_MAX);
    CHECK(valid_utf8(v.title) && valid_utf8(v.part) && valid_utf8(s.title) && valid_utf8(s.artist) && valid_utf8(s.album));
    /* The exact size finds a write past the end with the address checker. */
    char *key = (char *)malloc(17);
    libname_key(rel, key, 17);
    CHECK(strlen(key) < 17);
    free(key);
    if (test_failures != before) printf("  in \"%.80s\"\n", rel);
}

TEST(labels) {
    static const struct { const char *path, *want; } t[] = {
        { "D:\\Media\\The Glass Harbor (2019)\\The.Glass.Harbor.2019.1080p.BluRay.x264-NONE.mkv", "The Glass Harbor (2019)" },
        { "D:/Media/Paper Moons (2021).mp4", "Paper Moons (2021)" },
        { "/m/North.of.Winter.2160p.WEB-DL.mkv", "North of Winter" },
        { "C:\\S\\Tidewater\\Season 1\\Tidewater.S01E02.The.Buoy.720p.mkv", "Tidewater S01E02" },
        { "C:\\S\\Night Desk\\Night Desk - 1x03 - Dead Air.mp4", "Night Desk S01E03" },
        { "C:\\S\\Tidewater S01E03-E04.mkv", "Tidewater S01E03-E04" },
        { "C:\\Clips\\cat on the shelf.mp4", "cat on the shelf" },
        { "C:\\Clips\\VID_20240611_181500.mp4", "VID_20240611_181500" },
        { "C:\\Clips\\my.clip.v2.mp4", "my.clip.v2" },
        { "trailer.mkv", "trailer" }, { "", "" }, { ".mkv", ".mkv" },
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
        char out[256];
        libname_label(t[i].path, out, sizeof out);
        CHECK(!strcmp(out, t[i].want));
        if (strcmp(out, t[i].want)) printf("  \"%s\" gives \"%s\"\n", t[i].path, out);
        char tiny[6];
        libname_label(t[i].path, tiny, sizeof tiny);
        CHECK(strlen(tiny) < sizeof tiny);
    }
}

TEST(hostile) {
    static const char *const fixed[] = {
        "", "/", "\\\\", "///a///", ".", "..", ".mkv", "a.", " ", "   .mkv", "._-._-.mkv", "- - -", "()", "((((", "]]]]",
        "[[[[.mkv", "[x]", "[1080p]", "(2014)", "S01", "S01E", "E", "1x", "Season 1 Episode", "s01e99999999999",
        "\xFF\xFE\x80.mkv", "a\xC3", "\xE2\x82", "\xF0\x9F\x8E/\xC0\xAF/\xED\xA0\x80.mp3", "01 - .mp3", "1-03.mp3",
        " - .mp3", "a/b/c/d/e/f/g/h/i.mp3", "CD 1/x.mp3", "Season 1/01.mkv", "S01/E01", "(1999)/x.mkv",
    };
    for (size_t i = 0; i < sizeof fixed / sizeof *fixed; i++) hostile_one(fixed[i]);
    hostile_one(NULL);

    static char big[5001];
    static const char *const unit[] = { "a", ".", " ", "[", "]", "(", " - ", "/", "\xE6\x9D\xB1", "\xF0\x9F\x8E\xAC",
        "1080p ", "2014 ", "s01e02 ", "- 05 ", "\x80", "_", "& ", "the " };
    for (size_t u = 0; u < sizeof unit / sizeof *unit; u++) {
        size_t k = strlen(unit[u]);
        for (size_t shift = 0; shift < 4; shift++) {       /* each cut position of a character */
            size_t len = shift;
            memset(big, 'x', shift);
            while (len + k < sizeof big) { memcpy(big + len, unit[u], k); len += k; }
            big[len] = 0;
            hostile_one(big);
        }
    }
    LibVideoName v;
    memset(big, 'a', 4000);
    strcpy(big + 4000, " sample.mkv");
    CHECK(!libname_video(big, &v));

    /* Random bytes from a tiny set of marks, the same on each run. */
    static const char set[] = "sSeEx0129 ._-()[]/\\'\xC3\xA9\x80\xF0";
    unsigned seed = 1;
    for (int round = 0; round < 3000; round++) {
        int len = round % 120;
        for (int i = 0; i < len; i++) { seed = seed * 1103515245u + 12345u; big[i] = set[(seed >> 16) % (sizeof set - 1)]; }
        big[len] = 0;
        hostile_one(big);
    }
}

int main(void) {
    (void)fx_begin, (void)fx_end, (void)fx_dir, (void)fx_file;      /* no fixtures: the parser reads no files */
    RUN(video_names);
    RUN(song_names);
    RUN(keys);
    RUN(numbers);
    RUN(labels);
    RUN(hostile);
    return TEST_EXIT();
}
