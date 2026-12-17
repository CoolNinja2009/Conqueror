/* The sample reader of the visualiser with the real ffmpeg (src/play/vis_feed.c; docs/plans/m4-audio-visualiser.md,
 * step 1).
 *
 * The test returns 77 (ctest shows it as skipped) when vis_find_ffmpeg finds no ffmpeg.exe. It makes the fixture
 * folder %TEMP%\conq-vis-<process id> with a WAV file of 12 s (a 1 kHz sine at -20 dB and one full-scale click at
 * 5.000 s), and FLAC, MP3, M4A and Opus copies made with the found ffmpeg (a format that this ffmpeg cannot encode is
 * skipped). For each file the click must be at 5.000 s from a start at 0 and from a start at 4.2 s, and a position
 * after the end gives zeros and the state ENDED. At the end no ffmpeg process that the feed started may run, and
 * the test removes the folder. */
#include "test.h"
#include "vis_dsp.h"
#include "vis_feed.h"

#include <math.h>
#include <stdlib.h>

#define RATE 44100
#define SECONDS 12
#define CLICK_AT 5.0
#define PI 3.14159265358979323846

static wchar_t g_ffmpeg[32768], g_dir[MAX_PATH];
static uint32_t g_pids[512];
static volatile LONG g_npids;

static void on_start(void *user, uint32_t pid) {
    (void)user;
    LONG i = InterlockedIncrement(&g_npids) - 1;
    if (i < 512) g_pids[i] = pid;
}

static void fx(wchar_t *out, const wchar_t *name) { _snwprintf(out, MAX_PATH * 2, L"%ls\\%ls", g_dir, name); }

/* Runs the found ffmpeg with arguments (each one is put in quotes). Returns the exit code, -1 when it did not run. */
static int run_ffmpeg(const wchar_t *const *args) {
    static wchar_t cl[65536];
    int n = _snwprintf(cl, 65536, L"\"%ls\" -nostdin -hide_banner -loglevel error -y", g_ffmpeg);
    for (int i = 0; args[i]; i++) n += _snwprintf(cl + n, (size_t)(65536 - n), L" \"%ls\"", args[i]);
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(g_ffmpeg, cl, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return -1;
    DWORD code = 1;
    if (WaitForSingleObject(pi.hProcess, 60000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}

static bool write_wav(const wchar_t *path) {
    int n = RATE * SECONDS;
    int16_t *s = malloc(sizeof(int16_t) * (size_t)n);
    if (!s) return false;
    for (int i = 0; i < n; i++) s[i] = (int16_t)lrint(0.1 * 32767 * sin(2 * PI * 1000 * i / RATE));
    s[(int)(CLICK_AT * RATE)] = 32767;
    uint32_t data = (uint32_t)n * 2;
    uint8_t h[44];
    memcpy(h, "RIFF", 4);
    uint32_t v = 36 + data;
    memcpy(h + 4, &v, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    v = 16; memcpy(h + 16, &v, 4);
    uint16_t w = 1; memcpy(h + 20, &w, 2);      /* PCM */
    w = 1; memcpy(h + 22, &w, 2);               /* mono */
    v = RATE; memcpy(h + 24, &v, 4);
    v = RATE * 2; memcpy(h + 28, &v, 4);
    w = 2; memcpy(h + 32, &w, 2);
    w = 16; memcpy(h + 34, &w, 2);
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &data, 4);
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    bool ok = f != INVALID_HANDLE_VALUE;
    DWORD put;
    if (ok) ok = WriteFile(f, h, 44, &put, NULL) && WriteFile(f, s, data, &put, NULL) && put == data;
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    free(s);
    return ok;
}

static VisFeed *open_feed(const wchar_t *file, double start) {
    VisSource src;
    if (!vis_ffmpeg_source(file, -1, RATE, &src)) return NULL;
    VisFeed *f = vis_feed_new(RATE);
    vis_feed_set_time(f, start);
    vis_feed_open(f, src);
    return f;
}

/* The time of the largest sample from 4.5 s to 5.5 s, after a start at start. -1 when the samples did not come. */
static double click_time(const wchar_t *file, double start, bool check_end, bool *end_ok) {
    VisFeed *f = open_feed(file, start);
    if (!f) return -1;
    double result = -1;
    vis_feed_set_time(f, start);
    if (vis_feed_wait(f, start + 0.1, 20000)) {
        vis_feed_set_time(f, CLICK_AT);
        for (int i = 0; i < 2000 && vis_feed_info(f).ring_end < CLICK_AT + 0.6; i++) {
            if (vis_feed_info(f).state != VIS_FEED_RUNNING && vis_feed_info(f).state != VIS_FEED_STARTING) break;
            Sleep(5);
        }
        static float buf[RATE];
        int real = vis_feed_window(f, CLICK_AT, buf, RATE);
        if (real == RATE) {
            int arg = 0;
            for (int i = 0; i < RATE; i++) if (fabsf(buf[i]) > fabsf(buf[arg])) arg = i;
            result = ((double)(int64_t)(CLICK_AT * RATE + 0.5) - RATE / 2 + arg) / RATE;
        } else {
            printf("    only %d of %d samples around the click\n", real, RATE);
        }
    }
    if (check_end) {
        vis_feed_set_time(f, SECONDS + 0.5);
        bool waited = vis_feed_wait(f, SECONDS + 0.5, 20000);
        float w[VIS_FFT_N];
        int real = vis_feed_window(f, SECONDS + 0.5, w, VIS_FFT_N);
        bool zeros = true;
        for (int i = 0; i < VIS_FFT_N; i++) if (w[i] != 0) zeros = false;
        *end_ok = waited && real == 0 && zeros && vis_feed_info(f).state == VIS_FEED_ENDED;
    }
    VisFeedInfo i = vis_feed_info(f);
    vis_feed_free(f);
    if (i.opens < 1) result = -1;
    return result;
}

static void check_file(const wchar_t *name, const char *label, double tolerance) {
    wchar_t path[MAX_PATH * 2];
    fx(path, name);
    bool end_ok = false;
    double t0 = click_time(path, 0, true, &end_ok);
    double t1 = click_time(path, 4.2, false, NULL);
    printf("  %-7s from 0: click at %.4f s (%.1f ms off); from 4.2 s: click at %.4f s (%.1f ms off); after the end: %s\n",
           label, t0, fabs(t0 - CLICK_AT) * 1000, t1, fabs(t1 - CLICK_AT) * 1000, end_ok ? "zeros, ENDED" : "WRONG");
    CHECK(t0 >= 0 && fabs(t0 - CLICK_AT) <= tolerance);
    CHECK(t1 >= 0 && fabs(t1 - CLICK_AT) <= tolerance);
    CHECK(end_ok);
}

/* True when the process with this id runs and is the found ffmpeg. */
static bool ffmpeg_runs(uint32_t pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!h) return false;
    bool runs = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    wchar_t image[32768];
    DWORD n = 32768;
    if (runs && QueryFullProcessImageNameW(h, 0, image, &n)) runs = _wcsicmp(image, g_ffmpeg) == 0;
    CloseHandle(h);
    return runs;
}

int main(void) {
    if (!vis_find_ffmpeg(g_ffmpeg, 32768)) {
        printf("No ffmpeg.exe was found: the test is skipped.\n");
        return 77;
    }
    printf("ffmpeg: %ls\n", g_ffmpeg);
    vis_ffmpeg_on_start(on_start, NULL);
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf(g_dir, MAX_PATH, L"%lsconq-vis-%lu", tmp, GetCurrentProcessId());
    fx_remove_tree(g_dir);
    CreateDirectoryW(g_dir, NULL);

    wchar_t wav[MAX_PATH * 2];
    fx(wav, L"tone.wav");
    CHECK(write_wav(wav));

    printf("files\n");
    check_file(L"tone.wav", "WAV", 0.005);

    static const struct { const wchar_t *name; const char *label; const wchar_t *codec, *rate; double tol; } fmts[] = {
        { L"tone.flac", "FLAC", L"flac", NULL, 0.005 },
        { L"tone.mp3", "MP3", L"libmp3lame", L"192k", 0.030 },
        { L"tone.m4a", "M4A", L"aac", L"160k", 0.030 },
        { L"tone.opus", "Opus", L"libopus", L"128k", 0.030 },
    };
    for (int i = 0; i < 4; i++) {
        wchar_t out[MAX_PATH * 2];
        fx(out, fmts[i].name);
        const wchar_t *args[8] = { L"-i", wav, L"-c:a", fmts[i].codec };
        int n = 4;
        if (fmts[i].rate) args[n++] = L"-b:a", args[n++] = fmts[i].rate;
        args[n++] = out;
        args[n] = NULL;
        if (run_ffmpeg(args) != 0 || GetFileAttributesW(out) == INVALID_FILE_ATTRIBUTES) {
            printf("  %-7s this ffmpeg cannot encode it: skipped\n", fmts[i].label);
            continue;
        }
        check_file(fmts[i].name, fmts[i].label, fmts[i].tol);
    }

    printf("names\n");
    wchar_t odd[MAX_PATH * 2];
    fx(odd, L"a b & (1) \x00dcn\x00efc\x00f6d\x00e9 \x65e5\x672c.wav");
    CHECK(CopyFileW(wav, odd, FALSE));
    check_file(L"a b & (1) \x00dcn\x00efc\x00f6d\x00e9 \x65e5\x672c.wav", "Unicode", 0.005);

    printf("not audio\n");
    wchar_t fake[MAX_PATH * 2];
    fx(fake, L"not audio.mp3");
    {
        HANDLE h = CreateFileW(fake, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        DWORD put;
        const char *text = "This is a text file, not a sound file.\r\n";
        for (int i = 0; i < 50 && h != INVALID_HANDLE_VALUE; i++) WriteFile(h, text, (DWORD)strlen(text), &put, NULL);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    VisFeed *f = open_feed(fake, 0);
    CHECK(f != NULL);
    bool waited = vis_feed_wait(f, 0.5, 20000);
    VisFeedInfo info = vis_feed_info(f);
    printf("  a text file with the extension .mp3: state %d (FAILED is %d)\n", info.state, VIS_FEED_FAILED);
    CHECK(!waited && info.state == VIS_FEED_FAILED);
    vis_feed_free(f);

    printf("processes\n");
    int left = 0;
    LONG started = g_npids;
    for (LONG i = 0; i < started && i < 512; i++) if (ffmpeg_runs(g_pids[i])) left++;
    printf("  the feed started %ld ffmpeg processes; %d of them still run\n", started, left);
    CHECK(started > 0);
    CHECK(left == 0);

    fx_remove_tree(g_dir);
    CHECK(GetFileAttributesW(g_dir) == INVALID_FILE_ATTRIBUTES);
    return TEST_EXIT();
}
