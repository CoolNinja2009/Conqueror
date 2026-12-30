/* The editor's syntax module (src/ed/edsyntax.c): the language of a file name, the expected tokens of each
 * language, the later pattern wins for one node, spans after an edit equal the spans of a new parse, a 1 MB
 * C text parses in parts of less than 20 ms, symbols, and no spans above ED_SYNTAX_MAX. No files. */
#include "test.h"
#include "edsyntax.h"

#include <stdlib.h>

/* ---- a text in lines ------------------------------------------------------------------------------------------- */

typedef struct Doc {
    char *text;
    size_t len;
    char **s;
    int *n;
    int lines;
} Doc;

static void doc_split(Doc *d) {
    free(d->s);
    free(d->n);
    int count = 1;
    for (size_t i = 0; i < d->len; i++) if (d->text[i] == '\n') count++;
    d->s = malloc(sizeof *d->s * (size_t)count);
    d->n = malloc(sizeof *d->n * (size_t)count);
    d->lines = 0;
    size_t start = 0;
    for (size_t i = 0; i <= d->len; i++) {
        if (i == d->len || d->text[i] == '\n') {
            d->s[d->lines] = d->text + start;
            d->n[d->lines++] = (int)(i - start);
            start = i + 1;
        }
    }
}

static Doc doc_new(const char *text) {
    Doc d = { 0 };
    d.len = strlen(text);
    d.text = malloc(d.len + 1);
    memcpy(d.text, text, d.len + 1);
    doc_split(&d);
    return d;
}

static void doc_free(Doc *d) {
    free(d->text);
    free(d->s);
    free(d->n);
    memset(d, 0, sizeof *d);
}

static int doc_count(void *u) { return ((Doc *)u)->lines; }
static const char *doc_line(void *u, int i, int *len) {
    Doc *d = u;
    *len = d->n[i];
    return d->s[i];
}
static EdText text_of(Doc *d) { return (EdText){ d, doc_count, doc_line }; }

static void point_of(const char *text, size_t off, int *row, int *col) {
    *row = 0;
    size_t start = 0;
    for (size_t i = 0; i < off; i++) if (text[i] == '\n') { (*row)++; start = i + 1; }
    *col = (int)(off - start);
}

/* Replaces old_len bytes at off with ins, and tells s about it as the Bare watcher does. */
static void doc_replace(Doc *d, EdSyntax *s, size_t off, size_t old_len, const char *ins) {
    int sr, sc, oer, oec, ner, nec;
    point_of(d->text, off, &sr, &sc);
    point_of(d->text, off + old_len, &oer, &oec);
    size_t il = strlen(ins);
    char *t = malloc(d->len - old_len + il + 1);
    memcpy(t, d->text, off);
    memcpy(t + off, ins, il);
    memcpy(t + off + il, d->text + off + old_len, d->len - off - old_len + 1);
    free(d->text);
    d->text = t;
    d->len = d->len - old_len + il;
    doc_split(d);
    point_of(d->text, off + il, &ner, &nec);
    EdText tx = text_of(d);
    edsyntax_edit(s, &tx, sr, sc, oer, oec, ner, nec, old_len, il);
}

static int parse_all(EdSyntax *s, Doc *d) {
    EdText t = text_of(d);
    int calls = 1;
    while (edsyntax_work(s, &t, 1000)) calls++;
    return calls;
}

static int tok_at(EdSyntax *s, Doc *d, int line, int col) {
    EdText t = text_of(d);
    EdSpan sp[256];
    int n = edsyntax_spans(s, &t, line, sp, 256);
    for (int i = 0; i < n; i++) if (col >= sp[i].start && col < sp[i].end) return sp[i].tok;
    return ED_TOK_PLAIN;
}

/* ---- languages ------------------------------------------------------------------------------------------------- */

TEST(language_for_name) {
    CHECK(edlang_for("main.c", NULL) == edlang_by_name("C"));
    CHECK(edlang_for("MAIN.H", NULL) == edlang_by_name("C"));
    CHECK(edlang_for("a.hpp", NULL) == edlang_by_name("C++"));
    CHECK(edlang_for("x.CC", NULL) == edlang_by_name("C++"));
    CHECK(edlang_for("package.json", NULL) == edlang_by_name("JSON"));
    CHECK(edlang_for("README.md", NULL) == edlang_by_name("Markdown"));
    CHECK(edlang_for("tool.pyw", NULL) == edlang_by_name("Python"));
    CHECK(edlang_for("app.mjs", NULL) == edlang_by_name("JavaScript"));
    CHECK(edlang_for("lib.rs", NULL) == edlang_by_name("Rust"));
    CHECK(edlang_for("run.sh", NULL) == edlang_by_name("Bash"));
    CHECK(edlang_for("ci.yml", NULL) == edlang_by_name("YAML"));
    CHECK(edlang_for("init.lua", NULL) == edlang_by_name("Lua"));
    CHECK(edlang_for("script", "#!/usr/bin/env bash") == edlang_by_name("Bash"));
    CHECK(edlang_for("script", "#!/bin/sh -e") == edlang_by_name("Bash"));
    CHECK(edlang_for("script", "#!/usr/bin/python3") == edlang_by_name("Python"));
    CHECK(edlang_for("script", "#!/bin/csh") == NULL);
    CHECK(edlang_for("notes.txt", "plain") == NULL);
    CHECK(edlang_for("C:\\src.c\\file", NULL) == NULL);
    CHECK(edlang_for(".c", NULL) == edlang_by_name("C"));
    CHECK(!strcmp(edlang_name(edlang_by_name("C++")), "C++"));
    CHECK(!strcmp(edlang_comment(edlang_by_name("Lua")), "--"));
    CHECK(edlang_comment(edlang_by_name("JSON")) == NULL);
    CHECK(edlang_pairs(edlang_by_name("C"))[0] == '(');
    CHECK(edlang_count() == 10 && edsyntax_new(NULL) == NULL);
}

/* ---- tokens ---------------------------------------------------------------------------------------------------- */

typedef struct Expect { int line, col; int tok; } Expect;

typedef struct Sample {
    const char *lang;
    const char *src;
    Expect want[6];
} Sample;

static const Sample samples[] = {
    { "C", "#include <stdio.h>\n/* note */\nint main(void) { foo(1); return \"s\"[0]; }\n",
      { { 0, 0, ED_TOK_KEYWORD }, { 0, 9, ED_TOK_STRING }, { 1, 0, ED_TOK_COMMENT }, { 2, 17, ED_TOK_FUNCTION },
        { 2, 25, ED_TOK_KEYWORD }, { 2, 32, ED_TOK_STRING } } },
    { "C++", "// note\nclass A { public: int x; };\nauto s = \"t\";\n",
      { { 0, 0, ED_TOK_COMMENT }, { 1, 0, ED_TOK_KEYWORD }, { 2, 9, ED_TOK_STRING }, { 1, 18, ED_TOK_TYPE } } },
    /* JSON: (string) @string comes after the key pattern @string.special.key, so a key is a string too. */
    { "JSON", "{\"k\": \"v\", \"n\": 12, \"b\": true}\n",
      { { 0, 1, ED_TOK_STRING }, { 0, 6, ED_TOK_STRING }, { 0, 16, ED_TOK_NUMBER }, { 0, 25, ED_TOK_CONSTANT } } },
    { "Markdown", "# Title\n\nSome *em* and `code`.\n",
      { { 0, 0, ED_TOK_PUNCTUATION }, { 0, 2, ED_TOK_HEADING }, { 2, 6, ED_TOK_EMPHASIS },
        { 2, 5, ED_TOK_PUNCTUATION }, { 2, 15, ED_TOK_RAW } } },
    { "Python", "# note\ndef f(x):\n    return 'a'\n",
      { { 0, 0, ED_TOK_COMMENT }, { 1, 0, ED_TOK_KEYWORD }, { 1, 4, ED_TOK_FUNCTION }, { 2, 4, ED_TOK_KEYWORD },
        { 2, 11, ED_TOK_STRING } } },
    { "JavaScript", "// note\nfunction add(a) { return 'x'; }\n",
      { { 0, 0, ED_TOK_COMMENT }, { 1, 0, ED_TOK_KEYWORD }, { 1, 9, ED_TOK_FUNCTION }, { 1, 18, ED_TOK_KEYWORD },
        { 1, 25, ED_TOK_STRING } } },
    { "Rust", "// note\nfn main() { let s = \"x\"; }\n",
      { { 0, 0, ED_TOK_COMMENT }, { 1, 0, ED_TOK_KEYWORD }, { 1, 3, ED_TOK_FUNCTION }, { 1, 12, ED_TOK_KEYWORD },
        { 1, 20, ED_TOK_STRING } } },
    { "Bash", "# note\nif true; then echo \"x\"; fi\n",
      { { 0, 0, ED_TOK_COMMENT }, { 1, 0, ED_TOK_KEYWORD }, { 1, 9, ED_TOK_KEYWORD }, { 1, 19, ED_TOK_STRING } } },
    { "YAML", "# note\nkey: \"v\"\nn: 12\n",
      { { 0, 0, ED_TOK_COMMENT }, { 1, 0, ED_TOK_PROPERTY }, { 1, 5, ED_TOK_STRING }, { 2, 3, ED_TOK_NUMBER } } },
    { "Lua", "-- note\nlocal function f() return \"s\" end\n",
      { { 0, 0, ED_TOK_COMMENT }, { 1, 0, ED_TOK_KEYWORD }, { 1, 6, ED_TOK_KEYWORD }, { 1, 19, ED_TOK_KEYWORD },
        { 1, 26, ED_TOK_STRING } } },
};

TEST(tokens_of_each_language) {
    for (int i = 0; i < (int)(sizeof samples / sizeof samples[0]); i++) {
        const Sample *sm = &samples[i];
        EdSyntax *s = edsyntax_new(edlang_by_name(sm->lang));
        CHECK(s != NULL);
        if (!s) continue;
        Doc d = doc_new(sm->src);
        parse_all(s, &d);
        for (int k = 0; k < 6 && sm->want[k].tok; k++) {
            int got = tok_at(s, &d, sm->want[k].line, sm->want[k].col);
            bool ok = got == sm->want[k].tok;
            if (!ok) printf("  %s %d:%d: token %d, want %d\n", sm->lang, sm->want[k].line, sm->want[k].col, got,
                            sm->want[k].tok);
            CHECK(ok);
        }
        doc_free(&d);
        edsyntax_free(s);
    }
}

TEST(later_pattern_wins) {
    /* In the C query, (identifier) @variable comes first, and the call pattern @function later. */
    EdSyntax *s = edsyntax_new(edlang_by_name("C"));
    Doc d = doc_new("void g(void) {\n    foo(1);\n    bar = BAZ;\n}\n");
    parse_all(s, &d);
    CHECK(tok_at(s, &d, 1, 4) == ED_TOK_FUNCTION && tok_at(s, &d, 1, 6) == ED_TOK_FUNCTION);
    CHECK(tok_at(s, &d, 1, 8) == ED_TOK_NUMBER);
    CHECK(tok_at(s, &d, 2, 4) == ED_TOK_PLAIN);       /* @variable */
    CHECK(tok_at(s, &d, 2, 10) == ED_TOK_CONSTANT);   /* #match? "^[A-Z][A-Z\d_]*$" */
    EdText t = text_of(&d);
    EdSpan sp[16];
    int n = edsyntax_spans(s, &t, 1, sp, 16);
    CHECK(n >= 2 && sp[0].start == 4 && sp[0].end == 7 && sp[0].tok == ED_TOK_FUNCTION);
    CHECK(edsyntax_spans(s, &t, 1, sp, 1) == 1);     /* cap */
    CHECK(edsyntax_spans(s, &t, 99, sp, 16) == 0);   /* no such line */
    doc_free(&d);
    edsyntax_free(s);
}

/* ---- edits ----------------------------------------------------------------------------------------------------- */

static bool same_spans(EdSyntax *a, EdSyntax *b, Doc *d) {
    EdText t = text_of(d);
    EdSpan x[512], y[512];
    for (int line = 0; line < d->lines; line++) {
        int n = edsyntax_spans(a, &t, line, x, 512), m = edsyntax_spans(b, &t, line, y, 512);
        bool same = n == m;
        for (int i = 0; same && i < n; i++) same = x[i].start == y[i].start && x[i].end == y[i].end && x[i].tok == y[i].tok;
        if (!same) {
            printf("  line %d differs: %d and %d spans\n", line, n, m);
            return false;
        }
    }
    return true;
}

TEST(spans_after_edit) {
    const char *src =
        "#include <stdio.h>\n"
        "static int count = 0;\n"
        "/* a comment\n"
        "   over lines */\n"
        "int add(int a, int b) {\n"
        "    return a + b;\n"
        "}\n"
        "int main(void) {\n"
        "    printf(\"%d\\n\", add(1, 2));\n"
        "    return 0;\n"
        "}\n";
    EdSyntax *s = edsyntax_new(edlang_by_name("C"));
    Doc d = doc_new(src);
    parse_all(s, &d);
    uint64_t v0 = edsyntax_version(s);
    EdText t = text_of(&d);
    EdSpan sp[64];
    edsyntax_spans(s, &t, 0, sp, 64);   /* fill the cache */
    /* An insert inside a line, a new line, a delete across lines, and a change that opens a comment. */
    const char *at = strstr(d.text, "return a + b;");
    doc_replace(&d, s, (size_t)(at - d.text), 0, "int t = a; ");
    CHECK(edsyntax_version(s) != v0);
    at = strstr(d.text, "int main");
    doc_replace(&d, s, (size_t)(at - d.text), 0, "double scale(double x) { return x * 2.5; }\n");
    at = strstr(d.text, "/* a comment");
    const char *end = strstr(d.text, "lines */\n") + 9;
    doc_replace(&d, s, (size_t)(at - d.text), (size_t)(end - at), "");
    at = strstr(d.text, "static int");
    doc_replace(&d, s, (size_t)(at - d.text), 0, "/* ");
    at = strstr(d.text, "int add");
    doc_replace(&d, s, (size_t)(at - d.text), 0, "*/ ");
    parse_all(s, &d);
    EdSyntax *fresh = edsyntax_new(edlang_by_name("C"));
    parse_all(fresh, &d);
    CHECK(same_spans(s, fresh, &d));
    CHECK(tok_at(s, &d, 1, 5) == ED_TOK_COMMENT);   /* "static" is in the new comment */
    /* Markdown: the inline layer follows an edit too. */
    EdSyntax *m = edsyntax_new(edlang_by_name("Markdown"));
    Doc md = doc_new("# Head\n\nSome *em* text.\n\nMore `code` here.\n");
    parse_all(m, &md);
    at = strstr(md.text, "Some");
    doc_replace(&md, m, (size_t)(at - md.text), 4, "A **strong** word");
    parse_all(m, &md);
    EdSyntax *mfresh = edsyntax_new(edlang_by_name("Markdown"));
    parse_all(mfresh, &md);
    CHECK(same_spans(m, mfresh, &md));
    CHECK(tok_at(m, &md, 2, 5) == ED_TOK_STRONG);
    /* More than 64 edits between two parses: a reset, and still the same result. */
    size_t digit = (size_t)(strstr(d.text, "return 0;") - d.text) + 7;
    for (int i = 0; i < 70; i++) doc_replace(&d, s, digit, 1, (i & 1) ? "0" : "1");
    parse_all(s, &d);
    edsyntax_free(fresh);
    fresh = edsyntax_new(edlang_by_name("C"));
    parse_all(fresh, &d);
    CHECK(same_spans(s, fresh, &d));
    /* An edit while a parse is not complete. */
    edsyntax_reset(s);
    EdText t2 = text_of(&d);
    edsyntax_work(s, &t2, 0.001);
    at = strstr(d.text, "scale");
    doc_replace(&d, s, (size_t)(at - d.text), 5, "grow");
    parse_all(s, &d);
    edsyntax_free(fresh);
    fresh = edsyntax_new(edlang_by_name("C"));
    parse_all(fresh, &d);
    CHECK(same_spans(s, fresh, &d));
    edsyntax_free(fresh);
    edsyntax_free(mfresh);
    edsyntax_free(m);
    edsyntax_free(s);
    doc_free(&md);
    doc_free(&d);
}

/* ---- the time budget ------------------------------------------------------------------------------------------- */

/* The time that this thread ran, in ms, for the budget checks. The wall clock also counts the time when Windows
 * runs other threads: under load (a parallel ctest) one call then took more than the limit, and the test failed.
 * The cycles of the thread count only the time that it ran. They are changed to ms with the ratio of a short busy
 * loop; the largest ratio of five loops is the one with the least time away from the processor. */
static double cycles_per_ms;
static void calibrate_cycles(void) {
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    for (int k = 0; k < 5; k++) {
        ULONG64 c0 = 0, c1 = 0;
        QueryPerformanceCounter(&a);
        QueryThreadCycleTime(GetCurrentThread(), &c0);
        do QueryPerformanceCounter(&b); while ((double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart < 10.0);
        QueryThreadCycleTime(GetCurrentThread(), &c1);
        double r = (double)(c1 - c0) * (double)f.QuadPart / (1000.0 * (double)(b.QuadPart - a.QuadPart));
        if (r > cycles_per_ms) cycles_per_ms = r;
    }
    CHECK(cycles_per_ms > 0);   /* else the checks of the budget would pass with no measure */
}
static ULONG64 cycles_now(void) {
    ULONG64 c = 0;
    QueryThreadCycleTime(GetCurrentThread(), &c);
    return c;
}
static double ran_ms(ULONG64 c0) { return cycles_per_ms > 0 ? (double)(cycles_now() - c0) / cycles_per_ms : 0; }

TEST(large_text_in_parts) {
    const char *unit = "int f%05d(int a) { return a * 2 + %d; /* note */ }\n";
    size_t cap = 1100 * 1024, len = 0;
    char *text = malloc(cap);
    for (int i = 0; len < 1024 * 1024; i++) len += (size_t)snprintf(text + len, cap - len, unit, i, i);
    Doc d = { 0 };
    d.text = text;
    d.len = len;
    doc_split(&d);
    EdSyntax *s = edsyntax_new(edlang_by_name("C"));
    EdText t = text_of(&d);
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    enum { MAX_CALLS = 100000 };
    float *ran = malloc(sizeof *ran * MAX_CALLS);
    int calls = 0, slow = 0;
    double worst_wall = 0;
    bool more = true;
    calibrate_cycles();
    while (ran && more && calls < MAX_CALLS) {
        QueryPerformanceCounter(&a);
        ULONG64 c0 = cycles_now();
        more = edsyntax_work(s, &t, 4);
        ran[calls] = (float)ran_ms(c0);
        QueryPerformanceCounter(&b);
        double ms = (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart;
        if (ms > worst_wall) worst_wall = ms;
        if (ran[calls] > ran[slow]) slow = calls;
        calls++;
    }
    /* The progress callback of tree-sitter stops a call near its budget. One step near the end has no callback: the
     * node of the whole file is made from its 19,000 top-level items at once (about 11 ms on a quiet computer, and
     * up to two times that while other programs share the processor), and the call after it ends that work (about
     * 5 ms, and up to 9 ms). These two calls have limits of their own. All other calls end within 2 ms of the
     * budget. */
    int over = 0, allowed = 0;
    double other = 0;
    for (int i = 0; ran && i < calls; i++)
        if (i != slow && i != slow + 1) {
            if (ran[i] > 4 + 2) over++;
            if (ran[i] > other) other = ran[i];
        }
#ifndef _WIN32
    /* In a virtual PC, the time of a thread on Linux also counts the pauses that the host makes: a plain loop of 4 ms
     * was over 6 ms in up to 9 of 80 rounds. A callback that does not stop the work makes most calls long, or one
     * call very long. */
    allowed = calls / 6;
#endif
    double after = ran && slow + 1 < calls ? ran[slow + 1] : 0;
    printf("  %zu bytes, %d lines: %d calls, the slowest %.2f ms (call %d, %.2f ms on the wall clock), the next "
           "%.2f ms, %d other calls over the budget\n", d.len, d.lines, calls, ran ? ran[slow] : 0.0, slow, worst_wall,
           after, over);
    CHECK(ran && !more && calls > 1 && over <= allowed && other < 20.0 && ran[slow] < 50.0 && after < 20.0);
    free(ran);
    CHECK(tok_at(s, &d, d.lines / 2, 0) == ED_TOK_TYPE);
    QueryPerformanceCounter(&a);
    EdSpan sp[64];
    int n = edsyntax_spans(s, &t, d.lines - 2, sp, 64);
    QueryPerformanceCounter(&b);
    printf("  spans of a new block: %.2f ms\n", (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart);
    CHECK(n > 0);
    edsyntax_free(s);
    doc_free(&d);
}

TEST(no_spans_above_the_limit) {
    size_t len = ED_SYNTAX_MAX + 4096;
    char *text = malloc(len + 1);
    for (size_t i = 0; i < len; i++) text[i] = (i % 40 == 39) ? '\n' : 'a';
    text[len] = 0;
    Doc d = { 0 };
    d.text = text;
    d.len = len;
    doc_split(&d);
    EdSyntax *s = edsyntax_new(edlang_by_name("C"));
    EdText t = text_of(&d);
    CHECK(!edsyntax_work(s, &t, 4));
    CHECK(edsyntax_too_large(s));
    EdSpan sp[8];
    CHECK(edsyntax_spans(s, &t, 0, sp, 8) == 0);
    EdSymbol sym[4];
    CHECK(edsyntax_symbols(s, &t, sym, 4) == 0);
    /* Smaller again: colours come back. */
    d.len = 1000;
    d.text[d.len] = 0;
    memcpy(d.text, "int x;\n", 7);
    doc_split(&d);
    edsyntax_reset(s);
    parse_all(s, &d);
    CHECK(!edsyntax_too_large(s) && tok_at(s, &d, 0, 0) == ED_TOK_TYPE);
    edsyntax_free(s);
    doc_free(&d);
}

/* ---- symbols --------------------------------------------------------------------------------------------------- */

static bool has_symbol(const EdSymbol *sym, int n, const char *name, int line) {
    for (int i = 0; i < n; i++) if (!strcmp(sym[i].name, name) && sym[i].line == line) return true;
    return false;
}

static int symbols_of(const char *lang, const char *src, EdSymbol *out, int cap) {
    EdSyntax *s = edsyntax_new(edlang_by_name(lang));
    if (!s) return -1;
    Doc d = doc_new(src);
    parse_all(s, &d);
    EdText t = text_of(&d);
    int n = edsyntax_symbols(s, &t, out, cap);
    printf("  %s:", lang);
    for (int i = 0; i < n; i++) printf(" %s(%s, %d:%d)", out[i].name, out[i].kind, out[i].line, out[i].col);
    printf("\n");
    edsyntax_free(s);
    doc_free(&d);
    return n;
}

TEST(symbols) {
    EdSymbol sym[32];
    int n = symbols_of("C", "struct point { int x, y; };\n\nint main(void) {\n    return 0;\n}\n", sym, 32);
    CHECK(n == 2 && has_symbol(sym, n, "point", 0) && has_symbol(sym, n, "main", 2));
    CHECK(n >= 2 && !strcmp(sym[1].kind, "function") && sym[1].col == 4);
    n = symbols_of("Python", "import os\n\ndef run(x):\n    pass\n\nclass Thing:\n    def m(self):\n        pass\n",
                   sym, 32);
    CHECK(n == 3 && has_symbol(sym, n, "run", 2) && has_symbol(sym, n, "Thing", 5) && has_symbol(sym, n, "m", 6));
    n = symbols_of("Markdown", "# Title\n\ntext\n\n## Second part\n\nSetext\n------\n", sym, 32);
    CHECK(n == 3 && has_symbol(sym, n, "Title", 0) && has_symbol(sym, n, "Second part", 4) &&
          has_symbol(sym, n, "Setext", 6));
    CHECK(n >= 1 && sym[0].col == 2 && !strcmp(sym[0].kind, "heading"));
    n = symbols_of("JSON", "{\n  \"name\": 1,\n  \"nested\": {\"inner\": 2}\n}\n", sym, 32);
    CHECK(n == 2 && has_symbol(sym, n, "name", 1) && has_symbol(sym, n, "nested", 2));
    n = symbols_of("C", "int a(void);\nint b(void);\nint c(void);\n", sym, 2);
    CHECK(n == 2);   /* cap */
}

/* The symbols of a 2 MB C text over several calls (the symbol picker, docs/plans/m10-safe-saving.md, step 5): each
 * call keeps to its budget, the result is the same as one call of edsyntax_symbols, and an edit stops the scan. */
TEST(symbols_in_parts) {
    const char *unit = "static int f%05d(int a) { return a * 2 + %d; /* note */ }\n";
    size_t cap = 2200 * 1024, len = 0;
    char *text = malloc(cap);
    for (int i = 0; len + 100 < ED_SYNTAX_MAX; i++) len += (size_t)snprintf(text + len, cap - len, unit, i, i);
    Doc d = { 0 };
    d.text = text;
    d.len = len;
    doc_split(&d);
    EdSyntax *s = edsyntax_new(edlang_by_name("C"));
    EdText t = text_of(&d);
    parse_all(s, &d);
    CHECK(!edsyntax_too_large(s));
    enum { CAP = 4096 };
    EdSymbol *one = malloc(sizeof *one * CAP), *parts = malloc(sizeof *parts * CAP);
    int n1 = edsyntax_symbols(s, &t, one, CAP);
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    EdSymbolScan *sc = edsyntax_scan_new(s);
    CHECK(sc != NULL);
    int n2 = 0, calls = 0, r = 1;
    double worst = 0, worst_wall = 0;
    calibrate_cycles();
    while (sc && r == 1 && calls < 100000) {
        QueryPerformanceCounter(&a);
        ULONG64 c0 = cycles_now();
        r = edsyntax_scan_step(sc, s, &t, parts, CAP, &n2, 4.0);
        double ran = ran_ms(c0);
        QueryPerformanceCounter(&b);
        double ms = (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart;
        if (ran > worst) worst = ran;
        if (ms > worst_wall) worst_wall = ms;
        calls++;
    }
    printf("  %zu bytes: %d symbols in %d calls, the slowest %.2f ms (%.2f ms on the wall clock)\n", d.len, n2, calls,
           worst, worst_wall);
    CHECK(r == 0 && n1 == CAP && n2 == n1 && calls > 1 && worst < 16.0);
    bool same = n1 == n2;
    for (int i = 0; same && i < n1; i++)
        same = !strcmp(one[i].name, parts[i].name) && !strcmp(one[i].kind, parts[i].kind) &&
               one[i].line == parts[i].line && one[i].col == parts[i].col;
    CHECK(same);
    CHECK(edsyntax_scan_step(sc, s, &t, parts, CAP, &n2, 4.0) == 0);   /* complete: it stays complete */
    edsyntax_scan_free(sc);
    /* An edit after the start: the scan tells it, and it does not read the changed tree. */
    sc = edsyntax_scan_new(s);
    n2 = 0;
    CHECK(sc && edsyntax_scan_step(sc, s, &t, parts, CAP, &n2, 0.001) == 1);
    d.text[0] = ' ';
    edsyntax_edit(s, &t, 0, 0, 0, 1, 0, 1, 1, 1);
    CHECK(edsyntax_scan_step(sc, s, &t, parts, CAP, &n2, 4.0) == -1);
    edsyntax_free(s);   /* the scan has its own tree: it stays safe to free */
    edsyntax_scan_free(sc);
    free(one);
    free(parts);
    doc_free(&d);
}

/* ---- folds ---- */

/* The folds of a text as "line+count" with "@head" for a scope, with a space after each. */
static const char *folds_text(const char *lang, const char *text) {
    static char out[600];
    Doc d = doc_new(text);
    EdText t = text_of(&d);
    int k = 0, n;
    out[0] = 0;
    if (!lang) {
        EdFold v[64];
        n = edsyntax_indent_folds(&t, 4, v, 64);
        for (int i = 0; i < n; i++) k += snprintf(out + k, sizeof out - (size_t)k, "%d+%d ", v[i].line, v[i].count);
    } else {
        EdSyntax *s = edsyntax_new(edlang_by_name(lang));
        while (edsyntax_work(s, &t, 50)) {}
        EdFoldScan *sc = edsyntax_folds_new(s);
        while (edsyntax_folds_step(sc, s, &t, 0.0001) > 0) {}
        const EdFold *v = edsyntax_folds(sc, &n);
        for (int i = 0; i < n && k < 500; i++) {
            k += snprintf(out + k, sizeof out - (size_t)k, "%d+%d", v[i].line, v[i].count);
            if (v[i].head >= 0) k += snprintf(out + k, sizeof out - (size_t)k, "@%d", v[i].head);
            k += snprintf(out + k, sizeof out - (size_t)k, " ");
        }
        edsyntax_folds_free(sc);
        edsyntax_free(s);
    }
    doc_free(&d);
    return out;
}
#define CHECK_FOLDS(lang, text, want) do { const char *got_ = folds_text(lang, text); \
    CHECK(!strcmp(got_, want)); if (strcmp(got_, want)) printf("  %s: %s, not %s\n", lang ? lang : "indent", got_, want); } while (0)

TEST(folds) {
    /* the closing line stays, and "else" is not hidden with "if" */
    CHECK_FOLDS("C", "/* a\n b */\nint f(void) {\n  if (a) {\n    b();\n  } else {\n    c();\n  }\n}\n", "0+1 2+5@2 3+1 5+1 ");
    CHECK_FOLDS("C", "int f(void)\n{\n  a();\n}\nstruct s {\n  int a;\n};\n#ifdef A\nint b;\n#endif\n", "1+1@0 4+1@4 7+1 ");
    CHECK_FOLDS("C", "int a = f(1,\n  2);\nint b;\n", "0+1 ");
    CHECK_FOLDS("C++", "class A {\n  void f() {\n    b();\n  }\n};\n", "0+3@0 1+1@1 ");
    CHECK_FOLDS("Python", "class A:\n    def f(self,\n          b):\n        if b:\n            c()\n        else:\n            d()\n\n\nx = [\n    1,\n]\n",
                "0+6@0 1+1 2+4@1 3+1 5+1 9+1 ");
    CHECK_FOLDS("JavaScript", "const f = () => {\n  g({\n    a: 1,\n  });\n};\n", "0+3@0 1+1 ");
    CHECK_FOLDS("Rust", "/// a\n/// b\nimpl A {\n  fn f() {\n    b();\n  }\n}\n", "2+3@2 3+1@3 ");
    CHECK_FOLDS("Lua", "function f()\n  if a then\n    b()\n  end\nend\n", "0+3@0 1+1 ");
    CHECK_FOLDS("Bash", "f() {\n  if a; then\n    b\n  fi\n}\n", "0+3@0 1+1 ");
    CHECK_FOLDS("JSON", "{\n  \"a\": [\n    1\n  ]\n}\n", "0+3 1+1 ");
    CHECK_FOLDS("YAML", "a:\n  b: 1\n  c:\n    - d\ne: 2\n", "0+3 2+1 ");
    CHECK_FOLDS("Markdown", "# A\ntext\n\n## B\nmore\n\n# C\n", "0+4@0 3+1@3 ");
    CHECK_FOLDS(NULL, "a\n  b\n\n    c\n  d\n\ne\n\tf\n", "0+4 1+2 6+1 ");
    CHECK_FOLDS(NULL, "", "");
    CHECK_FOLDS("C", "", "");
}

TEST(folds_stop_after_a_change) {
    Doc d = doc_new("int f(void) {\n  a();\n}\n");
    EdText t = text_of(&d);
    EdSyntax *s = edsyntax_new(edlang_by_name("C"));
    while (edsyntax_work(s, &t, 50)) {}
    EdFoldScan *sc = edsyntax_folds_new(s);
    edsyntax_reset(s);
    CHECK(edsyntax_folds_step(sc, s, &t, 0) == -1);
    edsyntax_folds_free(sc);
    CHECK(edsyntax_folds_new(s) == NULL);
    edsyntax_free(s);
    doc_free(&d);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);   /* the output before a crash is not lost */
    RUN(language_for_name);
    RUN(tokens_of_each_language);
    RUN(later_pattern_wins);
    RUN(spans_after_edit);
    RUN(large_text_in_parts);
    RUN(no_spans_above_the_limit);
    RUN(symbols);
    RUN(symbols_in_parts);
    RUN(folds);
    RUN(folds_stop_after_a_change);
    edsyntax_release_all();
    return TEST_EXIT();
}
