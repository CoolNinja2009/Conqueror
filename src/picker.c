/* File picker model and process boundary. No target is created or written here. */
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
    if (n < 3 || !(n & 1)) return false;
    Picker *p = &picker;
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

static void choose(Tab *t, wchar_t *path) {
    Picker *p = &picker;
    uint32_t attrs = plat_attrs(path);
    if (attrs != PLAT_ATTR_INVALID && (attrs & PLAT_ATTR_DIRECTORY)) {
        if (p->mode == PICK_FOLDER) finish(send_path(path));
        else { tab_go(t, LOC_DIR, path, NULL); p->name[0] = 0; p->edited = false; }
        return;
    }
    if (p->mode == PICK_FOLDER) { p->error = "Choose an existing folder."; return; }
    if (p->mode == PICK_SAVE) {
        const wchar_t *leaf = path_leaf(path);
        if (ops_check_name(leaf) != OPS_NAME_OK) { p->error = "Enter a valid file name."; return; }
        if (!p->all && p->ext[0] && !wcschr(leaf, L'.')) {
            if (wcslen(path) + 2 + wcslen(p->ext) > ADDR_MAX) { p->error = "The path is too long."; return; }
            wcscat(path, L".");
            wcscat(path, p->ext);
            attrs = plat_attrs(path);
        }
        PlatErr err = plat_last_error();
        wchar_t parent[ADDR_MAX];
        if (ops_check_name(path_leaf(path)) != OPS_NAME_OK || !path_parent(path, parent, ADDR_MAX)) {
            p->error = "Enter a valid file name."; return;
        }
        if (attrs == PLAT_ATTR_INVALID) {
            uint32_t a = plat_attrs(parent);
            if (err != PLAT_ERR_FILE_NOT_FOUND || a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY)) {
                p->error = "Check the folder path and permissions."; return;
            }
        } else if (attrs & (PLAT_ATTR_READONLY | PLAT_ATTR_DIRECTORY)) {
            p->error = "Choose a different name. This item cannot be replaced."; return;
        } else if (wcscmp(p->replace, path)) {
            wcscpy(p->replace, path);
            p->error = "This file already exists. Replace it?";
            return;
        }
    } else if (attrs == PLAT_ATTR_INVALID) { p->error = "File not found. Check the name and try again."; return; }
    finish(send_path(path));
}

void picker_activate(Tab *t, const FsEntry *e) {
    if (picker.done || t->remote || t->arc) return;
    if (picker.mode == PICK_SAVE) {
        snprintf(picker.name, sizeof picker.name, "%.*s", e->name_len, e->name);
        picker.edited = false;
    }
    wchar_t path[ADDR_MAX];
    tab_entry_path(t, e, path, ADDR_MAX);
    if (!path[0]) return;
    if (picker.mode == PICK_MANY && t->sel.count > 1 && tab_selected(t, e->id)) {
        picker.edited = false;
        picker_accept(t);
    } else choose(t, path);
}

void picker_accept(Tab *t) {
    Picker *p = &picker;
    if (p->done) return;
    p->error = NULL;
    if (t->arc || t->remote) { p->error = "Choose a local or network folder."; return; }
    wchar_t path[ADDR_MAX];
    if (!p->edited && t->sel.count) {
        if (t->sel.count > 1 && p->mode != PICK_MANY) { p->error = "Choose just one item."; return; }
        int count = 0;
        for (int i = 0; i < tab_count(t); i++) {
            const FsEntry *e = tab_at(t, i);
            if (!tab_selected(t, e->id)) continue;
            tab_entry_path(t, e, path, ADDR_MAX);
            if (!path[0]) { p->error = "Cannot resolve this item."; return; }
            if (t->sel.count == 1) { choose(t, path); return; }
            uint32_t a = plat_attrs(path);
            if (a == PLAT_ATTR_INVALID || (a & PLAT_ATTR_DIRECTORY)) {
                p->error = "Choose existing files only."; return;
            }
            count++;
        }
        if (!count || count != t->sel.count) { p->error = "Select the files again."; return; }
        for (int i = 0; i < tab_count(t); i++) {
            const FsEntry *e = tab_at(t, i);
            if (!tab_selected(t, e->id)) continue;
            tab_entry_path(t, e, path, ADDR_MAX);
            if (!send_path(path)) { finish(false); return; }
        }
        finish(true);
        return;
    }
    if (!p->name[0]) {
        if (p->mode == PICK_FOLDER && t->path && t->kind == LOC_DIR) {
            wcscpy(path, t->path);
            choose(t, path);
        } else p->error = p->mode == PICK_FOLDER ? "Choose a folder." : "Enter a file name.";
        return;
    }
    wchar_t *name = w_dup_u8(p->name);
    if (!name) return;
    if (wcspbrk(name, L"*?") && !wcspbrk(name, L"\\/") && wcslen(name) < countof(p->wildcard)) {
        wcscpy(p->wildcard, name);
        t->view_version = UINT64_MAX;
        free(name);
        return;
    }
    wchar_t joined[ADDR_MAX];
    bool absolute = path_is_unc(name) || (name[0] && name[1] == L':' && (name[2] == L'\\' || name[2] == L'/'));
    if (p->mode == PICK_SAVE && ops_check_name(path_leaf(name)) != OPS_NAME_OK) {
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
