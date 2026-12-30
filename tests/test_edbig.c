/* The reader of the large-file view (src/ed/edbig.c): a generated 40 MB file with mixed line endings (LF, CRLF and
 * a lone CR) and known line numbers. It checks the line count, the text of the lines near the index points and of
 * random lines, the last line without a line ending, UTF-16 LE text, a 1 MB line (cut at 4,096 bytes with the right
 * full length), a cut that never splits a character, find (match case on and off), the copy of a line, a binary
 * sample, and the cancel during the scan (it stops within 200 ms and no handle stays).
 *
 * Fixtures only under %TEMP%\Conqueror-edbig-<pid>. */
#include "test.h"
#include "edbig.h"

#include <stdlib.h>

#define BIG_MB   40
#define WAIT_MS  20000

static const char ALPHA[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWX";   /* 50 characters */

/* The text of line n of the mixed file, and its ending: 0 LF, 1 CRLF, 2 CR. */
static int mixed_line(uint32_t n, char *out) {
    int k = sprintf(out, "L%08u ", n);
    int extra = (int)(n % 50);
    memcpy(out + k, ALPHA, (size_t)extra);
    k += extra;
    out[k] = 0;
    return k;
}

static bool write_bytes(const wchar_t *path, const void *data, size_t n) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    const char *p = data;
    bool ok = true;
    while (ok && n) {
        DWORD part = n > (1u << 24) ? (1u << 24) : (DWORD)n, w = 0;
        ok = WriteFile(h, p, part, &w, NULL) && w == part;
        p += part;
        n -= part;
    }
    CloseHandle(h);
    return ok;
}

/* Writes the mixed file. Returns the number of lines (the last line has no line ending). */
static uint32_t make_mixed(const wchar_t *path) {
    size_t cap = (size_t)BIG_MB * 1024 * 1024 + 256, len = 0;
    char *buf = malloc(cap);
    if (!buf) return 0;
    uint32_t n = 0;
    for (;;) {
        char line[96];
        int k = mixed_line(n, line);
        if (len + (size_t)k + 2 > cap - 128) {
            memcpy(buf + len, line, (size_t)k);   /* the last line: no line ending */
            len += (size_t)k;
            n++;
            break;
        }
        memcpy(buf + len, line, (size_t)k);
        len += (size_t)k;
        static const char *const ends[3] = { "\n", "\r\n", "\r" };
        const char *e = ends[n % 3];
        memcpy(buf + len, e, strlen(e));
        len += strlen(e);
        n++;
    }
    bool ok = write_bytes(path, buf, len);
    free(buf);
    return ok ? n : 0;
}

static void info_of(EdBig *b, EdBigInfo *i) { edbig_info(b, i); }

/* Waits until the index is done. */
static bool wait_done(EdBig *b, EdBigInfo *i) {
    ULONGLONG start = GetTickCount64();
    for (;;) {
        info_of(b, i);
        if (i->done || i->failed) return i->done;
        if (GetTickCount64() - start > WAIT_MS) return false;
        Sleep(2);
    }
}

static bool wait_ready(EdBig *b, EdBigInfo *i) {
    ULONGLONG start = GetTickCount64();
    for (;;) {
        info_of(b, i);
        if (i->ready || i->failed) return i->ready;
        if (GetTickCount64() - start > WAIT_MS) return false;
        Sleep(1);
    }
}

/* One line, with a wait for the worker. */
static int get_line(EdBig *b, uint64_t line, char *out, uint64_t *full) {
    edbig_want(b, line, 1);
    ULONGLONG start = GetTickCount64();
    for (;;) {
        int r = edbig_line(b, line, out, ED_BIG_TEXT + 1, full);
        if (r != ED_BIG_WAIT) return r;
        if (GetTickCount64() - start > WAIT_MS) return ED_BIG_WAIT;
        Sleep(0);
    }
}

static EdBigFind wait_find(EdBig *b, EdBigInfo *i) {
    ULONGLONG start = GetTickCount64();
    for (;;) {
        info_of(b, i);
        if (i->find != ED_BIG_FIND_RUNNING) return i->find;
        if (GetTickCount64() - start > WAIT_MS) return ED_BIG_FIND_RUNNING;
        Sleep(1);
    }
}

static double now_ms(void) {
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

static wchar_t mixed_path[MAX_PATH * 2];
static uint32_t mixed_lines;

TEST(mixed_file) {
    fx_path(mixed_path, L"mixed.log");
    mixed_lines = make_mixed(mixed_path);
    CHECK(mixed_lines > 1000000);
    double t0 = now_ms();
    EdBig *b = edbig_open(mixed_path, NULL, NULL);
    CHECK(b != NULL);
    if (!b) return;
    /* the first rows: the lines of a screen, as the view asks for them */
    edbig_want(b, 0, 60);
    char text[ED_BIG_TEXT + 1], want[128];
    uint64_t full = 0;
    double first = -1;
    for (;;) {
        bool all = true;
        for (int i = 0; i < 60 && all; i++) all = edbig_line(b, (uint64_t)i, text, sizeof text, &full) >= 0;
        if (all) { first = now_ms() - t0; break; }
        if (now_ms() - t0 > WAIT_MS) break;
        Sleep(0);
    }
    printf("  the first 60 lines after %.1f ms\n", first);
    CHECK(first >= 0 && first < 1000);
    EdBigInfo in;
    double t1 = now_ms();
    CHECK(wait_done(b, &in));
    printf("  the index of %u lines (%.1f MB) after %.1f ms more\n", mixed_lines, (double)in.size / 1048576.0,
           now_ms() - t1);
    CHECK(in.lines == mixed_lines);
    CHECK(in.eol == ED_EOL_MIXED);
    CHECK(in.encoding == ED_ENC_UTF8 && !in.bom && !in.binary && !in.failed);
    CHECK(in.scanned == in.size);

    /* the lines near the index points, the last lines, and random lines */
    uint64_t lines[96];
    int n = 0;
    uint64_t points[] = { 0, 1, 2, 3, 1022, 1023, 1024, 1025, 2047, 2048, 2049, 4095, 4096, 4097, 500 * 1024 - 1,
                          500 * 1024, 500 * 1024 + 1, 1000 * 1024 - 1, 1000 * 1024, mixed_lines - 2, mixed_lines - 1 };
    for (size_t i = 0; i < sizeof points / sizeof points[0]; i++) lines[n++] = points[i];
    uint32_t seed = 12345;
    while (n < 96) {
        seed = seed * 1103515245u + 12345u;
        lines[n++] = (seed >> 8) % mixed_lines;
    }
    int bad = 0;
    for (int i = 0; i < n; i++) {
        int k = mixed_line((uint32_t)lines[i], want);
        int r = get_line(b, lines[i], text, &full);
        if (r != k || strcmp(text, want) != 0 || full != (uint64_t)k) {
            if (bad++ < 5) printf("  line %llu: got %d \"%s\" (full %llu), want \"%s\"\n", (unsigned long long)lines[i], r,
                                  r >= 0 ? text : "", (unsigned long long)full, want);
        }
    }
    CHECK(bad == 0);
    /* a line after the end of the file is not given */
    edbig_want(b, mixed_lines, 1);
    Sleep(50);
    CHECK(edbig_line(b, mixed_lines, text, sizeof text, NULL) == ED_BIG_WAIT);

    /* find: forward from a line, match case on and off */
    CHECK(edbig_find(b, "L00500000 ", true, 0) != 0);
    CHECK(wait_find(b, &in) == ED_BIG_FIND_FOUND && in.find_line == 500000);
    edbig_find(b, "l00500000 ", false, 0);
    CHECK(wait_find(b, &in) == ED_BIG_FIND_FOUND && in.find_line == 500000);
    edbig_find(b, "l00500000 ", true, 0);
    CHECK(wait_find(b, &in) == ED_BIG_FIND_NOT_FOUND);
    edbig_find(b, "L00500000 ", true, 500001);
    CHECK(wait_find(b, &in) == ED_BIG_FIND_NOT_FOUND);
    edbig_find(b, "L00777777 abcdefghijklmnopqrstuvwxyzA", true, 1000);
    CHECK(wait_find(b, &in) == ED_BIG_FIND_FOUND && in.find_line == 777777);
    /* the last line, which has no line ending */
    char last[96];
    mixed_line(mixed_lines - 1, last);
    edbig_find(b, last, true, mixed_lines - 5);
    CHECK(wait_find(b, &in) == ED_BIG_FIND_FOUND && in.find_line == mixed_lines - 1);
    /* a match right after a lone CR (n % 3 == 2) */
    mixed_line(900002, want);
    edbig_find(b, want, true, 900000);
    CHECK(wait_find(b, &in) == ED_BIG_FIND_FOUND && in.find_line == 900002);
    /* stop */
    edbig_find(b, "zz-not-in-the-file", true, 0);
    edbig_find_stop(b);
    EdBigFind st = wait_find(b, &in);
    CHECK(st == ED_BIG_FIND_STOPPED || st == ED_BIG_FIND_NOT_FOUND);
    CHECK(edbig_find(b, "", true, 0) == 0);
    CHECK(edbig_find(b, "a\nb", true, 0) == 0);

    /* copy */
    edbig_copy(b, 1234);
    char *c = NULL;
    size_t clen = 0;
    uint64_t cline = 0;
    bool cut = true, failed = true;
    for (int i = 0; i < 2000 && !c; i++) { c = edbig_take_copy(b, &clen, &cline, &cut, &failed); if (!c) Sleep(1); }
    mixed_line(1234, want);
    CHECK(c && !strcmp(c, want) && clen == strlen(want) && cline == 1234 && !cut && !failed);
    free(c);
    edbig_close(b);
}

/* A cancel during the scan: the close stops the worker within 200 ms, and no handle stays (a rename works). */
TEST(cancel) {
    EdBig *b = edbig_open(mixed_path, NULL, NULL);
    CHECK(b != NULL);
    if (!b) return;
    EdBigInfo in;
    CHECK(wait_ready(b, &in));
    info_of(b, &in);
    bool running = !in.done;
    double t0 = now_ms();
    edbig_close(b);
    double ms = now_ms() - t0;
    printf("  close after %.2f ms (the scan was %s, %.1f %% read)\n", ms, running ? "running" : "done",
           in.size ? 100.0 * (double)in.scanned / (double)in.size : 0.0);
    CHECK(running);
    CHECK(ms < 200);
    wchar_t moved[MAX_PATH * 2];
    fx_path(moved, L"mixed-renamed.log");
    CHECK(MoveFileW(mixed_path, moved));
    CHECK(MoveFileW(moved, mixed_path));
}

/* UTF-16 LE with a BOM and CRLF: the text in UTF-8, the empty last line after the last line ending, find. */
TEST(utf16) {
    wchar_t path[MAX_PATH * 2];
    fx_path(path, L"utf16.txt");
    const uint32_t count = 70000;
    size_t cap = (size_t)count * 64 + 16, n = 0;
    uint8_t *buf = malloc(cap);
    if (!buf) { CHECK(false); return; }
    buf[n++] = 0xFF;
    buf[n++] = 0xFE;
    for (uint32_t i = 0; i < count; i++) {
        wchar_t w[48];
        int k = _snwprintf(w, 48, L"Zeile %06u äöü € \U0001D11E\r\n", i);
        for (int j = 0; j < k; j++) {
            uint32_t u = (uint32_t)w[j];
            if (u > 0xFFFF) {                 /* a wchar_t of 32 bits */
                uint32_t hi = 0xD800 + ((u - 0x10000) >> 10);
                buf[n++] = (uint8_t)(hi & 0xFF);
                buf[n++] = (uint8_t)(hi >> 8);
                w[j] = (wchar_t)(0xDC00 + ((u - 0x10000) & 0x3FF));
            }
            buf[n++] = (uint8_t)(w[j] & 0xFF); buf[n++] = (uint8_t)(w[j] >> 8);
        }
    }
    CHECK(write_bytes(path, buf, n));
    free(buf);
    EdBig *b = edbig_open(path, NULL, NULL);
    CHECK(b != NULL);
    if (!b) return;
    EdBigInfo in;
    CHECK(wait_done(b, &in));
    CHECK(in.encoding == ED_ENC_UTF16LE && in.bom);
    CHECK(in.eol == ED_EOL_CRLF);
    CHECK(in.lines == count + 1);   /* the text ends with a line ending: an empty last line */
    char text[ED_BIG_TEXT + 1], want[96];
    uint64_t full = 0;
    uint64_t pick[] = { 0, 1023, 1024, 1025, 65535, count - 1 };
    for (size_t i = 0; i < sizeof pick / sizeof pick[0]; i++) {
        snprintf(want, sizeof want, "Zeile %06u \xC3\xA4\xC3\xB6\xC3\xBC \xE2\x82\xAC \xF0\x9D\x84\x9E", (unsigned)pick[i]);
        int r = get_line(b, pick[i], text, &full);
        CHECK(r == (int)strlen(want) && !strcmp(text, want) && full == strlen(want));
    }
    CHECK(get_line(b, count, text, &full) == 0 && full == 0);
    edbig_find(b, "Zeile 012345 \xC3\xA4", true, 0);
    CHECK(wait_find(b, &in) == ED_BIG_FIND_FOUND && in.find_line == 12345);
    edbig_find(b, "ZEILE 054321", false, 100);
    CHECK(wait_find(b, &in) == ED_BIG_FIND_FOUND && in.find_line == 54321);
    edbig_close(b);
}

/* A line of 1 MB: the text is cut at 4,096 bytes and the full length is right. Cuts never split a character. */
TEST(long_lines) {
    wchar_t path[MAX_PATH * 2];
    fx_path(path, L"long-line.txt");
    size_t mb = 1024 * 1024, n = 0;
    char *buf = malloc(mb + 64 + 3 * 6000);
    if (!buf) { CHECK(false); return; }
    n += (size_t)sprintf(buf, "short\n");
    memset(buf + n, 'x', mb);
    n += mb;
    buf[n++] = '\n';
    for (int i = 0; i < 2000; i++) { memcpy(buf + n, "\xE2\x82\xAC", 3); n += 3; }   /* 2,000 x U+20AC */
    buf[n++] = '\n';
    memcpy(buf + n, "end", 3);
    n += 3;
    CHECK(write_bytes(path, buf, n));
    free(buf);
    EdBig *b = edbig_open(path, NULL, NULL);
    CHECK(b != NULL);
    if (!b) return;
    EdBigInfo in;
    CHECK(wait_done(b, &in));
    CHECK(in.lines == 4 && in.eol == ED_EOL_LF && in.encoding == ED_ENC_UTF8);
    char text[ED_BIG_TEXT + 1];
    uint64_t full = 0;
    CHECK(get_line(b, 0, text, &full) == 5 && !strcmp(text, "short"));
    int r = get_line(b, 1, text, &full);
    bool all_x = r == ED_BIG_TEXT;
    for (int i = 0; all_x && i < r; i++) all_x = text[i] == 'x';
    CHECK(all_x && full == mb);
    r = get_line(b, 2, text, &full);
    CHECK(r == 4095 && full == 6000);   /* 1,365 whole characters of 3 bytes */
    CHECK(get_line(b, 3, text, &full) == 3 && !strcmp(text, "end") && full == 3);
    /* the copy of the 1 MB line: all of it */
    edbig_copy(b, 1);
    char *c = NULL;
    size_t clen = 0;
    bool cut = true, failed = true;
    for (int i = 0; i < 5000 && !c; i++) { c = edbig_take_copy(b, &clen, NULL, &cut, &failed); if (!c) Sleep(1); }
    CHECK(c && clen == mb && !cut && !failed);
    free(c);
    edbig_find(b, "end", true, 2);
    CHECK(wait_find(b, &in) == ED_BIG_FIND_FOUND && in.find_line == 3);
    edbig_close(b);
}

/* A sample with zero bytes is binary; a file that is not there fails. */
TEST(binary_and_missing) {
    wchar_t path[MAX_PATH * 2];
    fx_path(path, L"binary.bin");
    uint8_t data[4096];
    for (int i = 0; i < (int)sizeof data; i++) data[i] = (uint8_t)(i * 7);
    CHECK(write_bytes(path, data, sizeof data));
    EdBig *b = edbig_open(path, NULL, NULL);
    EdBigInfo in;
    CHECK(b && wait_ready(b, &in) && in.binary);
    edbig_close(b);
    fx_path(path, L"not-there.txt");
    b = edbig_open(path, NULL, NULL);
    CHECK(b != NULL);
    if (b) {
        ULONGLONG start = GetTickCount64();
        do { info_of(b, &in); Sleep(1); } while (!in.failed && !in.ready && GetTickCount64() - start < 2000);
        CHECK(in.failed && !in.ready);
        edbig_close(b);
    }
}

/* An ANSI line of more than one read block: the full length comes from later parts, the text is still its start. */
TEST(ansi_long_line) {
    uint32_t cp = plat_ansi_code_page();
    if (cp == 65001 || cp == 932 || cp == 936 || cp == 949 || cp == 950) return;
    size_t n = 200000;
    char *s = malloc(n), text[ED_BIG_TEXT + 1];
    memset(s, 'z', n);
    memcpy(s, "start\xE9", 6);
    for (size_t i = 6; i < 5000; i++) s[i] = 'a';
    wchar_t path[MAX_PATH * 2];
    fx_path(path, L"ansi.txt");
    CHECK(write_bytes(path, s, n));
    EdBig *b = edbig_open(path, NULL, NULL);
    EdBigInfo in;
    uint64_t full = 0;
    CHECK(b && wait_done(b, &in) && in.encoding == ED_ENC_ANSI);
    int len = get_line(b, 0, text, &full);
    CHECK(len == ED_BIG_TEXT && !strncmp(text, "start", 5) && text[len - 1] == 'a');
    CHECK(full >= n);
    edbig_close(b);
    free(s);
}

int main(void) {
    fx_begin(L"edbig");
    RUN(mixed_file);
    RUN(cancel);
    RUN(utf16);
    RUN(long_lines);
    RUN(ansi_long_line);
    RUN(binary_and_missing);
    fx_end();
    return TEST_EXIT();
}
