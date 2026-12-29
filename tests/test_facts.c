/* The facts of a file (src/facts.c): the text of each value, the lines of a text, a ZIP and the worker.
 * The files are made here, under %TEMP%. */
#include "test.h"
#include "cardfacts.h"
#include "doc_preview.h"
#include "facts.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"

#include <math.h>
#include <stdlib.h>

static const char *value(const Facts *f, const char *label) {
    for (int i = 0; i < f->n; i++) if (!strcmp(f->row[i].label, label)) return f->row[i].value;
    return "";
}

static bool is(const Facts *f, const char *label, const char *want) {
    bool ok = !strcmp(value(f, label), want);
    if (!ok) printf("  %s: \"%s\", not \"%s\"\n", label, value(f, label), want);
    return ok;
}

typedef struct Prop { const char *name, *value; } Prop;
static bool fake(void *ctx, const char *name, char *out, int cap) {
    for (const Prop *p = ctx; p->name; p++)
        if (!strcmp(p->name, name)) { snprintf(out, (size_t)cap, "%s", p->value); return true; }
    return false;
}

TEST(documents) {
    DocFacts d = { .pages = 1234, .words = 1, .width = 595.28f, .height = 841.89f, .title = "Report", .author = "Ana" };
    Facts f;
    char line[128];
    facts_of_doc(&d, &f);
    CHECK(is(&f, "Pages", "1,234") && is(&f, "Words", "1") && is(&f, "Title", "Report") && is(&f, "Author", "Ana"));
    CHECK(is(&f, "Page size", "A4, 210 \xC3\x97 297 mm"));
    facts_line(&f, line, sizeof line);
    CHECK(!strcmp(line, "1,234 pages  \xC2\xB7  1 word"));
    facts_line(&f, line, 14);               /* only whole parts */
    CHECK(!strcmp(line, "1,234 pages"));
    d = (DocFacts){ .width = 792, .height = 612 };
    facts_of_doc(&d, &f);
    CHECK(f.n == 1 && is(&f, "Page size", "Letter landscape, 11 \xC3\x97 8.5 in"));
    d = (DocFacts){ .width = NAN, .height = 5 };
    facts_of_doc(&d, &f);
    CHECK(f.n == 0);
    d = (DocFacts){ .secret = 1 };
    facts_of_doc(&d, &f);
    CHECK(f.n == 1 && value(&f, "Password")[0]);
}

TEST(photos) {
    const Prop p[] = { { "System.Photo.DateTaken", "2024-07-09 10:20:30" }, { "System.Photo.CameraManufacturer", "NIKON CORPORATION" },
        { "System.Photo.CameraModel", "NIKON D750" }, { "System.Photo.ExposureTime", "0,008" }, { "System.Photo.FNumber", "2.8" },
        { "System.Photo.ISOSpeed", "400" }, { "System.Photo.FocalLength", "50" }, { 0 } };
    Facts f = { 0 };
    facts_of_image(&f, 6000, 4000, fake, (void *)p);
    CHECK(is(&f, "Dimensions", "6000 \xC3\x97 4000, 24 megapixels") && is(&f, "Camera", "NIKON D750"));
    CHECK(is(&f, "Exposure", "1/125 s, f/2.8, ISO 400, 50 mm") && value(&f, "Date taken")[0]);
    const Prop q[] = { { "System.Photo.CameraManufacturer", "Apple" }, { "System.Photo.CameraModel", "iPhone 15" },
        { "System.Photo.ExposureTime", "2" }, { 0 } };
    f = (Facts){ 0 };
    facts_of_image(&f, 100, 50, fake, (void *)q);
    CHECK(is(&f, "Dimensions", "100 \xC3\x97 50") && is(&f, "Camera", "Apple iPhone 15") && is(&f, "Exposure", "2 s"));
    const Prop none[] = { { 0 } };
    f = (Facts){ 0 };
    facts_of_image(&f, 0, 0, fake, (void *)none);
    CHECK(f.n == 0);
}

TEST(media) {
    const Prop v[] = { { "System.Media.Duration", "37250000000" }, { "System.Video.FrameWidth", "1920" }, { "System.Video.FrameHeight", "1080" },
        { "System.Video.FrameRate", "23976" }, { "System.Video.FourCC", "875967048" }, { "System.Video.TotalBitrate", "8240000" }, { 0 } };
    Facts f = { 0 };
    facts_of_video(&f, 0, fake, (void *)v);
    CHECK(is(&f, "Length", "1:02:05") && is(&f, "Dimensions", "1920 \xC3\x97 1080") && is(&f, "Frame rate", "23.98 fps"));
    CHECK(is(&f, "Video format", "H.264") && is(&f, "Bit rate", "8.2 Mbps"));
    const Prop s[] = { { "System.Title", " Song\n" }, { "System.Audio.EncodingBitrate", "320000" }, { "System.Audio.SampleRate", "44100" },
        { "System.Audio.ChannelCount", "2" }, { 0 } };
    f = (Facts){ 0 };
    facts_of_sound(&f, 65000, fake, (void *)s);
    CHECK(is(&f, "Title", "Song") && is(&f, "Length", "1:05") && is(&f, "Sound", "320 kbps, 44.1 kHz, stereo"));
}

static bool counts(const char *b, size_t n, uint64_t lines, uint64_t words) {
    uint64_t l, w;
    facts_count_text((const uint8_t *)b, n, &l, &w);
    return l == lines && w == words;
}

TEST(lines_and_words) {
    CHECK(counts("", 0, 0, 0) && counts("a", 1, 1, 1) && counts("a b\r\n", 5, 1, 2) && counts("a\n\nb", 4, 3, 2));
    CHECK(counts("\xEF\xBB\xBF" "a\n", 5, 1, 1));
    CHECK(counts("\xFF\xFE" "a\0\n\0b\0", 8, 2, 2) && counts("\xFE\xFF" "\0a\0\n\0b", 8, 2, 2));
}

static void put(unsigned char *b, size_t at, uint32_t v, int n) { for (int i = 0; i < n; i++) b[at + (size_t)i] = (unsigned char)(v >> (8 * i)); }

/* A ZIP with only its directory: a folder "d/" and files of 1000 and 500 bytes. */
static void write_zip(const wchar_t *path) {
    static const struct { const char *name; uint32_t size; } e[] = { { "d/", 0 }, { "d/a.txt", 1000 }, { "b.txt", 500 } };
    unsigned char b[512] = { 0 };
    size_t n = 0;
    for (int i = 0; i < 3; i++) {
        size_t len = strlen(e[i].name);
        put(b, n, 0x02014B50, 4);
        put(b, n + 24, e[i].size, 4);
        put(b, n + 28, (uint32_t)len, 2);
        memcpy(b + n + 46, e[i].name, len);
        n += 46 + len;
    }
    put(b, n, 0x06054B50, 4);
    put(b, n + 12, (uint32_t)n, 4);
    PlatFile *f = plat_file_open(path, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    CHECK(f && plat_file_write_all(f, b, n + 22));
    plat_file_close(f);
}

static volatile long woke;
static void wake(void) { woke = 1; }

TEST(files_and_the_worker) {
    wchar_t p[MAX_PATH * 2], zip[MAX_PATH * 2];
    fx_file(L"notes.txt", "one two\nthree\n");
    fx_file(L"code.c", "int a;\n");
    fx_path(p, L"notes.txt");
    Facts f;
    facts_read(p, 14, 0, &f);
    CHECK(is(&f, "Lines", "2") && is(&f, "Words", "3") && f.created);
    facts_read(p, 14, PLAT_ATTR_RECALL_ON_DATA_ACCESS, &f);
    CHECK(f.n == 0);                       /* a file that is only online is not read */
    fx_path(zip, L"code.c");
    facts_read(zip, 7, 0, &f);
    CHECK(f.n == 1 && is(&f, "Lines", "1"));
    fx_path(zip, L"pack.zip");
    write_zip(zip);
    facts_read(zip, 0, 0, &f);
    CHECK(is(&f, "Files", "2") && is(&f, "Size when extracted", "2 KB"));
    fx_path(zip, L"gone.txt");
    facts_read(zip, 9, 0, &f);
    CHECK(f.n == 0 && !f.created);

    facts_set_wake(wake);
    CHECK(!facts_get(p, 14, 1, 0));
    for (int i = 0; i < 500 && !woke; i++) plat_sleep(10);
    const Facts *g = facts_get(p, 14, 1, 0);
    CHECK(woke && g && is(g, "Lines", "2"));
    fx_file(L"notes.txt", "one\n");
    woke = 0;
    CHECK(!facts_get(p, 4, 2, 0));         /* a change of the file gives a new read */
    for (int i = 0; i < 500 && !woke; i++) plat_sleep(10);
    g = facts_get(p, 4, 2, 0);
    CHECK(g && is(g, "Lines", "1"));
}

int main(void) {
    fx_begin(L"facts");
    RUN(documents);
    RUN(photos);
    RUN(media);
    RUN(lines_and_words);
    RUN(files_and_the_worker);
    fx_end();
    return TEST_EXIT();
}
