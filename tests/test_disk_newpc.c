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
    RUN(plan);
    return TEST_EXIT();
}
