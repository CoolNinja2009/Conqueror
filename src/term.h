/* term.h: the model of a terminal: a grid of cells, a scrollback, and a reader of the VT sequences that ConPTY
 * writes (see docs/plans/m14-git-terminal.md, section 3). The terminal pane (ui_term.c) feeds it the output of
 * the shell and draws its lines. No Bare, no Windows headers, no threads: one thread uses a Term. */
#ifndef CONQUEROR_TERM_H
#define CONQUEROR_TERM_H

#include <stdbool.h>
#include <stdint.h>

/* A color: TERM_DEFAULT, a palette index (TERM_INDEX | 0..255) or a 24-bit color (TERM_RGB | 0xRRGGBB). */
#define TERM_DEFAULT 0u
#define TERM_INDEX   0x01000000u
#define TERM_RGB     0x02000000u

enum { TERM_BOLD = 1, TERM_ITALIC = 2, TERM_UNDERLINE = 4, TERM_INVERSE = 8, TERM_FAINT = 16, TERM_STRIKE = 32 };

typedef struct TermCell {
    uint32_t ch;        /* a Unicode code point; 0: empty (draws as a space) */
    uint32_t fg, bg;
    uint8_t attr;       /* TERM_BOLD ... */
} TermCell;

typedef struct Term Term;

/* A terminal of cols x rows with at most `scrollback` lines above the screen. */
Term *term_new(int cols, int rows, int scrollback);
void  term_free(Term *t);

/* Reads output of the program: UTF-8 text and control sequences. A sequence can be split between calls. */
void  term_feed(Term *t, const char *data, int n);
/* A new size. The lines keep their text (no reflow); when the screen gets shorter, the top lines go to the
 * scrollback so the cursor stays on the screen. */
void  term_resize(Term *t, int cols, int rows);
/* Removes the scrollback and empties the screen (the cursor goes to the top left). */
void  term_clear(Term *t);

int   term_cols(const Term *t);
int   term_rows(const Term *t);
/* The lines above the screen now (0 on the second screen). */
int   term_scrollback(const Term *t);
/* All lines that went to the scrollback until now. The difference between two calls tells how far the text moved up. */
uint64_t term_pushed(const Term *t);
/* Line y: 0 .. rows-1 is the screen, -1 .. -scrollback the lines above it (-1 is the nearest). The line has
 * term_cols cells (a scrollback line made at another width is cut or filled with empty cells). NULL when y is
 * out of range. */
const TermCell *term_line(const Term *t, int y);
/* The cursor on the screen, and if it shows. */
void  term_cursor(const Term *t, int *x, int *y, bool *visible);

/* The modes that the program set, for the input of the pane. */
bool  term_app_cursor(const Term *t);        /* DECCKM: the arrows send ESC O A, not ESC [ A */
bool  term_bracketed_paste(const Term *t);   /* mode 2004 */
bool  term_alt_screen(const Term *t);        /* mode 1049 (or 47, 1047) */
bool  term_alt_scroll(const Term *t);        /* mode 1007 (on at the start): the wheel sends arrow keys on the second screen */
bool  term_mouse(const Term *t);             /* mode 1000, 1002 or 1003: the program wants the mouse */
bool  term_mouse_sgr(const Term *t);         /* mode 1006: the form of its messages is ESC [ < b ; x ; y M */
/* The title that the program set (OSC 0 or 2), UTF-8. "" when none. */
const char *term_title(const Term *t);
/* Goes up by one each time the content changes. */
uint64_t term_version(const Term *t);

/* The answers the terminal must send to the program (to DSR "ESC [6n" and DA "ESC [c"). Takes them: returns the
 * bytes copied into out, and keeps the rest for the next call. */
int   term_take_reply(Term *t, char *out, int cap);

/* The text from (x0, y0) to (x1, y1), both included, in the coordinates of term_line, as UTF-8 with "\r\n" between
 * lines and no spaces at the end of a line. The points can be in any order. Free the result with free(). */
char *term_text(const Term *t, int x0, int y0, int x1, int y1);

/* The 256 colors of the palette as 0xRRGGBB (0..15: the standard colors of the Campbell scheme). */
uint32_t term_palette(int index);

/* Writes s (UTF-8) as the inside of a single-quoted PowerShell string: each character that PowerShell reads as a single
 * quote (U+0027, U+2018, U+2019, U+201A, U+201B) is written twice. False when out is too small. */
bool term_ps_quote(const char *s, char *out, int cap);

#endif
