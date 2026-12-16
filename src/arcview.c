/* arcview.c: archives as folders (arcview.h). */
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "arcpath.h"
#include "arcview.h"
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
    SecureZeroMemory(*pw, wcslen(*pw) * sizeof(wchar_t));
    free(*pw);
    *pw = NULL;
}

static bool ends_ci(const wchar_t *s, size_t n, const wchar_t *tail) {
    size_t t = wcslen(tail);
    return n >= t && !_wcsnicmp(s + n - t, tail, t);
}

static AvFormat format_of(const wchar_t *name, size_t n) {
    if (ends_ci(name, n, L".zip") || ends_ci(name, n, L".zip.001")) return AV_ZIP;
    if (ends_ci(name, n, L".7z") || ends_ci(name, n, L".7z.001")) return AV_7Z;
    if (ends_ci(name, n, L".tgz") || ends_ci(name, n, L".tar.gz")) return AV_TGZ;
    if (ends_ci(name, n, L".tar")) return AV_TAR;
    if (ends_ci(name, n, L".rar")) return AV_RAR;
    if (ends_ci(name, n, L".tar.bz2") || ends_ci(name, n, L".tbz2") || ends_ci(name, n, L".tar.xz") ||
        ends_ci(name, n, L".txz"))
        return AV_OTHER;
    return 0;
}

bool arcview_is_archive_name(const wchar_t *name) { return format_of(name, wcslen(name)) != 0; }

bool arcview_split(const wchar_t *path, wchar_t *archive, int archive_cap, wchar_t *inner, int inner_cap) {
    if (!path) return false;
    size_t n = wcslen(path);
    /* each component that ends in an archive name, from the left: the first one that is a file */
    for (size_t i = 0; i <= n; i++) {
        if (i < n && path[i] != L'\\') continue;
        if (i < 3 || !format_of(path, i)) continue;
        if ((int)i >= archive_cap) return false;
        wchar_t *a = archive;
        memcpy(a, path, i * sizeof *a);
        a[i] = 0;
        DWORD attr = GetFileAttributesW(a);
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) continue;
        const wchar_t *rest = path + i;
        while (*rest == L'\\') rest++;
        size_t r = wcslen(rest);
        while (r && rest[r - 1] == L'\\') r--;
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
        h ^= (uint64_t)towlower(p[i]);
        h *= 1099511628211ull;
    }
    return h | 1ull << 63;
}

uint64_t arcview_dir_id(const wchar_t *path) { return path_id(path, wcslen(path)); }

static void free_ents(ArcView *v) {
    for (int i = 0; i < v->count; i++) free(v->ents[i].path);
    free(v->ents);
    v->ents = NULL;
    v->count = v->cap = 0;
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
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &d)) return false;
    *size = (uint64_t)d.nFileSizeHigh << 32 | d.nFileSizeLow;
    *mtime = (uint64_t)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime;
    return true;
}

static void start_list(ArcView *v) {
    arc_free(v->job);
    wipe(&v->trying);
    v->asking = v->wrong = false;
    stat_file(v->archive, &v->size, &v->mtime);
    ArcRequest r;
    memset(&r, 0, sizeof r);
    r.op = ARC_OP_LIST;
    r.archive = v->archive;
    v->job = arc_start(&r, v, wake_fn);
}

ArcView *arcview_find(const wchar_t *archive, bool open) {
    for (int i = 0; i < view_count; i++)
        if (!_wcsicmp(views[i]->archive, archive)) {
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
    free_ents(v);
    v->unsafe = 0;
    v->any_encrypted = false;
    v->ents = n ? calloc((size_t)n, sizeof *v->ents) : NULL;
    if (n && !v->ents) return;
    v->cap = n;
    wchar_t *rel = malloc(ARC_PATH_MAX_CHARS * sizeof *rel);
    if (!rel) return;
    for (int i = 0; i < n; i++) {
        if (e[i].encrypted) v->any_encrypted = true;
        if (!e[i].path || arc_path_check(e[i].path, rel, ARC_PATH_MAX_CHARS, NULL) != ARC_PATH_OK) {
            v->unsafe++;
            continue;
        }
        size_t len = wcslen(rel);
        AvEntry *a = &v->ents[v->count];
        a->path = wdup(rel, len);
        if (!a->path) break;
        a->id = path_id(rel, len);
        a->index = e[i].index;
        a->is_dir = e[i].is_dir;
        a->encrypted = e[i].encrypted;
        a->size = e[i].size;
        a->pack_size = e[i].pack_size;
        a->mtime = e[i].mtime;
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
        if (v->trying) {   /* the password that opened it is kept for extraction */
            wipe(&v->password);
            v->password = v->trying;
            v->trying = NULL;
            v->names_hidden = true;
        }
        v->state = AV_READY;
        v->error = 0;
        break;
    case ARC_NO_PASSWORD: case ARC_CANCELLED: case ARC_WRONG_PASSWORD:
        free_ents(v);
        v->state = AV_LOCKED;
        v->names_hidden = true;
        v->error = ERROR_INVALID_PASSWORD;
        break;
    default:
        free_ents(v);
        v->state = AV_FAILED;
        v->error = r.status == ARC_NOT_ARCHIVE ? ERROR_BAD_FORMAT
                 : r.status == ARC_BROKEN ? ERROR_FILE_CORRUPT
                 : r.status == ARC_NOT_AVAILABLE ? ERROR_MOD_NOT_FOUND
                 : r.status == ARC_IO && r.error ? r.error
                 : ERROR_PROCESS_ABORTED;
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
                v->error = ERROR_FILE_NOT_FOUND;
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
        if (!_wcsnicmp(path, views[i]->archive, n) && (path[n] == 0 || path[n] == L'\\')) {
            views[i]->used_at = now_ms();
            return views[i]->gen;
        }
    }
    return 0;
}

/* ---- a folder of the list ------------------------------------------------------------------------------ */

static bool under(const AvEntry *e, const wchar_t *inner, size_t n, const wchar_t **rest) {
    if (!n) { *rest = e->path; return true; }
    if (_wcsnicmp(e->path, inner, n) || e->path[n] != L'\\') return false;
    *rest = e->path + n + 1;
    return true;
}

FsListing *arcview_listing(const wchar_t *path, const FsOptions *o) {
    wchar_t archive[MAX_PATH * 4], *inner = malloc(ARC_PATH_MAX_CHARS * sizeof(wchar_t));
    if (!inner) return fs_items(path, NULL, 0, ERROR_OUTOFMEMORY, o);
    if (!arcview_split(path, archive, MAX_PATH * 4, inner, ARC_PATH_MAX_CHARS)) {
        free(inner);
        return fs_items(path, NULL, 0, ERROR_PATH_NOT_FOUND, o);
    }
    ArcView *v = arcview_find(archive, true);
    FsListing *l;
    if (!v) l = fs_items(path, NULL, 0, ERROR_TOO_MANY_OPEN_FILES, o);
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
                if (!found && e->is_dir && !_wcsicmp(e->path, inner)) found = true;
                continue;
            }
            found = true;
            const wchar_t *sep = wcschr(rest, L'\\');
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
            it->attrs = dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
            it->size = dir ? 0 : e->size;
            it->mtime = sep ? 0 : e->mtime;
            it->id = id;
        }
        if (!items || !seen) l = fs_items(path, NULL, 0, ERROR_OUTOFMEMORY, o);
        else if (!found) l = fs_items(path, NULL, 0, ERROR_PATH_NOT_FOUND, o);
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
        int wn = MultiByteToWideChar(CP_UTF8, 0, dir_names[d], -1, NULL, 0);
        dirs[d] = malloc((n + 1 + (size_t)wn + 1) * sizeof(wchar_t));
        if (!dirs[d]) continue;
        size_t k = 0;
        if (n) { memcpy(dirs[d], inner, n * sizeof(wchar_t)); k = n; dirs[d][k++] = L'\\'; }
        MultiByteToWideChar(CP_UTF8, 0, dir_names[d], -1, dirs[d] + k, wn);
        dir_len[d] = wcslen(dirs[d]);
    }
    int count = 0;
    for (int i = 0; i < v->count; i++) {
        const AvEntry *e = &v->ents[i];
        bool take = false;
        if (nfiles && !e->is_dir) take = bsearch(&e->id, file_ids, (size_t)nfiles, sizeof *file_ids, cmp_u64) != NULL;
        for (int d = 0; d < ndirs && !take; d++)
            take = dirs[d] && !_wcsnicmp(e->path, dirs[d], dir_len[d]) &&
                   (e->path[dir_len[d]] == 0 || e->path[dir_len[d]] == L'\\');
        if (take) idx[count++] = e->index;
    }
    for (int d = 0; d < ndirs; d++) free(dirs[d]);
    free(dirs);
    free(dir_len);
    if (!count) { free(idx); return 0; }
    *out = idx;
    return count;
}
