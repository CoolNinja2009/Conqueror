/* journal.c: the recovery journal of an export, and the recovery at the start of Conqueror
 * (docs/plans/m13-export.md, section 2.4). The format is in vedit.h.
 *
 * Rules that keep the files of the user safe:
 * - The live export keeps its journal open with read sharing only. The recovery opens a journal with no sharing,
 *   so it can not open the journal of a live export, and it skips that journal.
 * - The recovery refuses a journal with a relative path, a temporary folder that is not ".conqueror-edit-<GUID>",
 *   a leaf that the export does not make, a final path in another folder, or a temporary folder that is a link.
 *   It then touches nothing.
 * - It deletes only the listed leaves in the temporary folder, and then removes the folder only when it is empty.
 *   It never deletes a folder tree.
 * - It never replaces a file: each move has no replace flag, and a taken name gives the next free name. */
#include "vedit.h"
#include "util.h"
#include "plat_base.h"
#include "plat_file.h"
#include "plat_sync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define TEMP_PREFIX L".conqueror-edit-"

enum { OFF_STATE = 8, HEAD = 16, MAX_FILE = 1 << 20, MOVE_TRIES = 20, DELETE_TRIES = 10, DELETE_WAIT_MS = 50 };

struct VeditJournal {
    PlatFile *f;
    wchar_t   path[VEDIT_PATH + 64];
};

static void api_of(wchar_t *api, int cap, const wchar_t *path) { path_for_api(api, cap, path); }

static uint32_t attrs_of(const wchar_t *path) {
    wchar_t api[VEDIT_PATH + 8];
    api_of(api, COUNT(api), path);
    return plat_attrs(api);
}

static void copy_w(wchar_t *dst, int cap, const wchar_t *src) {
    if (cap <= 0) return;
    wcsncpy(dst, src ? src : L"", (size_t)cap - 1);
    dst[cap - 1] = 0;
}

/* ---- the rules ------------------------------------------------------------------------------------------------- */

static bool is_hex(wchar_t c) { return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F'); }
static bool is_alnum(wchar_t c) { return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'); }

/* ".conqueror-edit-" and a GUID with 8-4-4-4-12 hexadecimal digits. */
static bool temp_leaf_ok(const wchar_t *leaf) {
    size_t pl = wcslen(TEMP_PREFIX);
    if (wcsncmp(leaf, TEMP_PREFIX, pl) != 0) return false;
    const wchar_t *g = leaf + pl;
    static const int groups[5] = { 8, 4, 4, 4, 12 };
    for (int i = 0; i < 5; i++) {
        for (int k = 0; k < groups[i]; k++, g++)
            if (!is_hex(*g)) return false;
        if (i < 4) {
            if (*g != L'-') return false;
            g++;
        }
    }
    return *g == 0;
}

/* A dot and 1 to 10 letters or digits (ASCII). */
static bool ext_ok(const wchar_t *e) {
    if (*e != L'.') return false;
    int n = 0;
    for (e++; *e; e++, n++)
        if (!is_alnum(*e)) return false;
    return n >= 1 && n <= 10;
}

/* "list.ffconcat", "part<N><ext>" (N: 1 to 9999, no zero first) or "out<ext>". */
static bool leaf_ok(const wchar_t *leaf, bool *is_out) {
    *is_out = false;
    if (!wcscmp(leaf, L"list.ffconcat")) return true;
    if (!wcsncmp(leaf, L"part", 4)) {
        const wchar_t *d = leaf + 4;
        if (*d == L'0') return false;
        int nd = 0;
        while (*d >= L'0' && *d <= L'9') { d++; nd++; }
        return nd >= 1 && nd <= 4 && ext_ok(d);
    }
    if (!wcsncmp(leaf, L"out", 3) && ext_ok(leaf + 3)) {
        *is_out = true;
        return true;
    }
    return false;
}

/* A full path: "X:\..." or "\\server\share\...", with no empty, "." or ".." part, no "/" and no stream name. */
static bool full_path_ok(const wchar_t *p) {
    size_t n = wcslen(p);
    if (n < PLAT_ROOT_LEN + 1 || n >= VEDIT_PATH) return false;
    const wchar_t *rest;
#ifdef _WIN32
    wchar_t d = (wchar_t)(p[0] | 0x20);
    if (d >= L'a' && d <= L'z' && p[1] == L':' && p[2] == L'\\') rest = p + 3;
    else if (p[0] == L'\\' && p[1] == L'\\' && p[2] != L'?' && p[2] != L'.') rest = p + 2;
    else return false;
    if (wcspbrk(rest, L"/:*?\"<>|")) return false;
#else
    if (p[0] != PLAT_SEP) return false;
    rest = p + 1;
#endif
    const wchar_t *part = rest;
    for (;;) {
        const wchar_t *e = wcschr(part, PLAT_SEP);
        size_t len = e ? (size_t)(e - part) : wcslen(part);
        if (len == 0) return false;
        if ((len == 1 && part[0] == L'.') || (len == 2 && part[0] == L'.' && part[1] == L'.')) return false;
        if (!e) break;
        part = e + 1;
    }
    return true;
}

static bool same_folder(const wchar_t *a, const wchar_t *b) {
    wchar_t pa[VEDIT_PATH], pb[VEDIT_PATH];
    return path_parent(a, pa, VEDIT_PATH) && path_parent(b, pb, VEDIT_PATH) && !plat_path_cmp(pa, pb);
}

bool vedit_journal_valid(const VeditJournalData *d) {
    if (!d || d->state < VEDIT_JOURNAL_WRITING || d->state > VEDIT_JOURNAL_REPLACED) return false;
    if (!full_path_ok(d->temp_dir) || !temp_leaf_ok(path_leaf(d->temp_dir))) return false;
    if (!full_path_ok(d->final_path) || !same_folder(d->temp_dir, d->final_path)) return false;
    if (d->original[0] && (!full_path_ok(d->original) || !same_folder(d->temp_dir, d->original))) return false;
    if (!d->original[0] && d->state >= VEDIT_JOURNAL_REPLACING) return false;
    if (d->state == VEDIT_JOURNAL_REPLACED && !d->recycled[0]) return false;
    if (d->nleaves < 1 || d->nleaves > VEDIT_JOURNAL_MAX_TEMP) return false;
    int outs = 0;
    for (int i = 0; i < d->nleaves; i++) {
        bool is_out;
        if (!leaf_ok(d->leaves[i], &is_out)) return false;
        if (is_out) outs++;
        for (int k = 0; k < i; k++)
            if (!plat_path_cmp(d->leaves[k], d->leaves[i])) return false;
    }
    return outs == 1;
}

bool vedit_journal_from_plan(const VeditPlan *p, const wchar_t *original, VeditJournalData *d) {
    memset(d, 0, sizeof *d);
    if (!p || p->ntemp < 1 || p->ntemp > VEDIT_JOURNAL_MAX_TEMP) return false;
    d->state = VEDIT_JOURNAL_WRITING;
    copy_w(d->temp_dir, VEDIT_PATH, p->temp_dir);
    copy_w(d->final_path, VEDIT_PATH, p->final_path);
    copy_w(d->original, VEDIT_PATH, original);
    size_t tl = wcslen(p->temp_dir);
    for (int i = 0; i < p->ntemp; i++) {
        const wchar_t *t = p->temp_files[i];
        if (!t || wcsncmp(t, p->temp_dir, tl) != 0 || t[tl] != PLAT_SEP) return false;
        const wchar_t *leaf = t + tl + 1;
        if (wcschr(leaf, PLAT_SEP) || wcslen(leaf) >= VEDIT_JOURNAL_LEAF) return false;
        wcscpy(d->leaves[i], leaf);
    }
    d->nleaves = p->ntemp;
    bool is_out;
    if (!leaf_ok(d->leaves[d->nleaves - 1], &is_out) || !is_out) return false;
    return vedit_journal_valid(d);
}

/* ---- the file -------------------------------------------------------------------------------------------------- */

static bool put(PlatFile *f, const void *b, size_t n) { return plat_file_write_all(f, b, n); }

static bool put_str(PlatFile *f, const wchar_t *s) {
    uint32_t n = (uint32_t)wcslen(s);
    return put(f, &n, 4) && put(f, s, (size_t)n * sizeof(wchar_t));
}

VeditJournal *vedit_journal_create(const wchar_t *journal_dir, const VeditPlan *plan, const wchar_t *original) {
    if (!journal_dir || !journal_dir[0]) return NULL;
    VeditJournalData *d = malloc(sizeof *d);
    VeditJournal *j = calloc(1, sizeof *j);
    if (!d || !j || !vedit_journal_from_plan(plan, original, d)) { free(d); free(j); return NULL; }

    /* The name has the GUID of the temporary folder. */
    wchar_t name[80];
    _snwprintf(name, COUNT(name) - 1, L"vedit-%ls.job", path_leaf(d->temp_dir) + wcslen(TEMP_PREFIX));
    name[COUNT(name) - 1] = 0;
    wchar_t api[VEDIT_PATH + 80];
    bool ok = path_join(j->path, COUNT(j->path), journal_dir, name);
    if (ok) {
        api_of(api, COUNT(api), j->path);
        j->f = plat_file_open(api, PLAT_CREATE_NEW | PLAT_OPEN_WRITE | PLAT_OPEN_READ | PLAT_OPEN_DELETE |
                                   PLAT_OPEN_WRITE_THROUGH | PLAT_SHARE_READ);
        ok = j->f != NULL;
    }
    if (ok) {
        uint32_t state = VEDIT_JOURNAL_WRITING, count = (uint32_t)d->nleaves;
        ok = put(j->f, "CONQVED1", 8) && put(j->f, &state, 4) && put(j->f, &count, 4) && put_str(j->f, d->temp_dir);
        for (int i = 0; ok && i < d->nleaves; i++) ok = put_str(j->f, d->leaves[i]);
        ok = ok && put_str(j->f, d->final_path) && put_str(j->f, d->original) && plat_file_flush(j->f);
        if (!ok) {
            plat_file_delete_on_close(j->f, true);
            plat_file_close(j->f);
            j->f = NULL;
        }
    }
    free(d);
    if (!ok) { free(j); return NULL; }
    return j;
}

bool vedit_journal_set_state(VeditJournal *j, int state) {
    if (!j || !j->f || state < VEDIT_JOURNAL_WRITING || state > VEDIT_JOURNAL_REPLACED) return false;
    uint32_t s = (uint32_t)state;
    return plat_file_seek(j->f, OFF_STATE, PLAT_SEEK_SET, NULL) && put(j->f, &s, 4) && plat_file_flush(j->f);
}

bool vedit_journal_set_recycled(VeditJournal *j, const wchar_t *recycled) {
    if (!j || !j->f || !recycled || !recycled[0] || wcslen(recycled) >= VEDIT_PATH) return false;
    return plat_file_seek(j->f, 0, PLAT_SEEK_END, NULL) && put_str(j->f, recycled) && plat_file_flush(j->f) &&
           vedit_journal_set_state(j, VEDIT_JOURNAL_REPLACED);
}

const wchar_t *vedit_journal_path(const VeditJournal *j) { return j ? j->path : L""; }

void vedit_journal_close(VeditJournal *j, bool remove) {
    if (!j) return;
    if (j->f) {
        /* The delete happens at the close, so the lock stays until the file is gone. */
        bool marked = remove && plat_file_delete_on_close(j->f, true);
        plat_file_close(j->f);
        if (remove && !marked) {
            wchar_t api[VEDIT_PATH + 80];
            api_of(api, COUNT(api), j->path);
            plat_delete_file(api);
        }
    }
    free(j);
}

static bool get_str(const uint8_t **p, const uint8_t *end, wchar_t *out, int cap) {
    if (end - *p < 4) return false;
    uint32_t len;
    memcpy(&len, *p, 4);
    *p += 4;
    if (len >= (uint32_t)cap || (size_t)(end - *p) < (size_t)len * sizeof(wchar_t)) return false;
    memcpy(out, *p, (size_t)len * sizeof(wchar_t));
    out[len] = 0;
    for (uint32_t i = 0; i < len; i++)
        if (out[i] == 0) return false;   /* a NUL in the text would cut a path */
    *p += (size_t)len * sizeof(wchar_t);
    return true;
}

static bool parse(const uint8_t *b, size_t n, VeditJournalData *d) {
    memset(d, 0, sizeof *d);
    if (n < HEAD || memcmp(b, "CONQVED1", 8) != 0) return false;
    uint32_t state, count;
    memcpy(&state, b + 8, 4);
    memcpy(&count, b + 12, 4);
    if (state < VEDIT_JOURNAL_WRITING || state > VEDIT_JOURNAL_REPLACED || count < 1 || count > VEDIT_JOURNAL_MAX_TEMP)
        return false;
    d->state = (int)state;
    const uint8_t *p = b + HEAD, *end = b + n;
    if (!get_str(&p, end, d->temp_dir, VEDIT_PATH)) return false;
    for (uint32_t i = 0; i < count; i++)
        if (!get_str(&p, end, d->leaves[i], VEDIT_JOURNAL_LEAF)) return false;
    d->nleaves = (int)count;
    if (!get_str(&p, end, d->final_path, VEDIT_PATH) || !get_str(&p, end, d->original, VEDIT_PATH)) return false;
    /* The path in the Recycle Bin is there from state 4. A crash between its write and the change of state leaves
     * it in a journal with state 3: that is not an error. */
    if (p < end && !get_str(&p, end, d->recycled, VEDIT_PATH)) return false;
    return p == end;
}

static bool read_open(PlatFile *f, VeditJournalData *d) {
    uint64_t size = 0;
    if (!plat_file_size(f, &size) || size < HEAD || size > MAX_FILE) return false;
    uint8_t *b = malloc((size_t)size);
    bool ok = b && plat_file_seek(f, 0, PLAT_SEEK_SET, NULL) && plat_file_read_all(f, b, (size_t)size) &&
              parse(b, (size_t)size, d);
    free(b);
    return ok;
}

bool vedit_journal_read(const wchar_t *path, VeditJournalData *out) {
    wchar_t api[VEDIT_PATH + 80];
    api_of(api, COUNT(api), path);
    PlatFile *f = plat_file_open(api, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return false;
    bool ok = read_open(f, out);
    plat_file_close(f);
    return ok;
}

/* ---- the publish ----------------------------------------------------------------------------------------------- */

/* The next name to try when the final name is in use: "<base> (edited N)<ext>" for a name that has the tag, else
 * "<stem> (N)<ext>". n starts at 2. */
static bool next_name(const wchar_t *final_path, int n, wchar_t *out, int cap) {
    wchar_t folder[VEDIT_PATH];
    if (!path_parent(final_path, folder, VEDIT_PATH)) return false;
    const wchar_t *leaf = path_leaf(final_path);
    const wchar_t *dot = wcsrchr(leaf, L'.');
    if (!dot || dot == leaf) dot = leaf + wcslen(leaf);
    wchar_t stem[600], ext[64];
    size_t sl = (size_t)(dot - leaf);
    if (sl >= COUNT(stem) || wcslen(dot) >= COUNT(ext)) return false;
    wmemcpy(stem, leaf, sl);
    stem[sl] = 0;
    wcscpy(ext, dot);

    /* remove " (edited)", " (edited N)" or " (N)" at the end of the stem */
    bool tag = false;
    size_t len = wcslen(stem);
    if (len && stem[len - 1] == L')') {
        wchar_t *open = wcsrchr(stem, L'(');
        if (open && open > stem && open[-1] == L' ') {
            const wchar_t *in = open + 1;
            bool edited = !wcsncmp(in, L"edited", 6);
            if (edited) in += 6;
            if (edited && *in == L' ') in++;
            bool digits = true;
            const wchar_t *d = in;
            for (; *d && *d != L')'; d++) if (*d < L'0' || *d > L'9') digits = false;
            if (digits && (edited || d > in)) {
                tag = edited;
                open[-1] = 0;
            }
        }
    }
    wchar_t name[700];
    if (tag) _snwprintf(name, COUNT(name) - 1, L"%ls (edited %d)%ls", stem, n, ext);
    else _snwprintf(name, COUNT(name) - 1, L"%ls (%d)%ls", stem, n, ext);
    name[COUNT(name) - 1] = 0;
    return path_join(out, cap, folder, name);
}

/* Moves temp to final_path, or to the next free name when final_path is taken. Never replaces a file. done gets the
 * name. 0, or PLAT_ERR_ALREADY_EXISTS when no free name was found, or the error of the move. */
static PlatErr publish(const wchar_t *temp, const wchar_t *final_path, wchar_t *done, int cap) {
    wchar_t from[VEDIT_PATH + 8], to[VEDIT_PATH + 8], name[VEDIT_PATH];
    if (done && cap > 0) done[0] = 0;
    api_of(from, COUNT(from), temp);
    copy_w(name, VEDIT_PATH, final_path);
    int n = 2, tries = 0;
    while (tries < MOVE_TRIES) {
        if (attrs_of(name) == PLAT_ATTR_INVALID) {
            tries++;
            api_of(to, COUNT(to), name);
            if (plat_move(from, to, 0)) {
                if (done) copy_w(done, cap, name);
                return PLAT_ERR_SUCCESS;
            }
            PlatErr e = plat_last_error();
            if (e != PLAT_ERR_ALREADY_EXISTS && e != PLAT_ERR_FILE_EXISTS) return e ? e : PLAT_ERR_GEN_FAILURE;
        }
        if (n > 10000 || !next_name(final_path, n++, name, VEDIT_PATH)) break;
    }
    return PLAT_ERR_ALREADY_EXISTS;
}

uint32_t vedit_publish(const wchar_t *temp, const wchar_t *final_path, wchar_t *done, int cap) {
    return publish(temp, final_path, done, cap);
}

/* ---- the recovery ---------------------------------------------------------------------------------------------- */

static bool delete_listed(const wchar_t *path) {
    wchar_t api[VEDIT_PATH + 8];
    api_of(api, COUNT(api), path);
    for (int i = 0; i < DELETE_TRIES; i++) {
        uint32_t a = plat_attrs(api);
        if (a == PLAT_ATTR_INVALID) return true;
        if (a & PLAT_ATTR_DIRECTORY) return true;   /* not a file that the export made: leave it */
        if (plat_delete_file(api)) return true;
        plat_sleep(DELETE_WAIT_MS);
    }
    return false;
}

/* False when the drive or the share of a path is not there now. */
static bool root_there(const wchar_t *path) {
#ifdef _WIN32
    wchar_t root[VEDIT_PATH];
    copy_w(root, VEDIT_PATH, path);
    if (root[0] == PLAT_SEP) {   /* the server and the share */
        wchar_t *s = wcschr(root + 2, PLAT_SEP);
        s = s ? wcschr(s + 1, PLAT_SEP) : NULL;
        if (!s) return true;
        s[1] = 0;
    } else root[3] = 0;
    return attrs_of(root) != PLAT_ATTR_INVALID;
#else
    (void)path;
    return true;
#endif
}

/* Handles one journal. True when the journal was deleted. */
static bool recover_one(const wchar_t *path, VeditRecoverFn report, void *user) {
    wchar_t api[VEDIT_PATH + 80];
    api_of(api, COUNT(api), path);
    /* No sharing: a live export has the file open, so this open fails for it. */
    PlatFile *f = plat_file_open(api, PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_OPEN_DELETE);
    if (!f) {
        PlatErr e = plat_last_error();
        bool live = e == PLAT_ERR_SHARING_VIOLATION || e == PLAT_ERR_LOCK_VIOLATION;
        if (report) report(user, live ? VEDIT_RECOVER_LIVE : VEDIT_RECOVER_REFUSED, path, NULL);
        return false;
    }
    VeditJournalData *d = malloc(sizeof *d);
    bool ok = d && read_open(f, d) && vedit_journal_valid(d);
    if (ok) {
        /* A temporary folder that is a link (a junction) or a file is not a folder that the export made. */
        uint32_t da = attrs_of(d->temp_dir);
        if (da != PLAT_ATTR_INVALID && (!(da & PLAT_ATTR_DIRECTORY) || (da & PLAT_ATTR_REPARSE_POINT))) ok = false;
    }
    if (!ok) {
        plat_file_close(f);
        free(d);
        if (report) report(user, VEDIT_RECOVER_REFUSED, path, NULL);
        return false;
    }

    /* The files are on a drive that is away: the journal waits for it. */
    if (!root_there(d->temp_dir)) {
        plat_file_close(f);
        free(d);
        if (report) report(user, VEDIT_RECOVER_KEPT, path, NULL);
        return false;
    }

    bool keep = false;
    wchar_t published[VEDIT_PATH] = L"", out_path[VEDIT_PATH] = L"";
    int out_index = -1;
    for (int i = 0; i < d->nleaves; i++) {
        bool is_out;
        if (leaf_ok(d->leaves[i], &is_out) && is_out) out_index = i;
    }
    if (out_index >= 0) path_join(out_path, VEDIT_PATH, d->temp_dir, d->leaves[out_index]);
    uint32_t oa = out_path[0] ? attrs_of(out_path) : PLAT_ATTR_INVALID;
    bool have_out = oa != PLAT_ATTR_INVALID && !(oa & PLAT_ATTR_DIRECTORY);

    if (have_out && d->state == VEDIT_JOURNAL_PUBLISHING) {
        /* The output passed the check: it gets the final name, or the next free name. */
        if (publish(out_path, d->final_path, published, VEDIT_PATH) != PLAT_ERR_SUCCESS) keep = true;
    } else if (have_out && d->state >= VEDIT_JOURNAL_REPLACING) {
        /* The output goes to the path of the original when that name is free (the original is in the Recycle Bin),
         * else to a free "(edited)" name. The original stays where it is. */
        wchar_t from[VEDIT_PATH + 8], to[VEDIT_PATH + 8];
        api_of(from, COUNT(from), out_path);
        api_of(to, COUNT(to), d->original);
        if (attrs_of(d->original) == PLAT_ATTR_INVALID && plat_move(from, to, 0)) {
            copy_w(published, VEDIT_PATH, d->original);
        } else {
            wchar_t folder[VEDIT_PATH], stem[600], free_name[VEDIT_PATH];
            const wchar_t *leaf = path_leaf(d->original);
            const wchar_t *dot = wcsrchr(leaf, L'.');
            if (!dot || dot == leaf) dot = leaf + wcslen(leaf);
            size_t sl = (size_t)(dot - leaf);
            bool moved = sl < COUNT(stem) && path_parent(d->original, folder, VEDIT_PATH);
            if (moved) {
                wmemcpy(stem, leaf, sl);
                stem[sl] = 0;
                moved = vedit_free_name(folder, stem, dot, free_name, VEDIT_PATH) &&
                        publish(out_path, free_name, published, VEDIT_PATH) == PLAT_ERR_SUCCESS;
            }
            if (!moved) keep = true;
        }
    }

    /* Delete each listed file (the output too, unless it must stay because its move failed). */
    for (int i = 0; i < d->nleaves; i++) {
        if (keep && i == out_index) continue;
        wchar_t p[VEDIT_PATH];
        if (!path_join(p, VEDIT_PATH, d->temp_dir, d->leaves[i])) { keep = true; continue; }
        if (!delete_listed(p)) keep = true;
    }
    wchar_t dir_api[VEDIT_PATH + 8];
    api_of(dir_api, COUNT(dir_api), d->temp_dir);
    if (plat_attrs(dir_api) != PLAT_ATTR_INVALID) plat_remove_dir(dir_api);   /* only when it is empty */

    if (!keep) plat_file_delete_on_close(f, true);
    plat_file_close(f);
    if (report) {
        VeditRecoverWhat what = keep ? VEDIT_RECOVER_KEPT : published[0] ? VEDIT_RECOVER_PUBLISHED : VEDIT_RECOVER_CLEANED;
        report(user, what, path, published[0] ? published : NULL);
    }
    free(d);
    return !keep;
}

static bool journal_name(const wchar_t *name) {
    size_t n = wcslen(name);
    return n > 10 && !_wcsnicmp(name, L"vedit-", 6) && !_wcsicmp(name + n - 4, L".job");
}

int vedit_recover(const wchar_t *journal_dir, VeditRecoverFn report, void *user) {
    if (!journal_dir || !journal_dir[0]) return 0;
    wchar_t pattern[VEDIT_PATH + 16], api[VEDIT_PATH + 32];
    if (!path_join(pattern, COUNT(pattern), journal_dir, L"vedit-*.job")) return 0;
    api_of(api, COUNT(api), pattern);
    PlatDir *dd = plat_dir_open(api, PLAT_DIR_PATTERN);
    if (!dd) return 0;
    /* First the list of names, then the work: the work deletes files of the folder. */
    wchar_t **names = NULL;
    int n = 0, cap = 0;
    PlatDirEntry e;
    while (plat_dir_next(dd, &e)) {
        if ((e.attrs & PLAT_ATTR_DIRECTORY) || !journal_name(e.name)) continue;
        if (n == cap) {
            int nc = cap ? cap * 2 : 16;
            wchar_t **p = realloc(names, (size_t)nc * sizeof *p);
            if (!p) break;
            names = p;
            cap = nc;
        }
        if (!(names[n] = w_dup(e.name))) break;
        n++;
    }
    plat_dir_close(dd);
    int handled = 0;
    for (int i = 0; i < n; i++) {
        wchar_t path[VEDIT_PATH + 80];
        if (path_join(path, COUNT(path), journal_dir, names[i]) && recover_one(path, report, user)) handled++;
        free(names[i]);
    }
    free(names);
    return handled;
}
