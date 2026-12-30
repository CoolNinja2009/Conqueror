/* test_plat.c: the platform layer (src/plat), through its interface only.
 *
 * This file includes no Windows header. The fixtures are made with the platform layer too, in a disposable
 * folder under the temporary folder: Unicode names, a long path, a junction, a hard link, a folder that denies
 * listing, and a missing path. Junctions, hard links and the denial come from mklink and icacls (Windows tools),
 * started with plat_proc_start.
 *
 * Not tested here, on purpose: the clipboard (the test would replace the user's clipboard), the Recycle Bin (the
 * test would put items in the user's Recycle Bin), shell actions and drag and drop (they open windows). */
#include "plat/plat.h"
#include "plat/plat_paths.h"
#include "plat/plat_shell.h"
#include "plat/plat_hotkey.h"
#include "plat/plat_watch.h"

#ifdef _WIN32
#define KEEPS_BIRTH true
#else
#define KEEPS_BIRTH false          /* Linux has no call that sets the birth time */
#include <sys/stat.h>
#include <sys/xattr.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(f) do { printf("%s\n", #f); f(); } while (0)

static wchar_t root[PLAT_PATH_MAX];

static void fx(wchar_t *out, const wchar_t *rel) { _snwprintf(out, PLAT_LONG_PATH_MAX, L"%ls\\%ls", root, rel); }

static bool write_file(const wchar_t *path, const char *text) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    if (!f) return false;
    bool ok = plat_file_write_all(f, text, strlen(text));
    plat_file_close(f);
    return ok;
}

#ifdef _WIN32
#define LONG_ROOT L"\\\\?\\%ls"
#define SHELL_LINE L"cmd.exe /d /c %ls"
#else
#define LONG_ROOT L"%ls"
#define SHELL_LINE L"/bin/sh -c \"%ls\""
#endif

/* Runs a command line through cmd.exe or sh, with no window. Returns its exit code, or -1 when it did not start. */
static int run(const wchar_t *line) {
    wchar_t cmd[2048];
    _snwprintf(cmd, 2048, SHELL_LINE, line);
    cmd[2047] = 0;
    PlatProcSpec spec = { .cmdline = cmd, .flags = PLAT_PROC_NO_WINDOW };
    PlatProc *p = plat_proc_start(&spec);
    if (!p) return -1;
    uint32_t code = 1;
    if (!plat_wait(p, 30000) || !plat_proc_exit_code(p, &code)) code = 1;
    plat_proc_free(p);
    return (int)code;
}

/* ---- text ------------------------------------------------------------------------------------------------------ */

static void text_round_trip(void) {
    const wchar_t *w = L"Ünïcødé 日本語 \U0001F600 ✓";
    char u[128];
    int n = plat_utf16_to_utf8(w, -1, NULL, 0);
    CHECK(n > 0 && n < (int)sizeof u);
    int got = plat_utf16_to_utf8(w, -1, u, (int)sizeof u);
    CHECK(got == n);
    wchar_t back[64];
    int m = plat_utf8_to_utf16(u, -1, back, 64);
    CHECK(m > 0);
    CHECK(wcscmp(back, w) == 0);
    CHECK(plat_cmp_ci(L"ÄBC", -1, L"äbc", -1) == 0);
    CHECK(plat_cmp_ci(L"abc", -1, L"abd", -1) < 0);
    wchar_t low[] = L"ÉCOLE";
    plat_lower(low, -1);
    CHECK(wcscmp(low, L"école") == 0);
}

/* ---- items ----------------------------------------------------------------------------------------------------- */

static void unicode_names(void) {
    wchar_t p[PLAT_LONG_PATH_MAX];
    fx(p, L"日本語 ✓ \U0001F600.txt");
    CHECK(write_file(p, "hello"));
    PlatStat st;
    CHECK(plat_stat(p, &st) && st.size == 5);
    bool listed = false;
    PlatDir *d = plat_dir_open(root, 0);
    CHECK(d != NULL);
    PlatDirEntry e;
    while (d && plat_dir_next(d, &e)) if (!wcscmp(e.name, L"日本語 ✓ \U0001F600.txt")) listed = e.size == 5;
    plat_dir_close(d);
    CHECK(listed);
    PlatFile *f = plat_file_open(p, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    char buf[16] = { 0 };
    uint32_t n = 0;
    CHECK(f && plat_file_read(f, buf, sizeof buf, &n) && n == 5 && !memcmp(buf, "hello", 5));
    plat_file_close(f);
    wchar_t q[PLAT_LONG_PATH_MAX];
    fx(q, L"Ελληνικά.txt");
    CHECK(plat_move(p, q, 0));
    CHECK(plat_attrs(p) == PLAT_ATTR_INVALID && plat_attrs(q) != PLAT_ATTR_INVALID);
    CHECK(plat_delete_file(q));
}

static void long_paths(void) {
    /* \\?\ paths pass the 260-character limit */
    wchar_t p[PLAT_LONG_PATH_MAX];
    int n = _snwprintf(p, PLAT_LONG_PATH_MAX, LONG_ROOT, root);
    int levels = 0;
    while (n < PLAT_PATH_MAX + 140) {
        n += _snwprintf(p + n, (size_t)(PLAT_LONG_PATH_MAX - n), L"\\folder with a long name %02d", levels++);
        CHECK(plat_make_dir(p));
    }
    CHECK(n > PLAT_PATH_MAX);
    wchar_t file[PLAT_LONG_PATH_MAX];
    _snwprintf(file, PLAT_LONG_PATH_MAX, L"%ls\\deep.txt", p);
    CHECK(write_file(file, "deep"));
    uint32_t a = plat_attrs(file);
    CHECK(a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY));
    bool listed = false;
    PlatDir *d = plat_dir_open(p, 0);
    PlatDirEntry e;
    while (d && plat_dir_next(d, &e)) if (!wcscmp(e.name, L"deep.txt")) listed = true;
    plat_dir_close(d);
    CHECK(listed);
    PlatFileInfo info;
    CHECK(plat_path_info(file, false, &info) && info.size == 4 && info.links == 1);
    CHECK(plat_delete_file(file));
}

static void file_io(void) {
    wchar_t p[PLAT_LONG_PATH_MAX];
    fx(p, L"io.bin");
    PlatFile *f = plat_file_open(p, PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    CHECK(f != NULL);
    if (!f) return;
    CHECK(plat_file_write_all(f, "0123456789", 10));
    uint64_t size = 0, at = 0;
    CHECK(plat_file_size(f, &size) && size == 10);
    CHECK(plat_file_seek(f, 4, PLAT_SEEK_SET, &at) && at == 4);
    CHECK(plat_file_truncate(f));
    CHECK(plat_file_size(f, &size) && size == 4);
    CHECK(plat_file_seek(f, 0, PLAT_SEEK_SET, NULL));
    char buf[8] = { 0 };
    CHECK(plat_file_read_all(f, buf, 4) && !memcmp(buf, "0123", 4));
    plat_file_close(f);
    /* a new file where one is: CREATE_NEW fails, and says why */
    CHECK(plat_file_open(p, PLAT_OPEN_WRITE | PLAT_CREATE_NEW) == NULL);
    CHECK(plat_last_error() == PLAT_ERR_FILE_EXISTS);
    CHECK(plat_delete_file(p));
}

static void missing_path(void) {
    wchar_t p[PLAT_LONG_PATH_MAX];
    fx(p, L"no such item");
    CHECK(plat_attrs(p) == PLAT_ATTR_INVALID);
    CHECK(plat_last_error() == PLAT_ERR_FILE_NOT_FOUND);
    fx(p, L"no such folder\\item.txt");
    CHECK(plat_attrs(p) == PLAT_ATTR_INVALID);
    CHECK(plat_last_error() == PLAT_ERR_PATH_NOT_FOUND);
    PlatStat st;
    CHECK(!plat_stat(p, &st));
    CHECK(plat_file_open(p, PLAT_OPEN_READ) == NULL);
    fx(p, L"no such folder");
    CHECK(plat_dir_open(p, 0) == NULL);
    PlatFileInfo info;
    CHECK(!plat_path_info(p, true, &info));
    CHECK(!plat_delete_file(p));
    CHECK(!plat_remove_dir(p));
}

static void make_dirs(void) {
    wchar_t p[PLAT_LONG_PATH_MAX];
    fx(p, L"a\\b\\c");
    CHECK(plat_make_dirs(p) == PLAT_ERR_SUCCESS);
    uint32_t a = plat_attrs(p);
    CHECK(a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY));
    PlatErr again = plat_make_dirs(p);
    CHECK(again == PLAT_ERR_ALREADY_EXISTS || again == PLAT_ERR_FILE_EXISTS);
    CHECK(plat_remove_dir(p));
    /* an empty folder lists "." and ".." only */
    fx(p, L"a\\b");
    int items = 0;
    PlatDir *d = plat_dir_open(p, 0);
    PlatDirEntry e;
    CHECK(d != NULL);
    while (d && plat_dir_next(d, &e)) if (wcscmp(e.name, L".") && wcscmp(e.name, L"..")) items++;
    plat_dir_close(d);
    CHECK(items == 0);
}

/* ---- file identity --------------------------------------------------------------------------------------------- */

static void hard_links(void) {
    wchar_t a[PLAT_LONG_PATH_MAX], b[PLAT_LONG_PATH_MAX], line[1024];
    fx(a, L"original.txt");
    fx(b, L"hard link.txt");
    CHECK(write_file(a, "same"));
#ifdef _WIN32
    _snwprintf(line, 1024, L"mklink /H \"%ls\" \"%ls\" >nul", b, a);
#else
    _snwprintf(line, 1024, L"ln '%ls' '%ls'", a, b);
#endif
    int code = run(line);
    CHECK(code == 0);
    if (code) return;
    PlatFileInfo ia, ib;
    CHECK(plat_path_info(a, false, &ia) && plat_path_info(b, false, &ib));
    CHECK(plat_same_file(&ia, &ib));
    CHECK(ia.links == 2 && ib.links == 2);
    PlatFileInfo other;
    wchar_t c[PLAT_LONG_PATH_MAX];
    fx(c, L"other.txt");
    CHECK(write_file(c, "same"));
    CHECK(plat_path_info(c, false, &other) && !plat_same_file(&ia, &other));
    CHECK(plat_delete_file(b) && plat_delete_file(c));
    CHECK(plat_path_info(a, false, &ia) && ia.links == 1);
}

static void junctions(void) {
    wchar_t target[PLAT_LONG_PATH_MAX], link[PLAT_LONG_PATH_MAX], inside[PLAT_LONG_PATH_MAX], line[1024];
    fx(target, L"junction target");
    fx(link, L"junction");
    CHECK(plat_make_dir(target));
    fx(inside, L"junction target\\inside.txt");
    CHECK(write_file(inside, "x"));
#ifdef _WIN32
    const uint32_t link_tag = PLAT_REPARSE_MOUNT_POINT;
    _snwprintf(line, 1024, L"mklink /J \"%ls\" \"%ls\" >nul", link, target);
#else
    const uint32_t link_tag = PLAT_REPARSE_SYMLINK;
    _snwprintf(line, 1024, L"ln -s '%ls' '%ls'", target, link);
#endif
    int code = run(line);
    CHECK(code == 0);
    if (code) return;
    uint32_t a = plat_attrs(link);
    CHECK(a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_REPARSE_POINT) && (a & PLAT_ATTR_DIRECTORY));
    PlatFileInfo own, through, tgt;
    CHECK(plat_path_info(link, true, &own));
    CHECK(own.reparse_tag == link_tag);
    CHECK(plat_reparse_is_name_surrogate(own.reparse_tag));
    CHECK(plat_path_info(link, false, &through) && plat_path_info(target, false, &tgt));
    CHECK(plat_same_file(&through, &tgt));
    CHECK(!plat_same_file(&own, &tgt));
    /* the listing of the parent shows the tag; the listing of the junction shows the target's items */
    bool tagged = false, seen = false;
    PlatDir *d = plat_dir_open(root, 0);
    PlatDirEntry e;
    while (d && plat_dir_next(d, &e))
        if (!wcscmp(e.name, L"junction")) tagged = (e.attrs & PLAT_ATTR_REPARSE_POINT) && e.reparse_tag == link_tag;
    plat_dir_close(d);
    d = plat_dir_open(link, 0);
    while (d && plat_dir_next(d, &e)) if (!wcscmp(e.name, L"inside.txt")) seen = true;
    plat_dir_close(d);
    CHECK(tagged);
    CHECK(seen);
    /* removing the junction leaves the target */
    CHECK(plat_remove_dir(link));
    CHECK(plat_attrs(inside) != PLAT_ATTR_INVALID);
}

/* ---- a folder that denies listing ------------------------------------------------------------------------------ */

static bool denied_made;

static void denied_folder(void) {
    wchar_t p[PLAT_LONG_PATH_MAX], file[PLAT_LONG_PATH_MAX], line[1024];
    fx(p, L"denied");
    CHECK(plat_make_dir(p));
    fx(file, L"denied\\secret.txt");
    CHECK(write_file(file, "s"));
    /* Everyone (S-1-1-0) may not list it. The owner can still change the rights, so the test can undo it. */
#ifdef _WIN32
    _snwprintf(line, 1024, L"icacls \"%ls\" /deny *S-1-1-0:(RD) >nul", p);
#else
    _snwprintf(line, 1024, L"chmod a-r '%ls'", p);
#endif
    int code = run(line);
    CHECK(code == 0);
    if (code) return;
    denied_made = true;
    PlatDir *d = plat_dir_open(p, 0);
    CHECK(d == NULL);
    CHECK(d || plat_last_error() == PLAT_ERR_ACCESS_DENIED);
    plat_dir_close(d);
    /* the folder itself is still there, and its attributes can be read */
    uint32_t a = plat_attrs(p);
    CHECK(a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY));
}

static void undo_denied(void) {
    if (!denied_made) return;
    wchar_t p[PLAT_LONG_PATH_MAX], line[1024];
    fx(p, L"denied");
#ifdef _WIN32
    _snwprintf(line, 1024, L"icacls \"%ls\" /remove:d *S-1-1-0 >nul", p);
#else
    _snwprintf(line, 1024, L"chmod u+r '%ls'", p);
#endif
    CHECK(run(line) == 0);
}

/* ---- folder watcher -------------------------------------------------------------------------------------------- */

static void watcher(void) {
    wchar_t dir[PLAT_LONG_PATH_MAX], p[PLAT_LONG_PATH_MAX];
    fx(dir, L"watched");
    CHECK(plat_make_dir(dir));
    PlatWatch *w = plat_watch_items_start(dir, false, PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME, 64 * 1024);
    CHECK(w != NULL);
    if (!w) return;
    CHECK(!plat_wait(w, 0));   /* nothing changed yet */
    fx(p, L"watched\\new file.txt");
    CHECK(write_file(p, "n"));
    CHECK(plat_wait(w, 5000));
    CHECK(plat_watch_result(w) == PLAT_WATCH_ITEMS);
    size_t pos = 0;
    const PlatChar *name;
    int len;
    bool found = false;
    while (plat_watch_item(w, &pos, &name, &len))
        if (len == (int)wcslen(L"new file.txt") && !wcsncmp(name, L"new file.txt", (size_t)len)) found = true;
    CHECK(found);
    CHECK(plat_watch_next(w));
    plat_watch_close(w);
    /* a watch on a missing folder fails */
    fx(p, L"watched\\missing");
    CHECK(plat_watch_start(p, false, PLAT_WATCH_FILE_NAME) == NULL);
}

/* Reads the changes of w until it saw name1 with action a1, and name2 with a2 when name2 is not NULL. */
static bool saw_actions(PlatWatch *w, const wchar_t *name1, PlatWatchAction a1, const wchar_t *name2, PlatWatchAction a2) {
    bool seen1 = false, seen2 = name2 == NULL;
    for (int batch = 0; batch < 50 && !(seen1 && seen2); batch++) {
        if (!plat_wait(w, 5000)) return false;
        if (plat_watch_result(w) == PLAT_WATCH_ITEMS) {
            size_t pos = 0;
            const PlatChar *name;
            int len;
            PlatWatchAction act;
            while (plat_watch_item_ex(w, &pos, &name, &len, &act)) {
                if (act == a1 && len == (int)wcslen(name1) && !wcsncmp(name, name1, (size_t)len)) seen1 = true;
                if (name2 && act == a2 && len == (int)wcslen(name2) && !wcsncmp(name, name2, (size_t)len)) seen2 = true;
            }
        }
        if (!plat_watch_next(w)) return false;
    }
    return seen1 && seen2;
}

/* Long paths, names in both cases, read-only files and a junction. */
static void long_trees(void) {
#ifdef _WIN32
    CHECK(plat_path_cmp(L"C:\\\u00c9t\u00e9", L"c:\\\u00e9T\u00c9") == 0);
    CHECK(plat_path_cmp(L"a", L"\u00e9") < 0 && plat_path_cmp(L"\u00c9", L"a") > 0);
    CHECK(plat_path_cmp(L"a_b", L"aBb") < 0);                /* the order of _wcsicmp */
    CHECK(plat_path_ncmp(L"\u0416a", L"\u0436b", 1) == 0 && plat_path_ncmp(L"\u0416a", L"\u0436b", 2) < 0);
    static wchar_t top[2000], deep[4000], file[4000], keep[2000];
    fx(top, L"long tree");
    fx(keep, L"long keep");
    CHECK(plat_make_dirs(keep) == 0);
    _snwprintf(deep, 4000, L"\\\\?\\%ls", top);
    for (int i = 0; i < 6; i++) wcscat(deep, L"\\a folder with a long name that has fifty-six characters x");
    CHECK(wcslen(deep) > 300);
    CHECK(plat_make_dirs(deep + 4) == 0);                    /* the usual form and the long form */
    CHECK(plat_attrs(deep) != PLAT_ATTR_INVALID);
    CHECK(plat_make_dirs(deep) == PLAT_ERR_ALREADY_EXISTS);
    wcscat(wcscpy(file, deep), L"\\read only.txt");
    CHECK(write_file(file, "x"));
    CHECK(plat_set_attrs(file, PLAT_ATTR_READONLY));
    _snwprintf(file, 4000, L"\\\\?\\%ls\\dot.", top);
    CHECK(plat_make_dir(file));
    _snwprintf(file, 4000, L"%ls\\kept.txt", keep);
    CHECK(write_file(file, "x"));
    wchar_t cmd[4000];
    _snwprintf(cmd, 4000, L"cmd /c mklink /J \"%ls\\link\" \"%ls\" >nul", top, keep);
    _wsystem(cmd);
    plat_delete_tree_quiet(top);
    CHECK(plat_attrs(top) == PLAT_ATTR_INVALID);
    CHECK(plat_attrs(file) != PLAT_ATTR_INVALID);            /* a link is not followed */
    _snwprintf(cmd, 4000, L"\\\\?\\%ls", keep);
    plat_delete_tree_quiet(cmd);                             /* the long form of a short path */
    CHECK(plat_attrs(keep) == PLAT_ATTR_INVALID);
#endif
}

/* A watch lets other programs rename the folder above it, and it stops when its folder went away. */
static void watch_parent_rename(void) {
#ifdef _WIN32
    wchar_t top[600], sub[600], moved[600], p[600];
    fx(top, L"watched parent");
    fx(sub, L"watched parent\\sub");
    fx(moved, L"watched parent 2");
    CHECK(plat_make_dir(top) && plat_make_dir(sub));
    for (int items = 0; items < 2; items++) {
        uint32_t what = PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME | PLAT_WATCH_SIZE;
        PlatWatch *w = items ? plat_watch_items_start(sub, false, what, 64 * 1024) : plat_watch_start(sub, false, what);
        CHECK(w != NULL);
    if (!w) return;
        plat_sleep(200);
        fx(p, L"watched parent\\sub\\a.txt");
        CHECK(write_file(p, "a"));                         /* a change ends the oplock; the watch asks for it again */
        CHECK(plat_wait(w, 5000));
        CHECK(plat_watch_next(w));
        plat_sleep(200);
        while (plat_wait(w, 0)) CHECK(plat_watch_next(w));
        CHECK(plat_move(top, moved, 0));
        bool alive = true;
        for (int i = 0; i < 20 && alive && plat_wait(w, 5000); i++) {
            CHECK(plat_watch_result(w) != PLAT_WATCH_ITEMS);
            alive = plat_watch_next(w);
        }
        CHECK(!alive);
        plat_watch_close(w);
        CHECK(plat_move(moved, top, 0));
        CHECK(plat_delete_file(p));
    }
    /* the folder comes back at once: the watch goes on */
    PlatWatch *w = plat_watch_items_start(sub, false, PLAT_WATCH_FILE_NAME, 64 * 1024);
    CHECK(w != NULL);
    if (!w) return;
    plat_sleep(200);
    CHECK(plat_move(top, moved, 0) && plat_move(moved, top, 0));
    plat_sleep(400);
    CHECK(plat_wait(w, 5000));
    CHECK(plat_watch_result(w) == PLAT_WATCH_OVERFLOW);
    CHECK(plat_watch_next(w));
    CHECK(write_file(p, "a"));
    CHECK(plat_wait(w, 5000));
    CHECK(plat_watch_result(w) == PLAT_WATCH_ITEMS);
    CHECK(plat_watch_next(w));
    CHECK(plat_delete_file(p));
    CHECK(plat_remove_dir(sub) && plat_remove_dir(top));      /* the folder goes at once, not when the watch closes */
    plat_watch_close(w);
    /* many watches: some have no guard, and all close well */
    wchar_t all[600];
    PlatWatch *many[80];
    fx(all, L"watched many");
    CHECK(plat_make_dir(all));
    for (int i = 0; i < 80; i++) CHECK((many[i] = plat_watch_start(all, false, PLAT_WATCH_FILE_NAME)) != NULL);
    for (int i = 0; i < 80; i++) plat_watch_close(many[i]);
#endif
}

static void watch_actions(void) {
    wchar_t dir[PLAT_LONG_PATH_MAX], p[PLAT_LONG_PATH_MAX], q[PLAT_LONG_PATH_MAX];
    fx(dir, L"watched actions");
    CHECK(plat_make_dir(dir));
    PlatWatch *w = plat_watch_items_start(dir, false, PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME | PLAT_WATCH_SIZE |
                                          PLAT_WATCH_WRITE, 64 * 1024);
    CHECK(w != NULL);
    if (!w) return;
    fx(p, L"watched actions\\a.txt");
    CHECK(write_file(p, "first"));
    CHECK(saw_actions(w, L"a.txt", PLAT_WATCH_ADDED, NULL, PLAT_WATCH_ADDED));
    PlatFile *f = plat_file_open(p, PLAT_OPEN_WRITE | PLAT_OPEN_ALWAYS);
    CHECK(f != NULL);
    if (f) {
        CHECK(plat_file_seek(f, 0, PLAT_SEEK_END, NULL));
        CHECK(plat_file_write_all(f, " and more", 9));
        plat_file_close(f);
    }
    CHECK(saw_actions(w, L"a.txt", PLAT_WATCH_MODIFIED, NULL, PLAT_WATCH_MODIFIED));
    fx(q, L"watched actions\\b.txt");
    CHECK(plat_move(p, q, 0));
    CHECK(saw_actions(w, L"a.txt", PLAT_WATCH_RENAMED_OLD, L"b.txt", PLAT_WATCH_RENAMED_NEW));
    CHECK(plat_delete_file(q));
    CHECK(saw_actions(w, L"b.txt", PLAT_WATCH_REMOVED, NULL, PLAT_WATCH_REMOVED));
    plat_watch_close(w);
}

/* ---- the Mark of the Web, SHA-256 and hotkeys ------------------------------------------------------------------ */

static void zone_identifier(void) {
    wchar_t p[PLAT_LONG_PATH_MAX], s[PLAT_LONG_PATH_MAX];
    fx(p, L"downloaded.txt");
    CHECK(write_file(p, "from the internet"));
    CHECK(plat_zone_id(p) == -1);                     /* no stream yet */
#ifndef _WIN32
    (void)s;
    char p8[4096];
    p8[plat_utf16_to_utf8(p, (int)wcslen(p), p8, (int)sizeof p8 - 1)] = 0;
    CHECK(setxattr(p8, "user.xdg.origin.url", "https://example.com/", 20, 0) == 0);
    CHECK(plat_zone_id(p) == 3);
#else
    _snwprintf(s, PLAT_LONG_PATH_MAX, L"%ls:Zone.Identifier", p);
    CHECK(write_file(s, "[ZoneTransfer]\r\nZoneId=3\r\nReferrerUrl=https://example.com/\r\n"));
    CHECK(plat_zone_id(p) == 3);
    CHECK(write_file(s, "[ZoneTransfer]\r\n  zoneid = 2\r\n"));
    CHECK(plat_zone_id(p) == 2);
    CHECK(write_file(s, "[ZoneTransfer]\r\n"));   /* a stream with no ZoneId counts as the Internet */
    CHECK(plat_zone_id(p) == 3);
#endif
    fx(p, L"local.txt");
    CHECK(write_file(p, "made here"));
    CHECK(plat_zone_id(p) == -1);
    fx(p, L"missing.txt");
    CHECK(plat_zone_id(p) == -1);
}

static void replace_file(void) {
    wchar_t t[PLAT_LONG_PATH_MAX], r[PLAT_LONG_PATH_MAX], s[PLAT_LONG_PATH_MAX];
    fx(t, L"replace target.txt");
    fx(r, L"replace target.txt.new");
    CHECK(write_file(t, "old text"));
    const uint64_t created = 132000000000000000ull;   /* 2019: not the time of this run */
    PlatFile *f = plat_file_open(t, PLAT_OPEN_WRITE | PLAT_SHARE_ALL);
    CHECK(f && plat_file_set_times(f, created, 0, 0));
    plat_file_close(f);
#ifdef _WIN32
    _snwprintf(s, PLAT_LONG_PATH_MAX, L"%ls:Zone.Identifier", t);
    CHECK(write_file(s, "[ZoneTransfer]\r\nZoneId=3\r\n"));
#else
    (void)s;
    char t8[4096];
    t8[plat_utf16_to_utf8(t, (int)wcslen(t), t8, (int)sizeof t8 - 1)] = 0;
    CHECK(setxattr(t8, "user.xdg.origin.url", "https://example.com/", 20, 0) == 0 && chmod(t8, 0750) == 0);
#endif
    PlatFileInfo before, after;
    CHECK(plat_path_info(t, false, &before) && (before.created == created || !KEEPS_BIRTH));
    CHECK(write_file(r, "new text, longer"));
    const uint32_t replaced = plat_replace_file(t, r);
    if (replaced) printf("  plat_replace_file: error %u\n", (unsigned)replaced);
    CHECK(replaced == PLAT_ERR_SUCCESS);
    CHECK(plat_attrs(r) == PLAT_ATTR_INVALID);
    CHECK(plat_path_info(t, false, &after) && after.size == 16 && (after.created == created || !KEEPS_BIRTH));
#ifndef _WIN32
    struct stat ts;
    CHECK(stat(t8, &ts) == 0 && (ts.st_mode & 07777) == 0750);     /* the rights stay */
#endif
    CHECK(plat_zone_id(t) == 3);
    char buf[32] = { 0 };
    f = plat_file_open(t, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    CHECK(f && plat_file_read_all(f, buf, 16) && !memcmp(buf, "new text, longer", 16));
    plat_file_close(f);
    /* no target: an error, and the replacement stays */
    wchar_t m[PLAT_LONG_PATH_MAX];
    fx(m, L"replace missing.txt");
    CHECK(write_file(r, "x"));
    CHECK(plat_replace_file(m, r) != PLAT_ERR_SUCCESS);
    CHECK(plat_attrs(r) != PLAT_ATTR_INVALID && plat_attrs(m) == PLAT_ATTR_INVALID);
    CHECK(plat_delete_file(r) && plat_delete_file(t));
}

static bool same_hex(const uint8_t d[32], const char *hex) {
    char t[65];
    for (int i = 0; i < 32; i++) snprintf(t + 2 * i, 3, "%02x", d[i]);
    return strcmp(t, hex) == 0;
}

static void sha256(void) {
    uint8_t d[32];
    CHECK(plat_sha256("abc", 3, d));
    CHECK(same_hex(d, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    CHECK(plat_sha256("", 0, d));
    CHECK(same_hex(d, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK(plat_sha256(NULL, 0, d));
    CHECK(same_hex(d, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
}

static PlatAtomic hotkey_fired;
static void on_hotkey(int id, void *ctx) {
    (void)id; (void)ctx;
    plat_atomic_inc(&hotkey_fired);
}

static void hotkeys(void) {
    PlatHotkeys *h = plat_hotkeys_start(on_hotkey, NULL);
    if (!h && plat_last_error() == PLAT_ERR_NOT_SUPPORTED) { printf("  no X11 display: skipped\n"); return; }
    CHECK(h != NULL);
    if (!h) return;
    const uint32_t mods = PLAT_MOD_CTRL | PLAT_MOD_ALT | PLAT_MOD_SHIFT;
    PlatErr err = plat_hotkey_add(h, 1, mods, PLAT_KEY_F24);
    if (err == PLAT_ERR_HOTKEY_ALREADY_REGISTERED) printf("  Ctrl+Alt+Shift+F24 is in use by another program\n");
    CHECK(err == PLAT_ERR_SUCCESS);
    /* the same keys a second time: this process has them now */
    CHECK(plat_hotkey_add(h, 2, mods, PLAT_KEY_F24) == PLAT_ERR_HOTKEY_ALREADY_REGISTERED);
    CHECK(plat_hotkey_add(h, 1, mods, PLAT_KEY_F23) == PLAT_ERR_ALREADY_EXISTS);   /* the id is in use */
    CHECK(plat_hotkey_add(h, 3, mods, 0x7777) == PLAT_ERR_INVALID_PARAMETER);    /* not a key */
    CHECK(plat_hotkey_add(h, 0xC000, mods, PLAT_KEY_F24) == PLAT_ERR_INVALID_PARAMETER);
    CHECK(plat_hotkey_remove(h, 1) == PLAT_ERR_SUCCESS);
    CHECK(plat_hotkey_remove(h, 1) != PLAT_ERR_SUCCESS);
    /* after the remove, the keys are free again */
    CHECK(plat_hotkey_add(h, 2, mods, PLAT_KEY_F24) == PLAT_ERR_SUCCESS);
    plat_hotkeys_stop(h);                              /* removes id 2 */
    h = plat_hotkeys_start(on_hotkey, NULL);
    CHECK(h != NULL);
    if (h) {
        CHECK(plat_hotkey_add(h, 5, mods, PLAT_KEY_F24) == PLAT_ERR_SUCCESS);
        plat_hotkeys_stop(h);
    }
    CHECK(plat_atomic_get(&hotkey_fired) == 0);       /* the test sends no key presses */
}

/* ---- threads, events, processes and pipes ---------------------------------------------------------------------- */

static PlatAtomic counter;
static unsigned count_up(void *arg) {
    for (int i = 0; i < 1000; i++) plat_atomic_inc(&counter);
    plat_event_set((PlatEvent *)arg);
    return 7;
}

static void threads(void) {
    PlatEvent *done = plat_event_new(true, false);
    CHECK(done && !plat_wait(done, 0));
    PlatThread *a = plat_thread_start(count_up, done), *b = plat_thread_start(count_up, done);
    CHECK(a && b);
    void *both[2] = { a, b };
    CHECK(plat_wait_all(both, 2, 10000));
    CHECK(plat_atomic_get(&counter) == 2000);
    CHECK(plat_wait(done, 0));
    plat_event_reset(done);
    CHECK(plat_wait_any((void *const *)&done, 1, 10) == PLAT_WAIT_TIMEOUT);
    CHECK(plat_thread_join(a, PLAT_FOREVER) && plat_thread_join(b, PLAT_FOREVER));
    plat_thread_free(a);
    plat_thread_free(b);
    plat_event_free(done);
}

static void process_and_pipe(void) {
    PlatFile *r = NULL, *w = NULL;
    CHECK(plat_pipe(&r, &w, 0, false, true));
    if (!r || !w) return;
#ifdef _WIN32
    wchar_t cmd[] = L"cmd.exe /d /c echo plat-ok& exit 3";
#else
    wchar_t cmd[] = L"/bin/sh -c \"echo plat-ok; exit 3\"";
#endif
    PlatProcSpec spec = { .cmdline = cmd, .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_INHERIT, .std_out = w, .std_err = w };
    PlatProc *p = plat_proc_start(&spec);
    CHECK(p != NULL);
    plat_file_close(w);   /* the child has its own copy: the read ends when the child ends */
    char out[256];
    uint32_t total = 0, n = 0;
    while (total < sizeof out - 1 && plat_file_read(r, out + total, (uint32_t)(sizeof out - 1 - total), &n) && n) total += n;
    out[total] = 0;
    CHECK(strstr(out, "plat-ok") != NULL);
    uint32_t code = 0;
    CHECK(p && plat_wait(p, 10000) && plat_proc_exit_code(p, &code) && code == 3);
    plat_proc_free(p);
    plat_file_close(r);
}

/* ---- environment, time, paths ---------------------------------------------------------------------------------- */

static void environment(void) {
    wchar_t v[64];
    CHECK(plat_env_set(L"CONQUEROR_PLAT_TEST", L"value ✓"));
    CHECK(plat_env_get(L"CONQUEROR_PLAT_TEST", v, 64) > 0 && !wcscmp(v, L"value ✓"));
    CHECK(plat_env_set(L"CONQUEROR_PLAT_TEST", NULL));
    CHECK(plat_env_get(L"CONQUEROR_PLAT_TEST", v, 64) == 0);
    wchar_t t[PLAT_PATH_MAX];
    CHECK(plat_temp_dir(t, PLAT_PATH_MAX) > 0);
    CHECK(plat_exe_path(t, PLAT_PATH_MAX) > 0 && wcsstr(t, L"test_plat") != NULL);
    wchar_t full[PLAT_PATH_MAX];
    CHECK(plat_full_path(L"C:\\a\\b\\..\\c", full, PLAT_PATH_MAX) > 0 && !wcscmp(full, L"C:\\a\\c"));
    wchar_t *local = plat_known_folder(PLAT_FOLDER_LOCAL_APPDATA, 0);
    CHECK(local && plat_attrs(local) != PLAT_ATTR_INVALID);
    free(local);
}

static void time_and_dates(void) {
    uint64_t now = plat_time_now();
    CHECK(now > PLAT_FILETIME_UNIX_EPOCH);
    PlatDate d;
    CHECK(plat_time_to_local(now, &d) && d.year >= 2024 && d.month >= 1 && d.month <= 12);
    char date[64], clock[64];
    CHECK(plat_format_date(date, (int)sizeof date, &d, PLAT_DATE_SHORT) > 0);
    CHECK(plat_format_time(clock, (int)sizeof clock, &d, false) > 0);
    uint64_t a = plat_ticks_ms();
    plat_sleep(20);
    CHECK(plat_ticks_ms() >= a + 10);
}

/* ---- thumbnails (the system's icons) --------------------------------------------------------------------------- */

static void icons(void) {
    bool com = plat_thread_os_begin(PLAT_APARTMENT_SINGLE);
    plat_shell_icons_init();
    wchar_t type[128];
    int index = plat_shell_type_info(L"notes.txt", false, type, 128);
    CHECK(index >= 0);
    CHECK(type[0] != 0);
    unsigned char *px = plat_shell_icon_pixels(index, false);
    CHECK(px != NULL);
    bool any = false;
    for (int i = 3; px && i < 48 * 48 * 4; i += 4) if (px[i]) { any = true; break; }
    CHECK(any);   /* some pixel is not clear */
    free(px);
    if (com) plat_thread_os_end();
}

int main(void) {
    wchar_t tmp[PLAT_PATH_MAX];
    plat_temp_dir(tmp, PLAT_PATH_MAX);
    _snwprintf(root, PLAT_PATH_MAX, L"%lsConqueror-plat-%lu", tmp, (unsigned long)plat_process_id());
    plat_delete_tree_quiet(root);
    if (!plat_make_dir(root)) { printf("can't make the fixture folder\n"); return 1; }
    /* the full form of the folder: an 8.3 form in %TEMP% would change the names that come back */
    PlatFile *rf = plat_file_open(root, PLAT_OPEN_ATTRS | PLAT_SHARE_ALL | PLAT_OPEN_DIR);
    wchar_t final[PLAT_PATH_MAX];
    if (rf && plat_file_final_path(rf, final, PLAT_PATH_MAX) && !wcsncmp(final, L"\\\\?\\", 4) && final[5] == L':')
        wcscpy(root, final + 4);
    plat_file_close(rf);

    RUN(text_round_trip);
    RUN(unicode_names);
    RUN(long_paths);
    RUN(file_io);
    RUN(missing_path);
    RUN(make_dirs);
    RUN(hard_links);
    RUN(junctions);
    RUN(denied_folder);
    RUN(watcher);
    RUN(watch_actions);
    RUN(watch_parent_rename);
    RUN(long_trees);
    RUN(zone_identifier);
    RUN(replace_file);
    RUN(sha256);
    RUN(hotkeys);
    RUN(threads);
    RUN(process_and_pipe);
    RUN(environment);
    RUN(time_and_dates);
    RUN(icons);

    undo_denied();
    /* the long path is deeper than the shell's delete can go: take it apart from the bottom first */
    wchar_t p[PLAT_LONG_PATH_MAX];
    int n = _snwprintf(p, PLAT_LONG_PATH_MAX, LONG_ROOT, root);
    int levels = 0;
    while (n < PLAT_PATH_MAX + 140) n += _snwprintf(p + n, (size_t)(PLAT_LONG_PATH_MAX - n), L"\\folder with a long name %02d", levels++);
    while (levels-- > 0) {
        plat_remove_dir(p);
        wchar_t *cut = wcsrchr(p, L'\\');
        if (cut) *cut = 0;
    }
    plat_delete_tree_quiet(root);
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
