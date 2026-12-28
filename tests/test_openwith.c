/* The saved apps of "Always open with": which files are media, one choice for each extension, a change, the way back, a
 * TypeScript file, and an app that is gone. Fixtures and state.db live under %TEMP%. */
#include "test.h"
#include <stdlib.h>
#ifdef _WIN32
#include <objbase.h>
#endif
#include "db.h"
#include "openwith.h"
#include "plat/plat_openers.h"

TEST(media_files) {
    char e[8];
    CHECK(openwith_media(L"C:\\v\\Film.MKV", e, sizeof e) && !strcmp(e, "mkv"));
    CHECK(openwith_media(L"song.mp3", e, sizeof e) && !strcmp(e, "mp3"));
    CHECK(openwith_media(L"a.b.jpg", e, sizeof e) && !strcmp(e, "jpg"));
    CHECK(!openwith_media(L"notes.txt", NULL, 0));
    CHECK(!openwith_media(L"mp4", NULL, 0));
    CHECK(!openwith_media(L"film.", NULL, 0));
    CHECK(!openwith_media(NULL, NULL, 0));
}

TEST(one_choice_for_each_extension) {
    OpenChoice c;
    CHECK(!openwith_get(L"a.mp4", &c));                       /* nothing changes until the user chooses */
    CHECK(openwith_set(L"a.mp4", "C:\\Apps\\one.exe", "One"));
    CHECK(openwith_get(L"other.MP4", &c) && !strcmp(c.id, "C:\\Apps\\one.exe") && !strcmp(c.name, "One"));
    CHECK(!openwith_get(L"a.mkv", &c));
    CHECK(openwith_set(L"b.mp4", "two", "Two"));              /* a change */
    CHECK(openwith_get(L"a.mp4", &c) && !strcmp(c.id, "two"));
    openwith_clear(L"a.mp4");
    CHECK(!openwith_get(L"a.mp4", &c));
    CHECK(!openwith_set(L"a.txt", "one", "One"));
    CHECK(!openwith_set(L"a.mp4", "", "One"));
}

TEST(kept_after_a_restart) {
    OpenChoice c;
    CHECK(openwith_set(L"a.flac", "aimp", "AIMP"));
    db_close();
    CHECK(db_open() == DB_OK);
    CHECK(openwith_get(L"b.flac", &c) && !strcmp(c.name, "AIMP"));
}

TEST(typescript_is_not_video) {
    wchar_t p[MAX_PATH * 2];
    fx_file(L"code.ts", "export const a = 1;\n");
    fx_path(p, L"code.ts");
    CHECK(!openwith_ts_ok(p));
    CHECK(openwith_ts_ok(L"film.mp4"));
}

TEST(an_app_that_is_gone) {
    wchar_t p[MAX_PATH * 2];
    fx_file(L"clip.mp4", "x");
    fx_path(p, L"clip.mp4");
#ifdef _WIN32
    CHECK(!plat_opener_open("C:\\No such folder\\player.exe", "No such player", p));
#endif
    CHECK(!plat_opener_open("no-such-app", "No such app", p));
}

#ifdef _WIN32
TEST(the_apps_of_windows) {
    PlatOpener *v;
    int n = plat_openers(L"C:\\x.txt", &v);                   /* each Windows has an app for text */
    CHECK(n > 0);
    for (int i = 0; i < n; i++) CHECK(v[i].id[0] && v[i].name[0]);
    int icons = 0;
    for (int i = 0; i < n; i++) icons += v[i].icon[0] && v[i].icon[0] != '@';
    CHECK(icons > 0);
    free(v);
}
#endif

int main(void) {
    fx_begin(L"openwith");
    fx_dir(L"state");
    wchar_t dir[MAX_PATH * 2];
    fx_path(dir, L"state");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
    CHECK(db_open() == DB_OK);
#ifdef _WIN32
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
#endif
    RUN(media_files);
    RUN(one_choice_for_each_extension);
    RUN(kept_after_a_restart);
    RUN(typescript_is_not_video);
    RUN(an_app_that_is_gone);
#ifdef _WIN32
    RUN(the_apps_of_windows);
#endif
    db_close();
    fx_end();
    return TEST_EXIT();
}
