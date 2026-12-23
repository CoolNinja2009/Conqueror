/* The mpv adapter against a fake mpv: a pipe server that plays scripted JSON IPC messages. Pause, a committed seek
 * and the natural end; a crash keeping the latest position; a 0:00 before the start seek not wiping progress; a
 * playlist moving to another file (with a \u-escaped name); replies with nested data; private playback; quitting
 * while a player is quiet; and finding mpv. Fixtures and state.db live under %TEMP%. */
#include "test.h"
#include <stdint.h>
#include <stdlib.h>
#include "db.h"
#include "player.h"
#include "util.h"
#include "watch.h"
#include "plat/plat_pipe_client.h"

typedef struct Fake {
    wchar_t name[96];
    const char **lines;        /* "WAIT": wait for go; "CLOSE": hang up */
    HANDLE ready, go, thread;
    char got[4096];            /* what the client sent first */
} Fake;

static DWORD WINAPI fake_mpv(void *arg) {
    Fake *f = arg;
    HANDLE h = CreateNamedPipeW(f->name, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_WAIT, 1, 65536, 65536, 0, NULL);
    SetEvent(f->ready);
    if (h == INVALID_HANDLE_VALUE) return 1;
    ConnectNamedPipe(h, NULL);
    DWORD n = 0, total = 0;
    while (total < sizeof f->got - 1) {   /* the five observe_property commands */
        if (!ReadFile(h, f->got + total, (DWORD)(sizeof f->got - 1 - total), &n, NULL) || !n) break;
        total += n;
        f->got[total] = 0;
        int lines = 0;
        for (char *p = f->got; *p; p++) lines += *p == '\n';
        if (lines >= 5) break;
    }
    for (const char **l = f->lines; *l; l++) {
        if (!strcmp(*l, "WAIT")) { WaitForSingleObject(f->go, 5000); continue; }
        if (!strcmp(*l, "CLOSE")) break;
        DWORD w;
        WriteFile(h, *l, (DWORD)strlen(*l), &w, NULL);
        WriteFile(h, "\n", 1, &w, NULL);
    }
    FlushFileBuffers(h);
    DisconnectNamedPipe(h);
    CloseHandle(h);
    return 0;
}

static int fake_no;

static void fake_start(Fake *f, const char **lines) {
    memset(f, 0, sizeof *f);
#ifdef _WIN32
    _snwprintf(f->name, 96, L"\\\\.\\pipe\\conqueror-test-mpv-%lu-%d", GetCurrentProcessId(), ++fake_no);
#else
    wchar_t leaf[64];
    swprintf(leaf, 64, L"conqueror-test-mpv-%u-%d", (unsigned)GetCurrentProcessId(), ++fake_no);
    CHECK(plat_pipe_name(leaf, f->name, 96));
#endif
    f->lines = lines;
    f->ready = CreateEventW(NULL, FALSE, FALSE, NULL);
    f->go = CreateEventW(NULL, FALSE, FALSE, NULL);
    f->thread = CreateThread(NULL, 0, fake_mpv, f, 0, NULL);
    WaitForSingleObject(f->ready, 2000);
}

static void fake_end(Fake *f) {
    SetEvent(f->go);
    WaitForSingleObject(f->thread, 5000);
    CloseHandle(f->thread);
    CloseHandle(f->ready);
    CloseHandle(f->go);
}

/* A fixture path as JSON string content (backslashes doubled), UTF-8. */
static void json_path(const wchar_t *rel, char *out, int cap) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    char u8[MAX_PATH * 6];
    WideCharToMultiByte(CP_UTF8, 0, p, -1, u8, sizeof u8, NULL, NULL);
    int n = 0;
    for (char *s = u8; *s && n < cap - 2; s++) {
        if (*s == '\\') out[n++] = '\\';
        out[n++] = *s;
    }
    out[n] = 0;
}

static char *line(const char *fmt, const char *arg) {
    char *s = malloc(8192);
    snprintf(s, 8192, fmt, arg);
    return s;
}

static bool info(const wchar_t *rel, WatchInfo *w) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    WatchKey k;
    return watch_identify(p, &k) && watch_find(&k, w);
}

/* Waits up to 3 s for the file's saved position to be ms. */
static bool position_is(const wchar_t *rel, int64_t ms) {
    for (int i = 0; i < 300; i++) {
        WatchInfo w;
        if (info(rel, &w) && w.position_ms == ms) return true;
        Sleep(10);
    }
    return false;
}

static void follow(Fake *f, const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    CHECK(player_follow_pipe(f->name, p));
}

TEST(pause_seek_and_end) {
    fx_file(L"film.mp4", "film");
    char jp[MAX_PATH * 6];
    json_path(L"film.mp4", jp, sizeof jp);
    char *path = line("{\"event\":\"property-change\",\"id\":1,\"name\":\"path\",\"data\":\"%s\"}", jp);
    const char *script[] = {
        "{\"request_id\":0,\"error\":\"success\",\"data\":{\"x\":[\"}\",1,{\"y\":\"\\\"\"}]}}",
        path,
        "{\"event\":\"property-change\",\"id\":2,\"name\":\"time-pos\",\"data\":0}",
        "{\"event\":\"file-loaded\"}",
        "{\"event\":\"property-change\",\"id\":3,\"name\":\"duration\",\"data\":100.0}",
        "{\"event\":\"playback-restart\"}",
        "{\"event\":\"property-change\",\"id\":2,\"name\":\"time-pos\",\"data\":10.0}",
        "{\"event\":\"property-change\",\"id\":4,\"name\":\"pause\",\"data\":true}",
        "WAIT",
        "{\"event\":\"property-change\",\"id\":4,\"name\":\"pause\",\"data\":false}",
        "{\"event\":\"seek\"}",
        "{\"event\":\"property-change\",\"id\":2,\"name\":\"time-pos\",\"data\":50.5}",
        "{\"event\":\"playback-restart\"}",
        "WAIT",
        "{\"event\":\"property-change\",\"id\":2,\"name\":\"time-pos\",\"data\":99.9}",
        "{\"event\":\"end-file\",\"reason\":\"eof\",\"playlist_entry_id\":1}",
        "WAIT",
        "{\"event\":\"idle\"}",
        "CLOSE",
        NULL,
    };
    Fake f;
    fake_start(&f, script);
    follow(&f, L"film.mp4");
    CHECK(position_is(L"film.mp4", 10000));   /* saved on pause */
    WatchInfo w;
    CHECK(info(L"film.mp4", &w) && w.duration_ms == 100000 && !w.completed);
    SetEvent(f.go);
    CHECK(position_is(L"film.mp4", 50500));   /* saved after the seek landed */
    SetEvent(f.go);
    for (int i = 0; i < 300 && !(info(L"film.mp4", &w) && w.completed); i++) Sleep(10);
    CHECK(info(L"film.mp4", &w) && w.completed && w.position_ms == 100000);
    fake_end(&f);
    CHECK(player_wait(3000));
    CHECK(info(L"film.mp4", &w) && w.completed);   /* the hang-up after the end didn't undo it */
    CHECK(strstr(f.got, "\"observe_property\",2,\"time-pos\"") != NULL);
    CHECK(strstr(f.got, "\"observe_property\",5,\"eof-reached\"") != NULL);
    free(path);
}

TEST(a_crash_keeps_the_latest_position) {
    fx_file(L"crash.mkv", "crash");
    char jp[MAX_PATH * 6];
    json_path(L"crash.mkv", jp, sizeof jp);
    char *path = line("{\"event\":\"property-change\",\"id\":1,\"name\":\"path\",\"data\":\"%s\"}", jp);
    const char *script[] = {
        path,
        "{\"event\":\"file-loaded\"}",
        "{\"event\":\"property-change\",\"id\":3,\"name\":\"duration\",\"data\":200}",
        "{\"event\":\"playback-restart\"}",
        "{\"event\":\"property-change\",\"id\":2,\"name\":\"time-pos\",\"data\":30.0}",
        "CLOSE",
        NULL,
    };
    Fake f;
    fake_start(&f, script);
    follow(&f, L"crash.mkv");
    fake_end(&f);
    CHECK(player_wait(3000));
    CHECK(position_is(L"crash.mkv", 30000));
    free(path);
}

TEST(zero_before_the_start_seek_keeps_progress) {
    char jp[MAX_PATH * 6];
    json_path(L"crash.mkv", jp, sizeof jp);
    char *path = line("{\"event\":\"property-change\",\"id\":1,\"name\":\"path\",\"data\":\"%s\"}", jp);
    const char *script[] = {
        path,
        "{\"event\":\"property-change\",\"id\":2,\"name\":\"time-pos\",\"data\":0}",
        "{\"event\":\"file-loaded\"}",
        "{\"event\":\"property-change\",\"id\":2,\"name\":\"time-pos\",\"data\":null}",
        "CLOSE",
        NULL,
    };
    Fake f;
    fake_start(&f, script);
    follow(&f, L"crash.mkv");
    fake_end(&f);
    CHECK(player_wait(3000));
    WatchInfo w;
    CHECK(info(L"crash.mkv", &w) && w.position_ms == 30000);
    free(path);
}

TEST(a_playlist_moves_to_another_file) {
    fx_file(L"one.mp4", "one");
    fx_file(L"\x0414\x0432\x0430.mp4", "two");   /* "Два" */
    char ja[MAX_PATH * 6], jdir[MAX_PATH * 6];
    json_path(L"one.mp4", ja, sizeof ja);
    json_path(L"", jdir, sizeof jdir);   /* the folder, with a trailing (doubled) backslash */
    char *pa = line("{\"event\":\"property-change\",\"id\":1,\"name\":\"path\",\"data\":\"%s\"}", ja);
    char *pb = line("{\"event\":\"property-change\",\"id\":1,\"name\":\"path\",\"data\":\"%s\\u0414\\u0432\\u0430.mp4\"}", jdir);
    const char *script[] = {
        pa,
        "{\"event\":\"file-loaded\"}",
        "{\"event\":\"property-change\",\"id\":3,\"name\":\"duration\",\"data\":60}",
        "{\"event\":\"playback-restart\"}",
        "{\"event\":\"property-change\",\"id\":2,\"name\":\"time-pos\",\"data\":20}",
        "{\"event\":\"end-file\",\"reason\":\"stop\"}",
        pb,
        "{\"event\":\"file-loaded\"}",
        "{\"event\":\"property-change\",\"id\":3,\"name\":\"duration\",\"data\":90}",
        "{\"event\":\"playback-restart\"}",
        "{\"event\":\"property-change\",\"id\":2,\"name\":\"time-pos\",\"data\":5.25}",
        "{\"event\":\"shutdown\"}",
        NULL,
    };
    Fake f;
    fake_start(&f, script);
    follow(&f, L"one.mp4");
    fake_end(&f);
    CHECK(player_wait(3000));
    WatchInfo w;
    CHECK(info(L"one.mp4", &w) && w.position_ms == 20000 && w.duration_ms == 60000 && !w.completed);
    CHECK(info(L"\x0414\x0432\x0430.mp4", &w) && w.position_ms == 5250 && w.duration_ms == 90000);
    free(pa);
    free(pb);
}

TEST(private_playback_saves_nothing) {
    fx_file(L"private.webm", "p");
    char jp[MAX_PATH * 6];
    json_path(L"private.webm", jp, sizeof jp);
    char *path = line("{\"event\":\"property-change\",\"id\":1,\"name\":\"path\",\"data\":\"%s\"}", jp);
    const char *script[] = {
        path,
        "{\"event\":\"file-loaded\"}",
        "{\"event\":\"playback-restart\"}",
        "{\"event\":\"property-change\",\"id\":2,\"name\":\"time-pos\",\"data\":42}",
        "{\"event\":\"property-change\",\"id\":4,\"name\":\"pause\",\"data\":true}",
        "CLOSE",
        NULL,
    };
    watch_set_private(true);
    Fake f;
    fake_start(&f, script);
    follow(&f, L"private.webm");
    fake_end(&f);
    CHECK(player_wait(3000));
    watch_set_private(false);
    WatchInfo w;
    CHECK(!info(L"private.webm", &w));
    free(path);
}

TEST(audio_plays_without_watch_history) {
    CHECK(player_is_audio(L"C:\\Music\\Song.MP3"));
    CHECK(player_is_audio(L"C:\\Music\\a.flac"));
    CHECK(!player_is_audio(L"C:\\Music\\film.mp4"));
    CHECK(!player_is_audio(L"C:\\Music.mp3\\notes"));
    CHECK(!player_is_audio(L"C:\\Music\\song"));
    fx_file(L"song.mp3", "s");
    char jp[MAX_PATH * 6];
    json_path(L"song.mp3", jp, sizeof jp);
    char *path = line("{\"event\":\"property-change\",\"id\":1,\"name\":\"path\",\"data\":\"%s\"}", jp);
    const char *script[] = {
        path,
        "{\"event\":\"file-loaded\"}",
        "{\"event\":\"property-change\",\"id\":3,\"name\":\"duration\",\"data\":200.0}",
        "{\"event\":\"playback-restart\"}",
        "{\"event\":\"property-change\",\"id\":2,\"name\":\"time-pos\",\"data\":42}",
        "{\"event\":\"property-change\",\"id\":4,\"name\":\"pause\",\"data\":true}",
        "CLOSE",
        NULL,
    };
    Fake f;
    fake_start(&f, script);
    follow(&f, L"song.mp3");
    fake_end(&f);
    CHECK(player_wait(3000));
    WatchInfo w;
    CHECK(!info(L"song.mp3", &w));   /* a song is not put in Continue watching */
    free(path);
}

TEST(quitting_saves_and_returns) {
    fx_file(L"quiet.mp4", "q");
    char jp[MAX_PATH * 6];
    json_path(L"quiet.mp4", jp, sizeof jp);
    char *path = line("{\"event\":\"property-change\",\"id\":1,\"name\":\"path\",\"data\":\"%s\"}", jp);
    const char *script[] = {
        path,
        "{\"event\":\"file-loaded\"}",
        "{\"event\":\"playback-restart\"}",
        "{\"event\":\"property-change\",\"id\":2,\"name\":\"time-pos\",\"data\":7}",
        "WAIT",
        NULL,
    };
    Fake f;
    fake_start(&f, script);
    follow(&f, L"quiet.mp4");
    Sleep(200);
    CHECK(player_running() == 1);
    uint64_t t0 = GetTickCount64();
    player_quit();
    CHECK(GetTickCount64() - t0 < 1500);
    CHECK(player_running() == 0);
    CHECK(position_is(L"quiet.mp4", 7000));
    fake_end(&f);
    free(path);
}

TEST(finding_mpv) {
    fx_file(L"fake-mpv.exe", "MZ");
    wchar_t p[MAX_PATH * 2], found[MAX_PATH * 2];
    fx_path(p, L"fake-mpv.exe");
    SetEnvironmentVariableW(L"CONQUEROR_MPV", p);
    CHECK(player_find_mpv(found, MAX_PATH * 2));
    CHECK_WSTR(found, p);
    SetEnvironmentVariableW(L"CONQUEROR_MPV", NULL);
    /* Locate mpv saves an executable in player.mpv, which wins over the other places */
    wchar_t self[MAX_PATH * 2];
    DWORD len = GetModuleFileNameW(NULL, self, countof(self));
    CHECK(len > 0 && len < countof(self));
    if (len > 0 && len < countof(self)) {
        CHECK(player_set_mpv(self));
        CHECK(player_find_mpv(found, MAX_PATH * 2));
        CHECK_WSTR(found, self);
    }
    CHECK(!player_set_mpv(p));   /* "MZ" is not an executable */
    CHECK(!player_set_mpv(L"Z:\\Conqueror\\missing\\mpv.exe"));
    db_set_text("player.mpv", "");
}

/* Only with CONQUEROR_TEST_VIDEO (a video of 30 s to a few minutes) and the player installed: real playback. The
 * end marks it watched; a start position is honoured; a killed player keeps its latest position, and so does
 * closing its window. */
static void real_player(PlayerKind kind) {
    const char *name = kind == PLAYER_VLC ? "VLC" : "mpv";
    wchar_t video[MAX_PATH * 2], exe[MAX_PATH * 2], dir[MAX_PATH * 2];
    bool have = kind == PLAYER_VLC ? player_find_vlc(exe, MAX_PATH * 2, dir, MAX_PATH * 2) : player_find_mpv(exe, MAX_PATH * 2);
    if (!GetEnvironmentVariableW(L"CONQUEROR_TEST_VIDEO", video, MAX_PATH * 2) || !have) {
        printf("  skipped (set CONQUEROR_TEST_VIDEO and install %s)\n", name);
        return;
    }
    printf("  %s: %ls\n", name, exe);
    WatchKey k;
    CHECK(watch_identify(video, &k));
    watch_clear(&k);
    WatchInfo w = { 0 };
    CHECK(player_play(video, 0, kind) == PLAYER_STARTED);
    for (int i = 0; i < 100 && !(watch_find(&k, &w) && w.duration_ms > 0); i++) Sleep(100);   /* a pause or 5 s */
    int64_t length = w.duration_ms;
    printf("  length %lld ms\n", (long long)length);
    player_kill();
    CHECK(player_wait(5000));
    CHECK(length > 0);
    /* to the end from 8 s before it */
    CHECK(player_play(video, length - 8000, kind) == PLAYER_STARTED);
    for (int i = 0; i < 300 && !(watch_find(&k, &w) && w.completed); i++) Sleep(100);
    printf("  after the end: position %lld, completed %d\n", (long long)w.position_ms, w.completed);
    CHECK(watch_find(&k, &w) && w.completed);
    player_kill();   /* in case it stays open at the end */
    CHECK(player_wait(5000));
    /* from 20 s, killed after about 4 s */
    CHECK(player_play(video, 20000, kind) == PLAYER_STARTED);
    Sleep(5000);
    player_kill();
    CHECK(player_wait(5000));
    CHECK(watch_find(&k, &w));
    printf("  after a kill: position %lld, completed %d\n", (long long)w.position_ms, w.completed);
    CHECK(w.position_ms >= 20000 && w.position_ms < 27000 && !w.completed);
    /* from 10 s, its window closed after about 3 s: the position when it closed */
    CHECK(player_play(video, 10000, kind) == PLAYER_STARTED);
    Sleep(3500);
    player_close();
    CHECK(player_wait(8000));
    CHECK(watch_find(&k, &w));
    printf("  after closing: position %lld, completed %d\n", (long long)w.position_ms, w.completed);
    CHECK(w.position_ms >= 11000 && w.position_ms < 15000 && !w.completed);
}

TEST(real_mpv) { real_player(PLAYER_MPV); }
TEST(real_vlc) { real_player(PLAYER_VLC); }

TEST(real_resume_after_rename_and_restart) {
    wchar_t fixture[MAX_PATH * 2], source[MAX_PATH * 2], renamed[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"CONQUEROR_TEST_VIDEO", fixture, countof(fixture));
    if (!n || n >= (DWORD)countof(fixture) || !player_available(PLAYER_MPV) || !player_available(PLAYER_VLC)) {
        puts("  skipped (set CONQUEROR_TEST_VIDEO and install both players)");
        return;
    }
    fx_path(source, L"before rename.mp4");
    fx_path(renamed, L"after rename.mp4");
    bool copied = CopyFileW(fixture, source, TRUE) != FALSE;
    CHECK(copied);
    if (!copied) return;
    WatchKey key;
    CHECK(watch_identify(source, &key));
    CHECK(player_play(source, 5000, PLAYER_MPV) == PLAYER_STARTED);
    WatchInfo info = { 0 };
    for (int i = 0; i < 120 && !(watch_find(&key, &info) && info.position_ms >= 5000); i++) Sleep(100);
    player_close();
    CHECK(player_wait(8000));
    CHECK(watch_find(&key, &info) && info.position_ms >= 5000 && !info.completed);
    int64_t resume = watch_resume_ms(&info);
    CHECK(MoveFileW(source, renamed));
    db_close();
    watch_free();
    CHECK(db_open() == DB_OK);
    watch_load();
    CHECK(watch_identify(renamed, &key));
    CHECK(watch_find(&key, &info) && watch_resume_ms(&info) == resume);
    CHECK(player_play(renamed, resume, PLAYER_VLC) == PLAYER_STARTED);
    Sleep(3500);
    player_close();
    CHECK(player_wait(8000));
    CHECK(watch_find(&key, &info) && info.position_ms >= resume + 1000 && info.position_ms < resume + 6000 && !info.completed);
}

#ifdef _WIN32
TEST(finding_vlc) {
    /* the helper is built next to the tests; an empty vlc folder doesn't count, CONQUEROR_VLC_DIR does */
    wchar_t helper[MAX_PATH * 2], dir[MAX_PATH * 2], fake[MAX_PATH * 2];
    fx_dir(L"fake-vlc");
    fx_file(L"fake-vlc\\libvlc.dll", "MZ");
    fx_path(fake, L"fake-vlc");
    wchar_t old[MAX_PATH * 2] = L"";
    DWORD had = GetEnvironmentVariableW(L"CONQUEROR_VLC_DIR", old, MAX_PATH * 2);
    SetEnvironmentVariableW(L"CONQUEROR_VLC_DIR", fake);
    bool found = player_find_vlc(helper, MAX_PATH * 2, dir, MAX_PATH * 2);
    CHECK(found);
    if (found) {
        CHECK(wcsstr(helper, L"ConquerorVLC.exe") != NULL);
        /* a vlc folder next to the exe would win; in the build folder there's one only with SPLORER_VLC_RUNTIME */
        if (!wcsstr(dir, L"\\vlc")) CHECK_WSTR(dir, fake);
    }
    SetEnvironmentVariableW(L"CONQUEROR_VLC_DIR", had ? old : NULL);
}
#endif

int main(void) {
    fx_begin(L"player");
    fx_dir(L"state");
    wchar_t dir[MAX_PATH * 2];
    fx_path(dir, L"state");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
    CHECK(db_open() == DB_OK);
    watch_load();
    RUN(pause_seek_and_end);
    RUN(a_crash_keeps_the_latest_position);
    RUN(zero_before_the_start_seek_keeps_progress);
    RUN(a_playlist_moves_to_another_file);
    RUN(private_playback_saves_nothing);
    RUN(audio_plays_without_watch_history);
    RUN(quitting_saves_and_returns);
    RUN(finding_mpv);
#ifdef _WIN32
    RUN(finding_vlc);
#endif
    RUN(real_mpv);
    RUN(real_vlc);
    RUN(real_resume_after_rename_and_restart);
    player_quit();
    db_close();
    watch_free();
    fx_end();
    return TEST_EXIT();
}
