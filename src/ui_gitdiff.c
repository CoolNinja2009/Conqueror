/* ui_gitdiff.c: the files column and the diff pane of the large view of the Git timeline (see ui_gitdiff.h).
 *
 * A selected commit asks for two queries: its details (git show -s) and its files (git diff-tree --raw --numstat
 * against the first parent). The work tree asks for git diff HEAD and git ls-files --others. The selected file asks
 * for its diff. All runs are on the log thread of git.c; this file only parses (gitlog.c) and draws. */
#include "ui_gitdiff.h"
#include "git.h"
#include "ui_git.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define CACHE_N 32
#define DIFF_LINES 5000
#define ROW_H 40.0f
#define EMPTY_TREE L"4b825dc642cb6eb9a060e54bf8d69288fbee4904"   /* the tree of no files: the parent of a root commit */

typedef struct Entry {
    char oid[41];             /* "" for the work tree */
    GlDetail d;
    GlChanges ch;
    bool have_d, have_ch, fail_d, fail_ch;
    uint64_t used;
} Entry;

static struct {
    wchar_t root[1024];
    Entry cache[CACHE_N];
    int cache_n;
    uint64_t clock;
    Entry work;               /* the work tree: read again at each select */
    Entry *cur;
    int parents;
    bool open;

    uint64_t t_detail, t_files, t_untracked, t_diff;
    bool files_done, untracked_done;   /* the work tree: both parts must come */
    char *untracked;
    size_t untracked_len;

    int sel;                  /* the selected file */
    int diff_for;             /* the file that the diff is for (-1: none asked) */
    BareDoc *doc;
    bool diff_have, diff_failed, diff_binary, diff_cut, show_all;
    int first_hunk;           /* the lines before it are the header of the diff */
    char open_path[1024];
} D = { .sel = 0, .diff_for = -1 };

static void entry_free(Entry *e) {
    gl_detail_free(&e->d);
    gl_changes_free(&e->ch);
    memset(e, 0, sizeof *e);
}

static void forget_all(void) {
    git_query_forget(D.t_detail);
    git_query_forget(D.t_files);
    git_query_forget(D.t_untracked);
    git_query_forget(D.t_diff);
    D.t_detail = D.t_files = D.t_untracked = D.t_diff = 0;
}

static void diff_reset(void) {
    git_query_forget(D.t_diff);
    D.t_diff = 0;
    D.diff_for = -1;
    D.diff_have = D.diff_failed = D.diff_binary = D.diff_cut = D.show_all = false;
    D.first_hunk = 0;
    if (D.doc) bare_doc_set_text(D.doc, "", 0);
}

static Entry *cache_get(const char *oid) {
    for (int i = 0; i < D.cache_n; i++)
        if (!strcmp(D.cache[i].oid, oid)) { D.cache[i].used = ++D.clock; return &D.cache[i]; }
    int slot = D.cache_n;
    if (D.cache_n == CACHE_N) {   /* drop the entry that was used last the longest time ago */
        slot = 0;
        for (int i = 1; i < CACHE_N; i++)
            if (D.cache[i].used < D.cache[slot].used) slot = i;
        entry_free(&D.cache[slot]);
    } else {
        D.cache_n++;
    }
    Entry *e = &D.cache[slot];
    memset(e, 0, sizeof *e);
    snprintf(e->oid, sizeof e->oid, "%s", oid);
    e->used = ++D.clock;
    return e;
}

static void wide(wchar_t *out, int cap, const char *s) { w_from_u8(out, cap, s, -1); }

static void ask_parts(void) {
    Entry *e = D.cur;
    if (!e) return;
    if (!e->oid[0]) {   /* the work tree */
        static const wchar_t *const a_diff[] = { L"diff", L"-r", L"-M", L"-z", L"--raw", L"--numstat", L"--no-color",
                                                 L"--no-ext-diff", L"HEAD", L"--" };
        static const wchar_t *const a_new[] = { L"ls-files", L"-z", L"--others", L"--exclude-standard" };
        D.t_files = git_query(D.root, a_diff, countof(a_diff), (size_t)8 << 20);
        D.t_untracked = git_query(D.root, a_new, countof(a_new), (size_t)8 << 20);
        D.files_done = D.untracked_done = false;
        free(D.untracked);
        D.untracked = NULL;
        D.untracked_len = 0;
        if (!D.t_files || !D.t_untracked) e->fail_ch = true;
        return;
    }
    wchar_t oid[41], par[48];
    wide(oid, 41, e->oid);
    if (D.parents > 0) swprintf(par, 48, L"%ls^1", oid);
    else wcscpy(par, EMPTY_TREE);
    if (!e->have_d && !e->fail_d) {
        const wchar_t *a[] = { L"show", L"-s", L"--no-color",
                               L"--format=%H%x00%an%x00%ae%x00%at%x00%cn%x00%ce%x00%ct%x00%P%x00%B", oid, L"--" };
        D.t_detail = git_query(D.root, a, countof(a), (size_t)2 << 20);
        if (!D.t_detail) e->fail_d = true;
    }
    if (!e->have_ch && !e->fail_ch) {
        const wchar_t *a[] = { L"diff-tree", L"-r", L"-M", L"-z", L"--raw", L"--numstat", L"--no-commit-id", par, oid,
                               L"--" };
        D.t_files = git_query(D.root, a, countof(a), (size_t)8 << 20);
        if (!D.t_files) e->fail_ch = true;
    }
}

void ui_gitdiff_select(const wchar_t *root, const char *oid, int parents) {
    if (!root) return;
    D.open = true;
    if (wcscmp(root, D.root)) {   /* another repository: the cache is for the old one */
        forget_all();
        for (int i = 0; i < D.cache_n; i++) entry_free(&D.cache[i]);
        D.cache_n = 0;
        entry_free(&D.work);
        wcsncpy(D.root, root, 1023);
        D.root[1023] = 0;
        D.cur = NULL;
    }
    Entry *want = oid ? NULL : &D.work;
    if (oid && D.cur && D.cur->oid[0] && !strcmp(D.cur->oid, oid)) return;   /* the same commit */
    forget_all();
    diff_reset();
    D.sel = 0;
    D.parents = parents;
    if (want) {   /* the work tree changes all the time: read it again */
        entry_free(&D.work);
        D.cur = &D.work;
    } else {
        D.cur = cache_get(oid);
    }
    ask_parts();
    bare_scroll_to(BARE_ID("gd_files"), -1, 0, true);
    bare_wake();
}

void ui_gitdiff_close(void) {
    forget_all();
    diff_reset();
    D.open = false;
    D.cur = NULL;
}

static void ask_diff(void) {
    Entry *e = D.cur;
    if (!e || !e->have_ch || D.sel < 0 || D.sel >= e->ch.n || D.diff_for == D.sel) return;
    git_query_forget(D.t_diff);
    D.diff_have = D.diff_failed = D.diff_binary = D.diff_cut = false;
    D.diff_for = D.sel;
    const GlFile *f = &e->ch.f[D.sel];
    wchar_t path[1024], old[1024], oid[41], par[48];
    wide(path, 1024, e->ch.pool + f->path);
    wide(old, 1024, e->ch.pool + f->old);
    const wchar_t *a[16];
    int n = 0;
    a[n++] = L"diff";
    a[n++] = L"--no-color";
    a[n++] = L"--no-ext-diff";
    if (f->status == '?') {   /* a new file that git does not track: all its lines are new */
        a[n++] = L"--no-index";
        a[n++] = L"--";
        a[n++] = L"/dev/null";
        a[n++] = path;
    } else {
        a[n++] = L"--no-textconv";
        a[n++] = L"-M";
        if (!e->oid[0]) {
            a[n++] = L"HEAD";
        } else {
            wide(oid, 41, e->oid);
            if (D.parents > 0) swprintf(par, 48, L"%ls^1", oid);
            else wcscpy(par, EMPTY_TREE);
            a[n++] = par;
            a[n++] = oid;
        }
        a[n++] = L"--";
        if (f->old) a[n++] = old;
        a[n++] = path;
    }
    D.t_diff = git_query(D.root, a, n, (size_t)32 << 20);
    if (!D.t_diff) D.diff_failed = true;
}

static void set_diff(const char *data, size_t len) {
    if (!D.doc) D.doc = bare_doc_create();
    if (!D.doc) { D.diff_failed = true; return; }
    size_t show = gl_diff_view(data, len, D.show_all ? 0x7fffffff : DIFF_LINES, &D.diff_binary, &D.diff_cut);
    bare_doc_set_text(D.doc, data ? data : "", (int)show);
    D.first_hunk = 0;
    int lines = bare_doc_lines(D.doc);
    for (int i = 0; i < lines; i++) {
        int n = 0;
        const char *s = bare_doc_line(D.doc, i, &n);
        if (n >= 2 && s[0] == '@' && s[1] == '@') { D.first_hunk = i; break; }
        D.first_hunk = i + 1;
    }
    bare_doc_select(D.doc, (BareTextPos){ 0, 0 }, (BareTextPos){ 0, 0 });
    D.diff_have = true;
}

static char *diff_keep;   /* the whole diff, for "Show all" */
static size_t diff_keep_len;

void ui_gitdiff_tick(void) {
    if (!D.open || !D.cur) return;
    Entry *e = D.cur;
    GitOutput o;
    bool failed = false;
    if (D.t_detail && git_query_take(D.t_detail, &o, &failed)) {
        D.t_detail = 0;
        if (!failed && o.code == 0 && gl_parse_detail(o.data, o.len, &e->d)) e->have_d = true;
        else e->fail_d = true;
        git_output_free(&o);
        bare_wake();
    }
    if (D.t_files && git_query_take(D.t_files, &o, &failed)) {
        D.t_files = 0;
        D.files_done = true;
        gl_changes_free(&e->ch);
        if (!failed && o.code == 0 && gl_parse_changes(o.data, o.len, &e->ch)) {
            if (e->oid[0]) e->have_ch = true;
        } else {
            e->fail_ch = true;
        }
        git_output_free(&o);
        bare_wake();
    }
    if (D.t_untracked && git_query_take(D.t_untracked, &o, &failed)) {
        D.t_untracked = 0;
        D.untracked_done = true;
        if (!failed && o.code == 0) {
            free(D.untracked);
            D.untracked = o.data, D.untracked_len = o.len;
            o.data = NULL;
        }
        git_output_free(&o);
        bare_wake();
    }
    if (!e->oid[0] && !e->have_ch && !e->fail_ch && D.files_done && D.untracked_done) {
        if (D.untracked) gl_add_untracked(D.untracked, D.untracked_len, &e->ch);   /* after the changed files */
        e->have_ch = true;
    }
    if (D.t_diff && git_query_take(D.t_diff, &o, &failed)) {
        D.t_diff = 0;
        if (!failed && (o.code == 0 || o.code == 1)) {   /* git diff --no-index gives 1 when the files differ */
            free(diff_keep);
            diff_keep = o.data, diff_keep_len = o.len;
            o.data = NULL;
            set_diff(diff_keep, diff_keep_len);
        } else {
            D.diff_failed = true;
        }
        git_output_free(&o);
        bare_wake();
    }
    ask_diff();
}

const GlDetail *ui_gitdiff_detail(bool *failed) {
    if (failed) *failed = D.cur && D.cur->fail_d;
    return D.cur && D.cur->have_d ? &D.cur->d : NULL;
}

/* ---- the files column ------------------------------------------------------------------------------------------ */

static GitState file_state(char st) {
    switch (st) {
    case 'A': case 'C': return GIT_ADDED;
    case 'D': return GIT_DELETED;
    case 'R': return GIT_RENAMED;
    case '?': return GIT_UNTRACKED;
    default: return GIT_MODIFIED;
    }
}

static const char *state_word(char st) {
    switch (st) {
    case 'A': case 'C': return "Added";
    case 'D': return "Deleted";
    case 'R': return "Renamed";
    case '?': return "Not tracked";
    case 'T': return "Type changed";
    default: return "Modified";
    }
}

static BareColor alpha(BareColor c, uint8_t a) { c.a = a; return c; }

static void change_bar(int ins, int del) {
    int tot = ins + del, g = tot ? (int)(5.0f * (float)ins / (float)tot + 0.5f) : 0;
    bare_row(.gap = 2, .align = BARE_CENTER, .passthrough = true) {
        for (int k = 0; k < 5; k++)
            bare_box(.width = 6, .height = 6, .radius = 1.5f, .color = !tot ? L.track : k < g ? L.good : L.danger,
                     .passthrough = true);
    }
}

const char *ui_gitdiff_files(void) {
    const char *open = NULL;
    Entry *e = D.cur;
    bare_column(.width = BARE_GROW, .height = BARE_GROW) {
        /* the header */
        bare_row(.width = BARE_GROW, .height = 40, .pad = { 0, 12, 0, 14 }, .gap = 8, .align = BARE_CENTER) {
            if (!e || (!e->have_ch && !e->fail_ch)) {
                bare_text("Files", .font = app.font_semibold, .size = 13, .color = L.text, .nowrap = true);
            } else if (e->fail_ch) {
                bare_text("Git could not read the files.", .font = app.font, .size = 12, .color = L.muted,
                          .nowrap = true);
            } else {
                char head[48], ins[16], del[16];
                snprintf(head, sizeof head, "%d %s changed", e->ch.n, e->ch.n == 1 ? "file" : "files");
                snprintf(ins, sizeof ins, "+%d", e->ch.ins);
                snprintf(del, sizeof del, "\xE2\x88\x92%d", e->ch.del);
                bare_text(head, .font = app.font_semibold, .size = 13, .color = L.text, .nowrap = true);
                bare_box(.width = BARE_GROW);
                bare_text(ins, .font = app.font, .size = 12, .color = L.good, .nowrap = true);
                bare_text(del, .font = app.font, .size = 12, .color = L.danger, .nowrap = true);
            }
        }
        bare_column(.id = BARE_ID("gd_files"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                    .pad = { 0, 6, 8, 6 }, .gap = 1, .a11y = { .role = BARE_ROLE_LIST, .label = "Changed files" }) {
            for (int i = 0; e && e->have_ch && i < e->ch.n; i++) {
                const GlFile *f = &e->ch.f[i];
                const char *path = e->ch.pool + f->path, *name = gl_path_name(path);
                char folder[1024];
                size_t fl = (size_t)(name - path);
                if (fl) fl--;   /* without the last "/" */
                if (fl >= sizeof folder) fl = sizeof folder - 1;
                memcpy(folder, path, fl);
                folder[fl] = 0;
                if (f->old) snprintf(folder, sizeof folder, "from %s", e->ch.pool + f->old);
                bool on = i == D.sel;
                char label[1200];
                snprintf(label, sizeof label, "%s, %s", path, state_word(f->status));
                bare_row(.id = BARE_IDI("gd_file", i), .width = BARE_GROW, .height = ROW_H, .pad = { 0, 8, 0, 8 },
                         .gap = 9, .align = BARE_CENTER, .radius = L.liquid ? 10.0f : 4.0f,
                         .color = on ? (L.dark ? BARE_RGBA(255, 255, 255, 22) : BARE_RGBA(0, 0, 0, 14)) : BARE_CLEAR,
                         .hover = { .color = L.hover }, .animate = L.fast, .focusable = true,
                         .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = label, .selected = on }) {
                    BareState st = bare_this();
                    if (st.clicked) { D.sel = i; bare_wake(); }
                    if (st.double_clicked) {
                        snprintf(D.open_path, sizeof D.open_path, "%s", path);
                        open = D.open_path;
                    }
                    bare_box(.width = 3, .height = 20, .radius = 1.5f, .color = on ? L.accent : BARE_CLEAR,
                             .passthrough = true);
                    bare_box(.width = 7, .height = 7, .radius = 3.5f, .color = ui_git_color(file_state(f->status)),
                             .passthrough = true);
                    bare_column(.width = BARE_GROW, .gap = 1, .passthrough = true) {
                        bare_text(name, .font = app.font, .size = 13, .color = L.text, .nowrap = true, .ellipsis = true);
                        if (folder[0])
                            bare_text(folder, .font = app.font, .size = 11, .color = L.muted, .nowrap = true,
                                      .ellipsis = true);
                    }
                    if (f->flags & GL_FILE_BINARY) bare_text("bin", .font = app.font, .size = 10.5f, .color = L.muted);
                    else change_bar(f->ins, f->del);
                }
            }
            if (e && e->have_ch && !e->ch.n)
                bare_row(.pad = { 6, 8, 0, 8 }) {
                    bare_text(e->oid[0] ? "This commit changes no files." : "No changes that are not committed.",
                              .font = app.font, .size = 12, .color = L.muted);
                }
        }
    }
    return open;
}

bool ui_gitdiff_keys(void) {
    Entry *e = D.cur;
    if (!e || !e->have_ch || !e->ch.n || bare_focused() == BARE_ID("gd_diff")) return false;
    int d = bare_key_pressed(BARE_KEY_DOWN) ? 1 : bare_key_pressed(BARE_KEY_UP) ? -1 : 0;
    if (!d) return false;
    int s = D.sel + d;
    if (s < 0) s = 0;
    if (s >= e->ch.n) s = e->ch.n - 1;
    if (s != D.sel) {
        D.sel = s;
        float y = (float)s * (ROW_H + 1) - 80;   /* keep the row in view, 80 px below the top */
        bare_scroll_to(BARE_ID("gd_files"), -1, y < 0 ? 0 : y, false);
        bare_wake();
    }
    return true;
}

/* ---- the diff pane --------------------------------------------------------------------------------------------- */

static int diff_spans(void *user, const BareDoc *doc, int line, BareHighlight *out, int cap) {
    (void)user;
    if (cap <= 0) return 0;
    int n = 0;
    const char *s = bare_doc_line(doc, line, &n);
    if (n <= 0) return 0;
    char c = line < D.first_hunk ? 'h' : s[0];
    if (c != '-' && c != '+' && c != '@' && c != 'h') return 0;
    BareHighlight h = { .start = 0, .end = n };
    if (app.high_contrast) {
        if (c == '-') h.strike = true;
        else if (c == '@' || c == 'h') h.weight = BARE_BOLD;
        else return 0;
    } else if (c == 'h') {
        h.color = L.muted;
    } else if (c == '-') {
        h.color = L.dark ? BARE_RGB(245, 140, 140) : BARE_RGB(170, 30, 30);
        h.background = L.dark ? BARE_RGBA(240, 80, 80, 36) : BARE_RGBA(220, 40, 40, 24);
    } else if (c == '+') {
        h.color = L.dark ? BARE_RGB(130, 215, 130) : BARE_RGB(0, 110, 0);
        h.background = L.dark ? BARE_RGBA(80, 200, 80, 32) : BARE_RGBA(40, 160, 40, 24);
    } else {
        h.color = L.dark ? BARE_RGB(110, 180, 255) : BARE_RGB(0, 60, 190);
        h.background = L.dark ? BARE_RGBA(110, 180, 255, 18) : BARE_RGBA(0, 60, 190, 12);
    }
    out[0] = h;
    return 1;
}

static void pane_note(const char *msg) {
    bare_stack(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER) {
        bare_text(msg, .font = app.font, .size = 13, .color = L.muted, .nowrap = true);
    }
}

void ui_gitdiff_pane(void) {
    Entry *e = D.cur;
    const GlFile *f = e && e->have_ch && D.sel >= 0 && D.sel < e->ch.n ? &e->ch.f[D.sel] : NULL;
    bare_column(.width = BARE_GROW, .height = BARE_GROW) {
        bare_row(.width = BARE_GROW, .height = 40, .pad = { 0, 12, 0, 14 }, .gap = 8, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW) {
                bare_text(f ? e->ch.pool + f->path : "", .font = BARE_MONO, .size = 12, .color = L.text, .nowrap = true,
                          .ellipsis = true);
            }
            if (f && D.diff_cut && !D.show_all &&
                ui_button(BARE_ID("gd_all"), IC_DOC, "Show all", true, false).clicked) {
                D.show_all = true;
                set_diff(diff_keep, diff_keep_len);
            }
        }
        bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
        if (!e || (!e->have_ch && !e->fail_ch)) pane_note("");
        else if (e->fail_ch) pane_note("Git could not read the files.");
        else if (!f) pane_note(e->ch.n ? "" : "No changes.");
        else if (D.diff_failed) pane_note("Git could not read this diff.");
        else if (!D.diff_have) pane_note("");
        else if (D.diff_binary) pane_note("Binary file. No text diff.");
        else {
            BareTheme saved = *bare_theme(), th = saved;   /* the editor reads the theme for its marks */
            BareColor back = BARE_CLEAR;
            th.text = L.text;
            th.muted = L.muted;
            th.accent = L.accent;
            th.border = L.hairline;
            th.surface = back;
            th.input.color = back;
            bare_set_theme(&th);
            BareBox box = { .pad = { 6, 4, 6, 10 }, .color = back };
            uint64_t look = (uint64_t)L.dark * 2 + (uint64_t)app.high_contrast;
            bare_editor(D.doc, .id = BARE_ID("gd_diff"), .style = &box, .size = 12.5f, .line_height = 1.45f,
                        .read_only = true, .spans = diff_spans, .spans_version = look * 1000003u + (uint64_t)D.first_hunk,
                        .label = "Diff", .caret = L.accent,
                        .selection = alpha(L.accent, L.dark ? 110 : 80));
            bare_set_theme(&saved);
        }
    }
}
