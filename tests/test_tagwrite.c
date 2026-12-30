/* test_tagwrite.c: tags in real MP3 files, and the way back (src/tagwrite.c). The test makes its own files. */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "plat/plat.h"
#include "plat/plat_quick.h"
#include "tagwrite.h"

static wchar_t dir[1024];

static void at(wchar_t *out, const wchar_t *name) { swprintf(out, 1200, L"%ls" PLAT_SEPW L"%ls", dir, name); }

/* A silent MP3: 40 frames of MPEG-1 layer 3, 128 kbit/s, 44100 Hz. */
static void make_mp3(const wchar_t *path) {
    static const unsigned char head[4] = { 0xFF, 0xFB, 0x90, 0x64 };
    unsigned char frame[417] = { 0 };
    memcpy(frame, head, 4);
    PlatFile *f = plat_file_open(path, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    for (int i = 0; f && i < 40; i++) plat_file_write_all(f, frame, sizeof frame);
    plat_file_close(f);
}
static TagSet tags(const char *title, const char *artist, const char *album, int year, int track) {
    TagSet t = { .year = year, .track = track };
    snprintf(t.title, sizeof t.title, "%s", title);
    snprintf(t.artist, sizeof t.artist, "%s", artist);
    snprintf(t.album, sizeof t.album, "%s", album);
    return t;
}
static bool all_busy(const char *path) { (void)path; return true; }
static int told;
static void done(void *ctx, const wchar_t *path) { (void)ctx; (void)path; told++; }

TEST(write_and_take_back) {
    wchar_t a[1200], b[1200], j[1200];
    at(a, L"a\u00e4 song.mp3");
    at(b, L"b.mp3");
    at(j, L"undo.txt");
    make_mp3(a);
    make_mp3(b);
    TagSet first = tags("Old\\title", "", "", 0, 0), now;
    CHECK(tagwrite_begin(j));
    CHECK(tagwrite_file(j, a, TAG_TITLE, &first) == TAGW_OK);
    CHECK(tagwrite_begin(j) && tagwrite_undo_count(j) == 1);   /* the change before can go back until the new one has a song */
    TagSet t = tags("Paper Suns", "Mira Vale", "Paper Suns", 2019, 3);
    CHECK(tagwrite_file(j, a, TAG_TITLE | TAG_ARTIST | TAG_ALBUM | TAG_YEAR | TAG_TRACK, &t) == TAGW_OK);
    CHECK(tagwrite_file(j, b, TAG_TITLE | TAG_YEAR, &t) == TAGW_OK);
    CHECK(tagwrite_read(a, &now) && !strcmp(now.title, "Paper Suns") && !strcmp(now.artist, "Mira Vale") && now.year == 2019 && now.track == 3);
    CHECK(tagwrite_undo_count(j) == 2);
    /* the user changes the title of b later: this title stays */
    wchar_t other[1200];
    at(other, L"other.txt");
    TagSet mine = tags("My own title", "", "", 0, 0);
    CHECK(tagwrite_begin(other) && tagwrite_file(other, b, TAG_TITLE, &mine) == TAGW_OK);
    int failed = 9;
    CHECK(tagwrite_undo(j, &failed, NULL, NULL, done, NULL) == 2);
    CHECK(failed == 0 && told == 2);
    CHECK(tagwrite_read(a, &now) && !strcmp(now.title, "Old\\title") && !now.artist[0] && !now.album[0] && !now.year && !now.track);
    CHECK(tagwrite_read(b, &now) && !strcmp(now.title, "My own title") && !now.year);
    CHECK(tagwrite_undo_count(j) == 0 && plat_attrs(j) == PLAT_ATTR_INVALID);
}

TEST(files_that_stay) {
    wchar_t a[1200], j[1200], text[1200], gone[1200];
    at(a, L"ro.mp3");
    at(j, L"undo2.txt");
    at(text, L"notes.txt");
    at(gone, L"gone.mp3");
    make_mp3(a);
    PlatFile *f = plat_file_open(text, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    plat_file_write_all(f, "hello", 5);
    plat_file_close(f);
    TagSet t = tags("Paper Suns", "", "", 0, 0);
    CHECK(tagwrite_begin(j));
    plat_set_attrs(a, PLAT_ATTR_READONLY);
    CHECK(tagwrite_file(j, a, TAG_TITLE, &t) == TAGW_FAILED);
    plat_set_attrs(a, PLAT_ATTR_NORMAL);
    CHECK(tagwrite_file(j, text, TAG_TITLE, &t) != TAGW_OK);
    CHECK(tagwrite_file(j, gone, TAG_TITLE, &t) == TAGW_FAILED);
#ifdef _WIN32   /* on Linux, an open file does not stop a write */
    PlatFile *lock = plat_file_open(a, PLAT_OPEN_READ);   /* another program holds it */
    CHECK(tagwrite_file(j, a, TAG_TITLE, &t) == TAGW_FAILED);
    plat_file_close(lock);
#endif
    PlatStat st;
    CHECK(plat_stat(a, &st) && st.size == 417 * 40);
}

TEST(a_change_that_fails_keeps_the_undo) {
    wchar_t a[1200], b[1200], j[1200], n[1200];
    at(a, L"b.mp3");
    at(b, L"ro.mp3");
    at(j, L"undo.txt");
    at(n, L"undo.txt.new");
    make_mp3(a);
    make_mp3(b);
    TagSet t = tags("Paper Suns", "", "", 0, 0), u = tags("Slow Neon", "", "", 0, 0), now;
    CHECK(tagwrite_begin(j) && tagwrite_file(j, a, TAG_TITLE, &t) == TAGW_OK && tagwrite_undo_count(j) == 1);
    plat_set_attrs(b, PLAT_ATTR_READONLY);
    CHECK(tagwrite_begin(j) && tagwrite_file(j, b, TAG_TITLE, &u) == TAGW_FAILED);
    plat_set_attrs(b, PLAT_ATTR_NORMAL);
#ifdef _WIN32
    PlatFile *lock = plat_file_open(b, PLAT_OPEN_READ);
    CHECK(tagwrite_file(j, b, TAG_TITLE, &u) == TAGW_FAILED);   /* open in another program: after the old values are on the disk */
    plat_file_close(lock);
#endif
    CHECK(tagwrite_undo_count(j) == 1 && plat_attrs(n) == PLAT_ATTR_INVALID);
    /* the program ended before the lines of its first song were in the journal: they are not lost */
    PlatFile *f = plat_file_open(n, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    static const char line[] = "C:\\\\x.mp3\tSystem.Title\t\tNew\nhalf a li";
    plat_file_write_all(f, line, sizeof line - 1);
    plat_file_close(f);
    CHECK(tagwrite_begin(j) && tagwrite_undo_count(j) == 2 && plat_attrs(n) == PLAT_ATTR_INVALID);
    /* the next change that works takes the place of the journal */
    CHECK(tagwrite_file(j, b, TAG_TITLE, &u) == TAGW_OK && tagwrite_undo_count(j) == 1);
    CHECK(tagwrite_file(j, a, TAG_TITLE, &u) == TAGW_OK && tagwrite_undo_count(j) == 2);
    int failed = 9, waits = 9;
    CHECK(tagwrite_undo(j, &failed, &waits, all_busy, done, NULL) == 0 && waits == 2 && failed == 0 && tagwrite_undo_count(j) == 2);
    CHECK(tagwrite_undo(j, &failed, &waits, NULL, done, NULL) == 2 && !waits && !failed && plat_attrs(j) == PLAT_ATTR_INVALID);
    CHECK(tagwrite_read(a, &now) && !strcmp(now.title, "Paper Suns"));
}

TEST(a_song_two_times) {
    wchar_t a[1200], j[1200];
    at(a, L"b.mp3");
    at(j, L"undo.txt");
    make_mp3(a);
    TagSet old = tags("Before", "", "", 0, 0), t = tags("Paper Suns", "", "", 0, 0), now;
    CHECK(tagwrite_begin(j) && tagwrite_file(j, a, TAG_TITLE, &old) == TAGW_OK);
    CHECK(tagwrite_begin(j) && tagwrite_file(j, a, TAG_TITLE, &t) == TAGW_OK && tagwrite_file(j, a, TAG_TITLE, &t) == TAGW_OK);
    int failed = 9;
    CHECK(tagwrite_undo(j, &failed, NULL, NULL, done, NULL) == 1 && !failed);
    CHECK(tagwrite_read(a, &now) && !strcmp(now.title, "Before"));
}

TEST(long_values_stay) {
    wchar_t a[1200], j[1200];
    at(a, L"b.mp3");
    at(j, L"undo.txt");
    make_mp3(a);
    char *big = malloc(400);
    memset(big, 'x', 299);
    big[299] = 0;
    PlatProps *p = plat_props_open(a, true);
    CHECK(p && plat_props_set(p, "System.Title", big) && plat_props_commit(p));
    plat_props_close(p);
    free(big);
    TagSet now;
    TagPick pick = { .match = TAG_STRONG, .sure = TAG_ALL };
    pick.tags = tags("Short", "Mira Vale", "", 0, 0);
    CHECK(tagwrite_read(a, &now) && !now.title[0] && now.unread == TAG_TITLE);
    CHECK(tagfind_changes(&now, &pick, false) == TAG_ARTIST && tagfind_changes(&now, &pick, true) == TAG_ARTIST);
}

int main(void) {
    wchar_t temp[900];
    if (plat_temp_dir(temp, 900) <= 0) return 1;
    swprintf(dir, 1024, L"%lsconqueror-tagwrite-%u", temp, (unsigned)plat_process_id());
    plat_make_dirs(dir);
    bool os = plat_thread_os_begin(PLAT_APARTMENT_SINGLE);
    RUN(write_and_take_back);
    RUN(files_that_stay);
    RUN(a_change_that_fails_keeps_the_undo);
    RUN(a_song_two_times);
    RUN(long_values_stay);
    if (os) plat_thread_os_end();
    static const wchar_t *const names[] = { L"a\u00e4 song.mp3", L"b.mp3", L"undo.txt", L"other.txt", L"ro.mp3", L"undo2.txt", L"notes.txt", L"undo.txt.lock", L"other.txt.lock", L"undo2.txt.lock" };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        wchar_t p[1200];
        at(p, names[i]);
        plat_delete_file(p);
    }
    plat_remove_dir(dir);
    return TEST_EXIT();
}
