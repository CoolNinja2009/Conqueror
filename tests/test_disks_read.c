/* test-text: as it is
 * test_disks_read.c: the sessions and reads of src/disks_read.c with the real ConquerorDisk, and on Windows also through ConquerorAdmin
 * without rights. A file is in the place of the disk. No test opens a disk. */
#include "test.h"

#include <stdlib.h>

#include "disks_read.h"
#include "disks_sess.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"

static PlatAtomic wakes;
static void wake(void) { plat_atomic_inc(&wakes); }
static DiskInfo disk = { .path = "image:", .sector = 512, .size = 8u << 20 };

static DiskReadState wait_end(DiskRead *r, DiskReadInfo *i) {
    uint64_t until = plat_ticks_ms() + 30000;
    do {
        disk_read_info(r, i);
        if (i->state >= DISK_READ_DONE) break;
        plat_sleep(5);
    } while (plat_ticks_ms() < until);
    return i->state;
}

static void image(void) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"disk.img");
    FILE *f = _wfopen(p, L"wb");
    if (!f) { CHECK(!"image"); return; }
    static uint8_t b[1 << 20];
    for (size_t i = 0; i < sizeof b; i++) b[i] = (uint8_t)(i / 512);
    for (int i = 0; i < 8; i++) fwrite(b, 1, sizeof b, f);
    fclose(f);
    WideCharToMultiByte(CP_UTF8, 0, p, -1, disk.model, sizeof disk.model, NULL, NULL);
}

static void one(bool admin) {
    DiskReadInfo i;
    DiskRead *r = disk_read_start("sectors", &disk, NULL, "{\"offset\":1024,\"length\":512}", admin, NULL, wake);
    CHECK(wait_end(r, &i) == DISK_READ_DONE);
    if (i.state != DISK_READ_DONE) printf("  %s: %s\n", i.code, i.message);
    const char *hex = json_get_str(disk_read_result(r), "hex");
    CHECK(hex && strlen(hex) == 1024 && !strncmp(hex, "020202", 6));
    disk_read_free(r);
}

TEST(reads_and_errors) {
    one(false);
    DiskReadInfo i;
    DiskRead *r = disk_read_start("nothing", &disk, NULL, NULL, false, NULL, wake);
    CHECK(wait_end(r, &i) == DISK_READ_FAILED && !strcmp(i.code, "protocol"));
    disk_read_free(r);
    r = disk_read_start("sectors", &disk, NULL, "{\"offset\":7}", false, NULL, wake);
    CHECK(wait_end(r, &i) == DISK_READ_FAILED && !strcmp(i.code, "protocol"));
    disk_read_free(r);
    CHECK(plat_atomic_get(&wakes) > 0);
}

static uint32_t crc(const uint8_t *b, size_t n) {
    uint32_t c = ~0u;
    while (n--) { c ^= *b++; for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0); }
    return ~c;
}
static void put32(uint8_t *b, uint32_t v) { for (int i = 0; i < 4; i++) b[i] = (uint8_t)(v >> 8 * i); }

/* A usual GPT with 128 entries, saved, is an answer of 70 KB. It was lost when 64 KB was the limit, and the read had no end. */
static void saved_table(bool admin) {
    static uint8_t b[8 << 20];
    const uint32_t last = sizeof b / 512 - 1;
    memset(b, 0, sizeof b);
    b[446 + 4] = 0xEE; put32(b + 446 + 8, 1); put32(b + 446 + 12, last); b[510] = 0x55; b[511] = 0xAA;
    uint8_t *e = b + 1024;
    memset(e, 0x11, 32); put32(e + 32, 2048); put32(e + 40, 4095);
    memcpy(b + (size_t)(last - 32) * 512, e, 128 * 128);
    for (int k = 0; k < 2; k++) {
        uint8_t *h = b + (k ? (size_t)last * 512 : 512);
        memcpy(h, "EFI PART", 8); put32(h + 8, 0x10000); put32(h + 12, 92);
        put32(h + 24, k ? last : 1); put32(h + 32, k ? 1 : last); put32(h + 40, 34); put32(h + 48, last - 33);
        memset(h + 56, 0x22, 16); put32(h + 72, k ? last - 32 : 2); put32(h + 80, 128); put32(h + 84, 128); put32(h + 88, crc(e, 128 * 128));
        put32(h + 16, crc(h, 92));
    }
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"gpt.img");
    FILE *f = _wfopen(p, L"wb");
    if (!f) { CHECK(!"image"); return; }
    fwrite(b, 1, sizeof b, f);
    fclose(f);
    DiskInfo gpt = disk;
    WideCharToMultiByte(CP_UTF8, 0, p, -1, gpt.model, sizeof gpt.model, NULL, NULL);
    DiskReadInfo i;
    DiskRead *r = disk_read_start("table", &gpt, NULL, "{\"save\":true}", admin, NULL, wake);
    CHECK(wait_end(r, &i) == DISK_READ_DONE);
    if (i.state != DISK_READ_DONE) printf("  %s: %s\n", i.code, i.message);
    const char *s = json_get_str(disk_read_result(r), "saved");
    CHECK(s && strlen(s) > 65536 && strstr(s, "\"areas\""));
    disk_read_free(r);
}
TEST(large_answer) { saved_table(false); }

/* Many reads at the same time: each answer goes to its own read. */
TEST(many) {
    DiskRead *r[6];
    char args[80];
    DiskReadInfo i;
    for (int k = 0; k < 6; k++) {
        snprintf(args, sizeof args, "{\"offset\":%d,\"length\":512}", k * 512);
        r[k] = disk_read_start("sectors", &disk, NULL, args, false, NULL, NULL);
    }
    for (int k = 0; k < 6; k++) {
        CHECK(wait_end(r[k], &i) == DISK_READ_DONE);
        const char *hex = json_get_str(disk_read_result(r[k]), "hex");
        CHECK(hex && hex[1] == '0' + k);
        disk_read_free(r[k]);
    }
}

TEST(rows_and_stop) {
    DiskReadInfo i;
    DiskRead *r = disk_read_start("scan", &disk, NULL, "{\"mode\":\"read\",\"block\":65536}", false, NULL, wake);
    CHECK(wait_end(r, &i) == DISK_READ_DONE);
    int blocks = 0;
    for (JsonNode *o; (o = disk_read_row(r)) != NULL; json_free(o)) blocks += json_get(o, "ms") ? json_get(o, "ms")->count : 0;
    CHECK(blocks == 128);
    disk_read_free(r);
    /* a speed test has a long time: the stop ends it */
    r = disk_read_start("speed", &disk, NULL, "{\"kind\":\"random\",\"seconds\":20}", false, NULL, wake);
    plat_sleep(200);
    uint64_t from = plat_ticks_ms();
    disk_read_stop(r);
    CHECK(wait_end(r, &i) == DISK_READ_STOPPED && plat_ticks_ms() - from < 3000);
    disk_read_free(r);
    /* a free during the work, and the session is still good */
    r = disk_read_start("speed", &disk, NULL, "{\"kind\":\"random\",\"seconds\":20}", false, NULL, wake);
    plat_sleep(50);
    disk_read_free(r);
    one(false);
}

TEST(canned) {
    static const char *const lines[] = { "{\"event\":\"row\",\"a\":1}", "{\"event\":\"progress\",\"phase\":\"x\",\"done\":5,\"total\":9}", "{\"event\":\"done\",\"n\":2}" };
    DiskRead *r = disk_read_canned(lines, 3, 0, NULL);
    DiskReadInfo i;
    disk_read_info(r, &i);
    CHECK(i.state == DISK_READ_DONE && i.done == 5 && i.total == 9);
    JsonNode *o = disk_read_row(r);
    CHECK(o && json_get_num(o, "a", 0) == 1);
    json_free(o);
    CHECK(!disk_read_row(r) && json_get_num(disk_read_result(r), "n", 0) == 2);
    disk_read_free(r);
    /* the read has its own copy of the lines */
    char row[] = "{\"event\":\"row\",\"a\":7}", end[] = "{\"event\":\"done\",\"n\":3}";
    const char *own[] = { row, end };
    r = disk_read_canned(own, 2, 0, NULL);
    memset(row, 'x', sizeof row - 1);
    memset(end, 'x', sizeof end - 1);
    own[0] = own[1] = NULL;
    o = disk_read_row(r);
    CHECK(o && json_get_num(o, "a", 0) == 7);
    json_free(o);
    disk_read_info(r, &i);
    CHECK(i.state == DISK_READ_DONE && json_get_num(disk_read_result(r), "n", 0) == 3);
}

#ifdef _WIN32
/* Reads and a change share one session with rights. */
TEST(shared_session) {
    SetEnvironmentVariableW(L"CONQUEROR_DISKS_PLAIN", L"1");
    CHECK(!disks_have_rights());
    disks_session_keep(true);
    CHECK(disk_shared());
    disk.number = 77;                  /* no PC has this disk */
    one(true);
    saved_table(true);
    CHECK(disks_have_rights());
    DisksJob *j = disks_job_new(wake);
    DiskInfo none = { .number = 999, .size = 1000, .model = "None", .serial = "1", .style = DISK_GPT };
    CHECK(disks_job_health(j, &none, NULL));
    DiskHealth h = { 0 };
    uint64_t until = plat_ticks_ms() + 30000;
    bool got = false;
    while (!got && plat_ticks_ms() < until) { got = disks_job_health_result(j, &h); plat_sleep(5); }
    CHECK(got && h.level == DISK_HEALTH_NONE && strstr(h.reason, "999"));     /* the helper answered: it isn't the disk of the request */
    DiskRead *r = disk_read_start("users", &none, NULL, NULL, true, NULL, wake);
    DiskReadInfo i;
    CHECK(wait_end(r, &i) == DISK_READ_FAILED && !strcmp(i.code, "identity"));
    disk_read_free(r);
    one(true);
    disks_job_free(j, 5000);
    one(true);                         /* the end of the job did not end the session */
    CHECK(disks_have_rights());
    disks_session_keep(false);
    until = plat_ticks_ms() + 10000;
    while (disks_have_rights() && plat_ticks_ms() < until) plat_sleep(10);
    CHECK(!disks_have_rights());
}
#endif

#ifndef _WIN32
/* A plan and an apply through the session of ConquerorDiskWrite. Two files are the disks. */
static uint8_t back[8 << 20];
static void image_at(const wchar_t *leaf, char *path, int cap, uint8_t first) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, leaf);
    WideCharToMultiByte(CP_UTF8, 0, p, -1, path, cap, NULL, NULL);
    FILE *f = _wfopen(p, L"wb");
    if (!f) { CHECK(!"image"); return; }
    for (size_t i = 0; i < sizeof back; i++) back[i] = (uint8_t)(first + i / 4096);
    fwrite(back, 1, sizeof back, f);
    fclose(f);
}
TEST(writer_session) {
    char from[600], to[600], args[1600];
    DiskReadInfo i;
    image_at(L"from.img", from, sizeof from, 1);
    image_at(L"to.img", to, sizeof to, 77);
    snprintf(args, sizeof args, "{\"op\":\"clone\",\"source\":{\"disk\":{\"image\":\"%s\",\"sector\":512}},\"targets\":[{\"image\":\"%s\",\"sector\":512}],\"options\":{\"mode\":\"all\",\"check\":true}}", from, to);
    disks_session_keep(true);          /* as the Disks view: the plan stays until the apply */
    DiskRead *r = disk_read_start("write_plan", NULL, NULL, args, true, NULL, wake);
    CHECK(wait_end(r, &i) == DISK_READ_DONE);
    if (i.state != DISK_READ_DONE) printf("  %s: %s\n", i.code, i.message);
    int number = (int)json_get_num(disk_read_result(r), "write", 0);
    CHECK(number == 1);
    disk_read_free(r);
    CHECK(disks_can_write_now() && !disks_have_rights());      /* two sessions, and two questions */
    snprintf(args, sizeof args, "{\"write\":%d}", number);
    r = disk_read_start("write_apply", NULL, NULL, args, true, NULL, wake);
    CHECK(wait_end(r, &i) == DISK_READ_DONE);
    if (i.state != DISK_READ_DONE) printf("  %s: %s\n", i.code, i.message);
    disk_read_free(r);
    r = disk_read_start("write_apply", NULL, NULL, args, true, NULL, wake);
    CHECK(wait_end(r, &i) == DISK_READ_FAILED && !strcmp(i.code, "protocol"));
    disk_read_free(r);
    disks_session_keep(false);
    disks_session_end(5000);
    FILE *f = fopen(to, "rb");
    CHECK(f && fread(back, 1, sizeof back, f) == sizeof back);
    if (f) fclose(f);
    bool same = true;
    for (size_t k = 0; k < sizeof back; k++) same = same && back[k] == (uint8_t)(1 + k / 4096);
    CHECK(same);
    /* the program is not there */
    SetEnvironmentVariableW(L"CONQUEROR_DISKS_WRITER", L"/nothing/here");
    r = disk_read_start("write_apply", NULL, NULL, args, true, NULL, wake);
    CHECK(wait_end(r, &i) == DISK_READ_FAILED && !strcmp(i.code, "unsupported") && i.message[0]);
    printf("  %s\n", i.message);
    disk_read_free(r);
    SetEnvironmentVariableW(L"CONQUEROR_DISKS_WRITER", NULL);
}
#endif

int main(void) {
#ifndef CONQUEROR_DEV_TOOLS
    printf("this build has no test mode of the disk reader\n");      /* a read would ask for administrator rights */
    return 77;
#endif
    SetEnvironmentVariableW(L"CONQUEROR_DISKS_IMAGES", L"1");
    if (!disks_can_read(false)) { printf("ConquerorDisk isn't here\n"); return 77; }
    fx_begin(L"disks-read");
    image();
    RUN(reads_and_errors);
    RUN(large_answer);
    RUN(many);
    RUN(rows_and_stop);
    RUN(canned);
#ifdef _WIN32
    RUN(shared_session);
#else
    if (geteuid()) RUN(writer_session);
#endif
    disks_session_end(5000);
    fx_end();
    return TEST_EXIT();
}
