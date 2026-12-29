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

int main(void) {
    wchar_t temp[800];
    if (plat_temp_dir(temp, 800) <= 0) return 1;
    swprintf(dir, 900, L"%lsconqueror-store-%u", temp, (unsigned)plat_process_id());
    plat_make_dirs(dir);
    RUN(choices_of_both_windows_stay);
    RUN(many_songs_with_moved_words);
    RUN(plays_of_both_windows_stay);
    RUN(a_clear_in_conqueror_holds);
    static const wchar_t *const names[] = { L"player-prefs.conf", L"player-plays.txt", L"player-cleared" };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        wchar_t p[PLAT_PATH_MAX];
        opts_state_file(names[i], p);
        plat_delete_file(p);
    }
    plat_remove_dir(dir);
    return TEST_EXIT();
}
