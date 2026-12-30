/* test_edlsp.c: the client for language servers (src/ed/edlsp.c, src/ed/edlsp_read.c), with the made-up server tests/lsp_stub.c. */
#include "test.h"
#include "../src/ed/edlsp.h"
#include "../src/plat/plat_proc.h"
#include "../src/plat/plat_time.h"
#include "../src/util.h"

/* ---- pure parts ---- */

static JsonNode *J(const char *s) {
    char t[8192];
    int n = 0;
    for (; *s; s++) t[n++] = *s == '\'' ? '"' : *s;
    return json_parse(t, (size_t)n);
}

TEST(server_table) {
    char id[32];
    CHECK(!strcmp(edlsp_server_for("a.GO", id, 32)->name, "gopls") && !strcmp(id, "go"));
    CHECK(!strcmp(edlsp_server_for("x.y.tsx", id, 32)->name, "typescript-language-server") && !strcmp(id, "typescriptreact"));
    CHECK(!strcmp(edlsp_server_for("a.c", id, 32)->name, "clangd") && !strcmp(id, "c"));
    CHECK(!strcmp(edlsp_server_for("a.cc", id, 32)->name, "clangd") && !strcmp(id, "cpp"));
    CHECK(!edlsp_server_for("a.txt", id, 32) && !edlsp_server_for("Makefile", id, 32) && !edlsp_server_for("a.", id, 32));
}

TEST(places) {
    const char *s = "a\xC3\xA9\xF0\x9F\x98\x80z";   /* a, e with an accent (2 bytes), an emoji (4 bytes, 2 units), z */
    int n = (int)strlen(s);
    CHECK(edlsp_units(s, n, 7, false) == 4 && edlsp_units(s, n, 3, false) == 2 && edlsp_units(s, n, 99, false) == 5);
    CHECK(edlsp_bytes(s, n, 4, false) == 7 && edlsp_bytes(s, n, 2, false) == 3 && edlsp_bytes(s, n, 99, false) == n);
    CHECK(edlsp_units(s, n, 7, true) == 7 && edlsp_bytes(s, n, 7, true) == 7 && edlsp_bytes(s, n, 5, true) == 3);
#ifdef _WIN32
    char *u = edlsp_uri(L"C:\\a b\\\x00E9%#.c");
    CHECK(u && !strcmp(u, "file:///C:/a%20b/%C3%A9%25%23.c"));
    PlatChar *p = edlsp_path(u);
    CHECK_WSTR(p, L"C:\\a b\\\x00E9%#.c");
    free(u); free(p);
    p = edlsp_path("file:///c%3A/x/y.py");
    CHECK_WSTR(p, L"C:\\x\\y.py");
    free(p);
    u = edlsp_uri(L"\\\\srv\\share\\a.c");
    CHECK(!strcmp(u, "file://srv/share/a.c"));
    CHECK(!edlsp_path(u));              /* a server can't make Conqueror open a file of another computer */
    free(u);
    CHECK(!edlsp_path("file:////srv/share/a.c") && !edlsp_path("file:///%5Csrv/share/a.c") && !edlsp_path("file:///%3F%3F/UNC/srv/share/a.c"));
    CHECK(!edlsp_inside(L"C:\\work\\..\\a.c", L"C:\\work") && !edlsp_inside(L"C:\\work\\x\\..", L"C:\\work") && edlsp_inside(L"C:\\work\\..a\\b..c", L"C:\\work"));
    CHECK(edlsp_inside(L"c:\\Work\\x\\a.c", L"C:\\work") && edlsp_inside(L"C:\\work", L"C:\\work\\") && !edlsp_inside(L"C:\\workshop\\a", L"C:\\work"));
#endif
    CHECK(!edlsp_path("untitled:x") && !edlsp_path("file:///a%00b") && !edlsp_path(NULL));
}

typedef struct Got { int n; char s[4][64]; } Got;
static void got(void *u, const char *b, size_t n) { Got *g = u; if (g->n < 4) snprintf(g->s[g->n], 64, "%.*s", (int)n, b); g->n++; }

TEST(frames) {
    const char *all = "Content-Length: 3\r\n\r\nabcHello\nCONTENT-LENGTH: 5\r\nContent-Type: x\r\n\r\n{\r\n\r}Content-Length: 0\r\n\r\n";
    size_t n = strlen(all);
    for (size_t step = 1; step < n; step += 3) {        /* cut at each place */
        EdLspFrames f = { 0 };
        Got g = { 0 };
        bool ok = true;
        for (size_t i = 0; i < n; i += step) ok = ok && edlsp_feed(&f, all + i, n - i < step ? n - i : step, got, &g);
        CHECK(ok && g.n == 3 && !strcmp(g.s[0], "abc") && !strcmp(g.s[1], "{\r\n\r}") && !g.s[2][0] && f.len == 0);
        free(f.buf);
    }
    EdLspFrames f = { 0 };
    Got g = { 0 };
    CHECK(!edlsp_feed(&f, "Content-Length: 99999999999\r\n\r\n", 31, got, &g));
    free(f.buf);
    f = (EdLspFrames){ 0 };
    CHECK(!edlsp_feed(&f, "Nothing: 1\r\n\r\n", 14, got, &g) && !g.n);
    free(f.buf);
    f = (EdLspFrames){ 0 };
    static char junk[20000];
    memset(junk, 'x', sizeof junk);
    CHECK(!edlsp_feed(&f, junk, sizeof junk, got, &g));
    free(f.buf);
}

#define RG(a, b, c, d) "'range':{'start':{'line':" #a ",'character':" #b "},'end':{'line':" #c ",'character':" #d "}}"

TEST(edits) {
    /* test-text: off */
    JsonNode *j = J("[{" RG(1,0,1,3) ",'newText':'TWO'},{" RG(0,3,1,0) ",'newText':' '},{" RG(0,0,0,0) ",'newText':'a'},{" RG(0,0,0,0) ",'newText':'b\\r\\n'}]");
    /* test-text: on */
    EdLspEdit *e;
    int n = edlsp_edits(j, &e);
    CHECK(n == 4 && !strcmp(e[0].text, "a") && !strcmp(e[1].text, "b\n") && !strcmp(e[2].text, " "));
    size_t len;
    char *o = edlsp_apply("one\ntwo\nthree", 13, e, n, false, &len);
    CHECK(o && !strcmp(o, "ab\none TWO\nthree") && len == strlen(o));
    free(o);
    edlsp_edits_free(e, n);
    json_free(j);
    j = J("[{" RG(0,0,0,5) ",'newText':''},{" RG(0,3,0,6) ",'newText':''}]");
    CHECK(edlsp_edits(j, &e) == -1 && !e);
    json_free(j);
    j = J("[{" RG(0,0,9,0) ",'newText':'x'}]");        /* the whole text, with an end after the last line */
    n = edlsp_edits(j, &e);
    o = edlsp_apply("a\nb", 3, e, n, false, &len);
    CHECK(o && !strcmp(o, "x"));
    free(o); edlsp_edits_free(e, n); json_free(j);
    j = J("[{" RG(7,0,7,0) ",'newText':'x'}]");
    n = edlsp_edits(j, &e);
    CHECK(!edlsp_apply("a\nb", 3, e, n, false, &len));
    edlsp_edits_free(e, n); json_free(j);
}

/* Many edits in the wrong order are sorted fast, and edits at one place keep their order. */
TEST(many_edits) {
    enum { N = 60000 };
    char *s = malloc(N * 120 + 8);
    size_t k = 0;
    s[k++] = '[';
    for (int i = 0; i < N; i++) {
        int line = (N - 1 - i) / 2;
        k += (size_t)sprintf(s + k, "%s{\"newText\":\"%d\",\"range\":{\"start\":{\"line\":%d,\"character\":0},\"end\":{\"line\":%d,\"character\":0}}}", i ? "," : "", i, line, line);
    }
    strcpy(s + k, "]");
    JsonNode *j = json_parse(s, k + 1);
    EdLspEdit *e = NULL;
    uint64_t from = plat_ticks_ms();
    int n = edlsp_edits(j, &e);
    CHECK(plat_ticks_ms() - from < 1000);
    bool ok = n == N;
    for (int i = 1; ok && i < n; i++) ok = e[i].at.line > e[i - 1].at.line || (e[i].at.line == e[i - 1].at.line && atoi(e[i].text) > atoi(e[i - 1].text));
    CHECK(ok);
    edlsp_edits_free(e, n);
    json_free(j);
    j = J("[{'label':'\xE2'},{'label':'\xE2\x80'},{'label':'\xE2\x80\xA2x'}]");     /* a cut letter at the end */
    EdLspItem *v;
    bool more;
    n = edlsp_items(j, &v, 9, &more);
    CHECK(n == 3);
    edlsp_items_free(v, n);
    json_free(j);
}

TEST(completion_items) {
    JsonNode *j = J("{'isIncomplete':true,'items':[{'label':'zeta','kind':3},{'label':' alpha','sortText':'a','filterText':'al','insertText':'f(${1:int a}, $2)$0','insertTextFormat':2,"
    /* test-text: off */
                    "'textEdit':{'insert':{'start':{'line':1,'character':2},'end':{'line':1,'character':4}},'replace':{},'newText':'g(${1|x,y|})'},'detail':'a\\nb'},{'label':''},{'x':1}]}");
    /* test-text: on */
    EdLspItem *v;
    bool inc;
    int n = edlsp_items(j, &v, 10, &inc);
    CHECK(n == 2 && inc && !strcmp(v[0].label, "alpha") && !strcmp(v[0].filter, "al") && !strcmp(v[0].insert, "g(x)"));
    CHECK(n == 2 && v[0].ranged && v[0].at.line == 1 && v[0].at.col == 2 && !strcmp(v[0].detail, "a b") && !strcmp(v[1].detail, "function") && !v[1].insert && !v[1].ranged);
    edlsp_items_free(v, n);
    CHECK(edlsp_items(j, &v, 1, NULL) == 1);
    edlsp_items_free(v, 1);
    json_free(j);
    CHECK(edlsp_items(NULL, &v, 10, &inc) == 0 && !inc);
}

TEST(locations_and_changes) {
    EdLspPlace *p;
    JsonNode *j = J("[{'uri':'file:///C:/a.c'," RG(1,2,1,5) "},{'targetUri':'file:///C:/b.c','targetRange':{'start':{'line':3,'character':0},'end':{'line':4,'character':0}}},{'uri':'http://x'," RG(0,0,0,0) "}]");
    int n = edlsp_places(j, &p, 10);
    CHECK(n == 2 && p[0].at.line == 1 && p[0].at.end_col == 5 && p[1].at.line == 3);
    edlsp_places_free(p, n);
    json_free(j);
    j = J("{'uri':'file:///C:/a.c'," RG(1,2,1,5) "}");
    n = edlsp_places(j, &p, 10);
    CHECK(n == 1);
    edlsp_places_free(p, n);
    json_free(j);
    EdLspFile *f;
    j = J("{'changes':{'file:///C:/a.c':[{" RG(0,0,0,1) ",'newText':'x'}],'file:///C:/b.c':[]}}");
    n = edlsp_files(j, &f);
    CHECK(n == 1 && f[0].count == 1 && f[0].version == -1);
    edlsp_files_free(f, n);
    json_free(j);
    j = J("{'documentChanges':[{'textDocument':{'uri':'file:///C:/a.c','version':4},'edits':[{" RG(0,0,0,1) ",'newText':'x'}]}]}");
    n = edlsp_files(j, &f);
    CHECK(n == 1 && f[0].version == 4);
    edlsp_files_free(f, n);
    json_free(j);
    j = J("{'documentChanges':[{'kind':'rename','oldUri':'file:///C:/a.c','newUri':'file:///C:/b.c'}]}");
    CHECK(edlsp_files(j, &f) == -1 && !f);
    json_free(j);
}

TEST(notes_and_hover) {
    PlatChar *path;
    int version;
    EdLspNote *v;
    JsonNode *j = J("{'uri':'file:///C:/a.c','diagnostics':[{'severity':2,'message':'w'," RG(5,0,5,1) "},{'message':'e'," RG(1,0,1,1) "},{'severity':3,'message':'i'," RG(2,0,2,1) "}]}");
    int n = edlsp_notes(j, &v, 10, &path, &version);
    CHECK(n == 3 && version == -1 && path && v[0].severity == 1 && v[0].at.line == 1 && v[2].at.line == 5);
    edlsp_notes_free(v, n);
    free(path);
    n = edlsp_notes(j, &v, 2, &path, &version);         /* full: the error stays */
    CHECK(n == 2 && v[0].severity == 1);
    edlsp_notes_free(v, n);
    free(path);
    json_free(j);
    char h[200];
    /* test-text: off */
    j = J("{'contents':{'kind':'markdown','value':'```go\\nfunc F()\\n```\\n\\n---\\n\\n\\n# Head\\n**Bold** `code` a\\\\_b [link](http://x) *it*'}}");
    /* test-text: on */
    edlsp_hover(j, h, sizeof h);
    CHECK(!strcmp(h, "func F()\n\nHead\nBold code a_b link *it*"));
    json_free(j);
    j = J("{'contents':[{'language':'c','value':'int *a**b;'},'text']}");
    edlsp_hover(j, h, sizeof h);
    CHECK(!strcmp(h, "int *a**b;\ntext"));
    edlsp_hover(j, h, 8);
    CHECK(strlen(h) < 8);
    json_free(j);
    j = J("{'contents':'an int[] of `char **a[i]` in [x[0]](u)'}");
    edlsp_hover(j, h, sizeof h);
    CHECK(!strcmp(h, "an int[] of char **a[i] in x[0]"));
    json_free(j);
    j = J("{'contents':'ab\xE2\x82\xAC\xE2\x82\xAC'}");
    edlsp_hover(j, h, 10);                  /* a complete character at the end stays */
    CHECK(!strcmp(h, "ab\xE2\x82\xAC\xE2\x82\xAC"));
    edlsp_hover(j, h, 9);                   /* a cut one goes, with its first byte */
    CHECK(!strcmp(h, "ab\xE2\x82\xAC"));
    json_free(j);
    edlsp_hover(NULL, h, 8);
    CHECK(!h[0]);
}

/* ---- the process ---- */

static EdLsp *start(const char *mode) {
    PlatChar me[600], dir[600], stub[700];
    EdLspCommand c;
    plat_exe_path(me, 600);
    path_parent(me, dir, 600);
#ifdef _WIN32
    path_join(stub, 700, dir, L"lsp_stub.exe");
#else
    path_join(stub, 700, dir, L"lsp_stub");
#endif
    CHECK(edlsp_command(stub, mode, fixture_root, &c));
    return edlsp_start(&c, fixture_root, NULL, NULL);
}

static EdLspEvent *next(EdLsp *l, int ms) {
    uint64_t end = plat_ticks_ms() + (uint64_t)ms;
    for (;;) {
        EdLspEvent *e = edlsp_take(l);
        if (e || plat_ticks_ms() > end) return e;
        Sleep(5);
    }
}
static bool wait_ready(EdLsp *l) {
    EdLspEvent *e = next(l, 10000);
    bool ok = e && e->kind == EDLSP_EV_READY && edlsp_state(l) == EDLSP_READY;
    edlsp_event_free(e);
    return ok;
}
static uint32_t ask(EdLsp *l, EdLspAsk what, const PlatChar *path, int line, int col, const char *arg) {
    EdLspRequest r = { .what = what, .path = path, .line = line, .col = col, .arg = arg };
    return edlsp_ask(l, &r);
}

static void all_answers(const char *mode) {
    wchar_t a[MAX_PATH * 2];
    fx_path(a, L"a.c");
    EdLsp *l = start(mode);
    CHECK(l && wait_ready(l));
    CHECK(edlsp_can(l) == (EDLSP_CAN_COMPLETE | EDLSP_CAN_HOVER | EDLSP_CAN_DEFINITION | EDLSP_CAN_REFERENCES | EDLSP_CAN_RENAME | EDLSP_CAN_FORMAT | EDLSP_SYNC | EDLSP_SAVE));
    CHECK(edlsp_trigger(l, '.') && !edlsp_trigger(l, 'x') && !edlsp_trigger(l, 0));
    const char *t = "int \xC3\xA9 BUG;\nwo";
    edlsp_open(l, a, "c", 1, t, strlen(t));
    EdLspEvent *e = next(l, 5000);
    CHECK(e && e->kind == EDLSP_EV_DIAGNOSTICS);
    EdLspNote *v; PlatChar *path; int version;
    int n = edlsp_notes(e ? e->result : NULL, &v, 10, &path, &version);
    CHECK(n == 1 && version == 1 && v[0].at.col == 6 && path && !plat_path_cmp(path, a));
    edlsp_notes_free(v, n); free(path); edlsp_event_free(e);
    edlsp_change(l, a, 2, "word two = 1;\n", 14);
    uint32_t id = ask(l, EDLSP_ASK_HOVER, a, 0, 2, NULL);
    e = next(l, 5000);
    CHECK(e && e->kind == EDLSP_EV_DIAGNOSTICS);        /* the change came before the request */
    edlsp_event_free(e);
    e = next(l, 5000);
    CHECK(e && e->kind == EDLSP_EV_ANSWER && e->id == id && e->what == EDLSP_ASK_HOVER && !e->failed);
    char h[200];
    edlsp_hover(e ? e->result : NULL, h, sizeof h);
    CHECK(!strcmp(h, "int word\nThe docs of word."));
    edlsp_event_free(e);
    edlsp_free(l);
}

TEST(server_answers) { all_answers(""); all_answers("cut"); all_answers("noise"); all_answers("slow"); all_answers("changed"); }

TEST(answers_in_the_wrong_order) {
    wchar_t a[MAX_PATH * 2];
    fx_path(a, L"a.c");
    EdLsp *l = start("order");
    CHECK(l && wait_ready(l));
    edlsp_open(l, a, "c", 1, "x y\n", 4);
    edlsp_event_free(next(l, 5000));
    uint32_t one = ask(l, EDLSP_ASK_HOVER, a, 0, 0, NULL), two = ask(l, EDLSP_ASK_DEFINITION, a, 0, 2, NULL);
    EdLspEvent *e = next(l, 5000);
    CHECK(e && e->id == two && e->what == EDLSP_ASK_DEFINITION);
    edlsp_event_free(e);
    e = next(l, 5000);
    CHECK(e && e->id == one && e->what == EDLSP_ASK_HOVER);
    edlsp_event_free(e);
    /* a cancelled request gives no event */
    one = ask(l, EDLSP_ASK_HOVER, a, 0, 0, NULL);
    edlsp_cancel(l, one);
    CHECK(!next(l, 300));
    edlsp_free(l);
}

TEST(server_crash_and_hang) {
    wchar_t a[MAX_PATH * 2];
    fx_path(a, L"a.c");
    EdLsp *l = start("crash");
    CHECK(l && wait_ready(l));
    edlsp_open(l, a, "c", 1, "x\n", 2);
    edlsp_event_free(next(l, 5000));
    CHECK(ask(l, EDLSP_ASK_HOVER, a, 0, 0, NULL));
    EdLspEvent *e = next(l, 5000);
    CHECK(e && e->kind == EDLSP_EV_STOPPED && edlsp_state(l) == EDLSP_STOPPED);
    edlsp_event_free(e);
    char w[200] = "";
    for (int i = 0; i < 100 && !w[0]; i++) { edlsp_last_words(l, w, 200); Sleep(5); }
    CHECK(!strcmp(w, "the stub breaks now"));
    CHECK(!ask(l, EDLSP_ASK_HOVER, a, 0, 0, NULL));
    edlsp_free(l);

    l = start("hang");
    CHECK(l && wait_ready(l));
    edlsp_open(l, a, "c", 1, "x\n", 2);
    edlsp_event_free(next(l, 5000));
    for (int i = 0; i < 3; i++) CHECK(edlsp_ask(l, &(EdLspRequest){ .what = EDLSP_ASK_HOVER, .path = a, .limit = 150 }));
    static char big[1 << 20];
    memset(big, 'x', sizeof big);
    uint64_t t0 = plat_ticks_ms();
    for (int i = 0; i < 40; i++) edlsp_change(l, a, 2 + i, big, sizeof big);   /* the pipe is full: no call waits */
    CHECK(plat_ticks_ms() - t0 < 1500);
    int late = 0;
    while ((e = next(l, 3000)) != NULL) {
        bool stop = e->kind == EDLSP_EV_STOPPED;
        late += e->late;
        edlsp_event_free(e);
        if (stop) break;
    }
    CHECK(e != NULL && late == 2);                     /* the third one without an answer ends the server */
    t0 = plat_ticks_ms();
    edlsp_free(l);
    l = start("deaf");
    edlsp_free(l);
    CHECK(plat_ticks_ms() - t0 < 300);

    PlatChar no[MAX_PATH * 2];
    fx_path(no, L"missing.exe");
    EdLspCommand c;
    CHECK(edlsp_command(no, "", fixture_root, &c));
    l = edlsp_start(&c, fixture_root, NULL, NULL);
    e = next(l, 5000);
    CHECK(e && e->kind == EDLSP_EV_STOPPED && !strcmp(e->error, "it didn't start"));
    edlsp_event_free(e);
    edlsp_free(l);
}

TEST(large_answer) {
    wchar_t a[MAX_PATH * 2];
    fx_path(a, L"a.c");
    EdLsp *l = start("big");
    CHECK(l && wait_ready(l));
    edlsp_open(l, a, "c", 1, "x\n", 2);
    edlsp_event_free(next(l, 5000));
    ask(l, EDLSP_ASK_HOVER, a, 0, 0, NULL);
    EdLspEvent *e = next(l, 9000);
    char h[600];
    edlsp_hover(e ? e->result : NULL, h, sizeof h);
    CHECK(e && !e->failed && strlen(h) > 500);
    edlsp_event_free(e);
    edlsp_free(l);
}

TEST(roots_and_programs) {
    fx_dir(L"p"); fx_dir(L"p\\sub"); fx_dir(L"p\\sub\\deep"); fx_dir(L"q"); fx_dir(L"q\\.git"); fx_dir(L"q\\in");
    fx_file(L"p\\go.mod", ""); fx_file(L"p\\sub\\deep\\a.go", ""); fx_file(L"q\\in\\a.go", "");
    PlatChar f[MAX_PATH * 2], want[MAX_PATH * 2], r[1024];
    const EdLspServer *go = edlsp_server_for("a.go", NULL, 0);
    fx_path(f, L"p\\sub\\deep\\a.go"); fx_path(want, L"p");
    CHECK(edlsp_root(go, f, r, 1024));
    CHECK_WSTR(r, want);
    fx_path(f, L"q\\in\\a.go"); fx_path(want, L"q");
    CHECK(edlsp_root(go, f, r, 1024));
    CHECK_WSTR(r, want);
#ifdef _WIN32
    /* a program in a folder of PATH is found, but not when that folder is in the project */
    EdLspCommand c;
    fx_dir(L"tools"); fx_file(L"tools\\zls.cmd", "@echo off\r\n");
    static wchar_t old[32768], path[32768];
    GetEnvironmentVariableW(L"PATH", old, 32768);
    fx_path(f, L"tools");
    _snwprintf(path, 32768, L".;\"%ls\"", f);
    SetEnvironmentVariableW(L"PATH", path);
    fx_path(want, L"p");
    const EdLspServer *zig = edlsp_server_for("a.zig", NULL, 0);
    CHECK(edlsp_find(zig, want, &c) && wcsstr(c.exe, L"cmd.exe") && !wcscmp(c.dir, f) && wcsstr(c.line, L"/d /s /c \"\""));
    CHECK(!edlsp_find(zig, fixture_root, &c));
    SetEnvironmentVariableW(L"PATH", old);
    CHECK(!edlsp_command(L"C:\\a%b\\x.cmd", "", want, &c));
#endif
}

int main(void) {
    fx_begin(L"edlsp");
    RUN(server_table);
    RUN(places);
    RUN(frames);
    RUN(edits);
    RUN(many_edits);
    RUN(completion_items);
    RUN(locations_and_changes);
    RUN(notes_and_hover);
    RUN(roots_and_programs);
    RUN(server_answers);
    RUN(answers_in_the_wrong_order);
    RUN(server_crash_and_hang);
    RUN(large_answer);
    Sleep(200);
    fx_end();
    return TEST_EXIT();
}
