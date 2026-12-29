/* query.c: search query parsing and matching (see query.h).
 *
 * Names are lowercased once per item into the query's scratch buffers, then
 * every term compares lowercase UTF-16. A Query is used by one thread at a
 * time (the search worker that owns it). */
#include "query.h"
#include "tags.h"
#include "util.h"
#include "plat/plat.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#define MAX_TERMS 32
#define TOKEN_CAP 1024
#define NAME_CAP 1024
#define REL_CAP 32768
#define DAY 864000000000ull           /* FILETIME units (100 ns) in a day */
#define NO_END UINT64_MAX

typedef enum TermKind { T_TEXT, T_PATH, T_GLOB, T_REGEX, T_EXT, T_SIZE, T_DATE, T_KIND, T_TAG, T_LABEL, T_RATING } TermKind;

typedef struct Term {
    TermKind kind;
    bool neg;
    bool on_path;                     /* T_GLOB: the pattern has a separator, so it matches the path */
    wchar_t *text;                    /* lowercase (T_REGEX: not \D, \W and \S); T_EXT: a NUL-separated list, "" ends it */
    int len;
    uint64_t lo, hi;                  /* T_SIZE, T_DATE: [lo, hi); T_LABEL: lo is the label (0: any) */
    bool dirs;                        /* T_KIND */
} Term;

struct Query {
    Term t[MAX_TERMS];
    int count;
    bool needs_rel;
    wchar_t name[NAME_CAP];           /* scratch: the item's name, lowercased */
    wchar_t rel[REL_CAP];             /* scratch: its relative path, lowercased */
};

static void lower(wchar_t *s, int n) { if (n > 0) plat_lower(s, n); }

static wchar_t *wdup_n(const wchar_t *s, int n) {
    wchar_t *d = malloc(sizeof(wchar_t) * (size_t)(n + 2));
    if (!d) return NULL;
    memcpy(d, s, sizeof(wchar_t) * (size_t)n);
    d[n] = d[n + 1] = 0;
    return d;
}

static bool is_key(const wchar_t *tok, int kl, const wchar_t *k) {
    return (int)wcslen(k) == kl && _wcsnicmp(tok, k, (size_t)kl) == 0;
}

/* ---- ranges (size and date) ----------------------------------------------------------------------- */

/* A point parser turns one value into the interval it names: "10mb" is [10 MB, 10 MB + 1), "today" is
 * [midnight, next midnight). Comparisons and A..B are built from those intervals. */
typedef bool (*PointFn)(const wchar_t *s, int n, uint64_t now, uint64_t *lo, uint64_t *hi);

static bool parse_range(const wchar_t *s, int n, uint64_t now, PointFn point, uint64_t *lo, uint64_t *hi) {
    while (n > 0 && *s == L' ') { s++; n--; }
    if (n <= 0) return false;
    uint64_t a, b, c, d;
    for (int i = 0; i + 1 < n; i++) {
        if (s[i] == L'.' && s[i + 1] == L'.') {
            if (!point(s, i, now, &a, &b) || !point(s + i + 2, n - i - 2, now, &c, &d)) return false;
            *lo = a;
            *hi = d;
            return a < d;
        }
    }
    int op = 0;   /* 0 =, 1 >, 2 >=, 3 <, 4 <= */
    if (n >= 2 && s[0] == L'>' && s[1] == L'=') { op = 2; s += 2; n -= 2; }
    else if (n >= 2 && s[0] == L'<' && s[1] == L'=') { op = 4; s += 2; n -= 2; }
    else if (s[0] == L'>') { op = 1; s++; n--; }
    else if (s[0] == L'<') { op = 3; s++; n--; }
    else if (s[0] == L'=') { s++; n--; }
    if (!point(s, n, now, &a, &b)) return false;
    switch (op) {
    case 1: *lo = b; *hi = NO_END; break;
    case 2: *lo = a; *hi = NO_END; break;
    case 3: *lo = 0; *hi = a; break;
    case 4: *lo = 0; *hi = b; break;
    default: *lo = a; *hi = b; break;
    }
    return true;
}

/* 0 to 5 stars, or "none". */
static bool stars_point(const wchar_t *s, int n, uint64_t now, uint64_t *lo, uint64_t *hi) {
    (void)now;
    if (is_key(s, n, L"none")) { *lo = 0; *hi = 1; return true; }
    if (n != 1 || s[0] < L'0' || s[0] > L'5') return false;
    *lo = (uint64_t)(s[0] - L'0');
    *hi = *lo + 1;
    return true;
}

static bool size_point(const wchar_t *s, int n, uint64_t now, uint64_t *lo, uint64_t *hi) {
    (void)now;
    static const struct { const wchar_t *name; uint64_t lo, hi; } named[] = {
        { L"empty", 0, 1 },
        { L"tiny", 0, 16ull << 10 },
        { L"small", 16ull << 10, 1ull << 20 },
        { L"medium", 1ull << 20, 128ull << 20 },
        { L"large", 128ull << 20, 1ull << 30 },
        { L"huge", 1ull << 30, NO_END },
    };
    for (int i = 0; i < countof(named); i++)
        if (is_key(s, n, named[i].name)) { *lo = named[i].lo; *hi = named[i].hi; return true; }
    wchar_t buf[64];
    if (n <= 0 || n >= countof(buf)) return false;
    memcpy(buf, s, sizeof(wchar_t) * (size_t)n);
    buf[n] = 0;
    wchar_t *end;
    double v = wcstod(buf, &end);
    if (end == buf || v < 0) return false;
    while (*end == L' ') end++;
    double mult, k = fmt_size_is_binary() ? 1024.0 : 1000.0;   /* the units that the list shows */
    int un = (int)wcslen(end);
    if (un == 0 || is_key(end, un, L"b")) mult = 1;
    else if (is_key(end, un, L"k") || is_key(end, un, L"kb")) mult = k;
    else if (is_key(end, un, L"m") || is_key(end, un, L"mb")) mult = k * k;
    else if (is_key(end, un, L"g") || is_key(end, un, L"gb")) mult = k * k * k;
    else if (is_key(end, un, L"t") || is_key(end, un, L"tb")) mult = k * k * k * k;
    else return false;
    double bytes = v * mult + 0.5;
    if (bytes >= 1.8e19) return false;
    *lo = (uint64_t)bytes;
    *hi = *lo + 1;
    return true;
}

/* Local midnight that starts the day containing now, as a UTC FILETIME. */
static uint64_t local_midnight(uint64_t now) {
    uint64_t local;
    if (!plat_time_local_ft(now, &local)) return now - now % DAY;
    int64_t bias = (int64_t)(local - now);
    return (uint64_t)((int64_t)(local - local % DAY) - bias);
}

/* A local calendar time as a UTC FILETIME. */
static bool local_to_utc(int y, int m, int d, uint64_t *out) {
    PlatDate st = { 0 };
    st.year = y;
    st.month = m;
    st.day = d;
    return plat_time_from_local(&st, out);
}

static int read_int(const wchar_t **s, const wchar_t *e, int digits) {
    int v = 0;
    for (int i = 0; i < digits; i++, (*s)++) {
        if (*s >= e || **s < L'0' || **s > L'9') return -1;
        v = v * 10 + (**s - L'0');
    }
    return v;
}

static bool date_point(const wchar_t *s, int n, uint64_t now, uint64_t *lo, uint64_t *hi) {
    uint64_t m = local_midnight(now);
    static const struct { const wchar_t *name; int back, len; } spans[] = {
        { L"today", 0, 1 }, { L"yesterday", 1, 1 }, { L"week", 6, 7 }, { L"month", 29, 30 }, { L"year", 364, 365 },
    };
    for (int i = 0; i < countof(spans); i++)
        if (is_key(s, n, spans[i].name)) {
            *lo = m - (uint64_t)spans[i].back * DAY;
            *hi = *lo + (uint64_t)spans[i].len * DAY;
            return true;
        }
    /* YYYY, YYYY-MM or YYYY-MM-DD, local time */
    const wchar_t *p = s, *e = s + n;
    int y = read_int(&p, e, 4), mo = 0, d = 0;
    if (y < 1601) return false;
    if (p < e) {
        if (*p++ != L'-' || (mo = read_int(&p, e, 2)) < 1 || mo > 12) return false;
        if (p < e) {
            if (*p++ != L'-' || (d = read_int(&p, e, 2)) < 1 || d > 31 || p != e) return false;
        }
    }
    int y2 = y, mo2 = mo ? mo : 1, d2 = d ? d : 1;
    if (d) {
        static const int mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
        int last = mdays[mo - 1] + (mo == 2 && leap);
        if (d > last) return false;
        if (++d2 > last) { d2 = 1; if (++mo2 > 12) { mo2 = 1; y2++; } }
    } else if (mo) {
        if (++mo2 > 12) { mo2 = 1; y2++; }
    } else {
        y2++;
    }
    return local_to_utc(y, mo ? mo : 1, d ? d : 1, lo) && local_to_utc(y2, mo2, d2, hi);
}

/* ---- regular expressions ---------------------------------------------------------------------------- */

/* A small backtracking matcher: literals, ., [classes] with ranges and ^, \d \w \s (and \D \W \S),
 * escapes, * + ? (greedy), ^ and $ anchors, and | between whole alternatives. Case-insensitive. */

static int atom_len(const wchar_t *p, const wchar_t *pe) {
    if (*p == L'\\') return p + 1 < pe ? 2 : 1;
    if (*p != L'[') return 1;
    const wchar_t *s = p + 1;
    if (s < pe && *s == L'^') s++;
    if (s < pe && *s == L']') s++;
    while (s < pe && *s != L']') { if (*s == L'\\' && s + 1 < pe) s++; s++; }
    return (int)(s - p) + 1;
}

static bool esc_match(wchar_t e, wchar_t c) {
    switch (e) {
    case L'd': return iswdigit(c);
    case L'D': return !iswdigit(c);
    case L'w': return iswalnum(c) || c == L'_';
    case L'W': return !(iswalnum(c) || c == L'_');
    case L's': return iswspace(c);
    case L'S': return !iswspace(c);
    default: return towlower(e) == c;
    }
}

static bool class_match(const wchar_t *p, int al, wchar_t c) {
    const wchar_t *s = p + 1, *e = p + al - 1;   /* e: the closing ']' */
    bool neg = false, hit = false;
    if (s < e && *s == L'^') { neg = true; s++; }
    while (s < e) {
        if (*s == L'\\' && s + 1 < e) { hit |= esc_match(s[1], c); s += 2; continue; }
        if (s + 2 < e && s[1] == L'-') {
            hit |= c >= towlower(s[0]) && c <= towlower(s[2]);
            s += 3;
            continue;
        }
        hit |= towlower(*s) == c;
        s++;
    }
    return hit != neg;
}

static bool atom_match(const wchar_t *p, int al, wchar_t c) {
    if (*p == L'.' && al == 1) return true;
    if (*p == L'\\' && al == 2) return esc_match(p[1], c);
    if (*p == L'[') return class_match(p, al, c);
    return towlower(*p) == c;
}

static bool re_here(const wchar_t *p, const wchar_t *pe, const wchar_t *s, const wchar_t *se) {
    if (p == pe) return true;
    if (*p == L'$' && p + 1 == pe) return s == se;
    int al = atom_len(p, pe);
    const wchar_t *q = p + al;
    if (q < pe && (*q == L'*' || *q == L'+' || *q == L'?')) {
        int min = *q == L'+', max = *q == L'?' ? 1 : (int)(se - s);
        int n = 0;
        while (n < max && s + n < se && atom_match(p, al, s[n])) n++;
        for (; n >= min; n--)
            if (re_here(q + 1, pe, s + n, se)) return true;
        return false;
    }
    return s < se && atom_match(p, al, *s) && re_here(q, pe, s + 1, se);
}

/* The end of the alternative starting at p (the next top-level '|', or pe). */
static const wchar_t *alt_end(const wchar_t *p, const wchar_t *pe) {
    while (p < pe && *p != L'|') p += atom_len(p, pe);
    return p < pe ? p : pe;
}

static bool re_search(const wchar_t *pat, int pn, const wchar_t *s, int sn) {
    const wchar_t *pe = pat + pn, *se = s + sn;
    for (const wchar_t *a = pat;; ) {
        const wchar_t *b = alt_end(a, pe);
        if (a < b && *a == L'^') {
            if (re_here(a + 1, b, s, se)) return true;
        } else {
            for (const wchar_t *t = s; t <= se; t++)
                if (re_here(a, b, t, se)) return true;
        }
        if (b >= pe) return false;
        a = b + 1;
    }
}

static bool re_check(const wchar_t *p, int n, char *err, int cap) {
    const wchar_t *pe = p + n;
    bool atom = false;
    for (const wchar_t *s = p; s < pe;) {
        wchar_t c = *s;
        if (c == L'(' || c == L')') { snprintf(err, (size_t)cap, "Groups ( ) aren't supported in regex: yet"); return false; }
        if (c == L'|') { atom = false; s++; continue; }
        if (c == L'*' || c == L'+' || c == L'?') {
            if (!atom) { snprintf(err, (size_t)cap, "In regex:, '%lc' has nothing to repeat", c); return false; }
            atom = false;
            s++;
            continue;
        }
        if (c == L'\\' && s + 1 >= pe) { snprintf(err, (size_t)cap, "A regex: can't end with \\"); return false; }
        if (c == L'[') {
            int al = atom_len(s, pe);
            if (s + al > pe || s[al - 1] != L']') { snprintf(err, (size_t)cap, "In regex:, a [ has no closing ]"); return false; }
            s += al;
            atom = true;
            continue;
        }
        bool anchor = (c == L'^' && (s == p || s[-1] == L'|')) || (c == L'$' && (s + 1 == pe || s[1] == L'|'));
        s += atom_len(s, pe);
        atom = !anchor;
    }
    return true;
}

/* ---- wildcards ----------------------------------------------------------------------------------- */

static bool glob(const wchar_t *p, int pn, const wchar_t *s, int sn) {
    int pi = 0, si = 0, star = -1, mark = 0;
    while (si < sn) {
        if (pi < pn && (p[pi] == L'?' || p[pi] == s[si])) { pi++; si++; }
        else if (pi < pn && p[pi] == L'*') { star = pi++; mark = si; }
        else if (star >= 0) { pi = star + 1; si = ++mark; }
        else return false;
    }
    while (pi < pn && p[pi] == L'*') pi++;
    return pi == pn;
}

/* ---- parsing --------------------------------------------------------------------------------------- */

static bool add_text(Query *q, const wchar_t *s, int n, bool neg, bool quoted) {
    Term *t = &q->t[q->count];
    memset(t, 0, sizeof *t);
    t->neg = neg;
    bool wild = !quoted && (wcspbrk(s, L"*?") != NULL);
    bool sep = wcspbrk(s, L"\\/") != NULL;
    /* In Windows, *.* is all names, also a name without a dot. */
    if (PLAT_SEPC == '\\' && wild && n >= 3 && !wcscmp(s + n - 3, L"*.*") && (n == 3 || s[n - 4] == L'\\' || s[n - 4] == L'/'))
        n -= 2;
    t->kind = wild ? T_GLOB : sep ? T_PATH : T_TEXT;
    t->on_path = wild && sep;
    t->text = wdup_n(s, n);
    if (!t->text) return false;
    t->len = n;
    lower(t->text, n);
    for (int i = 0; i < n; i++) if (t->text[i] == L'/') t->text[i] = PLAT_SEP;
    if (sep) q->needs_rel = true;
    q->count++;
    return true;
}

static bool add_term(Query *q, wchar_t *tok, int n, bool neg, bool quoted, int quote_at, uint64_t now, char *err,
                     int cap) {
    if (q->count >= MAX_TERMS - 1) { snprintf(err, (size_t)cap, "Too many terms (at most %d)", MAX_TERMS - 1); return false; }
    wchar_t *colon = wcschr(tok, L':');
    /* "Re: meeting" and "dm:" with no value are words, not the aliases re: and dm: */
    bool empty_alias = colon && colon > tok && n - (int)(colon - tok) - 1 <= 0 &&
                       (is_key(tok, (int)(colon - tok), L"re") || is_key(tok, (int)(colon - tok), L"dm"));
    if (colon && colon > tok && !empty_alias && (quote_at < 0 || colon - tok <= quote_at)) {
        int kl = (int)(colon - tok);
        wchar_t *v = colon + 1;
        int vn = n - kl - 1;
        Term *t = &q->t[q->count];
        memset(t, 0, sizeof *t);
        t->neg = neg;
        if (is_key(tok, kl, L"ext")) {
            t->kind = T_EXT;
            t->text = wdup_n(v, vn);
            if (!t->text) return false;
            lower(t->text, vn);
            int count = 0, w = 0;
            for (int i = 0; i <= vn; i++) {   /* "jpg;.png" -> "jpg\0png\0\0" */
                wchar_t c = i < vn ? t->text[i] : 0;
                if (c == L';' || c == L',' || c == 0) {
                    if (w > 0 && t->text[w - 1] != 0) { t->text[w++] = 0; count++; }
                } else if (!(c == L'.' && (w == 0 || t->text[w - 1] == 0)) && c != L' ') {
                    t->text[w++] = c;
                }
            }
            t->text[w] = 0;
            if (!count) { free(t->text); snprintf(err, (size_t)cap, "ext: needs an extension, like ext:jpg"); return false; }
            q->count++;
            return true;
        }
        if (is_key(tok, kl, L"size")) {
            if (!parse_range(v, vn, now, size_point, &t->lo, &t->hi)) {
                snprintf(err, (size_t)cap, "size: needs a size like 10mb, >1gb, 1mb..5mb or large");
                return false;
            }
            t->kind = T_SIZE;
            q->count++;
            return true;
        }
        if (is_key(tok, kl, L"date") || is_key(tok, kl, L"modified") || is_key(tok, kl, L"dm")) {
            if (!parse_range(v, vn, now, date_point, &t->lo, &t->hi)) {
                snprintf(err, (size_t)cap, "date: needs today, yesterday, week, month, year or a date like 2026-12-04");
                return false;
            }
            t->kind = T_DATE;
            q->count++;
            return true;
        }
        if (is_key(tok, kl, L"rating") || is_key(tok, kl, L"stars")) {   /* rating: with no value: any rating */
            t->lo = 1;
            t->hi = NO_END;
            if (vn > 0 && !parse_range(v, vn, now, stars_point, &t->lo, &t->hi)) {
                snprintf(err, (size_t)cap, "rating: needs 0 to 5, none, >=3 or 2..4");
                return false;
            }
            t->kind = T_RATING;
            q->count++;
            return true;
        }
        if (is_key(tok, kl, L"regex") || is_key(tok, kl, L"re")) {
            if (vn <= 0) { snprintf(err, (size_t)cap, "regex: needs a pattern, like regex:^img_\\d+"); return false; }
            if (!re_check(v, vn, err, cap)) return false;
            t->kind = T_REGEX;
            t->text = wdup_n(v, vn);
            if (!t->text) return false;
            t->len = vn;
            /* Lowercase like the names, also outside A-Z. \D, \W and \S have a meaning of their own. */
            for (int i = 0; i < vn; i++) {
                if (t->text[i] == L'\\' && i + 1 < vn && wcschr(L"DWS", t->text[++i])) continue;
                lower(t->text + i, 1);
            }
            q->count++;
            return true;
        }
        if (is_key(tok, kl, L"tag") || is_key(tok, kl, L"tags")) {   /* tag:NAME, or tag: for any tag */
            if (vn > 0 && wcspbrk(v, L";,")) { snprintf(err, (size_t)cap, "tag: takes one tag. Enter tag:a tag:b for two"); return false; }
            t->kind = T_TAG;
            t->text = wdup_n(v, vn);
            if (!t->text) return false;
            t->len = vn;
            lower(t->text, vn);
            q->count++;
            return true;
        }
        if (is_key(tok, kl, L"label") || is_key(tok, kl, L"color")) {   /* label:red, or label: for any label */
            int label = 0;
            if (vn > 0) {
                char name[16] = "";
                if (vn < (int)sizeof name) for (int i = 0; i < vn; i++) name[i] = (char)(v[i] < 128 ? v[i] : '?');
                label = tags_label_parse(name);
                if (label <= 0) {
                    snprintf(err, (size_t)cap, "label: is red, orange, yellow, green, blue, purple or gray");
                    return false;
                }
            }
            t->kind = T_LABEL;
            t->lo = (uint64_t)label;
            q->count++;
            return true;
        }
        bool folder = is_key(tok, kl, L"folder"), file = is_key(tok, kl, L"file");
        if (is_key(tok, kl, L"kind")) {
            if (is_key(v, vn, L"folder") || is_key(v, vn, L"folders") || is_key(v, vn, L"dir")) folder = true;
            else if (is_key(v, vn, L"file") || is_key(v, vn, L"files")) file = true;
            else { snprintf(err, (size_t)cap, "kind: is folder or file"); return false; }
            vn = 0;
        }
        if ((folder || file) && neg && vn > 0) {
            /* one negation cannot cover the kind and the text; the name test alone is clear */
            snprintf(err, (size_t)cap, "Use -folder: or -file: with no name. Enter -name to leave out a name");
            return false;
        }
        if (folder || file) {
            t->kind = T_KIND;
            t->dirs = folder;
            q->count++;
            return vn > 0 ? add_text(q, v, vn, neg, quoted) : true;
        }
        /* not a key we know ("c:\x", "a:b"): plain text */
    }
    if (!add_text(q, tok, n, neg, quoted)) { snprintf(err, (size_t)cap, "Out of memory"); return false; }
    return true;
}

Query *query_parse(const char *text, uint64_t now, char *err, int err_cap) {
    if (err_cap > 0) err[0] = 0;
    Query *q = calloc(1, sizeof *q);
    wchar_t *w = w_dup_u8(text ? text : "");
    if (!q || !w) { free(q); free(w); snprintf(err, (size_t)err_cap, "Out of memory"); return NULL; }
    const wchar_t *p = w;
    wchar_t tok[TOKEN_CAP];
    while (*p) {
        while (*p == L' ' || *p == L'\t') p++;
        if (!*p) break;
        bool neg = false;
        if (*p == L'-' && p[1] && p[1] != L' ' && p[1] != L'\t') { neg = true; p++; }
        int n = 0, quote_at = -1;
        bool in_q = false;
        while (*p && (in_q || (*p != L' ' && *p != L'\t'))) {
            if (*p == L'"') {
                in_q = !in_q;
                if (quote_at < 0) quote_at = n;
                p++;
                continue;
            }
            if (n < TOKEN_CAP - 1) tok[n++] = *p;
            p++;
        }
        tok[n] = 0;
        if (!n) continue;
        if (!add_term(q, tok, n, neg, quote_at >= 0, quote_at, now, err, err_cap)) {
            free(w);
            query_free(q);
            return NULL;
        }
    }
    free(w);
    return q;
}

/* goz's query for q: the terms its syntax (Everything's) reads the same way, which find a superset of q's
 * matches; query_match then decides. Words, phrases and path parts go quoted; whole-name wildcards, ext:,
 * folder: and file: as they are. Exclusions, size:, date:, regex: and wildcards over the path are left to
 * query_match, since leaving a term out only widens what goz returns. */
bool query_goz_text(const Query *q, char *out, int cap) {
    int n = 0;
    if (cap < 1) return false;
    out[0] = 0;
    for (int i = 0; q && i < q->count; i++) {
        const Term *t = &q->t[i];
        if (t->neg) continue;
        char u8[TOKEN_CAP * 3 + 8];
        int k = 0;
        switch (t->kind) {
        case T_TEXT:
        case T_PATH:
        case T_GLOB:
            if (t->kind == T_GLOB && t->on_path) continue;
            if (wmemchr(t->text, L'"', (size_t)t->len)) continue;
            u8[k++] = '"';
            k += plat_utf16_to_utf8(t->text, t->len, u8 + k, (int)sizeof u8 - k - 2);
            u8[k++] = '"';
            u8[k] = 0;
            break;
        case T_EXT: {
            bool dotted = false;   /* goz compares the last extension only: query_match decides these */
            for (const wchar_t *e = t->text; *e; e += wcslen(e) + 1) if (wcschr(e, L'.')) dotted = true;
            if (dotted) continue;
            k = snprintf(u8, sizeof u8, "ext:");
            for (const wchar_t *e = t->text; *e && k < (int)sizeof u8 - 4; e += wcslen(e) + 1) {
                if (e != t->text) u8[k++] = ';';
                int r = plat_utf16_to_utf8(e, -1, u8 + k, (int)sizeof u8 - k - 2);   /* NUL not counted */
                k += r || !e[0] ? r : -1;   /* a failure counts -1, as the system's count with the NUL did */
            }
            u8[k] = 0;
            break;
        }
        case T_KIND: k = snprintf(u8, sizeof u8, t->dirs ? "folder:" : "file:"); break;
        default: continue;
        }
        if (n + k + 2 >= cap) return false;
        if (n) out[n++] = ' ';
        memcpy(out + n, u8, (size_t)k + 1);
        n += k;
    }
    return true;
}

void query_free(Query *q) {
    if (!q) return;
    for (int i = 0; i < q->count; i++) free(q->t[i].text);
    free(q);
}

Query *query_share(const Query *q) {
    Query *c = malloc(sizeof *c);
    if (c) memcpy(c, q, offsetof(Query, name));
    return c;
}

int (*query_stars)(const QueryItem *it);

bool query_needs_stars(const Query *q) {
    for (int i = 0; q && i < q->count; i++)
        if (q->t[i].kind == T_RATING) return true;
    return false;
}

bool query_empty(const Query *q) { return !q || q->count == 0; }

static int rank_of(const wchar_t *name, int nl, const wchar_t *term, int len) {
    if (wcsncmp(name, term, (size_t)len) == 0) {
        if (len == nl) return QUERY_RANK_EXACT;
        if (name[len] == L'.' && !wcschr(name + len + 1, L'.')) return QUERY_RANK_EXACT;   /* "report" ~ report.pdf */
        return QUERY_RANK_PREFIX;
    }
    for (const wchar_t *f = wcsstr(name + 1, term); f; f = wcsstr(f + 1, term))
        if (!iswalnum(f[-1])) return QUERY_RANK_WORD;
    return QUERY_RANK_OTHER;
}

/* tag: and label: terms: the item's tags, looked up once for each item (the tags of tags.c, by its path). */
typedef struct ItemTags { bool looked, found; int label; wchar_t lower[TAGS_TEXT]; } ItemTags;

static void item_tags(const QueryItem *it, ItemTags *t) {
    if (t->looked) return;
    t->looked = true;
    t->found = it->dir && tags_match_path(it->dir, it->dir_len, it->name, it->name_len, &t->label, t->lower,
                                          (int)(sizeof t->lower / sizeof *t->lower));
}

/* "work" in "urgent;work" */
static bool has_tag(const wchar_t *list, const wchar_t *tag, int len) {
    if (!list[0]) return false;
    if (len == 0) return true;
    for (const wchar_t *p = list; *p;) {
        const wchar_t *end = wcschr(p, L';');
        int n = end ? (int)(end - p) : (int)wcslen(p);
        if (n == len && wmemcmp(p, tag, (size_t)len) == 0) return true;
        if (!end) break;
        p = end + 1;
    }
    return false;
}

/* Which terms an item is tested with. */
typedef enum Terms { TERMS_ALL, TERMS_PATH, TERMS_NAME } Terms;

static bool match(const Query *qc, const QueryItem *it, int *rank, Terms terms) {
    Query *q = (Query *)qc;   /* the scratch buffers */
    int nl = it->name_len < NAME_CAP - 1 ? it->name_len : NAME_CAP - 1;
    memcpy(q->name, it->name, sizeof(wchar_t) * (size_t)nl);
    q->name[nl] = 0;
    lower(q->name, nl);
    int rl = 0;
    if (q->needs_rel) {
        rl = it->rel_len < REL_CAP - 1 ? it->rel_len : REL_CAP - 1;
        memcpy(q->rel, it->rel, sizeof(wchar_t) * (size_t)rl);
        q->rel[rl] = 0;
        lower(q->rel, rl);
    }
    bool dir = (it->attrs & PLAT_ATTR_DIRECTORY) != 0;
    ItemTags tags;
    tags.looked = false;
    int r = QUERY_RANK_OTHER;
    bool ranked = false, rated = false;
    for (int i = 0; i < q->count; i++) {
        const Term *t = &q->t[i];
        if (terms != TERMS_ALL && t->kind >= T_EXT && (terms == TERMS_PATH || (t->kind != T_EXT && t->kind != T_KIND))) continue;
        if (t->kind == T_RATING) { rated = true; continue; }
        bool m = false;
        switch (t->kind) {
        case T_TEXT: m = w_find(q->name, nl, t->text, t->len) != NULL; break;
        case T_PATH: m = w_find(q->rel, rl, t->text, t->len) != NULL; break;
        case T_GLOB: m = t->on_path ? glob(t->text, t->len, q->rel, rl) : glob(t->text, t->len, q->name, nl); break;
        case T_REGEX: m = re_search(t->text, t->len, q->name, nl); break;
        case T_EXT:
            if (!dir) {
                const wchar_t *dot = wcsrchr(q->name, L'.');
                for (const wchar_t *x = t->text; *x && !m; x += wcslen(x) + 1) {
                    int xl = (int)wcslen(x);
                    if (wcschr(x, L'.')) {   /* "tar.gz": the end of the name is ".tar.gz" */
                        m = nl > xl + 1 && q->name[nl - xl - 1] == L'.' && wcscmp(q->name + nl - xl, x) == 0;
                    } else if (dot && dot != q->name) {
                        m = wcscmp(dot + 1, x) == 0;
                    }
                }
            }
            break;
        case T_SIZE: m = !dir && it->size >= t->lo && it->size < t->hi; break;
        case T_DATE: m = it->mtime >= t->lo && it->mtime < t->hi; break;
        case T_KIND: m = dir == t->dirs; break;
        case T_TAG: item_tags(it, &tags); m = tags.found && has_tag(tags.lower, t->text, t->len); break;
        case T_RATING: break;   /* below */
        case T_LABEL: item_tags(it, &tags); m = tags.found && tags.label > 0 && (!t->lo || (uint64_t)tags.label == t->lo); break;
        }
        if (m == t->neg) return false;
        if (!ranked && t->kind == T_TEXT && !t->neg) {
            ranked = true;
            r = rank_of(q->name, nl, t->text, t->len);
        }
    }
    if (rated) {   /* last, because it can read the file: only for an item that passes all other terms */
        if (it->stars == QUERY_STARS_UNKNOWN) return false;
        int stars = it->stars > 0 ? it->stars - 1 : !dir && query_stars ? query_stars(it) : -1;
        for (int i = 0; i < q->count; i++) {
            const Term *t = &q->t[i];
            if (t->kind == T_RATING && (stars >= (int64_t)t->lo && (uint64_t)stars < t->hi) == t->neg) return false;
        }
    }
    if (rank) *rank = r;
    return true;
}

bool query_match(const Query *q, const QueryItem *it, int *rank) { return match(q, it, rank, TERMS_ALL); }

bool query_path_candidate(const Query *q, const QueryItem *it) { return match(q, it, NULL, TERMS_PATH); }

bool query_name_candidate(const Query *q, const QueryItem *it) { return match(q, it, NULL, TERMS_NAME); }
bool query_needs_path(const Query *q) { return q->needs_rel; }

bool query_names(const Query *q) {
    for (int i = 0; q && i < q->count; i++)
        if (!q->t[i].neg && q->t[i].kind <= T_EXT) return true;
    return false;
}

int query_needle(const Query *q, char *out, int cap) {
    int best = 0;
    for (int i = 0; i < q->count; i++) {
        const Term *t = &q->t[i];
        if (t->neg || t->kind != T_TEXT || t->len <= best || t->len >= cap) continue;
        int k = 0;
        while (k < t->len && t->text[k] < 128) k++;
        if (k < t->len) continue;
        for (k = 0; k < t->len; k++) out[k] = (char)t->text[k];
        best = t->len;
    }
    out[best] = 0;
    return best;
}
