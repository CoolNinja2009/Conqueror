/* The messages of the dialog DLL and the name rules of a Save dialog (src/pickmsg.c). */
#include "test.h"
#include "pickmsg.h"
#include "json.h"
#include <stdlib.h>
#include <string.h>

static PickMsg rd(PickRequest *r, const char *s) {
    int64_t id;
    int a;
    return pickmsg_read(s, strlen(s), r, &id, &a);
}

TEST(open_message) {
    PickRequest r = { 0 };
    CHECK(rd(&r, "{\"type\":\"open\",\"v\":1,\"mode\":\"save\",\"options\":2050,\"title\":\"Save \\u00e9\",\"name\":\"a.txt\","
                 "\"name_rev\":3,\"index\":2,\"owner\":123456,\"folder\":\"C:\\\\x\",\"types\":[[\"Text\",\"*.txt;*.log\"],[\"All\",\"*.*\"]],"
                 "\"controls\":[{\"kind\":\"combo\",\"id\":7,\"state\":3,\"selected\":2,\"label\":\"E\",\"items\":[{\"id\":1,\"label\":\"One\"},{\"id\":2,\"label\":\"Two\"}]},"
                 "{\"kind\":\"later\",\"id\":9},{\"kind\":\"edit\",\"id\":8,\"text\":\"hi\"}],\"places\":[\"C:\\\\p\"]}") == PM_OPEN);
    CHECK(r.save && r.options == 2050 && r.index == 2 && r.owner == 123456 && r.name_rev == 3);
    CHECK(!strcmp(r.title, "Save \xc3\xa9") && !strcmp(r.folder, "C:\\x"));
    CHECK(r.n_types == 2 && !strcmp(r.types[0].spec, "*.txt;*.log"));
    CHECK(r.n_ctls == 2 && r.ctls[0].n_items == 2 && r.ctls[0].selected == 2);   /* an unknown kind is left out */
    CHECK(pickmsg_ctl(&r, 8) && !strcmp(pickmsg_ctl(&r, 8)->text, "hi") && !pickmsg_ctl(&r, 9));
    CHECK(r.n_places == 1);
    CHECK(rd(&r, "{\"type\":\"state\",\"title\":\"New\",\"index\":99}") == PM_STATE);
    CHECK(!strcmp(r.title, "New") && !strcmp(r.name, "a.txt") && r.n_types == 2 && r.index == 1);
    r.index = 2;   /* the user chose the second type; an older state of the app must not take it back */
    CHECK(rd(&r, "{\"type\":\"state\",\"type_rev\":0,\"index\":1}") == PM_STATE && r.index == 2);
    CHECK(rd(&r, "{\"type\":\"state\",\"type_rev\":1,\"index\":1}") == PM_STATE && r.index == 1);
    CHECK(rd(&r, "{\"type\":\"open\",\"v\":2}") == PM_BAD);
    CHECK(rd(&r, "not json") == PM_BAD);
    int64_t id = 0;
    int a = 0;
    const char *ans = "{\"type\":\"answer\",\"id\":42,\"r\":2}";
    CHECK(pickmsg_read(ans, strlen(ans), &r, &id, &a) == PM_ANSWER && id == 42 && a == 2);
    pickmsg_free(&r);
}

TEST(write_message) {
    PickOut o;
    size_t n;
    char *paths[] = { "C:\\a \"b\"", "\xe6\x97\xa5" };
    pickmsg_begin(&o, "accept", 5);
    pickmsg_list(&o, "paths", paths, 2);
    char *s = pickmsg_end(&o, &n);
    JsonNode *m = json_parse(s, n);
    CHECK(m && !strcmp(json_get_str(m, "type"), "accept") && json_get_num(m, "id", 0) == 5);
    CHECK(m && !strcmp(json_str(json_at(json_get(m, "paths"), 0)), paths[0]) && !strcmp(json_str(json_at(json_get(m, "paths"), 1)), paths[1]));
    json_free(m);
    free(s);
}

TEST(extensions) {
    PickSpec types[] = { { "Text", "*.txt" }, { "Picture", "*.jpg; *.jpeg" }, { "Tar", "*.tar.gz" }, { "All", "*.*" } };
    PickRequest r = { .types = types, .n_types = 4, .ext = "txt" };
    char e[64], n[64];
    pick_add_ext(e, sizeof e, &r, 1, "note", false); CHECK(!strcmp(e, "txt"));
    pick_add_ext(e, sizeof e, &r, 1, "note.txt", false); CHECK(!e[0]);
    pick_add_ext(e, sizeof e, &r, 1, "NOTE.TXT", false); CHECK(!e[0]);
    pick_add_ext(e, sizeof e, &r, 1, "v1.2", false); CHECK(!strcmp(e, "txt"));       /* ".2" is no file type */
    pick_add_ext(e, sizeof e, &r, 1, "page.html", true); CHECK(!e[0]);               /* Windows knows it */
    pick_add_ext(e, sizeof e, &r, 1, "pic.jpeg", false); CHECK(!e[0]);
    r.options = PO_STRICT_TYPES;
    pick_add_ext(e, sizeof e, &r, 1, "page.html", true); CHECK(!strcmp(e, "txt"));
    r.options = 0;
    pick_add_ext(e, sizeof e, &r, 2, "pic", false); CHECK(!strcmp(e, "jpg"));
    r.ext = ".jpeg";
    pick_add_ext(e, sizeof e, &r, 2, "pic", false); CHECK(!strcmp(e, "jpeg"));
    pick_add_ext(e, sizeof e, &r, 4, "pic", false); CHECK(!strcmp(e, "jpeg"));       /* "*.*": the default extension */
    r.ext = NULL;
    pick_add_ext(e, sizeof e, &r, 1, "note", false); CHECK(!e[0]);                   /* the app did not ask for one */
    strcpy(n, "a.txt"); pick_retype(n, sizeof n, &r, 2); CHECK(!strcmp(n, "a.jpg"));
    strcpy(n, "a.JPEG"); pick_retype(n, sizeof n, &r, 2); CHECK(!strcmp(n, "a.JPEG"));
    strcpy(n, "a.tar.gz"); pick_retype(n, sizeof n, &r, 1); CHECK(!strcmp(n, "a.txt"));
    strcpy(n, "v1.2"); pick_retype(n, sizeof n, &r, 1); CHECK(!strcmp(n, "v1.2"));
    strcpy(n, "a.txt"); pick_retype(n, sizeof n, &r, 4); CHECK(!strcmp(n, "a.txt"));
    pick_first_ext(e, sizeof e, "*.*"); CHECK(!e[0]);
    pick_first_ext(e, sizeof e, "*.t?t"); CHECK(!e[0]);
}

TEST(labels_and_names) {
    char s[32], **v;
    pick_label(s, sizeof s, "&Save && close"); CHECK(!strcmp(s, "Save & close"));
    pick_label(s, sizeof s, "x&"); CHECK(!strcmp(s, "x"));
    pick_label(s, sizeof s, NULL); CHECK(!s[0]);
    pick_label(s, 6, "ab\xe6\x97\xa5\xe6\x97\xa5"); CHECK(!strcmp(s, "ab\xe6\x97\xa5"));   /* a cut is not in a character */
    pick_label(s, 7, "ab\xe6\x97\xa5\xe6\x97\xa5"); CHECK(!strcmp(s, "ab\xe6\x97\xa5"));
    CHECK(pick_names("plain name", &v) == 0);
    int n = pick_names("\"a b.txt\" \"c.txt\" d.txt", &v);
    CHECK(n == 3 && !strcmp(v[0], "a b.txt") && !strcmp(v[1], "c.txt") && !strcmp(v[2], "d.txt"));
    for (int i = 0; i < n; i++) free(v[i]);
    free(v);
    n = pick_names("\"open", &v);
    CHECK(n == 1 && !strcmp(v[0], "open"));
    for (int i = 0; i < n; i++) free(v[i]);
    free(v);
}

int main(void) {
    RUN(open_message);
    RUN(write_message);
    RUN(extensions);
    RUN(labels_and_names);
    return TEST_EXIT();
}
