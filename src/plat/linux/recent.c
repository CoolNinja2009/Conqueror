/* recent.c: the files that programs opened lately (plat_shell_recent): recently-used.xbel, which GTK and Qt programs write. */
#include "../plat_shell.h"
#include "linux.h"

#include <stdlib.h>

typedef struct One { char *path; uint64_t at; } One;

/* The value of an attribute of the tag that begins at t and ends at end, with its XML names read. */
static bool attribute(const char *t, const char *end, const char *name, char *out, size_t cap) {
    char find[40];
    snprintf(find, sizeof find, " %s=\"", name);
    const char *a = memmem(t, (size_t)(end - t), find, strlen(find));
    if (!a) return false;
    size_t n = 0;
    for (a += strlen(find); a < end && *a != '"' && n + 1 < cap; a++) {
        static const struct { const char *x; char c; } name_of[] = { { "&amp;", '&' }, { "&apos;", '\'' }, { "&quot;", '"' }, { "&lt;", '<' }, { "&gt;", '>' } };
        char c = *a;
        for (size_t i = 0; c == '&' && i < 5; i++)
            if (!strncmp(a, name_of[i].x, strlen(name_of[i].x))) { c = name_of[i].c; a += strlen(name_of[i].x) - 1; break; }
        out[n++] = c;
    }
    out[n] = 0;
    return a < end && *a == '"';
}
static int hex(char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }
/* "file:///home/a%20b" or "file://host/..." to a path (free it) */
static char *path_of(const char *url) {
    const char *p = strchr(url + 7, '/');
    char *out = p ? malloc(strlen(p) + 1) : NULL;
    size_t n = 0;
    for (; out && *p; p++) {
        if (*p == '%' && hex(p[1]) >= 0 && hex(p[2]) >= 0) { out[n++] = (char)(hex(p[1]) * 16 + hex(p[2])); p += 2; }
        else out[n++] = *p;
    }
    if (out) out[n] = 0;
    return out;
}
static int newest(const void *a, const void *b) {
    uint64_t x = ((const One *)a)->at, y = ((const One *)b)->at;
    return x < y ? 1 : x > y ? -1 : 0;
}

void plat_shell_recent(int max, void (*fn)(void *ctx, const PlatChar *path, uint64_t at), void *ctx) {
    char f[PATH_MAX], file[PATH_MAX + 24], href[PATH_MAX * 3], when[64];
    px_xdg("XDG_DATA_HOME", ".local/share", f, sizeof f);
    snprintf(file, sizeof file, "%s/recently-used.xbel", f);
    FILE *in = fopen(file, "re");
    if (!in) return;
    char *text = NULL;
    size_t got = 0;
    if (getdelim(&text, &got, 0, in) < 0) { free(text); fclose(in); return; }
    fclose(in);
    One *all = NULL;
    int n = 0, cap = 0;
    for (char *t = text; (t = strstr(t, "<bookmark ")) != NULL; t++) {
        char *end = strchr(t, '>'), *p;
        struct tm tm = { 0 };
        if (!end) break;
        if (!attribute(t, end, "href", href, sizeof href) || strncmp(href, "file://", 7)) continue;
        if ((!attribute(t, end, "visited", when, sizeof when) && !attribute(t, end, "modified", when, sizeof when)) || !strptime(when, "%Y-%m-%dT%H:%M:%S", &tm)) continue;
        if (n == cap) {
            One *m = realloc(all, sizeof *m * (size_t)(cap = cap ? cap * 2 : 64));
            if (!m) break;
            all = m;
        }
        if ((p = path_of(href)) != NULL) all[n++] = (One){ p, px_filetime(timegm(&tm), 0) };
    }
    free(text);
    if (n) qsort(all, (size_t)n, sizeof *all, newest);
    for (int i = 0; i < n; i++) {
        struct stat st;
        PlatChar *w;
        if (max > 0 && stat(all[i].path, &st) == 0 && S_ISREG(st.st_mode) && (w = px_wide(all[i].path)) != NULL) { fn(ctx, w, all[i].at); free(w); max--; }
        free(all[i].path);
    }
    free(all);
}
