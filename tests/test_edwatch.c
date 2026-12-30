/* The watch of the open files (src/ed/edwatch.c) and plat_path_from_id: a write with a new size, a write with the
 * same size and a new time, a rename in the same folder (moved_to from the rename), a move to a subfolder (moved_to
 * from the file id), a delete, no event for a file that is not a key, and a stop with keys that ends within 1 s.
 * Each event must come within 2 s.
 *
 * Fixtures only under %TEMP%\Conqueror-edwatch-<pid>. */
#include "test.h"
#include "edwatch.h"

#include <stdlib.h>

#define EVENT_MS 2000

static HANDLE woke;
static void on_wake(void *user) { (void)user; SetEvent(woke); }

static bool write_text(const wchar_t *path, const char *text) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0, n = (DWORD)strlen(text);
    BOOL ok = WriteFile(h, text, n, &w, NULL);
    CloseHandle(h);
    return ok && w == n;
}

/* Waits up to ms for the event of key. Other keys' events are a failure. Returns the time in ms, -1 on a timeout. */
static int wait_event(EdWatch *w, uint32_t key, DWORD ms, EdWatchEvent *out) {
    ULONGLONG start = GetTickCount64();
    memset(out, 0, sizeof *out);
    for (;;) {
        EdWatchEvent ev[8];
        int n = edwatch_take(w, ev, 8);
        int got = -1;
        for (int i = 0; i < n; i++) {
            if (ev[i].key == key && got < 0) { *out = ev[i]; got = i; continue; }
            printf("  unexpected event: key %u, exists %d\n", ev[i].key, ev[i].exists);
            CHECK(false);
            free(ev[i].moved_to);
        }
        ULONGLONG t = GetTickCount64() - start;
        if (got >= 0) return (int)t;
        if (t >= ms) return -1;
        WaitForSingleObject(woke, (DWORD)(ms - t));
    }
}

/* No event at all for ms. */
static bool quiet(EdWatch *w, DWORD ms) {
    Sleep(ms);
    EdWatchEvent ev[8];
    int n = edwatch_take(w, ev, 8);
    for (int i = 0; i < n; i++) {
        printf("  unexpected event: key %u, exists %d\n", ev[i].key, ev[i].exists);
        free(ev[i].moved_to);
    }
    return n == 0;
}

static uint64_t written_of(const wchar_t *path) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &d)) return 0;
    return ((uint64_t)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
}

/* Writes text over the file (the same size) and sets the written time t, through one handle. */
static bool write_with_time(const wchar_t *path, const char *text, uint64_t t) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0, n = (DWORD)strlen(text);
    FILETIME ft = { (DWORD)t, (DWORD)(t >> 32) };
    BOOL ok = WriteFile(h, text, n, &w, NULL) && w == n && SetFileTime(h, NULL, NULL, &ft);
    CloseHandle(h);
    return ok != 0;
}

#ifdef _WIN32
TEST(path_from_id) {
    wchar_t a[MAX_PATH * 2], out[1024];
    fx_path(a, L"id.txt");
    CHECK(write_text(a, "id"));
    PlatFileInfo info;
    CHECK(plat_path_info(a, false, &info));
    CHECK(plat_path_from_id(fixture_root, info.id, out, 1024));
    /* "\\?\C:\...\id.txt" */
    CHECK(wcslen(out) >= wcslen(a) && _wcsicmp(out + wcslen(out) - wcslen(a), a) == 0);
    uint8_t none[16] = { 0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x7F };
    CHECK(!plat_path_from_id(fixture_root, none, out, 1024));
    DeleteFileW(a);
    CHECK(!plat_path_from_id(fixture_root, info.id, out, 1024));
}
#endif

TEST(events) {
    wchar_t a[MAX_PATH * 2], other[MAX_PATH * 2], renamed[MAX_PATH * 2], sub[MAX_PATH * 2], moved[MAX_PATH * 2];
    fx_path(a, L"a.txt");
    fx_path(other, L"other.txt");
    fx_path(renamed, L"renamed.txt");
    fx_dir(L"sub");
    fx_path(sub, L"sub");
    fx_path(moved, L"sub\\moved.txt");
    CHECK(write_text(a, "first"));
    CHECK(write_text(other, "other"));
    EdWatch *w = edwatch_start(on_wake, NULL);
    CHECK(w != NULL);
    if (!w) return;
    EdWatchEvent e;
    int ms;

    /* The first state of a new key always comes. */
    edwatch_set(w, 1, a);
    ms = wait_event(w, 1, EVENT_MS, &e);
    CHECK(ms >= 0 && e.exists && e.now.size == 5 && !e.moved_to);
    PlatFileInfo first = e.now;

    /* A write with a new size. */
    CHECK(write_text(a, "second text"));
    ms = wait_event(w, 1, EVENT_MS, &e);
    printf("  new size: %d ms\n", ms);
    CHECK(ms >= 0 && e.exists && e.now.size == 11 && plat_same_file(&e.now, &first));

    /* A write with the same size and a new written time. */
    uint64_t t = written_of(a) + 10ull * 10000000ull;
    CHECK(write_with_time(a, "SECOND TEXT", t));
    ms = wait_event(w, 1, EVENT_MS, &e);
    printf("  same size, new time: %d ms\n", ms);
    CHECK(ms >= 0 && e.exists && e.now.size == 11 && e.now.written == t);

    /* A file of the folder that is not a key gives no event. Nothing else gives one either. */
    CHECK(write_text(other, "other file changed"));
    CHECK(quiet(w, 600));

    /* A rename in the same folder: moved_to from the new name of the rename. */
    CHECK(MoveFileW(a, renamed));
    ms = wait_event(w, 1, EVENT_MS, &e);
    printf("  rename: %d ms\n", ms);
    CHECK(ms >= 0 && !e.exists && e.moved_to && _wcsicmp(e.moved_to, renamed) == 0);
    free(e.moved_to);

    /* The UI takes the new path; then a move to a subfolder: moved_to from the file id. */
    edwatch_set(w, 1, renamed);
    ms = wait_event(w, 1, EVENT_MS, &e);
    CHECK(ms >= 0 && e.exists && plat_same_file(&e.now, &first));
    CHECK(MoveFileW(renamed, moved));
    ms = wait_event(w, 1, EVENT_MS, &e);
    printf("  move to a subfolder: %d ms\n", ms);
#ifdef _WIN32
    CHECK(ms >= 0 && !e.exists && e.moved_to && _wcsicmp(e.moved_to, moved) == 0);
#else
    CHECK(ms >= 0 && !e.exists);          /* Linux gives no path from a file ID without root rights */
#endif
    if (e.moved_to) printf("  moved_to: %ls\n", e.moved_to);
    free(e.moved_to);

    /* A delete: no new path. */
    edwatch_set(w, 1, moved);
    ms = wait_event(w, 1, EVENT_MS, &e);
    CHECK(ms >= 0 && e.exists);
    CHECK(DeleteFileW(moved));
    ms = wait_event(w, 1, EVENT_MS, &e);
    printf("  delete: %d ms\n", ms);
    CHECK(ms >= 0 && !e.exists && !e.moved_to);
    free(e.moved_to);

    /* The file comes back at the same path. */
    CHECK(write_text(moved, "back"));
    ms = wait_event(w, 1, EVENT_MS, &e);
    CHECK(ms >= 0 && e.exists && e.now.size == 4);

    /* A forgotten key gives no event. */
    edwatch_set(w, 1, NULL);
    CHECK(write_text(moved, "changed after the key went"));
    CHECK(quiet(w, 600));

    /* edwatch_check_all with no change gives no event. */
    edwatch_set(w, 2, other);
    ms = wait_event(w, 2, EVENT_MS, &e);
    CHECK(ms >= 0 && e.exists);
    edwatch_check_all(w);
    CHECK(quiet(w, 300));

    /* Stop with keys set ends within 1 s. */
    edwatch_set(w, 3, sub);   /* a folder: it is not a file */
    edwatch_set(w, 4, moved);
    ULONGLONG start = GetTickCount64();
    edwatch_stop(w);
    ULONGLONG stop_ms = GetTickCount64() - start;
    printf("  stop: %llu ms\n", stop_ms);
    CHECK(stop_ms < 1000);
}

/* More keys in more folders than the watch limit: the folders past it are polled every 2 s. */
TEST(many_folders) {
    enum { N = EDWATCH_FOLDERS_MAX + 3 };
    EdWatch *w = edwatch_start(on_wake, NULL);
    CHECK(w != NULL);
    if (!w) return;
    wchar_t path[N][MAX_PATH * 2];
    for (int i = 0; i < N; i++) {
        wchar_t rel[64];
        _snwprintf(rel, 64, L"f%02d", i);
        fx_dir(rel);
        _snwprintf(rel, 64, L"f%02d\\x.txt", i);
        fx_path(path[i], rel);
        CHECK(write_text(path[i], "x"));
        edwatch_set(w, (uint32_t)(100 + i), path[i]);
    }
    int got = 0;
    ULONGLONG start = GetTickCount64();
    while (got < N && GetTickCount64() - start < 3000) {
        EdWatchEvent ev[16];
        int n = edwatch_take(w, ev, 16);
        for (int i = 0; i < n; i++) { got += ev[i].exists; free(ev[i].moved_to); }
        if (!n) WaitForSingleObject(woke, 100);
    }
    CHECK(got == N);
    /* the last folder is polled: its change comes within the poll interval and the quiet time */
    CHECK(write_text(path[N - 1], "polled"));
    EdWatchEvent e;
    int ms = wait_event(w, 100 + N - 1, EDWATCH_POLL_MS + 1000, &e);
    printf("  polled folder: %d ms\n", ms);
    CHECK(ms >= 0 && e.exists && e.now.size == 6);
    edwatch_stop(w);
}

/* The path of a key changes while the UI did not take the event of the old path: only the new path counts. */
TEST(event_of_the_old_path) {
    wchar_t gone[MAX_PATH * 2], here[MAX_PATH * 2];
    fx_path(gone, L"never-there.txt");
    fx_path(here, L"here.txt");
    CHECK(write_text(here, "here"));
    ResetEvent(woke);
    EdWatch *w = edwatch_start(on_wake, NULL);
    if (!w) { CHECK(false); return; }
    edwatch_set(w, 1, gone);
    CHECK(WaitForSingleObject(woke, EVENT_MS) == WAIT_OBJECT_0);
    edwatch_set(w, 1, here);
    EdWatchEvent e;
    CHECK(wait_event(w, 1, EVENT_MS, &e) >= 0 && e.exists && e.now.size == 4);
    free(e.moved_to);
    edwatch_stop(w);
}

int main(void) {
    woke = CreateEventW(NULL, FALSE, FALSE, NULL);
    fx_begin(L"edwatch");
#ifdef _WIN32
    RUN(path_from_id);
#endif
    RUN(events);
    RUN(event_of_the_old_path);
    RUN(many_folders);
    fx_end();
    CloseHandle(woke);
    return TEST_EXIT();
}
