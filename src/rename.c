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

int rename_plan(const wchar_t *const *paths, int n, const RenameRule *rule, wchar_t **out, RenameIssue *issue) {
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
        bool dir = is_dir(paths[i]);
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

int rename_apply(const wchar_t *const *paths, const wchar_t *const *names, int n, uint32_t *errors, wchar_t **now) {
    if (n <= 0) return 0;
    wchar_t **cur = calloc((size_t)n, sizeof *cur);     /* where each item is right now */
    wchar_t **dirs = calloc((size_t)n, sizeof *dirs);
    bool *active = calloc((size_t)n, sizeof *active), *temp = calloc((size_t)n, sizeof *temp);
    if (!cur || !dirs || !active || !temp) {
        free(cur); free(dirs); free(active); free(temp);
        for (int i = 0; i < n; i++) { errors[i] = PLAT_ERR_NOT_ENOUGH_MEMORY; if (now) now[i] = w_dup(paths[i]); }
        return 0;
    }
    for (int i = 0; i < n; i++) {
        errors[i] = 0;
        cur[i] = w_dup(paths[i]);
        wchar_t parent[32768];
        if (path_parent(paths[i], parent, countof(parent))) dirs[i] = w_dup(parent);
        active[i] = names[i] && dirs[i] && cur[i] && wcscmp(names[i], path_leaf(paths[i])) != 0;
    }

    /* an item whose new name another item of the batch has now goes through a temporary name first */
    uint32_t pid = plat_process_id();
    for (int i = 0; i < n; i++) {
        if (!active[i]) continue;
        bool blocked = false;
        for (int j = 0; j < n && !blocked; j++)
            blocked = j != i && active[j] && same_dir(dirs[i], dirs[j]) && same_name(names[i], path_leaf(paths[j]));
        if (!blocked) continue;
        wchar_t tmp[64], to[32768];
        swprintf(tmp, 64, L"~bsrn-%lu-%d.tmp", (unsigned long)pid, i);
        uint32_t e = ops_rename(cur[i], tmp);
        if (e) { errors[i] = e; active[i] = false; continue; }
        if (path_join(to, countof(to), dirs[i], tmp)) { free(cur[i]); cur[i] = w_dup(to); }
        temp[i] = true;
    }

    /* the rest straight to their names, then the ones waiting under a temporary name */
    int done = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n; i++) {
            if (!active[i] || temp[i] != (pass == 1)) continue;
            wchar_t to[32768];
            uint32_t e = path_join(to, countof(to), dirs[i], names[i]) ? ops_rename(cur[i], names[i])
                                                                        : PLAT_ERR_FILENAME_EXCED_RANGE;
            if (!e) {
                free(cur[i]);
                cur[i] = w_dup(to);
                done++;
                continue;
            }
            errors[i] = e;
            if (temp[i] && !ops_rename(cur[i], path_leaf(paths[i]))) {   /* back to its old name */
                free(cur[i]);
                cur[i] = w_dup(paths[i]);
            }
        }
    }

    for (int i = 0; i < n; i++) {
        if (now) now[i] = cur[i];
        else free(cur[i]);
        free(dirs[i]);
    }
    free(cur);
    free(dirs);
    free(active);
    free(temp);
    return done;
}
