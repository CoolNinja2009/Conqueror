/* File picker model and process boundary. No target is created or written here. */
#include "plat/plat_text.h"
#include "picker.h"
#include "db.h"
#include "ops.h"
#include "plat/plat_launch.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

Picker picker = { .result = 1 };

static bool parse(int n, wchar_t **v) {
    if (n < 2 || wcscmp(v[1], L"--picker")) return true;
    if (n < 3) return false;
    Picker *p = &picker;
    if (!wcscmp(v[2], L"--pipe")) return n == 4 && picker_pipe_begin(v[3]);
    if (!(n & 1)) return false;
    if (!wcscmp(v[2], L"open")) p->mode = PICK_OPEN;
    else if (!wcscmp(v[2], L"multi")) p->mode = PICK_MANY;
    else if (!wcscmp(v[2], L"folder")) p->mode = PICK_FOLDER;
    else if (!wcscmp(v[2], L"save")) p->mode = PICK_SAVE;
    else return false;
    strcpy(p->title, p->mode == PICK_SAVE ? "Save As" : p->mode == PICK_FOLDER ? "Select folder" :
                     p->mode == PICK_MANY ? "Open files" : "Open");
    for (int i = 3; i < n; i += 2) {
        const wchar_t *arg = v[i], *value = v[i + 1];
        if (!wcscmp(arg, L"--dir")) {
            if (!path_normalize(p->dir, ADDR_MAX, value)) return false;
        } else if (!wcscmp(arg, L"--name") && wcslen(value) < ADDR_MAX) {
            u8_from_w(p->name, sizeof p->name, value, -1);
            p->edited = true;
        } else if (!wcscmp(arg, L"--title") && *value) u8_from_w(p->title, sizeof p->title, value, -1);
        else if (!wcscmp(arg, L"--filter") && wcslen(value) < countof(p->pattern)) {
            wcscpy(p->pattern, value);
            u8_from_w(p->type, sizeof p->type, value, -1);
        } else if (!wcscmp(arg, L"--ext") && *value && wcslen(value) < countof(p->ext) &&
                   ops_check_name(value) == OPS_NAME_OK) wcscpy(p->ext, value);
        else return false;
    }
    if (!p->ext[0] && !wcsncmp(p->pattern, L"*.", 2)) {
        size_t len = wcscspn(p->pattern + 2, L";");
        if (len && len < countof(p->ext) && wcscspn(p->pattern + 2, L"*?") >= len)
            wcsncpy(p->ext, p->pattern + 2, len);
    }
    p->options = p->mode == PICK_SAVE ? PO_OVERWRITE | PO_NO_READONLY | PO_PATH_EXISTS :
                 p->mode == PICK_FOLDER ? PO_FOLDERS | PO_PATH_EXISTS : PO_FILE_EXISTS | PO_PATH_EXISTS;
    if (p->mode == PICK_MANY) p->options |= PO_MANY;
    return true;
}

bool picker_parse(void) {
    int n = 0;
    wchar_t **args = plat_args(&n);
    bool ok = args && parse(n, args);
    if (args) plat_args_free(args);
    return ok;
}

bool picker_visible(const FsEntry *e) {
    if (fs_is_dir(e)) return true;
    if (picker.mode == PICK_FOLDER) return false;
    wchar_t leaf[512];
    w_from_u8(leaf, countof(leaf), e->name, e->name_len);
    return plat_shell_matches(leaf, picker.wildcard[0] ? picker.wildcard : picker.pattern);
}

const char *picker_title(void) { return picker.title; }
int picker_result(void) { return picker.result; }

void picker_start(void) {
    app.split = false;
    app.sidebar = true;
    app_new_tab(picker.dir[0] ? LOC_DIR : LOC_HOME, picker.dir, true);
}

static bool send_path(const wchar_t *path) {
    char *utf = u8_dup_w(path);
    bool ok = utf && !strpbrk(utf, "\r\n") && plat_shell_result(utf);
    free(utf);
    return ok;
}

static void finish(bool ok) {
    picker.done = true;
    picker.result = ok ? 0 : 2;
    bare_window_close();
}

void picker_commit(Tab *t, wchar_t *const *paths, int n) {
    if (picker.pipe) { picker_pipe_accept(t, paths, n); return; }
    for (int i = 0; i < n; i++) if (!send_path(paths[i])) { finish(false); return; }
    finish(true);
}

void picker_replace(Tab *t) {
    wchar_t *path = picker.replace;
    picker_commit(t, &path, 1);
}

void picker_set_type(Tab *t, int index) {
    Picker *p = &picker;
    if (index < 1 || index > p->req.n_types) return;
    p->req.index = index;
    w_from_u8(p->pattern, countof(p->pattern), p->req.types[index - 1].spec, -1);
    p->wildcard[0] = 0;
    if (p->mode == PICK_SAVE) pick_retype(p->name, sizeof p->name, &p->req, index);
    p->replace[0] = 0;
    p->error = NULL;
    if (t) t->view_version = UINT64_MAX;
}

/* The extension that a Save adds to the path. False when the path gets too long. */
static bool add_ext(wchar_t *path) {
    Picker *p = &picker;
    wchar_t ext[256] = L"";
    const wchar_t *leaf = path_leaf(path);
    if (p->pipe) {
        char *name = u8_dup_w(leaf), e[256] = "";
        const wchar_t *dot = wcsrchr(leaf, L'.');
        if (name) pick_add_ext(e, sizeof e, &p->req, p->req.index, name, dot && plat_shell_ext_known(dot));
        free(name);
        w_from_u8(ext, countof(ext), e, -1);
    } else if (!p->all && p->ext[0] && !wcschr(leaf, L'.')) wcscpy(ext, p->ext);
    if (!ext[0]) return true;
    if (wcslen(path) + 2 + wcslen(ext) > ADDR_MAX) return false;
    wcscat(path, L".");
    wcscat(path, ext);
    return true;
}

static void choose(Tab *t, wchar_t *path) {
    Picker *p = &picker;
    uint32_t attrs = plat_attrs(path);
    bool check = !(p->options & PO_NO_VALIDATE);
    if (attrs != PLAT_ATTR_INVALID && (attrs & PLAT_ATTR_DIRECTORY)) {
        if (p->mode == PICK_FOLDER) picker_commit(t, &path, 1);
        else { tab_go(t, LOC_DIR, path, NULL); if (p->mode != PICK_SAVE) p->name[0] = 0; p->edited = false; }
        return;
    }
    if (p->mode == PICK_FOLDER) { p->error = "Choose an existing folder."; return; }
    if (p->mode == PICK_SAVE) {
        if (check && ops_check_name(path_leaf(path)) != OPS_NAME_OK) { p->error = "Enter a valid file name."; return; }
        if (!add_ext(path)) { p->error = "The path is too long."; return; }
        attrs = plat_attrs(path);
        PlatErr err = plat_last_error();
        wchar_t parent[ADDR_MAX];
        if (check && (ops_check_name(path_leaf(path)) != OPS_NAME_OK || !path_parent(path, parent, ADDR_MAX))) {
            p->error = "Enter a valid file name."; return;
        }
        if (attrs == PLAT_ATTR_INVALID) {
            uint32_t a = check ? plat_attrs(parent) : PLAT_ATTR_DIRECTORY;
            if (check && (p->options & PO_PATH_EXISTS) &&
                (err != PLAT_ERR_FILE_NOT_FOUND || a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY))) {
                p->error = "Check the folder path and permissions."; return;
            }
        } else if ((attrs & PLAT_ATTR_DIRECTORY) || ((attrs & PLAT_ATTR_READONLY) && (p->options & PO_NO_READONLY))) {
            p->error = "Choose a different name. This item can't be replaced."; return;
        } else if ((p->options & PO_OVERWRITE) && wcscmp(p->replace, path)) {
            if (p->pipe) { picker_pipe_overwrite(t, path); return; }
            wcscpy(p->replace, path);
            p->error = "This file already exists. Replace it?";
            return;
        }
    } else if (attrs == PLAT_ATTR_INVALID && check) {
        wchar_t parent[ADDR_MAX];
        uint32_t a = path_parent(path, parent, ADDR_MAX) ? plat_attrs(parent) : PLAT_ATTR_INVALID;
        bool may_be_new = (p->options & PO_CREATE) || !(p->options & PO_FILE_EXISTS);
        if (may_be_new && (p->options & PO_PATH_EXISTS) && (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY))) {
            p->error = "Check the folder path and permissions."; return;
        }
        if (p->options & PO_CREATE) {
            if (wcscmp(p->replace, path)) {
                wcscpy(p->replace, path);
                p->error = "This file doesn't exist. Create it?";
                return;
            }
        } else if (p->options & PO_FILE_EXISTS) { p->error = "File not found. Check the name and try again."; return; }
    } else if (attrs != PLAT_ATTR_INVALID && p->pipe && !(p->options & PO_NO_LINKS)) {
        wchar_t to[ADDR_MAX];   /* a shortcut to a folder opens the folder */
        const wchar_t *dot = wcsrchr(path, L'.');
        if (dot && !_wcsicmp(dot, L".lnk") && plat_shell_link_target(path, to, ADDR_MAX)) {
            uint32_t a = plat_attrs(to);
            if (a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY)) { tab_go(t, LOC_DIR, to, NULL); return; }
        }
    }
    picker_commit(t, &path, 1);
}

void picker_activate(Tab *t, const FsEntry *e) {
    if (picker.done || picker.waiting || t->remote || t->arc) return;
    if (picker.mode == PICK_SAVE) {
        snprintf(picker.name, sizeof picker.name, "%.*s", e->name_len, e->name);
        picker.edited = false;
    }
    wchar_t path[ADDR_MAX];
    tab_entry_path(t, e, path, ADDR_MAX);
    if (!path[0]) return;
    if ((picker.options & PO_MANY) && t->sel.count > 1 && tab_selected(t, e->id)) {
        picker.edited = false;
        picker_accept(t);
    } else choose(t, path);
}

void picker_made(Tab *t, const char *name) {
    snprintf(picker.made, sizeof picker.made, "%s", name);
    picker.made_nav = t->nav;
}

bool picker_fresh(Tab *t) {
    if (!picker.made[0] || picker.made_nav != t->nav) return false;
    if (t->soon[0]) return !strcmp(t->soon, picker.made);
    int pos = t->sel.count == 1 && t->focus && tab_selected(t, t->focus) ? tab_find(t, t->focus) : -1;
    if (pos < 0) return false;
    const FsEntry *e = tab_at(t, pos);
    return strlen(picker.made) == (size_t)e->name_len && !memcmp(e->name, picker.made, (size_t)e->name_len);
}

void picker_accept(Tab *t) {
    Picker *p = &picker;
    if (p->done || p->waiting) return;
    p->error = NULL;
    int board = p->edited ? 0 : picker_board_count();
    if (board) {
        wchar_t **all = calloc((size_t)board, sizeof *all);
        int k = 0;
        for (; all && k < board && (all[k] = calloc(ADDR_MAX, sizeof **all)) != NULL; k++) {
            wcsncpy(all[k], picker_board_path(k), ADDR_MAX - 1);
            if (plat_attrs(all[k]) == PLAT_ATTR_INVALID) p->error = "File not found. Copy it again, then paste.";
        }
        if (k == board && !p->error) { if (k == 1) choose(t, all[0]); else picker_commit(t, all, k); }
        for (int i = 0; i < k; i++) free(all[i]);
        free(all);
        return;
    }
    if (t->arc || t->remote) { p->error = "Choose a local or network folder."; return; }
    wchar_t path[ADDR_MAX];
    /* a folder that the user made a moment ago: the list does not show it yet, so it is not selected */
    if (!p->edited && t->soon[0] && picker_fresh(t) && t->path) {
        wchar_t *soon = w_dup_u8(t->soon);
        bool there = soon && path_join(path, ADDR_MAX, t->path, soon) && plat_attrs(path) != PLAT_ATTR_INVALID;
        free(soon);
        if (there) { choose(t, path); return; }
    }
    if (!p->edited && t->sel.count) {
        if (t->sel.count > 1 && !(p->options & PO_MANY)) { p->error = "Choose just one item."; return; }
        wchar_t **all = calloc((size_t)t->sel.count, sizeof *all);
        int count = 0;
        for (int i = 0; all && i < tab_count(t) && count < t->sel.count; i++) {
            const FsEntry *e = tab_at(t, i);
            if (!tab_selected(t, e->id)) continue;
            tab_entry_path(t, e, path, ADDR_MAX);
            if (!path[0]) { p->error = "Couldn't find this item on the disk."; break; }
            if (t->sel.count == 1) { free(all); choose(t, path); return; }
            uint32_t a = plat_attrs(path);
            if (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY) != (p->mode != PICK_FOLDER)) {
                p->error = p->mode == PICK_FOLDER ? "Choose existing folders only." : "Choose existing files only.";
                break;
            }
            if (!(all[count] = _wcsdup(path))) break;
            count++;
        }
        if (!p->error && (!count || count != t->sel.count)) p->error = "Select the files again.";
        if (!p->error) picker_commit(t, all, count);
        for (int i = 0; i < count; i++) free(all[i]);
        free(all);
        return;
    }
    if (!p->name[0]) {
        if (p->mode == PICK_FOLDER && t->path && t->kind == LOC_DIR) {
            wcscpy(path, t->path);
            choose(t, path);
        } else p->error = p->mode == PICK_FOLDER ? "Choose a folder." : "Enter a file name.";
        return;
    }
    char **typed = NULL;
    int n_typed = p->options & PO_MANY ? pick_names(p->name, &typed) : 0;
    if (n_typed) {   /* "a.txt" "b.txt": each must be a file of this folder, or a full path */
        wchar_t **all = calloc((size_t)n_typed, sizeof *all);
        int k = 0;
        for (int i = 0; all && i < n_typed; i++) {
            wchar_t *one = w_dup_u8(typed[i]), full[ADDR_MAX];
            bool abs = one && plat_has_root(one);
            uint32_t a = PLAT_ATTR_INVALID;
            if (one && (abs || (t->path && path_join(full, ADDR_MAX, t->path, one))) && path_normalize(path, ADDR_MAX, abs ? one : full))
                a = plat_attrs(path);
            free(one);
            if (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY) != (p->mode != PICK_FOLDER) || !(all[k] = _wcsdup(path))) {
                p->error = "File not found. Check the names and try again.";
                break;
            }
            k++;
        }
        if (!p->error && k) picker_commit(t, all, k);
        for (int i = 0; i < k; i++) free(all[i]);
        for (int i = 0; i < n_typed; i++) free(typed[i]);
        free(all);
        free(typed);
        return;
    }
    wchar_t *name = w_dup_u8(p->name);
    if (!name) return;
    /* "C:\a b.txt" from Copy as path of Explorer: the quotes are not a part of the path. */
    size_t from = 0, to = wcslen(name);
    while (name[from] == L' ') from++;
    while (to > from && name[to - 1] == L' ') to--;
    if (to - from >= 3 && name[from] == L'"' && name[to - 1] == L'"' && wcschr(name + from + 1, L'"') == name + to - 1) {
        wmemmove(name, name + from + 1, to - from - 2);
        name[to - from - 2] = 0;
    }
    wchar_t vars[ADDR_MAX];
    if (wcschr(name, L'%') && plat_env_expand(name, vars, ADDR_MAX) > 0 && wcscmp(vars, name) &&
        plat_has_root(vars)) {
        wchar_t *full = _wcsdup(vars);
        if (full) { free(name); name = full; }
    }
    if (wcspbrk(name, L"*?") && !wcspbrk(name, L"\\/") && wcslen(name) < countof(p->wildcard)) {
        wcscpy(p->wildcard, name);
        t->view_version = UINT64_MAX;
        free(name);
        return;
    }
    wchar_t joined[ADDR_MAX];
    bool absolute = plat_is_abs(name);
    if (p->mode == PICK_SAVE && !(p->options & PO_NO_VALIDATE) && path_leaf(name)[0] && ops_check_name(path_leaf(name)) != OPS_NAME_OK) {
        p->error = "Enter a valid file name.";
        free(name);
        return;
    }
    bool ok = (absolute || (t->path && path_join(joined, ADDR_MAX, t->path, name))) &&
              path_normalize(path, ADDR_MAX, absolute ? name : joined);
    free(name);
    if (!ok) { p->error = "Check the path or choose a folder first."; return; }
    choose(t, path);
}

bool picker_enabled(void) {
    static int installed = -1;
    if (installed < 0) {
        wchar_t exe[ADDR_MAX], dir[ADDR_MAX], flag[ADDR_MAX];
        installed = plat_exe_path(exe, ADDR_MAX) && path_parent(exe, dir, ADDR_MAX) &&
                    path_join(flag, ADDR_MAX, dir, L"picker.enabled") && plat_attrs(flag) != PLAT_ATTR_INVALID;
    }
    return !picker_active() && db_get_bool("dialogs.conqueror", installed != 0);
}

/* -1 asks the caller to fall back to the system dialog. Cancel is a distinct outcome. */
int picker_run(const wchar_t *mode, const wchar_t *initial, const wchar_t *title,
               const wchar_t *pattern, wchar_t ***out) {
    *out = NULL;
    if (!picker_enabled()) return -1;
    wchar_t exe[ADDR_MAX], cmd[32768];
    if (!plat_exe_path(exe, ADDR_MAX)) return -1;
    const wchar_t *args[] = { exe, L"--picker", mode, L"--dir", initial, L"--title", title, L"--filter", pattern };
    int n = 0;
    for (int i = 0; i < countof(args); i++) {
        if (i >= 3 && i % 2 && (!args[i+1] || !args[i+1][0])) { i++; continue; }
        if (!win_arg_append(cmd, countof(cmd), &n, args[i])) return -1;
    }
    PlatFile *rd, *wr;
    if (!plat_pipe(&rd, &wr, 65536, false, false)) return -1;
    bool failed;
    PlatProcSpec spec = { .exe = exe, .cmdline = cmd, .std_out = wr };
    PlatProc *child = plat_launch_helper(&spec, &failed);
    plat_file_close(wr);
    char *data = NULL;
    int code = child ? plat_shell_dialog_wait(child, rd, &data) : -1;
    plat_file_close(rd);
    if (child) plat_proc_free(child);
    if (code || !data) { free(data); return code == 1 ? 0 : -1; }
    size_t bytes = strlen(data);
    if (!bytes || data[bytes - 1] != '\n') { free(data); return -1; }
    int total = 0;
    for (char *s = data; *s; s++) if (*s == '\n') total++;
    wchar_t **items = total ? calloc(total, sizeof *items) : NULL;
    int k = 0;
    for (char *s = data; items && *s; ) {
        char *end = strchr(s, '\n');
        if (!end || end == s) break;
        *end = 0;
        items[k] = w_dup_u8(s);
        if (!items[k]) break;
        k++;
        s = end + 1;
    }
    free(data);
    if (!k || k != total) {
        while (k) free(items[--k]);
        free(items);
        return -1;
    }
    *out = items;
    return k;
}
