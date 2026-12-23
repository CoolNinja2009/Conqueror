/* test-text: as it is
 * test_copy_jobs.c: the model of the safe copies (src/copy_jobs.c), and one copy through src/disks_read.c with the real ConquerorDisk. All
 * files are in the fixture folder. */
#include "test.h"

#include <stdlib.h>

#include "copy_jobs.h"
#include "disks_read.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"
#include "util.h"

#ifdef _WIN32
#define SEP "\\"
#define WSEP L"\\"
#else
#define SEP "/"
#define WSEP L"/"
#endif
#define CHECK_STR(a, b) CHECK((a) && !strcmp((a), (b)))
static bool there(const wchar_t *leaf) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, leaf);
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}
static char *here(const wchar_t *leaf) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, leaf);
    return u8_dup_w(p);
}

TEST(sizes_and_dates) {
    uint64_t v = 0;
    CHECK(copy_size("10", &v) && v == 10000000);
    CHECK(copy_size("1.5 GB", &v) && v == 1500000000);
    CHECK(copy_size(" 4096b ", &v) && v == 4096);
    CHECK(copy_size("2k", &v) && v == 2000);
    CHECK(!copy_size("", &v) && !copy_size("inf", &v) && !copy_size("-3", &v) && !copy_size("5 q", &v) && !copy_size("5 MBs", &v) && !copy_size("9e30", &v));
    int64_t a = 0, b = 0;
    CHECK(copy_date("2026-12-23", false, &a) && copy_date("2026-12-23", true, &b));
    CHECK(b - a == 86400000 - 1);
    CHECK(a > 1798000000000ll - 86400000ll * 30 && a < 1798000000000ll + 86400000ll * 30);
    CHECK(copy_date("2028-02-29", false, &a) && !copy_date("2026-02-29", false, &a) && !copy_date("2026-13-01", false, &a) && !copy_date("2026-12-23x", false, &a) && !copy_date("23.12.2026", false, &a));
}

TEST(ask_and_json) {
    CopyAsk a;
    char t[300];
    copy_ask_init(&a);
    CHECK(copy_ask_wrong(&a, t, sizeof t) && t[0]);
    CHECK(!copy_ask_json(&a));
    CHECK(copy_ask_source(&a, "D:\\Photos \"1\"" SEP "\xC3\x9C") && !copy_ask_source(&a, "D:\\Photos \"1\"" SEP "\xC3\x9C") && copy_ask_source(&a, "D:\\b"));
    CHECK(copy_ask_wrong(&a, t, sizeof t));
    for (int i = 0; i < COPY_TARGETS + 1; i++) { snprintf(t, sizeof t, "E:\\%d", i); CHECK(copy_ask_target(&a, t) == (i < COPY_TARGETS)); }
    for (int i = COPY_TARGETS - 1; i > 0; i--) copy_ask_no_target(&a, i);
    CHECK(a.n_targets == 1 && !copy_ask_wrong(&a, t, sizeof t));
    copy_ask_title(&a, t, sizeof t);
    CHECK_STR(t, "\xC3\x9C and 1 more");
    snprintf(a.only, sizeof a.only, " *.jpg; *.cr3 ;;,");
    snprintf(a.least, sizeof a.least, "1 KB");
    a.mode = COPY_MOVE;
    a.check = COPY_NONE;      /* a move has the full check anyway */
    a.fill = true;            /* and it never keeps a damaged copy in the place of a file */
    a.hash_file = true;
    char *s = copy_ask_json(&a);
    JsonNode *o = s ? json_parse(s, strlen(s)) : NULL;
    CHECK(o);
    CHECK_STR(json_str(json_at(json_get(o, "sources"), 0)), "D:\\Photos \"1\"" SEP "\xC3\x9C");
    CHECK_STR(json_get_str(o, "mode"), "move");
    CHECK_STR(json_get_str(o, "check"), "read_back");
    CHECK(!json_get(o, "damaged") && json_get(o, "hash_file") && json_get(o, "hash_file")->type == JSON_TRUE);
    CHECK(json_get(o, "include") && json_get(o, "include")->count == 2 && !json_get(o, "exclude"));
    CHECK_STR(json_str(json_at(json_get(o, "include"), 1)), "*.cr3");
    CHECK(json_get_num(o, "min_size", 0) == 1000 && !json_get(o, "card_folders"));
    json_free(o);
    free(s);
    snprintf(a.most, sizeof a.most, "10b");
    CHECK(copy_ask_wrong(&a, t, sizeof t));
    a.most[0] = 0;
    a.mode = COPY_CARD;
    snprintf(a.folders, sizeof a.folders, "..\\{yyyy}");
    CHECK(copy_ask_wrong(&a, t, sizeof t));
    snprintf(a.folders, sizeof a.folders, "{yyyy}/{mm}");
    CHECK(!copy_ask_wrong(&a, t, sizeof t));
    snprintf(a.limit, sizeof a.limit, "fast");
    CHECK(copy_ask_wrong(&a, t, sizeof t));
    copy_ask_free(&a);
    CHECK(!a.n_sources && !a.n_targets);
}

/* A mirror and "Only changes" never ask to skip a changed file, and a camera card keeps both files of one name. */
TEST(json_of_each_mode) {
    for (int m = 0; m < COPY_MODES; m++) {
        CopyAsk a;
        copy_ask_init(&a);
        copy_ask_source(&a, "D:\\a");
        copy_ask_target(&a, "E:\\b");
        a.mode = (CopyMode)m;
        char *s = copy_ask_json(&a);
        JsonNode *o = s ? json_parse(s, strlen(s)) : NULL;
        CHECK(o);
        CHECK_STR(json_get_str(o, "mode"), copy_mode_word[m]);
        if (m == COPY_MIRROR || m == COPY_CHANGES) CHECK(!json_get(o, "conflict"));
        else CHECK_STR(json_get_str(o, "conflict"), m == COPY_CARD ? "keep_both" : "skip");
        json_free(o);
        free(s);
        a.clash = CLASH_NEWER;
        a.clash_chosen = true;
        s = copy_ask_json(&a);
        o = s ? json_parse(s, strlen(s)) : NULL;
        if (m == COPY_MIRROR || m == COPY_CHANGES) CHECK(!json_get(o, "conflict"));
        else CHECK_STR(json_get_str(o, "conflict"), "newer");
        json_free(o);
        free(s);
        copy_ask_free(&a);
    }
}

static bool row(CopyJobs *l, const char *s) {
    JsonNode *o = json_parse(s, strlen(s));
    bool ok = copy_job_row(l, o);
    json_free(o);
    return ok;
}
/* "Copy again" fills the form with the whole request, also with lists that come in more rows. */
TEST(the_request_fills_the_form) {
    CopyAsk a;
    copy_ask_init(&a);
    copy_ask_source(&a, "D:\\a");
    copy_ask_source(&a, "D:\\b");
    copy_ask_target(&a, "E:\\t");
    a.check = COPY_WRITE;
    a.clash = CLASH_DIFFERENT;
    a.clash_chosen = true;
    a.hash = HASH_MD5;
    a.hash_file = a.fill = a.rights = a.eject = true;
    snprintf(a.only, sizeof a.only, "*.jpg;*.cr3");
    snprintf(a.leave, sizeof a.leave, "cache/");
    snprintf(a.least, sizeof a.least, "10 KB");
    snprintf(a.most, sizeof a.most, "4 GB");
    snprintf(a.after, sizeof a.after, "2026-01-02");
    snprintf(a.before, sizeof a.before, "2026-03-29");       /* a day with a change of the clock */
    char *request = copy_ask_json(&a);
    CHECK(request);
    size_t n = strlen(request) + 300;
    char *s = malloc(n);
    snprintf(s, n, "{\"job\":\"0123456789abcdef\",\"mode\":\"copy\",\"state\":\"done\",\"sources\":[\"D:\\\\a\"],\"targets\":[\"E:\\\\t\"],\"request\":%s}", request);
    CopyJobs l = { 0 };
    CHECK(row(&l, s));
    CHECK(row(&l, "{\"job\":\"0123456789abcdef\",\"list\":\"sources\",\"values\":[\"D:\\\\b\"]}"));
    CHECK(!row(&l, "{\"job\":\"fedcba9876543210\",\"list\":\"sources\",\"values\":[\"x\"]}"));
    CHECK(l.n == 1 && l.v[0].sources == 2);
    CopyAsk b = l.v[0].ask;
    for (int i = 0; i < l.v[0].sources; i++) copy_ask_source(&b, l.v[0].source[i]);
    copy_ask_target(&b, l.v[0].target[0]);
    char *again = copy_ask_json(&b);
    CHECK_STR(again, request);
    copy_ask_free(&b);
    copy_ask_free(&a);
    copy_jobs_free(&l);
    free(again);
    free(request);
    free(s);
}

TEST(rows_and_texts) {
    CopyJobs l = { 0 };
    char t[400];
    CHECK(row(&l, "{\"job\":\"0123456789abcdef\",\"title\":\"Photos\",\"mode\":\"mirror\",\"state\":\"interrupted\",\"sources\":[\"D:\\\\Photos\"],\"targets\":[\"E:\\\\a\",\"F:\\\\b\"],\"files\":1204,\"bytes\":1000,\"done_files\":1000,\"failed\":1}"));
    CHECK(!row(&l, "{\"job\":\"../../../../../x\",\"mode\":\"copy\",\"state\":\"done\"}"));
    CHECK(!row(&l, "{\"job\":\"0123456789abcdef\",\"mode\":\"copy\",\"state\":\"odd\"}"));
    CHECK(l.n == 1 && l.v[0].mode == COPY_MIRROR && l.v[0].state == CJ_INTERRUPTED && l.v[0].targets == 2);
    CHECK_STR(l.v[0].to, "E:\\a, F:\\b");
    CHECK_STR(l.v[0].source[0], "D:\\Photos");
    CHECK(!row(&l, "{\"job\":\"0123456789abcdef\",\"mode\":\"copy\",\"state\":\"done\",\"sources\":[],\"targets\":[\"E:\\\\a\"]}"));
    copy_job_text(&l.v[0], t, sizeof t);
    CHECK_STR(t, "Not finished: 1,000 of 1,204 files. 1 item failed.");
    copy_jobs_free(&l);

    CopyPlan p = { .files = 1204, .bytes = 38000000000ull, .same = 1, .deletes = 2, .delete_bytes = 5000 };
    copy_plan_text(&p, COPY_MIRROR, t, sizeof t);
    CHECK(strstr(t, "1,204 files to copy (") && strstr(t, "1 file is already there.") && strstr(t, "2 files ("));
    memset(&p, 0, sizeof p);
    copy_plan_text(&p, COPY_COPY, t, sizeof t);
    CHECK_STR(t, "Everything is already there.");

    CopyEnd e = { .copied = 10, .checked = 10 };
    copy_end_text(&e, COPY_COPY, COPY_READ_BACK, t, sizeof t);
    CHECK_STR(t, "10 files copied and checked.");
    e.checked = 0;
    copy_end_text(&e, COPY_COPY, COPY_WRITE, t, sizeof t);
    CHECK_STR(t, "10 files copied.");           /* never "checked" without a read of the target */
    e.failed = 1;
    e.checked = 9;
    copy_end_text(&e, COPY_COPY, COPY_READ_BACK, t, sizeof t);
    CHECK_STR(t, "10 files copied. 9 files checked. 1 item failed.");
    /* skipped files are always told, and "already there" only when it is true */
    e = (CopyEnd){ .skipped = 3, .same = 3 };
    copy_end_text(&e, COPY_COPY, COPY_READ_BACK, t, sizeof t);
    CHECK_STR(t, "Everything was already there. 3 files skipped.");
    e.same = 2;
    copy_end_text(&e, COPY_COPY, COPY_READ_BACK, t, sizeof t);
    CHECK_STR(t, "No files copied. 3 files skipped.");
    e = (CopyEnd){ .copied = 2, .checked = 2, .skipped = 1 };
    copy_end_text(&e, COPY_CARD, COPY_READ_BACK, t, sizeof t);
    CHECK_STR(t, "2 files copied and checked. 1 file skipped.");
    e = (CopyEnd){ 0 };
    copy_end_text(&e, COPY_COPY, COPY_READ_BACK, t, sizeof t);
    CHECK_STR(t, "No files to copy.");
    copy_bin_text(3, 0, 2, t, sizeof t);
    CHECK(strstr(t, "3 items moved to the ") && strstr(t, "2 items stayed in the mirror.") && !strstr(t, "permanently"));
    copy_bin_text(0, 1, 0, t, sizeof t);
    CHECK(strstr(t, "1 item deleted permanently") && !strstr(t, "moved"));
    CHECK(strcmp(copy_code_text("taken"), copy_code_text("odd")));
    copy_left_text(0, t, sizeof t); CHECK_STR(t, "");
    copy_left_text(125000, t, sizeof t); CHECK_STR(t, "about 2 min left");
    copy_left_text(3725000, t, sizeof t); CHECK_STR(t, "about 1 h 2 min left");
    CHECK(strcmp(copy_code_text("in_use"), copy_code_text("odd")));
}

static DiskReadState wait_end(DiskRead *r, DiskReadInfo *i) {
    uint64_t until = plat_ticks_ms() + 30000;
    do {
        disk_read_info(r, i);
        if (i->state >= DISK_READ_DONE) break;
        plat_sleep(5);
    } while (plat_ticks_ms() < until);
    if (i->state == DISK_READ_FAILED) printf("  %s: %s\n", i->code, i->message);
    return i->state;
}

/* The full way: a plan, a run with a check, the list of the jobs, a report, and the end of the job. */
TEST(real_copy) {
    if (!disks_can_read(false)) { printf("  no ConquerorDisk\n"); return; }
    fx_dir(L"from");
    fx_dir(L"to");
    fx_file(L"from" WSEP L"a.txt", "one");
    fx_file(L"from" WSEP L"b.txt", "two");
    CopyAsk a;
    copy_ask_init(&a);
    char *from = here(L"from"), *to = here(L"to");
    copy_ask_source(&a, from);
    copy_ask_target(&a, to);
    a.hash_file = true;
    char *args = copy_ask_json(&a), t[300];
    DiskReadInfo i;
    DiskRead *r = disk_copy_start("copy_plan", args, NULL);
    CHECK(wait_end(r, &i) == DISK_READ_DONE);
    CopyPlan p = { 0 };
    CHECK(copy_plan_read(&p, disk_read_result(r)));
    CHECK(p.files == 2 && p.bytes == 6 && !p.errors && p.n_targets == 1);
    disk_read_free(r);
    snprintf(t, sizeof t, "{\"job\":\"%s\"}", p.job);
    r = disk_copy_start("copy_run", t, NULL);
    CHECK(wait_end(r, &i) == DISK_READ_DONE);
    CopyEnd e = { 0 };
    if (i.state == DISK_READ_DONE) copy_end_read(&e, disk_read_result(r));
    CHECK(e.copied == 2 && e.checked == 2 && !e.failed);
    disk_read_free(r);
    CHECK(there(L"to" WSEP L"from" WSEP L"a.txt") && there(L"to" WSEP L"from" WSEP L"b.txt"));
    r = disk_copy_start("copy_jobs", NULL, NULL);
    CHECK(wait_end(r, &i) == DISK_READ_DONE);
    CopyJobs l = { 0 };
    for (JsonNode *o; (o = disk_read_row(r)) != NULL; json_free(o)) CHECK(copy_job_row(&l, o));
    CHECK(l.n == 1 && l.v[0].state == CJ_DONE && l.v[0].done_files == 2);
    copy_jobs_free(&l);
    disk_read_free(r);
    r = disk_copy_start("copy_forget", t, NULL);
    CHECK(wait_end(r, &i) == DISK_READ_DONE);
    disk_read_free(r);
    disks_session_end(5000);
    copy_plan_free(&p);
    copy_ask_free(&a);
    free(args);
    free(from);
    free(to);
}

int main(void) {
    fx_begin(L"copy-jobs");
    fx_dir(L"state");
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"state");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", p);
    RUN(sizes_and_dates);
    RUN(ask_and_json);
    RUN(json_of_each_mode);
    RUN(the_request_fills_the_form);
    RUN(rows_and_texts);
    RUN(real_copy);
    fx_end();
    return TEST_EXIT();
}
