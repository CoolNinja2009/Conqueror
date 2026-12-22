/* cleanmap.c: see cleanmap.h. */
#include "cleanmap.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

void cleanmap_free(CleanMap *c) {
    free(c->kind);
    free(c->bytes);
    memset(c, 0, sizeof *c);
}

/* The part of path below root. "" when path is root or a parent of root. NULL when path is in a different place. */
static const wchar_t *below(const wchar_t *root, const wchar_t *path) {
    size_t r = wcslen(root), p = wcslen(path);
    while (r && (root[r - 1] == L'\\' || root[r - 1] == L'/')) r--;
    while (p && (path[p - 1] == L'\\' || path[p - 1] == L'/')) p--;
    size_t n = r < p ? r : p;
    for (size_t i = 0; i < n; i++) {
        wchar_t a = root[i] == L'/' ? L'\\' : root[i], b = path[i] == L'/' ? L'\\' : path[i];
        if (a != b && _wcsnicmp(&a, &b, 1)) return NULL;
    }
    if (p <= r) return p == r || root[p] == L'\\' || root[p] == L'/' ? L"" : NULL;
    return path[r] == L'\\' || path[r] == L'/' ? path + r + 1 : NULL;
}

/* True when the snapshot does not list all the items of this folder. */
static bool cut_short(const TreeSnap *s, uint32_t dir) {
    const TreeNode *n = &s->nodes[dir];
    if (n->flags & TNODE_COMBINED) return true;
    for (uint32_t k = 0; k < n->kid_count; k++)
        if (s->nodes[n->first_kid + k].group == 9) return true;
    return false;
}

bool cleanmap_build(CleanMap *out, const CleanModel *m, const TreeSnap *s) {
    cleanmap_free(out);
    if (!m || !s || !s->node_count || !s->root_path) return false;
    out->kind = calloc(s->node_count, sizeof *out->kind);
    out->bytes = calloc(s->node_count, sizeof *out->bytes);
    if (!out->kind || !out->bytes) { cleanmap_free(out); return false; }
    out->count = s->node_count;
    for (int i = 0; i < m->n_items; i++) {
        const CleanItem *it = m->items[i];
        if (it->hidden) continue;
        wchar_t *path = w_dup_u8(it->path);
        const wchar_t *rel = path ? below(s->root_path, path) : NULL;
        uint32_t near_dir = 0, node = rel ? treecache_find_rel(s, rel, &near_dir) : TREE_NONE;
        bool inside = rel && (node != TREE_NONE || cut_short(s, near_dir));
        free(path);
        if (!inside) continue;
        uint64_t size = it->size;
        if (node == 0 && size > s->nodes[0].size) size = s->nodes[0].size;   /* the item can be a parent of the root */
        if (node != TREE_NONE && out->kind[node] != CMAP_REVIEW)
            out->kind[node] = it->group == CLEAN_REVIEW ? CMAP_REVIEW : CMAP_SAFE;
        for (uint32_t n = node != TREE_NONE ? node : near_dir; n != TREE_NONE && n < s->node_count; n = s->nodes[n].parent)
            out->bytes[n] += size;
        out->items++;
        if (it->group == CLEAN_REVIEW) out->review += size;
        else out->safe += size;
    }
    return true;
}

int cleanmap_kind(const CleanMap *c, const TreeSnap *s, uint32_t idx) {
    if (!c->kind || !s || c->count != s->node_count) return CMAP_NONE;
    for (uint32_t n = idx; n != TREE_NONE && n < c->count; n = s->nodes[n].parent)
        if (c->kind[n]) return c->kind[n];
    return CMAP_NONE;
}
