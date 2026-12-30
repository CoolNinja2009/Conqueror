/* tags.c: tags, color labels and smart folders (tags.h). The rows are in memory, found by the volume and file ID
 * or by the path through two small hash maps. The maps are made again when a row is added, removed or moved.
 * Each change writes the whole row on the writer thread of the database. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "tags.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_fsinfo.h"

typedef struct Row {
    int64_t id;
    uint32_t volume;
    uint64_t file_id;
    bool has_id;
    wchar_t *norm;              /* the full path in lower case ("" when a different item has the path now) */
    int label;
    char *tags;                 /* "Work;Urgent" */
    wchar_t *lower;             /* "work;urgent" */
    uint64_t kept_ms;           /* memory only: the time of the last look at the saved path (keeps_path), 0: none */
} Row;

static struct {
    PlatLock lock;
    Row *rows;
    int count, cap;
    int *by_id, *by_path;       /* open addressing, -1 empty; size map_cap */
    int map_cap;
    int64_t next_id;
    uint64_t revision;
    SmartFolder *smart;
    int smart_count, smart_cap;
    uint64_t smart_revision;
} T = { .lock = PLAT_LOCK_INIT };

/* ---- labels ---- */

static const char *const label_names[TAG_LABELS] = { "none", "red", "orange", "yellow", "green", "blue", "purple", "gray" };
static const char *const label_titles[TAG_LABELS] = { "None", "Red", "Orange", "Yellow", "Green", "Blue", "Purple", "Gray" };

const char *tags_label_name(int label) { return label >= 0 && label < TAG_LABELS ? label_names[label] : "none"; }
const char *tags_label_title(int label) { return label >= 0 && label < TAG_LABELS ? label_titles[label] : "None"; }

int tags_label_parse(const char *name) {
    if (!name) return -1;
    for (int i = 0; i < TAG_LABELS; i++)
        if (!_stricmp(name, label_names[i])) return i;
    if (!_stricmp(name, "grey")) return TAG_LABEL_GRAY;
    return -1;
}

/* ---- keys ---- */

bool tags_identify(const wchar_t *path, TagKey *k) {
    memset(k, 0, sizeof *k);
    if (wcslen(path) >= TAGS_PATH) return false;
    wcscpy(k->path, path);
    wchar_t api[TAGS_PATH + 16];
    path_for_api(api, (int)(sizeof api / sizeof *api), path);
    PlatFile *h = plat_file_open(api, PLAT_OPEN_ATTRS | PLAT_SHARE_ALL | PLAT_OPEN_DIR);
    if (!h) return false;
    PlatFileIndex fi;
    bool ok = plat_file_index(h, &fi), stable = ok && plat_file_ids_stable(h);
    plat_file_close(h);
    if (!ok) return false;
    k->volume = fi.volume;
    k->file_id = fi.index;
    k->has_id = stable && k->file_id != 0;   /* else the path alone finds the row */
    return true;
}

/* The path as a lookup key: backslashes, no trailing one, lower case. Returns the length, or -1 if too long. */
static int norm_path(const wchar_t *dir, int dir_len, const wchar_t *name, int name_len, wchar_t *out) {
    int n = 0;
    for (int i = 0; i < dir_len; i++) {
        if (n >= TAGS_PATH - 1) return -1;
        out[n++] = dir[i] == L'/' ? PLAT_SEP : dir[i];
    }
    if (name && name_len > 0) {
        if (n > 0 && out[n - 1] != PLAT_SEP) {
            if (n >= TAGS_PATH - 1) return -1;
            out[n++] = PLAT_SEP;
        }
        for (int i = 0; i < name_len; i++) {
            if (n >= TAGS_PATH - 1) return -1;
            out[n++] = name[i];
        }
    }
    while (n > PLAT_ROOT_LEN && out[n - 1] == PLAT_SEP) n--;
    out[n] = 0;
    if (n > 0) plat_path_fold(out, n);
    return n;
}

static uint64_t hash_w(const wchar_t *s) {
    uint64_t h = 1469598103934665603ull;
    for (; *s; s++) h = (h ^ (uint16_t)*s) * 1099511628211ull;
    return h;
}

static uint64_t hash_id(uint32_t v, uint64_t id) { return (id ^ ((uint64_t)v << 32 | v)) * 0x9E3779B97F4A7C15ull; }

/* ---- the maps ---- */

static void map_put(int *map, uint64_t h, int i) {
    int m = T.map_cap - 1;
    for (int at = (int)(h & (uint64_t)m);; at = (at + 1) & m)
        if (map[at] < 0) { map[at] = i; return; }
}

static void rebuild(void) {
    int cap = 64;
    while (cap < T.count * 2 + 2) cap *= 2;
    if (cap != T.map_cap) {
        int *a = realloc(T.by_id, sizeof(int) * (size_t)cap);
        if (a) T.by_id = a;
        int *b = a ? realloc(T.by_path, sizeof(int) * (size_t)cap) : NULL;
        if (!a || !b) { T.map_cap = 0; return; }
        T.by_path = b;
        T.map_cap = cap;
    }
    memset(T.by_id, 0xff, sizeof(int) * (size_t)cap);
    memset(T.by_path, 0xff, sizeof(int) * (size_t)cap);
    for (int i = 0; i < T.count; i++) {
        if (T.rows[i].has_id) map_put(T.by_id, hash_id(T.rows[i].volume, T.rows[i].file_id), i);
        if (T.rows[i].norm[0]) map_put(T.by_path, hash_w(T.rows[i].norm), i);
    }
}

static int lookup_id(uint32_t v, uint64_t id) {
    if (!T.map_cap) return -1;
    int m = T.map_cap - 1;
    for (int at = (int)(hash_id(v, id) & (uint64_t)m); T.by_id[at] >= 0; at = (at + 1) & m) {
        const Row *r = &T.rows[T.by_id[at]];
        if (r->has_id && r->volume == v && r->file_id == id) return T.by_id[at];
    }
    return -1;
}

static int lookup_path(const wchar_t *norm) {
    if (!T.map_cap || !norm[0]) return -1;
    int m = T.map_cap - 1;
    for (int at = (int)(hash_w(norm) & (uint64_t)m); T.by_path[at] >= 0; at = (at + 1) & m)
        if (!wcscmp(T.rows[T.by_path[at]].norm, norm)) return T.by_path[at];
    return -1;
}

/* ---- tag lists ---- */

/* The next tag of a list (',' or ';' between them), trimmed. Returns its start and sets *n, or NULL at the end. */
static const char *next_name(const char **p, int *n) {
    const char *s = *p;
    while (*s) {
        while (*s == ' ' || *s == ',' || *s == ';' || *s == '\t') s++;
        if (!*s) break;
        const char *start = s;
        while (*s && *s != ',' && *s != ';') s++;
        const char *end = s;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
        *p = s;
        *n = (int)(end - start);
        if (*n > 0) return start;
    }
    *p = s;
    return NULL;
}

/* The length of a tag that has space in TAG_NAME: a long one does not end in the middle of a character. */
static int name_fit(const char *s, int n) {
    if (n < TAG_NAME) return n;
    n = TAG_NAME - 1;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    return n;
}

static bool same_ci(const char *a, int an, const char *b, int bn) {
    wchar_t wa[TAG_NAME], wb[TAG_NAME];
    int la = w_from_u8(wa, TAG_NAME, a, an), lb = w_from_u8(wb, TAG_NAME, b, bn);
    if (la != lb) return false;
    if (la > 0) { plat_lower(wa, la); plat_lower(wb, lb); }
    return wmemcmp(wa, wb, (size_t)la) == 0;
}

bool tags_has(const char *tags, const char *tag) {
    if (!tags || !tag) return false;
    int tn = (int)strlen(tag), n;
    const char *p = tags, *s;
    while ((s = next_name(&p, &n)) != NULL)
        if (same_ci(s, n, tag, tn)) return true;
    return false;
}

static wchar_t *lower_of(const char *tags) {
    wchar_t *w = w_dup_u8(tags ? tags : "");
    if (w && w[0]) plat_lower(w, (int)wcslen(w));
    return w;
}

/* ---- writing ---- */

typedef struct Put {
    int64_t id;
    char vol[16];
    bool has_id, del;
    int64_t file_id;
    char *norm, *tags;
    int label;
} Put;

static bool put_job(sqlite3 *db, void *ctx) {
    Put *p = ctx;
    sqlite3_stmt *st;
    if (p->del) {
        if (sqlite3_prepare_v2(db, "DELETE FROM file_tags WHERE id = ?1", -1, &st, NULL) != SQLITE_OK) return false;
        sqlite3_bind_int64(st, 1, p->id);
    } else {
        if (sqlite3_prepare_v2(db,
                "INSERT INTO file_tags (id, volume_id, file_id, norm_path, label, tags, updated_at) "
                "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7) ON CONFLICT (id) DO UPDATE SET volume_id = ?2, file_id = ?3, "
                "norm_path = ?4, label = ?5, tags = ?6, updated_at = ?7", -1, &st, NULL) != SQLITE_OK)
            return false;
        sqlite3_bind_int64(st, 1, p->id);
        if (p->has_id) {
            sqlite3_bind_text(st, 2, p->vol, -1, SQLITE_STATIC);
            sqlite3_bind_int64(st, 3, p->file_id);
        }
        sqlite3_bind_text(st, 4, p->norm ? p->norm : "", -1, SQLITE_STATIC);
        sqlite3_bind_int(st, 5, p->label);
        sqlite3_bind_text(st, 6, p->tags ? p->tags : "", -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 7, db_now());
    }
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

static void put_done(void *ctx) {
    Put *p = ctx;
    free(p->norm);
    free(p->tags);
    free(p);
}

static void save(const Row *r, bool del) {
    Put *p = calloc(1, sizeof *p);
    if (!p) return;
    p->id = r->id;
    p->del = del;
    p->has_id = r->has_id;
    snprintf(p->vol, sizeof p->vol, "%08X", r->volume);
    p->file_id = (int64_t)r->file_id;
    p->label = r->label;
    p->norm = u8_dup_w(r->norm);
    p->tags = _strdup(r->tags ? r->tags : "");
    if (!p->norm || !p->tags) { put_done(p); return; }
    db_post(put_job, p, put_done);
}

static void row_free(Row *r) {
    free(r->norm);
    free(r->tags);
    free(r->lower);
}

/* ---- finding ---- */

/* True when the row must keep its path for a key with its ID and a different path: the saved name is still there (a hard link). Else
 * the views of two names move the row at each frame, and each move is a write. The disk is asked at most each 2 seconds for a row.
 * A saved path on a different drive or share is not asked, because it can be away and block. */
static bool keeps_path(Row *r, const wchar_t *saved, const wchar_t *path) {
    uint64_t now = plat_ticks_ms();
    if (r->kept_ms && now - r->kept_ms < 2000) return true;
    r->kept_ms = 0;
    bool near = path_same_root(saved, path);
    TagKey k;
    bool keep = near && tags_identify(saved, &k) && k.has_id && k.volume == r->volume && k.file_id == r->file_id;
    if (keep || !near) r->kept_ms = now;
    return keep;
}

/* The row for the key, or -1. Follows a rename (same ID, new path) and takes a new ID that the path brings. Under
 * the exclusive lock. */
static int find_row(const TagKey *k) {
    if (!T.count) return -1;
    wchar_t norm[TAGS_PATH];
    if (norm_path(k->path, (int)wcslen(k->path), NULL, 0, norm) <= 0) return -1;
    int i = k->has_id ? lookup_id(k->volume, k->file_id) : -1;
    bool by_path = false;
    if (i < 0) { i = lookup_path(norm); by_path = true; }
    if (i < 0) return -1;
    Row *r = &T.rows[i];
    bool changed = false;
    if (!by_path && wcscmp(r->norm, norm) != 0 && !keeps_path(r, r->norm, norm)) {   /* renamed or moved on its volume */
        wchar_t *nn = _wcsdup(norm);
        if (!nn) return i;
        int other = lookup_path(norm);
        if (other >= 0 && other != i) {   /* an older row for this path: the moved item has the path now */
            T.rows[other].norm[0] = 0;
            save(&T.rows[other], false);
        }
        free(r->norm);
        r->norm = nn;
        changed = true;
    }
    if (by_path && k->has_id && (!r->has_id || r->volume != k->volume || r->file_id != k->file_id)) {
        r->has_id = true;   /* saved through a new file */
        r->volume = k->volume;
        r->file_id = k->file_id;
        changed = true;
    }
    if (changed) {
        rebuild();
        save(r, false);
    }
    return i;
}

static void info_of(const Row *r, TagInfo *out) {
    out->label = r->label;
    snprintf(out->tags, sizeof out->tags, "%s", r->tags ? r->tags : "");
}

bool tags_find(const TagKey *k, TagInfo *out) {
    plat_lock(&T.lock);   /* exclusive: a find may note a rename */
    int i = find_row(k);
    if (i >= 0 && out) info_of(&T.rows[i], out);
    plat_unlock(&T.lock);
    return i >= 0;
}

bool tags_match_path(const wchar_t *dir, int dir_len, const wchar_t *name, int name_len, int *label,
                     wchar_t *tags_lower, int cap) {
    if (label) *label = 0;
    if (tags_lower && cap > 0) tags_lower[0] = 0;
    plat_lock_shared(&T.lock);
    bool found = false;
    if (T.count) {
        wchar_t norm[TAGS_PATH];
        int i = norm_path(dir, dir_len, name, name_len, norm) > 0 ? lookup_path(norm) : -1;
        if (i >= 0) {
            found = true;
            if (label) *label = T.rows[i].label;
            if (tags_lower && cap > 0) {
                wcsncpy(tags_lower, T.rows[i].lower ? T.rows[i].lower : L"", (size_t)cap - 1);
                tags_lower[cap - 1] = 0;
            }
        }
    }
    plat_unlock_shared(&T.lock);
    return found;
}

uint64_t tags_revision(void) {
    plat_lock_shared(&T.lock);
    uint64_t v = T.revision;
    plat_unlock_shared(&T.lock);
    return v;
}

int tags_count(void) {
    plat_lock_shared(&T.lock);
    int n = T.count;
    plat_unlock_shared(&T.lock);
    return n;
}

/* ---- changes ---- */

/* The row for the key, made if missing. Under the exclusive lock. */
static Row *row_for(const TagKey *k) {
    int i = find_row(k);
    if (i >= 0) return &T.rows[i];
    if (T.count == T.cap) {
        int cap = T.cap ? T.cap * 2 : 64;
        Row *a = realloc(T.rows, sizeof *a * (size_t)cap);
        if (!a) return NULL;
        T.rows = a;
        T.cap = cap;
    }
    wchar_t norm[TAGS_PATH];
    if (norm_path(k->path, (int)wcslen(k->path), NULL, 0, norm) <= 0) return NULL;
    Row *r = &T.rows[T.count];
    memset(r, 0, sizeof *r);
    r->norm = _wcsdup(norm);
    r->tags = _strdup("");
    r->lower = _wcsdup(L"");
    if (!r->norm || !r->tags || !r->lower) { row_free(r); return NULL; }
    r->id = ++T.next_id;
    r->volume = k->volume;
    r->file_id = k->file_id;
    r->has_id = k->has_id;
    T.count++;
    rebuild();
    return r;
}

/* Saves the row, or removes it when it has no label and no tag. Under the exclusive lock. */
static void commit(Row *r) {
    T.revision++;
    if (r->label == 0 && (!r->tags || !r->tags[0])) {
        save(r, true);
        int i = (int)(r - T.rows);
        row_free(r);
        T.rows[i] = T.rows[--T.count];
        rebuild();
        return;
    }
    save(r, false);
}

static void set_tags(Row *r, const char *tags) {
    char *t = _strdup(tags);
    wchar_t *l = t ? lower_of(t) : NULL;
    if (!t || !l) { free(t); free(l); return; }
    free(r->tags);
    free(r->lower);
    r->tags = t;
    r->lower = l;
}

void tags_set_label(const TagKey *k, int label) {
    if (label < 0 || label >= TAG_LABELS) return;
    plat_lock(&T.lock);
    Row *r = label ? row_for(k) : NULL;
    if (!label) {
        int i = find_row(k);
        r = i >= 0 ? &T.rows[i] : NULL;
    }
    if (r && r->label != label) {
        r->label = label;
        commit(r);
    }
    plat_unlock(&T.lock);
}

void tags_add(const TagKey *k, const char *names) {
    plat_lock(&T.lock);
    Row *r = row_for(k);
    if (r) {
        char out[TAGS_TEXT];
        int o = snprintf(out, sizeof out, "%s", r->tags ? r->tags : "");
        const char *p = names ? names : "", *s;
        int n;
        bool changed = false;
        while ((s = next_name(&p, &n)) != NULL) {
            n = name_fit(s, n);
            char one[TAG_NAME];
            memcpy(one, s, (size_t)n);
            one[n] = 0;
            if (tags_has(out, one)) continue;
            if (o + n + 2 >= (int)sizeof out) break;
            if (o) out[o++] = ';';
            memcpy(out + o, one, (size_t)n + 1);
            o += n;
            changed = true;
        }
        if (changed) set_tags(r, out);
        commit(r);   /* also removes a new row that got no tag */
    }
    plat_unlock(&T.lock);
}

void tags_remove(const TagKey *k, const char *names) {
    plat_lock(&T.lock);
    int i = find_row(k);
    if (i >= 0) {
        Row *r = &T.rows[i];
        bool all = !names || !_stricmp(names, "all");
        char out[TAGS_TEXT] = "";
        int o = 0;
        const char *p = r->tags ? r->tags : "", *s;
        int n;
        while (!all && (s = next_name(&p, &n)) != NULL) {
            bool drop = false;
            const char *q = names, *d;
            int dn;
            while (!drop && (d = next_name(&q, &dn)) != NULL) drop = same_ci(s, n, d, name_fit(d, dn));
            if (drop || o + n + 2 >= (int)sizeof out) continue;
            if (o) out[o++] = ';';
            memcpy(out + o, s, (size_t)n);
            o += n;
            out[o] = 0;
        }
        if (strcmp(out, r->tags ? r->tags : "") != 0) {
            set_tags(r, out);
            commit(r);
        }
    }
    plat_unlock(&T.lock);
}

/* False also when a volume can't be found: the path then finds the row, and the row takes the ID again. */
static bool same_volume(const wchar_t *a, const wchar_t *b) {
    size_t la = (size_t)(path_leaf(a) - a), lb = (size_t)(path_leaf(b) - b);
    if (la == lb && !plat_path_ncmp(a, b, la)) return true;   /* a rename: no file call */
    wchar_t api[TAGS_PATH + 16], ra[TAGS_PATH + 16], rb[TAGS_PATH + 16];
    path_for_api(api, (int)(sizeof api / sizeof *api), a);
    if (!plat_volume_root(api, ra, (int)(sizeof ra / sizeof *ra))) return false;
    path_for_api(api, (int)(sizeof api / sizeof *api), b);
    return plat_volume_root(api, rb, (int)(sizeof rb / sizeof *rb)) && plat_path_equal(ra, -1, rb, -1);
}

bool tags_moved(const wchar_t *const *from, const wchar_t *const *to, int n) {
    plat_lock(&T.lock);
    int hits = 0;
    wchar_t **news = T.count ? calloc((size_t)T.count, sizeof *news) : NULL;
    bool *away = T.count ? calloc((size_t)T.count, sizeof *away) : NULL;
    int *best = T.count ? calloc((size_t)T.count, sizeof *best) : NULL;   /* a folder and an item in it: the inner one tells its new path */
    for (int k = 0; news && away && best && k < n; k++) {   /* all new paths come from the paths before the step */
        wchar_t a[TAGS_PATH], b[TAGS_PATH], moved[TAGS_PATH];
        if (!from[k] || !to[k]) continue;
        int al = norm_path(from[k], (int)wcslen(from[k]), NULL, 0, a), bl = norm_path(to[k], (int)wcslen(to[k]), NULL, 0, b);
        if (al <= 0 || !wcscmp(a, b)) continue;
        int other = -1;   /* 1: a different volume. Asked only for an item that has a row */
        for (int i = 0; i < T.count; i++) {
            const wchar_t *p = T.rows[i].norm;
            if ((news[i] && al <= best[i]) || wcsncmp(p, a, (size_t)al) || (p[al] && p[al] != PLAT_SEP)) continue;
            moved[0] = 0;   /* too long for a key: the ID alone finds the row */
            if (bl > 0 && bl + wcslen(p + al) < TAGS_PATH) {
                wcscpy(moved, b);
                wcscpy(moved + bl, p + al);
            }
            wchar_t *path = _wcsdup(moved);
            if (!path) continue;
            if (!news[i]) hits++;
            free(news[i]);
            news[i] = path;
            best[i] = al;
            if (other < 0) other = bl > 0 && !same_volume(from[k], to[k]);
            away[i] = other == 1;
        }
    }
    for (int i = 0, had = hits ? T.count : 0; i < had; i++) {   /* the items that were replaced: their rows give the path up */
        int old = news[i] ? lookup_path(news[i]) : -1;
        if (old < 0 || news[old]) continue;
        T.rows[old].norm[0] = 0;
        if (away[i]) T.rows[old].has_id = false;   /* a list can have given it the ID of the item that came */
        save(&T.rows[old], false);
    }
    for (int i = 0, had = hits ? T.count : 0; i < had; i++) {
        if (!news[i]) continue;
        Row *r = &T.rows[i];
        free(r->norm);
        r->norm = news[i];
        if (away[i]) r->has_id = false;   /* the old volume can give that ID to a different file */
        save(r, false);
    }
    for (int i = hits ? T.count - 1 : -1; i >= 0; i--) {   /* no path and no ID: nothing can find the row */
        Row *r = &T.rows[i];
        if (r->has_id || r->norm[0]) continue;
        save(r, true);
        row_free(r);
        *r = T.rows[--T.count];
    }
    if (hits) {
        rebuild();
        T.revision++;
    }
    free(news);   /* the rows have the paths */
    free(away);
    free(best);
    plat_unlock(&T.lock);
    return hits > 0;
}

int tags_all(char (*out)[TAG_NAME], int *counts, int max) {
    int n = 0;
    plat_lock_shared(&T.lock);
    for (int i = 0; i < T.count; i++) {
        const char *p = T.rows[i].tags ? T.rows[i].tags : "", *s;
        int len;
        while ((s = next_name(&p, &len)) != NULL) {
            len = name_fit(s, len);
            int j = 0;
            while (j < n && !same_ci(out[j], (int)strlen(out[j]), s, len)) j++;
            if (j < n) { if (counts) counts[j]++; continue; }
            if (n >= max) continue;
            memcpy(out[n], s, (size_t)len);
            out[n][len] = 0;
            if (counts) counts[n] = 1;
            n++;
        }
    }
    plat_unlock_shared(&T.lock);
    /* the most frequent first, then by name */
    for (int a = 1; a < n; a++)
        for (int b = a; b > 0; b--) {
            int cb = counts ? counts[b] : 0, ca = counts ? counts[b - 1] : 0;
            if (cb < ca || (cb == ca && _stricmp(out[b], out[b - 1]) >= 0)) break;
            char tmp[TAG_NAME];
            memcpy(tmp, out[b], TAG_NAME);
            memcpy(out[b], out[b - 1], TAG_NAME);
            memcpy(out[b - 1], tmp, TAG_NAME);
            if (counts) { counts[b] = ca; counts[b - 1] = cb; }
        }
    return n;
}

/* ---- smart folders ---- */

typedef struct SmartPut { SmartFolder f; bool del; } SmartPut;

static bool smart_job(sqlite3 *db, void *ctx) {
    SmartPut *p = ctx;
    sqlite3_stmt *st;
    if (p->del) {
        if (sqlite3_prepare_v2(db, "DELETE FROM smart_folders WHERE name = ?1", -1, &st, NULL) != SQLITE_OK) return false;
        sqlite3_bind_text(st, 1, p->f.name, -1, SQLITE_STATIC);
    } else {
        if (sqlite3_prepare_v2(db, "INSERT INTO smart_folders (name, folder, query, created_at) VALUES (?1, ?2, ?3, ?4) "
                                   "ON CONFLICT (name) DO UPDATE SET name = ?1, folder = ?2, query = ?3",
                               -1, &st, NULL) != SQLITE_OK)
            return false;
        char folder[TAGS_PATH * 3];
        u8_from_w(folder, sizeof folder, p->f.folder, -1);
        sqlite3_bind_text(st, 1, p->f.name, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, folder, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, p->f.query, -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 4, db_now());
    }
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

static void smart_post(const SmartFolder *f, bool del) {
    SmartPut *p = calloc(1, sizeof *p);
    if (!p) return;
    p->f = *f;
    p->del = del;
    db_post(smart_job, p, free);
}

int smart_count(void) {
    plat_lock_shared(&T.lock);
    int n = T.smart_count;
    plat_unlock_shared(&T.lock);
    return n;
}

bool smart_get(int i, SmartFolder *out) {
    plat_lock_shared(&T.lock);
    bool ok = i >= 0 && i < T.smart_count;
    if (ok) *out = T.smart[i];
    plat_unlock_shared(&T.lock);
    return ok;
}

static int smart_index(const char *name) {
    for (int i = 0; i < T.smart_count; i++)
        if (same_ci(T.smart[i].name, (int)strlen(T.smart[i].name), name, (int)strlen(name))) return i;
    return -1;
}

int smart_find(const char *name) {
    if (!name) return -1;
    plat_lock_shared(&T.lock);
    int i = smart_index(name);
    plat_unlock_shared(&T.lock);
    return i;
}

bool smart_save(const char *name, const wchar_t *folder, const char *query) {
    if (!name || !name[0] || !query || !query[0] || strlen(name) >= TAG_NAME || strlen(query) >= 256) return false;
    if (folder && wcslen(folder) >= TAGS_PATH) return false;
    plat_lock(&T.lock);
    int i = smart_index(name);
    if (i < 0 && T.smart_count == T.smart_cap) {
        int cap = T.smart_cap ? T.smart_cap * 2 : 16;
        SmartFolder *a = realloc(T.smart, sizeof *a * (size_t)cap);
        if (!a) { plat_unlock(&T.lock); return false; }
        T.smart = a;
        T.smart_cap = cap;
    }
    if (i < 0) {
        i = T.smart_count++;
        T.smart[i].name[0] = 0;
    }
    SmartFolder *f = &T.smart[i];
    /* The database compares only A to Z without the case. A name with a different case in another letter would become a second row. */
    if (f->name[0] && _stricmp(f->name, name)) smart_post(f, true);
    memset(f, 0, sizeof *f);
    snprintf(f->name, sizeof f->name, "%s", name);
    wcscpy(f->folder, folder ? folder : L"");
    snprintf(f->query, sizeof f->query, "%s", query);
    T.smart_revision++;
    smart_post(f, false);
    plat_unlock(&T.lock);
    return true;
}

bool smart_remove(const char *name) {
    if (!name) return false;
    plat_lock(&T.lock);
    int i = smart_index(name);
    if (i >= 0) {
        smart_post(&T.smart[i], true);
        memmove(&T.smart[i], &T.smart[i + 1], sizeof *T.smart * (size_t)(T.smart_count - i - 1));
        T.smart_count--;
        T.smart_revision++;
    }
    plat_unlock(&T.lock);
    return i >= 0;
}

uint64_t smart_revision(void) {
    plat_lock_shared(&T.lock);
    uint64_t v = T.smart_revision;
    plat_unlock_shared(&T.lock);
    return v;
}

/* ---- loading ---- */

static bool load_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT id, volume_id, file_id, norm_path, label, tags FROM file_tags", -1, &st, NULL) ==
        SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *norm = (const char *)sqlite3_column_text(st, 3);
            const char *tags = (const char *)sqlite3_column_text(st, 5);
            if (T.count == T.cap) {
                int cap = T.cap ? T.cap * 2 : 64;
                Row *a = realloc(T.rows, sizeof *a * (size_t)cap);
                if (!a) break;
                T.rows = a;
                T.cap = cap;
            }
            Row *r = &T.rows[T.count];
            memset(r, 0, sizeof *r);
            r->norm = w_dup_u8(norm ? norm : "");
            r->tags = _strdup(tags ? tags : "");
            r->lower = lower_of(r->tags);
            if (!r->norm || !r->tags || !r->lower) { row_free(r); break; }
            r->id = sqlite3_column_int64(st, 0);
            const char *vol = (const char *)sqlite3_column_text(st, 1);
            r->has_id = vol && sqlite3_column_type(st, 2) != SQLITE_NULL;
            if (r->has_id) {
                r->volume = (uint32_t)strtoul(vol, NULL, 16);
                r->file_id = (uint64_t)sqlite3_column_int64(st, 2);
            }
            r->label = sqlite3_column_int(st, 4);
            if (r->label < 0 || r->label >= TAG_LABELS) r->label = 0;
            if (r->id > T.next_id) T.next_id = r->id;
            T.count++;
        }
        sqlite3_finalize(st);
    }
    if (sqlite3_prepare_v2(db, "SELECT name, folder, query FROM smart_folders ORDER BY created_at", -1, &st, NULL) ==
        SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *name = (const char *)sqlite3_column_text(st, 0);
            const char *folder = (const char *)sqlite3_column_text(st, 1);
            const char *query = (const char *)sqlite3_column_text(st, 2);
            if (!name || !query) continue;
            if (T.smart_count == T.smart_cap) {
                int cap = T.smart_cap ? T.smart_cap * 2 : 16;
                SmartFolder *a = realloc(T.smart, sizeof *a * (size_t)cap);
                if (!a) break;
                T.smart = a;
                T.smart_cap = cap;
            }
            SmartFolder *f = &T.smart[T.smart_count++];
            memset(f, 0, sizeof *f);
            snprintf(f->name, sizeof f->name, "%s", name);
            w_from_u8(f->folder, TAGS_PATH, folder ? folder : "", -1);
            snprintf(f->query, sizeof f->query, "%s", query);
        }
        sqlite3_finalize(st);
    }
    return true;
}

static void clear_all(void) {
    for (int i = 0; i < T.count; i++) row_free(&T.rows[i]);
    T.count = 0;
    T.next_id = 0;
    T.smart_count = 0;
}

void tags_load(void) {
    plat_lock(&T.lock);
    clear_all();
    plat_unlock(&T.lock);
    db_call(load_job, NULL);   /* the writer thread fills the rows; nothing else touches them yet */
    plat_lock(&T.lock);
    rebuild();
    T.revision++;
    T.smart_revision++;
    plat_unlock(&T.lock);
}

void tags_free(void) {
    plat_lock(&T.lock);
    clear_all();
    free(T.rows);
    free(T.by_id);
    free(T.by_path);
    free(T.smart);
    T.rows = NULL;
    T.smart = NULL;
    T.by_id = T.by_path = NULL;
    T.cap = T.map_cap = T.smart_cap = 0;
    plat_unlock(&T.lock);
}
