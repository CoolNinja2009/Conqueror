/* test_disk_newpc.c: the request of `newpc`, and the text of its plan. */
/* test-text: as it is */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "disk_newpc.h"

static JsonNode *js(const char *s) { return json_parse(s, strlen(s)); }

TEST(request) {
    static DiskInfo d;
    d.style = DISK_GPT;
    d.size = 1000;
    NewPcAsk a = { &d, 3, 1048576, "", "" };
    char why[200];
    CHECK(newpc_wrong(&a, why, sizeof why) && why[0]);
    snprintf(a.undo, sizeof a.undo, "C:\\s\\SYSTEM.saved");
    CHECK(!newpc_wrong(&a, why, sizeof why));
    char *s = newpc_json(&a);
    CHECK(s && strstr(s, "{\"op\":\"newpc\",\"targets\":[{") && strstr(s, "\"number\":3,\"start\":1048576,\"undo\":\"C:\\\\s\\\\SYSTEM.saved\"}") && !strstr(s, "drivers"));
    free(s);
    snprintf(a.drivers, sizeof a.drivers, "D:\\drv");
    s = newpc_json(&a);
    CHECK(s && strstr(s, ",\"drivers\":\"D:\\\\drv\"}"));
    free(s);
    snprintf(a.drivers, sizeof a.drivers, "\\\\server\\share");
    CHECK(newpc_wrong(&a, why, sizeof why));
    a.disk = NULL;
    CHECK(newpc_wrong(&a, why, sizeof why) && !newpc_json(&a));
}

/* A clone and its source have the same partitions: only one of them is the chosen one. */
TEST(two_disks_with_the_same_partitions) {
    static DiskInfo d, other;
    static DiskPartInfo p[3];
    p[0].number = 3;
    p[0].start = 1048576;
    p[1] = p[2] = p[0];
    d.size = other.size = 1000;
    d.style = other.style = DISK_GPT;
    d.parts = &p[0];
    other.parts = &p[1];
    d.n_parts = other.n_parts = 1;
    snprintf(d.serial, sizeof d.serial, "AAA");
    snprintf(other.serial, sizeof other.serial, "BBB");
    snprintf(d.path, sizeof d.path, "one");
    snprintf(other.path, sizeof other.path, "two");
    NewPcAsk a = { &d, 3, 1048576, "", "C:\\s" };
    CHECK(newpc_chosen(&a, &d, &p[0]) && !newpc_chosen(&a, &other, &p[1]));
    p[2].start = 2097152;
    CHECK(!newpc_chosen(&a, &d, &p[2]));
    /* rule 17 of docs/plans/m24-disk-suite.md: no change of a disk that fails */
    char why[200];
    CHECK(!newpc_wrong(&a, why, sizeof why));
    d.health.level = DISK_HEALTH_FAILING;
    CHECK(newpc_wrong(&a, why, sizeof why) && strstr(why, "failing"));
}

TEST(plan) {
    char t[2000];
    int write = 0;
    JsonNode *o = js("{\"write\":4,\"can_apply\":true,\"plan\":{\"checks\":[{\"id\":\"x\",\"status\":\"ok\"}],\"changes\":[\"ControlSet001: stornvme starts with Windows (it was 3).\"]}}");
    CHECK(newpc_plan_text(o, &write, t, sizeof t) && write == 4 && !strcmp(t, "ControlSet001: stornvme starts with Windows (it was 3)."));
    json_free(o);
    o = js("{\"write\":5,\"can_apply\":false,\"plan\":{\"checks\":[{\"id\":\"dirty\",\"status\":\"fail\",\"detail\":\"x\"},{\"id\":\"new\",\"status\":\"fail\",\"detail\":\"Its own text.\"}]}}");
    CHECK(!newpc_plan_text(o, &write, t, sizeof t) && strstr(t, "shut it down fully") && strstr(t, "\nIts own text."));
    json_free(o);
    o = js("{}");
    CHECK(!newpc_plan_text(o, &write, t, sizeof t) && write == 0 && t[0]);
    json_free(o);
    CHECK(!strcmp(newpc_fail_text("engine", "DISM ended."), "DISM ended.") && newpc_fail_text("changed", NULL)[0]);
}

int main(void) {
    RUN(request);
    RUN(two_disks_with_the_same_partitions);
    RUN(plan);
    return TEST_EXIT();
}
