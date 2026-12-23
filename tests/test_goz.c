/* The goz client against a fake goz on a private pipe: the Hello handshake, the query sent, results filtered to
 * the root and the query (goz returns a superset), hidden folders left out, 100-row first pages, cancelling by
 * closing the pipe, falling back to the walk when goz refuses, the pooled connection, and WTF-8 paths. The fake
 * serves real fixture paths, so the hidden-folder checks read the disk. */
#include "test.h"
#include "goz.h"
#include "fs.h"
#include "query.h"

#include <aclapi.h>
#include <stdlib.h>

/* ---- the fake goz ---------------------------------------------------------------------------------------- */

enum { SERVE, STALL, REFUSE, REFUSE_ONE, NO_MATCH, UNKNOWN };
/* REFUSE_ONE: refuses only a scope with "walked" in it. NO_MATCH: nothing for a text, all items for no text.
 * UNKNOWN: nothing at all, as goz answers for a drive that it does not index. */

static wchar_t pipe_name[128];
static volatile LONG mode = SERVE;
static char items[400][600];            /* UTF-8 paths it returns for every query */
static int item_count;
static volatile LONG queries, connections, closed_while_stalled;
static uint32_t seen_offset[8], seen_limit[8];
static char seen_text[512], seen_scope[600];

static bool rd(HANDLE h, void *p, DWORD n) {
    DWORD got;
    while (n) {
        if (!ReadFile(h, p, n, &got, NULL) || !got) return false;
        p = (char *)p + got;
        n -= got;
    }
    return true;
}

static bool wr(HANDLE h, const void *p, DWORD n) {
    DWORD put;
    return WriteFile(h, p, n, &put, NULL) && put == n;
}

static bool frame(HANDLE h, const void *p, uint32_t n) { return wr(h, &n, 4) && wr(h, p, n); }

static bool json_reply(HANDLE h, const char *json) {
    size_t n = strlen(json);
    char *b = malloc(n + 1);
    b[0] = 0;
    memcpy(b + 1, json, n);
    bool ok = frame(h, b, (uint32_t)n + 1);
    free(b);
    return ok;
}

static void str_field(const char *json, const char *key, char *out, int cap) {
    out[0] = 0;
    const char *p = strstr(json, key);
    if (!p || !(p = strchr(p + strlen(key), '"'))) return;
    int n = 0;
    for (p++; *p && *p != '"' && n < cap - 1; p++) {
        if (*p == '\\' && p[1]) p++;
        out[n++] = *p;
    }
    out[n] = 0;
}

static uint32_t num_field(const char *json, const char *key) {
    const char *p = strstr(json, key);
    return p ? (uint32_t)strtoul(p + strlen(key), NULL, 10) : 0;
}

/* Pages of three rows, so `more` gets used. */
static bool results(HANDLE h, uint32_t offset, uint32_t limit) {
    int have = mode == UNKNOWN || (mode == NO_MATCH && seen_text[0]) ? 0 : item_count;
    int from = (int)offset, to = limit ? (int)(offset + limit) : have;
    if (to > have) to = have;
    if (from > to) from = to;
    do {
        int end = from + 3 < to ? from + 3 : to;
        static uint8_t b[65536];
        int n = 0;
        uint64_t total = (uint64_t)have, gen = 0;
        uint8_t flags = end < to ? 1 : 0;
        uint32_t count = (uint32_t)(end - from);
        b[n++] = 1;
        memcpy(b + n, &total, 8); n += 8;
        memcpy(b + n, &gen, 8); n += 8;
        b[n++] = flags;
        memcpy(b + n, &count, 4); n += 4;
        for (int i = from; i < end; i++) {
            uint32_t len = (uint32_t)strlen(items[i]);
            memcpy(b + n, &len, 4); n += 4;
            memcpy(b + n, items[i], len); n += (int)len;
            bool dir = len && items[i][len - 1] == '/';
            b[n++] = (uint8_t)((dir ? 1 : 0) | 0x02 | 0x04 | 0x20);
            uint64_t size = 10, mtime = 133000000000000000ull;
            uint32_t attrib = dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
            memcpy(b + n, &size, 8); n += 8;
            memcpy(b + n, &mtime, 8); n += 8;
            memcpy(b + n, &attrib, 4); n += 4;
        }
        if (!frame(h, b, (uint32_t)n)) return false;
        from = end;
    } while (from < to);
    return true;
}

static DWORD WINAPI serve(void *arg) {
    HANDLE h = arg;
    InterlockedIncrement(&connections);
    static char req[1 << 16];
    for (;;) {
        uint32_t n;
        if (!rd(h, &n, 4) || n >= sizeof req || !rd(h, req, n)) break;
        req[n] = 0;
        if (strstr(req, "\"Hello\"")) {
            json_reply(h, "{\"t\":\"Hello\",\"proto\":1,\"server\":\"fake goz\",\"ready\":true,"
                          "\"features\":[\"watch\",\"columns\"]}");
            continue;
        }
        LONG q = InterlockedIncrement(&queries) - 1;
        if (q < 8) { seen_offset[q] = num_field(req, "\"offset\":"); seen_limit[q] = num_field(req, "\"limit\":"); }
        str_field(req, "\"query\":", seen_text, sizeof seen_text);
        str_field(req, "\"scope\":", seen_scope, sizeof seen_scope);
        if (mode == REFUSE || (mode == REFUSE_ONE && strstr(seen_scope, "walked"))) { json_reply(h, "{\"t\":\"Error\",\"code\":\"BadQuery\",\"message\":\"no\"}"); continue; }
        if (mode == STALL) {   /* never answers: the client must give up by closing the pipe */
            char c;
            if (!rd(h, &c, 1)) InterlockedIncrement(&closed_while_stalled);
            break;
        }
        if (!results(h, num_field(req, "\"offset\":"), strstr(req, "\"limit\":null") ? 0 : num_field(req, "\"limit\":")))
            break;
    }
    DisconnectNamedPipe(h);
    CloseHandle(h);
    return 0;
}

static DWORD WINAPI listen_loop(void *arg) {
    (void)arg;
    for (;;) {
        HANDLE h = CreateNamedPipeW(pipe_name, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_WAIT, PIPE_UNLIMITED_INSTANCES,
                                    1 << 16, 1 << 16, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) return 1;
        if (ConnectNamedPipe(h, NULL) || GetLastError() == ERROR_PIPE_CONNECTED) {
            HANDLE t = CreateThread(NULL, 0, serve, h, 0, NULL);
            if (t) CloseHandle(t);
        } else {
            CloseHandle(h);
        }
    }
}

/* ---- helpers ----------------------------------------------------------------------------------------------- */

static void serve_path(const wchar_t *rel) {   /* a fixture path goz will return */
    wchar_t p[MAX_PATH * 2];
    if (rel[0] == L'!') wcscpy(p, rel + 1);   /* "!" + an absolute path outside the fixture */
    else fx_path(p, rel);
    WideCharToMultiByte(CP_UTF8, 0, p, -1, items[item_count++], 600, NULL, NULL);
}

static FsListing *search(const char *text, bool hidden) {
    char err[200];
    Query *q = query_parse(text, 0, err, sizeof err);
    FsOptions o = { .hidden = hidden, .sort = FS_SORT_NAME };
    return fs_search_indexed(fixture_root, q, &o);
}

static FsSnap wait_done(FsListing *l) {
    FsSnap s = { 0 };
    for (int i = 0; i < 1000; i++) {
        s = fs_snap(l);
        if (s.status != FS_LOADING) break;
        Sleep(5);
    }
    return s;
}

static bool has_name(FsListing *l, const FsSnap *s, const char *name, const char *dir) {
    for (int i = 0; i < s->count; i++) {
        const FsEntry *e = fs_at(l, s, i);
        if (!strcmp(e->name, name) && (!dir || !strcmp(e->dir, dir))) return true;
    }
    return false;
}

/* ---- tests ------------------------------------------------------------------------------------------------- */

TEST(hello) {
    GozHello h;
    uint32_t err = 1;
    GozConn *c = goz_open(&h, &err);
    CHECK(c != NULL);
    CHECK(err == 0);
    CHECK(h.ready);
    CHECK(h.columns);
    CHECK(!strcmp(h.server, "fake goz"));
    goz_close(c);
}

TEST(translation) {
    char err[200], out[512];
    Query *q = query_parse("report -draft ext:txt;md size:>1mb folder: \"two words\" src\\ui *.c regex:^a", 0, err,
                           sizeof err);
    CHECK(q != NULL);
    CHECK(query_goz_text(q, out, sizeof out));
    CHECK(!strcmp(out, "\"report\" ext:txt;md folder: \"two words\" \"src\\ui\" \"*.c\""));
    query_free(q);
}

TEST(filtered_to_root_and_query) {
    InterlockedExchange(&mode, SERVE);
    item_count = 0;
    fx_dir(L"sub");
    fx_dir(L"secret");
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"secret");
    SetFileAttributesW(p, FILE_ATTRIBUTE_HIDDEN);
    fx_file(L"report.txt", "x");
    fx_file(L"draft report.txt", "x");
    fx_file(L"notes.txt", "x");
    fx_file(L"sub\\report2.txt", "x");
    fx_file(L"secret\\report3.txt", "x");
    serve_path(L"report.txt");
    serve_path(L"draft report.txt");
    serve_path(L"notes.txt");   /* goz's superset: the query must still decide */
    serve_path(L"sub\\report2.txt");
    serve_path(L"secret\\report3.txt");
    serve_path(L"stale report.txt");
    serve_path(L"sub\\..\\report.txt");
    serve_path(L"!C:\\Elsewhere\\report.txt");   /* outside the root */
    LONG before = queries;
    FsListing *l = search("report -draft", false);
    FsSnap s = wait_done(l);
    CHECK(s.status == FS_READY);
    CHECK(s.count == 2);
    CHECK(has_name(l, &s, "report.txt", ""));
    CHECK(has_name(l, &s, "report2.txt", "sub"));
    CHECK(!has_name(l, &s, "report3.txt", NULL));
    CHECK(fs_search_progress(l).indexed);
    CHECK(queries - before == 1);   /* fewer than 100: one query */
    CHECK(!strcmp(seen_text, "\"report\""));
    char root[MAX_PATH * 3];
    WideCharToMultiByte(CP_UTF8, 0, fixture_root, -1, root, sizeof root, NULL, NULL);
    CHECK(!strcmp(seen_scope, root));
    fs_release(l);

    l = search("report", true);   /* hidden items shown: the hidden folder's match too */
    s = wait_done(l);
    CHECK(s.count == 4);
    CHECK(has_name(l, &s, "report3.txt", "secret"));
    fs_release(l);
}

TEST(denied_directory_does_not_publish_indexed_names) {
    InterlockedExchange(&mode, SERVE);
    item_count = 0;
    fx_dir(L"denied");
    fx_file(L"denied\\restricted.txt", "x");
    serve_path(L"denied\\restricted.txt");
    wchar_t path[MAX_PATH * 2];
    fx_path(path, L"denied");

    PACL original = NULL, restricted = NULL;
    PSECURITY_DESCRIPTOR descriptor = NULL;
    DWORD error = GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL,
                                        &original, NULL, &descriptor);
    CHECK(!error);
    if (error) return;
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD bytes = sizeof sid;
    bool have_sid = CreateWellKnownSid(WinWorldSid, NULL, sid, &bytes) != FALSE;
    CHECK(have_sid);
    if (have_sid) {
        EXPLICIT_ACCESSW entry = { 0 };
        entry.grfAccessPermissions = FILE_LIST_DIRECTORY;
        entry.grfAccessMode = DENY_ACCESS;
        BuildTrusteeWithSidW(&entry.Trustee, sid);
        error = SetEntriesInAclW(1, &entry, original, &restricted);
        CHECK(!error);
        if (!error) {
            error = SetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, restricted, NULL);
            CHECK(!error);
            if (!error) {
                FsListing *l = search("restricted", true);
                FsSnap s = wait_done(l);
                FsSearchProgress p = fs_search_progress(l);
                CHECK(s.status == FS_READY && s.count == 0);
                CHECK(p.indexed && p.skipped == 1);
                fs_release(l);
                CHECK(SetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, original, NULL) == ERROR_SUCCESS);
            }
        }
    }
    LocalFree(restricted);
    LocalFree(descriptor);
}

TEST(pages_of_100) {
    InterlockedExchange(&mode, SERVE);
    item_count = 0;
    fx_dir(L"many");
    for (int i = 0; i < 150; i++) {
        wchar_t rel[64];
        _snwprintf(rel, 64, L"many\\f%03d.txt", i);
        fx_file(rel, "x");
        serve_path(rel);
    }
    LONG before = queries;
    FsListing *l = search("f", false);
    FsSnap s = wait_done(l);
    CHECK(s.count == 150);
    CHECK(queries - before == 2);
    CHECK(seen_offset[before] == 0 && seen_limit[before] == 100);
    CHECK(seen_offset[before + 1] == 100 && seen_limit[before + 1] == 0);
    fs_release(l);
}

TEST(pooled_connection) {
    InterlockedExchange(&mode, SERVE);
    LONG before = connections;
    for (int i = 0; i < 3; i++) {
        FsListing *l = search("f001", false);
        FsSnap s = wait_done(l);
        CHECK(s.count == 1);
        fs_release(l);
    }
    CHECK(connections - before <= 1);   /* the finished connection served the next searches */
}

TEST(cancel_closes_the_pipe) {
    InterlockedExchange(&mode, STALL);
    LONG before = closed_while_stalled;
    FsListing *l = search("report", false);
    Sleep(150);
    CHECK(fs_snap(l).status == FS_LOADING);
    DWORD t0 = GetTickCount();
    fs_release(l);
    while (closed_while_stalled == before && GetTickCount() - t0 < 2000) Sleep(5);
    CHECK(closed_while_stalled == before + 1);
    CHECK(GetTickCount() - t0 < 1000);
}

TEST(falls_back_to_walking) {
    InterlockedExchange(&mode, REFUSE);
    FsListing *l = search("report2", false);
    FsSnap s = wait_done(l);
    CHECK(s.status == FS_READY);
    CHECK(has_name(l, &s, "report2.txt", "sub"));
    CHECK(!fs_search_progress(l).indexed);
    fs_release(l);
    InterlockedExchange(&mode, SERVE);
}

/* goz says "no matches, complete" for a drive that it does not index (FAT32, exFAT). That is not an answer. */
TEST(walks_what_goz_does_not_index) {
    fx_file(L"lonely.txt", "x");
    item_count = 0;
    serve_path(L"report.txt");
    InterlockedExchange(&mode, UNKNOWN);
    FsListing *l = search("lonely", false);
    FsSnap s = wait_done(l);
    CHECK(s.status == FS_READY && s.count == 1);
    CHECK(!fs_search_progress(l).indexed);
    fs_release(l);

    InterlockedExchange(&mode, NO_MATCH);   /* a folder that goz knows: its "no matches" stands, without a walk */
    l = search("lonely", false);
    s = wait_done(l);
    CHECK(s.status == FS_READY && s.count == 0);
    CHECK(fs_search_progress(l).indexed);
    fs_release(l);
    InterlockedExchange(&mode, SERVE);
}

/* A search of several drives (This PC): goz answers for each one, and a drive that it refuses is walked alone. */
static FsListing *search_two(const wchar_t *const *roots, const char *text) {
    char err[200];
    Query *q = query_parse(text, 0, err, sizeof err);
    FsOptions o = { .sort = FS_SORT_NAME, .goz = true };
    return fs_search_roots(roots, 2, q, &o);
}

TEST(several_roots) {
    fx_dir(L"indexed");
    fx_dir(L"walked");
    fx_dir(L"walked\\in");
    fx_file(L"indexed\\plan.txt", "x");
    fx_file(L"indexed\\plan unlisted.txt", "x");   /* goz does not return it: it shows which root was walked */
    fx_file(L"walked\\plan.txt", "x");
    fx_file(L"walked\\in\\plan deep.txt", "x");
    item_count = 0;
    serve_path(L"indexed\\plan.txt");
    serve_path(L"walked\\plan.txt");
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2], in[MAX_PATH * 2];
    char a8[MAX_PATH * 3], b8[MAX_PATH * 3], in8[MAX_PATH * 3];
    fx_path(a, L"indexed");
    fx_path(b, L"walked");
    fx_path(in, L"walked\\in");
    WideCharToMultiByte(CP_UTF8, 0, a, -1, a8, sizeof a8, NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, b, -1, b8, sizeof b8, NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, in, -1, in8, sizeof in8, NULL, NULL);
    const wchar_t *roots[] = { b, a };   /* the refused root first: the next one must still get its answer */

    InterlockedExchange(&mode, SERVE);
    FsListing *l = search_two(roots, "plan");
    FsSnap s = wait_done(l);
    CHECK(s.status == FS_READY);
    CHECK(s.count == 2);
    CHECK(has_name(l, &s, "plan.txt", a8));
    CHECK(has_name(l, &s, "plan.txt", b8));
    CHECK(fs_search_progress(l).indexed);
    fs_release(l);

    InterlockedExchange(&mode, REFUSE_ONE);
    l = search_two(roots, "plan");
    s = wait_done(l);
    CHECK(s.status == FS_READY);
    CHECK(s.count == 3);
    CHECK(has_name(l, &s, "plan.txt", a8));
    CHECK(has_name(l, &s, "plan.txt", b8));
    CHECK(has_name(l, &s, "plan deep.txt", in8));
    CHECK(!has_name(l, &s, "plan unlisted.txt", NULL));
    CHECK(!fs_search_progress(l).indexed);   /* a part came from the walk */
    fs_release(l);

    InterlockedExchange(&mode, REFUSE);
    l = search_two(roots, "plan");
    s = wait_done(l);
    CHECK(s.count == 4);
    CHECK(!fs_search_progress(l).indexed);
    fs_release(l);
    InterlockedExchange(&mode, SERVE);
}

/* The first page of each root comes before the rest of any root, and no row comes twice. */
TEST(several_roots_pages) {
    fx_dir(L"many");
    fx_dir(L"few");
    item_count = 0;
    for (int i = 0; i < 150; i++) {
        wchar_t rel[64];
        _snwprintf(rel, 64, L"many\\page%03d.txt", i);
        fx_file(rel, "x");
        serve_path(rel);
    }
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_path(a, L"many");
    fx_path(b, L"few");
    const wchar_t *roots[] = { a, b };
    InterlockedExchange(&queries, 0);
    FsListing *l = search_two(roots, "page");
    FsSnap s = wait_done(l);
    CHECK(s.count == 150);
    CHECK(queries == 4);
    CHECK(seen_offset[0] == 0 && seen_offset[1] == 0 && seen_offset[2] == 100 && seen_offset[3] == 100);
    fs_release(l);
}

TEST(wtf8_paths) {
    wchar_t out[16];
    const char *lone = "a\xED\xA0\x80" "b";   /* an unpaired high surrogate */
    CHECK(goz_path(lone, 5, out, 16) == 3);
    CHECK(out[0] == L'a' && out[1] == 0xD800 && out[2] == L'b');
    const char *emoji = "\xF0\x9F\x98\x80";
    CHECK(goz_path(emoji, 4, out, 16) == 2);
    CHECK(out[0] == 0xD83D && out[1] == 0xDE00);
    const char *bad = "\xC3";
    CHECK(goz_path(bad, 1, out, 16) == -1);
}

int main(void) {
    fx_begin(L"goz");
    _snwprintf(pipe_name, 128, L"\\\\.\\pipe\\conqueror-goz-test-%lu", GetCurrentProcessId());
    goz_set_pipe(pipe_name);
    HANDLE t = CreateThread(NULL, 0, listen_loop, NULL, 0, NULL);
    Sleep(50);
    RUN(hello);
    RUN(translation);
    RUN(filtered_to_root_and_query);
    RUN(pages_of_100);
    RUN(pooled_connection);
    RUN(cancel_closes_the_pipe);
    RUN(falls_back_to_walking);
    RUN(denied_directory_does_not_publish_indexed_names);
    RUN(walks_what_goz_does_not_index);
    RUN(several_roots);
    RUN(several_roots_pages);
    RUN(wtf8_paths);
    (void)t;
    fx_end();
    return TEST_EXIT();
}
