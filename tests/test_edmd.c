/* test_edmd.c: the Markdown reader of the preview (src/ed/edmd.c). */
#include "test.h"
#include "../src/ed/edmd.h"

typedef struct Text { const char *at[4000]; int len[4000]; int n; } Text;
static Text T;
static int t_count(void *u) { return ((Text *)u)->n; }
static const char *t_line(void *u, int i, int *len) { *len = ((Text *)u)->len[i]; return ((Text *)u)->at[i]; }

/* All blocks as one text: a letter for the kind, the level, then the spans: *b* _i_ `c` ~s~ [text](url). */
static const char *shape(const char *s) {
    static char out[4000];
    EdText t = { &T, t_count, t_line };
    EdMd m;
    int k = 0;
    T.n = 0;
    for (;;) {
        const char *e = strchr(s, '\n');
        T.at[T.n] = s;
        T.len[T.n++] = e ? (int)(e - s) : (int)strlen(s);
        if (!e) break;
        s = e + 1;
    }
    edmd_parse(&m, &t);
    out[0] = 0;
    for (int i = 0; i < m.count; i++) {
        const EdMdBlock *b = &m.blocks[i];
        k += snprintf(out + k, sizeof out - (size_t)k, "%s%c%d", i ? " / " : "", "THICRR"[b->kind == ED_MD_RULE ? 4 : b->kind == ED_MD_ROW ? 5 : b->kind], b->level);
        if (b->kind == ED_MD_RULE) out[k - 2] = '-';
        for (int q = 0; q < b->quote; q++) k += snprintf(out + k, sizeof out - (size_t)k, ">");
        if (b->kind == ED_MD_ITEM && b->mark[0] != '\xE2') k += snprintf(out + k, sizeof out - (size_t)k, "%s", b->mark);
        if (b->task >= 0) k += snprintf(out + k, sizeof out - (size_t)k, b->task ? "x" : "o");
        k += snprintf(out + k, sizeof out - (size_t)k, ":");
        if (b->code) k += snprintf(out + k, sizeof out - (size_t)k, "%s", b->code);
        for (int j = 0; j < b->spans; j++) {
            const EdMdSpan *p = &m.spans[b->span + j];
            if (b->kind == ED_MD_ROW && j && p->cell != p[-1].cell) k += snprintf(out + k, sizeof out - (size_t)k, "|");
            k += snprintf(out + k, sizeof out - (size_t)k, "%s%s%s%s%s%s%s%s", p->style & ED_MD_IMAGE ? "!" : "", p->style & ED_MD_BOLD ? "*" : "",
                          p->style & ED_MD_ITALIC ? "_" : "", p->style & ED_MD_STRUCK ? "~" : "", p->style & ED_MD_MONO ? "`" : "", p->text,
                          p->url ? "->" : p->style ? "'" : "", p->url ? p->url : "");
        }
    }
    edmd_free(&m);
    return out;
}
#define CHECK_MD(text, want) do { const char *g_ = shape(text); CHECK(!strcmp(g_, want)); if (strcmp(g_, want)) printf("  %s\n  not %s\n", g_, want); } while (0)

TEST(blocks) {
    CHECK_MD("", "");
    CHECK_MD("# A #\ntext\nmore\n\nB\n===\nC\n---\n", "H1:A / T0:text more / H1:B / H2:C");
    CHECK_MD("---\ntitle: x\n---\na\n\n***\n#no", "T0:a / -0: / T0:#no");
    CHECK_MD("- a\n  more\n- b\n  1. c\n\n     text\n- [x] d\n- [ ] e\nend\n\nnew", "I0:a more / I0:b / I11.:c / T2:text / I0x:d / I0o:e end / T0:new");
    CHECK_MD("> a\n> > b\n> - c\n\nd", "T0>:a / T0>>:b / I0>:c / T0:d");
    CHECK_MD("```c\nint *a;\n\n# b\n```\nx\n\n    y\n      z\n\nw", "C0:int *a;\n\n# b / T0:x / C0:y\n  z / T0:w");
    CHECK_MD("- a\n\n  ```\n  b\n   c\n  ```\n", "I0:a / C1:b\n c");
    CHECK_MD("```\nnever ends", "C0:never ends");
    /* test-text: off */
    CHECK_MD("|a|b\n|-|:-:|\n| *c* | d\\|e | f |\n\nx | y", "R0:a|b / R0:_c'|d|e / T0:x | y");
    CHECK_MD("|a|b\n|-|-|\n| x | C:\\", "R0:a|b / R0:x|C:\\");   /* a backslash at the end of the row */
    /* test-text: on */
    CHECK_MD("<!-- a -->\n<div align=\"x\">\n\n<b>b</b>", "T0:b");
}

TEST(text) {
    CHECK_MD("a *b* **c** ***d*** ~~e~~ `f*g*` _h_ i_j_k", "T0:a _b' *c' *_d' ~e' `f*g*' _h' i_j_k");
    CHECK_MD("**a *b* c**", "T0:*a '*_b'* c'");
    /* test-text: off */
    CHECK_MD("2 * 3 * 4 and *open and \\*no\\*", "T0:2 * 3 * 4 and *open and *no*");
    /* test-text: on */
    CHECK_MD("[a](b.md \"t\") [c](<d e>) [f][g] [G] [x]\n\n[g]: http://h/ 'i'", "T0:a->b.md c->d e f->http://h/ G->http://h/ [x]");
    CHECK_MD("![p](q.png) ![](r.png)", "T0:!p->q.png !picture->r.png");
    CHECK_MD("see https://a.b/c_(d), <https://e.f> <g@h.i>.", "T0:see https://a.b/c_(d)->https://a.b/c_(d), https://e.f->https://e.f g@h.i->mailto:g@h.i.");
    CHECK_MD("a &lt; b &amp; &#65;&#x42; &nope; c<br>d", "T0:a < b & AB &nope; c\nd");
    /* test-text: off */
    CHECK_MD("one  \ntwo\\\nthree\nfour", "T0:one\ntwo\nthree four");
    /* test-text: on */
    CHECK_MD("``a ` b`` and ` lone", "T0:`a ` b' and ` lone");
}

/* Bad input ends, and fast. */
TEST(angle_brackets) {
    CHECK_MD("at <10:30> now", "T0:at <10:30> now");
    CHECK_MD("<1a@b.c>!", "T0:1a@b.c->mailto:1a@b.c!");
    CHECK_MD("<x:y> z", "T0:x:y->x:y z");
}

TEST(limits) {
    char *s = malloc(400001);
    const char *part[] = { "*a ", "[", "`", "**", "<", "> ", "_a*", "![](" };
    for (int i = 0; i < 8; i++) {
        size_t n = strlen(part[i]);
        for (size_t k = 0; k < 400000; k++) s[k] = part[i][k % n];
        s[400000] = 0;
        T.n = 1;
        T.at[0] = s;
        T.len[0] = 100000;
        EdText t = { &T, t_count, t_line };
        EdMd m;
        ULONGLONG from = GetTickCount64();
        edmd_parse(&m, &t);
        ULONGLONG took = GetTickCount64() - from;
        CHECK(took < 2000);
        if (took > 200) printf("  \"%s\": %d ms\n", part[i], (int)took);
        edmd_free(&m);
    }
    for (int i = 0; i < 200000; i += 2) memcpy(s + i, "a|", 2);     /* a table with 100,000 columns */
    static char bar[200001];
    for (int i = 0; i < 200000; i += 2) memcpy(bar + i, "-|", 2);
    T.n = 2;
    T.at[0] = s;
    T.at[1] = bar;
    T.len[0] = T.len[1] = 200000;
    EdText t = { &T, t_count, t_line };
    EdMd m;
    edmd_parse(&m, &t);
    for (int i = 0; i < m.count; i++) CHECK(m.blocks[i].cells <= 64);
    edmd_free(&m);
    free(s);
}

int main(void) {
    RUN(blocks);
    RUN(text);
    RUN(angle_brackets);
    RUN(limits);
    return TEST_EXIT();
}
