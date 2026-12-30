/* test_docsearch.c: the text search in documents (src/docsearch.c, src/doccache.c, src/doc_text.c).
 *
 * The documents are made here, under %TEMP%, and ConquerorDoc.exe reads them. For the failures of a helper, this program
 * is the helper: it starts itself with the arguments of ConquerorDoc.exe, and the name of the document tells what to do.
 *
 *   test_docsearch --bench <folder> <text>   measures a search without a cache, then two with it */
#include "test.h"
#include "doc_text.h"
#include "doc_preview.h"
#include "docsearch.h"
#include "doccache.h"
#include "fs.h"
#include "db.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_time.h"
#include "plat/plat_worker.h"
#include "encrypted_pdf.h"
#include "miniz.h"
#include <stdlib.h>

static wchar_t rg[32768];

/* ---- this program as a helper that fails ---- */

static int bad_helper(const wchar_t *a, const wchar_t *b) {
    static wchar_t path[32768];
    PlatFile *in = plat_worker_pipe_open(wcstoull(a, NULL, 10)), *out = plat_worker_pipe_open(wcstoull(b, NULL, 10));
    DocTextAsk ask;
    while (in && out && plat_file_read_all(in, &ask, sizeof ask) && ask.len < 32768 &&
           plat_file_read_all(in, path, ask.len * sizeof *path)) {
        path[ask.len] = 0;
        const wchar_t *name = path_leaf(path);
        if (!wcsncmp(name, L"hang", 4)) plat_sleep(60000);
        if (!wcsncmp(name, L"crash", 5)) return 3;
        DocTextReply r = { DOC_TEXT_OK, 0 };
        if (!wcsncmp(name, L"long", 4)) r.bytes = 0xFFFFFFF0u;           /* more than the limit */
        if (!wcsncmp(name, L"status", 6)) r.status = 77;
        /* a mark that only the host writes, control characters and bytes that are not UTF-8 */
        static const char lie[] = "\x01" "E0\n\x01P7\nneedle one\x02 \xFF\xC0\xAF two\n";
        if (!r.bytes && !r.status) r.bytes = (uint32_t)sizeof lie - 1;
        if (!plat_file_write_all(out, &r, sizeof r) || !plat_file_write_all(out, lie, sizeof lie - 1)) break;
    }
    return 0;
}

/* ---- documents ---- */

typedef struct Part { const char *name, *text; } Part;

static void fx_bytes(const wchar_t *rel, const void *data, size_t n) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    PlatFile *f = plat_file_open(p, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    CHECK(f && plat_file_write_all(f, data, n));
    plat_file_close(f);
}

/* bomb: this many MB of XML in the first part, in paragraphs after its text */
static void package(const wchar_t *rel, const Part *parts, int n, int bomb) {
    mz_zip_archive z;
    memset(&z, 0, sizeof z);
    CHECK(mz_zip_writer_init_heap(&z, 0, 0));
    for (int i = 0; i < n; i++) {
        size_t len = strlen(parts[i].text);
        if (i || !bomb) { CHECK(mz_zip_writer_add_mem(&z, parts[i].name, parts[i].text, len, MZ_BEST_SPEED)); continue; }
        size_t big = len + ((size_t)bomb << 20);
        char *b = malloc(big);
        CHECK(b != NULL);
        if (!b) continue;
        memcpy(b, parts[i].text, len);
        memset(b + len, ' ', big - len);
        CHECK(mz_zip_writer_add_mem(&z, parts[i].name, b, big, MZ_BEST_SPEED));
        free(b);
    }
    void *data = NULL;
    size_t size = 0;
    CHECK(mz_zip_writer_finalize_heap_archive(&z, &data, &size));
    fx_bytes(rel, data, size);
    mz_free(data);
    mz_zip_writer_end(&z);
}

#define RELS "<Relationships xmlns='r'>"
#define REL(id, type, target) "<Relationship Id='" id "' Type='http://schemas/x/" type "' Target='" target "'/>"

static void docx(const wchar_t *rel, const char *body) {
    Part p[] = { { "word/document.xml", body } };
    package(rel, p, 1, 0);
}

/* A PDF: each text is one page, and '|' starts a new line on the page. */
static void pdf(const wchar_t *rel, const char *const *pages, int n) {
    static char b[65536];
    int at[64], k = 0, obj = 0;
    k += sprintf(b + k, "%%PDF-1.4\n");
    at[++obj] = k; k += sprintf(b + k, "1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n");
    at[++obj] = k; k += sprintf(b + k, "2 0 obj<</Type/Pages/Count %d/Kids[", n);
    for (int i = 0; i < n; i++) k += sprintf(b + k, "%d 0 R ", 4 + i * 2);
    k += sprintf(b + k, "]>>endobj\n");
    at[++obj] = k; k += sprintf(b + k, "3 0 obj<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>endobj\n");
    for (int i = 0; i < n; i++) {
        char s[4096];
        int m = sprintf(s, "BT /F1 12 Tf 14 TL 20 700 Td (");
        for (const char *c = pages[i]; *c; c++) m += *c == '|' ? sprintf(s + m, ") Tj T* (") : sprintf(s + m, "%c", *c);
        m += sprintf(s + m, ") Tj ET");
        at[++obj] = k;
        k += sprintf(b + k, "%d 0 obj<</Type/Page/Parent 2 0 R/MediaBox[0 0 600 800]/Resources<</Font<</F1 3 0 R>>>>/Contents %d 0 R>>endobj\n", obj, obj + 1);
        at[++obj] = k;
        k += sprintf(b + k, "%d 0 obj<</Length %d>>stream\n%s\nendstream endobj\n", obj, m, s);
    }
    int xref = k;
    k += sprintf(b + k, "xref\n0 %d\n0000000000 65535 f \n", obj + 1);
    for (int i = 1; i <= obj; i++) k += sprintf(b + k, "%010d 00000 n \n", at[i]);
    k += sprintf(b + k, "trailer<</Size %d/Root 1 0 R>>\nstartxref\n%d\n%%%%EOF", obj + 1, xref);
    fx_bytes(rel, b, (size_t)k);
}

/* ---- searches ---- */

static void wake(void) {}

static FsListing *look(const char *pattern, bool regex, bool cache) {
    FsOptions o = { .sort = FS_SORT_NAME, .wake = wake, .documents = true, .document_cache = cache };
    return fs_content_search(fixture_root, pattern, regex, rg, &o);
}

static FsSnap done(FsListing *l) {
    FsSnap s;
    uint64_t t0 = plat_ticks_ms();
    do { s = fs_snap(l); if (s.status != FS_LOADING) break; plat_sleep(2); } while (plat_ticks_ms() - t0 < 90000);
    CHECK(s.status == FS_READY);
    return s;
}

static const FsEntry *named(FsListing *l, const FsSnap *s, const char *name) {
    for (int i = 0; i < s->count; i++) if (!strcmp(fs_at(l, s, i)->name, name)) return fs_at(l, s, i);
    return NULL;
}

/* One search that finds one document, with its place and the text around the match. */
static void one(const char *pattern, const char *name, const char *place, const char *snippet) {
    FsListing *l = look(pattern, false, false);
    FsSnap s = done(l);
    const FsEntry *e = named(l, &s, name);
    if (s.count != 1 || !e || !e->place || strcmp(e->place, place) || !e->snippet || strcmp(e->snippet, snippet))
        printf("  \"%s\": %d results, place \"%s\", text \"%s\"\n", pattern, s.count, e && e->place ? e->place : "-",
               e && e->snippet ? e->snippet : "-");
    CHECK(s.count == 1 && e && e->place && !strcmp(e->place, place) && e->snippet && !strcmp(e->snippet, snippet));
    fs_release(l);
}

static int found(const char *pattern, bool regex, bool cache, FsSearchProgress *p) {
    FsListing *l = look(pattern, regex, cache);
    int n = done(l).count;
    if (p) *p = fs_search_progress(l);
    fs_release(l);
    return n;
}

TEST(clean_text_and_marks) {
    static const struct { const char *in, *out; } c[] = {
        { "  a \t b\r\n\n c", "a b\nc\n" },
        { "don\xE2\x80\x99t \xE2\x80\x9Cx\xE2\x80\x9D\n", "don't \"x\"\n" },
        { "a\xC2\xA0" "b soft\xC2\xAD" "hyphen\n", "a b softhyphen\n" },
        { "o\xEF\xAC\x83" "ce \xEF\xAC\x81le\n", "office file\n" },
        { "\x01P12\n\x01S3\n\x01T My  sheet\nx\n", "\x01P12\n\x01S3\n\x01TMy sheet\nx\n" },
        { "\x01" "E4\n\x01P1x\n\x01P\n\x01\nok\n", "ok\n" },            /* not marks of the helper */
        { "a\x01" "E1\x02 b\n", "a E1 b\n" },
        { "\xFF\xC0\xAF\xED\xA0\x80 caf\xC3\xA9\xE2\x82", "caf\xC3\xA9\n" },
        { "", "" }, { "\n\n", "" },
    };
    for (int i = 0; i < (int)countof(c); i++) {
        char b[128];
        size_t n = strlen(c[i].in);
        memcpy(b, c[i].in, n);
        n = docsearch_clean(b, n);
        if (n != strlen(c[i].out) || memcmp(b, c[i].out, n)) printf("  case %d: \"%.*s\"\n", i, (int)n, b);
        CHECK(n == strlen(c[i].out) && !memcmp(b, c[i].out, n));
    }
    CHECK(docsearch_is_document(L"A.PDF") && docsearch_is_document(L"x.y.docx") && docsearch_is_document(L"b.ods"));
    CHECK(!docsearch_is_document(L"~$x.docx") && !docsearch_is_document(L"pdf") && !docsearch_is_document(L"a.pdfx") &&
          !docsearch_is_document(L"a.doc") && !docsearch_is_document(L"a.txt"));
}

static void make_formats(void) {
    fx_file(L"plain.txt", "one\nthe plainword is here\nshared\n");
    static const char *const pages[] = { "First page.|Nothing here", "The annual|lighthouse budget is final. Next sentence." };
    pdf(L"report.pdf", pages, 2);
    static const char *const none[] = { "" };
    pdf(L"scan.pdf", none, 1);

    fx_dir(L"sub");
    /* each case has its own file: a helper that ends can still hold the last one */
    Part word[] = {
        { "word/document.xml", "<?xml version='1.0'?><!DOCTYPE w [<!ENTITY z 'expanded'>]><w:document xmlns:w='w'><w:body>"
          "<w:p><w:r><w:t>Intro</w:t></w:r></w:p><!-- <w:t>commentword</w:t> --><w:p><w:r><w:t>The word</w:t></w:r><w:r><w:t>budget &amp; "
          "don&#x2019;t</w:t></w:r><w:r><w:tab/><w:t>panic</w:t></w:r></w:p><w:p><w:r><w:delText>deletedword</w:delText></w:r></w:p>"
          "<w:p title='a>b'><w:r><w:t>shared &z;</w:t></w:r></w:p></w:body></w:document>" },
        { "word/_rels/document.xml.rels", RELS REL("r1", "footnotes", "footnotes.xml") REL("r2", "header", "/word/header1.xml") "</Relationships>" },
        { "word/footnotes.xml", "<f><p><t>a footnoteword</t></p></f>" },
        { "word/header1.xml", "<f><p><t>a headerword</t></p></f>" },
    };
    package(L"sub\\letter.docx", word, 4, 0);

    Part excel[] = {
        { "xl/workbook.xml", "<workbook xmlns:r='r'><sheets><sheet name='Costs' sheetId='1' r:id='rA'/><sheet name='R&amp;D' sheetId='2' r:id='rB'/></sheets></workbook>" },
        { "xl/_rels/workbook.xml.rels", RELS REL("rA", "worksheet", "worksheets/sheet9.xml") REL("rB", "worksheet", "worksheets/sheet1.xml")
          REL("rC", "sharedStrings", "sharedStrings.xml") "</Relationships>" },
        { "xl/sharedStrings.xml", "<sst><si><t>alpha</t></si><si><r><t>rich</t></r><r><t>cellword</t></r><rPh><t>phonetic</t></rPh></si></sst>" },
        { "xl/worksheets/sheet9.xml", "<worksheet><row><c t='s'><v>0</v></c><c><v>1234.5</v></c></row></worksheet>" },
        { "xl/worksheets/sheet1.xml", "<worksheet><row><c t='s'><v>1</v></c><c t='inlineStr'><is><t>inlineword</t></is></c></row><row><c t='s'><v>99</v></c></row></worksheet>" },
    };
    package(L"table.xlsx", excel, 5, 0);

    Part point[] = {
        { "ppt/presentation.xml", "<p:presentation xmlns:r='r'><p:sldIdLst><p:sldId id='256' r:id='r2'/><p:sldId id='257' r:id='r1'/></p:sldIdLst></p:presentation>" },
        { "ppt/_rels/presentation.xml.rels", RELS REL("r1", "slide", "slides/slide1.xml") REL("r2", "slide", "slides/slide2.xml") "</Relationships>" },
        { "ppt/slides/slide1.xml", "<s><a:p><a:r><a:t>The slideword</a:t></a:r></a:p></s>" },
        { "ppt/slides/slide2.xml", "<s><a:p><a:r><a:t>Title</a:t></a:r></a:p></s>" },
        { "ppt/slides/_rels/slide1.xml.rels", RELS REL("r1", "notesSlide", "../notesSlides/notesSlide1.xml") "</Relationships>" },
        { "ppt/notesSlides/notesSlide1.xml", "<s><a:p><a:r><a:t>say the noteword</a:t></a:r></a:p></s>" },
    };
    package(L"talk.pptx", point, 6, 0);

    Part text[] = {
        { "content.xml", "<office:body><text:tracked-changes><text:p>removedword</text:p></text:tracked-changes><text:h>Head</text:h>"
          "<text:p>An <text:span>odt</text:span><text:s/>word<text:line-break/>here</text:p></office:body>" },
        { "META-INF/manifest.xml", "<m:manifest/>" },
    };
    package(L"open.odt", text, 2, 0);
    Part calc[] = { { "content.xml", "<b><table:table table:name='Budget 2027'><table:table-row><table:table-cell><text:p>left</text:p></table:table-cell>"
                      "<table:table-cell><text:p>calcword</text:p></table:table-cell></table:table-row></table:table></b>" } };
    package(L"open.ods", calc, 1, 0);
    Part show[] = { { "content.xml", "<b><draw:page draw:name='a'><text:p>x</text:p></draw:page><draw:page><draw:frame><text:p>an impressword</text:p></draw:frame></draw:page></b>" } };
    package(L"open.odp", show, 1, 0);
}

TEST(each_format_with_its_place) {
    one("LIGHTHOUSE budget", "report.pdf", "Page 2", "The annual lighthouse budget is final. Next sentence.");
    one("annual lighthouse", "report.pdf", "Page 2", "The annual lighthouse budget is final. Next sentence.");   /* two lines on the paper */
    one("wordbudget & don't", "letter.docx", "", "The wordbudget & don't panic");
    one("don\xE2\x80\x99t panic", "letter.docx", "", "The wordbudget & don't panic");
    one("footnoteword", "letter.docx", "", "a footnoteword");
    one("headerword", "letter.docx", "", "a headerword");
    one("1234.5", "table.xlsx", "Sheet \"Costs\"", "alpha 1234.5");
    one("richcellword", "table.xlsx", "Sheet \"R&D\"", "richcellword inlineword");
    one("slideword", "talk.pptx", "Slide 2", "The slideword");
    one("the noteword", "talk.pptx", "Slide 2", "say the noteword");
    one("odt word here", "open.odt", "", "An odt word here");
    one("calcword", "open.ods", "Sheet \"Budget 2027\"", "left calcword");
    one("impressword", "open.odp", "Slide 2", "an impressword");
    CHECK(found("deletedword", false, false, NULL) == 0 && found("removedword", false, false, NULL) == 0);
    CHECK(found("commentword", false, false, NULL) == 0 && found("expanded", false, false, NULL) == 0);
    CHECK(found("phonetic", false, false, NULL) == 0);
}

TEST(documents_and_text_files_together) {
    FsSearchProgress p;
    FsListing *l = look("shared", false, false);
    FsSnap s = done(l);
    const FsEntry *t = named(l, &s, "plain.txt"), *d = named(l, &s, "letter.docx");
    CHECK(s.count == 2 && t && d);
    CHECK(t && !t->place && t->line == 3);
    CHECK(d && d->line == 0 && d->hits == 1 && !strcmp(d->dir, "sub") && d->size > 0);
    p = fs_search_progress(l);
    CHECK(p.documents == 8 && p.documents_read == 8 && p.documents_unread == 0 && !p.error[0]);   /* the scan is not an error */
    fs_release(l);
    fx_dir(L"folder.pdf");                             /* a folder is not a document */
    fx_file(L"folder.pdf\\inside.txt", "folderword\n");
    CHECK(found("folderword", false, false, NULL) == 1);
    CHECK(found("^the (plainword|slideword)", true, false, NULL) == 2);   /* a regular expression has the same rules */
    CHECK(found("(unclosed", true, false, &p) == 0 && p.error[0]);
    CHECK(found("-e", false, false, &p) == 0 && !p.error[0]);
    FsOptions o = { .sort = FS_SORT_NAME, .wake = wake };                 /* the switch is off */
    l = fs_content_search(fixture_root, "slideword", false, rg, &o);
    CHECK(done(l).count == 0 && fs_search_progress(l).documents == 0);
    fs_release(l);
}

TEST(damaged_and_protected_files) {
    fx_file(L"garbage.docx", "PK\x03\x04 this is not a package, but it is long enough to read");
    fx_file(L"garbage.pdf", "%PDF-1.4\nnothing");
    fx_file(L"empty.xlsx", "");
    fx_bytes(L"locked.pdf", encrypted_pdf, sizeof encrypted_pdf);
    unsigned char cfb[512] = { 0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1 };
    fx_bytes(L"locked.docx", cfb, sizeof cfb);
    Part odt[] = { { "content.xml", "\x12\x34" }, { "META-INF/manifest.xml", "<m><m:file-entry><m:encryption-data/></m:file-entry></m>" } };
    package(L"locked.odt", odt, 2, 0);
    docx(L"after.docx", "<d><p><t>the lastword is found</t></p></d>");
    /* a good start, then damaged bytes in the compressed part */
    static char body[200000];
    int k = sprintf(body, "<d><p><t>startword</t></p>");
    for (unsigned r = 7; k < (int)sizeof body - 64;) { r = r * 1103515245u + 12345u; k += sprintf(body + k, "<p><t>%08x</t></p>", r); }
    docx(L"half.docx", body);
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"half.docx");
    PlatFile *f = plat_file_open(p, PLAT_OPEN_READ | PLAT_OPEN_WRITE);
    uint64_t size = 0;
    CHECK(f && plat_file_size(f, &size) && plat_file_seek(f, (int64_t)(size * 3 / 4), PLAT_SEEK_SET, NULL));
    char bad[256];
    memset(bad, 0xFF, sizeof bad);
    CHECK(f && plat_file_write_all(f, bad, sizeof bad));
    plat_file_close(f);

    FsSearchProgress g;
    CHECK(found("lastword", false, false, &g) == 1);
    CHECK(g.documents == 16 && g.documents_read == 16);
    CHECK(g.documents_unread == 7);
    CHECK(found("startword", false, false, NULL) == 1);        /* the text up to the damage */
    CHECK(found("secret budget", false, false, NULL) == 0);
}

TEST(a_bomb_ends_at_the_limit) {
    fx_dir(L"bomb");
    Part x[] = { { "word/document.xml", "<d><p><t>bombword</t></p>" } }, y[] = { { "word/document.xml", "<d><p><t>bombword</t></p><p><t>" } };
    package(L"bomb\\xml.docx", x, 1, 300);                     /* 300 MB of XML without text, in less than 2 MB */
    package(L"bomb\\text.docx", y, 1, 20);                     /* and 20 MB of text */
    docx(L"bomb\\good.docx", "<d><p><t>bombword too</t></p></d>");
    wchar_t keep[MAX_PATH], p[MAX_PATH * 2];
    wcscpy(keep, fixture_root);
    fx_path(p, L"bomb");
    wcscpy(fixture_root, p);
    FsSearchProgress g;
    uint64_t t0 = plat_ticks_ms();
    CHECK(found("bombword", false, false, &g) == 3 && g.documents_unread == 2);
    printf("  %llu ms\n", (unsigned long long)(plat_ticks_ms() - t0));
    CHECK(plat_ticks_ms() - t0 < 20000);
    wcscpy(fixture_root, keep);
}

/* ---- dates in a workbook ---- */

/* One row of a sheet: a word, then a number with a cell style. */
#define ROW(word, style, value) "<row><c t='inlineStr'><is><t>" word "</t></is></c><c" style "><v>" value "</v></c></row>"

/* A date is a number in the file. The text has the date as the sheet shows it. */
TEST(a_date_in_a_cell_is_text) {
    fx_dir(L"dates");
    Part x[] = {
        { "xl/workbook.xml", "<workbook xmlns:r='r'><sheets><sheet name='Dates' sheetId='1' r:id='rA'/></sheets></workbook>" },
        { "xl/_rels/workbook.xml.rels", RELS REL("rA", "worksheet", "worksheets/sheet1.xml") REL("rB", "styles", "styles.xml") "</Relationships>" },
        /* test-text: off (the backslashes of a date format are not paths, see tools/linux/test_source.py) */
        { "xl/styles.xml", "<styleSheet><numFmts count='4'><numFmt numFmtId='164' formatCode='yyyy\\-mm\\-dd'/>"
          "<numFmt numFmtId='165' formatCode='d\\ mmmm\\ yyyy'/><numFmt numFmtId='166' formatCode='#,##0\\ &quot;days&quot;'/>"
          "<numFmt numFmtId='167' formatCode='[$-409]mmm\\ d\\,\\ yyyy\\ h:mm\\ AM/PM;@'/></numFmts>"
          "<cellStyleXfs><xf numFmtId='14'/></cellStyleXfs><cellXfs><xf numFmtId='0'/><xf numFmtId='164'/><xf numFmtId='165'/>"
          "<xf numFmtId='14'/><xf numFmtId='166'/><xf numFmtId='167'/><xf numFmtId='46'/></cellXfs>"
          "<dxfs><dxf><numFmt numFmtId='164' formatCode='hh'/></dxf></dxfs></styleSheet>" },
        /* test-text: on */
        { "xl/worksheets/sheet1.xml", "<worksheet>"
          ROW("isoline", " s='1'", "46379") ROW("longline", " s='2'", "46379") ROW("shortline", " s='3'", "46379")
          ROW("countline", " s='4'", "46379") ROW("timeline", " s='5'", "46379.5625") ROW("elapsedline", " s='6'", "1.5")
          ROW("plainline", "", "46379") ROW("textline", " s='1' t='str'", "46379") ROW("febline", " s='1'", "59")
          ROW("leapline", " s='1'", "60") ROW("marchline", " s='1'", "61") ROW("badline", " s='1'", "-3")
          "</worksheet>" },
    };
    package(L"dates\\dates.xlsx", x, 4, 0);
    Part y[] = {
        { "xl/workbook.xml", "<workbook xmlns:r='r'><workbookPr date1904='1'/><sheets><sheet name='Old' sheetId='1' r:id='rA'/></sheets></workbook>" },
        { "xl/_rels/workbook.xml.rels", RELS REL("rA", "worksheet", "worksheets/sheet1.xml") REL("rB", "styles", "styles.xml") "</Relationships>" },
        { "xl/styles.xml", "<styleSheet><cellXfs><xf numFmtId='15'/></cellXfs></styleSheet>" },
        { "xl/worksheets/sheet1.xml", "<worksheet>" ROW("macline", "", "44917") "</worksheet>" },
    };
    package(L"dates\\mac.xlsx", y, 4, 0);
    y[0].text = "<workbook xmlns:r='r'><workbookPr date1904='true'/><sheets><sheet name='Old' sheetId='1' r:id='rA'/></sheets></workbook>";
    y[3].text = "<worksheet>" ROW("officeline", "", "44917") "</worksheet>";
    package(L"dates\\libre.xlsx", y, 4, 0);

    wchar_t keep[MAX_PATH], p[MAX_PATH * 2];
    wcscpy(keep, fixture_root);
    fx_path(p, L"dates");
    wcscpy(fixture_root, p);
    static const struct { const char *find, *line; } c[] = {
        { "isoline", "isoline 2026-12-23" },
        { "23 December 2026", "longline 23 December 2026" },
        { "countline", "countline 46379" },                    /* a number format with a word, not a date */
        { "timeline", "timeline Dec 23, 2026 1:30 PM" },
        { "36:00:00", "elapsedline 36:00:00" },
        { "plainline", "plainline 46379" },
        { "textline", "textline 46379" },
        { "febline", "febline 1900-02-28" },
        { "leapline", "leapline 1900-02-29" },                 /* Excel has this day */
        { "marchline", "marchline 1900-03-01" },
        { "badline", "badline -3" },
    };
    for (int i = 0; i < (int)countof(c); i++) one(c[i].find, "dates.xlsx", "Sheet \"Dates\"", c[i].line);
    one("macline", "mac.xlsx", "Sheet \"Old\"", "macline 23-Dec-26");
    one("officeline", "libre.xlsx", "Sheet \"Old\"", "officeline 23-Dec-26");
    /* The built-in format 14 is the short date of the user. */
    PlatDate d = { .year = 2026, .month = 12, .day = 23, .weekday = 3 };
    char date[64], line[96];
    CHECK(plat_format_date(date, sizeof date, &d, PLAT_DATE_SHORT) > 0);
    snprintf(line, sizeof line, "shortline %s", date);
    one("shortline", "dates.xlsx", "Sheet \"Dates\"", line);
    wcscpy(fixture_root, keep);
}

/* ---- the helper fails ---- */

typedef struct Hits { int n; char kind, place[32], text[64]; } Hits;
static void count_hit(void *ctx, const DocHit *h) {
    Hits *c = ctx;
    c->n++;
    c->kind = h->kind;
    snprintf(c->place, sizeof c->place, "%s", h->place);
    snprintf(c->text, sizeof c->text, "%s", h->first->line);
}

static DocSearch *with_bad_helper(Hits *c, const wchar_t *const *names, int n, uint32_t hard_ms) {
    static wchar_t self[PLAT_PATH_MAX];
    plat_exe_path(self, countof(self));
    DocItems items = { 0 };
    for (int i = 0; i < n; i++) CHECK(docitems_add(&items, names[i], (int)wcslen(names[i]), 1, 1, 0));
    DocSearchSpec s = { .root = fixture_root, .rg = rg, .pattern = "needle", .hit = count_hit, .ctx = c, .helper = self, .hard_ms = hard_ms };
    return docsearch_new(&s, &items);
}

TEST(a_helper_that_fails_does_not_stop_the_search) {
    static const wchar_t *const names[] = { L"hang.pdf", L"crash.pdf", L"long.pdf", L"status.pdf", L"ok1.pdf", L"ok2.pdf", L"ok3.pdf", L"ok4.pdf" };
    Hits c = { 0 };
    DocSearch *d = with_bad_helper(&c, names, 8, 3000);     /* a busy PC starts a process slowly */
    uint64_t t0 = plat_ticks_ms();
    docsearch_run(d);
    CHECK(plat_ticks_ms() - t0 < 20000);
    int read, unread, cached;
    docsearch_progress(d, &read, &unread, &cached);
    CHECK(read == 8 && unread == 4 && cached == 0);
    CHECK(c.n == 4 && c.kind == DOC_MARK_PAGE && !strcmp(c.place, "7") && !strcmp(c.text, "needle one two"));
    docsearch_free(d);
}

static unsigned run_search(void *d) { docsearch_run(d); return 0; }

TEST(a_stop_ends_the_work_at_once) {
    static const wchar_t *const names[] = { L"hang1.pdf", L"hang2.pdf", L"hang3.pdf", L"hang4.pdf", L"hang5.pdf", L"ok.pdf" };
    Hits c = { 0 };
    DocSearch *d = with_bad_helper(&c, names, 6, 60000);
    PlatThread *t = plat_thread_start(run_search, d);
    plat_sleep(400);                       /* the helpers hang now */
    CHECK(!plat_thread_join(t, 0));
    uint64_t t0 = plat_ticks_ms();
    docsearch_stop(d);
    CHECK(plat_ticks_ms() - t0 < 100);     /* the caller does not wait */
    CHECK(plat_thread_join(t, 2000));      /* and the work ends */
    printf("  ended after %llu ms\n", (unsigned long long)(plat_ticks_ms() - t0));
    CHECK(c.n == 0);
    plat_thread_free(t);
    docsearch_free(d);
    FsListing *l = look("shared", false, false);   /* the same through the listing, before the end of the walk */
    t0 = plat_ticks_ms();
    fs_release(l);
    CHECK(plat_ticks_ms() - t0 < 100);
}

/* ---- the cache ---- */

static void cache_file(wchar_t *out) {
    wchar_t dir[PLAT_PATH_MAX];
    db_cache_dir(dir, countof(dir));
    path_join(out, PLAT_PATH_MAX, dir, L"doctext.db");
}

TEST(the_second_search_uses_the_cache) {
    FsSearchProgress a, b;
    wchar_t db[PLAT_PATH_MAX];
    cache_file(db);
    CHECK(plat_attrs(db) == PLAT_ATTR_INVALID && doccache_count() == 0);
    int n = found("shared", false, true, &a), m = found("shared", false, true, &b);
    CHECK(n == 2 && m == 2 && a.documents_cached == 0);
    CHECK(b.documents_cached == b.documents && b.documents_unread == a.documents_unread);
    CHECK(doccache_count() == a.documents && plat_attrs(db) != PLAT_ATTR_INVALID);
    FsListing *l = look("slideword", false, true);
    FsSnap s = done(l);
    const FsEntry *e = named(l, &s, "talk.pptx");
    CHECK(e && !strcmp(e->place, "Slide 2"));          /* the place is in the cache too */
    fs_release(l);
    doccache_close();                                  /* a new start of Conqueror */
    found("shared", false, true, &b);
    CHECK(b.documents_cached == b.documents);
}

TEST(changed_and_removed_documents) {
    FsSearchProgress p;
    docx(L"after.docx", "<d><p><t>a completely different freshword</t></p></d>");
    CHECK(found("freshword", false, true, &p) == 1 && p.documents_cached == p.documents - 1);
    CHECK(found("lastword", false, true, NULL) == 0);
    int before = doccache_count();
    wchar_t path[MAX_PATH * 2];
    fx_path(path, L"after.docx");
    CHECK(plat_delete_file(path));
    CHECK(found("freshword", false, true, NULL) == 0);
    CHECK(doccache_count() == before - 1);             /* its text is gone */
}

TEST(clear_off_and_the_size_limit) {
    wchar_t db[PLAT_PATH_MAX];
    cache_file(db);
    long old = doccache_generation();
    doccache_clear();
    CHECK(doccache_count() == 0 && plat_attrs(db) == PLAT_ATTR_INVALID);
    DocKey k = { "x", 1, 1 };
    doccache_put(old, &k, 0, "late", 4);               /* a search that started before the clear */
    CHECK(doccache_count() == 0 && plat_attrs(db) == PLAT_ATTR_INVALID);
    CHECK(found("shared", false, false, NULL) == 2 && plat_attrs(db) == PLAT_ATTR_INVALID);   /* off: no file */

    doccache_set_limit(1000);
    char text[300];
    memset(text, 'a', sizeof text);
    for (int i = 0; i < 6; i++) {
        char name[8];
        snprintf(name, sizeof name, "f%d", i);
        doccache_put(doccache_generation(), &(DocKey){ name, 1, 1 }, 0, text, sizeof text);
    }
    CHECK(doccache_count() == 3);                      /* text of today stays, and new text does not go in */
    doccache_close();
    sqlite3 *raw = NULL;
    char u8[PLAT_PATH_MAX * 3];
    u8_from_w(u8, sizeof u8, db, -1);
    CHECK(sqlite3_open(u8, &raw) == SQLITE_OK && sqlite3_exec(raw, "UPDATE doc SET used=used-id, made=made-1; UPDATE doc SET used=used-200 WHERE id=1", NULL, NULL, NULL) == SQLITE_OK);
    CHECK(doccache_count() == 2);                      /* no use for 90 days */
    sqlite3_stmt *reads = NULL;                        /* a second window reads while this one writes */
    CHECK(sqlite3_prepare_v2(raw, "SELECT id FROM doc", -1, &reads, NULL) == SQLITE_OK && sqlite3_step(reads) == SQLITE_ROW);
    doccache_put(doccache_generation(), &(DocKey){ "busy", 1, 1 }, 0, "x", 1);
    doccache_flush();                                  /* its text is not kept */
    CHECK(doccache_count() == 2);
    sqlite3_finalize(reads);
    doccache_put(doccache_generation(), &(DocKey){ "later", 1, 1 }, 0, "x", 1);
    doccache_flush();
    int stored = 0;
    CHECK(sqlite3_prepare_v2(raw, "SELECT count(*) FROM doc WHERE path='later'", -1, &reads, NULL) == SQLITE_OK && sqlite3_step(reads) == SQLITE_ROW);
    stored = sqlite3_column_int(reads, 0);
    sqlite3_finalize(reads);
    CHECK(stored == 1);
    CHECK(sqlite3_exec(raw, "DELETE FROM doc WHERE path='later'", NULL, NULL, NULL) == SQLITE_OK);
    sqlite3_close(raw);
    doccache_flush();                                  /* counts again */
    uint32_t st, n;
    char *t;
    CHECK(doccache_get(&(DocKey){ "f1", 1, 1 }, &st, &t, &n) && n == 300 && st == 0);   /* used today */
    free(t);
    doccache_put(doccache_generation(), &(DocKey){ "g", 1, 1 }, DOC_TEXT_SLOW, text, sizeof text);
    doccache_put(doccache_generation(), &(DocKey){ "h", 1, 1 }, 0, text, sizeof text);
    CHECK(doccache_get(&(DocKey){ "f1", 1, 1 }, &st, &t, &n)); free(t);
    CHECK(!doccache_get(&(DocKey){ "f2", 1, 1 }, &st, &t, &n)); free(t);                /* the oldest use went */
    CHECK(doccache_get(&(DocKey){ "g", 1, 1 }, &st, &t, &n) && st == DOC_TEXT_SLOW); free(t);
    CHECK(!doccache_get(&(DocKey){ "g", 2, 1 }, &st, &t, &n) && !doccache_get(&(DocKey){ "g", 1, 2 }, &st, &t, &n));
    doccache_set_limit(0);
    doccache_close();

    PlatFile *f = plat_file_open(db, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);              /* a damaged cache file */
    CHECK(f && plat_file_write_all(f, text, sizeof text));
    plat_file_close(f);
    FsSearchProgress p;
    CHECK(found("shared", false, true, NULL) == 2 && found("shared", false, true, &p) == 2 && p.documents_cached == p.documents);
    doccache_clear();
}

/* ---- the measurement ---- */

static int bench(const wchar_t *folder, const char *pattern) {
    wcscpy(fixture_root, folder);
    static const char *const names[] = { "no cache", "first, fills the cache", "second", "third" };
    for (int i = 0; i < 4; i++) {
        FsListing *l = look(pattern, false, i > 0);
        FsSnap s = done(l);
        double first, all;
        fs_timing(l, &first, &all);
        FsSearchProgress p = fs_search_progress(l);
        printf("%-24s %5d results  first %6.0f ms  all %6.0f ms  %d documents, %d from the cache, %d not complete\n", names[i],
               s.count, first, all, p.documents, p.documents_cached, p.documents_unread);
        fs_release(l);
    }
    wchar_t db[PLAT_PATH_MAX];
    cache_file(db);
    doccache_close();
    PlatStat st;
    if (plat_stat(db, &st)) printf("cache file: %.1f MB\n", (double)st.size / 1048576.0);
    return 0;
}

/* ---- the preview: the facts, then one page ---- */

/* What the helper sends for one document. The pixels are read and not kept. */
static bool preview(const wchar_t *rel, int page, DocFacts *f, DocReply *r) {
    wchar_t self[MAX_PATH * 2], dir[MAX_PATH * 2], exe[MAX_PATH * 2], cmd[128], path[MAX_PATH * 2];
    memset(f, 0, sizeof *f);
    memset(r, 0, sizeof *r);
    fx_path(path, rel);
    plat_exe_path(self, countof(self));
    path_parent(self, dir, countof(dir));
    path_join(exe, countof(exe), dir, L"ConquerorDoc" PLAT_EXE);
    PlatFile *in = NULL, *send = NULL, *from = NULL, *out = NULL;
    uint32_t len = (uint32_t)wcslen(path);
    bool ok = plat_pipe(&in, &send, 65536, false, false) && plat_pipe(&from, &out, 65536, false, false) &&
              plat_file_write_all(send, &len, sizeof len) && plat_file_write_all(send, path, len * sizeof *path);
    swprintf(cmd, countof(cmd), L"ConquerorDoc %llu %llu %d", (unsigned long long)plat_worker_pipe_id(in),
             (unsigned long long)plat_worker_pipe_id(out), page);
    PlatProc *p = ok ? plat_worker_start(exe, cmd, in, out) : NULL;
    plat_file_close(send);
    plat_file_close(in);
    plat_file_close(out);
    ok = p && plat_file_read_all(from, f, sizeof *f);
    if (ok && plat_file_read_all(from, r, sizeof *r)) {
        char *b = malloc(r->bytes);
        CHECK(b && plat_file_read_all(from, b, r->bytes));
        free(b);
    }
    plat_file_close(from);
    plat_proc_free(p);
    return ok;
}

TEST(a_preview_has_facts_and_pages) {
    DocFacts f;
    DocReply r;
    static const char *const pages[] = { "first", "second", "third" };
    pdf(L"three.pdf", pages, 3);
    CHECK(preview(L"three.pdf", 0, &f, &r) && f.pages == 3 && f.width == 600 && f.height == 800 && r.height == DOC_EDGE);
    CHECK(preview(L"three.pdf", 2, &f, &r) && f.pages == 3 && r.height == DOC_EDGE);
    CHECK(preview(L"three.pdf", 3, &f, &r) && f.pages == 3 && !r.bytes);            /* no such page */
    fx_bytes(L"secret.pdf", encrypted_pdf, sizeof encrypted_pdf);
    CHECK(preview(L"secret.pdf", 0, &f, &r) && f.secret && !f.pages && !r.bytes);

    Part word[] = { { "word/document.xml", "<w:p><w:t>hello</w:t></w:p>" },
        { "docProps/core.xml", "<cp:coreProperties><dc:title>Plan &amp; cost</dc:title><dc:creator>Ana</dc:creator></cp:coreProperties>" },
        { "docProps/app.xml", "<Properties><Pages>7</Pages><Words>2100</Words></Properties>" } };
    package(L"facts1.docx", word, 3, 0);
    CHECK(preview(L"facts1.docx", 0, &f, &r) && f.pages == 7 && f.words == 2100 && !strcmp(f.title, "Plan & cost") && !strcmp(f.author, "Ana"));
    CHECK(r.bytes == 5 && !r.width);
    word[2].text = "<Properties><Pages>1</Pages><Words>0</Words></Properties>";     /* a program that counts nothing */
    package(L"facts2.docx", word, 3, 0);
    CHECK(preview(L"facts2.docx", 0, &f, &r) && !f.pages && !f.words);
    word[0].name = "word/document2.xml";                                            /* as Word on the web does */
    package(L"facts4.docx", word, 3, 0);
    CHECK(preview(L"facts4.docx", 0, &f, &r) && r.bytes == 5);
    static char longer[2000];
    int k = sprintf(longer, "<c><title>");
    memset(longer + k, 'x', 1000);
    strcpy(longer + k + 1000, "</title><creator>Bo</creator></c>");
    word[1].text = longer;
    package(L"facts3.docx", word, 3, 0);
    CHECK(preview(L"facts3.docx", 0, &f, &r) && strlen(f.title) < sizeof f.title && !strcmp(f.author, "Bo"));

    Part book[] = { { "xl/workbook.xml", "<workbook><sheets><sheet name='A' r:id='r1'/><sheet name='B' r:id='r2'/></sheets></workbook>" } };
    package(L"facts.xlsx", book, 1, 0);
    CHECK(preview(L"facts.xlsx", 0, &f, &r) && f.sheets == 2 && !f.slides);
    Part show[] = { { "ppt/presentation.xml", "<p:presentation><p:sldIdLst><p:sldId id='256' r:id='r1'/><p:sldId id='257' r:id='r2'/><p:sldId id='258' r:id='r3'/></p:sldIdLst></p:presentation>" } };
    package(L"facts.pptx", show, 1, 0);
    CHECK(preview(L"facts.pptx", 0, &f, &r) && f.slides == 3);
    Part odt[] = { { "content.xml", "<text:p>hi</text:p>" },
        { "meta.xml", "<office:meta><dc:title>Notes</dc:title><dc:creator>Second</dc:creator><meta:initial-creator>First</meta:initial-creator>"
                      "<meta:document-statistic meta:table-count='4' meta:page-count='9' meta:word-count='300'/></office:meta>" } };
    package(L"facts.odt", odt, 2, 0);
    CHECK(preview(L"facts.odt", 0, &f, &r) && f.pages == 9 && f.words == 300 && !f.sheets && !strcmp(f.author, "First") && !strcmp(f.title, "Notes"));
    odt[0].text = "<draw:page/><draw:page></draw:page>";
    package(L"facts.odp", odt, 2, 0);
    CHECK(preview(L"facts.odp", 0, &f, &r) && f.slides == 2 && !f.pages && !f.sheets);
    fx_bytes(L"broken.docx", "PK\x03\x04 this is not a package at all", 38);
    CHECK(preview(L"broken.docx", 0, &f, &r) && !f.pages && !r.bytes);
}

int main(void) {
    int argc;
    wchar_t **argv = plat_args(&argc);
    if (argv && argc == 4 && !wcscmp(argv[3], L"text")) return bad_helper(argv[1], argv[2]);
    SetConsoleOutputCP(CP_UTF8);
    bool measure = argv && argc == 4 && !wcscmp(argv[1], L"--bench");
    fx_begin(L"docsearch-state");          /* the cache of this run, not the one of the user */
    wchar_t state[MAX_PATH];
    wcscpy(state, fixture_root);
    plat_env_set(L"CONQUEROR_STATE_DIR", state);
    plat_env_set(L"XDG_CACHE_HOME", state);
    int code = 0;
    wchar_t db[PLAT_PATH_MAX];
    cache_file(db);
    if (wcsncmp(db, state, wcslen(state))) { printf("the cache is not in the test folder: %ls\n", db); return 1; }
    if (!fs_find_rg(rg, countof(rg))) printf("documents: skipped, no rg.exe (set CONQUEROR_RG)\n");
    else if (measure) {
        char pattern[256];
        u8_from_w(pattern, sizeof pattern, argv[3], -1);
        code = bench(argv[2], pattern);
    } else {
        CHECK(docsearch_available());
        fx_begin(L"docsearch");
        RUN(a_preview_has_facts_and_pages);
        fx_begin(L"docsearch");            /* the searches count all documents of the folder */
        RUN(clean_text_and_marks);
        make_formats();
        RUN(each_format_with_its_place);
        RUN(documents_and_text_files_together);
        RUN(damaged_and_protected_files);
        RUN(a_helper_that_fails_does_not_stop_the_search);
        RUN(a_stop_ends_the_work_at_once);
        RUN(the_second_search_uses_the_cache);
        RUN(changed_and_removed_documents);
        RUN(clear_off_and_the_size_limit);
        RUN(a_bomb_ends_at_the_limit);
        RUN(a_date_in_a_cell_is_text);
        fx_end();
        code = TEST_EXIT();
    }
    doccache_close();
    fx_remove_tree(state);
    plat_args_free(argv);
    return code;
}
