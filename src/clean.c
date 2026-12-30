/* clean.c: the model of the Clean screen and the runs of ravager.exe. See clean.h.
 *
 * The model reads the JSON lines of ravager.exe through json.c, keeps the candidates, builds the rows of the list,
 * holds the marks and applies the lines of a clean run. The model functions use no lock and no thread.
 *
 * The run object (the last part of this file) starts ravager.exe with plat_launch_helper on one worker thread, gives
 * standard output to the model under its lock, and keeps the last bytes of standard error. It has no Bare code. All
 * Windows calls go through plat_*. */
#include "clean.h"
#include "words.h"

#include "db.h"
#include "elevate.h"
#include "fs.h"
#include "portable.h"
#include "util.h"
#include "plat/plat_base.h"
#include "plat/plat_file.h"
#include "plat/plat_launch.h"
#include "plat/plat_paths.h"
#include "plat/plat_pipe_client.h"
#include "plat/plat_proc.h"
#include "plat/plat_safety.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- small helpers ---- */

static char *dup_n(const char *s, size_t n) {
    char *p = malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}
static char *dup_str(const char *s) { return dup_n(s ? s : "", s ? strlen(s) : 0); }

static void copy_small(char *dst, size_t cap, const char *s) {
    if (!s) s = "";
    size_t n = strlen(s);
    if (n >= cap) n = cap - 1;
    memcpy(dst, s, n);
    dst[n] = 0;
}

/* Grows an array of `size`-byte elements. Returns false when memory is out. */
static bool grow(void **arr, int *cap, int need, size_t size) {
    if (need <= *cap) return true;
    int nc = *cap ? *cap * 2 : 16;
    while (nc < need) nc *= 2;
    void *p = realloc(*arr, (size_t)nc * size);
    if (!p) return false;
    *arr = p;
    *cap = nc;
    return true;
}

static void free_list(char **v, int n) {
    for (int i = 0; i < n; i++) free(v[i]);
    free(v);
}

/* The array of strings of an object member. NULL and 0 when there is none. */
static char **str_array(const JsonNode *obj, const char *key, int *n_out) {
    *n_out = 0;
    const JsonNode *a = json_get(obj, key);
    if (!a || a->type != JSON_ARRAY || a->count <= 0) return NULL;
    char **v = calloc((size_t)a->count, sizeof(char *));
    if (!v) return NULL;
    int n = 0;
    for (const JsonNode *c = a->child; c; c = c->next)
        if (c->type == JSON_STRING && c->string) v[n++] = dup_str(c->string);
    *n_out = n;
    return v;
}

/* Numbers of a line. A value out of range is clamped before the cast (a cast of such a value is undefined in C).
 * NaN and a negative value give 0. */
static uint64_t num_u64(const JsonNode *obj, const char *key) {
    double d = json_get_num(obj, key, 0);
    if (!(d > 0)) return 0;
    if (d >= 18446744073709551615.0) return UINT64_MAX;
    return (uint64_t)d;
}

static int num_int(const JsonNode *obj, const char *key) {
    double d = json_get_num(obj, key, 0);
    if (!(d > 0)) return 0;
    if (d >= 2147483647.0) return INT_MAX;
    return (int)d;
}

/* True when the member is a string with a NUL inside (from \u0000): such a path is cut by C strings. */
static bool has_nul(const JsonNode *obj, const char *key) {
    const JsonNode *n = json_get(obj, key);
    return n && n->type == JSON_STRING && n->string && n->length != strlen(n->string);
}

/* The names of blocked_by. A member that is there and is not an array of strings (a string, a number, an array with
 * a value that is not a string) blocks the item too: then the list has one empty name, and clean_why_text gives its
 * text with no program name. */
static char **blocked_list(const JsonNode *obj, int *n_out) {
    const JsonNode *a = json_get(obj, "blocked_by");
    char **v = str_array(obj, "blocked_by", n_out);
    if (!a) return v;
    bool good = a->type == JSON_ARRAY && *n_out == a->count;
    if (good) return v;
    free_list(v, *n_out);
    *n_out = 0;
    v = calloc(1, sizeof *v);
    if (!v) return NULL;
    v[0] = dup_str("");
    if (!v[0]) { free(v); return NULL; }
    *n_out = 1;
    return v;
}

static bool get_bool(const JsonNode *obj, const char *key) {
    const JsonNode *n = json_get(obj, key);
    return n && n->type == JSON_TRUE;
}

static void set_str(char **dst, const char *s) {
    free(*dst);
    *dst = s ? dup_str(s) : NULL;
}

/* ---- the model ---- */

void clean_init(CleanModel *m) {
    memset(m, 0, sizeof *m);
    m->first_line = true;
    m->groups[CLEAN_SAFE].open = true;
    m->groups[CLEAN_REVIEW].open = false;
    m->view.level = CLEAN_LEVEL_ALL;
}

static void item_free(CleanItem *it) {
    if (!it) return;
    free(it->path);
    free(it->category);
    free(it->app);
    free(it->rule);
    free(it->text);
    free(it->project);
    free_list(it->reasons, it->n_reasons);
    free_list(it->blocked_by, it->n_blocked);
    free(it->raw);
    free(it->why_error);
    free(it);
}

typedef struct Text { const char *code, *text; } Text;

static const Text categories[] = {
    {"shader", "Shader caches"},
    {"appcache", "App caches"},
    {"pkgcache", "Package manager caches"},
    {"build", "Build output"},
    {"ai", "AI tools"},
    {"leftover", "Old installers and crash dumps"},
    {"orphan", "Left by removed apps"},
    {"stale", "Not used for a long time"},
    {"empty", "Empty folders"},
    {"shortcut", "Broken shortcuts"},
    {"unknown", "Other items"},
};

/* ---- levels ---- */

CleanLevel clean_level_default(const char *category, const char *rule) {
    if (rule && (strstr(rule, "python-env") || strstr(rule, "venv") || strstr(rule, "conda-env"))) return CLEAN_LEVEL_EXTREME;
    if (!category) return CLEAN_LEVEL_ALL;
    if (!strcmp(category, "shader") || !strcmp(category, "appcache")) return CLEAN_LEVEL_SURFACE;
    if (!strcmp(category, "pkgcache") || !strcmp(category, "leftover")) return CLEAN_LEVEL_MID;
    if (!strcmp(category, "build")) return CLEAN_LEVEL_DEEP;
    if (!strcmp(category, "ai") || !strcmp(category, "orphan") || !strcmp(category, "stale")) return CLEAN_LEVEL_EXTREME;
    return CLEAN_LEVEL_ALL;
}

static const char *const level_words[CLEAN_LEVELS] = { "surface", "mid", "deep", "extreme", "all" };
static const char *const level_texts[CLEAN_LEVELS] = { "Surface", "Mid-level", "Deep", "Extreme", "All" };
static const char *const level_helps[CLEAN_LEVELS] = {
    "Caches that apps rebuild on their own.",
    "Also package caches, old installers and crash dumps.",
    "Also the build output and the dependencies of projects.",
    "Also virtual environments, AI models, and old or leftover items.",
    "Everything the scan found.",
};

bool clean_level_parse(const char *word, CleanLevel *out) {
    if (!word) return false;
    for (int i = 0; i < CLEAN_LEVELS; i++)
        if (!_stricmp(word, level_words[i])) { if (out) *out = (CleanLevel)i; return true; }
    if (!_stricmp(word, "mid-level") || !_stricmp(word, "medium")) { if (out) *out = CLEAN_LEVEL_MID; return true; }
    return false;
}

const char *clean_level_word(CleanLevel l) { return l >= 0 && l < CLEAN_LEVELS ? level_words[l] : "all"; }
const char *clean_level_text(CleanLevel l) { return l >= 0 && l < CLEAN_LEVELS ? level_texts[l] : "All"; }
const char *clean_level_help(CleanLevel l) { return l >= 0 && l < CLEAN_LEVELS ? level_helps[l] : ""; }

/* Days from 1970-01-01 to a date of the Gregorian calendar (H. Hinnant, days_from_civil). */
static int64_t days_from_civil(int64_t y, int mo, int d) {
    y -= mo <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

int64_t clean_time_parse(const char *iso) {
    int y, mo, d, h = 0, mi = 0, s = 0;
    if (!iso || sscanf(iso, "%4d-%2d-%2dT%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &s) < 3) return 0;
    if (y < 1980 || y > 9999 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 60)
        return 0;
    return days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s;
}

static void result_free(CleanResult *r) {
    free(r->id);
    free(r->path);
    free(r->bin_path);
    free(r->why);
    free(r->error);
    free(r->app);
}

static void results_clear(CleanModel *m) {
    for (int i = 0; i < m->n_results; i++) result_free(&m->results[i]);
    m->n_results = 0;
}

void clean_excludes_clear(CleanModel *m) {
    for (int i = 0; i < m->n_excludes; i++) {
        free(m->excludes[i].path);
        free(m->excludes[i].time);
    }
    m->n_excludes = 0;
}

static void parts_clear(CleanModel *m) {
    for (int i = 0; i < m->n_parts; i++) {
        free(m->parts[i].path);
        free(m->parts[i].result);
        free(m->parts[i].why);
        free(m->parts[i].error);
    }
    m->n_parts = 0;
}

void clean_free(CleanModel *m) {
    CleanView keep = m->view;
    for (int i = 0; i < m->n_items; i++) item_free(m->items[i]);
    free(m->items);
    for (int i = 0; i < m->n_cats; i++) free(m->cats[i].code);
    free(m->cats);
    free(m->rows);
    results_clear(m);
    free(m->results);
    clean_excludes_clear(m);
    free(m->excludes);
    parts_clear(m);
    free(m->parts);
    free(m->line);
    free(m->progress_path);
    free(m->stop_path);
    free(m->stop_why);
    free(m->stop_error);
    free(m->feedback_path);
    clean_init(m);
    m->view = keep;
}

void clean_reset(CleanModel *m) { clean_free(m); }

void clean_begin_stream(CleanModel *m, bool other) {
    m->line_len = 0;
    m->skipping = false;
    m->first_line = true;
    m->hello = false;
    m->wrong_version = false;
    m->other_stream = other;
    m->error_line = false;
    m->error_why[0] = 0;
    m->unfold_done = false;
    m->unfold_parts = m->unfold_restored = m->unfold_kept = m->unfold_in_place = 0;
    m->unfold_removed = false;
    parts_clear(m);
}

void clean_begin_run(CleanModel *m) {
    clean_begin_stream(m, false);
    results_clear(m);
    for (int i = 0; i < m->n_items; i++) {
        CleanItem *it = m->items[i];
        it->outcome = CLEAN_NONE;
        it->why[0] = 0;
        free(it->why_error);
        it->why_error = NULL;
    }
    m->clean_done = false;
    m->dry_run = m->stopped = false;
    m->done_cleaned = m->done_would_clean = m->done_kept = 0;
    m->done_bytes_cleaned = m->done_bytes_would_clean = m->done_bytes_kept = 0;
    m->run_stopped = false;
    set_str(&m->stop_path, NULL);
    set_str(&m->stop_why, NULL);
    set_str(&m->stop_error, NULL);
    parts_clear(m);
    m->unfold_done = false;
}

/* ---- categories, totals and rows ---- */

static int cat_find(CleanModel *m, CleanGroup g, const char *code, bool create) {
    for (int i = 0; i < m->n_cats; i++)
        if (m->cats[i].group == g && strcmp(m->cats[i].code, code) == 0) return i;
    if (!create || !grow((void **)&m->cats, &m->cap_cats, m->n_cats + 1, sizeof(CleanCat))) return -1;
    CleanCat *c = &m->cats[m->n_cats];
    memset(c, 0, sizeof *c);
    c->code = dup_str(code);
    c->group = g;
    c->open = true;
    return m->n_cats++;
}

/* Contains `needle` (lower case ASCII) with no case. */
static bool has_text(const char *hay, const char *needle) {
    if (!hay || !*needle) return false;
    size_t n = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t k = 0;
        while (k < n && p[k] && tolower((unsigned char)p[k]) == (unsigned char)needle[k]) k++;
        if (k == n) return true;
    }
    return false;
}

static bool matches_filter(const CleanItem *it, const char *f) {
    if (!f[0]) return true;
    return has_text(it->path, f) || has_text(it->app, f) || has_text(it->rule, f) || has_text(it->text, f) ||
           has_text(clean_category_text(it->category), f) || has_text(it->category, f);
}

static bool within_limits(const CleanView *v, const CleanItem *it) {
    if (it->size < v->min_size) return false;
    if (v->min_days > 0 && (!it->last_used || it->last_used > v->now - (int64_t)v->min_days * 86400)) return false;
    return !v->only[0] || !strcmp(it->category, v->only);
}

/* The drive of an item: "C:", or the mounted volume on Linux. "" for a network folder. */
static const char *drive_of(const CleanItem *it, char *buf, size_t cap) {
    buf[0] = 0;
    if (!it->path) return buf;
#ifdef _WIN32
    if (it->path[0] && it->path[1] == ':') snprintf(buf, cap, "%c:", toupper((unsigned char)it->path[0]));
#else
    wchar_t *p = w_dup_u8(it->path), root[PLAT_PATH_MAX];
    if (p && plat_drive_root(p, root, PLAT_PATH_MAX) && plat_drive_type(root) != PLAT_DRIVE_REMOTE) u8_from_w(buf, (int)cap, root, -1);
    free(p);
#endif
    return buf;
}

/* The key of the heading of an item for the view (it->category, the app, the drive, the project or the level). */
static const char *cat_key(const CleanModel *m, const CleanItem *it, char *buf, size_t cap) {
    switch (m->view.by) {
    case CLEAN_BY_APP:
        return it->app && it->app[0] ? it->app : it->rule && it->rule[0] ? it->rule : "Other";
    case CLEAN_BY_DRIVE:
        return drive_of(it, buf, cap)[0] ? buf : "Network";
    case CLEAN_BY_PROJECT:
        return it->project && it->project[0] ? it->project : "No project";
    case CLEAN_BY_LEVEL:
        return clean_level_text(it->level);
    default:
        return it->category;
    }
}

void clean_recount(CleanModel *m) {
    char filter[sizeof m->view.filter];
    size_t fl = 0;
    for (const char *p = m->view.filter; *p && fl + 1 < sizeof filter; p++) filter[fl++] = (char)tolower((unsigned char)*p);
    while (fl > 0 && filter[fl - 1] == ' ') fl--;
    filter[fl] = 0;
    for (int i = 0; i < m->n_items; i++) {
        CleanItem *it = m->items[i];
        it->hidden = it->level > m->view.level || !within_limits(&m->view, it) || !matches_filter(it, filter);
    }
    for (int g = 0; g < CLEAN_GROUPS; g++) {
        bool open = m->groups[g].open;
        memset(&m->groups[g], 0, sizeof(CleanGroupInfo));
        m->groups[g].open = open;
    }
    for (int i = 0; i < m->n_cats; i++) {
        bool open = m->cats[i].open;
        char *code = m->cats[i].code;
        CleanGroup g = m->cats[i].group;
        memset(&m->cats[i], 0, sizeof(CleanCat));
        m->cats[i].open = open;
        m->cats[i].code = code;
        m->cats[i].group = g;
    }
    m->n_marked = 0;
    m->marked_size = 0;
    for (int i = 0; i < m->n_items; i++) {
        CleanItem *it = m->items[i];
        char kb[16];
        int ci = cat_find(m, it->group, cat_key(m, it, kb, sizeof kb), true);
        it->cat = ci;
        if (it->hidden) continue;
        CleanGroupInfo *gi = &m->groups[it->group];
        CleanCat *c = ci >= 0 ? &m->cats[ci] : NULL;
        gi->count++;
        gi->size += it->size;
        if (c) { c->count++; c->size += it->size; }
        if (it->n_blocked == 0) {
            gi->n_markable++;
            if (c) c->n_markable++;
        }
        if (it->marked) {
            gi->n_marked++;
            gi->marked_size += it->size;
            if (c) { c->n_marked++; c->marked_size += it->size; }
            m->n_marked++;
            m->marked_size += it->size;
        }
    }
}

typedef struct SortKey {
    CleanItem *it;
    int index;
    uint64_t catsize;
    const char *catcode;
} SortKey;

static CleanSort sort_by;   /* clean_rows_build sets it before qsort (one thread uses one model) */
static CleanBy sort_heads;

static const char *leaf_name(const char *p) {
    const char *s = p ? strrchr(p, PLAT_SEPC) : NULL;
    return s ? s + 1 : (p ? p : "");
}

static int sort_cmp(const void *a, const void *b) {
    const SortKey *x = a, *y = b;
    if (x->it->group != y->it->group) return (int)x->it->group - (int)y->it->group;
    if (sort_heads == CLEAN_BY_LEVEL) {   /* the headings of the levels in their order */
        if (x->it->level != y->it->level) return (int)x->it->level - (int)y->it->level;
    } else if (x->catsize != y->catsize) {
        return x->catsize > y->catsize ? -1 : 1;
    }
    int c = strcmp(x->catcode, y->catcode);
    if (c) return c;
    switch (sort_by) {
    case CLEAN_SORT_NAME:
        c = _stricmp(leaf_name(x->it->path), leaf_name(y->it->path));
        if (c) return c;
        break;
    case CLEAN_SORT_AGE:   /* the oldest first; an unknown time last */
        if (x->it->last_used != y->it->last_used) {
            if (!x->it->last_used) return 1;
            if (!y->it->last_used) return -1;
            return x->it->last_used < y->it->last_used ? -1 : 1;
        }
        break;
    case CLEAN_SORT_APP:
        c = _stricmp(x->it->app ? x->it->app : "", y->it->app ? y->it->app : "");
        if (c) return c;
        break;
    default: break;
    }
    if (x->it->size != y->it->size) return x->it->size > y->it->size ? -1 : 1;
    c = strcmp(x->it->path, y->it->path);
    if (c) return c;
    return x->index - y->index;
}

static bool row_add(CleanModel *m, CleanRowKind kind, int group, int cat, int item) {
    if (!grow((void **)&m->rows, &m->cap_rows, m->n_rows + 1, sizeof(CleanRow))) return false;
    CleanRow *r = &m->rows[m->n_rows++];
    r->kind = kind;
    r->group = group;
    r->cat = cat;
    r->item = item;
    return true;
}

/* The items that the view shows, in the order of the list. keys has space for all items. */
static int view_order(const CleanModel *m, SortKey *keys) {
    int nk = 0;
    for (int i = 0; i < m->n_items; i++) {
        CleanItem *it = m->items[i];
        if (it->hidden || it->cat < 0) continue;
        keys[nk].it = it;
        keys[nk].index = i;
        keys[nk].catsize = m->cats[it->cat].size;
        keys[nk].catcode = m->cats[it->cat].code;
        nk++;
    }
    sort_by = m->view.sort;
    sort_heads = m->view.by;
    qsort(keys, (size_t)nk, sizeof *keys, sort_cmp);
    return nk;
}

void clean_rows_build(CleanModel *m) {
    clean_recount(m);
    m->n_rows = 0;
    if (m->n_items == 0) return;
    SortKey *keys = malloc((size_t)m->n_items * sizeof *keys);
    if (!keys) return;
    int nk = view_order(m, keys);
    int cur_group = -1, cur_cat = -1;
    for (int k = 0; k < nk; k++) {
        const CleanItem *it = keys[k].it;
        int g = (int)it->group;
        if (g != cur_group) {
            cur_group = g;
            cur_cat = -1;
            if (!row_add(m, CLEAN_ROW_GROUP, g, -1, -1)) break;
        }
        if (!m->groups[g].open) continue;
        if (it->cat != cur_cat) {
            cur_cat = it->cat;
            if (!row_add(m, CLEAN_ROW_CATEGORY, g, cur_cat, -1)) break;
        }
        if (!m->cats[cur_cat].open) continue;
        if (!row_add(m, CLEAN_ROW_ITEM, g, cur_cat, keys[k].index)) break;
    }
    free(keys);
}

void clean_group_open(CleanModel *m, CleanGroup g, bool open) {
    if (g < 0 || g >= CLEAN_GROUPS) return;
    m->groups[g].open = open;
    clean_rows_build(m);
}

void clean_cat_open(CleanModel *m, int cat, bool open) {
    if (cat < 0 || cat >= m->n_cats) return;
    m->cats[cat].open = open;
    clean_rows_build(m);
}

/* ---- marks ---- */

static void mark_one(CleanItem *it, bool on) {
    if (it->n_blocked > 0) { it->marked = false; return; }
    it->marked = on;
}

void clean_mark_item(CleanModel *m, int item, bool on) {
    if (item < 0 || item >= m->n_items) return;
    mark_one(m->items[item], on);
    clean_recount(m);
}

void clean_mark_cat(CleanModel *m, int cat, bool on) {
    if (cat < 0 || cat >= m->n_cats) return;
    for (int i = 0; i < m->n_items; i++)
        if (m->items[i]->cat == cat && !m->items[i]->hidden) mark_one(m->items[i], on);
    clean_recount(m);
}

void clean_mark_group(CleanModel *m, CleanGroup g, bool on) {
    for (int i = 0; i < m->n_items; i++)
        if (m->items[i]->group == g && !m->items[i]->hidden) mark_one(m->items[i], on);
    clean_recount(m);
}

static CleanMark state_of(int n_marked, int n_markable) {
    if (n_marked <= 0) return CLEAN_MARK_NONE;
    return n_marked >= n_markable ? CLEAN_MARK_ALL : CLEAN_MARK_SOME;
}

CleanMark clean_cat_state(const CleanModel *m, int cat) {
    if (cat < 0 || cat >= m->n_cats) return CLEAN_MARK_NONE;
    return state_of(m->cats[cat].n_marked, m->cats[cat].n_markable);
}

CleanMark clean_group_state(const CleanModel *m, CleanGroup g) {
    if (g < 0 || g >= CLEAN_GROUPS) return CLEAN_MARK_NONE;
    return state_of(m->groups[g].n_marked, m->groups[g].n_markable);
}

void clean_unmark_kept(CleanModel *m) {
    for (int i = 0; i < m->n_items; i++)
        if (m->items[i]->outcome == CLEAN_KEPT) m->items[i]->marked = false;
    clean_recount(m);
}

/* ---- the view ---- */

static void cats_clear(CleanModel *m) {
    for (int i = 0; i < m->n_cats; i++) free(m->cats[i].code);
    m->n_cats = 0;
}

/* The mark that an item gets when the view starts to show it. */
static bool first_mark(const CleanModel *m, const CleanItem *it) {
    return it->n_blocked == 0 && it->outcome != CLEAN_KEPT && (it->group == CLEAN_SAFE || m->view.mark_review);
}

void clean_set_level(CleanModel *m, CleanLevel level) {
    if (level < 0 || level >= CLEAN_LEVELS) level = CLEAN_LEVEL_ALL;
    CleanLevel was = m->view.level;
    m->view.level = level;
    for (int i = 0; i < m->n_items; i++) {
        CleanItem *it = m->items[i];
        bool shown_before = it->level <= was, shown_now = it->level <= level;
        if (shown_before && !shown_now) it->marked = false;   /* a hidden item never moves */
        else if (!shown_before && shown_now) it->marked = first_mark(m, it);
    }
    clean_rows_build(m);
}

void clean_set_filter(CleanModel *m, const char *text) {
    snprintf(m->view.filter, sizeof m->view.filter, "%s", text ? text : "");
    clean_rows_build(m);
}

void clean_set_limits(CleanModel *m, uint64_t min_size, int min_days, int64_t now, const char *category) {
    m->view.min_size = min_size;
    m->view.min_days = min_days > 0 ? min_days : 0;
    m->view.now = now;
    snprintf(m->view.only, sizeof m->view.only, "%s", category ? category : "");
    clean_rows_build(m);
}

void clean_set_sort(CleanModel *m, CleanSort sort) {
    m->view.sort = sort >= 0 && sort < CLEAN_SORTS ? sort : CLEAN_SORT_SIZE;
    clean_rows_build(m);
}

void clean_set_by(CleanModel *m, CleanBy by) {
    by = by >= 0 && by < CLEAN_BYS ? by : CLEAN_BY_CATEGORY;
    if (by != m->view.by) cats_clear(m);   /* the headings of the old view go */
    m->view.by = by;
    clean_rows_build(m);
}

const char *clean_cat_label(const CleanModel *m, int cat) {
    if (cat < 0 || cat >= m->n_cats) return "";
    return m->view.by == CLEAN_BY_CATEGORY ? clean_category_text(m->cats[cat].code) : m->cats[cat].code;
}

void clean_level_totals(const CleanModel *m, int count[CLEAN_LEVELS], uint64_t bytes[CLEAN_LEVELS]) {
    for (int l = 0; l < CLEAN_LEVELS; l++) { count[l] = 0; bytes[l] = 0; }
    for (int i = 0; i < m->n_items; i++) {
        const CleanItem *it = m->items[i];
        for (int l = it->level; l < CLEAN_LEVELS; l++) { count[l]++; bytes[l] += it->size; }
    }
}

static int mark_set(CleanModel *m, CleanItem *it, bool on) {
    bool was = it->marked;
    mark_one(it, on);
    (void)m;
    return was != it->marked;
}

int clean_mark_visible(CleanModel *m, bool on) {
    int n = 0;
    for (int i = 0; i < m->n_items; i++)
        if (!m->items[i]->hidden) n += mark_set(m, m->items[i], on);
    clean_recount(m);
    return n;
}

int clean_mark_level(CleanModel *m) {
    int n = 0;
    for (int i = 0; i < m->n_items; i++)
        if (!m->items[i]->hidden) n += mark_set(m, m->items[i], first_mark(m, m->items[i]));
    clean_recount(m);
    return n;
}

int clean_mark_invert(CleanModel *m) {
    int n = 0;
    for (int i = 0; i < m->n_items; i++)
        if (!m->items[i]->hidden) n += mark_set(m, m->items[i], !m->items[i]->marked);
    clean_recount(m);
    return n;
}

int clean_mark_older(CleanModel *m, int days, int64_t now) {
    int n = 0;
    int64_t limit = now - (int64_t)days * 86400;
    for (int i = 0; i < m->n_items; i++) {
        CleanItem *it = m->items[i];
        if (it->hidden || !it->last_used) continue;
        if (it->last_used <= limit) n += mark_set(m, it, true);
    }
    clean_recount(m);
    return n;
}

int clean_mark_app(CleanModel *m, const char *app, bool on) {
    int n = 0;
    if (!app || !*app) return 0;
    for (int i = 0; i < m->n_items; i++) {
        CleanItem *it = m->items[i];
        const char *a = it->app && it->app[0] ? it->app : it->rule ? it->rule : "";
        if (!it->hidden && !strcmp(a, app)) n += mark_set(m, it, on);
    }
    clean_recount(m);
    return n;
}

int clean_mark_group_safe(CleanModel *m) {
    int n = 0;
    for (int i = 0; i < m->n_items; i++) {
        CleanItem *it = m->items[i];
        if (it->hidden) continue;
        n += mark_set(m, it, it->group == CLEAN_SAFE && it->outcome != CLEAN_KEPT);
    }
    clean_recount(m);
    return n;
}

int clean_mark_project(CleanModel *m, const char *project, bool on) {
    int n = 0;
    if (!project || !*project) return 0;
    for (int i = 0; i < m->n_items; i++) {
        CleanItem *it = m->items[i];
        if (!it->hidden && it->project && !strcmp(it->project, project)) n += mark_set(m, it, on);
    }
    clean_recount(m);
    return n;
}

/* ---- the history ---- */

void clean_done_text(int64_t items, int64_t deleted, const char *size, char *out, size_t cap) {
    long long d = (long long)(deleted < 0 ? 0 : deleted > items ? items : deleted), b = (long long)items - d;
    if (!d) snprintf(out, cap, "Moved %lld %s (%s) to the " W_BIN, b, b == 1 ? "item" : "items", size);
    else if (!b) snprintf(out, cap, "Deleted %lld %s permanently (%s)", d, d == 1 ? "item" : "items", size);
    else snprintf(out, cap, "Moved %lld %s to the " W_BIN " and deleted %lld permanently (%s)", b, b == 1 ? "item" : "items", d, size);
}

/* The number of permanent deletes has its own line after the line of its clean: "<when> <number> 0 gone". An older version
 * skips a line of a kind that it does not know, so it reads the clean as before. */
static bool gone_line(const char *p) {
    for (int t = 0; t < 3; t++) {
        p += strcspn(p, "\t\n");
        if (*p++ != '\t') return false;
    }
    return !strncmp(p, "gone\t", 5);
}

char *clean_history_add(const char *old, const CleanHist *e, int max_lines) {
    char scope[sizeof e->scope];
    size_t k = 0;
    for (const char *p = e->scope; *p && k + 1 < sizeof scope; p++) scope[k++] = *p == '\t' || *p == '\n' || *p == '\r' ? ' ' : *p;
    scope[k] = 0;
    char line[700];
    int ll = snprintf(line, sizeof line, "%lld\t%d\t%llu\t%s\t%s\n", (long long)e->when, e->items, (unsigned long long)e->bytes,
                      e->kind[0] ? e->kind : "clean", scope);
    if (ll < 0) return NULL;
    if (e->deleted > 0 && (size_t)ll < sizeof line - 48)
        ll += snprintf(line + ll, sizeof line - (size_t)ll, "%lld\t%d\t0\tgone\t\n", (long long)e->when, e->deleted);
    size_t ol = old ? strlen(old) : 0;
    char *out = malloc((size_t)ll + ol + 1);
    if (!out) return NULL;
    memcpy(out, line, (size_t)ll);
    size_t len = (size_t)ll;
    int lines = 1;
    const char *p = old;
    while (p && *p && (lines < max_lines || gone_line(p))) {
        const char *e2 = strchr(p, '\n');
        size_t n = e2 ? (size_t)(e2 - p) + 1 : strlen(p);
        bool more = gone_line(p);   /* it belongs to the line before it */
        if (n > 1) {
            memcpy(out + len, p, n);
            len += n;
            if (!e2) out[len++] = '\n';
            lines += !more;
        }
        p += n;
    }
    out[len] = 0;
    return out;
}

int clean_history_parse(const char *text, CleanHist *out, int cap) {
    int n = 0;
    const char *p = text;
    while (p && *p && (n < cap || gone_line(p))) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[700];
        if (len < sizeof line) {
            memcpy(line, p, len);
            line[len] = 0;
            char *f[5] = { 0 };
            int nf = 0;
            char *q = line;
            f[nf++] = q;
            while (*q && nf < 5) { if (*q == '\t') { *q = 0; f[nf++] = q + 1; } q++; }
            if (nf == 5) {
                CleanHist h = { 0 };
                char *end = NULL;
                h.when = strtoll(f[0], &end, 10);
                bool ok = end && !*end && h.when > 0;
                h.items = (int)strtol(f[1], &end, 10);
                ok = ok && end && !*end && h.items >= 0;
                h.bytes = strtoull(f[2], &end, 10);
                ok = ok && end && !*end;
                if (ok && !strcmp(f[3], "gone") && n && out[n - 1].when == h.when) out[n - 1].deleted = h.items < out[n - 1].items ? h.items : out[n - 1].items;
                ok = ok && (!strcmp(f[3], "clean") || !strcmp(f[3], "rule") || !strcmp(f[3], "undo"));
                if (ok) {
                    snprintf(h.kind, sizeof h.kind, "%s", f[3]);
                    snprintf(h.scope, sizeof h.scope, "%s", f[4]);
                    out[n++] = h;
                }
            }
        }
        if (!e) break;
        p = e + 1;
    }
    return n;
}

int clean_drive_totals(const CleanModel *m, char drive[][CLEAN_DRIVE], uint64_t *bytes, int cap) {
    int n = 0;
    for (int i = 0; i < m->n_items; i++) {
        const CleanItem *it = m->items[i];
        if (!it->marked || it->hidden) continue;
        char d[CLEAN_DRIVE];
        drive_of(it, d, sizeof d);
        int k = 0;
        while (k < n && strcmp(drive[k], d)) k++;
        if (k == n) {
            if (n >= cap) continue;
            snprintf(drive[n], CLEAN_DRIVE, "%s", d);
            bytes[n++] = 0;
        }
        bytes[k] += it->size;
    }
    return n;
}

/* ---- lists ---- */

bool clean_write_list(const CleanModel *m, CleanWriteFn fn, void *user) {
    for (int i = 0; i < m->n_items; i++) {
        const CleanItem *it = m->items[i];
        if (!it->marked || it->hidden || !it->raw) continue;
        if (!fn(it->raw, strlen(it->raw), user) || !fn("\n", 1, user)) return false;
    }
    return true;
}

static bool write_file_cb(const char *data, size_t n, void *user) { return fwrite(data, 1, n, (FILE *)user) == n; }

bool clean_write_list_file(const CleanModel *m, FILE *f) { return clean_write_list(m, write_file_cb, f); }

typedef struct MemSink { char *buf; size_t len, cap; } MemSink;

static bool write_mem_cb(const char *data, size_t n, void *user) {
    MemSink *s = user;
    if (s->len + n + 1 > s->cap) {
        size_t nc = s->cap ? s->cap * 2 : 4096;
        while (nc < s->len + n + 1) nc *= 2;
        char *p = realloc(s->buf, nc);
        if (!p) return false;
        s->buf = p;
        s->cap = nc;
    }
    memcpy(s->buf + s->len, data, n);
    s->len += n;
    s->buf[s->len] = 0;
    return true;
}

char *clean_write_list_mem(const CleanModel *m, size_t *len) {
    MemSink s = {0};
    if (!write_mem_cb("", 0, &s) || !clean_write_list(m, write_mem_cb, &s)) {
        free(s.buf);
        return NULL;
    }
    if (len) *len = s.len;
    return s.buf;
}

/* ---- the report ---- */

static bool put(MemSink *s, const char *t) { return write_mem_cb(t ? t : "", t ? strlen(t) : 0, s); }

/* One cell with its quotes. A cell that starts as a formula gets a ' before it, because a file name is not to be trusted. */
static bool put_cell(MemSink *s, const char *t, bool last) {
    if (!t) t = "";
    bool ok = put(s, "\"") && (!*t || !strchr("=+-@\t\r", *t) || put(s, "'"));
    for (const char *p = t; ok && *p; p++) ok = write_mem_cb(p, 1, s) && (*p != '"' || put(s, "\""));
    return ok && put(s, last ? "\"\r\n" : "\",");
}

static bool put_json(MemSink *s, const char *t) {
    if (!t) return put(s, "null");
    bool ok = put(s, "\"");
    for (const char *p = t; ok && *p; p++) {
        char e[8];
        if (*p == '"' || *p == '\\') { snprintf(e, sizeof e, "\\%c", *p); ok = put(s, e); }
        else if ((unsigned char)*p < 0x20) { snprintf(e, sizeof e, "\\u%04x", (unsigned char)*p); ok = put(s, e); }
        else ok = write_mem_cb(p, 1, s);
    }
    return ok && put(s, "\"");
}

/* Seconds since 1970 as "2026-11-21T07:54:16Z", "" for 0 (H. Hinnant, civil_from_days). */
static const char *iso_time(int64_t t, char *buf, size_t cap) {
    buf[0] = 0;
    if (t <= 0) return buf;
    int64_t z = t / 86400 + 719468, sec = t % 86400, era = z / 146097, doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153, mo = mp < 10 ? mp + 3 : mp - 9;
    snprintf(buf, cap, "%04d-%02d-%02dT%02d:%02d:%02dZ", (int)(yoe + era * 400 + (mo <= 2)), (int)mo, (int)(doy - (153 * mp + 2) / 5 + 1),
             (int)(sec / 3600), (int)(sec / 60 % 60), (int)(sec % 60));
    return buf;
}

int clean_categories(const CleanModel *m, const char *codes[], int cap) {
    int n = 0;
    for (size_t c = 0; c < sizeof categories / sizeof categories[0] && n < cap; c++)
        for (int i = 0; i < m->n_items; i++)
            if (m->items[i]->level <= m->view.level && !strcmp(m->items[i]->category, categories[c].code)) { codes[n++] = categories[c].code; break; }
    return n;
}

char *clean_report(const CleanModel *m, CleanReport kind, const char *scope, int64_t now, size_t *len) {
    MemSink s = {0};
    SortKey *keys = malloc((size_t)(m->n_items ? m->n_items : 1) * sizeof *keys);
    if (!keys) return NULL;
    int n = view_order(m, keys);
    char num[64], when[32];
    uint64_t bytes = 0;
    for (int k = 0; k < n; k++) bytes += keys[k].it->size;
    bool ok;
    if (kind == CLEAN_CSV) {
        ok = put(&s, "\xEF\xBB\xBFPath,Kind,Size (bytes),Files,Group,Category,Level,App,Rule,Last used,In use by,Marked,Reason\r\n");
    } else {
        ok = put(&s, "{\n  \"report\": \"clean\",\n  \"version\": 1,\n  \"created\": ") && put_json(&s, iso_time(now, when, sizeof when)) &&
             put(&s, ",\n  \"scope\": ") && put_json(&s, scope) && put(&s, ",\n  \"level\": ") && put_json(&s, clean_level_word(m->view.level));
        snprintf(num, sizeof num, ",\n  \"min_size\": %llu", (unsigned long long)m->view.min_size);
        ok = ok && put(&s, num);
        snprintf(num, sizeof num, ",\n  \"min_days\": %d,\n  \"category\": ", m->view.min_days);
        ok = ok && put(&s, num) && put_json(&s, m->view.only[0] ? m->view.only : NULL) && put(&s, ",\n  \"search\": ") &&
             put_json(&s, m->view.filter[0] ? m->view.filter : NULL);
        snprintf(num, sizeof num, ",\n  \"count\": %d,\n  \"bytes\": %llu", n, (unsigned long long)bytes);
        ok = ok && put(&s, num) && put(&s, ",\n  \"items\": [");
    }
    for (int k = 0; ok && k < n; k++) {
        const CleanItem *it = keys[k].it;
        char size[32], files[32];
        const char *used = iso_time(it->last_used, when, sizeof when), *group = it->group == CLEAN_SAFE ? "safe" : "review";
        const char *by = it->n_blocked > 0 ? it->blocked_by[0] : NULL;
        snprintf(size, sizeof size, "%llu", (unsigned long long)it->size);
        snprintf(files, sizeof files, "%llu", (unsigned long long)it->files);
        if (kind == CLEAN_CSV) {
            ok = put_cell(&s, it->path, false) && put_cell(&s, it->is_dir ? "folder" : "file", false) && put_cell(&s, size, false) &&
                 put_cell(&s, files, false) && put_cell(&s, group, false) && put_cell(&s, clean_category_text(it->category), false) &&
                 put_cell(&s, clean_level_text(it->level), false) && put_cell(&s, it->app, false) && put_cell(&s, it->rule, false) &&
                 put_cell(&s, used, false) && put_cell(&s, by, false) && put_cell(&s, it->marked ? "yes" : "no", false) &&
                 put_cell(&s, it->text, true);
            continue;
        }
        ok = put(&s, k ? ",\n    { \"path\": " : "\n    { \"path\": ") && put_json(&s, it->path) && put(&s, ", \"kind\": ") &&
             put_json(&s, it->is_dir ? "folder" : "file") && put(&s, ", \"size\": ") && put(&s, size) && put(&s, ", \"files\": ") &&
             put(&s, files) && put(&s, ", \"group\": ") && put_json(&s, group) && put(&s, ", \"category\": ") && put_json(&s, it->category) &&
             put(&s, ", \"level\": ") && put_json(&s, clean_level_word(it->level)) && put(&s, ", \"app\": ") && put_json(&s, it->app) &&
             put(&s, ", \"rule\": ") && put_json(&s, it->rule) && put(&s, ", \"last_used\": ") && put_json(&s, *used ? used : NULL) &&
             put(&s, ", \"in_use_by\": ") && put_json(&s, by) && put(&s, ", \"marked\": ") && put(&s, it->marked ? "true" : "false") &&
             put(&s, ", \"reason\": ") && put_json(&s, it->text) && put(&s, " }");
    }
    if (ok && kind == CLEAN_JSON) ok = put(&s, n ? "\n  ]\n}\n" : "]\n}\n");
    free(keys);
    if (!ok) { free(s.buf); return NULL; }
    if (len) *len = s.len;
    return s.buf;
}

bool clean_marked_has_review(const CleanModel *m) {
    for (int i = 0; i < m->n_items; i++)
        if (m->items[i]->marked && !m->items[i]->hidden && m->items[i]->group == CLEAN_REVIEW) return true;
    return false;
}

static bool confirmed(const CleanItem *it) {
    return it->marked && !it->hidden && it->n_blocked == 0 && it->outcome == CLEAN_WOULD_CLEAN && it->raw;
}

bool clean_write_confirmed(const CleanModel *m, CleanWriteFn fn, void *user) {
    for (int i = 0; i < m->n_items; i++) {
        const CleanItem *it = m->items[i];
        if (!confirmed(it)) continue;
        if (!fn(it->raw, strlen(it->raw), user) || !fn("\n", 1, user)) return false;
    }
    return true;
}

static bool needs_admin(const CleanItem *it) {
    return it->marked && !it->hidden && it->n_blocked == 0 && it->outcome == CLEAN_KEPT && !strcmp(it->why, "needs_admin");
}

bool clean_write_confirmed_admin(const CleanModel *m, CleanWriteFn fn, void *user) {
    for (int i = 0; i < m->n_items; i++) {
        const CleanItem *it = m->items[i];
        if (!confirmed(it) && !needs_admin(it)) continue;
        if (!fn(it->raw, strlen(it->raw), user) || !fn("\n", 1, user)) return false;
    }
    return true;
}

int clean_admin_count(const CleanModel *m, uint64_t *bytes, bool *has_review) {
    int n = 0;
    if (bytes) *bytes = 0;
    if (has_review) *has_review = false;
    for (int i = 0; i < m->n_items; i++) {
        const CleanItem *it = m->items[i];
        if (!needs_admin(it)) continue;
        n++;
        if (bytes) *bytes += it->size;
        if (has_review && it->group == CLEAN_REVIEW) *has_review = true;
    }
    return n;
}

int clean_confirmed_count(const CleanModel *m, bool *has_review) {
    int n = 0;
    bool review = false;
    for (int i = 0; i < m->n_items; i++) {
        if (!confirmed(m->items[i])) continue;
        n++;
        if (m->items[i]->group == CLEAN_REVIEW) review = true;
    }
    if (has_review) *has_review = review;
    return n;
}

/* ---- find and remove ---- */

int clean_find_id(const CleanModel *m, const char *id) {
    if (!id || !*id) return -1;
    for (int i = 0; i < m->n_items; i++)
        if (strcmp(m->items[i]->id, id) == 0) return i;
    return -1;
}

static char fold_ch(char c) {
    if (c == '/') return PLAT_SEPC;
    if (PLAT_ROOT_LEN > 1 && c >= 'A' && c <= 'Z') return (char)(c - 'A' + 'a');
    return c;
}

static bool path_eq(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (fold_ch(*a) != fold_ch(*b)) return false;
    return !*a && !*b;
}

int clean_find_path(const CleanModel *m, const char *path) {
    if (!path) return -1;
    for (int i = 0; i < m->n_items; i++)
        if (path_eq(m->items[i]->path, path)) return i;
    return -1;
}

static void remove_at(CleanModel *m, int i) {
    item_free(m->items[i]);
    memmove(&m->items[i], &m->items[i + 1], (size_t)(m->n_items - i - 1) * sizeof(CleanItem *));
    m->n_items--;
}

int clean_remove_path(CleanModel *m, const char *path) {
    int removed = 0;
    if (!path) return 0;
    for (int i = m->n_items - 1; i >= 0; i--)
        if (path_eq(m->items[i]->path, path)) { remove_at(m, i); removed++; }
    if (removed) clean_rows_build(m);
    return removed;
}

int clean_remove_missing(CleanModel *m, bool (*exists)(const char *path, void *user), void *user) {
    int removed = 0;
    for (int i = m->n_items - 1; i >= 0; i--)
        if (!exists(m->items[i]->path, user)) { remove_at(m, i); removed++; }
    if (removed) clean_rows_build(m);
    return removed;
}

/* ---- the lines ---- */

static bool add_candidate(CleanModel *m, const JsonNode *o, const char *raw, size_t raw_len) {
    const char *id = json_get_str(o, "id"), *path = json_get_str(o, "path");
    if (!id || !*id || !path || !*path || has_nul(o, "path")) return false;
    CleanItem *it = calloc(1, sizeof *it);
    if (!it) return false;
    copy_small(it->id, sizeof it->id, id);
    it->path = dup_str(path);
    const char *kind = json_get_str(o, "kind");
    it->is_dir = !kind || strcmp(kind, "file") != 0;
    it->size = num_u64(o, "size");
    it->files = num_u64(o, "files");
    it->shared = num_u64(o, "shared");
    const char *group = json_get_str(o, "group");
    it->group = group && strcmp(group, "safe") == 0 ? CLEAN_SAFE : CLEAN_REVIEW;   /* a missing group is the careful one */
    const char *cat = json_get_str(o, "category");
    it->category = dup_str(cat && *cat ? cat : "unknown");
    it->app = dup_str(json_get_str(o, "app"));
    it->rule = dup_str(json_get_str(o, "rule"));
    it->text = dup_str(json_get_str(o, "text"));
    it->project = dup_str(json_get_str(o, "project"));
    it->reasons = str_array(o, "reasons", &it->n_reasons);
    it->blocked_by = blocked_list(o, &it->n_blocked);
    it->score_want = json_get_num(o, "score_want", 0);
    if (!clean_level_parse(json_get_str(o, "level"), &it->level)) it->level = clean_level_default(it->category, it->rule);
    it->last_used = clean_time_parse(json_get_str(o, "last_used"));
    it->raw = dup_n(raw, raw_len);
    if (!it->path || !it->category || !it->raw || !grow((void **)&m->items, &m->cap_items, m->n_items + 1, sizeof(CleanItem *))) {
        item_free(it);
        return false;
    }
    /* An item gets its first mark when it arrives. The `done` line does not mark again, so a change of the user during
     * the scan stays. */
    it->marked = it->level <= m->view.level && first_mark(m, it);
    m->items[m->n_items++] = it;
    return true;
}

static void result_add(CleanModel *m, CleanOutcome o, const JsonNode *line, const CleanItem *it) {
    if (!grow((void **)&m->results, &m->cap_results, m->n_results + 1, sizeof(CleanResult))) return;
    CleanResult *r = &m->results[m->n_results];
    memset(r, 0, sizeof *r);
    r->outcome = o;
    const char *id = json_get_str(line, "id"), *path = json_get_str(line, "path");
    r->id = dup_str(id ? id : (it ? it->id : ""));
    r->path = dup_str(path ? path : (it ? it->path : ""));
    const char *bin = json_get_str(line, "bin_path");
    r->bin_path = bin && *bin ? dup_str(bin) : NULL;
    const char *why = json_get_str(line, "why"), *err = json_get_str(line, "error");
    r->why = why && *why ? dup_str(why) : NULL;
    r->error = err && *err ? dup_str(err) : NULL;
    int nb = 0;
    char **bb = blocked_list(line, &nb);
    r->app = nb > 0 && bb[0][0] ? dup_str(bb[0]) : NULL;
    free_list(bb, nb);
    const char *kind = json_get_str(line, "kind");
    r->is_dir = kind ? strcmp(kind, "file") != 0 : (it ? it->is_dir : true);
    const char *group = json_get_str(line, "group");
    r->group = group ? (strcmp(group, "safe") == 0 ? CLEAN_SAFE : CLEAN_REVIEW) : (it ? it->group : CLEAN_REVIEW);
    r->size = json_get(line, "size") ? num_u64(line, "size") : (it ? it->size : 0);
    /* Ravager gives size 0 for an item that it kept before its evaluation: the size of the list is then correct */
    if (r->size == 0 && o == CLEAN_KEPT && it) r->size = it->size;
    r->folded = num_int(line, "folded");
    r->deleted = get_bool(line, "deleted");
    r->left = num_u64(line, "left");
    m->n_results++;
}

/* The work of an item: its files, and a part for the checks that each item needs. */
static uint64_t item_work(const CleanItem *it) { return it->files + 40; }

double clean_progress(const CleanModel *m) {
    if (!m->work_total) return 0;
    /* files_seen: the files that are gone, also of the items in work */
    double now = (double)m->work_done + (m->files_seen > m->work_deleted ? (double)(m->files_seen - m->work_deleted) : 0);
    return now >= (double)m->work_total ? 1 : now / (double)m->work_total;
}

/* Programs that Conqueror never closes: the desktop with its taskbar, the parts of the system, and Conqueror. */
static bool keep_open(const char *name) {
    static const char *const keep[] = { "explorer", "conqueror", "dwm", "sihost", "svchost", "csrss", "winlogon", "wininit", "services", "lsass",
                                        "ctfmon", "taskhostw", "runtimebroker", "shellexperiencehost", "startmenuexperiencehost", "searchhost",
                                        "textinputhost", "systemd", "gnome-shell", "plasmashell", "kwin_wayland", "kwin_x11", "Xorg", "Xwayland" };
    for (size_t i = 0; i < sizeof keep / sizeof keep[0]; i++) {
        size_t k = strlen(keep[i]);
        if (!_strnicmp(name, keep[i], k) && (!name[k] || !_stricmp(name + k, ".exe") || i == 1)) return true;   /* 1: also ConquerorOpen */
    }
    return false;
}

int clean_blocking_apps(const CleanModel *m, char (*names)[CLEAN_APP_CAP], int cap, int *items, uint64_t *bytes) {
    int n = 0;
    *items = 0;
    *bytes = 0;
    for (int i = 0; i < m->n_items; i++) {
        const CleanItem *it = m->items[i];
        if (it->hidden || it->n_blocked <= 0) continue;
        bool can = true;   /* an item that also needs a program from the list above stays in use */
        for (int b = 0; b < it->n_blocked; b++) can &= !keep_open(it->blocked_by[b]);
        if (!can) continue;
        (*items)++;
        *bytes += it->size;
        for (int b = 0; b < it->n_blocked; b++) {
            const char *name = it->blocked_by[b];
            int k = 0;
            while (k < n && _stricmp(names[k], name)) k++;
            if (k == n && n < cap && *name && strlen(name) < CLEAN_APP_CAP) snprintf(names[n++], CLEAN_APP_CAP, "%s", name);
        }
    }
    return n;
}

/* The line `clean`. Returns true when the list changed (an item left or lost its mark). */
static bool apply_clean_line(CleanModel *m, const JsonNode *line, const char *result) {
    CleanOutcome o;
    if (strcmp(result, "cleaned") == 0) o = CLEAN_CLEANED;
    else if (strcmp(result, "would_clean") == 0) o = CLEAN_WOULD_CLEAN;
    else if (strcmp(result, "kept") == 0) o = CLEAN_KEPT;
    else return false;
    int idx = clean_find_id(m, json_get_str(line, "id"));
    if (idx < 0) idx = clean_find_path(m, json_get_str(line, "path"));
    CleanItem *it = idx >= 0 ? m->items[idx] : NULL;
    result_add(m, o, line, it);
    if (!it) return false;
    m->work_done += item_work(it);
    if (o == CLEAN_CLEANED && get_bool(line, "deleted")) m->work_deleted += it->files;
    if (o == CLEAN_CLEANED) {
        remove_at(m, idx);
        return true;
    }
    it->outcome = o;
    if (o == CLEAN_KEPT) {
        copy_small(it->why, sizeof it->why, json_get_str(line, "why"));
        set_str(&it->why_error, json_get_str(line, "error"));
        if (it->why_error && !*it->why_error) set_str(&it->why_error, NULL);
        int n = 0;
        char **bb = blocked_list(line, &n);
        if (n > 0) {
            free_list(it->blocked_by, it->n_blocked);
            it->blocked_by = bb;
            it->n_blocked = n;
            it->marked = false;   /* a blocked item never has a mark */
            return true;
        } else {
            free_list(bb, n);
        }
    }
    return false;
}

bool clean_apply(CleanModel *m, const JsonNode *line) {
    const char *result = json_get_str(line, "result");
    if (!result) return false;
    if (apply_clean_line(m, line, result)) clean_rows_build(m);
    else clean_recount(m);
    return true;
}

/* Returns true when the list changed. */
static bool handle_line(CleanModel *m, const char *raw, size_t len) {
    JsonNode *o = json_parse(raw, len);
    if (!o || o->type != JSON_OBJECT) { json_free(o); m->bad_lines++; return false; }
    const char *type = json_get_str(o, "type");
    if (!type) { json_free(o); m->bad_lines++; return false; }
    bool changed = false;
    if (strcmp(type, "hello") == 0) {
        const char *tool = json_get_str(o, "tool");
        m->hello = true;
        if (!tool || strcmp(tool, "ravager") != 0 || json_get_num(o, "v", 0) != 1) m->wrong_version = true;
        copy_small(m->tool_version, sizeof m->tool_version, json_get_str(o, "version"));
        copy_small(m->rules_version, sizeof m->rules_version, json_get_str(o, "rules"));
    } else if (m->wrong_version) {
        /* ignore everything after a hello of a wrong program or version */
    } else if (strcmp(type, "progress") == 0) {
        m->dirs = num_u64(o, "dirs");
        m->files_seen = num_u64(o, "files");
        m->bytes_seen = num_u64(o, "bytes");
        set_str(&m->progress_path, json_get_str(o, "path"));
    } else if (strcmp(type, "candidate") == 0) {
        if (add_candidate(m, o, raw, len)) changed = true;
        else m->bad_lines++;
    } else if (strcmp(type, "skipped") == 0) {
        const char *why = json_get_str(o, "why");
        m->skipped++;
        if (why && (strcmp(why, "denied") == 0 || strcmp(why, "error") == 0)) m->unread++;
    } else if (strcmp(type, "clean") == 0) {
        const char *result = json_get_str(o, "result");
        if (has_nul(o, "path") || has_nul(o, "bin_path")) m->bad_lines++;   /* a path with a NUL inside: refused */
        else if (result && apply_clean_line(m, o, result)) changed = true;
    } else if (strcmp(type, "error") == 0) {
        m->error_line = true;
        copy_small(m->error_why, sizeof m->error_why, json_get_str(o, "why"));
        /* An `error` line of a clean stops the run. In another stream (unfold, feedback), and for `bad_data_dir`
         * (Ravager refused the data folder before it read the list), it is only a failure of the process. */
        if (!m->other_stream && strcmp(m->error_why, "bad_data_dir") != 0) {
            m->run_stopped = true;
            set_str(&m->stop_path, json_get_str(o, "path"));
            set_str(&m->stop_why, json_get_str(o, "why"));
            set_str(&m->stop_error, json_get_str(o, "error"));
        }
    } else if (strcmp(type, "done") == 0) {
        if (json_get(o, "candidates")) {   /* the end of a scan */
            m->scan_done = true;
            m->done_candidates = num_int(o, "candidates");
            m->done_skipped = num_int(o, "skipped");
            m->done_bytes_safe = num_u64(o, "bytes_safe");
            m->done_bytes_review = num_u64(o, "bytes_review");
            m->done_bytes_blocked = num_u64(o, "bytes_blocked");
            m->done_elapsed_ms = num_u64(o, "elapsed_ms");
            changed = true;
        } else if (json_get(o, "restored")) {   /* the end of an unfold */
            m->unfold_done = true;
            m->unfold_parts = num_int(o, "parts");
            m->unfold_restored = num_int(o, "restored");
            m->unfold_kept = num_int(o, "kept");
            m->unfold_in_place = num_int(o, "in_place");
            m->unfold_removed = get_bool(o, "removed");
        } else {                                 /* the end of a clean */
            m->clean_done = true;
            m->dry_run = get_bool(o, "dry_run");
            m->stopped = get_bool(o, "stopped");
            m->done_cleaned = num_int(o, "cleaned");
            m->done_would_clean = num_int(o, "would_clean");
            m->done_kept = num_int(o, "kept");
            m->done_bytes_cleaned = num_u64(o, "bytes_cleaned");
            m->done_bytes_would_clean = num_u64(o, "bytes_would_clean");
            m->done_bytes_kept = num_u64(o, "bytes_kept");
        }
    } else if (strcmp(type, "feedback") == 0) {
        copy_small(m->feedback_decision, sizeof m->feedback_decision, json_get_str(o, "decision"));
        set_str(&m->feedback_path, json_get_str(o, "path"));
    } else if (strcmp(type, "exclude") == 0) {
        const char *path = json_get_str(o, "path");
        if (has_nul(o, "path")) m->bad_lines++;
        else if (path && grow((void **)&m->excludes, &m->cap_excludes, m->n_excludes + 1, sizeof(CleanExclude))) {
            m->excludes[m->n_excludes].path = dup_str(path);
            m->excludes[m->n_excludes].time = dup_str(json_get_str(o, "time"));
            m->n_excludes++;
        }
    } else if (strcmp(type, "part") == 0) {
        if (grow((void **)&m->parts, &m->cap_parts, m->n_parts + 1, sizeof(CleanPart))) {
            CleanPart *p = &m->parts[m->n_parts++];
            p->n = num_int(o, "n");
            p->path = dup_str(json_get_str(o, "path"));
            p->result = dup_str(json_get_str(o, "result"));
            p->why = dup_str(json_get_str(o, "why"));
            p->error = dup_str(json_get_str(o, "error"));
        }
    }
    /* any other type: ignored */
    json_free(o);
    return changed;
}

static bool line_done(CleanModel *m) {
    const char *s = m->line;
    size_t n = m->line_len;
    if (n && s[n - 1] == '\r') n--;
    if (m->first_line && n >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) {
        s += 3;
        n -= 3;
    }
    m->first_line = false;
    bool changed = false;
    if (n > 0) changed = handle_line(m, s, n);
    m->line_len = 0;
    return changed;
}

void clean_feed(CleanModel *m, const char *bytes, size_t n) {
    bool changed = false;
    size_t i = 0;
    while (i < n) {
        const char *nl = memchr(bytes + i, '\n', n - i);
        size_t seg = nl ? (size_t)(nl - (bytes + i)) : n - i;
        if (!m->skipping) {
            if (m->line_len + seg > CLEAN_MAX_LINE) {
                m->skipping = true;
                m->long_lines++;
                m->line_len = 0;
            } else if (seg) {
                if (m->line_len + seg + 1 > m->line_cap) {
                    size_t nc = m->line_cap ? m->line_cap * 2 : 4096;
                    while (nc < m->line_len + seg + 1) nc *= 2;
                    char *p = realloc(m->line, nc);
                    if (!p) return;
                    m->line = p;
                    m->line_cap = nc;
                }
                memcpy(m->line + m->line_len, bytes + i, seg);
                m->line_len += seg;
            }
        }
        if (!nl) break;
        if (m->skipping) m->skipping = false;
        else if (m->line) changed |= line_done(m);
        else m->first_line = false;
        i += seg + 1;
    }
    if (changed) clean_rows_build(m);
}

void clean_finish(CleanModel *m) {
    if (m->skipping) { m->skipping = false; m->line_len = 0; return; }
    if (m->line_len > 0 && line_done(m)) clean_rows_build(m);
}

int clean_result_stats(const CleanModel *m, CleanOutcome o, uint64_t *bytes, int *folded_items) {
    int n = 0, f = 0;
    uint64_t b = 0;
    for (int i = 0; i < m->n_results; i++) {
        if (m->results[i].outcome != o) continue;
        n++;
        b += m->results[i].size;
        if (m->results[i].folded > 0) f++;
    }
    if (bytes) *bytes = b;
    if (folded_items) *folded_items = f;
    return n;
}

/* ---- texts ---- */

const char *clean_category_text(const char *code) {
    if (!code) return "";
    for (size_t i = 0; i < sizeof categories / sizeof categories[0]; i++)
        if (strcmp(categories[i].code, code) == 0) return categories[i].text;
    return code;
}

#define CHANGED "It changed after the scan. Scan again."
#define HOLDS_FILES "It holds your files."
#define HOLDS_SECRET "It holds keys or passwords."
#define SYSTEM_FOLDER "It is a system folder."
#define BLOCK_AFTER "A check after the move failed."
#define NO_BIN W_OS " didn't let it go to the " W_BIN "."

static const Text whys[] = {
    {"missing", "It's gone."},
    {"blocked", "{app} is using it. Close {app}, then scan again."},
    {"in_use", "An app is using a file in it."}, {"no_delete", W_OS " couldn't delete it."},
    {"needs_admin", "Only an administrator can move it."},
    {"cancelled", "You stopped the cleanup."},
    {"inside_other", "It is in another item of this list."},
    {"id_mismatch", CHANGED}, {"not_candidate", CHANGED}, {"rule_changed", CHANGED}, {"group_changed", CHANGED},
    {"kind_changed", CHANGED}, {"review_needs_flag", CHANGED}, {"no_rule", CHANGED}, {"empty", CHANGED},
    {"too_small", CHANGED}, {"no_proof", CHANGED}, {"rule_inside", CHANGED}, {"no_evidence", CHANGED},
    {"system_folder", CHANGED},
    {"too_new", "It was used recently."},
    {"not_empty", "It isn't empty."}, {"target_exists", "Its target is back."},
    {"no_target", CHANGED}, {"drive_missing", "The drive of its target isn't connected."},
    {"app_installed", "Its app is installed."},
    {"online_only", "It has online-only files."},
    {"reparse", "It is a link, or a folder above it is a link."},
    {"mount", "A drive is mounted in it."},
    {"excluded", "It is on your Always keep list."},
    {"contains_excluded", "It holds an item on your Always keep list."},
    {"user_work", HOLDS_FILES}, {"contains_protected", HOLDS_FILES},
    {"secret", HOLDS_SECRET}, {"contains_secret", HOLDS_SECRET},
    {"git", "It holds tracked files of a Git repository."},
    {"game_save", "It holds game saves."},
    {"vm_disk", "It holds a virtual machine disk."},
    {"ai_config", "It holds settings of an AI tool."},
    {"root", SYSTEM_FOLDER}, {"system", SYSTEM_FOLDER}, {"own_data", SYSTEM_FOLDER},
    {"not_fixed_drive", "It isn't on a fixed drive of this PC."},
    {"no_recycle_bin", "The " W_BIN " is off for this drive."},
    {"too_large_for_bin", "It is larger than the " W_BIN " of this drive."},
    {"bin_full", "The " W_BIN " of this drive is full."},
    {"bin_unknown", "Couldn't read the size of the " W_BIN " on this drive."},
    {"permanent_delete", NO_BIN}, {"unexpected_item", NO_BIN},
    {"path_too_long", "Its path is too long for the " W_BIN "."},
    {"no_hold_link", "This drive can't protect the file during the move."},
    {"move_failed", W_OS " couldn't move it."},
    {"after_check", BLOCK_AFTER}, {"partial_move", BLOCK_AFTER},
};

void clean_why_text(const char *code, const char *blocked_by_first, char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    buf[0] = 0;
    if (!code) code = "";
    const char *app = blocked_by_first && *blocked_by_first ? blocked_by_first : NULL;
    for (size_t i = 0; i < sizeof whys / sizeof whys[0]; i++) {
        if (strcmp(whys[i].code, code) != 0) continue;
        if (strcmp(code, "blocked") == 0 && !app) {
            snprintf(buf, cap, "An app is using it. Close it, then scan again.");
            return;
        }
        /* copy the text and replace each {app} */
        size_t o = 0;
        for (const char *p = whys[i].text; *p && o + 1 < cap;) {
            if (strncmp(p, "{app}", 5) == 0) {
                for (const char *a = app; a && *a && o + 1 < cap; a++) buf[o++] = *a;
                p += 5;
            } else {
                buf[o++] = *p++;
            }
        }
        buf[o] = 0;
        return;
    }
    snprintf(buf, cap, "It couldn't be cleaned (%s).", code);
}

bool clean_why_detail(const char *code) {
    static const char *const with[] = { "move_failed", "no_delete", "bin_unknown", "after_check", "partial_move", "missing" };
    for (size_t i = 0; code && i < sizeof with / sizeof with[0]; i++)
        if (!strcmp(code, with[i])) return true;
    return false;
}

void clean_item_why(const CleanItem *it, char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    /* a blocked candidate has no why code yet: it gets the text of `blocked` */
    const char *code = !it->why[0] && it->n_blocked > 0 ? "blocked" : it->why;
    clean_why_text(code, it->n_blocked > 0 ? it->blocked_by[0] : NULL, buf, cap);
    if (it->why_error && *it->why_error && clean_why_detail(code)) {
        size_t n = strlen(buf);
        if (n + 2 < cap) snprintf(buf + n, cap - n, " %s", it->why_error);
    }
}

/* ==== the runs of ravager.exe ======================================================================================
 *
 * The UI thread starts a run: it fills the fields of "the run in work", sets `busy` and starts the worker. From then
 * the worker owns these fields until it sets `busy` to 0. The results of a run go into the fields "under the lock".
 * The model is always under the lock. */

enum {
    PIPE_SIZE = 1 << 16,
    CHUNK = 1 << 16,
    POLL_MS = 30,
    KILL_WAIT_MS = 2000,
    QUIT_WAIT_MS = 5000,           /* at quit: the longest wait for a clean, a feedback or an unfold process */
    EXE_CAP = 32768,
    CMD_CAP = 32768,
};
#define OLD_LIST_FT (36000000000ull)   /* 1 hour in file time units: an older run-*.jsonl is removed */

typedef struct RunJob {
    CleanRunKind kind;
    char decision[16];
    wchar_t *path;                 /* NULL for a list */
} RunJob;

struct CleanRun {
    PlatLock lock;
    CleanModel model;
    void (*wake)(void);
    wchar_t *exe_override;
    wchar_t *admin_override;       /* clean_run_set_admin */
    bool admin_plain;
    PlatThread *thread;
    PlatAtomic busy;               /* the CleanRunKind of the run in work, 0 when none */
    PlatAtomic stop, quit, rev, ended;
    PlatAtomic clean_unhandled;    /* 1: a clean ended, and the UI did not take its end (clean_run_take_clean_end) */

    /* the run in work (see above) */
    CleanRunKind kind;
    wchar_t *exe;
    wchar_t *env;                  /* a UTF-16 environment block for the child, or NULL (the environment of Conqueror) */
    wchar_t *folder;               /* a scan of one folder */
    wchar_t *list_file;            /* the file of --from */
    bool review;
    int del;                       /* clean_run_set_delete */
    wchar_t *removed;              /* clean_run_set_removed */
    bool admin;                    /* a clean through ConquerorAdmin.exe */
    void *owner;                   /* the window of the prompt */
    RunJob *jobs;
    int n_jobs;

    /* under the lock */
    CleanRunKind last;
    CleanRunResult result;
    int exit_code;
    int jobs_done;
    bool dry_ready;
    char error[CLEAN_ERR_CAP];
    char **unfold_bad;
    int n_unfold_bad;
    CleanRunResult clean_result;   /* the result of the last clean, kept until the UI takes it */
    char clean_error[CLEAN_ERR_CAP];
};

static void run_wake(CleanRun *r) {
    plat_atomic_inc(&r->rev);
    if (r->wake) r->wake();
}

static bool path_absolute(const wchar_t *p) {
    if (!p) return false;
    return plat_is_abs(p);
}

/* Keeps the last bytes of standard error in tail (a C string). */
static void tail_add(char *tail, int cap, int *len, const char *b, int n) {
    int room = cap - 1;
    if (n >= room) {
        memcpy(tail, b + n - room, (size_t)room);
        *len = room;
    } else {
        int keep = *len + n > room ? room - n : *len;
        if (keep < *len) memmove(tail, tail + (*len - keep), (size_t)keep);
        memcpy(tail + keep, b, (size_t)n);
        *len = keep + n;
    }
    tail[*len] = 0;
}

/* The last line of text that is not empty, for "The cleaner program stopped: {text}". */
static void last_line(const char *text, char *out, size_t cap) {
    out[0] = 0;
    size_t n = strlen(text);
    while (n && (text[n - 1] == '\n' || text[n - 1] == '\r' || text[n - 1] == ' ' || text[n - 1] == '\t')) n--;
    size_t s = n;
    while (s && text[s - 1] != '\n') s--;
    if (n - s >= cap) s = n - (cap - 1);
    memcpy(out, text + s, n - s);
    out[n - s] = 0;
}

bool clean_data_dir(wchar_t *out, int cap, bool *wanted) {
    bool want = false;
    if (wanted) *wanted = false;
    if (!out || cap <= 0) return false;
    out[0] = 0;
    wchar_t base[PLAT_LONG_PATH_MAX];
    base[0] = 0;
    if (portable_on()) {
        want = true;   /* also with an empty portable data folder: then the run fails */
        const wchar_t *d = portable_data_dir();
        if (d && wcslen(d) < (size_t)countof(base)) wcscpy(base, d);
    } else {
        /* base holds the longest value that a variable can have (32,767 characters). An empty value is "not set", as
         * in db.c. */
        int n = plat_env_get(L"CONQUEROR_STATE_DIR", base, countof(base));
        want = n > 0;
    }
    if (wanted) *wanted = want;
    if (!want || !base[0]) return false;
    wchar_t joined[PLAT_LONG_PATH_MAX];
    if (!path_join(joined, countof(joined), base, L"ravager")) { out[0] = 0; return false; }
    int n = plat_full_path(joined, out, cap);   /* Ravager takes an absolute path only */
    if (n <= 0 || n >= cap) { out[0] = 0; return false; }
    return true;
}

/* The environment of the child: the environment of Conqueror with RAVAGER_DATA_DIR replaced. *need is true when the
 * child must get RAVAGER_DATA_DIR; then NULL is a failure (the run must not use the data folder of the owner). */
static wchar_t *child_env(bool *need) {
    wchar_t dir[PLAT_LONG_PATH_MAX];
    bool made = clean_data_dir(dir, countof(dir), need);
    if (!*need || !made) return NULL;   /* wanted and not made: the caller fails the run */
    PlatErr e = plat_make_dirs(dir);
    if (e && e != PLAT_ERR_ALREADY_EXISTS) return NULL;
    wchar_t *env = plat_env_block();
    if (!env) return NULL;
    static const wchar_t name[] = L"RAVAGER_DATA_DIR=";
    size_t name_len = countof(name) - 1;
    const wchar_t *end = env;
    while (*end) end += wcslen(end) + 1;
    wchar_t *copy = calloc((size_t)(end - env) + name_len + wcslen(dir) + 3, sizeof *copy);
    if (copy) {
        wchar_t *o = copy;
        for (const wchar_t *p = env; *p; p += wcslen(p) + 1) {
            if (!_wcsnicmp(p, name, name_len)) continue;
            size_t l = wcslen(p);
            wmemcpy(o, p, l + 1);
            o += l + 1;
        }
        wmemcpy(o, name, name_len);
        o += name_len;
        size_t dl = wcslen(dir);
        wmemcpy(o, dir, dl + 1);
        o += dl + 1;
        *o = 0;
    }
    plat_env_block_free(env);
    return copy;
}

/* ---- the file of --from ---- */

static bool write_file_fn(const char *data, size_t n, void *user) {
    return n == 0 || plat_file_write_all((PlatFile *)user, data, n);
}

/* Removes the run-*.jsonl files that are older than one hour (a crash left them). A newer file can be the file of
 * a run of another Conqueror window. */
static void sweep_lists(const wchar_t *dir) {
    PlatDir *d = plat_dir_open(dir, 0);
    if (!d) return;
    uint64_t now = plat_time_now();
    PlatDirEntry e;
    while (plat_dir_next(d, &e)) {
        if (e.attrs & PLAT_ATTR_DIRECTORY) continue;
        size_t n = wcslen(e.name);
        if (n < 10 || wcsncmp(e.name, L"run-", 4) || _wcsicmp(e.name + n - 6, L".jsonl")) continue;
        if (e.written && now > e.written && now - e.written < OLD_LIST_FT) continue;
        wchar_t p[PLAT_LONG_PATH_MAX];
        if (path_join(p, countof(p), dir, e.name)) plat_delete_file(p);
    }
    plat_dir_close(d);
}

/* Writes the list for --from into a new file <state folder>\clean\run-<number>.jsonl. Call with the lock held. */
static wchar_t *write_list(CleanRun *r, bool confirmed_only, bool admin) {
    wchar_t state[PLAT_LONG_PATH_MAX], dir[PLAT_LONG_PATH_MAX];
    db_state_dir(state, countof(state));
    if (!state[0] || !path_join(dir, countof(dir), state, L"clean")) return NULL;
    PlatErr e = plat_make_dirs(dir);
    if (e && e != PLAT_ERR_ALREADY_EXISTS) return NULL;
    sweep_lists(dir);
    uint64_t number = plat_time_now() / 10000;   /* milliseconds */
    for (int attempt = 0; attempt < 50; attempt++, number++) {
        wchar_t name[48], path[PLAT_LONG_PATH_MAX];
        swprintf(name, countof(name), L"run-%llu.jsonl", (unsigned long long)number);
        if (!path_join(path, countof(path), dir, name)) return NULL;
        PlatFile *f = plat_file_open(path, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
        if (!f) {
            if (plat_last_error() == PLAT_ERR_FILE_EXISTS || plat_last_error() == PLAT_ERR_ALREADY_EXISTS) continue;
            return NULL;
        }
        bool ok = admin ? clean_write_confirmed_admin(&r->model, write_file_fn, f)
                : confirmed_only ? clean_write_confirmed(&r->model, write_file_fn, f)
                                 : clean_write_list(&r->model, write_file_fn, f);
        ok = plat_file_flush(f) && ok;
        plat_file_close(f);
        if (!ok) { plat_delete_file(path); return NULL; }
        CleanModel *m = &r->model;
        m->work_total = m->work_done = m->work_deleted = m->files_seen = 0;
        for (int i = 0; i < m->n_items; i++) {
            const CleanItem *it = m->items[i];
            if (confirmed_only ? confirmed(it) || (admin && needs_admin(it)) : it->marked && !it->hidden && it->n_blocked == 0)
                m->work_total += item_work(it);
        }
        return w_dup(path);
    }
    return NULL;
}

/* ---- one process ---- */

typedef struct ProcOut {
    bool started;
    bool user_stop;                /* the stop came from the user (not from a wrong version) */
    bool released;                 /* the quit wait ended before the process */
    int exit_code;                 /* -1: none */
    char err[CLEAN_ERR_CAP];
    int err_len;
} ProcOut;

static uint32_t drain_out(CleanRun *r, PlatFile *pipe, char *buf) {
    uint32_t total = 0;
    for (int round = 0; round < 16; round++) {
        uint32_t avail = 0, got = 0;
        if (!plat_pipe_available(pipe, &avail) || avail == 0) break;
        if (!plat_file_read(pipe, buf, avail < CHUNK ? avail : CHUNK, &got) || got == 0) break;
        plat_lock(&r->lock);
        clean_feed(&r->model, buf, got);
        plat_unlock(&r->lock);
        total += got;
    }
    if (total) run_wake(r);
    return total;
}

static uint32_t drain_err(PlatFile *pipe, char *buf, ProcOut *po) {
    uint32_t total = 0;
    for (int round = 0; round < 16; round++) {
        uint32_t avail = 0, got = 0;
        if (!plat_pipe_available(pipe, &avail) || avail == 0) break;
        if (!plat_file_read(pipe, buf, avail < CHUNK ? avail : CHUNK, &got) || got == 0) break;
        tail_add(po->err, CLEAN_ERR_CAP, &po->err_len, buf, (int)got);
        total += got;
    }
    return total;
}

static void err_text(ProcOut *po, const char *text) {
    tail_add(po->err, CLEAN_ERR_CAP, &po->err_len, text, (int)strlen(text));
}

/* Starts ConquerorAdmin.exe for the clean of r->list_file (elevate.h) and waits until it is the client of the two pipes.
 * NULL on failure, with the text in po. When the user says no at the prompt, po->user_stop is set. */
static PlatProc *admin_start(CleanRun *r, PlatFile **out_r, PlatFile **in_w, ProcOut *po) {
    wchar_t base[PLAT_PIPE_MAX], name[PLAT_PIPE_MAX], data[PLAT_LONG_PATH_MAX];
    uint64_t rnd[2];
    PlatProc *proc = NULL;
    wchar_t *params = NULL, *exe = calloc(EXE_CAP, sizeof *exe);
    bool wanted = false;
    if (exe && r->admin_override && wcslen(r->admin_override) < EXE_CAP) wcscpy(exe, r->admin_override);
    else if (exe) {
        int len = plat_exe_path(exe, EXE_CAP - 24);
        wchar_t *slash = len ? wcsrchr(exe, PLAT_SEP) : NULL;
        if (slash) wcscpy(slash + 1, L"ConquerorAdmin" PLAT_EXE);
        else exe[0] = 0;
    }
    clean_data_dir(data, countof(data), &wanted);
    if (exe && exe[0] && plat_random(rnd, sizeof rnd)) {
        swprintf(name, countof(name), L"ConquerorClean-%016llx%016llx", (unsigned long long)rnd[0], (unsigned long long)rnd[1]);
        if (!plat_pipe_name(name, base, countof(base) - 4)) base[0] = 0;
        wchar_t *paths[2] = { r->list_file, data };
        ElevJob j = { .op = ELEV_CLEAN, .target = base, .review = r->review, .paths = paths, .count = wanted ? 2 : 1 };
        params = elev_build(&j);
        swprintf(name, countof(name), L"%ls-out", base);
        *out_r = plat_admin_pipe(name, true);
        swprintf(name, countof(name), L"%ls-in", base);
        *in_w = plat_admin_pipe(name, false);
    }
    if (!params || !*out_r || !*in_w) {
        err_text(po, "Couldn't prepare the administrator step.");
    } else {
        uint32_t e = 0;
        proc = plat_start_elevated(exe, params, r->owner, r->admin_plain, &e);
        if (!proc && e == PLAT_ERR_CANCELLED) {
            po->user_stop = true;
            err_text(po, "The administrator step was canceled. Nothing was moved.");
        } else if (!proc) {
            char why[256] = "", text[320];
            plat_error_text(e, why, (int)sizeof why);
            snprintf(text, sizeof text, "The administrator step didn't start%s%s", why[0] ? ": " : ".", why);
            err_text(po, text);
        }
    }
    free(params);
    free(exe);
    if (!proc) return NULL;
    /* the helper connects at once. It never moves an item before both pipes are open. */
    uint32_t pid = plat_proc_id(proc), code = 0;
    PlatFile *pipes[2] = { *out_r, *in_w };
    for (int i = 0; i < 2;) {
        int s = plat_admin_pipe_ready(pipes[i], pid);
        if (s > 0) { i++; continue; }
        bool ended = plat_proc_exit_code(proc, &code);
        if (s < 0 || ended) {
            po->exit_code = ended ? (int)code : -1;
            err_text(po, code == PLAT_ERR_ACCESS_DENIED
                         ? "Use the administrator rights of your own " W_OS " account. Another account has another " W_BIN "."
                         : "The administrator step ended before the cleanup. Nothing was moved.");
            plat_proc_free(proc);   /* no kill: it has no pipe, so it ends */
            return NULL;
        }
        void *obj = proc;
        plat_wait_any(&obj, 1, 10);
    }
    return proc;
}

/* Runs ravager.exe with the arguments and reads its output to the end. See STOP in clean.h for what a stop does. */
static void run_process(CleanRun *r, CleanRunKind kind, const wchar_t *const *args, int nargs, ProcOut *po) {
    memset(po, 0, sizeof *po);
    po->exit_code = -1;
    bool is_clean = kind == CLEAN_RUN_CLEAN;
    bool admin = is_clean && r->admin;
    bool killable = kind == CLEAN_RUN_SCAN || kind == CLEAN_RUN_DRY || kind == CLEAN_RUN_LIST;

    wchar_t *cl = malloc(sizeof(wchar_t) * CMD_CAP);
    char *buf = malloc(CHUNK);
    PlatFile *out_r = NULL, *out_w = NULL, *err_r = NULL, *err_w = NULL, *in_r = NULL, *in_w = NULL, *nul = NULL;
    PlatProc *proc = NULL;
    bool ok = cl && buf;
    if (ok) {
        int n = 0;
        cl[0] = 0;
        ok = win_arg_append(cl, CMD_CAP, &n, r->exe);
        for (int i = 0; ok && i < nargs; i++) ok = win_arg_append(cl, CMD_CAP, &n, args[i]);
        if (!ok) err_text(po, "The command line is too long.");
    }
    if (ok && admin) {
        proc = admin_start(r, &out_r, &in_w, po);
        ok = proc != NULL;
    }
    if (ok && !admin) ok = plat_pipe(&out_r, &out_w, PIPE_SIZE, false, true) && plat_pipe(&err_r, &err_w, PIPE_SIZE, false, true);
    if (ok && !admin) {
        if (is_clean) {
            /* the child reads in_r; Conqueror keeps in_w and closes it to cancel (--stdin-cancel) */
            ok = plat_pipe(&in_r, &in_w, 4096, true, false);
        } else {
            nul = plat_file_open(PL("NUL"), PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT);
            ok = nul != NULL;
        }
    }
    if (admin) {
        /* admin_start did the start, or it wrote the error */
    } else if (ok) {
        /* NEVER PLAT_PROC_KILL_ON_CLOSE for a clean, a feedback or an unfold: a move or a write can be in work */
        uint32_t flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_INHERIT | (killable ? PLAT_PROC_KILL_ON_CLOSE : 0) |
                         (r->env ? PLAT_PROC_UNICODE_ENV : 0);
        wchar_t *exe_api = malloc(sizeof(wchar_t) * EXE_CAP);
        if (exe_api) path_for_api(exe_api, EXE_CAP, r->exe);
        PlatProcSpec spec = { .exe = exe_api ? exe_api : r->exe, .cmdline = cl, .env = r->env, .flags = flags,
                              .std_in = is_clean ? in_r : nul, .std_out = out_w, .std_err = err_w };
        bool create_failed = false;
        proc = plat_launch_helper(&spec, &create_failed);
        free(exe_api);
        ok = proc != NULL;
        if (!ok) {
            char why[256] = "";
            plat_error_text(plat_last_error(), why, (int)sizeof why);
            char text[320];
            snprintf(text, sizeof text, "It didn't start%s%s", why[0] ? ". " : ".", why);
            err_text(po, text);
        }
    } else if (!po->err_len) {
        err_text(po, "Couldn't connect to Clean.");
    }
    /* Only the child keeps these ends now: the pipes break when it ends. */
    if (out_w) plat_file_close(out_w);
    if (err_w) plat_file_close(err_w);
    if (in_r) plat_file_close(in_r);
    if (nul) plat_file_close(nul);
    free(cl);

    if (ok) {
        po->started = true;
        bool stop_done = false;
        uint64_t deadline = 0;
        for (;;) {
            uint32_t n = drain_out(r, out_r, buf);
            if (err_r) n += drain_err(err_r, buf, po);
            plat_lock(&r->lock);
            bool wrong = r->model.wrong_version;
            plat_unlock(&r->lock);
            bool quit = plat_atomic_get(&r->quit) != 0;
            if (quit && !deadline) deadline = plat_ticks_ms() + QUIT_WAIT_MS;
            if ((plat_atomic_get(&r->stop) || quit || wrong) && !stop_done) {
                stop_done = true;
                if (!wrong) po->user_stop = true;
                if (killable) {
                    plat_proc_kill_tree(proc, 1);   /* it only reads */
                    plat_wait(proc, KILL_WAIT_MS);
                } else if (is_clean && in_w) {
                    plat_file_close(in_w);          /* the cancel of --stdin-cancel; never a kill */
                    in_w = NULL;
                }
                /* a feedback or an unfold: the process ends by itself */
            }
            uint32_t code = 0;
            if (plat_proc_exit_code(proc, &code)) {
                while (drain_out(r, out_r, buf) + (err_r ? drain_err(err_r, buf, po) : 0)) {}
                po->exit_code = code > 0x7FFFFFFFu ? 0x7FFFFFFF : (int)code;
                break;
            }
            if (deadline && plat_ticks_ms() >= deadline) {
                po->released = true;   /* quit: release the handles; no kill */
                break;
            }
            if (n == 0) {
                void *obj = proc;
                plat_wait_any(&obj, 1, POLL_MS);
            }
        }
    }
    if (in_w) plat_file_close(in_w);
    if (out_r) plat_file_close(out_r);
    if (err_r) plat_file_close(err_r);
    if (proc) plat_proc_free(proc);   /* KILL_ON_CLOSE only for a scan, a dry run and a list */
    free(buf);
    plat_lock(&r->lock);
    clean_finish(&r->model);
    plat_unlock(&r->lock);
}

/* The result of one process, from the model and the exit code. */
static CleanRunResult judge(CleanRun *r, CleanRunKind kind, const ProcOut *po, char *err, size_t cap) {
    err[0] = 0;
    if (!po->started) {
        last_line(po->err, err, cap);
        return po->user_stop ? CLEAN_RES_STOPPED : CLEAN_RES_FAILED;   /* the user said no at the prompt */
    }
    plat_lock(&r->lock);
    const CleanModel *m = &r->model;
    bool hello = m->hello, wrong = m->wrong_version, scan_done = m->scan_done;
    bool clean_done = m->clean_done, dry = m->dry_run, unfold_ok = m->unfold_done && m->unfold_kept == 0;
    bool bad_dir = m->error_line && strcmp(m->error_why, "bad_data_dir") == 0;
    plat_unlock(&r->lock);
    if (wrong) return CLEAN_RES_WRONG_VERSION;
    if (po->user_stop && kind != CLEAN_RUN_CLEAN && kind != CLEAN_RUN_FEEDBACK && kind != CLEAN_RUN_UNFOLD)
        return CLEAN_RES_STOPPED;
    bool good;
    switch (kind) {
    case CLEAN_RUN_SCAN: good = hello && scan_done && (po->exit_code == 0 || po->exit_code == 2); break;
    case CLEAN_RUN_DRY: good = hello && clean_done && dry && (po->exit_code == 0 || po->exit_code == 2); break;
    case CLEAN_RUN_CLEAN: good = hello && clean_done; break;   /* exit code 3 with a `done` line: a cancel or an error line */
    case CLEAN_RUN_UNFOLD: good = hello && unfold_ok && po->exit_code == 0; break;
    default: good = po->exit_code == 0; break;   /* `feedback` and `feedback list` write no `hello` line */
    }
    if (good) return kind == CLEAN_RUN_CLEAN && po->user_stop ? CLEAN_RES_STOPPED : CLEAN_RES_OK;
    last_line(po->err, err, cap);
    if (!err[0]) {
        if (bad_dir) snprintf(err, cap, "Its data folder isn't valid.");
        else if (po->released) snprintf(err, cap, "Conqueror closed before it finished.");
        else if (!hello && kind != CLEAN_RUN_FEEDBACK && kind != CLEAN_RUN_LIST)
            snprintf(err, cap, "It returned no results (error %d).", po->exit_code);
        else snprintf(err, cap, "It ended before it finished (error %d).", po->exit_code);
    }
    return CLEAN_RES_FAILED;
}

static unsigned worker_main(void *arg) {
    CleanRun *r = arg;
    ProcOut *po = calloc(1, sizeof *po);
    char err[CLEAN_ERR_CAP] = "";
    CleanRunResult res = CLEAN_RES_FAILED;
    int exit_code = -1;
    bool dry_ready = false;
    if (!po) {
        snprintf(err, sizeof err, "There isn't enough memory.");
    } else if (r->kind == CLEAN_RUN_SCAN || r->kind == CLEAN_RUN_DRY || r->kind == CLEAN_RUN_CLEAN) {
        const wchar_t *args[10];
        int n = 0;
        if (r->kind == CLEAN_RUN_SCAN) {
            args[n++] = L"scan";
            if (r->folder) args[n++] = r->folder;
            args[n++] = L"--json";
        } else {
            args[n++] = L"clean";
            args[n++] = L"--from";
            args[n++] = r->list_file;
            if (r->kind == CLEAN_RUN_DRY) {
                args[n++] = L"--dry-run";
                args[n++] = L"--json";
            } else {
                args[n++] = L"--json";
                args[n++] = L"--stdin-cancel";
            }
            if (r->review) args[n++] = L"--review";
            if (r->del && !(r->kind == CLEAN_RUN_CLEAN && r->admin)) args[n++] = r->del == CLEAN_DELETE_MADE ? L"--delete-made" : L"--delete-safe";
        }
        if (r->removed && !(r->kind == CLEAN_RUN_CLEAN && r->admin)) {
            args[n++] = L"--removed";
            args[n++] = r->removed;
        }
        plat_lock(&r->lock);
        clean_begin_stream(&r->model, false);
        plat_unlock(&r->lock);
        run_process(r, r->kind, args, n, po);
        exit_code = po->exit_code;
        res = judge(r, r->kind, po, err, sizeof err);
        if (r->kind == CLEAN_RUN_DRY && res == CLEAN_RES_OK) {
            plat_lock(&r->lock);
            dry_ready = !r->model.run_stopped;
            plat_unlock(&r->lock);
        }
        if (r->list_file) plat_delete_file(r->list_file);
    } else {
        res = CLEAN_RES_OK;
        for (int i = 0; i < r->n_jobs; i++) {
            if (plat_atomic_get(&r->stop) || plat_atomic_get(&r->quit)) { res = CLEAN_RES_STOPPED; break; }
            RunJob *j = &r->jobs[i];
            const wchar_t *args[5];
            wchar_t decision[16];
            int n = 0;
            if (j->kind == CLEAN_RUN_FEEDBACK) {
                w_from_u8(decision, countof(decision), j->decision, -1);
                args[n++] = L"feedback";
                args[n++] = decision;
                args[n++] = j->path;
            } else if (j->kind == CLEAN_RUN_UNFOLD) {
                args[n++] = L"unfold";
                args[n++] = j->path;
            } else {
                args[n++] = L"feedback";
                args[n++] = L"list";
            }
            args[n++] = L"--json";
            plat_lock(&r->lock);
            clean_begin_stream(&r->model, true);
            if (j->kind == CLEAN_RUN_LIST) clean_excludes_clear(&r->model);
            plat_unlock(&r->lock);
            run_process(r, j->kind, args, n, po);
            exit_code = po->exit_code;
            char jerr[CLEAN_ERR_CAP];
            CleanRunResult jr = judge(r, j->kind, po, jerr, sizeof jerr);
            plat_lock(&r->lock);
            if (j->kind == CLEAN_RUN_UNFOLD && jr != CLEAN_RES_OK) {
                char **nb = realloc(r->unfold_bad, sizeof(char *) * (size_t)(r->n_unfold_bad + 1));
                if (nb) {
                    r->unfold_bad = nb;
                    r->unfold_bad[r->n_unfold_bad] = u8_dup_w(j->path);
                    if (r->unfold_bad[r->n_unfold_bad]) r->n_unfold_bad++;
                }
            }
            r->jobs_done = i + 1;
            plat_unlock(&r->lock);
            run_wake(r);
            /* a feedback that fails gives no message (plan, section 3); a list that fails is the result */
            if (j->kind == CLEAN_RUN_LIST && jr != CLEAN_RES_OK) {
                res = jr;
                snprintf(err, sizeof err, "%s", jerr);
            }
            if (jr == CLEAN_RES_WRONG_VERSION) { res = jr; break; }
        }
    }
    plat_lock(&r->lock);
    r->last = r->kind;
    r->result = res;
    r->exit_code = exit_code;
    /* only a run of the screen changes dry_ready: a queue after a dry run keeps it */
    if (r->kind == CLEAN_RUN_SCAN || r->kind == CLEAN_RUN_DRY || r->kind == CLEAN_RUN_CLEAN) r->dry_ready = dry_ready;
    snprintf(r->error, sizeof r->error, "%s", err);
    if (r->kind == CLEAN_RUN_CLEAN) {
        r->clean_result = res;
        snprintf(r->clean_error, sizeof r->clean_error, "%s", err);
    }
    plat_unlock(&r->lock);
    free(po);
    /* The order is important: the end of a clean and `ended` are visible before busy is 0. Thus a UI that sees an
     * idle run also sees its end. */
    if (r->kind == CLEAN_RUN_CLEAN) plat_atomic_set(&r->clean_unhandled, 1);
    plat_atomic_inc(&r->ended);
    plat_atomic_set(&r->busy, 0);
    run_wake(r);
    return 0;
}

/* ---- the API for the UI thread ---- */

CleanRun *clean_run_new(void (*wake)(void)) {
    CleanRun *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    plat_lock_init(&r->lock);
    clean_init(&r->model);
    r->wake = wake;
    r->exit_code = -1;
    return r;
}

void clean_run_set_exe(CleanRun *r, const wchar_t *exe) {
    free(r->exe_override);
    r->exe_override = exe ? w_dup(exe) : NULL;
}

static void free_work(CleanRun *r) {
    free(r->exe);
    free(r->env);
    free(r->folder);
    free(r->list_file);
    for (int i = 0; i < r->n_jobs; i++) free(r->jobs[i].path);
    free(r->jobs);
    r->exe = r->env = r->folder = r->list_file = NULL;
    r->jobs = NULL;
    r->n_jobs = 0;
    r->review = false;
    r->admin = false;
    r->owner = NULL;
}

/* A start that ends at once (no program, no list file, no thread). */
static void end_now(CleanRun *r, CleanRunKind kind, CleanRunResult res, const char *text) {
    plat_lock(&r->lock);
    r->last = kind;
    r->result = res;
    r->exit_code = -1;
    if (kind == CLEAN_RUN_SCAN || kind == CLEAN_RUN_DRY || kind == CLEAN_RUN_CLEAN) r->dry_ready = false;
    snprintf(r->error, sizeof r->error, "%s", text ? text : "");
    if (kind == CLEAN_RUN_CLEAN) {
        r->clean_result = res;
        snprintf(r->clean_error, sizeof r->clean_error, "%s", text ? text : "");
    }
    plat_unlock(&r->lock);
    if (kind == CLEAN_RUN_CLEAN) plat_atomic_set(&r->clean_unhandled, 1);
    plat_atomic_inc(&r->ended);
    run_wake(r);
}

/* Prepares a start: the old thread, the program and the environment. False when the run cannot start. */
static bool begin(CleanRun *r, CleanRunKind kind) {
    if (plat_atomic_get(&r->busy)) return false;
    if (r->thread) {
        plat_thread_join(r->thread, PLAT_FOREVER);   /* it set busy to 0: it is at its end */
        plat_thread_free(r->thread);
        r->thread = NULL;
    }
    free_work(r);
    r->exe = malloc(sizeof(wchar_t) * EXE_CAP);
    bool found = false;
    if (r->exe) {
        if (r->exe_override) {
            uint32_t a = plat_attrs(r->exe_override);
            found = a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY) && wcslen(r->exe_override) < EXE_CAP;
            if (found) wcscpy(r->exe, r->exe_override);
        } else {
            found = fs_find_tool(L"CONQUEROR_RAVAGER", L"ravager" PLAT_EXE, r->exe, EXE_CAP);
        }
    }
    if (!found) {
        free_work(r);
        end_now(r, kind, CLEAN_RES_NOT_FOUND, "");
        return false;
    }
    bool need = false;
    r->env = child_env(&need);
    if (need && !r->env) {
        free_work(r);
        end_now(r, kind, CLEAN_RES_FAILED, "Couldn't set up the data folder from portable mode or "
                                         "CONQUEROR_STATE_DIR. Nothing was changed.");
        return false;
    }
    plat_atomic_set(&r->stop, 0);
    return true;
}

static bool launch(CleanRun *r, CleanRunKind kind) {
    r->kind = kind;
    plat_atomic_set(&r->busy, (long)kind);
    plat_lock(&r->lock);
    r->jobs_done = 0;
    plat_unlock(&r->lock);
    r->thread = plat_thread_start(worker_main, r);
    if (!r->thread) {
        plat_atomic_set(&r->busy, 0);
        if (r->list_file) plat_delete_file(r->list_file);
        free_work(r);
        end_now(r, kind, CLEAN_RES_FAILED, W_OS " couldn't start the task.");
        return false;
    }
    run_wake(r);
    return true;
}

/* A start that clears the results (scan, dry run, clean) waits until the UI took the end of the last clean. */
static bool results_free(CleanRun *r) { return !plat_atomic_get(&r->clean_unhandled); }

bool clean_run_scan(CleanRun *r, const char *folder) {
    if (!r || plat_atomic_get(&r->busy) || !results_free(r)) return false;
    wchar_t *wf = NULL;
    if (folder && *folder) {
        wf = w_dup_u8(folder);
        if (!wf || !path_absolute(wf)) { free(wf); return false; }
    }
    if (!begin(r, CLEAN_RUN_SCAN)) { free(wf); return false; }
    r->folder = wf;
    plat_lock(&r->lock);
    clean_reset(&r->model);
    r->dry_ready = false;
    plat_unlock(&r->lock);
    return launch(r, CLEAN_RUN_SCAN);
}

bool clean_run_dry(CleanRun *r) {
    if (!r || plat_atomic_get(&r->busy) || !results_free(r)) return false;
    plat_lock(&r->lock);
    int marked = r->model.n_marked;
    plat_unlock(&r->lock);
    if (marked <= 0 || !begin(r, CLEAN_RUN_DRY)) return false;
    plat_lock(&r->lock);
    r->dry_ready = false;
    r->review = clean_marked_has_review(&r->model);
    r->list_file = write_list(r, false, false);
    if (r->list_file) clean_begin_run(&r->model);
    plat_unlock(&r->lock);
    if (!r->list_file) {
        free_work(r);
        end_now(r, CLEAN_RUN_DRY, CLEAN_RES_FAILED, "Couldn't write the list of items.");
        return false;
    }
    return launch(r, CLEAN_RUN_DRY);
}

static bool start_clean(CleanRun *r, bool admin, void *owner) {
    if (!r || plat_atomic_get(&r->busy) || !results_free(r)) return false;
    bool review = false;
    plat_lock(&r->lock);
    int count = clean_confirmed_count(&r->model, &review);
    if (admin) {
        bool review2 = false;
        count += clean_admin_count(&r->model, NULL, &review2);
        review = review || review2;
    }
    bool ready = r->dry_ready && count > 0;
    plat_unlock(&r->lock);
    if (!ready || !begin(r, CLEAN_RUN_CLEAN)) return false;
    plat_lock(&r->lock);
    r->dry_ready = false;   /* one confirmation gives one clean */
    r->review = review;
    r->admin = admin;
    r->owner = owner;
    r->list_file = write_list(r, true, admin);   /* before clean_begin_run: it clears the outcomes of the dry run */
    if (r->list_file) clean_begin_run(&r->model);
    plat_unlock(&r->lock);
    if (!r->list_file) {
        free_work(r);
        end_now(r, CLEAN_RUN_CLEAN, CLEAN_RES_FAILED, "Couldn't write the list of items.");
        return false;
    }
    return launch(r, CLEAN_RUN_CLEAN);
}

bool clean_run_clean(CleanRun *r) { return start_clean(r, false, NULL); }
void clean_run_set_delete(CleanRun *r, int what) { if (r) r->del = what; }

bool clean_removed_ok(const char *app) {
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)app; p && *p; p++)
        n += (*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || *p >= 0xC3;   /* the first byte of a letter that is not ASCII */
    return n >= 3 && app[0] != '-';
}

bool clean_run_set_removed(CleanRun *r, const char *app) {
    if (app && app[0] && !clean_removed_ok(app)) return false;
    if (!r || plat_atomic_get(&r->busy)) return false;
    wchar_t *w = app && app[0] ? w_dup_u8(app) : NULL;
    if (app && app[0] && !w) return false;
    free(r->removed);
    r->removed = w;
    return true;
}

bool clean_run_clean_admin(CleanRun *r, void *owner) { return start_clean(r, true, owner); }

void clean_run_set_admin(CleanRun *r, const wchar_t *exe, bool plain) {
    free(r->admin_override);
    r->admin_override = exe ? w_dup(exe) : NULL;
    r->admin_plain = plain;
}

static bool decision_ok(const char *d) {
    return d && (!strcmp(d, "keep") || !strcmp(d, "clean") || !strcmp(d, "keep-always") || !strcmp(d, "forget"));
}

bool clean_run_queue(CleanRun *r, const CleanJob *jobs, int n) {
    if (!r || !jobs || n <= 0 || plat_atomic_get(&r->busy)) return false;
    CleanRunKind kind = CLEAN_RUN_LIST;
    for (int i = 0; i < n; i++) {
        CleanRunKind k = jobs[i].kind;
        if (k != CLEAN_RUN_FEEDBACK && k != CLEAN_RUN_LIST && k != CLEAN_RUN_UNFOLD) return false;
        if (k == CLEAN_RUN_FEEDBACK && !decision_ok(jobs[i].decision)) return false;
        if (k != CLEAN_RUN_LIST && (!jobs[i].path || !jobs[i].path[0])) return false;
        if (k == CLEAN_RUN_UNFOLD) kind = CLEAN_RUN_UNFOLD;
        else if (k == CLEAN_RUN_FEEDBACK && kind == CLEAN_RUN_LIST) kind = CLEAN_RUN_FEEDBACK;
    }
    RunJob *copy = calloc((size_t)n, sizeof *copy);
    if (!copy) return false;
    bool ok = true;
    for (int i = 0; ok && i < n; i++) {
        copy[i].kind = jobs[i].kind;
        if (jobs[i].decision) snprintf(copy[i].decision, sizeof copy[i].decision, "%s", jobs[i].decision);
        if (jobs[i].kind != CLEAN_RUN_LIST) {
            copy[i].path = w_dup_u8(jobs[i].path);
            ok = copy[i].path && path_absolute(copy[i].path);   /* a path never starts with "-" */
        }
    }
    if (ok) {
        /* the problems of an earlier queue go before begin: a begin that fails also ends this queue */
        plat_lock(&r->lock);
        for (int i = 0; i < r->n_unfold_bad; i++) free(r->unfold_bad[i]);
        r->n_unfold_bad = 0;
        plat_unlock(&r->lock);
    }
    if (!ok || !begin(r, kind)) {
        for (int i = 0; i < n; i++) free(copy[i].path);
        free(copy);
        return false;
    }
    r->jobs = copy;
    r->n_jobs = n;
    return launch(r, kind);
}

bool clean_run_list(CleanRun *r) {
    CleanJob j = { CLEAN_RUN_LIST, NULL, NULL };
    return clean_run_queue(r, &j, 1);
}

void clean_run_stop(CleanRun *r) {
    if (!r || !plat_atomic_get(&r->busy)) return;
    plat_atomic_set(&r->stop, 1);
    run_wake(r);
}

bool clean_run_busy(CleanRun *r) { return r && plat_atomic_get(&r->busy) != 0; }

bool clean_run_clean_ended(CleanRun *r) { return r && plat_atomic_get(&r->clean_unhandled) != 0; }

bool clean_run_take_clean_end(CleanRun *r, CleanRunResult *result, char *error, size_t cap) {
    if (!r || plat_atomic_get(&r->clean_unhandled) == 0) return false;
    plat_lock(&r->lock);
    if (result) *result = r->clean_result;
    if (error && cap) snprintf(error, cap, "%s", r->clean_error);
    plat_unlock(&r->lock);
    return true;
}

void clean_run_clean_handled(CleanRun *r) {
    if (r) plat_atomic_set(&r->clean_unhandled, 0);
}

void clean_run_poll(CleanRun *r, CleanPoll *out) {
    memset(out, 0, sizeof *out);
    out->exit_code = -1;
    if (!r) return;
    out->state = (CleanRunKind)plat_atomic_get(&r->busy);
    out->stopping = out->state != CLEAN_IDLE && plat_atomic_get(&r->stop);
    out->rev = plat_atomic_get(&r->rev);
    out->ended = plat_atomic_get(&r->ended);
    plat_lock(&r->lock);
    out->last = r->last;
    out->result = r->result;
    out->exit_code = r->exit_code;
    out->jobs_done = r->jobs_done;
    out->jobs_total = out->state != CLEAN_IDLE ? r->n_jobs : 0;
    out->dry_ready = r->dry_ready;
    snprintf(out->error, sizeof out->error, "%s", r->error);
    plat_unlock(&r->lock);
}

int clean_run_unfold_problems(CleanRun *r, char *first, size_t cap) {
    if (first && cap) first[0] = 0;
    if (!r) return 0;
    plat_lock(&r->lock);
    int n = r->n_unfold_bad;
    if (n && first && cap) snprintf(first, cap, "%s", r->unfold_bad[0]);
    plat_unlock(&r->lock);
    return n;
}

CleanModel *clean_run_lock(CleanRun *r) {
    plat_lock(&r->lock);
    return &r->model;
}

void clean_run_unlock(CleanRun *r) { plat_unlock(&r->lock); }

void clean_run_free(CleanRun *r) {
    if (!r) return;
    plat_atomic_set(&r->quit, 1);
    plat_atomic_set(&r->stop, 1);
    if (r->thread) {
        /* the worker waits at most QUIT_WAIT_MS for a process, then releases it */
        if (!plat_thread_join(r->thread, QUIT_WAIT_MS + KILL_WAIT_MS + 3000)) {
            plat_thread_free(r->thread);
            return;   /* the worker still uses r: leave it (Conqueror ends now) */
        }
        plat_thread_free(r->thread);
    }
    free_work(r);
    free(r->exe_override);
    free(r->removed);
    free(r->admin_override);
    for (int i = 0; i < r->n_unfold_bad; i++) free(r->unfold_bad[i]);
    free(r->unfold_bad);
    clean_free(&r->model);
    free(r);
}
