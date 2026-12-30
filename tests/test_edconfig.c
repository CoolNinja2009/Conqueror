/* test_edconfig.c: the patterns and the values of .editorconfig files (src/ed/edconfig.c). */
#include "test.h"
#include "../src/ed/edconfig.h"

TEST(patterns) {
    CHECK(edconfig_match("*", "a/b.c"));
    CHECK(edconfig_match("*.c", "a/b.c"));
    CHECK(!edconfig_match("*.c", "a/b.cc"));
    CHECK(!edconfig_match("/*.c", "a/b.c"));
    CHECK(edconfig_match("/*.c", "b.c"));
    CHECK(edconfig_match("a/*.c", "a/b.c"));
    CHECK(!edconfig_match("a/*.c", "a/x/b.c"));
    CHECK(edconfig_match("a/**.c", "a/x/b.c"));
    CHECK(edconfig_match("**/b.c", "a/x/b.c"));
    CHECK(edconfig_match("**/b.c", "b.c"));
    CHECK(edconfig_match("a/**/*.c", "a/b.c") && edconfig_match("a/**/*.c", "a/x/y/b.c"));
    CHECK(!edconfig_match("a/**/b.c", "axb.c") && !edconfig_match("a/**/b.c", "a/xb.c"));
    CHECK(edconfig_match("*.{c,h}", "b.h"));
    CHECK(edconfig_match("*.{c,{h,x}pp}", "b.xpp"));
    CHECK(!edconfig_match("*.{c,h}", "b.m"));
    CHECK(edconfig_match("{Makefile,**.mk}", "Makefile"));
    CHECK(edconfig_match("*.{c}", "b.{c}"));         /* one choice: the characters themselves */
    CHECK(edconfig_match("a{1..12}.c", "a11.c"));
    CHECK(!edconfig_match("a{1..12}.c", "a13.c"));
    CHECK(edconfig_match("a{-2..2}.c", "a-1.c"));
    CHECK(edconfig_match("?.c", "\xC3\xA9.c"));
    CHECK(!edconfig_match("?.c", "ab.c"));
    CHECK(edconfig_match("[ab].c", "b.c"));
    CHECK(edconfig_match("[a-c].c", "b.c"));
    CHECK(!edconfig_match("[!ab].c", "b.c"));
    CHECK(edconfig_match("[!ab].c", "x.c"));
    CHECK(edconfig_match("[a.c", "[a.c"));
    /* test-text: off */
    CHECK(edconfig_match("\\*.c", "*.c"));
    CHECK(!edconfig_match("\\*.c", "a.c"));
    /* test-text: on */
    CHECK(!edconfig_match("*a*a*a*a*a*a*a*a*a*a*a*b", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));   /* it ends */
}

TEST(values) {
    EdConfig c;
    edconfig_init(&c);
    CHECK(edconfig_apply(&c, "; a\r\nROOT = True\r\n[*]\r\nIndent_Style = TAB\r\ntab_width=8\r\n[*.c]\nindent_style=space\nindent_size=2\n# b\ntrim_trailing_whitespace = true\n[*.h]\nindent_size = 7\n", "x/a.c"));
    CHECK(c.tabs == 0 && c.size == 2 && c.tab_width == 8 && c.trim == 1 && c.final_newline == -1);
    CHECK(!edconfig_apply(&c, "[*]\nroot=true\ntrim_trailing_whitespace=unset\ninsert_final_newline=false\nindent_size=-4\nnonsense\n=\n[", "a.c"));
    CHECK(c.trim == -1 && c.final_newline == 0 && c.size == 2);
}

TEST(indent) {
    EdConfig c;
    EdIndent in = { false, 4 };
    edconfig_init(&c);
    in = edconfig_indent(&c, in);
    CHECK(!in.tabs && in.width == 4);
    c.size = 2;
    CHECK(edconfig_indent(&c, in).width == 2);
    c.tabs = 1;
    CHECK(edconfig_indent(&c, in).tabs && edconfig_indent(&c, in).width == 2);
    c.tab_width = 8;
    CHECK(edconfig_indent(&c, in).width == 8);
    edconfig_init(&c);
    edconfig_apply(&c, "[*]\nindent_size=tab\ntab_width=3\n", "a");
    CHECK(!edconfig_indent(&c, in).tabs && edconfig_indent(&c, in).width == 3);
}

TEST(files) {
    wchar_t p[MAX_PATH * 2];
    EdConfig c;
    fx_begin(L"edconfig");
    fx_dir(L"up");
    fx_dir(L"up" FX_SEP L"in");
    fx_file(L".editorconfig", "root=true\n[*]\ntab_width=5\n");
    fx_file(L"up" FX_SEP L".editorconfig", "root=true\n[*]\nindent_size=2\ntrim_trailing_whitespace=true\n[in/*.c]\ninsert_final_newline=true\n");
    fx_file(L"up" FX_SEP L"in" FX_SEP L".editorconfig", "[*.c]\nindent_size=3\n");
    fx_path(p, L"up" FX_SEP L"in" FX_SEP L"a.c");   /* the document does not need to be there */
    edconfig_read(p, &c, NULL);
    CHECK(c.size == 3 && c.trim == 1 && c.final_newline == 1 && c.tab_width == -1);
    fx_path(p, L"up" FX_SEP L"in" FX_SEP L"a.h");
    edconfig_read(p, &c, NULL);
    CHECK(c.size == 2 && c.trim == 1 && c.final_newline == -1);
    fx_path(p, L"b.h");
    edconfig_read(p, &c, NULL);
    CHECK(c.tab_width == 5 && c.size == -1);
    fx_end();
}

int main(void) {
    RUN(patterns);
    RUN(values);
    RUN(indent);
    RUN(files);
    return TEST_EXIT();
}
