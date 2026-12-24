/* test_source_paths: no program holds a folder of the computer that built it (cmake/source_paths.cmake).
 *
 *     test_source_paths <list> <program>...
 *
 * <list> has one folder on each line, in UTF-8, with a / at its end. The test looks for each folder in each program, as
 * ASCII or UTF-8 and as UTF-16. The case of ASCII letters and the direction of the slashes do not count. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_NEEDLES = 128, MAX_NEEDLE = 2048, SHOWN = 5 };

typedef struct {
    unsigned char bytes[MAX_NEEDLE];
    size_t len;
    int wide;
} Needle;

static Needle needles[MAX_NEEDLES];
static int needle_count;

static unsigned char fold(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return (unsigned char)(c - 'A' + 'a');
    return c == '\\' ? '/' : c;
}

/* Adds the folder two times: as its UTF-8 bytes and as UTF-16LE. */
static void add_folder(const char *folder) {
    size_t len = strlen(folder);
    if (!len || len * 2 > MAX_NEEDLE || needle_count + 2 > MAX_NEEDLES) return;
    /* "/src/" is too short to tell a path from other text. Its subfolders are in the list too. */
    if (folder[0] == '/' && strchr(folder + 1, '/') == folder + len - 1) return;
    Needle *narrow = &needles[needle_count++], *wide = &needles[needle_count++];
    narrow->wide = 0;
    wide->wide = 1;
    narrow->len = len;
    wide->len = 0;
    for (size_t i = 0; i < len; i++) narrow->bytes[i] = fold((unsigned char)folder[i]);
    for (size_t i = 0; i < len;) {
        unsigned char c = (unsigned char)folder[i];
        int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        unsigned long cp = more ? c & (0x3Fu >> more) : c;
        for (i++; more && i < len; more--, i++) cp = cp << 6 | ((unsigned char)folder[i] & 0x3F);
        unsigned units[2] = { (unsigned)cp, 0 };
        int n = 1;
        if (cp > 0xFFFF) {
            units[0] = 0xD800u + (unsigned)((cp - 0x10000) >> 10);
            units[1] = 0xDC00u + (unsigned)((cp - 0x10000) & 0x3FF);
            n = 2;
        }
        for (int u = 0; u < n; u++) {
            wide->bytes[wide->len++] = fold((unsigned char)(units[u] & 0xFF));
            wide->bytes[wide->len++] = fold((unsigned char)(units[u] >> 8));
        }
    }
}

/* The number of places in data that start with a folder. It prints the first SHOWN of them when show is set. */
static int find_folders(const unsigned char *data, size_t size, int show) {
    unsigned char *low = malloc(size ? size : 1);
    if (!low) return -1;
    for (size_t i = 0; i < size; i++) low[i] = fold(data[i]);
    unsigned char first[256] = { 0 };
    for (int n = 0; n < needle_count; n++) first[needles[n].bytes[0]] = 1;
    int hits = 0;
    for (size_t i = 0; i < size; i++) {
        if (!first[low[i]]) continue;
        for (int n = 0; n < needle_count; n++) {
            const Needle *q = &needles[n];
            if (q->len > size - i || memcmp(low + i, q->bytes, q->len)) continue;
            if (show && hits < SHOWN) {
                char text[200];
                size_t out = 0, step = q->wide ? 2 : 1;
                for (size_t at = i; at < size && out < sizeof text - 1 && data[at] >= 0x20 && data[at] < 0x7F; at += step)
                    text[out++] = (char)data[at];
                text[out] = 0;
                printf("    %s%s\n", q->wide ? "(UTF-16) " : "", text);
            }
            hits++;
            i += q->len - 1;
            break;
        }
    }
    free(low);
    return hits;
}

static unsigned char *read_all(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    unsigned char *data = NULL;
    long n = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    if (n > 0 && !fseek(f, 0, SEEK_SET)) {
        data = malloc((size_t)n);
        if (data && fread(data, 1, (size_t)n, f) != (size_t)n) { free(data); data = NULL; }
    }
    fclose(f);
    if (data) *size = (size_t)n;
    return data;
}

/* The search finds what it must: a check that finds nothing could be a check that looks at nothing. */
static int self_check(void) {
    static const char narrow[] = "xx C:\\Users\\Someone\\code\\a.c";
    static const char wide[] = "x\0C\0:\0/\0u\0s\0e\0r\0s\0/\0s\0o\0m\0e\0o\0n\0e\0/\0";
    add_folder("c:/users/someone/");
    int ok = find_folders((const unsigned char *)narrow, sizeof narrow - 1, 0) == 1 &&
             find_folders((const unsigned char *)wide, sizeof wide - 1, 0) == 1 &&
             find_folders((const unsigned char *)"c:/users/some/a.c", 17, 0) == 0;
    needle_count = 0;
    add_folder("/src/");
    ok = ok && needle_count == 0;
    return ok;
}

int main(int argc, char **argv) {
    if (!self_check()) { printf("FAIL the search itself is wrong\n"); return 1; }
    if (argc < 3) { printf("usage: test_source_paths <list> <program>...\n"); return 1; }
    FILE *list = fopen(argv[1], "rb");
    if (!list) { printf("FAIL %s cannot be read\n", argv[1]); return 1; }
    char line[MAX_NEEDLE];
    while (fgets(line, sizeof line, list)) {
        line[strcspn(line, "\r\n")] = 0;
        add_folder(line);
    }
    fclose(list);
    if (!needle_count) { printf("FAIL no folder to look for in %s\n", argv[1]); return 1; }

    int failed = 0;
    for (int a = 2; a < argc; a++) {
        size_t size = 0;
        unsigned char *data = read_all(argv[a], &size);
        if (!data) { printf("FAIL %s cannot be read\n", argv[a]); failed++; continue; }
        int hits = find_folders(data, size, 0);
        if (hits) {
            printf("FAIL %s: %d paths of this computer\n", argv[a], hits);
            find_folders(data, size, 1);
            failed++;
        }
        free(data);
    }
    printf("%d programs, %d failed\n", argc - 2, failed);
    return failed ? 1 : 0;
}
