/* term.c: the model of a terminal (see term.h). */
#include "term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIDE_CONT 0xFFFFFFFFu   /* the right half of a wide character: it draws nothing */
#define MAX_PARAMS 16

enum { S_GROUND, S_ESC, S_CSI, S_OSC, S_OSC_ESC, S_SKIP1, S_DCS, S_DCS_ESC };

typedef struct Line { TermCell *c; int n; } Line;

typedef struct Saved { int cx, cy; TermCell pen; bool wrap_pending; } Saved;

struct Term {
    int cols, rows;
    TermCell *main, *alt, *scr;
    bool alt_on;
    Line *sb;
    int sb_cap, sb_count, sb_head;   /* sb_head: the oldest line */
    TermCell *tmp;                   /* a scrollback line at the width now */
    int cx, cy;
    bool wrap_pending;
    TermCell pen;
    int top, bot;
    Saved saved, saved_alt;
    bool cursor_visible, app_cursor, bracketed, autowrap;
    int mouse;                       /* 1000, 1002, 1003, or 0: the program does not want the mouse */
    bool mouse_sgr, alt_scroll;
    uint64_t pushed;                 /* all lines that went to the scrollback */
    int state;
    int params[MAX_PARAMS + 1], nparams;   /* the last one takes all that is past the limit; csi() drops it */
    uint32_t sub;                    /* bit i: a colon stands before parameter i (4:3) */
    bool have_param;
    char priv, inter;
    char osc[512];
    int osc_len;
    uint32_t cp;
    int need;
    char title[256];
    uint64_t version;
    char reply[256];
    int reply_len;
};

/* ---- cells and lines ------------------------------------------------------------------------------------------- */

static TermCell blank(const Term *t) {
    TermCell c = { 0, TERM_DEFAULT, t->pen.bg, 0 };   /* erased cells take the background of the pen */
    return c;
}

static TermCell *row(Term *t, int y) { return t->scr + (size_t)y * (size_t)t->cols; }

static void fill(TermCell *c, int n, TermCell v) { for (int i = 0; i < n; i++) c[i] = v; }

static void push_scrollback(Term *t, const TermCell *cells) {
    if (t->sb_cap <= 0) return;
    t->pushed++;
    Line *l;
    if (t->sb_count < t->sb_cap) {
        l = &t->sb[(t->sb_head + t->sb_count) % t->sb_cap];
        t->sb_count++;
        l->c = NULL;
        l->n = 0;
    } else {   /* full: the oldest line goes, and its memory takes the new one */
        l = &t->sb[t->sb_head];
        t->sb_head = (t->sb_head + 1) % t->sb_cap;
    }
    if (l->n != t->cols) {
        TermCell *c = realloc(l->c, sizeof *c * (size_t)t->cols);
        if (!c) { free(l->c); l->c = NULL; l->n = 0; return; }
        l->c = c;
        l->n = t->cols;
    }
    memcpy(l->c, cells, sizeof *cells * (size_t)t->cols);
}

static void free_scrollback(Term *t) {
    for (int i = 0; i < t->sb_cap; i++) { free(t->sb[i].c); t->sb[i].c = NULL; t->sb[i].n = 0; }
    t->sb_count = t->sb_head = 0;
}

/* Moves lines top..bot of the region up by n; the new lines at the bottom are empty. keep: the lines that leave the
 * top of the main screen go to the scrollback. */
static void scroll_lines(Term *t, int top, int bot, int n, bool keep) {
    if (n <= 0 || top > bot) return;
    if (n > bot - top + 1) n = bot - top + 1;
    if (keep && top == 0 && !t->alt_on)
        for (int i = 0; i < n; i++) push_scrollback(t, row(t, i));
    memmove(row(t, top), row(t, top + n), sizeof(TermCell) * (size_t)t->cols * (size_t)(bot - top + 1 - n));
    for (int y = bot - n + 1; y <= bot; y++) fill(row(t, y), t->cols, blank(t));
}

static void scroll_up(Term *t, int top, int bot, int n) { scroll_lines(t, top, bot, n, true); }

static void scroll_down(Term *t, int top, int bot, int n) {
    if (n <= 0 || top > bot) return;
    if (n > bot - top + 1) n = bot - top + 1;
    memmove(row(t, top + n), row(t, top), sizeof(TermCell) * (size_t)t->cols * (size_t)(bot - top + 1 - n));
    for (int y = top; y < top + n; y++) fill(row(t, y), t->cols, blank(t));
}

static void linefeed(Term *t) {
    t->wrap_pending = false;
    if (t->cy == t->bot) scroll_up(t, t->top, t->bot, 1);
    else if (t->cy < t->rows - 1) t->cy++;
}

static void reverse_index(Term *t) {
    t->wrap_pending = false;
    if (t->cy == t->top) scroll_down(t, t->top, t->bot, 1);
    else if (t->cy > 0) t->cy--;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* The symbols and emoji of two cells (East Asian Width W and F of Unicode 15), in order. */
static const struct { uint32_t a, b; } wide_symbols[] = {
        { 0x231A, 0x231B }, { 0x2329, 0x232A }, { 0x23E9, 0x23EC }, { 0x23F0, 0x23F0 }, { 0x23F3, 0x23F3 },
        { 0x25FD, 0x25FE }, { 0x2614, 0x2615 }, { 0x2648, 0x2653 }, { 0x267F, 0x267F }, { 0x2693, 0x2693 },
        { 0x26A1, 0x26A1 }, { 0x26AA, 0x26AB }, { 0x26BD, 0x26BE }, { 0x26C4, 0x26C5 }, { 0x26CE, 0x26CE },
        { 0x26D4, 0x26D4 }, { 0x26EA, 0x26EA }, { 0x26F2, 0x26F3 }, { 0x26F5, 0x26F5 }, { 0x26FA, 0x26FA },
        { 0x26FD, 0x26FD }, { 0x2705, 0x2705 }, { 0x270A, 0x270B }, { 0x2728, 0x2728 }, { 0x274C, 0x274C },
        { 0x274E, 0x274E }, { 0x2753, 0x2755 }, { 0x2757, 0x2757 }, { 0x2795, 0x2797 }, { 0x27B0, 0x27B0 },
        { 0x27BF, 0x27BF }, { 0x2B1B, 0x2B1C }, { 0x2B50, 0x2B50 }, { 0x2B55, 0x2B55 }, { 0x1F004, 0x1F004 },
        { 0x1F0CF, 0x1F0CF }, { 0x1F18E, 0x1F18E }, { 0x1F191, 0x1F19A }, { 0x1F200, 0x1F202 }, { 0x1F210, 0x1F23B },
        { 0x1F240, 0x1F248 }, { 0x1F250, 0x1F251 }, { 0x1F260, 0x1F265 }, { 0x1F300, 0x1F320 }, { 0x1F32D, 0x1F335 },
        { 0x1F337, 0x1F37C }, { 0x1F37E, 0x1F393 }, { 0x1F3A0, 0x1F3CA }, { 0x1F3CF, 0x1F3D3 }, { 0x1F3E0, 0x1F3F0 },
        { 0x1F3F4, 0x1F3F4 }, { 0x1F3F8, 0x1F43E }, { 0x1F440, 0x1F440 }, { 0x1F442, 0x1F4FC }, { 0x1F4FF, 0x1F53D },
        { 0x1F54B, 0x1F54E }, { 0x1F550, 0x1F567 }, { 0x1F57A, 0x1F57A }, { 0x1F595, 0x1F596 }, { 0x1F5A4, 0x1F5A4 },
        { 0x1F5FB, 0x1F64F }, { 0x1F680, 0x1F6C5 }, { 0x1F6CC, 0x1F6CC }, { 0x1F6D0, 0x1F6D2 }, { 0x1F6D5, 0x1F6D7 },
        { 0x1F6DC, 0x1F6DF }, { 0x1F6EB, 0x1F6EC }, { 0x1F6F4, 0x1F6FC }, { 0x1F7E0, 0x1F7EB }, { 0x1F7F0, 0x1F7F0 },
        { 0x1F90C, 0x1F93A }, { 0x1F93C, 0x1F945 }, { 0x1F947, 0x1F9FF }, { 0x1FA70, 0x1FA7C }, { 0x1FA80, 0x1FA88 },
        { 0x1FA90, 0x1FABD }, { 0x1FABF, 0x1FAC5 }, { 0x1FACE, 0x1FADB }, { 0x1FAE0, 0x1FAE8 }, { 0x1FAF0, 0x1FAF8 },
};

/* East Asian wide characters and emoji take two cells, as in the console: with another width, the text after one moves. */
static int char_width(uint32_t c) {
    if ((c >= 0x0300 && c <= 0x036F) || (c >= 0x200B && c <= 0x200F) || c == 0xFE0F) return 0;   /* combining marks */
    if ((c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0x303E) || (c >= 0x3041 && c <= 0xA4CF) ||
        (c >= 0xAC00 && c <= 0xD7A3) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) ||
        (c >= 0xFF00 && c <= 0xFF60) || (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x20000 && c <= 0x3FFFD))
        return 2;
    if (c < wide_symbols[0].a) return 1;
    int lo = 0, hi = (int)(sizeof wide_symbols / sizeof *wide_symbols) - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (c < wide_symbols[m].a) hi = m - 1;
        else if (c > wide_symbols[m].b) lo = m + 1;
        else return 2;
    }
    return 1;
}

static void put_char(Term *t, uint32_t ch) {
    int w = char_width(ch);
    if (w == 0) return;
    if (t->wrap_pending) {
        t->cx = 0;
        linefeed(t);
    }
    if (w == 2 && t->cx == t->cols - 1) {   /* no room for both halves: it goes to the next line */
        if (t->autowrap) { row(t, t->cy)[t->cx] = blank(t); t->cx = 0; linefeed(t); }
        else w = 1;
    }
    TermCell c = t->pen;
    c.ch = ch;
    TermCell *r = row(t, t->cy);
    /* half of a wide character that stays would take its cell from the copied text, or show in one cell */
    int next = t->cx + w;
    if (r[t->cx].ch == WIDE_CONT && t->cx > 0) r[t->cx - 1].ch = 0;
    if (next < t->cols && r[next].ch == WIDE_CONT) r[next].ch = 0;
    r[t->cx] = c;
    if (w == 2 && t->cx + 1 < t->cols) {
        c.ch = WIDE_CONT;
        r[t->cx + 1] = c;
    }
    int last = t->cx + w - 1;
    if (last >= t->cols - 1) {
        t->cx = t->cols - 1;
        t->wrap_pending = t->autowrap;
    } else {
        t->cx = last + 1;
    }
}

/* ---- the reset and the modes --------------------------------------------------------------------------------- */

static void reset_pen(Term *t) {
    memset(&t->pen, 0, sizeof t->pen);
}

static void full_reset(Term *t) {
    t->scr = t->main;
    t->alt_on = false;
    reset_pen(t);
    for (int y = 0; y < t->rows; y++) fill(row(t, y), t->cols, blank(t));
    t->cx = t->cy = 0;
    t->wrap_pending = false;
    t->top = 0;
    t->bot = t->rows - 1;
    t->cursor_visible = true;
    t->app_cursor = t->bracketed = t->mouse_sgr = false;
    t->mouse = 0;
    t->autowrap = t->alt_scroll = true;
    t->saved = (Saved){ 0 };
    t->saved_alt = (Saved){ 0 };
    t->title[0] = 0;
}

static void save_cursor(Term *t) {
    Saved *s = t->alt_on ? &t->saved_alt : &t->saved;
    s->cx = t->cx;
    s->cy = t->cy;
    s->pen = t->pen;
    s->wrap_pending = t->wrap_pending;
}

static void restore_cursor(Term *t) {
    Saved *s = t->alt_on ? &t->saved_alt : &t->saved;
    t->cx = clampi(s->cx, 0, t->cols - 1);
    t->cy = clampi(s->cy, 0, t->rows - 1);
    t->pen = s->pen;
    t->wrap_pending = s->wrap_pending;
}

static void set_alt(Term *t, bool on, bool save) {
    if (on == t->alt_on) return;
    if (on) {
        if (save) save_cursor(t);
        t->alt_on = true;
        t->scr = t->alt;
        for (int y = 0; y < t->rows; y++) fill(row(t, y), t->cols, blank(t));
    } else {
        t->alt_on = false;
        t->scr = t->main;
        if (save) restore_cursor(t);
    }
    t->top = 0;
    t->bot = t->rows - 1;
}

static void set_mode(Term *t, int mode, bool on) {
    if (t->priv != '?') return;
    switch (mode) {
    case 1: t->app_cursor = on; break;
    case 7: t->autowrap = on; if (!on) t->wrap_pending = false; break;
    case 25: t->cursor_visible = on; break;
    case 1000: case 1002: case 1003: t->mouse = on ? mode : 0; break;
    case 1006: t->mouse_sgr = on; break;
    case 1007: t->alt_scroll = on; break;
    case 47: case 1047: set_alt(t, on, false); break;
    case 1049: set_alt(t, on, true); break;
    case 2004: t->bracketed = on; break;
    default: break;
    }
}

/* ---- SGR ------------------------------------------------------------------------------------------------------ */

static void sgr(Term *t) {
    if (t->nparams == 0) { reset_pen(t); return; }
    for (int i = 0; i < t->nparams; i++) {
        int p = t->params[i];
        switch (p) {
        case 0: reset_pen(t); break;
        case 1: t->pen.attr |= TERM_BOLD; break;
        case 2: t->pen.attr |= TERM_FAINT; break;
        case 3: t->pen.attr |= TERM_ITALIC; break;
        case 4:   /* 4:0 is no underline, 4:3 a curly one */
            if (i + 1 < t->nparams && (t->sub >> (i + 1) & 1) && t->params[i + 1] == 0) t->pen.attr &= (uint8_t)~TERM_UNDERLINE;
            else t->pen.attr |= TERM_UNDERLINE;
            break;
        case 7: t->pen.attr |= TERM_INVERSE; break;
        case 9: t->pen.attr |= TERM_STRIKE; break;
        case 21: t->pen.attr |= TERM_UNDERLINE; break;
        case 22: t->pen.attr &= (uint8_t)~(TERM_BOLD | TERM_FAINT); break;
        case 23: t->pen.attr &= (uint8_t)~TERM_ITALIC; break;
        case 24: t->pen.attr &= (uint8_t)~TERM_UNDERLINE; break;
        case 27: t->pen.attr &= (uint8_t)~TERM_INVERSE; break;
        case 29: t->pen.attr &= (uint8_t)~TERM_STRIKE; break;
        case 39: t->pen.fg = TERM_DEFAULT; break;
        case 49: t->pen.bg = TERM_DEFAULT; break;
        case 38: case 48: case 58: {   /* 58: the color of the underline, which has no use here */
            uint32_t c = TERM_DEFAULT;
            int last = i;   /* the last part with a colon: 38:2:<color space>:r:g:b has one more than 38:2:r:g:b */
            while (last + 1 < t->nparams && (t->sub >> (last + 1) & 1)) last++;
            if (last - i >= 5 && t->params[i + 1] == 2) {
                c = TERM_RGB | ((uint32_t)clampi(t->params[i + 3], 0, 255) << 16) |
                    ((uint32_t)clampi(t->params[i + 4], 0, 255) << 8) | (uint32_t)clampi(t->params[i + 5], 0, 255);
                i += 5;
            } else if (i + 2 < t->nparams && t->params[i + 1] == 5) {
                c = TERM_INDEX | (uint32_t)clampi(t->params[i + 2], 0, 255);
                i += 2;
            } else if (i + 4 < t->nparams && t->params[i + 1] == 2) {
                c = TERM_RGB | ((uint32_t)clampi(t->params[i + 2], 0, 255) << 16) |
                    ((uint32_t)clampi(t->params[i + 3], 0, 255) << 8) | (uint32_t)clampi(t->params[i + 4], 0, 255);
                i += 4;
            } else {
                i = t->nparams;   /* a form this terminal does not know: the rest can not be read */
                break;
            }
            if (p == 38) t->pen.fg = c;
            else if (p == 48) t->pen.bg = c;
            break;
        }
        default:
            if (p >= 30 && p <= 37) t->pen.fg = TERM_INDEX | (uint32_t)(p - 30);
            else if (p >= 40 && p <= 47) t->pen.bg = TERM_INDEX | (uint32_t)(p - 40);
            else if (p >= 90 && p <= 97) t->pen.fg = TERM_INDEX | (uint32_t)(p - 90 + 8);
            else if (p >= 100 && p <= 107) t->pen.bg = TERM_INDEX | (uint32_t)(p - 100 + 8);
            break;
        }
        while (i + 1 < t->nparams && (t->sub >> (i + 1) & 1)) i++;   /* the parts after a colon are no attributes of their own */
    }
}

/* ---- CSI ------------------------------------------------------------------------------------------------------ */

static int param(const Term *t, int i, int def) {
    return i < t->nparams && t->params[i] > 0 ? t->params[i] : def;
}

static void add_reply(Term *t, const char *s) {
    int n = (int)strlen(s);
    if (t->reply_len + n <= (int)sizeof t->reply) { memcpy(t->reply + t->reply_len, s, (size_t)n); t->reply_len += n; }
}

static void erase_display(Term *t, int how) {
    TermCell b = blank(t);
    if (how == 0) {
        fill(row(t, t->cy) + t->cx, t->cols - t->cx, b);
        for (int y = t->cy + 1; y < t->rows; y++) fill(row(t, y), t->cols, b);
    } else if (how == 1) {
        for (int y = 0; y < t->cy; y++) fill(row(t, y), t->cols, b);
        fill(row(t, t->cy), t->cx + 1, b);
    } else if (how == 2) {
        for (int y = 0; y < t->rows; y++) fill(row(t, y), t->cols, b);
    } else if (how == 3) {
        free_scrollback(t);
    }
}

static void erase_line(Term *t, int how) {
    TermCell b = blank(t);
    TermCell *r = row(t, t->cy);
    if (how == 0) fill(r + t->cx, t->cols - t->cx, b);
    else if (how == 1) fill(r, t->cx + 1, b);
    else if (how == 2) fill(r, t->cols, b);
}

static void csi(Term *t, char final) {
    if (t->nparams > MAX_PARAMS) t->nparams = MAX_PARAMS;
    int n = param(t, 0, 1);
    if (final != 'm' && final != 'h' && final != 'l') {
        if (t->inter) {   /* DECSCUSR (" q"), DECSTR ("!p") and other sequences with an intermediate byte */
            if (t->inter == '!' && final == 'p') {
                reset_pen(t);
                t->cursor_visible = t->autowrap = true;
                t->app_cursor = false;
                t->top = 0;
                t->bot = t->rows - 1;
            }
            return;
        }
        if (t->priv && final != 'J' && final != 'K') return;   /* "?u", ">c", "=c": nothing to do here */
    }
    /* Only a sequence that moves the cursor or erases ends the wrap at the last column. A color or a mode there does not:
     * programs write a full line, change the color and go on with the next line. */
    if (!strchr("mhlncstuq", final)) t->wrap_pending = false;
    switch (final) {
    case 'A': t->cy = clampi(t->cy - n, t->cy >= t->top ? t->top : 0, t->rows - 1); break;
    case 'B': case 'e': t->cy = clampi(t->cy + n, 0, t->cy <= t->bot ? t->bot : t->rows - 1); break;
    case 'C': case 'a': t->cx = clampi(t->cx + n, 0, t->cols - 1); break;
    case 'D': t->cx = clampi(t->cx - n, 0, t->cols - 1); break;
    case 'E': t->cy = clampi(t->cy + n, 0, t->rows - 1); t->cx = 0; break;
    case 'F': t->cy = clampi(t->cy - n, 0, t->rows - 1); t->cx = 0; break;
    case 'G': case '`': t->cx = clampi(n - 1, 0, t->cols - 1); break;
    case 'H': case 'f':
        t->cy = clampi(param(t, 0, 1) - 1, 0, t->rows - 1);
        t->cx = clampi(param(t, 1, 1) - 1, 0, t->cols - 1);
        break;
    case 'd': t->cy = clampi(n - 1, 0, t->rows - 1); break;
    case 'J': erase_display(t, t->nparams ? t->params[0] : 0); break;
    case 'K': erase_line(t, t->nparams ? t->params[0] : 0); break;
    case 'X': fill(row(t, t->cy) + t->cx, n < t->cols - t->cx ? n : t->cols - t->cx, blank(t)); break;
    case '@': {
        TermCell *r = row(t, t->cy);
        int k = n < t->cols - t->cx ? n : t->cols - t->cx;
        memmove(r + t->cx + k, r + t->cx, sizeof *r * (size_t)(t->cols - t->cx - k));
        fill(r + t->cx, k, blank(t));
        break;
    }
    case 'P': {
        TermCell *r = row(t, t->cy);
        int k = n < t->cols - t->cx ? n : t->cols - t->cx;
        memmove(r + t->cx, r + t->cx + k, sizeof *r * (size_t)(t->cols - t->cx - k));
        fill(r + t->cols - k, k, blank(t));
        break;
    }
    case 'L': if (t->cy >= t->top && t->cy <= t->bot) { scroll_down(t, t->cy, t->bot, n); t->cx = 0; } break;
    case 'M':   /* deleted lines never go to the scrollback */
        if (t->cy >= t->top && t->cy <= t->bot) { scroll_lines(t, t->cy, t->bot, n, false); t->cx = 0; }
        break;
    case 'S': if (t->nparams <= 1) scroll_up(t, t->top, t->bot, n); break;
    case 'T': if (t->nparams <= 1) scroll_down(t, t->top, t->bot, n); break;
    case 'm': if (!t->priv && !t->inter) sgr(t); break;
    case 'h': case 'l': for (int i = 0; i < t->nparams; i++) set_mode(t, t->params[i], final == 'h'); break;
    case 'r': {
        int top = param(t, 0, 1) - 1, bot = param(t, 1, t->rows) - 1;
        if (top < 0) top = 0;
        if (bot > t->rows - 1) bot = t->rows - 1;
        if (top < bot) { t->top = top; t->bot = bot; }
        t->cx = 0;
        t->cy = 0;
        break;
    }
    case 's': save_cursor(t); break;
    case 'u': restore_cursor(t); break;
    case 'n':
        if (n == 6) {
            char b[32];
            snprintf(b, sizeof b, "\x1b[%d;%dR", t->cy + 1, t->cx + 1);
            add_reply(t, b);
        } else if (n == 5) {
            add_reply(t, "\x1b[0n");
        }
        break;
    case 'c': if (!t->nparams || t->params[0] == 0) add_reply(t, "\x1b[?1;0c"); break;
    default: break;
    }
}

/* ---- OSC and the parser ----------------------------------------------------------------------------------------- */

static void osc_end(Term *t) {
    t->osc[t->osc_len] = 0;
    if ((t->osc[0] == '0' || t->osc[0] == '2') && t->osc[1] == ';')
    {
        size_t n = strlen(t->osc + 2);
        if (n > sizeof t->title - 1) {
            n = sizeof t->title - 1;
            while (n > 0 && ((unsigned char)t->osc[2 + n] & 0xC0) == 0x80) n--;   /* a character stays whole */
        }
        memcpy(t->title, t->osc + 2, n);
        t->title[n] = 0;
    }
}

static void control(Term *t, unsigned char c) {
    switch (c) {
    case 8: if (t->cx > 0) t->cx--; t->wrap_pending = false; break;
    case 9: {
        int next = (t->cx / 8 + 1) * 8;
        t->cx = next > t->cols - 1 ? t->cols - 1 : next;
        break;
    }
    case 10: case 11: case 12: linefeed(t); break;
    case 13: t->cx = 0; t->wrap_pending = false; break;
    default: break;   /* BEL, SO, SI, NUL: nothing */
    }
}

static void esc(Term *t, unsigned char c) {
    t->state = S_GROUND;
    switch (c) {
    case '[': t->state = S_CSI; t->nparams = 0; t->have_param = false; t->priv = t->inter = 0; t->sub = 0;
              memset(t->params, 0, sizeof t->params); break;
    case ']': t->state = S_OSC; t->osc_len = 0; break;
    case 'P': case 'X': case '^': case '_': t->state = S_DCS; break;
    case 0x1b: t->state = S_ESC; break;
    case '(': case ')': case '*': case '+': case '-': case '.': case '/':   /* a character set, and "ESC % G", "ESC # 8", "ESC SP F" */
    case '%': case '#': case ' ': t->state = S_SKIP1; break;
    case '7': save_cursor(t); break;
    case '8': restore_cursor(t); break;
    case 'D': linefeed(t); break;
    case 'E': t->cx = 0; linefeed(t); break;
    case 'M': reverse_index(t); break;
    case 'c': free_scrollback(t); full_reset(t); break;
    default: break;   /* '=', '>', '\\' and the rest: nothing */
    }
}

static void byte(Term *t, unsigned char c) {
    switch (t->state) {
    case S_GROUND:
        if (t->need) {   /* inside a UTF-8 sequence */
            if ((c & 0xC0) == 0x80) {
                t->cp = (t->cp << 6) | (c & 0x3Fu);
                if (--t->need == 0) put_char(t, t->cp);
                return;
            }
            t->need = 0;
            put_char(t, 0xFFFD);   /* the sequence was cut: this byte starts again */
        }
        if (c == 0x1b) { t->state = S_ESC; return; }
        if (c < 0x20 || c == 0x7f) { control(t, c); return; }
        if (c < 0x80) { put_char(t, c); return; }
        if (c >= 0xC2 && c <= 0xDF) { t->cp = c & 0x1Fu; t->need = 1; }
        else if (c >= 0xE0 && c <= 0xEF) { t->cp = c & 0x0Fu; t->need = 2; }
        else if (c >= 0xF0 && c <= 0xF4) { t->cp = c & 0x07u; t->need = 3; }
        else put_char(t, 0xFFFD);
        return;
    case S_ESC:
        esc(t, c);
        return;
    case S_CSI:
        if (c == 0x1b) { t->state = S_ESC; return; }
        if (c == 0x18 || c == 0x1a) { t->state = S_GROUND; return; }
        if (c < 0x20) { control(t, c); return; }
        if (c >= '0' && c <= '9') {
            if (!t->have_param) { t->have_param = true; if (t->nparams <= MAX_PARAMS) t->nparams++; }
            int *p = &t->params[t->nparams - 1];
            if (*p < 100000) *p = *p * 10 + (c - '0');
            return;
        }
        if (c == ';' || c == ':') {
            if (!t->have_param && t->nparams <= MAX_PARAMS) t->nparams++;   /* an empty parameter is 0 */
            t->have_param = false;
            if (c == ':') t->sub |= 1u << t->nparams;
            return;
        }
        if (c >= '<' && c <= '?') { t->priv = (char)c; return; }
        if (c >= 0x20 && c <= 0x2F) { t->inter = (char)c; return; }
        if (c >= 0x40 && c <= 0x7E) {
            t->state = S_GROUND;
            csi(t, (char)c);
        }
        return;
    case S_OSC:
        if (c == 7) { osc_end(t); t->state = S_GROUND; return; }
        if (c == 0x1b) { t->state = S_OSC_ESC; return; }
        if (t->osc_len < (int)sizeof t->osc - 1) t->osc[t->osc_len++] = (char)c;
        return;
    case S_OSC_ESC:
        osc_end(t);
        t->state = S_GROUND;
        if (c != '\\') byte(t, 0x1b), byte(t, c);
        return;
    case S_SKIP1:
        t->state = S_GROUND;
        return;
    case S_DCS:
        if (c == 0x1b) t->state = S_DCS_ESC;
        else if (c == 7) t->state = S_GROUND;
        return;
    case S_DCS_ESC:
        t->state = c == '\\' ? S_GROUND : S_DCS;
        return;
    default:
        t->state = S_GROUND;
        return;
    }
}

/* ---- the interface --------------------------------------------------------------------------------------------- */

Term *term_new(int cols, int rows, int scrollback) {
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;
    Term *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->cols = cols;
    t->rows = rows;
    t->main = calloc((size_t)cols * (size_t)rows, sizeof(TermCell));
    t->alt = calloc((size_t)cols * (size_t)rows, sizeof(TermCell));
    t->tmp = calloc((size_t)cols, sizeof(TermCell));
    t->sb_cap = scrollback > 0 ? scrollback : 0;
    t->sb = t->sb_cap ? calloc((size_t)t->sb_cap, sizeof(Line)) : NULL;
    if (!t->main || !t->alt || !t->tmp || (t->sb_cap && !t->sb)) { term_free(t); return NULL; }
    full_reset(t);
    return t;
}

void term_free(Term *t) {
    if (!t) return;
    if (t->sb) { free_scrollback(t); free(t->sb); }
    free(t->main);
    free(t->alt);
    free(t->tmp);
    free(t);
}

void term_feed(Term *t, const char *data, int n) {
    if (!t || n <= 0) return;
    for (int i = 0; i < n; i++) byte(t, (unsigned char)data[i]);
    t->version++;
}

static TermCell *resized(Term *t, TermCell *old, int cols, int rows, int drop) {
    TermCell *n = malloc(sizeof *n * (size_t)cols * (size_t)rows);
    if (!n) return NULL;
    TermCell b = { 0 };
    for (int y = 0; y < rows; y++) {
        TermCell *dst = n + (size_t)y * (size_t)cols;
        int sy = y + drop;
        fill(dst, cols, b);
        if (sy < t->rows) memcpy(dst, old + (size_t)sy * (size_t)t->cols, sizeof *dst * (size_t)(cols < t->cols ? cols : t->cols));
    }
    return n;
}

void term_resize(Term *t, int cols, int rows) {
    if (!t) return;
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;
    if (cols == t->cols && rows == t->rows) return;
    /* the lines that do not fit above the cursor */
    int drop = t->cy - (rows - 1);
    if (drop < 0) drop = 0;
    if (!t->alt_on)
        for (int y = 0; y < drop; y++) push_scrollback(t, t->main + (size_t)y * (size_t)t->cols);
    int under = t->alt_on ? t->saved.cy - (rows - 1) : drop;   /* the same for the main screen below the second one */
    if (under < 0) under = 0;
    if (t->alt_on)
        for (int y = 0; y < under; y++) push_scrollback(t, t->main + (size_t)y * (size_t)t->cols);
    TermCell *m = resized(t, t->main, cols, rows, under);
    TermCell *a = resized(t, t->alt, cols, rows, t->alt_on ? drop : 0);
    TermCell *tmp = calloc((size_t)cols, sizeof(TermCell));
    if (!m || !a || !tmp) { free(m); free(a); free(tmp); return; }
    free(t->main);
    free(t->alt);
    free(t->tmp);
    t->main = m;
    t->alt = a;
    t->tmp = tmp;
    t->scr = t->alt_on ? t->alt : t->main;
    t->cols = cols;
    t->rows = rows;
    t->cy -= drop;
    t->cx = clampi(t->cx, 0, cols - 1);
    t->cy = clampi(t->cy, 0, rows - 1);
    t->wrap_pending = false;
    t->top = 0;
    t->bot = rows - 1;
    if (t->alt_on) t->saved.cy -= under;
    t->saved.cx = clampi(t->saved.cx, 0, cols - 1);
    t->saved.cy = clampi(t->saved.cy, 0, rows - 1);
    t->saved_alt.cx = clampi(t->saved_alt.cx, 0, cols - 1);
    t->saved_alt.cy = clampi(t->saved_alt.cy, 0, rows - 1);
    t->version++;
}

void term_clear(Term *t) {
    if (!t) return;
    free_scrollback(t);
    TermCell b = blank(t);
    for (int y = 0; y < t->rows; y++) fill(row(t, y), t->cols, b);
    t->cx = t->cy = 0;
    t->wrap_pending = false;
    t->version++;
}

int term_cols(const Term *t) { return t ? t->cols : 0; }
int term_rows(const Term *t) { return t ? t->rows : 0; }
uint64_t term_pushed(const Term *t) { return t ? t->pushed : 0; }
int term_scrollback(const Term *t) { return t && !t->alt_on ? t->sb_count : 0; }

const TermCell *term_line(const Term *t, int y) {
    if (!t || y >= t->rows) return NULL;
    if (y >= 0) return t->scr + (size_t)y * (size_t)t->cols;
    int k = term_scrollback(t) + y;
    if (k < 0) return NULL;
    const Line *l = &t->sb[(t->sb_head + k) % t->sb_cap];
    if (l->n == t->cols && l->c) return l->c;
    TermCell *tmp = ((Term *)t)->tmp;   /* the width changed since: cut or fill a copy */
    TermCell b = { 0 };
    fill(tmp, t->cols, b);
    if (l->c) memcpy(tmp, l->c, sizeof *tmp * (size_t)(l->n < t->cols ? l->n : t->cols));
    return tmp;
}

void term_cursor(const Term *t, int *x, int *y, bool *visible) {
    if (x) *x = t ? t->cx : 0;
    if (y) *y = t ? t->cy : 0;
    if (visible) *visible = t && t->cursor_visible;
}

bool term_app_cursor(const Term *t) { return t && t->app_cursor; }
bool term_bracketed_paste(const Term *t) { return t && t->bracketed; }
bool term_alt_screen(const Term *t) { return t && t->alt_on; }
bool term_alt_scroll(const Term *t) { return t && t->alt_scroll; }
bool term_mouse(const Term *t) { return t && t->mouse; }
bool term_mouse_sgr(const Term *t) { return t && t->mouse_sgr; }
const char *term_title(const Term *t) { return t ? t->title : ""; }
uint64_t term_version(const Term *t) { return t ? t->version : 0; }

int term_take_reply(Term *t, char *out, int cap) {
    if (!t || cap <= 0) return 0;
    int n = t->reply_len < cap ? t->reply_len : cap;
    memcpy(out, t->reply, (size_t)n);
    memmove(t->reply, t->reply + n, (size_t)(t->reply_len - n));
    t->reply_len -= n;
    return n;
}

static int put_utf8(char *o, uint32_t c) {
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | (c >> 6)); o[1] = (char)(0x80 | (c & 0x3F)); return 2; }
    if (c < 0x10000) {
        o[0] = (char)(0xE0 | (c >> 12)); o[1] = (char)(0x80 | ((c >> 6) & 0x3F)); o[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (c >> 18)); o[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((c >> 6) & 0x3F)); o[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

char *term_text(const Term *t, int x0, int y0, int x1, int y1) {
    if (!t) return NULL;
    if (y1 < y0 || (y1 == y0 && x1 < x0)) { int a = x0, b = y0; x0 = x1; y0 = y1; x1 = a; y1 = b; }
    int lines = y1 - y0 + 1;
    size_t cap = (size_t)lines * ((size_t)t->cols * 4 + 2) + 1, n = 0;
    char *out = malloc(cap);
    if (!out) return NULL;
    for (int y = y0; y <= y1; y++) {
        const TermCell *r = term_line(t, y);
        size_t start = n;
        int from = y == y0 ? clampi(x0, 0, t->cols - 1) : 0, to = y == y1 ? clampi(x1, 0, t->cols - 1) : t->cols - 1;
        if (r)
            for (int x = from; x <= to; x++) {
                uint32_t c = r[x].ch;
                if (c == WIDE_CONT) continue;
                n += (size_t)put_utf8(out + n, c ? c : ' ');
            }
        while (n > start && out[n - 1] == ' ') n--;   /* no spaces at the end of a line */
        if (y < y1) { out[n++] = '\r'; out[n++] = '\n'; }
    }
    out[n] = 0;
    return out;
}

bool term_ps_quote(const char *s, char *out, int cap) {
    int k = 0;
    while (*s) {
        const unsigned char *u = (const unsigned char *)s;
        int n = 0;   /* the bytes of a quote character, 0 for any other byte */
        if (u[0] == '\'') n = 1;
        else if (u[0] == 0xE2 && u[1] == 0x80 && u[2] >= 0x98 && u[2] <= 0x9B) n = 3;
        int need = n ? 2 * n : 1;
        if (k + need >= cap) return false;
        if (n) {
            memcpy(out + k, s, (size_t)n);
            memcpy(out + k + n, s, (size_t)n);
            s += n;
        } else {
            out[k] = *s++;
        }
        k += need;
    }
    if (k >= cap) return false;
    out[k] = 0;
    return true;
}

uint32_t term_palette(int i) {
    /* Campbell, the scheme of Windows Terminal and the console */
    static const uint32_t base[16] = { 0x0C0C0C, 0xC50F1F, 0x13A10E, 0xC19C00, 0x0037DA, 0x881798, 0x3A96DD, 0xCCCCCC,
                                       0x767676, 0xE74856, 0x16C60C, 0xF9F1A5, 0x3B78FF, 0xB4009E, 0x61D6D6, 0xF2F2F2 };
    if (i < 0) i = 0;
    if (i < 16) return base[i];
    if (i < 232) {   /* the 6 x 6 x 6 cube */
        static const uint8_t v[6] = { 0, 95, 135, 175, 215, 255 };
        int k = i - 16;
        return ((uint32_t)v[k / 36] << 16) | ((uint32_t)v[(k / 6) % 6] << 8) | v[k % 6];
    }
    if (i > 255) i = 255;
    uint32_t g = (uint32_t)(8 + (i - 232) * 10);
    return (g << 16) | (g << 8) | g;
}
