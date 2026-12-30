/* The archive engine in process (src/arc/engine.c with 7z.dll). Part 1 makes its own archives in a disposable
 * fixture: round trips for ZIP, 7z, tar and tar.gz, passwords, volumes, conflicts, the byte limit, a junction
 * planted between items, cancel, update, create refusals and the recovery journal. Part 2 reads the folder that
 * tools/make_archive_fixture.ps1 made (CONQ_ARC_FIXTURE); without it, part 2 is skipped.
 * Usage: test_arcengine <path of 7z.dll>. Exit 77 (skipped) when 7z.dll is not there. */
#include "test.h"
#include "arc/engine.h"
#include "arctools.h"
#include "plat/plat_file.h"

#include <stdlib.h>

#define countof(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define BIG 300000

/* ---- the IO callbacks ---------------------------------------------------------------------------------- */

typedef struct T {
    const wchar_t *password;   /* NULL: no password */
    int asked, entries, refused_link, refused_path, refused_outside;
    bool saw_wrong;
    ArcRule answer;            /* for conflicts */
    int conflicts;
    int cancel_after;          /* progress calls before cancel; 0 = never */
    int progress_calls;
    const wchar_t *junction, *junction_to;   /* made after the first extracted item */
    bool junction_made;
    wchar_t names[64][96];
    int name_count;
} T;

static bool t_password(void *u, bool wrong, wchar_t *buf, int cap) {
    T *t = u;
    t->asked++;
    t->saw_wrong |= wrong;
    if (!t->password) return false;
    wcsncpy_s(buf, (size_t)cap, t->password, _TRUNCATE);
    return true;
}

static ArcRule t_conflict(void *u, const wchar_t *rel, uint64_t ns, uint64_t nm, uint64_t os, uint64_t om, bool *all) {
    (void)rel; (void)ns; (void)nm; (void)os; (void)om;
    T *t = u;
    t->conflicts++;
    *all = false;
    return t->answer;
}

static void t_progress(void *u, ArcPhase ph, uint64_t done, uint64_t total) {
    (void)ph; (void)done; (void)total;
    T *t = u;
    t->progress_calls++;
}

static bool t_cancelled(void *u) {
    T *t = u;
    return t->cancel_after && t->progress_calls >= t->cancel_after;
}

static void t_entry(void *u, const ArcEntry *e) {
    T *t = u;
    if (t->name_count < 64) wcsncpy_s(t->names[t->name_count++], 96, e->path, _TRUNCATE);
    t->entries++;
}

static void t_item(void *u, uint32_t index, const wchar_t *path, ArcItemState st, ArcWhy why, uint32_t detail) {
    (void)index; (void)path; (void)detail;
    T *t = u;
    if (st == ARC_ITEM_REFUSED) {
        if (why == ARC_WHY_LINK) t->refused_link++;
        if (why == ARC_WHY_PATH) t->refused_path++;
        if (why == ARC_WHY_OUTSIDE) t->refused_outside++;
    }
}

static void t_after(void *u, uint32_t index) {
    (void)index;
    T *t = u;
    if (t->junction && !t->junction_made) {
        wchar_t cmd[MAX_PATH * 6];
        _snwprintf(cmd, countof(cmd), L"cmd.exe /d /c mklink /J \"%ls\" \"%ls\" >nul 2>nul", t->junction, t->junction_to);
        t->junction_made = _wsystem(cmd) == 0;
    }
}

static ArcIO io_of(T *t) {
    ArcIO io;
    memset(&io, 0, sizeof io);
    io.user = t;
    io.password = t_password;
    io.conflict = t_conflict;
    io.progress = t_progress;
    io.entry = t_entry;
    io.item = t_item;
    io.cancelled = t_cancelled;
    io.after_item = t_after;
    return io;
}

/* ---- helpers ------------------------------------------------------------------------------------------- */

static wchar_t journal[MAX_PATH * 2];

static ArcResult run(const ArcRequest *r, T *t) {
    ArcIO io = io_of(t);
    ArcResult res;
    arc_engine_run(r, &io, false, &res);
    return res;
}

static ArcRequest req(ArcOp op, const wchar_t *archive) {
    ArcRequest r;
    memset(&r, 0, sizeof r);
    r.op = op;
    r.archive = archive;
    r.journal_dir = journal;
    r.level = 5;
    return r;
}

static void fx_data(const wchar_t *rel, size_t n, unsigned seed) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    unsigned char *b = malloc(n);
    for (size_t i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; b[i] = (unsigned char)(seed >> 16); }
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w;
    if (h != INVALID_HANDLE_VALUE) { WriteFile(h, b, (DWORD)n, &w, NULL); CloseHandle(h); }
    free(b);
}

static char *slurp(const wchar_t *path, size_t *n) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    GetFileSizeEx(h, &sz);
    char *b = malloc((size_t)sz.QuadPart + 1);
    DWORD got = 0;
    ReadFile(h, b, (DWORD)sz.QuadPart, &got, NULL);
    CloseHandle(h);
    b[got] = 0;
    *n = got;
    return b;
}

static bool same_file(const wchar_t *a, const wchar_t *b) {
    size_t na = 0, nb = 0;
    char *x = slurp(a, &na), *y = slurp(b, &nb);
    bool same = x && y && na == nb && !memcmp(x, y, na);
    free(x);
    free(y);
    return same;
}

static bool there(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

/* Whether the folder (and its subfolders) has a file whose name has ".conq-" in it. */
static bool has_temp(const wchar_t *dir) {
    wchar_t pat[MAX_PATH * 2];
    _snwprintf(pat, countof(pat), L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    bool found = false;
    if (f == INVALID_HANDLE_VALUE) return false;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (wcsstr(fd.cFileName, L".conq-")) found = true;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            wchar_t sub[MAX_PATH * 2];
            _snwprintf(sub, countof(sub), L"%ls\\%ls", dir, fd.cFileName);
            found |= has_temp(sub);
        }
    } while (!found && FindNextFileW(f, &fd));
    FindClose(f);
    return found;
}

/* The source tree: Unicode names, an empty folder, a 0-byte file, nesting and a 300 KB random file. */
static void make_source(void) {
    fx_dir(L"src");
    fx_dir(L"src\\tree");
    fx_file(L"src\\tree\\hello.txt", "hello from the archive engine\r\n");
    fx_file(L"src\\tree\\zero.bin", NULL);
    fx_dir(L"src\\tree\\empty");
    fx_dir(L"src\\tree\\a");
    fx_dir(L"src\\tree\\a\\b");
    fx_file(L"src\\tree\\a\\b\\deep.txt", "deep");
    fx_dir(L"src\\tree\\\x041f\x0430\x043f\x043a\x0430");
    fx_file(L"src\\tree\\\x041f\x0430\x043f\x043a\x0430\\\x0444.txt", "cyrillic");
    fx_data(L"src\\tree\\big.bin", BIG, 7);
}

static const wchar_t *tree_files[] = {
    L"hello.txt", L"zero.bin", L"a\\b\\deep.txt", L"\x041f\x0430\x043f\x043a\x0430\\\x0444.txt", L"big.bin",
};

static void check_tree(const wchar_t *out_rel) {
    for (int i = 0; i < countof(tree_files); i++) {
        wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2], ra[MAX_PATH], rb[MAX_PATH];
        _snwprintf(ra, MAX_PATH, L"src\\tree\\%ls", tree_files[i]);
        _snwprintf(rb, MAX_PATH, L"%ls\\%ls", out_rel, tree_files[i]);
        fx_path(a, ra);
        fx_path(b, rb);
        CHECK(same_file(a, b));
    }
    wchar_t e[MAX_PATH];
    _snwprintf(e, MAX_PATH, L"%ls\\empty", out_rel);
    CHECK(there(e));
}

static ArcResult create(const wchar_t *rel, ArcKind kind, T *t, const wchar_t *src_rel) {
    wchar_t arc[MAX_PATH * 2], src[MAX_PATH * 2];
    fx_path(arc, rel);
    fx_path(src, src_rel ? src_rel : L"src\\tree");
    ArcSource s = { src, L"tree" };
    ArcRequest r = req(ARC_OP_CREATE, arc);
    r.kind = kind;
    r.sources = &s;
    r.source_count = 1;
    r.password = t->password != NULL;
    r.encrypt_headers = true;
    return run(&r, t);
}

static ArcResult extract(const wchar_t *rel, const wchar_t *dest_rel, ArcRule rule, T *t) {
    wchar_t arc[MAX_PATH * 2], dest[MAX_PATH * 2];
    fx_path(arc, rel);
    fx_path(dest, dest_rel);
    CreateDirectoryW(dest, NULL);
    ArcRequest r = req(ARC_OP_EXTRACT, arc);
    r.dest = dest;
    r.rule = rule;
    return run(&r, t);
}

static ArcResult list(const wchar_t *rel, T *t) {
    wchar_t arc[MAX_PATH * 2];
    fx_path(arc, rel);
    ArcRequest r = req(ARC_OP_LIST, arc);
    return run(&r, t);
}

/* ---- part 1 -------------------------------------------------------------------------------------------- */

TEST(round_trips) {
    static const struct { const wchar_t *name; ArcKind kind; } k[] = {
        { L"t.zip", ARC_KIND_ZIP }, { L"t.7z", ARC_KIND_7Z }, { L"t.tar", ARC_KIND_TAR }, { L"t.tgz", ARC_KIND_TGZ },
    };
    for (int i = 0; i < countof(k); i++) {
        T t = { 0 };
        ArcResult r = create(k[i].name, k[i].kind, &t, NULL);
        CHECK(r.status == ARC_OK);
        if (r.status != ARC_OK) printf("  %ls: create status %d, error %u\n", k[i].name, r.status, r.error);
        CHECK(r.done == 10);   /* tree, 5 files, 4 folders below tree */
        T l = { 0 };
        CHECK(list(k[i].name, &l).status == ARC_OK);
        CHECK(l.entries == 10);
        wchar_t out[MAX_PATH];
        _snwprintf(out, MAX_PATH, L"out-%d", i);
        T x = { 0 };
        r = extract(k[i].name, out, ARC_RULE_ASK, &x);
        CHECK(r.status == ARC_OK);
        CHECK(r.failed == 0 && r.refused == 0);
        wchar_t tree[MAX_PATH];
        _snwprintf(tree, MAX_PATH, L"%ls\\tree", out);
        check_tree(tree);
        wchar_t full[MAX_PATH * 2], keep[MAX_PATH], to[MAX_PATH * 2];
        if (GetEnvironmentVariableW(L"CONQ_ARC_KEEP", keep, MAX_PATH)) {   /* for checks with other tools */
            fx_path(full, k[i].name);
            _snwprintf(to, countof(to), L"%ls\\%ls", keep, k[i].name);
            CopyFileW(full, to, FALSE);
        }
        fx_path(full, out);
        CHECK(!has_temp(full));
        CHECK(!has_temp(fixture_root));
    }
}

/* A base folder: the items under it are written without its part of the path; the others are skipped. */
TEST(base_folder) {
    T t = { 0 };
    CHECK(create(L"b.zip", ARC_KIND_ZIP, &t, NULL).status == ARC_OK);
    wchar_t arc[MAX_PATH * 2], dest[MAX_PATH * 2];
    fx_path(arc, L"b.zip");
    fx_path(dest, L"out-base");
    CreateDirectoryW(dest, NULL);
    T x = { 0 };
    ArcRequest r = req(ARC_OP_EXTRACT, arc);
    r.dest = dest;
    r.base = L"tree";
    ArcResult res = run(&r, &x);
    CHECK(res.status == ARC_OK);
    check_tree(L"out-base");
    CHECK(!there(L"out-base\\tree"));
    fx_path(dest, L"out-base2");   /* a deeper base: only deep.txt, and b (the base itself) counts as done */
    CreateDirectoryW(dest, NULL);
    T y = { 0 };
    r.base = L"tree/a/b";
    res = run(&r, &y);
    CHECK(res.status == ARC_OK);
    CHECK(res.skipped == 8 && res.done == 2);
    CHECK(there(L"out-base2\\deep.txt"));
    T z = { 0 };
    r.base = L"..\\x";   /* refused before anything is written */
    CHECK(run(&r, &z).status == ARC_REFUSED);
}

TEST(passwords) {
    T t = { .password = L"s3cret \x00e9" };
    CHECK(create(L"p.7z", ARC_KIND_7Z, &t, NULL).status == ARC_OK);
    T none = { 0 };
    CHECK(list(L"p.7z", &none).status == ARC_NO_PASSWORD);   /* the names are encrypted too */
    T wrong = { .password = L"nope" };
    CHECK(list(L"p.7z", &wrong).status == ARC_WRONG_PASSWORD);
    T right = { .password = L"s3cret \x00e9" };
    CHECK(list(L"p.7z", &right).status == ARC_OK);
    CHECK(right.asked == 1);
    T x = { .password = L"s3cret \x00e9" };
    CHECK(extract(L"p.7z", L"pout", ARC_RULE_ASK, &x).status == ARC_OK);
    check_tree(L"pout\\tree");

    T z = { .password = L"zip-pass" };
    CHECK(create(L"p.zip", ARC_KIND_ZIP, &z, NULL).status == ARC_OK);
    T zl = { 0 };
    CHECK(list(L"p.zip", &zl).status == ARC_OK);   /* zip names are not encrypted */
    CHECK(zl.entries == 10);
    T zw = { .password = L"bad" };
    ArcResult r = extract(L"p.zip", L"pzw", ARC_RULE_ASK, &zw);
    CHECK(r.status == ARC_WRONG_PASSWORD);
    CHECK(!has_temp(fixture_root));
    T zr = { .password = L"zip-pass" };
    CHECK(extract(L"p.zip", L"pzr", ARC_RULE_ASK, &zr).status == ARC_OK);
    check_tree(L"pzr\\tree");

    /* a wrong password ends the run; the second run says so to the password callback */
    wchar_t arc[MAX_PATH * 2];
    fx_path(arc, L"p.7z");
    ArcRequest q = req(ARC_OP_LIST, arc);
    T again = { .password = L"s3cret \x00e9" };
    ArcIO io = io_of(&again);
    ArcResult res;
    arc_engine_run(&q, &io, true, &res);
    CHECK(res.status == ARC_OK);
    CHECK(again.saw_wrong);

    T tar = { .password = L"x" };
    ArcResult tr = create(L"p.tar", ARC_KIND_TAR, &tar, NULL);
    CHECK(tr.status == ARC_REFUSED && tr.refusal == ARC_REFUSE_FORMAT);
}

TEST(volumes) {
    wchar_t arc[MAX_PATH * 2], src[MAX_PATH * 2];
    fx_path(arc, L"v.7z");
    fx_path(src, L"src\\tree");
    ArcSource s = { src, L"tree" };
    ArcRequest r = req(ARC_OP_CREATE, arc);
    r.kind = ARC_KIND_7Z;
    r.level = 0;   /* store: the random file keeps its size, so there are several volumes */
    r.volume_size = 100000;
    r.sources = &s;
    r.source_count = 1;
    T t = { 0 };
    CHECK(run(&r, &t).status == ARC_OK);
    CHECK(there(L"v.7z.001") && there(L"v.7z.002") && there(L"v.7z.003") && there(L"v.7z.004"));
    CHECK(!there(L"v.7z"));
    T l = { 0 };
    CHECK(list(L"v.7z.001", &l).status == ARC_OK);
    CHECK(l.entries == 10);
    T x = { 0 };
    CHECK(extract(L"v.7z.001", L"vout", ARC_RULE_ASK, &x).status == ARC_OK);
    check_tree(L"vout\\tree");

    wchar_t first[MAX_PATH * 2];
    fx_path(first, L"v.7z.001");
    ArcRequest u = req(ARC_OP_UPDATE, first);
    ArcUpdateOp del = { ARC_EDIT_DELETE, L"tree\\hello.txt", NULL, NULL };
    u.edits = &del;
    u.edit_count = 1;
    T ut = { 0 };
    ArcResult ur = run(&u, &ut);
    CHECK(ur.status == ARC_REFUSED && ur.refusal == ARC_REFUSE_SPLIT);
}

TEST(conflicts) {
    T a = { 0 };
    CHECK(extract(L"t.zip", L"conf", ARC_RULE_ASK, &a).status == ARC_OK);
    fx_file(L"conf\\tree\\hello.txt", "mine");

    T skip = { 0 };
    ArcResult r = extract(L"t.zip", L"conf", ARC_RULE_SKIP, &skip);
    CHECK(r.status == ARC_OK);
    CHECK(r.skipped == 5);
    size_t n = 0;
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"conf\\tree\\hello.txt");
    char *b = slurp(p, &n);
    CHECK(b && !strcmp(b, "mine"));
    free(b);

    T both = { 0 };
    r = extract(L"t.zip", L"conf", ARC_RULE_KEEP_BOTH, &both);
    CHECK(r.status == ARC_OK);
    CHECK(there(L"conf\\tree\\hello (2).txt"));

    T ask = { .answer = ARC_RULE_REPLACE };
    r = extract(L"t.zip", L"conf", ARC_RULE_ASK, &ask);
    CHECK(r.status == ARC_OK);
    CHECK(ask.conflicts == 5);
    wchar_t orig[MAX_PATH * 2];
    fx_path(orig, L"src\\tree\\hello.txt");
    CHECK(same_file(orig, p));

    T stop = { .answer = ARC_RULE_ASK };   /* ASK as the answer means cancel */
    r = extract(L"t.zip", L"conf", ARC_RULE_ASK, &stop);
    CHECK(r.status == ARC_CANCELLED);
    CHECK(stop.conflicts == 1);
    CHECK(!has_temp(fixture_root));
}

TEST(byte_limit) {
    wchar_t arc[MAX_PATH * 2], dest[MAX_PATH * 2];
    fx_path(arc, L"t.7z");
    fx_path(dest, L"limit");
    CreateDirectoryW(dest, NULL);
    ArcRequest r = req(ARC_OP_EXTRACT, arc);
    r.dest = dest;
    r.byte_limit = 100000;   /* less than big.bin */
    T t = { 0 };
    ArcResult res = run(&r, &t);
    CHECK(res.status == ARC_LIMIT);
    CHECK(res.bytes_out <= 100000);
    CHECK(!there(L"limit\\tree\\big.bin"));
    CHECK(!has_temp(dest));
}

TEST(junction_between_items) {
    /* a.txt first, then b\c.txt; after a.txt the test makes dest\b a junction to a folder outside dest */
    fx_dir(L"jsrc");
    fx_file(L"jsrc\\a.txt", "a");
    fx_dir(L"jsrc\\b");
    fx_file(L"jsrc\\b\\c.txt", "c");
    fx_dir(L"outside");
    wchar_t arc[MAX_PATH * 2], s1[MAX_PATH * 2], s2[MAX_PATH * 2];
    fx_path(arc, L"j.zip");
    fx_path(s1, L"jsrc\\a.txt");
    fx_path(s2, L"jsrc\\b\\c.txt");
    ArcSource s[2] = { { s1, L"a.txt" }, { s2, L"b\\c.txt" } };
    ArcRequest r = req(ARC_OP_CREATE, arc);
    r.kind = ARC_KIND_ZIP;
    r.sources = s;
    r.source_count = 2;
    T t = { 0 };
    CHECK(run(&r, &t).status == ARC_OK);

    wchar_t link[MAX_PATH * 2], to[MAX_PATH * 2];
    fx_path(link, L"jout\\b");
    fx_path(to, L"outside");
    T x = { .junction = link, .junction_to = to };
    ArcResult res = extract(L"j.zip", L"jout", ARC_RULE_ASK, &x);
    CHECK(x.junction_made);
    CHECK(res.status == ARC_PARTIAL);
    CHECK(x.refused_outside == 1);
    CHECK(there(L"jout\\a.txt"));
    CHECK(!there(L"outside\\c.txt"));
    RemoveDirectoryW(link);
}

TEST(cancel) {
    T t = { .cancel_after = 2 };
    ArcResult r = extract(L"t.7z", L"cancel", ARC_RULE_ASK, &t);
    CHECK(r.status == ARC_CANCELLED);
    CHECK(!has_temp(fixture_root));
    T c = { .cancel_after = 1 };
    r = create(L"cancelled.7z", ARC_KIND_7Z, &c, NULL);
    CHECK(r.status == ARC_CANCELLED);
    CHECK(!there(L"cancelled.7z"));
    CHECK(!has_temp(fixture_root));
}

TEST(update) {
    T t = { 0 };
    CHECK(create(L"u.zip", ARC_KIND_ZIP, &t, NULL).status == ARC_OK);
    fx_file(L"src\\new.txt", "new file");
    wchar_t arc[MAX_PATH * 2], add[MAX_PATH * 2];
    fx_path(arc, L"u.zip");
    fx_path(add, L"src\\new.txt");
    ArcUpdateOp ops[3] = {
        { ARC_EDIT_ADD, L"tree/new.txt", add, NULL },
        { ARC_EDIT_RENAME, L"tree\\a", NULL, L"tree\\renamed" },
        { ARC_EDIT_DELETE, L"tree\\zero.bin", NULL, NULL },
    };
    ArcRequest r = req(ARC_OP_UPDATE, arc);
    r.edits = ops;
    r.edit_count = 3;
    T u = { 0 };
    ArcResult res = run(&r, &u);
    CHECK(res.status == ARC_OK);
    CHECK(res.done == 1);
    T l = { 0 };
    CHECK(list(L"u.zip", &l).status == ARC_OK);
    CHECK(l.entries == 10);   /* +new.txt, -zero.bin */
    T x = { 0 };
    CHECK(extract(L"u.zip", L"uout", ARC_RULE_ASK, &x).status == ARC_OK);
    CHECK(there(L"uout\\tree\\new.txt"));
    CHECK(there(L"uout\\tree\\renamed\\b\\deep.txt"));
    CHECK(!there(L"uout\\tree\\a"));
    CHECK(!there(L"uout\\tree\\zero.bin"));
    CHECK(!has_temp(fixture_root));

    /* a rename onto a name that is there */
    ArcUpdateOp clash = { ARC_EDIT_RENAME, L"tree\\hello.txt", NULL, L"tree\\big.bin" };
    r.edits = &clash;
    r.edit_count = 1;
    T c = { 0 };
    CHECK(run(&r, &c).status == ARC_EXISTS);

    /* an added file takes the place of a name with a different letter case */
    ArcUpdateOp upper = { ARC_EDIT_ADD, L"tree\\NEW.txt", add, NULL };
    r.edits = &upper;
    r.edit_count = 1;
    T up = { 0 };
    CHECK(run(&r, &up).status == ARC_OK);
    T ul = { 0 };
    CHECK(list(L"u.zip", &ul).status == ARC_OK);
#ifdef _WIN32
    CHECK(ul.entries == 10);
#else
    CHECK(ul.entries == 11);   /* two different names */
#endif

    /* a delete that matches no item is not an update */
    ArcUpdateOp none = { ARC_EDIT_DELETE, L"tree\\not there", NULL, NULL };
    r.edits = &none;
    T no = { 0 };
    CHECK(run(&r, &no).status == ARC_REFUSED);

    /* the archive changed since it was read */
    r.edits = ops + 2;
    r.expect_size = 1;
    T ch = { 0 };
    res = run(&r, &ch);
    CHECK(res.status == ARC_REFUSED && res.refusal == ARC_REFUSE_CHANGED);

    /* a 7z with encrypted names keeps them encrypted after an update, and the new item is encrypted too */
    T pt = { .password = L"names" };
    CHECK(create(L"uh.7z", ARC_KIND_7Z, &pt, NULL).status == ARC_OK);
    wchar_t uh[MAX_PATH * 2];
    fx_path(uh, L"uh.7z");
    ArcRequest h = req(ARC_OP_UPDATE, uh);
    h.edits = ops;   /* add new.txt, without asking for encryption */
    h.edit_count = 1;
    T hu = { .password = L"names" };
    CHECK(run(&h, &hu).status == ARC_OK);
    T hn = { 0 };
    CHECK(list(L"uh.7z", &hn).status == ARC_NO_PASSWORD);
    T hr = { .password = L"names" };
    CHECK(list(L"uh.7z", &hr).status == ARC_OK && hr.entries == 11);
    T hw = { .password = L"wrong" };
    CHECK(extract(L"uh.7z", L"uhout", ARC_RULE_ASK, &hw).status == ARC_WRONG_PASSWORD);
    T hx = { .password = L"names" };
    CHECK(extract(L"uh.7z", L"uhout", ARC_RULE_ASK, &hx).status == ARC_OK);
    CHECK(there(L"uhout\\tree\\new.txt"));
    /* a wrong password for the update leaves the archive as it was */
    T hb = { .password = L"bad" };
    CHECK(run(&h, &hb).status == ARC_WRONG_PASSWORD);
    CHECK(!has_temp(fixture_root));

    /* a .tgz is one compressed stream: no update */
    wchar_t tgz[MAX_PATH * 2];
    fx_path(tgz, L"t.tgz");
    ArcRequest g = req(ARC_OP_UPDATE, tgz);
    g.edits = ops + 2;
    g.edit_count = 1;
    T gt = { 0 };
    res = run(&g, &gt);
    CHECK(res.status == ARC_REFUSED && res.refusal == ARC_REFUSE_STREAM);
}

/* Method and dictionary: ZIP writes the chosen method in each local header (offset 8); 7z round-trips; methods
 * of another format and sizes a method can't take are refused. */
static int zip_method_of(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    FILE *f = _wfopen(p, L"rb");
    unsigned char h[10] = { 0 };
    size_t n = f ? fread(h, 1, sizeof h, f) : 0;
    if (f) fclose(f);
    return n == sizeof h && h[0] == 'P' && h[1] == 'K' ? h[8] | h[9] << 8 : -1;
}

static ArcStatus create_with(const wchar_t *rel, ArcKind kind, ArcMethod m, int dict_log) {
    wchar_t arc[MAX_PATH * 2], src[MAX_PATH * 2];
    fx_path(arc, rel);
    fx_path(src, L"msrc\\data.bin");
    ArcSource s = { src, L"data.bin" };
    ArcRequest r = req(ARC_OP_CREATE, arc);
    r.kind = kind;
    r.level = 5;
    r.method = m;
    r.dict_log = dict_log;
    r.sources = &s;
    r.source_count = 1;
    T t = { 0 };
    return run(&r, &t).status;
}

TEST(methods) {
    fx_dir(L"msrc");
    {   /* text that compresses, so no method falls back to Store */
        wchar_t p[MAX_PATH * 2];
        fx_path(p, L"msrc\\data.bin");
        FILE *f = _wfopen(p, L"wb");
        for (int i = 0; f && i < 12000; i++) fprintf(f, "line %d of the method test, value %d\r\n", i, i * 7 % 13);
        if (f) fclose(f);
    }
    static const struct { ArcMethod m; int dict, id; } zip[] = {
        { ARC_METHOD_DEFLATE, 0, 8 }, { ARC_METHOD_DEFLATE64, 0, 9 }, { ARC_METHOD_BZIP2, 0, 12 },
        { ARC_METHOD_LZMA, 22, 14 }, { ARC_METHOD_PPMD, 24, 98 },
    };
    for (int i = 0; i < countof(zip); i++) {
        wchar_t name[32], out[32];
        _snwprintf(name, 32, L"m%d.zip", i);
        _snwprintf(out, 32, L"mout%d", i);
        CHECK(create_with(name, ARC_KIND_ZIP, zip[i].m, zip[i].dict) == ARC_OK);
        CHECK(zip_method_of(name) == zip[i].id);
        T x = { 0 };
        CHECK(extract(name, out, ARC_RULE_ASK, &x).status == ARC_OK);
        wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2], rb[64];
        _snwprintf(rb, 64, L"%ls\\data.bin", out);
        fx_path(a, L"msrc\\data.bin");
        fx_path(b, rb);
        CHECK(same_file(a, b));
    }
    static const struct { ArcMethod m; int dict; } seven[] = {
        { ARC_METHOD_LZMA2, 24 }, { ARC_METHOD_LZMA, 20 }, { ARC_METHOD_PPMD, 26 }, { ARC_METHOD_BZIP2, 0 },
    };
    for (int i = 0; i < countof(seven); i++) {
        wchar_t name[32], out[32];
        _snwprintf(name, 32, L"m%d.7z", i);
        _snwprintf(out, 32, L"sout%d", i);
        CHECK(create_with(name, ARC_KIND_7Z, seven[i].m, seven[i].dict) == ARC_OK);
        T x = { 0 };
        CHECK(extract(name, out, ARC_RULE_ASK, &x).status == ARC_OK);
        wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2], rb[64];
        _snwprintf(rb, 64, L"%ls\\data.bin", out);
        fx_path(a, L"msrc\\data.bin");
        fx_path(b, rb);
        CHECK(same_file(a, b));
    }
    CHECK(create_with(L"bad1.zip", ARC_KIND_ZIP, ARC_METHOD_LZMA2, 0) == ARC_REFUSED);
    CHECK(create_with(L"bad2.7z", ARC_KIND_7Z, ARC_METHOD_DEFLATE, 0) == ARC_REFUSED);
    CHECK(create_with(L"bad3.zip", ARC_KIND_ZIP, ARC_METHOD_DEFLATE, 22) == ARC_REFUSED);   /* Deflate has no size */
    CHECK(create_with(L"bad4.zip", ARC_KIND_ZIP, ARC_METHOD_PPMD, 29) == ARC_REFUSED);     /* over 256 MB */
    CHECK(create_with(L"bad5.tgz", ARC_KIND_TGZ, ARC_METHOD_LZMA, 0) == ARC_REFUSED);
    CHECK(!there(L"bad1.zip") && !there(L"bad4.zip"));
}

TEST(create_refusals) {
    T t = { 0 };
    ArcResult r = create(L"t.zip", ARC_KIND_ZIP, &t, NULL);
    CHECK(r.status == ARC_EXISTS);

    wchar_t arc[MAX_PATH * 2], src[MAX_PATH * 2];
    fx_path(arc, L"t.zip");
    fx_path(src, L"src\\tree\\hello.txt");
    ArcSource s = { src, L"only.txt" };
    ArcRequest q = req(ARC_OP_CREATE, arc);
    q.kind = ARC_KIND_ZIP;
    q.sources = &s;
    q.source_count = 1;
    q.rule = ARC_RULE_REPLACE;
    T rep = { 0 };
    CHECK(run(&q, &rep).status == ARC_OK);
    T l = { 0 };
    CHECK(list(L"t.zip", &l).status == ARC_OK);
    CHECK(l.entries == 1);

    ArcSource bad = { src, L"..\\escape.txt" };
    q.sources = &bad;
    T b = { 0 };
    r = run(&q, &b);
    CHECK(r.status == ARC_REFUSED);

    /* a junction in the sources is refused, not followed */
    fx_dir(L"lsrc");
    fx_file(L"lsrc\\real.txt", "real");
    wchar_t link[MAX_PATH * 2], to[MAX_PATH * 2], cmd[MAX_PATH * 6];
    fx_path(link, L"lsrc\\jump");
    fx_path(to, L"src");
    _snwprintf(cmd, countof(cmd), L"cmd.exe /d /c mklink /J \"%ls\" \"%ls\" >nul 2>nul", link, to);
    CHECK(_wsystem(cmd) == 0);
    T lt = { 0 };
    r = create(L"l.zip", ARC_KIND_ZIP, &lt, L"lsrc");
#ifdef _WIN32
    int items = 2;                 /* tree and tree\\real.txt */
    CHECK(r.status == ARC_PARTIAL);
    CHECK(lt.refused_link == 1);
#else                              /* Linux keeps the link as a link (tests/posix/test_arclinks.c) */
    int items = 3;
    CHECK(r.status == ARC_OK);
    CHECK(lt.refused_link == 0);
#endif
    T ll = { 0 };
    CHECK(list(L"l.zip", &ll).status == ARC_OK);
    CHECK(ll.entries == items);
    RemoveDirectoryW(link);

    T na = { 0 };
    fx_data(L"noise.txt", 4000, 3);
    CHECK(list(L"noise.txt", &na).status == ARC_NOT_ARCHIVE);
}

TEST(recovery) {
    wchar_t temp[MAX_PATH * 2], final[MAX_PATH * 2];
    fx_file(L"r1.tmp", "writing");
    fx_path(temp, L"r1.tmp");
    fx_path(final, L"r1.final");
    const wchar_t *tt[1] = { temp }, *ff[1] = { final };
    CHECK(arc_journal_write(journal, 1, false, tt, ff, 1));
    CHECK(arc_recover(journal) == 1);
    CHECK(!there(L"r1.tmp") && !there(L"r1.final"));

    fx_file(L"r2.tmp", "publishing");
    fx_path(temp, L"r2.tmp");
    fx_path(final, L"r2.final");
    CHECK(arc_journal_write(journal, 2, true, tt, ff, 1));
    CHECK(arc_recover(journal) == 1);
    CHECK(!there(L"r2.tmp") && there(L"r2.final"));
    CHECK(arc_recover(journal) == 0);
}

static void fx_bytes(const wchar_t *rel, const void *b, size_t n) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    FILE *f = _wfopen(p, L"wb");
    if (f) { fwrite(b, 1, n, f); fclose(f); }
}

/* An update that can't replace the archive changes nothing, also not at a later start. */
TEST(publish_failure) {
    T t = { 0 };
    CHECK(create(L"held.zip", ARC_KIND_ZIP, &t, NULL).status == ARC_OK);
    wchar_t arc[MAX_PATH * 2];
    fx_path(arc, L"held.zip");
    PlatFile *held = plat_file_open(arc, PLAT_OPEN_READ | PLAT_SHARE_READ);
    CHECK(held != NULL);
    ArcRequest r = req(ARC_OP_UPDATE, arc);
    ArcUpdateOp del = { ARC_EDIT_DELETE, L"tree\\hello.txt", NULL, NULL };
    r.edits = &del;
    r.edit_count = 1;
#ifdef _WIN32
    CHECK(run(&r, &t).status == ARC_IO);
#endif
    if (held) plat_file_close(held);
    CHECK(!has_temp(fixture_root));
    CHECK(arc_recover(journal) == 0);
#ifdef _WIN32
    T l = { 0 };
    CHECK(list(L"held.zip", &l).status == ARC_OK && l.entries == 10);

    /* the temporary file of a job that runs in another window: its journal stays */
    wchar_t temp[MAX_PATH * 2];
    fx_path(temp, L"busy.tmp");
    fx_file(L"busy.tmp", "writing");
    const wchar_t *tt[1] = { temp }, *ff[1] = { arc };
    CHECK(arc_journal_write(journal, 7, false, tt, ff, 1));
    held = plat_file_open(temp, PLAT_OPEN_READ | PLAT_SHARE_READ);
    CHECK(arc_recover(journal) == 0 && there(L"busy.tmp"));
    if (held) plat_file_close(held);
    CHECK(arc_recover(journal) == 1 && !there(L"busy.tmp"));
#endif
}

/* An encrypted ZIP: the wrong password of an update is a wrong password, and a repair keeps the password. */
TEST(zip_password_edits) {
    wchar_t arc[MAX_PATH * 2], src[MAX_PATH * 2], fixed[MAX_PATH * 2];
    fx_path(src, L"src\\tree");
    for (int k = 0; k < 2; k++) {
        const wchar_t *name = k ? L"zc.zip" : L"za.zip", *out = k ? L"zc-fixed.zip" : L"za-fixed.zip";
        T pw = { .password = L"right" }, bad = { .password = L"bad" };
        fx_path(arc, name);
        fx_path(fixed, out);
        ArcSource s = { src, L"tree" };
        ArcRequest r = req(ARC_OP_CREATE, arc);
        r.kind = ARC_KIND_ZIP;
        r.sources = &s;
        r.source_count = 1;
        r.password = true;
        r.enc_mode = k ? ARC_ENC_ZIPCRYPTO : ARC_ENC_DEFAULT;
        CHECK(run(&r, &pw).status == ARC_OK);
        ArcUpdateOp del = { ARC_EDIT_DELETE, L"tree\\zero.bin", NULL, NULL };
        ArcRequest u = req(ARC_OP_UPDATE, arc);
        u.edits = &del;
        u.edit_count = 1;
        CHECK(run(&u, &bad).status == ARC_WRONG_PASSWORD);
        CHECK(!has_temp(fixture_root));
        CHECK(arc_zip_repair(arc, fixed, NULL, NULL, NULL).ok);
        CHECK(extract(out, k ? L"zc-out" : L"za-out", ARC_RULE_ASK, &pw).status == ARC_OK);
        check_tree(k ? L"zc-out\\tree" : L"za-out\\tree");

        /* "Keep damaged files" and a wrong password: the good file stays */
        wchar_t dest[MAX_PATH * 2], good[MAX_PATH * 2], orig[MAX_PATH * 2];
        fx_path(dest, k ? L"zc-out" : L"za-out");
        fx_path(good, k ? L"zc-out\\tree\\big.bin" : L"za-out\\tree\\big.bin");
        fx_path(orig, L"src\\tree\\big.bin");
        ArcRequest x = req(ARC_OP_EXTRACT, arc);
        x.dest = dest;
        x.rule = ARC_RULE_REPLACE;
        x.keep_broken = true;
        CHECK(run(&x, &bad).status == ARC_WRONG_PASSWORD);
        CHECK(same_file(good, orig));
    }
}

/* "Keep damaged files" with "Keep both": the damaged copy gets a free name, and no temporary file stays. */
TEST(keep_damaged) {
    fx_dir(L"kd");
    fx_file(L"kd\\a.txt", "good");
    wchar_t arc[MAX_PATH * 2], src[MAX_PATH * 2], dest[MAX_PATH * 2];
    fx_path(arc, L"kd.zip");
    fx_path(src, L"kd\\a.txt");
    fx_path(dest, L"kd");
    ArcSource s = { src, L"a.txt" };
    ArcRequest r = req(ARC_OP_CREATE, arc);
    r.kind = ARC_KIND_ZIP;
    r.level = 0;
    r.sources = &s;
    r.source_count = 1;
    T t = { 0 };
    CHECK(run(&r, &t).status == ARC_OK);
    size_t n = 0;
    char *b = slurp(arc, &n);
    for (size_t i = 0; b && i + 4 < n; i++) if (!memcmp(b + i, "good", 4)) { b[i] = 'f'; break; }
    if (b) fx_bytes(L"kd.zip", b, n);
    free(b);
    ArcRequest x = req(ARC_OP_EXTRACT, arc);
    x.dest = dest;
    x.rule = ARC_RULE_KEEP_BOTH;
    x.keep_broken = true;
    CHECK(run(&x, &t).status == ARC_PARTIAL);
    CHECK(there(L"kd\\a (2).txt") && !has_temp(dest));
}

typedef struct Times { uint64_t c, a; } Times;
static Times seen;
static void times_entry(void *u, const ArcEntry *e) { (void)u; seen.c = e->ctime; seen.a = e->atime; }

/* "Store created time" and "Store accessed time" */
TEST(stored_times) {
    wchar_t arc[MAX_PATH * 2], src[MAX_PATH * 2];
    fx_path(src, L"src\\tree\\hello.txt");
    PlatStat st = { 0 };
    CHECK(plat_stat(src, &st));
    for (int k = 0; k < 2; k++) {
        fx_path(arc, k ? L"times.7z" : L"times.zip");
        ArcSource s = { src, L"hello.txt" };
        ArcRequest r = req(ARC_OP_CREATE, arc);
        r.kind = k ? ARC_KIND_7Z : ARC_KIND_ZIP;
        r.sources = &s;
        r.source_count = 1;
        r.keep_ctime = r.keep_atime = true;
        T t = { 0 };
        CHECK(run(&r, &t).status == ARC_OK);
        ArcIO io = io_of(&t);
        io.entry = times_entry;
        ArcRequest l = req(ARC_OP_LIST, arc);
        ArcResult res;
        seen = (Times){ 0 };
        arc_engine_run(&l, &io, false, &res);
        CHECK(res.status == ARC_OK && seen.c == st.created && seen.a != 0);
    }
}

static size_t tar_put(uint8_t *b, const char *name, int mode, char type, const char *link, const char *data) {
    size_t n = strlen(data);
    memset(b, 0, 1024);
    strcpy((char *)b, name);
    sprintf((char *)b + 100, "%07o", mode);
    sprintf((char *)b + 108, "%07o", 0);
    sprintf((char *)b + 116, "%07o", 0);
    sprintf((char *)b + 124, "%011o", (unsigned)n);
    sprintf((char *)b + 136, "%011o", 1500000000u);
    memset(b + 148, ' ', 8);
    b[156] = (uint8_t)type;
    strcpy((char *)b + 157, link);
    memcpy(b + 257, "ustar\0" "00", 8);
    unsigned sum = 0;
    for (int i = 0; i < 512; i++) sum += b[i];
    sprintf((char *)b + 148, "%06o", sum);
    memcpy(b + 512, data, n);
    return n ? 1024 : 512;
}

/* A new name in a tar keeps the permissions and the target of a link. */
TEST(tar_rename) {
    static uint8_t tar[8192];
    size_t n = tar_put(tar, "run.sh", 0755, '0', "", "echo");
    n += tar_put(tar + n, "to.sh", 0777, '2', "run.sh", "");
    fx_bytes(L"modes.tar", tar, n + 1024);
    wchar_t arc[MAX_PATH * 2];
    fx_path(arc, L"modes.tar");
    ArcUpdateOp ops[2] = { { ARC_EDIT_RENAME, L"run.sh", NULL, L"go.sh" }, { ARC_EDIT_RENAME, L"to.sh", NULL, L"by.sh" } };
    ArcRequest r = req(ARC_OP_UPDATE, arc);
    r.edits = ops;
    r.edit_count = 2;
    T t = { 0 };
    CHECK(run(&r, &t).status == ARC_OK);
    char *b = slurp(arc, &n);
    CHECK(b && n >= 2048);
    if (b && n >= 2048) {
        CHECK(!strcmp(b, "go.sh") && strtol(b + 100, NULL, 8) == 0755);
        CHECK(!strcmp(b + 1024, "by.sh") && b[1024 + 156] == '2' && !strcmp(b + 1024 + 157, "run.sh"));
    }
    free(b);
}

/* Formats that the name does not tell, and items that have no name in the archive */
TEST(names_and_formats) {
    T t = { 0 };
    CHECK(create(L"n.zip", ARC_KIND_ZIP, &t, NULL).status == ARC_OK);
    wchar_t from[MAX_PATH * 2], to[MAX_PATH * 2];
    fx_path(from, L"n.zip");
    fx_path(to, L"n.rar");
    CHECK(CopyFileW(from, to, FALSE));
    T l = { 0 };
    CHECK(list(L"n.rar", &l).status == ARC_OK && l.entries == 10);

    static const uint8_t z[] = { 0x1F, 0x9D, 0x90, 'A', 0 };   /* compress: one 9-bit code */
    fx_bytes(L"note.txt.Z", z, sizeof z);
    T lz = { 0 };
    CHECK(list(L"note.txt.Z", &lz).status == ARC_OK && lz.entries == 1 && !wcscmp(lz.names[0], L"note.txt"));
    CHECK(extract(L"note.txt.Z", L"zz", ARC_RULE_ASK, &lz).status == ARC_OK && there(L"zz\\note.txt"));

    /* a fixed VHD: 1 MB of data and its footer */
    size_t n = (1u << 20) + 512;
    uint8_t *v = calloc(1, n), *f = v + (1u << 20);
    memcpy(f, "conectix", 8);
    f[11] = 2;                                  /* features, always set */
    f[13] = 1;                                  /* version 1.0 */
    memset(f + 16, 0xFF, 8);                    /* no dynamic header */
    f[45] = f[53] = 0x10;                       /* 1 MB: the original and the current size */
    f[63] = 2;                                  /* fixed */
    uint32_t sum = 0;
    for (int i = 0; i < 512; i++) sum += f[i];
    sum = ~sum;
    for (int i = 0; i < 4; i++) f[64 + i] = (uint8_t)(sum >> (24 - 8 * i));
    fx_bytes(L"disk.vhd", v, n);
    free(v);
    T lv = { 0 };
    CHECK(list(L"disk.vhd", &lv).status == ARC_OK && lv.entries == 1 && !wcscmp(lv.names[0], L"disk.img"));
    CHECK(extract(L"disk.vhd", L"vv", ARC_RULE_ASK, &lv).status == ARC_OK && there(L"vv\\disk.img"));
}

/* More than 65,535 entries need the ZIP64 end record. */
TEST(repair_many) {
    enum { N = 70000 };
    uint8_t *b = calloc(N, 36);
    for (uint32_t i = 0; b && i < N; i++) {
        uint8_t *h = b + i * 36;
        char name[8];
        memcpy(h, "PK\3\4\x14", 5);
        h[26] = 6;
        snprintf(name, sizeof name, "f%05u", i);
        memcpy(h + 30, name, 6);
    }
    if (b) fx_bytes(L"many.zip", b, N * 36);
    free(b);
    wchar_t arc[MAX_PATH * 2], out[MAX_PATH * 2];
    fx_path(arc, L"many.zip");
    fx_path(out, L"many-fixed.zip");
    ArcRepairResult r = arc_zip_repair(arc, out, NULL, NULL, NULL);
    CHECK(r.ok && r.recovered == N);
    T l = { 0 };
    CHECK(list(L"many-fixed.zip", &l).status == ARC_OK && l.entries == N);
}

/* ---- part 2: the fixture of tools/make_archive_fixture.ps1 --------------------------------------------- */

static wchar_t fixture[MAX_PATH];

static ArcResult fx_run(ArcOp op, const wchar_t *rel, const wchar_t *dest_rel, T *t) {
    wchar_t arc[MAX_PATH * 2], dest[MAX_PATH * 2];
    _snwprintf(arc, countof(arc), L"%ls\\%ls", fixture, rel);
    ArcRequest r = req(op, arc);
    if (dest_rel) {
        fx_path(dest, dest_rel);
        CreateDirectoryW(dest, NULL);
        r.dest = dest;
        r.rule = ARC_RULE_SKIP;
    }
    return run(&r, t);
}

static void check_fixture_tree(const wchar_t *out_rel) {
    static const wchar_t *files[] = {
        L"hello.txt", L"zero.bin", L"random-20mb.bin", L"nested\\d01\\d02\\d03\\d04\\d05\\d06\\d07\\d08\\d09\\d10\\deep.txt",
        L"\x041f\x0430\x043f\x043a\x0430\\\x0444\x0430\x0439\x043b.txt",
    };
    for (int i = 0; i < countof(files); i++) {
        wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
        _snwprintf(a, countof(a), L"%ls\\source\\%ls", fixture, files[i]);
        _snwprintf(b, countof(b), L"%ls\\%ls\\%ls", fixture_root, out_rel, files[i]);
        CHECK(same_file(a, b));
    }
}

TEST(fixture_archives) {
    static const struct { const wchar_t *rel; bool pw; } good[] = {
        { L"archives\\fixture.zip", false }, { L"archives\\fixture.7z", false }, { L"archives\\solid.7z", false },
        { L"archives\\fixture.tar.gz", false }, { L"archives\\encrypted.7z", true }, { L"archives\\encrypted.zip", true },
        { L"archives\\split.7z.001", false },
    };
    for (int i = 0; i < countof(good); i++) {
        T t = { .password = good[i].pw ? L"fixture-pass" : NULL };
        CHECK(fx_run(ARC_OP_TEST, good[i].rel, NULL, &t).status == ARC_OK);
        wchar_t out[MAX_PATH];
        _snwprintf(out, MAX_PATH, L"fx-%d", i);
        T x = { .password = good[i].pw ? L"fixture-pass" : NULL };
        ArcResult r = fx_run(ARC_OP_EXTRACT, good[i].rel, out, &x);
        CHECK(r.status == ARC_OK);
        if (r.status != ARC_OK) printf("  %ls: status %d, error %u\n", good[i].rel, r.status, r.error);
        check_fixture_tree(out);
        fx_remove_tree(fixture_root);   /* the 20 MB files add up */
        CreateDirectoryW(fixture_root, NULL);
    }
    T np = { 0 };
    CHECK(fx_run(ARC_OP_LIST, L"archives\\encrypted.7z", NULL, &np).status == ARC_NO_PASSWORD);

    static const wchar_t *broken[] = { L"broken\\truncated.7z", L"broken\\split-missing.7z.001", L"broken\\random.zip" };
    for (int i = 0; i < countof(broken); i++) {
        T t = { 0 };
        ArcResult r = fx_run(ARC_OP_TEST, broken[i], NULL, &t);
        CHECK(r.status == ARC_BROKEN || r.status == ARC_NOT_ARCHIVE || r.status == ARC_PARTIAL);
        if (r.status == ARC_OK) printf("  %ls opened as good\n", broken[i]);
    }
}

TEST(fixture_unsafe) {
    T t = { 0 };
    ArcResult r = fx_run(ARC_OP_EXTRACT, L"unsafe\\unsafe.zip", L"zout", &t);
    CHECK(r.status == ARC_PARTIAL);
    CHECK(r.refused == 7);
    CHECK(t.refused_path == 7);
    CHECK(r.done == 1 && r.skipped == 1);   /* Case.txt and case.txt are one name on Windows */
    CHECK(!there(L"evil.txt") && !there(L"zout\\evil.txt"));

    T l = { 0 };
    r = fx_run(ARC_OP_EXTRACT, L"unsafe\\link.tar", L"lout", &l);
    CHECK(r.status == ARC_PARTIAL);
    CHECK(l.refused_link == 1);
    CHECK(!there(L"lout\\link.txt"));
}

int main(int argc, char **argv) {
    if (argc < 2) { printf("usage: test_arcengine <7z.dll>\n"); return 77; }
    wchar_t dll[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, dll, MAX_PATH);
    for (wchar_t *s = dll; *s; s++) if (*s == L'/') *s = L'\\';
    if (!arc_engine_load(dll)) { printf("7z.dll did not load: %ls\n", dll); return 77; }
    fx_begin(L"arcengine");
    fx_path(journal, L"journal");
    make_source();
    RUN(round_trips);
    RUN(base_folder);
    RUN(passwords);
    RUN(volumes);
    RUN(conflicts);
    RUN(byte_limit);
    RUN(junction_between_items);
    RUN(cancel);
    RUN(update);
    RUN(create_refusals);
    RUN(methods);
    RUN(recovery);
    RUN(publish_failure);
    RUN(zip_password_edits);
    RUN(keep_damaged);
    RUN(stored_times);
    RUN(tar_rename);
    RUN(names_and_formats);
    RUN(repair_many);
    /* Extended WinRAR + 7-Zip engine features: tar.bz2, tar.xz, mkdir, convert, info, comment, flatten, masks, benchmark */
    {
        wchar_t src[MAX_PATH * 2], tbz[MAX_PATH * 2], txz[MAX_PATH * 2], conv[MAX_PATH * 2], zcmt[MAX_PATH * 2], flat[MAX_PATH * 2];
        fx_path(src, L"src");
        fx_path(tbz, L"ext.tar.bz2");
        fx_path(txz, L"ext.tar.xz");
        fx_path(conv, L"conv.7z");
        fx_path(zcmt, L"cmt.zip");
        fx_path(flat, L"flat-out");
        ArcSource s = { src, L"tree" };
        T t = { 0 };

        ArcRequest r = req(ARC_OP_CREATE, tbz);
        r.kind = ARC_KIND_TBZ2; r.level = 5; r.sources = &s; r.source_count = 1;
        CHECK(run(&r, &t).status == ARC_OK);

        r = req(ARC_OP_CREATE, txz);
        r.kind = ARC_KIND_TXZ; r.level = 5; r.sources = &s; r.source_count = 1;
        CHECK(run(&r, &t).status == ARC_OK);

        r = req(ARC_OP_CREATE, zcmt);
        r.kind = ARC_KIND_ZIP; r.level = 5; r.sources = &s; r.source_count = 1;
        r.comment = L"Conqueror Zip Note";
        CHECK(run(&r, &t).status == ARC_OK);

        ArcRequest cr = req(ARC_OP_CONVERT, zcmt);
        cr.dest = conv; cr.kind = ARC_KIND_7Z; cr.level = 5; cr.solid = true; cr.rule = ARC_RULE_REPLACE;
        CHECK(run(&cr, &t).status == ARC_OK);
        cr.rule = ARC_RULE_ASK;   /* the output is there now */
        CHECK(run(&cr, &t).status == ARC_EXISTS);
        cr.dest = zcmt; cr.rule = ARC_RULE_REPLACE;   /* the source is never the output */
        CHECK(run(&cr, &t).status == ARC_REFUSED);

        /* Convert with a new password: the output opens with the new one, not with that of the source */
        T old_pw = { .password = L"old" }, new_pw = { .password = L"new" };
        CHECK(create(L"cvpw.zip", ARC_KIND_ZIP, &old_pw, NULL).status == ARC_OK);
        wchar_t cvpw[MAX_PATH * 2], cvout[MAX_PATH * 2];
        fx_path(cvpw, L"cvpw.zip");
        fx_path(cvout, L"cvpw.7z");
        cr = req(ARC_OP_CONVERT, cvpw);
        cr.dest = cvout; cr.kind = ARC_KIND_7Z; cr.password = true; cr.new_password = L"new";
        CHECK(run(&cr, &old_pw).status == ARC_OK);
        CHECK(extract(L"cvpw.7z", L"cvpw-old", ARC_RULE_ASK, &old_pw).status == ARC_WRONG_PASSWORD);
        CHECK(extract(L"cvpw.7z", L"cvpw-new", ARC_RULE_ASK, &new_pw).status == ARC_OK);

        /* a create with a mask counts what it leaves out */
        wchar_t masked[MAX_PATH * 2];
        fx_path(masked, L"masked.zip");
        r = req(ARC_OP_CREATE, masked);
        r.kind = ARC_KIND_ZIP; r.sources = &s; r.source_count = 1; r.exclude_mask = L"*.bin";
        ArcResult mres = run(&r, &t);
        CHECK(mres.status == ARC_OK && mres.skipped > 0);

        /* Mkdir in ZIP */
        ArcUpdateOp mk = { ARC_EDIT_MKDIR, L"empty-dir", NULL, NULL };
        ArcRequest ur = req(ARC_OP_UPDATE, zcmt);
        ur.edits = &mk; ur.edit_count = 1;
        CHECK(run(&ur, &t).status == ARC_OK);

        /* Flatten extract + include mask */
        CreateDirectoryW(flat, NULL);
        ArcRequest fr = req(ARC_OP_EXTRACT, zcmt);
        fr.dest = flat; fr.rule = ARC_RULE_REPLACE; fr.path_mode = ARC_PATH_FLATTEN;
        fr.include_mask = L"*.txt";
        ArcResult fres = run(&fr, &t);
        CHECK(fres.status == ARC_OK && fres.done > 0);
        fr.include_mask = NULL;   /* the folders are not made, and that is not a skip */
        fres = run(&fr, &t);
        CHECK(fres.status == ARC_OK && fres.skipped == 0);

        /* Benchmark */
        ArcRequest br = req(ARC_OP_BENCHMARK, NULL);
        br.threads = 2;
        ArcResult bres = run(&br, &t);
        CHECK(bres.status == ARC_OK && bres.comp_bps > 0 && bres.decomp_bps > 0);
    }
    DWORD n = GetEnvironmentVariableW(L"CONQ_ARC_FIXTURE", fixture, MAX_PATH);
    bool skipped = !n || n >= MAX_PATH;
    if (!skipped) {
        fx_end();
        fx_begin(L"arcengine-fx");
        RUN(fixture_archives);
        RUN(fixture_unsafe);
    } else {
        printf("fixture part skipped: set CONQ_ARC_FIXTURE\n");
    }
    fx_end();
    int rc = TEST_EXIT();
    return rc ? rc : 0;
}
