/* The changed lines of a document (src/ed/edmarks.c): the kinds, the move of the marks after an edit, the next mark,
 * the hashes of a file in other encodings, and an object with edits, a commit and a base that is not text. */
#include "test.h"
#include "edmarks.h"
#include "plat/plat.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* A document of lines. */
typedef struct Doc { const char *line[64]; int n; } Doc;
static int d_count(void *u) { return ((Doc *)u)->n; }
static const char *d_line(void *u, int i, int *len) { const char *s = ((Doc *)u)->line[i]; *len = (int)strlen(s); return s; }
static EdText text_of(Doc *d) { return (EdText){ d, d_count, d_line }; }

static bool is(const EdMark *m, int line, int count, EdMarkKind k) { return m->line == line && m->count == count && m->kind == k; }

/* Runs the comparison to its end. */
static void settle(EdMarks *m) {
    int wait = 0;
    uint64_t t = plat_ticks_ms();
    for (int i = 0; i < 2000; i++) {
        edmarks_tick(m, t += 1000, &wait);
        if (wait < 0) return;
        plat_sleep(1);
    }
    CHECK(!"the comparison did not end");
}

static char *copy(const char *s) { char *p = malloc(strlen(s) + 1); if (p) strcpy(p, s); return p; }

TEST(kinds) {
    uint64_t a[] = { 1, 2, 3, 4, 5, 6 }, b[] = { 1, 9, 9, 2, 7, 4, 6 };
    EdMark *m = NULL;
    int n = edmarks_find(a, 6, b, 7, &m);
    CHECK(n == 3);
    if (n == 3) {
        CHECK(is(&m[0], 1, 2, ED_MARK_ADDED));
        CHECK(is(&m[1], 4, 1, ED_MARK_CHANGED));
        CHECK(is(&m[2], 6, 0, ED_MARK_DELETED));
    }
    free(m);
    CHECK(edmarks_find(a, 6, a, 6, &m) == 0 && !m);
    CHECK(edmarks_find(NULL, 0, NULL, 0, &m) == 0 && !m);
}

TEST(shift_moves_the_marks) {
    EdMark m[] = { { 2, 2, ED_MARK_ADDED }, { 6, 1, ED_MARK_CHANGED }, { 9, 0, ED_MARK_DELETED } };
    int n = edmarks_shift(m, 3, 0, 0, 2);                    /* two lines more at the top */
    CHECK(n == 3 && m[0].line == 4 && m[1].line == 8 && m[2].line == 11);
    n = edmarks_shift(m, 3, 4, 4, 5);                        /* a line more in the first mark */
    CHECK(n == 3 && is(&m[0], 4, 3, ED_MARK_ADDED) && m[1].line == 9);
    n = edmarks_shift(m, 3, 8, 10, 8);                       /* lines 9 and 10 are gone: the second mark too */
    CHECK(n == 2 && is(&m[0], 4, 3, ED_MARK_ADDED) && is(&m[1], 10, 0, ED_MARK_DELETED));
    n = edmarks_shift(m, 2, 3, 3, 3);                        /* an edit in one line moves nothing */
    CHECK(n == 2 && m[1].line == 10);
}

TEST(next_goes_around) {
    EdMark m[] = { { 2, 3, ED_MARK_ADDED }, { 8, 0, ED_MARK_DELETED }, { 12, 1, ED_MARK_CHANGED } };
    CHECK(edmarks_next(m, 3, 0, 1) == 0 && edmarks_next(m, 3, 2, 1) == 1 && edmarks_next(m, 3, 12, 1) == 0);
    CHECK(edmarks_next(m, 3, 12, -1) == 1 && edmarks_next(m, 3, 3, -1) == 2 && edmarks_next(m, 3, 5, -1) == 0);
    CHECK(edmarks_next(NULL, 0, 0, 1) == -1);
}

TEST(hash_reads_encodings) {
    int a = 0, b = 0, c = 0;
    uint64_t *u8 = edmarks_hash("one\ntwo\n", 8, 1252, &a);
    uint64_t *crlf = edmarks_hash("\xEF\xBB\xBFone\r\ntwo\r\n", 13, 1252, &b);
    uint64_t *u16 = edmarks_hash("\xFF\xFEo\0n\0e\0\n\0t\0w\0o\0\n\0", 18, 1252, &c);
    CHECK(u8 && crlf && u16 && a == 3 && b == 3 && c == 3);
    if (u8 && crlf && u16) CHECK(!memcmp(u8, crlf, 24) && !memcmp(u8, u16, 24));
    free(u8);
    free(crlf);
    free(u16);
    CHECK(!edmarks_hash("a\0b\0\0c", 6, 1252, &a));
    CHECK(!edmarks_hash("version https://git-lfs.github.com/spec/v1\n", 43, 1252, &a));
    uint64_t *none = edmarks_hash("", 0, 1252, &a);
    CHECK(none && a == 1);
    free(none);
}

TEST(a_document) {
    Doc d = { { "a", "b", "c", "" }, 4 };
    EdText t = text_of(&d);
    EdMarks *m = edmarks_new(&t);
    CHECK(m != NULL);
    if (!m) return;
    int n = 0;
    settle(m);
    edmarks_get(m, &n);
    CHECK(n == 0 && !edmarks_from_commit(m));

    d = (Doc){ { "a", "x", "y", "b", "c", "" }, 6 };   /* "x" and "y" come after "a" */
    edmarks_edit(m, &t, 0, 0, 2);
    settle(m);
    const EdMark *k = edmarks_get(m, &n);
    CHECK(n == 1 && is(&k[0], 1, 2, ED_MARK_ADDED));

    edmarks_commit(m, copy("a\nx\nc\n"), 6, 1252);     /* the commit has "x" already */
    settle(m);
    k = edmarks_get(m, &n);
    CHECK(edmarks_from_commit(m) && n == 1 && is(&k[0], 2, 2, ED_MARK_ADDED));

    d = (Doc){ { "a", "x", "" }, 3 };
    edmarks_edit(m, &t, 1, 4, 1);
    k = edmarks_get(m, &n);
    CHECK(n == 0);                                     /* at once: the marked lines are gone */
    settle(m);
    k = edmarks_get(m, &n);
    CHECK(n == 1 && is(&k[0], 2, 0, ED_MARK_DELETED));

    edmarks_commit(m, copy("version https://git-lfs.github.com/spec/v1\n"), 43, 1252);
    settle(m);
    k = edmarks_get(m, &n);
    CHECK(!edmarks_from_commit(m) && n == 1 && is(&k[0], 1, 1, ED_MARK_CHANGED));   /* against the open: b, c to x */

    d = (Doc){ { "a", "b", "c", "" }, 4 };
    edmarks_reset(m, &t);
    settle(m);
    edmarks_get(m, &n);
    CHECK(n == 0);
    edmarks_commit(m, copy("q\n"), 2, 1252);
    int wait = 0;
    edmarks_tick(m, plat_ticks_ms(), &wait);           /* free it while the thread runs */
    edmarks_free(m);
}

/* Many edits at random: the hashes that the edits keep are the hashes of a new object. */
TEST(edits_keep_the_hashes) {
    static const char *const words[] = { "a", "b", "c", "{", "}", "" };
    Doc d = { { "a", "b", "" }, 3 };
    EdText t = text_of(&d);
    EdMarks *m = edmarks_new(&t);
    if (!m) { CHECK(!"memory"); return; }
    srand(7);
    for (int r = 0; r < 300; r++) {
        int first = rand() % d.n, old = first + rand() % (d.n - first), nw = first + rand() % 5;
        if (d.n + nw - old > 60 || d.n + nw - old < 1) continue;
        memmove(&d.line[nw + 1], &d.line[old + 1], sizeof d.line[0] * (size_t)(d.n - old - 1));
        d.n += nw - old;
        for (int i = first; i <= nw; i++) d.line[i] = words[rand() % 6];
        edmarks_edit(m, &t, first, old, nw);
        int n = 0;
        const EdMark *k = edmarks_get(m, &n);
        for (int i = 0; i < n; i++) {
            CHECK(k[i].line >= 0 && k[i].line + k[i].count <= d.n);
            if (i) CHECK(k[i - 1].line + k[i - 1].count <= k[i].line);
        }
        if (r % 10) continue;
        settle(m);
        k = edmarks_get(m, &n);
        uint64_t base[3], now[64];
        const char *b0[3] = { "a", "b", "" };
        for (int i = 0; i < 3; i++) base[i] = ed_hash(ED_HASH_START, b0[i], strlen(b0[i]));
        for (int i = 0; i < d.n; i++) now[i] = ed_hash(ED_HASH_START, d.line[i], strlen(d.line[i]));
        EdMark *want = NULL;
        int wn = edmarks_find(base, 3, now, d.n, &want);
        CHECK(wn == n);
        for (int i = 0; i < n && wn == n; i++) CHECK(is(&k[i], want[i].line, want[i].count, want[i].kind));
        free(want);
    }
    edmarks_free(m);
}

TEST(base_lines) {
    EdMark m[] = { { 2, 2, ED_MARK_ADDED, 0 }, { 6, 1, ED_MARK_CHANGED, 3 }, { 9, 0, ED_MARK_DELETED, 1 } };
    CHECK(edmarks_base_line(m, 3, 1) == 1);
    CHECK(edmarks_base_line(m, 3, 2) == -1);
    CHECK(edmarks_base_line(m, 3, 4) == 2);
    CHECK(edmarks_base_line(m, 3, 6) == -1);
    CHECK(edmarks_base_line(m, 3, 7) == 7);
    CHECK(edmarks_base_line(m, 3, 9) == 10);
    CHECK(edmarks_base_line(NULL, 0, 5) == 5);
}

int main(void) {
    RUN(base_lines);
    RUN(kinds);
    RUN(shift_moves_the_marks);
    RUN(next_goes_around);
    RUN(hash_reads_encodings);
    RUN(a_document);
    RUN(edits_keep_the_hashes);
    return TEST_EXIT();
}
