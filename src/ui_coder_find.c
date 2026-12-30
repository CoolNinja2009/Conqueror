/* ui_coder_find.c: the folder search panel of the editor, its review sheet and its result sheet
 * (docs/plans/m10-code-editor.md, sections 2.5 and 2.7).
 *
 * The panel is 320 px wide, at the left of the editor in the workspace. It has a query field, a replace field,
 * three toggles (match case, whole word, regular expression), the folder, the progress and the results. The
 * results are a virtual list (bare_visible) grouped by file: a row for each file, then a row for each match.
 * Enter or a click on a row opens the file at the line. The search runs on a worker thread (edfind_*, in
 * src/ed/edsearch.c). The panel reads only the items below the counts that the worker published.
 *
 * "Replace all" opens the review sheet: the counts, a check box for each file, and the text before and after for
 * the first matches of each file. A replacement that is not valid turns Run off. Only the Run button of that sheet
 * starts the replace job (edreplace_*). The job reads a set of the open documents with changes that are not saved
 * (EdOpenSet), and skips them. The panel puts the documents in the set when the job starts, and again in each
 * frame when the documents with changes are not the same. The result sheet shows the outcome of each file. After
 * the job, each open document without changes that the job replaced loads again.
 *
 * Escape closes the panel when one of its controls has the focus, and closes each sheet. */
#include "app.h"
#include "ui_commands.h"
#include "ed/edsearch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PANEL_W  ui_edge_w(UI_EDGE_CODER_FIND)   /* the user drags its right edge (ui_edges.c) */
#define ROW_H    24.0f
#define SHEET_ROW_H 24.0f
#define PREVIEWS 2                  /* the review sheet shows before and after text for this many matches a file */

/* A row of the results: the row of a file (match -1) or of one match. */
typedef struct Row { int file, match; } Row;

/* The panel and its search. */
static struct {
    bool shown;
    bool focus_query;               /* give the focus to the query field when it is drawn */
    bool had_focus;                 /* a control of the panel had the focus in the last frame */
    char query[256], with[256], folder[ADDR_MAX * 3];
    bool match_case, word, regex;
    EdFind *find;                   /* the search that runs or ran */
    wchar_t root[ADDR_MAX];         /* its folder */
    char s_query[256];              /* its query and flags: the replace uses these, not the fields */
    int s_flags;
    char err[400];                  /* why the search did not start */
    EdFindProgress pr;              /* the counts that the worker published */
    bool told;                      /* the end of the search was announced */
    Row *rows;
    int nrows, cap;
    int seen, last_file;            /* the matches that are in rows */
    int hot;                        /* the selected row */
    bool follow;                    /* scroll the selected row into the view */
    bool esc, esc_prev;
} K;

/* The review sheet and the result sheet. */
enum { SH_NONE, SH_REVIEW, SH_RESULT };
enum { RV_FILE, RV_BEFORE, RV_AFTER };
typedef struct RvRow {
    int kind, file, match;
    char *after;                    /* RV_AFTER: the replacement text, made when the row is first drawn */
    bool made;
} RvRow;
static struct {
    int kind;
    bool *sel;                      /* a check box for each file of the search */
    int files;
    RvRow *rows;
    int nrows;
    EdRegex *re;                    /* the search pattern, for the text after (UI thread) */
    char with[256];
    char bad[300];                  /* the review: why the replacement is not valid ("" = valid) */
    EdReplace *job;
    EdOpenSet *open;                /* the documents with changes, for the job (freed after the job) */
    uint64_t open_sig;              /* the paths that are in open */
    bool open_failed;               /* no memory for the set: the job was stopped */
    wchar_t **paths;                /* the files of the job */
    int njob;
    bool reloaded;                  /* the open documents were loaded again after the job */
    bool focus_first;
} R;

static void wake(void *user) { (void)user; bare_wake(); }

static BareBox field_box(void) {
    return (BareBox){ .padding = 8, .radius = L.liquid ? 10.0f : 4.0f, .color = L.field, .border = 1,
                      .border_color = L.field_border, .focus = { .border_color = L.accent } };
}

/* ---- the search -------------------------------------------------------------------------------------------------- */

static void rows_clear(void) {
    K.nrows = 0;
    K.seen = 0;
    K.last_file = -1;
    K.hot = 0;
}

static bool rows_push(int file, int match) {
    if (K.nrows == K.cap) {
        int cap = K.cap ? K.cap * 2 : 1024;
        Row *n = realloc(K.rows, sizeof *n * (size_t)cap);
        if (!n) return false;
        K.rows = n;
        K.cap = cap;
    }
    K.rows[K.nrows++] = (Row){ file, match };
    return true;
}

static void stop_search(void) {
    edfind_free(K.find);   /* cancels the worker and joins it */
    K.find = NULL;
    memset(&K.pr, 0, sizeof K.pr);
    rows_clear();
}

/* The matches that the worker published go into rows: a file row before the first match of each file. */
static void sync_rows(void) {
    if (!K.find) return;
    edfind_progress(K.find, &K.pr);
    while (K.seen < K.pr.matches) {
        const EdFindMatch *m = edfind_match(K.find, K.seen);
        if (!m) break;
        if (m->file != K.last_file) {
            if (!rows_push(m->file, -1)) break;
            K.last_file = m->file;
        }
        if (!rows_push(m->file, K.seen)) break;
        K.seen++;
    }
}

static int flags_now(void) {
    return (K.match_case ? ED_FIND_CASE : 0) | (K.word ? ED_FIND_WORD : 0) | (K.regex ? ED_FIND_REGEX : 0);
}

static void start_search(const wchar_t *root, const char *query, int flags) {
    stop_search();
    K.err[0] = 0;
    K.told = false;
    if (!query[0]) return;
    if (root != K.root) { wcsncpy(K.root, root, ADDR_MAX - 1); K.root[ADDR_MAX - 1] = 0; }
    if (query != K.s_query) snprintf(K.s_query, sizeof K.s_query, "%s", query);     /* the same buffer after a replace */
    K.s_flags = flags;
    EdFindSpec spec = { .folder = K.root, .query = K.s_query, .flags = flags, .show_hidden = app.show_hidden };
    char why[320] = "";
    K.find = edfind_start(&spec, wake, NULL, why, sizeof why);
    if (!K.find) snprintf(K.err, sizeof K.err, "The pattern isn't valid: %s", why);
}

/* The search of the fields. */
static void search_now(void) {
    if (!K.query[0]) { stop_search(); K.err[0] = 0; return; }
    wchar_t typed[ADDR_MAX], root[ADDR_MAX];
    w_from_u8(typed, ADDR_MAX, K.folder, -1);
    uint32_t a = typed[0] && path_normalize(root, ADDR_MAX, typed) ? plat_attrs(root) : PLAT_ATTR_INVALID;
    if (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY)) {
        stop_search();
        if (K.folder[0]) snprintf(K.err, sizeof K.err, "\"%s\" isn't a folder.", K.folder);
        else snprintf(K.err, sizeof K.err, "Enter the folder to search.");
        return;
    }
    u8_from_w(K.folder, sizeof K.folder, root, -1);
    start_search(root, K.query, flags_now());
}

bool ui_coder_find_shown(void) { return K.shown; }

bool ui_coder_find_open(const wchar_t *folder) {
    if (folder) {
        uint32_t a = plat_attrs(folder);
        if (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY)) {
            char name[ADDR_MAX * 3];
            u8_from_w(name, sizeof name, folder, -1);
            app_toast("\"%s\" isn't a folder.", name);
            return false;
        }
        u8_from_w(K.folder, sizeof K.folder, folder, -1);
    } else if (!K.shown || !K.folder[0]) {   /* the folder of the tab */
        Tab *t = active_tab();
        if (t && t->kind == LOC_DIR && t->path) u8_from_w(K.folder, sizeof K.folder, t->path, -1);
    }
    K.shown = true;
    K.focus_query = true;
    ui_coder_show(true);
    return true;
}

static void close_panel(void) {
    K.shown = false;
    K.had_focus = false;
    bare_focus(0);
    ui_coder_focus();
}

/* ---- text of a row ----------------------------------------------------------------------------------------------- */

/* The length of s[0..n) without a character that the end cuts. */
static int whole_utf8(const char *s, int n) {
    int i = n;
    while (i > 0 && ((unsigned char)s[i - 1] & 0xC0) == 0x80 && n - i < 3) i--;
    if (i == 0) return n;
    unsigned char lead = (unsigned char)s[i - 1];
    int need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
    return (n - (i - 1)) >= need ? n : i - 1;
}

/* Copies s[0..n) for the screen: control characters become spaces. */
static void copy_clean(char *out, int cap, const char *s, int n) {
    if (n < 0) n = 0;
    if (n > cap - 1) n = cap - 1;
    n = whole_utf8(s, n);
    for (int i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        out[i] = c < 0x20 || c == 0x7F ? ' ' : (char)c;
    }
    out[n] = 0;
}

/* A space at the end becomes a no-break space: a text element does not show a space at its end, and the next part
 * of the row follows it directly. */
static void keep_end_space(char *s, int cap) {
    int n = (int)strlen(s);
    if (n > 0 && s[n - 1] == ' ' && n + 1 < cap) {
        memcpy(s + n - 1, "\xC2\xA0", 3);
    }
}

/* The preview of a match in three parts: the text before it (before bytes at most), the match, the text after it. */
static void split_match(const EdFindMatch *m, int before, char *pre, int pre_cap, char *hit, int hit_cap, char *post,
                        int post_cap) {
    const char *s = m->text;
    int n = m->text_len, a = m->col - m->text_col, b;
    if (a < 0) a = 0;
    if (a > n) a = n;
    b = a + m->len > n ? n : a + m->len;
    int k = 0;
    while (k < a && (s[k] == ' ' || s[k] == '\t')) k++;
    if (a - k > before) {   /* keep some bytes before the match */
        k = a - before;
        while (k < a && ((unsigned char)s[k] & 0xC0) == 0x80) k++;
    }
    copy_clean(pre, pre_cap, s + k, a - k);
    copy_clean(hit, hit_cap, s + a, b - a);
    copy_clean(post, post_cap, s + b, n - b);
    keep_end_space(pre, pre_cap);
    keep_end_space(hit, hit_cap);
}

/* The path of a file from the folder of the search. */
static void rel_path(const wchar_t *path, char *out, int cap) {
    size_t n = wcslen(K.root);
    const wchar_t *p = path;
    if (n && !plat_path_ncmp(path, K.root, n)) {
        p = path + n;
        while (*p == PLAT_SEP) p++;
    }
    u8_from_w(out, cap, p, -1);
}

static void count_text(char *out, int cap, int n, const char *one, const char *many) {
    snprintf(out, (size_t)cap, n == 1 ? one : many, n);
}

/* ---- the panel ------------------------------------------------------------------------------------------------- */

/* A check box; Space or Enter turns it on or off when it has the focus. */
static bool check(BareId id, const char *label, bool on, bool *focus) {
    bool hit = false;
    bare_row(.id = id, .gap = 7, .align = BARE_CENTER, .pad = { 3, 8, 3, 4 }, .radius = L.liquid ? 8.0f : 3.0f,
             .focusable = true, .a11y = { .role = BARE_ROLE_CHECKBOX, .label = label, .checked = on },
             .hover = { .color = L.hover }, .border = 1, .border_color = BARE_CLEAR,
             .focus = { .border_color = L.accent }, .animate = L.fast) {
        BareState s = bare_this();
        *focus |= s.focused;
        hit = s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER)));
        bare_stack(.width = 16, .height = 16, .radius = L.liquid ? 5.0f : 2.0f, .align = BARE_CENTER,
                   .color = on ? L.accent : L.field, .border = on ? 0.0f : 1.0f, .border_color = L.field_border) {
            if (on) ui_icon(IC_CHECK, 10, L.on_accent);
        }
        bare_text(label, .font = app.font, .size = 12, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
    }
    return hit;
}

static void note_text(const char *s, BareColor c) {
    bare_text(s, .font = app.font, .size = 12, .color = c, .shadow = L.text_shadow);
}

static void open_row(int i) {
    if (!K.find || i < 0 || i >= K.nrows) return;
    Row r = K.rows[i];
    const EdFindFile *f = edfind_file(K.find, r.file);
    if (!f) return;
    const EdFindMatch *m = edfind_match(K.find, r.match >= 0 ? r.match : f->first);
    if (!m) return;
    ui_coder_open_at(f->path, m->line, m->col, m->len);
}

static void result_row(int i, int *open) {
    Row r = K.rows[i];
    const EdFindFile *f = edfind_file(K.find, r.file);
    const EdFindMatch *m = r.match >= 0 ? edfind_match(K.find, r.match) : NULL;
    bool hot = i == K.hot, file_row = r.match < 0;
    char spoken[ADDR_MAX * 3 + 64] = "", name[ADDR_MAX * 3] = "", pre[160], hit[ED_FIND_PREVIEW + 8],
         post[ED_FIND_PREVIEW + 8], num[24] = "";
    if (f && file_row) {
        rel_path(f->path, name, sizeof name);
        char c[32];
        count_text(c, sizeof c, f->count, "%d match", "%d matches");
        snprintf(spoken, sizeof spoken, "%s, %s", name, c);
        snprintf(num, sizeof num, "%d", f->count);
    } else if (m) {
        split_match(m, 20, pre, sizeof pre, hit, sizeof hit, post, sizeof post);
        snprintf(num, sizeof num, "%d", m->line + 1);
        snprintf(spoken, sizeof spoken, "Line %d: %s%s%s", m->line + 1, pre, hit, post);
    }
    bare_row(.id = BARE_IDI("cf_row", (uint32_t)i), .width = BARE_GROW, .height = ROW_H,
             .pad = { 0, 8, 0, file_row ? 6.0f : 10.0f }, .gap = 6, .align = BARE_CENTER, .clip = true,
             .radius = L.liquid ? 6.0f : 2.0f, .color = hot ? L.accent_soft : BARE_CLEAR,
             .hover = { .color = hot ? L.accent_soft : L.hover },
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = spoken, .selected = hot, .index = i + 1,
                       .count = K.nrows }) {
        if (bare_this().clicked) { K.hot = i; *open = i; }
        if (f && file_row) {
            ui_icon(IC_DOC, 12, L.muted);
            bare_row(.width = BARE_GROW, .align = BARE_CENTER, .clip = true) {
                bare_text(name, .font = app.font, .size = 12.5f, .weight = BARE_SEMIBOLD, .color = L.text,
                          .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
            }
            bare_text(num, .font = app.font, .size = 11, .color = L.muted, .nowrap = true, .shadow = L.text_shadow);
        } else if (f && m) {
            bare_row(.width = 34, .justify = BARE_END, .align = BARE_CENTER) {
                bare_text(num, .font = app.font, .size = 11, .color = L.faint, .nowrap = true, .shadow = L.text_shadow);
            }
            bare_row(.width = BARE_GROW, .align = BARE_CENTER, .clip = true) {
                bare_text(pre, .font = app.font, .size = 12, .color = L.muted, .nowrap = true);
                bare_text(hit, .font = app.font, .size = 12, .color = L.text, .weight = BARE_SEMIBOLD, .nowrap = true,
                          .background = L.accent_soft);
                bare_text(post, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true);
            }
        }
    }
}

static void results(bool *focus) {
    int open = -1;
    bare_column(.id = BARE_ID("cf_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                .focusable = true, .radius = L.liquid ? 8.0f : 2.0f, .border = 1, .border_color = BARE_CLEAR,
                .focus = { .border_color = L.accent }, .a11y = { .role = BARE_ROLE_LIST, .label = "Results" }) {
        BareState ls = bare_this();
        *focus |= ls.focused;
        if (ls.focused && K.nrows) {
            int page = ls.rect.h > ROW_H * 2 ? (int)(ls.rect.h / ROW_H) - 1 : 1, to = K.hot;
            if (bare_key_pressed(BARE_KEY_DOWN)) to++;
            else if (bare_key_pressed(BARE_KEY_UP)) to--;
            else if (bare_key_pressed(BARE_KEY_PAGE_DOWN)) to += page;
            else if (bare_key_pressed(BARE_KEY_PAGE_UP)) to -= page;
            else if (bare_key_pressed(BARE_KEY_HOME)) to = 0;
            else if (bare_key_pressed(BARE_KEY_END)) to = K.nrows - 1;
            else if (bare_key_pressed(BARE_KEY_ENTER)) open = K.hot;
            if (to < 0) to = 0;
            if (to >= K.nrows) to = K.nrows - 1;
            if (to != K.hot) { K.hot = to; K.follow = true; }
        }
        if (K.follow) {
            K.follow = false;
            float top = (float)K.hot * ROW_H, view = ls.rect.h;
            if (top < ls.scroll.y) bare_scroll_to(BARE_ID("cf_list"), -1, top, true);
            else if (view > ROW_H && top + ROW_H > ls.scroll.y + view)
                bare_scroll_to(BARE_ID("cf_list"), -1, top + ROW_H - view, true);
        }
        bare_visible(i, K.nrows, ROW_H) {
            result_row(i, &open);
        }
    }
    if (open >= 0) open_row(open);
}

static void review_open(void);

void ui_coder_find_panel(void) {
    bool focus = false, close = false, search = false, replace = false, stop = false;
    bool running = K.find && !K.pr.done;
    bool can_replace = K.find && K.pr.done && K.pr.matches > 0;
    BareBox box = field_box();
    bare_column(.id = BARE_ID("cf_panel"), .width = PANEL_W, .height = BARE_GROW, .gap = 8, .pad = { 2, 4, 6, 0 },
                .a11y = { .role = BARE_ROLE_PANE, .label = "Find in folder" }) {
        ui_edge_panel(UI_EDGE_CODER_FIND, bare_this().rect, 8);
        bare_row(.width = BARE_GROW, .height = 28, .gap = 6, .align = BARE_CENTER) {
            bare_text("Find in folder", .font = app.font, .size = 13.5f, .weight = BARE_SEMIBOLD, .color = L.text,
                      .nowrap = true, .shadow = L.text_shadow);
            bare_box(.width = BARE_GROW);
            BareState s = ui_icon_button(BARE_ID("cf_close"), IC_CLOSE, true, "Close the panel");
            focus |= s.focused;
            close = s.clicked;
        }
        if (K.focus_query) {
            K.focus_query = false;
            bare_focus(BARE_ID("cf_query"));
            bare_edit(BARE_ID("cf_query"), BARE_EDIT_SELECT_ALL);
        }
        BareState f = bare_input(K.query, sizeof K.query, .id = BARE_ID("cf_query"), .style = &box, .width = BARE_GROW,
                                 .caret = L.accent, .placeholder = "Find", .label = "Find in folder");
        focus |= f.focused;
        search |= f.submitted;
        f = bare_input(K.with, sizeof K.with, .id = BARE_ID("cf_with"), .style = &box, .width = BARE_GROW,
                       .caret = L.accent, .placeholder = "Replace with", .label = "Replace with");
        focus |= f.focused;
        search |= f.submitted;
        bare_row(.width = BARE_GROW, .gap = 2, .align = BARE_CENTER) {
            if (check(BARE_ID("cf_case"), "Match case", K.match_case, &focus)) K.match_case = !K.match_case;
            if (check(BARE_ID("cf_word"), "Whole word", K.word, &focus)) K.word = !K.word;
        }
        if (check(BARE_ID("cf_regex"), "Regular expression", K.regex, &focus)) K.regex = !K.regex;
        f = bare_input(K.folder, sizeof K.folder, .id = BARE_ID("cf_folder"), .style = &box, .width = BARE_GROW,
                       .caret = L.accent, .placeholder = "Folder", .label = "Folder");
        focus |= f.focused;
        search |= f.submitted;
        bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER) {
            BareState s;
            if (running) {
                s = ui_button(BARE_ID("cf_stop"), IC_CLOSE, "Stop", true, false);
                stop = s.clicked;
            } else {
                s = ui_button(BARE_ID("cf_search"), IC_SEARCH, "Search", K.query[0] != 0, true);
                search |= s.clicked;
            }
            focus |= s.focused;
            s = ui_button(BARE_ID("cf_replace"), 0, "Replace all\xE2\x80\xA6", can_replace, false);
            focus |= s.focused;
            replace = s.clicked && can_replace;
        }
        if (K.err[0]) {
            note_text(K.err, L.text);
        } else if (K.find) {
            char files[48], matches[48], line[128];
            count_text(files, sizeof files, K.pr.files, "%d file searched", "%d files searched");
            count_text(matches, sizeof matches, K.pr.matches, "%d match", "%d matches");
            snprintf(line, sizeof line, "%s, %s", files, matches);
            note_text(line, L.muted);
            if (K.pr.skipped) {
                if (K.pr.skipped == 1) snprintf(line, sizeof line, "1 file was skipped (binary, large, not UTF-8 or online-only).");
                else snprintf(line, sizeof line, "%d files were skipped (binary, large, not UTF-8 or online-only).", K.pr.skipped);
                note_text(line, L.muted);
            }
            if (K.pr.limit) note_text("Only the first 50,000 matches are shown.", L.text);
            if (K.pr.slow_lines) {
                count_text(line, sizeof line, K.pr.slow_lines, "The pattern was too slow in %d line. That line has no results.",
                           "The pattern was too slow in %d lines. These lines have no results.");
                note_text(line, L.text);
            }
            if (K.pr.cancelled) note_text("The search stopped.", L.text);
        }
        results(&focus);
    }
    if (stop && K.find) edfind_cancel(K.find);
    if (search && K.query[0]) search_now();
    if (replace) review_open();
    if (close || (K.esc && (focus || K.had_focus) && !R.kind)) { close_panel(); return; }
    K.had_focus = focus;
}

/* ---- the review sheet --------------------------------------------------------------------------------------------- */

static void review_free(void) {
    for (int i = 0; i < R.nrows; i++) free(R.rows[i].after);
    free(R.rows);
    R.rows = NULL;
    R.nrows = 0;
    free(R.sel);
    R.sel = NULL;
    R.files = 0;
    edregex_free(R.re);
    R.re = NULL;
}

static bool rv_push(int kind, int file, int match) {
    RvRow *r = &R.rows[R.nrows++];
    *r = (RvRow){ kind, file, match, NULL, false };
    return true;
}

static void make_after(RvRow *r);

static void review_open(void) {
    if (!K.find || R.kind) return;
    review_free();
    int files = K.pr.files_with_matches;
    if (files <= 0) return;
    int rows = 0;
    for (int i = 0; i < files; i++) {
        const EdFindFile *f = edfind_file(K.find, i);
        rows += 1 + 2 * (f && f->count < PREVIEWS ? f->count : PREVIEWS);
    }
    R.sel = malloc((size_t)files);
    R.rows = calloc((size_t)rows, sizeof *R.rows);
    if (!R.sel || !R.rows) { review_free(); app_toast("There isn't enough memory for the review."); return; }
    memset(R.sel, 1, (size_t)files);
    R.files = files;
    for (int i = 0; i < files; i++) {
        const EdFindFile *f = edfind_file(K.find, i);
        if (!f) continue;
        rv_push(RV_FILE, i, -1);
        for (int k = 0; k < f->count && k < PREVIEWS; k++) {
            rv_push(RV_BEFORE, i, f->first + k);
            rv_push(RV_AFTER, i, f->first + k);
        }
    }
    char why[256];
    R.re = edregex_compile(K.s_query, K.s_flags, why, sizeof why);
    snprintf(R.with, sizeof R.with, "%s", K.with);
    R.bad[0] = 0;
    for (int i = 0; i < R.nrows && !R.bad[0]; i++)   /* the text after of the first match: $5 with one group fails */
        if (R.rows[i].kind == RV_AFTER) { make_after(&R.rows[i]); break; }
    if (R.bad[0]) bare_announce(R.bad, false);
    R.kind = SH_REVIEW;
    R.focus_first = true;
    bare_focus(0);
}

/* The replacement of one match, for the text after. */
static void make_after(RvRow *r) {
    r->made = true;
    const EdFindMatch *m = edfind_match(K.find, r->match);
    if (!m || !R.re) return;
    int s = m->col - m->text_col;
    if (s < 0 || s > m->text_len) return;
    char small[512];
    edregex_clear_stopped(R.re);
    edregex_time_limit(R.re, 50);
    int n = edregex_substitute(R.re, m->text, m->text_len, s, R.with, small, sizeof small);
    if (n < 0) {
        char why[256];
        if (edregex_error(R.re, why, sizeof why)) snprintf(R.bad, sizeof R.bad, "The replacement isn't valid: %s", why);
        return;
    }
    char *out = malloc((size_t)n + 1);
    if (!out) return;
    if (n < (int)sizeof small) {
        memcpy(out, small, (size_t)n);
    } else {
        /* n was the room with the 0 byte. The second call gives the length of the text. */
        int k = edregex_substitute(R.re, m->text, m->text_len, s, R.with, out, n + 1);
        if (k < 0 || k > n) {
            char why[256];
            if (edregex_error(R.re, why, sizeof why))
                snprintf(R.bad, sizeof R.bad, "The replacement isn't valid: %s", why);
            free(out);
            return;
        }
        n = k;
    }
    out[n] = 0;
    r->after = out;
}

static void review_row(int i, bool *focus) {
    RvRow *r = &R.rows[i];
    const EdFindFile *f = edfind_file(K.find, r->file);
    if (r->kind == RV_FILE) {
        char name[ADDR_MAX * 3] = "", c[32] = "";
        if (f) {
            rel_path(f->path, name, sizeof name);
            count_text(c, sizeof c, f->total, "%d match", "%d matches");
        }
        bool on = R.sel[r->file];
        bare_row(.id = BARE_IDI("rv_row", (uint32_t)i), .width = BARE_GROW, .height = SHEET_ROW_H, .gap = 8,
                 .pad = { 0, 8, 0, 6 }, .align = BARE_CENTER, .radius = L.liquid ? 6.0f : 2.0f, .focusable = true,
                 .a11y = { .role = BARE_ROLE_CHECKBOX, .label = name, .value = c, .checked = on },
                 .hover = { .color = L.hover }, .border = 1, .border_color = BARE_CLEAR,
                 .focus = { .border_color = L.accent }, .animate = L.fast) {
            BareState s = bare_this();
            *focus |= s.focused;
            if (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER))))
                R.sel[r->file] = !on;
            bare_stack(.width = 16, .height = 16, .radius = L.liquid ? 5.0f : 2.0f, .align = BARE_CENTER,
                       .color = on ? L.accent : L.field, .border = on ? 0.0f : 1.0f, .border_color = L.field_border) {
                if (on) ui_icon(IC_CHECK, 10, L.on_accent);
            }
            bare_row(.width = BARE_GROW, .align = BARE_CENTER, .clip = true) {
                bare_text(name, .font = app.font, .size = 12.5f, .weight = BARE_SEMIBOLD, .color = L.text,
                          .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
            }
            bare_text(c, .font = app.font, .size = 11.5f, .color = L.muted, .nowrap = true, .shadow = L.text_shadow);
        }
        return;
    }
    const EdFindMatch *m = edfind_match(K.find, r->match);
    char pre[160] = "", hit[ED_FIND_PREVIEW + 8] = "", post[ED_FIND_PREVIEW + 8] = "", num[24] = "";
    if (m) {
        split_match(m, 40, pre, sizeof pre, hit, sizeof hit, post, sizeof post);
        snprintf(num, sizeof num, "%d", m->line + 1);
    }
    bool after = r->kind == RV_AFTER;
    if (after && !r->made) make_after(r);
    char rep[ED_FIND_PREVIEW + 8];
    if (after) {
        const char *t = r->after ? r->after : R.with;
        copy_clean(rep, sizeof rep - 2, t, (int)strlen(t));
        keep_end_space(rep, sizeof rep);
    }
    char spoken[ED_FIND_PREVIEW * 3 + 64];
    snprintf(spoken, sizeof spoken, "%s, line %s: %s%s%s", after ? "After" : "Before", num, pre, after ? rep : hit, post);
    bare_row(.id = BARE_IDI("rv_row", (uint32_t)i), .width = BARE_GROW, .height = SHEET_ROW_H, .gap = 6,
             .pad = { 0, 8, 0, 30 }, .align = BARE_CENTER, .clip = true,
             .a11y = { .role = BARE_ROLE_TEXT, .label = spoken }) {
        bare_row(.width = 46, .align = BARE_CENTER) {
            bare_text(after ? "After" : "Before", .font = app.font, .size = 11, .color = L.faint, .nowrap = true,
                      .shadow = L.text_shadow);
        }
        bare_row(.width = 34, .justify = BARE_END, .align = BARE_CENTER) {
            bare_text(after ? "" : num, .font = app.font, .size = 11, .color = L.faint, .nowrap = true,
                      .shadow = L.text_shadow);
        }
        bare_row(.width = BARE_GROW, .align = BARE_CENTER, .clip = true) {
            bare_text(pre, .font = app.font, .size = 12, .color = L.muted, .nowrap = true);
            bare_text(after ? rep : hit, .font = app.font, .size = 12, .color = L.text, .weight = BARE_SEMIBOLD,
                      .nowrap = true, .background = after ? L.accent_soft : BARE_RGBA(200, 60, 60, L.dark ? 90 : 50),
                      .strike = !after);
            bare_text(post, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true);
        }
    }
}

/* Puts the open documents with changes into R.open when they are not the same as at the last fill (a signature
 * of their paths), or always with force. The identity of each file comes from the disk, so a path with another
 * spelling in the job matches too. False when there is no memory. */
static bool open_fill(bool force) {
    const wchar_t *small[64], **paths = small;
    int n = ui_coder_unsaved_paths(small, countof(small));
    if (n > countof(small)) {
        paths = malloc(sizeof *paths * (size_t)n);
        if (!paths) return false;
        n = ui_coder_unsaved_paths(paths, n);   /* the same documents: this frame did not change them */
    }
    uint64_t sig = 1469598103934665603ull ^ (uint64_t)n;
    for (int i = 0; i < n; i++) {
        for (const wchar_t *c = paths[i]; *c; c++) sig = (sig ^ (uint64_t)*c) * 1099511628211ull;
        sig = (sig ^ 0xFFFFu) * 1099511628211ull;
    }
    bool ok = true;
    if (force || sig != R.open_sig) {
        EdOpenEntry *e = calloc((size_t)(n > 0 ? n : 1), sizeof *e);
        wchar_t *api = malloc(sizeof(wchar_t) * ADDR_MAX);
        ok = e && api;
        for (int i = 0; ok && i < n; i++) {
            e[i].path = paths[i];
            PlatFileInfo fi;
            path_for_api(api, ADDR_MAX, paths[i]);
            if (plat_path_info(api, false, &fi)) {   /* a file that is not on the disk has the path only */
                e[i].volume = fi.volume;
                memcpy(e[i].id, fi.id, sizeof e[i].id);
            }
        }
        ok = ok && edopenset_put(R.open, e, n);
        if (ok) R.open_sig = sig;
        free(e);
        free(api);
    }
    if (paths != small) free((void *)paths);
    return ok;
}

static void run_job(void) {
    int n = 0;
    for (int i = 0; i < R.files; i++) n += R.sel[i] != 0;
    if (!n || !K.find) return;
    EdReplaceFile *files = calloc((size_t)n, sizeof *files);
    wchar_t **paths = calloc((size_t)n, sizeof *paths);
    if (!files || !paths) { free(files); free(paths); app_toast("There isn't enough memory for the replace."); return; }
    int k = 0;
    for (int i = 0; i < R.files && k < n; i++) {
        const EdFindFile *f = edfind_file(K.find, i);
        if (!R.sel[i] || !f) continue;
        files[k] = (EdReplaceFile){ f->path, f->size, f->written, f->hash };
        paths[k] = w_dup(f->path);
        if (!paths[k]) break;
        k++;
    }
    if (!R.open) R.open = edopenset_new();
    bool have_open = R.open && open_fill(true);
    EdReplaceSpec spec = { .query = K.s_query, .flags = K.s_flags, .with = R.with, .files = files, .file_count = k,
                           .open = R.open };
    char why[256] = "";
    EdReplace *job = k == n && have_open ? edreplace_start(&spec, wake, NULL, why, sizeof why) : NULL;
    free(files);
    if (!job) {
        for (int i = 0; i < k; i++) free(paths[i]);
        free(paths);
        app_toast("The replace didn't start: %s.", why[0] ? why : "there isn't enough memory");
        return;
    }
    review_free();
    R.job = job;
    R.paths = paths;
    R.njob = k;
    R.reloaded = false;
    R.open_failed = false;
    R.kind = SH_RESULT;
    bare_focus(0);
}

static void job_free(void) {
    edreplace_free(R.job);
    R.job = NULL;
    for (int i = 0; i < R.njob; i++) free(R.paths[i]);
    free(R.paths);
    R.paths = NULL;
    R.njob = 0;
}

#define SHEET_OPEN(idv, lbl, w)                                                                                      \
    bare_stack(.id = BARE_ID(idv "_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,       \
               .a11y = { .role = BARE_ROLE_DIALOG, .label = (lbl) }, .align = BARE_CENTER,                          \
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110))                                                     \
    bare_column(.id = BARE_ID(idv), .width = (w), .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,         \
                .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar,           \
                .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui)

static void review_sheet(bool top) {
    if (!K.find) { review_free(); R.kind = SH_NONE; return; }
    if (top && K.esc) { review_free(); R.kind = SH_NONE; bare_focus(BARE_ID("cf_replace")); return; }
    int nf = 0, nm = 0;
    for (int i = 0; i < R.files; i++) {
        if (!R.sel[i]) continue;
        const EdFindFile *f = edfind_file(K.find, i);
        nf++;
        nm += f ? f->total : 0;   /* the replace changes all matches, also those that the search did not keep */
    }
    char title[160], mt[48], ft[48], find[320], with[320];
    count_text(mt, sizeof mt, nm, "%d match", "%d matches");
    count_text(ft, sizeof ft, nf, "%d file", "%d files");
    snprintf(title, sizeof title, "Replace %s in %s?", mt, ft);
    snprintf(find, sizeof find, "Find: %s", K.s_query);
    snprintf(with, sizeof with, "Replace with: %s", R.with);
    float w = app.win.x - 80 < 760 ? app.win.x - 80 : 760;
    float list_h = (float)R.nrows * SHEET_ROW_H;
    float max_h = app.win.y - 330 > 120 ? app.win.y - 330 : 120;
    if (list_h > max_h) list_h = max_h;
    if (list_h > 380) list_h = 380;
    bool focus = false, run = false, cancel = false;
    SHEET_OPEN("rv_sheet", title, w) {
        ui_icon(IC_WARN, 20, L.accent);
        bare_text(title, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
        bare_text("This changes the files on disk. You cannot undo it here.", .font = app.font, .size = L.font,
                  .color = L.text, .shadow = L.text_shadow);
        bare_text(find, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true,
                  .shadow = L.text_shadow);
        bare_text(with, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true,
                  .shadow = L.text_shadow);
        if (R.bad[0])
            bare_text(R.bad, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.danger,
                      .shadow = L.text_shadow);
        bare_column(.id = BARE_ID("rv_list"), .width = BARE_GROW, .height = list_h, .scroll = BARE_SCROLL_Y,
                    .radius = L.liquid ? 10.0f : 2.0f, .border = 1, .border_color = L.hairline, .pad = { 4, 4, 4, 4 },
                    .a11y = { .role = BARE_ROLE_LIST, .label = "Files" }) {
            bare_visible(i, R.nrows, SHEET_ROW_H) {
                review_row(i, &focus);
            }
        }
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            BareState s = ui_button(BARE_ID("rv_cancel"), 0, "Cancel", true, false);
            cancel = s.clicked;
            bool can = nf > 0 && !R.bad[0];
            s = ui_button(BARE_ID("rv_run"), 0, "Run", can, true);
            run = s.clicked && can;
        }
    }
    if (R.focus_first) { R.focus_first = false; bare_focus(BARE_ID("rv_cancel")); }
    if (cancel) { review_free(); R.kind = SH_NONE; bare_focus(BARE_ID("cf_replace")); }
    else if (run) run_job();
}

/* ---- the result sheet --------------------------------------------------------------------------------------------- */

static const char *fail_reason(const EdReplaceResult *r) {
    if (r->why == ED_WHY_REPLACEMENT) return "the replacement isn't valid";
    if (r->why == ED_WHY_SLOW) return "the pattern is too slow";
    if (r->save == ED_SAVE_READ_ONLY) return "the file is read-only";
    if (r->save == ED_SAVE_TOO_LARGE) return "the text is larger than 16 MB";
    if (r->save == ED_SAVE_KEPT)
        return "the file is no longer on the disk. The new text is in a \".~conq-<numbers>.tmp\" file in the same "
               "folder";
    switch (r->err) {
    case PLAT_ERR_SHARING_VIOLATION: case PLAT_ERR_LOCK_VIOLATION: return "another app has the file open";
    case PLAT_ERR_ACCESS_DENIED: return "you don't have permission";
    case PLAT_ERR_FILE_NOT_FOUND: case PLAT_ERR_PATH_NOT_FOUND: return "the file was moved or deleted";
    case PLAT_ERR_WRITE_PROTECT: return "the drive is read-only";
    case PLAT_ERR_DISK_FULL: case PLAT_ERR_HANDLE_DISK_FULL: return "the disk is full";
    case PLAT_ERR_NOT_ENOUGH_MEMORY: return "there isn't enough memory";
    default: return W_OS " refused the write";
    }
}

static void outcome_text(const EdReplaceResult *r, bool finished, char *out, int cap) {
    switch (r->outcome) {
    case ED_REPL_REPLACED: snprintf(out, (size_t)cap, "Replaced %d", r->count); break;
    case ED_REPL_SKIP_CHANGED: snprintf(out, (size_t)cap, "Skipped: changed after the search"); break;
    case ED_REPL_SKIP_OPEN: snprintf(out, (size_t)cap, "Skipped: open with changes"); break;
    case ED_REPL_FAILED: snprintf(out, (size_t)cap, "Failed: %s", fail_reason(r)); break;
    default: snprintf(out, (size_t)cap, finished ? "Not changed: the replace stopped" : "Waiting"); break;
    }
}

static void result_sheet(bool top) {
    if (!R.job) { R.kind = SH_NONE; return; }
    bool finished = edreplace_finished(R.job);
    int done = edreplace_done_count(R.job), changed = 0, total = 0, skipped = 0, failed = 0;
    for (int i = 0; i < done; i++) {
        EdReplaceResult r = edreplace_result(R.job, i);
        if (r.outcome == ED_REPL_REPLACED && r.count > 0) { changed++; total += r.count; }
        else if (r.outcome == ED_REPL_SKIP_CHANGED || r.outcome == ED_REPL_SKIP_OPEN) skipped++;
        else if (r.outcome == ED_REPL_FAILED) failed++;
    }
    bool close = false, stop = false;
    if (top && K.esc) { if (finished) close = true; else stop = true; }
    char title[160], line[200] = "", a[48], b[48];
    if (!finished) {
        count_text(a, sizeof a, R.njob, "%d file", "%d files");
        snprintf(title, sizeof title, "Replacing in %s", a);
        snprintf(line, sizeof line, "%d of %d files are done.", done, R.njob);
    } else {
        count_text(a, sizeof a, total, "%d match", "%d matches");
        count_text(b, sizeof b, changed, "%d file", "%d files");
        snprintf(title, sizeof title, "Replaced %s in %s.", a, b);
        int k = 0;
        if (skipped) k += snprintf(line + k, sizeof line - (size_t)k, skipped == 1 ? "1 file was skipped. " : "%d files were skipped. ", skipped);
        if (failed && k < (int)sizeof line)
            k += snprintf(line + k, sizeof line - (size_t)k, failed == 1 ? "1 file failed. " : "%d files failed. ", failed);
        if (done < R.njob && k < (int)sizeof line) snprintf(line + k, sizeof line - (size_t)k, "The replace stopped before the end.");
    }
    float w = app.win.x - 80 < 680 ? app.win.x - 80 : 680;
    float list_h = (float)R.njob * SHEET_ROW_H;
    float max_h = app.win.y - 280 > 120 ? app.win.y - 280 : 120;
    if (list_h > max_h) list_h = max_h;
    if (list_h > 380) list_h = 380;
    SHEET_OPEN("rs_sheet", title, w) {
        ui_icon(finished ? IC_CHECK : IC_REFRESH, 20, L.accent);
        bare_text(title, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
        if (line[0]) bare_text(line, .font = app.font, .size = L.font, .color = L.text, .shadow = L.text_shadow);
        bare_column(.id = BARE_ID("rs_list"), .width = BARE_GROW, .height = list_h, .scroll = BARE_SCROLL_Y,
                    .radius = L.liquid ? 10.0f : 2.0f, .border = 1, .border_color = L.hairline, .pad = { 4, 4, 4, 4 },
                    .a11y = { .role = BARE_ROLE_LIST, .label = "Outcome of each file" }) {
            bare_visible(i, R.njob, SHEET_ROW_H) {
                EdReplaceResult r = edreplace_result(R.job, i);
                char name[ADDR_MAX * 3], what[160], spoken[ADDR_MAX * 3 + 170];
                rel_path(R.paths[i], name, sizeof name);
                outcome_text(&r, finished, what, sizeof what);
                snprintf(spoken, sizeof spoken, "%s: %s", name, what);
                bool bad = r.outcome == ED_REPL_FAILED;
                bare_row(.id = BARE_IDI("rs_row", (uint32_t)i), .width = BARE_GROW, .height = SHEET_ROW_H, .gap = 8,
                         .pad = { 0, 8, 0, 8 }, .align = BARE_CENTER,
                         .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = spoken, .index = i + 1, .count = R.njob }) {
                    ui_icon(bad ? IC_WARN : r.outcome == ED_REPL_REPLACED ? IC_CHECK : IC_INFO, 12,
                            bad ? L.danger : L.muted);
                    bare_row(.width = BARE_GROW, .align = BARE_CENTER, .clip = true) {
                        bare_text(name, .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true,
                                  .ellipsis = true, .shadow = L.text_shadow);
                    }
                    bare_text(what, .font = app.font, .size = 12, .color = bad ? L.text : L.muted, .nowrap = true,
                              .weight = bad ? BARE_SEMIBOLD : BARE_REGULAR, .shadow = L.text_shadow);
                }
            }
        }
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (!finished) stop |= ui_button(BARE_ID("rs_stop"), IC_CLOSE, "Stop", true, false).clicked;
            else close |= ui_button(BARE_ID("rs_close"), 0, "Close", true, true).clicked;
        }
    }
    if (finished && top && !bare_focused() && bare_key_pressed(BARE_KEY_ENTER)) close = true;
    if (stop) edreplace_cancel(R.job);
    if (close) {
        job_free();
        R.kind = SH_NONE;
        start_search(K.root, K.s_query, K.s_flags);   /* the results show the files as they are now */
        if (K.shown) bare_focus(BARE_ID("cf_list"));
    }
}

/* ---- the frame ----------------------------------------------------------------------------------------------------- */

bool ui_coder_find_sheet_open(void) { return R.kind != SH_NONE; }

void ui_coder_find_sheet(bool top) {
    if (R.kind == SH_REVIEW) review_sheet(top);
    else if (R.kind == SH_RESULT) result_sheet(top);
}

void ui_coder_find_frame(void) {
    bool down = bare_key_down(BARE_KEY_ESCAPE);
    K.esc = down && !K.esc_prev;
    K.esc_prev = down;
    if (K.find) {
        sync_rows();
        if (K.pr.done && !K.told) {
            K.told = true;
            char files[48], matches[48], line[128];
            count_text(files, sizeof files, K.pr.files, "%d file searched", "%d files searched");
            count_text(matches, sizeof matches, K.pr.matches, "%d match", "%d matches");
            snprintf(line, sizeof line, "%s, %s", files, matches);
            bare_announce(line, false);
        }
    }
    if (R.job && !R.open_failed && !edreplace_finished(R.job) && !open_fill(false)) {
        R.open_failed = true;
        edreplace_cancel(R.job);   /* the set can be out of date: stop before a file with changes gets written */
        app_toast("The replace stopped because there isn't enough memory.");
    }
    if (R.kind == SH_RESULT && R.job && !R.reloaded && edreplace_finished(R.job)) {
        R.reloaded = true;   /* the open documents without changes that the job changed load again */
        for (int i = 0; i < R.njob; i++) {
            EdReplaceResult r = edreplace_result(R.job, i);
            if (r.outcome == ED_REPL_REPLACED && r.count > 0) ui_coder_reload(R.paths[i]);
        }
    }
}

void ui_coder_find_quit(void) {
    review_free();
    job_free();          /* cancels the job and joins its thread; a file in work is written to the end or not at all */
    edopenset_free(R.open);   /* after the job: the job reads the set */
    R.open = NULL;
    stop_search();
    free(K.rows);
    K.rows = NULL;
    K.cap = 0;
    R.kind = SH_NONE;
}
