/* test_term.c: the terminal model (term.h) and a program in a pseudo console (plat_pty.h). */
#include "test.h"
#include "term.h"
#include "plat/plat.h"
#include "plat/plat_pty.h"

#include <stdlib.h>

static void feed(Term *t, const char *s) { term_feed(t, s, (int)strlen(s)); }

/* Line y as text (no spaces at the end). */
static const char *line(Term *t, int y) {
    static char buf[1024];
    char *s = term_text(t, 0, y, term_cols(t) - 1, y);
    snprintf(buf, sizeof buf, "%s", s ? s : "(null)");
    free(s);
    return buf;
}

#define CHECK_LINE(t, y, want) do { test_checks++; const char *got_ = line((t), (y)); if (strcmp(got_, (want))) { \
    test_failures++; printf("  FAIL %s:%d: line %d is \"%s\", not \"%s\"\n", __FILE__, __LINE__, (y), got_, (want)); } } while (0)

static void cursor_at(Term *t, int *x, int *y) { term_cursor(t, x, y, NULL); }

TEST(text_and_wrap) {
    Term *t = term_new(10, 4, 100);
    feed(t, "hello\r\nworld");
    CHECK_LINE(t, 0, "hello");
    CHECK_LINE(t, 1, "world");
    int x, y;
    cursor_at(t, &x, &y);
    CHECK(x == 5 && y == 1);
    feed(t, "\r\n0123456789AB");   /* ten fill the line; the eleventh wraps */
    CHECK_LINE(t, 2, "0123456789");
    CHECK_LINE(t, 3, "AB");
    feed(t, "\r\nnext");             /* the screen scrolls: "hello" goes to the scrollback */
    CHECK(term_scrollback(t) == 1);
    CHECK_LINE(t, -1, "hello");
    CHECK_LINE(t, 0, "world");
    CHECK_LINE(t, 3, "next");
    /* a full line, then CR LF: no empty line between */
    term_clear(t);
    CHECK(term_scrollback(t) == 0);
    feed(t, "0123456789\r\nx");
    CHECK_LINE(t, 0, "0123456789");
    CHECK_LINE(t, 1, "x");
    /* tab and backspace */
    feed(t, "\r\nab\tc\bd");
    CHECK_LINE(t, 2, "ab      d");
    term_free(t);
}

/* The last column: a color or a mode between two characters does not stop the wrap. Claude Code writes full lines this way. */
TEST(wrap_after_color) {
    static const char *const keep[] = { "\x1b[m", "\x1b[38;2;1;2;3m", "\x1b[?25l", "\x1b[?25h", "\x1b[6n", "\x1b[>4;1m", "\x1b[?u" };
    for (int i = 0; i < (int)(sizeof keep / sizeof *keep); i++) {
        Term *t = term_new(5, 3, 0);
        feed(t, "abcde");
        feed(t, keep[i]);
        feed(t, "fg");
        CHECK_LINE(t, 0, "abcde");
        CHECK_LINE(t, 1, "fg");
        term_free(t);
    }
    static const char *const stop[] = { "\x1b[K", "\x1b[J", "\x1b[1;5H", "\x1b[X" };   /* these do stop it */
    for (int i = 0; i < (int)(sizeof stop / sizeof *stop); i++) {
        Term *t = term_new(5, 3, 0);
        feed(t, "abcde");
        feed(t, stop[i]);
        feed(t, "f");
        CHECK_LINE(t, 0, "abcdf");
        CHECK_LINE(t, 1, "");
        term_free(t);
    }
    Term *t = term_new(5, 3, 0);   /* a saved cursor keeps the wrap */
    feed(t, "abcde\x1b[s\x1b[H\x1b[uf");
    CHECK_LINE(t, 0, "abcde");
    CHECK_LINE(t, 1, "f");
    term_free(t);
}

/* The width of a symbol is the width that the console uses, else the text after it moves. */
TEST(symbol_width) {
    static const struct { const char *s; int w; } c[] = {
        { "\xE2\x97\x8F", 1 }, { "\xE2\x9C\xBB", 1 }, { "\xE2\x8E\xBF", 1 }, { "\xE2\x9D\xAF", 1 },   /* U+25CF, 273B, 23BF, 276F */
        { "\xE2\x9C\x85", 2 }, { "\xE2\x9D\x8C", 2 }, { "\xE2\xAD\x90", 2 },                          /* U+2705, 274C, 2B50 */
        { "\xF0\x9F\x9A\x80", 2 }, { "\xF0\x9F\x98\x80", 2 }, { "\xF0\x9F\xAA\x90", 2 } };            /* U+1F680, 1F600, 1FA90 */
    for (int i = 0; i < (int)(sizeof c / sizeof *c); i++) {
        Term *t = term_new(10, 1, 0);
        feed(t, c[i].s);
        int x;
        cursor_at(t, &x, NULL);
        CHECK(x == c[i].w);
        term_free(t);
    }
}

TEST(utf8) {
    Term *t = term_new(20, 2, 0);
    const char *s = "\xD0\xBF\xD1\x80\xD0\xB8 \xE2\x82\xAC";   /* "при €" */
    term_feed(t, s, 3);                 /* split inside a character */
    term_feed(t, s + 3, (int)strlen(s) - 3);
    CHECK_LINE(t, 0, s);
    int x;
    cursor_at(t, &x, NULL);
    CHECK(x == 5);
    feed(t, "\r\n\xE4\xB8\xAD|");      /* a wide character takes two cells */
    cursor_at(t, &x, NULL);
    CHECK(x == 3);
    CHECK_LINE(t, 1, "\xE4\xB8\xAD|");
    feed(t, "\xC3(");                   /* a cut sequence */
    CHECK(term_line(t, 1)[3].ch == 0xFFFD && term_line(t, 1)[4].ch == '(');
    term_free(t);
}

TEST(cursor_and_erase) {
    Term *t = term_new(10, 5, 0);
    feed(t, "\x1b[2J\x1b[3;4HX");
    CHECK(term_line(t, 2)[3].ch == 'X');
    feed(t, "\x1b[H");
    int x, y;
    cursor_at(t, &x, &y);
    CHECK(x == 0 && y == 0);
    feed(t, "abcdefghij\x1b[1;4H\x1b[K");
    CHECK_LINE(t, 0, "abc");
    feed(t, "\x1b[1;1Habcdefghij\x1b[1;4H\x1b[1K");
    CHECK_LINE(t, 0, "    efghij");
    feed(t, "\x1b[1;1Habcdefghij\x1b[1;3H\x1b[2X");
    CHECK_LINE(t, 0, "ab  efghij");
    feed(t, "\x1b[1;3H\x1b[2P");           /* delete two: the rest moves left */
    CHECK_LINE(t, 0, "abefghij");
    feed(t, "\x1b[1;3H\x1b[2@");           /* insert two */
    CHECK_LINE(t, 0, "ab  efghij");
    feed(t, "\x1b[5;1Hbottom\x1b[A\x1b[A\x1b[3C");
    cursor_at(t, &x, &y);
    CHECK(x == 9 && y == 2);
    feed(t, "\x1b[10G");
    cursor_at(t, &x, NULL);
    CHECK(x == 9);
    feed(t, "\x1b[2;1Hrow2\x1b[3;1Hrow3\x1b[2;1H\x1b[J");
    CHECK_LINE(t, 0, "ab  efghij");
    CHECK_LINE(t, 1, "");
    CHECK_LINE(t, 4, "");
    feed(t, "\x1b[99;99H");
    cursor_at(t, &x, &y);
    CHECK(x == 9 && y == 4);
    feed(t, "\x1b[s\x1b[1;1H\x1b[u");
    cursor_at(t, &x, &y);
    CHECK(x == 9 && y == 4);
    feed(t, "\x1b" "7\x1b[2;2H\x1b" "8");
    cursor_at(t, &x, &y);
    CHECK(x == 9 && y == 4);
    term_free(t);
}

TEST(colors) {
    Term *t = term_new(20, 2, 0);
    feed(t, "\x1b[1;31mA\x1b[0mB\x1b[38;5;200mC\x1b[48;2;1;2;3mD\x1b[7;94mE\x1b[39;49;27;22mF");
    const TermCell *r = term_line(t, 0);
    CHECK(r[0].fg == (TERM_INDEX | 1) && (r[0].attr & TERM_BOLD));
    CHECK(r[1].fg == TERM_DEFAULT && r[1].attr == 0);
    CHECK(r[2].fg == (TERM_INDEX | 200));
    CHECK(r[3].bg == (TERM_RGB | 0x010203) && r[3].fg == (TERM_INDEX | 200));
    CHECK(r[4].fg == (TERM_INDEX | 12) && (r[4].attr & TERM_INVERSE));
    CHECK(r[5].fg == TERM_DEFAULT && r[5].bg == TERM_DEFAULT && r[5].attr == 0);
    feed(t, "\x1b[m\x1b[44m\x1b[2K");          /* an erase takes the background of the pen */
    CHECK(term_line(t, 0)[0].bg == (TERM_INDEX | 4));
    CHECK(term_palette(1) == 0xC50F1F && term_palette(16) == 0 && term_palette(231) == 0xFFFFFF &&
          term_palette(232) == 0x080808);
    term_free(t);
}

TEST(scroll_region) {
    Term *t = term_new(5, 5, 50);
    feed(t, "1\r\n2\r\n3\r\n4\r\n5");
    feed(t, "\x1b[2;4r");                       /* region: lines 2 to 4 */
    feed(t, "\x1b[4;1H\r\nX");                  /* a line feed at the bottom of the region scrolls only it */
    CHECK_LINE(t, 0, "1");
    CHECK_LINE(t, 1, "3");
    CHECK_LINE(t, 2, "4");
    CHECK_LINE(t, 3, "X");
    CHECK_LINE(t, 4, "5");
    CHECK(term_scrollback(t) == 0);            /* not the top of the screen: nothing goes to the scrollback */
    feed(t, "\x1b[2;1H\x1bM");                   /* reverse index at the top of the region */
    CHECK_LINE(t, 1, "");
    CHECK_LINE(t, 2, "3");
    CHECK_LINE(t, 3, "4");
    feed(t, "\x1b[r\x1b[3;1H\x1b[M");           /* delete line 3 */
    CHECK_LINE(t, 2, "4");
    CHECK_LINE(t, 4, "");
    feed(t, "\x1b[1;1H\x1b[L");                  /* insert a line at the top */
    CHECK_LINE(t, 0, "");
    CHECK_LINE(t, 1, "1");
    feed(t, "\x1b[2S");
    CHECK(term_scrollback(t) == 2);
    term_free(t);
}

TEST(alt_screen_and_modes) {
    Term *t = term_new(8, 3, 50);
    feed(t, "a\r\nb\r\nc\r\nd");
    CHECK(term_scrollback(t) == 1);
    feed(t, "\x1b[?1049h");
    CHECK(term_alt_screen(t) && term_scrollback(t) == 0);
    CHECK_LINE(t, 0, "");
    feed(t, "full\r\n\r\n\r\n\r\n");            /* scrolling on the second screen keeps nothing */
    feed(t, "\x1b[?1049l");
    CHECK(!term_alt_screen(t) && term_scrollback(t) == 1);
    CHECK_LINE(t, 0, "b");
    CHECK_LINE(t, 2, "d");
    int x, y;
    cursor_at(t, &x, &y);
    CHECK(x == 1 && y == 2);
    feed(t, "\x1b[?1h\x1b[?2004h\x1b[?25l");
    bool vis = true;
    term_cursor(t, NULL, NULL, &vis);
    CHECK(term_app_cursor(t) && term_bracketed_paste(t) && !vis);
    feed(t, "\x1b[?1l\x1b[?2004l\x1b[?25h");
    term_cursor(t, NULL, NULL, &vis);
    CHECK(!term_app_cursor(t) && !term_bracketed_paste(t) && vis);
    feed(t, "\x1b]0;My title\x07");
    CHECK(!strcmp(term_title(t), "My title"));
    feed(t, "\x1b]2;Other\x1b\\");
    CHECK(!strcmp(term_title(t), "Other"));
    feed(t, "\x1bP1$r0m\x1b\\Z");               /* a DCS string is skipped */
    CHECK(term_line(t, 2)[1].ch == 'Z');
    feed(t, "\x1b[2 q\x1b[>c");                  /* the cursor shape and DA2: no effect, no answer */
    char reply[64];
    CHECK(term_take_reply(t, reply, sizeof reply) == 0);
    term_free(t);
}

TEST(mouse_and_pushed) {
    Term *t = term_new(10, 3, 2);
    CHECK(!term_mouse(t) && !term_mouse_sgr(t) && term_alt_scroll(t));
    feed(t, "\x1b[?1000h\x1b[?1006h");
    CHECK(term_mouse(t) && term_mouse_sgr(t));
    feed(t, "\x1b[?1002;1003h\x1b[?1003l\x1b[?1006l\x1b[?1007l");
    CHECK(!term_mouse(t) && !term_mouse_sgr(t) && !term_alt_scroll(t));
    feed(t, "\x1b[?1000h\x1b" "c");      /* a full reset */
    CHECK(!term_mouse(t) && term_alt_scroll(t));
    CHECK(term_pushed(t) == 0);
    feed(t, "1\r\n2\r\n3\r\n4\r\n5\r\n6\r\n7");
    CHECK(term_scrollback(t) == 2);       /* the scrollback is full, and the count goes on */
    CHECK(term_pushed(t) == 4);
    feed(t, "\x1b[?1049h\r\n\n\n\n\n");   /* the second screen has no scrollback */
    CHECK(term_pushed(t) == 4);
    term_free(t);
}

TEST(replies) {
    Term *t = term_new(20, 5, 0);
    feed(t, "\x1b[3;7H\x1b[6n\x1b[c");
    char r[64] = { 0 };
    int n = term_take_reply(t, r, (int)sizeof r - 1);
    r[n] = 0;
    CHECK(!strcmp(r, "\x1b[3;7R\x1b[?1;0c"));
    CHECK(term_take_reply(t, r, (int)sizeof r) == 0);
    term_free(t);
}

TEST(resize_and_text) {
    Term *t = term_new(10, 4, 50);
    feed(t, "one\r\ntwo\r\nthree\r\nfour");
    term_resize(t, 6, 2);                       /* shorter: the top lines go to the scrollback */
    CHECK(term_cols(t) == 6 && term_rows(t) == 2);
    CHECK(term_scrollback(t) == 2);
    CHECK_LINE(t, -2, "one");
    CHECK_LINE(t, 0, "three");
    CHECK_LINE(t, 1, "four");
    int x, y;
    cursor_at(t, &x, &y);
    CHECK(x == 4 && y == 1);
    term_resize(t, 12, 4);                      /* taller: empty lines at the bottom */
    CHECK_LINE(t, 1, "four");
    CHECK_LINE(t, 3, "");
    CHECK(term_line(t, -1) != NULL && term_line(t, -3) == NULL && term_line(t, 4) == NULL);
    char *s = term_text(t, 1, -2, 2, 1);
    CHECK(s && !strcmp(s, "ne\r\ntwo\r\nthree\r\nfou"));
    free(s);
    s = term_text(t, 2, 1, 1, -2);              /* the points in the other order */
    CHECK(s && !strcmp(s, "ne\r\ntwo\r\nthree\r\nfou"));
    free(s);
    /* the scrollback keeps at most its size */
    Term *u = term_new(4, 2, 3);
    for (int i = 0; i < 10; i++) { char b[16]; snprintf(b, sizeof b, "%d\r\n", i); feed(u, b); }
    CHECK(term_scrollback(u) == 3);
    CHECK_LINE(u, -3, "6");
    CHECK_LINE(u, -1, "8");
    CHECK_LINE(u, 0, "9");
    feed(u, "\x1b[3J");
    CHECK(term_scrollback(u) == 0);
    feed(u, "\x1b" "c");
    CHECK_LINE(u, 0, "");
    term_free(u);
    term_free(t);
}

/* ---- a real pseudo console ---------------------------------------------------------------------------------------- */

typedef struct { PlatPty *p; Term *t; char *out; int n, cap; volatile LONG done; } Reader;

static unsigned reader(void *arg) {
    Reader *r = arg;
    char buf[4096];
    for (;;) {
        int n = plat_pty_read(r->p, buf, (int)sizeof buf);
        if (n <= 0) break;
        if (r->n + n < r->cap) { memcpy(r->out + r->n, buf, (size_t)n); r->n += n; r->out[r->n] = 0; }
    }
    InterlockedExchange(&r->done, 1);
    return 0;
}

#ifdef _WIN32
#define PTY_ECHO L"cmd.exe /d /c echo conqueror-pty & cd"
#define PTY_WAITS L"cmd.exe /d /q /k prompt $G"
#define PTY_TYPE "echo typed-%COMSPEC:~0,1%\r"
#else
#define PTY_ECHO L"/bin/sh -c \"echo conqueror-pty; pwd\""
#define PTY_WAITS L"/bin/sh -i"
#define PTY_TYPE "echo typed-$((1+1))\r"
#endif
TEST(conpty) {
    if (!plat_pty_supported()) { printf("  (no ConPTY on this Windows: skipped)\n"); return; }
    wchar_t cmd[] = PTY_ECHO;
    PlatPty *p = plat_pty_start(cmd, fixture_root, 80, 25);
    CHECK(p != NULL);
    if (!p) return;
    Reader r = { p, NULL, calloc(1, 65536), 0, 65536, 0 };
    PlatThread *th = plat_thread_start(reader, &r);
    uint32_t code = 99;
    for (int i = 0; i < 500 && !plat_pty_exited(p, &code); i++) Sleep(10);
    CHECK(plat_pty_exited(p, &code) && code == 0);
    for (int i = 0; i < 50 && !strstr(r.out, "conqueror-pty"); i++) Sleep(10);   /* the last output can come later */
    plat_pty_close(p);
    CHECK(plat_thread_join(th, 5000));
    plat_thread_free(th);
    CHECK(strstr(r.out, "conqueror-pty") != NULL);
    /* the output goes through the model: the text and the folder (the cwd) are on the screen */
    Term *t = term_new(80, 25, 100);
    term_feed(t, r.out, r.n);
    char *all = term_text(t, 0, 0, 79, 24);
    char root8[1024];
    WideCharToMultiByte(CP_UTF8, 0, fixture_root, -1, root8, sizeof root8, NULL, NULL);
    CHECK(all && strstr(all, "conqueror-pty"));
    CHECK(all && strstr(all, root8));
    if (all && !strstr(all, root8)) printf("  screen:\n%s\n", all);
    free(all);
    term_free(t);
    plat_pty_free(p);
    free(r.out);

    /* a program that waits for input: the input goes in, resize works, close ends it */
    wchar_t cmd2[] = PTY_WAITS;
    p = plat_pty_start(cmd2, NULL, 40, 10);
    CHECK(p != NULL);
    if (!p) return;
    Reader r2 = { p, NULL, calloc(1, 65536), 0, 65536, 0 };
    th = plat_thread_start(reader, &r2);
    CHECK(plat_pty_resize(p, 60, 12));
    const char *in = PTY_TYPE;
    CHECK(plat_pty_write(p, in, (int)strlen(in)));
    for (int i = 0; i < 300 && !strstr(r2.out, "typed-"); i++) Sleep(10);
    CHECK(strstr(r2.out, "typed-") != NULL);
    CHECK(!plat_pty_exited(p, NULL));
    CHECK(plat_pty_pid(p) != 0);
    plat_pty_close(p);
    CHECK(plat_thread_join(th, 5000));
    plat_thread_free(th);
    for (int i = 0; i < 300 && !plat_pty_exited(p, NULL); i++) Sleep(10);
    CHECK(plat_pty_exited(p, NULL));
    CHECK(!plat_pty_write(p, "x", 1));
    plat_pty_free(p);
    free(r2.out);
}

/* PowerShell ends a single-quoted string at a typographic apostrophe too. */
TEST(powershell_quotes) {
    char out[64];
    CHECK(term_ps_quote("a'b \xE2\x80\x99; calc; \xE2\x80\x98", out, sizeof out));
    CHECK(!strcmp(out, "a''b \xE2\x80\x99\xE2\x80\x99; calc; \xE2\x80\x98\xE2\x80\x98"));
    CHECK(term_ps_quote("\xE2\x80\x9A\xE2\x80\x9B\xE2\x80\x9C", out, sizeof out));
    CHECK(!strcmp(out, "\xE2\x80\x9A\xE2\x80\x9A\xE2\x80\x9B\xE2\x80\x9B\xE2\x80\x9C"));
    CHECK(!term_ps_quote("abcd", out, 4));
}

/* The parts after a colon belong to the attribute before it. */
TEST(colon_parts) {
    Term *t = term_new(20, 3, 0);
    feed(t, "\x1b[4:3mA\x1b[4:0mB\x1b[38:2::10:20:30mC\x1b[38:2:1:2:3mD\x1b[38:5:7mE\x1b[0;58;2;1;3;7mF");
    const TermCell *c = term_line(t, 0);
    CHECK(c[0].attr == TERM_UNDERLINE);
    CHECK(c[1].attr == 0);
    CHECK(c[2].fg == (TERM_RGB | 0x0A141E) && c[2].attr == 0);
    CHECK(c[3].fg == (TERM_RGB | 0x010203) && c[3].attr == 0);
    CHECK(c[4].fg == (TERM_INDEX | 7) && c[4].attr == 0);
    CHECK(c[5].fg == TERM_DEFAULT && c[5].attr == 0);
    feed(t, "\r\n\x1b[0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;4;3mG");   /* more parameters than fit: the rest goes */
    CHECK(term_line(t, 1)[0].attr == TERM_UNDERLINE && term_line(t, 1)[0].bg == TERM_DEFAULT);
    term_free(t);
}

TEST(short_escapes_and_title) {
    Term *t = term_new(20, 3, 0);
    feed(t, "\x1b%Ga\x1b#8b\x1b Fc\x1b\x1b[1md");
    CHECK_LINE(t, 0, "abcd");
    char s[400] = "\x1b]0;x";
    for (int i = 0; i < 150; i++) strcat(s, "\xC3\xA9");
    strcat(s, "\x07");
    feed(t, s);
    CHECK(strlen(term_title(t)) >= 254);
    CHECK((strlen(term_title(t)) - 1) % 2 == 0);              /* no half of a character at the end */
    term_free(t);
}

/* A narrow character over one half of a wide one: the other half is empty, and the text after it keeps its column. */
TEST(half_of_a_wide_character) {
    Term *t = term_new(20, 3, 0);
    feed(t, "\xE4\xB8\xADx\ra\r\n\xE4\xB8\xADx\r\x1b[Cb");
    CHECK_LINE(t, 0, "a x");
    CHECK_LINE(t, 1, " bx");
    term_free(t);
}

/* The pane gets lower while a program has the second screen: the prompt of the first screen stays. */
TEST(resize_below_second_screen) {
    Term *t = term_new(10, 5, 10);
    feed(t, "1\r\n2\r\n3\r\n4\r\n$ vi\x1b[?1049h\x1b[H");
    term_resize(t, 10, 3);
    feed(t, "\x1b[?1049l");
    int x, y;
    cursor_at(t, &x, &y);
    CHECK_LINE(t, 2, "$ vi");
    CHECK_LINE(t, -1, "2");
    CHECK(x == 4 && y == 2 && term_scrollback(t) == 2);
    term_free(t);
}

int main(void) {
    fx_begin(L"term");
    RUN(powershell_quotes);
    RUN(text_and_wrap);
    RUN(wrap_after_color);
    RUN(symbol_width);
    RUN(utf8);
    RUN(cursor_and_erase);
    RUN(colors);
    RUN(colon_parts);
    RUN(short_escapes_and_title);
    RUN(half_of_a_wide_character);
    RUN(resize_below_second_screen);
    RUN(scroll_region);
    RUN(alt_screen_and_modes);
    RUN(mouse_and_pushed);
    RUN(replies);
    RUN(resize_and_text);
    RUN(conpty);
    fx_end();
    return TEST_EXIT();
}
