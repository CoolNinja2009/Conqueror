/* edsyntax.c: languages, the budgeted tree-sitter parse, the span cache and the symbols (edsyntax.h). */
#include "../plat/plat_text.h"
#include "edsyntax.h"
#include "edsearch.h"
#include "ed_queries.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- languages ------------------------------------------------------------------------------------------------- */

struct EdLang {
    const char *name;
    const char *grammar;               /* the name in ed_grammars */
    const char *inline_grammar;        /* Markdown: the inline grammar */
    const char *exts;                  /* ".c.h." */
    const char *comment;
    const char *pairs;
};

static const EdLang langs[] = {
    { "C", "c", NULL, ".c.h.", "//", "()[]{}\"\"''" },
    { "C++", "cpp", NULL, ".cpp.cc.cxx.hpp.hh.hxx.", "//", "()[]{}\"\"''" },
    { "JSON", "json", NULL, ".json.", NULL, "[]{}\"\"" },
    { "Markdown", "markdown", "markdown_inline", ".md.markdown.", NULL, "()[]{}``" },
    { "Python", "python", NULL, ".py.pyw.", "#", "()[]{}\"\"''" },
    { "JavaScript", "javascript", NULL, ".js.mjs.cjs.jsx.", "//", "()[]{}\"\"''``" },
    { "Rust", "rust", NULL, ".rs.", "//", "()[]{}\"\"" },
    { "Bash", "bash", NULL, ".sh.bash.", "#", "()[]{}\"\"''" },
    { "YAML", "yaml", NULL, ".yml.yaml.", "#", "[]{}\"\"''" },
    { "Lua", "lua", NULL, ".lua.cqvis.", "--", "()[]{}\"\"''" },
};
#define LANG_COUNT ((int)(sizeof langs / sizeof langs[0]))

int edlang_count(void) { return LANG_COUNT; }
const EdLang *edlang_at(int i) { return i >= 0 && i < LANG_COUNT ? &langs[i] : NULL; }
const char *edlang_name(const EdLang *l) { return l ? l->name : "Plain text"; }
const char *edlang_comment(const EdLang *l) { return l ? l->comment : NULL; }
const char *edlang_pairs(const EdLang *l) { return l ? l->pairs : "()[]{}"; }

const EdLang *edlang_by_name(const char *name) {
    for (int i = 0; name && i < LANG_COUNT; i++)
        if (!strcmp(langs[i].name, name)) return &langs[i];
    return NULL;
}

/* The interpreter of a "#!" line: the base name of the program, or of the argument of "env". */
static const EdLang *by_shebang(const char *line) {
    if (!line || line[0] != '#' || line[1] != '!') return NULL;
    const char *p = line + 2;
    char word[32];
    for (int pass = 0; pass < 2; pass++) {
        while (*p == ' ' || *p == '\t') p++;
        const char *start = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
        const char *base = start;
        for (const char *q = start; q < p; q++) if (plat_is_sep(*q)) base = q + 1;
        size_t n = (size_t)(p - base);
        if (n >= sizeof word) return NULL;
        memcpy(word, base, n);
        word[n] = 0;
        if (pass == 0 && !strcmp(word, "env")) {
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '-') while (*p && *p != ' ' && *p != '\t') p++;   /* "env -S" */
            continue;
        }
        break;
    }
    if (!strcmp(word, "sh") || !strcmp(word, "bash") || !strcmp(word, "dash") || !strcmp(word, "ksh") ||
        !strcmp(word, "zsh"))
        return edlang_by_name("Bash");
    if (!strncmp(word, "python", 6)) return edlang_by_name("Python");
    if (!strcmp(word, "node")) return edlang_by_name("JavaScript");
    if (!strncmp(word, "lua", 3)) return edlang_by_name("Lua");
    return NULL;
}

const EdLang *edlang_for(const char *name, const char *first_line) {
    const char *dot = NULL;
    for (const char *p = name; p && *p; p++) {
        if (plat_is_sep(*p)) dot = NULL;
        else if (*p == '.') dot = p;
    }
    if (dot && strlen(dot) < 16) {
        char ext[20];
        size_t n = 0;
        for (const char *p = dot; *p; p++) ext[n++] = (char)tolower((unsigned char)*p);
        ext[n++] = '.';
        ext[n] = 0;
        for (int i = 0; i < LANG_COUNT; i++)
            if (strstr(langs[i].exts, ext)) return &langs[i];
    }
    return by_shebang(first_line);
}

/* ---- queries --------------------------------------------------------------------------------------------------- */

enum { PRED_TRUE, PRED_FALSE, PRED_EQ, PRED_MATCH, PRED_ANY_OF };

typedef struct Pred {
    uint8_t op;
    bool neg;
    uint32_t cap;                      /* the capture that the predicate tests */
    uint32_t cap2;                     /* PRED_EQ with a second capture; UINT32_MAX: compare with str */
    const char *str;
    uint32_t str_len;
    EdRegex *re;                       /* PRED_MATCH; NULL when the pattern does not compile (never true) */
    const TSQueryPredicateStep *list;  /* PRED_ANY_OF: the string steps */
    uint32_t list_n;
} Pred;

typedef struct Query {
    TSQuery *q;
    uint8_t *tok;                      /* for each capture id */
    bool *hidden;                      /* captures that give no colour ("_name") */
    Pred *preds;
    uint32_t *pat_first, *pat_count;   /* the predicates of each pattern */
    uint32_t name_cap;                 /* tags: the id of @name; UINT32_MAX when none */
} Query;

static bool starts(const char *s, uint32_t n, const char *prefix) {
    size_t k = strlen(prefix);
    return n >= k && !memcmp(s, prefix, k) && (n == k || s[k] == '.');
}

static uint8_t tok_for(const char *s, uint32_t n) {
    if (n && s[0] == '_') return ED_TOK_PLAIN;
    if (starts(s, n, "comment")) return ED_TOK_COMMENT;
    if (starts(s, n, "string.escape") || starts(s, n, "escape")) return ED_TOK_ESCAPE;
    if (starts(s, n, "string.special.key")) return ED_TOK_PROPERTY;
    if (starts(s, n, "string") || starts(s, n, "character")) return ED_TOK_STRING;
    if (starts(s, n, "number") || starts(s, n, "float")) return ED_TOK_NUMBER;
    if (starts(s, n, "boolean")) return ED_TOK_CONSTANT;
    if (starts(s, n, "keyword") || starts(s, n, "conditional") || starts(s, n, "repeat") ||
        starts(s, n, "include") || starts(s, n, "preproc") || starts(s, n, "exception") || starts(s, n, "storageclass"))
        return ED_TOK_KEYWORD;
    if (starts(s, n, "type") || starts(s, n, "constructor")) return ED_TOK_TYPE;
    if (starts(s, n, "function") || starts(s, n, "method")) return ED_TOK_FUNCTION;
    if (starts(s, n, "constant")) return ED_TOK_CONSTANT;
    if (starts(s, n, "property") || starts(s, n, "field")) return ED_TOK_PROPERTY;
    if (starts(s, n, "operator")) return ED_TOK_OPERATOR;
    if (starts(s, n, "punctuation") || starts(s, n, "delimiter")) return ED_TOK_PUNCTUATION;
    if (starts(s, n, "tag")) return ED_TOK_TAG;
    if (starts(s, n, "attribute")) return ED_TOK_ATTRIBUTE;
    if (starts(s, n, "variable.builtin")) return ED_TOK_VARIABLE_BUILTIN;
    if (starts(s, n, "markup.heading") || starts(s, n, "text.title")) return ED_TOK_HEADING;
    if (starts(s, n, "markup.italic") || starts(s, n, "text.emphasis")) return ED_TOK_EMPHASIS;
    if (starts(s, n, "markup.strong") || starts(s, n, "markup.bold") || starts(s, n, "text.strong"))
        return ED_TOK_STRONG;
    if (starts(s, n, "markup.link") || starts(s, n, "text.uri") || starts(s, n, "text.reference"))
        return ED_TOK_LINK;
    if (starts(s, n, "markup.raw") || starts(s, n, "text.literal")) return ED_TOK_RAW;
    return ED_TOK_PLAIN;
}

static void query_free(Query *qq) {
    if (!qq->q) return;
    uint32_t np = ts_query_pattern_count(qq->q);
    if (qq->pat_first)
        for (uint32_t p = 0; p < np; p++)
            for (uint32_t i = 0; i < qq->pat_count[p]; i++) edregex_free(qq->preds[qq->pat_first[p] + i].re);
    ts_query_delete(qq->q);
    free(qq->tok);
    free(qq->hidden);
    free(qq->preds);
    free(qq->pat_first);
    free(qq->pat_count);
    memset(qq, 0, sizeof *qq);
}

static bool pred_is(const char *s, uint32_t n, const char *name) { return strlen(name) == n && !memcmp(s, name, n); }

static bool query_init(Query *qq, const TSLanguage *lang, const unsigned char *src, size_t len, const char *what) {
    memset(qq, 0, sizeof *qq);
    qq->name_cap = UINT32_MAX;
    if (!src || !len) return false;
    uint32_t off = 0;
    TSQueryError e = TSQueryErrorNone;
    qq->q = ts_query_new(lang, (const char *)src, (uint32_t)len, &off, &e);
    if (!qq->q) {
        fprintf(stderr, "edsyntax: the %s query does not compile (error %d at byte %u); the text stays plain\n",
                what, (int)e, off);
        return false;
    }
    uint32_t nc = ts_query_capture_count(qq->q), np = ts_query_pattern_count(qq->q);
    qq->tok = calloc(nc ? nc : 1, 1);
    qq->hidden = calloc(nc ? nc : 1, sizeof(bool));
    qq->pat_first = calloc(np ? np : 1, sizeof(uint32_t));
    qq->pat_count = calloc(np ? np : 1, sizeof(uint32_t));
    if (!qq->tok || !qq->hidden || !qq->pat_first || !qq->pat_count) { query_free(qq); return false; }
    for (uint32_t i = 0; i < nc; i++) {
        uint32_t n;
        const char *name = ts_query_capture_name_for_id(qq->q, i, &n);
        qq->tok[i] = tok_for(name, n);
        qq->hidden[i] = n == 0 || name[0] == '_';
        if (pred_is(name, n, "name")) qq->name_cap = i;
    }
    /* The predicates: count them, then parse them. */
    uint32_t total = 0;
    for (uint32_t p = 0; p < np; p++) {
        uint32_t steps;
        const TSQueryPredicateStep *st = ts_query_predicates_for_pattern(qq->q, p, &steps);
        for (uint32_t i = 0; i < steps; i++) if (st[i].type == TSQueryPredicateStepTypeDone) total++;
    }
    qq->preds = calloc(total ? total : 1, sizeof(Pred));
    if (!qq->preds) { query_free(qq); return false; }
    uint32_t k = 0;
    for (uint32_t p = 0; p < np; p++) {
        uint32_t steps;
        const TSQueryPredicateStep *st = ts_query_predicates_for_pattern(qq->q, p, &steps);
        qq->pat_first[p] = k;
        uint32_t i = 0;
        while (i < steps) {
            uint32_t j = i;
            while (j < steps && st[j].type != TSQueryPredicateStepTypeDone) j++;
            /* st[i] is the name, st[i+1..j) the arguments */
            if (j > i && st[i].type == TSQueryPredicateStepTypeString) {
                uint32_t n;
                const char *name = ts_query_string_value_for_id(qq->q, st[i].value_id, &n);
                Pred pr = { .op = PRED_TRUE, .cap = UINT32_MAX, .cap2 = UINT32_MAX };
                uint32_t args = j - i - 1;
                const TSQueryPredicateStep *a = st + i + 1;
                bool neg = n > 4 && !memcmp(name, "not-", 4);
                const char *base = neg ? name + 4 : name;
                uint32_t bn = neg ? n - 4 : n;
                if (pred_is(name, n, "is?")) pr.op = PRED_FALSE;               /* "#is? local": no locals here */
                else if (pred_is(name, n, "is-not?")) pr.op = PRED_TRUE;
                else if (args >= 2 && a[0].type == TSQueryPredicateStepTypeCapture && pred_is(base, bn, "eq?")) {
                    pr.op = PRED_EQ;
                    pr.cap = a[0].value_id;
                    if (a[1].type == TSQueryPredicateStepTypeCapture) pr.cap2 = a[1].value_id;
                    else pr.str = ts_query_string_value_for_id(qq->q, a[1].value_id, &pr.str_len);
                } else if (args >= 2 && a[0].type == TSQueryPredicateStepTypeCapture &&
                           a[1].type == TSQueryPredicateStepTypeString && pred_is(base, bn, "match?")) {
                    pr.op = PRED_MATCH;
                    pr.cap = a[0].value_id;
                    uint32_t rn;
                    const char *rs = ts_query_string_value_for_id(qq->q, a[1].value_id, &rn);
                    char *pat = malloc(rn + 1);
                    if (pat) {
                        memcpy(pat, rs, rn);
                        pat[rn] = 0;
                        char err[128];
                        pr.re = edregex_compile(pat, ED_FIND_REGEX | ED_FIND_CASE | ED_FIND_ANY_LENGTH, err, (int)sizeof err);
                        if (!pr.re) fprintf(stderr, "edsyntax: %s: #match? \"%s\" does not compile: %s\n", what, pat, err);
                        free(pat);
                    }
                } else if (args >= 1 && a[0].type == TSQueryPredicateStepTypeCapture && pred_is(base, bn, "any-of?")) {
                    pr.op = PRED_ANY_OF;
                    pr.cap = a[0].value_id;
                    pr.list = a + 1;
                    pr.list_n = args - 1;
                }
                pr.neg = neg && pr.op != PRED_TRUE && pr.op != PRED_FALSE;
                /* Directives ("#set!", "#strip!", ...) and unknown predicates stay PRED_TRUE. */
                qq->preds[k++] = pr;
            }
            i = j + 1;
        }
        qq->pat_count[p] = k - qq->pat_first[p];
    }
    return true;
}

/* The queries of each grammar, compiled one time and shared. */
typedef struct LangQueries {
    bool tried;
    Query hl, tags, inline_hl;
} LangQueries;
static LangQueries shared[LANG_COUNT];

static LangQueries *queries_for(const EdLang *l) {
    LangQueries *lq = &shared[l - langs];
    if (lq->tried) return lq;
    lq->tried = true;
    const EdGrammar *g = ed_grammar(l->grammar);
    if (g) {
        char what[64];
        snprintf(what, sizeof what, "%s highlights", l->grammar);
        query_init(&lq->hl, g->language(), g->highlights, g->highlights_len, what);
        snprintf(what, sizeof what, "%s tags", l->grammar);
        query_init(&lq->tags, g->language(), g->tags, g->tags_len, what);
    }
    const EdGrammar *gi = l->inline_grammar ? ed_grammar(l->inline_grammar) : NULL;
    if (gi) query_init(&lq->inline_hl, gi->language(), gi->highlights, gi->highlights_len, "markdown_inline highlights");
    return lq;
}

void edsyntax_release_all(void) {
    for (int i = 0; i < LANG_COUNT; i++) {
        query_free(&shared[i].hl);
        query_free(&shared[i].tags);
        query_free(&shared[i].inline_hl);
        shared[i].tried = false;
    }
}

/* ---- the syntax object ----------------------------------------------------------------------------------------- */

#define CACHE_BLOCKS 8
#define MAX_EDITS 64
#define TEXT_CAP 256                   /* the longest capture text that a predicate reads */

typedef struct SpanBlock {
    int first;                         /* the first line; -1: empty */
    int lines;
    int *off;                          /* ED_SPAN_LINES + 1 offsets into spans */
    EdSpan *spans;
    uint64_t used;
} SpanBlock;

struct EdSyntax {
    const EdLang *lang;
    LangQueries *lq;
    TSParser *parser, *iparser;
    TSTree *tree, *itree;
    bool dirty;                        /* the text changed after the tree */
    bool idirty;                       /* the inline tree must be made again */
    bool iranges_set;                  /* the inline parse started with its ranges */
    bool too_large;
    int edits;
    uint64_t version;
    uint64_t deadline;
    SpanBlock cache[CACHE_BLOCKS];
    uint64_t clock;
};

static void cache_clear(EdSyntax *s) {
    for (int i = 0; i < CACHE_BLOCKS; i++) s->cache[i].first = -1;
}

EdSyntax *edsyntax_new(const EdLang *lang) {
    if (!lang) return NULL;
    const EdGrammar *g = ed_grammar(lang->grammar);
    if (!g) return NULL;
    EdSyntax *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->lang = lang;
    s->lq = queries_for(lang);
    s->parser = ts_parser_new();
    if (!s->parser || !ts_parser_set_language(s->parser, g->language())) { edsyntax_free(s); return NULL; }
    const EdGrammar *gi = lang->inline_grammar ? ed_grammar(lang->inline_grammar) : NULL;
    if (gi) {
        s->iparser = ts_parser_new();
        if (!s->iparser || !ts_parser_set_language(s->iparser, gi->language())) { edsyntax_free(s); return NULL; }
    }
    s->dirty = true;
    s->version = 1;
    cache_clear(s);
    return s;
}

void edsyntax_free(EdSyntax *s) {
    if (!s) return;
    if (s->tree) ts_tree_delete(s->tree);
    if (s->itree) ts_tree_delete(s->itree);
    if (s->parser) ts_parser_delete(s->parser);
    if (s->iparser) ts_parser_delete(s->iparser);
    for (int i = 0; i < CACHE_BLOCKS; i++) { free(s->cache[i].off); free(s->cache[i].spans); }
    free(s);
}

const EdLang *edsyntax_lang(const EdSyntax *s) { return s ? s->lang : NULL; }
uint64_t edsyntax_version(const EdSyntax *s) { return s ? s->version : 0; }
bool edsyntax_too_large(const EdSyntax *s) { return s && s->too_large; }

static void drop_trees(EdSyntax *s) {
    if (s->tree) ts_tree_delete(s->tree);
    if (s->itree) ts_tree_delete(s->itree);
    s->tree = s->itree = NULL;
    ts_parser_reset(s->parser);
    if (s->iparser) ts_parser_reset(s->iparser);
    s->iranges_set = false;
}

void edsyntax_reset(EdSyntax *s) {
    if (!s) return;
    drop_trees(s);
    s->dirty = true;
    s->idirty = false;
    s->edits = 0;
    cache_clear(s);
    s->version++;
}

void edsyntax_edit(EdSyntax *s, const EdText *t, int start_line, int start_col, int old_end_line, int old_end_col,
                   int new_end_line, int new_end_col, size_t old_bytes, size_t new_bytes) {
    if (!s) return;
    s->dirty = true;
    s->idirty = false;
    s->iranges_set = false;
    cache_clear(s);
    s->version++;
    /* A parse in progress read the text before this change: start it again. */
    ts_parser_reset(s->parser);
    if (s->iparser) ts_parser_reset(s->iparser);
    if (++s->edits > MAX_EDITS || (!s->tree && !s->itree)) {
        if (s->edits > MAX_EDITS) drop_trees(s);
        return;
    }
    size_t start = 0;
    int n = t->count(t->user);
    for (int i = 0; i < start_line && i < n; i++) {
        int len = 0;
        t->line(t->user, i, &len);
        start += (size_t)len + 1;
    }
    start += (size_t)start_col;
    if (start + old_bytes > UINT32_MAX || start + new_bytes > UINT32_MAX) { drop_trees(s); return; }
    TSInputEdit e = {
        .start_byte = (uint32_t)start,
        .old_end_byte = (uint32_t)(start + old_bytes),
        .new_end_byte = (uint32_t)(start + new_bytes),
        .start_point = { (uint32_t)start_line, (uint32_t)start_col },
        .old_end_point = { (uint32_t)old_end_line, (uint32_t)old_end_col },
        .new_end_point = { (uint32_t)new_end_line, (uint32_t)new_end_col },
    };
    if (s->tree) ts_tree_edit(s->tree, &e);
    if (s->itree) ts_tree_edit(s->itree, &e);
}

/* TSInput: the rest of the line at the point, then "\n". */
static const char *read_text(void *payload, uint32_t byte, TSPoint p, uint32_t *bytes_read) {
    (void)byte;
    const EdText *t = payload;
    int n = t->count(t->user);
    if ((int64_t)p.row >= n) { *bytes_read = 0; return ""; }
    int len = 0;
    const char *s = t->line(t->user, (int)p.row, &len);
    if ((int64_t)p.column < len) { *bytes_read = (uint32_t)len - p.column; return s + p.column; }
    if ((int64_t)p.row + 1 < n) { *bytes_read = 1; return "\n"; }
    *bytes_read = 0;
    return "";
}

static bool progress(TSParseState *st) {
    EdSyntax *s = st->payload;
    return plat_perf_counter() > s->deadline;
}

static size_t text_size(const EdText *t) {
    int n = t->count(t->user);
    size_t size = n > 0 ? (size_t)n - 1 : 0;
    for (int i = 0; i < n && size <= ED_SYNTAX_MAX; i++) {
        int len = 0;
        t->line(t->user, i, &len);
        size += (size_t)len;
    }
    return size;
}

/* The ranges of the inline nodes of the Markdown block tree. */
static TSRange *inline_ranges(TSTree *tree, uint32_t *count) {
    *count = 0;
    uint32_t cap = 64;
    TSRange *r = malloc(cap * sizeof *r);
    if (!r) return NULL;
    TSTreeCursor c = ts_tree_cursor_new(ts_tree_root_node(tree));
    bool more = true;
    while (more) {
        TSNode n = ts_tree_cursor_current_node(&c);
        const char *type = ts_node_type(n);
        bool is_inline = !strcmp(type, "inline") || !strcmp(type, "pipe_table_cell");
        if (is_inline) {
            if (*count == cap) {
                TSRange *nr = realloc(r, (cap *= 2) * sizeof *r);
                if (!nr) break;
                r = nr;
            }
            TSRange x = { ts_node_start_point(n), ts_node_end_point(n), ts_node_start_byte(n), ts_node_end_byte(n) };
            if (!*count || r[*count - 1].end_byte <= x.start_byte) r[(*count)++] = x;
        }
        if (!is_inline && ts_tree_cursor_goto_first_child(&c)) continue;
        while (!ts_tree_cursor_goto_next_sibling(&c)) {
            if (!ts_tree_cursor_goto_parent(&c)) { more = false; break; }
        }
    }
    ts_tree_cursor_delete(&c);
    return r;
}

bool edsyntax_work(EdSyntax *s, const EdText *t, double budget_ms) {
    if (!s) return false;
    if (text_size(t) > ED_SYNTAX_MAX) {
        if (!s->too_large) {
            drop_trees(s);
            s->too_large = true;
            cache_clear(s);
            s->version++;
        }
        s->dirty = true;
        return false;
    }
    if (s->too_large) { s->too_large = false; s->dirty = true; s->version++; }
    if (!s->dirty && !s->idirty) return false;
    s->deadline = plat_perf_counter() + (uint64_t)(budget_ms * (double)plat_perf_frequency() / 1000.0);
    TSInput in = { .payload = (void *)t, .read = read_text, .encoding = TSInputEncodingUTF8 };
    TSParseOptions opt = { .payload = s, .progress_callback = progress };
    if (s->dirty) {
        TSTree *nt = ts_parser_parse_with_options(s->parser, s->tree, in, opt);
        if (!nt) return true;
        if (s->tree) ts_tree_delete(s->tree);
        s->tree = nt;
        s->dirty = false;
        s->edits = 0;
        cache_clear(s);
        s->version++;
        if (s->iparser) { s->idirty = true; s->iranges_set = false; ts_parser_reset(s->iparser); }
        if (plat_perf_counter() > s->deadline && s->idirty) return true;
    }
    if (s->idirty) {
        if (!s->iranges_set) {
            uint32_t n = 0;
            TSRange *r = inline_ranges(s->tree, &n);
            bool ok = r && n && ts_parser_set_included_ranges(s->iparser, r, n);
            free(r);
            if (!ok) {   /* no inline text */
                if (s->itree) ts_tree_delete(s->itree);
                s->itree = NULL;
                s->idirty = false;
                cache_clear(s);
                s->version++;
                return false;
            }
            s->iranges_set = true;
        }
        TSTree *it = ts_parser_parse_with_options(s->iparser, NULL, in, opt);
        if (!it) return true;
        if (s->itree) ts_tree_delete(s->itree);
        s->itree = it;
        s->idirty = false;
        s->iranges_set = false;
        cache_clear(s);
        s->version++;
    }
    return false;
}

/* ---- predicates and node text ---------------------------------------------------------------------------------- */

/* The text of a node (lines joined with "\n"), at most cap - 1 bytes. *cut: the node is longer. */
static int node_text(const EdText *t, TSNode n, char *out, int cap, bool *cut) {
    TSPoint a = ts_node_start_point(n), b = ts_node_end_point(n);
    int count = t->count(t->user), k = 0;
    *cut = false;
    for (uint32_t row = a.row; row <= b.row && (int64_t)row < count; row++) {
        int len = 0;
        const char *s = t->line(t->user, (int)row, &len);
        int c0 = row == a.row ? (int)a.column : 0;
        int c1 = row == b.row ? (int)b.column : len;
        if (c1 > len) c1 = len;
        if (c0 > c1) c0 = c1;
        if (row != a.row) { if (k + 1 >= cap) { *cut = true; break; } out[k++] = '\n'; }
        int m = c1 - c0;
        if (k + m >= cap) { m = cap - 1 - k; *cut = true; }
        memcpy(out + k, s + c0, (size_t)m);
        k += m;
        if (*cut) break;
    }
    out[k] = 0;
    return k;
}

static bool pred_one(const Query *qq, const Pred *p, const TSQueryMatch *m, const EdText *t) {
    if (p->op == PRED_TRUE) return true;
    if (p->op == PRED_FALSE) return false;
    char a[TEXT_CAP], b[TEXT_CAP];
    for (uint16_t i = 0; i < m->capture_count; i++) {
        if (m->captures[i].index != p->cap) continue;
        bool cut = false;
        int an = node_text(t, m->captures[i].node, a, TEXT_CAP, &cut);
        bool r = false;
        if (p->op == PRED_EQ) {
            if (p->cap2 != UINT32_MAX) {
                for (uint16_t j = 0; j < m->capture_count; j++) {
                    if (m->captures[j].index != p->cap2) continue;
                    bool cut2 = false;
                    int bn = node_text(t, m->captures[j].node, b, TEXT_CAP, &cut2);
                    r = !cut && !cut2 && an == bn && !memcmp(a, b, (size_t)an);
                    break;
                }
            } else {
                r = !cut && (uint32_t)an == p->str_len && !memcmp(a, p->str, (size_t)an);
            }
        } else if (p->op == PRED_MATCH) {
            int ms, me;
            r = p->re && edregex_match(p->re, a, an, 0, &ms, &me);
            edregex_clear_stopped(p->re);
        } else if (p->op == PRED_ANY_OF) {
            for (uint32_t j = 0; !r && j < p->list_n; j++) {
                uint32_t sn;
                const char *sv = ts_query_string_value_for_id(qq->q, p->list[j].value_id, &sn);
                r = !cut && (uint32_t)an == sn && !memcmp(a, sv, sn);
            }
        }
        if (p->neg) r = !r;
        if (!r) return false;          /* each node of the capture must pass */
    }
    return true;
}

static bool preds_ok(const Query *qq, const TSQueryMatch *m, const EdText *t) {
    uint32_t first = qq->pat_first[m->pattern_index], n = qq->pat_count[m->pattern_index];
    for (uint32_t i = 0; i < n; i++)
        if (!pred_one(qq, &qq->preds[first + i], m, t)) return false;
    return true;
}

/* ---- spans ----------------------------------------------------------------------------------------------------- */

typedef struct Cap {
    TSPoint a, b;
    uint32_t start, end;
    const void *id;
    uint32_t pattern;
    uint8_t tok;
} Cap;

static int cap_order(const void *x, const void *y) {
    const Cap *p = x, *q = y;
    if (p->start != q->start) return p->start < q->start ? -1 : 1;
    if (p->end != q->end) return p->end > q->end ? -1 : 1;          /* the outer node first */
    if (p->id != q->id) return (uintptr_t)p->id < (uintptr_t)q->id ? -1 : 1;
    if (p->pattern != q->pattern) return p->pattern < q->pattern ? -1 : 1;
    return 0;
}

typedef struct Paint {
    const EdText *t;
    int first, lines;
    int *line_len;
    uint8_t **tok;                     /* a token for each byte of each line */
} Paint;

/* Runs one highlight query over the rows of the block and paints its captures. */
static void paint_layer(Paint *pt, const Query *qq, TSTree *tree) {
    if (!qq->q || !tree) return;
    TSQueryCursor *cur = ts_query_cursor_new();
    if (!cur) return;
    ts_query_cursor_set_match_limit(cur, 256);
    TSPoint a = { (uint32_t)pt->first, 0 }, b = { (uint32_t)(pt->first + pt->lines), 0 };
    ts_query_cursor_set_point_range(cur, a, b);
    ts_query_cursor_exec(cur, qq->q, ts_tree_root_node(tree));
    Cap *caps = NULL;
    size_t n = 0, cap = 0;
    TSQueryMatch m;
    while (ts_query_cursor_next_match(cur, &m)) {
        if (!preds_ok(qq, &m, pt->t)) continue;
        for (uint16_t i = 0; i < m.capture_count; i++) {
            const TSQueryCapture *c = &m.captures[i];
            if (qq->hidden[c->index]) continue;
            if (n == cap) {
                size_t ncap = cap ? cap * 2 : 256;
                Cap *nc = realloc(caps, ncap * sizeof *nc);
                if (!nc) break;
                caps = nc;
                cap = ncap;
            }
            Cap *x = &caps[n++];
            x->a = ts_node_start_point(c->node);
            x->b = ts_node_end_point(c->node);
            x->start = ts_node_start_byte(c->node);
            x->end = ts_node_end_byte(c->node);
            x->id = c->node.id;
            x->pattern = m.pattern_index;
            x->tok = qq->tok[c->index];
        }
    }
    ts_query_cursor_delete(cur);
    if (!n) { free(caps); return; }
    qsort(caps, n, sizeof *caps, cap_order);
    for (size_t i = 0; i < n; i++) {
        /* For one node, the later pattern wins: skip this capture when the next one is the same node. */
        if (i + 1 < n && caps[i + 1].id == caps[i].id && caps[i + 1].start == caps[i].start &&
            caps[i + 1].end == caps[i].end)
            continue;
        const Cap *x = &caps[i];
        if (x->tok == ED_TOK_PLAIN) continue;
        int r0 = (int)x->a.row > pt->first ? (int)x->a.row : pt->first;
        int r1 = (int)x->b.row < pt->first + pt->lines - 1 ? (int)x->b.row : pt->first + pt->lines - 1;
        for (int row = r0; row <= r1; row++) {
            int len = pt->line_len[row - pt->first];
            int c0 = row == (int)x->a.row ? (int)x->a.column : 0;
            int c1 = row == (int)x->b.row ? (int)x->b.column : len;
            if (c1 > len) c1 = len;
            if (c0 < c1) memset(pt->tok[row - pt->first] + c0, x->tok, (size_t)(c1 - c0));
        }
    }
    free(caps);
}

static SpanBlock *fill_block(EdSyntax *s, const EdText *t, int first) {
    SpanBlock *blk = &s->cache[0];
    for (int i = 0; i < CACHE_BLOCKS; i++) {
        if (s->cache[i].first < 0) { blk = &s->cache[i]; break; }
        if (s->cache[i].used < blk->used) blk = &s->cache[i];
    }
    blk->first = -1;
    int count = t->count(t->user);
    int lines = count - first < ED_SPAN_LINES ? count - first : ED_SPAN_LINES;
    if (lines <= 0) return NULL;
    if (!blk->off && !(blk->off = malloc((ED_SPAN_LINES + 1) * sizeof(int)))) return NULL;
    Paint pt = { .t = t, .first = first, .lines = lines };
    int line_len[ED_SPAN_LINES];
    uint8_t *tok[ED_SPAN_LINES];
    size_t total = 0;
    for (int i = 0; i < lines; i++) {
        t->line(t->user, first + i, &line_len[i]);
        total += (size_t)line_len[i];
    }
    uint8_t *area = calloc(total ? total : 1, 1);
    if (!area) return NULL;
    size_t at = 0;
    for (int i = 0; i < lines; i++) { tok[i] = area + at; at += (size_t)line_len[i]; }
    pt.line_len = line_len;
    pt.tok = tok;
    paint_layer(&pt, &s->lq->hl, s->tree);
    if (s->itree) paint_layer(&pt, &s->lq->inline_hl, s->itree);
    /* Runs of one token become spans. */
    size_t spans = 0;
    for (size_t i = 0; i < total; i++)
        if (area[i] && (i == 0 || area[i - 1] != area[i])) spans++;
    spans += (size_t)lines;   /* a run can continue across the end of a line */
    EdSpan *out = realloc(blk->spans, spans * sizeof *out);
    if (!out) { free(area); return NULL; }
    blk->spans = out;
    int k = 0;
    for (int i = 0; i < lines; i++) {
        blk->off[i] = k;
        for (int c = 0; c < line_len[i];) {
            uint8_t v = tok[i][c];
            int e = c + 1;
            while (e < line_len[i] && tok[i][e] == v) e++;
            if (v) out[k++] = (EdSpan){ c, e, v };
            c = e;
        }
    }
    blk->off[lines] = k;
    free(area);
    blk->first = first;
    blk->lines = lines;
    blk->used = ++s->clock;
    return blk;
}

bool edsyntax_known(const EdSyntax *s) { return s && !s->too_large && s->tree; }

int edsyntax_spans(EdSyntax *s, const EdText *t, int line, EdSpan *out, int cap) {
    if (!s || s->too_large || !s->tree || line < 0 || !s->lq->hl.q) return 0;
    int first = line - line % ED_SPAN_LINES;
    SpanBlock *blk = NULL;
    for (int i = 0; i < CACHE_BLOCKS; i++)
        if (s->cache[i].first == first) { blk = &s->cache[i]; break; }
    if (!blk) blk = fill_block(s, t, first);
    if (!blk || line - first >= blk->lines) return 0;
    blk->used = ++s->clock;
    int a = blk->off[line - first], b = blk->off[line - first + 1];
    int n = b - a < cap ? b - a : cap;
    if (n > 0) memcpy(out, blk->spans + a, (size_t)n * sizeof *out);
    return n > 0 ? n : 0;
}

/* ---- symbols --------------------------------------------------------------------------------------------------- */

static int sym_order(const void *x, const void *y) {
    const EdSymbol *a = x, *b = y;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    if (a->col != b->col) return a->col < b->col ? -1 : 1;
    return strcmp(a->name, b->name);
}

struct EdSymbolScan {
    const EdSyntax *s;                 /* only to compare: the scan never reads it */
    uint64_t version;                  /* the version of s at the start */
    const Query *qq;
    TSTree *tree;                      /* a copy: an edit of s does not change it */
    TSQueryCursor *cur;
    bool done;
};

EdSymbolScan *edsyntax_scan_new(EdSyntax *s) {
    if (!s || s->too_large || !s->tree) return NULL;
    const Query *qq = &s->lq->tags;
    if (!qq->q || qq->name_cap == UINT32_MAX) return NULL;
    EdSymbolScan *sc = calloc(1, sizeof *sc);
    if (!sc) return NULL;
    sc->s = s;
    sc->version = s->version;
    sc->qq = qq;
    sc->tree = ts_tree_copy(s->tree);
    sc->cur = ts_query_cursor_new();
    if (!sc->tree || !sc->cur) { edsyntax_scan_free(sc); return NULL; }
    ts_query_cursor_set_match_limit(sc->cur, 256);
    ts_query_cursor_exec(sc->cur, qq->q, ts_tree_root_node(sc->tree));
    return sc;
}

void edsyntax_scan_free(EdSymbolScan *sc) {
    if (!sc) return;
    if (sc->cur) ts_query_cursor_delete(sc->cur);
    if (sc->tree) ts_tree_delete(sc->tree);
    free(sc);
}

/* Puts the symbol of one match in *sym. False: the match gives no symbol. */
static bool sym_of(const Query *qq, const TSQueryMatch *m, const EdText *t, EdSymbol *sym) {
    const char *kind = NULL;
    uint32_t kind_len = 0;
    TSNode name = { 0 };
    bool have_name = false;
    for (uint16_t i = 0; i < m->capture_count; i++) {
        uint32_t len;
        const char *cn = ts_query_capture_name_for_id(qq->q, m->captures[i].index, &len);
        if (m->captures[i].index == qq->name_cap && !have_name) { name = m->captures[i].node; have_name = true; }
        else if (len > 11 && !memcmp(cn, "definition.", 11)) { kind = cn + 11; kind_len = len - 11; }
    }
    if (!have_name || !kind || !preds_ok(qq, m, t)) return false;
    char text[TEXT_CAP];
    bool cut;
    int tl = node_text(t, name, text, TEXT_CAP, &cut);
    int a = 0;
    while (a < tl && (text[a] == ' ' || text[a] == '\t')) a++;
    int e = a;
    while (e < tl && text[e] != '\n') e++;
    while (e > a && (text[e - 1] == ' ' || text[e - 1] == '\t' || text[e - 1] == '\r')) e--;
    if (e == a) return false;
    if (e - a > (int)sizeof sym->name - 1) {
        e = a + (int)sizeof sym->name - 1;
        while (e > a && ((unsigned char)text[e] & 0xC0) == 0x80) e--;   /* keep whole characters */
    }
    memcpy(sym->name, text + a, (size_t)(e - a));
    sym->name[e - a] = 0;
    uint32_t kl = kind_len < sizeof sym->kind - 1 ? kind_len : (uint32_t)sizeof sym->kind - 1;
    memcpy(sym->kind, kind, kl);
    sym->kind[kl] = 0;
    TSPoint p = ts_node_start_point(name);
    sym->line = (int)p.row;
    sym->col = (int)p.column + a;
    return true;
}

int edsyntax_scan_step(EdSymbolScan *sc, const EdSyntax *s, const EdText *t, EdSymbol *out, int cap, int *count,
                       double budget_ms) {
    if (!sc || !count) return 0;
    if (sc->done) return 0;
    if (s != sc->s || !s || s->version != sc->version) return -1;
    uint64_t deadline = budget_ms > 0 ? plat_perf_counter() + (uint64_t)(budget_ms * (double)plat_perf_frequency() / 1000.0)
                                      : UINT64_MAX;
    int n = *count;
    TSQueryMatch m;
    bool more = true;
    while (n < cap) {
        if (!ts_query_cursor_next_match(sc->cur, &m)) { more = false; break; }
        if (sym_of(sc->qq, &m, t, &out[n])) n++;
        if (plat_perf_counter() >= deadline) break;
    }
    if (n >= cap) more = false;
    *count = n;
    if (more) return 1;
    sc->done = true;
    qsort(out, (size_t)n, sizeof *out, sym_order);
    /* Remove the same symbol found by two patterns. */
    int k = 0;
    for (int i = 0; i < n; i++)
        if (!k || sym_order(&out[k - 1], &out[i]) != 0) out[k++] = out[i];
    *count = k;
    return 0;
}

/* ---- folds ------------------------------------------------------------------------------------------------------- */

#define FOLD_DEEP 256

struct EdFoldScan {
    const EdSyntax *s;
    uint64_t version;
    TSTree *tree;
    TSTreeCursor cur;
    bool have_cur, done;
    int depth;                         /* of the cursor: 0 is the root */
    struct { const char *type; int row; } up[FOLD_DEEP];
    EdFold *v;
    int n, cap;
};

EdFoldScan *edsyntax_folds_new(EdSyntax *s) {
    if (!s || s->too_large || !s->tree) return NULL;
    EdFoldScan *sc = calloc(1, sizeof *sc);
    if (!sc) return NULL;
    sc->s = s;
    sc->version = s->version;
    sc->tree = ts_tree_copy(s->tree);
    if (!sc->tree) { free(sc); return NULL; }
    sc->cur = ts_tree_cursor_new(ts_tree_root_node(sc->tree));
    sc->have_cur = true;
    return sc;
}

void edsyntax_folds_free(EdFoldScan *sc) {
    if (!sc) return;
    if (sc->have_cur) ts_tree_cursor_delete(&sc->cur);
    ts_tree_delete(sc->tree);
    free(sc->v);
    free(sc);
}

static bool word_in(const char *list, const char *w) {      /* list: "|a|b|" */
    size_t n = strlen(w);
    for (const char *p = list; (p = strstr(p, w)) != NULL; p++) if (p > list && p[-1] == '|' && p[n] == '|') return true;
    return false;
}

static bool scope_type(const char *t) {
    static const char *const part[] = { "function_def", "function_decl", "function_item", "method_def", "method_decl", "class_spec", "class_def",
                                        "class_decl", "struct_spec", "struct_item", "impl_item", "namespace_def", "trait_item", "interface_decl",
                                        "enum_spec", "enum_item", "enum_decl", "union_spec", "mod_item", "arrow_function", "generator_function",
                                        "function_expression", "lambda_expression" };
    if (!strcmp(t, "function_declarator")) return false;
    for (int i = 0; i < (int)(sizeof part / sizeof part[0]); i++) if (!strncmp(t, part[i], strlen(part[i]))) return true;
    return false;
}

/* Before col, the line has only spaces and closing brackets. */
static bool leads(const EdText *t, int row, int col) {
    int n = 0;
    const char *s = row < t->count(t->user) ? t->line(t->user, row, &n) : NULL;
    if (!s || col > n) return false;
    for (int i = 0; i < col; i++) if (!strchr(" \t)]}", s[i])) return false;
    return true;
}
static bool blank_line(const EdText *t, int row) {
    int n;
    const char *s = t->line(t->user, row, &n);
    for (int i = 0; i < n; i++) if (s[i] != ' ' && s[i] != '\t' && s[i] != '\r') return false;
    return true;
}

static void fold_add(EdFoldScan *sc, int line, int last, int head) {
    if (last <= line || line < 0) return;
    if (sc->n == sc->cap) {
        int cap = sc->cap ? sc->cap * 2 : 128;
        EdFold *v = realloc(sc->v, sizeof *v * (size_t)cap);
        if (!v) return;
        sc->v = v;
        sc->cap = cap;
    }
    sc->v[sc->n++] = (EdFold){ line, last - line, head };
}

static void fold_node(EdFoldScan *sc, const EdText *t, TSNode n, const char *type) {
    int a = (int)ts_node_start_point(n).row;
    TSPoint end = ts_node_end_point(n);
    int b = (int)end.row - (end.column == 0), all = t->count(t->user);
    if (b >= all) b = all - 1;
    bool body = !strcmp(type, "block");             /* of Python: its first line can be its last */
    if ((b <= a && !body) || sc->depth == 0) return;
    const char *up = sc->depth <= FOLD_DEEP ? sc->up[sc->depth - 1].type : "";
    int up_row = sc->depth <= FOLD_DEEP ? sc->up[sc->depth - 1].row : a;
    uint32_t kids = ts_node_child_count(n);
    if (word_in("|comment|block_comment|line_comment|section|block_mapping_pair|block_sequence_item|", type)) {
        while (b > a && blank_line(t, b)) b--;
        fold_add(sc, a, b, !strcmp(type, "section") ? a : -1);
        return;
    }
    if (!kids) return;
    TSNode last = ts_node_child(n, kids - 1);
    if (body && strcmp(ts_node_type(last), "}") != 0) {      /* Python: the lines after the colon */
        TSNode before = ts_node_prev_sibling(n);
        int from = ts_node_is_null(before) ? up_row : (int)ts_node_end_point(before).row;
        while (b > from && blank_line(t, b)) b--;
        fold_add(sc, from, b, scope_type(up) ? up_row : -1);
        return;
    }
    const char *lt = ts_node_type(last);
    if (!word_in("|}|)|]|end|done|fi|esac|#endif|jsx_closing_element|fenced_code_block_delimiter|", lt)) return;
    TSPoint close = ts_node_start_point(last);
    if (leads(t, (int)close.row, (int)close.column)) b = (int)close.row - 1;    /* the closing line stays */
    int head = scope_type(type) ? a : lt[0] == '}' && scope_type(up) ? up_row : -1;
    fold_add(sc, a, b, head);
}

static int fold_order(const void *x, const void *y) {
    const EdFold *a = x, *b = y;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    if (a->count != b->count) return a->count > b->count ? -1 : 1;
    return (b->head >= 0) - (a->head >= 0);
}

int edsyntax_folds_step(EdFoldScan *sc, const EdSyntax *s, const EdText *t, double budget_ms) {
    if (!sc || sc->done) return 0;
    if (s != sc->s || !s || s->version != sc->version) return -1;
    uint64_t deadline = budget_ms > 0 ? plat_perf_counter() + (uint64_t)(budget_ms * (double)plat_perf_frequency() / 1000.0)
                                      : UINT64_MAX;
    for (int k = 0;; k++) {
        if (k && k % 128 == 0 && plat_perf_counter() >= deadline) return 1;
        TSNode n = ts_tree_cursor_current_node(&sc->cur);
        const char *type = ts_node_type(n);
        bool more_rows = ts_node_end_point(n).row > ts_node_start_point(n).row;
        if (more_rows || !strcmp(type, "block")) fold_node(sc, t, n, type);
        if (more_rows) {               /* a node in one line has no folds below it */
            if (sc->depth < FOLD_DEEP) {
                sc->up[sc->depth].type = type;
                sc->up[sc->depth].row = (int)ts_node_start_point(n).row;
            }
            if (ts_tree_cursor_goto_first_child(&sc->cur)) { sc->depth++; continue; }
        }
        while (!ts_tree_cursor_goto_next_sibling(&sc->cur)) {
            if (!ts_tree_cursor_goto_parent(&sc->cur)) { sc->done = true; break; }
            sc->depth--;
        }
        if (sc->done) break;
    }
    if (sc->n) qsort(sc->v, (size_t)sc->n, sizeof *sc->v, fold_order);
    int k = 0;
    for (int i = 0; i < sc->n; i++) {
        if (!k || sc->v[k - 1].line != sc->v[i].line) sc->v[k++] = sc->v[i];
        else if (sc->v[k - 1].head < 0) sc->v[k - 1].head = sc->v[i].head;
    }
    sc->n = k;
    return 0;
}

const EdFold *edsyntax_folds(const EdFoldScan *sc, int *count) {
    *count = sc && sc->done ? sc->n : 0;
    return sc ? sc->v : NULL;
}

int edsyntax_indent_folds(const EdText *t, int tab, EdFold *out, int cap) {
    struct { int at, line; } st[128];  /* the lines that are open, with their indent */
    int n = 0, k = 0, last = 0, all = t->count(t->user);
    if (tab < 1) tab = 4;
    for (int i = 0; i <= all; i++) {
        int len = 0, w = -1, c = 0;
        if (i < all) {
            const char *s = t->line(t->user, i, &len);
            w = 0;
            while (c < len && (s[c] == ' ' || s[c] == '\t')) { w = s[c] == '\t' ? (w / tab + 1) * tab : w + 1; c++; }
            if (c == len || s[c] == '\r') continue;     /* an empty line belongs to the lines around it */
        }
        while (k && st[k - 1].at >= w) {
            k--;
            if (last > st[k].line && n < cap) out[n++] = (EdFold){ st[k].line, last - st[k].line, -1 };
        }
        if (i < all && k < (int)(sizeof st / sizeof st[0])) { st[k].at = w; st[k++].line = i; }
        last = i;
    }
    if (n) qsort(out, (size_t)n, sizeof *out, fold_order);
    return n;
}

int edsyntax_symbols(EdSyntax *s, const EdText *t, EdSymbol *out, int cap) {
    if (cap <= 0) return 0;
    EdSymbolScan *sc = edsyntax_scan_new(s);
    if (!sc) return 0;
    int n = 0;
    edsyntax_scan_step(sc, s, t, out, cap, &n, 0);
    edsyntax_scan_free(sc);
    return n;
}
