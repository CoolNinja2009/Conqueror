/* rules.c: the rule model (see rules.h and docs/plans/m11-rules-engine.md).
 *
 * The YAML text goes through the libyaml event parser into a small tree of our own (YNode), with the limits of the
 * plan. A second step makes Rule structures from the tree and checks them. Nothing here runs a command. */
#include "rules.h"
#include "words.h"

#include "plat/plat_hotkey.h"
#include "plat/plat_proc.h"
#include "plat/plat_time.h"
#include "util.h"
#include "watch.h"

#include "yaml.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

/* ---- small helpers --------------------------------------------------------------------------------------------- */

static char *sndup(const char *s, size_t n) {
    char *p = malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}
static char *sdup(const char *s) { return sndup(s, strlen(s)); }

static bool ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
    return !*a && !*b;
}

static void lower_inplace(char *s) { for (; *s; s++) *s = (char)tolower((unsigned char)*s); }

static const char *skip_ws(const char *s) { while (*s == ' ' || *s == '\t') s++; return s; }

typedef struct Buf { char *p; size_t n, cap; } Buf;

static void bput(Buf *b, const char *fmt, ...) {
    va_list ap;
    for (;;) {
        va_start(ap, fmt);
        int k = vsnprintf(b->p ? b->p + b->n : NULL, b->cap - b->n, fmt, ap);
        va_end(ap);
        if (k < 0) return;
        if (b->p && b->n + (size_t)k < b->cap) { b->n += (size_t)k; return; }
        size_t nc = b->cap ? b->cap * 2 : 256;
        while (nc < b->n + (size_t)k + 1) nc *= 2;
        char *np = realloc(b->p, nc);
        if (!np) return;
        b->p = np;
        b->cap = nc;
    }
}
/* A string with its length in front, so that no text can look like the next field. */
static void bstr(Buf *b, const char *s) { bput(b, "%d:%s;", (int)strlen(s ? s : ""), s ? s : ""); }

/* ---- tree of the YAML text ------------------------------------------------------------------------------------- */

enum { Y_SCALAR, Y_SEQ, Y_MAP };

typedef struct YNode {
    int kind;
    int line, col;                  /* 1-based */
    char *val;                      /* Y_SCALAR */
    struct YNode **kid;             /* Y_SEQ: the items. Y_MAP: key, value, key, value... */
    int n, cap;
} YNode;

static void y_free(YNode *n) {
    if (!n) return;
    for (int i = 0; i < n->n; i++) y_free(n->kid[i]);
    free(n->kid);
    free(n->val);
    free(n);
}

static bool y_add(YNode *parent, YNode *kid) {
    if (parent->n == parent->cap) {
        int nc = parent->cap ? parent->cap * 2 : 4;
        YNode **k = realloc(parent->kid, (size_t)nc * sizeof *k);
        if (!k) return false;
        parent->kid = k;
        parent->cap = nc;
    }
    parent->kid[parent->n++] = kid;
    return true;
}

static const char *sval(const YNode *n) { return n && n->kind == Y_SCALAR ? n->val : NULL; }

static YNode *map_get(const YNode *m, const char *key) {
    for (int i = 0; i + 1 < m->n; i += 2)
        if (m->kid[i]->kind == Y_SCALAR && ieq(m->kid[i]->val, key)) return m->kid[i + 1];
    return NULL;
}

/* ---- issues ---------------------------------------------------------------------------------------------------- */

typedef struct Ctx {
    RuleSet *set;
    const char *file;
    char rule[128];
    int errors;                     /* errors of the rule that is read now */
} Ctx;

static void issue_at(Ctx *c, int line, int col, RuleIssueKind kind, bool warn, const char *fmt, ...) {
    RuleSet *s = c->set;
    if (s->issue_count == s->issue_cap) {
        int nc = s->issue_cap ? s->issue_cap * 2 : 8;
        RuleIssue *p = realloc(s->issues, (size_t)nc * sizeof *p);
        if (!p) return;
        s->issues = p;
        s->issue_cap = nc;
    }
    RuleIssue *i = &s->issues[s->issue_count++];
    memset(i, 0, sizeof *i);
    snprintf(i->file, sizeof i->file, "%s", c->file);
    snprintf(i->rule, sizeof i->rule, "%s", c->rule);
    i->line = line;
    i->column = col;
    i->kind = kind;
    i->warning = warn;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(i->text, sizeof i->text, fmt, ap);
    va_end(ap);
    if (!warn) c->errors++;
}
#define ERR_AT(c, n, kind, ...) issue_at((c), (n) ? (n)->line : 0, (n) ? (n)->col : 0, (kind), false, __VA_ARGS__)
#define WARN_AT(c, n, kind, ...) issue_at((c), (n) ? (n)->line : 0, (n) ? (n)->col : 0, (kind), true, __VA_ARGS__)

int rules_error_count(const RuleSet *set) {
    int n = 0;
    for (int i = 0; i < set->issue_count; i++) if (!set->issues[i].warning) n++;
    return n;
}

/* ---- hooks ----------------------------------------------------------------------------------------------------- */

static RulesTagReader tag_reader;
void rules_set_tag_reader(RulesTagReader fn) { tag_reader = fn; }

/* ---- script names ---------------------------------------------------------------------------------------------- */

bool rules_script_name_ok(const char *name) {
    if (!name) return false;
    size_t n = strlen(name), chars = 0;
    if (n < 5 || name[n - 4] != '.' || tolower((unsigned char)name[n - 3]) != 'l' ||
        tolower((unsigned char)name[n - 2]) != 'u' || tolower((unsigned char)name[n - 1]) != 'a')
        return false;
    if (strstr(name, "..")) return false;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        /* \ / : and the other characters that a Windows file name can't have. */
        if (*p < 0x20 || strchr("\\/:*?\"<>|", *p)) return false;
        if ((*p & 0xC0) != 0x80) chars++;   /* count UTF-8 characters, not bytes */
    }
    if (chars > 100) return false;
    /* Windows removes a space or a dot at the end of a name, and a name that starts with a space is a trap. */
    if (name[0] == ' ' || name[0] == '.') return false;
    return true;
}

/* ---- paths ----------------------------------------------------------------------------------------------------- */

static bool is_abs(const char *s) {
    return plat_is_abs8(s);
}

/* %NAME% expanded. A text that has none is copied. */
static char *expand_env(const char *s) {
    if (!strchr(s, '%')) return sdup(s);
    static wchar_t w[4200], o[4200];
    w_from_u8(w, countof(w), s, -1);
    int n = plat_env_expand(w, o, countof(o));
    if (n <= 0) return sdup(s);
    char *u = malloc((size_t)n * 3 + 4);
    if (!u) return NULL;
    u8_from_w(u, n * 3 + 4, o, -1);
    return u;
}

/* The full path without a trailing backslash (a root keeps it). Does not touch the disk. */
static char *norm_path(const char *s) {
    wchar_t w[4200], o[4200];
    w_from_u8(w, countof(w), s, -1);
    if (!path_normalize(o, countof(o), w)) return sdup(s);
    char *u = malloc(countof(o) * 3);
    if (!u) return NULL;
    u8_from_w(u, countof(o) * 3, o, -1);
    return u;
}

static const char *leaf_of(const char *p) {
    const char *l = p;
    for (; *p; p++) if (plat_is_sep(*p)) l = p + 1;
    return l;
}

/* ---- hotkeys --------------------------------------------------------------------------------------------------- */

static const struct { const char *name; uint32_t key; } key_names[] = {
    { "Space", PLAT_KEY_SPACE }, { "Enter", PLAT_KEY_ENTER }, { "Tab", PLAT_KEY_TAB }, { "Esc", PLAT_KEY_ESC },
    { "Insert", PLAT_KEY_INSERT }, { "Delete", PLAT_KEY_DELETE }, { "Home", PLAT_KEY_HOME }, { "End", PLAT_KEY_END },
    { "PageUp", PLAT_KEY_PAGE_UP }, { "PageDown", PLAT_KEY_PAGE_DOWN }, { "Up", PLAT_KEY_UP },
    { "Down", PLAT_KEY_DOWN }, { "Left", PLAT_KEY_LEFT }, { "Right", PLAT_KEY_RIGHT },
    /* other spellings, for the keys text of the registry */
    { "Escape", PLAT_KEY_ESC }, { "Return", PLAT_KEY_ENTER }, { "Del", PLAT_KEY_DELETE }, { "Ins", PLAT_KEY_INSERT },
    { "PgUp", PLAT_KEY_PAGE_UP }, { "PgDn", PLAT_KEY_PAGE_DOWN },
};

static bool key_parse(const char *t, uint32_t *key) {
    if (t[0] && !t[1] && isalnum((unsigned char)t[0])) { *key = (uint32_t)toupper((unsigned char)t[0]); return true; }
    if ((t[0] == 'f' || t[0] == 'F') && isdigit((unsigned char)t[1])) {
        char *end;
        long n = strtol(t + 1, &end, 10);
        if (*end == 0 && n >= 1 && n <= 24) { *key = PLAT_KEY_F1 + (uint32_t)(n - 1); return true; }
        return false;
    }
    for (size_t i = 0; i < sizeof key_names / sizeof *key_names; i++)
        if (ieq(t, key_names[i].name)) { *key = key_names[i].key; return true; }
    return false;
}

bool rules_hotkey_parse(const char *text, uint32_t *mods, uint32_t *key, char *err, int err_cap) {
    char buf[128];
    snprintf(buf, sizeof buf, "%s", text);
    uint32_t m = 0, k = 0;
    char *tok = buf;
    for (;;) {
        char *plus = strchr(tok, '+');
        if (plus) *plus = 0;
        char *a = (char *)skip_ws(tok);
        char *e = a + strlen(a);
        while (e > a && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        uint32_t bit = 0;
        if (ieq(a, "ctrl") || ieq(a, "control")) bit = PLAT_MOD_CTRL;
        else if (ieq(a, "alt")) bit = PLAT_MOD_ALT;
        else if (ieq(a, "shift")) bit = PLAT_MOD_SHIFT;
        else if (ieq(a, "win") || ieq(a, "windows")) bit = PLAT_MOD_WIN;
        if (bit) {
            if (k) { snprintf(err, (size_t)err_cap, "Put the key last in a hotkey, after the Ctrl, Alt, Shift or Win words."); return false; }
            if (m & bit) { snprintf(err, (size_t)err_cap, "A hotkey can't have \"%s\" two times.", a); return false; }
            m |= bit;
        } else {
            if (k) { snprintf(err, (size_t)err_cap, "A hotkey has one key only."); return false; }
            if (!key_parse(a, &k)) {
                snprintf(err, (size_t)err_cap, "\"%s\" isn't a key. Use A to Z, 0 to 9, F1 to F24, Space, Enter, Tab, Esc, Insert, Delete, Home, End, PageUp, PageDown or an arrow.", a);
                return false;
            }
        }
        if (!plus) break;
        tok = plus + 1;
    }
    if (!k) { snprintf(err, (size_t)err_cap, "A hotkey needs a key, such as Ctrl+Alt+I."); return false; }
    if (!(m & (PLAT_MOD_CTRL | PLAT_MOD_ALT | PLAT_MOD_WIN))) {
        snprintf(err, (size_t)err_cap, "A hotkey needs Ctrl, Alt or Win, or a key of an app would stop working.");
        return false;
    }
    *mods = m;
    *key = k;
    return true;
}

void rules_hotkey_text(uint32_t mods, uint32_t key, char *out, int cap) {
    char k[16] = "?";
    if ((key >= '0' && key <= '9') || (key >= 'A' && key <= 'Z')) snprintf(k, sizeof k, "%c", (int)key);
    else if (key >= PLAT_KEY_F1 && key <= PLAT_KEY_F24) snprintf(k, sizeof k, "F%u", (unsigned)(key - PLAT_KEY_F1 + 1));
    else for (size_t i = 0; i < sizeof key_names / sizeof *key_names; i++)
        if (key_names[i].key == key) { snprintf(k, sizeof k, "%s", key_names[i].name); break; }
    snprintf(out, (size_t)cap, "%s%s%s%s%s", (mods & PLAT_MOD_CTRL) ? "Ctrl+" : "", (mods & PLAT_MOD_ALT) ? "Alt+" : "",
             (mods & PLAT_MOD_SHIFT) ? "Shift+" : "", (mods & PLAT_MOD_WIN) ? "Win+" : "", k);
}

/* ---- dates ----------------------------------------------------------------------------------------------------- */

static long days_from_civil(long y, int m, int d) {
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    long yoe = y - era * 400;
    long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void civil_from_days(long z, int *y, int *m, int *d) {
    z += 719468;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    long doe = z - era * 146097;
    long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long yy = yoe + era * 400;
    long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yy + (*m <= 2));
}

static int weekday_of(long days) { return (int)((((days + 4) % 7) + 7) % 7); }   /* 0 = Sunday */

static long floor_div(long a, long b) { long q = a / b; return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q; }

uint64_t rules_next_time(const RuleTrigger *t, uint64_t now) {
    if (!t || t->kind != RULE_TRIG_SCHEDULE) return 0;
    if (t->sched == RULE_SCHED_EVERY) return now + (uint64_t)t->interval_s * PLAT_FILETIME_PER_SECOND;
    PlatDate ld;
    if (!plat_time_to_local(now, &ld)) return 0;
    long day0 = days_from_civil(ld.year, ld.month, ld.day);
    if (t->sched == RULE_SCHED_HOURLY) {
        for (int k = 1; k <= 50; k++) {
            long tot = day0 * 24 + ld.hour + k;
            long day = floor_div(tot, 24);
            PlatDate c = { 0 };
            civil_from_days(day, &c.year, &c.month, &c.day);
            c.weekday = weekday_of(day);
            c.hour = (int)(tot - day * 24);
            uint64_t ft;
            if (plat_time_from_local(&c, &ft) && ft > now) return ft;
        }
        return 0;
    }
    for (int i = 0; i < 400; i++) {
        long day = day0 + i;
        int y, m, d;
        civil_from_days(day, &y, &m, &d);
        int wd = weekday_of(day);
        bool ok = false;
        switch (t->sched) {
        case RULE_SCHED_DAILY: ok = true; break;
        case RULE_SCHED_WEEKDAYS: ok = wd >= 1 && wd <= 5; break;
        case RULE_SCHED_WEEKLY: ok = (t->weekdays >> wd) & 1u; break;
        case RULE_SCHED_MONTHLY: ok = d == t->month_day; break;
        default: break;
        }
        if (!ok) continue;
        PlatDate c = { y, m, d, wd, t->hour, t->minute, 0, 0 };
        uint64_t ft;
        if (plat_time_from_local(&c, &ft) && ft > now) return ft;
    }
    return 0;
}

/* ---- globs and lists ------------------------------------------------------------------------------------------- */

static wchar_t *wlower_dup(const char *u8) {
    size_t n = strlen(u8) + 1;
    wchar_t *w = malloc(n * sizeof *w);
    if (!w) return NULL;
    w_from_u8(w, (int)n, u8, -1);
    for (wchar_t *p = w; *p; p++) *p = (wchar_t)towlower(*p);
    return w;
}

/* p: the pattern and s: the text, both lower case. * and ? only. */
static bool glob_w(const wchar_t *p, const wchar_t *s) {
    const wchar_t *star = NULL, *ss = NULL;
    while (*s) {
        if (*p == L'*') { star = p++; ss = s; }
        else if (*p == L'?' || *p == *s) { p++; s++; }
        else if (star) { p = star + 1; s = ++ss; }
        else return false;
    }
    while (*p == L'*') p++;
    return !*p;
}

static bool glob_any(wchar_t *const *globs, int n, const char *u8) {
    wchar_t *w = wlower_dup(u8);
    if (!w) return false;
    bool hit = false;
    for (int i = 0; i < n && !hit; i++) hit = glob_w(globs[i], w);
    free(w);
    return hit;
}

/* ---- conditions ------------------------------------------------------------------------------------------------ */

enum { TG_NONE, TG_FILE, TG_FOLDER, TG_VIDEO, TG_IMAGE, TG_AUDIO, TG_DOCUMENT, TG_ARCHIVE };

static const char *const group_names[] = { "", "file", "folder", "video", "image", "audio", "document", "archive" };
static const char *const image_exts[] = { "jpg", "jpeg", "png", "gif", "bmp", "webp", "tif", "tiff", "heic", "heif", "avif",
                                          "svg", "ico", "raw", "dng", "cr2", "nef", "arw", NULL };
static const char *const audio_exts[] = { "mp3", "flac", "wav", "ogg", "opus", "m4a", "aac", "wma", "aiff", NULL };
static const char *const doc_exts[] = { "pdf", "doc", "docx", "xls", "xlsx", "ppt", "pptx", "odt", "ods", "odp", "txt",
                                        "rtf", "md", "csv", "epub", NULL };
static const char *const archive_exts[] = { "zip", "7z", "rar", "tar", "gz", "tgz", "bz2", "xz", "zst", "cab", "iso", NULL };

static bool in_list(const char *const *list, const char *ext) {
    for (; *list; list++) if (ieq(*list, ext)) return true;
    return false;
}

static void cond_free(RuleCond *c) {
    if (!c) return;
    for (int i = 0; i < c->nkids; i++) cond_free(c->kids[i]);
    free(c->kids);
    for (int i = 0; c->globs && i < c->nstrs; i++) free(c->globs[i]);
    free(c->globs);
    for (int i = 0; c->strs && i < c->nstrs; i++) free(c->strs[i]);
    free(c->strs);
    free(c);
}

static RuleCond *cond_new(RuleCondKind k, int line) {
    RuleCond *c = calloc(1, sizeof *c);
    if (c) { c->kind = k; c->line = line; }
    return c;
}

static void cond_kid(RuleCond *p, RuleCond *k) {
    if (!k) return;
    RuleCond **n = realloc(p->kids, (size_t)(p->nkids + 1) * sizeof *n);
    if (!n) { cond_free(k); return; }
    p->kids = n;
    p->kids[p->nkids++] = k;
}

/* A scalar or a list of scalars into c->strs. lower: fold to lower case. dots: remove a leading dot. */
static bool read_list(Ctx *c, const YNode *n, RuleCond *cond, const char *what, bool lower, bool dots, bool globs) {
    const YNode *one[1] = { n };
    const YNode *const *items = one;
    int count = 1;
    if (n->kind == Y_SEQ) { items = (const YNode *const *)n->kid; count = n->n; }
    else if (n->kind == Y_MAP) { ERR_AT(c, n, RULE_ISSUE_FORMAT, "%s needs a value or a list of values.", what); return false; }
    if (count == 0) { ERR_AT(c, n, RULE_ISSUE_FORMAT, "%s needs at least one value.", what); return false; }
    for (int i = 0; i < count; i++) {
        const char *v = sval(items[i]);
        if (!v || !*v) { ERR_AT(c, items[i], RULE_ISSUE_FORMAT, "%s needs words, not lists or empty values.", what); return false; }
        if (dots && *v == '.') v++;
        char *s = sdup(v);
        if (!s) return false;
        if (lower) lower_inplace(s);
        char **ns = realloc(cond->strs, (size_t)(cond->nstrs + 1) * sizeof *ns);
        if (!ns) { free(s); return false; }
        cond->strs = ns;
        if (globs) {
            wchar_t **ng = realloc(cond->globs, (size_t)(cond->nstrs + 1) * sizeof *ng);
            if (!ng) { free(s); return false; }
            cond->globs = ng;
            cond->globs[cond->nstrs] = wlower_dup(v);
        }
        cond->strs[cond->nstrs++] = s;
    }
    return true;
}

static bool parse_num(const char **pp, double *v) {
    const char *p = *pp;
    if (!isdigit((unsigned char)*p)) return false;
    double x = 0;
    while (isdigit((unsigned char)*p)) x = x * 10 + (*p++ - '0');
    if (*p == '.' && isdigit((unsigned char)p[1])) {
        p++;
        double f = 0.1;
        while (isdigit((unsigned char)*p)) { x += (*p++ - '0') * f; f /= 10; }
    }
    *v = x;
    *pp = p;
    return true;
}

/* "10 MB": a number and a unit (decimal: KB, MB, GB, TB; binary: KiB, MiB, GiB, TiB; or B or nothing). */
static bool parse_bytes(const char **pp, uint64_t *out) {
    const char *p = skip_ws(*pp);
    double v;
    if (!parse_num(&p, &v)) return false;
    p = skip_ws(p);
    char u[8];
    int n = 0;
    while (isalpha((unsigned char)*p) && n < 7) u[n++] = (char)tolower((unsigned char)*p++);
    u[n] = 0;
    if (isalpha((unsigned char)*p)) return false;
    double mult = 1;
    static const struct { const char *u; double m; } units[] = {
        { "", 1 }, { "b", 1 }, { "kb", 1e3 }, { "mb", 1e6 }, { "gb", 1e9 }, { "tb", 1e12 },
        { "kib", 1024.0 }, { "mib", 1048576.0 }, { "gib", 1073741824.0 }, { "tib", 1099511627776.0 },
    };
    bool found = false;
    for (size_t i = 0; i < sizeof units / sizeof *units; i++)
        if (!strcmp(units[i].u, u)) { mult = units[i].m; found = true; }
    if (!found) return false;
    double total = v * mult;
    if (total > 1.8e19) return false;
    *out = (uint64_t)total;
    *pp = p;
    return true;
}

static bool parse_size(const char *s, RuleCond *c) {
    const char *p = skip_ws(s);
    int op = 0;   /* 1 >, 2 >=, 3 <, 4 <=, 5 = */
    if (p[0] == '>' && p[1] == '=') { op = 2; p += 2; }
    else if (p[0] == '<' && p[1] == '=') { op = 4; p += 2; }
    else if (*p == '>') { op = 1; p++; }
    else if (*p == '<') { op = 3; p++; }
    else if (*p == '=') { op = 5; p++; }
    uint64_t a;
    if (!parse_bytes(&p, &a)) return false;
    p = skip_ws(p);
    if (!op && p[0] == '.' && p[1] == '.') {
        uint64_t b;
        p += 2;
        if (!parse_bytes(&p, &b) || *skip_ws(p) || b < a) return false;
        c->lo = a; c->hi = b; c->has_lo = c->has_hi = true;
        return true;
    }
    if (*p) return false;
    switch (op) {
    case 1: if (a == UINT64_MAX) return false; c->lo = a + 1; c->has_lo = true; break;
    case 2: c->lo = a; c->has_lo = true; break;
    case 3: if (!a) return false; c->hi = a - 1; c->has_hi = true; break;
    case 4: c->hi = a; c->has_hi = true; break;
    case 5: c->lo = c->hi = a; c->has_lo = c->has_hi = true; break;
    default: c->lo = c->hi = a; c->has_lo = c->has_hi = true; break;   /* "10 MB": exactly that */
    }
    return true;
}

/* "30d", "2h", "1h30m", "2w", and the forms of cmd_duration. Gives seconds. */
static bool parse_age(const char *s, double *secs) {
    const char *p = s;
    double total = 0;
    bool any = false;
    while (*p) {
        double v;
        if (!parse_num(&p, &v)) break;
        double unit;
        switch (tolower((unsigned char)*p)) {
        case 's': unit = 1; break;
        case 'm': unit = 60; break;
        case 'h': unit = 3600; break;
        case 'd': unit = 86400; break;
        case 'w': unit = 604800; break;
        default: return cmd_duration(s, secs);
        }
        p++;
        total += v * unit;
        any = true;
    }
    if (!any || *p) return cmd_duration(s, secs);
    *secs = total;
    return true;
}

static bool parse_when(const char *s, RuleCond *c) {
    char buf[96];
    snprintf(buf, sizeof buf, "%s", s);
    char *w[4];
    int n = 0;
    for (char *p = buf; *p && n < 4;) {
        p = (char *)skip_ws(p);
        if (!*p) break;
        w[n++] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = 0;
    }
    if (n < 2) return false;
    if (ieq(w[0], "older") || ieq(w[0], "newer")) {
        int k = 1;
        if (ieq(w[1], "than")) k = 2;
        if (n != k + 1) return false;
        double secs;
        if (!parse_age(w[k], &secs) || secs < 0 || secs > 1e10) return false;
        c->tmode = ieq(w[0], "older") ? 0 : 1;
        c->tval = (uint64_t)(secs * (double)PLAT_FILETIME_PER_SECOND);
        return true;
    }
    if (ieq(w[0], "before") || ieq(w[0], "after")) {
        int y, m, d, hh = 0, mm = 0, used = 0;
        if (sscanf(w[1], "%d-%d-%d%n", &y, &m, &d, &used) != 3 || w[1][used]) return false;
        if (n == 3 && (sscanf(w[2], "%d:%d%n", &hh, &mm, &used) != 2 || w[2][used])) return false;
        if (n > 3 || y < 1700 || y > 9999 || m < 1 || m > 12 || d < 1 || d > 31 || hh < 0 || hh > 23 || mm < 0 || mm > 59) return false;
        PlatDate pd = { y, m, d, 0, hh, mm, 0, 0 };
        uint64_t ft;
        if (!plat_time_from_local(&pd, &ft)) return false;
        c->tmode = ieq(w[0], "before") ? 2 : 3;
        c->tval = ft;
        return true;
    }
    return false;
}

static const char *const cond_keys[] = { "name", "path", "type", "ext", "size", "modified", "created", "tags", "tag",
                                         "from", "peer", "folder", "any", "not", NULL };

/* Reports unknown keys, keys that are not words, and keys that come twice. */
static bool map_keys(Ctx *c, const YNode *m, const char *const *allowed) {
    bool ok = true;
    for (int i = 0; i + 1 < m->n; i += 2) {
        const YNode *k = m->kid[i];
        if (k->kind != Y_SCALAR) { ERR_AT(c, k, RULE_ISSUE_FORMAT, "A key must be a word."); ok = false; continue; }
        bool known = false;
        for (int a = 0; allowed[a]; a++) if (ieq(allowed[a], k->val)) known = true;
        if (!known) { ERR_AT(c, k, RULE_ISSUE_FORMAT, "Unknown key \"%s\".", k->val); ok = false; continue; }
        for (int j = 0; j < i; j += 2)
            if (m->kid[j]->kind == Y_SCALAR && ieq(m->kid[j]->val, k->val)) {
                ERR_AT(c, k, RULE_ISSUE_FORMAT, "The key \"%s\" is there two times.", k->val);
                ok = false;
                break;
            }
    }
    return ok;
}

static RuleCond *parse_cond_map(Ctx *c, const YNode *m);

static RuleCond *parse_cond_node(Ctx *c, const YNode *n) {
    if (n->kind == Y_MAP) return parse_cond_map(c, n);
    if (n->kind == Y_SEQ) {   /* a list of mappings: all of them must match */
        RuleCond *all = cond_new(RC_ALL, n->line);
        if (!all) return NULL;
        for (int i = 0; i < n->n; i++) {
            if (n->kid[i]->kind != Y_MAP) { ERR_AT(c, n->kid[i], RULE_ISSUE_FORMAT, "A condition is a key and a value, such as name: \"*.pdf\"."); continue; }
            cond_kid(all, parse_cond_map(c, n->kid[i]));
        }
        return all;
    }
    ERR_AT(c, n, RULE_ISSUE_FORMAT, "\"if\" needs conditions, such as name: \"*.pdf\".");
    return NULL;
}

static RuleCond *parse_cond_map(Ctx *c, const YNode *m) {
    RuleCond *all = cond_new(RC_ALL, m->line);
    if (!all) return NULL;
    if (!map_keys(c, m, cond_keys)) return all;
    for (int i = 0; i + 1 < m->n; i += 2) {
        const char *key = m->kid[i]->val;
        const YNode *v = m->kid[i + 1];
        RuleCond *k = NULL;
        if (ieq(key, "any")) {
            k = cond_new(RC_ANY, v->line);
            if (!k) continue;
            if (v->kind != Y_SEQ || v->n == 0) { ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"any\" needs a list of conditions."); cond_kid(all, k); continue; }
            for (int j = 0; j < v->n; j++) {
                if (v->kid[j]->kind != Y_MAP) { ERR_AT(c, v->kid[j], RULE_ISSUE_FORMAT, "Each item of \"any\" is a group of conditions."); continue; }
                cond_kid(k, parse_cond_map(c, v->kid[j]));
            }
        } else if (ieq(key, "not")) {
            k = cond_new(RC_NOT, v->line);
            if (!k) continue;
            if (v->kind != Y_MAP) { ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"not\" needs a group of conditions."); cond_kid(all, k); continue; }
            cond_kid(k, parse_cond_map(c, v));
        } else if (ieq(key, "name") || ieq(key, "path")) {
            k = cond_new(ieq(key, "name") ? RC_NAME : RC_PATH, v->line);
            if (k) read_list(c, v, k, ieq(key, "name") ? "\"name\"" : "\"path\"", false, false, true);
        } else if (ieq(key, "type")) {
            k = cond_new(RC_TYPE, v->line);
            if (!k) continue;
            const char *s = sval(v);
            if (s) {
                for (int g = 1; g < (int)countof(group_names); g++) if (ieq(group_names[g], s)) k->group = g;
                if (!k->group) ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"%s\" isn't a type. Use file, folder, video, image, audio, document, archive, or a list of extensions such as [pdf, docx].", s);
            } else if (v->kind == Y_SEQ) {
                read_list(c, v, k, "\"type\"", true, true, false);
            } else {
                ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"type\" needs a type or a list of extensions.");
            }
        } else if (ieq(key, "ext")) {
            k = cond_new(RC_EXT, v->line);
            if (k) read_list(c, v, k, "\"ext\"", true, true, false);
        } else if (ieq(key, "tags") || ieq(key, "tag")) {
            k = cond_new(RC_TAGS, v->line);
            if (k && read_list(c, v, k, "\"tags\"", false, false, false) && !tag_reader)
                WARN_AT(c, v, RULE_ISSUE_FORMAT, "Tags come in a later version. This condition matches nothing.");
        } else if (ieq(key, "from") || ieq(key, "peer")) {
            k = cond_new(RC_FROM, v->line);
            if (!k) continue;
            const char *s = sval(v);
            if (!s || !*s) ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"%s\" needs the name of a paired computer.", key);
            else { k->strs = calloc(1, sizeof *k->strs); if (k->strs) { k->strs[0] = sdup(s); k->nstrs = 1; } }
        } else if (ieq(key, "folder")) {
            k = cond_new(RC_FOLDER, v->line);
            if (!k) continue;
            const char *s = sval(v);
            if (!s || !*s) { ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"folder\" needs a folder."); }
            else {
                char *e = expand_env(s);
                if (!e || !is_abs(e)) ERR_AT(c, v, RULE_ISSUE_FORMAT, "The folder must be a full path, such as " W_EX_HOME ".");
                else { k->strs = calloc(1, sizeof *k->strs); if (k->strs) { k->strs[0] = norm_path(e); k->nstrs = 1; } }
                free(e);
            }
        } else {   /* size, modified, created */
            RuleCondKind kind = ieq(key, "size") ? RC_SIZE : ieq(key, "modified") ? RC_MODIFIED : RC_CREATED;
            k = cond_new(kind, v->line);
            if (!k) continue;
            const char *s = sval(v);
            if (!s) ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"%s\" needs one value.", key);
            else if (kind == RC_SIZE && !parse_size(s, k))
                ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"%s\" isn't a size. Use \"> 10 MB\", \"< 1 GB\" or \"10 MB..2 GB\".", s);
            else if (kind != RC_SIZE && !parse_when(s, k))
                ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"%s\" isn't a time condition. Use \"older than 30d\", \"newer than 2h\", \"before 2026-01-01\" or \"after 2026-01-01\".", s);
        }
        cond_kid(all, k);
    }
    return all;
}

/* ---- matching -------------------------------------------------------------------------------------------------- */

typedef struct Ev { const RuleItem *it; const char *name; const char *ext; uint64_t now; } Ev;

static bool cond_eval(const RuleCond *c, const Ev *e) {
    const RuleItem *it = e->it;
    switch (c->kind) {
    case RC_ALL:
        for (int i = 0; i < c->nkids; i++) if (!cond_eval(c->kids[i], e)) return false;
        return true;
    case RC_ANY:
        for (int i = 0; i < c->nkids; i++) if (cond_eval(c->kids[i], e)) return true;
        return false;
    case RC_NOT: return c->nkids ? !cond_eval(c->kids[0], e) : true;
    case RC_NAME: return glob_any(c->globs, c->nstrs, e->name);
    case RC_PATH: return glob_any(c->globs, c->nstrs, it->path);
    case RC_EXT:
        if (it->is_dir) return false;
        for (int i = 0; i < c->nstrs; i++) if (ieq(c->strs[i], e->ext)) return true;
        return false;
    case RC_TYPE:
        switch (c->group) {
        case TG_FILE: return !it->is_dir;
        case TG_FOLDER: return it->is_dir;
        case TG_VIDEO: return !it->is_dir && watch_is_video(e->ext, (int)strlen(e->ext));
        case TG_IMAGE: return !it->is_dir && in_list(image_exts, e->ext);
        case TG_AUDIO: return !it->is_dir && in_list(audio_exts, e->ext);
        case TG_DOCUMENT: return !it->is_dir && in_list(doc_exts, e->ext);
        case TG_ARCHIVE: return !it->is_dir && in_list(archive_exts, e->ext);
        default:
            if (it->is_dir) return false;
            for (int i = 0; i < c->nstrs; i++) if (ieq(c->strs[i], e->ext)) return true;
            return false;
        }
    case RC_SIZE:
        if (it->is_dir) return false;
        return (!c->has_lo || it->size >= c->lo) && (!c->has_hi || it->size <= c->hi);
    case RC_MODIFIED: case RC_CREATED: {
        uint64_t t = c->kind == RC_MODIFIED ? it->modified : it->created;
        if (!t) return false;
        switch (c->tmode) {
        case 0: return e->now > t && e->now - t > c->tval;
        case 1: return e->now <= t || e->now - t < c->tval;
        case 2: return t < c->tval;
        default: return t > c->tval;
        }
    }
    case RC_TAGS:
        if (!tag_reader) return false;
        for (int i = 0; i < c->nstrs; i++) if (!tag_reader(it->path, c->strs[i])) return false;
        return true;
    case RC_FROM: return it->peer && c->nstrs && ieq(it->peer, c->strs[0]);
    case RC_FOLDER: {
        if (!c->nstrs) return false;
        size_t n = (size_t)(e->name - it->path);   /* the path up to the name, with its separator */
        const char *f = c->strs[0];
        size_t fl = strlen(f);
        while (fl > 0 && n > 0 && plat_is_sep(f[fl - 1]) && fl > PLAT_ROOT_LEN) fl--;
        while (n > 0 && plat_is_sep(it->path[n - 1]) && n > PLAT_ROOT_LEN) n--;
        if (n != fl) return false;
        for (size_t i = 0; i < n; i++) {
            char a = it->path[i], b = f[i];
            if (a == '/') a = PLAT_SEPC;
            if (b == '/') b = PLAT_SEPC;
            if (tolower((unsigned char)a) != tolower((unsigned char)b)) return false;
        }
        return true;
    }
    }
    return false;
}

bool rules_match(const Rule *r, const RuleItem *item, uint64_t now) {
    if (!r->cond) return true;
    Ev e = { item, leaf_of(item->path), "", now };
    const char *dot = strrchr(e.name, '.');
    if (dot && dot != e.name) e.ext = dot + 1;
    return cond_eval(r->cond, &e);
}

/* ---- canonical text -------------------------------------------------------------------------------------------- */

static void canon_cond(Buf *b, const RuleCond *c) {
    bput(b, "C%d(", (int)c->kind);
    for (int i = 0; c->globs && i < c->nstrs; i++) {
        char *t = u8_dup_w(c->globs[i]);   /* all of it: an edit at the end is a new version too */
        bstr(b, t);
        free(t);
    }
    if (!c->globs) for (int i = 0; i < c->nstrs; i++) bstr(b, c->strs[i]);
    bput(b, "g%d,%d%llu,%d%llu,m%d,%llu", c->group, c->has_lo, (unsigned long long)c->lo, c->has_hi,
         (unsigned long long)c->hi, c->tmode, (unsigned long long)c->tval);
    for (int i = 0; i < c->nkids; i++) canon_cond(b, c->kids[i]);
    bput(b, ")");
}

static void canon_trigger(Buf *b, const RuleTrigger *t) {
    bput(b, "T%d|", (int)t->kind);
    bstr(b, t->raw_path);
    bput(b, "s%d,e%d,w%d,k%d,i%d,h%d,m%d,d%u,n%d,x%u,y%u|", t->subfolders, (int)t->event, t->settle_ms, (int)t->sched,
         t->interval_s, t->hour, t->minute, t->weekdays, t->month_day, (unsigned)t->mods, (unsigned)t->key);
    bstr(b, t->label);
    bstr(b, t->peer);
    bput(b, "\n");
}

/* ---- actions --------------------------------------------------------------------------------------------------- */

static const char *const ph_item[] = { "file", "name", "stem", "ext", "dir", "peer", "url", NULL };
static const char *const ph_run[] = { "year", "month", "day", "date", "time", "rule", NULL };

static bool in_names(const char *const *l, const char *s, size_t n) {
    for (; *l; l++) if (strlen(*l) == n && !strncmp(*l, s, n)) return true;
    return false;
}

/* Checks the {placeholders} of a text. Gives the number of item placeholders, or -1 after an error. */
static int check_placeholders(Ctx *c, const YNode *n, const char *s) {
    int item = 0;
    for (const char *p = s; *p; p++) {
        if (*p == '}') { ERR_AT(c, n, RULE_ISSUE_FORMAT, "There is a } with no { before it."); return -1; }
        if (*p != '{') continue;
        const char *e = strchr(p, '}');
        if (!e) { ERR_AT(c, n, RULE_ISSUE_FORMAT, "A { has no } to close it."); return -1; }
        size_t len = (size_t)(e - p - 1);
        if ((len == 3 && !strncmp(p + 1, "sel", 3)) || (len == 4 && !strncmp(p + 1, "clip", 4))) {
            ERR_AT(c, n, RULE_ISSUE_COMMAND, "{%.*s} can't be used in a rule.", (int)len, p + 1);
            return -1;
        }
        if (in_names(ph_item, p + 1, len)) item++;
        else if (!in_names(ph_run, p + 1, len)) {
            ERR_AT(c, n, RULE_ISSUE_FORMAT, "There's no placeholder {%.*s}. Use {file}, {name}, {stem}, {ext}, {dir}, {year}, {month}, {day}, {date}, {time} or {rule}.", (int)len, p + 1);
            return -1;
        }
        p = e;
    }
    return item;
}

static void action_free(RuleAction *a) {
    for (int i = 0; i < a->argc; i++) free(a->argv[i]);
    free(a->script);
    free(a->text);
}

static const CmdArg *arg_for(const CmdDef *d, int i) {
    if (!d->arg_count) return NULL;
    return i < d->arg_count ? &d->args[i] : &d->args[d->arg_count - 1];
}

/* ":move {file} <folder>", the form of the PRODUCT_SPEC example: the item first, then the destination. The registry
 * has the destination first (":move <folder> {file}"). A word that is only {file} is an item, not a destination, so
 * the two forms are clear. Only the word {file} decides: the destination can have {ext}, {dir} and the other item
 * placeholders, as in ":move {file} D:\Sorted\{ext}". */
static bool items_first(const CmdDef *d, const RuleAction *a) {
    if (!(d->flags & CMD_CHANGES_FILES) || d->arg_count < 2 || a->argc != 2) return false;
    const CmdArg *dest = &d->args[0], *items = &d->args[1];
    return dest->type == CMD_ARG_FOLDER && !dest->many && items->type == CMD_ARG_PATH && items->many &&
           !strcmp(a->argv[0], "{file}") && strcmp(a->argv[1], "{file}") != 0;
}

static bool parse_command(Ctx *c, const YNode *n, const char *src, RuleAction *a, Buf *canon) {
    char text[CMD_LINE_MAX];
    const char *p = skip_ws(src);
    if (*p == ':') p = skip_ws(p + 1);
    snprintf(text, sizeof text, "%s", p);
    size_t tl = strlen(text);
    while (tl > 0 && (text[tl - 1] == ' ' || text[tl - 1] == '\t')) text[--tl] = 0;
    if (!tl) { ERR_AT(c, n, RULE_ISSUE_FORMAT, "An action can't be empty."); return false; }
    if (strlen(p) >= sizeof text) { ERR_AT(c, n, RULE_ISSUE_FORMAT, "An action is too long."); return false; }
    if (strpbrk(text, ";\r\n")) { ERR_AT(c, n, RULE_ISSUE_FORMAT, "Put each command on its own line."); return false; }
    int item_ph = check_placeholders(c, n, text);
    if (item_ph < 0) return false;

    CmdParse *cp = malloc(sizeof *cp);
    if (!cp) return false;
    CmdContext ctx = { 0 };
    ctx.syntax_only = true;
    bool ok = cmd_parse(text, &ctx, cp);
    if (!ok) {
        if (cp->def && !(cp->def->flags & CMD_IN_RULES)) ERR_AT(c, n, RULE_ISSUE_COMMAND, "This command can't run in a rule.");
        else if (!cp->def && (cp->status == CMD_UNKNOWN || cp->status == CMD_NEEDS_SUB || cp->status == CMD_UNKNOWN_SUB))
            ERR_AT(c, n, RULE_ISSUE_COMMAND, "%s", cp->error);
        else ERR_AT(c, n, cp->status == CMD_NO_PEERS ? RULE_ISSUE_COMMAND : RULE_ISSUE_FORMAT, "%s", cp->error);
        free(cp);
        return false;
    }
    const CmdDef *d = cp->def;
    if (!(d->flags & CMD_IN_RULES)) {
        ERR_AT(c, n, RULE_ISSUE_COMMAND, "This command can't run in a rule.");
        free(cp);
        return false;
    }
    a->kind = RULE_ACT_COMMAND;
    a->def = d;
    a->batch_word = -1;
    bool good = true;
    Buf text_out = { 0 };
    bput(&text_out, "%s%s%s", d->name, d->sub ? " " : "", d->sub ? d->sub : "");
    bput(canon, "A");
    bstr(canon, d->name);
    bstr(canon, d->sub);
    for (int i = 0; i < cp->argc && good; i++) {
        const CmdArg *ar = arg_for(d, i);
        bstr(canon, cp->argv[i]);
        if (ar && ar->type == CMD_ARG_CHOICE && ieq(cp->argv[i], "permanent")) {
            ERR_AT(c, n, RULE_ISSUE_FORMAT, "A rule can't delete items permanently. They go to the " W_BIN ".");
            good = false;
            break;
        }
        bool path_word = ar && (ar->type == CMD_ARG_PATH || ar->type == CMD_ARG_FOLDER);
        char *w = path_word ? expand_env(cp->argv[i]) : sdup(cp->argv[i]);
        if (!w) { good = false; break; }
        a->argv[a->argc] = w;
        a->ph[a->argc] = strchr(w, '{') != NULL;
        a->argc++;
        if (path_word && !a->ph[a->argc - 1] && !is_abs(w)) {
            ERR_AT(c, n, RULE_ISSUE_FORMAT, "\"%s\" must be a full path, such as " W_EX_HOME W_EX_SEP "Documents.", cp->argv[i]);
            good = false;
        }
        bool q = strpbrk(w, " \t") != NULL;
        bput(&text_out, q ? " \"%s\"" : " %s", w);
    }
    if (good) {
        a->items_first = items_first(d, a);
        /* batching: {file} alone is a word of the items argument of a command that changes files */
        if ((d->flags & CMD_CHANGES_FILES) && item_ph == 1 && a->items_first) {
            a->batch_word = 0;
        } else if ((d->flags & CMD_CHANGES_FILES) && item_ph == 1) {
            for (int i = 0; i < a->argc; i++) {
                const CmdArg *ar = arg_for(d, i);
                if (!strcmp(a->argv[i], "{file}") && ar && ar->many && ar->type == CMD_ARG_PATH) a->batch_word = i;
            }
        }
        a->text = text_out.p;
        text_out.p = NULL;
    }
    free(text_out.p);
    free(cp);
    return good;
}

static bool parse_action(Ctx *c, const YNode *n, RuleAction *a, Buf *canon) {
    memset(a, 0, sizeof *a);
    a->line = n->line;
    a->batch_word = -1;
    const char *s = sval(n);
    if (s) {
        if (!parse_command(c, n, s, a, canon)) { action_free(a); memset(a, 0, sizeof *a); return false; }
        return true;
    }
    if (n->kind == Y_MAP) {
        static const char *const keys[] = { "script", NULL };
        if (!map_keys(c, n, keys)) return false;
        const YNode *v = map_get(n, "script");
        const char *f = sval(v);
        if (!f || !*f) { ERR_AT(c, n, RULE_ISSUE_FORMAT, "\"script\" needs a file name, such as sort.lua."); return false; }
        if (!rules_script_name_ok(f)) {
            ERR_AT(c, v, RULE_ISSUE_FORMAT, "A script must be a .lua file in the rules folder, such as sort.lua.");
            return false;
        }
        a->kind = RULE_ACT_SCRIPT;
        a->script = sdup(f);
        bput(canon, "S");
        bstr(canon, f);
        return true;
    }
    ERR_AT(c, n, RULE_ISSUE_FORMAT, "An action is a command, such as \":move \xE2\x80\xA6\".");
    return false;
}

/* ---- schedules ------------------------------------------------------------------------------------------------- */

static bool parse_hhmm(const char *s, int *h, int *m) {
    int used = 0;
    if (sscanf(s, "%d:%d%n", h, m, &used) != 2 || s[used]) return false;
    return *h >= 0 && *h < 24 && *m >= 0 && *m < 60;
}

static bool parse_schedule(const char *src, RuleTrigger *t) {
    char buf[160];
    snprintf(buf, sizeof buf, "%s", src);
    char *w[8];
    int n = 0;
    for (char *p = buf; *p && n < 8;) {
        p = (char *)skip_ws(p);
        if (!*p) break;
        w[n++] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = 0;
    }
    if (!n) return false;
    if (ieq(w[0], "hourly")) { t->sched = RULE_SCHED_HOURLY; return n == 1; }
    if (ieq(w[0], "every")) {
        double secs;
        if (n != 2 || !cmd_duration(w[1], &secs) || secs < 60 || secs > 366.0 * 86400) return false;
        t->sched = RULE_SCHED_EVERY;
        t->interval_s = (int)secs;
        return true;
    }
    if (ieq(w[0], "daily") || ieq(w[0], "weekdays")) {
        if (n != 2 || !parse_hhmm(w[1], &t->hour, &t->minute)) return false;
        t->sched = ieq(w[0], "daily") ? RULE_SCHED_DAILY : RULE_SCHED_WEEKDAYS;
        return true;
    }
    if (ieq(w[0], "weekly")) {
        if (n < 3 || !parse_hhmm(w[n - 1], &t->hour, &t->minute)) return false;
        static const char *const days[] = { "sun", "mon", "tue", "wed", "thu", "fri", "sat" };
        unsigned mask = 0;
        for (int i = 1; i < n - 1; i++) {
            for (char *tok = w[i]; *tok;) {
                char *comma = strchr(tok, ',');
                if (comma) *comma = 0;
                int dow = -1;
                if (*tok) for (int d = 0; d < 7; d++)
                    if (strlen(tok) >= 3 && !_strnicmp(tok, days[d], 3)) dow = d;
                if (dow < 0 && *tok) return false;
                if (dow >= 0) mask |= 1u << dow;
                if (!comma) break;
                tok = comma + 1;
            }
        }
        if (!mask) return false;
        t->sched = RULE_SCHED_WEEKLY;
        t->weekdays = mask;
        return true;
    }
    if (ieq(w[0], "monthly")) {
        char *end = NULL;
        long d = n == 3 ? strtol(w[1], &end, 10) : 0;
        if (n != 3 || !end || *end || d < 1 || d > 28 || !parse_hhmm(w[2], &t->hour, &t->minute)) return false;
        t->sched = RULE_SCHED_MONTHLY;
        t->month_day = (int)d;
        return true;
    }
    return false;
}

/* ---- triggers -------------------------------------------------------------------------------------------------- */

static void trigger_free(RuleTrigger *t) {
    free(t->path);
    free(t->raw_path);
    free(t->label);
    free(t->peer);
}

static bool read_folder(Ctx *c, const YNode *v, char **path, char **raw) {
    const char *s = sval(v);
    if (!s || !*s) { ERR_AT(c, v, RULE_ISSUE_FORMAT, "A folder needs a path."); return false; }
    char *e = expand_env(s);
    if (!e) return false;
    if (!is_abs(e)) {
        ERR_AT(c, v, RULE_ISSUE_FORMAT, "The folder must be a full path, such as " W_EX_HOME W_EX_SEP "Downloads.");
        free(e);
        return false;
    }
    *path = norm_path(e);
    *raw = sdup(s);
    free(e);
    return true;
}

static bool read_bool(Ctx *c, const YNode *v, bool *out) {
    const char *s = sval(v);
    if (s && (ieq(s, "true") || ieq(s, "yes"))) { *out = true; return true; }
    if (s && (ieq(s, "false") || ieq(s, "no"))) { *out = false; return true; }
    ERR_AT(c, v, RULE_ISSUE_FORMAT, "This value must be true or false.");
    return false;
}

static const char *const trig_kinds[] = { "folder", "schedule", "hotkey", "context", "menu", "download", "transfer", "peer", NULL };

static bool parse_trigger(Ctx *c, const YNode *m, RuleTrigger *t) {
    memset(t, 0, sizeof *t);
    t->line = m->line;
    t->event = RULE_EV_CREATED;
    t->settle_ms = 2000;
    t->raw_path = sdup("");
    if (m->kind != Y_MAP) { ERR_AT(c, m, RULE_ISSUE_FORMAT, "A trigger is a key and a value, such as folder: " W_EX_HOME W_EX_SEP "Downloads."); return false; }
    const char *kind = NULL;
    const YNode *kv = NULL;
    int kinds = 0;
    for (int i = 0; i + 1 < m->n; i += 2)
        for (int k = 0; trig_kinds[k]; k++)
            if (m->kid[i]->kind == Y_SCALAR && ieq(m->kid[i]->val, trig_kinds[k])) { kind = trig_kinds[k]; kv = m->kid[i + 1]; kinds++; }
    if (kinds != 1) {
        ERR_AT(c, m, RULE_ISSUE_FORMAT, kinds ? "A trigger can have only one of folder, schedule, hotkey, context, download, transfer and peer."
                                              : "A trigger needs one of folder, schedule, hotkey, context, download, transfer or peer.");
        return false;
    }
    static const char *const k_folder[] = { "folder", "event", "subfolders", "settle", NULL };
    static const char *const k_sched[] = { "schedule", "in", "subfolders", NULL };
    static const char *const k_hot[] = { "hotkey", "in", NULL };
    static const char *const k_ctx[] = { "context", "menu", NULL };
    static const char *const k_dl[] = { "download", NULL };
    static const char *const k_tr[] = { "transfer", "from", NULL };
    static const char *const k_peer[] = { "peer", "event", NULL };
    const char *const *allowed = !strcmp(kind, "folder") ? k_folder : !strcmp(kind, "schedule") ? k_sched :
        !strcmp(kind, "hotkey") ? k_hot : (!strcmp(kind, "context") || !strcmp(kind, "menu")) ? k_ctx :
        !strcmp(kind, "download") ? k_dl : !strcmp(kind, "transfer") ? k_tr : k_peer;
    if (!map_keys(c, m, allowed)) return false;
    const char *val = sval(kv);
    bool ok = true;
    if (!val) { ERR_AT(c, kv, RULE_ISSUE_FORMAT, "\"%s\" needs one value.", kind); return false; }

    if (!strcmp(kind, "folder")) {
        t->kind = RULE_TRIG_FOLDER;
        free(t->raw_path);
        t->raw_path = NULL;
        ok = read_folder(c, kv, &t->path, &t->raw_path);
        if (!t->raw_path) t->raw_path = sdup("");
        const YNode *v;
        if ((v = map_get(m, "event"))) {
            const char *e = sval(v);
            static const char *const evs[] = { "created", "changed", "deleted", "renamed", "any" };
            int found = -1;
            for (int i = 0; e && i < 5; i++) if (ieq(e, evs[i])) found = i;
            if (found < 0) { ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"event\" must be created, changed, deleted, renamed or any."); ok = false; }
            else t->event = (RuleFolderEvent)found;
        }
        if ((v = map_get(m, "subfolders"))) ok = read_bool(c, v, &t->subfolders) && ok;
        if ((v = map_get(m, "settle"))) {
            double secs;
            const char *s = sval(v);
            if (!s || !cmd_duration(s, &secs) || secs < 0 || secs > 600) {
                ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"settle\" must be a time of 10m or less, such as 2s.");
                ok = false;
            } else t->settle_ms = (int)(secs * 1000.0 + 0.5);
        }
    } else if (!strcmp(kind, "schedule")) {
        t->kind = RULE_TRIG_SCHEDULE;
        if (!parse_schedule(val, t)) {
            ERR_AT(c, kv, RULE_ISSUE_FORMAT, "\"%s\" isn't a schedule. Use every 15m, hourly, daily 09:00, weekdays 09:00, weekly mon,fri 18:00 or monthly 1 09:00.", val);
            ok = false;
        }
        const YNode *v;
        if ((v = map_get(m, "in"))) { free(t->raw_path); t->raw_path = NULL; ok = read_folder(c, v, &t->path, &t->raw_path) && ok; if (!t->raw_path) t->raw_path = sdup(""); }
        if ((v = map_get(m, "subfolders"))) ok = read_bool(c, v, &t->subfolders) && ok;
    } else if (!strcmp(kind, "hotkey")) {
        t->kind = RULE_TRIG_HOTKEY;
        char why[256];
        if (!rules_hotkey_parse(val, &t->mods, &t->key, why, sizeof why)) { ERR_AT(c, kv, RULE_ISSUE_FORMAT, "%s", why); ok = false; }
        const YNode *v;
        if ((v = map_get(m, "in"))) { free(t->raw_path); t->raw_path = NULL; ok = read_folder(c, v, &t->path, &t->raw_path) && ok; if (!t->raw_path) t->raw_path = sdup(""); }
    } else if (!strcmp(kind, "context") || !strcmp(kind, "menu")) {
        t->kind = RULE_TRIG_CONTEXT;
        int len = 0;
        for (const char *p = val; *p; p++) if (((unsigned char)*p & 0xC0) != 0x80) len++;   /* characters, not bytes */
        if (!len || len > 60) { ERR_AT(c, kv, RULE_ISSUE_FORMAT, "The label of a menu entry has 1 to 60 characters."); ok = false; }
        else t->label = sdup(val);
    } else if (!strcmp(kind, "download")) {
        t->kind = RULE_TRIG_DOWNLOAD;
        if (!ieq(val, "finished")) { ERR_AT(c, kv, RULE_ISSUE_FORMAT, "Use \"download: finished\"."); ok = false; }
    } else if (!strcmp(kind, "transfer")) {
        t->kind = RULE_TRIG_TRANSFER;
        if (!ieq(val, "received")) { ERR_AT(c, kv, RULE_ISSUE_FORMAT, "Use \"transfer: received\"."); ok = false; }
        const YNode *v = map_get(m, "from");
        if (v) {
            const char *s = sval(v);
            if (!s || !*s) { ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"from\" needs the name of a paired computer."); ok = false; }
            else if (!ieq(s, "any")) t->peer = sdup(s);
        }
    } else {
        t->kind = RULE_TRIG_PEER;
        if (!*val) { ERR_AT(c, kv, RULE_ISSUE_FORMAT, "\"peer\" needs the name of a paired computer, or any."); ok = false; }
        else if (!ieq(val, "any") && !ieq(val, "online")) t->peer = sdup(val);
        const YNode *v = map_get(m, "event");
        if (v && !(sval(v) && ieq(sval(v), "online"))) { ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"event\" must be online."); ok = false; }
    }
    return ok;
}

/* ---- rules ----------------------------------------------------------------------------------------------------- */

static void rule_free(Rule *r) {
    free(r->file);
    free(r->name);
    for (int i = 0; i < r->ntrig; i++) trigger_free(&r->trig[i]);
    free(r->trig);
    cond_free(r->cond);
    for (int i = 0; i < r->nact; i++) action_free(&r->act[i]);
    free(r->act);
    free(r->canon);
}

void rules_free(RuleSet *set) {
    for (int i = 0; i < set->count; i++) rule_free(&set->rules[i]);
    free(set->rules);
    free(set->issues);
    memset(set, 0, sizeof *set);
}

void rules_hash(const Rule *r, uint8_t out[32]) { memcpy(out, r->hash, 32); }

void rules_hash_hex(const uint8_t h[32], char out[65]) {
    for (int i = 0; i < 32; i++) snprintf(out + i * 2, 3, "%02x", h[i]);
}

typedef struct FileState { char **names; int nnames; int attempts; bool limit_said; } FileState;

static const char *const rule_keys[] = { "name", "enabled", "on", "if", "do", "conflict", NULL };

static bool hotkey_taken(const RuleSet *set, const Rule *self, uint32_t mods, uint32_t key) {
    for (int i = 0; i < set->count; i++)
        for (int t = 0; t < set->rules[i].ntrig; t++) {
            const RuleTrigger *o = &set->rules[i].trig[t];
            if (o->kind == RULE_TRIG_HOTKEY && o->mods == mods && o->key == key && &set->rules[i] != self) return true;
        }
    return false;
}

static void convert_rule(Ctx *c, FileState *fs, const YNode *m) {
    RuleSet *set = c->set;
    c->rule[0] = 0;
    c->errors = 0;
    if (fs->attempts >= RULES_MAX_PER_FILE) {
        if (!fs->limit_said) ERR_AT(c, m, RULE_ISSUE_FORMAT, "A file can have 100 rules at most. Conqueror skips the other rules.");
        fs->limit_said = true;
        return;
    }
    fs->attempts++;
    if (set->count >= RULES_MAX_TOTAL) {
        ERR_AT(c, m, RULE_ISSUE_FORMAT, "Conqueror can load 500 rules at most. It skips this rule.");
        return;
    }
    if (m->kind != Y_MAP) { ERR_AT(c, m, RULE_ISSUE_FORMAT, "A rule is a group of keys: name, on, if and do."); return; }

    Rule r;
    memset(&r, 0, sizeof r);
    r.enabled = true;
    r.line = m->line;
    r.file = sdup(c->file);
    Buf canon = { 0 };

    map_keys(c, m, rule_keys);
    const YNode *v = map_get(m, "name");
    const char *nm = sval(v);
    if (!nm || !*nm) ERR_AT(c, v ? v : m, RULE_ISSUE_FORMAT, "A rule needs a name.");
    else if (strlen(nm) > 100) ERR_AT(c, v, RULE_ISSUE_FORMAT, "A name has 100 characters at most.");
    else {
        r.name = sdup(nm);
        snprintf(c->rule, sizeof c->rule, "%s", nm);
        for (int i = 0; i < fs->nnames; i++)
            if (ieq(fs->names[i], nm)) ERR_AT(c, v, RULE_ISSUE_FORMAT, "Another rule in this file has the name \"%s\".", nm);
        char **nn = realloc(fs->names, (size_t)(fs->nnames + 1) * sizeof *nn);
        if (nn) { fs->names = nn; fs->names[fs->nnames++] = sdup(nm); }
    }
    if ((v = map_get(m, "enabled"))) read_bool(c, v, &r.enabled);
    if ((v = map_get(m, "conflict"))) {
        const char *s = sval(v);
        if (s && ieq(s, "keep-both")) r.conflict = RULE_CONFLICT_KEEP_BOTH;
        else if (s && ieq(s, "skip")) r.conflict = RULE_CONFLICT_SKIP;
        else if (s && ieq(s, "replace")) r.conflict = RULE_CONFLICT_REPLACE;
        else ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"conflict\" must be keep-both, skip or replace.");
    }

    /* triggers */
    bput(&canon, "on\n");
    v = map_get(m, "on");
    if (!v) ERR_AT(c, m, RULE_ISSUE_FORMAT, "A rule needs \"on\": when it runs.");
    else {
        int count = v->kind == Y_SEQ ? v->n : 1;
        if (count == 0) ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"on\" needs at least one trigger.");
        for (int i = 0; i < count; i++) {
            const YNode *tn = v->kind == Y_SEQ ? v->kid[i] : v;
            RuleTrigger t;
            bool ok = parse_trigger(c, tn, &t);
            RuleTrigger *nt = realloc(r.trig, (size_t)(r.ntrig + 1) * sizeof *nt);
            if (!nt) { trigger_free(&t); continue; }
            r.trig = nt;
            r.trig[r.ntrig++] = t;
            if (ok) canon_trigger(&canon, &t);
            if (ok && t.kind == RULE_TRIG_HOTKEY) {
                if (hotkey_taken(set, NULL, t.mods, t.key)) {
                    char hk[64];
                    rules_hotkey_text(t.mods, t.key, hk, sizeof hk);
                    ERR_AT(c, tn, RULE_ISSUE_FORMAT, "Another rule uses the hotkey %s.", hk);
                }
                for (int j = 0; j < r.ntrig - 1; j++)
                    if (r.trig[j].kind == RULE_TRIG_HOTKEY && r.trig[j].mods == t.mods && r.trig[j].key == t.key)
                        ERR_AT(c, tn, RULE_ISSUE_FORMAT, "This rule has the same hotkey two times.");
                for (int k = 0; k < cmd_count(); k++) {   /* a hotkey of a command: the global hotkey wins */
                    const CmdDef *d = cmd_at(k);
                    uint32_t mm, kk;
                    char why[64];
                    if (d->keys && d->keys[0] && rules_hotkey_parse(d->keys, &mm, &kk, why, sizeof why) && mm == t.mods && kk == t.key) {
                        WARN_AT(c, tn, RULE_ISSUE_FORMAT, "This hotkey is the shortcut of \"%s\". The hotkey of the rule wins, in all apps.", d->label);
                        break;
                    }
                }
            }
        }
    }

    /* conditions */
    bput(&canon, "if\n");
    if ((v = map_get(m, "if"))) {
        r.cond = parse_cond_node(c, v);
        if (r.cond) canon_cond(&canon, r.cond);
    }
    /* a schedule or hotkey without "in" uses the "folder" condition as its folder */
    if (r.cond && r.cond->kind == RC_ALL)
        for (int k = 0; k < r.cond->nkids; k++) {
            const RuleCond *fc = r.cond->kids[k];
            if (fc->kind != RC_FOLDER || !fc->nstrs) continue;
            for (int t = 0; t < r.ntrig; t++)
                if ((r.trig[t].kind == RULE_TRIG_SCHEDULE || r.trig[t].kind == RULE_TRIG_HOTKEY) && !r.trig[t].path)
                    r.trig[t].path = sdup(fc->strs[0]);
        }

    /* actions */
    bput(&canon, "\ndo\n");
    v = map_get(m, "do");
    if (!v) ERR_AT(c, m, RULE_ISSUE_FORMAT, "A rule needs \"do\": what it does.");
    else {
        int count = v->kind == Y_SEQ ? v->n : 1;
        if (count == 0) ERR_AT(c, v, RULE_ISSUE_FORMAT, "\"do\" needs at least one action.");
        for (int i = 0; i < count; i++) {
            const YNode *an = v->kind == Y_SEQ ? v->kid[i] : v;
            RuleAction a;
            if (!parse_action(c, an, &a, &canon)) continue;
            RuleAction *na = realloc(r.act, (size_t)(r.nact + 1) * sizeof *na);
            if (!na) { action_free(&a); continue; }
            r.act = na;
            r.act[r.nact++] = a;
            /* A script can change files through its commands, so its rule gets the dry run too. */
            if (a.kind == RULE_ACT_SCRIPT || (a.def->flags & (CMD_CHANGES_FILES | CMD_RULE_DRY_RUN))) r.changes_files = true;
            bput(&canon, "\n");
        }
    }
    bput(&canon, "\nconflict%d", (int)r.conflict);

    if (c->errors == 0) {
        r.canon = canon.p;
        canon.p = NULL;
        if (!r.canon || !plat_sha256(r.canon, strlen(r.canon), r.hash)) memset(r.hash, 0, sizeof r.hash);
        if (set->count == set->cap) {
            int nc = set->cap ? set->cap * 2 : 8;
            Rule *nr = realloc(set->rules, (size_t)nc * sizeof *nr);
            if (nr) { set->rules = nr; set->cap = nc; }
        }
        if (set->count < set->cap) { set->rules[set->count++] = r; return; }
    }
    free(canon.p);
    rule_free(&r);
}

/* ---- the file -------------------------------------------------------------------------------------------------- */

static void process_document(Ctx *c, FileState *fs, const YNode *root) {
    if (root->kind == Y_MAP) convert_rule(c, fs, root);
    else if (root->kind == Y_SEQ) {
        for (int i = 0; i < root->n; i++) convert_rule(c, fs, root->kid[i]);
    } else if (root->val && root->val[0]) {
        c->rule[0] = 0;
        ERR_AT(c, root, RULE_ISSUE_FORMAT, "A rules file has rules: groups of keys such as name, on, if and do.");
    }
}

int rules_parse_file(const char *text, size_t len, const char *file_name, RuleSet *set) {
    Ctx c = { set, file_name, "", 0 };
    int before = set->count;
    if (len > RULES_MAX_FILE_BYTES) {
        issue_at(&c, 0, 0, RULE_ISSUE_YAML, false, "A rules file can't be bigger than 256 KB.");
        return 0;
    }
    yaml_parser_t p;
    if (!yaml_parser_initialize(&p)) return 0;
    yaml_parser_set_input_string(&p, (const unsigned char *)text, len);

    YNode *stack[RULES_MAX_DEPTH + 1];
    int sp = 0;
    YNode *root = NULL;
    bool stop = false;
    FileState fs = { 0 };

    while (!stop) {
        yaml_event_t ev;
        if (!yaml_parser_parse(&p, &ev)) {
            issue_at(&c, (int)p.problem_mark.line + 1, (int)p.problem_mark.column + 1, RULE_ISSUE_YAML, false,
                     "%s.", p.problem ? p.problem : "The YAML text isn't correct");
            break;
        }
        int line = (int)ev.start_mark.line + 1, col = (int)ev.start_mark.column + 1;
        switch (ev.type) {
        case YAML_STREAM_END_EVENT:
            stop = true;
            break;
        case YAML_DOCUMENT_START_EVENT:
            y_free(root);
            root = NULL;
            sp = 0;
            break;
        case YAML_DOCUMENT_END_EVENT:
            if (root) process_document(&c, &fs, root);
            y_free(root);
            root = NULL;
            sp = 0;
            break;
        case YAML_ALIAS_EVENT:
            issue_at(&c, line, col, RULE_ISSUE_YAML, false, "Rules files can't use anchors, aliases or tags.");
            stop = true;
            break;
        case YAML_SCALAR_EVENT: case YAML_SEQUENCE_START_EVENT: case YAML_MAPPING_START_EVENT: {
            const yaml_char_t *anchor = ev.type == YAML_SCALAR_EVENT ? ev.data.scalar.anchor :
                ev.type == YAML_SEQUENCE_START_EVENT ? ev.data.sequence_start.anchor : ev.data.mapping_start.anchor;
            const yaml_char_t *tag = ev.type == YAML_SCALAR_EVENT ? ev.data.scalar.tag :
                ev.type == YAML_SEQUENCE_START_EVENT ? ev.data.sequence_start.tag : ev.data.mapping_start.tag;
            if (anchor || tag) {
                issue_at(&c, line, col, RULE_ISSUE_YAML, false, "Rules files can't use anchors, aliases or tags.");
                stop = true;
                break;
            }
            bool container = ev.type != YAML_SCALAR_EVENT;
            if (container && sp >= RULES_MAX_DEPTH) {
                issue_at(&c, line, col, RULE_ISSUE_YAML, false, "Rules files can't go deeper than 8 levels.");
                stop = true;
                break;
            }
            if (!container && ev.data.scalar.length > RULES_MAX_SCALAR) {
                issue_at(&c, line, col, RULE_ISSUE_YAML, false, "A value can't be longer than 4096 bytes.");
                stop = true;
                break;
            }
            if (!container && memchr(ev.data.scalar.value, 0, ev.data.scalar.length)) {
                issue_at(&c, line, col, RULE_ISSUE_YAML, false, "A value can't have a NUL character.");
                stop = true;
                break;
            }
            YNode *n = calloc(1, sizeof *n);
            if (!n) { stop = true; break; }
            n->line = line;
            n->col = col;
            n->kind = ev.type == YAML_SCALAR_EVENT ? Y_SCALAR : ev.type == YAML_SEQUENCE_START_EVENT ? Y_SEQ : Y_MAP;
            if (n->kind == Y_SCALAR) {
                n->val = sndup((const char *)ev.data.scalar.value, ev.data.scalar.length);
                if (!n->val) { free(n); stop = true; break; }
            }
            if (sp == 0) {
                if (root) { y_free(n); break; }
                root = n;
            } else if (!y_add(stack[sp - 1], n)) { y_free(n); stop = true; break; }
            if (container) stack[sp++] = n;
            break;
        }
        case YAML_SEQUENCE_END_EVENT: case YAML_MAPPING_END_EVENT:
            if (sp > 0) sp--;
            break;
        default:
            break;
        }
        yaml_event_delete(&ev);
    }
    y_free(root);
    yaml_parser_delete(&p);
    for (int i = 0; i < fs.nnames; i++) free(fs.names[i]);
    free(fs.names);
    return set->count - before;
}

/* ---- placeholders ---------------------------------------------------------------------------------------------- */

void rules_argv_free(RuleArgv *v) {
    for (int i = 0; i < v->argc; i++) free(v->argv[i]);
    v->argc = 0;
}

static bool name_ok(const char *s) {
    if (!*s || !strcmp(s, ".") || !strcmp(s, "..")) return false;
    return !strpbrk(s, PLAT_NAME_BAD);
}

/* The value of one placeholder into b. */
static bool ph_value(const Rule *r, const RuleItem *item, const PlatDate *d, const char *name, size_t len, Buf *b, char *err, int cap) {
    char tmp[64];
    #define IS(s) (len == strlen(s) && !strncmp(name, s, len))
    if (IS("year")) { snprintf(tmp, sizeof tmp, "%04d", d->year); bput(b, "%s", tmp); return true; }
    if (IS("month")) { snprintf(tmp, sizeof tmp, "%02d", d->month); bput(b, "%s", tmp); return true; }
    if (IS("day")) { snprintf(tmp, sizeof tmp, "%02d", d->day); bput(b, "%s", tmp); return true; }
    if (IS("date")) { snprintf(tmp, sizeof tmp, "%04d-%02d-%02d", d->year, d->month, d->day); bput(b, "%s", tmp); return true; }
    if (IS("time")) { snprintf(tmp, sizeof tmp, "%02d-%02d", d->hour, d->minute); bput(b, "%s", tmp); return true; }
    if (IS("rule")) { bput(b, "%s", r->name ? r->name : ""); return true; }
    if (IS("peer")) { bput(b, "%s", item && item->peer ? item->peer : ""); return true; }
    if (IS("url")) { bput(b, "%s", item && item->url ? item->url : ""); return true; }
    if (!item || !item->path) { snprintf(err, (size_t)cap, "{%.*s} has no value: this run has no item.", (int)len, name); return false; }
    const char *path = item->path;
    const char *nm = leaf_of(path);
    if (IS("file")) { bput(b, "%s", path); return true; }
    if (IS("name")) { bput(b, "%s", nm); return true; }
    const char *dot = strrchr(nm, '.');
    if (IS("stem")) { bput(b, "%.*s", (int)(dot && dot != nm ? dot - nm : strlen(nm)), nm); return true; }
    if (IS("ext")) { bput(b, "%s", dot && dot != nm ? dot + 1 : ""); return true; }
    if (IS("dir")) {
        size_t n = (size_t)(nm - path);
        if (n > 3) n--;   /* remove the separator, but keep "C:\" */
        bput(b, "%.*s", (int)n, path);
        return true;
    }
    #undef IS
    snprintf(err, (size_t)cap, "There's no placeholder {%.*s}.", (int)len, name);
    return false;
}

bool rules_expand(const Rule *r, const RuleAction *a, const RuleItem *item, uint64_t run_time, RuleArgv *out,
                  char *err, int err_cap) {
    out->argc = 0;
    if (err_cap > 0) err[0] = 0;
    if (a->kind != RULE_ACT_COMMAND) { snprintf(err, (size_t)err_cap, "This action isn't a command."); return false; }
    PlatDate d = { 0 };
    plat_time_to_local(run_time, &d);
    for (int i = 0; i < a->argc; i++) {
        if (i == a->batch_word && !item) continue;   /* the items of the run go in `paths` */
        Buf b = { 0 };
        bput(&b, "%s", "");
        const char *w = a->argv[i];
        for (const char *p = w; *p;) {
            if (*p == '{') {
                const char *e = strchr(p, '}');
                if (!e || !ph_value(r, item, &d, p + 1, (size_t)(e - p - 1), &b, err, err_cap)) { free(b.p); rules_argv_free(out); return false; }
                p = e + 1;
            } else {
                bput(&b, "%c", *p++);
            }
        }
        const CmdArg *ar = arg_for(a->def, i);
        char *val = b.p ? b.p : sdup("");
        if (ar && (ar->type == CMD_ARG_PATH || ar->type == CMD_ARG_FOLDER)) {
            char *full = NULL;
            if (is_abs(val)) full = norm_path(val);
            if (!full) {
                snprintf(err, (size_t)err_cap, "\"%s\" isn't a full path.", val);
                free(val);
                rules_argv_free(out);
                return false;
            }
            free(val);
            val = full;
        } else if (ar && ar->type == CMD_ARG_NAME && !name_ok(val)) {
            snprintf(err, (size_t)err_cap, "\"%s\" can't be a name. A name can't have " W_BAD_CHARS ".", val);
            free(val);
            rules_argv_free(out);
            return false;
        } else if (ar && ar->type == CMD_ARG_CHOICE) {
            bool known = false;
            for (int k = 0; ar->choices && ar->choices[k]; k++) if (ieq(ar->choices[k], val)) known = true;
            if (!known || ieq(val, "permanent")) {
                snprintf(err, (size_t)err_cap, "\"%s\" isn't a choice that a rule can use.", val);
                free(val);
                rules_argv_free(out);
                return false;
            }
        } else if (ar && ar->type == CMD_ARG_DURATION) {
            double s;
            if (!cmd_duration(val, &s)) {
                snprintf(err, (size_t)err_cap, "\"%s\" isn't a time.", val);
                free(val);
                rules_argv_free(out);
                return false;
            }
        }
        out->argv[out->argc++] = val;
    }
    return true;
}

/* ---- words for the user ---------------------------------------------------------------------------------------- */

void rules_describe(const RuleTrigger *t, char *out, int cap) {
    char where[300] = "";
    if (t->path) {
        const char *l = leaf_of(t->path);
        snprintf(where, sizeof where, "%s", *l ? l : t->path);
    }
    static const char *const days[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    switch (t->kind) {
    case RULE_TRIG_FOLDER:
        switch (t->event) {
        case RULE_EV_CREATED: snprintf(out, (size_t)cap, "When a file is added to %s", where); break;
        case RULE_EV_CHANGED: snprintf(out, (size_t)cap, "When a file changes in %s", where); break;
        case RULE_EV_DELETED: snprintf(out, (size_t)cap, "When a file is removed from %s", where); break;
        case RULE_EV_RENAMED: snprintf(out, (size_t)cap, "When a file is renamed in %s", where); break;
        default: snprintf(out, (size_t)cap, "When anything changes in %s", where); break;
        }
        break;
    case RULE_TRIG_SCHEDULE:
        switch (t->sched) {
        case RULE_SCHED_EVERY:
            if (t->interval_s % 3600 == 0) snprintf(out, (size_t)cap, t->interval_s == 3600 ? "Every hour" : "Every %d hours", t->interval_s / 3600);
            else if (t->interval_s % 60 == 0) snprintf(out, (size_t)cap, t->interval_s == 60 ? "Every minute" : "Every %d minutes", t->interval_s / 60);
            else snprintf(out, (size_t)cap, "Every %d seconds", t->interval_s);
            break;
        case RULE_SCHED_HOURLY: snprintf(out, (size_t)cap, "Every hour"); break;
        case RULE_SCHED_DAILY: snprintf(out, (size_t)cap, "Every day at %02d:%02d", t->hour, t->minute); break;
        case RULE_SCHED_WEEKDAYS: snprintf(out, (size_t)cap, "Every weekday at %02d:%02d", t->hour, t->minute); break;
        case RULE_SCHED_WEEKLY: {
            char dl[64] = "";
            for (int d = 0; d < 7; d++)
                if ((t->weekdays >> d) & 1u) snprintf(dl + strlen(dl), sizeof dl - strlen(dl), "%s%s", dl[0] ? ", " : "", days[d]);
            snprintf(out, (size_t)cap, "Every %s at %02d:%02d", dl, t->hour, t->minute);
            break;
        }
        default: snprintf(out, (size_t)cap, "On day %d of each month at %02d:%02d", t->month_day, t->hour, t->minute); break;
        }
        break;
    case RULE_TRIG_HOTKEY: rules_hotkey_text(t->mods, t->key, out, cap); break;
    case RULE_TRIG_CONTEXT: snprintf(out, (size_t)cap, "In the item menu"); break;
    case RULE_TRIG_DOWNLOAD: snprintf(out, (size_t)cap, "When a download finishes"); break;
    case RULE_TRIG_TRANSFER:
        if (t->peer) snprintf(out, (size_t)cap, "When files arrive from %s", t->peer);
        else snprintf(out, (size_t)cap, "When files arrive from another computer");
        break;
    case RULE_TRIG_PEER:
        if (t->peer) snprintf(out, (size_t)cap, "When %s comes online", t->peer);
        else snprintf(out, (size_t)cap, "When a computer comes online");
        break;
    }
}
