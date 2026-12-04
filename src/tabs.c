/* tabs.c: a tab's location, history, listing, filter, sort and selection.
 *
 * Selection is a set of file identities (fs.h ids), so it survives re-sorting,
 * filtering and refreshes. Back and Forward restore the item that had focus
 * and the scroll position; Up selects the folder we came out of. */
#include "app.h"

#include <windows.h>
#include <stdlib.h>
#include <string.h>

static uint32_t next_uid = 1;

/* ---- selection set (open addressing; ids are never 0) --------------------------------- */

static uint64_t mixh(uint64_t x) { x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; return x; }

static void sel_grow(Sel *s) {
    int cap = s->cap ? s->cap * 2 : 256;
    uint64_t *k = calloc((size_t)cap, sizeof(uint64_t));
    if (!k) return;
    for (int i = 0; i < s->cap; i++) {
        uint64_t v = s->keys[i];
        if (!v) continue;
        int j = (int)(mixh(v) & (uint64_t)(cap - 1));
        while (k[j]) j = (j + 1) & (cap - 1);
        k[j] = v;
    }
    free(s->keys);
    s->keys = k;
    s->cap = cap;
}

static int sel_slot(const Sel *s, uint64_t id) {
    if (!s->cap) return -1;
    int j = (int)(mixh(id) & (uint64_t)(s->cap - 1));
    while (s->keys[j] && s->keys[j] != id) j = (j + 1) & (s->cap - 1);
    return j;
}

bool tab_selected(const Tab *t, uint64_t id) {
    int j = sel_slot(&t->sel, id);
    return j >= 0 && t->sel.keys[j] == id;
}

static void sel_remove_at(Sel *s, int j) {
    /* backward-shift deletion keeps probe chains intact */
    s->keys[j] = 0;
    s->count--;
    int i = (j + 1) & (s->cap - 1);
    while (s->keys[i]) {
        uint64_t v = s->keys[i];
        s->keys[i] = 0;
        int k = (int)(mixh(v) & (uint64_t)(s->cap - 1));
        while (s->keys[k]) k = (k + 1) & (s->cap - 1);
        s->keys[k] = v;
        i = (i + 1) & (s->cap - 1);
    }
}

void tab_select(Tab *t, uint64_t id, bool on) {
    if (!id) return;
    Sel *s = &t->sel;
    if (on) {
        if ((s->count + 1) * 2 > s->cap) sel_grow(s);
        int j = sel_slot(s, id);
        if (j < 0) return;
        if (!s->keys[j]) { s->keys[j] = id; s->count++; }
    } else {
        int j = sel_slot(s, id);
        if (j >= 0 && s->keys[j] == id) sel_remove_at(s, j);
    }
    t->sel_dirty = true;
}

void tab_select_none(Tab *t) {
    if (t->sel.cap) memset(t->sel.keys, 0, sizeof(uint64_t) * (size_t)t->sel.cap);
    t->sel.count = 0;
    t->sel_dirty = true;
}

void tab_select_all(Tab *t) {
    int n = tab_count(t);
    for (int i = 0; i < n; i++) tab_select(t, tab_at(t, i)->id, true);
}

void tab_select_range(Tab *t, int a, int b) {
    if (a > b) { int x = a; a = b; b = x; }
    int n = tab_count(t);
    for (int i = a < 0 ? 0 : a; i <= b && i < n; i++) tab_select(t, tab_at(t, i)->id, true);
}

/* ---- the view -------------------------------------------------------------------------- */

int tab_count(const Tab *t) { return t->view ? t->view_count : t->snap.count; }

const FsEntry *tab_at(Tab *t, int pos) {
    if (t->view) {
        if (pos < 0 || pos >= t->view_count) return NULL;
        pos = t->view[pos];
    }
    return fs_at(t->list, &t->snap, pos);
}

int tab_find(Tab *t, uint64_t id) {
    int n = tab_count(t);
    for (int i = 0; i < n; i++)
        if (tab_at(t, i)->id == id) return i;
    return -1;
}

static int find_name(Tab *t, const char *name) {
    int n = tab_count(t);
    for (int i = 0; i < n; i++)
        if (_stricmp(tab_at(t, i)->name, name) == 0) return i;
    return -1;
}

static void rebuild_view(Tab *t) {
    t->view_version = t->snap.version;
    strcpy(t->view_filter, t->filter);
    if (!t->filter[0]) {
        free(t->view);
        t->view = NULL;
        t->view_count = t->view_cap = 0;
        return;
    }
    if (!t->view || t->view_cap < t->snap.count) {
        int cap = t->snap.count + 1024;
        int *v = realloc(t->view, sizeof(int) * (size_t)cap);
        if (!v) return;
        t->view = v;
        t->view_cap = cap;
    }
    int fl = (int)strlen(t->filter), n = 0;
    for (int i = 0; i < t->snap.count; i++) {
        const FsEntry *e = fs_at(t->list, &t->snap, i);
        if (u8_contains_ci(e->name, e->name_len, t->filter, fl)) t->view[n++] = i;
    }
    t->view_count = n;
}

static void update_sel_stats(Tab *t) {
    t->sel_dirty = false;
    t->sel_bytes = 0;
    t->sel_files = t->sel_dirs = 0;
    if (!t->sel.count) return;
    int n = t->snap.count;
    for (int i = 0; i < n; i++) {
        const FsEntry *e = fs_at(t->list, &t->snap, i);
        if (!tab_selected(t, e->id)) continue;
        if (fs_is_dir(e)) t->sel_dirs++;
        else { t->sel_files++; t->sel_bytes += e->size; }
    }
}

/* ---- location ---------------------------------------------------------------------------- */

static void set_title(Tab *t) {
    if (t->kind == LOC_HOME) { strcpy(t->title, "Home"); t->path_u8[0] = 0; return; }
    if (t->kind == LOC_THISPC) { strcpy(t->title, "This PC"); t->path_u8[0] = 0; return; }
    u8_from_w(t->path_u8, sizeof t->path_u8, t->path, -1);
    if (path_is_root(t->path)) {
        Drive d[26];
        int n = shell_drives(d, 26);
        for (int i = 0; i < n; i++)
            if (_wcsicmp(d[i].root, t->path) == 0) { strcpy(t->title, d[i].label); return; }
    }
    u8_from_w(t->title, sizeof t->title, path_leaf(t->path), -1);
}

static void close_listing(Tab *t) {
    fs_release(t->list);
    fs_release(t->next);
    fs_watch_stop(t->watch);
    t->list = t->next = NULL;
    t->watch = NULL;
    memset(&t->snap, 0, sizeof t->snap);
    t->view_version = (uint64_t)-1;
}

static FsListing *open_listing(Tab *t) {
    FsOptions o = { .hidden = app.show_hidden, .sort = t->sort, .desc = t->desc, .wake = app_wake };
    return fs_open(t->path, &o);
}

/* Shows t->kind / t->path: a fresh listing, nothing selected. */
static void enter(Tab *t) {
    close_listing(t);
    tab_select_none(t);
    t->focus = 0;
    t->anchor = 0;
    t->filter[0] = 0;
    t->nav++;
    t->opened_at = now_ms();
    t->scroll_y = 0;
    if (t->kind == LOC_DIR) {
        t->list = open_listing(t);
        t->watch = fs_watch_start(t->path, app_wake);
    }
    set_title(t);
}

static void save_visit(Tab *t) {
    if (t->hist_count == 0) return;
    Visit *v = &t->hist[t->pos];
    v->scroll = t->scroll_y;
    v->focus[0] = 0;
    int p = t->focus ? tab_find(t, t->focus) : -1;
    if (p >= 0) strncpy(v->focus, tab_at(t, p)->name, sizeof v->focus - 1);
}

static void load_visit(Tab *t) {
    Visit *v = &t->hist[t->pos];
    t->kind = v->kind;
    free(t->path);
    t->path = v->path ? w_dup(v->path) : NULL;
    enter(t);
    strcpy(t->pending_focus, v->focus);
    t->pending_scroll = v->scroll;
}

Tab *tab_new(LocKind kind, const wchar_t *path) {
    Tab *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->uid = next_uid++;
    t->pending_scroll = -1;
    t->view_version = (uint64_t)-1;
    tab_go(t, kind, path, NULL);
    return t;
}

void tab_free(Tab *t) {
    if (!t) return;
    close_listing(t);
    for (int i = 0; i < t->hist_count; i++) free(t->hist[i].path);
    free(t->path);
    free(t->view);
    free(t->sel.keys);
    free(t);
}

void tab_go(Tab *t, LocKind kind, const wchar_t *path, const char *focus) {
    if (kind == LOC_DIR && !path) return;
    save_visit(t);
    /* drop forward history; keep at most 64 visits */
    for (int i = t->pos + 1; i < t->hist_count; i++) free(t->hist[i].path);
    if (t->hist_count) t->hist_count = t->pos + 1;
    if (t->hist_count == countof(t->hist)) {
        free(t->hist[0].path);
        memmove(t->hist, t->hist + 1, sizeof(Visit) * (countof(t->hist) - 1));
        t->hist_count--;
    }
    Visit *v = &t->hist[t->hist_count];
    memset(v, 0, sizeof *v);
    v->kind = kind;
    v->path = kind == LOC_DIR ? w_dup(path) : NULL;
    v->scroll = -1;
    if (focus) strncpy(v->focus, focus, sizeof v->focus - 1);
    t->pos = t->hist_count++;
    load_visit(t);
    t->pending_scroll = -1;
}

void tab_back(Tab *t) {
    if (t->pos <= 0) return;
    save_visit(t);
    t->pos--;
    load_visit(t);
}

void tab_forward(Tab *t) {
    if (t->pos + 1 >= t->hist_count) return;
    save_visit(t);
    t->pos++;
    load_visit(t);
}

void tab_up(Tab *t) {
    if (t->kind != LOC_DIR) {
        if (t->kind == LOC_THISPC) tab_go(t, LOC_HOME, NULL, NULL);
        return;
    }
    wchar_t parent[ADDR_MAX];
    char leaf[NAME_MAX_U8];
    u8_from_w(leaf, sizeof leaf, path_leaf(t->path), -1);
    if (path_parent(t->path, parent, countof(parent))) tab_go(t, LOC_DIR, parent, leaf);
    else tab_go(t, LOC_THISPC, NULL, NULL);
}

void tab_reload(Tab *t, bool keep_view) {
    if (t->kind != LOC_DIR) { shell_refresh_drives(); return; }
    if (!keep_view) {
        save_visit(t);
        load_visit(t);
        return;
    }
    /* A refresh in place: load beside the current listing and swap when it's
     * complete, so rows update without the view, focus or selection resetting. */
    fs_release(t->next);
    t->next = open_listing(t);
}

void tab_set_sort(Tab *t, FsSort sort, bool desc) {
    t->sort = sort;
    t->desc = desc;
    if (t->list) fs_sort(t->list, sort, desc);
    t->reveal = true;
}

void tab_entry_path(const Tab *t, const FsEntry *e, wchar_t *out, int cap) {
    wchar_t name[NAME_MAX_U8];
    w_from_u8(name, countof(name), e->name, e->name_len);
    if (!t->path || !path_join(out, cap, t->path, name)) out[0] = 0;
}

void tab_open(Tab *t, const FsEntry *e) {
    wchar_t p[ADDR_MAX];
    tab_entry_path(t, e, p, countof(p));
    if (!p[0]) return;
    if (fs_is_dir(e)) {
        tab_go(t, LOC_DIR, p, NULL);
        return;
    }
    wchar_t err[512];
    if (!addr_open(p, err, countof(err))) {
        char msg[600];
        u8_from_w(msg, sizeof msg, err, -1);
        app_toast("%s", msg);
    }
}

void tab_open_selection(Tab *t) {
    int p = t->focus ? tab_find(t, t->focus) : -1;
    if (p >= 0 && (tab_selected(t, t->focus) || t->sel.count == 0)) { tab_open(t, tab_at(t, p)); return; }
    for (int i = 0; i < tab_count(t); i++) {
        const FsEntry *e = tab_at(t, i);
        if (tab_selected(t, e->id)) { tab_open(t, e); return; }
    }
}

BareId tab_list_id(const Tab *t) { return BARE_IDI("files", t->uid * 4096u + (t->nav & 4095u)); }

/* ---- per frame ---------------------------------------------------------------------------- */

void tab_update(Tab *t) {
    if (t->kind != LOC_DIR) return;
    /* a background refresh finished: swap it in, keeping the view */
    if (t->next) {
        FsSnap ns = fs_snap(t->next);
        if (ns.status != FS_LOADING && (ns.sorted || ns.status != FS_READY)) {
            fs_release(t->list);
            t->list = t->next;
            t->next = NULL;
            t->view_version = (uint64_t)-1;   /* versions are per listing */
        }
    }
    /* changes in the folder: refresh after they settle (a burst of writes is one refresh) */
    if (fs_watch_changed(t->watch)) t->changed_at = now_ms();
    if (t->changed_at && now_ms() - t->changed_at > 250 && !t->next) {
        t->changed_at = 0;
        tab_reload(t, true);
    }
    if (t->changed_at) bare_wake_in(0.3f);

    t->snap = fs_snap(t->list);
    if (t->snap.version != t->view_version || strcmp(t->filter, t->view_filter) != 0) {
        rebuild_view(t);
        t->sel_dirty = true;
    }
    if (t->sel_dirty) update_sel_stats(t);

    if (t->pending_focus[0] && t->snap.count) {
        int p = find_name(t, t->pending_focus);
        if (p >= 0) {
            t->focus = tab_at(t, p)->id;
            t->anchor = p;
            tab_select(t, t->focus, true);
            t->pending_focus[0] = 0;
            if (t->pending_scroll < 0) t->reveal = true;
        } else if (t->snap.status != FS_LOADING) {
            t->pending_focus[0] = 0;
        }
    }
    if (t->pending_scroll >= 0 && t->snap.status != FS_LOADING && t->snap.sorted) {
        bare_scroll_to(tab_list_id(t), -1, t->pending_scroll, true);
        t->pending_scroll = -1;
    }
}
