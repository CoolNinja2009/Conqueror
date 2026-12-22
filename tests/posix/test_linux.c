/* test_linux.c: parts of src/plat/posix and src/plat/linux that the shared tests do not reach. It asks for no delete outside
 * its fixture: the rule for protected folders is a pure test. */
#include "test.h"
#include "posix.h"
#include "plat/plat_watch.h"

#include <dirent.h>

TEST(protected_folders) {
    static const char *const P[] = { "/", "//", "/.", "/tmp/..", "/proc", "/sys/", "" };
    for (int i = 0; i < (int)(sizeof P / sizeof P[0]); i++) CHECK(px_protected(P[i]));
    const char *home = getenv("HOME");
    char s[4096];
    CHECK(home && px_protected(home));
    snprintf(s, sizeof s, "%s/./", home ? home : "");
    CHECK(px_protected(s));
    CHECK(!px_protected("/usr/bin") && !px_protected("/etc/passwd") && !px_protected(wx(fixture_root)));
}

TEST(quiet_watch) {
    fx_dir(L"w");
    fx_dir(L"w/a");
    fx_dir(L"w/a/b");
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"w");
    PlatWatch *w = plat_watch_start(p, true, PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME | PLAT_WATCH_SECURITY);
    CHECK(w != NULL);
    void *o[1] = { w };
    CHECK(plat_wait_any(o, 1, 0) == PLAT_WAIT_TIMEOUT);
    fclose(fopen("/dev/null", "r"));
    DIR *d = opendir(wx(p));
    while (d && readdir(d)) { }
    if (d) closedir(d);
    CHECK(plat_wait_any(o, 1, 100) == PLAT_WAIT_TIMEOUT);
    fx_file(L"w/a/b/new.txt", "x");
    CHECK(plat_wait_any(o, 1, 2000) == 0);
    CHECK(plat_watch_next(w));
    CHECK(plat_wait_any(o, 1, 100) == PLAT_WAIT_TIMEOUT);
    plat_watch_close(w);
}

int main(void) {
    fx_begin(L"linux");
    RUN(protected_folders);
    RUN(quiet_watch);
    fx_end();
    return TEST_EXIT();
}
