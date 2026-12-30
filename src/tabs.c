/* tabs.c: a tab's location, history, listing, filter, search, sort and selection.
 *
 * Selection is a set of file identities (fs.h ids), so it survives re-sorting,
 * filtering and refreshes. Back and Forward restore the item that had focus
 * and the scroll position; Up selects the folder we came out of. */
#include "app.h"
#include "ui_commands.h"
#include "ui_openalways.h"
#include "ui_seeds.h"
#include "picker.h"
#include "arcview.h"
#include "remoteview.h"
#include "rpath.h"
#include "db.h"
#include "doccache.h"
#include "docsearch.h"
#include "goz.h"
#include "openwith.h"
#include "query.h"
#include "repos.h"
#include "sizes.h"
#include "tags.h"
#include "plat/plat.h"

#include <stdio.h>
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
    return fs_at(t->shown, &t->snap, pos);
}

int tab_find(Tab *t, uint64_t id) {
    int n = tab_count(t);
    for (int i = 0; i < n; i++) {
        const FsEntry *e = tab_at(t, i);   /* NULL: a refresh gave a shorter list, and the view is not made again yet */
        if (e && e->id == id) return i;
    }
    return -1;
}

static int find_name(Tab *t, const char *name) {
    int n = tab_count(t), other = -1;
    for (int i = 0; i < n; i++) {
        const char *s = tab_at(t, i)->name;
        if (strcmp(s, name) == 0) return i;             /* "readme" and "README" can be two files (Linux, remote) */
        if (other < 0 && _stricmp(s, name) == 0) other = i;
    }
    return other;
}

typedef struct WatchedPosition {
    int position;
    int64_t last_watched;
} WatchedPosition;

static int compare_watched(const void *left, const void *right) {
    const WatchedPosition *a = left, *b = right;
    if (a->last_watched != b->last_watched) return a->last_watched > b->last_watched ? -1 : 1;
    return a->position - b->position;
}

/* Sort by Size in a folder listing: fs.c sorts folders as 0 bytes, so the view puts them in order of their totals
 * (sizes.c). */
static bool by_folder_size(const Tab *t) {
    return t->sort == FS_SORT_SIZE && t->kind == LOC_DIR && t->shown && t->shown == t->list;
}

typedef struct SizedPosition {
    int position, order;
    bool has;
    uint64_t bytes;
    bool desc;
} SizedPosition;

static int compare_sized(const void *left, const void *right) {
    const SizedPosition *a = left, *b = right;
    if (a->has != b->has) return a->has ? -1 : 1;   /* folders without a total come last, either way */
    if (a->has && a->bytes != b->bytes) return (a->bytes < b->bytes) != a->desc ? -1 : 1;
    return a->order - b->order;
}

/* The folders at the start of the view (folders come first in every sort), in order of their totals. */
static void order_folders_by_size(Tab *t) {
    uint32_t vol = fs_volume(t->list);
    int folders = 0;
    while (folders < t->view_count && fs_is_dir(fs_at(t->shown, &t->snap, t->view[folders]))) folders++;
    if (folders < 2 || !vol) return;
    SizedPosition *s = malloc(sizeof *s * (size_t)folders);
    if (!s) return;
    for (int i = 0; i < folders; i++) {
        SizeInfo info = sizes_get(vol, fs_at(t->shown, &t->snap, t->view[i])->id);
        s[i] = (SizedPosition){ t->view[i], i, info.has_total, info.bytes, t->desc };
    }
    qsort(s, (size_t)folders, sizeof *s, compare_sized);
    for (int i = 0; i < folders; i++) t->view[i] = s[i].position;
    free(s);
}

/* ---- the photo facts (photo.h): Sort, Group by and the filter use all files of the listing ---- */

/* The key of an entry. False for an item that has no facts: a folder, a remote file, an item of an archive. */
static bool photo_key(const Tab *t, const FsEntry *e, PhotoKey *k, wchar_t *path) {
    if (fs_is_dir(e) || t->arc || t->remote || !t->shown || photo_kind_u8(e->name + e->ext) == PHOTO_NO) return false;
    path[0] = 0;
    uint32_t vol = !e->dir && t->list && t->shown == t->list ? fs_volume(t->list) : 0;
    if (vol && e->id) { *k = (PhotoKey){ vol, e->file, e->size, e->mtime }; return true; }
    tab_entry_path(t, e, path, ADDR_MAX);   /* the ID of a search result is the hash of its name */
    return path[0] && photo_key_path(path, e->size, e->mtime, k);
}

/* The facts from memory. ask: a file that is not read yet goes in the second queue of this tab. */
static bool photo_of(Tab *t, const FsEntry *e, bool ask, PhotoInfo *out) {
    wchar_t path[ADDR_MAX];
    PhotoKey k;
    bool wait;
    memset(out, 0, sizeof *out);
    if (!photo_key(t, e, &k, path)) return false;
    bool have = photo_see(&k, out, &wait);
    if (wait && ask && !photo_queued(&k)) {
        if (!path[0]) tab_entry_path(t, e, path, ADDR_MAX);
        if (path[0]) photo_bulk(t->uid, &k, path, e->attrs);
    }
    return have;
}

bool tab_photo(Tab *t, const FsEntry *e, bool drawn, PhotoInfo *out) {
    if (!drawn) return photo_of(t, e, false, out);
    wchar_t path[ADDR_MAX];
    PhotoKey k;
    bool wait;
    memset(out, 0, sizeof *out);
    if (!photo_key(t, e, &k, path)) return false;
    bool have = photo_see(&k, out, &wait);
    if (!wait) return have;
    if (!path[0]) tab_entry_path(t, e, path, ADDR_MAX);
    return path[0] ? photo_show(&k, path, e->attrs, out) : have;
}

static bool photo_sort(FsSort s) { return s == FS_SORT_RATING || s == FS_SORT_DIMS || s == FS_SORT_TAKEN; }

static bool uses_photos(const Tab *t) {
    if (t->mode == VIEW_TREE) return false;
    return photo_sort(tab_sort(t)) || t->group == GROUP_RATING || t->group == GROUP_TAKEN ||
           (t->qf_query && query_needs_stars(t->qf_query));
}

typedef struct PhotoPosition { int position, order; uint64_t value; bool desc; } PhotoPosition;

static int compare_photos(const void *left, const void *right) {
    const PhotoPosition *a = left, *b = right;
    if (!a->value != !b->value) return a->value ? -1 : 1;   /* files without a value come last, either way */
    if (a->value != b->value) return (a->value < b->value) != a->desc ? -1 : 1;
    return a->order - b->order;
}

/* The files after the folders (folders come first in every sort), in order of a photo column. fs.c sorted them by name. */
static void order_by_photo(Tab *t) {
    FsSort by = tab_sort(t);
    int first = 0, n = t->view_count;
    while (first < n && fs_is_dir(fs_at(t->shown, &t->snap, t->view[first]))) first++;
    if (n - first < 1) return;
    PhotoPosition *s = malloc(sizeof *s * (size_t)(n - first));
    if (!s) return;
    for (int i = first; i < n; i++) {
        PhotoInfo p;
        photo_of(t, fs_at(t->shown, &t->snap, t->view[i]), true, &p);
        uint64_t v = by == FS_SORT_RATING ? (uint64_t)p.stars : by == FS_SORT_DIMS ? (uint64_t)p.w * (uint64_t)p.h : p.taken;
        s[i - first] = (PhotoPosition){ t->view[i], i, v, tab_desc(t) };
    }
    qsort(s, (size_t)(n - first), sizeof *s, compare_photos);
    for (int i = first; i < n; i++) t->view[i] = s[i - first].position;
    free(s);
}

/* The folder filter (ui_tags.c): the entry passes the terms of qf. Its folder is given for tag: and label:. */
static bool quick_pass(Tab *t, const FsEntry *e) {
    wchar_t full[ADDR_MAX], name[NAME_MAX_U8];
    int nl = w_from_u8(name, countof(name), e->name, e->name_len);
    tab_entry_path(t, e, full, countof(full));
    int fl = (int)wcslen(full);
    QueryItem it = { name, nl, name, nl, e->attrs, fs_is_dir(e) ? 0 : e->size, e->mtime, full[0] ? full : NULL,
                     fl > nl ? fl - nl - 1 : 0, 0 };
    if (query_needs_stars(t->qf_query)) {   /* the UI thread does not wait for a read: a file without a value does not pass yet */
        PhotoInfo p;
        bool other = fs_is_dir(e) || photo_kind_u8(e->name + e->ext) == PHOTO_NO;   /* it can't have a rating */
        it.stars = other ? 0 : photo_of(t, e, true, &p) ? p.stars + 1 : QUERY_STARS_UNKNOWN;
    }
    return query_match(t->qf_query, &it, NULL);
}

static void parse_quick(Tab *t) {
    strcpy(t->view_qf, t->qf);
    query_free(t->qf_query);
    t->qf_query = NULL;
    t->qf_err[0] = 0;
    if (!t->qf[0]) return;
    Query *q = query_parse(t->qf, plat_time_now(), t->qf_err, sizeof t->qf_err);
    if (q && query_empty(q)) { query_free(q); q = NULL; }
    t->qf_query = q;
}

/* ---- Group by ---------------------------------------------------------------------------------------------- */

/* The order of the groups, as in Explorer. Date and size groups: the names Explorer uses. */
static const char *const name_groups[] = { "0 \xE2\x80\x93 9", "A \xE2\x80\x93 H", "I \xE2\x80\x93 P",
                                           "Q \xE2\x80\x93 Z", "Other" };
static const char *const date_groups[] = { "Today", "Yesterday", "Earlier this week", "Last week", "Earlier this month",
                                           "Last month", "Earlier this year", "A long time ago" };
static const char *const size_groups[] = { "Folders", "Empty (0 KB)", "Tiny (0 \xE2\x80\x93 16 KB)",
                                           "Small (16 KB \xE2\x80\x93 1 MB)", "Medium (1 \xE2\x80\x93 128 MB)",
                                           "Large (128 MB \xE2\x80\x93 1 GB)", "Huge (1 \xE2\x80\x93 4 GB)",
                                           "Gigantic (> 4 GB)" };

#define DAY_FT 864000000000ull   /* one day in file time units (100 ns) */

/* The start of each date group, as file times: today, yesterday, this week, last week, this month, last month,
 * this year. */
/* The local midnight, some days before another one. A day has 23 or 25 hours when the clock changes. */
static uint64_t days_before(uint64_t midnight, int days) {
    uint64_t noon = midnight - (uint64_t)days * DAY_FT + DAY_FT / 2, at;
    PlatDate d;
    if (plat_time_to_local(noon, &d)) {
        d = (PlatDate){ d.year, d.month, d.day, 0, 0, 0, 0, 0 };
        if (plat_time_from_local(&d, &at)) return at;
    }
    return midnight - (uint64_t)days * DAY_FT;
}

static void date_edges(uint64_t edge[7]) {
    memset(edge, 0, sizeof(uint64_t) * 7);
    PlatDate now;
    if (!plat_time_to_local(plat_time_now(), &now)) return;
    PlatDate d = { now.year, now.month, now.day, 0, 0, 0, 0, 0 };
    if (!plat_time_from_local(&d, &edge[0])) return;
    edge[1] = days_before(edge[0], 1);
    edge[2] = days_before(edge[0], now.weekday);
    edge[3] = days_before(edge[2], 7);
    d.day = 1;
    plat_time_from_local(&d, &edge[4]);
    PlatDate last = d;
    if (--last.month < 1) { last.month = 12; last.year--; }
    plat_time_from_local(&last, &edge[5]);
    d.month = 1;
    plat_time_from_local(&d, &edge[6]);
}

/* Rating: 1 to 5 for five stars to one star, then the files without a rating. Date taken: the newest month first, then the
 * files without a date. Folders are first. */
#define NO_MONTH 200000
static int photo_group_rank(Tab *t, const FsEntry *e) {
    if (fs_is_dir(e)) return 0;
    PhotoInfo p;
    photo_of(t, e, true, &p);
    if (t->group == GROUP_RATING) return p.stars ? 6 - p.stars : 6;
    PlatDate d;
    return p.taken && plat_time_to_local(p.taken, &d) ? NO_MONTH - (d.year * 12 + d.month) : NO_MONTH;
}

static void photo_group_label(GroupBy g, int rank, char *out, int cap) {
    static const char *const months[] = { "January", "February", "March", "April", "May", "June", "July", "August", "September",
                                          "October", "November", "December" };
    if (rank == 0) snprintf(out, (size_t)cap, "Folders");
    else if (g == GROUP_RATING && rank < 6) photo_stars_text(6 - rank, out, cap);
    else if (g == GROUP_RATING) snprintf(out, (size_t)cap, "No rating");
    else if (rank >= NO_MONTH) snprintf(out, (size_t)cap, "No date taken");
    else {
        int m = NO_MONTH - rank - 1;   /* year * 12 + month - 1 */
        snprintf(out, (size_t)cap, "%s %d", months[m % 12], m / 12);
    }
}

static int group_rank(GroupBy g, const FsEntry *e, const uint64_t edge[7]) {
    if (g == GROUP_NAME) {
        unsigned char c = (unsigned char)e->name[0];
        if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 32);
        return c >= '0' && c <= '9' ? 0 : c >= 'A' && c <= 'H' ? 1 : c >= 'I' && c <= 'P' ? 2 : c >= 'Q' && c <= 'Z' ? 3 : 4;
    }
    if (g == GROUP_DATE) {
        for (int i = 0; i < 7; i++)
            if (edge[i] && e->mtime >= edge[i]) return i;
        return 7;
    }
    if (g == GROUP_SIZE) {
        if (fs_is_dir(e)) return 0;
        uint64_t s = e->size;
        return s == 0 ? 1 : s < 16384 ? 2 : s < 1048576 ? 3 : s < 134217728ull ? 4 : s < 1073741824ull ? 5
             : s < 4294967296ull ? 6 : 7;
    }
    return fs_is_dir(e) ? 0 : 1;   /* GROUP_TYPE: folders, then the files by extension */
}

typedef struct GroupKey { int pos, rank, index; const char *ext; } GroupKey;

static int compare_group(const void *left, const void *right) {
    const GroupKey *a = left, *b = right;
    if (a->rank != b->rank) return a->rank < b->rank ? -1 : 1;
    if (a->ext || b->ext) {
        int c = _stricmp(a->ext ? a->ext : "", b->ext ? b->ext : "");
        if (c) return c;
    }
    return a->index < b->index ? -1 : a->index > b->index;   /* stable: the sort stays inside a group */
}

static const char *type_key(GroupBy g, const FsEntry *e) {
    return g == GROUP_TYPE && !fs_is_dir(e) ? (e->ext > 1 ? e->name + e->ext : "") : NULL;
}

/* The view in group order, and where each group starts. */
static void group_view(Tab *t) {
    t->group_count = 0;
    int n = t->view_count;
    if (t->group == GROUP_NONE || !t->view || n <= 0) return;
    GroupKey *k = malloc(sizeof *k * (size_t)n);
    if (!k) return;
    uint64_t edge[7];
    date_edges(edge);
    for (int i = 0; i < n; i++) {
        const FsEntry *e = fs_at(t->shown, &t->snap, t->view[i]);
        bool photo = t->group == GROUP_RATING || t->group == GROUP_TAKEN;
        k[i] = (GroupKey){ t->view[i], photo ? photo_group_rank(t, e) : group_rank(t->group, e, edge), i, type_key(t->group, e) };
    }
    qsort(k, (size_t)n, sizeof *k, compare_group);
    for (int i = 0; i < n; i++) {
        t->view[i] = k[i].pos;
        bool start = i == 0 || k[i].rank != k[i - 1].rank ||
                     ((k[i].ext || k[i - 1].ext) && _stricmp(k[i].ext ? k[i].ext : "", k[i - 1].ext ? k[i - 1].ext : ""));
        if (!start) continue;
        if (t->group_count == t->group_cap) {
            int cap = t->group_cap ? t->group_cap * 2 : 16;
            int *g = realloc(t->group_start, sizeof(int) * (size_t)cap);
            if (!g) break;
            t->group_start = g;
            t->group_cap = cap;
        }
        t->group_start[t->group_count++] = i;
    }
    free(k);
}

int tab_group_label(Tab *t, int g, char *out, int cap) {
    if (cap > 0) out[0] = 0;
    if (g < 0 || g >= t->group_count) return -1;
    int pos = t->group_start[g];
    const FsEntry *e = tab_at(t, pos);
    if (!e) return pos;
    if (t->group == GROUP_RATING || t->group == GROUP_TAKEN) {
        photo_group_label(t->group, photo_group_rank(t, e), out, cap);
        return pos;
    }
    uint64_t edge[7] = { 0 };
    if (t->group == GROUP_DATE) date_edges(edge);
    int r = group_rank(t->group, e, edge);
    const char *label = t->group == GROUP_NAME ? name_groups[r] : t->group == GROUP_DATE ? date_groups[r]
                      : t->group == GROUP_SIZE ? size_groups[r] : r == 0 ? "Folders" : "";   /* type: the UI names it */
    snprintf(out, (size_t)cap, "%s", label);
    return pos;
}

static void rebuild_view(Tab *t, uint64_t watch_revision) {
    t->view_version = t->snap.version;
    t->view_watch_revision = watch_revision;
    t->view_group = t->group;
    t->group_count = 0;
    strcpy(t->view_filter, t->filter);
    if (strcmp(t->qf, t->view_qf) != 0) parse_quick(t);
    bool quick = t->qf_query != NULL;
    if (quick) t->view_tags_revision = tags_revision();
    bool by_photo = photo_sort(tab_sort(t));
    if (uses_photos(t)) {
        t->view_photo_revision = photo_revision();
        t->view_photo_at = now_ms();
        photo_keep(t->uid);   /* before the files: a queue without an owner is empty */
    }
    bool by_size = by_folder_size(t);
    if (by_size) {
        t->view_sizes_revision = sizes_revision();
        t->view_sizes_at = now_ms();
    }
    /* search results are already the matches, and text inside files says nothing about names */
    bool filter_names = t->filter[0] && t->shown == t->list && !t->content;
    bool grouped = t->group != GROUP_NONE && !t->continue_watching && !t->last_watched;
    if (!picker_filtering() && !filter_names && !quick && !t->continue_watching && !t->last_watched && !by_size && !by_photo && !grouped) {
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
    WatchedPosition *order = t->last_watched && t->snap.count > 0
        ? malloc(sizeof *order * (size_t)t->snap.count) : NULL;
    int fl = (int)strlen(t->filter), n = 0;
    for (int i = 0; i < t->snap.count; i++) {
        const FsEntry *e = fs_at(t->shown, &t->snap, i);
        if (picker_filtering() && !picker_visible(e)) continue;
        if (filter_names && !u8_contains_ci(e->name, e->name_len, t->filter, fl)) continue;
        if (quick && !quick_pass(t, e)) continue;
        WatchInfo w = { 0 };
        WatchKey key;
        bool played = (t->continue_watching || order) && tab_watch_key(t, e, &key) &&
                      watch_find(&key, &w) && watch_has_progress(&w);
        if (t->continue_watching && (!played || w.completed)) continue;
        if (order) order[n] = (WatchedPosition){ i, played ? w.watched_at : 0 };
        t->view[n++] = i;
    }
    if (order) {
        qsort(order, (size_t)n, sizeof *order, compare_watched);
        for (int i = 0; i < n; i++) t->view[i] = order[i].position;
        free(order);
    }
    t->view_count = n;
    if (by_size && !order) order_folders_by_size(t);
    if (by_photo && !order) order_by_photo(t);
    if (grouped) group_view(t);
}

static void update_sel_stats(Tab *t) {
    t->sel_dirty = false;
    t->sel_bytes = 0;
    t->sel_files = t->sel_dirs = 0;
    if (!t->sel.count) return;
    int n = t->continue_watching ? tab_count(t) : t->snap.count;
    for (int i = 0; i < n; i++) {
        const FsEntry *e = t->continue_watching ? tab_at(t, i) : fs_at(t->shown, &t->snap, i);
        if (!tab_selected(t, e->id)) continue;
        if (fs_is_dir(e)) t->sel_dirs++;
        else { t->sel_files++; t->sel_bytes += e->size; }
    }
    /* items that went away (deleted, renamed, moved) leave the selection once the listing is complete */
    int present = t->sel_dirs + t->sel_files;
    if (present < t->sel.count && t->snap.status != FS_LOADING && t->snap.sorted) {
        uint64_t *keep = present ? malloc(sizeof(uint64_t) * (size_t)present) : NULL;
        if (present && !keep) return;
        int k = 0;
        for (int i = 0; i < n && k < present; i++) {
            const FsEntry *e = t->continue_watching ? tab_at(t, i) : fs_at(t->shown, &t->snap, i);
            if (tab_selected(t, e->id)) keep[k++] = e->id;
        }
        tab_select_none(t);
        for (int i = 0; i < k; i++) tab_select(t, keep[i], true);
        free(keep);
        t->sel_dirty = false;
    }
}

/* ---- location ---------------------------------------------------------------------------- */

static void set_title(Tab *t) {
    if (t->kind == LOC_HOME) { strcpy(t->title, "Home"); t->path_u8[0] = 0; return; }
    if (t->kind == LOC_THISPC) { strcpy(t->title, W_PC); t->path_u8[0] = 0; return; }
    u8_from_w(t->path_u8, sizeof t->path_u8, t->path, -1);
    if (rpath_is_remote(t->path) && path_is_root(t->path)) {   /* "sftp://me@host/": "me@host" */
        const char *s = strstr(t->path_u8, "://");
        snprintf(t->title, sizeof t->title, "%s", s ? s + 3 : t->path_u8);
        size_t n = strlen(t->title);
        if (n > 1 && t->title[n - 1] == '/') t->title[n - 1] = 0;
        return;
    }
    if (path_is_root(t->path)) {
        Drive d[DRIVES_MAX];
        int n = shell_drives(d, 26);
        for (int i = 0; i < n; i++)
            if (plat_path_cmp(d[i].root, t->path) == 0) { strcpy(t->title, d[i].label); return; }
    }
    u8_from_w(t->title, sizeof t->title, path_leaf(t->path), -1);
}

/* ---- search -------------------------------------------------------------------------------------- */

#define SEARCH_PAUSE_MS 120   /* typing pauses this long before a search starts (the filter shows at once) */
#define CONTENT_PAUSE_MS 300  /* ... and longer before reading every file below the folder */

/* Points the view at l. Between the folder and search results, identities differ: the selection goes. */
static void show(Tab *t, FsListing *l) {
    if (l == t->shown) return;
    bool was_folder = !t->shown || t->shown == t->list;
    if ((l == t->list) != was_folder) {
        tab_select_none(t);
        t->focus = 0;
        t->anchor = 0;
        bare_scroll_to(tab_list_id(t), -1, 0, true);
    }
    t->shown = l;
    t->snap = fs_snap(l);
    free(t->view);   /* positions in the old snapshot; rebuilt next frame */
    t->view = NULL;
    t->group_count = 0;
    t->view_count = t->view_cap = 0;
    t->view_version = (uint64_t)-1;
}

static void stop_search(Tab *t) {
    if (t->shown && t->shown != t->list) show(t, t->list);
    fs_release(t->search);
    fs_release(t->search_prev);
    t->search = t->search_prev = NULL;
    t->search_q[0] = t->search_err[0] = 0;
    t->search_sort = FS_SORT_RELEVANCE;
    t->search_desc = false;
    memset(&t->progress, 0, sizeof t->progress);
}

static uint64_t filetime_now(void) {
    return plat_time_now();
}

static FsListing *search_everywhere(Query *q, const FsOptions *o) {
    int n = search_root_count();
    const wchar_t **roots = malloc(sizeof *roots * (size_t)n);
    if (!roots) { query_free(q); return NULL; }
    for (int i = 0; i < n; i++) roots[i] = search_root_at(i);
    FsOptions options = *o;
    options.local_index = !search_index_paused();
    FsListing *listing = fs_search_roots(roots, n, q, &options);
    free(roots);
    return listing;
}

/* The folders of the kernel in the root of a Unix system: they hold no files of the user, and never end. */
static const wchar_t *const kernel_dirs[] = { L"/proc", L"/sys", L"/dev", L"/run" };

static FsListing *search_pc(Query *q, const FsOptions *o) {
    static Drive drives[DRIVES_MAX];
    const wchar_t *roots[DRIVES_MAX];
    int n = search_pc_drives(drives, DRIVES_MAX);
    for (int i = 0; i < n; i++) roots[i] = drives[i].root;
    FsOptions options = *o;
    options.goz = tabs_use_goz();
    return fs_search_roots_except(roots, n, kernel_dirs, PLAT_ROOT_LEN == 1 ? countof(kernel_dirs) : 0, q, &options);
}

/* Runs typed as a search, keeping whatever is on screen until the new results arrive. */
static void start_search(Tab *t) {
    strcpy(t->search_q, t->typed);
    t->search_content = t->content;
    /* the agreement to download online-only files covers one query in one folder only */
    if (t->content_cloud && (!t->content || strcmp(t->cloud_q, t->search_q))) t->content_cloud = false;
    t->search_err[0] = 0;
    Query *q = NULL;
    wchar_t rg[32768];
    const char *pattern = t->search_q;
    bool regex = false, can_run;
    if (t->content) {   /* the whole text is the pattern, "regex:" makes it a regular expression */
        if (!strncmp(pattern, "regex:", 6)) { pattern += 6; regex = true; }
        can_run = pattern[0] && fs_find_rg(rg, countof(rg));
        if (pattern[0] && !can_run)
            snprintf(t->search_err, sizeof t->search_err,
                     "Searching inside files needs ripgrep. Put rg" W_EXE " next to Conqueror or in a folder on PATH.");
        if (pattern[0] && can_run && t->kind != LOC_DIR) {
            can_run = false;
            snprintf(t->search_err, sizeof t->search_err,
                     "Open a folder to search inside its files.");
        }
        if (pattern[0] && can_run && t->remote) {
            can_run = false;
            snprintf(t->search_err, sizeof t->search_err,
                     "Searching inside files works only in folders on this PC. Search by name here.");
        }
    } else {
        q = t->search_q[0] ? query_parse(t->search_q, filetime_now(), t->search_err, sizeof t->search_err) : NULL;
        can_run = q && !query_empty(q);
        if (can_run && t->kind == LOC_HOME && !search_root_count()) {
            can_run = false;
            snprintf(t->search_err, sizeof t->search_err,
                     "Open a folder and choose Include in global search from its background menu. "
                     "To search all your drives, open " W_PC ".");
        }
        static Drive one;
        if (can_run && t->kind == LOC_THISPC && !search_pc_drives(&one, 1)) {
            can_run = false;
            snprintf(t->search_err, sizeof t->search_err, "No drive is ready to search.");
        }
    }
    if (!can_run) {
        query_free(q);
        char q8[256], err[200];
        strcpy(q8, t->search_q);
        strcpy(err, t->search_err);
        stop_search(t);
        strcpy(t->search_q, q8);   /* remembered, so the same text doesn't start again */
        strcpy(t->search_err, err);
        t->search_content = t->content;
        return;
    }
    FsListing *keep = t->shown && t->shown != t->list ? t->shown : NULL;   /* the results on screen */
    if (t->search != keep) fs_release(t->search);
    if (t->search_prev != keep) fs_release(t->search_prev);
    t->search_prev = keep;
    FsOptions o = { .hidden = app.show_hidden, .sort = t->search_sort, .desc = t->search_desc, .wake = app_wake,
                    .include_cloud = t->content && t->content_cloud, .documents = t->content && tabs_search_documents(),
                    .document_cache = tabs_keep_document_text(), .name_index = !t->content && search_drives_on() };
    if (t->kind == LOC_HOME) t->search = search_everywhere(q, &o);
    else if (t->kind == LOC_THISPC) t->search = search_pc(q, &o);
    else if (t->remote) {
        t->search = remoteview_search(t->path, q, &o);
        if (!t->search) snprintf(t->search_err, sizeof t->search_err, "Connect to the server to search it.");
    } else if (t->content) t->search = fs_content_search(t->path, pattern, regex, rg, &o);
    else if (tabs_use_goz()) t->search = fs_search_indexed(t->path, q, &o);
    else t->search = fs_search(t->path, q, &o);
}

/* Until the setting is changed, goz is used when its service is installed (for example by Conqueror's setup). The
 * service check is made once a run. */
bool tabs_use_goz(void) {
    static int installed = -1;
    if (db_has("search.use_goz")) return db_get_bool("search.use_goz", false);
    if (installed < 0) installed = goz_service_installed();
    return installed == 1;
}

static void restart_name_search(Tab *t) {
    if (t && t->kind != LOC_HOME && t->search && !t->content) {
        stop_search(t);
        start_search(t);
    }
}

void tabs_set_goz(bool on) {
    db_set_bool("search.use_goz", on);
    for (int i = 0; i < app.tab_count; i++) restart_name_search(app.tabs[i]);
    restart_name_search(app.pane2);
}

bool tabs_search_documents(void) { return db_get_bool("search.documents", true) && docsearch_available(); }
bool tabs_keep_document_text(void) { return db_get_bool("search.document_text", true); }

static void restart_content_search(Tab *t) {
    if (t && t->kind == LOC_DIR && t->search && t->content) {
        stop_search(t);
        start_search(t);
    }
}

void tabs_set_search_documents(bool on) {
    db_set_bool("search.documents", on);
    for (int i = 0; i < app.tab_count; i++) restart_content_search(app.tabs[i]);
    restart_content_search(app.pane2);
}

void tabs_set_keep_document_text(bool on) {
    db_set_bool("search.document_text", on);
    if (!on) doccache_clear();
}

static void refresh_global(Tab *t) {
    if (!t || t->kind != LOC_HOME || !t->filter[0]) return;
    stop_search(t);
    strcpy(t->typed, t->filter);
    start_search(t);
}

void tabs_refresh_global_search(void) {
    for (int i = 0; i < app.tab_count; i++) refresh_global(app.tabs[i]);
    refresh_global(app.pane2);
}

static void refresh_indexed_query(Tab *t) {
    if (t && t->kind == LOC_HOME && t->filter[0] && !strcmp(t->typed, t->filter) && !tab_search_pending(t)) start_search(t);
}

void tabs_catalog_updated(void) {
    for (int i = 0; i < app.tab_count; i++) refresh_indexed_query(app.tabs[i]);
    refresh_indexed_query(app.pane2);
}

static void search_update(Tab *t) {
    if (strcmp(t->filter, t->typed) != 0) {
        strcpy(t->typed, t->filter);
        t->typed_at = now_ms();
    }
    if (t->arc) return;   /* an archive: the box filters the folder shown, and doesn't search below it */
    if (strcmp(t->typed, t->search_q) == 0 && t->content == t->search_content) return;
    static Drive one;
    if (t->kind == LOC_THISPC && t->typed[0] && !shell_drives(&one, 1)) return;   /* at start: shell.c wakes us with the drives */
    if (!t->typed[0]) { stop_search(t); t->search_content = t->content; return; }   /* cleared: the folder at once */
    uint64_t waited = now_ms() - t->typed_at, pause = t->content ? CONTENT_PAUSE_MS : SEARCH_PAUSE_MS;
    if (waited < pause) bare_wake_in((float)(pause - waited) / 1000.0f + 0.01f);
    else start_search(t);
}

void tab_search_cloud(Tab *t) {
    if (!t || t->kind != LOC_DIR || !t->content || !t->search_q[0]) return;
    strcpy(t->cloud_q, t->search_q);
    t->content_cloud = true;
    stop_search(t);
    start_search(t);
}

void tab_set_content(Tab *t, bool on) {
    if (t->content == on) return;
    t->content = on;
    t->typed_at = now_ms() - CONTENT_PAUSE_MS;   /* a switch isn't typing: search again now */
    t->view_version = (uint64_t)-1;              /* the name filter comes or goes */
}

/* Which listing the view shows: the search once it has something to show, else the last one that did,
 * else the folder (filtered by the box while the search starts). */
static void choose_shown(Tab *t) {
    FsListing *shown = t->list;
    if (t->search) {
        FsSnap ss = fs_snap(t->search);
        if (ss.count > 0 || ss.status != FS_LOADING) shown = t->search;
        else if (t->search_prev) shown = t->search_prev;
    }
    FsListing *prev = t->search_prev;
    if (prev && shown != prev) t->search_prev = NULL;
    show(t, shown);
    if (prev && shown != prev) fs_release(prev);   /* after show(): it no longer reads it */
}

bool tab_searching(const Tab *t) { return t->shown && t->shown != t->list; }
bool tab_content_shown(const Tab *t) { return tab_searching(t) && fs_is_content(t->shown); }

/* Home and This PC list only the results of a search. */
bool tab_lists(const Tab *t) { return t->kind == LOC_DIR || t->filter[0] || tab_searching(t); }

bool tab_search_pending(const Tab *t) {
    if (!t->filter[0]) return false;
    if (strcmp(t->filter, t->search_q) != 0 || t->content != t->search_content) return true;
    return t->search && fs_snap(t->search).status == FS_LOADING;
}

FsSort tab_sort(const Tab *t) { return tab_searching(t) ? t->search_sort : t->sort; }
bool tab_desc(const Tab *t) { return tab_searching(t) ? t->search_desc : t->desc; }

static void close_listing(Tab *t) {
    stop_search(t);
    t->shown = NULL;
    t->typed[0] = 0;
    fs_release(t->list);
    fs_release(t->next);
    fs_watch_stop(t->watch);
    ui_sizes_watch(t, NULL);
    t->list = t->next = NULL;
    t->watch = NULL;
    t->changed_at = t->changed_first = 0;
    memset(&t->snap, 0, sizeof t->snap);
    free(t->view);   /* positions in the old list. Home and This PC make no new view, so it must not stay */
    t->view = NULL;
    t->view_count = t->view_cap = 0;
    t->group_count = 0;
    t->view_version = (uint64_t)-1;
}

static FsListing *open_listing(Tab *t) {
    FsOptions o = { .hidden = app.show_hidden, .sort = t->sort, .desc = t->desc, .wake = app_wake };
    if (t->remote) {   /* a remote folder: from the remote location's view */
        FsListing *l = remoteview_listing(t->path, &o);
        t->remote_gen = remoteview_touch(t->path);
        return l;
    }
    if (t->arc) {   /* a folder in an archive: from the archive's list */
        FsListing *l = arcview_listing(t->path, &o);
        t->arc_gen = arcview_touch(t->path);
        return l;
    }
    return fs_open(t->path, &o);
}

/* Shows t->kind / t->path: a fresh listing, nothing selected. */
static void enter(Tab *t) {
    t->asleep = false;
    close_listing(t);
    tab_select_none(t);
    t->focus = 0;
    t->anchor = 0;
    t->filter[0] = 0;
    t->qf[0] = 0;                   /* the folder filter is for one folder */
    t->qf_open = false;
    t->content_cloud = false;
    t->continue_watching = t->last_watched = false;
    t->tree_bypass = false;
    t->nav++;
    t->opened_at = now_ms();
    t->scroll_y = 0;
    /* Home and This PC are not an archive or a remote place: the values of the folder before must not stay, or
       Home shows the commands of an archive. */
    t->remote = t->arc = t->remote_home = false;
    if (t->kind == LOC_DIR) {
        views_apply(t);             /* before listing: the saved order is the one it loads in */
        history_add_w(HIST_LOCATION, t->path);
        wchar_t archive[PLAT_PATH_MAX * 4], inner[ADDR_MAX];
        t->remote = rpath_is_remote(t->path);
        t->arc = !t->remote && arcview_split(t->path, archive, countof(archive), inner, countof(inner));
        if (!t->arc && !t->remote) repos_visit(t->path);
        /* A location typed without a folder opens at its home folder (SFTP), unless Up or Back came to its root
           from inside it. */
        const Visit *before = t->pos > 0 ? &t->hist[t->pos - 1] : NULL;
        t->remote_home = t->remote && path_is_root(t->path) &&
                         !(before && before->path && rpath_root_len(before->path) == rpath_root_len(t->path) &&
                           wcsncmp(before->path, t->path, (size_t)rpath_root_len(t->path)) == 0);
        views_content_start(t);
        t->list = open_listing(t);
        if (!t->arc && !t->remote) {   /* an archive is checked for changes by arcview, a remote folder on Refresh */
            t->watch = fs_watch_start(t->path, app_wake);
            ui_sizes_watch(t, t->path);   /* folder sizes: the subtree, for the totals of its folders */
        }
    }
    set_title(t);
}

static void save_visit(Tab *t) {
    if (t->hist_count == 0 || t->asleep) return;     /* a tab that sleeps: its visit has the values of the last run */
    Visit *v = &t->hist[t->pos];
    /* A folder that still loads (or a drive that is away) did not get its place back yet: that place stays saved. */
    v->scroll = t->kind == LOC_DIR && t->pending_scroll >= 0 ? t->pending_scroll : t->scroll_y;
    v->focus[0] = 0;
    int p = t->focus ? tab_find(t, t->focus) : -1;
    if (p >= 0) strncpy(v->focus, tab_at(t, p)->name, sizeof v->focus - 1);
    else if (t->kind == LOC_DIR && t->pending_focus[0]) snprintf(v->focus, sizeof v->focus, "%s", t->pending_focus);
    /* the search, so coming Back shows its results again rather than the bare folder */
    snprintf(v->search, sizeof v->search, "%s", t->filter);
    v->content = t->content;
    v->search_sort = t->search_sort;
    v->search_desc = t->search_desc;
    v->continue_watching = t->continue_watching;
    v->last_watched = t->last_watched;
}

static void open_visit(Tab *t) {
    Visit *v = &t->hist[t->pos];
    t->kind = v->kind;
    free(t->path);
    t->path = v->path ? w_dup(v->path) : NULL;
    enter(t);
    t->continue_watching = v->continue_watching;
    t->last_watched = v->last_watched;
    strcpy(t->pending_focus, v->focus);
    t->pending_scroll = v->scroll;
    /* Only a folder searches inside files, and only a folder shows the Contents switch: elsewhere it must be off,
       or a name search on Home says "Open a folder to search inside its files". */
    if (t->kind != LOC_DIR) t->content = false;
    if (v->search[0]) {
        snprintf(t->filter, sizeof t->filter, "%s", v->search);
        t->content = v->content;
        t->search_sort = v->search_sort;
        t->search_desc = v->search_desc;
        strcpy(t->typed, t->filter);
        t->typed_at = now_ms() - CONTENT_PAUSE_MS;   /* not typing: search at once */
    }
}

static void load_visit(Tab *t) {
    /* A sidebar click or a history visit can navigate the folder underneath a workspace. */
    if (t == front_tab()) app_show_files();
    open_visit(t);
}

void tab_wake(Tab *t) {
    if (!t || !t->asleep) return;
    float w[COL_COUNT];
    memcpy(w, t->col_w, sizeof w);
    open_visit(t);
    memcpy(t->col_w, w, sizeof w);      /* the widths of the last run win over those of a saved view, as in tab_restore */
}

Tab *tab_new(LocKind kind, const wchar_t *path) {
    Tab *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->uid = next_uid++;
    memcpy(t->col_w, app.col_w, sizeof t->col_w);
    t->pending_scroll = -1;
    t->view_version = (uint64_t)-1;
    tab_go(t, kind, path, NULL);
    return t;
}

void tab_free(Tab *t) {
    if (!t) return;
    close_listing(t);
    query_free(t->qf_query);
    for (int i = 0; i < t->hist_count; i++) free(t->hist[i].path);
    free(t->path);
    free(t->view);
    free(t->group_start);
    free(t->sel.keys);
    free(t);
}

void tab_capture(Tab *t, TabState *out) {
    memset(out, 0, sizeof *out);
    if (!t || !t->hist_count) return;
    save_visit(t);                  /* the scroll, focus and search as they are now */
    out->hist = calloc((size_t)t->hist_count, sizeof *out->hist);
    if (!out->hist) return;
    for (int i = 0; i < t->hist_count; i++) {
        out->hist[i] = t->hist[i];
        out->hist[i].path = t->hist[i].path ? w_dup(t->hist[i].path) : NULL;
    }
    out->count = t->hist_count;
    out->pos = t->pos;
    out->sort = t->sort;
    out->desc = t->desc;
    out->mode = t->mode;
    memcpy(out->col_w, t->col_w, sizeof out->col_w);
}

void tabstate_free(TabState *s) {
    for (int i = 0; s->hist && i < s->count; i++) free(s->hist[i].path);
    free(s->hist);
    memset(s, 0, sizeof *s);
}

/* A tab that picks up where s left off: the same history, and the current visit's focus and scroll. A folder
 * that has gone shows its "not found" state, like any missing folder. */
static Tab *restore(const TabState *s, bool asleep) {
    if (!s || !s->hist || s->count <= 0) return NULL;
    Tab *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->uid = next_uid++;
    memcpy(t->col_w, app.col_w, sizeof t->col_w);
    t->pending_scroll = -1;
    t->view_version = (uint64_t)-1;
    int skip
 = s->count > countof(t->hist) ? s->count - countof(t->hist) : 0;   /* the newest 64 */
    for (int i = skip; i < s->count; i++) {
        Visit v = s->hist[i];
        if (v.kind == LOC_DIR && !v.path) continue;
        v.path = v.kind == LOC_DIR ? w_dup(v.path) : NULL;
        if (v.kind == LOC_DIR && !v.path) continue;
        if (i == s->pos) t->pos = t->hist_count;
        t->hist[t->hist_count++] = v;
    }
    if (!t->hist_count) { free(t); return NULL; }
    if (t->pos >= t->hist_count) t->pos = t->hist_count - 1;
    t->sort = s->sort;
    t->desc = s->desc;
    t->mode = s->mode;
    if (asleep) {                       /* what the tab bar shows */
        const Visit *v = &t->hist[t->pos];
        t->asleep = true;
        t->kind = v->kind;
        t->path = v->path ? w_dup(v->path) : NULL;
        if (t->kind == LOC_DIR) {
            wchar_t archive[PLAT_PATH_MAX * 4], inner[ADDR_MAX];
            t->remote = rpath_is_remote(t->path);
            t->arc = !t->remote && arcview_split(t->path, archive, countof(archive), inner, countof(inner));
        }
        set_title(t);
    } else open_visit(t);
    for (int c = 0; c < COL_COUNT; c++)
        if (s->col_w[c] >= 60 && s->col_w[c] <= 1200) t->col_w[c] = s->col_w[c];
    return t;
}

Tab *tab_restore(const TabState *s) { return restore(s, false); }
Tab *tab_restore_asleep(const TabState *s) { return restore(s, true); }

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
    t->soon[0] = 0;                 /* it was a name in the folder before */
    load_visit(t);
    t->pending_scroll = -1;
}

void tab_back(Tab *t) {
    if (t->pos <= 0) return;
    save_visit(t);
    t->pos--;
    t->soon[0] = 0;
    load_visit(t);
}

void tab_forward(Tab *t) {
    if (t->pos + 1 >= t->hist_count) return;
    save_visit(t);
    t->pos++;
    t->soon[0] = 0;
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
    if (t->asleep) return;              /* it reads its folder when it comes on the screen */
    if (t->kind != LOC_DIR && t->search_q[0]) { start_search(t); return; }
    if (t->kind != LOC_DIR) { shell_refresh_drives(); return; }
    if (t->remote) remoteview_refresh(t->path);   /* the location lists the folder again */
    if (!keep_view) {
        save_visit(t);
        load_visit(t);
        return;
    }
    /* A refresh in place: load beside the current listing and swap when it's
     * complete, so rows update without the view, focus or selection resetting. */
    if (t->search_q[0]) start_search(t);   /* searching: search again. The folder reloads too, for the box that clears */
    fs_release(t->next);
    t->next = open_listing(t);
}

void tab_set_sort(Tab *t, FsSort sort, bool desc) {
    tab_watch_sort(t, false);
    if (tab_searching(t)) {   /* an explicit order across all the results */
        t->search_sort = sort;
        t->search_desc = desc;
        fs_sort(t->search, sort, desc);
        if (t->search_prev) fs_sort(t->search_prev, sort, desc);
        t->reveal = true;
        return;
    }
    t->sort = sort;
    t->desc = desc;
    if (t->list) fs_sort(t->list, sort, desc);
    if (t->next) fs_sort(t->next, sort, desc);   /* a refresh that loads must not bring the old order back */
    t->reveal = true;
    views_changed(t);   /* a folder with its own view keeps the new order */
}

void tab_watch_filter(Tab *t, bool enabled) {
    if (t->continue_watching == enabled) return;
    t->continue_watching = enabled;
    t->view_version = (uint64_t)-1;
    t->reveal = true;
}

void tab_watch_sort(Tab *t, bool enabled) {
    if (t->last_watched == enabled) return;
    t->last_watched = enabled;
    t->view_version = (uint64_t)-1;
    t->reveal = true;
}

void tab_entry_path(const Tab *t, const FsEntry *e, wchar_t *out, int cap) {
    wchar_t name[NAME_MAX_U8], dir[ADDR_MAX], parent[ADDR_MAX];
    w_from_u8(name, countof(name), e->name, e->name_len);
    out[0] = 0;
    const wchar_t *base = t->path;
    if (e->dir && e->dir[0]) {   /* a search result: its folder below the search's, or (several roots) in full */
        w_from_u8(dir, countof(dir), e->dir, -1);
        bool absolute = plat_has_root(dir);
        if (absolute) base = dir;
        else if (!t->path || !path_join(parent, countof(parent), t->path, dir)) return;
        else base = parent;
    }
    if (!base) return;
    if (!path_join(out, cap, base, name)) out[0] = 0;
}

bool tab_watch_key(const Tab *t, const FsEntry *e, WatchKey *k) {
    if (!e || fs_is_dir(e) || !watch_is_video(e->name + e->ext, e->name_len - e->ext)) return false;
    tab_entry_path(t, e, k->path, WATCH_PATH);
    if (!k->path[0]) return false;
    k->size = e->size;
    k->mtime = e->mtime;
    /* a folder listing's IDs are file IDs on its volume; a search result's are name hashes */
    uint32_t vol = !e->dir && t->list && t->shown == t->list ? fs_volume(t->list) : 0;
    k->has_id = vol && e->id;
    k->volume = vol;
    k->file_id = k->has_id ? e->file : 0;
    return true;
}

void tab_select_soon(Tab *t, const char *name) {
    snprintf(t->soon, sizeof t->soon, "%s", name);
    t->soon_at = now_ms();
    bare_wake_in(0.3f);
}

void tab_reveal(Tab *t, const FsEntry *e) {
    wchar_t p[ADDR_MAX], parent[ADDR_MAX];
    char name[NAME_MAX_U8];
    tab_entry_path(t, e, p, countof(p));
    snprintf(name, sizeof name, "%s", e->name);   /* e goes with the search */
    if (p[0] && path_parent(p, parent, countof(parent))) tab_go(t, LOC_DIR, parent, name);
}

/* A shortcut (.lnk) to a folder opens the folder here, as in Explorer. A network target is not examined, because a
 * share that is offline stops the window: Windows opens it. */
bool tab_link_folder(const wchar_t *path, wchar_t *out, int cap) {
    const wchar_t *dot = wcsrchr(path, L'.');
    wchar_t raw[ADDR_MAX];
    if (!dot || _wcsicmp(dot, L".lnk") || !plat_shell_link_target(path, raw, countof(raw))) return false;
    if (!plat_env_expand(raw, out, cap) || path_is_unc(out)) return false;
    uint32_t a = plat_attrs(out);
    return a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY);
}

void tab_open(Tab *t, const FsEntry *e) {
    wchar_t p[ADDR_MAX];
    tab_entry_path(t, e, p, countof(p));
    if (!p[0]) return;
    if (fs_is_dir(e)) {
        tab_go(t, LOC_DIR, p, NULL);
        return;
    }
    if (picker_active()) { picker_activate(t, e); return; }
    if (t->remote) {   /* a remote file: downloaded to a temporary folder, then opened */
        ui_remote_open_entry(t, e);
        return;
    }
    if (t->arc) {   /* an entry in an archive: extracted to a temporary folder, then opened */
        ui_arc_open_entry(t, e);
        return;
    }
    if (arcview_is_archive_name(p)) {   /* an archive opens here, as a folder */
        tab_go(t, LOC_DIR, p, NULL);
        return;
    }
    wchar_t folder[ADDR_MAX];
    if (tab_link_folder(p, folder, countof(folder))) { tab_go(t, LOC_DIR, folder, NULL); return; }
    if (ui_seeds_is_packet(p)) { ui_cmd_on(UC_SEEDS_PLANT, t, (const wchar_t *[]){ p }, 1); return; }
    if (ui_openalways_start(p)) return;   /* the app of "Always open with" */
    /* Media plays in Conqueror's own player (the "player" setting: Conqueror Player, else VLC), whatever Windows'
       default app for the type is (owner request, 2026-12-17). A video resumes where its progress is kept; with no
       player, the default app opens it and Conqueror offers a player. */
    WatchKey k;
    if (tab_watch_key(t, e, &k) && openwith_ts_ok(p)) {
        ui_ops_play(t, e, true, PLAYER_PREFERRED);
        return;
    }
    ui_seeds_opens(p);
    /* A song plays from the start, with the player's visualiser. With no player, the default app opens it. */
    if (!fs_is_dir(e) && player_is_audio(p) && (player_available(PLAYER_MPV) || player_available(PLAYER_VLC)) &&
        player_play(p, 0, PLAYER_PREFERRED) == PLAYER_STARTED)
        return;
    wchar_t err[512];
    if (!addr_open(p, err, countof(err))) {
        char msg[600];
        u8_from_w(msg, sizeof msg, err, -1);
        app_toast("%s", msg);
    }
}

#define OPEN_MANY_MAX 15

/* Open all: the files open first. Then the folders and archives open, the first in this tab and the others in new tabs.
 * Only one video or song plays, because each player start replaces the one before. */
static void open_selected(Tab *t) {
    uint64_t ids[OPEN_MANY_MAX];
    wchar_t *folders[OPEN_MANY_MAX];
    int n = 0, nf = 0;
    bool played = false, skipped = false;
    for (int i = 0; i < tab_count(t); i++) {   /* the items that show: a filter can hide a part of the selection */
        const FsEntry *e = tab_at(t, i);
        if (!e || !tab_selected(t, e->id)) continue;
        if (n == OPEN_MANY_MAX) { app_toast("Select %d items or fewer to open them at the same time.", OPEN_MANY_MAX); return; }
        ids[n++] = e->id;
    }
    for (int k = 0; k < n; k++) {
        int at = tab_find(t, ids[k]);
        if (at < 0) continue;
        const FsEntry *e = tab_at(t, at);
        wchar_t p[ADDR_MAX], link[ADDR_MAX];
        tab_entry_path(t, e, p, countof(p));
        if (!p[0]) continue;
        bool local = !t->remote && !t->arc;
        const wchar_t *folder = fs_is_dir(e) || (local && arcview_is_archive_name(p)) ? p
                              : local && tab_link_folder(p, link, countof(link)) ? link : NULL;
        if (folder) { if ((folders[nf] = _wcsdup(folder)) != NULL) nf++; continue; }
        WatchKey key;
        if (player_is_audio(p) || tab_watch_key(t, e, &key)) {
            if (played) { skipped = true; continue; }
            played = true;
        }
        tab_open(t, e);
    }
    for (int k = 1; k < nf; k++) app_new_tab(LOC_DIR, folders[k], false);
    if (nf) tab_go(t, LOC_DIR, folders[0], NULL);
    for (int k = 0; k < nf; k++) free(folders[k]);
    if (skipped) app_toast("Only one video or song plays at a time.");
}

void tab_open_selection(Tab *t) {
    if (t->sel.count > 1 && !picker_active()) { open_selected(t); return; }   /* the picker accepts the selection itself */
    int p = t->focus ? tab_find(t, t->focus) : -1;
    if (p >= 0 && (tab_selected(t, t->focus) || t->sel.count == 0)) { tab_open(t, tab_at(t, p)); return; }
    for (int i = 0; i < tab_count(t); i++) {
        const FsEntry *e = tab_at(t, i);
        if (tab_selected(t, e->id)) { tab_open(t, e); return; }
    }
}

BareId tab_list_id(const Tab *t) { return BARE_IDI("files", t->uid * 4096u + (t->nav & 4095u)); }

/* ---- per frame ---------------------------------------------------------------------------- */

typedef struct Kept { uint64_t id; const char *name, *now; bool found; } Kept;   /* now: the name in the new listing */

static int kept_by_id(const void *a, const void *b) {
    uint64_t x = ((const Kept *)a)->id, y = ((const Kept *)b)->id;
    return (x > y) - (x < y);
}
static int kept_by_name(const void *a, const void *b) { return _stricmp(((const Kept *)a)->name, ((const Kept *)b)->name); }

/* A program that writes a file by a replace (a new file, then a rename over the old one) gives it a new file ID. A star
 * rating does this too. The selection and the focus go by ID, so they find the item again by its name in the new listing ns. */
static void keep_replaced(Tab *t, const FsSnap *ns, uint64_t *anchor) {
    if (!t->list || t->sel.count < 1) return;
    Kept *k = malloc(sizeof *k * (size_t)t->sel.count);
    if (!k) return;
    int nk = 0, lost = 0;
    bool moved = false;
    FsSnap os = fs_snap(t->list);
    for (int i = 0; i < os.count && nk < t->sel.count; i++) {
        const FsEntry *e = fs_at(t->list, &os, i);
        if (e && tab_selected(t, e->id)) k[nk++] = (Kept){ e->id, e->name, NULL, false };
    }
    qsort(k, (size_t)nk, sizeof *k, kept_by_id);
    for (int i = 0; i < ns->count && nk; i++) {
        const FsEntry *e = fs_at(t->next, ns, i);
        if (!e || !tab_selected(t, e->id)) continue;
        Kept key = { e->id, NULL, NULL, false }, *hit = bsearch(&key, k, (size_t)nk, sizeof *k, kept_by_id);
        if (hit) hit->found = true, hit->now = e->name, moved |= strcmp(hit->name, e->name) != 0;
    }
    /* The file ID goes to a different name of the same file when a hard link comes or goes. That is no rename: the selection must
     * not go to a name that the user did not select. */
    for (int side = 0; side < 2 && moved; side++) {
        const FsSnap *s = side ? ns : &os;
        for (int i = 0; i < s->count; i++) {
            const FsEntry *e = fs_at(side ? t->next : t->list, s, i);
            if (!e || e->file == e->id) continue;
            Kept key = { e->file, NULL, NULL, false }, *hit = bsearch(&key, k, (size_t)nk, sizeof *k, kept_by_id);
            if (!hit || !hit->found || !strcmp(hit->name, hit->now) || strcmp(e->name, side ? hit->name : hit->now)) continue;
            hit->found = false;
            tab_select(t, hit->id, false);
        }
    }
    for (int i = 0; i < nk; i++)
        if (!k[i].found) k[lost++] = k[i];
    qsort(k, (size_t)lost, sizeof *k, kept_by_name);
    for (int i = 0; i < ns->count && lost; i++) {
        const FsEntry *e = fs_at(t->next, ns, i);
        if (!e || tab_selected(t, e->id)) continue;
        Kept key = { 0, e->name, NULL, false }, *hit = bsearch(&key, k, (size_t)lost, sizeof *k, kept_by_name);
        if (!hit || hit->found) continue;
        hit->found = true;
        tab_select(t, hit->id, false);
        tab_select(t, e->id, true);
        if (t->focus == hit->id) t->focus = e->id;
        if (*anchor == hit->id) *anchor = e->id;
    }
    for (int i = 0; i < lost; i++)     /* its ID is now on another name: a key must not act on that one */
        if (k[i].now && !k[i].found && t->focus == k[i].id && !tab_selected(t, t->focus)) t->focus = 0;
    free(k);
}

void tab_update(Tab *t) {
    if (t->asleep) {
        if (t != front_tab() && t != app_other_pane()) return;
        tab_wake(t);
    }
    if (t->kind != LOC_DIR && !t->filter[0] && !t->search && !t->search_q[0]) return;   /* the places */
    /* The anchor of Shift ranges is a position. A sort, a filter or a refresh moves the items, so it follows its item. */
    const FsEntry *at = t->focus ? tab_at(t, t->anchor) : NULL;
    uint64_t anchor = at ? at->id : 0;
    search_update(t);
    /* a background refresh finished: swap it in, keeping the view */
    if (t->next) {
        FsSnap ns = fs_snap(t->next);
        if (ns.status != FS_LOADING && (ns.sorted || ns.status != FS_READY)) {
            keep_replaced(t, &ns, &anchor);
            if (t->shown == t->list) t->shown = t->next;
            fs_release(t->list);
            t->list = t->next;
            t->next = NULL;
            t->view_version = (uint64_t)-1;   /* versions are per listing */
        }
    }
    /* an archive: its list changed (listed, a password given, changed on disk or here) */
    if (t->arc && t->kind == LOC_DIR) {
        uint64_t gen = arcview_touch(t->path);
        if (gen != t->arc_gen) {
            fs_release(t->next);
            t->next = open_listing(t);
        }
    }
    /* a remote folder: its listing arrived, or its location connected, asked or failed */
    if (t->remote && t->kind == LOC_DIR) {
        uint64_t gen = remoteview_touch(t->path);
        if (gen != t->remote_gen) {
            fs_release(t->next);
            t->next = open_listing(t);
        }
        wchar_t home[ADDR_MAX];
        if (t->remote_home && remoteview_home(t->path, home, countof(home))) {
            t->remote_home = false;
            tab_go(t, LOC_DIR, home, NULL);
            return;
        }
    }
    /* changes in the folder: refresh after they settle (a burst of writes is one refresh) */
    if (fs_watch_changed(t->watch)) {
        t->changed_at = now_ms();
        if (!t->changed_first) t->changed_first = t->changed_at;
    }
    if (t->changed_at && !t->next) {
        /* Changes that do not stop get a refresh too. A folder that is slow to read waits longer for it. */
        double done = 0;
        fs_timing(t->list, NULL, &done);
        uint64_t longest = done > 500 ? (uint64_t)done * 4 : 2000;
        if (now_ms() - t->changed_at > 250 || now_ms() - t->changed_first > longest) {
            t->changed_at = t->changed_first = 0;
            t->next = open_listing(t);   /* the folder only: a running search isn't restarted for it */
        }
    }
    if (t->changed_at) bare_wake_in(0.3f);

    choose_shown(t);
    t->snap = fs_snap(t->shown);
    if (t->view_fit == VIEW_FIT_WAIT) views_content_update(t);
    if (tab_searching(t)) t->progress = fs_search_progress(t->shown);
    if (t->search && t->shown == t->search && t->progress.error[0] && !t->search_err[0])
        snprintf(t->search_err, sizeof t->search_err, "%s", t->progress.error);   /* rg refused the pattern */
    uint64_t revision = t->continue_watching || t->last_watched ? watch_revision() : 0;
    /* Sort by Size: new folder totals give a new order, at most each 500 ms. */
    bool sizes_moved = false;
    if (by_folder_size(t) && sizes_revision() != t->view_sizes_revision) {
        uint64_t since = now_ms() - t->view_sizes_at;
        if (since >= 500) sizes_moved = true;
        else bare_wake_in((float)(500 - since) / 1000.0f);
    }
    /* The same for the photo facts. Without its queue (the tab was not on the screen), the tab asks for its files again. */
    if (uses_photos(t)) {
        if (!photo_keep(t->uid)) sizes_moved = true;
        else if (photo_revision() != t->view_photo_revision) {
            uint64_t since = now_ms() - t->view_photo_at, gap = t->snap.count < 2000 ? 100 : 500;
            if (since >= gap) sizes_moved = true;
            else bare_wake_in((float)(gap - since) / 1000.0f);
        }
    }
    bool tags_moved = t->qf_query && tags_revision() != t->view_tags_revision;   /* tag: and label: */
    if (t->snap.version != t->view_version || strcmp(t->filter, t->view_filter) != 0 ||
        strcmp(t->qf, t->view_qf) != 0 || revision != t->view_watch_revision || sizes_moved || tags_moved ||
        t->group != t->view_group) {
        /* A new version has new positions: the view of the last frame can't tell where the row was. */
        int before = sizes_moved && t->focus && t->snap.version == t->view_version ? tab_find(t, t->focus) : -1;
        rebuild_view(t, revision);
        if (before >= 0) {
            /* Keep the focused row where it is on the screen: scroll by how far it moved in the list. */
            int after = tab_find(t, t->focus);
            float step = ui_files_row_step(t);
            if (after >= 0 && after != before && step > 0) {
                float y = t->scroll_y + (float)(after - before) * step;
                bare_scroll_to(tab_list_id(t), -1, y < 0 ? 0 : y, true);
            }
        }
        if (t->continue_watching || t->last_watched) {
            t->reveal = t->focus && tab_find(t, t->focus) >= 0;
        }
        if (anchor && t->focus) {
            at = tab_at(t, t->anchor);
            if (!at || at->id != anchor) {
                int p = tab_find(t, anchor);
                if (p < 0) p = tab_find(t, t->focus);
                t->anchor = p < 0 ? 0 : p;
            }
        }
        t->sel_dirty = true;
        /* Bare hit-tests against where things were drawn last frame: one more frame after the rows move, so a
         * press right after (with the pointer still) lands on the row now under it, not the one there before */
        bare_wake_in(0.03f);
    }
    if (t->sel_dirty) update_sel_stats(t);

    /* a new or renamed item: select it when the refresh lists it */
    if (t->soon[0]) {
        int p = find_name(t, t->soon);
        if (p >= 0) {
            tab_select_none(t);
            t->focus = tab_at(t, p)->id;
            t->anchor = p;
            tab_select(t, t->focus, true);
            t->reveal = true;
            t->soon[0] = 0;
        } else if (now_ms() - t->soon_at > 3000) {
            t->soon[0] = 0;
        } else {
            bare_wake_in(0.1f);
        }
    }
    /* a search coming back: its focus and scroll are in the results, not the folder shown meanwhile */
    bool waiting = t->filter[0] && !tab_searching(t) && !t->search_err[0];
    if (t->pending_focus[0] && t->snap.count && !waiting) {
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
    /* only on screen: a background tab's list isn't laid out, so the scroll would be lost (a restored session) */
    if (t->pending_scroll >= 0 && t->view_fit != VIEW_FIT_WAIT && t->snap.status != FS_LOADING && t->snap.sorted && !waiting && t == active_tab()) {

        bare_scroll_to(tab_list_id(t), -1, t->pending_scroll, true);
        t->pending_scroll = -1;
    }
}
