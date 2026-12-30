/* cmd.c: the command registry, the parser, completion and placeholders (see cmd.h). Nothing here runs a command. */
#include "cmd.h"

#include "plat/plat_file.h"
#include "util.h"
#include "words.h"

#include <ctype.h>
#include <wctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const CmdDef *defs;
static int def_count;
static const CmdDef *extra;   /* cmd_register_extra: the commands of plugins, after the table */
static int extra_count;
#define ALL (def_count + extra_count)
static const CmdDef *D(int i) { return i < def_count ? &defs[i] : &extra[i - def_count]; }

void cmd_register(const CmdDef *d, int count) { defs = d; def_count = count; }
void cmd_register_extra(const CmdDef *d, int count) { extra = d; extra_count = d ? count : 0; }
int cmd_count(void) { return ALL; }
const CmdDef *cmd_at(int i) { return i >= 0 && i < ALL ? D(i) : NULL; }

const CmdDef *cmd_by_id(int id) {
    for (int i = 0; i < ALL; i++) if (D(i)->id == id) return D(i);
    return NULL;
}

static bool on_line(const CmdDef *d) { return d->name && !(d->flags & CMD_NO_LINE); }

const CmdDef *cmd_find(const char *name, const char *sub) {
    for (int i = 0; i < ALL; i++) {
        const CmdDef *d = D(i);
        if (!on_line(d) || strcmp(d->name, name)) continue;
        if (!sub ? !d->sub : (d->sub && !strcmp(d->sub, sub))) return d;
    }
    return NULL;
}

bool cmd_has_subs(const char *name) {
    for (int i = 0; i < ALL; i++)
        if (on_line(D(i)) && D(i)->sub && !strcmp(D(i)->name, name)) return true;
    return false;
}

/* ASCII case-insensitive prefix test (command words are ASCII). */
static bool starts_ci(const char *s, const char *prefix) {
    for (; *prefix; s++, prefix++)
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) return false;
    return true;
}

/* ---- words ----------------------------------------------------------------------------------------------------- */

/* One word of a command: unquoted into `out`. Returns the end, or NULL for a quote that does not close. */
static const char *word(const char *p, char *out, int cap, int *quoted) {
    int n = 0;
    *quoted = 0;
    while (*p && *p != ' ' && *p != '\t') {
        if (*p == '"') {
            *quoted = 1;
            p++;
            while (*p && *p != '"') { if (n < cap - 1) out[n++] = *p; p++; }
            if (*p != '"') { out[n] = 0; return NULL; }
            p++;
            continue;
        }
        if (n < cap - 1) out[n++] = *p;
        p++;
    }
    out[n] = 0;
    return p;
}

static const char *skip_space(const char *p) { while (*p == ' ' || *p == '\t') p++; return p; }

int cmd_split(const char *text, int *starts, int *lens, int max) {
    int n = 0;
    const char *p = text, *start = text;
    bool quote = false;
    for (;; p++) {
        if (*p == '"') quote = !quote;
        bool end = !*p || ((*p == ';' && !quote) || *p == '\n' || *p == '\r');
        if (!end) continue;
        const char *a = skip_space(start), *b = p;
        while (b > a && (b[-1] == ' ' || b[-1] == '\t')) b--;
        if (b > a && !(b - a == 1 && *a == ':')) {
            if (n < max) { starts[n] = (int)(a - text); lens[n] = (int)(b - a); }
            n++;
        }
        if (!*p) break;
        if (*p == '\r' && p[1] == '\n') p++;
        start = p + 1;
        if (*p == '\n' || *p == '\r') quote = false;
    }
    return n;
}

/* ---- argument types -------------------------------------------------------------------------------------------- */

bool cmd_duration(const char *s, double *seconds) {
    if (!s || !*s) return false;
    if (strchr(s, ':')) {   /* m:ss or h:mm:ss */
        double parts[3] = { 0 };
        int k = 0;
        const char *p = s;
        while (*p) {
            if (k == 3 || !isdigit((unsigned char)*p)) return false;
            char *end;
            parts[k++] = strtod(p, &end);
            p = end;
            if (*p == ':') { p++; if (!*p) return false; }
            else if (*p) return false;
        }
        if (k < 2) return false;
        if (k == 2) { if (parts[1] >= 60) return false; *seconds = parts[0] * 60 + parts[1]; }
        else { if (parts[1] >= 60 || parts[2] >= 60) return false; *seconds = parts[0] * 3600 + parts[1] * 60 + parts[2]; }
        return true;
    }
    double total = 0;
    const char *p = s;
    bool any = false;
    while (*p) {
        if (!isdigit((unsigned char)*p) && *p != '.') return false;
        char *end;
        double v = strtod(p, &end);
        if (end == p) return false;
        p = end;
        double unit = 1;
        if (!strncmp(p, "ms", 2)) { unit = 0.001; p += 2; }
        else if (*p == 'h') { unit = 3600; p++; }
        else if (*p == 'm') { unit = 60; p++; }
        else if (*p == 's') { unit = 1; p++; }
        else if (*p) return false;
        total += v * unit;
        any = true;
    }
    if (!any) return false;
    *seconds = total;
    return true;
}

static bool is_number(const char *s) {
    if (!*s) return false;
    char *end;
    strtod(s, &end);
    return *end == 0 && (isdigit((unsigned char)s[0]) || ((s[0] == '-' || s[0] == '.') && s[1]));
}

static bool is_url(const char *s) {
    const char *c = strstr(s, "://");
    if (!c || c == s || !c[3]) return false;
    for (const char *p = s; p < c; p++)
        if (!isalnum((unsigned char)*p) && *p != '+' && *p != '-' && *p != '.') return false;
    return isalpha((unsigned char)s[0]);
}

static bool is_name(const char *s) {
    if (!*s || !strcmp(s, ".") || !strcmp(s, "..")) return false;
    return !strpbrk(s, PLAT_NAME_BAD);
}

/* The item at `s`, full or relative to ctx->dir. */
static uint32_t attrs_of(const char *s, const CmdContext *ctx) {
    static wchar_t w[CMD_LINE_MAX], full[CMD_LINE_MAX], dir[CMD_LINE_MAX], api[CMD_LINE_MAX + 8];
    w_from_u8(w, CMD_LINE_MAX, s, -1);
    bool absolute = plat_has_root(w);
    if (absolute) wcscpy(full, w);
    else if (ctx && ctx->dir && ctx->dir[0]) {
        w_from_u8(dir, CMD_LINE_MAX, ctx->dir, -1);
        if (!path_join(full, CMD_LINE_MAX, dir, w)) return PLAT_ATTR_INVALID;
    } else return PLAT_ATTR_INVALID;
    if (!path_normalize(dir, CMD_LINE_MAX, full)) return PLAT_ATTR_INVALID;
    path_for_api(api, CMD_LINE_MAX + 8, dir);
    return plat_attrs(api);
}

static const char *type_word(CmdArgType t) {
    switch (t) {
    case CMD_ARG_NAME: return "a name";
    case CMD_ARG_PATH: return "a file or folder";
    case CMD_ARG_FOLDER: return "a folder";
    case CMD_ARG_URL: return "a link";
    case CMD_ARG_NUMBER: return "a number";
    case CMD_ARG_DURATION: return "a time, such as 90s or 1:30";
    case CMD_ARG_PEER: return "a paired computer";
    case CMD_ARG_CHOICE: return "one of the choices";
    default: return "a word";
    }
}

/* Checks one word. On failure writes the reason. */
static bool check_arg(const CmdArg *a, const char *v, const CmdContext *ctx, char *why, int cap) {
    double secs;
    if (ctx && ctx->syntax_only) {
        if (strchr(v, '{') && strchr(v, '}')) return true;   /* a placeholder: the value comes at run time */
        if (a->type == CMD_ARG_PATH || a->type == CMD_ARG_FOLDER) return true;   /* no disk check */
    }
    switch (a->type) {
    case CMD_ARG_TEXT: return true;
    case CMD_ARG_NAME:
        if (is_name(v)) return true;
        snprintf(why, (size_t)cap, "A name can't contain " W_BAD_CHARS ".");
        return false;
    case CMD_ARG_PATH: case CMD_ARG_FOLDER: {
        uint32_t at = attrs_of(v, ctx);
        if (at == PLAT_ATTR_INVALID) { snprintf(why, (size_t)cap, "Can't find \"%s\".", v); return false; }
        if (a->type == CMD_ARG_FOLDER && !(at & PLAT_ATTR_DIRECTORY)) {
            snprintf(why, (size_t)cap, "\"%s\" isn't a folder.", v);
            return false;
        }
        return true;
    }
    case CMD_ARG_URL:
        if (is_url(v)) return true;
        snprintf(why, (size_t)cap, "\"%s\" isn't a link. Enter a link such as https://example.com/file.", v);
        return false;
    case CMD_ARG_NUMBER:
        if (is_number(v)) return true;
        snprintf(why, (size_t)cap, "\"%s\" isn't a number.", v);
        return false;
    case CMD_ARG_DURATION:
        if (cmd_duration(v, &secs)) return true;
        snprintf(why, (size_t)cap, "\"%s\" isn't a time. Enter 90s, 5m, 1h30m or 1:30.", v);
        return false;
    case CMD_ARG_PEER:
        snprintf(why, (size_t)cap, "No computers are paired yet. Paired computers come with Conqueror network.");
        return false;
    case CMD_ARG_CHOICE:
        for (int i = 0; a->choices && a->choices[i]; i++)
            if (strlen(a->choices[i]) == strlen(v) && starts_ci(a->choices[i], v)) return true;
        snprintf(why, (size_t)cap, "\"%s\" isn't a choice for %s.", v, a->name);
        return false;
    }
    return true;
}

/* ---- parse ----------------------------------------------------------------------------------------------------- */

static void fail(CmdParse *o, CmdStatus s, int at, const char *fmt, const char *a, const char *b) {
    o->status = s;
    o->error_at = at;
    snprintf(o->error, sizeof o->error, fmt, a ? a : "", b ? b : "");
}

bool cmd_parse(const char *line, const CmdContext *ctx, CmdParse *out) {
    memset(out, 0, sizeof *out);
    out->error_at = -1;
    int starts[16], lens[16];
    out->commands = cmd_split(line, starts, lens, 16);
    out->review = out->commands > 1 || strchr(line, '\n') || strchr(line, '\r');
    if (!out->commands) { out->status = CMD_EMPTY; return false; }

    /* the first command, into buf as NUL-separated words */
    static char text[CMD_LINE_MAX];
    int n = lens[0];
    if (n > CMD_LINE_MAX - 1) { fail(out, CMD_TOO_MANY, starts[0], "The command is too long.", 0, 0); return false; }
    memcpy(text, line + starts[0], (size_t)n);
    text[n] = 0;
    const char *p = text;
    if (*p == ':') p++;
    p = skip_space(p);
    if (!*p) { out->status = CMD_EMPTY; return false; }

    const char *words[CMD_MAX_ARGS + 2];
    int at[CMD_MAX_ARGS + 2], count = 0;
    int q = 0;   /* the last word has quotes */
    char *b = out->buf, *end = out->buf + sizeof out->buf;
    while (*p) {
        if (count == CMD_MAX_ARGS + 2) { fail(out, CMD_TOO_MANY, starts[0] + (int)(p - text), "Too many words.", 0, 0); return false; }
        int pos = starts[0] + (int)(p - text);
        const char *e = word(p, b, (int)(end - b), &q);
        if (!e) { fail(out, CMD_BAD_QUOTE, pos, "A quote (\") isn't closed.", 0, 0); return false; }
        words[count] = b;
        at[count++] = pos;
        b += strlen(b) + 1;
        if (b >= end) { fail(out, CMD_TOO_MANY, pos, "The command is too long.", 0, 0); return false; }
        p = skip_space(e);
    }

    /* an @peer suffix: a paired computer runs the command. A rule uses :on COMPUTER COMMAND, which shows in the
       dry run of the rule. */
    CmdContext peer_ctx;
    if (count > 1 && words[count - 1][0] == '@' && !q) {   /* "@types" in quotes is a name */
        if (ctx && ctx->syntax_only) {
            fail(out, CMD_NO_PEERS, at[count - 1], "A rule can't use %s. To run a command on a paired computer, use :on COMPUTER COMMAND.",
                 words[count - 1], 0);
            return false;
        }
        if (!words[count - 1][1]) {
            fail(out, CMD_NO_PEERS, at[count - 1], "Enter the name of a paired computer after @.", 0, 0);
            return false;
        }
        snprintf(out->peer, sizeof out->peer, "%s", words[count - 1] + 1);
        count--;
        if (ctx) { peer_ctx = *ctx; peer_ctx.syntax_only = true; ctx = &peer_ctx; }
    }

    char name[64];
    snprintf(name, sizeof name, "%s", words[0]);
    for (char *c = name; *c; c++) *c = (char)tolower((unsigned char)*c);
    int first = 1;
    const CmdDef *d = NULL;
    if (cmd_has_subs(name)) {
        if (count > 1) {
            char sub[64];
            snprintf(sub, sizeof sub, "%s", words[1]);
            for (char *c = sub; *c; c++) *c = (char)tolower((unsigned char)*c);
            d = cmd_find(name, sub);
            if (d) first = 2;
        }
        if (!d) d = cmd_find(name, NULL);   /* a command that also works without a subcommand */
        if (!d) {
            if (count > 1) {
                fail(out, CMD_UNKNOWN_SUB, at[1], "", 0, 0);
                snprintf(out->error, sizeof out->error, ":%s has no \"%s\". Enter :help %s.", name, words[1], name);
            } else {
                fail(out, CMD_NEEDS_SUB, at[0], ":%s needs one more word. Enter :help %s.", name, name);
            }
            return false;
        }
    } else {
        d = cmd_find(name, NULL);
        if (!d) {
            fail(out, CMD_UNKNOWN, at[0], "There's no command :%s. Enter :help for the list.", name, 0);
            return false;
        }
    }
    out->def = d;

    /* the arguments */
    int ai = 0;
    char why[200];
    for (int w = first; w < count; w++) {
        if (ai >= d->arg_count) {
            fail(out, CMD_TOO_MANY, at[w], "", 0, 0);
            snprintf(out->error, sizeof out->error, ":%s%s%s takes no more words here.", d->name, d->sub ? " " : "",
                     d->sub ? d->sub : "");
            return false;
        }
        const CmdArg *a = &d->args[ai];
        if (!check_arg(a, words[w], ctx, why, sizeof why)) {
            out->status = CMD_BAD_ARG;
            out->error_at = at[w];
            snprintf(out->error, sizeof out->error, "%s", why);
            return false;
        }
        if (out->argc == CMD_MAX_ARGS) { fail(out, CMD_TOO_MANY, at[w], "Too many words.", 0, 0); return false; }
        if (a->type == CMD_ARG_CHOICE)   /* the spelling of the table: the commands compare with it */
            for (int c = 0; a->choices && a->choices[c]; c++)
                if (strlen(a->choices[c]) == strlen(words[w]) && starts_ci(a->choices[c], words[w]))
                    memcpy(out->buf + (words[w] - out->buf), a->choices[c], strlen(words[w]));
        out->argv[out->argc++] = words[w];
        if (!a->many) ai++;
        else if (w == count - 1) ai++;
    }
    for (int k = ai; k < d->arg_count; k++) {
        const CmdArg *a = &d->args[k];
        if (a->optional || (a->many && out->argc > k)) continue;
        if ((d->flags & CMD_SELECTION) && (a->type == CMD_ARG_PATH) && a->many) continue;
        out->status = CMD_MISSING_ARG;
        out->error_at = (int)strlen(line);
        snprintf(out->error, sizeof out->error, "Enter %s: %s.", a->name, type_word(a->type));
        return false;
    }
    out->status = CMD_OK;
    return true;
}

/* ---- help ------------------------------------------------------------------------------------------------------ */

void cmd_usage(const CmdDef *d, char *out, int cap) {
    int n = snprintf(out, (size_t)cap, ":%s%s%s", d->name ? d->name : "", d->sub ? " " : "", d->sub ? d->sub : "");
    for (int i = 0; i < d->arg_count && n < cap; i++) {
        const CmdArg *a = &d->args[i];
        bool opt = a->optional || (a->many && (d->flags & CMD_SELECTION));
        n += snprintf(out + n, (size_t)(cap - n), " %s%s%s%s", opt ? "[" : "<", a->name, a->many ? "..." : "", opt ? "]" : ">");
    }
}

bool cmd_help(const char *name, char *out, int cap) {
    int n = 0;
    out[0] = 0;
    char u[256];
    if (!name || !name[0]) {
        n += snprintf(out + n, (size_t)(cap - n), "Commands (enter :help <command> for more):\n");
        for (int i = 0; i < ALL && n < cap; i++) {
            const CmdDef *d = D(i);
            if (!on_line(d)) continue;
            bool seen = false;   /* one line per name */
            for (int j = 0; j < i && !seen; j++) seen = on_line(D(j)) && !strcmp(D(j)->name, d->name);
            if (seen) continue;
            if (cmd_has_subs(d->name)) snprintf(u, sizeof u, ":%s ...", d->name);
            else cmd_usage(d, u, sizeof u);
            n += snprintf(out + n, (size_t)(cap - n), "%s  %s\n", u, d->sub ? "" : d->help);
        }
        return true;
    }
    bool any = false;
    for (int i = 0; i < ALL && n < cap; i++) {
        const CmdDef *d = D(i);
        if (!on_line(d) || strlen(d->name) != strlen(name) || !starts_ci(d->name, name)) continue;
        cmd_usage(d, u, sizeof u);
        n += snprintf(out + n, (size_t)(cap - n), "%s  %s%s\n", u, d->help,
                      (d->flags & CMD_CHANGES_FILES) ? " It changes files, so it shows what it will do first." : "");
        for (int k = 0; k < d->arg_count && n < cap; k++) {
            const CmdArg *a = &d->args[k];
            if (a->type != CMD_ARG_CHOICE || !a->choices) continue;
            n += snprintf(out + n, (size_t)(cap - n), "    %s:", a->name);
            for (int c = 0; a->choices[c] && n < cap; c++) n += snprintf(out + n, (size_t)(cap - n), " %s", a->choices[c]);
            if (n < cap) n += snprintf(out + n, (size_t)(cap - n), "\n");
        }
        any = true;
    }
    return any;
}

/* ---- completion ------------------------------------------------------------------------------------------------ */

void cmd_cursor(const char *line, CmdCursor *out) {
    memset(out, 0, sizeof *out);
    /* the last command of the text starts after the last ";" (outside quotes) or line break */
    int base = 0;
    bool quote = false;
    for (int i = 0; line[i]; i++) {
        if (line[i] == '"') quote = !quote;
        else if ((line[i] == ';' && !quote) || line[i] == '\n' || line[i] == '\r') { base = i + 1; quote = false; }
    }
    const char *p = skip_space(line + base);
    if (*p == ':') p++;
    p = skip_space(p);

    /* the words before the last one, then the last one (the word at the cursor) */
    char words[CMD_MAX_ARGS + 2][256];
    int count = 0;
    for (;;) {
        if (!*p) { out->word[0] = 0; out->word_start = (int)strlen(line); break; }
        int q;
        char w[1024];
        const char *e = word(p, w, sizeof w, &q);
        if (!e || !*e) {   /* the word at the end (or an open quote): the one to complete */
            snprintf(out->word, sizeof out->word, "%s", w);
            out->word_start = (int)(p - line);
            break;
        }
        if (count < CMD_MAX_ARGS + 2) snprintf(words[count++], sizeof words[0], "%s", w);
        p = skip_space(e);
    }

    if (count == 0) { out->part = CMD_PART_NAME; return; }
    char name[64];
    snprintf(name, sizeof name, "%s", words[0]);
    for (char *c = name; *c; c++) *c = (char)tolower((unsigned char)*c);
    snprintf(out->name, sizeof out->name, "%s", name);
    int first = 1;
    const CmdDef *d = NULL;
    if (cmd_has_subs(name)) {
        if (count == 1) {
            out->part = CMD_PART_SUB;
            d = cmd_find(name, NULL);
            if (!d || !out->word[0]) return;   /* still a subcommand, or the first argument of the plain one */
            for (int i = 0; i < ALL; i++)   /* a word that starts a subcommand: complete as a subcommand */
                if (on_line(D(i)) && D(i)->sub && !strcmp(D(i)->name, name) &&
                    starts_ci(D(i)->sub, out->word)) return;
            first = 1;
        } else {
            char sub[64];
            snprintf(sub, sizeof sub, "%s", words[1]);
            for (char *c = sub; *c; c++) *c = (char)tolower((unsigned char)*c);
            d = cmd_find(name, sub);
            if (d) first = 2;
            else d = cmd_find(name, NULL);
        }
    } else {
        d = cmd_find(name, NULL);
    }
    if (!d) { out->part = CMD_PART_NONE; return; }
    out->part = CMD_PART_ARG;
    out->def = d;
    int ai = 0;
    for (int w = first; w < count && ai < d->arg_count; w++)
        if (!d->args[ai].many) ai++;
    out->arg_index = ai;
    out->arg = ai < d->arg_count ? &d->args[ai] : NULL;
}

int cmd_match_names(const char *prefix, const CmdDef **out, int max) {
    int n = 0;
    for (int i = 0; i < ALL && n < max; i++) {
        const CmdDef *d = D(i);
        if (!on_line(d) || !starts_ci(d->name, prefix)) continue;
        bool seen = false;
        for (int j = 0; j < n && !seen; j++) seen = !strcmp(out[j]->name, d->name);
        if (!seen) out[n++] = d;
    }
    return n;
}

int cmd_match_subs(const char *name, const char *prefix, const CmdDef **out, int max) {
    int n = 0;
    for (int i = 0; i < ALL && n < max; i++) {
        const CmdDef *d = D(i);
        if (on_line(d) && d->sub && !strcmp(d->name, name) && starts_ci(d->sub, prefix)) out[n++] = d;
    }
    return n;
}

int cmd_match_choices(const CmdArg *a, const char *prefix, const char **out, int max) {
    int n = 0;
    for (int i = 0; a && a->choices && a->choices[i] && n < max; i++)
        if (starts_ci(a->choices[i], prefix)) out[n++] = a->choices[i];
    return n;
}

void cmd_complete(const char *line, const CmdCursor *c, const char *with, bool open, char *out, int cap) {
    int keep = c->word_start;
    if (keep > (int)strlen(line)) keep = (int)strlen(line);
    if (keep >= cap) keep = cap - 1;
    memcpy(out, line, (size_t)keep);
    out[keep] = 0;
    bool quote = with[0] == '@' || strchr(with, ' ') != NULL || strchr(with, '\t') != NULL || strchr(with, ';') != NULL;
    snprintf(out + keep, (size_t)(cap - keep), quote ? (open ? "\"%s" : "\"%s\" ") : (open ? "%s" : "%s "), with);
}

/* ---- placeholders ---------------------------------------------------------------------------------------------- */

bool cmd_has_placeholders(const char *line) {
    return strstr(line, "{sel}") || strstr(line, "{dir}") || strstr(line, "{clip}");
}

/* A value can't hold a quote: the words have no escapes, so a quote would end the word and let the rest of the value
 * become words or commands of its own. */
static bool quotable(const char *s, const char *name, char *err, int err_cap) {
    if (!strchr(s, '"')) return true;
    snprintf(err, (size_t)err_cap, "%s has a quote (\"), and a command can't hold one.", name);
    return false;
}

/* inside: the placeholder is already inside quotes of the user, so it gets none. */
static int put_quoted(char *out, int n, int cap, const char *s, bool inside) {
    bool q = !inside && (s[0] == '@' || strpbrk(s, " \t;") != NULL);
    return n + snprintf(out + n, (size_t)(cap > n ? cap - n : 0), q ? "\"%s\"" : "%s", s);
}

bool cmd_expand(const char *line, const CmdContext *ctx, char *out, int cap, char *err, int err_cap) {
    int n = 0;
    if (err_cap > 0) err[0] = 0;
    bool inq = false;   /* the text so far has an open quote */
    const char *p = line;
    for (; *p && n < cap - 1;) {
        if (!strncmp(p, "{sel}", 5)) {
            if (!ctx || ctx->sel_count <= 0) { snprintf(err, (size_t)err_cap, "{sel} has no value. Select items first."); return false; }
            if (ctx->sel_over) { snprintf(err, (size_t)err_cap, "{sel} has more than 256 items."); return false; }
            for (int i = 0; i < ctx->sel_count; i++) {
                if (!quotable(ctx->sel[i], "{sel}", err, err_cap)) return false;
                if (i) n += snprintf(out + n, (size_t)(cap > n ? cap - n : 0), " ");
                n = put_quoted(out, n, cap, ctx->sel[i], inq);
            }
            p += 5;
        } else if (!strncmp(p, "{dir}", 5)) {
            if (!ctx || !ctx->dir || !ctx->dir[0]) { snprintf(err, (size_t)err_cap, "{dir} has no value. Open a folder first."); return false; }
            if (!quotable(ctx->dir, "{dir}", err, err_cap)) return false;
            n = put_quoted(out, n, cap, ctx->dir, inq);
            p += 5;
        } else if (!strncmp(p, "{clip}", 6)) {
            if (!ctx || !ctx->clip || !ctx->clip[0]) { snprintf(err, (size_t)err_cap, "{clip} has no value because the clipboard has no text."); return false; }
            char first[CMD_LINE_MAX];
            int k = 0;
            while (ctx->clip[k] && ctx->clip[k] != '\n' && ctx->clip[k] != '\r' && k < CMD_LINE_MAX - 1) { first[k] = ctx->clip[k]; k++; }
            first[k] = 0;
            if (ctx->clip[k]) { snprintf(err, (size_t)err_cap, "{clip} has more than one line. Copy one line."); return false; }
            if (!quotable(first, "{clip}", err, err_cap)) return false;
            n = put_quoted(out, n, cap, first, inq);
            p += 6;
        } else {
            if (*p == '"') inq = !inq;
            else if (*p == '\n' || *p == '\r') inq = false;
            out[n++] = *p++;
        }
    }
    /* The loop also stops at a full buffer with input left: that text would be cut. */
    if (*p || n >= cap) { snprintf(err, (size_t)err_cap, "The command is too long."); out[cap - 1] = 0; return false; }
    out[n] = 0;
    return true;
}
