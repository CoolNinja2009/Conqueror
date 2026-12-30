/* ytdlp_stub.c: a test program in the place of yt-dlp for test_covers.c and tools/test_player.py (the variable CONQUEROR_YTDLP names it). It has
 * no network. The folder YTDLP_STUB_DIR holds its answers:
 *   search.json   for a search      <ID>.json   for an upload. A missing file: "Video unavailable", exit 1
 *   <ID>.<language>.vtt   the subtitles that a person made. Without the file, it writes none and has no error
 *   bot, offline  (files) the errors of YouTube, exit 1      wait   (file) it waits 20 seconds first
 *   calls.txt     it adds one line for each call: the address ("words <language> " comes before it for subtitles), or "bad: <why>" when an option is wrong, exit 9 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

static const char *dir;

static FILE *file(const char *name, const char *mode) {
    char path[2048];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    return fopen(path, mode);
}

static int there(const char *name) {
    FILE *f = file(name, "rb");
    if (f) fclose(f);
    return f != NULL;
}

/* What yt-dlp makes of its template: "%%" is "%". */
static int write_words(const char *form, const char *id, const char *lang) {
    char path[4096], name[64], buf[4096];
    size_t n = 0;
    for (const char *c = form; *c && n + 40 < sizeof path; c++) {
        if (*c == '%' && *++c != '%') return 9;
        path[n++] = *c;
    }
    snprintf(path + n, sizeof path - n, ".%s.vtt", lang);
    snprintf(name, sizeof name, "%.11s.%s.vtt", id, lang);
    FILE *f = file(name, "rb"), *to = f ? fopen(path, "wb") : NULL;
    for (size_t k; to && (k = fread(buf, 1, sizeof buf, f)) > 0;) fwrite(buf, 1, k, to);
    if (f) fclose(f);
    if (to) fclose(to);
    return f && !to ? 9 : 0;
}

static int fail(const char *text) { fprintf(stderr, "ERROR: [youtube] %s\n", text); return 1; }

int main(int argc, char **argv) {
    const char *why = NULL, *url = argv[argc - 1], *id = strstr(url, "watch?v="), *lang = NULL, *form = NULL;
    int config = 0, cache = 0, json = 0, end = 0, words = 0, skip = 0;
    dir = getenv("YTDLP_STUB_DIR");
    if (!dir) return 9;
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    for (int i = 1; i < argc - 1; i++) {
        if (!strncmp(argv[i], "--cookies", 9)) why = "cookies";
        config |= !strcmp(argv[i], "--ignore-config");
        cache |= !strcmp(argv[i], "--no-cache-dir");
        if (!strncmp(argv[i], "--write-auto", 12)) why = "words of a program";
        json |= !strcmp(argv[i], "-J");
        words |= !strcmp(argv[i], "--write-subs");
        skip |= !strcmp(argv[i], "--skip-download");
        if (!strcmp(argv[i], "--sub-langs")) lang = argv[i + 1];
        if (!strcmp(argv[i], "-o")) form = argv[i + 1];
        end |= !strcmp(argv[i], "--");
    }
    if (!config) why = "it reads the configuration";
    else if (!cache) why = "it writes a cache";
    else if (!json && !(words && skip && lang && form && id)) why = "it downloads";
    else if (!end) why = "the address can be an option";
    FILE *log = file("calls.txt", "ab");
    if (log) {
        if (why) fprintf(log, "bad: %s\n", why);
        else if (words) fprintf(log, "words %s %s\n", lang, url);
        else fprintf(log, "%s\n", url);
        fclose(log);
    }
    if (why) return 9;
    if (there("wait")) {
#ifdef _WIN32
        Sleep(20000);
#else
        sleep(20);
#endif
    }
    if (there("bot")) return fail("x: Sign in to confirm you're not a bot.");
    if (there("offline")) return fail("x: Unable to download webpage: getaddrinfo failed");
    if (words) return write_words(form, id + 8, lang);
    char name[64];
    snprintf(name, sizeof name, "%.11s.json", id ? id + 8 : "search");
    FILE *f = file(name, "rb");
    if (!f) return fail("x: Video unavailable");
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) fwrite(buf, 1, n, stdout);
    fclose(f);
    return 0;
}
