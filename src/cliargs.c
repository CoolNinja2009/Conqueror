/* cliargs.c: options and subcommands from a help text, and the word at the end of a program line (cliargs.h). */
#include "cliargs.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#ifndef _WIN32
static int prefix_compare(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        int diff = tolower((unsigned char)a[i]) - tolower((unsigned char)b[i]);
        if (diff || !a[i]) return diff;
    }
    return 0;
}
#else
#define prefix_compare _strnicmp
#endif

/* ---- text helpers --------------------------------------------------------------------------------------------- */

static bool is_alnum(char c) { return isalnum((unsigned char)c) != 0; }
static bool is_space(char c) { return c == ' ' || c == '\t'; }

/* Copies n bytes of UTF-8 into out (cap bytes with the NUL). A byte that does not start a valid sequence becomes
 * "?", and a sequence that does not fit is not cut in two. */
static void utf8_copy(char *out, int cap, const char *s, int n) {
    int o = 0;
    for (int i = 0; i < n && o < cap - 1;) {
        unsigned char c = (unsigned char)s[i];
        int len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        bool ok = len > 0 && i + len <= n && !(len == 1 && c < 0x20 && c != '\t');
        for (int k = 1; ok && k < len; k++) ok = ((unsigned char)s[i + k] & 0xC0) == 0x80;
        if (!ok) { out[o++] = '?'; i++; continue; }
        if (o + len > cap - 1) break;
        if (len == 1 && c == '\t') out[o++] = ' ';
        else { memcpy(out + o, s + i, (size_t)len); o += len; }
        i += len;
    }
    out[o] = 0;
}

/* The text of a description, trimmed, without a leading "-- ", "- " or ": " that some help texts put first. */
static void set_help(CliOpt *o, const char *s, int n) {
    while (n > 0 && is_space(*s)) { s++; n--; }
    while (n > 0 && (is_space(s[n - 1]) || s[n - 1] == '\r')) n--;
    if (n >= 3 && !strncmp(s, "-- ", 3)) { s += 3; n -= 3; }
    else if (n >= 2 && (!strncmp(s, "- ", 2) || !strncmp(s, ": ", 2))) { s += 2; n -= 2; }
    utf8_copy(o->help, (int)sizeof o->help, s, n);
}

/* ---- the help text ---------------------------------------------------------------------------------------------- */

/* "-x", "--long", "-?", "/S", "/?": a word that can start an option. */
static bool opt_start(const char *p) {
    if (p[0] == '-') {
        const char *q = p + 1;
        if (*q == '-') q++;
        return is_alnum(*q) || *q == '?';
    }
    if (p[0] == '/') return is_alnum(p[1]) || p[1] == '?';
    return false;
}

static bool opt_char(char c) { return is_alnum(c) || c == '-' || c == '_' || c == '?' || c == '.' || c == '+'; }

typedef struct List { CliOpt *out; int max, count; } List;

static CliOpt *add(List *l, const char *name, int n, bool sub) {
    if (n <= 0 || n >= (int)sizeof l->out[0].name) return NULL;
    for (int i = 0; i < l->count; i++)
        if (l->out[i].sub == sub && (int)strlen(l->out[i].name) == n && !memcmp(l->out[i].name, name, (size_t)n))
            return NULL;   /* each name once: the first description wins */
    if (l->count >= l->max) return NULL;
    CliOpt *o = &l->out[l->count++];
    memset(o, 0, sizeof *o);
    memcpy(o->name, name, (size_t)n);
    o->sub = sub;
    return o;
}

/* Where the description of a line starts: after a run of two spaces or a tab, from `from`. NULL when none. */
static const char *description(const char *from, const char *end) {
    for (const char *p = from; p < end; p++) {
        if (*p == '\t' || (p[0] == ' ' && p + 1 < end && p[1] == ' ')) {
            while (p < end && is_space(*p)) p++;
            return p < end ? p : NULL;
        }
    }
    return NULL;
}

/* An option line: "  -h, --help        Show the help". Returns true when the line had one. The options it adds
 * are in added[0..*n_added). */
static bool option_line(List *l, const char *p, const char *end, CliOpt **added, int *n_added, const char **desc) {
    *n_added = 0;
    const char *last_end = p;
    for (;;) {
        const char *s = p;
        p++;                                    /* the "-" or "/" */
        if (s[0] == '-' && *p == '-') p++;
        while (p < end && opt_char(*p)) p++;
        if (p < end && *p == '/') return *n_added > 0;   /* "/usr/bin": a path, not an option */
        int n = (int)(p - s);
        if (n >= 2 && !(n == 2 && s[0] == '-' && s[1] == '-')) {
            CliOpt *o = add(l, s, n, false);
            if (o && *n_added < 8) added[(*n_added)++] = o;
            else if (!o && *n_added < 8) {   /* named twice: still give it the description it has here, if none */
                for (int i = 0; i < l->count; i++)
                    if (!l->out[i].sub && (int)strlen(l->out[i].name) == n && !memcmp(l->out[i].name, s, (size_t)n) &&
                        !l->out[i].help[0])
                        added[(*n_added)++] = &l->out[i];
            }
        }
        /* a value: "--out=FILE", "-c[:stream]", "/A[:attr]", "--level <n>" */
        while (p < end && !is_space(*p) && *p != ',') p++;
        last_end = p;
        const char *r = p;
        if (r + 1 < end && r[0] == ' ' && !is_space(r[1]) && r[1] != '-' && r[1] != '/') {   /* "-o FILE, --output" */
            const char *w = r + 1;
            while (w < end && !is_space(*w) && *w != ',') w++;
            if (w < end && *w == ',') r = w;
        }
        if (r < end && (*r == ',' || *r == '|')) {
            r++;
            while (r < end && is_space(*r)) r++;
            if (r < end && opt_start(r)) { p = r; continue; }
        }
        break;
    }
    *desc = description(last_end, end);
    return *n_added > 0;
}

/* A subcommand line: "   install    Installs the given package". */
static bool sub_line(List *l, const char *p, const char *end, bool in_section, CliOpt **added, const char **desc) {
    if (!(*p >= 'a' && *p <= 'z')) return false;
    const char *s = p;
    while (p < end && (is_alnum(*p) || *p == '-' || *p == '_')) p++;
    int n = (int)(p - s);
    if (n < 2) return false;
    const char *after = p;
    if (p < end && *p == ',') {   /* "remove, rm   Removes ..." */
        p++;
        while (p < end && *p == ' ') p++;
        while (p < end && (is_alnum(*p) || *p == '-' || *p == '_')) p++;
        after = p;
    }
    if (!(after < end && (*after == '\t' || (after + 1 < end && after[0] == ' ' && after[1] == ' ')))) return false;
    const char *d = description(after, end);
    if (!d || !isalpha((unsigned char)*d)) return false;
    if (!in_section && !isupper((unsigned char)*d)) return false;
    *added = add(l, s, n, true);
    *desc = d;
    return *added != NULL;
}

/* The options in a usage line, after a space, "[" or "|": "[-v | --version] [-C <path>] -i infile". */
static void usage_line(List *l, const char *p, const char *end) {
    for (; p < end; p++) {
        if (!(p[-1] == ' ' || p[-1] == '[' || p[-1] == '|') || !opt_start(p)) continue;
        const char *s = p++;
        if (s[0] == '-' && *p == '-') p++;
        while (p < end && opt_char(*p)) p++;
        if (p < end && *p == '/') continue;
        add(l, s, (int)(p - s), false);
    }
}

static bool has_word(const char *s, int n, const char *word) {
    int wl = (int)strlen(word);
    for (int i = 0; i + wl <= n; i++) {
        int k = 0;
        while (k < wl && tolower((unsigned char)s[i + k]) == word[k]) k++;
        if (k == wl) return true;
    }
    return false;
}

int cli_parse_help(const char *text, CliOpt *out, int max) {
    List l = { out, max, 0 };
    if (!text) return 0;
    bool in_section = false;
    CliOpt *pending[8];       /* options of the line before that have no description yet */
    int n_pending = 0, pending_indent = 0;
    const char *line = text;
    while (*line) {
        const char *end = line;
        while (*end && *end != '\n') end++;
        const char *next = *end ? end + 1 : end;
        const char *e = end;
        while (e > line && (e[-1] == '\r' || is_space(e[-1]))) e--;
        int indent = 0;
        const char *p = line;
        while (p < e && is_space(*p)) { indent += *p == '\t' ? 4 : 1; p++; }

        if (p == e) { n_pending = 0; line = next; continue; }   /* an empty line */

        /* the line after an option without a description: its description, when it is indented more */
        if (n_pending && indent > pending_indent && !opt_start(p)) {
            for (int i = 0; i < n_pending; i++) set_help(pending[i], p, (int)(e - p));
            n_pending = 0;
            line = next;
            continue;
        }
        n_pending = 0;

        if (e - p > 6 && !prefix_compare(p, "usage:", 6)) {   /* "usage: ffmpeg [options] [-i infile]": its options */
            usage_line(&l, p + 6, e);
            line = next;
            continue;
        }
        if (indent == 0 && e[-1] == ':' && e - p < 60) {   /* a heading: "Commands:", "Global options:" */
            in_section = has_word(p, (int)(e - p), "command") && !has_word(p, (int)(e - p), "option");
            line = next;
            continue;
        }
        CliOpt *added[8];
        int n_added = 0;
        const char *desc = NULL;
        if (indent <= 40 && opt_start(p) && option_line(&l, p, e, added, &n_added, &desc)) {
            if (desc) for (int i = 0; i < n_added; i++) set_help(added[i], desc, (int)(e - desc));
            else { memcpy(pending, added, sizeof added[0] * (size_t)n_added); n_pending = n_added; pending_indent = indent; }
        } else if (indent >= 2 && indent <= 12) {
            CliOpt *o = NULL;
            if (sub_line(&l, p, e, in_section, &o, &desc) && desc) set_help(o, desc, (int)(e - desc));
        }
        line = next;
    }
    return l.count;
}

int cli_more_help(const char *text, char args[2][32]) {
    static const struct { const char *mark, *a, *b; } forms[] = {
        { "-h long", "-h", "long" },            /* ffmpeg, ffprobe, ffplay */
        { "--help all", "--help", "all" },      /* curl */
        { "--help-all", "--help-all", NULL },   /* python, GLib programs */
    };
    if (!text) return 0;
    for (int i = 0; i < (int)(sizeof forms / sizeof forms[0]); i++) {
        if (!strstr(text, forms[i].mark)) continue;
        snprintf(args[0], 32, "%s", forms[i].a);
        if (!forms[i].b) return 1;
        snprintf(args[1], 32, "%s", forms[i].b);
        return 2;
    }
    return 0;
}

/* ---- the line ------------------------------------------------------------------------------------------------- */

void cli_last_word(const char *line, CliWord *w) {
    memset(w, 0, sizeof *w);
    int index = -1, n = 0;
    bool in_word = false, quote = false;
    int i = 0;
    for (; line[i]; i++) {
        char c = line[i];
        if (!quote && is_space(c)) { in_word = false; continue; }
        if (!in_word) { in_word = true; index++; w->start = i; n = 0; }
        if (c == '"') quote = !quote;
        else if (n < (int)sizeof w->word - 1) w->word[n++] = c;
        w->word[n] = 0;
    }
    if (!in_word) { index++; w->start = i; w->word[0] = 0; }
    w->index = index;
}

void cli_complete(const char *line, const CliWord *w, const char *with, bool open, char *out, int cap) {
    if (cap <= 0) return;
    int keep = w->start;
    if (keep > (int)strlen(line)) keep = (int)strlen(line);
    if (keep >= cap) keep = cap - 1;
    memcpy(out, line, (size_t)keep);
    out[keep] = 0;
    bool quote = strpbrk(with, " \t&;,()^") != NULL;
    snprintf(out + keep, (size_t)(cap - keep), quote ? (open ? "\"%s" : "\"%s\" ") : (open ? "%s" : "%s "), with);
}

int cli_match(const CliOpt *opts, int count, const char *prefix, bool subs, const CliOpt **out, int max) {
    int n = 0, pl = (int)strlen(prefix);
    bool nocase = prefix[0] == '/';
    for (int i = 0; i < count && n < max; i++) {
        if (opts[i].sub != subs) continue;
        if (nocase ? prefix_compare(opts[i].name, prefix, (size_t)pl) : strncmp(opts[i].name, prefix, (size_t)pl)) continue;
        if (!strcmp(opts[i].name, prefix)) continue;   /* typed already */
        out[n++] = &opts[i];
    }
    return n;
}
