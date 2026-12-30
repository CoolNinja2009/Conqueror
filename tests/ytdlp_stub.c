/* ytdlp_stub.c: a test program in the place of yt-dlp for test_covers.c and tools/test_player.py (the variable CONQUEROR_YTDLP names it). It has
 * no network. The folder YTDLP_STUB_DIR holds its answers:
 *   search.json   for a search      <ID>.json   for an upload. A missing file: "Video unavailable", exit 1
 *   bot, offline  (files) the errors of YouTube, exit 1      wait   (file) it waits 20 seconds first
 *   calls.txt     it adds one line for each call: the address, or "bad: <why>" when an option is wrong, exit 9 */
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

static int fail(const char *text) { fprintf(stderr, "ERROR: [youtube] %s\n", text); return 1; }

int main(int argc, char **argv) {
    const char *why = NULL, *url = argv[argc - 1], *id = strstr(url, "watch?v=");
    int config = 0, cache = 0, json = 0, end = 0;
    dir = getenv("YTDLP_STUB_DIR");
    if (!dir) return 9;
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    for (int i = 1; i < argc - 1; i++) {
        if (!strncmp(argv[i], "--cookies", 9)) why = "cookies";
        config |= !strcmp(argv[i], "--ignore-config");
        cache |= !strcmp(argv[i], "--no-cache-dir");
        json |= !strcmp(argv[i], "-J");
        end |= !strcmp(argv[i], "--");
    }
    if (!config) why = "it reads the configuration";
    else if (!cache) why = "it writes a cache";
    else if (!json) why = "it downloads";
    else if (!end) why = "the address can be an option";
    FILE *log = file("calls.txt", "ab");
    if (log) {
        if (why) fprintf(log, "bad: %s\n", why);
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
    char name[64];
    snprintf(name, sizeof name, "%.11s.json", id ? id + 8 : "search");
    FILE *f = file(name, "rb");
    if (!f) return fail("x: Video unavailable");
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) fwrite(buf, 1, n, stdout);
    fclose(f);
    return 0;
}
