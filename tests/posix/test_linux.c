/* test_linux.c: parts of src/plat/posix and src/plat/linux that the shared tests do not reach. It asks for no delete outside
 * its fixture: the rule for protected folders is a pure test. */
#include "test.h"
#include "posix.h"
#include "plat/plat_watch.h"
#include "plat/plat_apps.h"
#include "plat/plat_font.h"
#include "plat/plat_shell.h"
#include "fs.h"
#include "ops.h"
#include "util.h"

#include <dirent.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/wait.h>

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
    plat_sleep(12);       /* a change in the same tick of the clock as the start counts as a change */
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

/* Renames while the reader takes each event at once: both names always come as one rename. */
static wchar_t ren_dir[MAX_PATH * 2];
enum { RENAMES = 400 };
static unsigned renamer(void *arg) {
    (void)arg;
    char a[4096], b[4096];
    snprintf(a, sizeof a, "%s/one", wx(ren_dir));
    snprintf(b, sizeof b, "%s/two", wx(ren_dir));
    for (int i = 0; i < RENAMES; i++) {
        if (rename(i & 1 ? b : a, i & 1 ? a : b)) break;
        if (i % 4 == 0) plat_sleep(1);
    }
    return 0;
}
TEST(rename_pairs) {
    fx_dir(L"ren");
    fx_file(L"ren/one", "x");
    fx_path(ren_dir, L"ren");
    PlatWatch *w = plat_watch_items_start(ren_dir, false, PLAT_WATCH_FILE_NAME, 1 << 20);
    CHECK(w != NULL);
    PlatThread *t = plat_thread_start(renamer, NULL);
    int olds = 0, news = 0, others = 0;
    void *o[1] = { w };
    while (w && news < RENAMES && plat_wait_any(o, 1, 2000) == 0) {
        CHECK(plat_watch_result(w) == PLAT_WATCH_ITEMS);
        size_t pos = 0;
        const PlatChar *name;
        int len;
        PlatWatchAction a;
        while (plat_watch_item_ex(w, &pos, &name, &len, &a)) {
            if (a == PLAT_WATCH_RENAMED_OLD) olds++;
            else if (a == PLAT_WATCH_RENAMED_NEW) news++;
            else others++;
        }
        if (!plat_watch_next(w)) break;
    }
    CHECK(olds == RENAMES && news == RENAMES && others == 0);
    if (others) printf("  %d old, %d new, %d others\n", olds, news, others);
    plat_thread_join(t, 5000);
    plat_thread_free(t);
    plat_watch_close(w);
}

/* A tree gets its watches one after another. A change in a folder that has none yet must come too. */
TEST(change_at_the_start) {
    enum { FOLDERS = 60, TIMES = 40 };
    wchar_t p[MAX_PATH * 2], rel[64];
    fx_dir(L"early");
    for (int i = 0; i < FOLDERS; i++) { swprintf(rel, 64, L"early/d%02d", i); fx_dir(rel); wcscat(rel, L"/deep"); fx_dir(rel); }
    fx_path(p, L"early");
    int lost = 0;
    for (int k = 0; k < TIMES; k++) {
        plat_sleep(12);                                 /* the changes before the start are older than one tick of the clock */
        PlatWatch *w = plat_watch_items_start(p, true, PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME | PLAT_WATCH_SIZE, 1 << 20);
        CHECK(w != NULL);
        swprintf(rel, 64, L"early/d%02d/deep/new%d.txt", (k * 7) % FOLDERS, k);
        fx_file(rel, "x");
        void *o[1] = { w };
        bool seen = false;
        uint64_t end = plat_ticks_ms() + 5000;      /* the thread has a low priority */
        while (!seen && plat_ticks_ms() < end) {
            if (plat_wait_any(o, 1, 300) != 0) continue;
            size_t pos = 0;
            const PlatChar *name;
            int len;
            if (plat_watch_result(w) != PLAT_WATCH_ITEMS) break;
            while (plat_watch_item(w, &pos, &name, &len)) seen |= wcsstr(name, L"/deep/new") != NULL;
            if (!plat_watch_next(w)) break;
        }
        if (!seen) lost++;
        plat_watch_close(w);
    }
    if (lost) printf("  %d of %d changes did not come\n", lost, TIMES);
    CHECK(lost == 0);
}
TEST(names_for_the_view) {
    char b[64];
    const char *good = "\xD0\x9A\xE6\x97\xA5\xF0\x9F\x98\x80.txt";
    CHECK(name_for_view(good, b, sizeof b) == good);
    CHECK(!strcmp(name_for_view("a\nb", b, sizeof b), "a\xEF\xBF\xBD" "b"));
    CHECK(!strcmp(name_for_view("a\xFF.txt", b, sizeof b), "a\xEF\xBF\xBD.txt"));
    CHECK(!strcmp(name_for_view("\xE6\x97", b, sizeof b), "\xEF\xBF\xBD\xEF\xBF\xBD"));      /* a cut character */
    CHECK(!strcmp(name_for_view("\xED\xA0\x80", b, sizeof b), "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD"));
    CHECK(strlen(name_for_view("\n\n\n\n\n\n\n\n", b, 8)) < 8);
}

static uint32_t mode_of(const wchar_t *p) {
    struct stat st;
    return stat(wx(p), &st) ? 0xFFFF : st.st_mode & 07777;
}

TEST(permissions) {
    wchar_t top[MAX_PATH * 2], file[MAX_PATH * 2], run[MAX_PATH * 2], sub[MAX_PATH * 2], link[MAX_PATH * 2], out[MAX_PATH * 2];
    fx_dir(L"perm");
    fx_dir(L"perm/sub");
    fx_file(L"perm/file", "x");
    fx_file(L"perm/sub/run", "x");
    fx_file(L"outside", "x");
    fx_path(top, L"perm"); fx_path(file, L"perm/file"); fx_path(run, L"perm/sub/run"); fx_path(sub, L"perm/sub");
    fx_path(link, L"perm/link"); fx_path(out, L"outside");
    CHECK(chmod(wx(top), 0755) == 0 && chmod(wx(sub), 0755) == 0 && chmod(wx(file), 0644) == 0 && chmod(wx(run), 0755) == 0 && chmod(wx(out), 0644) == 0);
    char to[4096];
    snprintf(to, sizeof to, "%s", wx(out));
    CHECK(symlink(to, wx(link)) == 0);
    PlatPerms p;
    CHECK(plat_perms_get(file, &p) && p.mode == 0644 && p.own && !p.folder && !p.link && p.owner[0] && p.group[0] && p.modified);
    CHECK(plat_perms_get(link, &p) && p.link && p.mode == 0644);
    CHECK(plat_perms_set(file, 0, 0004, false) && mode_of(file) == 0640);
    CHECK(plat_perms_set(file, 0111, 0111, false) && mode_of(file) == 0751);
    CHECK(chmod(wx(file), 0644) == 0);
    /* a folder with all its items: a file that was no program stays one, and a link and its target do not change */
    CHECK(plat_perms_set(top, 0750, 0777, true));
    CHECK(mode_of(top) == 0750 && mode_of(sub) == 0750 && mode_of(run) == 0750 && mode_of(file) == 0640 && mode_of(out) == 0644);
    CHECK(!plat_perms_set(L"/nowhere/x", 0, 0777, false) && plat_last_error() != PLAT_ERR_SUCCESS);
}

static void put(const wchar_t *rel, const char *text) { fx_file(rel, text); }

TEST(applications) {
    wchar_t data[MAX_PATH * 2], conf[MAX_PATH * 2], f[MAX_PATH * 2];
    fx_dir(L"data"); fx_dir(L"data/applications"); fx_dir(L"conf");
    put(L"data/applications/one.desktop", "[Desktop Entry]\nType=Application\nName=One\nExec=true %f\nMimeType=text/x-conqueror;\n");
    put(L"data/applications/two.desktop", "[Desktop Entry]\nType=Application\nName=Two\nExec=true %U\n");
    put(L"data/applications/none.desktop", "[Desktop Entry]\nType=Application\nName=NoFile\nExec=true\n");
    put(L"data/applications/gone.desktop", "[Desktop Entry]\nType=Application\nName=Gone\nTryExec=no-such-program\nExec=no-such-program %f\n");
    put(L"data/applications/mimeinfo.cache", "[MIME Cache]\ntext/x-conqueror=one.desktop;\n");
    fx_path(data, L"data"); fx_path(conf, L"conf");
    setenv("XDG_DATA_HOME", wx(data), 1); setenv("XDG_CONFIG_HOME", wx(conf), 1); setenv("XDG_DATA_DIRS", "/nowhere", 1);
    PlatApp *a;
    int k = -1, n = plat_apps_for("text/x-conqueror", true, &a, &k);
    bool two = false, none = false;               /* the system folders have more applications */
    for (int i = 1; i < n; i++) {
        two = two || !strcmp(a[i].name, "Two");
        none = none || !strcmp(a[i].name, "NoFile") || !strcmp(a[i].name, "Gone");
    }
    CHECK(n >= 2 && k == 1 && !strcmp(a[0].name, "One") && two && !none);
    free(a);
    CHECK(plat_app_set_default("text/x-conqueror", "two.desktop"));
    n = plat_apps_for("text/x-conqueror", false, &a, &k);
    CHECK(n == 2 && k == 2 && !strcmp(a[0].name, "Two") && !strcmp(a[1].name, "One"));
    free(a);
    CHECK(plat_app_set_default("text/x-other", "one.desktop") && plat_app_set_default("text/x-conqueror", "one.desktop"));
    n = plat_apps_for("text/x-conqueror", false, &a, &k);
    CHECK(n == 2 && !strcmp(a[0].name, "One"));
    free(a);
    CHECK(!plat_app_set_default("text/x-conqueror", "a;b") && !plat_app_set_default("x\n[y]", "one.desktop"));
    fx_file(L"open me.txt", "x");
    fx_path(f, L"open me.txt");
    const wchar_t *one[] = { f };
    CHECK(plat_app_open("two.desktop", one, 1));
    CHECK(!plat_app_open("not-there.desktop", one, 1));
}

TEST(links) {
    wchar_t dir[MAX_PATH * 2], f[MAX_PATH * 2], made[MAX_PATH * 2], to[MAX_PATH * 2], again[MAX_PATH * 2];
    fx_dir(L"ln");
    fx_file(L"ln/a b.txt", "x");
    fx_path(dir, L"ln"); fx_path(f, L"ln/a b.txt");
    CHECK(ops_new_shortcut(dir, f, made, MAX_PATH * 2) == 0 && !wcscmp(path_leaf(made), L"a b.txt - Link"));
    CHECK(plat_shell_link_target(made, to, MAX_PATH * 2) && !wcscmp(to, f));
    CHECK(ops_new_shortcut(dir, f, again, MAX_PATH * 2) == 0 && !wcscmp(path_leaf(again), L"a b.txt - Link (2)"));
}

TEST(fonts) {
    int n = 0;
    const void *icons = plat_font_icons(&n);
    CHECK(icons && n > 10000);
    PlatChar p[PLAT_PATH_MAX];
    CHECK(plat_font_for_char(0x65E5, false, p, PLAT_PATH_MAX) ? plat_attrs(p) != PLAT_ATTR_INVALID : 1);     /* no font: no picture, no crash */
}

/* CONQUEROR_BIG_DIR: a folder with many files. It shows the time until the first rows and until all rows. */
TEST(big_folder) {
    const char *big = getenv("CONQUEROR_BIG_DIR");
    if (!big) { printf("CONQUEROR_BIG_DIR is not set: skipped\n"); return; }
    wchar_t *w = px_wide(big);
    FsOptions o = { .sort = FS_SORT_NAME };
    FsListing *l = fs_open(w, &o);
    FsSnap s;
    do { s = fs_snap(l); Sleep(1); } while (s.status == FS_LOADING);
    double first, all;
    fs_timing(l, &first, &all);
    printf("%d items: first rows after %.1f ms, all after %.1f ms\n", s.count, first, all);
    CHECK(s.status == FS_READY && s.count > 0 && s.sorted);
    fs_release(l);
    free(w);
}

/* A FUSE mount with no program behind it: each call for it waits. The list of drives must come all the same. */
static bool write_id(const char *file, const char *text) {
    int fd = open(file, O_WRONLY);
    bool ok = fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text);
    if (fd >= 0) close(fd);
    return ok;
}
static int hung_mount(void) {
    char ids[2][64], dir[PATH_MAX], opt[128];
    snprintf(ids[0], 64, "0 %u 1", (unsigned)getuid());
    snprintf(ids[1], 64, "0 %u 1", (unsigned)getgid());
    if (unshare(CLONE_NEWUSER | CLONE_NEWNS) || !write_id("/proc/self/setgroups", "deny") || !write_id("/proc/self/uid_map", ids[0]) || !write_id("/proc/self/gid_map", ids[1])) return 77;
    snprintf(dir, sizeof dir, "%s/hung", wx(fixture_root));
    int fd = open("/dev/fuse", O_RDWR);
    snprintf(opt, sizeof opt, "fd=%d,rootmode=40000,user_id=0,group_id=0", fd);
    if (fd < 0 || mkdir(dir, 0755) || mount("nobody", dir, "fuse", MS_NOSUID | MS_NODEV, opt)) return 77;
    static wchar_t roots[32][PLAT_PATH_MAX];
    int bad = 0;
    for (int turn = 0; turn < 2; turn++) {
        uint64_t t = plat_ticks_ms();
        int n = plat_drive_roots(roots[0], PLAT_PATH_MAX, 32);
        t = plat_ticks_ms() - t;
        bad |= n < 1 || wcscmp(roots[0], L"/") || t > (turn ? 500 : 2500);
        for (int i = 0; i < n; i++) bad |= wcsstr(roots[i], L"/hung") != NULL;
        printf("  %d drives in %d ms\n", n, (int)t);
    }
    fflush(stdout);
    return bad;
}
TEST(mount_without_answer) {
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) _exit(hung_mount());
    int st = 0;
    waitpid(pid, &st, 0);
    if (WIFEXITED(st) && WEXITSTATUS(st) == 77) printf("  this system permits no FUSE mount in a user namespace: skipped\n");
    else CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

static void seen(void *ctx, const PlatChar *path, uint64_t at) {
    PlatChar *out = ctx;
    (void)at;
    if (wcslen(out) + wcslen(path) < 800) wcscat(wcscat(out, wcsrchr(path, L'/') + 1), L"|");
}
static void recent_files(void) {
    PlatChar at_dir[PATH_MAX];
    fx_path(at_dir, L"data");
    char *dir = px_u8(at_dir), line[2000], file[1100];
    CHECK(dir && mkdir(dir, 0700) == 0);
    const char *old = getenv("XDG_DATA_HOME");
    char *keep = old ? strdup(old) : NULL;
    setenv("XDG_DATA_HOME", dir, 1);
    static const char *const name[] = { "a & \xC3\xA4.txt", "b.txt" };
    for (int i = 0; i < 2; i++) { snprintf(file, sizeof file, "%s/%s", dir, name[i]); fclose(fopen(file, "w")); }
    snprintf(file, sizeof file, "%s/recently-used.xbel", dir);
    snprintf(line, sizeof line, "<?xml version=\"1.0\"?>\n<xbel>\n"
             "<bookmark href=\"file://%s/b.txt\" added=\"2026-01-01T10:00:00Z\" modified=\"2026-01-01T10:00:00Z\" visited=\"2026-01-01T10:00:00.5Z\">\n</bookmark>\n"
             "<bookmark href=\"file://%s/gone.txt\" visited=\"2026-01-03T10:00:00Z\"/>\n<bookmark href=\"https://example.org/\" visited=\"2026-01-04T10:00:00Z\"/>\n"
             "<bookmark href=\"file://%s/a%%20&amp;%%20%%C3%%A4.txt\" visited=\"2026-01-02T10:00:00Z\"/>\n</xbel>\n", dir, dir, dir);
    FILE *f = fopen(file, "w");
    fputs(line, f);
    fclose(f);
    PlatChar got[900] = L"";
    plat_shell_recent(10, seen, got);
    CHECK(!wcscmp(got, L"a & \u00E4.txt|b.txt|"));
    got[0] = 0;
    plat_shell_recent(1, seen, got);
    CHECK(!wcscmp(got, L"a & \u00E4.txt|"));
    if (keep) setenv("XDG_DATA_HOME", keep, 1); else unsetenv("XDG_DATA_HOME");
    free(keep);
    free(dir);
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "look")) {       /* for tools/linux/test_look.sh */
        PlatLook l;
        plat_shell_look(&l);
        printf("dark=%d accent=%d,%d,%d,%d contrast=%d animations=%d\n", l.dark, l.has_accent, l.accent[0], l.accent[1], l.accent[2], l.contrast, l.animations);
        return 0;
    }
    fx_begin(L"linux");
    RUN(protected_folders);
    RUN(recent_files);
    RUN(quiet_watch);
    RUN(rename_pairs);
    RUN(change_at_the_start);
    RUN(names_for_the_view);
    RUN(permissions);
    RUN(applications);
    RUN(links);
    RUN(fonts);
    RUN(big_folder);
    RUN(mount_without_answer);
    fx_end();
    return TEST_EXIT();
}
