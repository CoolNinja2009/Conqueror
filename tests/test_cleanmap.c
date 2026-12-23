/* The marks of a Ravager scan on a Tree view snapshot (cleanmap.c). The snapshot and the scan lines are in memory. */
#include "test.h"
#include "cleanmap.h"
#include <stdio.h>
#include <string.h>

/* C:\Data: [1] cache (100: [4] a.tmp 100), [2] Work (300: [5] build 200, [6] Other items 100), [3] note.txt 50 */
static wchar_t names[] = L"\0cache\0Work\0note.txt\0a.tmp\0build\0Other items";
static wchar_t root[] = L"C:\\Data";

static TreeSnap snap(TreeNode *n) {
    static const struct { uint32_t name, first, kids, parent; uint64_t size; uint8_t group; } d[7] = {
        { 0, 1, 3, TREE_NONE, 450, 0 }, { 1, 4, 1, 0, 100, 0 }, { 7, 5, 2, 0, 300, 0 }, { 12, 0, 0, 0, 50, 5 },
        { 21, 0, 0, 1, 100, 8 }, { 27, 0, 0, 2, 200, 0 }, { 33, 0, 0, 2, 100, 9 },
    };
    memset(n, 0, 7 * sizeof *n);
    for (int i = 0; i < 7; i++) {
        n[i].name_off = d[i].name;
        n[i].first_kid = d[i].first;
        n[i].kid_count = d[i].kids;
        n[i].parent = d[i].parent;
        n[i].size = d[i].size;
        n[i].group = d[i].group;
    }
    TreeSnap s = { 0 };
    s.root_path = root;
    s.nodes = n;
    s.node_count = 7;
    s.names = names;
    s.name_len = (uint32_t)(sizeof names / sizeof *names);
    return s;
}

static void add(CleanModel *m, const char *id, const char *path, int size, const char *group, const char *level) {
    char line[600];
    int n = snprintf(line, sizeof line,
                     "{\"type\":\"candidate\",\"id\":\"%s\",\"path\":\"%s\",\"kind\":\"dir\",\"size\":%d,\"files\":1,"
                     "\"group\":\"%s\",\"category\":\"app-cache\",\"level\":\"%s\"}\n", id, path, size, group, level);
    clean_feed(m, line, (size_t)n);
}

static void hello(CleanModel *m) {
    static const char h[] = "{\"type\":\"hello\",\"tool\":\"ravager\",\"v\":1,\"version\":\"1\",\"rules\":\"1\"}\n";
    clean_init(m);
    clean_feed(m, h, sizeof h - 1);
}

#ifdef _WIN32
#define ODD_CASE "c:\\\\DATA\\\\Cache"
#else
#define ODD_CASE "/C/Data/cache"
#endif
TEST(marks_and_sums) {
    TreeNode n[7];
    TreeSnap s = snap(n);
    CleanModel m;
    hello(&m);
    add(&m, "a", ODD_CASE, 100, "safe", "surface");
    add(&m, "b", "C:\\\\Data\\\\Work\\\\build", 200, "review", "deep");
    add(&m, "c", "C:\\\\Data\\\\Work\\\\small\\\\tmp", 40, "safe", "surface");   /* part of "Other items" */
    add(&m, "d", "C:\\\\Data\\\\gone", 999, "safe", "surface");
    add(&m, "e", "C:\\\\Database", 999, "safe", "surface");
    CHECK(m.n_items == 5);
    CleanMap c = { 0 };
    CHECK(cleanmap_build(&c, &m, &s));
    CHECK(c.items == 3);
    CHECK(c.safe == 140 && c.review == 200);
    CHECK(c.kind[1] == CMAP_SAFE && c.kind[5] == CMAP_REVIEW && !c.kind[0] && !c.kind[2] && !c.kind[6]);
    CHECK(c.bytes[0] == 340 && c.bytes[1] == 100 && c.bytes[2] == 240 && c.bytes[3] == 0);
    CHECK(cleanmap_kind(&c, &s, 4) == CMAP_SAFE);    /* a file in the cache folder */
    CHECK(cleanmap_kind(&c, &s, 2) == CMAP_NONE);
    clean_set_level(&m, CLEAN_LEVEL_SURFACE);         /* the level hides the build output */
    CHECK(cleanmap_build(&c, &m, &s));
    CHECK(c.items == 2 && c.review == 0 && !c.kind[5]);
    cleanmap_free(&c);
    CHECK(!c.kind && cleanmap_kind(&c, &s, 4) == CMAP_NONE);
    clean_free(&m);
}

TEST(root_is_an_item) {
    TreeNode n[7];
    TreeSnap s = snap(n);
    CleanModel m;
    hello(&m);
    add(&m, "a", "C:\\\\Data", 450, "safe", "surface");
    CleanMap c = { 0 };
    CHECK(cleanmap_build(&c, &m, &s));
    CHECK(c.kind[0] == CMAP_SAFE && c.bytes[0] == 450);
    CHECK(cleanmap_kind(&c, &s, 6) == CMAP_SAFE);
    cleanmap_free(&c);
    clean_free(&m);
}

int main(void) {
    RUN(marks_and_sums);
    RUN(root_is_an_item);
    return TEST_EXIT();
}
