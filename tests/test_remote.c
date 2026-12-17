/* The remote client (remote.c) against the real ConquerorRemote.exe, with test:// locations in a fixture folder:
 * the start and HELLO, listings with Unicode names, stat, reads (whole, from an offset, many chunks, cancelled),
 * uploads (one chunk, many chunks, a resume), New folder, rename, recursive delete, paths that try to leave the
 * location, bad addresses, calls from many threads, Credential Manager, and a restart after the process is killed.
 *
 * argv[1]: the path of ConquerorRemote.exe. */
#include "test.h"
#include "remote.h"
#include "rpath.h"
#include "plat.h"

#include <stdlib.h>

static uint32_t loc;

static void open_test(void) {
    RemoteOpened o;
    RemoteError e;
    int rc = remote_open("test://", &o, &e);
    CHECK(rc == REMOTE_OK);
    if (rc != REMOTE_OK) printf("  open: %d %s\n", rc, e.message);
    loc = o.loc;
    CHECK(o.caps & REMOTE_CAP_WRITE);
    CHECK(strcmp(o.home, "/") == 0);
}

static const RemoteEntry *find(const RemoteListing *l, const char *name) {
    for (int i = 0; i < l->count; i++)
        if (strcmp(l->items[i].name, name) == 0) return &l->items[i];
    return NULL;
}

TEST(listing) {
    open_test();
    RemoteListing l;
    RemoteError e;
    CHECK(remote_list(loc, "/", &l, &e) == REMOTE_OK);
    CHECK(l.count == 3);
    CHECK(!l.offline);
    const RemoteEntry *a = find(&l, "a.txt"), *d = find(&l, "dir"), *u = find(&l, "\xc3\xa4 \xe6\x97\xa5.txt");
    CHECK(a && a->kind == REMOTE_FILE && a->size == 5 && a->mtime_ms > 1600000000000LL);
    CHECK(d && d->kind == REMOTE_DIR);
    CHECK(u && u->size == 3);
    remote_listing_free(&l);

    CHECK(remote_list(loc, "/dir", &l, &e) == REMOTE_OK);
    CHECK(l.count == 1 && find(&l, "inner.txt"));
    remote_listing_free(&l);

    CHECK(remote_list(loc, "/missing", &l, &e) == REMOTE_E_NOT_FOUND);
    CHECK(e.code == REMOTE_E_NOT_FOUND && e.message[0]);

    RemoteEntry st;
    char name[256];
    CHECK(remote_stat(loc, "/a.txt", &st, name, sizeof name, &e) == REMOTE_OK);
    CHECK(st.size == 5 && strcmp(name, "a.txt") == 0);
}

/* A big listing comes in pages of 2000 entries. */
TEST(big_listing) {
    fx_dir(L"many");
    for (int i = 0; i < 4500; i++) {
        wchar_t rel[64];
        swprintf(rel, 64, L"many\\f%05d", i);
        fx_file(rel, NULL);
    }
    RemoteListing l;
    CHECK(remote_list(loc, "/many", &l, NULL) == REMOTE_OK);
    CHECK(l.count == 4500);
    CHECK(l.count == 4500 && strcmp(l.items[4499].name, "f04499") == 0);
    remote_listing_free(&l);
}

typedef struct Sink {
    char *data;
    size_t n, cap;
    int calls, stop_after;
} Sink;

static bool sink(const void *data, uint32_t n, uint64_t offset, void *user) {
    (void)offset;
    Sink *s = user;
    if (s->n + n > s->cap) {
        s->cap = (s->n + n) * 2;
        s->data = realloc(s->data, s->cap);
    }
    memcpy(s->data + s->n, data, n);
    s->n += n;
    s->calls++;
    return !s->stop_after || s->calls < s->stop_after;
}

TEST(reading) {
    Sink s = { 0 };
    RemoteError e;
    CHECK(remote_read(loc, "/a.txt", 0, UINT64_MAX, sink, &s, &e) == REMOTE_OK);
    CHECK(s.n == 5 && memcmp(s.data, "hello", 5) == 0);
    s.n = 0;
    CHECK(remote_read(loc, "/a.txt", 2, UINT64_MAX, sink, &s, &e) == REMOTE_OK);
    CHECK(s.n == 3 && memcmp(s.data, "llo", 3) == 0);
    s.n = 0;
    CHECK(remote_read(loc, "/a.txt", 1, 2, sink, &s, &e) == REMOTE_OK);
    CHECK(s.n == 2 && memcmp(s.data, "el", 2) == 0);

    /* 3.5 MiB: four chunks, in order, with the right bytes */
    size_t big = 3 * 1024 * 1024 + 512 * 1024;
    char *src = malloc(big);
    for (size_t i = 0; i < big; i++) src[i] = (char)(i * 7 + (i >> 12));
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"big.bin");
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w;
    WriteFile(h, src, (DWORD)big, &w, NULL);
    CloseHandle(h);
    s.n = 0;
    s.calls = 0;
    CHECK(remote_read(loc, "/big.bin", 0, UINT64_MAX, sink, &s, &e) == REMOTE_OK);
    CHECK(s.n == big && memcmp(s.data, src, big) == 0);
    CHECK(s.calls == 4);

    /* the sink stops after the first chunk: the read is cancelled, and the next call works */
    s.n = 0;
    s.calls = 0;
    s.stop_after = 1;
    CHECK(remote_read(loc, "/big.bin", 0, UINT64_MAX, sink, &s, &e) == REMOTE_E_CANCELLED);
    s.stop_after = 0;
    RemoteEntry st;
    char name[64];
    CHECK(remote_stat(loc, "/big.bin", &st, name, sizeof name, &e) == REMOTE_OK && st.size == big);
    free(src);
    free(s.data);
}

static bool file_is(const wchar_t *rel, const char *data, size_t n) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    char *buf = malloc(n + 1);
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf, (DWORD)n + 1, &got, NULL);
    CloseHandle(h);
    bool same = ok && got == n && memcmp(buf, data, n) == 0;
    free(buf);
    return same;
}

TEST(writing) {
    RemoteError e;
    uint64_t size = 0;
    CHECK(remote_write(loc, "/new.txt", 0, REMOTE_W_BEGIN | REMOTE_W_END, "abc", 3, &size, &e) == REMOTE_OK);
    CHECK(size == 3 && file_is(L"new.txt", "abc", 3));

    /* three chunks, and a resend from a wrong offset gets the size to resume from */
    char chunk[1000];
    memset(chunk, 'x', sizeof chunk);
    CHECK(remote_write(loc, "/up.bin", 0, REMOTE_W_BEGIN, chunk, 1000, &size, &e) == REMOTE_OK && size == 1000);
    CHECK(remote_write(loc, "/up.bin", 5000, 0, chunk, 1000, &size, &e) == REMOTE_OK && size == 1000);
    CHECK(remote_write(loc, "/up.bin", 1000, 0, chunk, 1000, &size, &e) == REMOTE_OK && size == 2000);
    CHECK(!file_is(L"up.bin", chunk, 2000));   /* nothing at the place until the last chunk */
    CHECK(remote_write(loc, "/up.bin", 2000, REMOTE_W_END, chunk, 500, &size, &e) == REMOTE_OK && size == 2500);
    char all[2500];
    memset(all, 'x', sizeof all);
    CHECK(file_is(L"up.bin", all, 2500));

    /* an upload replaces the file that is there */
    CHECK(remote_write(loc, "/new.txt", 0, REMOTE_W_BEGIN | REMOTE_W_END, "z", 1, &size, &e) == REMOTE_OK);
    CHECK(file_is(L"new.txt", "z", 1));
    /* a chunk without a begun upload */
    CHECK(remote_write(loc, "/nothing.txt", 0, 0, "q", 1, &size, &e) == REMOTE_E_PROTOCOL);
}

TEST(changes) {
    RemoteError e;
    CHECK(remote_mkdir(loc, "/made", &e) == REMOTE_OK);
    CHECK(remote_mkdir(loc, "/made", &e) == REMOTE_E_EXISTS);
    CHECK(remote_rename(loc, "/new.txt", "/made/moved.txt", &e) == REMOTE_OK);
    CHECK(file_is(L"made\\moved.txt", "z", 1));
    CHECK(remote_rename(loc, "/a.txt", "/made/moved.txt", &e) == REMOTE_E_EXISTS);
    CHECK(file_is(L"a.txt", "hello", 5));
    CHECK(remote_delete(loc, "/made", false, &e) != REMOTE_OK);   /* not empty */
    CHECK(remote_delete(loc, "/made", true, &e) == REMOTE_OK);
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"made");
    CHECK(GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES);
    CHECK(remote_delete(loc, "/up.bin", false, &e) == REMOTE_OK);
}

TEST(escapes) {
    RemoteListing l;
    RemoteError e;
    /* the process refuses paths that are not in the "/a/b" form, so nothing leaves the location's root */
    CHECK(remote_list(loc, "/..", &l, &e) == REMOTE_E_PROTOCOL);
    CHECK(remote_list(loc, "/dir/../..", &l, &e) == REMOTE_E_PROTOCOL);
    CHECK(remote_list(loc, "/dir\\..\\..", &l, &e) == REMOTE_E_PROTOCOL);
    CHECK(remote_list(loc, "dir", &l, &e) == REMOTE_E_PROTOCOL);
    CHECK(remote_list(loc, "//server/share", &l, &e) == REMOTE_E_PROTOCOL);
    CHECK(remote_rename(loc, "/a.txt", "/../a.txt", &e) == REMOTE_E_PROTOCOL);
    /* the root of a location can not be deleted or renamed */
    CHECK(remote_delete(loc, "/", true, &e) == REMOTE_E_DENIED);
    CHECK(remote_rename(loc, "/", "/x", &e) == REMOTE_E_DENIED);
    CHECK(file_is(L"a.txt", "hello", 5));
}

TEST(bad_addresses) {
    RemoteOpened o;
    RemoteError e;
    CHECK(remote_open("not a url", &o, &e) == REMOTE_E_BAD_URL);
    CHECK(remote_open("gopher://host/", &o, &e) == REMOTE_E_BAD_URL);
    CHECK(remote_open("s3://host/", &o, &e) == REMOTE_E_BAD_URL);
    RemoteListing l;
    CHECK(remote_list(9999, "/", &l, &e) == REMOTE_E_NO_LOCATION);
    /* nothing listens on port 1: offline, and there is no cached listing for it */
    CHECK(remote_open("ftp://127.0.0.1:1/", &o, &e) == REMOTE_E_OFFLINE);
}

TEST(credentials) {
    const char *url = "sftp://conqueror-test.invalid:2222";
    RemoteError e;
    CHECK(remote_set_credential(url, "tester", "not a real secret", true, &e) == REMOTE_OK);
    CHECK(remote_forget_credential(url, &e) == REMOTE_OK);
    CHECK(remote_forget_credential(url, &e) == REMOTE_OK);   /* already gone: still OK */
}

static volatile LONG thread_ok;

static unsigned lister(void *arg) {
    (void)arg;
    for (int i = 0; i < 20; i++) {
        RemoteListing l;
        if (remote_list(loc, "/dir", &l, NULL) == REMOTE_OK && l.count == 1) InterlockedIncrement(&thread_ok);
        remote_listing_free(&l);
    }
    return 0;
}

TEST(threads) {
    PlatThread *t[6];
    thread_ok = 0;
    for (int i = 0; i < 6; i++) t[i] = plat_thread_start(lister, NULL);
    for (int i = 0; i < 6; i++) { plat_thread_join(t[i], PLAT_FOREVER); plat_thread_free(t[i]); }
    CHECK(thread_ok == 120);
}

TEST(restart) {
    uint64_t epoch = remote_epoch();
    uint32_t pid = remote_pid();
    CHECK(pid != 0);
    CHECK(plat_proc_kill_tree_id(pid, 9));
    /* the next call fails, or (after the pause for a restart) starts a new process; the old location is gone */
    RemoteListing l;
    int rc = REMOTE_E_GONE;
    for (int i = 0; i < 40 && rc == REMOTE_E_GONE; i++) {
        rc = remote_list(loc, "/", &l, NULL);
        if (rc == REMOTE_E_GONE) Sleep(100);
    }
    CHECK(rc == REMOTE_E_NO_LOCATION);
    CHECK(remote_epoch() == epoch + 1);
    CHECK(remote_pid() != 0 && remote_pid() != pid);
    open_test();
    CHECK(remote_list(loc, "/", &l, NULL) == REMOTE_OK);
    remote_listing_free(&l);
}

/* The paths of remote folders in tabs (rpath.c): no process here. */
static void paths(void) {
    wchar_t w[512];
    char url[512], inner[512];
    CHECK(rpath_is_remote(L"SFTP://me@host/a"));
    CHECK(!rpath_is_remote(L"C:\\Users"));
    CHECK(!rpath_is_remote(L"http://host/"));
    CHECK(rpath_root_len(L"sftp://host/a/b") == 12);
    CHECK(rpath_root_len(L"sftp://host") == 11);
    CHECK(rpath_root_len(L"s3://minio:9000/bucket/photos") == 23);
    CHECK(rpath_normalize(L"SFTP://me@host\\a\\.\\b/", w, 512) && wcscmp(w, L"sftp://me@host/a/b") == 0);
    CHECK(rpath_normalize(L"sftp://host", w, 512) && wcscmp(w, L"sftp://host/") == 0);
    CHECK(rpath_normalize(L"smb://server/share", w, 512) && wcscmp(w, L"smb://server/share/") == 0);
    CHECK(!rpath_normalize(L"smb://server", w, 512));
    CHECK(!rpath_normalize(L"s3://host/", w, 512));
    CHECK(!rpath_normalize(L"sftp:///a", w, 512));
    CHECK(!rpath_normalize(L"sftp://host/a/../b", w, 512));
    CHECK(rpath_split(L"s3://minio:9000/bucket/photos/x", url, 512, inner, 512));
    CHECK(strcmp(url, "s3://minio:9000/bucket") == 0 && strcmp(inner, "/photos/x") == 0);
    CHECK(rpath_split(L"sftp://me@host/", url, 512, inner, 512));
    CHECK(strcmp(url, "sftp://me@host") == 0 && strcmp(inner, "/") == 0);
    CHECK(rpath_join("sftp://me@host", "/home/me", w, 512) && wcscmp(w, L"sftp://me@host/home/me") == 0);
    CHECK(rpath_join("sftp://me@host", "/", w, 512) && wcscmp(w, L"sftp://me@host/") == 0);
    CHECK(!rpath_is_remote(L"test://x/"));
    rpath_allow_test(true);
    CHECK(rpath_is_remote(L"test://x/"));
    rpath_allow_test(false);
}

int main(int argc, char **argv) {
    if (argc < 2) { printf("usage: test_remote <ConquerorRemote.exe>\n"); return 2; }
    wchar_t exe[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, exe, MAX_PATH);
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) { printf("no %s\n", argv[1]); return 2; }
    fx_begin(L"remote");
    fx_file(L"a.txt", "hello");
    fx_dir(L"dir");
    fx_file(L"dir\\inner.txt", "in");
    fx_file(L"\x00e4 \x65e5.txt", "abc");
    remote_configure(exe, fixture_root);
    RUN(paths);
    RUN(listing);
    RUN(reading);
    RUN(writing);
    RUN(changes);
    RUN(escapes);
    RUN(bad_addresses);
    RUN(credentials);
    RUN(threads);
    RUN(big_listing);
    RUN(restart);
    remote_quit();
    fx_end();
    return TEST_EXIT();
}
