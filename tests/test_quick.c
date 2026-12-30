/* Quick look, the metadata editor and the batch image convert: the kinds of files, the text sniff, the checks of
 * the metadata values, the size words, the fit of a picture, the names of new files, and a round trip through the
 * system's image codecs and property store. Fixtures are under %TEMP%. */
#include "test.h"
#include "quick.h"
#include "plat_quick.h"
#include "plat_sync.h"

#include <stdlib.h>

TEST(kinds) {
    CHECK(quick_kind(L"C:\\a\\photo.JPG", false) == QK_IMAGE);
    CHECK(quick_kind(L"song.flac", false) == QK_AUDIO);
    CHECK(quick_kind(L"clip.mkv", false) == QK_VIDEO);
    CHECK(quick_kind(L"clip.ts", false) == QK_VIDEO);
    CHECK(quick_kind(L"Inter.ttf", false) == QK_FONT);
    CHECK(quick_kind(L"paper.pdf", false) == QK_PDF);
    CHECK(quick_kind(L"pack.zip", false) == QK_ARCHIVE);
    CHECK(quick_kind(L"logs.tar.gz", false) == QK_ARCHIVE);
    CHECK(quick_kind(L"notes.md", false) == QK_TEXT);
    CHECK(quick_kind(L"report.docx", false) == QK_OTHER);
    CHECK(quick_kind(L"noext", false) == QK_OTHER);
    CHECK(quick_kind(L".jpg", false) == QK_OTHER);   /* a name that is only an extension has no extension */
    CHECK(quick_kind(L"photos.jpg", true) == QK_FOLDER);
}

TEST(meta_kinds) {
    CHECK(quick_meta_kind(L"a.JPG") == QK_IMAGE);
    CHECK(quick_meta_kind(L"a.tiff") == QK_IMAGE);
    CHECK(quick_meta_kind(L"a.png") == QK_OTHER);
    CHECK(quick_meta_kind(L"a.gif") == QK_OTHER);
    CHECK(quick_meta_kind(L"a.mp3") == QK_AUDIO);
    CHECK(quick_meta_kind(L"a.flac") == QK_AUDIO);
    CHECK(quick_meta_kind(L"a.wav") == QK_OTHER);
    CHECK(quick_meta_kind(L"a.txt") == QK_OTHER);
}

TEST(text_sniff) {
    CHECK(quick_looks_text((const uint8_t *)"", 0));
    CHECK(quick_looks_text((const uint8_t *)"hello\r\nworld\t!", 14));
    CHECK(!quick_looks_text((const uint8_t *)"ab\0cd", 5));
    const uint8_t bom16[] = { 0xFF, 0xFE, 'a', 0, 'b', 0 };
    CHECK(quick_looks_text(bom16, sizeof bom16));
    uint8_t ctl[100];
    memset(ctl, 'a', sizeof ctl);
    for (int i = 0; i < 10; i++) ctl[i * 10] = 0x01;
    CHECK(!quick_looks_text(ctl, sizeof ctl));
    const char *u8 = "caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC";
    CHECK(quick_looks_text((const uint8_t *)u8, strlen(u8)));
}

static bool value_is(const char *field, QkKind kind, const char *in, const char *want) {
    const QkField *f = quick_field_find(field, kind);
    char out[256];
    const char *why = NULL;
    if (!f || !quick_field_value(f, in, out, sizeof out, &why)) return false;
    return strcmp(out, want) == 0;
}

static bool value_bad(const char *field, const char *in) {
    const QkField *f = quick_field_find(field, QK_OTHER);
    char out[256];
    const char *why = NULL;
    bool ok = f && quick_field_value(f, in, out, sizeof out, &why);
    return f && !ok && why && why[0];
}

TEST(fields) {
    const QkField *list[32];
    int ni = quick_fields(QK_IMAGE, list, 32), na = quick_fields(QK_AUDIO, NULL, 0);
    CHECK(ni == 7);
    CHECK(na == 9);
    CHECK(strcmp(list[0]->name, "title") == 0);
    CHECK(quick_field_find("artist", QK_IMAGE) == NULL);
    CHECK(quick_field_find("ARTIST", QK_AUDIO) != NULL);
    CHECK(quick_field_find("date-taken", QK_AUDIO) == NULL);
    CHECK(quick_field_find("subject", QK_OTHER) == NULL);   /* a JPEG gives its title as the subject */
    CHECK(quick_field_find("nothing", QK_OTHER) == NULL);
    int n = 0;
    for (; quick_field_words[n]; n++) CHECK(quick_field_find(quick_field_words[n], QK_OTHER) != NULL);
    CHECK(n == 13);
    for (int i = 0; quick_format_words[i]; i++) CHECK(quick_format_parse(quick_format_words[i]) != QK_FMT_KEEP);

    CHECK(value_is("title", QK_IMAGE, "  At the lake  ", "At the lake"));
    CHECK(value_is("title", QK_IMAGE, "   ", ""));
    CHECK(value_is("keywords", QK_IMAGE, "beach, family;;  2026 ;", "beach; family; 2026"));
    CHECK(value_is("year", QK_AUDIO, "1999", "1999"));
    CHECK(value_is("track", QK_AUDIO, "3/12", "3"));
    CHECK(value_is("track", QK_AUDIO, "07", "7"));
    CHECK(value_is("rating", QK_IMAGE, "0", ""));
    CHECK(value_is("rating", QK_IMAGE, "3", "50"));
    CHECK(value_is("rating", QK_IMAGE, "5", "99"));
    CHECK(value_is("date-taken", QK_IMAGE, "2024-02-29", "2024-02-29 00:00:00"));
    CHECK(value_is("date-taken", QK_IMAGE, "2024:07:01 18:30:05", "2024-07-01 18:30:05"));
    CHECK(value_is("date-taken", QK_IMAGE, "2024-07-01T18:30", "2024-07-01 18:30:00"));
    char long_text[1600];                        /* a value that is too long is not written in part */
    memset(long_text, 'a', sizeof long_text - 1);
    long_text[sizeof long_text - 1] = 0;
    {
        char big[1024];
        const char *why = NULL;
        CHECK(!quick_field_value(quick_field_find("comment", QK_OTHER), long_text, big, sizeof big, &why) && why);
    }
    CHECK(value_bad("year", "99"));
    CHECK(value_bad("year", "19a9"));
    CHECK(value_bad("track", "0"));
    CHECK(value_bad("track", "3/x"));
    CHECK(value_bad("rating", "6"));
    CHECK(value_bad("date-taken", "2023-02-29"));
    CHECK(value_bad("date-taken", "2024-13-01"));
    CHECK(value_bad("date-taken", "2024-07-01 24:00"));

    const QkField *r = quick_field_find("rating", QK_IMAGE);
    char shown[16];
    quick_field_show(r, "75", shown, sizeof shown);
    CHECK(strcmp(shown, "4") == 0);
    quick_field_show(r, "1", shown, sizeof shown);
    CHECK(strcmp(shown, "1") == 0);
    quick_field_show(r, "0", shown, sizeof shown);
    CHECK(shown[0] == 0);
    quick_field_show(quick_field_find("title", QK_IMAGE), "x", shown, sizeof shown);
    CHECK(strcmp(shown, "x") == 0);
}

static bool fit_is(const char *word, int w, int h, int ww, int wh) {
    QkSize s;
    if (!quick_size_parse(word, &s)) return false;
    int a, b;
    quick_size_fit(&s, w, h, &a, &b);
    if (a != ww || b != wh) printf("  %s on %dx%d gave %dx%d\n", word, w, h, a, b);
    return a == ww && b == wh;
}

TEST(sizes) {
    QkSize s;
    CHECK(quick_size_parse("", &s) && s.mode == QK_SIZE_NONE);
    CHECK(quick_size_parse("keep", &s) && s.mode == QK_SIZE_NONE);
    CHECK(quick_size_parse("50%", &s) && s.mode == QK_SIZE_PERCENT && s.a == 50);
    CHECK(quick_size_parse("1920x1080", &s) && s.mode == QK_SIZE_BOX && s.a == 1920 && s.b == 1080);
    CHECK(quick_size_parse("800", &s) && s.mode == QK_SIZE_LONG);
    CHECK(quick_size_parse("800x", &s) && s.mode == QK_SIZE_WIDTH);
    CHECK(quick_size_parse("x600", &s) && s.mode == QK_SIZE_HEIGHT && s.b == 600);
    CHECK(!quick_size_parse("0%", &s));
    CHECK(!quick_size_parse("150%", &s));
    CHECK(!quick_size_parse("x", &s));
    CHECK(!quick_size_parse("12a", &s));
    CHECK(!quick_size_parse("0x10", &s));
    CHECK(!quick_size_parse("1234567", &s));

    CHECK(fit_is("50%", 4000, 3000, 2000, 1500));
    CHECK(fit_is("1920x1080", 4000, 3000, 1440, 1080));
    CHECK(fit_is("1920x1080", 3000, 1000, 1920, 640));
    CHECK(fit_is("800", 3000, 4000, 600, 800));
    CHECK(fit_is("800x", 4000, 3000, 800, 600));
    CHECK(fit_is("x600", 4000, 3000, 800, 600));
    CHECK(fit_is("8000", 4000, 3000, 4000, 3000));   /* never larger */
    CHECK(fit_is("1%", 50, 50, 1, 1));               /* never smaller than 1 x 1 */
    CHECK(fit_is("", 640, 480, 640, 480));
}

static bool taken(const wchar_t *path, void *ctx) {
    const wchar_t *const *list = (const wchar_t *const *)ctx;
    for (int i = 0; list[i]; i++)
        if (_wcsicmp(list[i], path) == 0) return true;
    return false;
}

TEST(formats_and_names) {
    CHECK(quick_format_parse("JPEG") == QK_FMT_JPEG);
    CHECK(quick_format_parse("tif") == QK_FMT_TIFF);
    CHECK(quick_format_parse("webp") == QK_FMT_KEEP);
    CHECK(quick_format_of(L"a.JFIF") == QK_FMT_JPEG);
    CHECK(quick_format_of(L"a.heic") == QK_FMT_KEEP);
    CHECK(quick_is_image(L"a.heic"));
    CHECK(!quick_is_image(L"a.ico"));
    CHECK(!quick_is_image(L"a.txt"));

    wchar_t out[260];
    const wchar_t *none[] = { NULL };
    CHECK(quick_out_path(L"C:\\p\\photo.jpg", QK_FMT_PNG, taken, (void *)none, out, 260));
    CHECK_WSTR(out, L"C:\\p\\photo.png");
    CHECK(quick_out_path(L"C:\\p\\photo.jpg", QK_FMT_KEEP, taken, (void *)none, out, 260));   /* not the old file */
    CHECK_WSTR(out, L"C:\\p\\photo (2).jpg");
#ifdef _WIN32
    CHECK(quick_out_path(L"C:\\p\\photo.JPG", QK_FMT_JPEG, taken, (void *)none, out, 260));
#else
    CHECK(quick_out_path(L"C:\\p\\photo.JPG", QK_FMT_JPEG, taken, (void *)none, out, 260));   /* a different name */
    CHECK_WSTR(out, L"C:\\p\\photo.jpg");
    CHECK(quick_out_path(L"C:\\p\\photo.jpg", QK_FMT_JPEG, taken, (void *)none, out, 260));
#endif
    CHECK_WSTR(out, L"C:\\p\\photo (2).jpg");
    const wchar_t *used[] = { L"C:\\p\\photo.png", L"C:\\p\\photo (2).png", NULL };
    CHECK(quick_out_path(L"C:\\p\\photo.jpg", QK_FMT_PNG, taken, (void *)used, out, 260));
    CHECK_WSTR(out, L"C:\\p\\photo (3).png");
    CHECK(quick_out_path(L"C:\\p.d\\noext", QK_FMT_GIF, NULL, NULL, out, 260));
    CHECK_WSTR(out, L"C:\\p.d\\noext.gif");
    CHECK(!quick_out_path(L"C:\\p\\photo.jpg", QK_FMT_PNG, NULL, NULL, out, 12));
}

static void put32(unsigned char *p, int v) { memcpy(p, &v, 4); }
static void put16(unsigned char *p, short v) { memcpy(p, &v, 2); }

/* A 24-bit BMP of w x h: a gradient, written by hand. */
static void write_bmp(const wchar_t *path, int w, int h) {
    int row = (w * 3 + 3) & ~3;
    int size = 54 + row * h;
    unsigned char *b = (unsigned char *)calloc(1, (size_t)size);
    b[0] = 'B'; b[1] = 'M';
    put32(b + 2, size);
    put32(b + 10, 54);
    put32(b + 14, 40);
    put32(b + 18, w);
    put32(b + 22, h);
    put16(b + 26, 1);
    put16(b + 28, 24);
    put32(b + 34, row * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            unsigned char *p = b + 54 + y * row + x * 3;
            p[0] = (unsigned char)(x * 255 / w);
            p[1] = (unsigned char)(y * 255 / h);
            p[2] = 128;
        }
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD wr;
    if (f != INVALID_HANDLE_VALUE) { WriteFile(f, b, (DWORD)size, &wr, NULL); CloseHandle(f); }
    free(b);
}

static bool exists(const wchar_t *path, void *ctx) {
    (void)ctx;
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

TEST(convert_round_trip) {
    wchar_t src[MAX_PATH * 2], out[MAX_PATH * 2];
    fx_path(src, L"pic.bmp");
    write_bmp(src, 40, 30);
    int w = 0, h = 0;
    CHECK(plat_image_size(src, &w, &h) && w == 40 && h == 30);

    static const struct { QkFormat f; const char *size; int w, h; } jobs[] = {
        { QK_FMT_JPEG, "50%", 20, 15 }, { QK_FMT_PNG, "1920", 40, 30 }, { QK_FMT_GIF, "x10", 13, 10 },
        { QK_FMT_TIFF, "8x8", 8, 6 }, { QK_FMT_KEEP, "20x", 20, 15 },
    };
    for (int i = 0; i < (int)(sizeof jobs / sizeof jobs[0]); i++) {
        QkSize s;
        CHECK(quick_size_parse(jobs[i].size, &s));
        int a, b;
        quick_size_fit(&s, w, h, &a, &b);
        CHECK(a == jobs[i].w && b == jobs[i].h);
        CHECK(quick_out_path(src, jobs[i].f, exists, NULL, out, MAX_PATH * 2));
        QkFormat f = jobs[i].f == QK_FMT_KEEP ? quick_format_of(src) : jobs[i].f;
        CHECK(plat_image_write(src, out, (PlatImageFormat)f, a, b, 85));
        int ow = 0, oh = 0;
        CHECK(plat_image_size(out, &ow, &oh) && ow == a && oh == b);
    }
    fx_path(out, L"pic (2).bmp");   /* the KEEP job could not take the name of the old file */
    CHECK(exists(out, NULL));
    fx_path(out, L"missing.png");
    CHECK(!plat_image_write(L"C:\\no\\such\\file.bmp", out, PLAT_IMG_PNG, 4, 4, 0));
    CHECK(!exists(out, NULL));
}

TEST(properties_round_trip) {
    wchar_t jpg[MAX_PATH * 2];
    fx_path(jpg, L"pic.jpg");
    CHECK(exists(jpg, NULL));
    PlatProps *p = plat_props_open(jpg, true);
    CHECK(p != NULL);
    if (!p) return;
    CHECK(plat_props_writable(p, "System.Title"));
    CHECK(plat_props_set(p, "System.Title", "Quick look test \xC3\xA9"));
    CHECK(plat_props_set(p, "System.Keywords", "beach; family"));
    CHECK(plat_props_set(p, "System.Rating", "75"));
    CHECK(plat_props_set(p, "System.Photo.DateTaken", "2024-07-01 18:30:05"));
    CHECK(!plat_props_set(p, "System.No.Such.Name", "x"));
    CHECK(plat_props_commit(p));
    plat_props_close(p);

    p = plat_props_open(jpg, false);
    CHECK(p != NULL);
    if (!p) return;
    char v[256];
    CHECK(plat_props_get(p, "System.Title", v, sizeof v) && strcmp(v, "Quick look test \xC3\xA9") == 0);
    CHECK(plat_props_get(p, "System.Keywords", v, sizeof v) && strcmp(v, "beach; family") == 0);
    CHECK(plat_props_get(p, "System.Rating", v, sizeof v) && strcmp(v, "75") == 0);
    CHECK(plat_props_get(p, "System.Photo.DateTaken", v, sizeof v) && strcmp(v, "2024-07-01 18:30:05") == 0);
    CHECK(plat_props_get(p, "System.Copyright", v, sizeof v) && v[0] == 0);
    char few[18];   /* too long: the start, not in the middle of a character */
    CHECK(!plat_props_get(p, "System.Title", few, sizeof few) && strcmp(few, "Quick look test ") == 0);
    plat_props_close(p);

    p = plat_props_open(jpg, true);   /* an empty value clears the field */
    CHECK(p && plat_props_set(p, "System.Title", "") && plat_props_commit(p));
    plat_props_close(p);
    p = plat_props_open(jpg, false);
    CHECK(p && plat_props_get(p, "System.Title", v, sizeof v) && v[0] == 0);
    plat_props_close(p);
}

int main(void) {
    fx_begin(L"quick");
    bool os = plat_thread_os_begin(PLAT_APARTMENT_SINGLE);
    RUN(kinds);
    RUN(meta_kinds);
    RUN(text_sniff);
    RUN(fields);
    RUN(sizes);
    RUN(formats_and_names);
    RUN(convert_round_trip);
    RUN(properties_round_trip);
    if (os) plat_thread_os_end();
    fx_end();
    return TEST_EXIT();
}
