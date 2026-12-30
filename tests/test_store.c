/* test_store.c: two windows of the player with one state folder (src/play/store.c). The test writes what the other window would write. */
#include "test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "play/opts.h"
#include "play/store.h"
#include "plat/plat.h"

static wchar_t dir[900];
bool opts_state_file(const wchar_t *name, wchar_t *out) { return swprintf(out, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"%ls", dir, name) > 0; }

static void put(const wchar_t *name, const char *text) {
    wchar_t p[PLAT_PATH_MAX];
    opts_state_file(name, p);
    store_write(p, text, strlen(text));
}
static bool has(const wchar_t *name, const char *text) {
    wchar_t p[PLAT_PATH_MAX];
    opts_state_file(name, p);
    char *all = store_read(p, 1 << 20, NULL);
    bool yes = all && strstr(all, text);
    free(all);
    return yes;
}

TEST(choices_of_both_windows_stay) {
    put(L"player-prefs.conf", "fade=3\n");
    CHECK(pref_int("fade", 0) == 3);
    put(L"player-prefs.conf", "fade=3\nlevel=1\n");   /* the other window */
    pref_set_int("night", 1);
    CHECK(has(L"player-prefs.conf", "level=1") && has(L"player-prefs.conf", "night=1") && has(L"player-prefs.conf", "fade=3"));
}

TEST(an_empty_queue) {
    wchar_t p[PLAT_PATH_MAX];
    opts_state_file(L"player-queue.m3u8", p);
    CHECK(store_write_queue(p, "a.mp3\n", 6, false) && has(L"player-queue.m3u8", "a.mp3"));
    CHECK(!store_write_queue(p, NULL, 0, false) && has(L"player-queue.m3u8", "a.mp3"));   /* not read yet, or a failed read */
    CHECK(store_write_queue(p, NULL, 0, true) && plat_attrs(p) == PLAT_ATTR_INVALID);     /* the user removed the last song */
}

TEST(many_songs_with_moved_words) {
    char key[40];
    for (int i = 0; i < 200; i++) {
        snprintf(key, sizeof key, "words-%016x", i);
        pref_set_int(key, 100 + i);
    }
    CHECK(pref_int("words-00000000000000c7", 0) == 299 && pref_int("words-0000000000000000", 0) == 0);
    pref_set_int("a-new-choice", 5);
    CHECK(has(L"player-prefs.conf", "a-new-choice=5") && has(L"player-prefs.conf", "night=1"));
}

TEST(plays_of_both_windows_stay) {
    plays_note("a.mp3", false);
    plays_note("a.mp3", false);
    store_close();
    CHECK(plays_of("a.mp3").plays == 2);
    /* the other window counted one more play of a, and one of a song that this window does not know */
    wchar_t p[PLAT_PATH_MAX];
    opts_state_file(L"player-plays.txt", p);
    char *all = store_read(p, 1 << 20, NULL), more[400];
    char *two = all ? strstr(all, " 2 0 ") : NULL;
    CHECK(two != NULL);
    if (!two) return;
    two[1] = '3';
    snprintf(more, sizeof more, "%s00000000000000ff 7 0 1 0\n", all);
    free(all);
    put(L"player-plays.txt", more);
    plays_note("a.mp3", false);
    plays_note("b.mp3", true);
    store_close();
    CHECK(plays_of("a.mp3").plays == 4 && plays_of("b.mp3").skips == 1);
    CHECK(has(L"player-plays.txt", "00000000000000ff 7 0 1 0"));
    plays_watched("a.mp3", false);
    store_close();
    CHECK(plays_of("a.mp3").plays == 0);
}

TEST(a_clear_holds_before_the_first_play) {   /* first: this program did not read the plays yet */
    wchar_t p[PLAT_PATH_MAX];
    uint64_t before = plat_time_now();
    plat_sleep(50);
    put(L"player-cleared", "1");
    CHECK(store_cleared_after(before));
    opts_state_file(L"player-cleared", p);
    plat_delete_file(p);
    CHECK(!store_cleared_after(before));
}

TEST(a_clear_in_conqueror_holds) {
    wchar_t p[PLAT_PATH_MAX];
    plays_note("secret.mp3", false);
    uint64_t before = plat_time_now();
    plat_sleep(50);
    opts_state_file(L"player-plays.txt", p);
    plat_delete_file(p);
    put(L"player-cleared", "1");
    CHECK(store_cleared_after(before));
    plat_sleep(50);
    CHECK(!store_cleared_after(plat_time_now()));
    plays_note("new.mp3", false);
    store_close();
    CHECK(plays_of("secret.mp3").plays == 0 && plays_of("b.mp3").skips == 0 && plays_of("new.mp3").plays == 1);
}

static PlayEvent event(int i, char end) {
    return (PlayEvent){ .start = plat_time_now() + (uint64_t)i, .song = plays_hash("a.mp3") + (uint64_t)i, .heard = 5, .length = 200, .hour = 7, .how = 'h', .end = end };
}

TEST(the_log_of_both_windows) {
    int n;
    PlayEvent e = event(1, 'n');
    unsigned was = plays_log_changes();
    plays_log(&e);
    CHECK(plays_log_changes() != was && plays_log_read(&n) && n == 1);
    /* the other window wrote two lines before, and there are lines that are not valid */
    put(L"player-log.txt", "1 00000000000000aa s 100 200 e 23 0\n2 00000000000000bb o 1 200 n 0 aa\nx\n3 bb z 1 200 n 0 aa\n3 bb o 1 200 n 24 aa\n3 bb o 1 0 n 2 aa\n");
    store_close();
    const PlayEvent *v = plays_log_read(&n);
    CHECK(n == 3 && v[0].song == 0xAA && v[0].how == 's' && v[1].before == 0xAA && v[2].song == e.song && v[2].end == 'n' && v[2].hour == 7);
    CHECK(has(L"player-log.txt", " h 5 200 n 7 0\n") && has(L"player-log.txt", "1 00000000000000aa s 100 200 e 23 0\n") && !has(L"player-log.txt", " z "));
    store_close();
    CHECK(plays_log_read(&n) && n == 3);        /* not written two times */
    /* the limit: the oldest go */
    for (int i = 0; i < 50000; i++) { e = event(i + 10, 'e'); plays_log(&e); }
    store_close();
    CHECK(plays_log_read(&n) && n >= 40000);
    CHECK(!has(L"player-log.txt", "00000000000000aa"));
    /* private playback, then a clear */
    store_private(true);
    plays_log(&e);
    store_private(false);
    plays_clear();
    store_close();
    CHECK(plays_log_read(&n) == NULL || n == 0);
    CHECK(!has(L"player-log.txt", "00"));
    /* Conqueror clears while this window has a line that is not written */
    e = event(1, 'q');
    plays_log(&e);
    plat_sleep(50);
    put(L"player-cleared", "1");
    plat_sleep(50);
    e = event(1, 'p');
    plays_log(&e);
    store_close();
    CHECK(has(L"player-log.txt", " p 7 0") && !has(L"player-log.txt", " q 7 0"));
}

int main(void) {
    wchar_t temp[800];
    if (plat_temp_dir(temp, 800) <= 0) return 1;
    swprintf(dir, 900, L"%lsconqueror-store-%u", temp, (unsigned)plat_process_id());
    plat_make_dirs(dir);
    RUN(a_clear_holds_before_the_first_play);
    RUN(choices_of_both_windows_stay);
    RUN(an_empty_queue);
    RUN(many_songs_with_moved_words);
    RUN(plays_of_both_windows_stay);
    RUN(a_clear_in_conqueror_holds);
    RUN(the_log_of_both_windows);
    static const wchar_t *const names[] = { L"player-prefs.conf", L"player-plays.txt", L"player-cleared", L"player-log.txt" };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        wchar_t p[PLAT_PATH_MAX];
        opts_state_file(names[i], p);
        plat_delete_file(p);
    }
    plat_remove_dir(dir);
    return TEST_EXIT();
}
