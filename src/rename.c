/* rename.c: renaming many items at once. See rename.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rename.h"
#include "ops.h"
#include "util.h"
#include "plat/plat.h"

#define NAME_CAP 1024   /* longer than any name Windows allows (255), so overflow shows as RENAME_INVALID */

/* Where the extension starts in name ("photo.jpg" -> 5), or its length when it has none. A folder, and a name
 * that only starts with a dot (".gitignore"), have none. */
static size_t ext_at(const wchar_t *name, bool is_dir) {
    size_t n = wcslen(name);
    if (is_dir) return n;
    const wchar_t *dot = wcsrchr(name, L'.');
    if (!dot || dot == name) return n;
    return (size_t)(dot - name);
}

static void append(wchar_t *out, size_t *len, const wchar_t *s, size_t n) {
    while (n-- && *len < NAME_CAP - 1) out[(*len)++] = *s++;
    out[*len] = 0;
}

/* The stem from the rule's new name: # runs become the number, padded to the run's length. */
static void make_stem(wchar_t *out, const wchar_t *tmpl, int number, bool numbered_alone) {
    size_t len = 0;
    out[0] = 0;
    bool had_hash = false;
    for (const wchar_t *p = tmpl; *p;) {
        if (*p != L'#') { append(out, &len, p, 1); p++; continue; }
        int run = 0;
        while (p[run] == L'#') run++;
        wchar_t num[32];
        swprintf(num, 32, L"%0*d", run, number);
        append(out, &len, num, wcslen(num));
        p += run;
        had_hash = true;
    }
    if (!had_hash && numbered_alone) {
        wchar_t num[32];
        swprintf(num, 32, L" (%d)", number);
        append(out, &len, num, wcslen(num));
    }
}

static bool same_at(const wchar_t *s, const wchar_t *find, size_t fn, bool match_case) {
    return match_case ? wmemcmp(s, find, fn) == 0 : plat_equal_ci(s, (int)fn, find, (int)fn);
}

static void replace_all(wchar_t *text, const wchar_t *find, const wchar_t *with, bool match_case) {
    size_t fn = wcslen(find), tn = wcslen(text);
    if (!fn || fn > tn) return;
    wchar_t out[NAME_CAP];
    size_t len = 0;
    out[0] = 0;
    for (size_t i = 0; i < tn;) {
        if (i + fn <= tn && same_at(text + i, find, fn, match_case)) {
            append(out, &len, with, wcslen(with));
            i += fn;
        } else {
            append(out, &len, text + i, 1);
            i++;
        }
    }
    wcscpy(text, out);
}

static void map_case(wchar_t *s, int n, PlatCase how) {
    if (n <= 0) return;
    plat_change_case(s, n, how);
}

static bool high_surrogate(wchar_t c) { return c >= 0xD800 && c <= 0xDBFF; }

static bool word_break(wchar_t c) {
    return c == L' ' || c == L'_' || c == L'-' || c == L'.' || c == L'(' || c == L'[' || c == L'\t';
}

static void change_case(wchar_t *s, size_t n, RenameCase how) {
    switch (how) {
    case RENAME_CASE_LOWER: map_case(s, (int)n, PLAT_CASE_LOWER); break;
    case RENAME_CASE_UPPER: map_case(s, (int)n, PLAT_CASE_UPPER); break;
    case RENAME_CASE_TITLE:
        map_case(s, (int)n, PLAT_CASE_LOWER);
        for (size_t i = 0; i < n; i++)
            if (i == 0 || word_break(s[i - 1])) map_case(s + i, high_surrogate(s[i]) && i + 1 < n ? 2 : 1, PLAT_CASE_UPPER);
        break;
    default: break;
    }
}

static bool is_dir(const wchar_t *path) {
    wchar_t api[32768];
    path_for_api(api, countof(api), path);
    uint32_t a = plat_attrs(api);
    return a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY);
}

static bool same_dir(const wchar_t *a, const wchar_t *b) {
    size_t na = wcslen(a), nb = wcslen(b);
    while (na > PLAT_ROOT_LEN && a[na - 1] == PLAT_SEP) na--;
    while (nb > PLAT_ROOT_LEN && b[nb - 1] == PLAT_SEP) nb--;
    return na == nb && plat_path_equal(a, (int)na, b, (int)nb);
}

static bool same_name(const wchar_t *a, const wchar_t *b) { return plat_path_equal(a, -1, b, -1); }

int rename_plan(const wchar_t *const *paths, int n, const bool *folder, const RenameRule *rule, wchar_t **out,
                RenameIssue *issue) {
    if (n <= 0) return 0;
    wchar_t **dirs = calloc((size_t)n, sizeof *dirs);
    bool *exists = calloc((size_t)n, sizeof *exists);
    if (!dirs || !exists) { free(dirs); free(exists); return 0; }
    bool templ = rule->name && rule->name[0];
    bool find = rule->find && rule->find[0];
    int start = rule->start > 0 ? rule->start : 1;

    for (int i = 0; i < n; i++) {
        out[i] = NULL;
        issue[i] = RENAME_INVALID;
        wchar_t parent[32768];
        if (!path_parent(paths[i], parent, countof(parent))) continue;
        dirs[i] = w_dup(parent);
        const wchar_t *leaf = path_leaf(paths[i]);
        bool dir = folder ? folder[i] : is_dir(paths[i]);
        size_t ext = ext_at(leaf, dir);

        wchar_t name[NAME_CAP];
        size_t len = 0;
        name[0] = 0;
        if (templ) {
            wchar_t stem[NAME_CAP];
            make_stem(stem, rule->name, start + i, n > 1);
            append(name, &len, stem, wcslen(stem));
        } else {
            append(name, &len, leaf, ext);
        }
        size_t stem_len = len;
        append(name, &len, leaf + ext, wcslen(leaf + ext));

        /* find, replace and case reach the stem only, unless include_ext */
        wchar_t tail[NAME_CAP];
        wcscpy(tail, rule->include_ext ? L"" : name + stem_len);
        if (!rule->include_ext) name[stem_len] = 0;
        if (find) replace_all(name, rule->find, rule->replace ? rule->replace : L"", rule->match_case);
        change_case(name, wcslen(name), rule->change_case);
        len = wcslen(name);
        append(name, &len, tail, wcslen(tail));

        out[i] = w_dup(name);
        if (!out[i]) continue;
        if (!wcscmp(name, leaf)) issue[i] = RENAME_SAME;
        else if (ops_check_name(name) != OPS_NAME_OK) issue[i] = RENAME_INVALID;
        else {
            issue[i] = RENAME_OK;
            /* taken on disk by something: itself (a change of case) is fine, another item of the batch is
             * decided below */
            exists[i] = !same_name(name, leaf) && ops_taken(parent, name);
        }
    }

    /* two items that would get the same name in one folder */
    for (int i = 0; i < n; i++) {
        if (issue[i] != RENAME_OK) continue;
        for (int j = i + 1; j < n; j++)
            if (issue[j] == RENAME_OK && dirs[i] && dirs[j] && same_dir(dirs[i], dirs[j]) && same_name(out[i], out[j]))
                issue[i] = issue[j] = RENAME_DUPLICATE;
    }

    /* a taken name is fine only when the item holding it is in the batch and is being renamed away; an item that
     * can't be renamed keeps its name, which can make another one taken, so repeat until nothing changes */
    for (bool changed = true; changed;) {
        changed = false;
        for (int i = 0; i < n; i++) {
            if (issue[i] != RENAME_OK || !exists[i]) continue;
            bool freed = false;
            for (int j = 0; j < n && !freed; j++)
                freed = j != i && issue[j] == RENAME_OK && dirs[j] && same_dir(dirs[i], dirs[j]) &&
                        same_name(out[i], path_leaf(paths[j]));
            if (!freed) { issue[i] = RENAME_TAKEN; changed = true; }
        }
    }

    int ok = 0;
    for (int i = 0; i < n; i++) {
        ok += issue[i] == RENAME_OK;
        free(dirs[i]);
    }
    free(dirs);
    free(exists);
    return ok;
}

/* ---- applying ---------------------------------------------------------------------------------------------- */

/* The temporary name of an item in a circle (a to b, b to a). It starts with the old name, so a user can read it when the app ends in
 * the middle. A file system can have a limit of 255 bytes, so a second try makes it short. */
static uint32_t rename_aside(const wchar_t *path, const wchar_t *dir, int i, wchar_t *to, int cap) {
    const wchar_t *leaf = path_leaf(path);
    uint32_t e = 0;
    for (int most = 200; most >= 50; most -= 150) {
        wchar_t tmp[256];
        int len = (int)wcslen(leaf) < most ? (int)wcslen(leaf) : most;
        if (len == most && leaf[len - 1] >= 0xD800 && leaf[len - 1] < 0xDC00) len--;      /* not half of a pair */
        swprintf(tmp, countof(tmp), L"%.*ls ~renaming-%lu-%d", len, leaf, (unsigned long)plat_process_id(), i);
        if (!path_join(to, cap, dir, tmp)) return PLAT_ERR_FILENAME_EXCED_RANGE;
        e = ops_rename(path, tmp);
        if (!e) return 0;
    }
    return e;
}

typedef struct Renames {
    const wchar_t *const *names;
    wchar_t **cur, **dirs;          /* where each item is now, and its folder */
    uint32_t *errors;
    int done, n;
} Renames;

/* Item i has the path `to` now. The items of the batch that are inside it (search results) went with it. */
static void set_now(Renames *r, int i, const wchar_t *to) {
    size_t old = wcslen(r->cur[i]);
    wchar_t p[32768];
    path_for_api(p, countof(p), to);
    const uint32_t a = plat_attrs(p);
    const bool folder = a == PLAT_ATTR_INVALID || (a & PLAT_ATTR_DIRECTORY);      /* a file has nothing in it: no search with 10,000 files */
    for (int k = 0; folder && k < r->n; k++) {
        if (k == i || !r->cur[k] || !r->dirs[k] || !ops_inside(r->dirs[k], r->cur[i])) continue;
        if (!path_join(p, countof(p), to, r->cur[k] + old + 1)) continue;
        wchar_t up[32768], *cur = w_dup(p), *dir = path_parent(p, up, countof(up)) ? w_dup(up) : NULL;
        if (cur && dir) {
            free(r->cur[k]);
            free(r->dirs[k]);
            r->cur[k] = cur;
            r->dirs[k] = dir;
        } else { free(cur); free(dir); }
    }
    free(r->cur[i]);
    r->cur[i] = w_dup(to);
}

static void rename_one(Renames *r, int i) {
    wchar_t to[32768];
    uint32_t e = path_join(to, countof(to), r->dirs[i], r->names[i]) ? ops_rename(r->cur[i], r->names[i]) : PLAT_ERR_FILENAME_EXCED_RANGE;
    r->errors[i] = e;
    if (e) return;
    set_now(r, i, to);
    r->done++;
}

int rename_apply(const wchar_t *const *paths, const wchar_t *const *names, int n, uint32_t *errors, wchar_t **now) {
    if (n <= 0) return 0;
    Renames r = { names, calloc((size_t)n, sizeof *r.cur), calloc((size_t)n, sizeof *r.dirs), errors, 0, n };
    int *after = calloc((size_t)n, sizeof *after);      /* the item that gets the name which this one has now, or -1 */
    bool *active = calloc((size_t)n, sizeof *active), *waits = calloc((size_t)n, sizeof *waits);
    if (!r.cur || !r.dirs || !after || !active || !waits) {
        free(r.cur); free(r.dirs); free(after); free(active); free(waits);
        for (int i = 0; i < n; i++) { errors[i] = PLAT_ERR_NOT_ENOUGH_MEMORY; if (now) now[i] = w_dup(paths[i]); }
        return 0;
    }
    for (int i = 0; i < n; i++) {
        errors[i] = 0;
        after[i] = -1;
        r.cur[i] = w_dup(paths[i]);
        wchar_t parent[32768];
        if (path_parent(paths[i], parent, countof(parent))) r.dirs[i] = w_dup(parent);
        active[i] = names[i] && r.dirs[i] && r.cur[i] && wcscmp(names[i], path_leaf(paths[i])) != 0;
    }
    for (int i = 0; i < n; i++)
        for (int j = 0; active[i] && !waits[i] && j < n; j++)
            if (j != i && active[j] && same_dir(r.dirs[i], r.dirs[j]) && same_name(names[i], path_leaf(paths[j]))) {
                after[j] = i;
                waits[i] = true;
            }

    /* 1 to 2, 2 to 3: the last one goes first, so each file has its old or its new name at all times */
    for (int i = 0; i < n; i++)
        if (active[i] && !waits[i])
            for (int k = i; k >= 0 && active[k]; k = after[k]) { rename_one(&r, k); active[k] = false; }

    /* what is left is a circle: one of its items goes aside, and gets its new name at the end */
    for (int i = 0; i < n; i++) {
        if (!active[i]) continue;
        active[i] = false;
        wchar_t to[32768];
        uint32_t e = rename_aside(r.cur[i], r.dirs[i], i, to, countof(to));
        if (!e) set_now(&r, i, to);
        for (int k = after[i]; k >= 0 && active[k]; k = after[k]) { rename_one(&r, k); active[k] = false; }
        if (e) { errors[i] = e; continue; }
        rename_one(&r, i);
        if (errors[i] && !ops_rename(r.cur[i], path_leaf(paths[i])) && path_join(to, countof(to), r.dirs[i], path_leaf(paths[i])))
            set_now(&r, i, to);                                             /* back to its old name */
    }

    for (int i = 0; i < n; i++) {
        if (now) now[i] = r.cur[i];
        else free(r.cur[i]);
        free(r.dirs[i]);
    }
    free(r.cur); free(r.dirs); free(after); free(active); free(waits);
    return r.done;
}
