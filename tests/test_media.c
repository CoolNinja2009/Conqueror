/* Video lengths (media.c): read from the property system in the background, kept across a restart, a changed file
 * read again, files with none, requests that stop being asked for dropped, and Clear thumbnails. WAV files stand in
 * for videos (the same System.Media.Duration, no codecs needed). Fixtures and state.db live under %TEMP%. */
#include "test.h"
#include <objbase.h>
#include "db.h"
#include "media.h"
#include "posters.h"
#include "fs.h"
#include "util.h"

/* A silent 16-bit mono WAV of ms milliseconds at 8 kHz. */
static void fx_wav(const wchar_t *rel, int ms) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    uint32_t rate = 8000, data = rate * 2 * (uint32_t)ms / 1000, riff = 36 + data, fmt = 16, byterate = rate * 2;
    uint16_t pcm = 1, ch = 1, align = 2, bits = 16;
    DWORD w;
    WriteFile(h, "RIFF", 4, &w, NULL); WriteFile(h, &riff, 4, &w, NULL); WriteFile(h, "WAVEfmt ", 8, &w, NULL);
    WriteFile(h, &fmt, 4, &w, NULL); WriteFile(h, &pcm, 2, &w, NULL); WriteFile(h, &ch, 2, &w, NULL);
    WriteFile(h, &rate, 4, &w, NULL); WriteFile(h, &byterate, 4, &w, NULL); WriteFile(h, &align, 2, &w, NULL);
    WriteFile(h, &bits, 2, &w, NULL); WriteFile(h, "data", 4, &w, NULL); WriteFile(h, &data, 4, &w, NULL);
    static char zero[16000];
    for (uint32_t left = data; left;) {
        DWORD n = left > sizeof zero ? (DWORD)sizeof zero : left;
        WriteFile(h, zero, n, &w, NULL);
        left -= n;
    }
    CloseHandle(h);
}

static void stat_of(const wchar_t *p, uint64_t *size, uint64_t *mtime, uint32_t *attrs) {
    WIN32_FILE_ATTRIBUTE_DATA a = { 0 };
    GetFileAttributesExW(p, GetFileExInfoStandard, &a);
    *size = (uint64_t)a.nFileSizeHigh << 32 | a.nFileSizeLow;
    *mtime = (uint64_t)a.ftLastWriteTime.dwHighDateTime << 32 | a.ftLastWriteTime.dwLowDateTime;
    *attrs = a.dwFileAttributes;
}

/* Asks every "frame" as the list does, until it's known or nothing is left to read (up to 5 s). */
static bool ask(const wchar_t *rel, int64_t *ms) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    uint64_t size, mtime;
    uint32_t attrs;
    stat_of(p, &size, &mtime, &attrs);
    for (int i = 0; i < 500; i++) {
        media_frame();
        if (media_duration(p, size, mtime, attrs, ms)) return true;
        if (i > 0 && !media_waiting()) return media_duration(p, size, mtime, attrs, ms);
        Sleep(10);
    }
    return false;
}

static void restart(void) {
    media_free();
    db_close();
    db_open();
    media_load();
}

TEST(reads_and_keeps_a_length) {
    fx_wav(L"clip.wav", 3000);   /* whole seconds: the WAV handler rounds down to them */
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"clip.wav");
    int64_t direct = media_read_duration(p, false);
    CHECK(direct >= 2990 && direct <= 3010);
    int64_t ms = 0;
    CHECK(ask(L"clip.wav", &ms) && ms == direct);
    CHECK(media_count() == 1);
    restart();
    /* known straight from memory after a restart: no read queued */
    uint64_t size, mtime;
    uint32_t attrs;
    stat_of(p, &size, &mtime, &attrs);
    media_frame();
    ms = 0;
    CHECK(media_duration(p, size, mtime, attrs, &ms) && ms == direct);
    CHECK(media_waiting() == 0);
#ifdef _WIN32
    /* another spelling of the same path finds it */
    CharUpperW(p);
    CHECK(media_duration(p, size, mtime, attrs, &ms) && ms == direct);
#endif
}

TEST(a_changed_file_is_read_again) {
    fx_wav(L"changes.wav", 1000);
    int64_t ms = 0;
    CHECK(ask(L"changes.wav", &ms) && ms >= 990 && ms <= 1010);
    Sleep(20);
    fx_wav(L"changes.wav", 4000);
    CHECK(ask(L"changes.wav", &ms) && ms >= 3990 && ms <= 4010);
}

TEST(files_with_none) {
    fx_file(L"empty.mp4", "");
    fx_file(L"junk.mkv", "this is not a video at all, only some text pretending");
    fx_wav(L"\x041F\x0440\x0438\x0432\x0435\x0442 \xD83C\xDFAC.wav", 2000);   /* Cyrillic and an emoji */
    int64_t ms = 0;
    CHECK(!ask(L"empty.mp4", &ms));
    CHECK(!ask(L"junk.mkv", &ms));
    CHECK(ask(L"\x041F\x0440\x0438\x0432\x0435\x0442 \xD83C\xDFAC.wav", &ms) && ms >= 1990 && ms <= 2010);
    /* a file with none is remembered as such: asking again queues nothing */
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"junk.mkv");
    uint64_t size, mtime;
    uint32_t attrs;
    stat_of(p, &size, &mtime, &attrs);
    media_frame();
    CHECK(!media_duration(p, size, mtime, attrs, &ms));
    CHECK(media_waiting() == 0);
    CHECK(!media_duration(L"", 0, 0, 0, &ms));
}

TEST(scrolled_away_requests_go) {
    /* many asked once, then not again: the frames after drop them before they're read */
    fx_dir(L"many");
    for (int i = 0; i < 100; i++) {
        wchar_t rel[64];
        _snwprintf(rel, 64, L"many\\v%03d.wav", i);
        fx_wav(rel, 200);
    }
    media_frame();
    for (int i = 0; i < 100; i++) {
        wchar_t rel[64], p[MAX_PATH * 2];
        _snwprintf(rel, 64, L"many\\v%03d.wav", i);
        fx_path(p, rel);
        uint64_t size, mtime;
        uint32_t attrs;
        stat_of(p, &size, &mtime, &attrs);
        int64_t ms;
        media_duration(p, size, mtime, attrs, &ms);
    }
    CHECK(media_waiting() <= MEDIA_QUEUE + 1);   /* bounded */
    media_frame();
    media_frame();
    CHECK(media_waiting() <= 1);   /* only what the reader already had */
    int before = media_count();
    Sleep(300);
    CHECK(media_count() <= before + 1);
}

TEST(clear_thumbnails) {
    CHECK(media_count() > 0);
    media_clear();
    CHECK(media_count() == 0);
    restart();
    CHECK(media_count() == 0);
    int64_t ms = 0;
    CHECK(ask(L"clip.wav", &ms) && ms >= 2990);
}

TEST(ffmpeg_poster) {
    wchar_t source[2048], program[2048], poster[2048];
    DWORD n = GetEnvironmentVariableW(L"CONQUEROR_TEST_VIDEO", source, countof(source));
    if (!n || n >= (DWORD)countof(source) || !fs_find_tool(L"CONQUEROR_FFMPEG", L"ffmpeg.exe", program, countof(program))) {
        puts("  skipped (set CONQUEROR_TEST_VIDEO and install ffmpeg)");
        return;
    }
    uint64_t size, mtime;
    uint32_t attrs;
    stat_of(source, &size, &mtime, &attrs);
    posters_start(NULL);
    CHECK(posters_get(source, size, mtime, attrs | FILE_ATTRIBUTE_OFFLINE, poster, countof(poster)) == POSTER_NONE);
    bool ready = false;
    for (int i = 0; i < 120 && !ready; i++) {
        posters_frame();
        ready = posters_get(source, size, mtime, attrs, poster, countof(poster)) == POSTER_READY;
        if (!ready) Sleep(50);
    }
    CHECK(ready);
    if (ready) {
        HANDLE h = CreateFileW(poster, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        CHECK(h != INVALID_HANDLE_VALUE);
        if (h != INVALID_HANDLE_VALUE) {
            char signature[8];
            DWORD read = 0;
            CHECK(ReadFile(h, signature, sizeof signature, &read, NULL) && read == sizeof signature &&
                  !memcmp(signature, "\x89PNG\r\n\x1A\n", sizeof signature));
            CloseHandle(h);
        }
    }
    posters_stop();
}

int main(void) {
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    fx_begin(L"media");
    fx_dir(L"state");
    wchar_t dir[MAX_PATH * 2];
    fx_path(dir, L"state");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
    CHECK(db_open() == DB_OK);
    media_load();
    RUN(reads_and_keeps_a_length);
    RUN(a_changed_file_is_read_again);
    RUN(files_with_none);
    RUN(scrolled_away_requests_go);
    RUN(clear_thumbnails);
    RUN(ffmpeg_poster);
    media_free();
    db_close();
    fx_end();
    CoUninitialize();
    return TEST_EXIT();
}
