/* The fast copy engine (docs/plans/m29-fast-copy.md) against a disposable fixture: the Windows calls of plat_copy.h compared with
 * the shell engine, and fastcopy.c. Windows only. */
#include "test.h"
#include <objbase.h>
#include <aclapi.h>
#include <sddl.h>
#include <shellapi.h>
#include "fastcopy.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_copy.h"
#include "plat/plat_fileop.h"

#pragma comment(lib, "advapi32")
#pragma comment(lib, "shell32")

#define MB (1u << 20)

/* ---- helpers ---------------------------------------------------------------------------------------------------- */

static wchar_t *fx(const wchar_t *rel) {   /* a few paths at one time */
    static wchar_t buf[16][MAX_PATH * 2];
    static int at;
    wchar_t *p = buf[at++ & 15];
    fx_path(p, rel);
    return p;
}
static bool there(const wchar_t *path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }

static bool has(const wchar_t *path, const char *want) {
    char b[256] = { 0 };
    DWORD n = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, 7, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    ReadFile(h, b, sizeof b - 1, &n, NULL);
    CloseHandle(h);
    return !strcmp(b, want);
}

/* A file with bytes that depend on the seed, so that a wrong file or a wrong part shows. */
static void big_file(const wchar_t *path, uint64_t size, uint32_t seed) {
    static uint32_t b[MB / 4];
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    for (uint64_t at = 0; at < size; ) {
        for (size_t i = 0; i < MB / 4; i++) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; b[i] = seed; }
        DWORD want = size - at < MB ? (DWORD)(size - at) : MB, n = 0;
        if (!WriteFile(h, b, want, &n, NULL) || n != want) { CHECK(!"the fixture has no space"); break; }
        at += n;
    }
    CloseHandle(h);
}

static bool same_bytes(const wchar_t *a, const wchar_t *b) {
    static char x[MB], y[MB];
    HANDLE f = CreateFileW(a, GENERIC_READ, 7, NULL, OPEN_EXISTING, 0, NULL), g = CreateFileW(b, GENERIC_READ, 7, NULL, OPEN_EXISTING, 0, NULL);
    bool ok = f != INVALID_HANDLE_VALUE && g != INVALID_HANDLE_VALUE;
    for (DWORD n = 1, m = 1; ok && (n || m); )
        ok = ReadFile(f, x, MB, &n, NULL) && ReadFile(g, y, MB, &m, NULL) && n == m && !memcmp(x, y, n);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (g != INVALID_HANDLE_VALUE) CloseHandle(g);
    return ok;
}

typedef struct Kept { DWORD attrs; int created, modified, aces; bool stream; } Kept;

static int year_of(FILETIME t) { SYSTEMTIME s; FileTimeToSystemTime(&t, &s); return s.wYear; }

static Kept kept(const wchar_t *path) {
    Kept k = { 0 };
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &a)) return k;
    k.attrs = a.dwFileAttributes & ~(DWORD)FILE_ATTRIBUTE_ARCHIVE;
    k.created = year_of(a.ftCreationTime);
    k.modified = year_of(a.ftLastWriteTime);
    wchar_t s[MAX_PATH * 2 + 8];
    _snwprintf(s, countof(s), L"%ls:mark", path);
    HANDLE h = CreateFileW(s, GENERIC_READ, 7, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    k.stream = h != INVALID_HANDLE_VALUE;
    if (k.stream) CloseHandle(h);
    PACL acl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (!GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &acl, NULL, &sd) && acl)
        for (DWORD i = 0; i < acl->AceCount; i++) {
            ACE_HEADER *e;
            if (GetAce(acl, i, (void **)&e) && !(e->AceFlags & INHERITED_ACE)) k.aces++;
        }
    if (sd) LocalFree(sd);
    return k;
}

static bool kept_equal(Kept a, Kept b) {
    bool ok = a.attrs == b.attrs && a.created == b.created && a.modified == b.modified && a.aces == b.aces && a.stream == b.stream;
    if (!ok) printf("  attrs %lx %lx, created %d %d, modified %d %d, rules %d %d, stream %d %d\n", a.attrs, b.attrs, a.created, b.created,
                    a.modified, b.modified, a.aces, b.aces, a.stream, b.stream);
    return ok;
}

static void stamp_2020(const wchar_t *path) {
    SYSTEMTIME st = { 2020, 6, 0, 1, 12 };
    FILETIME t;
    SystemTimeToFileTime(&st, &t);
    HANDLE h = CreateFileW(path, FILE_WRITE_ATTRIBUTES, 7, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    CHECK(h != INVALID_HANDLE_VALUE && SetFileTime(h, &t, &t, &t));
    CloseHandle(h);
}

/* The shell engine, as ops.c calls it. */
static PlatAtomic no_cancel;
static void sh_queued(void *u, int i, PlatResult r) { (void)u; (void)i; CHECK(!r); }
static PlatResult sh_before(void *u, const PlatChar *p) { (void)u; (void)p; return 0; }
static PlatResult sh_after(void *u, const PlatChar *p, PlatResult r, PlatFileOpMade *m) { (void)u; (void)p; (void)m; CHECK(!r); return 0; }
static void sh_progress(void *u, uint32_t t, uint32_t d) { (void)u; (void)t; (void)d; }
static void shell_copy(const wchar_t *from, const wchar_t *dir, const wchar_t *name) {
    PlatFileOpItem it = { from, dir, name, false, false };
    PlatFileOpSink s = { NULL, &no_cancel, sh_queued, sh_before, sh_after, sh_progress };
    bool aborted = false;
    CHECK(!plat_fileop_run(PLAT_FILEOP_COPY, false, false, NULL, &it, 1, &s, &aborted) && !aborted);
}

/* ---- the Windows calls ------------------------------------------------------------------------------------------ */

typedef struct Steps { int calls, stop_at; uint64_t bytes; } Steps;
static bool step(void *user, uint64_t bytes) {
    Steps *s = user;
    s->bytes += bytes;
    return ++s->calls != s->stop_at;
}

TEST(keeps_what_the_shell_keeps) {
    fx_dir(L"k");
    fx_dir(L"k\\src");
    fx_dir(L"k\\out");
    fx_file(L"k\\src\\a.txt", "text");
    fx_file(L"k\\src\\a.txt:mark", "stream");
    fx_file(L"k\\src:mark", "stream");
    PSECURITY_DESCRIPTOR sd = NULL;
    CHECK(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:AI(A;;FA;;;AU)", SDDL_REVISION_1, &sd, NULL));
    CHECK(SetFileSecurityW(fx(L"k\\src\\a.txt"), DACL_SECURITY_INFORMATION, sd));
    LocalFree(sd);
    stamp_2020(fx(L"k\\src\\a.txt"));
    SetFileAttributesW(fx(L"k\\src\\a.txt"), FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN);
    stamp_2020(fx(L"k\\src"));
    SetFileAttributesW(fx(L"k\\src"), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_READONLY);
    Kept source = kept(fx(L"k\\src\\a.txt"));
    CHECK(source.modified == 2020 && source.created == 2020 && source.stream && source.aces > 0);   /* the fixture has all of it */

    shell_copy(fx(L"k\\src"), fx(L"k\\out"), L"shell");
    Steps s = { 0 };
    CHECK(plat_copy_folder(fx(L"k\\out\\fast"), GetFileAttributesW(fx(L"k\\src"))) == 0);
    CHECK(plat_copy_file(fx(L"k\\src\\a.txt"), fx(L"k\\out\\fast\\a.txt"), step, &s) == 0);
    CHECK(s.bytes >= 4 && has(fx(L"k\\out\\fast\\a.txt"), "text"));
    CHECK(kept_equal(kept(fx(L"k\\out\\shell")), kept(fx(L"k\\out\\fast"))));
    CHECK(kept_equal(kept(fx(L"k\\out\\shell\\a.txt")), kept(fx(L"k\\out\\fast\\a.txt"))));
}

TEST(never_replaces) {
    fx_dir(L"n");
    fx_file(L"n\\new.txt", "new");
    fx_file(L"n\\old.txt", "old");
    fx_dir(L"n\\folder");
    Steps s = { 0 };
    CHECK(plat_copy_file(fx(L"n\\new.txt"), fx(L"n\\old.txt"), step, &s) == PLAT_ERR_FILE_EXISTS);
    CHECK(has(fx(L"n\\old.txt"), "old"));
    CHECK(plat_copy_file(fx(L"n\\new.txt"), fx(L"n\\folder"), step, &s) != 0);
    CHECK(plat_copy_folder(fx(L"n\\folder"), 0) == PLAT_ERR_ALREADY_EXISTS);
    CHECK(plat_copy_file(fx(L"n\\not here.txt"), fx(L"n\\x.txt"), step, &s) == PLAT_ERR_FILE_NOT_FOUND && !there(fx(L"n\\x.txt")));
}

TEST(a_stop_leaves_no_file) {
    fx_dir(L"s");
    big_file(fx(L"s\\big.bin"), 64ull * MB, 7);
    Steps s = { 0, 2, 0 };
    CHECK(plat_copy_file(fx(L"s\\big.bin"), fx(L"s\\copy.bin"), step, &s) == PLAT_ERR_CANCELLED);
    CHECK(!there(fx(L"s\\copy.bin")) && s.bytes < 64ull * MB);
    s = (Steps){ 0 };
    CHECK(plat_copy_file(fx(L"s\\big.bin"), fx(L"s\\copy.bin"), step, &s) == 0);
    CHECK(s.bytes == 64ull * MB && s.calls > 4 && same_bytes(fx(L"s\\big.bin"), fx(L"s\\copy.bin")));   /* each byte counts one time */
}

/* The app ends in the middle of a file, as with Task Manager: "test_fastcopy --killed <from> <to> <bytes>" copies and ends itself. */
static bool end_here(void *user, uint64_t bytes) {
    int64_t *left = user;
    *left -= (int64_t)bytes;
    if (*left <= 0) TerminateProcess(GetCurrentProcess(), 77);
    return true;
}

TEST(a_killed_copy_leaves_no_file) {
    wchar_t exe[MAX_PATH], line[MAX_PATH * 6];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    fx_dir(L"kill");
    big_file(fx(L"kill\\a.bin"), 24 * MB, 5);
    big_file(fx(L"kill\\locked.bin"), 24 * MB, 6);
    SetFileAttributesW(fx(L"kill\\locked.bin"), FILE_ATTRIBUTE_READONLY);
    const wchar_t *from[] = { L"kill\\a.bin", L"kill\\locked.bin" };
    const int at[] = { 1, 9 * MB, 20 * MB };
    for (int i = 0; i < 6; i++) {
        const wchar_t *to = fx(L"kill\\copy.bin");
        swprintf(line, countof(line), L"\"%ls\" --killed \"%ls\" \"%ls\" %d", exe, fx(from[i / 3]), to, at[i % 3]);
        STARTUPINFOW si = { sizeof si };
        PROCESS_INFORMATION pi;
        DWORD code = 0;
        if (!CreateProcessW(exe, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) { CHECK(!"no process"); return; }
        CHECK(WaitForSingleObject(pi.hProcess, 30000) == WAIT_OBJECT_0);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CHECK(code == 77 && !there(to));
        SetFileAttributesW(to, FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(to);
        CHECK(!plat_copy_file(fx(from[i / 3]), to, NULL, NULL) && same_bytes(fx(from[i / 3]), to));      /* and a full copy stays */
        SetFileAttributesW(to, FILE_ATTRIBUTE_NORMAL);
        CHECK(DeleteFileW(to));
    }
    SetFileAttributesW(fx(L"kill\\locked.bin"), FILE_ATTRIBUTE_NORMAL);
}

/* "test_fastcopy --notes <folder>": makes the files as Windows has them before the first byte, and ends itself. */
static void blank(const wchar_t *path, int64_t size) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    LARGE_INTEGER at = { .QuadPart = size };
    SetFilePointerEx(h, at, NULL, FILE_BEGIN);
    SetEndOfFile(h);
    CloseHandle(h);
}
static const wchar_t *const note_files[] = { L"empty", L"zeros", L"old", L"written", L"same", L"longer" };
static void notes_child(const wchar_t *dir) {
    wchar_t from[MAX_PATH], to[MAX_PATH];
    PlatCopyNotes *n = plat_copy_notes_open(dir);
    for (int i = 0; n && i < 6; i++) {
        swprintf(from, MAX_PATH, L"%ls\\%ls.src", dir, note_files[i]);
        swprintf(to, MAX_PATH, L"%ls\\%ls.dst", dir, note_files[i]);
        plat_copy_note(n, i, from, to);
        if (i == 0) blank(to, 0);
        if (i == 1) blank(to, 100000);
        if (i == 3) CopyFileW(from, to, FALSE);
        if (i == 4) blank(to, 100000);
        if (i == 5) blank(to, 200000);
    }
    plat_copy_note(n, 6, from, to);
    plat_copy_note(n, 6, NULL, NULL);
    TerminateProcess(GetCurrentProcess(), n ? 77 : 1);
}

TEST(notes_remove_only_blank_files) {
    wchar_t exe[MAX_PATH], line[MAX_PATH * 4], rel[MAX_PATH];
    fx_dir(L"notes");
    for (int i = 0; i < 6; i++) {
        swprintf(rel, MAX_PATH, L"notes\\%ls.src", note_files[i]);
        if (i == 4) blank(fx(rel), 100000); else big_file(fx(rel), 100000, i + 1);
    }
    blank(fx(L"notes\\old.dst"), 0);                                /* a file of the user, with a name that a copy wants */
    Sleep(50);
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    swprintf(line, countof(line), L"\"%ls\" --notes \"%ls\"", exe, fx(L"notes"));
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    DWORD code = 0;
    if (!CreateProcessW(exe, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) { CHECK(!"no process"); return; }
    WaitForSingleObject(pi.hProcess, 30000);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CHECK(code == 77);
    PlatCopyNotes *mine = plat_copy_notes_open(fx(L"notes"));          /* a copy that runs keeps its notes and its files */
    blank(fx(L"notes\\zeros.live"), 100000);
    plat_copy_note(mine, 0, fx(L"notes\\zeros.src"), fx(L"notes\\zeros.live"));
    CHECK(mine && plat_copy_notes_clean(fx(L"notes")) == 2);
    CHECK(!there(fx(L"notes\\empty.dst")) && !there(fx(L"notes\\zeros.dst")) && there(fx(L"notes\\zeros.live")));
    CHECK(there(fx(L"notes\\old.dst")) && there(fx(L"notes\\written.dst")) && there(fx(L"notes\\same.dst")) && there(fx(L"notes\\longer.dst")));
    plat_copy_notes_close(mine);
    CHECK(plat_copy_notes_clean(fx(L"notes")) == 0);
    WIN32_FIND_DATAW f;
    CHECK(FindFirstFileW(fx(L"notes\\*.notes"), &f) == INVALID_HANDLE_VALUE);
}

TEST(long_paths) {
    static wchar_t dir[1024], to[1024];
    fx_dir(L"l");
    fx_file(L"l\\a.txt", "long");
    _snwprintf(dir, countof(dir), L"\\\\?\\%ls\\l", fixture_root);
    for (int i = 0; i < 4; i++) {
        wcscat(dir, L"\\");
        for (int k = 0; k < 100; k++) wcscat(dir, L"x");
        CHECK(plat_copy_folder(dir, 0) == 0);
    }
    _snwprintf(to, countof(to), L"%ls\\a.txt", dir);
    Steps s = { 0 };
    CHECK(wcslen(to) > 400 && plat_copy_file(fx(L"l\\a.txt"), to, step, &s) == 0 && has(to, "long"));
    DeleteFileW(to);
    for (int i = 0; i < 4; i++) { RemoveDirectoryW(dir); *wcsrchr(dir, L'\\') = 0; }
}

TEST(knows_the_drives) {
    wchar_t root[MAX_PATH];
    CHECK(plat_copy_available());
    CHECK(plat_volume_root(fixture_root, root, MAX_PATH));
    int seeks = plat_copy_seeks(root);
    CHECK(seeks >= -1 && seeks <= 1);
    CHECK(plat_copy_target_ok(root));                          /* the user folder is on NTFS or ReFS */
    CHECK(plat_copy_seeks(L"\\\\server\\share\\") == -1 && !plat_copy_target_ok(L"\\\\server.invalid\\share\\"));
    CHECK(plat_copy_seeks(L"") == -1 && !plat_copy_target_ok(L""));
}

/* ---- the engine ------------------------------------------------------------------------------------------------- */

#define MOST 16
typedef struct Host {
    PlatAtomic cancel, starts, finishes, files, steps;
    uint64_t last, total;
    bool back, over;                /* the progress went back, or over its total */
    bool stop_at_first;             /* cancel at the first progress */
    int most_large;                 /* large files at the same time */
    int refuse;                     /* start gives false for this item */
    bool first_waits;               /* start of item 0 takes some time, so the other threads go past it */
    const wchar_t *appears;         /* start makes a file with this path */
    FastStats stats;
} Host;

static bool host_start(void *u, int i) {
    Host *h = u;
    plat_atomic_inc(&h->starts);
    if (h->first_waits && !i) Sleep(80);
    if (h->appears) {
        HANDLE f = CreateFileW(h->appears, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
        DWORD n;
        CHECK(f != INVALID_HANDLE_VALUE && WriteFile(f, "other", 5, &n, NULL));
        CloseHandle(f);
    }
    return i != h->refuse;
}
static void host_finish(void *u, int i) { Host *h = u; (void)i; plat_atomic_inc(&h->finishes); }
static void host_progress(void *u, uint64_t done, uint64_t total) {
    Host *h = u;
    if (done < h->last) h->back = true;
    if (done > total) h->over = true;
    h->last = done;
    h->total = total;
    if (h->stop_at_first) plat_atomic_set(&h->cancel, 1);
    FastFigures s;
    int large = 0;
    fastcopy_stats(&h->stats, &s);
    for (int i = 0; i < FASTCOPY_LANES; i++) large += s.now[i].busy && s.now[i].size >= FASTCOPY_LARGE;
    if (large > h->most_large) h->most_large = large;
}

/* Copies n items of the fixture into the folder `into`, with their names. */
static void go(Host *h, FastItem *f, const wchar_t *const *rel, int n, const wchar_t *into) {
    static wchar_t from[MOST][MAX_PATH * 2], to[MOST][MAX_PATH * 2];
    for (int i = 0; i < n; i++) {
        fx_path(from[i], rel[i]);
        _snwprintf(to[i], MAX_PATH * 2, L"%ls\\%ls\\%ls", fixture_root, into, path_leaf(from[i]));
        f[i] = (FastItem){ .from = from[i], .to = to[i], .end = FAST_DONE };
    }
    FastHost host = { h, &h->cancel, host_start, host_finish, host_progress, &h->stats };
    fastcopy_run(f, n, &host);
    CHECK(!h->back && !h->over);
}
#define NO_REFUSE .refuse = -1

TEST(lanes) {
    CHECK(fastcopy_lanes(0, 0) == FASTCOPY_THREADS && fastcopy_lanes(0, 1) == 4);
    CHECK(fastcopy_lanes(1, 0) == 1 && fastcopy_lanes(1, 1) == 1 && fastcopy_lanes(-1, 0) == 1 && fastcopy_lanes(0, -1) == 1);
}

/* Compares two trees. Returns the number of files, or -1 when something is different. */
static int same_tree(const wchar_t *a, const wchar_t *b) {
    wchar_t pat[MAX_PATH * 2], x[MAX_PATH * 2], y[MAX_PATH * 2];
    int files = 0, items = 0;
    WIN32_FIND_DATAW fd;
    _snwprintf(pat, MAX_PATH * 2, L"%ls\\*", b);                      /* nothing more in the target */
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    do items++; while (FindNextFileW(h, &fd));
    FindClose(h);
    _snwprintf(pat, MAX_PATH * 2, L"%ls\\*", a);
    h = FindFirstFileW(pat, &fd);
    do {
        items--;
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        _snwprintf(x, MAX_PATH * 2, L"%ls\\%ls", a, fd.cFileName);
        _snwprintf(y, MAX_PATH * 2, L"%ls\\%ls", b, fd.cFileName);
        int n = fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? same_tree(x, y) : same_bytes(x, y) ? 1 : -1;
        if (n < 0) { printf("  different: %ls\n", x); files = -1; break; }
        files += n;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return items ? -1 : files;
}

TEST(copies_a_tree) {
    wchar_t rel[MAX_PATH];
    uint32_t seed = 1;
    fx_dir(L"t");
    fx_dir(L"t\\out");
    fx_dir(L"t\\tree");
    fx_dir(L"t\\tree\\empty");
    fx_file(L"t\\tree\\nothing.txt", "");
    fx_file(L"t\\tree\\\x65E5\x672C\x8A9E.txt", "jp");
    fx_file(L"t\\tree\\\xD83D\xDE00.txt", "emoji");
    big_file(fx(L"t\\tree\\large 1.bin"), FASTCOPY_LARGE + 5, seed++);
    big_file(fx(L"t\\tree\\large 2.bin"), FASTCOPY_LARGE, seed++);
    for (int d = 0; d < 20; d++) {
        swprintf(rel, MAX_PATH, d % 3 ? L"t\\tree\\d%d" : L"t\\tree\\empty\\d%d", d);
        fx_dir(rel);
        size_t n = wcslen(rel);
        for (int i = 0; i < 15; i++) {
            swprintf(rel + n, MAX_PATH - n, L"\\%d.bin", i);
            big_file(fx(rel), i == 3 ? 3 * MB + 1 : 400u * (unsigned)i, seed++);
        }
    }
    fx_file(L"t\\one.txt", "one");
    const wchar_t *what[] = { L"t\\one.txt", L"t\\tree" };
    FastItem f[2];
    Host h = { NO_REFUSE };
    go(&h, f, what, 2, L"t\\out");
    CHECK(f[0].end == FAST_DONE && f[1].end == FAST_DONE && !f[0].missing && !f[1].missing);
    CHECK(h.starts == 2 && h.finishes == 2 && h.last == h.total && h.total > 2 * FASTCOPY_LARGE);
    CHECK(has(fx(L"t\\out\\one.txt"), "one") && same_tree(fx(L"t\\tree"), fx(L"t\\out\\tree")) == 305);
    FastFigures s;
    fastcopy_stats(&h.stats, &s);
    CHECK(h.most_large == 1);
    CHECK(s.counted && s.files == 306 && s.files_total == 306 && s.bytes == s.bytes_total && s.bytes > 2 * FASTCOPY_LARGE && !s.failed);
    for (int i = 0; i < FASTCOPY_LANES; i++) CHECK(!s.now[i].busy);
}

TEST(leaves_what_it_cannot_do) {
    fx_dir(L"v");
    fx_dir(L"v\\out");
    fx_dir(L"v\\real");
    fx_dir(L"v\\links");
    fx_dir(L"v\\links\\deep");
    fx_file(L"v\\links\\a.txt", "a");
    wchar_t cmd[MAX_PATH * 5];
    _snwprintf(cmd, countof(cmd), L"cmd /c mklink /J \"%ls\" \"%ls\" >nul", fx(L"v\\links\\deep\\junction"), fx(L"v\\real"));
    CHECK(_wsystem(cmd) == 0);
    fx_file(L"v\\page.htm", "<p>");
    fx_file(L"v\\cloud.txt", "cloud");
    CHECK(SetFileAttributesW(fx(L"v\\cloud.txt"), FILE_ATTRIBUTE_OFFLINE));
    fx_file(L"v\\taken.txt", "new");
    fx_file(L"v\\out\\taken.txt", "old");
    fx_file(L"v\\refused.txt", "no");
    fx_file(L"v\\good.txt", "good");
    const wchar_t *what[] = { L"v\\links", L"v\\page.htm", L"v\\cloud.txt", L"v\\taken.txt", L"v\\not here.txt", L"v\\refused.txt", L"v\\good.txt" };
    FastItem f[7];
    Host h = { .refuse = 5 };
    go(&h, f, what, 7, L"v\\out");
    for (int i = 0; i < 6; i++) CHECK(f[i].end == FAST_LEFT && !f[i].missing);
    CHECK(f[6].end == FAST_DONE && h.finishes == 1 && has(fx(L"v\\out\\good.txt"), "good") && has(fx(L"v\\out\\taken.txt"), "old"));
    CHECK(!there(fx(L"v\\out\\links")) && !there(fx(L"v\\out\\page.htm")) && !there(fx(L"v\\out\\cloud.txt")) && !there(fx(L"v\\out\\refused.txt")));
    RemoveDirectoryW(fx(L"v\\links\\deep\\junction"));            /* the clean-up of the fixture must not go through it */
}

TEST(a_name_that_appears) {
    fx_dir(L"p");
    fx_dir(L"p\\out");
    fx_dir(L"p\\folder");
    fx_file(L"p\\folder\\in.txt", "in");
    fx_file(L"p\\a.txt", "mine");
    const wchar_t *file[] = { L"p\\a.txt" }, *folder[] = { L"p\\folder" };
    FastItem f[1];
    Host h = { NO_REFUSE, .appears = fx(L"p\\out\\a.txt") };
    go(&h, f, file, 1, L"p\\out");
    CHECK(f[0].end == FAST_LEFT && has(fx(L"p\\out\\a.txt"), "other") && h.finishes == 0);
    h = (Host){ NO_REFUSE, .appears = fx(L"p\\out\\folder") };
    go(&h, f, folder, 1, L"p\\out");
    CHECK(f[0].end == FAST_LEFT && has(fx(L"p\\out\\folder"), "other") && h.finishes == 0);
}

/* Two items with one name, from two folders. The first one gets the name, and the second one is for the shell. */
TEST(two_items_with_one_name) {
    fx_dir(L"tw");
    fx_dir(L"tw\\a");
    fx_dir(L"tw\\b");
    fx_dir(L"tw\\out");
    fx_file(L"tw\\a\\x.txt", "first");
    fx_file(L"tw\\b\\X.txt", "second");
    fx_file(L"tw\\b\\y.txt", "y");
    const wchar_t *what[] = { L"tw\\a\\x.txt", L"tw\\b\\X.txt", L"tw\\b\\y.txt" };
    FastItem f[3];
    Host h = { NO_REFUSE, .first_waits = true };
    go(&h, f, what, 3, L"tw\\out");
    CHECK(f[0].end == FAST_DONE && f[1].end == FAST_LEFT && f[2].end == FAST_DONE);
    CHECK(has(fx(L"tw\\out\\x.txt"), "first") && has(fx(L"tw\\out\\y.txt"), "y"));
}

static FastFile named(const wchar_t *name) {
    FastFile f = { .busy = name != NULL, .size = 9 };
    if (name) wcscpy(f.name, name);
    return f;
}

/* The rows of the window: a file keeps its row, and a new one takes the first free row. */
TEST(rows_of_the_files) {
    FastFile rows[FASTCOPY_LANES] = { 0 };
    FastFile a[] = { named(L"1"), named(L"2"), named(L"3"), named(L"4") };
    fastcopy_rows(rows, a);
    CHECK(!wcscmp(rows[0].name, L"1") && !wcscmp(rows[3].name, L"4"));
    FastFile b[] = { named(NULL), named(L"5"), named(L"3"), named(L"4") };
    b[2].done = 7;
    fastcopy_rows(rows, b);
    CHECK(!wcscmp(rows[0].name, L"5") && !rows[1].busy && !wcscmp(rows[2].name, L"3") && rows[2].done == 7 && !wcscmp(rows[3].name, L"4"));
    FastFile c[] = { named(NULL), named(NULL), named(NULL), named(L"large") };
    fastcopy_rows(rows, c);
    CHECK(rows[0].busy && !wcscmp(rows[0].name, L"large") && !rows[1].busy && !rows[2].busy && !rows[3].busy);
}

TEST(a_locked_file_inside) {
    fx_dir(L"h");
    fx_dir(L"h\\out");
    fx_dir(L"h\\f");
    fx_dir(L"h\\f\\deep");
    fx_file(L"h\\f\\1.txt", "1");
    fx_file(L"h\\f\\deep\\2.txt", "22");
    fx_file(L"h\\f\\deep\\3.txt", "3");
    HANDLE lock = CreateFileW(fx(L"h\\f\\deep\\2.txt"), GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(lock != INVALID_HANDLE_VALUE);
    const wchar_t *what[] = { L"h\\f" };
    FastItem f[1];
    Host h = { NO_REFUSE };
    go(&h, f, what, 1, L"h\\out");
    CHECK(f[0].end == FAST_DONE && f[0].missing == 1 && f[0].miss_error == ERROR_SHARING_VIOLATION);
    CHECK(f[0].miss_path && !wcscmp(f[0].miss_path, fx(L"h\\f\\deep\\2.txt")));
    CHECK(has(fx(L"h\\out\\f\\1.txt"), "1") && has(fx(L"h\\out\\f\\deep\\3.txt"), "3") && !there(fx(L"h\\out\\f\\deep\\2.txt")));
    FastFigures s;
    fastcopy_stats(&h.stats, &s);
    CHECK(s.files == 2 && s.files_total == 2 && s.bytes == 2 && s.bytes_total == 2 && s.failed == 1 && !wcscmp(s.failed_name, L"2.txt"));
    free(f[0].miss_path);
    CloseHandle(lock);
}

TEST(a_quick_stop) {
    wchar_t rel[MAX_PATH];
    fx_dir(L"q");
    fx_dir(L"q\\out");
    fx_dir(L"q\\many");
    for (int i = 0; i < 5000; i++) { swprintf(rel, MAX_PATH, L"q\\many\\%d.txt", i); fx_file(rel, "twelve bytes"); }
    const wchar_t *what[] = { L"q\\many" };
    FastItem f[1];
    Host h = { NO_REFUSE, .stop_at_first = true };
    ULONGLONG t = GetTickCount64();
    go(&h, f, what, 1, L"q\\out");
    CHECK(GetTickCount64() - t < 1000 && f[0].end == FAST_STOPPED && !f[0].missing && h.finishes == 0);
    int made = 0;
    for (int i = 0; i < 5000; i++) {
        swprintf(rel, MAX_PATH, L"q\\out\\many\\%d.txt", i);
        if (there(fx(rel))) { made++; CHECK(has(fx(rel), "twelve bytes")); }
    }
    CHECK(made < 100);
    h = (Host){ NO_REFUSE, .cancel = 1 };                             /* a stop before the start */
    RemoveDirectoryW(fx(L"q\\out\\many"));
    const wchar_t *one[] = { L"q\\many\\1.txt" };
    go(&h, f, one, 1, L"q\\out");
    CHECK(f[0].end == FAST_LEFT && !there(fx(L"q\\out\\1.txt")) && h.starts == 0);
}

int main(void) {
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc == 5 && !wcscmp(argv[1], L"--killed")) {
        int64_t left = _wtoi(argv[4]);
        plat_copy_file(argv[2], argv[3], end_here, &left);
        return 1;
    }
    if (argv && argc == 3 && !wcscmp(argv[1], L"--notes")) notes_child(argv[2]);
    LocalFree(argv);
    fx_begin(L"fastcopy");
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    RUN(keeps_what_the_shell_keeps);
    RUN(never_replaces);
    RUN(a_stop_leaves_no_file);
    RUN(a_killed_copy_leaves_no_file);
    RUN(notes_remove_only_blank_files);
    RUN(long_paths);
    RUN(knows_the_drives);
    RUN(lanes);
    RUN(copies_a_tree);
    RUN(leaves_what_it_cannot_do);
    RUN(a_name_that_appears);
    RUN(two_items_with_one_name);
    RUN(rows_of_the_files);
    RUN(a_locked_file_inside);
    RUN(a_quick_stop);
    CoUninitialize();
    fx_end();
    return TEST_EXIT();
}
