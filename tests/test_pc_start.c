/* test_pc_start.c: the start entries of UEFI, the requests that change them, and the request for new start files of Windows. */
/* test-text: as it is */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "pc_start.h"

#define CHECK_STR(is, want) do { const char *is_ = (is); bool ok_ = !strcmp(is_, want); if (!ok_) printf("  is: %s\n", is_); CHECK(ok_); } while (0)
static JsonNode *js(const char *s) { return json_parse(s, strlen(s)); }
static void row(StartList *l, const char *s) { JsonNode *o = js(s); CHECK(o != NULL); start_row(l, o); json_free(o); }
static void three(StartList *l) {
    memset(l, 0, sizeof *l);
    row(l, "{\"number\":0,\"name\":\"Windows Boot Manager\",\"active\":true,\"order\":0,\"next\":false,\"current\":true,\"partition\":\"aa\",\"file\":\"\\\\EFI\\\\a.efi\",\"readable\":true}");
    row(l, "{\"number\":7,\"name\":\"\",\"active\":false,\"order\":null,\"next\":false,\"current\":false,\"partition\":null,\"file\":null,\"readable\":false}");
    row(l, "{\"number\":3,\"name\":\"ubuntu\",\"active\":true,\"order\":1,\"next\":true,\"current\":false,\"partition\":\"bb\",\"file\":\"\\\\EFI\\\\b.efi\",\"readable\":true}");
    row(l, "{\"name\":\"no number\"}");
    JsonNode *o = js("{\"uefi\":true,\"timeout\":null}");
    CHECK(start_done(l, o) && l->uefi && l->timeout == -1);
    json_free(o);
}
static bool asks(const StartAsk *a, const StartList *l, const char *want) {
    char *s = start_ask_json(a, l);
    bool ok = s && !strcmp(s, want);
    if (!ok) printf("got  %s\nwant %s\n", s ? s : "(null)", want);
    free(s);
    return ok;
}

TEST(rows) {
    static StartList l;
    three(&l);
    CHECK(l.n == 3 && l.e[0].current && l.e[1].order == -1 && l.e[2].next && l.e[2].number == 3);
    CHECK_STR(l.e[1].name, "Damaged entry 0007");
}

TEST(limits) {
    static StartList l;
    three(&l);
    CHECK(start_no(START_UP, &l, -1) != NULL);
    CHECK(start_no(START_UP, &l, 0) && !start_no(START_DOWN, &l, 0) && !start_no(START_UP, &l, 2) && start_no(START_DOWN, &l, 2));
    CHECK(start_no(START_UP, &l, 1) != NULL);                                   /* not in the order */
    CHECK(start_no(START_REMOVE, &l, 0) && start_no(START_OFF, &l, 0));         /* this PC started with it */
    CHECK(!start_no(START_REMOVE, &l, 1) && start_no(START_ON, &l, 1) && start_no(START_RENAME, &l, 1));      /* a damaged entry can only go */
    CHECK(!start_no(START_OFF, &l, 2) && start_no(START_ONCE, &l, 2) && !start_no(START_NOT_ONCE, &l, 2) && !start_no(START_ONCE, &l, 0));
    l.e[0].active = l.e[0].current = false;
    CHECK(start_no(START_OFF, &l, 2) && start_no(START_REMOVE, &l, 2));         /* the only one that starts */
}

TEST(requests) {
    static StartList l;
    static StartAsk a;
    char t[600];
    three(&l);
    snprintf(a.undo, sizeof a.undo, "C:\\t\\o.json");
    a.number = 3;
    a.what = START_UP;
    CHECK(asks(&a, &l, "{\"op\":\"start_entries\",\"change\":{\"order\":[3,0]},\"undo\":\"C:\\\\t\\\\o.json\"}"));
    start_ask_text(&a, &l, t, sizeof t);
    CHECK_STR(t, "ubuntu moves before Windows Boot Manager in the start order.");
    a.what = START_DOWN;
    CHECK(!start_ask_json(&a, &l));                                            /* there is no next one: no request */
    a.what = START_ONCE;
    CHECK(asks(&a, &l, "{\"op\":\"start_entries\",\"change\":{\"next\":3},\"undo\":\"C:\\\\t\\\\o.json\"}"));
    a.what = START_NOT_ONCE;
    CHECK(asks(&a, &l, "{\"op\":\"start_entries\",\"change\":{\"next\":null},\"undo\":\"C:\\\\t\\\\o.json\"}"));
    a.what = START_OFF;
    CHECK(asks(&a, &l, "{\"op\":\"start_entries\",\"change\":{\"active\":[3,false]},\"undo\":\"C:\\\\t\\\\o.json\"}"));
    a.what = START_RENAME;
    CHECK(start_wrong(&a, t, sizeof t));
    snprintf(a.name, sizeof a.name, "My \"Linux\"");
    CHECK(!start_wrong(&a, t, sizeof t));
    CHECK(asks(&a, &l, "{\"op\":\"start_entries\",\"change\":{\"rename\":[3,\"My \\\"Linux\\\"\"]},\"undo\":\"C:\\\\t\\\\o.json\"}"));
    a.what = START_REMOVE;
    CHECK(asks(&a, &l, "{\"op\":\"start_entries\",\"change\":{\"remove\":3},\"undo\":\"C:\\\\t\\\\o.json\"}"));
    a.what = START_ADD;
    snprintf(a.partition, sizeof a.partition, "cc");
    snprintf(a.file, sizeof a.file, "EFI\\x.efi");
    CHECK(start_wrong(&a, t, sizeof t));
    snprintf(a.file, sizeof a.file, "\\EFI\\x.efi");
    CHECK(!start_wrong(&a, t, sizeof t));
    CHECK(asks(&a, &l, "{\"op\":\"start_entries\",\"change\":{\"add\":{\"name\":\"My \\\"Linux\\\"\",\"partition\":\"cc\",\"file\":\"\\\\EFI\\\\x.efi\"}},\"undo\":\"C:\\\\t\\\\o.json\"}"));
    a.what = START_BACK;
    a.undo[0] = 0;
    CHECK(start_wrong(&a, t, sizeof t));
    snprintf(a.saved, sizeof a.saved, "C:\\s.json");
    CHECK(!start_wrong(&a, t, sizeof t) && asks(&a, &l, "{\"op\":\"start_entries\",\"restore\":\"C:\\\\s.json\"}"));
    a.what = START_REMOVE;
    CHECK(start_wrong(&a, t, sizeof t));                                       /* a change never starts without a place for the old values */
}

TEST(files) {
    static StartAsk a;
    StartList none = { 0 };
    DiskPartInfo p[2] = { { .number = 1, .start = 1048576, .length = 200 << 20, .kind = DISK_PART_EFI }, { .number = 3, .start = 1u << 30, .length = 1u << 30 } };
    DiskInfo d = { .number = 2, .size = 1ull << 34, .sector = 512, .style = DISK_GPT, .parts = p, .n_parts = 2 };
    strcpy(d.serial, "S1");
    strcpy(d.model, "M");
    CHECK(start_ask_files(&a, &d, "D:\\Windows") && a.part == 1 && a.disk != &d);
    snprintf(a.undo, sizeof a.undo, "C:\\t\\old");
    char *s = start_ask_json(&a, &none);
    CHECK(s && !strncmp(s, "{\"op\":\"win_start\",\"targets\":[{", 30) && strstr(s, "],\"number\":1,\"start\":1048576,\"firmware\":\"UEFI\",\"windows\":\"D:\\\\Windows\",\"undo\":\"C:\\\\t\\\\old\"}"));
    free(s);
    p[0].kind = DISK_PART_DATA;
    CHECK(!start_part(&d));                                                    /* GPT without an EFI partition */
    d.style = DISK_MBR;
    CHECK(start_part(&d) == &p[0] && start_ask_files(&a, &d, "D:\\Windows"));
    s = start_ask_json(&a, &none);
    CHECK(s && strstr(s, "\"firmware\":\"BIOS\""));
    free(s);
    start_ask_free(&a);
    CHECK(!a.disk);
}

TEST(plans) {
    char t[800];
    int w = 0;
    JsonNode *o = js("{\"write\":4,\"can_apply\":true,\"plan\":{\"op\":\"start_entries\",\"checks\":[{\"id\":\"exists\",\"status\":\"ok\"},{\"id\":\"file\",\"status\":\"warn\"}]}}");
    CHECK(start_plan_text(o, &w, t, sizeof t) && w == 4 && strstr(t, "doesn't check"));
    json_free(o);
    o = js("{\"write\":0,\"can_apply\":false,\"plan\":{\"op\":\"win_start\",\"checks\":[{\"id\":\"active\",\"status\":\"fail\"},{\"id\":\"new_one\",\"status\":\"fail\",\"detail\":\"Said by the program.\"}]}}");
    CHECK(!start_plan_text(o, &w, t, sizeof t) && strstr(t, "isn't the active one") && strstr(t, "\nSaid by the program."));
    json_free(o);
    CHECK(!start_plan_text(NULL, &w, t, sizeof t) && t[0]);
}

int main(void) {
    RUN(rows);
    RUN(limits);
    RUN(requests);
    RUN(files);
    RUN(plans);
    return TEST_EXIT();
}
