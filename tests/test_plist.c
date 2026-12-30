/* test_plist.c: playlists (src/play/plist.c): music or video, the list, "Play next", episodes and M3U8 files. No files, no mpv. */
#include "test.h"

#include <stdlib.h>

#include "plist.h"

#ifdef _WIN32
#define ROOT "C:\\Music"
#define S "\\"
#else
#define ROOT "/music"
#define S "/"
#endif

static PList list(const char *const *paths, int n) {
    PList l = { .at = -1 };
    for (int i = 0; i < n; i++) plist_insert(&l, i, paths[i]);
    return l;
}
#define LIST(...) list((const char *const[]){ __VA_ARGS__ }, (int)(sizeof((const char *const[]){ __VA_ARGS__ }) / sizeof(char *)))

static bool is(const PList *l, const char *names) {   /* the first letters of the names of the files */
    if ((int)strlen(names) != l->n) return false;
    for (int i = 0; i < l->n; i++) {
        char b[64];
        plist_name(l->v[i].path, false, b, sizeof b);
        if (b[0] != names[i]) return false;
    }
    return true;
}

TEST(kinds) {
    CHECK(plist_kind("a.mp3") == PLIST_SONG);
    CHECK(plist_kind("a.FLAC") == PLIST_SONG);
    CHECK(plist_kind(ROOT S "b.c" S "a.MkV") == PLIST_VIDEO);
    CHECK(plist_kind(ROOT S "b.mp3" S "a") == PLIST_OTHER);
    CHECK(plist_kind("https://example.com/a.mp3?x=1") == PLIST_SONG);
    CHECK(plist_kind("notes.txt") == PLIST_OTHER);
    char b[8];
    plist_name("x" S "h\xC3\xA9llo.mp3", true, b, 3);      /* no half character */
    CHECK(!strcmp(b, "h"));
    plist_name("x" S ".mp3", false, b, sizeof b);
    CHECK(!strcmp(b, ".mp3"));
}

TEST(modes) {
    PList l = LIST("a.mp3", "b.mp3", "c.mkv");
    CHECK(plist_mode(&l, PLIST_AUTO) == PLIST_MUSIC);
    CHECK(plist_mode(&l, PLIST_VIDEOS) == PLIST_VIDEOS);    /* the manual switch wins */
    plist_free(&l);
    l = LIST("a.mp3", "c.mkv");
    CHECK(plist_mode(&l, PLIST_AUTO) == PLIST_VIDEOS);      /* a tie with nothing playing */
    l.at = 0;
    CHECK(plist_mode(&l, PLIST_AUTO) == PLIST_MUSIC);
    l.at = 1;
    CHECK(plist_mode(&l, PLIST_AUTO) == PLIST_VIDEOS);
    plist_free(&l);
    CHECK(plist_mode(&l, PLIST_AUTO) == PLIST_VIDEOS);
}

TEST(moves) {
    PList l = LIST("a.mp3", "b.mp3", "c.mp3", "d.mp3");
    l.at = 1;
    plist_move(&l, 0, 3);
    CHECK(is(&l, "bcda") && l.at == 0);
    plist_move(&l, 0, 2);
    CHECK(is(&l, "cdba") && l.at == 2);
    plist_move(&l, 3, 0);
    CHECK(is(&l, "acdb") && l.at == 3);
    plist_remove(&l, 0);
    CHECK(is(&l, "cdb") && l.at == 2);
    plist_move(&l, 5, 0);
    plist_remove(&l, -1);
    CHECK(is(&l, "cdb"));
    plist_remove(&l, 2);
    CHECK(l.at == -1);
    plist_free(&l);
}

TEST(play_next) {
    PList l = LIST("a.mp3", "b.mp3", "c.mp3");
    l.at = 0;
    CHECK(plist_next_place(&l) == 1);
    plist_insert(&l, plist_next_place(&l), "x.mp3")->next = true;
    plist_insert(&l, plist_next_place(&l), "y.mp3")->next = true;
    CHECK(is(&l, "axybc"));
    int o[5];
    plist_unshuffled(&l, o);
    CHECK(o[0] == 0 && o[1] == 1 && o[2] == 2 && o[3] == 3 && o[4] == 4);   /* they stay there without shuffle too */
    plist_free(&l);
}

TEST(orders) {
    PList l = LIST("a.mp3", "b.mp3", "c.mp3", "d.mp3", "e.mp3");
    l.at = 2;
    int want[5] = { 2, 4, 0, 3, 1 };
    PlistStep s[5];
    int n = plist_steps(want, 5, s);
    CHECK(n > 0 && n < 5);
    for (int i = 0; i < n; i++) plist_move(&l, s[i].from, s[i].to);
    CHECK(is(&l, "ceadb") && l.at == 0);
    plist_unshuffled(&l, want);
    n = plist_steps(want, 5, s);
    for (int i = 0; i < n; i++) plist_move(&l, s[i].from, s[i].to);
    CHECK(is(&l, "abcde") && l.at == 2);
    int same[3] = { 0, 1, 2 };
    CHECK(plist_steps(same, 3, s) == 0);
    int bad[3] = { 0, 7, 7 };
    CHECK(plist_steps(bad, 3, s) == 0);
    plist_free(&l);
}

TEST(episodes) {
    PList l = LIST(ROOT S "Tidewater" S "Tidewater.S01E02.mkv", ROOT S "Tidewater" S "Tidewater.S01E10.mkv", ROOT S "Other.S01E03.mkv",
                   ROOT S "Tidewater" S "Tidewater.S01E03.The.Bridge.mkv", ROOT S "Tidewater" S "Tidewater.S02E01.mkv", ROOT S "clip.mp4");
    CHECK(plist_episode(&l, 0, 1) == 3);
    CHECK(plist_episode(&l, 3, 1) == 1);
    CHECK(plist_episode(&l, 1, 1) == 4);
    CHECK(plist_episode(&l, 4, 1) == -1);     /* the end of the series, not the clip */
    CHECK(plist_episode(&l, 4, -1) == 1);
    CHECK(plist_episode(&l, 0, -1) == -1);
    CHECK(plist_episode(&l, 5, -1) == 4);     /* no episode: the neighbour */
    CHECK(plist_episode(&l, 9, 1) == -1);
    char b[128];
    plist_episode_label(&l.v[3], b, sizeof b);
    CHECK(!strcmp(b, "S1 E3  \xC2\xB7  The Bridge"));
    plist_episode_label(&l.v[5], b, sizeof b);
    CHECK(!b[0]);
    plist_free(&l);
}

TEST(m3u_read) {
    static const char t[] = "\xEF\xBB\xBF#EXTM3U\r\n#EXTINF:215,Mira Vale - Low Tide\r\n#EXTALB:Harbour\r\nsub/one.mp3\r\n\r\n"
                            "#EXTINF:-1 tvg-name=\"a, b\",Only a title\r\n./two.mp3\r\n# a comment\r\nhttps://example.com/x.mp3\r\n"
                            "edl://a.mp3\r\nlavfi://sine\r\nthree.mp3";
    PList l = { .at = -1 };
    PlistFile x;
    CHECK(plist_read(&l, t, strlen(t), ROOT, &x) == 4);
    CHECK(x.index == -1 && x.mode == PLIST_AUTO);
    CHECK(!strcmp(l.v[0].path, ROOT S "sub" S "one.mp3"));
    CHECK(!strcmp(l.v[0].artist, "Mira Vale") && !strcmp(l.v[0].title, "Low Tide") && !strcmp(l.v[0].album, "Harbour"));
    CHECK(l.v[0].length == 215);
    CHECK(!strcmp(l.v[1].title, "Only a title") && !l.v[1].artist[0] && !l.v[1].album[0] && l.v[1].length == 0);
    CHECK(!strcmp(l.v[1].path, ROOT S "two.mp3"));
    CHECK(!strcmp(l.v[2].path, "https://example.com/x.mp3"));
    CHECK(!strcmp(l.v[3].path, ROOT S "three.mp3") && !l.v[3].title[0]);
    plist_free(&l);

    static const char old[] = "Beyonc\xE9 \x96 Halo.mp3\n";                     /* Windows-1252 */
    CHECK(plist_read(&l, old, strlen(old), ROOT, NULL) == 1);
    CHECK(!strcmp(l.v[0].path, ROOT S "Beyonc\xC3\xA9 \xE2\x80\x93 Halo.mp3"));
    plist_free(&l);
#ifdef _WIN32
    static const char abs[] = "file:///D:/My%20Music/%C3%A9.mp3\nD:/a/b.mp3\n\\\\nas\\music\\c.mp3\n\\top.mp3\nfile://nas/m/d.mp3\n";
    CHECK(plist_read(&l, abs, strlen(abs), ROOT, NULL) == 5);
    CHECK(!strcmp(l.v[0].path, "D:\\My Music\\\xC3\xA9.mp3"));
    CHECK(!strcmp(l.v[1].path, "D:\\a\\b.mp3"));
    CHECK(!strcmp(l.v[2].path, "\\\\nas\\music\\c.mp3"));
    CHECK(!strcmp(l.v[3].path, "C:\\top.mp3"));
    CHECK(!strcmp(l.v[4].path, "\\\\nas\\m\\d.mp3"));
    plist_free(&l);
#endif
    CHECK(plist_m3u_is_stream("#EXTM3U\n#EXT-X-VERSION:3\n", 25));
    CHECK(!plist_m3u_is_stream(t, strlen(t)));
    CHECK(plist_read(&l, "", 0, ROOT, NULL) == 0);
}

TEST(m3u_round) {
    PList l = LIST(ROOT S "b.mp3", ROOT S "a, b - c.mp3", ROOT S "#1.mp3", "https://example.com/y.mp3", "Q:" S "z.mp3");
    plist_set(&l.v[0].artist, "Mira\nVale");
    plist_set(&l.v[0].title, "Low - Tide");
    plist_set(&l.v[0].album, "Harbour");
    plist_set(&l.v[0].genre, "Folk");
    l.v[0].length = 61.4;
    l.v[0].order = 3;
    l.v[3].order = 0;
    size_t n = 0;
    PlistFile x = { 2, 12.5, PLIST_MUSIC, PLIST_REPEAT_ALL, 1 }, y;
    char *t = plist_write(&l, ROOT, &x, &n);
    CHECK(t && n == strlen(t));
    CHECK(t && strstr(t, "\nb.mp3\n") && strstr(t, "\n." S "#1.mp3\n"));
    PList r = { .at = -1 };
    CHECK(plist_read(&r, t, n, ROOT, &y) == 5);
    CHECK(y.index == 2 && y.pos == 12.5 && y.mode == PLIST_MUSIC && y.repeat == PLIST_REPEAT_ALL && y.shuffle == 1);
    for (int i = 0; i < 5 && i < r.n; i++) {
        CHECK(!strcmp(r.v[i].path, l.v[i].path));
        CHECK(r.v[i].order == l.v[i].order);
    }
    CHECK(!strcmp(r.v[0].artist, "Mira Vale") && !strcmp(r.v[0].title, "Low - Tide") && !strcmp(r.v[0].genre, "Folk"));
    CHECK(r.v[0].length == 61);
    plist_free(&r);
    free(t);
    t = plist_write(&l, NULL, NULL, NULL);                                       /* for other programs: no lines of Conqueror */
    CHECK(t && !strstr(t, "CONQUEROR") && strstr(t, "\n" ROOT S "b.mp3\n"));
    free(t);
    plist_free(&l);
}

TEST(m3u_cut_tag) {                                                             /* a tag that a buffer cut in a character does not break the names of the files */
    PList l = LIST(ROOT S "\xE9\x9F\xB3.mp3", ROOT S "b.mp3");
    plist_set(&l.v[0].title, "\xE9\x9F\xB3\xE6\xA5");
    plist_set(&l.v[0].album, "\xC3\xA4\xC3");
    char artist[600];
    memset(artist, 'a', 511);
    memcpy(artist + 511, "\xC3\xA4", 3);
    plist_set(&l.v[1].artist, artist);
    size_t n = 0;
    char *t = plist_write(&l, NULL, NULL, &n);
    PList r = { .at = -1 };
    CHECK(t && plist_read(&r, t, n, ROOT, NULL) == 2);
    CHECK(r.n == 2 && !strcmp(r.v[0].path, l.v[0].path) && !strcmp(r.v[0].title, "\xE9\x9F\xB3"));
    free(t);
    plist_free(&r);
    plist_free(&l);
}

static void undouble(void) {
    PList l = { .at = -1 };
    char name[16];
    for (int i = 0; i < 12; i++) { snprintf(name, sizeof name, "%d.mp3", i % 6); plist_insert(&l, i, name); }
    plist_remove(&l, 11);                       /* the file that was opened is there once */
    CHECK(plist_undouble(&l, 8) == 2);          /* the second "2.mp3" */
    CHECK(l.n == 6);
    for (int i = 0; i < l.n; i++) { snprintf(name, sizeof name, "%d.mp3", i); CHECK(!strcmp(l.v[i].path, name)); }
    plist_insert(&l, 6, "0.mp3");               /* one song two times is what the user wants */
    CHECK(plist_undouble(&l, 6) == 6);
    CHECK(l.n == 7);
    plist_free(&l);
}

int main(void) {
    RUN(kinds);
    RUN(modes);
    RUN(moves);
    RUN(play_next);
    RUN(orders);
    RUN(episodes);
    RUN(m3u_read);
    RUN(m3u_round);
    RUN(m3u_cut_tag);
    RUN(undouble);
    return TEST_EXIT();
}
