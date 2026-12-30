/* The editor's file model (src/ed/edfile.c, src/ed/edtext.c) and the hex reader (src/ed/edhex.c): the
 * classification table, the encodings and line endings (load, then save without a change gives the same bytes),
 * the mixed line-ending map, the read-only proofs, each way a save can fail (the original bytes and the text stay),
 * a crash during the save (a child process that is killed), the attributes and streams that a save keeps, a
 * symbolic link, a cancelled load ticket, the indentation, and the hex rows.
 *
 * Fixtures only under %TEMP%\Conqueror-edfile-<pid>. When CONQ_TEXT_FIXTURE names a folder from
 * tools/make_text_fixture.ps1, each file there is also loaded, and each file that can be saved is copied and saved
 * without a change.
 *
 * "test_edfile --child-save <path> <seed>" is the child of the crash test: it saves two texts in turn, without
 * end, until the parent kills it. */
#include "test.h"
#ifndef _WIN32
#include <sys/xattr.h>
#endif
#include "edfile.h"
#include "edhex.h"

#include <aclapi.h>
#ifndef _WIN32
#include <sys/xattr.h>
#endif
#include <stdlib.h>
#undef small   /* rpcndr.h (through aclapi.h) defines it; the loader test uses the name */

#pragma comment(lib, "advapi32.lib")

/* ---- helpers --------------------------------------------------------------------------------------------------- */

static bool write_bytes(const wchar_t *path, const void *data, size_t n) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0;
    BOOL ok = n == 0 || WriteFile(h, data, (DWORD)n, &w, NULL);
    CloseHandle(h);
    return ok && w == n;
}

static char *read_bytes(const wchar_t *path, size_t *n) {
    *n = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER size;
    GetFileSizeEx(h, &size);
    char *b = malloc((size_t)size.QuadPart + 1);
    DWORD got = 0;
    if (b && size.QuadPart && !ReadFile(h, b, (DWORD)size.QuadPart, &got, NULL)) got = 0;
    CloseHandle(h);
    if (b) *n = got;
    return b;
}

static bool same_bytes(const wchar_t *path, const void *data, size_t n) {
    size_t m;
    char *b = read_bytes(path, &m);
    bool same = b && m == n && !memcmp(b, data, n);
    free(b);
    return same;
}

/* Lines as the editor keeps them: the loader text split at "\n" (the loader removes all CR bytes of the file). */
typedef struct Lines {
    char **s;
    int *len;
    int n;
} Lines;

static Lines split(const char *text, size_t len) {
    Lines l = { 0 };
    int cap = 16;
    l.s = malloc(sizeof *l.s * (size_t)cap);
    l.len = malloc(sizeof *l.len * (size_t)cap);
    size_t i = 0;
    for (;;) {
        size_t j = i;
        while (j < len && text[j] != '\n') j++;
        size_t e = j;
        if (j < len && e > i && text[e - 1] == '\r') e--;
        if (l.n == cap) {
            cap *= 2;
            l.s = realloc(l.s, sizeof *l.s * (size_t)cap);
            l.len = realloc(l.len, sizeof *l.len * (size_t)cap);
        }
        l.s[l.n] = malloc(e - i + 1);
        memcpy(l.s[l.n], text + i, e - i);
        l.s[l.n][e - i] = 0;
        l.len[l.n++] = (int)(e - i);
        if (j >= len) break;
        i = j + 1;
    }
    return l;
}

static void lines_free(Lines *l) {
    for (int i = 0; i < l->n; i++) free(l->s[i]);
    free(l->s);
    free(l->len);
    memset(l, 0, sizeof *l);
}

static void set_line(Lines *l, int i, const char *s) {
    free(l->s[i]);
    l->s[i] = _strdup(s);
    l->len[i] = (int)strlen(s);
}

static void insert_line(Lines *l, int at, const char *s) {
    l->s = realloc(l->s, sizeof *l->s * (size_t)(l->n + 1));
    l->len = realloc(l->len, sizeof *l->len * (size_t)(l->n + 1));
    memmove(l->s + at + 1, l->s + at, sizeof *l->s * (size_t)(l->n - at));
    memmove(l->len + at + 1, l->len + at, sizeof *l->len * (size_t)(l->n - at));
    l->s[at] = _strdup(s);
    l->len[at] = (int)strlen(s);
    l->n++;
}

static void delete_line(Lines *l, int at) {
    free(l->s[at]);
    memmove(l->s + at, l->s + at + 1, sizeof *l->s * (size_t)(l->n - at - 1));
    memmove(l->len + at, l->len + at + 1, sizeof *l->len * (size_t)(l->n - at - 1));
    l->n--;
}

static uint64_t lines_hash(const Lines *l) {
    uint64_t h = ED_HASH_START;
    for (int i = 0; i < l->n; i++) {
        h = ed_hash(h, l->s[i], (size_t)l->len[i]);
        h = ed_hash(h, "\n", 1);
    }
    return h;
}

static int lines_count(void *u) { return ((Lines *)u)->n; }
static const char *lines_line(void *u, int i, int *len) {
    Lines *l = u;
    *len = l->len[i];
    return l->s[i];
}
static EdText text_of(Lines *l) { return (EdText){ l, lines_count, lines_line }; }

/* Saves the lines with edfile_save_text. map can be NULL. */
static EdSave save_lines(const wchar_t *path, EdFileInfo *info, Lines *l, bool force, PlatErr *err, EdEolMap **map) {
    EdText t = text_of(l);
    EdSaveArgs a = { .text = &t, .map = map, .force = force };
    EdSave r = edfile_save_text(path, info, &a);
    if (err) *err = a.err;
    return r;
}

/* Files (not folders) in a folder that match a pattern. */
static int count_in(const wchar_t *dir, const wchar_t *pattern) {
    wchar_t pat[MAX_PATH * 2];
    _snwprintf(pat, MAX_PATH * 2, L"%ls\\%ls", dir, pattern);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    int n = 0;
    if (f != INVALID_HANDLE_VALUE) {
        do if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) n++; while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    return n;
}

static int tmp_files(void) { return count_in(fixture_root, L"*.tmp"); }

/* Deletes the temporary files of a save in a folder. Returns how many there were. */
static int delete_tmp(const wchar_t *dir) {
    wchar_t pat[MAX_PATH * 2];
    _snwprintf(pat, MAX_PATH * 2, L"%ls\\*.~conq-*.tmp", dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    int n = 0;
    if (f != INVALID_HANDLE_VALUE) {
        do {
            wchar_t p[MAX_PATH * 2];
            _snwprintf(p, MAX_PATH * 2, L"%ls\\%ls", dir, fd.cFileName);
            if (DeleteFileW(p)) n++;
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    return n;
}

static EdFileInfo classify_cp(const char *b, size_t n, uint32_t cp) {
    EdFileInfo i;
    memset(&i, 0, sizeof i);
    i.disk.attrs = PLAT_ATTR_ARCHIVE;
    i.disk.links = 1;
    i.disk.size = n;
    edfile_classify((const uint8_t *)b, n, cp, &i);
    return i;
}

static EdFileInfo classify(const char *b, size_t n, uint32_t attrs, uint32_t links) {
    EdFileInfo i;
    memset(&i, 0, sizeof i);
    i.disk.attrs = attrs;
    i.disk.links = links;
    i.disk.size = n;
    edfile_classify((const uint8_t *)b, n, 1252, &i);
    return i;
}

/* ---- classification -------------------------------------------------------------------------------------------- */

TEST(classification_table) {
    EdFileInfo i = classify("abc\nd\n", 6, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UTF8 && !i.bom && i.eol == ED_EOL_LF);
    CHECK(i.final_newline && i.read_only == 0 && i.longest_line == 3 && i.new_eol == ED_EOL_LF);
    CHECK(i.hash == ed_hash(ED_HASH_START, "abc\nd\n", 6));

    i = classify("\xEF\xBB\xBF" "a\r\nb", 7, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.bom && i.eol == ED_EOL_CRLF && !i.final_newline && i.read_only == 0);

    /* UTF-16 with a BOM can be saved now. */
    i = classify("\xFF\xFE" "a\0\r\0\n\0", 8, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UTF16LE && i.bom && i.eol == ED_EOL_CRLF);
    CHECK(i.read_only == 0 && i.final_newline);
    i = classify("\xFE\xFF\0a\0\n\0b", 8, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UTF16BE && i.eol == ED_EOL_LF && !i.final_newline);
    CHECK(i.read_only == 0);
    /* UTF-16 without a BOM: many zero bytes at one parity. */
    i = classify("a\0b\0\r\0\n\0", 8, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UTF16LE && !i.bom && i.eol == ED_EOL_CRLF);
    CHECK(i.read_only == 0 && i.longest_line == 2);
    i = classify("\0a\0b\0\n\0c", 8, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UTF16BE && !i.bom && i.eol == ED_EOL_LF);
    /* FF FE 00 00 is UTF-16 LE with U+0000 (no UTF-32): the hex view. */
    i = classify("\xFF\xFE\0\0a\0b\0", 8, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_HEX);

    /* Bytes that are not UTF-8: ANSI on code page 1252, read-only when the system code page is UTF-8. */
    i = classify("a\xC3\x28\n", 4, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_ANSI && i.code_page == 1252 && i.read_only == 0);
    i = classify_cp("a\xC3\x28\n", 4, 65001);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UNKNOWN && i.read_only == ED_RO_ENCODING);
    i = classify("\xED\xA0\x80", 3, PLAT_ATTR_ARCHIVE, 1);   /* a surrogate in UTF-8 */
    CHECK(i.encoding == ED_ENC_ANSI);
    i = classify_cp("\xED\xA0\x80", 3, 65001);
    CHECK(i.encoding == ED_ENC_UNKNOWN);
    i = classify("caf\xC3\xA9 \xF0\x9F\x98\x80", 10, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.encoding == ED_ENC_UTF8 && i.read_only == 0 && i.eol == ED_EOL_NONE && i.new_eol == ED_EOL_CRLF);
    i = classify("\xFF\xFE\xFF\xFE" "a\0", 6, PLAT_ATTR_ARCHIVE, 1);   /* two BOMs: the widget would remove the second */
    CHECK(i.encoding == ED_ENC_UTF16LE && i.bom && i.read_only == ED_RO_ENCODING);
    i = classify("\xEF\xBB\xBF\xEF\xBB\xBF" "a", 7, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.encoding == ED_ENC_UTF8 && i.bom && i.read_only == ED_RO_ENCODING);
    i = classify("\xEF\xBB\xBF" "a\xFF", 5, PLAT_ATTR_ARCHIVE, 1);   /* a UTF-8 BOM, then a bad byte */
    CHECK(i.encoding == ED_ENC_UTF8 && i.bom && i.read_only == ED_RO_ENCODING);

    i = classify("a\0b", 3, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_HEX);

    /* All line endings can be saved now; nothing sets ED_RO_EOL. */
    i = classify("a\nb\n", 4, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.eol == ED_EOL_LF && i.read_only == 0);
    i = classify("a\r\nb\r\n", 6, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.eol == ED_EOL_CRLF && i.read_only == 0);
    i = classify("a\rb\r", 4, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.eol == ED_EOL_CR && i.read_only == 0 && i.kind == ED_KIND_TEXT && i.new_eol == ED_EOL_CR);
    i = classify("a\nb\r\nc", 6, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.eol == ED_EOL_MIXED && i.read_only == 0 && !i.final_newline && i.new_eol == ED_EOL_CRLF);
    i = classify("a\nb\nc\r\nd\re", 10, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.eol == ED_EOL_MIXED && i.new_eol == ED_EOL_LF);   /* the most frequent style */

    i = classify("a\nb", 3, PLAT_ATTR_ARCHIVE, 1);
    CHECK(!i.final_newline && i.read_only == 0);

    i = classify("", 0, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.eol == ED_EOL_NONE && i.read_only == 0 && !i.final_newline);

    char *longline = malloc(40001);
    memset(longline, 'x', 40000);
    longline[40000] = '\n';
    i = classify(longline, 40001, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_LARGE_LINE && i.longest_line == 40000);
    i = classify(longline + 40000 - ED_LINE_MAX, ED_LINE_MAX, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT);     /* exactly the limit */
    /* A lone CR ends a line: many short CR lines are short lines. */
    for (int k = 0; k < 2000; k++) memcpy(longline + k * 20, "xxxxxxxxxxxxxxxxxxx\r", 20);
    i = classify(longline, 40000, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.eol == ED_EOL_CR && i.kind == ED_KIND_TEXT && i.longest_line == 19);
    memcpy(longline + 20001, "\n", 1);
    i = classify(longline, 40000, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.eol == ED_EOL_MIXED && i.kind == ED_KIND_TEXT && i.longest_line == 19);
    free(longline);
    i = classify("a\rbb\r\nc\r", 8, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.longest_line == 2 && i.eol == ED_EOL_MIXED && i.final_newline);
    /* UTF-16: the length is in UTF-8 bytes, as the editor gets the text */
    i = classify("\xFF\xFE" "\xE9\0" "\x20\x20" "\x3D\xD8\x00\xDE" "\r\0\n\0" "a\0", 16, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.encoding == ED_ENC_UTF16LE && i.longest_line == 9 && i.read_only == 0);   /* 2 + 3 + 4 bytes */
    i = classify("\xFF\xFE" "a\0\r\0b\0", 8, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.eol == ED_EOL_CR && i.longest_line == 1);

    i = classify("a\n", 2, PLAT_ATTR_READONLY | PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.read_only == ED_RO_ATTR);
    i = classify("a\n", 2, PLAT_ATTR_ARCHIVE, 2);
    CHECK(i.read_only == ED_RO_LINKS);
    i = classify(NULL, 0, PLAT_ATTR_ARCHIVE | PLAT_ATTR_RECALL_ON_DATA_ACCESS, 1);
    CHECK(i.kind == ED_KIND_ONLINE_ONLY);
    i = classify(NULL, 0, PLAT_ATTR_OFFLINE, 1);
    CHECK(i.kind == ED_KIND_ONLINE_ONLY);
    EdFileInfo big;
    memset(&big, 0, sizeof big);
    big.disk.size = (uint64_t)ED_TEXT_MAX + 1;
    big.disk.links = 1;
    edfile_classify(NULL, 0, 1252, &big);
    CHECK(big.kind == ED_KIND_TOO_LARGE);
}

/* The decode is lossless, or the document is read-only (rule 2.1.2 of the plan). */
TEST(read_only_proofs) {
    /* UTF-16 with a lone surrogate, with and without a BOM. */
    EdFileInfo i = classify("\xFF\xFE" "a\0" "\x00\xD8" "b\0", 8, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UTF16LE && i.read_only == ED_RO_ENCODING);
    i = classify("\xFE\xFF" "\xDC\x00" "\0a", 6, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.encoding == ED_ENC_UTF16BE && i.read_only == ED_RO_ENCODING);
    /* An odd byte count in UTF-16. */
    i = classify("\xFF\xFE" "a\0b", 5, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.encoding == ED_ENC_UTF16LE && i.read_only == ED_RO_ENCODING);
    /* Code page 932: a lead byte without a valid trail byte, and a character with two byte forms (NEC and IBM:
     * ED 40 decodes to U+7E8A, which encodes as FA 5C). */
    i = classify_cp("ab\x81\x20", 4, 932);
    CHECK(i.encoding == ED_ENC_ANSI && i.code_page == 932 && i.read_only == ED_RO_ENCODING);
    i = classify_cp("\xED\x40\r\n", 4, 932);
    CHECK(i.encoding == ED_ENC_ANSI && i.read_only == ED_RO_ENCODING);
    i = classify_cp("\x93\xFA\x96\x7B\r\n", 6, 932);   /* valid Shift-JIS that comes back the same */
    CHECK(i.encoding == ED_ENC_ANSI && i.read_only == 0);
    /* A forced encoding: UTF-8 bytes read as UTF-16 LE have an odd length here. */
    i.disk.attrs = PLAT_ATTR_ARCHIVE;
    i.disk.links = 1;
    i.disk.size = 3;
    edfile_classify_as((const uint8_t *)"abc", 3, 1252, ED_ENC_UTF16LE, &i);
    CHECK(i.encoding == ED_ENC_UTF16LE && i.read_only == ED_RO_ENCODING);
    i.disk.size = 5;
    edfile_classify_as((const uint8_t *)"\xEF\xBB\xBF" "ab", 5, 1252, ED_ENC_UTF8, &i);
    CHECK(i.encoding == ED_ENC_UTF8 && i.bom && i.read_only == 0);
    i.disk.size = 4;
    edfile_classify_as((const uint8_t *)"caf\xE9", 4, 1252, ED_ENC_UTF8, &i);
    CHECK(i.encoding == ED_ENC_UTF8 && i.read_only == ED_RO_ENCODING);

    /* The codec: an encode of the decode gives the same bytes. */
    EdCodec c;
    ed_codec_init(&c, ED_ENC_ANSI, 1252);
    bool exact = false;
    int k = ed_decode_line(&c, (const uint8_t *)"caf\xE9 \x80\x81", 7, &exact);
    CHECK(exact && k == 11 && !memcmp(c.text, "caf\xC3\xA9 \xE2\x82\xAC\xC2\x81", 11));
    int col = 0;
    CHECK(ed_encode_line(&c, "ab\xE6\x97\xA5", 5, &col) == -2 && col == 2);   /* U+65E5 is not in 1252 */
    CHECK(ed_encode_line(&c, "a\xFF", 2, &col) == -2 && col == 1);           /* not UTF-8 */
    ed_codec_free(&c);
}

TEST(attribute_and_links_on_disk) {
    wchar_t p[MAX_PATH * 2], q[MAX_PATH * 2];
    fx_path(p, L"ro.txt");
    CHECK(write_bytes(p, "read only\n", 10));
    SetFileAttributesW(p, FILE_ATTRIBUTE_READONLY);
    EdLoad *r = edload_read(p, 0, NULL);
    CHECK(r && r->info.kind == ED_KIND_TEXT && r->info.read_only == ED_RO_ATTR);
    edload_free(r);
    SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL);

    fx_path(p, L"linked.txt");
    fx_path(q, L"linked second name.txt");
    CHECK(write_bytes(p, "two names\n", 10));
    CHECK(CreateHardLinkW(q, p, NULL) != 0);
    r = edload_read(p, 0, NULL);
    CHECK(r && r->info.read_only == ED_RO_LINKS && r->info.disk.links == 2);
    if (r) {
        r->info.read_only = 0;   /* as if the link came after the load */
        Lines l = split(r->text, r->len);
        PlatErr err;
        CHECK(save_lines(p, &r->info, &l, false, &err, NULL) == ED_SAVE_READ_ONLY);
        CHECK(r->info.read_only & ED_RO_LINKS);
        lines_free(&l);
    }
    edload_free(r);
    CHECK(same_bytes(p, "two names\n", 10));

    r = edload_read(p, ED_LOAD_COPY, NULL);
    CHECK(r && (r->info.read_only & ED_RO_COPY));
    edload_free(r);

    fx_path(p, L"missing.txt");
    r = edload_read(p, 0, NULL);
    CHECK(r && r->info.kind == ED_KIND_ERROR && r->err == PLAT_ERR_FILE_NOT_FOUND);
    edload_free(r);
}

TEST(utf16_text) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"utf16.txt");
    CHECK(write_bytes(p, "\xFF\xFE" "a\0\xE9\0\n\0", 8));
    EdLoad *r = edload_read(p, 0, NULL);
    CHECK(r && r->info.kind == ED_KIND_TEXT && r->info.encoding == ED_ENC_UTF16LE && r->info.read_only == 0);
    CHECK(r && r->len == 4 && !memcmp(r->text, "a\xC3\xA9\n", 4));
    edload_free(r);
    fx_path(p, L"utf16be.txt");
    CHECK(write_bytes(p, "\xFE\xFF\0a\0b", 6));
    r = edload_read(p, 0, NULL);
    CHECK(r && r->info.encoding == ED_ENC_UTF16BE && r->len == 2 && !memcmp(r->text, "ab", 2));
    edload_free(r);
    /* The editor never sees a CR byte of the file, and a mixed file has a map. */
    fx_path(p, L"mixed16.txt");
    CHECK(write_bytes(p, "\xFF\xFE" "a\0\r\0b\0\r\0\n\0c\0\n\0", 16));
    r = edload_read(p, 0, NULL);
    CHECK(r && r->info.eol == ED_EOL_MIXED && r->len == 6 && !memcmp(r->text, "a\nb\nc\n", 6));
    CHECK(r && r->map && r->map->count == 4 && r->map->eol[0] == ED_EOL_CR && r->map->eol[1] == ED_EOL_CRLF &&
          r->map->eol[2] == ED_EOL_LF && r->map->eol[3] == ED_EOL_NONE);
    CHECK(r && r->map && r->map->hash[1] == ed_hash(ED_HASH_START, "b", 1));
    edload_free(r);
    /* A forced encoding. */
    fx_path(p, L"forced.txt");
    CHECK(write_bytes(p, "h\0i\0", 4));
    r = edload_read_as(p, 0, ED_ENC_UTF16BE, NULL);
    CHECK(r && r->info.kind == ED_KIND_TEXT && r->info.encoding == ED_ENC_UTF16BE && r->len == 6);
    edload_free(r);
}

/* ---- save ------------------------------------------------------------------------------------------------------ */

/* Load, save without a change, compare all bytes. */
static bool round_trip(const wchar_t *path, const char *data, size_t n) {
    if (!write_bytes(path, data, n)) return false;
    EdLoad *r = edload_read(path, 0, NULL);
    if (!r || r->info.kind != ED_KIND_TEXT || r->info.read_only) { edload_free(r); return false; }
    Lines l = split(r->text, r->len);
    EdEolMap *map = r->map;
    r->map = NULL;
    PlatErr err;
    EdSave s = save_lines(path, &r->info, &l, false, &err, &map);
    bool ok = s == ED_SAVE_OK && same_bytes(path, data, n);
    uint64_t h = r->info.hash;
    ok = ok && h == ed_hash(ED_HASH_START, data, n);
    ed_eolmap_free(map);
    lines_free(&l);
    edload_free(r);
    return ok;
}

/* Reads a file as the loader does, but with the code page cp: the classification, then the split and the decode of
 * each line. False when it is not editable text. */
static bool load_cp(const wchar_t *path, uint32_t cp, EdFileInfo *info, Lines *out) {
    size_t n;
    char *b = read_bytes(path, &n);
    memset(info, 0, sizeof *info);
    if (!b || !plat_path_info(path, false, &info->disk)) { free(b); return false; }
    edfile_classify((const uint8_t *)b, n, cp, info);
    if (info->kind != ED_KIND_TEXT || info->read_only) { free(b); return false; }
    size_t skip = info->bom ? (info->encoding == ED_ENC_UTF8 ? 3 : 2) : 0;
    EdCodec c;
    ed_codec_init(&c, info->encoding, info->code_page);
    EdSplit sp;
    ed_split_init(&sp, (const uint8_t *)b + skip, n - skip, info->encoding);
    size_t cap = n * 3 + 16, len = 0, st, ln;
    char *text = malloc(cap);
    EdEol e;
    bool first = true, ok = text != NULL;
    while (ok && ed_split_next(&sp, &st, &ln, &e)) {
        bool exact;
        int k = ed_decode_line(&c, (const uint8_t *)b + skip + st, (int)ln, &exact);
        if (k < 0 || !exact) { ok = false; break; }
        if (!first) text[len++] = '\n';
        memcpy(text + len, c.text, (size_t)k);
        len += (size_t)k;
        first = false;
    }
    ed_codec_free(&c);
    free(b);
    if (ok) *out = split(text, len);
    free(text);
    return ok;
}

TEST(save_without_change) {
    static const struct { const char *data; size_t n; } cases[] = {
        { "line one\nline two\n", 18 },
        { "\xEF\xBB\xBF" "with a BOM\r\nand CRLF\r\n", 25 },
        { "no final newline\nlast", 21 },
        { "", 0 },
        { "\xEF\xBB\xBF", 3 },
        { "one line", 8 },
        { "\n\n\n", 3 },
        { "\r\n", 2 },
        { "caf\xC3\xA9 \xF0\x9F\x98\x80\n", 11 },
        /* line endings */
        { "one\rtwo\r", 8 },
        { "cr only, no final\rlast", 22 },
        { "l1\r\nl2\nl3\rl4", 12 },
        { "\xEF\xBB\xBF" "a\rb\r\nc\n", 10 },
        { "\r\r\n\n\r", 5 },
        /* UTF-16 with and without a BOM */
        { "\xFF\xFE" "a\0\r\0\n\0b\0", 10 },
        { "\xFE\xFF" "\0a\0\n\0b\0\n", 10 },
        { "a\0b\0\r\0\n\0c\0", 10 },
        { "\0a\0b\0\r\0c", 8 },
        { "\xFF\xFE" "\x3D\xD8\x00\xDE" "\r\0" "x\0\n\0" "y\0\r\0\n\0", 18 },
        { "\xFF\xFE", 2 },
    };
    wchar_t p[MAX_PATH * 2];
    for (int i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        wchar_t name[32];
        _snwprintf(name, 32, L"round %d.txt", i);
        fx_path(p, name);
        bool ok = round_trip(p, cases[i].data, cases[i].n);
        if (!ok) printf("  case %d\n", i);
        CHECK(ok);
    }
    CHECK(tmp_files() == 0);
}

/* The name of the temporary file is cut, so a file with a very long name can be saved. */
TEST(save_long_name) {
    wchar_t p[MAX_PATH * 2], full[MAX_PATH * 2], name[260];
    for (int i = 0; i < 245; i++) name[i] = L'n';
    wcscpy(name + 245, L".txt");
    fx_path(full, name);
#ifdef _WIN32
    _snwprintf(p, MAX_PATH * 2, L"\\\\?\\%ls", full);   /* the path is longer than MAX_PATH */
#else
    wcscpy(p, full);
#endif
    CHECK(round_trip(p, "a long name\n", 12));
    CHECK(tmp_files() == 0);
    CHECK(DeleteFileW(p));   /* fx_end can't delete a path that is this long */
}

/* ANSI on code page 1252, whatever the code page of this machine is. */
TEST(ansi_round_trip) {
    static const char data[] = "caf\xE9 costs 3 \x80\r\n\x81\x8D\x8F\x90\x9D the five holes\r\nlast";
    size_t n = sizeof data - 1;
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"ansi.txt");
    CHECK(write_bytes(p, data, n));
    EdFileInfo info;
    Lines l = { 0 };
    CHECK(load_cp(p, 1252, &info, &l));
    CHECK(info.encoding == ED_ENC_ANSI && info.code_page == 1252 && info.eol == ED_EOL_CRLF && l.n == 3);
    if (l.n == 3) {
        CHECK(!strcmp(l.s[0], "caf\xC3\xA9 costs 3 \xE2\x82\xAC"));
        PlatErr err;
        CHECK(save_lines(p, &info, &l, false, &err, NULL) == ED_SAVE_OK);
        CHECK(same_bytes(p, data, n));
    }
    lines_free(&l);
    uint32_t acp = plat_ansi_code_page();
    if (acp == 1252) {
        CHECK(round_trip(p, data, n));
    } else {
        EdLoad *r = edload_read(p, 0, NULL);
        printf("  the system code page is %u: the loader check of ANSI 1252 is not done\n", acp);
        edload_free(r);
    }
    CHECK(tmp_files() == 0);
}

/* A character that the encoding cannot store: nothing is written. */
TEST(ansi_unstorable) {
    static const char data[] = "caf\xE9\r\nline two\r\n";
    size_t n = sizeof data - 1;
    wchar_t dir[MAX_PATH * 2], p[MAX_PATH * 2];
    fx_dir(L"unstorable");
    fx_path(dir, L"unstorable");
    _snwprintf(p, MAX_PATH * 2, L"%ls\\ansi.txt", dir);
    CHECK(write_bytes(p, data, n));
    EdFileInfo info;
    Lines l = { 0 };
    CHECK(load_cp(p, 1252, &info, &l));
    if (l.n != 3) { lines_free(&l); return; }
    set_line(&l, 1, "ab\xE6\x97\xA5\xE6\x9C\xAC");   /* "ab" and two CJK characters */
    uint64_t th = lines_hash(&l);
    EdText t = text_of(&l);
    EdSaveArgs a = { .text = &t };
    CHECK(edfile_save_text(p, &info, &a) == ED_SAVE_ENCODING);
    CHECK(a.bad_line == 1 && a.bad_col == 2);
    CHECK(same_bytes(p, data, n));
    CHECK(count_in(dir, L"*") == 1);
    CHECK(lines_hash(&l) == th);
    /* UTF-16 can store the characters. */
    info.encoding = ED_ENC_UTF16LE;
    info.bom = true;
    CHECK(edfile_save_text(p, &info, &a) == ED_SAVE_OK);
    CHECK(same_bytes(p, "\xFF\xFE" "c\0a\0f\0\xE9\0\r\0\n\0" "a\0b\0\xE5\x65\x2C\x67\r\0\n\0", 26));
    lines_free(&l);
}

/* A file with mixed line endings: the map keeps the ending of each unchanged line. */
static EdEolMap *map_copy(const EdEolMap *m) {
    EdEolMap *c = calloc(1, sizeof *c);
    c->count = m->count;
    c->eol = malloc((size_t)m->count);
    c->hash = malloc(sizeof *c->hash * (size_t)m->count);
    memcpy(c->eol, m->eol, (size_t)m->count);
    memcpy(c->hash, m->hash, sizeof *c->hash * (size_t)m->count);
    return c;
}

static void edit_mixed(Lines *l) {
    set_line(l, 1, "L2x");          /* change the text of line 2 */
    insert_line(l, 3, "new");       /* insert a line after line 3 */
    delete_line(l, 5);              /* delete line 5 */
}

static void restore_mixed(Lines *l) {
    set_line(l, 1, "l2");
    delete_line(l, 3);
    insert_line(l, 4, "l5");
}

TEST(mixed_map_edits) {
    static const char orig[] = "l1\r\nl2\nl3\rl4\r\nl5\nl6";
    static const char edited[] = "l1\r\nL2x\nl3\rnew\r\nl4\r\nl6";
    static const char again[] = "l1\r\nl2\nl3\rl4\r\nl5\r\nl6";
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"mixed.txt");
    CHECK(write_bytes(p, orig, sizeof orig - 1));
    EdLoad *r = edload_read(p, 0, NULL);
    CHECK(r && r->info.kind == ED_KIND_TEXT && r->info.read_only == 0 && r->info.eol == ED_EOL_MIXED && r->map);
    if (!r || !r->map) { edload_free(r); return; }
    CHECK(r->info.new_eol == ED_EOL_CRLF && r->map->count == 6);
    EdEolMap *map = r->map, *at_load = map_copy(r->map);
    r->map = NULL;
    Lines l = split(r->text, r->len);
    PlatErr err;

    /* 1. Edits: the unchanged lines keep their endings, the changed line keeps its ending, the new line gets CRLF. */
    edit_mixed(&l);
    CHECK(save_lines(p, &r->info, &l, false, &err, &map) == ED_SAVE_OK);
    CHECK(same_bytes(p, edited, sizeof edited - 1));
    CHECK(r->info.eol == ED_EOL_MIXED && map && map->count == 6);

    /* 2. Undo before the save (the map of the load): the original bytes. */
    restore_mixed(&l);
    CHECK(save_lines(p, &r->info, &l, false, &err, &at_load) == ED_SAVE_OK);
    CHECK(same_bytes(p, orig, sizeof orig - 1));

    /* 3. Save the edits, then the restored text with the map of that save: line 5 was not in the file, so it is a
     * new line and gets the most frequent style (CRLF). All other lines keep their endings. */
    edit_mixed(&l);
    CHECK(save_lines(p, &r->info, &l, false, &err, &at_load) == ED_SAVE_OK);
    CHECK(same_bytes(p, edited, sizeof edited - 1));
    restore_mixed(&l);
    CHECK(save_lines(p, &r->info, &l, false, &err, &at_load) == ED_SAVE_OK);
    CHECK(same_bytes(p, again, sizeof again - 1));

    /* 4. Without a map, a mixed document gets one style: the text stays. */
    CHECK(save_lines(p, &r->info, &l, false, &err, NULL) == ED_SAVE_OK);
    CHECK(same_bytes(p, "l1\r\nl2\r\nl3\r\nl4\r\nl5\r\nl6", 22) && r->info.eol == ED_EOL_CRLF);

    /* 5. A mixed file whose endings become one style: the map goes. */
    CHECK(write_bytes(p, "a\r\nb\nc", 6));
    EdLoad *r2 = edload_read(p, 0, NULL);
    CHECK(r2 && r2->map);
    if (r2 && r2->map) {
        EdEolMap *m2 = r2->map;
        r2->map = NULL;
        Lines l2 = split(r2->text, r2->len);
        delete_line(&l2, 1);   /* "b" and its LF go */
        CHECK(save_lines(p, &r2->info, &l2, false, &err, &m2) == ED_SAVE_OK);
        CHECK(same_bytes(p, "a\r\nc", 4) && m2 == NULL && r2->info.eol == ED_EOL_CRLF);
        ed_eolmap_free(m2);
        lines_free(&l2);
    }
    edload_free(r2);
    ed_eolmap_free(map);
    ed_eolmap_free(at_load);
    lines_free(&l);
    edload_free(r);
    CHECK(tmp_files() == 0);
}

TEST(save_after_edit) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"edit.txt");
    CHECK(write_bytes(p, "\xEF\xBB\xBF" "one\r\ntwo\r\n", 13));
    EdLoad *r = edload_read(p, 0, NULL);
    CHECK(r && r->info.bom && r->info.eol == ED_EOL_CRLF);
    if (!r) return;
    Lines l = split(r->text, r->len);
    CHECK(l.n == 3);
    set_line(&l, 1, "TWO, longer");
    PlatErr err;
    CHECK(save_lines(p, &r->info, &l, false, &err, NULL) == ED_SAVE_OK);
    const char want[] = "\xEF\xBB\xBF" "one\r\nTWO, longer\r\n";
    CHECK(same_bytes(p, want, sizeof want - 1));
    CHECK(r->info.disk.size == sizeof want - 1 && r->info.hash == ed_hash(ED_HASH_START, want, sizeof want - 1));
    /* A second save with the new info: the disk is as the info says. */
    set_line(&l, 0, "ONE");
    CHECK(save_lines(p, &r->info, &l, false, &err, NULL) == ED_SAVE_OK);
    const char want2[] = "\xEF\xBB\xBF" "ONE\r\nTWO, longer\r\n";
    CHECK(same_bytes(p, want2, sizeof want2 - 1));
    lines_free(&l);
    edload_free(r);
    /* A file without a line ending gets CRLF for new lines. */
    fx_path(p, L"one line.txt");
    CHECK(write_bytes(p, "only", 4));
    r = edload_read(p, 0, NULL);
    CHECK(r && r->info.eol == ED_EOL_NONE && r->info.new_eol == ED_EOL_CRLF);
    if (r) {
        l = split(r->text, r->len);
        insert_line(&l, 1, "next");
        CHECK(save_lines(p, &r->info, &l, false, &err, NULL) == ED_SAVE_OK);
        CHECK(same_bytes(p, "only\r\nnext", 10) && r->info.eol == ED_EOL_CRLF);
        lines_free(&l);
    }
    edload_free(r);
    CHECK(tmp_files() == 0);
}

TEST(locked_target) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"locked.txt");
    CHECK(write_bytes(p, "original\n", 9));
    EdLoad *r = edload_read(p, 0, NULL);
    CHECK(r != NULL);
    if (!r) return;
#ifdef _WIN32
    HANDLE h = CreateFileW(p, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);   /* no sharing */
    CHECK(h != INVALID_HANDLE_VALUE);
#else
    CHECK(chmod(wx(fixture_root), 0555) == 0);       /* no right to make or replace a file */
#endif
    Lines l = split(r->text, r->len);
    set_line(&l, 0, "changed");
    PlatErr err = 0;
    EdSave s = save_lines(p, &r->info, &l, false, &err, NULL);
    CHECK(s == ED_SAVE_FAILED && err != PLAT_ERR_SUCCESS);
#ifdef _WIN32
    CloseHandle(h);
#else
    CHECK(chmod(wx(fixture_root), 0755) == 0);
#endif
    CHECK(same_bytes(p, "original\n", 9));
    CHECK(tmp_files() == 0);
    lines_free(&l);
    edload_free(r);
}

TEST(zone_identifier_survives) {
    wchar_t p[MAX_PATH * 2], s[MAX_PATH * 2];
    fx_path(p, L"downloaded.txt");
    CHECK(write_bytes(p, "from the internet\n", 18));
#ifdef _WIN32
    _snwprintf(s, MAX_PATH * 2, L"%ls:Zone.Identifier", p);
    CHECK(write_bytes(s, "[ZoneTransfer]\r\nZoneId=3\r\n", 26));
#else
    (void)s;
    CHECK(setxattr(wx(p), "user.xdg.origin.url", "https://example.com/", 20, 0) == 0);
#endif
    CHECK(plat_zone_id(p) == 3);
    EdLoad *r = edload_read(p, 0, NULL);
    CHECK(r != NULL);
    if (!r) return;
    Lines l = split(r->text, r->len);
    set_line(&l, 0, "edited text");
    PlatErr err;
    CHECK(save_lines(p, &r->info, &l, false, &err, NULL) == ED_SAVE_OK);
    CHECK(same_bytes(p, "edited text\n", 12));
    CHECK(plat_zone_id(p) == 3);
    lines_free(&l);
    edload_free(r);
}

#ifdef _WIN32
/* The save keeps the hidden attribute, the creation time and the Zone.Identifier stream. */
TEST(save_keeps_metadata) {
    wchar_t p[MAX_PATH * 2], s[MAX_PATH * 2];
    fx_path(p, L"hidden.txt");
    CHECK(write_bytes(p, "hidden text\r\n", 13));
    _snwprintf(s, MAX_PATH * 2, L"%ls:Zone.Identifier", p);
    CHECK(write_bytes(s, "[ZoneTransfer]\r\nZoneId=3\r\n", 26));
    HANDLE h = CreateFileW(p, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, 0, NULL);
    FILETIME old = { 0x12345600u, 0x01C00000u };   /* a creation time in 2001 */
    CHECK(h != INVALID_HANDLE_VALUE && SetFileTime(h, &old, NULL, NULL));
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    CHECK(SetFileAttributesW(p, FILE_ATTRIBUTE_HIDDEN));
    /* An ACL of its own: the inherited entries become explicit, and the folder no longer gives entries. */
    PACL dacl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    CHECK(GetNamedSecurityInfoW(p, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &dacl, NULL, &sd) ==
          ERROR_SUCCESS);
    CHECK(SetNamedSecurityInfoW(p, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                NULL, NULL, dacl, NULL) == ERROR_SUCCESS);
    LocalFree(sd);
    EdLoad *r = edload_read(p, 0, NULL);
    CHECK(r && r->info.kind == ED_KIND_TEXT && r->info.read_only == 0);
    if (!r) return;
    Lines l = split(r->text, r->len);
    set_line(&l, 0, "hidden text, edited");
    PlatErr err;
    CHECK(save_lines(p, &r->info, &l, false, &err, NULL) == ED_SAVE_OK);
    CHECK(same_bytes(p, "hidden text, edited\r\n", 21));
    DWORD a = GetFileAttributesW(p);
    CHECK(a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_HIDDEN));
    WIN32_FILE_ATTRIBUTE_DATA fad;
    CHECK(GetFileAttributesExW(p, GetFileExInfoStandard, &fad));
    CHECK(fad.ftCreationTime.dwLowDateTime == old.dwLowDateTime &&
          fad.ftCreationTime.dwHighDateTime == old.dwHighDateTime);
    CHECK(plat_zone_id(p) == 3);
    sd = NULL;
    dacl = NULL;
    SECURITY_DESCRIPTOR_CONTROL c = 0;
    DWORD rev = 0;
    CHECK(GetNamedSecurityInfoW(p, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &dacl, NULL, &sd) ==
              ERROR_SUCCESS &&
          GetSecurityDescriptorControl(sd, &c, &rev) && (c & SE_DACL_PROTECTED) && dacl && dacl->AceCount > 0);
    if (sd) LocalFree(sd);
    CHECK(tmp_files() == 0);
    SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL);
    lines_free(&l);
    edload_free(r);
}

#else
/* The save keeps the mode and the extended attributes, also the address of a download. A symbolic link stays a link. */
TEST(save_keeps_metadata) {
    wchar_t p[MAX_PATH * 2], ln[MAX_PATH * 2];
    fx_path(p, L".hidden.txt");
    fx_path(ln, L"link.txt");
    CHECK(write_bytes(p, "hidden text\r\n", 13));
    CHECK(chmod(wx(p), 0750) == 0);
    CHECK(symlink(".hidden.txt", wx(ln)) == 0);
    bool xattrs = setxattr(wx(p), "user.xdg.origin.url", "https://example.org/x", 21, 0) == 0;
    CHECK(xattrs && plat_zone_id(p) == 3);
    EdLoad *r = edload_read(ln, 0, NULL);
    CHECK(r && r->info.kind == ED_KIND_TEXT && r->info.read_only == 0);
    if (!r) return;
    Lines l = split(r->text, r->len);
    set_line(&l, 0, "hidden text, edited");
    PlatErr err;
    CHECK(save_lines(ln, &r->info, &l, false, &err, NULL) == ED_SAVE_OK);
    CHECK(same_bytes(p, "hidden text, edited\r\n", 21));
    struct stat st;
    CHECK(lstat(wx(ln), &st) == 0 && S_ISLNK(st.st_mode));
    CHECK(stat(wx(p), &st) == 0 && (st.st_mode & 07777) == 0750);
    CHECK(plat_zone_id(p) == 3);
    CHECK(tmp_files() == 0);
    lines_free(&l);
    edload_free(r);
}
#endif

/* Another program (a virus scanner) has the file open with delete sharing during the save. ReplaceFileW then
 * renames the file away first ("<name>~RF<hex>.TMP"), and a crash at that time leaves no file at the path. The
 * save replaces the file with one rename: no other name shows in the folder. */
TEST(save_while_open_elsewhere) {
    wchar_t dir[MAX_PATH * 2], p[MAX_PATH * 2];
    fx_dir(L"scanned");
    fx_path(dir, L"scanned");
    _snwprintf(p, MAX_PATH * 2, L"%ls\\scanned.txt", dir);
    CHECK(write_bytes(p, "old text\n", 9));
    EdLoad *r = edload_read(p, 0, NULL);
    CHECK(r && r->info.kind == ED_KIND_TEXT);
    if (!r) return;
    HANDLE held = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, 0, NULL);
    CHECK(held != INVALID_HANDLE_VALUE);
    Lines l = split(r->text, r->len);
    set_line(&l, 0, "new text");
    PlatErr err;
    CHECK(save_lines(p, &r->info, &l, false, &err, NULL) == ED_SAVE_OK);
    CHECK(same_bytes(p, "new text\n", 9));
    CHECK(count_in(dir, L"*") == 1);   /* no "~RF" file and no temporary file */
    char old[16] = { 0 };   /* the open handle still reads the old file */
    DWORD got = 0;
    CHECK(held != INVALID_HANDLE_VALUE && ReadFile(held, old, 8, &got, NULL) && got == 8 && !memcmp(old, "old text", 8));
    if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
    CHECK(count_in(dir, L"*") == 1);
    lines_free(&l);
    edload_free(r);
}

TEST(save_through_link) {
    wchar_t target[MAX_PATH * 2], link[MAX_PATH * 2];
    fx_path(target, L"link target.txt");
    fx_path(link, L"the link.txt");
    CHECK(write_bytes(target, "target text\n", 12));
    if (!CreateSymbolicLinkW(link, target, 0x2 /* SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE */)) {
        printf("  skipped: this account cannot make a symbolic link (error %lu)\n", GetLastError());
        return;
    }
    EdLoad *r = edload_read(link, 0, NULL);
    CHECK(r && r->info.kind == ED_KIND_TEXT && r->info.read_only == 0);
    if (!r) return;
    Lines l = split(r->text, r->len);
    set_line(&l, 0, "saved through the link");
    PlatErr err;
    CHECK(save_lines(link, &r->info, &l, false, &err, NULL) == ED_SAVE_OK);
    DWORD a = GetFileAttributesW(link);
    CHECK(a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT));
    CHECK(same_bytes(target, "saved through the link\n", 23));
    CHECK(tmp_files() == 0);
    lines_free(&l);
    edload_free(r);
    DeleteFileW(link);
}

/* ---- the ways a save can fail ---------------------------------------------------------------------------------- */

/* One failure case: its own folder with one file "target.txt", loaded, and an edit of line 1 in the editor. */
typedef struct Case {
    wchar_t dir[MAX_PATH * 2], path[MAX_PATH * 2];
    char *orig;
    size_t n;
    EdLoad *r;
    Lines l;
    uint64_t text_hash;
} Case;

static bool case_begin(Case *c, const wchar_t *name, size_t size) {
    memset(c, 0, sizeof *c);
    fx_dir(name);
    fx_path(c->dir, name);
    _snwprintf(c->path, MAX_PATH * 2, L"%ls\\target.txt", c->dir);
    c->orig = malloc(size + 64);
    for (int i = 0; c->n < size; i++) c->n += (size_t)sprintf(c->orig + c->n, "line %06d of the original text\n", i);
    if (!write_bytes(c->path, c->orig, c->n)) return false;
    c->r = edload_read(c->path, 0, NULL);
    if (!c->r || c->r->info.kind != ED_KIND_TEXT || c->r->info.read_only) return false;
    c->l = split(c->r->text, c->r->len);
    set_line(&c->l, 0, "THE EDITED FIRST LINE");
    c->text_hash = lines_hash(&c->l);
    return true;
}

static void case_end(Case *c) {
    SetFileAttributesW(c->path, FILE_ATTRIBUTE_NORMAL);
    lines_free(&c->l);
    edload_free(c->r);
    free(c->orig);
}

/* The editor's text as the file must have it (LF, the last line without an ending). */
static char *case_text(Case *c, size_t *n) {
    size_t cap = 0;
    for (int i = 0; i < c->l.n; i++) cap += (size_t)c->l.len[i] + 1;
    char *b = malloc(cap + 1);
    *n = 0;
    for (int i = 0; i < c->l.n; i++) {
        if (i) b[(*n)++] = '\n';
        memcpy(b + *n, c->l.s[i], (size_t)c->l.len[i]);
        *n += (size_t)c->l.len[i];
    }
    return b;
}

static bool case_has_text(Case *c, const wchar_t *path) {
    size_t n;
    char *want = case_text(c, &n);
    bool same = same_bytes(path, want, n);
    free(want);
    return same;
}

/* After a failed save: all original bytes, no other file in the folder, the same text in the editor. */
static void case_intact(Case *c, const char *what) {
    bool same = same_bytes(c->path, c->orig, c->n);
    int files = count_in(c->dir, L"*");
    bool text = lines_hash(&c->l) == c->text_hash;
    if (!same || files != 1 || !text) {
        printf("  %s: original %d, files %d, text %d\n", what, same, files, text);
        wchar_t pat[MAX_PATH * 2];   /* the files of the folder, for the cause */
        _snwprintf(pat, MAX_PATH * 2, L"%ls\\*", c->dir);
        WIN32_FIND_DATAW fd;
        HANDLE fh = FindFirstFileW(pat, &fd);
        if (fh != INVALID_HANDLE_VALUE) {
            do if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) printf("    %ls\n", fd.cFileName);
            while (FindNextFileW(fh, &fd));
            FindClose(fh);
        }
    }
    CHECK(same);
    CHECK(files == 1);
    CHECK(text);
}

static EdSave case_save(Case *c, bool force, PlatErr *err) {
    return save_lines(c->path, &c->r->info, &c->l, force, err, NULL);
}

TEST(fail_target_deleted) {
    Case c;
    CHECK(case_begin(&c, L"deleted", 4000));
    PlatErr err;
    CHECK(DeleteFileW(c.path));
    CHECK(case_save(&c, false, &err) == ED_SAVE_GONE && err == PLAT_ERR_FILE_NOT_FOUND);
    CHECK(GetFileAttributesW(c.path) == INVALID_FILE_ATTRIBUTES && count_in(c.dir, L"*") == 0);
    CHECK(lines_hash(&c.l) == c.text_hash);
    CHECK(case_save(&c, true, &err) == ED_SAVE_OK);   /* "Save again" */
    CHECK(case_has_text(&c, c.path) && count_in(c.dir, L"*") == 1);
    case_end(&c);
}

TEST(fail_read_only_attribute) {
    Case c;
    CHECK(case_begin(&c, L"readonly", 4000));
    PlatErr err;
    CHECK(SetFileAttributesW(c.path, FILE_ATTRIBUTE_READONLY));
    CHECK(case_save(&c, false, &err) == ED_SAVE_READ_ONLY);
    CHECK(case_save(&c, true, &err) == ED_SAVE_READ_ONLY);
    DWORD a = GetFileAttributesW(c.path);
    CHECK(a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY));
    case_intact(&c, "read-only attribute");
    case_end(&c);
}

/* A deny entry for "create files" (FILE_ADD_FILE) on a folder, for the user of this process. */
typedef struct Deny { PSECURITY_DESCRIPTOR old_sd; PACL old_dacl, new_dacl; } Deny;

static bool deny_add_file(const wchar_t *dir, Deny *d) {
    memset(d, 0, sizeof *d);
    if (GetNamedSecurityInfoW(dir, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &d->old_dacl, NULL,
                              &d->old_sd) != ERROR_SUCCESS)
        return false;
    HANDLE tok;
    BYTE buf[512];
    DWORD got = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    BOOL ok = GetTokenInformation(tok, TokenUser, buf, sizeof buf, &got);
    CloseHandle(tok);
    if (!ok) return false;
    EXPLICIT_ACCESSW ea;
    memset(&ea, 0, sizeof ea);
    ea.grfAccessPermissions = FILE_ADD_FILE;
    ea.grfAccessMode = DENY_ACCESS;
    ea.grfInheritance = NO_INHERITANCE;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_USER;
    ea.Trustee.ptstrName = (LPWSTR)((TOKEN_USER *)buf)->User.Sid;
    if (SetEntriesInAclW(1, &ea, d->old_dacl, &d->new_dacl) != ERROR_SUCCESS) return false;
    return SetNamedSecurityInfoW((LPWSTR)dir, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, d->new_dacl,
                                 NULL) == ERROR_SUCCESS;
}

static void deny_remove(const wchar_t *dir, Deny *d) {
    if (d->old_dacl)
        SetNamedSecurityInfoW((LPWSTR)dir, SE_FILE_OBJECT,
                              DACL_SECURITY_INFORMATION | UNPROTECTED_DACL_SECURITY_INFORMATION, NULL, NULL,
                              d->old_dacl, NULL);
    if (d->new_dacl) LocalFree(d->new_dacl);
    if (d->old_sd) LocalFree(d->old_sd);
    memset(d, 0, sizeof *d);
}

TEST(fail_folder_denied) {
    Case c;
    CHECK(case_begin(&c, L"denied", 4000));
    Deny d;
    bool denied = deny_add_file(c.dir, &d);
    CHECK(denied);
    wchar_t probe[MAX_PATH * 2];
    _snwprintf(probe, MAX_PATH * 2, L"%ls\\probe.txt", c.dir);
    bool blocked = denied && !write_bytes(probe, "x", 1);
    if (denied && !blocked) {
        printf("  skipped: the deny entry does not stop this account\n");
        DeleteFileW(probe);
    }
    if (blocked) {
        PlatErr err = 0;
        CHECK(case_save(&c, false, &err) == ED_SAVE_FAILED && err == PLAT_ERR_ACCESS_DENIED);
        CHECK(case_save(&c, true, &err) == ED_SAVE_FAILED && err == PLAT_ERR_ACCESS_DENIED);
    }
    deny_remove(c.dir, &d);   /* also when a check failed */
    CHECK(write_bytes(probe, "x", 1) && DeleteFileW(probe));
    case_intact(&c, "folder denied");
    case_end(&c);
}

TEST(fail_disk_full) {
    Case c;
    CHECK(case_begin(&c, L"diskfull", 1024 * 1024));
    PlatErr err = 0;
    edfile_test_fault(ED_FAULT_WRITE, 100 * 1024);
    CHECK(case_save(&c, false, &err) == ED_SAVE_FAILED && err == PLAT_ERR_DISK_FULL);
    case_intact(&c, "disk full");
    /* The fault is for one save only. */
    CHECK(case_save(&c, false, &err) == ED_SAVE_OK && case_has_text(&c, c.path));
    case_end(&c);
}

TEST(fail_flush) {
    Case c;
    CHECK(case_begin(&c, L"flush", 200 * 1024));
    PlatErr err = 0;
    edfile_test_fault(ED_FAULT_FLUSH, 0);
    CHECK(case_save(&c, false, &err) == ED_SAVE_FAILED && err == PLAT_ERR_WRITE_FAULT);
    case_intact(&c, "flush");
    case_end(&c);
}

static void set_written(const wchar_t *path, uint64_t t) {
    HANDLE h = CreateFileW(path, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, 0, NULL);
    FILETIME ft = { (DWORD)t, (DWORD)(t >> 32) };
    CHECK(h != INVALID_HANDLE_VALUE && SetFileTime(h, NULL, NULL, &ft));
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

TEST(fail_changed_on_disk) {
    Case c;
    CHECK(case_begin(&c, L"changed", 4000));
    PlatErr err;
    /* 1. Another write with a new size. */
    static const char other1[] = "another program wrote this\n";
    CHECK(write_bytes(c.path, other1, sizeof other1 - 1));
    CHECK(case_save(&c, false, &err) == ED_SAVE_CHANGED);
    CHECK(same_bytes(c.path, other1, sizeof other1 - 1) && count_in(c.dir, L"*") == 1);
    CHECK(case_save(&c, true, &err) == ED_SAVE_OK && case_has_text(&c, c.path));   /* "Overwrite" */

    /* 2. The same size, a new written time. */
    size_t n;
    char *mine = case_text(&c, &n);
    char *other2 = malloc(n);
    memset(other2, 'z', n);
    CHECK(write_bytes(c.path, other2, n));
    set_written(c.path, c.r->info.disk.written + 20000000ull);
    CHECK(case_save(&c, false, &err) == ED_SAVE_CHANGED);
    CHECK(same_bytes(c.path, other2, n) && count_in(c.dir, L"*") == 1);
    CHECK(case_save(&c, true, &err) == ED_SAVE_OK && same_bytes(c.path, mine, n));

    /* 3. A delete and a new file with the same name, size and written time: only the identity differs. */
    CHECK(DeleteFileW(c.path));
    CHECK(write_bytes(c.path, other2, n));
    set_written(c.path, c.r->info.disk.written);
    PlatFileInfo now;
    CHECK(plat_path_info(c.path, false, &now) && now.size == c.r->info.disk.size &&
          now.written == c.r->info.disk.written && !plat_same_file(&now, &c.r->info.disk));
    CHECK(case_save(&c, false, &err) == ED_SAVE_CHANGED);
    CHECK(same_bytes(c.path, other2, n) && count_in(c.dir, L"*") == 1);
    CHECK(case_save(&c, true, &err) == ED_SAVE_OK && same_bytes(c.path, mine, n));
    CHECK(lines_hash(&c.l) == c.text_hash);
    free(mine);
    free(other2);
    case_end(&c);
}

TEST(fail_replace_refused) {
    Case c;
    CHECK(case_begin(&c, L"refused", 4000));
    PlatErr err = 0;
    edfile_test_fault(ED_FAULT_REPLACE, 0);
    CHECK(case_save(&c, false, &err) == ED_SAVE_FAILED && err == PLAT_ERR_ACCESS_DENIED);
    case_intact(&c, "replace refused");
    case_end(&c);
}

TEST(fail_replace_removed_target) {
    Case c;
    CHECK(case_begin(&c, L"removed", 4000));
    PlatErr err = 0;
    edfile_test_fault(ED_FAULT_REPLACE_GONE, 0);
    EdSave s = case_save(&c, false, &err);
    CHECK(s == ED_SAVE_OK || s == ED_SAVE_KEPT);
    if (s == ED_SAVE_OK) {
        /* The temporary file got the name of the target. */
        CHECK(case_has_text(&c, c.path) && count_in(c.dir, L"*") == 1);
    } else {
        /* The temporary file holds the text. */
        wchar_t pat[MAX_PATH * 2], tmp[MAX_PATH * 2];
        _snwprintf(pat, MAX_PATH * 2, L"%ls\\*.tmp", c.dir);
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileW(pat, &fd);
        CHECK(f != INVALID_HANDLE_VALUE);
        if (f != INVALID_HANDLE_VALUE) {
            _snwprintf(tmp, MAX_PATH * 2, L"%ls\\%ls", c.dir, fd.cFileName);
            FindClose(f);
            CHECK(case_has_text(&c, tmp));
        }
    }
    CHECK(lines_hash(&c.l) == c.text_hash);
    case_end(&c);
}

#ifdef _WIN32
TEST(fail_target_held_open) {
    Case c;
    CHECK(case_begin(&c, L"held", 4000));
    HANDLE h = CreateFileW(c.path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    PlatErr err = 0;
    CHECK(case_save(&c, false, &err) == ED_SAVE_FAILED && err != PLAT_ERR_SUCCESS);
    case_intact(&c, "held open");
    CloseHandle(h);
    case_intact(&c, "held open, after the close");
    case_end(&c);
}
#endif

TEST(fail_stop_before_replace) {
    Case c;
    CHECK(case_begin(&c, L"stop", 4000));
    PlatErr err = 0;
    edfile_test_fault(ED_FAULT_STOP, 0);
    CHECK(case_save(&c, false, &err) == ED_SAVE_FAILED && err == PLAT_ERR_CANCELLED);
    CHECK(same_bytes(c.path, c.orig, c.n));
    CHECK(count_in(c.dir, L"*.~conq-*.tmp") == 1);   /* as a crash: the temporary file stays */
    wchar_t pat[MAX_PATH * 2], tmp[MAX_PATH * 2];
    _snwprintf(pat, MAX_PATH * 2, L"%ls\\*.tmp", c.dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f != INVALID_HANDLE_VALUE) {
        _snwprintf(tmp, MAX_PATH * 2, L"%ls\\%ls", c.dir, fd.cFileName);
        FindClose(f);
        CHECK(case_has_text(&c, tmp));
    }
    CHECK(delete_tmp(c.dir) == 1);
    case_intact(&c, "stop");
    case_end(&c);
}

/* ---- a crash during the save ----------------------------------------------------------------------------------- */

#define CRASH_LINES 131072   /* 64 bytes each: 8 MB */

/* Text A or B of the crash test: CRASH_LINES lines of 63 characters, each with "\n" after it. */
static char *crash_text(char tag, unsigned seed) {
    char *b = malloc((size_t)CRASH_LINES * 64);
    for (int i = 0; i < CRASH_LINES; i++) {
        char *l = b + (size_t)i * 64;
        int k = sprintf(l, "%c %08d %08u ", tag, i, seed);
        memset(l + k, tag == 'A' ? 'a' : 'b', (size_t)(63 - k));
        l[63] = '\n';
    }
    return b;
}

static int crash_count(void *u) { (void)u; return CRASH_LINES + 1; }
static const char *crash_line(void *u, int i, int *len) {
    if (i == CRASH_LINES) { *len = 0; return ""; }
    *len = 63;
    return (const char *)u + (size_t)i * 64;
}

/* The child: load the file, then save B and A in turn until the parent kills it. */
static int child_save(const wchar_t *path, unsigned seed) {
    char *a = crash_text('A', seed), *b = crash_text('B', seed);
    EdLoad *r = edload_read(path, 0, NULL);
    if (!r || r->info.kind != ED_KIND_TEXT) return 2;
    EdText ta = { a, crash_count, crash_line }, tb = { b, crash_count, crash_line };
    for (unsigned i = 0;; i++) {
        EdSaveArgs s = { .text = (i & 1) ? &ta : &tb, .force = true };
        edfile_save_text(path, &r->info, &s);
    }
}

TEST(crash_during_save) {
    wchar_t dir[MAX_PATH * 2], path[MAX_PATH * 2], exe[MAX_PATH * 2];
    fx_dir(L"crash");
    fx_path(dir, L"crash");
    _snwprintf(path, MAX_PATH * 2, L"%ls\\text.txt", dir);
    unsigned seed = GetTickCount();
    char *a = crash_text('A', seed), *b = crash_text('B', seed);
    size_t n = (size_t)CRASH_LINES * 64;
    CHECK(write_bytes(path, a, n));
    CHECK(plat_exe_path(exe, MAX_PATH * 2) > 0);
    srand(seed);
    int as = 0, bs = 0, bad = 0, tmps = 0;
    for (int run = 0; run < 20; run++) {
        wchar_t cmd[MAX_PATH * 6];
        _snwprintf(cmd, MAX_PATH * 6, L"\"%ls\" --child-save \"%ls\" %u", exe, path, seed);
        PlatProcSpec spec = { .exe = exe, .cmdline = cmd, .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_KILL_ON_CLOSE };
        PlatProc *p = plat_proc_start(&spec);
        CHECK(p != NULL);
        if (!p) break;
        int ms = 5 + rand() % 296;
        Sleep((DWORD)ms);
        plat_proc_kill(p, 9);
        CHECK(plat_wait(p, 10000));
        plat_proc_free(p);
        size_t m;
        char *got = read_bytes(path, &m);
        if (got && m == n && !memcmp(got, a, n)) as++;
        else if (got && m == n && !memcmp(got, b, n)) bs++;
        else {
            bad++;
            DWORD why = got ? 0 : GetLastError();
            printf("  run %d (%d ms): the file has %zu bytes, not all of A or all of B (open error %lu)\n", run, ms, m,
                   (unsigned long)why);
            wchar_t pat[MAX_PATH * 2];   /* the files of the folder, for the cause */
            _snwprintf(pat, MAX_PATH * 2, L"%ls\\*", dir);
            WIN32_FIND_DATAW fd;
            HANDLE fh = FindFirstFileW(pat, &fd);
            if (fh != INVALID_HANDLE_VALUE) {
                do if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                    printf("    %ls: %llu bytes\n", fd.cFileName,
                           ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
                while (FindNextFileW(fh, &fd));
                FindClose(fh);
            }
        }
        free(got);
        tmps += delete_tmp(dir);
    }
    printf("  20 kills (seed %u): %d times all of text A, %d times all of text B, %d mixed; %d temporary files "
           "deleted\n", seed, as, bs, bad, tmps);
    CHECK(bad == 0 && as + bs == 20);
    /* A deleted file can stay visible for a short time while another program (a virus scanner) has it open. */
    for (int k = 0; k < 100 && count_in(dir, L"*") != 1; k++) { Sleep(50); tmps += delete_tmp(dir); }
    CHECK(count_in(dir, L"*") == 1);
    free(a);
    free(b);
}

TEST(changed_on_disk) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"changed.txt");
    CHECK(write_bytes(p, "first\n", 6));
    EdLoad *r = edload_read(p, 0, NULL);
    CHECK(r != NULL);
    if (!r) return;
    CHECK(write_bytes(p, "another program\n", 16));
    Lines l = split(r->text, r->len);
    set_line(&l, 0, "mine");
    PlatErr err;
    CHECK(save_lines(p, &r->info, &l, false, &err, NULL) == ED_SAVE_CHANGED);
    CHECK(same_bytes(p, "another program\n", 16));
    CHECK(save_lines(p, &r->info, &l, true, &err, NULL) == ED_SAVE_OK);   /* "Overwrite" */
    CHECK(same_bytes(p, "mine\n", 5));
    /* A file that was deleted after the load is gone. */
    CHECK(DeleteFileW(p));
    CHECK(save_lines(p, &r->info, &l, false, &err, NULL) == ED_SAVE_GONE);
    CHECK(GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES);
    CHECK(save_lines(p, &r->info, &l, true, &err, NULL) == ED_SAVE_OK);
    CHECK(same_bytes(p, "mine\n", 5));
    /* A read-only document is not saved. */
    r->info.read_only = ED_RO_EOL;
    CHECK(save_lines(p, &r->info, &l, true, &err, NULL) == ED_SAVE_READ_ONLY);
    CHECK(tmp_files() == 0);
    lines_free(&l);
    edload_free(r);
}


/* ---- loader thread --------------------------------------------------------------------------------------------- */

static volatile LONG wakes;
static void on_wake(void *user) { (void)user; InterlockedIncrement(&wakes); }

TEST(loader_tickets) {
    wchar_t big[MAX_PATH * 2], small[MAX_PATH * 2];
    fx_path(big, L"big.txt");
    fx_path(small, L"small.txt");
    size_t n = 12u * 1024u * 1024u;
    char *data = malloc(n);
    for (size_t i = 0; i < n; i++) data[i] = (i % 64 == 63) ? '\n' : (char)('a' + i % 26);
    CHECK(write_bytes(big, data, n));
    free(data);
    CHECK(write_bytes(small, "small\n", 6));

    EdLoader *l = edload_start(on_wake, NULL);
    CHECK(l != NULL);
    if (!l) return;
    wakes = 0;
    uint64_t a = edload_request(l, small, 0);
    CHECK(a != 0 && edload_wait(l, a, 10000));
    EdLoad *r = edload_take(l, a);
    CHECK(r && r->ticket == a && r->info.kind == ED_KIND_TEXT && r->len == 6 && !memcmp(r->text, "small\n", 6));
    for (int k = 0; k < 200 && wakes < 1; k++) Sleep(5);   /* the wake call comes after the result */
    CHECK(wakes == 1);
    CHECK(edload_take(l, a) == NULL);   /* one time only */
    edload_free(r);

    /* The big file keeps the worker busy; the small one waits in the queue. Cancel both. */
    uint64_t b = edload_request(l, big, 0);
    uint64_t c = edload_request(l, small, 0);
    edload_cancel(l, c);
    edload_cancel(l, b);
    CHECK(edload_wait(l, b, 10000) && edload_wait(l, c, 10000));
    CHECK(edload_take(l, b) == NULL && edload_take(l, c) == NULL);

    /* A ticket cancelled after its result came: the result goes. */
    uint64_t d = edload_request(l, small, 0);
    CHECK(edload_wait(l, d, 10000));
    edload_cancel(l, d);
    CHECK(edload_take(l, d) == NULL);

    /* A big file that is not cancelled arrives whole. */
    uint64_t e = edload_request(l, big, 0);
    CHECK(edload_wait(l, e, 30000));
    r = edload_take(l, e);
    CHECK(r && r->len == n && r->info.kind == ED_KIND_TEXT);
    edload_free(r);
    uint64_t f = edload_request(l, big, 0);   /* still in work when the loader stops */
    (void)f;
    edload_stop(l);
}

/* ---- sniff (docs/plans/m10-preview-all-text.md, section 2.2) ---------------------------------------------------- */

static EdFileInfo sniff_of(const void *b, size_t n, uint64_t size, uint32_t cp) {
    EdFileInfo i;
    memset(&i, 0, sizeof i);
    i.disk.attrs = PLAT_ATTR_ARCHIVE;
    i.disk.links = 1;
    i.disk.size = size;
    edfile_sniff((const uint8_t *)b, n, size, cp, &i);
    return i;
}

TEST(sniff_samples) {
    /* UTF-8 that the sample end cuts in a character (the first two bytes of U+20AC): text, UTF-8. */
    char s[64];
    size_t n = 0;
    for (int k = 0; k < 5; k++) { memcpy(s + n, "caf\xC3\xA9 ", 6); n += 6; }
    s[n++] = '\xE2';
    s[n++] = '\x82';
    EdFileInfo i = sniff_of(s, n, n + 100, 1252);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UTF8 && i.disk.size == n + 100);
    /* The same bytes as the full file: the cut character is in the file, so it is ANSI. */
    i = sniff_of(s, n, n, 1252);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_ANSI && i.disk.size == n);
    i = sniff_of(s, n, n + 100, 65001);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UTF8 && i.read_only == 0);

    /* A zero byte: hex. */
    i = sniff_of("abc\0def\n", 8, 100000, 1252);
    CHECK(i.kind == ED_KIND_HEX && i.disk.size == 100000);

    /* UTF-16 LE without a BOM: text. */
    i = sniff_of("h\0e\0l\0l\0o\0\r\0\n\0w\0", 16, 4000, 1252);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UTF16LE && !i.bom && i.disk.size == 4000);

    /* An empty sample: text. */
    i = sniff_of("", 0, 0, 1252);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UTF8 && i.disk.size == 0);
    i = sniff_of(NULL, 0, 0, 1252);
    CHECK(i.kind == ED_KIND_TEXT && i.disk.size == 0);

    /* Windows-1252 bytes: text, ANSI. */
    i = sniff_of("caf\xE9\n", 5, 5, 1252);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_ANSI && i.code_page == 1252);
    i = sniff_of("caf\xE9\n", 5, 50000, 1252);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_ANSI && i.code_page == 1252 && i.disk.size == 50000);

    /* The sample of a file of ED_TEXT_MAX + 1 bytes: text, not too large. */
    char *big = malloc(ED_SNIFF_BYTES);
    CHECK(big != NULL);
    if (!big) return;
    for (size_t k = 0; k < ED_SNIFF_BYTES; k++) big[k] = (k % 80 == 79) ? '\n' : (char)('a' + k % 26);
    i = sniff_of(big, ED_SNIFF_BYTES, (uint64_t)ED_TEXT_MAX + 1, 1252);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UTF8 && i.disk.size == (uint64_t)ED_TEXT_MAX + 1);
    EdFileInfo whole;
    memset(&whole, 0, sizeof whole);
    whole.disk.links = 1;
    whole.disk.size = (uint64_t)ED_TEXT_MAX + 1;
    edfile_classify((const uint8_t *)big, ED_SNIFF_BYTES, 1252, &whole);
    CHECK(whole.kind == ED_KIND_TOO_LARGE);   /* the classify of the full file would say this */

    /* One line of 16 KB of U+20AC in Windows-1252 is 48 KB of UTF-8: the sample cannot show the length of the
     * line in the file, so the sniff says text. */
    memset(big, 0x80, ED_SNIFF_BYTES);
    i = sniff_of(big, ED_SNIFF_BYTES, 1000000, 1252);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_ANSI);
    free(big);
}

TEST(loader_sniff) {
    wchar_t text[MAX_PATH * 2], zero[MAX_PATH * 2], late[MAX_PATH * 2], none[MAX_PATH * 2];
    fx_path(text, L"sniff 20 MB.txt");
    fx_path(zero, L"sniff zero.dat");
    fx_path(late, L"sniff late zero.dat");
    fx_path(none, L"sniff missing.txt");
    size_t n = 20u * 1024u * 1024u;
    char *data = malloc(n);
    CHECK(data != NULL);
    if (!data) return;
    for (size_t i = 0; i < n; i++) data[i] = (i % 64 == 63) ? '\n' : (char)('a' + i % 26);
    CHECK(write_bytes(text, data, n));
    size_t zn = 200000;
    data[100] = 0;
    CHECK(write_bytes(zero, data, zn));
    data[100] = 'x';
    data[ED_SNIFF_BYTES + 100] = 0;   /* a zero byte after the sample */
    CHECK(write_bytes(late, data, zn));
    free(data);

    EdLoad *r = edload_read(text, ED_LOAD_SNIFF, NULL);
    CHECK(r && r->info.kind == ED_KIND_TEXT && r->text == NULL && r->len == 0 && r->map == NULL);
    CHECK(r && r->info.disk.size == n && r->info.encoding == ED_ENC_UTF8);
    edload_free(r);
    r = edload_read(text, 0, NULL);   /* a full load of the same file is too large */
    CHECK(r && r->info.kind == ED_KIND_TOO_LARGE);
    edload_free(r);

    r = edload_read(zero, ED_LOAD_SNIFF, NULL);
    CHECK(r && r->info.kind == ED_KIND_HEX && r->text == NULL && r->info.disk.size == zn);
    edload_free(r);

    /* The sniff reads only the sample; the full load finds the zero byte. */
    r = edload_read(late, ED_LOAD_SNIFF, NULL);
    CHECK(r && r->info.kind == ED_KIND_TEXT && r->text == NULL && r->info.disk.size == zn);
    edload_free(r);
    r = edload_read(late, 0, NULL);
    CHECK(r && r->info.kind == ED_KIND_HEX);
    edload_free(r);

    /* A copy from an archive stays read-only; a file that is not there is an error. */
    r = edload_read(zero, ED_LOAD_SNIFF | ED_LOAD_COPY, NULL);
    CHECK(r && (r->info.read_only & ED_RO_COPY));
    edload_free(r);
    r = edload_read(none, ED_LOAD_SNIFF, NULL);
    CHECK(r && r->info.kind == ED_KIND_ERROR && r->text == NULL);
    edload_free(r);

    /* A cancelled sniff gives an error, not a verdict. */
    PlatAtomic stop;
    plat_atomic_set(&stop, 1);
    r = edload_read(text, ED_LOAD_SNIFF, &stop);
    CHECK(r && r->info.kind == ED_KIND_ERROR && r->err == PLAT_ERR_CANCELLED);
    edload_free(r);
}

/* The wake function of loader_first: it takes the results in the order that the worker gives them. The worker calls
 * it after a result and before it takes the next request. The call waits for the go event, so the worker stays busy
 * while the test puts more requests in the queue. */
static struct {
    EdLoader *l;
    HANDLE go;
    uint64_t ticket[4];
    volatile LONG order[4], count;
} first;
static void first_wake(void *user) {
    (void)user;
    WaitForSingleObject(first.go, 10000);
    for (int k = 0; k < 4; k++) {
        EdLoad *r = edload_take(first.l, first.ticket[k]);
        if (!r) continue;
        LONG at = first.count;                     /* only this thread counts */
        if (at >= 0 && at < 4) first.order[at] = k;
        InterlockedIncrement(&first.count);        /* last: the test reads the order when it sees the count */
        edload_free(r);
    }
}

/* Requests tickets 1 to n - 1 (flags in flags[]) while the worker is busy with ticket 0, then lets the worker go.
 * True when all n results came. */
static bool first_round(const wchar_t *path, int n, const uint32_t *flags) {
    ResetEvent(first.go);
    memset((void *)first.ticket, 0, sizeof first.ticket);
    memset((void *)first.order, 0xFF, sizeof first.order);
    first.count = 0;
    first.ticket[0] = edload_request(first.l, path, 0);
    bool ok = first.ticket[0] && edload_wait(first.l, first.ticket[0], 10000);   /* now in the wake call */
    for (int k = 1; k < n; k++) {
        first.ticket[k] = edload_request(first.l, path, flags[k]);
        ok = ok && first.ticket[k];
    }
    SetEvent(first.go);
    for (int k = 1; k < n; k++) ok = ok && edload_wait(first.l, first.ticket[k], 10000);
    for (int k = 0; k < 400 && first.count < n; k++) Sleep(5);   /* the wake call comes after the result */
    if (first.count != n) ok = false;
    printf("  order:");
    for (int k = 0; k < n; k++) printf(" %ld", first.order[k]);
    printf("\n");
    return ok;
}

TEST(loader_first) {
    wchar_t small[MAX_PATH * 2];
    fx_path(small, L"first small.txt");
    CHECK(write_bytes(small, "small\n", 6));
    memset((void *)&first, 0, sizeof first);
    first.go = CreateEventW(NULL, TRUE, FALSE, NULL);
    first.l = edload_start(first_wake, NULL);
    CHECK(first.go != NULL && first.l != NULL);
    if (!first.go || !first.l) return;

    /* A normal request, then an ED_LOAD_FIRST request: the ED_LOAD_FIRST result comes first. */
    const uint32_t a[3] = { 0, 0, ED_LOAD_FIRST };
    CHECK(first_round(small, 3, a));
    CHECK(first.order[0] == 0 && first.order[1] == 2 && first.order[2] == 1);

    /* Two ED_LOAD_FIRST requests, then a normal one: the last ED_LOAD_FIRST request is at the head, and the normal
     * request goes after them (the tail is correct after a head insert into an empty queue). */
    const uint32_t b[4] = { 0, ED_LOAD_FIRST, ED_LOAD_FIRST, 0 };
    CHECK(first_round(small, 4, b));
    CHECK(first.order[0] == 0 && first.order[1] == 2 && first.order[2] == 1 && first.order[3] == 3);

    /* A cancelled ED_LOAD_FIRST request at the head gives no result; the queue continues. */
    const uint32_t c[3] = { 0, 0, ED_LOAD_FIRST | ED_LOAD_SNIFF };
    ResetEvent(first.go);
    first.ticket[0] = edload_request(first.l, small, 0);
    CHECK(edload_wait(first.l, first.ticket[0], 10000));
    first.ticket[1] = edload_request(first.l, small, c[1]);
    first.ticket[2] = edload_request(first.l, small, c[2]);
    first.count = 0;
    edload_cancel(first.l, first.ticket[2]);
    SetEvent(first.go);
    CHECK(edload_wait(first.l, first.ticket[1], 10000) && edload_wait(first.l, first.ticket[2], 10000));
    for (int k = 0; k < 400 && first.count < 2; k++) Sleep(5);
    CHECK(first.count == 2 && first.order[0] == 0 && first.order[1] == 1);
    CHECK(edload_take(first.l, first.ticket[2]) == NULL);

    edload_stop(first.l);
    CloseHandle(first.go);
}

/* ---- indentation ----------------------------------------------------------------------------------------------- */

static EdIndent indent_of(const char *text) {
    Lines l = split(text, strlen(text));
    EdText t = text_of(&l);
    EdIndent r = ed_detect_indent(&t);
    lines_free(&l);
    return r;
}

TEST(indentation) {
    EdIndent i = indent_of("a:\n  b:\n    c\n  d\ne\n  f\n");
    CHECK(!i.tabs && i.width == 2);
    i = indent_of("int f(void) {\n    if (x) {\n        y();\n    }\n    /*\n     * note\n     */\n}\n");
    CHECK(!i.tabs && i.width == 4);
    i = indent_of("void f() {\n\tif (x) {\n\t\ty();\n\t}\n}\n");
    CHECK(i.tabs);
    i = indent_of("a\n        b\nc\n        d\n");
    CHECK(!i.tabs && i.width == 8);
    i = indent_of("no indentation\nat all\n");
    CHECK(!i.tabs && i.width == 4);
    i = indent_of("");
    CHECK(!i.tabs && i.width == 4);
}

/* ---- hex ------------------------------------------------------------------------------------------------------- */

TEST(hex_reader) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"data.bin");
    size_t n = 200000;
    unsigned char *data = malloc(n);
    for (size_t i = 0; i < n; i++) data[i] = (unsigned char)(i * 7 + (i >> 9));
    memcpy(data, "Hello, world!\n\x01\xFF", 16);
    CHECK(write_bytes(p, data, n));
    EdHex *h = edhex_open(p);
    CHECK(h != NULL);
    if (!h) { free(data); return; }
    CHECK(edhex_size(h) == n);
    char row[ED_HEX_ROW_TEXT];
    int len = edhex_row(h, 0, row, (int)sizeof row);
    const char *want = "00000000  48 65 6c 6c 6f 2c 20 77  6f 72 6c 64 21 0a 01 ff  Hello, world!...";
    CHECK(len == (int)strlen(want) && !strcmp(row, want));
    if (strcmp(row, want)) printf("  got \"%s\"\n", row);
    /* across two blocks */
    uint8_t b[32];
    CHECK(edhex_read(h, ED_HEX_BLOCK - 10, b, 32) == 32 && !memcmp(b, data + ED_HEX_BLOCK - 10, 32));
    /* across all blocks, more than the cache holds, then back to the start */
    bool same = true;
    for (uint64_t off = 0; off < n; off += 4093) {
        int k = edhex_read(h, off, b, 32);
        size_t want_k = n - off < 32 ? n - off : 32;
        if (k != (int)want_k || memcmp(b, data + off, (size_t)k)) same = false;
    }
    CHECK(same);
    CHECK(edhex_read(h, 0, b, 16) == 16 && !memcmp(b, data, 16));
    /* at the end */
    CHECK(edhex_read(h, n - 5, b, 16) == 5 && !memcmp(b, data + n - 5, 5));
    CHECK(edhex_read(h, n, b, 16) == 0);
    len = edhex_row(h, n - 5, row, (int)sizeof row);
    CHECK(len == 10 + 49 + 1 + 5);
    CHECK(!strncmp(row, "00030d3b  ", 10) && row[10 + 3 * 5] == ' ' && row[10 + 3 * 5 + 1] == ' ');
    /* the file is not held open: it can be renamed */
    wchar_t q[MAX_PATH * 2];
    fx_path(q, L"data renamed.bin");
    CHECK(MoveFileW(p, q) != 0);
    edhex_close(h);
    free(data);
}

/* ---- the text fixture ------------------------------------------------------------------------------------------ */

typedef struct FixtureCounts { int loaded, saved, hex, read_only, large; } FixtureCounts;

/* Loads each file in dir and its subfolders. Each file that can be saved is copied, saved without a change and
 * compared. */
static void fixture_folder(const wchar_t *dir, FixtureCounts *c) {
    wchar_t pat[MAX_PATH * 2];
    _snwprintf(pat, MAX_PATH * 2, L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    CHECK(f != INVALID_HANDLE_VALUE);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        wchar_t src[MAX_PATH * 2], copy[MAX_PATH * 2];
        _snwprintf(src, MAX_PATH * 2, L"%ls\\%ls", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { fixture_folder(src, c); continue; }
        EdLoad *r = edload_read(src, 0, NULL);
        CHECK(r != NULL && r->info.kind != ED_KIND_ERROR);
        if (!r) continue;
        c->loaded++;
        if (r->info.kind == ED_KIND_HEX) c->hex++;
        if (r->info.kind == ED_KIND_TOO_LARGE) c->large++;
        if (r->info.kind == ED_KIND_TEXT && r->info.read_only) c->read_only++;
        if (r->info.kind == ED_KIND_TEXT && r->info.read_only == 0) {
            size_t n;
            char *orig = read_bytes(src, &n);
            fx_path(copy, L"fixture copy");
            bool ok = orig && round_trip(copy, orig, n);
            if (!ok) printf("  FAIL round trip: %ls\n", src);
            CHECK(ok);
            c->saved++;
            free(orig);
            DeleteFileW(copy);
        }
        edload_free(r);
    } while (FindNextFileW(f, &fd));
    FindClose(f);
}

TEST(text_fixture) {
    wchar_t dir[MAX_PATH];
    DWORD dn = GetEnvironmentVariableW(L"CONQ_TEXT_FIXTURE", dir, MAX_PATH);
    if (!dn || dn >= MAX_PATH) {
        printf("  skipped: CONQ_TEXT_FIXTURE is not set (tools\\make_text_fixture.ps1 makes the folder)\n");
        return;
    }
    FixtureCounts c = { 0 };
    fixture_folder(dir, &c);
    printf("  %d files loaded: %d saved without a change and compared, %d read-only, %d hex, %d too large\n",
           c.loaded, c.saved, c.read_only, c.hex, c.large);
    CHECK(c.loaded > 0 && c.saved > 0);
}

int main(void) {
    int argc = 0;
    PlatChar **argv = plat_args(&argc);
    if (argv && argc >= 4 && !wcscmp(argv[1], L"--child-save")) {
        int rc = child_save(argv[2], (unsigned)wcstoul(argv[3], NULL, 10));
        plat_args_free(argv);
        return rc;
    }
    plat_args_free(argv);
    fx_begin(L"edfile");
    RUN(classification_table);
    RUN(read_only_proofs);
    RUN(attribute_and_links_on_disk);
    RUN(utf16_text);
    RUN(save_without_change);
    RUN(ansi_round_trip);
    RUN(ansi_unstorable);
    RUN(mixed_map_edits);
    RUN(save_after_edit);
    RUN(save_long_name);
    RUN(locked_target);
    RUN(zone_identifier_survives);
    RUN(save_keeps_metadata);
    RUN(save_while_open_elsewhere);
    RUN(save_through_link);
    RUN(changed_on_disk);
    RUN(fail_target_deleted);
    RUN(fail_read_only_attribute);
    RUN(fail_folder_denied);
    RUN(fail_disk_full);
    RUN(fail_flush);
    RUN(fail_changed_on_disk);
    RUN(fail_replace_refused);
    RUN(fail_replace_removed_target);
#ifdef _WIN32
    RUN(fail_target_held_open);
#endif
    RUN(fail_stop_before_replace);
    RUN(crash_during_save);
    RUN(loader_tickets);
    RUN(sniff_samples);
    RUN(loader_sniff);
    RUN(loader_first);
    RUN(indentation);
    RUN(hex_reader);
    RUN(text_fixture);
    fx_end();
    return TEST_EXIT();
}
