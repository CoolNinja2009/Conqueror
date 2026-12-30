/* treecache.c: smart persistent cache for Tree view (see treecache.h).
 *
 * Locking: TC.lock protects the entry table, dirty sets, pending flags and watcher handoff slots. No code holds
 * TC.lock during disk I/O, scanning, dirsize_scan, plat_watch_items_start, or the wake callback.
 *
 * Thread roles:
 *   - TC.worker: loads .ctree files from disk, runs full scans, runs background reconciliation (verify), applies
 *     debounced incremental subtree patches, and writes .ctree files atomically.
 *   - TC.watcher: owns active PlatWatch handles (up to TC_MAX_WATCH), waits with plat_wait_any, pushes changed
 *     relative folder paths into entry dirty sets, and wakes TC.worker. */
#include "treecache.h"
#include "db.h"
#include "dirsize.h"
#include "sizes.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_file.h"
#include "plat/plat_fsinfo.h"
#include "plat/plat_watch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#define TC_MAX_MEM        16
#define TC_MAX_WATCH      8
#define TC_MAX_DISK_FILES 24
#define TC_MAX_DISK_BYTES (64ull * 1024ull * 1024ull)
#define TC_MAX_DIRTY      256
#define TC_MAX_NAME_CHARS (64u * 1024u * 1024u)
#define TC_DEBOUNCE_MS    350u
#define TC_MAX_WAIT_MS    2500u
#define TC_DIR_BUF_BYTES  (256u * 1024u)
#define TC_WATCH_BYTES    (64u * 1024u)
#define TC_MAGIC          "CQTMAP01"
#define TC_VERSION        1u
#define TC_RELEVANT_ATTRS (TNODE_CLOUD | TNODE_HIDDEN | TNODE_READONLY | TNODE_SYSTEM)

/* ---- path and hashing helpers -------------------------------------------------------------------------------- */

static wchar_t *norm_of(const wchar_t *p) {
    if (!p || !p[0]) return NULL;
    wchar_t tmp[32768];
    if (!wcsncmp(p, L"\\\\?\\UNC\\", 8)) {
        size_t n = wcslen(p + 8);
        if (n + 3 > countof(tmp)) return NULL;
        tmp[0] = tmp[1] = L'\\';
        wmemcpy(tmp + 2, p + 8, n + 1);
    } else if (!wcsncmp(p, L"\\\\?\\", 4)) {
        size_t n = wcslen(p + 4);
        if (n + 1 > countof(tmp)) return NULL;
        wmemcpy(tmp, p + 4, n + 1);
    } else {
        size_t n = wcslen(p);
        if (n + 1 > countof(tmp)) return NULL;
        wmemcpy(tmp, p, n + 1);
    }
    for (wchar_t *c = tmp; *c; c++) if (*c == L'/') *c = PLAT_SEP;
    size_t len = wcslen(tmp);
    while (len > 1 && tmp[len - 1] == PLAT_SEP) {
        if (len == 3 && tmp[1] == L':') break;   /* keep "C:\" */
        tmp[--len] = 0;
    }
    plat_path_fold(tmp, (int)len);
    return w_dup(tmp);
}

static wchar_t *display_norm(const wchar_t *p) {
    if (!p || !p[0]) return NULL;
    wchar_t tmp[32768];
    if (!wcsncmp(p, L"\\\\?\\UNC\\", 8)) {
        size_t n = wcslen(p + 8);
        if (n + 3 > countof(tmp)) return NULL;
        tmp[0] = tmp[1] = L'\\';
        wmemcpy(tmp + 2, p + 8, n + 1);
    } else if (!wcsncmp(p, L"\\\\?\\", 4)) {
        size_t n = wcslen(p + 4);
        if (n + 1 > countof(tmp)) return NULL;
        wmemcpy(tmp, p + 4, n + 1);
    } else {
        size_t n = wcslen(p);
        if (n + 1 > countof(tmp)) return NULL;
        wmemcpy(tmp, p, n + 1);
    }
    for (wchar_t *c = tmp; *c; c++) if (*c == L'/') *c = PLAT_SEP;
    size_t len = wcslen(tmp);
    while (len > 1 && tmp[len - 1] == PLAT_SEP) {
        if (len == 3 && tmp[1] == L':') break;
        tmp[--len] = 0;
    }
    return w_dup(tmp);
}

static wchar_t *join2(const wchar_t *dir, const wchar_t *name) {
    if (!dir) return w_dup(name ? name : L"");
    if (!name || !name[0]) return w_dup(dir);
    size_t a = wcslen(dir), b = wcslen(name);
    bool slash = a > 0 && dir[a - 1] == PLAT_SEP;
    wchar_t *out = malloc((a + b + (slash ? 1 : 2)) * sizeof *out);
    if (!out) return NULL;
    wmemcpy(out, dir, a);
    size_t k = a;
    if (!slash) out[k++] = PLAT_SEP;
    wmemcpy(out + k, name, b + 1);
    return out;
}

static wchar_t *norm_rel_n(const wchar_t *s, int len) {
    while (len > 0 && plat_is_sep(*s)) { s++; len--; }
    while (len > 0 && plat_is_sep(s[len - 1])) len--;
    wchar_t *r = malloc(((size_t)len + 1) * sizeof *r);
    if (!r) return NULL;
    for (int i = 0; i < len; i++) r[i] = s[i] == L'/' ? PLAT_SEP : s[i];
    r[len] = 0;
    if (len > 0) plat_path_fold(r, len);
    return r;
}

static wchar_t *rel_parent_dup(const wchar_t *rel) {
    if (!rel || !rel[0]) return w_dup(L"");
    const wchar_t *slash = wcsrchr(rel, PLAT_SEP);
    if (!slash) return w_dup(L"");
    return norm_rel_n(rel, (int)(slash - rel));
}

/* Returns true if norm_child is equal to norm_dir or inside it. */
static bool norm_inside(const wchar_t *norm_dir, const wchar_t *norm_child) {
    size_t n = wcslen(norm_dir);
    if (wcsncmp(norm_dir, norm_child, n) != 0) return false;
    if (norm_child[n] == 0) return true;
    return (n > 0 && norm_dir[n - 1] == PLAT_SEP) || norm_child[n] == PLAT_SEP;
}

static uint64_t fnv1a_bytes(const void *data, size_t len, uint64_t h) {
    const uint8_t *p = data;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static uint32_t hash_w_ci(const wchar_t *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) {
        h ^= (uint32_t)plat_path_fold_char(*s);
        h *= 16777619u;
    }
    return h;
}

static uint8_t node_flags_of_attrs(uint32_t attrs) {
    uint8_t f = 0;
    if (attrs & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)) f |= TNODE_CLOUD;
    if (attrs & PLAT_ATTR_HIDDEN)   f |= TNODE_HIDDEN;
    if (attrs & PLAT_ATTR_READONLY) f |= TNODE_READONLY;
    if (attrs & PLAT_ATTR_SYSTEM)   f |= TNODE_SYSTEM;
    return f;
}

uint8_t treecache_group_of(const wchar_t *name) {
    static const struct { uint8_t g; const wchar_t *ext; } kinds[] = {
        { 1, L"mp4 mkv webm mov avi m4v ts wmv mpg mpeg flv" },
        { 2, L"mp3 m4a flac wav ogg opus aac wma" },
        { 3, L"jpg jpeg png gif webp avif bmp tif tiff heic raw cr2 nef arw dng psd" },
        { 4, L"zip 7z rar tar gz tgz xz bz2 zst iso img cab vhd vhdx" },
        { 5, L"pdf epub doc docx xls xlsx ppt pptx odt ods txt csv rtf md" },
        { 6, L"exe msi dll sys msix appx apk" },
        { 8, L"c h cpp hpp cs rs py js jsx tsx css html json xml go java lua sh ps1 rb sql" },
    };
    const wchar_t *dot = name ? wcsrchr(name, L'.') : NULL;
    if (!dot || !dot[1] || wcslen(dot + 1) > 8) return 7;
    wchar_t ext[12];
    size_t n = 0;
    for (const wchar_t *p = dot + 1; *p && n < 10; p++) ext[n++] = (wchar_t)towlower(*p);
    ext[n] = 0;
    for (size_t k = 0; k < countof(kinds); k++) {
        const wchar_t *s = kinds[k].ext;
        while (*s) {
            const wchar_t *e = wcschr(s, L' ');
            size_t len = e ? (size_t)(e - s) : wcslen(s);
            if (len == n && !wcsncmp(s, ext, n)) return kinds[k].g;
            s += len;
            while (*s == L' ') s++;
        }
    }
    return 7;
}

/* ---- TreeSnap lifetime and helpers --------------------------------------------------------------------------- */

static void snap_retain(TreeSnap *s) {
    if (s) plat_atomic_inc(&s->refs);
}

void treecache_snap_release(TreeSnap *s) {
    if (!s) return;
    if (plat_atomic_dec(&s->refs) == 0) {
        free(s->root_path);
        free(s->nodes);
        free(s->files);
        free(s->names);
        free(s);
    }
}

const wchar_t *treecache_node_name(const TreeSnap *s, uint32_t idx) {
    if (!s || idx >= s->node_count) return L"";
    return s->names + s->nodes[idx].name_off;
}

wchar_t *treecache_node_rel_dup(const TreeSnap *s, uint32_t idx) {
    if (!s || idx >= s->node_count || idx == 0) return w_dup(L"");
    uint32_t stack[64];
    int depth = 0;
    uint32_t cur = idx;
    uint32_t *dyn = NULL;
    int dyn_cap = 0;
    while (cur != 0 && cur != TREE_NONE && cur < s->node_count) {
        if (depth < 64) stack[depth++] = cur;
        else {
            if (depth - 64 == dyn_cap) {
                int nc = dyn_cap ? dyn_cap * 2 : 64;
                uint32_t *nd = realloc(dyn, (size_t)nc * sizeof *nd);
                if (!nd) { free(dyn); return w_dup(L""); }
                dyn = nd;
                dyn_cap = nc;
            }
            dyn[depth++ - 64] = cur;
        }
        cur = s->nodes[cur].parent;
    }
    size_t total = 1;
    for (int i = depth - 1; i >= 0; i--) {
        uint32_t id = i < 64 ? stack[i] : dyn[i - 64];
        total += wcslen(s->names + s->nodes[id].name_off) + (i > 0 ? 1 : 0);
    }
    wchar_t *out = malloc(total * sizeof *out);
    if (!out) { free(dyn); return NULL; }
    size_t pos = 0;
    for (int i = depth - 1; i >= 0; i--) {
        uint32_t id = i < 64 ? stack[i] : dyn[i - 64];
        const wchar_t *nm = s->names + s->nodes[id].name_off;
        size_t len = wcslen(nm);
        wmemcpy(out + pos, nm, len);
        pos += len;
        if (i > 0) out[pos++] = PLAT_SEP;
    }
    out[pos] = 0;
    free(dyn);
    return out;
}

wchar_t *treecache_node_path_dup(const TreeSnap *s, uint32_t idx) {
    if (!s || !s->root_path || idx >= s->node_count) return NULL;
    if (idx == 0) return w_dup(s->root_path);
    wchar_t *rel = treecache_node_rel_dup(s, idx);
    if (!rel) return NULL;
    wchar_t *full = join2(s->root_path, rel);
    free(rel);
    return full;
}

uint32_t treecache_find_rel(const TreeSnap *s, const wchar_t *rel, uint32_t *nearest_dir) {
    if (nearest_dir) *nearest_dir = 0;
    if (!s || s->node_count == 0) return TREE_NONE;
    if (!rel || !rel[0]) return 0;
    uint32_t cur = 0;
    const wchar_t *p = rel;
    while (plat_is_sep(*p)) p++;
    while (*p) {
        const wchar_t *e = p;
        while (*e && !plat_is_sep(*e)) e++;
        size_t len = (size_t)(e - p);
        while (plat_is_sep(*e)) e++;
        const TreeNode *cn = &s->nodes[cur];
        uint32_t found = TREE_NONE;
        for (uint32_t k = 0; k < cn->kid_count; k++) {
            uint32_t kid = cn->first_kid + k;
            const wchar_t *nm = s->names + s->nodes[kid].name_off;
            if (wcslen(nm) == len && plat_path_ncmp(nm, p, len) == 0) {
                found = kid;
                break;
            }
        }
        if (found == TREE_NONE) return TREE_NONE;
        if (!s->nodes[found].group && nearest_dir) *nearest_dir = found;
        cur = found;
        p = e;
    }
    return cur;
}

/* ---- fast directory reader ----------------------------------------------------------------------------------- */

typedef struct RawEntry {
    wchar_t *name;
    uint64_t id;
    uint64_t size;
    uint64_t mtime;
    uint32_t attrs;
} RawEntry;

typedef struct RawDir {
    RawEntry *items;
    int count, cap;
    bool partial;
    uint32_t err;
} RawDir;

static void raw_dir_free(RawDir *rd) {
    for (int i = 0; i < rd->count; i++) free(rd->items[i].name);
    free(rd->items);
    memset(rd, 0, sizeof *rd);
}

static bool raw_dir_push(RawDir *rd, const wchar_t *name, int name_len, uint64_t id, uint64_t size,
                         uint64_t mtime, uint32_t attrs) {
    if (rd->count == rd->cap) {
        int nc = rd->cap ? rd->cap * 2 : 32;
        RawEntry *ni = realloc(rd->items, (size_t)nc * sizeof *ni);
        if (!ni) { rd->partial = true; return false; }
        rd->items = ni;
        rd->cap = nc;
    }
    wchar_t *copy = malloc(((size_t)name_len + 1) * sizeof *copy);
    if (!copy) { rd->partial = true; return false; }
    wmemcpy(copy, name, (size_t)name_len);
    copy[name_len] = 0;
    rd->items[rd->count++] = (RawEntry){ copy, id, size, mtime, attrs };
    return true;
}

static bool is_name_surrogate_path(const wchar_t *dir_path, const wchar_t *name, int name_len, uint32_t attrs,
                                   uint32_t known_tag) {
    if (!(attrs & PLAT_ATTR_REPARSE_POINT)) return false;
    if (known_tag) return plat_reparse_is_name_surrogate(known_tag);
    wchar_t nm[1024];
    wchar_t *dyn_nm = NULL;
    const wchar_t *use = nm;
    if (name_len < countof(nm)) { wmemcpy(nm, name, (size_t)name_len); nm[name_len] = 0; }
    else {
        dyn_nm = malloc(((size_t)name_len + 1) * sizeof *dyn_nm);
        if (!dyn_nm) return true;
        wmemcpy(dyn_nm, name, (size_t)name_len);
        dyn_nm[name_len] = 0;
        use = dyn_nm;
    }
    wchar_t *child = join2(dir_path, use);
    free(dyn_nm);
    if (!child) return true;
    wchar_t api[32768];
    bool skip = true;
    if (wcslen(child) < 32750) {
        path_for_api(api, countof(api), child);
        PlatFileInfo fi;
        if (plat_path_info(api, true, &fi))
            skip = (fi.attrs & PLAT_ATTR_REPARSE_POINT) && plat_reparse_is_name_surrogate(fi.reparse_tag);
    }
    free(child);
    return skip;
}

/* Reads direct children of dir_path (excluding ".", "..", and name-surrogate reparse points).
 * Tries plat_dir_read_ids first (single syscall with 64-bit file IDs), falling back to plat_dir_open. */
static bool read_dir_fast(const wchar_t *dir_path, void *id_buf, uint32_t id_buf_size, PlatAtomic *cancel, RawDir *out) {
    memset(out, 0, sizeof *out);
    if (!dir_path || wcslen(dir_path) > 32750) { out->err = PLAT_ERR_FILENAME_EXCED_RANGE; return false; }
    if (cancel && plat_atomic_get(cancel)) { out->err = PLAT_ERR_OPERATION_ABORTED; return false; }
    wchar_t api[32768];
    path_for_api(api, countof(api), dir_path);

    PlatFile *h = plat_file_open(api, PLAT_OPEN_LIST | PLAT_OPEN_DIR | PLAT_SHARE_ALL);
    if (h) {
        bool restart = true, used_ids = true, ok = true;
        while (!cancel || !plat_atomic_get(cancel)) {
            if (!plat_dir_read_ids(h, id_buf, id_buf_size, restart)) {
                uint32_t e = plat_last_error();
                if (e == PLAT_ERR_NO_MORE_FILES) break;
                if (restart && (e == PLAT_ERR_INVALID_PARAMETER || e == PLAT_ERR_NOT_SUPPORTED ||
                                e == PLAT_ERR_INVALID_FUNCTION || e == PLAT_ERR_INVALID_LEVEL)) {
                    used_ids = false;
                    break;
                }
                out->err = e;
                out->partial = true;
                ok = false;
                break;
            }
            restart = false;
            size_t pos = 0;
            PlatDirIdEntry d;
            while (plat_dir_next_id(id_buf, &pos, &d)) {
                if (d.name_len == 1 && d.name[0] == L'.') continue;
                if (d.name_len == 2 && d.name[0] == L'.' && d.name[1] == L'.') continue;
                if (is_name_surrogate_path(dir_path, d.name, d.name_len, d.attrs, 0)) continue;
                bool is_dir = (d.attrs & PLAT_ATTR_DIRECTORY) != 0;
                if (!raw_dir_push(out, d.name, d.name_len, d.id, is_dir ? 0 : d.size, d.written, d.attrs)) break;
            }
        }
        plat_file_close(h);
        if (cancel && plat_atomic_get(cancel)) { raw_dir_free(out); out->err = PLAT_ERR_OPERATION_ABORTED; return false; }
        if (used_ids) return ok || out->count > 0;
        raw_dir_free(out);
        memset(out, 0, sizeof *out);
    } else {
        uint32_t e = plat_last_error();
        if (e == PLAT_ERR_ACCESS_DENIED || e == PLAT_ERR_FILE_NOT_FOUND || e == PLAT_ERR_PATH_NOT_FOUND ||
            e == PLAT_ERR_DIRECTORY || e == PLAT_ERR_NOT_READY || e == PLAT_ERR_DEVICE_NOT_CONNECTED) {
            out->err = e;
            return false;
        }
    }

    /* Fallback: plat_dir_open / plat_dir_next */
    PlatDir *d = plat_dir_open(api, PLAT_DIR_LARGE_FETCH);
    if (!d) { out->err = plat_last_error(); return false; }
    PlatDirEntry e;
    while (!cancel || !plat_atomic_get(cancel)) {
        if (!plat_dir_next(d, &e)) {
            uint32_t err = plat_last_error();
            if (err != PLAT_ERR_NO_MORE_FILES) { out->partial = true; out->err = err; }
            break;
        }
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..")) continue;
        if ((e.attrs & PLAT_ATTR_REPARSE_POINT) && plat_reparse_is_name_surrogate(e.reparse_tag)) continue;
        bool is_dir = (e.attrs & PLAT_ATTR_DIRECTORY) != 0;
        if (!raw_dir_push(out, e.name, (int)wcslen(e.name), 0, is_dir ? 0 : e.size, e.written, e.attrs)) break;
    }
    plat_dir_close(d);
    if (cancel && plat_atomic_get(cancel)) { raw_dir_free(out); out->err = PLAT_ERR_OPERATION_ABORTED; return false; }
    return true;
}

/* ---- root identity helper ------------------------------------------------------------------------------------ */

static bool read_root_id(const wchar_t *path, uint32_t *vol_out, uint64_t *id_out, uint32_t *err_out) {
    *vol_out = 0;
    *id_out = 0;
    wchar_t api[32768];
    path_for_api(api, countof(api), path);
    PlatFile *f = plat_file_open(api, PLAT_OPEN_ATTRS | PLAT_OPEN_DIR | PLAT_SHARE_ALL);
    if (!f) {
        if (err_out) *err_out = plat_last_error();
        return false;
    }
    PlatFileIndex fi;
    bool ok = plat_file_index(f, &fi);
    uint32_t attrs = ok ? fi.attrs : 0;
    plat_file_close(f);
    if (!ok) {
        if (err_out) *err_out = plat_last_error();
        return false;
    }
    if (!(attrs & PLAT_ATTR_DIRECTORY)) {
        if (err_out) *err_out = PLAT_ERR_DIRECTORY;
        return false;
    }
    *vol_out = fi.volume;
    *id_out = fi.index;
    return true;
}

/* ---- dirty batch --------------------------------------------------------------------------------------------- */

typedef struct DirtyBatch {
    wchar_t **rels;             /* normalized relative folder paths ("" = root) */
    int count, cap;
    bool full;
} DirtyBatch;

static void dirty_free(DirtyBatch *b) {
    for (int i = 0; i < b->count; i++) free(b->rels[i]);
    free(b->rels);
    memset(b, 0, sizeof *b);
}

static bool dirty_add(DirtyBatch *b, const wchar_t *rel_norm) {
    if (b->full) return true;
    for (int i = 0; i < b->count; i++) {
        if (!wcscmp(b->rels[i], rel_norm)) return true;
    }
    if (b->count >= TC_MAX_DIRTY) {
        b->full = true;
        return true;
    }
    if (b->count == b->cap) {
        int nc = b->cap ? b->cap * 2 : 16;
        wchar_t **nr = realloc(b->rels, (size_t)nc * sizeof *nr);
        if (!nr) { b->full = true; return false; }
        b->rels = nr;
        b->cap = nc;
    }
    wchar_t *copy = w_dup(rel_norm);
    if (!copy) { b->full = true; return false; }
    b->rels[b->count++] = copy;
    return true;
}

static bool dirty_is_exact(const DirtyBatch *b, const wchar_t *rel) {
    for (int i = 0; i < b->count; i++)
        if (!wcscmp(b->rels[i], rel)) return true;
    return false;
}

static bool dirty_has_descendant(const DirtyBatch *b, const wchar_t *rel) {
    size_t n = wcslen(rel);
    for (int i = 0; i < b->count; i++) {
        const wchar_t *d = b->rels[i];
        if (!n) {
            if (d[0]) return true;
        } else {
            if (!wcsncmp(d, rel, n) && d[n] == PLAT_SEP) return true;
        }
    }
    return false;
}

/* ---- BuildTree (mutable staging tree -> immutable flat TreeSnap) --------------------------------------------- */

typedef struct BuildNode {
    uint32_t name_off;
    uint32_t *kids;
    uint32_t kid_count, kid_cap;
    uint32_t parent;
    uint64_t id;
    uint64_t size;
    uint64_t mtime;
    uint8_t  group;
    uint8_t  flags;
    bool     needs_sort;
} BuildNode;

typedef struct BuildTree {
    BuildNode *nodes;
    uint32_t   count, cap;
    wchar_t   *names;
    uint32_t   name_len, name_cap;
    uint32_t   skipped, combined;
    uint64_t   prog_files, prog_dirs, prog_bytes;
    void      *id_buf;
    PlatAtomic *cancel;
    PlatAtomic64 *out_files, *out_dirs, *out_bytes;
} BuildTree;

static void build_free(BuildTree *bt) {
    for (uint32_t i = 0; i < bt->count; i++) free(bt->nodes[i].kids);
    free(bt->nodes);
    free(bt->names);
    memset(bt, 0, sizeof *bt);
}

static uint32_t build_name(BuildTree *bt, const wchar_t *s) {
    size_t len = wcslen(s) + 1;
    if (len > TC_MAX_NAME_CHARS || bt->name_len > TC_MAX_NAME_CHARS - (uint32_t)len) return UINT32_MAX;
    if (bt->name_len + (uint32_t)len > bt->name_cap) {
        uint32_t nc = bt->name_cap ? bt->name_cap * 2 : 4096;
        while (nc < bt->name_len + (uint32_t)len) {
            if (nc >= TC_MAX_NAME_CHARS) { nc = TC_MAX_NAME_CHARS; break; }
            nc = nc > TC_MAX_NAME_CHARS / 2 ? TC_MAX_NAME_CHARS : nc * 2;
        }
        wchar_t *nn = realloc(bt->names, (size_t)nc * sizeof *nn);
        if (!nn) return UINT32_MAX;
        bt->names = nn;
        bt->name_cap = nc;
    }
    uint32_t off = bt->name_len;
    wmemcpy(bt->names + off, s, len);
    bt->name_len += (uint32_t)len;
    return off;
}

static uint32_t build_add_node(BuildTree *bt, uint32_t parent, const wchar_t *name, uint64_t id, uint64_t size,
                               uint64_t mtime, uint8_t group, uint8_t flags) {
    if (bt->count >= TREE_MAX_NODES) return TREE_NONE;
    uint32_t off = build_name(bt, name);
    if (off == UINT32_MAX) return TREE_NONE;
    if (bt->count == bt->cap) {
        uint32_t nc = bt->cap ? bt->cap * 2 : 256;
        if (nc > TREE_MAX_NODES) nc = TREE_MAX_NODES;
        BuildNode *nn = realloc(bt->nodes, (size_t)nc * sizeof *nn);
        if (!nn) return TREE_NONE;
        bt->nodes = nn;
        bt->cap = nc;
    }
    uint32_t idx = bt->count++;
    bt->nodes[idx] = (BuildNode){
        .name_off = off, .parent = parent, .id = id, .size = size, .mtime = mtime, .group = group, .flags = flags,
        .needs_sort = (group == 0)
    };
    if (parent != TREE_NONE) {
        BuildNode *pn = &bt->nodes[parent];
        if (pn->kid_count == pn->kid_cap) {
            uint32_t nc = pn->kid_cap ? pn->kid_cap * 2 : 8;
            uint32_t *nk = realloc(pn->kids, (size_t)nc * sizeof *nk);
            if (!nk) { bt->count--; return TREE_NONE; }
            pn->kids = nk;
            pn->kid_cap = nc;
        }
        pn->kids[pn->kid_count++] = idx;
    }
    return idx;
}

static void build_report_progress(BuildTree *bt) {
    if (!bt->out_files) return;
    if (((bt->prog_files + bt->prog_dirs) & 255) == 0) {
        plat_atomic_set64(bt->out_files, (int64_t)bt->prog_files);
        plat_atomic_set64(bt->out_dirs, (int64_t)bt->prog_dirs);
        plat_atomic_set64(bt->out_bytes, (int64_t)bt->prog_bytes);
    }
}

static uint64_t build_dirsize(BuildTree *bt, const wchar_t *path, bool *partial_out) {
    DirSize ds;
    if (partial_out) *partial_out = false;
    if (!path || dirsize_scan(path, bt->cancel, NULL, NULL, &ds) != DIRSIZE_OK) {
        bt->skipped++;
        if (partial_out) *partial_out = true;
        return 0;
    }
    bt->prog_files += ds.files;
    bt->prog_dirs += ds.folders;
    bt->prog_bytes += ds.bytes;
    if (ds.skipped) { bt->skipped++; if (partial_out) *partial_out = true; }
    build_report_progress(bt);
    return ds.bytes;
}

static bool build_scan_dir(BuildTree *bt, uint32_t node_idx, const wchar_t *path, int depth) {
    if (plat_atomic_get(bt->cancel)) return false;
    RawDir rd;
    if (!read_dir_fast(path, bt->id_buf, TC_DIR_BUF_BYTES, bt->cancel, &rd)) {
        if (rd.err != PLAT_ERR_OPERATION_ABORTED) {
            bt->skipped++;
            bt->nodes[node_idx].flags |= TNODE_PARTIAL;
        }
        raw_dir_free(&rd);
        return false;
    }
    if (rd.partial) { bt->skipped++; bt->nodes[node_idx].flags |= TNODE_PARTIAL; }

    /* Reserve all sibling slots first so a giant first branch never hides its peers. */
    uint64_t rest = 0;
    uint32_t first_kid_pos = bt->nodes[node_idx].kid_count;
    for (int i = 0; i < rd.count && !plat_atomic_get(bt->cancel); i++) {
        const RawEntry *e = &rd.items[i];
        bool is_dir = (e->attrs & PLAT_ATTR_DIRECTORY) != 0;
        if (is_dir) bt->prog_dirs++;
        else { bt->prog_files++; bt->prog_bytes += e->size; }
        build_report_progress(bt);
        if (bt->count >= TREE_MAX_NODES - 1) {
            if (!is_dir) rest += e->size;
            else {
                wchar_t *sub = join2(path, e->name);
                bool p = false;
                rest += build_dirsize(bt, sub, &p);
                if (p) bt->nodes[node_idx].flags |= TNODE_PARTIAL;
                free(sub);
            }
            bt->combined++;
            continue;
        }
        uint8_t g = is_dir ? 0 : treecache_group_of(e->name);
        uint8_t fl = node_flags_of_attrs(e->attrs);
        uint32_t kid = build_add_node(bt, node_idx, e->name, e->id, is_dir ? 0 : e->size, e->mtime, g, fl);
        if (kid == TREE_NONE) {
            if (!is_dir) rest += e->size;
            bt->combined++;
            bt->skipped++;
        }
    }
    raw_dir_free(&rd);
    if (plat_atomic_get(bt->cancel)) return false;

    if (rest > 0) {
        if (bt->nodes[node_idx].kid_count > first_kid_pos) {
            uint32_t k = build_add_node(bt, node_idx, L"Other items", 0, rest, 0, 9, TNODE_COMBINED);
            if (k == TREE_NONE) { bt->nodes[node_idx].size += rest; bt->nodes[node_idx].flags |= TNODE_COMBINED; }
        } else {
            bt->nodes[node_idx].size += rest;
            bt->nodes[node_idx].flags |= TNODE_COMBINED;
        }
    }

    /* Recurse into direct folder children (re-reading kid index safely since bt->nodes may realloc). */
    uint32_t nkids = bt->nodes[node_idx].kid_count;
    for (uint32_t k = first_kid_pos; k < nkids && !plat_atomic_get(bt->cancel); k++) {
        uint32_t kid = bt->nodes[node_idx].kids[k];
        if (bt->nodes[kid].group != 0) continue;
        const wchar_t *nm = bt->names + bt->nodes[kid].name_off;
        wchar_t *sub = join2(path, nm);
        if (!sub) { bt->skipped++; bt->nodes[node_idx].flags |= TNODE_PARTIAL; continue; }
        if (depth + 1 >= TREE_MAX_DEPTH || bt->count >= TREE_MAX_NODES - 1) {
            bool p = false;
            bt->nodes[kid].size = build_dirsize(bt, sub, &p);
            bt->nodes[kid].flags |= TNODE_COMBINED | (p ? TNODE_PARTIAL : 0);
            bt->combined++;
        } else {
            build_scan_dir(bt, kid, sub, depth + 1);
        }
        free(sub);
    }
    return !plat_atomic_get(bt->cancel);
}

/* The folder attributes of a node that a patch builds. The listing of the parent gave dst the current ones; the root has
 * no listing of a parent, so it keeps the old ones. */
static uint8_t patched_attrs(const BuildTree *bt, uint32_t dst, const TreeSnap *old_snap, uint32_t old_idx) {
    return (uint8_t)((old_idx ? bt->nodes[dst].flags : old_snap->nodes[old_idx].flags) & TC_RELEVANT_ATTRS);
}

/* Clone an unchanged subtree from old_snap verbatim (zero disk I/O). */
static bool build_clone_sub(BuildTree *bt, uint32_t dst_parent, const TreeSnap *old_snap, uint32_t old_idx,
                            bool skip_root_add, uint32_t *out_dst) {
    if (plat_atomic_get(bt->cancel)) return false;
    const TreeNode *on = &old_snap->nodes[old_idx];
    uint32_t dst = dst_parent;
    if (!skip_root_add) {
        dst = build_add_node(bt, dst_parent, old_snap->names + on->name_off, on->id,
                             on->group == 0 && !(on->flags & TNODE_COMBINED) ? 0 : on->size,
                             on->mtime, on->group, on->flags);
        if (dst == TREE_NONE) return false;
        bt->nodes[dst].needs_sort = false;   /* already sorted in old_snap */
    } else {
        bt->nodes[dst].id = on->id;
        if (!old_idx || !bt->nodes[dst].mtime) bt->nodes[dst].mtime = on->mtime;
        bt->nodes[dst].flags = (uint8_t)((on->flags & ~TC_RELEVANT_ATTRS) | patched_attrs(bt, dst, old_snap, old_idx));
        bt->nodes[dst].size = on->group == 0 && !(on->flags & TNODE_COMBINED) ? 0 : on->size;
        bt->nodes[dst].needs_sort = false;
    }
    if (out_dst) *out_dst = dst;
    if (on->flags & TNODE_COMBINED) {
        if (on->group == 0 || on->group == 9) bt->combined++;
    }
    if (on->flags & TNODE_PARTIAL) bt->skipped++;
    for (uint32_t k = 0; k < on->kid_count; k++) {
        uint32_t okid = on->first_kid + k;
        if (!build_clone_sub(bt, dst, old_snap, okid, false, NULL)) return false;
    }
    return true;
}

static BuildTree *g_sort_bt;
static int build_kid_cmp(const void *a, const void *b) {
    uint32_t ia = *(const uint32_t *)a, ib = *(const uint32_t *)b;
    const BuildNode *x = &g_sort_bt->nodes[ia], *y = &g_sort_bt->nodes[ib];
    if (x->size != y->size) return x->size > y->size ? -1 : 1;
    return wcscmp(g_sort_bt->names + x->name_off, g_sort_bt->names + y->name_off);
}

static const TreeSnap *g_rank_snap;
static int rank_cmp(const void *a, const void *b) {
    uint32_t ia = *(const uint32_t *)a, ib = *(const uint32_t *)b;
    const TreeNode *x = &g_rank_snap->nodes[ia], *y = &g_rank_snap->nodes[ib];
    if (x->size != y->size) return x->size > y->size ? -1 : 1;
    return wcscmp(g_rank_snap->names + x->name_off, g_rank_snap->names + y->name_off);
}

/* Recompute sums bottom-up, sort changed sibling lists, and emit a flat immutable TreeSnap. */
typedef struct EmitCtx {
    BuildTree *bt;
    TreeSnap  *snap;
    uint32_t   next_node;
    uint32_t   next_file;
} EmitCtx;

static void build_totals(BuildTree *bt, uint32_t idx, uint64_t *files, uint64_t *dirs, uint64_t *bytes) {
    BuildNode *n = &bt->nodes[idx];
    if (n->group != 0) {
        if (n->group != 9) { (*files)++; *bytes += n->size; }
        else *bytes += n->size;
        return;
    }
    if (idx != 0) (*dirs)++;
    if (n->flags & TNODE_COMBINED) {
        *bytes += n->size;
        return;
    }
    uint64_t sum = 0;
    for (uint32_t k = 0; k < n->kid_count; k++) {
        uint32_t kid = n->kids[k];
        uint64_t cf = 0, cd = 0, cb = 0;
        build_totals(bt, kid, &cf, &cd, &cb);
        sum += bt->nodes[kid].size;
        *files += cf;
        *dirs += cd;
        *bytes += cb;
    }
    n->size = sum;
    if (n->needs_sort && n->kid_count > 1) {
        g_sort_bt = bt;
        qsort(n->kids, n->kid_count, sizeof *n->kids, build_kid_cmp);
    }
}

/* Emit children contiguously so parent->first_kid..first_kid+kid_count stays a flat slice. */
static void emit_kids(EmitCtx *ec, uint32_t b_idx, uint32_t s_idx) {
    const BuildNode *bn = &ec->bt->nodes[b_idx];
    TreeNode *sn = &ec->snap->nodes[s_idx];
    sn->file_first = ec->next_file;
    if (bn->kid_count == 0) {
        sn->first_kid = 0;
        sn->kid_count = 0;
        sn->file_end = ec->next_file;
        return;
    }
    uint32_t first = ec->next_node;
    ec->next_node += bn->kid_count;
    sn->first_kid = first;
    sn->kid_count = bn->kid_count;
    for (uint32_t k = 0; k < bn->kid_count; k++) {
        uint32_t bkid = bn->kids[k];
        const BuildNode *bkn = &ec->bt->nodes[bkid];
        uint32_t skid = first + k;
        ec->snap->nodes[skid] = (TreeNode){
            .name_off = bkn->name_off, .parent = s_idx, .id = bkn->id,
            .size = bkn->size, .mtime = bkn->mtime, .group = bkn->group, .flags = bkn->flags,
        };
    }
    for (uint32_t k = 0; k < bn->kid_count; k++) {
        uint32_t bkid = bn->kids[k];
        uint32_t skid = first + k;
        TreeNode *skn = &ec->snap->nodes[skid];
        if (skn->group == 0) {
            emit_kids(ec, bkid, skid);
        } else if (skn->group != 9) {
            skn->file_first = ec->next_file;
            skn->file_end = ec->next_file + 1;
            ec->snap->files[ec->next_file++] = skid;
        } else {
            skn->file_first = skn->file_end = ec->next_file;
        }
    }
    ec->snap->nodes[s_idx].file_end = ec->next_file;
}

static TreeSnap *build_finalize(BuildTree *bt, const wchar_t *root_path, uint32_t vol, uint64_t folder_id) {
    if (!bt->count || plat_atomic_get(bt->cancel)) return NULL;
    uint64_t files = 0, dirs = 0, bytes = 0;
    build_totals(bt, 0, &files, &dirs, &bytes);

    TreeSnap *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    plat_atomic_set(&s->refs, 1);
    s->root_path = w_dup(root_path);
    s->volume = vol;
    s->folder_id = folder_id;
    s->saved_at = (uint64_t)db_now();
    s->total_files = files;
    s->total_dirs = dirs;
    s->total_bytes = bytes;
    s->node_count = bt->count;
    s->name_len = bt->name_len;
    s->skipped = bt->skipped;
    s->combined = bt->combined;
    s->complete = bt->skipped == 0;
    s->nodes = calloc(bt->count, sizeof *s->nodes);
    s->names = malloc((size_t)bt->name_len * sizeof *s->names);
    s->files = files ? malloc((size_t)files * sizeof *s->files) : NULL;
    if (!s->root_path || !s->nodes || !s->names || (files && !s->files)) {
        treecache_snap_release(s);
        return NULL;
    }
    memcpy(s->names, bt->names, (size_t)bt->name_len * sizeof *s->names);
    const BuildNode *r = &bt->nodes[0];
    s->nodes[0] = (TreeNode){
        .name_off = r->name_off, .parent = TREE_NONE, .id = r->id,
        .size = r->size, .mtime = r->mtime, .group = 0, .flags = r->flags,
    };
    EmitCtx ec = { .bt = bt, .snap = s, .next_node = 1, .next_file = 0 };
    emit_kids(&ec, 0, 0);
    s->file_count = ec.next_file;
    if (s->file_count > 1) {
        g_rank_snap = s;
        qsort(s->files, s->file_count, sizeof *s->files, rank_cmp);
    }
    return s;
}

/* ---- incremental patch builder ------------------------------------------------------------------------------- */

typedef struct MovedSub {
    uint64_t id;
    uint32_t old_idx;
} MovedSub;

typedef struct MovedMap {
    MovedSub *slots;
    uint32_t  cap;
} MovedMap;

static void moved_free(MovedMap *m) { free(m->slots); memset(m, 0, sizeof *m); }

static bool moved_init(MovedMap *m, uint32_t cap) {
    uint32_t p = 64;
    while (p < cap * 2) p *= 2;
    m->slots = calloc(p, sizeof *m->slots);
    if (!m->slots) return false;
    m->cap = p;
    return true;
}

static void moved_put(MovedMap *m, uint64_t id, uint32_t old_idx) {
    if (!id || !m->slots) return;
    uint32_t mask = m->cap - 1;
    uint32_t h = (uint32_t)((id * 0x9E3779B97F4A7C15ull) >> 32) & mask;
    while (m->slots[h].id && m->slots[h].id != id) h = (h + 1) & mask;
    m->slots[h].id = id;
    m->slots[h].old_idx = old_idx;
}

static uint32_t moved_get(const MovedMap *m, uint64_t id) {
    if (!id || !m->slots) return TREE_NONE;
    uint32_t mask = m->cap - 1;
    uint32_t h = (uint32_t)((id * 0x9E3779B97F4A7C15ull) >> 32) & mask;
    while (m->slots[h].id) {
        if (m->slots[h].id == id) return m->slots[h].old_idx;
        h = (h + 1) & mask;
    }
    return TREE_NONE;
}

/* Collect old folder children of dirty parents so a folder moved/renamed between dirty parents keeps its subtree. */
static void collect_moved(const TreeSnap *old_snap, const DirtyBatch *batch, MovedMap *mm) {
    for (int i = 0; i < batch->count; i++) {
        uint32_t oi = treecache_find_rel(old_snap, batch->rels[i], NULL);
        if (oi == TREE_NONE || old_snap->nodes[oi].group != 0) continue;
        const TreeNode *on = &old_snap->nodes[oi];
        for (uint32_t k = 0; k < on->kid_count; k++) {
            uint32_t kid = on->first_kid + k;
            const TreeNode *kn = &old_snap->nodes[kid];
            if (kn->group != 0 || !kn->id || (kn->flags & TNODE_COMBINED)) continue;
            wchar_t *krel = treecache_node_rel_dup(old_snap, kid);
            if (!krel) continue;
            plat_path_fold(krel, (int)wcslen(krel));
            /* Never reuse an old subtree whose own contents were also dirty in this batch. */
            if (!dirty_is_exact(batch, krel) && !dirty_has_descendant(batch, krel))
                moved_put(mm, kn->id, kid);
            free(krel);
        }
    }
}

static bool patch_node(BuildTree *bt, uint32_t dst_idx, const TreeSnap *old_snap, uint32_t old_idx,
                       const wchar_t *abs_path, const wchar_t *rel_norm, int depth,
                       const DirtyBatch *batch, const MovedMap *mm) {
    if (plat_atomic_get(bt->cancel)) return false;
    const TreeNode *on = &old_snap->nodes[old_idx];
    bool exact = dirty_is_exact(batch, rel_norm);
    bool desc = dirty_has_descendant(batch, rel_norm);

    if (!exact && !desc) {
        return build_clone_sub(bt, dst_idx, old_snap, old_idx, true, NULL);
    }

    if ((on->flags & TNODE_COMBINED) || depth >= TREE_MAX_DEPTH) {
        bool p = false;
        bt->nodes[dst_idx].size = build_dirsize(bt, abs_path, &p);
        bt->nodes[dst_idx].flags = (uint8_t)(patched_attrs(bt, dst_idx, old_snap, old_idx) | TNODE_COMBINED | (p ? TNODE_PARTIAL : 0));
        bt->nodes[dst_idx].needs_sort = false;
        bt->combined++;
        return !plat_atomic_get(bt->cancel);
    }

    if (!exact && desc) {
        /* Only a descendant is dirty: copy direct children from old_snap and recurse only into affected kids. */
        bt->nodes[dst_idx].flags = (uint8_t)((on->flags & ~TC_RELEVANT_ATTRS) | patched_attrs(bt, dst_idx, old_snap, old_idx));
        bt->nodes[dst_idx].needs_sort = true;
        if (on->flags & TNODE_PARTIAL) bt->skipped++;
        for (uint32_t k = 0; k < on->kid_count && !plat_atomic_get(bt->cancel); k++) {
            uint32_t okid = on->first_kid + k;
            const TreeNode *okn = &old_snap->nodes[okid];
            const wchar_t *nm = old_snap->names + okn->name_off;
            uint32_t dkid = build_add_node(bt, dst_idx, nm, okn->id,
                                           okn->group == 0 && !(okn->flags & TNODE_COMBINED) ? 0 : okn->size,
                                           okn->mtime, okn->group, okn->flags);
            if (dkid == TREE_NONE) continue;
            if (okn->group == 0) {
                wchar_t *sub_rel = rel_norm[0] ? join2(rel_norm, nm) : w_dup(nm);
                if (sub_rel) plat_path_fold(sub_rel, (int)wcslen(sub_rel));
                wchar_t *sub_abs = join2(abs_path, nm);
                if (sub_rel && sub_abs)
                    patch_node(bt, dkid, old_snap, okid, sub_abs, sub_rel, depth + 1, batch, mm);
                free(sub_rel);
                free(sub_abs);
            }
        }
        return !plat_atomic_get(bt->cancel);
    }

    /* exact: re-read direct entries of this folder. */
    RawDir rd;
    if (!read_dir_fast(abs_path, bt->id_buf, TC_DIR_BUF_BYTES, bt->cancel, &rd)) {
        if (old_idx == 0) { raw_dir_free(&rd); return false; }
        if (rd.err != PLAT_ERR_OPERATION_ABORTED) {
            bt->skipped++;
            bt->nodes[dst_idx].flags |= TNODE_PARTIAL;
        }
        raw_dir_free(&rd);
        return !plat_atomic_get(bt->cancel);
    }
    bt->nodes[dst_idx].flags = (uint8_t)(patched_attrs(bt, dst_idx, old_snap, old_idx) | (rd.partial ? TNODE_PARTIAL : 0));
    bt->nodes[dst_idx].needs_sort = true;
    if (rd.partial) bt->skipped++;

    if (exact && old_idx == 0) {
        /* Root keeps its folder identity and attributes. */
    }
    /* Keep track of existing direct kids by name (case-insensitive) for fast matching. */
    uint32_t hcap = 16;
    while (hcap < on->kid_count * 2 + 8) hcap *= 2;
    uint32_t *ht = malloc((size_t)hcap * sizeof *ht);
    if (ht) {
        for (uint32_t i = 0; i < hcap; i++) ht[i] = TREE_NONE;
        uint32_t mask = hcap - 1;
        for (uint32_t k = 0; k < on->kid_count; k++) {
            uint32_t okid = on->first_kid + k;
            if (old_snap->nodes[okid].group == 9) continue;
            uint32_t h = hash_w_ci(old_snap->names + old_snap->nodes[okid].name_off) & mask;
            while (ht[h] != TREE_NONE) h = (h + 1) & mask;
            ht[h] = okid;
        }
    }

    uint64_t rest = 0;
    for (int i = 0; i < rd.count && !plat_atomic_get(bt->cancel); i++) {
        const RawEntry *e = &rd.items[i];
        bool is_dir = (e->attrs & PLAT_ATTR_DIRECTORY) != 0;
        if (bt->count >= TREE_MAX_NODES - 1) {
            if (!is_dir) rest += e->size;
            else {
                wchar_t *sub = join2(abs_path, e->name);
                bool p = false;
                rest += build_dirsize(bt, sub, &p);
                if (p) bt->nodes[dst_idx].flags |= TNODE_PARTIAL;
                free(sub);
            }
            bt->combined++;
            continue;
        }
        uint8_t g = is_dir ? 0 : treecache_group_of(e->name);
        uint8_t fl = node_flags_of_attrs(e->attrs);
        uint32_t dkid = build_add_node(bt, dst_idx, e->name, e->id, is_dir ? 0 : e->size, e->mtime, g, fl);
        if (dkid == TREE_NONE) { if (!is_dir) rest += e->size; bt->combined++; continue; }
        if (!is_dir) continue;

        /* Match existing direct folder child by name (+ file ID when both exist). */
        uint32_t match = TREE_NONE;
        if (ht) {
            uint32_t mask = hcap - 1;
            for (uint32_t h = hash_w_ci(e->name) & mask; ht[h] != TREE_NONE; h = (h + 1) & mask) {
                uint32_t okid = ht[h];
                const TreeNode *okn = &old_snap->nodes[okid];
                if (okn->group == 0 && !plat_path_cmp(old_snap->names + okn->name_off, e->name)) {
                    if (!e->id || !okn->id || e->id == okn->id) match = okid;
                    break;
                }
            }
        }
        wchar_t *sub_rel = rel_norm[0] ? join2(rel_norm, e->name) : w_dup(e->name);
        if (sub_rel) plat_path_fold(sub_rel, (int)wcslen(sub_rel));
        wchar_t *sub_abs = join2(abs_path, e->name);
        if (match != TREE_NONE && sub_rel && sub_abs) {
            patch_node(bt, dkid, old_snap, match, sub_abs, sub_rel, depth + 1, batch, mm);
        } else if (e->id && sub_rel && sub_abs) {
            uint32_t moved = moved_get(mm, e->id);
            if (moved != TREE_NONE && !dirty_is_exact(batch, sub_rel) && !dirty_has_descendant(batch, sub_rel))
                build_clone_sub(bt, dkid, old_snap, moved, true, NULL);
            else if (depth + 1 >= TREE_MAX_DEPTH || bt->count >= TREE_MAX_NODES - 1) {
                bool p = false;
                bt->nodes[dkid].size = build_dirsize(bt, sub_abs, &p);
                bt->nodes[dkid].flags |= TNODE_COMBINED | (p ? TNODE_PARTIAL : 0);
                bt->combined++;
            } else {
                build_scan_dir(bt, dkid, sub_abs, depth + 1);
            }
        } else if (sub_abs) {
            if (depth + 1 >= TREE_MAX_DEPTH || bt->count >= TREE_MAX_NODES - 1) {
                bool p = false;
                bt->nodes[dkid].size = build_dirsize(bt, sub_abs, &p);
                bt->nodes[dkid].flags |= TNODE_COMBINED | (p ? TNODE_PARTIAL : 0);
                bt->combined++;
            } else {
                build_scan_dir(bt, dkid, sub_abs, depth + 1);
            }
        }
        free(sub_rel);
        free(sub_abs);
    }
    free(ht);
    raw_dir_free(&rd);
    if (rest > 0) {
        if (bt->nodes[dst_idx].kid_count > 0) {
            uint32_t k = build_add_node(bt, dst_idx, L"Other items", 0, rest, 0, 9, TNODE_COMBINED);
            if (k == TREE_NONE) { bt->nodes[dst_idx].size += rest; bt->nodes[dst_idx].flags |= TNODE_COMBINED; }
        } else {
            bt->nodes[dst_idx].size += rest;
            bt->nodes[dst_idx].flags |= TNODE_COMBINED;
        }
    }
    return !plat_atomic_get(bt->cancel);
}

/* ---- offline reconciliation (verify cached snapshot against live disk metadata) ------------------------------ */

typedef struct VerifyCtx {
    const TreeSnap *snap;
    void           *id_buf;
    PlatAtomic     *cancel;
    DirtyBatch      dirty;
    bool            root_gone;
    uint32_t        root_err;
} VerifyCtx;

static void verify_dir(VerifyCtx *vc, uint32_t idx, const wchar_t *abs_path, const wchar_t *rel_norm) {
    if (vc->dirty.full || vc->root_gone || plat_atomic_get(vc->cancel)) return;
    const TreeNode *n = &vc->snap->nodes[idx];
    if (n->flags & TNODE_COMBINED) {
        DirSize ds;
        if (dirsize_scan(abs_path, vc->cancel, NULL, NULL, &ds) != DIRSIZE_OK || ds.bytes != n->size)
            dirty_add(&vc->dirty, rel_norm);
        return;
    }
    RawDir rd;
    if (!read_dir_fast(abs_path, vc->id_buf, TC_DIR_BUF_BYTES, vc->cancel, &rd)) {
        if (rd.err == PLAT_ERR_OPERATION_ABORTED) { raw_dir_free(&rd); return; }
        if (idx == 0) { vc->root_gone = true; vc->root_err = rd.err; }
        else if (!(n->flags & TNODE_PARTIAL)) dirty_add(&vc->dirty, rel_norm);
        raw_dir_free(&rd);
        return;
    }

    uint32_t expected = 0;
    bool has_combined_kid = false;
    for (uint32_t k = 0; k < n->kid_count; k++) {
        if (vc->snap->nodes[n->first_kid + k].group == 9) has_combined_kid = true;
        else expected++;
    }
    if (has_combined_kid || (uint32_t)rd.count != expected || (rd.partial && !(n->flags & TNODE_PARTIAL))) {
        dirty_add(&vc->dirty, rel_norm);
        raw_dir_free(&rd);
        return;
    }
    if (expected == 0) { raw_dir_free(&rd); return; }

    uint32_t hcap = 16;
    while (hcap < expected * 2) hcap *= 2;
    uint32_t *ht = malloc((size_t)hcap * sizeof *ht);
    if (!ht) { vc->dirty.full = true; raw_dir_free(&rd); return; }
    for (uint32_t i = 0; i < hcap; i++) ht[i] = TREE_NONE;
    uint32_t mask = hcap - 1;
    for (uint32_t k = 0; k < n->kid_count; k++) {
        uint32_t kid = n->first_kid + k;
        if (vc->snap->nodes[kid].group == 9) continue;
        uint32_t h = hash_w_ci(vc->snap->names + vc->snap->nodes[kid].name_off) & mask;
        while (ht[h] != TREE_NONE) h = (h + 1) & mask;
        ht[h] = kid;
    }

    bool changed = false;
    for (int i = 0; i < rd.count && !changed; i++) {
        const RawEntry *e = &rd.items[i];
        uint32_t match = TREE_NONE;
        for (uint32_t h = hash_w_ci(e->name) & mask; ht[h] != TREE_NONE; h = (h + 1) & mask) {
            uint32_t kid = ht[h];
            if (!wcscmp(vc->snap->names + vc->snap->nodes[kid].name_off, e->name)) { match = kid; break; }
        }
        if (match == TREE_NONE) { changed = true; break; }
        const TreeNode *kn = &vc->snap->nodes[match];
        bool is_dir = (e->attrs & PLAT_ATTR_DIRECTORY) != 0;
        if (is_dir != (kn->group == 0)) { changed = true; break; }
        if (e->id && kn->id && e->id != kn->id) { changed = true; break; }
        if ((node_flags_of_attrs(e->attrs) & TC_RELEVANT_ATTRS) != (kn->flags & TC_RELEVANT_ATTRS)) {
            changed = true; break;
        }
        if (!is_dir && (e->size != kn->size || e->mtime != kn->mtime)) { changed = true; break; }
    }
    if (changed) {
        dirty_add(&vc->dirty, rel_norm);
        free(ht);
        raw_dir_free(&rd);
        return;
    }

    /* Direct entries matched: descend into every subfolder to catch deep in-place edits. */
    for (int i = 0; i < rd.count && !vc->dirty.full && !plat_atomic_get(vc->cancel); i++) {
        const RawEntry *e = &rd.items[i];
        if (!(e->attrs & PLAT_ATTR_DIRECTORY)) continue;
        uint32_t match = TREE_NONE;
        for (uint32_t h = hash_w_ci(e->name) & mask; ht[h] != TREE_NONE; h = (h + 1) & mask) {
            uint32_t kid = ht[h];
            if (!wcscmp(vc->snap->names + vc->snap->nodes[kid].name_off, e->name)) { match = kid; break; }
        }
        if (match == TREE_NONE) continue;
        wchar_t *sub_rel = rel_norm[0] ? join2(rel_norm, e->name) : w_dup(e->name);
        if (sub_rel) plat_path_fold(sub_rel, (int)wcslen(sub_rel));
        wchar_t *sub_abs = join2(abs_path, e->name);
        if (sub_rel && sub_abs) verify_dir(vc, match, sub_abs, sub_rel);
        free(sub_rel);
        free(sub_abs);
    }
    free(ht);
    raw_dir_free(&rd);
}

/* ---- binary disk cache (.ctree under db_state_dir()\treecache) ----------------------------------------------- */

typedef struct DiskHeader {
    char     magic[8];
    uint32_t version;
    uint32_t volume;
    uint64_t folder_id;
    uint64_t saved_at;
    uint64_t total_files;
    uint64_t total_dirs;
    uint64_t total_bytes;
    uint32_t node_count;
    uint32_t file_count;
    uint32_t name_len;
    uint32_t skipped;
    uint32_t combined;
    uint32_t root_len;          /* wchar_t count including NUL */
    uint32_t complete;
    uint32_t reserved;
    uint64_t checksum;          /* FNV-1a 64 over payload after header */
} DiskHeader;

static bool disk_dir(wchar_t *out, int cap) {
    wchar_t base[1024];
    db_cache_dir(base, countof(base));
    if (!base[0]) return false;
    return path_join(out, cap, base, L"treecache");
}

static bool disk_file(uint32_t vol, uint64_t folder_id, wchar_t *out, int cap) {
    if (!vol || !folder_id) return false;
    wchar_t dir[1024], name[64];
    if (!disk_dir(dir, countof(dir))) return false;
    _snwprintf(name, countof(name), L"%08x-%016llx.ctree", vol, (unsigned long long)folder_id);
    return path_join(out, cap, dir, name);
}

typedef struct DiskRec {
    wchar_t *path;
    uint64_t mtime;
    uint64_t size;
} DiskRec;

static int disk_rec_cmp(const void *a, const void *b) {
    const DiskRec *x = a, *y = b;
    return x->mtime == y->mtime ? 0 : x->mtime > y->mtime ? -1 : 1;   /* newest first */
}

static void disk_prune(void) {
    wchar_t dir[1024];
    if (!disk_dir(dir, countof(dir))) return;
    PlatDir *d = plat_dir_open(dir, PLAT_DIR_LARGE_FETCH);
    if (!d) return;
    DiskRec *list = NULL;
    int count = 0, cap = 0;
    PlatDirEntry e;
    while (plat_dir_next(d, &e)) {
        if (e.attrs & PLAT_ATTR_DIRECTORY) continue;
        size_t len = wcslen(e.name);
        if (len < 7 || _wcsicmp(e.name + len - 6, L".ctree") != 0) continue;
        if (count == cap) {
            int nc = cap ? cap * 2 : 32;
            DiskRec *nl = realloc(list, (size_t)nc * sizeof *nl);
            if (!nl) break;
            list = nl;
            cap = nc;
        }
        wchar_t *full = join2(dir, e.name);
        if (full) list[count++] = (DiskRec){ full, e.written, e.size };
    }
    plat_dir_close(d);
    if (count > 1) qsort(list, (size_t)count, sizeof *list, disk_rec_cmp);
    uint64_t total = 0;
    for (int i = 0; i < count; i++) {
        total += list[i].size;
        if (i >= TC_MAX_DISK_FILES || total > TC_MAX_DISK_BYTES) plat_delete_file(list[i].path);
        free(list[i].path);
    }
    free(list);
}

static bool disk_save(const TreeSnap *s) {
    if (!s || !s->volume || !s->folder_id) return false;
    DbStatus st = db_status();
    if (st == DB_CLOSED || st == DB_NOT_SAVED) return false;
    wchar_t dir[1024], path[1024], tmp[1040];
    if (!disk_dir(dir, countof(dir)) || !disk_file(s->volume, s->folder_id, path, countof(path))) return false;
    plat_make_dirs(dir);
    _snwprintf(tmp, countof(tmp), L"%ls.tmp", path);

    uint32_t root_len = (uint32_t)wcslen(s->root_path) + 1;
    uint64_t h = 14695981039346656037ull;
    h = fnv1a_bytes(s->root_path, (size_t)root_len * sizeof(wchar_t), h);
    h = fnv1a_bytes(s->nodes, (size_t)s->node_count * sizeof(TreeNode), h);
    if (s->file_count) h = fnv1a_bytes(s->files, (size_t)s->file_count * sizeof(uint32_t), h);
    h = fnv1a_bytes(s->names, (size_t)s->name_len * sizeof(wchar_t), h);

    DiskHeader hdr = {
        .version = TC_VERSION, .volume = s->volume, .folder_id = s->folder_id, .saved_at = s->saved_at,
        .total_files = s->total_files, .total_dirs = s->total_dirs, .total_bytes = s->total_bytes,
        .node_count = s->node_count, .file_count = s->file_count, .name_len = s->name_len,
        .skipped = s->skipped, .combined = s->combined, .root_len = root_len, .complete = s->complete ? 1u : 0u,
        .checksum = h,
    };
    memcpy(hdr.magic, TC_MAGIC, 8);

    PlatFile *f = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    if (!f) return false;
    bool ok = plat_file_write_all(f, &hdr, sizeof hdr) &&
              plat_file_write_all(f, s->root_path, (size_t)root_len * sizeof(wchar_t)) &&
              plat_file_write_all(f, s->nodes, (size_t)s->node_count * sizeof(TreeNode)) &&
              (!s->file_count || plat_file_write_all(f, s->files, (size_t)s->file_count * sizeof(uint32_t))) &&
              plat_file_write_all(f, s->names, (size_t)s->name_len * sizeof(wchar_t)) &&
              plat_file_flush(f);
    plat_file_close(f);
    if (!ok) { plat_delete_file(tmp); return false; }
    if (plat_replace_file(path, tmp) != PLAT_ERR_SUCCESS) {
        if (!plat_move(tmp, path, PLAT_MOVE_REPLACE)) { plat_delete_file(tmp); return false; }
    }
    disk_prune();
    return true;
}

static bool validate_snap(const TreeSnap *s) {
    if (s->node_count == 0 || s->node_count > TREE_MAX_NODES) return false;
    if (s->file_count > s->node_count || s->name_len == 0 || s->name_len > TC_MAX_NAME_CHARS) return false;
    if (s->names[s->name_len - 1] != 0) return false;
    if (s->nodes[0].parent != TREE_NONE || s->nodes[0].group != 0) return false;
    for (uint32_t i = 0; i < s->node_count; i++) {
        const TreeNode *n = &s->nodes[i];
        if (n->name_off >= s->name_len) return false;
        if (n->group > 9) return false;
        if (n->parent != TREE_NONE && n->parent >= s->node_count) return false;
        if (n->kid_count > 0 && (n->first_kid >= s->node_count || n->kid_count > s->node_count - n->first_kid))
            return false;
        if (n->file_first > s->file_count || n->file_end > s->file_count || n->file_first > n->file_end)
            return false;
    }
    for (uint32_t i = 0; i < s->file_count; i++)
        if (s->files[i] >= s->node_count) return false;
    return true;
}

static TreeSnap *disk_load(const wchar_t *root_path, uint32_t vol, uint64_t folder_id) {
    wchar_t path[1024];
    if (!disk_file(vol, folder_id, path, countof(path))) return NULL;
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_OPEN_SEQUENTIAL);
    if (!f) return NULL;
    DiskHeader hdr;
    if (!plat_file_read_all(f, &hdr, sizeof hdr) || memcmp(hdr.magic, TC_MAGIC, 8) != 0 ||
        hdr.version != TC_VERSION || hdr.volume != vol || hdr.folder_id != folder_id ||
        hdr.node_count == 0 || hdr.node_count > TREE_MAX_NODES || hdr.file_count > hdr.node_count ||
        hdr.name_len == 0 || hdr.name_len > TC_MAX_NAME_CHARS || hdr.root_len == 0 || hdr.root_len > 32768) {
        plat_file_close(f);
        plat_delete_file(path);
        return NULL;
    }
    wchar_t *stored_root = malloc((size_t)hdr.root_len * sizeof(wchar_t));
    TreeSnap *s = calloc(1, sizeof *s);
    if (!stored_root || !s) { free(stored_root); free(s); plat_file_close(f); return NULL; }
    plat_atomic_set(&s->refs, 1);
    s->root_path = w_dup(root_path);
    s->volume = vol;
    s->folder_id = folder_id;
    s->saved_at = hdr.saved_at;
    s->total_files = hdr.total_files;
    s->total_dirs = hdr.total_dirs;
    s->total_bytes = hdr.total_bytes;
    s->node_count = hdr.node_count;
    s->file_count = hdr.file_count;
    s->name_len = hdr.name_len;
    s->skipped = hdr.skipped;
    s->combined = hdr.combined;
    s->complete = hdr.complete != 0;
    s->nodes = malloc((size_t)s->node_count * sizeof(TreeNode));
    s->files = s->file_count ? malloc((size_t)s->file_count * sizeof(uint32_t)) : NULL;
    s->names = malloc((size_t)s->name_len * sizeof(wchar_t));

    bool ok = s->root_path && s->nodes && s->names && (!s->file_count || s->files) &&
              plat_file_read_all(f, stored_root, (size_t)hdr.root_len * sizeof(wchar_t)) &&
              plat_file_read_all(f, s->nodes, (size_t)s->node_count * sizeof(TreeNode)) &&
              (!s->file_count || plat_file_read_all(f, s->files, (size_t)s->file_count * sizeof(uint32_t))) &&
              plat_file_read_all(f, s->names, (size_t)s->name_len * sizeof(wchar_t));
    plat_file_close(f);
    if (ok) {
        uint64_t h = 14695981039346656037ull;
        h = fnv1a_bytes(stored_root, (size_t)hdr.root_len * sizeof(wchar_t), h);
        h = fnv1a_bytes(s->nodes, (size_t)s->node_count * sizeof(TreeNode), h);
        if (s->file_count) h = fnv1a_bytes(s->files, (size_t)s->file_count * sizeof(uint32_t), h);
        h = fnv1a_bytes(s->names, (size_t)s->name_len * sizeof(wchar_t), h);
        ok = (h == hdr.checksum) && validate_snap(s);
    }
    free(stored_root);
    if (!ok) {
        treecache_snap_release(s);
        plat_delete_file(path);
        return NULL;
    }
    return s;
}

void treecache_clear_disk(void) {
    wchar_t dir[1024];
    if (!disk_dir(dir, countof(dir))) return;
    PlatDir *d = plat_dir_open(dir, PLAT_DIR_LARGE_FETCH);
    if (!d) return;
    PlatDirEntry e;
    while (plat_dir_next(d, &e)) {
        if (e.attrs & PLAT_ATTR_DIRECTORY) continue;
        wchar_t *full = join2(dir, e.name);
        if (full) { plat_delete_file(full); free(full); }
    }
    plat_dir_close(d);
}

/* ---- cache table, worker and watcher ------------------------------------------------------------------------- */

typedef struct CacheEntry {
    wchar_t   *disp;            /* normalized display path */
    wchar_t   *norm;            /* lower-cased normalized path */
    uint32_t   volume;
    uint64_t   folder_id;
    bool       local;           /* SIZE_PLACE_LOCAL: persisted and watched */
    TreeState  state;
    uint64_t   revision;
    uint64_t   last_used;
    TreeSnap  *snap;
    bool       from_disk;
    bool       verified;
    bool       verifying;
    bool       updating;
    bool       tried_disk;
    bool       need_load;
    bool       need_verify;
    bool       force_full;
    bool       full_dirty;
    bool       working;
    bool       watched;
    bool       want_watch;
    bool       drop_watch;
    PlatWatch *new_watch;       /* handed from worker to watcher under TC.lock */
    DirtyBatch dirty;
    uint64_t   dirty_first_ms;
    uint64_t   dirty_last_ms;
    PlatAtomic cancel;
    PlatAtomic64 prog_files, prog_dirs, prog_bytes;
    uint32_t   error;
    bool       evicted;         /* removed from TC.entries; freed once worker and watcher release it */
    bool       released;        /* no view shows it: no watch until the next request */
} CacheEntry;

typedef struct WatchSlot {
    CacheEntry *entry;
    PlatWatch  *pw;
} WatchSlot;

static struct {
    PlatLock   lock;
    PlatCond   cond;
    PlatEvent *ctrl_ev;
    PlatThread *worker;
    PlatThread *watcher;
    bool       running;
    bool       stopping;
    void     (*wake)(void);
    CacheEntry *entries[TC_MAX_MEM];
    int        count;
    TreeStats  stats;
} TC = { .lock = PLAT_LOCK_INIT, .cond = PLAT_COND_INIT };

static void notify_ui(void) {
    if (TC.wake) TC.wake();
}

static void entry_free(CacheEntry *e) {
    if (!e) return;
    treecache_snap_release(e->snap);
    dirty_free(&e->dirty);
    free(e->disp);
    free(e->norm);
    if (e->new_watch) plat_watch_close(e->new_watch);
    free(e);
}

static CacheEntry *find_norm(const wchar_t *norm) {
    for (int i = 0; i < TC.count; i++)
        if (!wcscmp(TC.entries[i]->norm, norm)) return TC.entries[i];
    return NULL;
}

static void evict_one_locked(void) {
    int victim = -1;
    for (int i = 0; i < TC.count; i++) {
        CacheEntry *e = TC.entries[i];
        if (e->working) continue;
        if (victim < 0 || e->last_used < TC.entries[victim]->last_used) victim = i;
    }
    if (victim < 0) return;
    CacheEntry *e = TC.entries[victim];
    e->evicted = true;
    e->drop_watch = true;
    e->want_watch = false;
    plat_atomic_set(&e->cancel, 1);
    TC.entries[victim] = TC.entries[--TC.count];
    if (!e->watched && !e->new_watch) entry_free(e);
    else if (TC.ctrl_ev) plat_event_set(TC.ctrl_ev);
}

static bool entry_due(const CacheEntry *e, uint64_t now) {
    if (e->working || e->evicted) return false;
    if (e->force_full || e->need_load || e->need_verify) return true;
    if (e->full_dirty || e->dirty.full || e->dirty.count > 0) {
        if (now - e->dirty_last_ms >= TC_DEBOUNCE_MS) return true;
        if (now - e->dirty_first_ms >= TC_MAX_WAIT_MS) return true;
    }
    return false;
}

static uint32_t next_wait_ms_locked(uint64_t now) {
    uint32_t best = 5000u;
    for (int i = 0; i < TC.count; i++) {
        const CacheEntry *e = TC.entries[i];
        if (e->working) continue;
        if (e->force_full || e->need_load || e->need_verify) return 0;
        if (e->full_dirty || e->dirty.full || e->dirty.count > 0) {
            uint64_t d1 = now - e->dirty_last_ms;
            uint64_t d2 = now - e->dirty_first_ms;
            uint32_t w1 = d1 >= TC_DEBOUNCE_MS ? 0 : (uint32_t)(TC_DEBOUNCE_MS - d1);
            uint32_t w2 = d2 >= TC_MAX_WAIT_MS ? 0 : (uint32_t)(TC_MAX_WAIT_MS - d2);
            uint32_t w = w1 < w2 ? w1 : w2;
            if (w < best) best = w;
        }
    }
    return best;
}

/* Hand off a freshly created watch to the watcher thread (must hold TC.lock). */
static void attach_watch_locked(CacheEntry *e, PlatWatch *pw) {
    if (!pw) return;
    if (e->evicted || e->released || TC.stopping) { plat_watch_close(pw); return; }
    if (e->new_watch) plat_watch_close(e->new_watch);
    e->new_watch = pw;
    e->want_watch = true;
    e->drop_watch = false;
    e->watched = true;
    if (TC.ctrl_ev) plat_event_set(TC.ctrl_ev);
}

static PlatWatch *start_watch_for(const wchar_t *disp) {
    wchar_t api[32768];
    if (wcslen(disp) > 32750) return NULL;
    path_for_api(api, countof(api), disp);
    return plat_watch_items_start(api, true,
                                  PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME | PLAT_WATCH_SIZE | PLAT_WATCH_WRITE,
                                  TC_WATCH_BYTES);
}

static void record_dirty_locked(CacheEntry *e, const wchar_t *rel_norm, bool full) {
    uint64_t now = now_ms();
    if (!e->full_dirty && !e->dirty.full && e->dirty.count == 0) e->dirty_first_ms = now;
    e->dirty_last_ms = now;
    if (full) e->full_dirty = true;
    else dirty_add(&e->dirty, rel_norm);
}

static void run_entry_job(CacheEntry *e) {
    wchar_t *disp = NULL;
    bool local = false, do_load = false, do_full = false, do_verify = false, do_patch = false;
    bool need_watch = false;
    TreeSnap *old_snap = NULL;
    DirtyBatch batch = { 0 };
    uint32_t old_vol = 0;
    uint64_t old_id = 0;

    plat_lock(&TC.lock);
    disp = w_dup(e->disp);
    local = e->local;
    old_vol = e->volume;
    old_id = e->folder_id;
    need_watch = local && !e->released && !e->watched && !e->new_watch;
    if (e->need_load) {
        do_load = true;
        e->need_load = false;
    } else if (e->force_full || !e->snap || e->full_dirty || e->dirty.full) {
        do_full = true;
        e->force_full = false;
        e->full_dirty = false;
        e->need_verify = false;
        dirty_free(&e->dirty);
        if (e->snap) { old_snap = e->snap; snap_retain(old_snap); e->updating = true; }
        else { e->state = TREE_SCANNING; e->updating = false; }
        plat_atomic_set64(&e->prog_files, 0);
        plat_atomic_set64(&e->prog_dirs, 0);
        plat_atomic_set64(&e->prog_bytes, 0);
    } else if (e->need_verify && e->snap) {
        do_verify = true;
        e->need_verify = false;
        e->verifying = true;
        old_snap = e->snap;
        snap_retain(old_snap);
        /* Keep any dirty paths that arrived before verify started to fold into the post-verify patch. */
        batch = e->dirty;
        memset(&e->dirty, 0, sizeof e->dirty);
    } else if (e->dirty.count > 0 && e->snap) {
        do_patch = true;
        e->updating = true;
        old_snap = e->snap;
        snap_retain(old_snap);
        batch = e->dirty;
        memset(&e->dirty, 0, sizeof e->dirty);
    }
    e->revision++;
    plat_unlock(&TC.lock);
    notify_ui();

    if (!disp) {
        treecache_snap_release(old_snap);
        dirty_free(&batch);
        return;
    }

    uint32_t vol = 0, id_err = 0;
    uint64_t fid = 0;
    bool have_id = read_root_id(disp, &vol, &fid, &id_err);

    /* Ensure we have a live watch BEFORE reading/verifying so changes during the pass are never missed. */
    PlatWatch *fresh_pw = NULL;
    if (local && have_id && need_watch && !plat_atomic_get(&e->cancel)) {
        fresh_pw = start_watch_for(disp);
        if (fresh_pw) {
            plat_lock(&TC.lock);
            attach_watch_locked(e, fresh_pw);
            plat_unlock(&TC.lock);
        }
    }

    /* Stage 1: disk cache load (never touches subdirectories). */
    if (do_load) {
        TreeSnap *loaded = NULL;
        if (local && have_id && vol && fid) loaded = disk_load(disp, vol, fid);
        plat_lock(&TC.lock);
        e->tried_disk = true;
        e->volume = vol;
        e->folder_id = fid;
        if (loaded && !plat_atomic_get(&e->cancel)) {
            treecache_snap_release(e->snap);
            e->snap = loaded;
            e->state = TREE_READY;
            e->from_disk = true;
            e->verified = false;
            e->verifying = local;
            e->need_verify = local;
            e->updating = false;
            e->error = 0;
            TC.stats.disk_loads++;
            loaded = NULL;
        } else if (!plat_atomic_get(&e->cancel)) {
            if (!have_id) {
                e->state = TREE_FAILED;
                e->error = id_err ? id_err : PLAT_ERR_PATH_NOT_FOUND;
            } else {
                e->state = TREE_SCANNING;
                e->force_full = true;
            }
        }
        e->revision++;
        plat_unlock(&TC.lock);
        treecache_snap_release(loaded);
        free(disp);
        notify_ui();
        return;
    }

    void *id_buf = malloc(TC_DIR_BUF_BYTES);
    if (!id_buf || !have_id) {
        plat_lock(&TC.lock);
        if (!plat_atomic_get(&e->cancel)) {
            if (!have_id && !old_snap) {
                e->state = TREE_FAILED;
                e->error = id_err ? id_err : PLAT_ERR_PATH_NOT_FOUND;
            } else if (!have_id && old_snap) {
                treecache_snap_release(e->snap);
                e->snap = NULL;
                e->state = TREE_FAILED;
                e->error = id_err ? id_err : PLAT_ERR_PATH_NOT_FOUND;
            }
            e->verifying = false;
            e->updating = false;
            e->revision++;
        }
        plat_unlock(&TC.lock);
        free(id_buf);
        treecache_snap_release(old_snap);
        dirty_free(&batch);
        free(disp);
        notify_ui();
        return;
    }

    /* If the folder at this path was replaced with a different folder ID, discard old_snap and full scan. */
    if (old_snap && (do_verify || do_patch) && old_vol && old_id && (vol != old_vol || fid != old_id)) {
        do_verify = false;
        do_patch = false;
        do_full = true;
        dirty_free(&batch);
    }

    bool bg = (do_verify || do_patch) && !do_full;
    if (bg) plat_thread_priority(NULL, PLAT_PRIORITY_BACKGROUND_BEGIN);

    TreeSnap *result = NULL;
    bool verify_ok = false, verify_root_gone = false;
    uint32_t verify_err = 0;

    if (do_verify && old_snap) {
        VerifyCtx vc = { .snap = old_snap, .id_buf = id_buf, .cancel = &e->cancel, .dirty = batch };
        memset(&batch, 0, sizeof batch);
        verify_dir(&vc, 0, disp, L"");
        if (!plat_atomic_get(&e->cancel)) {
            plat_lock(&TC.lock);
            TC.stats.verify_runs++;
            plat_unlock(&TC.lock);
            if (vc.root_gone) {
                verify_root_gone = true;
                verify_err = vc.root_err;
            } else if (vc.dirty.full) {
                plat_lock(&TC.lock);
                TC.stats.verify_dirty++;
                plat_unlock(&TC.lock);
                do_full = true;
            } else if (vc.dirty.count > 0) {
                plat_lock(&TC.lock);
                TC.stats.verify_dirty++;
                plat_unlock(&TC.lock);
                batch = vc.dirty;
                memset(&vc.dirty, 0, sizeof vc.dirty);
                do_patch = true;
            } else {
                plat_lock(&TC.lock);
                TC.stats.verify_clean++;
                plat_unlock(&TC.lock);
                verify_ok = true;
            }
        }
        dirty_free(&vc.dirty);
    }

    if (do_patch && old_snap && !plat_atomic_get(&e->cancel)) {
        BuildTree bt = { .id_buf = id_buf, .cancel = &e->cancel };
        MovedMap mm = { 0 };
        moved_init(&mm, (uint32_t)batch.count * 4u + 16u);
        collect_moved(old_snap, &batch, &mm);
        uint32_t root = build_add_node(&bt, TREE_NONE, path_leaf(disp), fid, 0, 0, 0, 0);
        if (root != TREE_NONE && patch_node(&bt, root, old_snap, 0, disp, L"", 0, &batch, &mm)) {
            result = build_finalize(&bt, disp, vol, fid);
        }
        moved_free(&mm);
        build_free(&bt);
        if (result) {
            plat_lock(&TC.lock);
            TC.stats.patch_scans++;
            plat_unlock(&TC.lock);
        } else if (!plat_atomic_get(&e->cancel)) {
            do_full = true;
        }
    }

    if (do_full && !verify_root_gone && !plat_atomic_get(&e->cancel)) {
        BuildTree bt = {
            .id_buf = id_buf, .cancel = &e->cancel,
            .out_files = &e->prog_files, .out_dirs = &e->prog_dirs, .out_bytes = &e->prog_bytes
        };
        uint32_t root = build_add_node(&bt, TREE_NONE, path_leaf(disp), fid, 0, 0, 0, 0);
        if (root != TREE_NONE && build_scan_dir(&bt, root, disp, 0)) {
            result = build_finalize(&bt, disp, vol, fid);
        }
        build_free(&bt);
        if (result) {
            plat_lock(&TC.lock);
            TC.stats.full_scans++;
            plat_unlock(&TC.lock);
        }
    }

    if (bg) plat_thread_priority(NULL, PLAT_PRIORITY_BACKGROUND_END);

    bool saved = false;
    if (result && local && !plat_atomic_get(&e->cancel)) {
        saved = disk_save(result);
    }

    plat_lock(&TC.lock);
    if (saved) TC.stats.disk_saves++;
    if (!plat_atomic_get(&e->cancel) && !e->evicted) {
        e->volume = vol;
        e->folder_id = fid;
        if (verify_root_gone) {
            treecache_snap_release(e->snap);
            e->snap = NULL;
            e->state = TREE_FAILED;
            e->error = verify_err ? verify_err : PLAT_ERR_PATH_NOT_FOUND;
            e->verified = false;
        } else if (result) {
            treecache_snap_release(e->snap);
            e->snap = result;
            result = NULL;
            e->state = TREE_READY;
            e->from_disk = false;
            e->error = 0;
            e->verified = e->watched && !e->full_dirty && !e->dirty.full && e->dirty.count == 0;
        } else if (verify_ok) {
            e->state = TREE_READY;
            e->verified = e->watched && !e->full_dirty && !e->dirty.full && e->dirty.count == 0;
        } else if (!e->snap) {
            e->state = TREE_FAILED;
            e->error = plat_last_error();
        }
    }
    e->verifying = false;
    e->updating = false;
    e->revision++;
    plat_unlock(&TC.lock);

    treecache_snap_release(result);
    treecache_snap_release(old_snap);
    dirty_free(&batch);
    free(id_buf);
    free(disp);
    notify_ui();
}

static unsigned worker_main(void *arg) {
    (void)arg;
    for (;;) {
        CacheEntry *picked = NULL;
        plat_lock(&TC.lock);
        while (!TC.stopping) {
            uint64_t now = now_ms();
            int best = -1;
            for (int i = 0; i < TC.count; i++) {
                CacheEntry *e = TC.entries[i];
                if (!entry_due(e, now)) continue;
                if (best < 0) { best = i; continue; }
                CacheEntry *b = TC.entries[best];
                /* Loads and manual rescans first, then most recently used. */
                int pe = (e->need_load || e->force_full) ? 2 : e->need_verify ? 1 : 0;
                int pb = (b->need_load || b->force_full) ? 2 : b->need_verify ? 1 : 0;
                if (pe > pb || (pe == pb && e->last_used > b->last_used)) best = i;
            }
            if (best >= 0) {
                picked = TC.entries[best];
                picked->working = true;
                plat_atomic_set(&picked->cancel, 0);
                break;
            }
            uint32_t wait_ms = next_wait_ms_locked(now);
            plat_cond_wait(&TC.cond, &TC.lock, wait_ms);
        }
        bool stop = TC.stopping;
        plat_unlock(&TC.lock);
        if (stop || !picked) break;

        run_entry_job(picked);

        plat_lock(&TC.lock);
        picked->working = false;
        bool drop = picked->evicted && !picked->watched && !picked->new_watch;
        plat_unlock(&TC.lock);
        if (drop) entry_free(picked);
    }
    return 0;
}

static void watcher_close_slot(WatchSlot *s) {
    if (s->pw) plat_watch_close(s->pw);
    s->pw = NULL;
    CacheEntry *e = s->entry;
    s->entry = NULL;
    if (!e) return;
    bool free_it = false;
    plat_lock(&TC.lock);
    e->watched = false;
    e->verified = false;
    e->drop_watch = false;
    if (e->evicted && !e->working && !e->new_watch) free_it = true;
    plat_unlock(&TC.lock);
    if (free_it) entry_free(e);
}

static unsigned watcher_main(void *arg) {
    (void)arg;
    WatchSlot slots[TC_MAX_WATCH] = { 0 };
    for (;;) {
        bool wake_worker = false;
        plat_lock(&TC.lock);
        plat_event_reset(TC.ctrl_ev);   /* first: the loops below open the lock, and a signal of that time must stay */
        bool stop = TC.stopping;
        /* Close evicted or dropped slots. */
        for (int i = 0; i < TC_MAX_WATCH; i++) {
            if (slots[i].entry && (stop || slots[i].entry->drop_watch || slots[i].entry->evicted)) {
                PlatWatch *old = slots[i].pw;
                CacheEntry *oe = slots[i].entry;
                slots[i].pw = NULL;
                slots[i].entry = NULL;
                oe->watched = false;
                oe->drop_watch = false;
                if (!oe->evicted) oe->verified = false;
                bool free_oe = oe->evicted && !oe->working && !oe->new_watch;
                plat_unlock(&TC.lock);
                if (old) plat_watch_close(old);
                if (free_oe) entry_free(oe);
                plat_lock(&TC.lock);
            }
        }
        /* Adopt any newly created watch handles from the worker. */
        if (!stop) {
            for (int i = 0; i < TC.count; i++) {
                CacheEntry *e = TC.entries[i];
                if (!e->new_watch) continue;
                if (e->released) {      /* the view closed before the watch got here */
                    plat_watch_close(e->new_watch);
                    e->new_watch = NULL;
                    e->watched = e->verified = e->drop_watch = false;
                    continue;
                }
                int free_slot = -1, lru = 0;
                for (int k = 0; k < TC_MAX_WATCH; k++) {
                    if (slots[k].entry == e) { free_slot = k; break; }
                    if (!slots[k].entry && free_slot < 0) free_slot = k;
                    if (slots[k].entry && slots[lru].entry && slots[k].entry->last_used < slots[lru].entry->last_used)
                        lru = k;
                }
                if (free_slot < 0) free_slot = lru;
                if (slots[free_slot].entry && slots[free_slot].entry != e) {
                    PlatWatch *old = slots[free_slot].pw;
                    CacheEntry *oe = slots[free_slot].entry;
                    slots[free_slot].pw = NULL;
                    slots[free_slot].entry = NULL;
                    oe->watched = false;
                    oe->verified = false;
                    bool free_oe = oe->evicted && !oe->working && !oe->new_watch;
                    plat_unlock(&TC.lock);
                    if (old) plat_watch_close(old);
                    if (free_oe) entry_free(oe);
                    plat_lock(&TC.lock);
                }
                if (slots[free_slot].pw) {
                    PlatWatch *old = slots[free_slot].pw;
                    slots[free_slot].pw = NULL;
                    plat_unlock(&TC.lock);
                    plat_watch_close(old);
                    plat_lock(&TC.lock);
                }
                slots[free_slot].entry = e;
                slots[free_slot].pw = e->new_watch;
                e->new_watch = NULL;
                e->watched = true;
            }
        }
        void *objs[TC_MAX_WATCH + 1];
        int map[TC_MAX_WATCH + 1];
        objs[0] = TC.ctrl_ev;
        map[0] = -1;
        int n = 1;
        for (int i = 0; i < TC_MAX_WATCH; i++) {
            if (slots[i].pw) { objs[n] = slots[i].pw; map[n] = i; n++; }
        }
        plat_unlock(&TC.lock);
        if (stop) break;

        int r = plat_wait_any(objs, n, 5000u);
        if (r <= 0 || r >= n) continue;
        int si = map[r];
        WatchSlot *s = &slots[si];
        PlatWatchResult wr = plat_watch_result(s->pw);
        if (wr == PLAT_WATCH_FAILED) {
            watcher_close_slot(s);
            continue;
        }
        plat_lock(&TC.lock);
        if (wr == PLAT_WATCH_OVERFLOW) {
            record_dirty_locked(s->entry, L"", true);
            wake_worker = true;
        } else {
            size_t pos = 0;
            const PlatChar *name = NULL;
            int len = 0;
            PlatWatchAction act = PLAT_WATCH_MODIFIED;
            while (plat_watch_item_ex(s->pw, &pos, &name, &len, &act)) {
                wchar_t *rel = norm_rel_n(name, len);
                if (!rel) continue;
                wchar_t *parent = rel_parent_dup(rel);
                if (parent) {
                    record_dirty_locked(s->entry, parent, false);
                    free(parent);
                }
                /* If a folder itself was modified/added/removed and exists in snap, mark it too. */
                if (s->entry->snap && act != PLAT_WATCH_REMOVED) {
                    uint32_t ni = treecache_find_rel(s->entry->snap, rel, NULL);
                    if (ni != TREE_NONE && s->entry->snap->nodes[ni].group == 0)
                        record_dirty_locked(s->entry, rel, false);
                }
                free(rel);
                wake_worker = true;
            }
        }
        if (wake_worker) plat_cond_wake(&TC.cond);
        plat_unlock(&TC.lock);

        if (!plat_watch_next(s->pw)) watcher_close_slot(s);
    }
    for (int i = 0; i < TC_MAX_WATCH; i++) watcher_close_slot(&slots[i]);
    return 0;
}

/* ---- public API ---------------------------------------------------------------------------------------------- */

void treecache_load(void (*wake)(void)) {
    plat_lock(&TC.lock);
    if (TC.running) { TC.wake = wake; plat_unlock(&TC.lock); return; }
    TC.wake = wake;
    TC.stopping = false;
    memset(&TC.stats, 0, sizeof TC.stats);
    TC.ctrl_ev = plat_event_new(true, false);
    TC.worker = plat_thread_start(worker_main, NULL);
    TC.watcher = plat_thread_start(watcher_main, NULL);
    TC.running = TC.ctrl_ev && TC.worker && TC.watcher;
    if (!TC.running) {
        TC.stopping = true;
        plat_cond_wake_all(&TC.cond);
        if (TC.ctrl_ev) plat_event_set(TC.ctrl_ev);
        PlatThread *w = TC.worker, *wt = TC.watcher;
        TC.worker = TC.watcher = NULL;
        plat_unlock(&TC.lock);
        if (w) { plat_thread_join(w, 2000); plat_thread_free(w); }
        if (wt) { plat_thread_join(wt, 2000); plat_thread_free(wt); }
        if (TC.ctrl_ev) { plat_event_free(TC.ctrl_ev); TC.ctrl_ev = NULL; }
        return;
    }
    plat_unlock(&TC.lock);
}

void treecache_free(void) {
    plat_lock(&TC.lock);
    if (!TC.running) { plat_unlock(&TC.lock); return; }
    TC.stopping = true;
    for (int i = 0; i < TC.count; i++) {
        TC.entries[i]->drop_watch = true;
        plat_atomic_set(&TC.entries[i]->cancel, 1);
    }
    plat_cond_wake_all(&TC.cond);
    if (TC.ctrl_ev) plat_event_set(TC.ctrl_ev);
    PlatThread *worker = TC.worker, *watcher = TC.watcher;
    TC.worker = TC.watcher = NULL;
    TC.running = false;
    plat_unlock(&TC.lock);

    bool w_ok = !worker || plat_thread_join(worker, 3000);
    bool wt_ok = !watcher || plat_thread_join(watcher, 2000);
    if (worker) plat_thread_free(worker);
    if (watcher) plat_thread_free(watcher);
    if (w_ok && wt_ok) {
        for (int i = 0; i < TC.count; i++) entry_free(TC.entries[i]);
        TC.count = 0;
        if (TC.ctrl_ev) { plat_event_free(TC.ctrl_ev); TC.ctrl_ev = NULL; }
    }
}

void treecache_request(const wchar_t *root, bool force_rescan) {
    if (!root || !root[0]) return;
    wchar_t *norm = norm_of(root);
    wchar_t *disp = display_norm(root);
    if (!norm || !disp) { free(norm); free(disp); return; }
    bool local = sizes_place(disp) == SIZE_PLACE_LOCAL;
    uint64_t now = now_ms();

    plat_lock(&TC.lock);
    if (!TC.running) { plat_unlock(&TC.lock); free(norm); free(disp); return; }
    CacheEntry *e = find_norm(norm);
    if (e) {
        free(norm);
        free(disp);
        e->last_used = now;
        e->local = local;
        e->released = false;
        e->drop_watch = false;      /* the watcher has not closed it yet: keep it */
        if (force_rescan) {
            e->force_full = true;
            e->full_dirty = false;
            dirty_free(&e->dirty);
            if (e->working) plat_atomic_set(&e->cancel, 1);
            plat_cond_wake(&TC.cond);
        } else if (e->snap) {
            TC.stats.mem_hits++;
            if ((!e->verified || !e->watched) && !e->verifying && !e->updating && !e->working) {
                if (e->watched && (e->full_dirty || e->dirty.full || e->dirty.count > 0)) {
                    e->dirty_last_ms = 0;   /* refresh now */
                } else {                    /* without a watch the dirty list is not complete: verify adds to it */
                    e->need_verify = true;
                }
                plat_cond_wake(&TC.cond);
            }
        } else if (!e->need_load && !e->force_full && (!e->working || plat_atomic_get(&e->cancel))) {
            /* No snapshot and no job that will make one: the read failed or the user stopped it. */
            e->force_full = true;
            e->state = TREE_SCANNING;
            plat_cond_wake(&TC.cond);
        }
        /* The view closed and opened again during a job: the job has no watch, so verify and watch after it. */
        if (!force_rescan && e->working && local && !e->watched) e->need_verify = true;
        plat_unlock(&TC.lock);
        return;
    }

    if (TC.count >= TC_MAX_MEM) evict_one_locked();
    if (TC.count >= TC_MAX_MEM) { plat_unlock(&TC.lock); free(norm); free(disp); return; }

    e = calloc(1, sizeof *e);
    if (!e) { plat_unlock(&TC.lock); free(norm); free(disp); return; }
    e->disp = disp;
    e->norm = norm;
    e->local = local;
    e->last_used = now;
    e->revision = 1;
    if (local) {
        e->state = TREE_LOADING_CACHE;
        e->need_load = true;
    } else {
        e->state = TREE_SCANNING;
        e->force_full = true;
    }
    TC.entries[TC.count++] = e;
    plat_cond_wake(&TC.cond);
    plat_unlock(&TC.lock);
}

bool treecache_get(const wchar_t *root, TreeInfo *out) {
    if (out) memset(out, 0, sizeof *out);
    if (!root || !root[0] || !out) return false;
    wchar_t *norm = norm_of(root);
    if (!norm) return false;
    plat_lock(&TC.lock);
    CacheEntry *e = find_norm(norm);
    free(norm);
    if (!e) { plat_unlock(&TC.lock); return false; }
    out->state = e->state;
    out->revision = e->revision;
    out->from_disk = e->from_disk;
    out->verifying = e->verifying || e->need_verify;
    out->updating = e->updating || e->force_full || e->full_dirty || e->dirty.full || e->dirty.count > 0;
    out->watched = e->watched;
    out->prog_files = (uint64_t)plat_atomic_get64(&e->prog_files);
    out->prog_dirs = (uint64_t)plat_atomic_get64(&e->prog_dirs);
    out->prog_bytes = (uint64_t)plat_atomic_get64(&e->prog_bytes);
    out->error = e->error;
    if (e->snap) {
        out->snap = e->snap;
        snap_retain(out->snap);
    }
    plat_unlock(&TC.lock);
    return true;
}

void treecache_cancel(const wchar_t *root) {
    if (!root || !root[0]) return;
    wchar_t *norm = norm_of(root);
    if (!norm) return;
    plat_lock(&TC.lock);
    CacheEntry *e = find_norm(norm);
    if (e && !e->snap && e->working) plat_atomic_set(&e->cancel, 1);
    plat_unlock(&TC.lock);
    free(norm);
}

void treecache_release(const wchar_t *root) {
    if (!root || !root[0]) return;
    wchar_t *norm = norm_of(root);
    if (!norm) return;
    plat_lock(&TC.lock);
    CacheEntry *e = find_norm(norm);
    if (e) {
        e->released = true;
        e->verified = false;
        if (e->watched || e->new_watch) {
            e->drop_watch = true;       /* the watcher closes it, also one that it did not take yet */
            if (TC.ctrl_ev) plat_event_set(TC.ctrl_ev);
        }
    }
    plat_unlock(&TC.lock);
    free(norm);
}

void treecache_invalidate_path(const wchar_t *path) {
    if (!path || !path[0]) return;
    wchar_t *norm = norm_of(path);
    if (!norm) return;
    plat_lock(&TC.lock);
    bool wake = false;
    for (int i = 0; i < TC.count; i++) {
        CacheEntry *e = TC.entries[i];
        if (!e->snap) continue;
        if (norm_inside(e->norm, norm)) {
            size_t base = wcslen(e->norm);
            const wchar_t *tail = norm + base;
            while (*tail == PLAT_SEP) tail++;
            if (!tail[0]) {
                record_dirty_locked(e, L"", false);
            } else {
                wchar_t *rel = norm_rel_n(tail, (int)wcslen(tail));
                if (rel) {
                    wchar_t *parent = rel_parent_dup(rel);
                    if (parent) { record_dirty_locked(e, parent, false); free(parent); }
                    uint32_t ni = treecache_find_rel(e->snap, rel, NULL);
                    if (ni != TREE_NONE && e->snap->nodes[ni].group == 0)
                        record_dirty_locked(e, rel, false);
                    free(rel);
                }
            }
            if (!e->watched) e->verified = false;
            wake = true;
        } else if (norm_inside(norm, e->norm)) {
            record_dirty_locked(e, L"", true);
            e->verified = false;
            wake = true;
        }
    }
    if (wake) plat_cond_wake(&TC.cond);
    plat_unlock(&TC.lock);
    free(norm);
}

void treecache_invalidate_all_unwatched(void) {
    plat_lock(&TC.lock);
    bool wake = false;
    for (int i = 0; i < TC.count; i++) {
        CacheEntry *e = TC.entries[i];
        if (!e->snap) continue;
        if (!e->watched) {
            e->verified = false;
            /* Verify the tree that a view shows now. A released one is verified at its next request. */
            if (!e->released) e->need_verify = true;
            wake = true;
        }
    }
    if (wake) plat_cond_wake(&TC.cond);
    plat_unlock(&TC.lock);
}

TreeStats treecache_stats(void) {
    TreeStats s;
    plat_lock(&TC.lock);
    s = TC.stats;
    plat_unlock(&TC.lock);
    return s;
}
