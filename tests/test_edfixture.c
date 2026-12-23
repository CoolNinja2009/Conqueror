/* The text fixture of tools/make_text_fixture.ps1 against the editor's file model (src/ed/edfile.c): each file
 * has the encoding, BOM, line endings and kind that expected.json gives, and each file that the editor can save
 * gives the same bytes after a save without a change.
 *
 * The test makes the fixture in %TEMP%\conq-edfixture-<pid> (with a large file of 17 MB) and deletes the folder at
 * the end. CONQ_SOURCE_DIR (from cmake/editor.cmake) is the source folder that has the script. */
#include "test.h"
#include "edfile.h"

#include <stdlib.h>

#ifndef CONQ_SOURCE_DIR
#error CONQ_SOURCE_DIR must name the source folder
#endif

/* test-text: off */
/* ---- a small reader for expected.json (an array of flat objects) ------------------------------------------------ */

typedef struct Entry {
    char name[512];
    char encoding[32];
    char eol[16];
    char sha[80];
    bool bom, hex;
} Entry;

static const char *ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static unsigned hex4(const char *p) {
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hexval(p[i]);
        if (h < 0) return 0xFFFFFFFFu;
        v = v << 4 | (unsigned)h;
    }
    return v;
}

static size_t put_utf8(char *o, unsigned cp) {
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | cp >> 12); o[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | cp >> 18); o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* A JSON string at p (at the quote) as UTF-8 in out. Returns the text after the string, NULL on an error. */
static const char *jstring(const char *p, char *out, size_t cap) {
    if (*p != '"') return NULL;
    p++;
    size_t n = 0;
    while (*p && *p != '"') {
        char tmp[4];
        size_t k = 0;
        if (*p == '\\') {
            p++;
            switch (*p) {
            case 'n': tmp[k++] = '\n'; p++; break;
            case 't': tmp[k++] = '\t'; p++; break;
            case 'r': tmp[k++] = '\r'; p++; break;
            case 'b': tmp[k++] = '\b'; p++; break;
            case 'f': tmp[k++] = '\f'; p++; break;
            case 'u': {
                unsigned cp = hex4(p + 1);
                if (cp == 0xFFFFFFFFu) return NULL;
                p += 5;
                if (cp >= 0xD800 && cp <= 0xDBFF && p[0] == '\\' && p[1] == 'u') {
                    unsigned lo = hex4(p + 2);
                    if (lo >= 0xDC00 && lo <= 0xDFFF) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); p += 6; }
                }
                k = put_utf8(tmp, cp);
                break;
            }
            case 0: return NULL;
            default: tmp[k++] = *p++; break;   /* \" \\ \/ */
            }
        } else {
            tmp[k++] = *p++;
        }
        if (n + k + 1 > cap) return NULL;
        memcpy(out + n, tmp, k);
        n += k;
    }
    if (*p != '"') return NULL;
    out[n] = 0;
    return p + 1;
}

/* Reads the array. Returns the number of entries, -1 on an error. */
static int read_expected(const char *json, Entry *out, int cap) {
    const char *p = ws(json);
    if (*p != '[') return -1;
    p = ws(p + 1);
    int n = 0;
    while (*p == '{') {
        if (n == cap) return -1;
        Entry *e = &out[n];
        memset(e, 0, sizeof *e);
        p = ws(p + 1);
        while (*p == '"') {
            char key[64], sval[512];
            p = jstring(p, key, sizeof key);
            if (!p) return -1;
            p = ws(p);
            if (*p != ':') return -1;
            p = ws(p + 1);
            bool is_string = false, bval = false;
            sval[0] = 0;
            if (*p == '"') {
                p = jstring(p, sval, sizeof sval);
                if (!p) return -1;
                is_string = true;
            } else if (!strncmp(p, "true", 4)) { bval = true; p += 4; }
            else if (!strncmp(p, "false", 5)) { p += 5; }
            else if (!strncmp(p, "null", 4)) { p += 4; }
            else {
                while ((*p >= '0' && *p <= '9') || *p == '-' || *p == '.' || *p == 'e' || *p == 'E' || *p == '+') p++;
            }
            if (!strcmp(key, "name") && is_string) snprintf(e->name, sizeof e->name, "%s", sval);
            else if (!strcmp(key, "encoding") && is_string) snprintf(e->encoding, sizeof e->encoding, "%s", sval);
            else if (!strcmp(key, "line_endings") && is_string) snprintf(e->eol, sizeof e->eol, "%s", sval);
            else if (!strcmp(key, "sha256") && is_string) snprintf(e->sha, sizeof e->sha, "%s", sval);
            else if (!strcmp(key, "bom")) e->bom = bval;
            else if (!strcmp(key, "hex_view")) e->hex = bval;
            p = ws(p);
            if (*p == ',') p = ws(p + 1);
        }
        if (*p != '}') return -1;
        n++;
        p = ws(p + 1);
        if (*p == ',') p = ws(p + 1);
    }
    return *p == ']' ? n : -1;
}

/* test-text: on */
/* ---- helpers --------------------------------------------------------------------------------------------------- */

static char *read_all(const wchar_t *path, size_t *n) {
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
    if (b) { b[got] = 0; *n = got; }
    return b;
}

typedef struct Lines { char *text; size_t *start; int *len; int n; } Lines;

static int l_count(void *u) { return ((Lines *)u)->n; }
static const char *l_line(void *u, int i, int *len) {
    Lines *l = u;
    *len = l->len[i];
    return l->text + l->start[i];
}

/* Saves the load result without a change (with its map). */
static EdSave save_same(const wchar_t *path, EdLoad *r) {
    Lines l = { r->text, NULL, NULL, 0 };
    int cap = 1;
    for (size_t i = 0; i < r->len; i++) cap += r->text[i] == '\n';
    l.start = malloc(sizeof *l.start * (size_t)cap);
    l.len = malloc(sizeof *l.len * (size_t)cap);
    size_t s = 0;
    for (size_t i = 0; i <= r->len; i++) {
        if (i == r->len || r->text[i] == '\n') {
            l.start[l.n] = s;
            l.len[l.n++] = (int)(i - s);
            s = i + 1;
        }
    }
    EdText t = { &l, l_count, l_line };
    EdEolMap *map = r->map;
    r->map = NULL;
    EdSaveArgs a = { .text = &t, .map = &map };
    EdSave res = edfile_save_text(path, &r->info, &a);
    ed_eolmap_free(map);
    free(l.start);
    free(l.len);
    return res;
}

static EdEol eol_named(const char *s) {
    if (!strcmp(s, "crlf")) return ED_EOL_CRLF;
    if (!strcmp(s, "lf")) return ED_EOL_LF;
    if (!strcmp(s, "cr")) return ED_EOL_CR;
    if (!strcmp(s, "mixed")) return ED_EOL_MIXED;
    return ED_EOL_NONE;
}

static bool sha_matches(const char *data, size_t n, const char *want) {
    uint8_t h[32];
    if (!plat_sha256(data, n, h)) return false;
    char hex[65];
    for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", h[i]);
    return !_stricmp(hex, want);
}

/* ---- the test -------------------------------------------------------------------------------------------------- */

static wchar_t folder[MAX_PATH];

static bool make_fixture(void) {
    wchar_t tmp[MAX_PATH], src[MAX_PATH * 2], cmd[MAX_PATH * 6];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf(folder, MAX_PATH, L"%lsconq-edfixture-%lu", tmp, GetCurrentProcessId());
#ifndef _WIN32
    /* The files come from Windows: CONQUEROR_TEXT_FIXTURE is a folder that make_text_fixture.ps1 -LargeMB 17 made. */
    (void)src;
    const char *made = getenv("CONQUEROR_TEXT_FIXTURE");
    if (!made || !*made) { printf("  CONQUEROR_TEXT_FIXTURE is not set: skipped\n"); exit(77); }
    char line[MAX_PATH * 4];
    snprintf(line, sizeof line, "cp -r '%s' '%s'", made, wx(folder));
    (void)cmd;
    return system(line) == 0;
#else
    plat_delete_tree_quiet(folder);
    _snwprintf(src, MAX_PATH * 2, L"%hs/tools/make_text_fixture.ps1", CONQ_SOURCE_DIR);
    for (wchar_t *c = src; *c; c++) if (*c == L'/') *c = L'\\';
    _snwprintf(cmd, MAX_PATH * 6,
               L"powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"%ls\" -Path \"%ls\" "
               L"-LargeMB 17", src, folder);
    PlatProcSpec spec = { .cmdline = cmd, .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_KILL_ON_CLOSE };
    PlatProc *p = plat_proc_start(&spec);
    if (!p) { printf("  FAIL: powershell.exe did not start (error %lu)\n", (unsigned long)plat_last_error()); return false; }
    bool ended = plat_wait(p, 240000);
    uint32_t code = 1;
    if (ended) plat_proc_exit_code(p, &code);
    plat_proc_free(p);
    if (!ended || code != 0) printf("  FAIL: make_text_fixture.ps1 ended %d, exit code %u\n", ended, code);
    return ended && code == 0;
#endif
}

TEST(fixture_files) {
    if (!make_fixture()) { CHECK(false); return; }
    wchar_t path[MAX_PATH * 2], work[MAX_PATH * 2];
    _snwprintf(path, MAX_PATH * 2, L"%ls\\expected.json", folder);
    _snwprintf(work, MAX_PATH * 2, L"%ls\\conq-work", folder);
    CreateDirectoryW(work, NULL);
    size_t jn;
    char *json = read_all(path, &jn);
    CHECK(json != NULL);
    if (!json) return;
    Entry *entries = calloc(256, sizeof *entries);
    int n = read_expected(json, entries, 256);
    free(json);
    CHECK(n >= 20);
    uint32_t acp = plat_ansi_code_page();
    int saved = 0, checked = 0, read_only = 0;
    for (int i = 0; i < n; i++) {
        Entry *e = &entries[i];
        wchar_t wname[512], file[MAX_PATH * 2], copy[MAX_PATH * 2];
#ifndef _WIN32
        for (char *c = e->name; *c; c++) if (*c == 92) *c = '/';      /* a backslash: the list comes from Windows */
#endif
        CHECK(plat_utf8_to_utf16(e->name, -1, wname, 512) > 0);
        _snwprintf(file, MAX_PATH * 2, L"%ls\\%ls", folder, wname);
        _snwprintf(copy, MAX_PATH * 2, L"%ls\\file-%d.txt", work, i);
        bool large = !strcmp(e->name, "large\\large.log");
        size_t n_orig = 0;
        char *orig = large ? NULL : read_all(file, &n_orig);
        if (!large) {
            CHECK(orig != NULL);
            if (!orig) continue;
            if (e->sha[0] && !sha_matches(orig, n_orig, e->sha)) { printf("  FAIL hash: %s\n", e->name); CHECK(false); }
            CHECK(CopyFileW(file, copy, FALSE));   /* keeps the read-only attribute */
        }
        EdLoad *r = edload_read(large ? file : copy, 0, NULL);
        CHECK(r != NULL);
        if (!r) { free(orig); continue; }
        EdFileInfo *f = &r->info;
        bool ok = true;
        const char *why = "";
        if (large) {
            ok = f->kind == ED_KIND_TOO_LARGE;
            why = "not ED_KIND_TOO_LARGE";
        } else if (e->hex) {
            ok = f->kind == ED_KIND_HEX;
            why = "not the hex view";
        } else if (!strcmp(e->name, "misc\\long-line.txt")) {
            ok = f->kind == ED_KIND_LARGE_LINE && f->eol == ED_EOL_LF;
            why = "not ED_KIND_LARGE_LINE";
        } else {
            EdEncoding want = ED_ENC_UTF8;
            if (!strcmp(e->encoding, "utf-16le")) want = ED_ENC_UTF16LE;
            else if (!strcmp(e->encoding, "utf-16be")) want = ED_ENC_UTF16BE;
            bool ansi = !strcmp(e->encoding, "windows-1252");
            if (f->kind != ED_KIND_TEXT) { ok = false; why = "not text"; }
            else if (ansi && acp == 1252 && (f->encoding != ED_ENC_ANSI || f->code_page != 1252)) {
                ok = false; why = "not ANSI 1252";
            } else if (ansi && acp != 1252 && !(f->read_only & ED_RO_ENCODING) &&
                       !(f->encoding == ED_ENC_ANSI && f->code_page == acp)) {
                ok = false; why = "ANSI on another code page";
            } else if (!ansi && f->encoding != want) { ok = false; why = "the encoding"; }
            else if (f->bom != e->bom) { ok = false; why = "the BOM"; }
            else if (f->eol != eol_named(e->eol)) { ok = false; why = "the line endings"; }
            else if (!strcmp(e->name, "misc\\read-only.txt") && f->read_only != ED_RO_ATTR) {
                ok = false; why = "not ED_RO_ATTR";
            } else if (strcmp(e->name, "misc\\read-only.txt") && !ansi && f->read_only) {
                ok = false; why = "read-only";
            }
            if (ok && f->read_only == 0) {
                /* A save without a change gives the same bytes. */
                EdSave s = save_same(copy, r);
                if (s != ED_SAVE_OK) { ok = false; why = "the save failed"; }
                else {
                    size_t m;
                    char *now = read_all(copy, &m);
                    if (!now || m != n_orig || memcmp(now, orig, m)) { ok = false; why = "other bytes after the save"; }
                    free(now);
                }
                saved++;
            } else if (ok) {
                read_only++;
            }
        }
        checked++;
        if (!ok) printf("  FAIL %s: %s\n", e->name, why);
        CHECK(ok);
        edload_free(r);
        free(orig);
    }
    printf("  %d files checked (code page %u): %d saved without a change and compared, %d read-only\n", checked, acp,
           saved, read_only);
    CHECK(checked == n && saved >= 15);
    free(entries);
}

int main(void) {
    RUN(fixture_files);
    /* Delete the fixture folder (the read-only files too). */
    if (folder[0]) {
        plat_delete_tree_quiet(folder);
        if (GetFileAttributesW(folder) != INVALID_FILE_ATTRIBUTES) {
            fx_remove_tree(folder);
        }
        CHECK(GetFileAttributesW(folder) == INVALID_FILE_ATTRIBUTES);
    }
    return TEST_EXIT();
}
