/* ui_gitdiff.c: the files column and the diff pane of the large view of the Git timeline (see ui_gitdiff.h).
 *
 * A selected commit asks for two queries: its details (git show -s) and its files (git diff-tree --raw --numstat
 * against the first parent). The work tree asks for git diff HEAD and git ls-files --others. The selected file asks
 * for its diff. All runs are on the log thread of git.c; this file only parses (gitlog.c) and draws. */
#include "ui_gitdiff.h"
#include "git.h"
#include "ui_git.h"
#include "ui_commands.h"
#include "util.h"
#include "plat/plat_file.h"
#include "plat/plat_proc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define CACHE_N 32
#define DIFF_LINES 5000
#define ROW_H 40.0f
#define EMPTY_TREE L"4b825dc642cb6eb9a060e54bf8d69288fbee4904"   /* the tree of no files: the parent of a root commit */

typedef struct Entry {
    char oid[41];             /* "" for the work tree */
    char base[41];            /* explicit start of a comparison, or the first parent when empty */
    GlDetail d;
    GlChanges ch;
    bool have_d, have_ch, fail_d, fail_ch;
    uint64_t used;
} Entry;

static struct {
    wchar_t root[1024];
    Entry cache[CACHE_N];
    int cache_n;
    uint64_t clock;
    Entry work;               /* the work tree: read again at each select */
    Entry *cur;
    int parents;
    bool open;

    uint64_t t_detail, t_files, t_untracked, t_diff;
    bool files_done, untracked_done;   /* the work tree: both parts must come */
    char *untracked;
    size_t untracked_len;

    int sel;                  /* the selected file */
    int diff_for;             /* the file that the diff is for (-1: none asked) */
    BareDoc *doc;
    bool diff_have, diff_failed, diff_binary, diff_cut, show_all;
    bool split, words, ignore_space;
    GlPair *pairs;
    int pair_n, hunk, hunks;
    int first_hunk;           /* the lines before it are the header of the diff */
    char open_path[1024];
} D = { .sel = 0, .diff_for = -1 };

/* A snapshot is a stack of Git tree IDs. No checkout, path resolution or link traversal. */
typedef struct TreeLevel {
    char oid[41];
    int selected;
    size_t path_len;
} TreeLevel;

static struct {
    bool open, failed, blob_failed, binary, compare;
    int focus, scan, hits;
    bool search, filtering;
    char query[192], needle[192], follow[8192];
    bool missing;
    uint64_t tree_job, blob_job;
    GlTree tree;
    TreeLevel stack[256];
    int depth, selected;
    char path[8192];
    BareDoc *doc;
    BareImage image;
    BareVideo video;
    BareSound audio;
    GitOutput media;
    bool playing;
    double started;
    wchar_t temp[1200];
    size_t bytes;
} S;

static void snapshot_clear_file(void) {
    git_query_forget(S.blob_job);
    S.blob_job = 0;
    S.blob_failed = S.binary = S.compare = false;
    S.bytes = 0;
    if (S.video) bare_video_free(S.video);
    if (S.audio) { bare_sound_stop(S.audio); bare_sound_free(S.audio); }
    S.video = S.audio = 0;
    S.playing = false;
    git_output_free(&S.media);
    if (S.temp[0]) plat_delete_file(S.temp);
    S.temp[0] = 0;
    if (S.image) bare_image_free(S.image);
    S.image = 0;
    if (S.doc) bare_doc_set_text(S.doc, "", 0);
}

static void snapshot_close(void) {
    git_query_forget(S.tree_job);
    snapshot_clear_file();
    gl_tree_free(&S.tree);
    if (S.doc) bare_doc_free(S.doc);
    memset(&S, 0, sizeof S);
}

static void snapshot_load(void) {
    git_query_forget(S.tree_job);
    snapshot_clear_file();
    gl_tree_free(&S.tree);
    S.selected = -1;
    S.filtering = S.missing = false;
    TreeLevel *level = &S.stack[S.depth];
    S.path[level->path_len] = 0;
    wchar_t oid[41];
    w_from_u8(oid, 41, level->oid, -1);
    const wchar_t *args[] = { L"--no-lazy-fetch", L"ls-tree", L"-z", oid };
    const wchar_t *recursive[] = { L"--no-lazy-fetch", L"ls-tree", L"-z", L"-r", oid };
    S.tree_job = S.needle[0] ? git_query(D.root, recursive, countof(recursive), (size_t)16 << 20)
                             : git_query(D.root, args, countof(args), (size_t)16 << 20);
    S.failed = !S.tree_job;
    bare_wake();
}

static void snapshot_open(void) {
    if (!D.cur || !D.cur->oid[0]) return;
    S.open = true;
    memcpy(S.stack[0].oid, D.cur->oid, 41);
    snapshot_load();
}

void ui_gitdiff_snapshot(void) {
    if (S.open) snapshot_close();
    else snapshot_open();
    bare_wake();
}

static GlTreeEntry *current_entry(void) {
    return S.selected >= 0 && S.selected < S.tree.n ? &S.tree.entries[S.selected] : NULL;
}

bool ui_gitdiff_blob(char oid[41], char name[256]) {
    GlTreeEntry *e = current_entry();
    if (!S.open || !e || e->submodule || e->folder || e->link) return false;
    memcpy(oid, e->oid, 41);
    const char *leaf = gl_path_name(e->name);
    snprintf(name, 256, "%s", strlen(leaf) < 256 ? leaf : "");
    return true;
}

bool ui_gitdiff_path(char *out, int cap) {
    if (!D.cur || !D.cur->oid[0]) return false;
    const char *name;
    if (S.open) {
        GlTreeEntry *e = current_entry();
        if (!e || e->folder || e->submodule) return false;
        name = e->name;
    } else {
        if (!D.cur->have_ch || D.sel < 0 || D.sel >= D.cur->ch.n) return false;
        name = D.cur->ch.pool + D.cur->ch.f[D.sel].path;
    }
    int n = snprintf(out, (size_t)cap, "%s%s", S.open ? S.path : "", name);
    return n > 0 && n < cap;
}

static void snapshot_select(int index) {
    if (index < 0 || index >= S.tree.n) return;
    snapshot_clear_file();
    S.selected = index;
    if (!S.needle[0]) S.stack[S.depth].selected = index;
    S.missing = false;
    S.follow[0] = 0;
    GlTreeEntry *e = current_entry();
    if (!e->folder && !e->submodule) {
        wchar_t oid[41];
        w_from_u8(oid, 41, e->oid, -1);
        const wchar_t *args[] = { L"--no-lazy-fetch", L"cat-file", L"blob", oid };
        S.blob_job = git_query(D.root, args, countof(args), (size_t)8 << 20);
        S.blob_failed = !S.blob_job;
    }
    bare_wake();
}

static void snapshot_compare(void) {
    GlTreeEntry *e = current_entry();
    if (!e || e->folder || e->submodule) return;
    if (S.compare) { snapshot_select(S.selected); return; }
    wchar_t path[1600], oid[41];
    char name[8192];
    int n = snprintf(name, sizeof name, "%s%s", S.path, e->name);
    if (n <= 0 || n >= (int)sizeof name || !w_from_u8(path, countof(path), name, n)) {
        app_toast("This path is too long to compare.");
        return;
    }
    w_from_u8(oid, 41, D.cur->oid, -1);
    const wchar_t *args[] = { L"--no-lazy-fetch", L"diff", L"--no-textconv", L"--no-ext-diff", L"--no-color",
                              L"--no-renames", oid, L"HEAD", L"--", path };
    snapshot_clear_file();
    S.compare = true;
    S.blob_job = git_query(D.root, args, countof(args), (size_t)8 << 20);
    S.blob_failed = !S.blob_job;
    bare_wake();
}

static void snapshot_enter(void) {
    GlTreeEntry *e = current_entry();
    if (!e || !e->folder) return;
    size_t n = S.stack[S.depth].path_len, len = strlen(e->name);
    if (S.depth + 1 >= countof(S.stack) || n + len + 2 > sizeof S.path) {
        app_toast("This folder path is too long for the snapshot.");
        return;
    }
    memcpy(S.path + n, e->name, len);
    S.path[n + len] = '/';
    TreeLevel *level = &S.stack[++S.depth];
    level->path_len = n + len + 1;
    level->selected = 0;
    memcpy(level->oid, e->oid, 41);
    snapshot_load();
}

static uint32_t png_number(const unsigned char *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}


/* Decode only bounded images. A JPEG frame header follows a sequence of length-prefixed segments. */
static bool preview_size(const unsigned char *p, size_t n) {
    unsigned w = 0, h = 0;
    if (n >= 33 && !memcmp(p, "\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR", 16)) {
        w = png_number(p + 16);
        h = png_number(p + 20);
    } else if (n >= 13 && (!memcmp(p, "GIF87a", 6) || !memcmp(p, "GIF89a", 6))) {
        w = p[6] + 256u * p[7];
        h = p[8] + 256u * p[9];
    } else if (n >= 54 && p[0] == 'B' && p[1] == 'M' && p[14] == 40 &&
               !p[15] && !p[16] && !p[17] && !p[20] && !p[21] && !p[24] && !p[25]) {
        w = p[18] + 256u * p[19];
        h = p[22] + 256u * p[23];
    } else if (n >= 12 && p[0] == 255 && p[1] == 216) {
        for (size_t i = 2; i + 9 <= n && p[i] == 255;) {
            if (p[i + 1] == 255) { i++; continue; }
            size_t len = p[i + 2] * 256u + p[i + 3];
            if (len < 2 || len > n - i - 2) break;
            if (p[i + 1] >= 192 && p[i + 1] <= 194 && len >= 7) {
                h = p[i + 5] * 256u + p[i + 6];
                w = p[i + 7] * 256u + p[i + 8];
                break;
            }
            i += len + 2;
        }
    }
    return w && h && w <= 4096 && h <= 4096 && w * h <= 4000000;
}

static const char *media_ext(const GlTreeEntry *e) {
    if (!e || e->folder || e->submodule || e->link || S.compare) return NULL;
    const char *ext = strrchr(e->name, '.');
    static const char *const types[] = { ".mp4", ".mov", ".wmv", ".mp3", ".wav", ".flac", ".m4a" };
    for (int i = 0; ext && i < countof(types); i++) if (!_stricmp(ext, types[i])) return types[i];
    return NULL;
}

static void media_temp_cleanup(void) {
    if (S.temp[0]) plat_delete_file(S.temp);
}

void ui_gitdiff_stop_media(void) {
    if (S.playing && S.audio) bare_sound_stop(S.audio);
    S.playing = false;
}

static bool snapshot_media_play(void) {
    static bool cleanup;
    if (!cleanup) {
        if (atexit(media_temp_cleanup)) return false;
        cleanup = true;
    }
    const char *ext = media_ext(current_entry());
    if (!ext || !S.media.data || !S.media.len) return false;
    if (!S.temp[0]) {
        wchar_t temp[1024], leaf[96], path[1200];
        uint64_t nonce;
        if (!plat_random(&nonce, sizeof nonce) || !plat_temp_dir(temp, countof(temp))) return false;
        swprintf(leaf, countof(leaf), L"Conqueror-%llx%hs", (unsigned long long)nonce, ext);
        if (!path_join(path, countof(path), temp, leaf)) return false;
        PlatFile *f = plat_file_open(path, PLAT_CREATE_NEW | PLAT_OPEN_WRITE);
        if (!f) return false;
        wcscpy(S.temp, path);
        bool ok = plat_file_write_all(f, S.media.data, S.media.len);
        plat_file_close(f);
        char u[3600];
        if (!ok || !u8_from_w(u, sizeof u, path, -1)) return false;
        if (!_stricmp(ext, ".mp4") || !_stricmp(ext, ".mov") || !_stricmp(ext, ".wmv"))
            S.video = bare_video_load(u, .width = 800, .height = 450);
        S.audio = bare_sound_load(u);
    }
    if (!S.audio && !S.video) return false;
    if (S.playing) {
        ui_gitdiff_stop_media();
    } else {
        S.started = bare_time();
        if (S.audio) bare_sound_play(S.audio, 1);
        S.playing = true;
    }
    bare_wake();
    return true;
}

static void snapshot_media_frame(void) {
    if (!S.playing) return;
    double at = bare_time() - S.started;
    double duration = S.audio ? bare_sound_length(S.audio) : 0;
    if (S.video) {
        BareVideoInfo info = bare_video_info(S.video);
        if (info.duration > duration) duration = info.duration;
        if (info.failed && !S.audio) { S.playing = false; S.blob_failed = true; return; }
        int w, h;
        const unsigned char *pixels = bare_video_pixels(S.video, at, &w, &h);
        if (pixels) {
            BareVec2 prev = S.image ? bare_image_size(S.image) : (BareVec2){0};
            if (S.image && (prev.x != w || prev.y != h)) { bare_image_free(S.image); S.image = 0; }
            if (S.image) bare_image_update(S.image, pixels);
            else S.image = bare_image_from_pixels(w, h, pixels);
        }
    }
    if ((duration > 0 && at >= duration) || (!duration && at > 30)) S.playing = false;
    bare_wake();
}
static void snapshot_preview(GitOutput *o) {
    S.bytes = o->len;
    const unsigned char *p = (const unsigned char *)o->data;
    if (preview_size(p, o->len)) {
        S.image = bare_image_from_memory(p, (int)o->len);
        if (S.image) return;
    }
    if (media_ext(current_entry())) {
        S.media = *o;
        memset(o, 0, sizeof *o);
        return;
    }
    if (!S.doc) S.doc = bare_doc_create();
    if (!S.doc) { S.blob_failed = true; return; }
    S.binary = memchr(p, 0, o->len) != NULL;
    if (S.binary) {
        char hex[16384];
        int at = 0;
        for (size_t i = 0; i < o->len && i < 4096; i++) {
            if (!(i % 16)) at += snprintf(hex + at, sizeof hex - at, "%04x  ", (unsigned)i);
            at += snprintf(hex + at, sizeof hex - at, "%02x%c", p[i], i % 16 == 15 ? '\n' : ' ');
        }
        bare_doc_set_text(S.doc, hex, at);
    } else {
        bare_doc_set_text(S.doc, o->data, (int)o->len);
    }
    bare_doc_select(S.doc, (BareTextPos){ 0, 0 }, (BareTextPos){ 0, 0 });
}

static void snapshot_tick(void) {
    GitOutput o;
    bool failed = false;
    if (S.tree_job && git_query_take(S.tree_job, &o, &failed)) {
        S.tree_job = 0;
        S.failed = failed || o.code || !gl_tree_parse_paths(o.data, o.len, S.needle[0] != 0, &S.tree);
        git_output_free(&o);
        S.scan = S.hits = 0;
        S.filtering = S.needle[0] != 0 && !S.failed;
        if (!S.filtering && S.tree.n) {
            int index = S.stack[S.depth].selected;
            if (S.follow[0]) {
                char *slash = strchr(S.follow, '/');
                size_t len = slash ? (size_t)(slash - S.follow) : strlen(S.follow);
                index = -1;
                for (int j = 0; j < S.tree.n; j++) {
                    GlTreeEntry *item = &S.tree.entries[j];
                    if (strlen(item->name) == len && !memcmp(item->name, S.follow, len) && (!slash || item->folder)) {
                        index = j;
                        break;
                    }
                }
                if (index < 0) S.missing = true;
                else if (slash) {
                    memmove(S.follow, slash + 1, strlen(slash + 1) + 1);
                    S.selected = S.stack[S.depth].selected = index;
                    snapshot_enter();
                    return;
                }
            }
            if (index >= 0) snapshot_select(index);
            bare_scroll_to(BARE_ID("gs_tree"), -1, index < 0 ? 0 : index * 32.0f, true);
        }
        bare_wake();
    }
    if (S.filtering) {
        int len = (int)strlen(S.needle);
        for (int k = 0; k < 1024 && S.scan < S.tree.n; k++) {
            GlTreeEntry item = S.tree.entries[S.scan++];
            if (u8_contains_ci(item.name, (int)strlen(item.name), S.needle, len)) S.tree.entries[S.hits++] = item;
        }
        if (S.scan == S.tree.n) {
            S.filtering = false;
            S.tree.n = S.hits;
            if (S.hits) snapshot_select(0);
            bare_scroll_to(BARE_ID("gs_tree"), -1, 0, true);
        }
        bare_wake();
    }
    if (S.blob_job && git_query_take(S.blob_job, &o, &failed)) {
        S.blob_job = 0;
        S.blob_failed = failed || o.code;
        if (!S.blob_failed) snapshot_preview(&o);
        git_output_free(&o);
        bare_wake();
    }
}

static void entry_free(Entry *e) {
    gl_detail_free(&e->d);
    gl_changes_free(&e->ch);
    memset(e, 0, sizeof *e);
}

static void forget_all(void) {
    git_query_forget(D.t_detail);
    git_query_forget(D.t_files);
    git_query_forget(D.t_untracked);
    git_query_forget(D.t_diff);
    D.t_detail = D.t_files = D.t_untracked = D.t_diff = 0;
}

static void diff_reset(void) {
    git_query_forget(D.t_diff);
    D.t_diff = 0;
    D.diff_for = -1;
    free(D.pairs);
    D.pairs = NULL;
    D.pair_n = D.hunks = 0;
    D.hunk = -1;
    D.diff_have = D.diff_failed = D.diff_binary = D.diff_cut = D.show_all = false;
    D.first_hunk = 0;
    if (D.doc) bare_doc_set_text(D.doc, "", 0);
}

static Entry *cache_get(const char *oid, const char *base) {
    for (int i = 0; i < D.cache_n; i++)
        if (!strcmp(D.cache[i].oid, oid) && !strcmp(D.cache[i].base, base)) { D.cache[i].used = ++D.clock; return &D.cache[i]; }
    int slot = D.cache_n;
    if (D.cache_n == CACHE_N) {   /* drop the entry that was used last the longest time ago */
        slot = 0;
        for (int i = 1; i < CACHE_N; i++)
            if (D.cache[i].used < D.cache[slot].used) slot = i;
        entry_free(&D.cache[slot]);
    } else {
        D.cache_n++;
    }
    Entry *e = &D.cache[slot];
    memset(e, 0, sizeof *e);
    snprintf(e->oid, sizeof e->oid, "%s", oid);
    snprintf(e->base, sizeof e->base, "%s", base);
    e->used = ++D.clock;
    return e;
}

static void wide(wchar_t *out, int cap, const char *s) { w_from_u8(out, cap, s, -1); }

static void diff_pair(const Entry *e, wchar_t oid[41], wchar_t par[48]) {
    wide(oid, 41, e->oid);
    if (e->base[0]) wide(par, 48, e->base);
    else if (D.parents > 0) swprintf(par, 48, L"%ls^1", oid);
    else wcscpy(par, EMPTY_TREE);
}

static void ask_parts(void) {
    Entry *e = D.cur;
    if (!e) return;
    if (!e->oid[0]) {   /* the work tree */
        static const wchar_t *const a_diff[] = { L"diff", L"-r", L"-M", L"-z", L"--raw", L"--numstat", L"--no-color",
                                                 L"--no-ext-diff", L"--no-textconv", L"HEAD", L"--" };
        static const wchar_t *const a_new[] = { L"ls-files", L"-z", L"--others", L"--exclude-standard" };
        D.t_files = git_query(D.root, a_diff, countof(a_diff), (size_t)8 << 20);
        D.t_untracked = git_query(D.root, a_new, countof(a_new), (size_t)8 << 20);
        D.files_done = D.untracked_done = false;
        free(D.untracked);
        D.untracked = NULL;
        D.untracked_len = 0;
        if (!D.t_files || !D.t_untracked) e->fail_ch = true;
        return;
    }
    wchar_t oid[41], par[48];
    diff_pair(e, oid, par);
    if (!e->have_d && !e->fail_d) {
        const wchar_t *a[] = { L"show", L"-s", L"--no-color",
                               L"--format=%H%x00%an%x00%ae%x00%at%x00%cn%x00%ce%x00%ct%x00%P%x00%B", oid, L"--" };
        D.t_detail = git_query(D.root, a, countof(a), (size_t)2 << 20);
        if (!D.t_detail) e->fail_d = true;
    }
    if (!e->have_ch && !e->fail_ch) {
        const wchar_t *a[] = { L"diff-tree", L"--no-ext-diff", L"--no-textconv", L"-r", L"-M", L"-z", L"--raw", L"--numstat", L"--no-commit-id", par, oid,
                               L"--" };
        D.t_files = git_query(D.root, a, countof(a), (size_t)8 << 20);
        if (!D.t_files) e->fail_ch = true;
    }
}

void ui_gitdiff_select(const wchar_t *root, const char *oid, int parents, bool extend) {
    if (!root) return;
    bool browse = S.open && oid && !extend && !wcscmp(root, D.root);
    D.open = true;
    if (wcscmp(root, D.root)) {   /* another repository: the cache is for the old one */
        forget_all();
        for (int i = 0; i < D.cache_n; i++) entry_free(&D.cache[i]);
        D.cache_n = 0;
        entry_free(&D.work);
        wcsncpy(D.root, root, 1023);
        D.root[1023] = 0;
        D.cur = NULL;
    }
    Entry *want = oid ? NULL : &D.work;
    char base[41] = "";
    if (oid && D.cur && D.cur->oid[0]) {
        if (extend) {
            const char *from = D.cur->base[0] ? D.cur->base : D.cur->oid;
            if (strcmp(from, oid)) memcpy(base, from, sizeof base);
        }
        if (!strcmp(D.cur->oid, oid) && !strcmp(D.cur->base, base) && !extend) return;
    }
    char follow[8192] = "";
    if (browse) {
        GlTreeEntry *item = current_entry();
        if (S.follow[0]) snprintf(follow, sizeof follow, "%s%s", S.path, S.follow);
        else if (item) {
            int n = snprintf(follow, sizeof follow, "%s%s", S.path, item->name);
            if (n < 0 || n >= (int)sizeof follow) follow[0] = 0;
        }
    }
    snapshot_close();
    forget_all();
    diff_reset();
    D.sel = 0;
    D.parents = parents;
    if (want) {   /* the work tree changes all the time: read it again */
        entry_free(&D.work);
        D.cur = &D.work;
    } else {
        D.cur = cache_get(oid, base);
        D.cur->fail_d = D.cur->fail_ch = false;   /* a run that failed (for example the time limit) gets a new try */
    }
    ask_parts();
    if (browse) {
        snprintf(S.follow, sizeof S.follow, "%s", follow);
        snapshot_open();
    }
    bare_scroll_to(BARE_ID("gd_files"), -1, 0, true);
    bare_wake();
}

void ui_gitdiff_close(void) {
    snapshot_close();
    forget_all();
    diff_reset();
    D.open = false;
    D.words = D.split = D.ignore_space = false;
    D.cur = NULL;
}

static void ask_diff(void) {
    Entry *e = D.cur;
    if (!e || !e->have_ch || D.sel < 0 || D.sel >= e->ch.n || D.diff_for == D.sel) return;
    git_query_forget(D.t_diff);
    D.diff_have = D.diff_failed = D.diff_binary = D.diff_cut = false;
    D.diff_for = D.sel;
    D.show_all = false;
    free(D.pairs);
    D.pairs = NULL;
    D.pair_n = D.hunks = 0;
    D.hunk = -1;
    const GlFile *f = &e->ch.f[D.sel];
    wchar_t path[1024], old[1024], oid[41], par[48];
    wide(path, 1024, e->ch.pool + f->path);
    wide(old, 1024, e->ch.pool + f->old);
    const wchar_t *a[16];
    int n = 0;
    a[n++] = L"diff";
    a[n++] = L"--no-color";
    a[n++] = L"--no-ext-diff";
    a[n++] = L"--no-textconv";
    if (D.ignore_space) a[n++] = L"--ignore-all-space";
    if (D.words) a[n++] = L"--word-diff=plain";
    if (f->status == '?') {   /* a new file that git does not track: all its lines are new */
        a[n++] = L"--no-index";
        a[n++] = L"--";
        a[n++] = L"/dev/null";
        a[n++] = path;
    } else {
        a[n++] = L"-M";
        if (!e->oid[0]) {
            a[n++] = L"HEAD";
        } else {
            diff_pair(e, oid, par);
            a[n++] = par;
            a[n++] = oid;
        }
        a[n++] = L"--";
        if (f->old) a[n++] = old;
        a[n++] = path;
    }
    D.t_diff = git_query(D.root, a, n, (size_t)32 << 20);
    if (!D.t_diff) D.diff_failed = true;
}

static void set_diff(const char *data, size_t len) {
    if (!D.doc) D.doc = bare_doc_create();
    if (!D.doc) { D.diff_failed = true; return; }
    size_t show = gl_diff_view(data, len, D.show_all ? 0x7fffffff : DIFF_LINES, &D.diff_binary, &D.diff_cut);
    bare_doc_set_text(D.doc, data ? data : "", (int)show);
    D.first_hunk = 0;
    int lines = bare_doc_lines(D.doc);
    for (int i = 0; i < lines; i++) {
        int n = 0;
        const char *s = bare_doc_line(D.doc, i, &n);
        if (n >= 2 && s[0] == '@' && s[1] == '@') { D.first_hunk = i; break; }
        D.first_hunk = i + 1;
    }
    D.hunks = 0;
    D.hunk = -1;
    free(D.pairs);
    D.pairs = NULL;
    D.pair_n = 0;
    for (int i = D.first_hunk; i < lines; i++) {
        int n;
        const char *s = bare_doc_line(D.doc, i, &n);
        if (n >= 3 && !memcmp(s, "@@ ", 3)) D.hunks++;
    }
    bare_doc_select(D.doc, (BareTextPos){ 0, 0 }, (BareTextPos){ 0, 0 });
    D.diff_have = true;
}

static char *diff_keep;   /* the whole diff, for "Show all" */
static size_t diff_keep_len;

void ui_gitdiff_tick(void) {
    if (!D.open || !D.cur) return;
    if (S.open) snapshot_tick();
    Entry *e = D.cur;
    GitOutput o;
    bool failed = false;
    if (D.t_detail && git_query_take(D.t_detail, &o, &failed)) {
        D.t_detail = 0;
        if (!failed && o.code == 0 && gl_parse_detail(o.data, o.len, &e->d)) e->have_d = true;
        else e->fail_d = true;
        git_output_free(&o);
        bare_wake();
    }
    if (D.t_files && git_query_take(D.t_files, &o, &failed)) {
        D.t_files = 0;
        D.files_done = true;
        gl_changes_free(&e->ch);
        if (!failed && o.code == 0 && gl_parse_changes(o.data, o.len, &e->ch)) {
            if (e->oid[0]) e->have_ch = true;
        } else {
            e->fail_ch = true;
        }
        git_output_free(&o);
        bare_wake();
    }
    if (D.t_untracked && git_query_take(D.t_untracked, &o, &failed)) {
        D.t_untracked = 0;
        D.untracked_done = true;
        if (!failed && o.code == 0) {
            free(D.untracked);
            D.untracked = o.data, D.untracked_len = o.len;
            o.data = NULL;
        }
        git_output_free(&o);
        bare_wake();
    }
    if (!e->oid[0] && !e->have_ch && !e->fail_ch && D.files_done && D.untracked_done) {
        if (D.untracked) gl_add_untracked(D.untracked, D.untracked_len, &e->ch);   /* after the changed files */
        e->have_ch = true;
    }
    if (D.t_diff && git_query_take(D.t_diff, &o, &failed)) {
        D.t_diff = 0;
        if (!failed && (o.code == 0 || o.code == 1)) {   /* git diff --no-index gives 1 when the files differ */
            free(diff_keep);
            diff_keep = o.data, diff_keep_len = o.len;
            o.data = NULL;
            set_diff(diff_keep, diff_keep_len);
        } else {
            D.diff_failed = true;
        }
        git_output_free(&o);
        bare_wake();
    }
    if (!S.open) ask_diff();
}

const GlDetail *ui_gitdiff_detail(bool *failed) {
    if (failed) *failed = D.cur && D.cur->fail_d;
    return D.cur && D.cur->have_d ? &D.cur->d : NULL;
}

/* ---- the files column ------------------------------------------------------------------------------------------ */

static GitState file_state(char st) {
    switch (st) {
    case 'A': case 'C': return GIT_ADDED;
    case 'D': return GIT_DELETED;
    case 'R': return GIT_RENAMED;
    case '?': return GIT_UNTRACKED;
    default: return GIT_MODIFIED;
    }
}

static const char *state_word(char st) {
    switch (st) {
    case 'A': case 'C': return "Added";
    case 'D': return "Deleted";
    case 'R': return "Renamed";
    case '?': return "Not tracked";
    case 'T': return "Type changed";
    default: return "Modified";
    }
}

static BareColor alpha(BareColor c, uint8_t a) { c.a = a; return c; }

static void change_bar(int ins, int del) {
    int tot = ins + del, g = tot ? (int)(5.0f * (float)ins / (float)tot + 0.5f) : 0;
    bare_row(.gap = 2, .align = BARE_CENTER, .passthrough = true) {
        for (int k = 0; k < 5; k++)
            bare_box(.width = 6, .height = 6, .radius = 1.5f, .color = !tot ? L.track : k < g ? L.good : L.danger,
                     .passthrough = true);
    }
}

static void snapshot_search(void) {
    S.search = !S.search;
    if (S.search) S.focus = 2;
    else {
        S.query[0] = S.needle[0] = S.follow[0] = 0;
        bare_focus(0);
        snapshot_load();
    }
    bare_wake();
}

static void snapshot_files(void) {
    int chosen = -1;
    bare_column(.width = BARE_GROW, .height = BARE_GROW) {
        bare_row(.height = 40, .width = BARE_GROW, .align = BARE_CENTER, .gap = 6, .pad = { 0, 8, 0, 8 }) {
            if (ui_icon_button(BARE_ID("gs_up"), IC_UP, S.depth > 0 && !S.search, "Parent folder (Backspace)").clicked && S.depth) {
                S.depth--;
                S.follow[0] = 0;
                snapshot_load();
            }
            bare_row(.width = BARE_GROW, .clip = true) {
                bare_text(S.depth ? S.path : "Snapshot", .font = app.font_semibold, .size = 13, .color = L.text,
                          .nowrap = true, .ellipsis = true);
            }
            if (ui_icon_button(BARE_ID("gs_find"), IC_SEARCH, true, "Find files in this tree (Ctrl+P)").clicked)
                snapshot_search();
            if (ui_icon_button(BARE_ID("gs_close"), IC_CLOSE, true, "Return to changes (Ctrl+B)").clicked)
                ui_cmd(UC_GIT_SNAPSHOT, active_tab());
        }
        if (S.search) {
            if (S.focus) { bare_focus(BARE_ID("gs_query")); S.focus--; bare_wake(); }
            BareBox box = { .padding = 6, .color = L.field, .border = 1, .border_color = L.field_border };
            BareTextStyle style = { .font = app.font, .size = 13, .color = L.text };
            BareState field = bare_input(S.query, sizeof S.query, .id = BARE_ID("gs_query"), .width = BARE_GROW,
                                         .style = &box, .text_style = &style, .caret = L.text,
                                         .placeholder = "File path", .label = "Find historical files");
            if (field.submitted) {
                S.follow[0] = 0;
                snprintf(S.needle, sizeof S.needle, "%s", S.query);
                snapshot_load();
                bare_focus(0);
            }
        }
        bare_column(.id = BARE_ID("gs_tree"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                    .pad = { 0, 6, 8, 6 }, .a11y = { .role = BARE_ROLE_LIST, .label = "Historical files" }) {
            bare_visible(i, S.filtering ? 0 : S.tree.n, 32) {
                const GlTreeEntry *e = &S.tree.entries[i];
                bool on = i == S.selected;
                bare_row(.id = BARE_IDI("gs_item", i), .width = BARE_GROW, .height = 32, .gap = 8, .align = BARE_CENTER,
                         .pad = { 0, 8, 0, 8 }, .radius = 5, .color = on ? alpha(L.accent, 42) : BARE_CLEAR,
                         .hover = { .color = L.hover }, .cursor = BARE_CURSOR_HAND,
                         .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = e->name, .selected = on }) {
                    if (bare_this().clicked) chosen = i;
                    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .passthrough = true) {
                        ui_icon(e->folder ? IC_FOLDER : e->link || e->submodule ? IC_LINK : IC_DOC, 14, L.muted);
                        bare_text(e->name, .font = app.font, .size = 13, .color = L.text, .nowrap = true, .ellipsis = true);
                    }
                }
            }
        }
    }
    if (chosen >= 0) {
        snapshot_select(chosen);
        snapshot_enter();
    }
}

const char *ui_gitdiff_files(void) {
    if (S.open) { snapshot_files(); return NULL; }
    const char *open = NULL;
    Entry *e = D.cur;
    bare_column(.width = BARE_GROW, .height = BARE_GROW) {
        if (e && e->oid[0]) {
            char label[64];
            if (e->base[0]) snprintf(label, sizeof label, "Compare %.8s to %.8s", e->base, e->oid);
            else snprintf(label, sizeof label, "Shift+arrows to compare");
            bare_row(.height = 34, .width = BARE_GROW, .pad = { 2, 8, 0, 8 }, .align = BARE_CENTER) {
                if (ui_icon_button(BARE_ID("gs_open"), IC_FOLDER, true, "Browse snapshot (Ctrl+B)").clicked)
                    ui_cmd(UC_GIT_SNAPSHOT, active_tab());
                bare_text(label, .font = app.font, .size = 12, .color = e->base[0] ? L.text : L.muted, .nowrap = true);
            }
        }
        /* the header */
        bare_row(.width = BARE_GROW, .height = 40, .pad = { 0, 12, 0, 14 }, .gap = 8, .align = BARE_CENTER) {
            if (!e || (!e->have_ch && !e->fail_ch)) {
                bare_text("Files", .font = app.font_semibold, .size = 13, .color = L.text, .nowrap = true);
            } else if (e->fail_ch) {
                bare_text("Git couldn't read the files.", .font = app.font, .size = 12, .color = L.muted,
                          .nowrap = true);
            } else {
                char head[48], ins[16], del[16];
                snprintf(head, sizeof head, "%d %s changed", e->ch.n, e->ch.n == 1 ? "file" : "files");
                snprintf(ins, sizeof ins, "+%d", e->ch.ins);
                snprintf(del, sizeof del, "\xE2\x88\x92%d", e->ch.del);
                bare_text(head, .font = app.font_semibold, .size = 13, .color = L.text, .nowrap = true);
                bare_box(.width = BARE_GROW);
                bare_text(ins, .font = app.font, .size = 12, .color = L.good, .nowrap = true);
                bare_text(del, .font = app.font, .size = 12, .color = L.danger, .nowrap = true);
            }
        }
        bare_column(.id = BARE_ID("gd_files"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                    .pad = { 0, 6, 8, 6 }, .a11y = { .role = BARE_ROLE_LIST, .label = "Changed files" }) {
            bare_visible(i, e && e->have_ch ? e->ch.n : 0, ROW_H) {
                const GlFile *f = &e->ch.f[i];
                const char *path = e->ch.pool + f->path, *name = gl_path_name(path);
                char folder[1024];
                size_t fl = (size_t)(name - path);
                if (fl) fl--;   /* without the last "/" */
                if (fl >= sizeof folder) fl = sizeof folder - 1;
                memcpy(folder, path, fl);
                folder[fl] = 0;
                if (f->old) snprintf(folder, sizeof folder, "from %s", e->ch.pool + f->old);
                bool on = i == D.sel;
                char label[1200];
                snprintf(label, sizeof label, "%s, %s", path, state_word(f->status));
                bare_row(.id = BARE_IDI("gd_file", i), .width = BARE_GROW, .height = ROW_H, .pad = { 0, 8, 0, 8 },
                         .gap = 9, .align = BARE_CENTER, .radius = L.liquid ? 10.0f : 4.0f,
                         .color = on ? (L.dark ? BARE_RGBA(255, 255, 255, 22) : BARE_RGBA(0, 0, 0, 14)) : BARE_CLEAR,
                         .hover = { .color = L.hover }, .animate = L.fast, .focusable = true,
                         .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = label, .selected = on }) {
                    BareState st = bare_this();
                    if (st.clicked) { D.sel = i; bare_wake(); }
                    if (st.double_clicked) {
                        snprintf(D.open_path, sizeof D.open_path, "%s", path);
                        open = D.open_path;
                    }
                    bare_box(.width = 3, .height = 20, .radius = 1.5f, .color = on ? L.accent : BARE_CLEAR,
                             .passthrough = true);
                    bare_box(.width = 7, .height = 7, .radius = 3.5f, .color = ui_git_color(file_state(f->status)),
                             .passthrough = true);
                    bare_column(.width = BARE_GROW, .gap = 1, .passthrough = true) {
                        bare_text(name, .font = app.font, .size = 13, .color = L.text, .nowrap = true, .ellipsis = true);
                        if (folder[0])
                            bare_text(folder, .font = app.font, .size = 11, .color = L.muted, .nowrap = true,
                                      .ellipsis = true);
                    }
                    if (f->flags & GL_FILE_BINARY) bare_text("bin", .font = app.font, .size = 10.5f, .color = L.muted);
                    else change_bar(f->ins, f->del);
                }
            }
            if (e && e->have_ch && !e->ch.n)
                bare_row(.pad = { 6, 8, 0, 8 }) {
                    bare_text(e->base[0] ? "The two snapshots match." : e->oid[0] ? "This commit changes no files." : "No uncommitted changes.",
                              .font = app.font, .size = 12, .color = L.muted);
                }
        }
    }
    return open;
}

bool ui_gitdiff_keys(void) {
    if (S.open && bare_key_down(BARE_KEY_CTRL) && bare_key_pressed(BARE_KEY_P)) {
        snapshot_search();
        return true;
    }
    if (bare_key_down(BARE_KEY_CTRL) && bare_key_pressed(BARE_KEY_B)) {
        ui_cmd(UC_GIT_SNAPSHOT, active_tab());
        return true;
    }
    if (S.open) {
        if (S.filtering || S.tree_job) return true;
        if (bare_key_pressed(BARE_KEY_BACKSPACE) && S.search) snapshot_search();
        else if (bare_key_pressed(BARE_KEY_BACKSPACE) && S.depth) {
            S.follow[0] = 0;
            S.depth--;
            snapshot_load();
        } else if (bare_key_pressed(BARE_KEY_ENTER)) snapshot_enter();
        else if (bare_focused() != BARE_ID("gs_doc")) {
            int step = bare_key_pressed(BARE_KEY_DOWN) ? 1 : bare_key_pressed(BARE_KEY_UP) ? -1 : 0;
            if (step) {
                snapshot_select(S.selected + step);
                bare_scroll_to(BARE_ID("gs_tree"), -1, S.selected > 2 ? (S.selected - 2) * 32.0f : 0, false);
            }
        }
        return true;
    }
    Entry *e = D.cur;
    if (!e || !e->have_ch || !e->ch.n || bare_focused() == BARE_ID("gd_diff")) return false;
    int d = bare_key_pressed(BARE_KEY_DOWN) ? 1 : bare_key_pressed(BARE_KEY_UP) ? -1 : 0;
    if (!d) return false;
    int s = D.sel + d;
    if (s < 0) s = 0;
    if (s >= e->ch.n) s = e->ch.n - 1;
    if (s != D.sel) {
        D.sel = s;
        float y = (float)s * ROW_H - 80;   /* keep the row in view, 80 px below the top */
        bare_scroll_to(BARE_ID("gd_files"), -1, y < 0 ? 0 : y, false);
        bare_wake();
    }
    return true;
}

/* ---- the diff pane --------------------------------------------------------------------------------------------- */

static int diff_spans(void *user, const BareDoc *doc, int line, BareHighlight *out, int cap) {
    (void)user;
    if (cap <= 0) return 0;
    int n = 0;
    const char *s = bare_doc_line(doc, line, &n);
    if (n <= 0) return 0;
    if (D.words && !S.compare && line >= D.first_hunk && s[0] != '@') {
        int spans = 0;
        for (int i = 0; i + 1 < n && spans < cap; i++) {
            bool removed = s[i] == '[' && s[i + 1] == '-';
            if (!removed && !(s[i] == '{' && s[i + 1] == '+')) continue;
            int end = i + 2;
            while (end + 1 < n && !(s[end] == (removed ? '-' : '+') && s[end + 1] == (removed ? ']' : '}'))) end++;
            if (end + 1 >= n) break;
            BareColor color = removed ? L.danger : L.good;
            out[spans++] = (BareHighlight){ .start = i, .end = end + 2, .color = app.high_contrast ? L.text : color,
                                            .background = alpha(color, 30), .strike = removed, .weight = BARE_BOLD };
            i = end + 1;
        }
        return spans;
    }
    char c = !S.compare && line < D.first_hunk ? 'h' : s[0];
    if (c != '-' && c != '+' && c != '@' && c != 'h') return 0;
    BareHighlight h = { .start = 0, .end = n };
    if (app.high_contrast) {
        if (c == '-') h.strike = true;
        else if (c == '@' || c == 'h') h.weight = BARE_BOLD;
        else return 0;
    } else if (c == 'h') {
        h.color = L.muted;
    } else if (c == '-') {
        h.color = L.dark ? BARE_RGB(245, 140, 140) : BARE_RGB(170, 30, 30);
        h.background = L.dark ? BARE_RGBA(240, 80, 80, 36) : BARE_RGBA(220, 40, 40, 24);
    } else if (c == '+') {
        h.color = L.dark ? BARE_RGB(130, 215, 130) : BARE_RGB(0, 110, 0);
        h.background = L.dark ? BARE_RGBA(80, 200, 80, 32) : BARE_RGBA(40, 160, 40, 24);
    } else {
        h.color = L.dark ? BARE_RGB(110, 180, 255) : BARE_RGB(0, 60, 190);
        h.background = L.dark ? BARE_RGBA(110, 180, 255, 18) : BARE_RGBA(0, 60, 190, 12);
    }
    out[0] = h;
    return 1;
}

static void pane_note(const char *msg) {
    bare_stack(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER) {
        bare_text(msg, .font = app.font, .size = 13, .color = L.muted, .nowrap = true);
    }
}

static void snapshot_pane(void) {
    snapshot_media_frame();
    GlTreeEntry *e = current_entry();
    char title[256];
    snprintf(title, sizeof title, "Read-only  \xC2\xB7  %.8s  \xC2\xB7  %s", D.cur->oid, e ? e->name : "");
    bare_column(.width = BARE_GROW, .height = BARE_GROW) {
        bare_row(.height = 40, .width = BARE_GROW, .align = BARE_CENTER, .pad = { 0, 10, 0, 10 }) {
            bare_row(.width = BARE_GROW, .clip = true) {
                bare_text(title, .font = app.font_semibold, .size = 13, .color = L.text, .nowrap = true, .ellipsis = true);
            }
            if (S.media.len && ui_button(BARE_ID("gs_play"), 0, S.playing ? "Stop" : "Play", true, false).clicked)
                ui_cmd(UC_GIT_MEDIA, active_tab());
            if (e && !e->folder && !e->submodule && !e->link &&
                ui_icon_button(BARE_ID("gs_export"), IC_COPY, true, "Save a new copy in a folder").clicked)
                ui_cmd(UC_GIT_EXPORT, active_tab());
            if (e && !e->folder && !e->submodule &&
                ui_icon_button(BARE_ID("gs_history"), IC_HISTORY, true, "Show file history").clicked)
                ui_cmd(UC_GIT_FILE_LOG, active_tab());
            if (e && !e->folder && !e->submodule &&
                ui_button(BARE_ID("gs_compare"), IC_LIST, S.compare ? "File" : "Compare to HEAD", true, false).clicked)
                snapshot_compare();
        }
        bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
        if (S.failed) pane_note("Git couldn't read this tree. Check the local objects.");
        else if (S.tree_job || S.blob_job) pane_note("Loading snapshot\xE2\x80\xA6");
        else if (S.filtering) pane_note("Searching paths\xE2\x80\xA6");
        else if (S.missing) pane_note("This path doesn't exist in this commit.");
        else if (!e) pane_note(S.needle[0] ? "No matching paths." : "This folder is empty.");
        else if (e->folder) pane_note("Folder");
        else if (e->submodule) pane_note(e->oid);
        else if (S.blob_failed) pane_note("Preview needs a local file of 8 MiB or less.");
        else if (!S.bytes) pane_note(S.compare ? "No difference from HEAD." : "This file is empty.");
        else if (S.image) {
            bare_stack(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER) {
                BareRect r = bare_this().rect;
                BareVec2 size = bare_image_size(S.image);
                float scale = r.w / size.x;
                if (scale > r.h / size.y) scale = r.h / size.y;
                if (scale > 1) scale = 1;
                if (scale > 0) bare_box(.width = size.x * scale, .height = size.y * scale, .image = S.image);
            }
        } else if (S.media.len) {
            pane_note(S.playing ? "Playing historical media" : "Play a temporary copy of this revision.");
        } else if (S.doc) {
            if (!S.compare && (S.binary || e->link || e->executable)) {
                const char *kind = S.binary ? (S.bytes > 4096 ? "Hex preview of the first 4096 bytes" : "Hex preview")
                                             : e->link ? "Symbolic link target" : "Executable file";
                bare_text(kind, .font = app.font, .size = 12, .color = L.muted);
            }
            BareBox box = { .pad = { 8, 8, 8, 8 }, .color = L.panel };
            BareTheme saved = *bare_theme(), theme = saved;
            theme.text = L.text;
            theme.muted = L.muted;
            theme.surface = L.panel;
            bare_set_theme(&theme);
            bare_editor(S.doc, .id = BARE_ID("gs_doc"), .style = &box, .size = 12.5f, .line_height = 1.45f,
                        .read_only = true, .spans = S.compare ? diff_spans : NULL, .spans_version = S.compare ? 1 : 0,
                        .label = "Snapshot contents", .caret = L.text, .selection = alpha(L.accent, 85));
            bare_set_theme(&saved);
        }
    }
}

bool ui_gitdiff_split(void) {
    return D.open && D.split && !S.open && D.cur && D.cur->have_ch && D.cur->ch.n;
}

static bool split_build(void) {
    if (D.pairs) return true;
    int lines = bare_doc_lines(D.doc);
    if (lines < 1 || lines > 1000000) return false;
    char *kinds = malloc((size_t)lines);
    D.pairs = malloc((size_t)lines * sizeof *D.pairs);
    if (!kinds || !D.pairs) { free(kinds); free(D.pairs); D.pairs = NULL; return false; }
    for (int i = 0; i < lines; i++) {
        int n;
        const char *s = bare_doc_line(D.doc, i, &n);
        kinds[i] = n && i >= D.first_hunk ? s[0] : ' ';
    }
    D.pair_n = gl_diff_pairs(kinds, lines, D.pairs);
    free(kinds);
    bare_scroll_to(BARE_ID("gd_split_rows"), -1, 0, true);
    return true;
}

static void split_cell(int line, bool right) {
    int n = 0;
    const char *s = line < 0 ? NULL : bare_doc_line(D.doc, line, &n);
    bool change = n && line >= D.first_hunk && s[0] == (right ? '+' : '-');
    BareColor tone = right ? L.good : L.danger;
    bare_row(.width = BARE_GROW, .height = 21, .clip = true, .pad = { 0, 6, 0, 6 }, .align = BARE_CENTER,
             .color = change ? alpha(tone, 28) : line < 0 ? L.hover : BARE_CLEAR) {
        if (n) {
            char text[2048];
            int take = n < (int)sizeof text ? n : (int)sizeof text - 1;
            if (take < n) while (take && ((unsigned char)s[take] & 192) == 128) take--;
            memcpy(text, s, (size_t)take);
            text[take] = 0;
            bare_text(text, .font = BARE_MONO, .size = 12, .color = line < D.first_hunk ? L.muted : L.text,
                      .nowrap = true, .ellipsis = true);
        }
    }
}

static void split_view(void) {
    if (!split_build()) { pane_note("This patch is too large for Split. Use Unified."); return; }
    bare_column(.id = BARE_ID("gd_split_rows"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y) {
        bare_visible(i, D.pair_n, 21) {
            bare_row(.width = BARE_GROW, .height = 21) {
                split_cell(D.pairs[i].left, false);
                bare_box(.width = 1, .height = 21, .color = L.hairline);
                split_cell(D.pairs[i].right, true);
            }
        }
    }
}

bool ui_gitdiff_command(int id) {
    if (id == UC_GIT_MEDIA) {
        if (S.open && snapshot_media_play()) return true;
        app_toast("Couldn't play this historical file.");
        return false;
    }
    if (!D.open || S.open || !D.cur || !D.cur->have_ch || !D.cur->ch.n) return false;
    if (id == UC_GIT_SPLIT) {
        D.split = !D.split;
        if (D.words) { D.words = false; diff_reset(); }
    } else if (id == UC_GIT_WORDS || id == UC_GIT_SPACE) {
        if (id == UC_GIT_WORDS) { D.words = !D.words; D.split = false; }
        else D.ignore_space = !D.ignore_space;
        diff_reset();
    } else {
        if (!D.diff_have || !D.hunks) return false;
        D.hunk = D.hunk < 0 ? (id == UC_GIT_NEXT ? 0 : D.hunks - 1)
                            : (D.hunk + (id == UC_GIT_NEXT ? 1 : -1) + D.hunks) % D.hunks;
        int skip = D.hunk, lines = bare_doc_lines(D.doc);
        for (int i = D.first_hunk; i < lines; i++) {
            int len;
            const char *s = bare_doc_line(D.doc, i, &len);
            if (len < 3 || memcmp(s, "@@ ", 3) || skip-- > 0) continue;
            if (D.split && split_build()) {
                for (int j = 0; j < D.pair_n; j++) {
                    if (D.pairs[j].left != i) continue;
                    bare_scroll_to(BARE_ID("gd_split_rows"), -1, j * 21.0f, true);
                    break;
                }
            } else {
                bare_doc_select(D.doc, (BareTextPos){ i, 0 }, (BareTextPos){ i, len });
                bare_focus(BARE_ID("gd_diff"));
            }
            break;
        }
    }
    bare_wake();
    return true;
}

static void diff_controls(void) {
    bare_row(.width = BARE_GROW, .height = 34, .gap = 4, .align = BARE_CENTER, .pad = { 0, 4, 0, 6 }) {
        if (ui_button(BARE_ID("gd_split"), 0, D.split ? "Unified" : "Split", true, false).clicked)
            ui_cmd(UC_GIT_SPLIT, active_tab());
        if (ui_button(BARE_ID("gd_words"), 0, D.words ? "Lines" : "Words", true, D.words).clicked)
            ui_cmd(UC_GIT_WORDS, active_tab());
        if (ui_button(BARE_ID("gd_space"), 0, D.ignore_space ? "Show spaces" : "Ignore spaces", true, D.ignore_space).clicked)
            ui_cmd(UC_GIT_SPACE, active_tab());
        bare_box(.width = BARE_GROW);
        if (D.hunks > 0) {
            char status[40];
            if (D.hunk >= 0) snprintf(status, sizeof status, "%d / %d", D.hunk + 1, D.hunks);
            else snprintf(status, sizeof status, "%d %s", D.hunks, D.hunks == 1 ? "hunk" : "hunks");
            bare_text(status, .font = app.font, .size = 11, .color = L.muted, .nowrap = true);
            if (ui_icon_button(BARE_ID("gd_prev"), IC_CHEVRON_U, true, "Previous change").clicked)
                ui_cmd(UC_GIT_PREV, active_tab());
            if (ui_icon_button(BARE_ID("gd_next"), IC_CHEVRON_D, true, "Next change").clicked)
                ui_cmd(UC_GIT_NEXT, active_tab());
        }
    }
}

void ui_gitdiff_pane(void) {
    if (S.open) { snapshot_pane(); return; }
    Entry *e = D.cur;
    const GlFile *f = e && e->have_ch && D.sel >= 0 && D.sel < e->ch.n ? &e->ch.f[D.sel] : NULL;
    bare_column(.width = BARE_GROW, .height = BARE_GROW) {
        bare_row(.width = BARE_GROW, .height = 40, .pad = { 0, 12, 0, 14 }, .gap = 8, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW) {
                bare_text(f ? e->ch.pool + f->path : "", .font = BARE_MONO, .size = 12, .color = L.text, .nowrap = true,
                          .ellipsis = true);
            }
            if (f && e->oid[0] && ui_icon_button(BARE_ID("gd_history"), IC_HISTORY, true, "Show file history").clicked)
                ui_cmd(UC_GIT_FILE_LOG, active_tab());
            if (f && D.diff_cut && !D.show_all &&
                ui_button(BARE_ID("gd_all"), IC_DOC, "Show all", true, false).clicked) {
                D.show_all = true;
                set_diff(diff_keep, diff_keep_len);
            }
        }
        bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
        if (f) diff_controls();
        if (!e || (!e->have_ch && !e->fail_ch)) pane_note("");
        else if (e->fail_ch) pane_note("Git couldn't read the files.");
        else if (!f) pane_note(e->ch.n ? "" : "No changes.");
        else if (D.diff_failed) pane_note("Git couldn't read this diff.");
        else if (!D.diff_have) pane_note("");
        else if (D.diff_binary) pane_note("Binary file. No text diff.");
        else if (D.ignore_space && !diff_keep_len) pane_note("Only whitespace differs.");
        else if (D.split) split_view();
        else {
            BareTheme saved = *bare_theme(), th = saved;   /* the editor reads the theme for its marks */
            BareColor back = BARE_CLEAR;
            th.text = L.text;
            th.muted = L.muted;
            th.accent = L.accent;
            th.border = L.hairline;
            th.surface = back;
            th.input.color = back;
            bare_set_theme(&th);
            BareBox box = { .pad = { 6, 4, 6, 10 }, .color = back };
            uint64_t look = (uint64_t)L.dark * 2 + (uint64_t)app.high_contrast;
            bare_editor(D.doc, .id = BARE_ID("gd_diff"), .style = &box, .size = 12.5f, .line_height = 1.45f,
                        .read_only = true, .spans = diff_spans, .spans_version = look * 1000003u + (uint64_t)D.first_hunk,
                        .label = "Diff", .caret = L.accent,
                        .selection = alpha(L.accent, L.dark ? 110 : 80));
            bare_set_theme(&saved);
        }
    }
}
