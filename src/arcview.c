/* arcview.c: archives as folders (arcview.h). */
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "arcpath.h"
#include "arctools.h"
#include "arcview.h"
#include "plat/plat.h"
#include "util.h"

#define MAX_VIEWS 16
#define CHECK_MS 2000        /* how often a shown archive's file is checked for a change */
#define FORGET_MS 30000      /* a view no tab used for this long goes, with its password */

static ArcView *views[MAX_VIEWS];
static int view_count;
static void (*wake_fn)(void);

void arcview_init(void (*wake)(void)) { wake_fn = wake; }

static wchar_t *wdup(const wchar_t *s, size_t n) {
    wchar_t *d = malloc((n + 1) * sizeof *d);
    if (!d) return NULL;
    memcpy(d, s, n * sizeof *d);
    d[n] = 0;
    return d;
}

static void wipe(wchar_t **pw) {
    if (!*pw) return;
    plat_secure_zero(*pw, wcslen(*pw) * sizeof(wchar_t));
    free(*pw);
    *pw = NULL;
}

static AvFormat format_of(const wchar_t *name, size_t n) {
    wchar_t buf[512];
    for (size_t i = n; i > 0; i--)   /* only the last part: a path can be longer than the buffer */
        if (plat_is_sep(name[i - 1])) { name += i; n -= i; break; }
    if (n == 0 || n >= 512) return 0;
    memcpy(buf, name, n * sizeof(wchar_t));
    buf[n] = 0;
    const ArcFormatCaps *c = arc_caps_for_name(buf);
    if (!c) return 0;
    if (c->kind == ARC_KIND_ZIP) return AV_ZIP;
    if (c->kind == ARC_KIND_7Z) return AV_7Z;
    if (c->kind == ARC_KIND_TGZ) return AV_TGZ;
    if (c->kind == ARC_KIND_TAR) return AV_TAR;
    if (c->label && strstr(c->label, "RAR")) return AV_RAR;
    return AV_OTHER;
}

bool arcview_is_archive_name(const wchar_t *name) { return format_of(name, wcslen(name)) != 0; }

bool arcview_split(const wchar_t *path, wchar_t *archive, int archive_cap, wchar_t *inner, int inner_cap) {
    if (!path) return false;
    size_t n = wcslen(path);
    /* each component that ends in an archive name, from the left: the first one that is a file */
    for (size_t i = 0; i <= n; i++) {
        if (i < n && path[i] != PLAT_SEP) continue;
        if (i < 3 || !format_of(path, i)) continue;
        if ((int)i >= archive_cap) return false;
        wchar_t *a = archive;
        memcpy(a, path, i * sizeof *a);
        a[i] = 0;
        uint32_t attr = plat_attrs(a);
        if (attr == PLAT_ATTR_INVALID || (attr & PLAT_ATTR_DIRECTORY)) continue;
        const wchar_t *rest = path + i;
        while (*rest == PLAT_SEP) rest++;
        size_t r = wcslen(rest);
        while (r && rest[r - 1] == PLAT_SEP) r--;
        if ((int)r >= inner_cap) return false;
        memcpy(inner, rest, r * sizeof *inner);
        inner[r] = 0;
        return true;
    }
    return false;
}

/* FNV-1a of the path, case folded: a row's id, the same for the same path after a change. */
static uint64_t path_id(const wchar_t *p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint64_t)plat_path_fold_char(p[i]);
        h *= 1099511628211ull;
    }
    return h | 1ull << 63;
}

uint64_t arcview_dir_id(const wchar_t *path) { return path_id(path, wcslen(path)); }

static void free_ents(ArcView *v) {
    for (int i = 0; i < v->count; i++) {
        free(v->ents[i].path);
        free(v->ents[i].comment);
        free(v->ents[i].link_target);
    }
    free(v->ents);
    v->ents = NULL;
    v->count = v->cap = 0;
    for (int i = 0; i < v->unsafe && i < v->unsafe_cap; i++) free(v->unsafe_list[i].path);
    free(v->unsafe_list);
    v->unsafe_list = NULL;
    v->unsafe_cap = 0;
    free((void *)v->info.comment);
    memset(&v->info, 0, sizeof v->info);
    v->has_info = false;
}

static void view_free(ArcView *v) {
    arc_free(v->job);
    free_ents(v);
    wipe(&v->password);
    wipe(&v->trying);
    free(v->archive);
    free(v);
}

static bool stat_file(const wchar_t *path, uint64_t *size, uint64_t *mtime) {
    PlatStat d;
    if (!plat_stat(path, &d)) return false;
    *size = d.size;
    *mtime = d.written;
    return true;
}

static void start_list(ArcView *v) {
    arc_free(v->job);
    wipe(&v->trying);
    v->asking = v->wrong = false;
    v->vault_idx = 0;
    stat_file(v->archive, &v->size, &v->mtime);
    ArcRequest r;
    memset(&r, 0, sizeof r);
    r.op = ARC_OP_LIST;
    r.archive = v->archive;
    v->job = arc_start(&r, v, wake_fn);
}

ArcView *arcview_find(const wchar_t *archive, bool open) {
    for (int i = 0; i < view_count; i++)
        if (!plat_path_cmp(views[i]->archive, archive)) {
            views[i]->used_at = now_ms();
            return views[i];
        }
    if (!open) return NULL;
    if (view_count == MAX_VIEWS) {   /* the one used least lately, when no list runs in it */
        int old = -1;
        for (int i = 0; i < view_count; i++)
            if (!views[i]->job && (old < 0 || views[i]->used_at < views[old]->used_at)) old = i;
        if (old < 0) return NULL;
        view_free(views[old]);
        views[old] = views[--view_count];
    }
    ArcView *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    size_t n = wcslen(archive);
    v->archive = wdup(archive, n);
    if (!v->archive) { free(v); return NULL; }
    v->format = format_of(archive, n);
    v->gen = 1;
    v->used_at = v->checked_at = now_ms();
    views[view_count++] = v;
    start_list(v);
    return v;
}

void arcview_retry(ArcView *v) {
    if (!v || v->job) return;
    v->state = AV_LISTING;
    v->gen++;
    start_list(v);
}

void arcview_reload(ArcView *v) {
    if (!v) return;
    start_list(v);
}

void arcview_answer(ArcView *v, const wchar_t *password) {
    if (!v || !v->job || !v->asking) return;
    v->asking = false;
    wipe(&v->trying);
    if (password) v->trying = wdup(password, wcslen(password));
    arc_answer_password(v->job, password);
}

/* ---- the list ---------------------------------------------------------------------------------------- */

static void take_list(ArcView *v) {
    int n = 0;
    const ArcEntry *e = arc_items(v->job, &n);
    const ArcInfo *info = arc_info(v->job);
    free_ents(v);
    if (info) {
        v->info = *info;
        v->info.comment = info->comment ? wdup(info->comment, wcslen(info->comment)) : NULL;
        v->has_info = true;
    }
    v->unsafe = 0;
    v->any_encrypted = false;
    v->ents = n ? calloc((size_t)n, sizeof *v->ents) : NULL;
    if (n && !v->ents) return;
    v->cap = n;
    wchar_t *rel = malloc(ARC_PATH_MAX_CHARS * sizeof *rel);
    if (!rel) return;
    for (int i = 0; i < n; i++) {
        if (e[i].encrypted) v->any_encrypted = true;
        ArcPath pc = e[i].path ? arc_path_check(e[i].path, rel, ARC_PATH_MAX_CHARS, NULL) : ARC_PATH_EMPTY;
        if (pc != ARC_PATH_OK) {
            if (v->unsafe < 64) {
                if (v->unsafe == v->unsafe_cap) {
                    int nc = v->unsafe_cap ? v->unsafe_cap * 2 : 16;
                    AvUnsafe *nl = realloc(v->unsafe_list, (size_t)nc * sizeof *nl);
                    if (nl) { v->unsafe_list = nl; v->unsafe_cap = nc; }
                }
                if (v->unsafe < v->unsafe_cap) {
                    const wchar_t *raw = e[i].path ? e[i].path : L"(empty)";
                    v->unsafe_list[v->unsafe].path = wdup(raw, wcslen(raw));
                    v->unsafe_list[v->unsafe].check = (int)pc;
                }
            }
            v->unsafe++;
            continue;
        }
        size_t len = wcslen(rel);
        AvEntry *a = &v->ents[v->count];
        a->path = wdup(rel, len);
        if (!a->path) break;
        if (e[i].comment && e[i].comment[0]) a->comment = wdup(e[i].comment, wcslen(e[i].comment));
        if (e[i].link_target && e[i].link_target[0]) a->link_target = wdup(e[i].link_target, wcslen(e[i].link_target));
        wcsncpy_s(a->method, 32, e[i].method, _TRUNCATE);
        a->id = path_id(rel, len);
        a->index = e[i].index;
        a->is_dir = e[i].is_dir;
        a->encrypted = e[i].encrypted;
        a->has_crc = e[i].has_crc;
        a->crc = e[i].crc;
        a->link = e[i].link;
        a->has_block = e[i].has_block;
        a->block = e[i].block;
        a->size = e[i].size;
        a->pack_size = e[i].pack_size;
        a->mtime = e[i].mtime;
        a->ctime = e[i].ctime;
        a->atime = e[i].atime;
        v->count++;
    }
    free(rel);
}

static void list_ended(ArcView *v) {
    ArcResult r;
    arc_finished(v->job, &r);
    v->status = r.status;
    switch (r.status) {
    case ARC_OK: case ARC_PARTIAL:
        take_list(v);
        v->names_hidden = v->trying != NULL;   /* the file can be another archive now, with names that are not encrypted */
        if (v->trying) {   /* the password that opened it is kept for extraction */
            wipe(&v->password);
            v->password = v->trying;
            v->trying = NULL;
        }
        v->state = AV_READY;
        v->error = 0;
        break;
    case ARC_NO_PASSWORD: case ARC_CANCELLED: case ARC_WRONG_PASSWORD:
        free_ents(v);
        v->state = AV_LOCKED;
        v->names_hidden = true;
        v->error = PLAT_ERR_INVALID_PASSWORD;
        break;
    default:
        free_ents(v);
        v->state = AV_FAILED;
        v->error = r.status == ARC_NOT_ARCHIVE ? PLAT_ERR_BAD_FORMAT
                 : r.status == ARC_BROKEN ? PLAT_ERR_FILE_CORRUPT
                 : r.status == ARC_NOT_AVAILABLE ? PLAT_ERR_MOD_NOT_FOUND
                 : r.status == ARC_IO && r.error ? r.error
                 : PLAT_ERR_PROCESS_ABORTED;
        break;
    }
    wipe(&v->trying);
    arc_free(v->job);
    v->job = NULL;
    v->asking = false;
    v->gen++;
}

void arcview_update(void) {
    uint64_t now = now_ms();
    for (int i = 0; i < view_count; i++) {
        ArcView *v = views[i];
        if (v->job) {
            ArcQuestion q;
            if (!v->asking && arc_question(v->job, &q) && q.kind == ARC_ASK_PASSWORD) {
                if (v->password && !q.wrong && !v->trying) {   /* the one that opened it before */
                    v->trying = wdup(v->password, wcslen(v->password));
                    arc_answer_password(v->job, v->password);
                } else if (v->vault_idx < arc_vault_count()) {
                    wchar_t pw[512];
                    if (arc_vault_get(v->vault_idx++, pw, 512)) {
                        wipe(&v->trying);
                        v->trying = wdup(pw, wcslen(pw));
                        arc_answer_password(v->job, pw);
                        plat_secure_zero(pw, sizeof pw);
                    }
                } else {
                    v->asking = true;
                    v->wrong = q.wrong;
                    v->gen++;
                }
            }
            ArcResult r;
            if (arc_finished(v->job, &r)) list_ended(v);
            continue;
        }
        if (now - v->used_at > FORGET_MS) {
            view_free(v);
            views[i--] = views[--view_count];
            continue;
        }
        if (now - v->checked_at >= CHECK_MS && v->state != AV_LISTING) {   /* changed on disk: list it again */
            v->checked_at = now;
            uint64_t size = 0, mtime = 0;
            bool there = stat_file(v->archive, &size, &mtime);
            if (!there && v->state != AV_FAILED) {
                free_ents(v);
                v->state = AV_FAILED;
                v->error = PLAT_ERR_FILE_NOT_FOUND;
                v->size = v->mtime = 0;   /* the same file can come back: then it is listed again */
                v->gen++;
            } else if (there && (size != v->size || mtime != v->mtime) && v->state != AV_LOCKED) {
                start_list(v);
            }
        }
    }
}

ArcView *arcview_asking(void) {
    for (int i = 0; i < view_count; i++)
        if (views[i]->job && views[i]->asking) return views[i];
    return NULL;
}

void arcview_quit(void) {
    for (int i = 0; i < view_count; i++) view_free(views[i]);
    view_count = 0;
}

uint64_t arcview_touch(const wchar_t *path) {
    for (int i = 0; i < view_count; i++) {
        size_t n = wcslen(views[i]->archive);
        if (!plat_path_ncmp(path, views[i]->archive, n) && (path[n] == 0 || path[n] == PLAT_SEP)) {
            views[i]->used_at = now_ms();
            return views[i]->gen;
        }
    }
    return 0;
}

/* ---- a folder of the list ------------------------------------------------------------------------------ */

static bool under(const AvEntry *e, const wchar_t *inner, size_t n, const wchar_t **rest) {
    if (!n) { *rest = e->path; return true; }
    if (plat_path_ncmp(e->path, inner, n) || e->path[n] != PLAT_SEP) return false;
    *rest = e->path + n + 1;
    return true;
}

FsListing *arcview_listing(const wchar_t *path, const FsOptions *o) {
    wchar_t archive[PLAT_PATH_MAX * 4], *inner = malloc(ARC_PATH_MAX_CHARS * sizeof(wchar_t));
    if (!inner) return fs_items(path, NULL, 0, PLAT_ERR_OUTOFMEMORY, o);
    if (!arcview_split(path, archive, PLAT_PATH_MAX * 4, inner, ARC_PATH_MAX_CHARS)) {
        free(inner);
        return fs_items(path, NULL, 0, PLAT_ERR_PATH_NOT_FOUND, o);
    }
    ArcView *v = arcview_find(archive, true);
    FsListing *l;
    if (!v) l = fs_items(path, NULL, 0, PLAT_ERR_TOO_MANY_OPEN_FILES, o);
    else if (v->state == AV_LISTING) l = fs_items(path, NULL, -1, 0, o);
    else if (v->state != AV_READY) l = fs_items(path, NULL, 0, v->error, o);
    else {
        size_t n = wcslen(inner);
        FsItem *items = malloc(((size_t)v->count + 1) * sizeof *items);
        int count = 0;
        bool found = n == 0;
        /* folders once each: a small open table of the ids given so far */
        int slots = 64;
        while (slots < v->count * 2 + 2) slots *= 2;
        uint64_t *seen = calloc((size_t)slots, sizeof *seen);
        for (int i = 0; items && seen && i < v->count; i++) {
            const AvEntry *e = &v->ents[i];
            const wchar_t *rest;
            if (!under(e, inner, n, &rest)) {
                if (!found && e->is_dir && !plat_path_cmp(e->path, inner)) found = true;
                continue;
            }
            found = true;
            const wchar_t *sep = wcschr(rest, PLAT_SEP);
            bool dir = sep || e->is_dir;
            int len = sep ? (int)(sep - rest) : (int)wcslen(rest);
            if (!len) continue;
            uint64_t id = sep ? path_id(e->path, (size_t)(sep - e->path)) : e->id;
            if (dir) {
                int k = (int)(id & (uint64_t)(slots - 1));
                bool dup = false;
                while (seen[k]) {
                    if (seen[k] == id) { dup = true; break; }
                    k = (k + 1) & (slots - 1);
                }
                if (dup) continue;
                seen[k] = id;
            }
            FsItem *it = &items[count++];
            it->name = rest;
            it->len = len;
            it->attrs = dir ? PLAT_ATTR_DIRECTORY : PLAT_ATTR_ARCHIVE;
            it->size = dir ? 0 : e->size;
            it->mtime = sep ? 0 : e->mtime;
            it->id = id;
        }
        if (!items || !seen) l = fs_items(path, NULL, 0, PLAT_ERR_OUTOFMEMORY, o);
        else if (!found) l = fs_items(path, NULL, 0, PLAT_ERR_PATH_NOT_FOUND, o);
        else l = fs_items(path, items, count, 0, o);
        free(items);
        free(seen);
    }
    free(inner);
    return l;
}

static int arcview_indices_sorted(ArcView *v, const wchar_t *inner, const uint64_t *file_ids, int nfiles,
                                  const char *const *dir_names, int ndirs, uint32_t **out);

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

int arcview_indices(ArcView *v, const wchar_t *inner, const uint64_t *file_ids, int nfiles, const char *const *dir_names,
                    int ndirs, uint32_t **out) {
    *out = NULL;
    uint64_t *ids = nfiles ? malloc((size_t)nfiles * sizeof *ids) : NULL;
    if (nfiles && !ids) return 0;
    if (nfiles) {
        memcpy(ids, file_ids, (size_t)nfiles * sizeof *ids);
        qsort(ids, (size_t)nfiles, sizeof *ids, cmp_u64);
    }
    int got = arcview_indices_sorted(v, inner, ids, nfiles, dir_names, ndirs, out);
    free(ids);
    return got;
}

static int arcview_indices_sorted(ArcView *v, const wchar_t *inner, const uint64_t *file_ids, int nfiles,
                                  const char *const *dir_names, int ndirs, uint32_t **out) {
    if (!v || v->state != AV_READY || !v->count) return 0;
    uint32_t *idx = malloc((size_t)v->count * sizeof *idx);
    wchar_t **dirs = ndirs ? calloc((size_t)ndirs, sizeof *dirs) : NULL;
    size_t *dir_len = ndirs ? calloc((size_t)ndirs, sizeof *dir_len) : NULL;
    if (!idx || (ndirs && (!dirs || !dir_len))) { free(idx); free(dirs); free(dir_len); return 0; }
    size_t n = wcslen(inner);
    for (int d = 0; d < ndirs; d++) {
        int wn = plat_utf8_to_utf16(dir_names[d], -1, NULL, 0) + 1;   /* with the NUL */
        dirs[d] = malloc((n + 1 + (size_t)wn + 1) * sizeof(wchar_t));
        if (!dirs[d]) continue;
        size_t k = 0;
        if (n) { memcpy(dirs[d], inner, n * sizeof(wchar_t)); k = n; dirs[d][k++] = PLAT_SEP; }
        dirs[d][k + (size_t)plat_utf8_to_utf16(dir_names[d], -1, dirs[d] + k, wn)] = 0;
        dir_len[d] = wcslen(dirs[d]);
    }
    int count = 0;
    for (int i = 0; i < v->count; i++) {
        const AvEntry *e = &v->ents[i];
        bool take = false;
        if (nfiles && !e->is_dir) take = bsearch(&e->id, file_ids, (size_t)nfiles, sizeof *file_ids, cmp_u64) != NULL;
        for (int d = 0; d < ndirs && !take; d++)
            take = dirs[d] && !plat_path_ncmp(e->path, dirs[d], dir_len[d]) &&
                   (e->path[dir_len[d]] == 0 || e->path[dir_len[d]] == PLAT_SEP);
        if (take) idx[count++] = e->index;
    }
    for (int d = 0; d < ndirs; d++) free(dirs[d]);
    free(dirs);
    free(dir_len);
    if (!count) { free(idx); return 0; }
    *out = idx;
    return count;
}

void arcview_stats(const ArcView *v, const wchar_t *inner, AvStats *out) {
    memset(out, 0, sizeof *out);
    if (!v || v->state != AV_READY) return;
    size_t n = inner ? wcslen(inner) : 0;
    for (int i = 0; i < v->count; i++) {
        const AvEntry *e = &v->ents[i];
        const wchar_t *rest;
        if (!under(e, inner ? inner : L"", n, &rest)) continue;
        if (e->is_dir) out->dirs++;
        else {
            out->files++;
            out->total_size += e->size;
            out->pack_size += e->pack_size;
        }
        if (e->encrypted) out->encrypted++;
    }
}

bool arcview_smart_needs_dir(const ArcView *v) {
    if (!v || v->state != AV_READY || v->count == 0) return false;
    wchar_t first[256] = L"";
    for (int i = 0; i < v->count; i++) {
        const wchar_t *p = v->ents[i].path;
        if (!p || !p[0]) continue;
        const wchar_t *sep = wcschr(p, PLAT_SEP);
        size_t len = sep ? (size_t)(sep - p) : wcslen(p);
        if (len == 0) continue;
        if (len >= 256) len = 255;
        if (!first[0]) {
            memcpy(first, p, len * sizeof(wchar_t));
            first[len] = 0;
        } else if (len != wcslen(first) || plat_path_ncmp(first, p, len) != 0) {
            return true;   /* more than one top-level item */
        }
    }
    return false;
}

const AvEntry *arcview_entry_by_id(const ArcView *v, uint64_t id) {
    if (!v || v->state != AV_READY) return NULL;
    for (int i = 0; i < v->count; i++)
        if (v->ents[i].id == id) return &v->ents[i];
    return NULL;
}
