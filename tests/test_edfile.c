/* The editor's file model (src/ed/edfile.c) and the hex reader (src/ed/edhex.c): the classification table, load
 * and save without a change, a save after an edit, a locked target, the Zone.Identifier stream, a symbolic link,
 * "changed on disk", a cancelled load ticket, the indentation, and the hex rows.
 *
 * Fixtures only under %TEMP%\Conqueror-edfile-<pid>. When CONQ_TEXT_FIXTURE names a folder from
 * tools/make_text_fixture.ps1, each file there is also loaded, and each file that can be saved is copied and saved
 * without a change. */
#include "test.h"
#include "edfile.h"
#include "edhex.h"

#include <stdlib.h>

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

/* Lines as Bare keeps them: split at "\n", and a "\r" before the "\n" removed. */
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

static int lines_count(void *u) { return ((Lines *)u)->n; }
static const char *lines_line(void *u, int i, int *len) {
    Lines *l = u;
    *len = l->len[i];
    return l->s[i];
}
static EdText text_of(Lines *l) { return (EdText){ l, lines_count, lines_line }; }

static int tmp_files(void) {
    wchar_t pat[MAX_PATH * 2];
    fx_path(pat, L"*.tmp");
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    int n = 0;
    if (f != INVALID_HANDLE_VALUE) {
        do n++; while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    return n;
}

static EdFileInfo classify(const char *b, size_t n, uint32_t attrs, uint32_t links) {
    EdFileInfo i;
    memset(&i, 0, sizeof i);
    i.disk.attrs = attrs;
    i.disk.links = links;
    i.disk.size = n;
    edfile_classify((const uint8_t *)b, n, &i);
    return i;
}

/* ---- classification -------------------------------------------------------------------------------------------- */

TEST(classification_table) {
    EdFileInfo i = classify("abc\nd\n", 6, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UTF8 && !i.bom && i.eol == ED_EOL_LF);
    CHECK(i.final_newline && i.read_only == 0 && i.longest_line == 3);
    CHECK(i.hash == ed_hash(ED_HASH_START, "abc\nd\n", 6));

    i = classify("\xEF\xBB\xBF" "a\r\nb", 7, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.bom && i.eol == ED_EOL_CRLF && !i.final_newline && i.read_only == 0);

    i = classify("\xFF\xFE" "a\0\r\0\n\0", 8, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UTF16LE && i.bom && i.eol == ED_EOL_CRLF);
    CHECK(i.read_only == ED_RO_ENCODING && i.final_newline);

    i = classify("\xFE\xFF\0a\0\n\0b", 8, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UTF16BE && i.eol == ED_EOL_LF && !i.final_newline);
    CHECK(i.read_only == ED_RO_ENCODING);

    i = classify("a\xC3\x28\n", 4, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.encoding == ED_ENC_UNKNOWN && i.read_only == ED_RO_ENCODING);
    i = classify("\xED\xA0\x80", 3, PLAT_ATTR_ARCHIVE, 1);   /* a surrogate in UTF-8 */
    CHECK(i.encoding == ED_ENC_UNKNOWN);
    i = classify("caf\xC3\xA9 \xF0\x9F\x98\x80", 10, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.encoding == ED_ENC_UTF8 && i.read_only == 0 && i.eol == ED_EOL_NONE);

    i = classify("a\0b", 3, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_HEX);

    i = classify("a\nb\n", 4, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.eol == ED_EOL_LF && i.read_only == 0);
    i = classify("a\r\nb\r\n", 6, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.eol == ED_EOL_CRLF && i.read_only == 0);
    i = classify("a\rb\r", 4, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.eol == ED_EOL_CR && i.read_only == ED_RO_EOL && i.kind == ED_KIND_TEXT);
    i = classify("a\nb\r\nc", 6, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.eol == ED_EOL_MIXED && i.read_only == ED_RO_EOL && !i.final_newline);

    i = classify("a\nb", 3, PLAT_ATTR_ARCHIVE, 1);
    CHECK(!i.final_newline && i.read_only == 0);

    i = classify("", 0, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT && i.eol == ED_EOL_NONE && i.read_only == 0 && !i.final_newline);

    char *longline = malloc(40001);
    memset(longline, 'x', 40000);
    longline[40000] = '\n';
    i = classify(longline, 40001, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_HEX && i.longest_line == 40000);
    i = classify(longline + 40000 - ED_LINE_MAX, ED_LINE_MAX, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.kind == ED_KIND_TEXT);     /* exactly the limit */
    /* Bare splits only at LF: lone CRs do not end a line, so many short CR lines make one long line. */
    for (int k = 0; k < 2000; k++) memcpy(longline + k * 20, "xxxxxxxxxxxxxxxxxxx\r", 20);
    i = classify(longline, 40000, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.eol == ED_EOL_CR && i.kind == ED_KIND_HEX && i.longest_line == 40000);
    memcpy(longline + 20001, "\n", 1);
    i = classify(longline, 40000, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.eol == ED_EOL_MIXED && i.kind == ED_KIND_TEXT && i.longest_line == 20001);
    free(longline);
    i = classify("a\rb\r\nc\r", 7, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.longest_line == 3);        /* "a\rb"; the CR before the LF is not counted */
    /* UTF-16: the length is in UTF-8 bytes, as Bare gets the text */
    i = classify("\xFF\xFE" "\xE9\0" "\x20\x20" "\x3D\xD8\x00\xDE" "\r\0\n\0" "a\0", 16, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.encoding == ED_ENC_UTF16LE && i.longest_line == 9);   /* 2 + 3 + 4 bytes */
    i = classify("\xFF\xFE" "a\0\r\0b\0", 8, PLAT_ATTR_ARCHIVE, 1);
    CHECK(i.eol == ED_EOL_CR && i.longest_line == 3);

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
    edfile_classify(NULL, 0, &big);
    CHECK(big.kind == ED_KIND_TOO_LARGE);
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
        EdText t = text_of(&l);
        PlatErr err;
        CHECK(edfile_save_lines(p, &r->info, &t, false, &err) == ED_SAVE_READ_ONLY);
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
    CHECK(r && r->info.kind == ED_KIND_TEXT && r->info.encoding == ED_ENC_UTF16LE);
    CHECK(r && r->len == 4 && !memcmp(r->text, "a\xC3\xA9\n", 4));
    edload_free(r);
    fx_path(p, L"utf16be.txt");
    CHECK(write_bytes(p, "\xFE\xFF\0a\0b", 6));
    r = edload_read(p, 0, NULL);
    CHECK(r && r->info.encoding == ED_ENC_UTF16BE && r->len == 2 && !memcmp(r->text, "ab", 2));
    edload_free(r);
}

/* ---- save ------------------------------------------------------------------------------------------------------ */

/* Load, save without a change, compare all bytes. */
static bool round_trip(const wchar_t *path, const char *data, size_t n) {
    if (!write_bytes(path, data, n)) return false;
    EdLoad *r = edload_read(path, 0, NULL);
    if (!r || r->info.kind != ED_KIND_TEXT || r->info.read_only) { edload_free(r); return false; }
    Lines l = split(r->text, r->len);
    EdText t = text_of(&l);
    PlatErr err;
    EdSave s = edfile_save_lines(path, &r->info, &t, false, &err);
    bool ok = s == ED_SAVE_OK && same_bytes(path, data, n);
    uint64_t h = r->info.hash;
    ok = ok && h == ed_hash(ED_HASH_START, data, n);
    lines_free(&l);
    edload_free(r);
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
    EdText t = text_of(&l);
    PlatErr err;
    CHECK(edfile_save_lines(p, &r->info, &t, false, &err) == ED_SAVE_OK);
    const char want[] = "\xEF\xBB\xBF" "one\r\nTWO, longer\r\n";
    CHECK(same_bytes(p, want, sizeof want - 1));
    CHECK(r->info.disk.size == sizeof want - 1 && r->info.hash == ed_hash(ED_HASH_START, want, sizeof want - 1));
    /* A second save with the new info: the disk is as the info says. */
    set_line(&l, 0, "ONE");
    CHECK(edfile_save_lines(p, &r->info, &t, false, &err) == ED_SAVE_OK);
    const char want2[] = "\xEF\xBB\xBF" "ONE\r\nTWO, longer\r\n";
    CHECK(same_bytes(p, want2, sizeof want2 - 1));
    lines_free(&l);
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
    HANDLE h = CreateFileW(p, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);   /* no sharing */
    CHECK(h != INVALID_HANDLE_VALUE);
    Lines l = split(r->text, r->len);
    set_line(&l, 0, "changed");
    EdText t = text_of(&l);
    PlatErr err = 0;
    EdSave s = edfile_save_lines(p, &r->info, &t, false, &err);
    CHECK(s == ED_SAVE_FAILED && err != PLAT_ERR_SUCCESS);
    CloseHandle(h);
    CHECK(same_bytes(p, "original\n", 9));
    CHECK(tmp_files() == 0);
    lines_free(&l);
    edload_free(r);
}

TEST(zone_identifier_survives) {
    wchar_t p[MAX_PATH * 2], s[MAX_PATH * 2];
    fx_path(p, L"downloaded.txt");
    CHECK(write_bytes(p, "from the internet\n", 18));
    _snwprintf(s, MAX_PATH * 2, L"%ls:Zone.Identifier", p);
    CHECK(write_bytes(s, "[ZoneTransfer]\r\nZoneId=3\r\n", 26));
    CHECK(plat_zone_id(p) == 3);
    EdLoad *r = edload_read(p, 0, NULL);
    CHECK(r != NULL);
    if (!r) return;
    Lines l = split(r->text, r->len);
    set_line(&l, 0, "edited text");
    EdText t = text_of(&l);
    PlatErr err;
    CHECK(edfile_save_lines(p, &r->info, &t, false, &err) == ED_SAVE_OK);
    CHECK(same_bytes(p, "edited text\n", 12));
    CHECK(plat_zone_id(p) == 3);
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
    EdText t = text_of(&l);
    PlatErr err;
    CHECK(edfile_save_lines(link, &r->info, &t, false, &err) == ED_SAVE_OK);
    DWORD a = GetFileAttributesW(link);
    CHECK(a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT));
    CHECK(same_bytes(target, "saved through the link\n", 23));
    CHECK(tmp_files() == 0);
    lines_free(&l);
    edload_free(r);
    DeleteFileW(link);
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
    EdText t = text_of(&l);
    PlatErr err;
    CHECK(edfile_save_lines(p, &r->info, &t, false, &err) == ED_SAVE_CHANGED);
    CHECK(same_bytes(p, "another program\n", 16));
    CHECK(edfile_save_lines(p, &r->info, &t, true, &err) == ED_SAVE_OK);   /* "Overwrite" */
    CHECK(same_bytes(p, "mine\n", 5));
    /* A file that was deleted after the load is a change too. */
    CHECK(DeleteFileW(p));
    CHECK(edfile_save_lines(p, &r->info, &t, false, &err) == ED_SAVE_CHANGED);
    CHECK(GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES);
    CHECK(edfile_save_lines(p, &r->info, &t, true, &err) == ED_SAVE_OK);
    CHECK(same_bytes(p, "mine\n", 5));
    /* A read-only document is not saved. */
    r->info.read_only = ED_RO_EOL;
    CHECK(edfile_save_lines(p, &r->info, &t, true, &err) == ED_SAVE_READ_ONLY);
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
    fx_begin(L"edfile");
    RUN(classification_table);
    RUN(attribute_and_links_on_disk);
    RUN(utf16_text);
    RUN(save_without_change);
    RUN(save_after_edit);
    RUN(locked_target);
    RUN(zone_identifier_survives);
    RUN(save_through_link);
    RUN(changed_on_disk);
    RUN(loader_tickets);
    RUN(indentation);
    RUN(hex_reader);
    RUN(text_fixture);
    fx_end();
    return TEST_EXIT();
}
