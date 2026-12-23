/* test-text: as it is */
/* The editor's third parties (cmake/editor.cmake): each tree-sitter grammar loads, each embedded query compiles,
 * a small source of each language parses without an error node, and each symbol query finds a name. PCRE2 matches
 * UTF-8 text with a Unicode class, refuses bad UTF-8, and has JIT off. No files: this test makes no fixture. */
#include "test.h"
#include "ed_queries.h"

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

#include <stdint.h>
#include <stdlib.h>

typedef struct Sample {
    const char *lang;
    const char *src;
    const char *name;   /* text of the first @name capture of the symbol query, or NULL when there is no query */
} Sample;

static const Sample samples[] = {
    {"c", "#include <stdio.h>\nstruct point { int x, y; };\nint main(void) { printf(\"%d\\n\", 1); return 0; }\n",
     "point"},
    {"cpp", "namespace n {\nclass Shape { public: virtual double area() const { return 0.0; } };\n}\n"
            "template <typename T> T twice(T v) { return v * 2; }\n", "Shape"},
    {"json", "{\"name\": [1, 2.5, true, null], \"nested\": {\"inner\": \"text\"}}\n", "name"},
    {"markdown", "# Title\n\nSome text with *emphasis*.\n\nSecond\n------\n\n- item\n- item\n\n```c\nint x;\n```\n",
     "Title"},
    {"markdown_inline", "Some *emphasis*, **strong**, `code` and [a link](https://example.com).", NULL},
    {"python", "import os\n\ndef run(x):\n    return os.path.join(x, \"a\")\n\nclass Thing:\n    pass\n", "run"},
    {"javascript", "function add(a, b) { return a + b; }\nconst view = () => <div className=\"a\">{add(1, 2)}</div>;\n",
     "add"},
    {"rust", "fn main() {\n    let x: i32 = 1;\n    println!(\"{}\", x);\n}\n", "main"},
    {"bash", "#!/bin/bash\ngreet() { echo \"hello $1\"; }\nfor i in 1 2; do greet \"$i\"; done\n", "greet"},
    {"yaml", "name: test\nlist:\n  - a\n  - b\nmap: {k: v}\n", "name"},
    {"lua", "local function inc(x)\n  return x + 1\nend\nprint(inc(1))\n", "inc"},
};

static TSQuery *compile(const EdGrammar *g, const unsigned char *src, size_t len, const char *what) {
    uint32_t off = 0;
    TSQueryError err = TSQueryErrorNone;
    TSQuery *q = ts_query_new(g->language(), (const char *)src, (uint32_t)len, &off, &err);
    if (!q) {
        size_t n = len - off < 60 ? len - off : 60;
        printf("  %s query of %s: error %d at byte %u: \"%.*s\"\n", what, g->name, (int)err, off, (int)n,
               (const char *)src + off);
    }
    return q;
}

/* The text of the first @name capture of `q` in the tree, in `out`. */
static bool first_name(TSQuery *q, TSNode root, const char *src, char *out, size_t cap) {
    TSQueryCursor *cur = ts_query_cursor_new();
    ts_query_cursor_exec(cur, q, root);
    TSQueryMatch m;
    uint32_t ci;
    bool found = false;
    while (!found && ts_query_cursor_next_capture(cur, &m, &ci)) {
        TSQueryCapture c = m.captures[ci];
        uint32_t len;
        const char *cname = ts_query_capture_name_for_id(q, c.index, &len);
        if (len == 4 && memcmp(cname, "name", 4) == 0) {
            uint32_t a = ts_node_start_byte(c.node), b = ts_node_end_byte(c.node);
            size_t n = b - a < cap - 1 ? b - a : cap - 1;
            memcpy(out, src + a, n);
            out[n] = 0;
            found = true;
        }
    }
    ts_query_cursor_delete(cur);
    return found;
}

TEST(grammars) {
    CHECK(ed_grammar_count == (int)(sizeof samples / sizeof samples[0]));
    CHECK(ed_grammar("none") == NULL);
    for (int i = 0; i < ed_grammar_count; i++) {
        const EdGrammar *g = &ed_grammars[i];
        CHECK(ed_grammar(g->name) == g);
        const TSLanguage *lang = g->language();
        CHECK(lang != NULL);
        uint32_t abi = ts_language_abi_version(lang);
        CHECK(abi >= TREE_SITTER_MIN_COMPATIBLE_LANGUAGE_VERSION && abi <= TREE_SITTER_LANGUAGE_VERSION);
        TSParser *p = ts_parser_new();
        CHECK(ts_parser_set_language(p, lang));
        ts_parser_delete(p);
    }
}

TEST(queries) {
    for (int i = 0; i < ed_grammar_count; i++) {
        const EdGrammar *g = &ed_grammars[i];
        CHECK(g->highlights != NULL && g->highlights_len > 0);
        CHECK(g->highlights[g->highlights_len] == 0);
        TSQuery *q = compile(g, g->highlights, g->highlights_len, "highlights");
        CHECK(q != NULL);
        if (q) CHECK(ts_query_capture_count(q) > 0);
        ts_query_delete(q);
        if (g->tags) {
            CHECK(g->tags[g->tags_len] == 0);
            q = compile(g, g->tags, g->tags_len, "tags");
            CHECK(q != NULL);
            ts_query_delete(q);
        }
    }
    /* C++ joins the C query and its own query, so it is longer than the C query */
    const EdGrammar *c = ed_grammar("c"), *cpp = ed_grammar("cpp");
    CHECK(c && cpp && cpp->highlights_len > c->highlights_len);
    CHECK(c && cpp && memcmp(cpp->highlights, c->highlights, c->highlights_len) == 0);
}

TEST(parse_samples) {
    for (int s = 0; s < (int)(sizeof samples / sizeof samples[0]); s++) {
        const Sample *sm = &samples[s];
        const EdGrammar *g = ed_grammar(sm->lang);
        CHECK(g != NULL);
        if (!g) continue;
        TSParser *p = ts_parser_new();
        ts_parser_set_language(p, g->language());
        TSTree *t = ts_parser_parse_string(p, NULL, sm->src, (uint32_t)strlen(sm->src));
        CHECK(t != NULL);
        if (!t) { ts_parser_delete(p); continue; }
        TSNode root = ts_tree_root_node(t);
        if (ts_node_has_error(root)) {
            char *tree = ts_node_string(root);
            printf("  %s: error node in %s\n", sm->lang, tree);
            free(tree);
        }
        CHECK(!ts_node_has_error(root));
        CHECK(ts_node_child_count(root) > 0);
        CHECK(!sm->name == !g->tags);
        if (sm->name && g->tags) {
            TSQuery *q = compile(g, g->tags, g->tags_len, "tags");
            char name[64] = "";
            bool found = q && first_name(q, root, sm->src, name, sizeof name);
            if (!found || !strstr(name, sm->name)) printf("  %s: first @name is \"%s\"\n", sm->lang, name);
            CHECK(found);
            CHECK(strstr(name, sm->name) != NULL);
            ts_query_delete(q);
        }
        ts_tree_delete(t);
        ts_parser_delete(p);
    }
}

static pcre2_code *pcre_compile(const char *pattern, uint32_t options) {
    int err;
    PCRE2_SIZE off;
    pcre2_code *re = pcre2_compile((PCRE2_SPTR)pattern, PCRE2_ZERO_TERMINATED, options, &err, &off, NULL);
    if (!re) {
        PCRE2_UCHAR msg[256];
        pcre2_get_error_message(err, msg, sizeof msg);
        printf("  pcre2_compile(\"%s\"): %s at %u\n", pattern, (const char *)msg, (unsigned)off);
    }
    return re;
}

TEST(pcre2) {
    uint32_t jit = 1, unicode = 0;
    CHECK(pcre2_config(PCRE2_CONFIG_JIT, &jit) == 0);
    CHECK(jit == 0);
    CHECK(pcre2_config(PCRE2_CONFIG_UNICODE, &unicode) == 0);
    CHECK(unicode == 1);

    /* \p{L}+ finds whole words in UTF-8 text: "Grüße" is 7 bytes, "Привет" is 12 bytes */
    const char *text = "12 Gr\xC3\xBC\xC3\x9F" "e, \xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82!";
    pcre2_code *re = pcre_compile("\\p{L}+", PCRE2_UTF);
    CHECK(re != NULL);
    if (re) {
        pcre2_match_data *md = pcre2_match_data_create_from_pattern(re, NULL);
        int rc = pcre2_match(re, (PCRE2_SPTR)text, strlen(text), 0, 0, md, NULL);
        PCRE2_SIZE *ov = pcre2_get_ovector_pointer(md);
        CHECK(rc == 1);
        CHECK(ov[0] == 3 && ov[1] == 10);
        rc = pcre2_match(re, (PCRE2_SPTR)text, strlen(text), ov[1], 0, md, NULL);
        CHECK(rc == 1);
        CHECK(ov[0] == 12 && ov[1] == 24);
        /* bad UTF-8 is refused, not read past */
        const char bad[] = "ab\xC3(";
        rc = pcre2_match(re, (PCRE2_SPTR)bad, sizeof bad - 1, 0, 0, md, NULL);
        CHECK(rc <= PCRE2_ERROR_UTF8_ERR1 && rc >= PCRE2_ERROR_UTF8_ERR21);
        pcre2_match_data_free(md);
        pcre2_code_free(re);
    }

    /* with PCRE2_UCP, \w and case folding know letters outside ASCII */
    re = pcre_compile("^\\w+$", PCRE2_UTF | PCRE2_UCP | PCRE2_CASELESS);
    CHECK(re != NULL);
    if (re) {
        pcre2_match_data *md = pcre2_match_data_create_from_pattern(re, NULL);
        const char *word = "\xC3\x84pfel";   /* "Äpfel" */
        CHECK(pcre2_match(re, (PCRE2_SPTR)word, strlen(word), 0, 0, md, NULL) == 1);
        pcre2_match_data_free(md);
        pcre2_code_free(re);
    }

    /* a group goes into the replacement */
    re = pcre_compile("(\\w+)@(\\w+)", PCRE2_UTF);
    CHECK(re != NULL);
    if (re) {
        PCRE2_UCHAR out[64];
        PCRE2_SIZE outlen = sizeof out;
        int rc = pcre2_substitute(re, (PCRE2_SPTR) "mail: ann@host", PCRE2_ZERO_TERMINATED, 0, 0, NULL, NULL,
                                  (PCRE2_SPTR) "$2/$1", PCRE2_ZERO_TERMINATED, out, &outlen);
        CHECK(rc == 1);
        CHECK(strcmp((const char *)out, "mail: host/ann") == 0);
        pcre2_code_free(re);
    }
}

int main(void) {
    RUN(grammars);
    RUN(queries);
    RUN(parse_samples);
    RUN(pcre2);
    return TEST_EXIT();
}
