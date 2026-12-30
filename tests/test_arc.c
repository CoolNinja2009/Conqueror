/* Archive jobs through ConquerorArc.exe (src/arc.c and src/arc/worker.c): a ZIP round trip, a 7z with AES and
 * encrypted names (password questions: wrong, right, none), the command line, conflict questions, update, cancel
 * during an update, a worker that is stopped during an update, and a frame that is too long.
 * Fixtures only under fixture_root. Without ConquerorArc.exe next to this test (a build without the archive
 * engine), the test checks that a job ends with "not available". */
#include "test.h"
#include "arc.h"
#include "arcview.h"
#include "plat/plat_proc.h"

#include <stdlib.h>

#define countof(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define WAIT_MS 120000

static wchar_t journal[MAX_PATH * 2];

/* true: a question is there; false: the job finished (or the wait was too long) */
static bool wait_question(ArcJob *j, ArcQuestion *q) {
    for (int t = 0; t < WAIT_MS; t += 2) {
        if (arc_question(j, q)) return true;
        if (arc_finished(j, NULL)) return false;
        Sleep(2);
    }
    return false;
}

static ArcResult wait_end(ArcJob *j) {
    ArcResult r;
    memset(&r, 0, sizeof r);
    for (int t = 0; t < WAIT_MS; t += 2) {
        if (arc_finished(j, &r)) return r;
        Sleep(2);
    }
    r.status = (ArcStatus)-1;
    return r;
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

/* Runs a job that asks no question. */
static ArcResult run(const ArcRequest *r, int *entries) {
    ArcJob *j = arc_start(r, NULL, NULL);
    ArcQuestion q;
    while (wait_question(j, &q)) arc_cancel(j);   /* a question here is a failure: the job ends cancelled */
    ArcResult res = wait_end(j);
    if (entries) arc_items(j, entries);
    arc_free(j);
    return res;
}

static void fx_data(const wchar_t *rel, size_t n, unsigned seed) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    unsigned char *b = malloc(1 << 20);
    for (size_t done = 0; done < n;) {
        size_t part = n - done < (1u << 20) ? n - done : (1u << 20);
        for (size_t i = 0; i < part; i++) { seed = seed * 1103515245u + 12345u; b[i] = (unsigned char)(seed >> 16); }
        DWORD w;
        WriteFile(h, b, (DWORD)part, &w, NULL);
        done += part;
    }
    CloseHandle(h);
    free(b);
}

static bool same_file(const wchar_t *a, const wchar_t *b) {
    HANDLE ha = CreateFileW(a, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    HANDLE hb = CreateFileW(b, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    bool same = ha != INVALID_HANDLE_VALUE && hb != INVALID_HANDLE_VALUE;
    static unsigned char x[1 << 16], y[1 << 16];
    while (same) {
        DWORD na = 0, nb = 0;
        if (!ReadFile(ha, x, sizeof x, &na, NULL) || !ReadFile(hb, y, sizeof y, &nb, NULL) || na != nb ||
            memcmp(x, y, na)) same = false;
        else if (!na) break;
    }
    if (ha != INVALID_HANDLE_VALUE) CloseHandle(ha);
    if (hb != INVALID_HANDLE_VALUE) CloseHandle(hb);
    return same;
}

static bool there(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

/* A file under dir whose name has ".conq-" in it (a temporary output), or a journal file. */
static bool leftovers(const wchar_t *dir) {
    wchar_t pat[MAX_PATH * 2];
    _snwprintf(pat, countof(pat), L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    bool found = false;
    if (f == INVALID_HANDLE_VALUE) return false;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (wcsstr(fd.cFileName, L".conq-") || wcsstr(fd.cFileName, L".job")) found = true;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            wchar_t sub[MAX_PATH * 2];
            _snwprintf(sub, countof(sub), L"%ls\\%ls", dir, fd.cFileName);
            found |= leftovers(sub);
        }
    } while (!found && FindNextFileW(f, &fd));
    FindClose(f);
    return found;
}

static void make_source(void) {
    fx_dir(L"src");
    fx_dir(L"src\\tree");
    fx_file(L"src\\tree\\hello.txt", "hello through the worker\r\n");
    fx_file(L"src\\tree\\zero.bin", NULL);
    fx_dir(L"src\\tree\\a");
    fx_dir(L"src\\tree\\a\\b");
    fx_file(L"src\\tree\\a\\b\\deep.txt", "deep");
    fx_data(L"src\\tree\\mid.bin", 200000, 5);
}

static ArcResult create(const wchar_t *rel, ArcKind kind, const wchar_t *password) {
    wchar_t arc[MAX_PATH * 2], src[MAX_PATH * 2];
    fx_path(arc, rel);
    fx_path(src, L"src\\tree");
    ArcSource s = { src, L"tree" };
    ArcRequest r = req(ARC_OP_CREATE, arc);
    r.kind = kind;
    r.sources = &s;
    r.source_count = 1;
    r.password = password != NULL;
    r.encrypt_headers = true;
    ArcJob *j = arc_start(&r, NULL, NULL);
    ArcQuestion q;
    while (wait_question(j, &q)) {
        if (q.kind == ARC_ASK_PASSWORD) arc_answer_password(j, password);
        else arc_cancel(j);
    }
    ArcResult res = wait_end(j);
    arc_free(j);
    return res;
}

/* ---- the tests ----------------------------------------------------------------------------------------- */

TEST(round_trip) {
    CHECK(create(L"t.zip", ARC_KIND_ZIP, NULL).status == ARC_OK);
    wchar_t arc[MAX_PATH * 2], dest[MAX_PATH * 2];
    fx_path(arc, L"t.zip");
    ArcRequest l = req(ARC_OP_LIST, arc);
    int n = 0;
    ArcJob *j = arc_start(&l, NULL, NULL);
    ArcResult r = wait_end(j);
    CHECK(r.status == ARC_OK);
    const ArcEntry *e = arc_items(j, &n);
    CHECK(n == 7);   /* tree, a, a\b, deep.txt, hello.txt, mid.bin, zero.bin */
    bool saw_hello = false;
    for (int i = 0; e && i < n; i++)
        if (!wcscmp(e[i].path, L"tree\\hello.txt") && !e[i].is_dir && e[i].size == 26) saw_hello = true;
    CHECK(saw_hello);
    arc_free(j);

    ArcRequest t = req(ARC_OP_TEST, arc);
    CHECK(run(&t, NULL).status == ARC_OK);

    fx_dir(L"out");
    fx_path(dest, L"out");
    ArcRequest x = req(ARC_OP_EXTRACT, arc);
    x.dest = dest;
    r = run(&x, NULL);
    CHECK(r.status == ARC_OK);
    CHECK(r.done == 7);
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_path(a, L"src\\tree\\mid.bin");
    fx_path(b, L"out\\tree\\mid.bin");
    CHECK(same_file(a, b));
    fx_path(a, L"src\\tree\\a\\b\\deep.txt");
    fx_path(b, L"out\\tree\\a\\b\\deep.txt");
    CHECK(same_file(a, b));
}

TEST(passwords_and_command_line) {
    CHECK(create(L"p.7z", ARC_KIND_7Z, L"right pw").status == ARC_OK);
    wchar_t arc[MAX_PATH * 2];
    fx_path(arc, L"p.7z");
    ArcRequest l = req(ARC_OP_LIST, arc);

    ArcJob *j = arc_start(&l, NULL, NULL);
    /* the command line: no path and no password, only --pipe and two numbers */
    const wchar_t *cmd = arc_test_command_line(j);
    unsigned long long in = 0, out = 0;
    wchar_t tail[8] = { 0 };
    CHECK(swscanf(cmd, L"ConquerorArc.exe --pipe %llu %llu%7ls", &in, &out, tail) == 2);
    CHECK(in && out);
    CHECK(!wcschr(cmd, L'\\') && !wcschr(cmd, L':') && !wcsstr(cmd, L"pw"));

    ArcQuestion q;
    CHECK(wait_question(j, &q));
    CHECK(q.kind == ARC_ASK_PASSWORD && !q.wrong);
    arc_answer_password(j, L"bad pw");
    CHECK(wait_question(j, &q));
    CHECK(q.kind == ARC_ASK_PASSWORD && q.wrong);
    arc_answer_password(j, L"right pw");
    ArcResult r = wait_end(j);
    CHECK(r.status == ARC_OK);
    int n = 0;
    arc_items(j, &n);
    CHECK(n == 7);
    arc_free(j);

    j = arc_start(&l, NULL, NULL);
    CHECK(wait_question(j, &q));
    arc_answer_password(j, NULL);   /* no password: cancel */
    CHECK(wait_end(j).status == ARC_CANCELLED);
    arc_free(j);
}

/* ---- archives as folders (arcview.c) ------------------------------------------------------------------ */

static ArcView *wait_view(const wchar_t *archive, const wchar_t *password) {
    ArcView *v = arcview_find(archive, true);
    for (int t = 0; v && t < WAIT_MS; t += 2) {
        arcview_update();
        if (v->asking) arcview_answer(v, password);   /* NULL cancels */
        if (v->state != AV_LISTING && !v->job) break;
        Sleep(2);
    }
    return v;
}

/* The names of a listing, sorted, joined with commas; its status. */
static FsStatus names_of(FsListing *l, char *out, int cap) {
    FsSnap s;
    memset(&s, 0, sizeof s);
    for (int t = 0; t < WAIT_MS; t += 2) {
        s = fs_snap(l);
        if (s.status != FS_LOADING && (s.sorted || s.status != FS_READY)) break;
        Sleep(2);
    }
    int k = 0;
    out[0] = 0;
    for (int i = 0; i < s.count && k < cap; i++)
        k += snprintf(out + k, (size_t)(cap - k), i ? ",%s" : "%s", fs_at(l, &s, i)->name);
    fs_release(l);
    return s.status;
}

TEST(views) {
    CHECK(arcview_is_archive_name(L"x.TAR.GZ") && arcview_is_archive_name(L"a.zip.001") && arcview_is_archive_name(L"b.7z") &&
          arcview_is_archive_name(L"a.gz") && arcview_is_archive_name(L"d.iso") && arcview_is_archive_name(L"e.cab"));
    CHECK(!arcview_is_archive_name(L"notes.txt") && !arcview_is_archive_name(L"zip"));
    wchar_t deep[700];
    wmemset(deep, L'd', 600);
    for (int i = 100; i < 600; i += 100) deep[i] = PLAT_SEP;
    wcscpy(deep + 600, PLAT_SEPW L"x.zip");
    CHECK(arcview_is_archive_name(deep));   /* a long path */
    wchar_t arc[MAX_PATH * 2], path[MAX_PATH * 3], a[MAX_PATH * 3], in[MAX_PATH];
    fx_path(arc, L"t.zip");
    _snwprintf(path, countof(path), L"%ls\\tree\\a\\", arc);
    CHECK(arcview_split(path, a, countof(a), in, countof(in)) && !_wcsicmp(a, arc) && !wcscmp(in, L"tree\\a"));
    CHECK(arcview_split(arc, a, countof(a), in, countof(in)) && in[0] == 0);
    fx_path(path, L"src\\tree\\a");
    CHECK(!arcview_split(path, a, countof(a), in, countof(in)));   /* a real folder */

    ArcView *v = wait_view(arc, NULL);
    CHECK(v && v->state == AV_READY && v->count == 7 && v->format == AV_ZIP);
    if (!v || v->state != AV_READY) return;
    FsOptions o = { .sort = FS_SORT_NAME };
    char got[512];
    CHECK(names_of(arcview_listing(arc, &o), got, sizeof got) == FS_READY && !strcmp(got, "tree"));
    _snwprintf(path, countof(path), L"%ls\\tree", arc);
    CHECK(names_of(arcview_listing(path, &o), got, sizeof got) == FS_READY && !strcmp(got, "a,hello.txt,mid.bin,zero.bin"));
    _snwprintf(path, countof(path), L"%ls\\tree\\a\\b", arc);
    CHECK(names_of(arcview_listing(path, &o), got, sizeof got) == FS_READY && !strcmp(got, "deep.txt"));
    _snwprintf(path, countof(path), L"%ls\\nope", arc);
    CHECK(names_of(arcview_listing(path, &o), got, sizeof got) == FS_NOT_FOUND);

    /* rows to archive indices: a folder takes everything below it, a file is found by its row id */
    const char *dirs[] = { "a" };
    uint32_t *idx = NULL;
    CHECK(arcview_indices(v, L"tree", NULL, 0, dirs, 1, &idx) == 3);   /* a, a\b, deep.txt */
    free(idx);
    uint64_t ids[2] = { 0, 0 };
    for (int i = 0; i < v->count; i++) {
        if (!wcscmp(v->ents[i].path, L"tree\\hello.txt")) ids[0] = v->ents[i].id;
        if (!wcscmp(v->ents[i].path, L"tree\\zero.bin")) ids[1] = v->ents[i].id;
    }
    CHECK(arcview_indices(v, L"tree", ids, 2, NULL, 0, &idx) == 2);
    free(idx);
#ifdef _WIN32
    CHECK(arcview_dir_id(L"TREE\\A") == arcview_dir_id(L"tree\\a"));   /* the row id of a folder ignores case */
#else
    CHECK(arcview_dir_id(L"TREE/A") != arcview_dir_id(L"tree/a"));
#endif

    /* encrypted names: canceled gives a locked view, the right password opens it and is kept */
    fx_path(arc, L"p.7z");
    v = wait_view(arc, NULL);
    CHECK(v && v->state == AV_LOCKED && v->error == ERROR_INVALID_PASSWORD && v->count == 0);
    CHECK(names_of(arcview_listing(arc, &o), got, sizeof got) == FS_FAILED);
    arcview_retry(v);
    v = wait_view(arc, L"right pw");
    CHECK(v && v->state == AV_READY && v->count == 7 && v->password && !wcscmp(v->password, L"right pw"));
    arcview_quit();
}

TEST(conflicts) {
    wchar_t arc[MAX_PATH * 2], dest[MAX_PATH * 2];
    fx_path(arc, L"t.zip");
    fx_dir(L"conf");
    fx_path(dest, L"conf");
    ArcRequest x = req(ARC_OP_EXTRACT, arc);
    x.dest = dest;
    CHECK(run(&x, NULL).status == ARC_OK);
    fx_file(L"conf\\tree\\hello.txt", "mine");

    ArcJob *j = arc_start(&x, NULL, NULL);
    ArcQuestion q;
    int asked = 0;
    while (wait_question(j, &q)) {
        CHECK(q.kind == ARC_ASK_CONFLICT);
        asked++;
        if (asked == 1) {
            CHECK(q.rel[0] != 0 && q.old_mtime != 0);
            arc_answer_conflict(j, ARC_RULE_REPLACE, false);   /* once */
        } else {
            arc_answer_conflict(j, ARC_RULE_SKIP, true);       /* for all */
        }
    }
    ArcResult r = wait_end(j);
    arc_free(j);
    CHECK(r.status == ARC_OK);
    CHECK(asked == 2);
    CHECK(r.skipped == 3);   /* four files: one replaced, three skipped */
}

TEST(update) {
    fx_file(L"src\\added.txt", "added");
    wchar_t arc[MAX_PATH * 2], add[MAX_PATH * 2];
    fx_path(arc, L"t.zip");
    fx_path(add, L"src\\added.txt");
    ArcUpdateOp ops[2] = {
        { ARC_EDIT_ADD, L"tree\\added.txt", add, NULL },
        { ARC_EDIT_DELETE, L"tree\\zero.bin", NULL, NULL },
    };
    ArcRequest u = req(ARC_OP_UPDATE, arc);
    u.edits = ops;
    u.edit_count = 2;
    CHECK(run(&u, NULL).status == ARC_OK);
    ArcRequest l = req(ARC_OP_LIST, arc);
    int n = 0;
    CHECK(run(&l, &n).status == ARC_OK);
    CHECK(n == 7);
    CHECK(!leftovers(fixture_root));
}

/* Starts an update that adds big.bin to slow.7z and returns when 7-Zip compresses. */
static ArcJob *start_slow_update(void) {
    wchar_t arc[MAX_PATH * 2], big[MAX_PATH * 2];
    fx_path(arc, L"slow.7z");
    fx_path(big, L"big.bin");
    static ArcUpdateOp op;
    op.edit = ARC_EDIT_ADD;
    op.path = L"big.bin";
    op.disk = NULL;
    static wchar_t disk[MAX_PATH * 2];
    wcscpy(disk, big);
    op.disk = disk;
    static wchar_t archive[MAX_PATH * 2];
    wcscpy(archive, arc);
    ArcRequest u = req(ARC_OP_UPDATE, archive);
    u.edits = &op;
    u.edit_count = 1;
    ArcJob *j = arc_start(&u, NULL, NULL);
    for (int t = 0; t < WAIT_MS; t += 2) {
        ArcProgress p;
        arc_progress(j, &p);
        if ((p.phase == ARC_PHASE_COMPRESS && p.done > 0) || arc_finished(j, NULL)) break;
        Sleep(2);
    }
    return j;
}

TEST(cancel_and_stopped_worker) {
    CHECK(create(L"slow.7z", ARC_KIND_7Z, NULL).status == ARC_OK);
    fx_data(L"big.bin", 64u << 20, 11);
    wchar_t arc[MAX_PATH * 2], copy[MAX_PATH * 2];
    fx_path(arc, L"slow.7z");
    fx_path(copy, L"slow-copy.7z");
    CHECK(CopyFileW(arc, copy, FALSE));

    ArcJob *j = start_slow_update();
    CHECK(!arc_finished(j, NULL));
    arc_cancel(j);
    ArcResult r = wait_end(j);
    arc_free(j);
    CHECK(r.status == ARC_CANCELLED);
    CHECK(same_file(arc, copy));
    CHECK(!leftovers(fixture_root));

    j = start_slow_update();
    CHECK(!arc_finished(j, NULL));
    CHECK(arc_test_process(j) != NULL);
    plat_proc_kill(arc_test_process(j), 9);   /* the worker's job: the worker stops */
    r = wait_end(j);
    arc_free(j);
    CHECK(r.status == ARC_WORKER_STOPPED);
    CHECK(same_file(arc, copy));
    CHECK(!leftovers(fixture_root));   /* arc_recover_job removed the temporary file and the journal */
}

TEST(long_frame) {
    wchar_t arc[MAX_PATH * 2];
    fx_path(arc, L"p.7z");
    ArcRequest l = req(ARC_OP_LIST, arc);
    ArcJob *j = arc_start(&l, NULL, NULL);
    ArcQuestion q;
    CHECK(wait_question(j, &q));   /* the worker waits for a password */
    CHECK(arc_test_send_header(j, (2u << 20), 3));
    CHECK(wait_end(j).status == ARC_PROTOCOL);
    arc_free(j);
}

int main(void) {
    fx_begin(L"arc");
    fx_path(journal, L"journal");
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wcscpy(wcsrchr(exe, L'\\') + 1, L"ConquerorArc" PLAT_EXE);
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) {
        ArcRequest r = req(ARC_OP_LIST, L"C:\\nothing.zip");
        ArcJob *j = arc_start(&r, NULL, NULL);
        ArcResult res = wait_end(j);
        CHECK(res.status == ARC_NOT_AVAILABLE);
        arc_free(j);
        printf("no ConquerorArc.exe: only \"not available\" checked\n");
    } else {
        make_source();
        RUN(round_trip);
        RUN(passwords_and_command_line);
        RUN(views);
        RUN(conflicts);
        RUN(update);
        RUN(cancel_and_stopped_worker);
        RUN(long_frame);
    }
    fx_end();
    return TEST_EXIT();
}
