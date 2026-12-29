/* test_lyrics.c: the reader of lyrics (src/play/lyrics.c). */
#include "test.h"

#include <math.h>
#include <string.h>

#include "lyrics.h"

static bool read_text(Lyrics *l, const char *s) { return lyrics_read(l, s, strlen(s)); }
static bool near_to(double a, double b) { return fabs(a - b) < 0.001; }

TEST(times) {
    Lyrics l;
    CHECK(read_text(&l, "\xEF\xBB\xBF[ti:Slow Neon]\r\n[ar:Mira Vale]\r\n[00:12.50]One\r\n[00:07]Two\r\n[01:02:25] Three \r\n[00:20.123][01:40.5]Again\r\n[03:00.00]\r\n"));
    CHECK(l.synced && l.n == 5);
    CHECK(near_to(l.v[0].at, 7) && !strcmp(l.v[0].text, "Two"));
    CHECK(near_to(l.v[1].at, 12.5) && near_to(l.v[2].at, 20.123));
    CHECK(near_to(l.v[3].at, 62.25) && !strcmp(l.v[3].text, "Three"));
    CHECK(near_to(l.v[4].at, 100.5) && !strcmp(l.v[4].text, "Again"));
    CHECK(lyrics_at(&l, 0) == -1 && lyrics_at(&l, 7) == 0 && lyrics_at(&l, 12.4) == 0 && lyrics_at(&l, 500) == 4);
    lyrics_free(&l);
    CHECK(read_text(&l, "[1:02:03.5]Long\n[1:02:04.5]x") && near_to(l.v[0].at, 3723.5));
    lyrics_free(&l);
}
TEST(offset_and_words) {
    Lyrics l;
    CHECK(read_text(&l, "[offset:+500]\n[00:10.00]<00:10.00>One <00:10.60>two\n[00:00.10]Start"));
    CHECK(l.n == 2 && near_to(l.v[0].at, 0) && near_to(l.v[1].at, 9.5) && !strcmp(l.v[1].text, "One two"));
    lyrics_free(&l);
}
TEST(plain) {
    Lyrics l;
    CHECK(read_text(&l, "\n\nFirst line\n\n[Chorus]\nSecond <3\n\n"));
    CHECK(!l.synced && l.n == 4 && !strcmp(l.v[0].text, "First line") && !strcmp(l.v[2].text, "[Chorus]") && !strcmp(l.v[3].text, "Second <3"));
    CHECK(lyrics_at(&l, 10) == -1);
    lyrics_free(&l);
    CHECK(!read_text(&l, "") && !read_text(&l, "\n \n") && !read_text(&l, "[ti:Nothing]\n[00:01.00]\n"));
}
TEST(encodings) {
    Lyrics l;
    CHECK(lyrics_read(&l, "\xFF\xFE[\0" "0\0" "0\0:\0" "0\0" "1\0]\0\xE5\0\x3D\xD8\x00\xDE", 22));
    CHECK(l.n == 1 && !strcmp(l.v[0].text, "\xC3\xA5\xF0\x9F\x98\x80"));
    lyrics_free(&l);
    CHECK(read_text(&l, "[00:01.00]caf\xE9 \x93x\x94") && !strcmp(l.v[0].text, "caf\xC3\xA9 \xE2\x80\x9Cx\xE2\x80\x9D"));
    lyrics_free(&l);
}
TEST(damaged) {
    static const char *const bad[] = { "[", "[00:", "[:]", "[00:01", "[99999999:00]x", "[00:01.]x", "[00:01]", "<00:01", "[00:01.00]<00:02.00>", "[a:b", "[]", "[::]x", "[00::1]x", "[1:2:]" };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) { Lyrics l; read_text(&l, bad[i]); lyrics_free(&l); }
    char noise[300];
    unsigned r = 7;
    for (int k = 0; k < 3000; k++) {
        static const char set[] = "[]:.<>0123 \n\xFF" "a";
        for (size_t i = 0; i < sizeof noise; i++) { r = r * 1103515245u + 12345u; noise[i] = set[(r >> 16) % (sizeof set - 1)]; }
        Lyrics l;
        lyrics_read(&l, noise, sizeof noise);
        for (int i = 1; i < l.n; i++) if (l.v[i].at < l.v[i - 1].at) CHECK(false);
        lyrics_free(&l);
    }
    CHECK(true);
}

int main(void) {
    RUN(times);
    RUN(offset_and_words);
    RUN(plain);
    RUN(encodings);
    RUN(damaged);
    return TEST_EXIT();
}
