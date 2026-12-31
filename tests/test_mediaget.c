/* The download of ffmpeg and libmpv: a small web server in this process, small packages that ConquerorArc makes, and a false folder of
 * Conqueror. "test_mediaget child <fixture> <port> <step>" is one more process: it does one run, and stops at once after the step. */
#include <winsock2.h>
#include "test.h"

#include <aclapi.h>
#include <shellapi.h>
#include <stdlib.h>

#include "arc.h"
#include "mediaget.h"
#include "plat/plat.h"
#include "plat/plat_file.h"
#include "plat/plat_hash.h"
#include "plat/plat_sync.h"
#include "util.h"

#define WAIT_MS 60000

/* ---- the server ---- */

static SOCKET listener;
static int port;
static PlatLock lock;
static int asked;                       /* requests since the last look */
static unsigned long long from;         /* the first byte of the last request */
static int cut;                         /* percent of the file after which the connection ends, 0: all of it */
static bool wrong, offline, slow;

static unsigned serve(void *arg) {
    (void)arg;
    for (;;) {
        SOCKET c = accept(listener, NULL, NULL);
        if (c == INVALID_SOCKET) return 0;
        char q[4096], head[300];
        int n = 0, k;
        while (n < (int)sizeof q - 1 && (k = recv(c, q + n, (int)sizeof q - 1 - n, 0)) > 0) { n += k; q[n] = 0; if (strstr(q, "\r\n\r\n")) break; }
        q[n > 0 ? n : 0] = 0;
        const char *range = strstr(q, "Range: bytes=");
        plat_lock(&lock);
        asked++;
        from = range ? strtoull(range + 13, NULL, 10) : 0;
        unsigned long long at = from;
        int end = cut;
        bool bad = wrong, off = offline, wait = slow;
        plat_unlock(&lock);
        wchar_t rel[64], path[MAX_PATH * 2];
        const char *name = !strncmp(q, "GET /", 5) ? q + 5 : "";
        swprintf(rel, 64, L"web\\%.*hs", (int)strcspn(name, " "), name);
        fx_path(path, rel);
        FILE *f = off ? NULL : _wfopen(path, L"rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            char *body = malloc((size_t)size);
            fseek(f, 0, SEEK_SET);
            fread(body, 1, (size_t)size, f);
            fclose(f);
            if (bad) body[size / 2] ^= 1;
            k = snprintf(head, sizeof head, "HTTP/1.1 %s\r\nContent-Length: %llu\r\nContent-Range: bytes %llu-%ld/%ld\r\nConnection: close\r\n\r\n",
                         at ? "206 Partial Content" : "200 OK", size - at, at, size - 1, size);
            send(c, head, k, 0);
            unsigned long long stop = end ? (unsigned long long)size * end / 100 : (unsigned long long)size;
            while (at < stop) {
                k = send(c, body + at, (int)(stop - at < 20000 ? stop - at : 20000), 0);
                if (k <= 0) break;
                at += k;
                if (wait) Sleep(60);
            }
            free(body);
        } else if (!off) send(c, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", 66, 0);
        shutdown(c, SD_BOTH);
        closesocket(c);
    }
}

static int requests(void) { plat_lock(&lock); int n = asked; asked = 0; plat_unlock(&lock); return n; }
static void server(int stop, bool bad, bool off) { plat_lock(&lock); cut = stop; wrong = bad; offline = off; slow = false; asked = 0; plat_unlock(&lock); }

/* ---- the packages ---- */

static MediaFile tools[2] = { { "ffmpeg.exe" }, { "avcodec-62.dll" } }, player[1] = { { "libmpv-2.dll" } };
static MediaPackage list[2] = { { .name = "ffmpeg", .version = "2", .files = tools, .count = 2 }, { .name = "mpv", .version = "5", .files = player, .count = 1 } };
static char urls[2][80];

static void sum_of(const wchar_t *path, uint8_t out[32], uint64_t *size) {
    FILE *f = _wfopen(path, L"rb");
    PlatHash *h = plat_hash_new(PLAT_HASH_SHA256);
    char b[8192];
    size_t n;
    *size = 0;
    while (f && (n = fread(b, 1, sizeof b, f)) > 0) { plat_hash_add(h, b, n); *size += n; }
    if (f) fclose(f);
    plat_hash_finish(h, out, 32);
    plat_hash_free(h);
}

static void table(void) {
    for (int i = 0; i < 2; i++) {
        wchar_t rel[80], path[MAX_PATH * 2];
        uint64_t size;
        for (int k = 0; k < list[i].count; k++) {
            swprintf(rel, 80, L"src\\%hs\\%hs", list[i].name, list[i].files[k].name);
            fx_path(path, rel);
            sum_of(path, (uint8_t *)list[i].files[k].sum, &size);
        }
        swprintf(rel, 80, L"web\\%hs.7z", list[i].name);
        fx_path(path, rel);
        sum_of(path, list[i].sum, &list[i].size);
        snprintf(urls[i], sizeof urls[i], "http://127.0.0.1:%d/%s.7z", port, list[i].name);
        list[i].url = urls[i];
    }
}

static void noise(const wchar_t *rel, unsigned seed) {        /* 7-Zip can't make it smaller, so the package has a useful size */
    static char data[300001];
    for (int i = 0; i < 300000; i++) { seed = seed * 1103515245u + 12345u; data[i] = (char)(33 + (seed >> 16) % 90); }
    fx_file(rel, data);
}

static bool pack(const wchar_t *name) {
    wchar_t rel[80], from_dir[MAX_PATH * 2], out[MAX_PATH * 2];
    ArcSource s[8];
    static wchar_t disk[8][MAX_PATH * 2], names[8][64];
    int n = 0;
    swprintf(rel, 80, L"src\\%ls", name);
    fx_path(from_dir, rel);
    PlatDir *d = plat_dir_open(from_dir, 0);
    PlatDirEntry e;
    while (d && n < 8 && plat_dir_next(d, &e)) {
        if (e.name[0] == L'.') continue;
        swprintf(disk[n], MAX_PATH * 2, L"%ls\\%ls", from_dir, e.name);
        swprintf(names[n], 64, L"%ls", e.name);
        s[n] = (ArcSource){ disk[n], names[n] };
        n++;
    }
    if (d) plat_dir_close(d);
    swprintf(rel, 80, L"web\\%ls.7z", name);
    fx_path(out, rel);
    ArcRequest r = { .op = ARC_OP_CREATE, .archive = out, .kind = ARC_KIND_7Z, .level = 1, .solid = true, .sources = s, .source_count = n };
    ArcJob *j = arc_start(&r, NULL, NULL);
    ArcResult res;
    while (!arc_finished(j, &res)) Sleep(5);
    arc_free(j);
    return res.status == ARC_OK;
}

/* ---- one run ---- */

static bool on_metered;
static bool metered(void) { return on_metered; }
static const wchar_t *app(void) { static wchar_t p[MAX_PATH * 2]; fx_path(p, L"app"); return p; }
static bool there(const wchar_t *rel) { wchar_t p[MAX_PATH * 2]; fx_path(p, rel); return plat_attrs(p) != PLAT_ATTR_INVALID; }

static void setup(void) {
    static wchar_t down[MAX_PATH * 2];
    fx_path(down, L"state\\media");
    mediaget_init(&(MediaConfig){ .app = app(), .folder = down, .agent = "Conqueror/test", .list = list, .count = 2, .metered = metered });
}

static MediaInfo wait_end(void) {
    MediaInfo i;
    for (DWORD t = GetTickCount();; Sleep(5)) {
        mediaget_get(&i);
        if (mediaget_ended(i.state) || GetTickCount() - t > WAIT_MS) break;
    }
    mediaget_quit();
    return i;
}
static MediaInfo run(bool user) { setup(); mediaget_start(user); return wait_end(); }

static void clear(void) {
    wchar_t p[MAX_PATH * 2];
    fx_remove_tree(app());
    fx_path(p, L"state");
    fx_remove_tree(p);
    fx_dir(L"app");
    fx_dir(L"state");
    fx_file(L"app\\ConquerorPlayer.exe", "1");
    on_metered = false;
    server(0, false, false);
}

static bool same(const wchar_t *a, const wchar_t *b) {
    wchar_t p[MAX_PATH * 2], q[MAX_PATH * 2];
    uint8_t x[32], y[32];
    uint64_t n, m;
    fx_path(p, a);
    fx_path(q, b);
    sum_of(p, x, &n);
    sum_of(q, y, &m);
    return n && n == m && !memcmp(x, y, 32);
}

static bool new_tools(void) {
    return same(L"app\\ffmpeg\\ffmpeg.exe", L"src\\ffmpeg\\ffmpeg.exe") && same(L"app\\ffmpeg\\avcodec-62.dll", L"src\\ffmpeg\\avcodec-62.dll") &&
           there(L"app\\ffmpeg\\package.txt") && there(L"app\\ffmpeg\\licenses");
}
static bool new_player(void) { return same(L"app\\mpv\\libmpv-2.dll", L"src\\mpv\\libmpv-2.dll") && there(L"app\\mpv\\package.txt"); }
static bool tidy(void) {
    return !there(L"app\\ffmpeg.new") && !there(L"app\\ffmpeg.old") && !there(L"app\\mpv.new") && !there(L"app\\mpv.old") &&
           !there(L"state\\media\\ffmpeg-2.7z.part") && !there(L"state\\media\\mpv-5.7z.part");
}

/* The tools of the version before, as a package made them. */
static void old_tools(void) {
    fx_dir(L"app\\ffmpeg");
    fx_file(L"app\\ffmpeg\\ffmpeg.exe", "old program");
    fx_file(L"app\\ffmpeg\\avcodec-61.dll", "old library");
    fx_file(L"app\\ffmpeg\\package.txt", "0000000000000000000000000000000000000000000000000000000000000000\r\nffmpeg.exe\r\navcodec-61.dll\r\n");
}
static bool old_complete(void) { return there(L"app\\ffmpeg\\avcodec-61.dll") && !same(L"app\\ffmpeg\\ffmpeg.exe", L"src\\ffmpeg\\ffmpeg.exe") && there(L"app\\ffmpeg\\ffmpeg.exe"); }

static PlatProc *child(int step) {
    wchar_t exe[MAX_PATH], cmd[MAX_PATH * 3];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    swprintf(cmd, MAX_PATH * 3, L"\"%ls\" child \"%ls\" %d %d", exe, fixture_root, port, step);
    return plat_proc_start(&(PlatProcSpec){ .exe = exe, .cmdline = cmd, .flags = PLAT_PROC_NO_WINDOW });
}
static uint32_t child_end(PlatProc *p) {
    uint32_t code = 99;
    if (!p) return code;
    if (plat_wait(p, WAIT_MS)) plat_proc_exit_code(p, &code);
    else plat_proc_kill(p, 98);
    plat_proc_free(p);
    return code;
}

/* ---- the tests ---- */

TEST(fresh) {
    clear();
    CHECK(run(false).state == MEDIA_READY);
    CHECK(new_tools());
    CHECK(new_player());
    CHECK(tidy());
    CHECK(requests() == 2);
}

TEST(current) {
    CHECK(run(false).state == MEDIA_READY);         /* the folders of the test before this one */
    CHECK(requests() == 0);
}

TEST(adopt) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"app\\ffmpeg\\package.txt");
    DeleteFileW(p);
    fx_path(p, L"app\\mpv\\package.txt");
    DeleteFileW(p);
    CHECK(run(false).state == MEDIA_READY);
    CHECK(requests() == 0);
    CHECK(there(L"app\\ffmpeg\\package.txt"));
    CHECK(there(L"app\\mpv\\package.txt"));
}

TEST(deleted) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"app\\ffmpeg\\ffmpeg.exe");
    DeleteFileW(p);
    CHECK(run(false).state == MEDIA_READY);
    CHECK(requests() == 1);
    CHECK(new_tools());
}

TEST(without_the_player) {                          /* the option of setup is off: libmpv is of no use */
    clear();
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"app\\ConquerorPlayer.exe");
    DeleteFileW(p);
    CHECK(run(false).state == MEDIA_READY);
    CHECK(new_tools());
    CHECK(!there(L"app\\mpv"));
}

TEST(bad_sum) {
    clear();
    old_tools();
    server(0, true, false);
    MediaInfo i = run(false);
    CHECK(i.state == MEDIA_BAD_FILE);
    CHECK(i.name && !strcmp(i.name, "ffmpeg"));
    CHECK(old_complete());
    CHECK(tidy());
}

TEST(resume) {
    clear();
    old_tools();
    server(50, false, false);
    CHECK(run(false).state == MEDIA_NO_ANSWER);
    CHECK(there(L"state\\media\\ffmpeg-2.7z.part"));
    CHECK(old_complete());
    server(0, false, false);
    setup();
    mediaget_start(false);
    unsigned long long first = 0;
    for (DWORD t = GetTickCount(); !first && GetTickCount() - t < WAIT_MS; Sleep(1)) { plat_lock(&lock); if (asked == 1) first = from; plat_unlock(&lock); }
    CHECK(wait_end().state == MEDIA_READY);
    CHECK(first == list[0].size / 2);
    CHECK(new_tools());
    CHECK(tidy());
}

TEST(no_server) {
    clear();
    old_tools();
    server(0, false, true);
    CHECK(run(false).state == MEDIA_NO_ANSWER);
    CHECK(old_complete());
    CHECK(run(true).state == MEDIA_NO_ANSWER);       /* the user can try again */
}

TEST(in_use) {
    clear();
    old_tools();
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"app\\ffmpeg\\ffmpeg.exe");
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    MediaInfo i = run(false);
    CHECK(i.state == MEDIA_IN_USE);
    CHECK(i.name && !strcmp(i.name, "ffmpeg"));
    CHECK(old_complete());
    CHECK(new_player());                            /* the other package does not wait for it */
    CloseHandle(h);
    requests();
    CHECK(run(false).state == MEDIA_READY);
    CHECK(requests() == 0);
    CHECK(new_tools());
    CHECK(!there(L"app\\ffmpeg\\avcodec-61.dll"));
    CHECK(tidy());
}

static bool deny(bool on) {
    static PACL old;
    static PSECURITY_DESCRIPTOR sd;
    PACL now = old;
    if (on) {
        EXPLICIT_ACCESSW ea = { .grfAccessPermissions = FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY, .grfAccessMode = DENY_ACCESS, .grfInheritance = NO_INHERITANCE };
        BuildTrusteeWithNameW(&ea.Trustee, L"Everyone");
        if (GetNamedSecurityInfoW(app(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &old, NULL, &sd) || SetEntriesInAclW(1, &ea, old, &now)) return false;
    }
    return !SetNamedSecurityInfoW((LPWSTR)app(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, now, NULL);
}

TEST(no_rights) {
    clear();
    old_tools();
    CHECK(deny(true));
    CHECK(run(false).state == MEDIA_NO_RIGHTS);
    CHECK(requests() == 0);
    CHECK(old_complete());
    CHECK(deny(false));
}

TEST(no_space) {
    clear();
    uint64_t size = list[0].size;
    list[0].size = 1ull << 55;
    CHECK(run(false).state == MEDIA_NO_SPACE);
    CHECK(requests() == 0);
    list[0].size = size;
}

TEST(a_metered_connection) {
    clear();
    on_metered = true;
    CHECK(run(false).state == MEDIA_METERED);
    CHECK(requests() == 0);
    CHECK(run(true).state == MEDIA_READY);
    CHECK(run(false).state == MEDIA_READY);          /* all is there: the cost does not matter */
}

TEST(files_of_the_user_stay) {
    clear();
    old_tools();
    fx_file(L"app\\ffmpeg\\ffplay.exe", "mine");
    fx_dir(L"app\\mpv");
    fx_file(L"app\\mpv\\mpv.exe", "mine");           /* player_find_mpv looks for it there */
    fx_dir(L"app\\mpv\\portable_config");
    fx_file(L"app\\mpv\\portable_config\\mpv.conf", "mine");
    CHECK(run(false).state == MEDIA_READY);
    CHECK(new_tools());
    CHECK(new_player());
    CHECK(there(L"app\\ffmpeg\\ffplay.exe"));
    CHECK(there(L"app\\mpv\\mpv.exe"));
    CHECK(there(L"app\\mpv\\portable_config\\mpv.conf"));
    CHECK(!there(L"app\\ffmpeg\\avcodec-61.dll"));
    CHECK(tidy());
}

TEST(two) {
    clear();
    plat_lock(&lock);
    slow = true;
    plat_unlock(&lock);
    PlatProc *a = child(0), *b = child(0);
    CHECK(child_end(a) == MEDIA_READY);
    CHECK(child_end(b) == MEDIA_READY);
    CHECK(requests() == 2);                         /* one for each package */
    CHECK(new_tools());
    CHECK(new_player());
}

/* The process ends after each step of a change. The tools are complete after the next start, also without a server when the package is here. */
TEST(steps) {
    for (int step = 1; step <= 6; step++) {
        clear();
        old_tools();
        fx_file(L"app\\ffmpeg\\ffplay.exe", "mine");
        CHECK(child_end(child(step)) == 50);
        if (step >= 3) server(0, false, true);
        MediaInfo i = run(false);
        CHECK(i.state == (step >= 3 ? MEDIA_NO_ANSWER : MEDIA_READY));       /* libmpv is still missing without a server */
        if (step >= 3) CHECK(i.name && !strcmp(i.name, "mpv"));
        CHECK(new_tools());
        CHECK(there(L"app\\ffmpeg\\ffplay.exe"));
        CHECK(!there(L"app\\ffmpeg\\avcodec-61.dll"));
        CHECK(!there(L"app\\ffmpeg.new") && !there(L"app\\ffmpeg.old"));
        if (test_failures) { printf("  after step %d\n", step); return; }
    }
}

TEST(from_file) {
    clear();
    server(0, false, true);
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"src\\ffmpeg\\ffmpeg.exe");
    setup();
    mediaget_use_file(p);
    CHECK(wait_end().state == MEDIA_BAD_FILE);
    CHECK(!there(L"app\\ffmpeg"));
    CHECK(there(L"src\\ffmpeg\\ffmpeg.exe"));        /* the file of the user stays */
    fx_path(p, L"web\\mpv.7z");
    setup();
    mediaget_use_file(p);
    MediaInfo i = wait_end();
    CHECK(i.state == MEDIA_NO_ANSWER);              /* the other one is missing */
    CHECK(i.name && !strcmp(i.name, "ffmpeg"));
    CHECK(new_player());
    fx_path(p, L"web\\ffmpeg.7z");
    setup();
    mediaget_use_file(p);
    CHECK(wait_end().state == MEDIA_READY);
    CHECK(new_tools());
    CHECK(there(L"web\\ffmpeg.7z"));
}

/* The end of Conqueror or an update can come while the worker unpacks. The download is right, so it stays. */
static volatile LONG at_step;
static void hold(int step) { if (step == 1 && !at_step) { at_step = 1; Sleep(400); } }

TEST(a_stop_keeps_the_download) {
    clear();
    old_tools();
    at_step = 0;
    mediaget_test_step = hold;
    setup();
    mediaget_start(false);
    for (DWORD t = GetTickCount(); !at_step && GetTickCount() - t < WAIT_MS; Sleep(1)) {}
    mediaget_quit();
    mediaget_test_step = NULL;
    CHECK(there(L"state\\media\\ffmpeg-2.7z"));
    CHECK(old_complete());
    requests();
    CHECK(run(false).state == MEDIA_READY);
    CHECK(requests() == 1);                         /* only libmpv */
    CHECK(new_tools());
    CHECK(tidy());
}

/* A virus scanner can stop ConquerorArc. The download is right: no second download, and a text that tells the cause. */
TEST(no_program_to_unpack) {
    clear();
    wchar_t exe[MAX_PATH], away[MAX_PATH + 8];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wcscpy(wcsrchr(exe, L'\\') + 1, L"ConquerorArc.exe");
    swprintf(away, MAX_PATH + 8, L"%ls.away", exe);
    CHECK(MoveFileW(exe, away));
    MediaInfo i = run(false);
    CHECK(MoveFileW(away, exe));
    CHECK(i.state == MEDIA_NOT_UNPACKED);
    CHECK(there(L"state\\media\\ffmpeg-2.7z"));
    CHECK(!there(L"app\\ffmpeg.new"));
    requests();
    CHECK(run(false).state == MEDIA_READY);
    CHECK(requests() == 1);
}

/* A power loss can leave a file with the right name and the wrong bytes. "Check again" finds and repairs it. */
TEST(check_again) {
    clear();
    CHECK(run(false).state == MEDIA_READY);
    fx_file(L"app\\ffmpeg\\avcodec-62.dll", "damaged");
    requests();
    CHECK(run(false).state == MEDIA_READY);          /* a usual start reads no file */
    CHECK(requests() == 0);
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"app\\ffmpeg\\ffmpeg.exe");
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(run(true).state == MEDIA_IN_USE);
    CloseHandle(h);
    CHECK(requests() == 1);
    CHECK(run(false).state == MEDIA_READY);          /* the next start changes the folders */
    CHECK(requests() == 0);
    CHECK(new_tools());
    CHECK(tidy());
    CHECK(run(true).state == MEDIA_READY);
    CHECK(requests() == 0);
}

/* One package waits for the next start and the other one fails: the failure is what the user must know. */
TEST(a_failure_is_not_hidden) {
    clear();
    old_tools();
    wchar_t p[MAX_PATH * 2], web[MAX_PATH * 2], away[MAX_PATH * 2];
    fx_path(p, L"app\\ffmpeg\\ffmpeg.exe");
    fx_path(web, L"web\\mpv.7z");
    fx_path(away, L"web\\mpv.away");
    CHECK(MoveFileW(web, away));
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    MediaInfo i = run(false);
    CloseHandle(h);
    CHECK(MoveFileW(away, web));
    CHECK(i.state == MEDIA_NO_ANSWER);
    CHECK(i.name && !strcmp(i.name, "mpv"));
}

static int stop_at;
static void stop(int step) { if (step == stop_at) TerminateProcess(GetCurrentProcess(), 50); }

int main(void) {
    SetConsoleOutputCP(CP_UTF8);
    int argc;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc == 5 && !wcscmp(argv[1], L"child")) {
        wcscpy(fixture_root, argv[2]);
        port = _wtoi(argv[3]);
        stop_at = _wtoi(argv[4]);
        mediaget_test_step = stop;
        table();
        return run(false).state;
    }
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    int n = sizeof a;
    if (bind(listener, (struct sockaddr *)&a, sizeof a) || listen(listener, 8) || getsockname(listener, (struct sockaddr *)&a, &n)) return 2;
    port = ntohs(a.sin_port);
    plat_thread_detach(serve, NULL);

    fx_begin(L"mediaget");
    static const wchar_t *const dirs[] = { L"web", L"src", L"src\\ffmpeg", L"src\\ffmpeg\\licenses", L"src\\mpv" };
    for (int i = 0; i < countof(dirs); i++) fx_dir(dirs[i]);
    noise(L"src\\ffmpeg\\ffmpeg.exe", 1);
    noise(L"src\\ffmpeg\\avcodec-62.dll", 2);
    fx_file(L"src\\ffmpeg\\licenses\\SOURCE.txt", "source");
    noise(L"src\\mpv\\libmpv-2.dll", 3);
    CHECK(pack(L"ffmpeg") && pack(L"mpv"));
    table();
    RUN(fresh);
    RUN(current);
    RUN(adopt);
    RUN(deleted);
    RUN(without_the_player);
    RUN(bad_sum);
    RUN(resume);
    RUN(no_server);
    RUN(in_use);
    RUN(no_rights);
    RUN(no_space);
    RUN(a_metered_connection);
    RUN(files_of_the_user_stay);
    RUN(two);
    RUN(steps);
    RUN(from_file);
    RUN(a_stop_keeps_the_download);
    RUN(no_program_to_unpack);
    RUN(check_again);
    RUN(a_failure_is_not_hidden);
    fx_end();
    return TEST_EXIT();
}
