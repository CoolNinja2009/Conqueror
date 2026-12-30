/* test_winclean.c: the large items of Windows (src/winclean.h) with a false Windows. No test starts a tool of Windows or asks for administrator rights.
 *
 * Started as `test_winclean windows <pipe>`, this program takes the place of ConquerorAdmin.exe for the tests of WcRun. */
#include "test.h"

#include <stdlib.h>

#include "elevate.h"
#include "plat/plat.h"
#include "plat/plat_safety.h"
#include "winclean.h"

/* ---- the false Windows ---- */

typedef struct Fake {
    const char *in[16];                    /* the lines from Conqueror */
    int n_in, at;
    char out[8192];
    char ran[2048];                        /* the tools that started, one line each */
    bool old_there, old_stays, no_start, strange;
    uint32_t code;                         /* the exit code of a clean */
    uint64_t free_now, gain, cache;
    const char *recommended, *packages;
    PlatFile *from, *to;                   /* the pipes, when this program is the helper */
    bool slow;
} Fake;

static bool f_read(void *u, char *buf, size_t cap) {
    Fake *f = u;
    if (f->from) {
        size_t n = 0;
        uint32_t got = 0;
        while (n + 1 < cap && plat_file_read(f->from, buf + n, 1, &got) && got) {
            if (buf[n] == '\n') { buf[n] = 0; return true; }
            n++;
        }
        return false;
    }
    if (f->at >= f->n_in) return false;
    snprintf(buf, cap, "%s", f->in[f->at++]);
    return true;
}
static bool f_write(void *u, const char *line) {
    Fake *f = u;
    if (f->to) return plat_file_write_all(f->to, line, strlen(line)) && plat_file_write_all(f->to, "\n", 1);
    strcat(f->out, line);
    strcat(f->out, "\n");
    return true;
}
static bool f_run(void *u, const wchar_t *exe, const wchar_t *args, WcLineFn line, void *lu, uint32_t *code) {
    Fake *f = u;
    char s[1024];
    snprintf(s, sizeof s, "%ls %ls\n", exe, args);
    strcat(f->ran, s);
    if (f->no_start) return false;
    *code = 0;
    if (wcsstr(args, L"AnalyzeComponentStore")) {
        line("Deployment Image Servicing and Management tool", lu);
        line("[==========================100.0%==========================]", lu);
        if (f->strange) return true;
        char b[200];
        line("Windows Explorer Reported Size of Component Store : 9.12 GB", lu);
        line("Actual Size of Component Store : 8.90 GB", lu);
        line("    Backups and Disabled Features : 2.00 GB", lu);
        line("    Cache and Temporary Data : 512.00 MB", lu);
        snprintf(b, sizeof b, "Number of Reclaimable Packages : %s", f->packages);
        line(b, lu);
        snprintf(b, sizeof b, "Component Store Cleanup Recommended : %s", f->recommended);
        line(b, lu);
        return true;
    }
    if (wcsstr(args, L"PerfSnap")) {
        char b[80];
        snprintf(b, sizeof b, "CacheSizeBytes=%llu", (unsigned long long)f->cache);
        if (!f->strange) line(b, lu);
        return true;
    }
    line("[===== 20.0% ]", lu);
    if (f->slow) plat_sleep(300);
    *code = f->code;
    f->free_now += f->gain;
    if (wcsstr(exe, L"cleanmgr") && !f->old_stays) f->old_there = false;
    return true;
}
static bool f_there(void *u) { return ((Fake *)u)->old_there; }
static uint64_t f_bytes(void *u) { (void)u; return 25000000000ull; }
static uint64_t f_free(void *u) { return ((Fake *)u)->free_now; }

static Fake fake(void) {
    return (Fake){ .old_there = true, .free_now = 100, .gain = 5000, .cache = 700, .recommended = "Yes", .packages = "4" };
}
static void serve(Fake *f) {
    WcHost h = { f, f_read, f_write, f_run, f_there, f_bytes, f_free };
    wc_serve(&h);
}
static bool said(const Fake *f, const char *s) { return strstr(f->out, s) != NULL; }

/* ---- the texts ---- */

TEST(texts_of_the_tools) {
    CHECK(wc_size_parse("434.51 MB") == (uint64_t)(434.51 * 1048576));
    CHECK(wc_size_parse("0 bytes") == 0 && wc_size_parse("2.00 GB") == 2147483648ull);
    CHECK(wc_size_parse("") == 0 && wc_size_parse("GB") == 0 && wc_size_parse("-3 GB") == 0 && wc_size_parse("3 apples") == 0);
    CHECK(wc_percent("[=====  20.0%   ]") == 20.0 && wc_percent("100% sure") == -1 && wc_percent("[ % ]") == -1 && wc_percent("[ 900% ]") == -1);
}

TEST(every_command_is_a_documented_one) {
    for (int i = 0; i < WC_ITEMS; i++) {
        const wchar_t *exe, *args;
        for (int s = WC_CHECK; s <= WC_CLEAN; s++) {
            if (!wc_command((WcItem)i, (WcStep)s, &exe, &args)) { CHECK(i == WC_PREVIOUS && s == WC_CHECK); continue; }
            CHECK(!wcschr(exe, L':') && !wcsstr(exe, L".."));       /* below the system folder */
            CHECK(!wcsstr(args, L"ResetBase") && !wcsstr(args, L"IncludePinnedFiles") && !wcsstr(args, L"Remove-Item"));
            if (s == WC_CHECK) CHECK(!wcsstr(args, L"Delete") && !wcsstr(args, L"StartComponentCleanup"));
        }
        WcItem back;
        CHECK(wc_word_parse(wc_word((WcItem)i), &back) && back == (WcItem)i);
        CHECK(strstr(wc_warning((WcItem)i), "can't be undone") != NULL);
    }
}

/* ---- the helper ---- */

TEST(check_then_clean) {
    Fake f = fake();
    f.in[f.n_in++] = "{\"op\":\"check\"}";
    f.in[f.n_in++] = "{\"op\":\"clean\",\"item\":\"previous\"}";
    f.in[f.n_in++] = "{\"op\":\"clean\",\"item\":\"components\"}";
    serve(&f);
    CHECK(!strncmp(f.out, "{\"type\":\"hello\",\"v\":1}\n", 23));
    CHECK(said(&f, "\"item\":\"previous\",\"present\":true,\"bytes\":25000000000"));
    CHECK(said(&f, "\"item\":\"delivery\",\"present\":true,\"bytes\":700"));
    CHECK(said(&f, "\"item\":\"components\",\"present\":true,\"bytes\":2684354560,\"recommended\":true"));
    CHECK(said(&f, "{\"type\":\"progress\",\"item\":\"previous\",\"percent\":20.0}"));
    CHECK(said(&f, "{\"type\":\"result\",\"item\":\"previous\",\"ok\":true,\"freed\":5000,\"restart\":false}"));
    CHECK(said(&f, "{\"type\":\"result\",\"item\":\"components\",\"ok\":true"));
    CHECK(strstr(f.ran, "cleanmgr.exe /autoclean\n") != NULL);
    CHECK(strstr(f.ran, "/StartComponentCleanup\n") != NULL);
    CHECK(!strstr(f.ran, "Delete-DeliveryOptimizationCache"));       /* nobody asked for it */
}

TEST(nothing_goes_without_a_check) {
    Fake f = fake();
    f.in[f.n_in++] = "{\"op\":\"clean\",\"item\":\"previous\"}";
    f.in[f.n_in++] = "{\"op\":\"clean\",\"item\":\"C:\\\\Users\"}";
    f.in[f.n_in++] = "{\"op\":\"format\"}";
    f.in[f.n_in++] = "not json";
    f.in[f.n_in++] = "[]";
    serve(&f);
    CHECK(f.ran[0] == 0 && f.old_there);
    int errors = 0;
    for (const char *p = f.out; (p = strstr(p, "\"type\":\"error\"")) != NULL; p++) errors++;
    CHECK(errors == 5);
}

TEST(one_clean_for_each_check) {
    Fake f = fake();
    f.in[f.n_in++] = "{\"op\":\"check\"}";
    f.in[f.n_in++] = "{\"op\":\"clean\",\"item\":\"delivery\"}";
    f.in[f.n_in++] = "{\"op\":\"clean\",\"item\":\"delivery\"}";
    serve(&f);
    const char *first = strstr(f.ran, "Delete-DeliveryOptimizationCache");
    CHECK(first && !strstr(first + 1, "Delete-DeliveryOptimizationCache"));
    CHECK(said(&f, "\"error\":\"request\""));
}

TEST(an_absent_item_does_not_start) {
    Fake f = fake();
    f.old_there = false;
    f.cache = 0;
    f.recommended = "No";
    f.packages = "0";
    f.in[f.n_in++] = "{\"op\":\"check\"}";
    f.in[f.n_in++] = "{\"op\":\"clean\",\"item\":\"previous\"}";
    f.in[f.n_in++] = "{\"op\":\"clean\",\"item\":\"delivery\"}";
    f.in[f.n_in++] = "{\"op\":\"clean\",\"item\":\"components\"}";
    serve(&f);
    CHECK(!strstr(f.ran, "cleanmgr") && !strstr(f.ran, "Delete-") && !strstr(f.ran, "StartComponentCleanup"));
    CHECK(!said(&f, "\"type\":\"result\""));
}

TEST(a_strange_answer_stops_the_item) {
    Fake f = fake();
    f.strange = true;
    f.in[f.n_in++] = "{\"op\":\"check\"}";
    f.in[f.n_in++] = "{\"op\":\"clean\",\"item\":\"components\"}";
    f.in[f.n_in++] = "{\"op\":\"clean\",\"item\":\"delivery\"}";
    serve(&f);
    CHECK(said(&f, "\"item\":\"components\",\"present\":false,\"error\":\"answer\""));
    CHECK(said(&f, "\"item\":\"delivery\",\"present\":false,\"error\":\"answer\""));
    CHECK(!strstr(f.ran, "StartComponentCleanup") && !strstr(f.ran, "Delete-"));
}

TEST(failures_are_not_a_success) {
    Fake f = fake();
    f.code = 1726;
    f.in[f.n_in++] = "{\"op\":\"check\"}";
    f.in[f.n_in++] = "{\"op\":\"clean\",\"item\":\"components\"}";
    serve(&f);
    CHECK(said(&f, "\"ok\":false,\"error\":\"tool\",\"code\":1726"));
    f = fake();
    f.old_stays = true;                    /* cleanmgr gives 0, but the files stay */
    f.in[f.n_in++] = "{\"op\":\"check\"}";
    f.in[f.n_in++] = "{\"op\":\"clean\",\"item\":\"previous\"}";
    serve(&f);
    CHECK(said(&f, "\"ok\":false,\"error\":\"still_there\""));
    f = fake();
    f.code = 3010;
    f.in[f.n_in++] = "{\"op\":\"check\"}";
    f.in[f.n_in++] = "{\"op\":\"clean\",\"item\":\"components\"}";
    serve(&f);
    CHECK(said(&f, "\"ok\":true,\"freed\":5000,\"restart\":true"));
    f = fake();
    f.no_start = true;
    f.in[f.n_in++] = "{\"op\":\"check\"}";
    serve(&f);
    CHECK(said(&f, "\"item\":\"delivery\",\"present\":false,\"error\":\"start\""));
}

TEST(the_arguments_of_the_helper) {
    ElevJob j = { .op = ELEV_WINDOWS, .target = L"\\\\.\\pipe\\ConquerorWindows-1" }, back;
    wchar_t *p = elev_build(&j);
    CHECK(p != NULL);
    if (p) CHECK_WSTR(p, L"windows \\\\.\\pipe\\ConquerorWindows-1");
    free(p);
    const wchar_t *ok[] = { L"windows", L"\\\\.\\pipe\\ConquerorWindows-1" };
    CHECK(elev_parse(2, ok, &back) && back.op == ELEV_WINDOWS && back.count == 0);
    elev_free(&back);
    const wchar_t *more[] = { L"windows", L"\\\\.\\pipe\\x", L"--", L"C:\\x" };
    CHECK(!elev_parse(4, more, &back));
    CHECK(!plat_admin_pipe_open(L"C:\\x.txt", true));      /* a name that is no pipe opens nothing */
}

/* ---- the end in Conqueror, with this program as the helper ---- */

static WcPoll wait_for(WcRun *r, WcState s) {
    WcPoll p;
    for (int i = 0; i < 400; i++) {
        wc_run_poll(r, &p);
        if (p.state == s) break;
        plat_sleep(25);
    }
    return p;
}

static wchar_t self[MAX_PATH];

TEST(a_session_with_a_false_helper) {
    WcRun *r = wc_run_new(NULL);
    wc_run_set_admin(r, self, true);
    CHECK(!wc_run_clean(r, WC_PREVIOUS));  /* no check yet */
    CHECK(wc_run_check(r, NULL));
    WcPoll p = wait_for(r, WC_READY);
    CHECK(p.state == WC_READY && !p.error[0]);
    CHECK(p.info[WC_PREVIOUS].present && p.info[WC_PREVIOUS].bytes == 25000000000ull);
    CHECK(p.info[WC_COMPONENTS].present && p.info[WC_COMPONENTS].recommended);
    CHECK(wc_run_clean(r, WC_COMPONENTS));
    CHECK(!wc_run_clean(r, WC_PREVIOUS));  /* one at a time */
    CHECK(!wc_run_check(r, NULL));
    p = wait_for(r, WC_READY);
    CHECK(p.info[WC_COMPONENTS].cleaned && p.info[WC_COMPONENTS].freed == 5000 && !p.info[WC_COMPONENTS].present);
    CHECK(p.info[WC_PREVIOUS].present);
    CHECK(!wc_run_clean(r, WC_COMPONENTS));
    CHECK(wc_run_check(r, NULL));          /* the same session: no second prompt */
    p = wait_for(r, WC_READY);
    CHECK(p.info[WC_COMPONENTS].present && !p.info[WC_COMPONENTS].cleaned);
    wc_run_free(r);
}

TEST(a_helper_that_ends_early) {
    WcRun *r = wc_run_new(NULL);
    wchar_t cmd[MAX_PATH];
    GetSystemDirectoryW(cmd, MAX_PATH - 20);
    wcscat(cmd, L"\\whoami.exe");          /* it does not know the arguments, and it ends */
    wc_run_set_admin(r, cmd, true);
    CHECK(wc_run_check(r, NULL));
    WcPoll p = wait_for(r, WC_OFF);
    CHECK(p.state == WC_OFF && p.error[0] && !p.info[WC_PREVIOUS].checked);
    wc_run_free(r);
}

TEST(close_while_a_tool_works) {
    WcRun *r = wc_run_new(NULL);
    wc_run_set_admin(r, self, true);
    CHECK(wc_run_check(r, NULL));
    wait_for(r, WC_READY);
    CHECK(wc_run_clean(r, WC_COMPONENTS));
    wc_run_free(r);                        /* no hang and no crash */
    CHECK(true);
}

int wmain(int argc, wchar_t **argv) {
    if (argc == 3 && !wcscmp(argv[1], L"windows")) {
        wchar_t name[256];
        Fake f = fake();
        f.slow = true;
        swprintf(name, 256, L"%ls-out", argv[2]);
        f.to = plat_admin_pipe_open(name, true);
        swprintf(name, 256, L"%ls-in", argv[2]);
        f.from = plat_admin_pipe_open(name, false);
        if (!f.to || !f.from) return 1;
        serve(&f);
        return 0;
    }
    GetModuleFileNameW(NULL, self, MAX_PATH);
    RUN(texts_of_the_tools);
    RUN(every_command_is_a_documented_one);
    RUN(check_then_clean);
    RUN(nothing_goes_without_a_check);
    RUN(one_clean_for_each_check);
    RUN(an_absent_item_does_not_start);
    RUN(a_strange_answer_stops_the_item);
    RUN(failures_are_not_a_success);
    RUN(the_arguments_of_the_helper);
    RUN(a_session_with_a_false_helper);
    RUN(a_helper_that_ends_early);
    RUN(close_while_a_tool_works);
    return TEST_EXIT();
}
