/* test_edwords.c: the words for the completion list (src/ed/edwords.c). */
#include "test.h"
#include "../src/ed/edwords.h"

typedef struct Lines { const char **s; int n; } Lines;
static int lines_count(void *u) { return ((Lines *)u)->n; }
static const char *lines_line(void *u, int i, int *len) {
    *len = (int)strlen(((Lines *)u)->s[i]);
    return ((Lines *)u)->s[i];
}

TEST(score_order) {
    CHECK(edwords_score("getWidth", "getW") > edwords_score("GetWidth", "getW"));
    CHECK(edwords_score("GetWidth", "getW") > edwords_score("getMaxWidth", "getW"));
    CHECK(edwords_score("get_max_width", "gmw") > edwords_score("gambwed", "gmw"));
    CHECK(edwords_score("gambwed", "gmw") > 0);
    CHECK(edwords_score("width", "gw") == 0);
    CHECK(edwords_score("get", "getter") == 0);
    CHECK(edwords_score("abc", "") == 1);
}

TEST(words_of_a_text) {
    const char *s[] = { "int counter = counter_next(count);", "", "// caf\xC3\xA9 x 12ab 3", "cou" };
    Lines l = { s, 4 };
    EdText t = { &l, lines_count, lines_line };
    EdWords *w = edwords_new();
    edwords_add(w, &t, 3, 3, 3, 1 << 20, 0);
    CHECK(edwords_count(w) == 5);   /* int counter counter_next count café; not x, 12ab, 3 and the typed word */
    EdWordHit h[8];
    int n = edwords_match(w, "cou", h, 8);
    CHECK(n == 3 && !strcmp(h[0].word, "count") && !strcmp(h[1].word, "counter") && !strcmp(h[2].word, "counter_next"));
    CHECK(edwords_match(w, "count", h, 8) == 2);   /* not the word itself */
    CHECK(edwords_match(w, "caf\xC3", h, 8) == 1 && !strcmp(h[0].word, "caf\xC3\xA9"));
    edwords_put(w, "counter", 7, "function", 0);
    n = edwords_match(w, "counter", h, 8);
    CHECK(n == 1);
    n = edwords_match(w, "counte", h, 8);
    CHECK(n == 2 && !strcmp(h[0].kind, "function") && !h[1].kind[0]);
    edwords_clear(w);
    CHECK(!edwords_count(w) && !edwords_match(w, "c", h, 8));
    edwords_free(w);
}

TEST(near_words_first_and_the_budget) {
    enum { N = 4000 };
    static char buf[N][24];
    static const char *s[N];
    for (int i = 0; i < N; i++) { sprintf(buf[i], "word%04d", i); s[i] = buf[i]; }
    Lines l = { s, N };
    EdText t = { &l, lines_count, lines_line };
    EdWords *w = edwords_new();
    edwords_add(w, &t, 2000, -1, 0, 1 << 20, 0);
    CHECK(edwords_count(w) == N);
    EdWordHit h[5];
    int n = edwords_match(w, "word", h, 5);
    CHECK(n == 5);
    for (int i = 0; i < n; i++) { int k = atoi(h[i].word + 4); CHECK(k > 1950 && k < 2050); }
    for (int i = 1; i < n; i++) CHECK(h[i - 1].score >= h[i].score);
    edwords_clear(w);
    size_t used = edwords_add(w, &t, 2000, -1, 0, 900, 0);
    CHECK(used >= 900 && used < 920 && edwords_count(w) == 100);
    CHECK(edwords_start("a.getWi", 7) == 2 && edwords_start("(", 1) == 1);
    edwords_free(w);
}

int main(void) {
    RUN(score_order);
    RUN(words_of_a_text);
    RUN(near_words_first_and_the_budget);
    return TEST_EXIT();
}
