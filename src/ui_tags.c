/* ui_tags.c: tags, color labels, the folder filter and smart folders in the window (ui_tags.h,
 * docs/plans/m14-tags.md). */
#include "plat/plat_text.h"
#include "ui_tags.h"
#include "ui_commands.h"
#include "db.h"
#include "query.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- settings ---- */

static int column_on = -1, typing = -1;   /* -1: not read yet */

bool ui_tags_column_on(void) {
    if (column_on < 0) column_on = db_get_bool("tags.column", true);
    return column_on != 0;
}

void ui_tags_set_column(bool on) {
    column_on = on;
    db_set_bool("tags.column", on);
}

bool ui_tags_column_shown(void) { return ui_tags_column_on() && tags_count() > 0; }

bool ui_tags_typing_filters(void) {
    if (typing < 0) typing = db_get_bool("tags.typing_filters", false);
    return typing != 0;
}

void ui_tags_set_typing_filters(bool on) {
    typing = on;
    db_set_bool("tags.typing_filters", on);
}

/* ---- items ---- */

static bool key_of(Tab *t, const FsEntry *e, TagKey *k) {
    if (!t || !e || t->arc || t->remote) return false;
    tab_entry_path(t, e, k->path, TAGS_PATH);
    if (!k->path[0]) return false;
    /* a folder listing's IDs are file IDs on its volume; a search result's are name hashes */
    uint32_t vol = !e->dir && t->list && t->shown == t->list ? fs_volume(t->list) : 0;
    k->has_id = vol && e->id && fs_ids_stable(t->list);   /* else the path alone finds the row */
    k->volume = vol;
    k->file_id = k->has_id ? e->file : 0;
    return true;
}

bool ui_tags_of(Tab *t, const FsEntry *e, TagInfo *out) {
    if (!tags_count()) return false;
    TagKey k;
    return key_of(t, e, &k) && tags_find(&k, out);
}

BareColor ui_tags_color(int label) {
    static const BareColor colors[TAG_LABELS] = {
        { 0, 0, 0, 0 },
        { 232, 72, 85, 255 },    /* red */
        { 245, 146, 48, 255 },   /* orange */
        { 240, 198, 41, 255 },   /* yellow */
        { 76, 184, 96, 255 },    /* green */
        { 56, 132, 244, 255 },   /* blue */
        { 160, 98, 230, 255 },   /* purple */
        { 142, 142, 150, 255 },  /* gray */
    };
    return label > 0 && label < TAG_LABELS ? colors[label] : colors[0];
}

void ui_tags_dot(int label, float size) {
    if (label <= 0 || label >= TAG_LABELS) return;
    bare_box(.width = size, .height = size, .radius = size / 2, .color = ui_tags_color(label),
             .a11y = { .role = BARE_ROLE_TEXT, .label = tags_label_title(label) });
}

void ui_tags_cell(const char *tags, float width) {
    bare_row(.width = width, .height = 22, .gap = 4, .pad = { 0, 8, 0, 8 }, .align = BARE_CENTER, .clip = true,
             .a11y = { .role = BARE_ROLE_CELL, .label = tags && tags[0] ? tags : NULL }) {
        const char *p = tags ? tags : "";
        while (*p) {
            const char *end = strchr(p, ';');
            int n = end ? (int)(end - p) : (int)strlen(p);
            char one[TAG_NAME];
            snprintf(one, sizeof one, "%.*s", n < TAG_NAME - 1 ? n : TAG_NAME - 1, p);
            if (n >= TAG_NAME) {   /* not in the middle of a character */
                int cut = TAG_NAME - 1;
                while (cut > 0 && ((unsigned char)p[cut] & 0xC0) == 0x80) cut--;
                one[cut] = 0;
            }
            if (one[0])
                bare_stack(.height = 18, .pad = { 0, 7, 0, 7 }, .radius = 9, .align = BARE_CENTER, .color = L.accent_soft) {
                    bare_text(one, .font = app.font, .size = 11.5f, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
                }
            if (!end) break;
            p = end + 1;
        }
    }
}

/* ---- commands ---- */

static void search_now(Tab *t, const char *query) {
    tab_set_content(t, false);
    snprintf(t->filter, sizeof t->filter, "%s", query);
}

static bool run_on_items(int id, const char *arg, const wchar_t *const *paths, int n) {
    int label = 0;
    if (id == UC_LABEL) {
        label = tags_label_parse(arg);
        if (label < 0) { app_toast("Enter a color: red, orange, yellow, green, blue, purple, gray or none."); return false; }
    } else if (!arg || !arg[0]) {
        app_toast(id == UC_TAG ? "Enter the tags: :tag NAME, NAME" : "Enter the tags or all: :untag NAME");
        return false;
    }
    if (n <= 0) { app_toast("Select the items first."); return false; }
    int done = 0;
    for (int i = 0; i < n; i++) {
        TagKey k;
        if (!tags_identify(paths[i], &k)) continue;   /* an item in an archive or a remote folder */
        if (id == UC_TAG) tags_add(&k, arg);
        else if (id == UC_UNTAG) tags_remove(&k, arg);
        else tags_set_label(&k, label);
        done++;
    }
    if (!done) { app_toast("Tags work only on files and folders on this PC."); return false; }
    if (id == UC_TAG) app_toast(done == 1 ? "Added the tags to 1 item" : "Added the tags to %d items", done);
    else if (id == UC_UNTAG) app_toast(done == 1 ? "Removed the tags from 1 item" : "Removed the tags from %d items", done);
    else if (label && done == 1) app_toast("Gave 1 item the %s label", tags_label_name(label));
    else if (label) app_toast("Gave %d items the %s label", done, tags_label_name(label));
    else app_toast(done == 1 ? "Removed the label from 1 item" : "Removed the label from %d items", done);
    return true;
}

static uint32_t focus_tab;   /* the filter field of this tab takes the focus when it is drawn next */

bool ui_tags_run(int id, Tab *t, const char *const *argv, int argc, const wchar_t *const *paths, int n) {
    const char *arg = argc > 0 ? argv[0] : "";
    switch (id) {
    case UC_TAG: case UC_UNTAG: case UC_LABEL:
        return run_on_items(id, arg, paths, n);
    case UC_FILTER:
        if (!tab_lists(t)) { app_toast("Open a folder first."); return false; }
        if (arg[0]) snprintf(t->qf, sizeof t->qf, "%s", arg);
        t->qf_open = true;
        focus_tab = t->uid;
        return true;
    case UC_FILTER_CLEAR:
        t->qf[0] = 0;
        t->qf_open = false;
        return true;
    case UC_SMART_SAVE: {
        if (!arg[0]) { app_toast("Enter a name: :smart save NAME"); return false; }
        const char *query = t->filter[0] ? t->filter : t->qf;
        if (!query[0]) { app_toast("Enter a search first, then save it."); return false; }
        if (t->content) { app_toast("A search inside files can't be a smart folder. Search by name."); return false; }
        if (t->kind == LOC_DIR && (t->arc || t->remote)) { app_toast("Smart folders work only in folders on this PC."); return false; }
        if (t->kind != LOC_DIR && t->kind != LOC_HOME) { app_toast("Open a folder first."); return false; }
        const wchar_t *folder = t->kind == LOC_DIR ? t->path : L"";
        bool replaced = smart_find(arg) >= 0;
        if (!smart_save(arg, folder, query)) { app_toast("The name or the search is too long."); return false; }
        app_toast(replaced ? "Changed the smart folder \"%s\"" : "Added \"%s\" to the sidebar", arg);
        return true;
    }
    case UC_SMART_OPEN: {
        SmartFolder f;
        int i = smart_find(arg);
        if (i < 0 || !smart_get(i, &f)) { app_toast("There is no smart folder \"%s\".", arg); return false; }
        if (f.folder[0]) tab_go(t, LOC_DIR, f.folder, NULL);
        else tab_go(t, LOC_HOME, NULL, NULL);
        search_now(t, f.query);
        return true;
    }
    case UC_SMART_REMOVE:
        if (!smart_remove(arg)) { app_toast("There is no smart folder \"%s\".", arg); return false; }
        app_toast("Removed \"%s\" from the sidebar", arg);
        return true;
    default:
        return false;
    }
}

/* ---- the address bar ---- */

static char prompt_text[64];
static int prompt_frames;

void ui_tags_prompt(const char *text) {
    app_begin_edit();
    snprintf(app.addr, sizeof app.addr, "%s", text);
    snprintf(prompt_text, sizeof prompt_text, "%s", text);
    prompt_frames = 30;
}

/* The toolbar selects all the text when the field takes the focus: put the caret at the end after that. */
void ui_tags_tick(void) {
    if (prompt_frames <= 0) return;
    prompt_frames--;
    if (app.addr_focus_pending || bare_focused() != BARE_ID("address")) { bare_wake_in(0.02f); return; }
    if (!strcmp(app.addr, prompt_text)) bare_edit(BARE_ID("address"), BARE_EDIT_TEXT_END);
    prompt_frames = 0;
}

/* ---- the folder filter bar ---- */

static BareId field_id(void) { return BARE_IDI("tags_qf", ui_pane); }

bool ui_tags_field(BareId focused) {
    for (uint32_t p = 0; p < PANES_MAX; p++)
        if (focused && focused == BARE_IDI("tags_qf", p)) return true;
    return false;
}

void ui_tags_type(Tab *t, char c) {
    size_t n = strlen(t->qf);
    if (n + 1 < sizeof t->qf) { t->qf[n] = c; t->qf[n + 1] = 0; }
    t->qf_open = true;
    focus_tab = t->uid;
}

void ui_tags_filter_bar(Tab *t) {
    if (!t->qf_open && !t->qf[0]) return;
    BareId fid = field_id();
    static bool esc_was[PANES_MAX];
    bool esc = bare_key_down(BARE_KEY_ESCAPE), esc_hit = esc && !esc_was[ui_pane];
    esc_was[ui_pane] = esc;
    bool had = bare_focused() == fid;
    bool clear = false;
    bare_row(.id = BARE_IDI("tags_qf_bar", ui_pane), .width = BARE_GROW, .pad = { 6, 10, 4, 10 }, .gap = 8,
             .align = BARE_CENTER) {
        bare_row(.width = BARE_GROW, .height = 30, .radius = L.liquid ? 15.0f : 4.0f, .pad = { 0, 6, 0, 12 }, .gap = 8,
                 .align = BARE_CENTER, .clip = true, .color = L.field, .border = 1,
                 .border_color = had ? L.accent : t->qf_err[0] ? L.danger : L.field_border, .animate = L.fast) {
            ui_icon(IC_FILTER, 12, t->qf[0] ? L.accent : L.muted);
            BareBox plain = { .color = { 0, 0, 0, 0 }, .border = 0 };
            plain.pad.top = plain.pad.bottom = (26 - L.font * 1.3f) / 2;
            BareTextStyle ts = { .font = app.font, .size = L.font, .color = L.text };
            if (focus_tab == t->uid) {
                focus_tab = 0;
                bare_focus(fid);
                bare_edit(fid, BARE_EDIT_TEXT_END);
            }
            BareState s = bare_input(t->qf, sizeof t->qf, .id = fid, .style = &plain, .text_style = &ts,
                                     .placeholder = "Filter this folder: a name, tag:work, label:red, ext:pdf",
                                     .width = BARE_GROW, .caret = L.accent, .label = "Filter this folder");
            if (had && esc_hit) clear = true;
            /* Enter or Down: the keys go back to the list, at its first item. The Enter that ran ":filter" comes here too, in
             * the frame before the list has the filter: it would select a file that the filter then hides. */
            if (had && (s.submitted || bare_key_pressed(BARE_KEY_DOWN)) && tab_count(t) > 0) {
                bare_focus(0);
                tab_select_none(t);
                t->focus = tab_at(t, 0)->id;
                tab_select(t, t->focus, true);
                t->anchor = 0;
                t->reveal = true;
            }
            if (t->qf_err[0]) {
                bare_row(.max_width = 320, .clip = true) {
                    bare_text(t->qf_err, .font = app.font, .size = 11.5f, .color = L.danger, .nowrap = true,
                              .ellipsis = true);
                }
            } else if (t->qf_query) {
                char count[48];
                snprintf(count, sizeof count, "%d of %d", tab_count(t), t->snap.count);
                bare_text(count, .font = app.font, .size = 11.5f, .color = L.muted, .nowrap = true, .shadow = L.text_shadow);
            }
            bare_stack(.id = BARE_IDI("tags_qf_x", ui_pane), .width = 22, .height = 22, .radius = 11,
                       .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_BUTTON, .label = "Remove the filter", .keys = "Esc" },
                       .hover = { .color = L.hover }, .animate = L.fast) {
                if (bare_this().clicked) clear = true;
                ui_icon(IC_CLOSE, 9, L.muted);
            }
        }
    }
    if (clear) ui_cmd(UC_FILTER_CLEAR, t);
}

/* ---- column quick filters ---- */

bool ui_tags_column_filters(int col) { return col == COL_MODIFIED || col == COL_TYPE || col == COL_SIZE || col == COL_TAGS || col == COL_RATING; }

/* The key of a term: "date" for "date:today"; "kind" for folder: and file:. len 0: no key. */
static int term_key(const char *term, int n, char *key, int cap) {
    const char *colon = memchr(term, ':', (size_t)n);
    if (!colon || colon == term) { key[0] = 0; return 0; }
    int kl = (int)(colon - term);
    const char *k = term;
    if (kl == 6 && !_strnicmp(term, "folder", 6)) { k = "kind"; kl = 4; }
    else if (kl == 4 && !_strnicmp(term, "file", 4)) { k = "kind"; kl = 4; }
    else if (kl == 8 && !_strnicmp(term, "modified", 8)) { k = "date"; kl = 4; }
    else if (kl == 2 && !_strnicmp(term, "dm", 2)) { k = "date"; kl = 4; }
    else if (kl == 5 && !_strnicmp(term, "color", 5)) { k = "label"; kl = 5; }
    else if (kl == 4 && !_strnicmp(term, "tags", 4)) { k = "tag"; kl = 3; }
    else if (kl == 5 && !_strnicmp(term, "stars", 5)) { k = "rating"; kl = 6; }
    snprintf(key, (size_t)cap, "%.*s", kl, k);
    for (char *p = key; *p; p++) if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
    return kl;
}

/* The terms of a filter text: the start and the length of each (quotes kept). */
static int split_terms(const char *s, int *at, int *len, int max) {
    int n = 0, i = 0;
    while (s[i] && n < max) {
        while (s[i] == ' ' || s[i] == '\t') i++;
        if (!s[i]) break;
        int start = i;
        bool q = false;
        while (s[i] && (q || (s[i] != ' ' && s[i] != '\t'))) { if (s[i] == '"') q = !q; i++; }
        at[n] = start;
        len[n] = i - start;
        n++;
    }
    return n;
}

bool ui_tags_filter_has(const Tab *t, const char *term) {
    int at[32], len[32], tl = (int)strlen(term);
    int n = split_terms(t->qf, at, len, 32);
    for (int i = 0; i < n; i++)
        if (len[i] == tl && !_strnicmp(t->qf + at[i], term, (size_t)tl)) return true;
    return false;
}

static const char *column_key(int col) {
    return col == COL_MODIFIED ? "date" : col == COL_TYPE ? "ext" : col == COL_SIZE ? "size" : col == COL_TAGS ? "tag" : col == COL_RATING ? "rating" : "";
}

bool ui_tags_column_active(const Tab *t, int col) {
    if (!t->qf[0] || !ui_tags_column_filters(col)) return false;
    int at[32], len[32];
    int n = split_terms(t->qf, at, len, 32);
    for (int i = 0; i < n; i++) {
        char key[16];
        if (!term_key(t->qf + at[i], len[i], key, sizeof key)) continue;
        if (!strcmp(key, column_key(col)) || (col == COL_TYPE && !strcmp(key, "kind")) ||
            (col == COL_TAGS && !strcmp(key, "label")) || (col == COL_RATING && !strcmp(key, "stars")))
            return true;
    }
    return false;
}

void ui_tags_filter_toggle(Tab *t, const char *term) {
    char key[16], out[256] = "";
    term_key(term, (int)strlen(term), key, sizeof key);
    int at[32], len[32], o = 0;
    int n = split_terms(t->qf, at, len, 32);
    bool was = false;
    for (int i = 0; i < n; i++) {
        char k2[16];
        const char *s = t->qf + at[i];
        if (len[i] == (int)strlen(term) && !_strnicmp(s, term, (size_t)len[i])) { was = true; continue; }
        if (key[0] && term_key(s, len[i], k2, sizeof k2) && !strcmp(k2, key)) continue;   /* the same key: replaced */
        o += snprintf(out + o, sizeof out - (size_t)o, "%s%.*s", o ? " " : "", len[i], s);
        if (o >= (int)sizeof out) return;
    }
    if (!was) o += snprintf(out + o, sizeof out - (size_t)o, "%s%s", o ? " " : "", term);
    if (o >= (int)sizeof out) return;
    if (!out[0]) { ui_cmd(UC_FILTER_CLEAR, t); return; }
    /* the text as it is: as one argument, two terms would get quotes and become one phrase */
    if (ui_cmd(UC_FILTER, t)) snprintf(t->qf, sizeof t->qf, "%s", out);
    focus_tab = 0;   /* a menu choice: the keys stay with the list */
}

static int add_choice(UiTagChoice *out, int n, int max, const char *label, const char *term, int color) {
    if (n >= max) return n;
    snprintf(out[n].label, sizeof out[n].label, "%s", label);
    snprintf(out[n].term, sizeof out[n].term, "%s", term);
    out[n].label_color = color;
    return n + 1;
}

typedef struct ExtCount { char ext[16]; int count; } ExtCount;

static int by_count(const void *a, const void *b) {
    const ExtCount *x = a, *y = b;
    return x->count != y->count ? y->count - x->count : _stricmp(x->ext, y->ext);
}

int ui_tags_column_choices(Tab *t, int col, UiTagChoice *out, int max) {
    int n = 0;
    if (col == COL_MODIFIED) {
        n = add_choice(out, n, max, "Today", "date:today", 0);
        n = add_choice(out, n, max, "Yesterday", "date:yesterday", 0);
        n = add_choice(out, n, max, "Last 7 days", "date:week", 0);
        n = add_choice(out, n, max, "Last 30 days", "date:month", 0);
        n = add_choice(out, n, max, "Last year", "date:year", 0);
        n = add_choice(out, n, max, "Earlier", "date:<year", 0);
    } else if (col == COL_SIZE) {
        n = add_choice(out, n, max, "Empty (0 KB)", "size:empty", 0);
        n = add_choice(out, n, max, "Tiny (up to 16 KB)", "size:tiny", 0);
        n = add_choice(out, n, max, "Small (16 KB to 1 MB)", "size:small", 0);
        n = add_choice(out, n, max, "Medium (1 to 128 MB)", "size:medium", 0);
        n = add_choice(out, n, max, "Large (128 MB to 1 GB)", "size:large", 0);
        n = add_choice(out, n, max, "Huge (more than 1 GB)", "size:huge", 0);
    } else if (col == COL_TYPE) {
        n = add_choice(out, n, max, "Folders", "folder:", 0);
        n = add_choice(out, n, max, "Files", "file:", 0);
        /* the most frequent extensions of what the tab shows before the filter */
        ExtCount ext[64];
        int ne = 0, total = t->snap.count < 20000 ? t->snap.count : 20000;
        for (int i = 0; i < total; i++) {
            const FsEntry *e = fs_at(t->shown, &t->snap, i);
            if (!e || fs_is_dir(e) || e->ext >= e->name_len || e->name_len - e->ext >= 16) continue;
            char x[16];
            snprintf(x, sizeof x, "%.*s", e->name_len - e->ext, e->name + e->ext);
            if (strpbrk(x, " \t,;\"")) continue;   /* "v1.2 final": ext: can't name it */
            for (char *p = x; *p; p++) if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
            int j = 0;
            while (j < ne && strcmp(ext[j].ext, x)) j++;
            if (j < ne) ext[j].count++;
            else if (ne < 64) { snprintf(ext[ne].ext, sizeof ext[ne].ext, "%s", x); ext[ne++].count = 1; }
        }
        qsort(ext, (size_t)ne, sizeof *ext, by_count);
        for (int i = 0; i < ne && i < 10; i++) {
            char label[72], term[96];
            snprintf(label, sizeof label, ".%s files (%d)", ext[i].ext, ext[i].count);
            snprintf(term, sizeof term, "ext:%s", ext[i].ext);
            n = add_choice(out, n, max, label, term, 0);
        }
    } else if (col == COL_RATING) {
        n = add_choice(out, n, max, "5 stars", "rating:5", 0);
        n = add_choice(out, n, max, "4 stars or more", "rating:>=4", 0);
        n = add_choice(out, n, max, "3 stars or more", "rating:>=3", 0);
        n = add_choice(out, n, max, "2 stars or more", "rating:>=2", 0);
        n = add_choice(out, n, max, "Any rating", "rating:>=1", 0);
        n = add_choice(out, n, max, "No rating", "rating:none", 0);
    } else if (col == COL_TAGS) {
        n = add_choice(out, n, max, "Any label", "label:", 0);
        for (int l = 1; l < TAG_LABELS; l++) {
            char term[32];
            snprintf(term, sizeof term, "label:%s", tags_label_name(l));
            n = add_choice(out, n, max, tags_label_title(l), term, l);
        }
        n = add_choice(out, n, max, "Any tag", "tag:", 0);
        char names[12][TAG_NAME];
        int counts[12];
        int nt = tags_all(names, counts, 12);
        for (int i = 0; i < nt; i++) {
            char term[96];
            snprintf(term, sizeof term, strchr(names[i], ' ') ? "tag:\"%s\"" : "tag:%s", names[i]);
            n = add_choice(out, n, max, names[i], term, 0);
        }
    }
    return n;
}

/* ---- smart folders in the sidebar ---- */

void ui_tags_side(void) {
    Tab *t = active_tab();
    int n = smart_count(), go = -1;
    for (int i = 0; i < n; i++) {
        SmartFolder f;
        if (!smart_get(i, &f)) continue;
        bool here = t && !strcmp(t->filter, f.query) &&
                    (f.folder[0] ? t->kind == LOC_DIR && t->path && !plat_path_cmp(t->path, f.folder) : t->kind == LOC_HOME);
        bare_row(.id = BARE_IDI("side_smart", (uint32_t)i), .width = BARE_GROW, .height = L.side_row_h,
                 .pad = { 0, 10, 0, 12 }, .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? L.r_control : 4,
                 .color = here ? L.accent_soft : BARE_CLEAR, .hover = { .color = L.hover }, .focusable = true,
                 .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = f.name, .selected = here, .help = f.query },
                 .animate = L.fast) {
            BareState s = bare_this();
            if (s.clicked) go = i;
            if (s.right_clicked) ui_ctx_smart(f.name);
            ui_icon(IC_SEARCH, 14, here && L.liquid ? L.text : L.muted);
            bare_row(.width = BARE_GROW, .clip = true) {
                bare_text(f.name, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .ellipsis = true,
                          .weight = here && L.liquid ? BARE_SEMIBOLD : BARE_REGULAR, .shadow = L.text_shadow);
            }
        }
    }
    if (go >= 0 && t) {
        SmartFolder f;
        if (smart_get(go, &f)) {
            app_end_edit();
            const char *one[1] = { f.name };
            ui_cmd_run(UC_SMART_OPEN, t, one, 1, NULL, 0);
        }
    }
}
