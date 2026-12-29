/* test_tagwrite.c: tags in real MP3 files, and the way back (src/tagwrite.c). The test makes its own files. */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "plat/plat.h"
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
    CHECK(tagwrite_begin(j) && tagwrite_undo_count(j) == 0);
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
    CHECK(tagwrite_undo(j, &failed, done, NULL) == 2);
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
    PlatFile *lock = plat_file_open(a, PLAT_OPEN_READ);   /* another program holds it */
    CHECK(tagwrite_file(j, a, TAG_TITLE, &t) == TAGW_FAILED);
    plat_file_close(lock);
    PlatStat st;
    CHECK(plat_stat(a, &st) && st.size == 417 * 40);
}

int main(void) {
    wchar_t temp[900];
    if (plat_temp_dir(temp, 900) <= 0) return 1;
    swprintf(dir, 1024, L"%lsconqueror-tagwrite-%u", temp, (unsigned)plat_process_id());
    plat_make_dirs(dir);
    bool os = plat_thread_os_begin(PLAT_APARTMENT_SINGLE);
    RUN(write_and_take_back);
    RUN(files_that_stay);
    if (os) plat_thread_os_end();
    static const wchar_t *const names[] = { L"a\u00e4 song.mp3", L"b.mp3", L"undo.txt", L"other.txt", L"ro.mp3", L"undo2.txt", L"notes.txt" };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        wchar_t p[1200];
        at(p, names[i]);
        plat_delete_file(p);
    }
    plat_remove_dir(dir);
    return TEST_EXIT();
}
