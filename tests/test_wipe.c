/* test_wipe.c: the request, the plan and the end of an erase of files and of free space. */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "wipe.h"

static JsonNode *js(const char *s) { return json_parse(s, strlen(s)); }

TEST(request) {
    WipeAsk a = { 0 };
    CHECK(!wipe_files_args(&a, NULL) && !wipe_space_args(&a));       /* nothing chosen: no request */
    CHECK(wipe_add(&a, "C:\\Fix\\a \"b\".txt") && wipe_add(&a, "C:\\Fix\\\xC3\xA9") && !wipe_add(&a, "C:\\Fix\\\xC3\xA9") && !wipe_add(&a, ""));
    char *s = wipe_files_args(&a, NULL);
    CHECK(s && !strcmp(s, "{\"paths\":[\"C:\\\\Fix\\\\a \\\"b\\\".txt\",\"C:\\\\Fix\\\\\xC3\xA9\"],\"method\":\"zeros\",\"passes\":1,\"links\":\"skip\",\"delete_anyway\":false}"));
    free(s);
    a.random = a.links = a.anyway = true;
    a.passes = 5;                                                    /* not a choice: once */
    s = wipe_files_args(&a, "abc");
    JsonNode *o = s ? js(s) : NULL;
    CHECK(o && json_get_num(o, "passes", 0) == 1 && !strcmp(json_get_str(o, "links"), "all") && !strcmp(json_get_str(o, "plan"), "abc") && !strcmp(json_get_str(o, "method"), "random"));
    json_free(o);
    free(s);
    wipe_drop(&a, 0);
    wipe_drop(&a, 7);
    CHECK(a.n == 1 && !strcmp(a.path[0], "C:\\Fix\\\xC3\xA9"));
    strcpy(a.root, "E:\\");
    s = wipe_space_args(&a);
    CHECK(s && !strcmp(s, "{\"root\":\"E:\\\\\",\"method\":\"random\"}"));
    free(s);
    wipe_free(&a);
    CHECK(!a.n && !a.path);
}

TEST(plan) {
    WipePlan p;
    char t[200];
    JsonNode *o = js("{\"plan\":\"h1\",\"can_run\":true,\"files\":1204,\"folders\":3,\"links\":0,\"bytes\":48000000,\"delete_only\":2,\"skipped\":1,\"refused\":0,\"hard_links\":1,\"not_in_place\":2,\"errors\":0}");
    CHECK(wipe_plan_read(&p, o) && p.can_run && p.only == 2 && p.hard == 1 && p.moved == 2);
    wipe_plan_text(&p, t, sizeof t);
    CHECK(!strcmp(t, "1,204 files and 3 folders, 48 MB."));
    json_free(o);
    o = js("{\"plan\":\"h1\",\"can_run\":true,\"files\":1,\"refused\":1}");       /* the two members do not agree: it can't run */
    CHECK(wipe_plan_read(&p, o) && !p.can_run);
    json_free(o);
    o = js("{\"can_run\":true,\"files\":1}");
    CHECK(!wipe_plan_read(&p, o));                                   /* without a plan there is no run */
    json_free(o);
}

TEST(end) {
    WipeEnd e;
    char t[600];
    JsonNode *o = js("{\"result\":\"complete\",\"files\":1,\"written\":10}");
    CHECK(wipe_end_read(&e, o, false) && wipe_end_text(&e, t, sizeof t) && !strcmp(t, "1 file is overwritten and deleted."));
    json_free(o);
    o = js("{\"result\":\"not_complete\",\"files\":12,\"delete_only\":2,\"skipped\":1,\"errors\":1}");
    CHECK(wipe_end_read(&e, o, false) && !wipe_end_text(&e, t, sizeof t) && !strcmp(t, "12 files are overwritten and deleted. 2 files are only deleted. 2 files stay."));
    json_free(o);
    o = js("{\"result\":\"complete\",\"files\":0,\"delete_only\":2}");             /* deleted, but its data can still be there: no tick */
    CHECK(wipe_end_read(&e, o, false) && !wipe_end_text(&e, t, sizeof t));
    json_free(o);
    o = js("{\"files\":3}");
    CHECK(!wipe_end_read(&e, o, false));                             /* no result: not a good end */
    json_free(o);
    o = js("{\"result\":\"complete\",\"written\":5000000000,\"removed\":true}");
    CHECK(wipe_end_read(&e, o, true) && wipe_end_text(&e, t, sizeof t) && strstr(t, "5 GB"));
    json_free(o);
    o = js("{\"result\":\"complete\",\"written\":5000000000,\"removed\":false,\"folder\":\"E:\\\\Wipe\"}");      /* the drive is still full */
    CHECK(wipe_end_read(&e, o, true) && !wipe_end_text(&e, t, sizeof t) && strstr(t, "E:\\Wipe"));
    json_free(o);
    o = js("{\"result\":\"not_complete\",\"removed\":true,\"failed\":{\"code\":\"in_place\",\"message\":\"The free space doesn't become smaller.\"}}");
    CHECK(wipe_end_read(&e, o, true) && !wipe_end_text(&e, t, sizeof t) && strstr(t, "doesn't become smaller"));
    json_free(o);
}

TEST(rows) {
    static const char *const v[][2] = {
        { "{\"problem\":\"refused\",\"why\":\"root\"}", "A full drive. Use Erase a disk" }, { "{\"problem\":\"refused\",\"why\":\"system\"}", "The system needs it" },
        { "{\"problem\":\"in_use\",\"partial\":true}", "Another app has it open. A part of it is overwritten" }, { "{\"problem\":\"odd\",\"text\":\"T\"}", "T" },
        { "{\"problem\":\"stopped\",\"partial\":true}", "Only a part is overwritten" }, { "{}", "Couldn't erase it" },
    };
    for (int i = 0; i < (int)(sizeof v / sizeof *v); i++) {
        char t[200];
        JsonNode *o = js(v[i][0]);
        wipe_row_text(o, t, sizeof t);
        CHECK(!strcmp(t, v[i][1]));
        json_free(o);
    }
}

int main(void) {
    RUN(request);
    RUN(plan);
    RUN(end);
    RUN(rows);
    return TEST_EXIT();
}
