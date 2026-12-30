/* test_arctools.c: headless unit tests for src/arctools.c (masks, CRC-32, format table, ZIP comments, ZIP repair,
 * split/combine round-trip, and session password vault). All disk writes stay under %TEMP%\conq-arctools-<pid>. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arctools.h"
#include "plat/plat.h"
#include "test.h"

static void make_temp_dir(wchar_t *out, size_t cap) {
    wchar_t tmp[PLAT_PATH_MAX];
    plat_temp_dir(tmp, PLAT_PATH_MAX);
    swprintf(out, cap, L"%lsconq-arctools-%u", tmp, (unsigned)plat_process_id());
    plat_delete_tree_quiet(out);
    plat_make_dir(out);
}

static bool write_bytes(const wchar_t *path, const void *data, uint32_t len) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    if (!f) return false;
    uint32_t w = 0;
    bool ok = plat_file_write(f, data, len, &w) && w == len;
    plat_file_close(f);
    return ok;
}

/* Another program that has the new file open for a moment, as a virus scanner does. */
static unsigned hold_file(void *arg) {
    plat_sleep(400);
    plat_file_close(arg);
    return 0;
}

static uint8_t *read_all(const wchar_t *path, uint32_t *len) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_READ);
    if (!f) return NULL;
    uint64_t sz = 0;
    if (!plat_file_size(f, &sz) || sz > (16u << 20)) { plat_file_close(f); return NULL; }
    uint8_t *buf = malloc((size_t)(sz ? sz : 1));
    uint32_t got = 0;
    if (!buf || (sz && (!plat_file_read(f, buf, (uint32_t)sz, &got) || got != (uint32_t)sz))) {
        free(buf);
        plat_file_close(f);
        return NULL;
    }
    plat_file_close(f);
    *len = (uint32_t)sz;
    return buf;
}

/* Builds a tiny valid stored (uncompressed) ZIP with two entries: "hello.txt" and "sub/note.txt". */
static uint32_t build_stored_zip(uint8_t *out, bool truncate_cd) {
    const char *names[2] = { "hello.txt", "sub/note.txt" };
    const char *data[2] = { "Hello, Conqueror!", "Archive repair test payload 1234567890." };
    uint32_t offs[2];
    uint32_t p = 0;
    for (int i = 0; i < 2; i++) {
        offs[i] = p;
        uint16_t nlen = (uint16_t)strlen(names[i]);
        uint32_t dlen = (uint32_t)strlen(data[i]);
        uint32_t crc = arc_crc32_bytes(data[i], dlen);
        uint8_t lh[30] = { 0 };
        lh[0] = 0x50; lh[1] = 0x4B; lh[2] = 0x03; lh[3] = 0x04;
        lh[4] = 20;
        memcpy(lh + 14, &crc, 4);
        memcpy(lh + 18, &dlen, 4);
        memcpy(lh + 22, &dlen, 4);
        memcpy(lh + 26, &nlen, 2);
        memcpy(out + p, lh, 30); p += 30;
        memcpy(out + p, names[i], nlen); p += nlen;
        memcpy(out + p, data[i], dlen); p += dlen;
    }
    if (truncate_cd) return p;   /* drop central directory + EOCD completely! */
    uint32_t cd_off = p;
    for (int i = 0; i < 2; i++) {
        uint16_t nlen = (uint16_t)strlen(names[i]);
        uint32_t dlen = (uint32_t)strlen(data[i]);
        uint32_t crc = arc_crc32_bytes(data[i], dlen);
        uint8_t ch[46] = { 0 };
        ch[0] = 0x50; ch[1] = 0x4B; ch[2] = 0x01; ch[3] = 0x02;
        ch[4] = 20; ch[6] = 20;
        memcpy(ch + 16, &crc, 4);
        memcpy(ch + 20, &dlen, 4);
        memcpy(ch + 24, &dlen, 4);
        memcpy(ch + 28, &nlen, 2);
        memcpy(ch + 42, &offs[i], 4);
        memcpy(out + p, ch, 46); p += 46;
        memcpy(out + p, names[i], nlen); p += nlen;
    }
    uint32_t cd_size = p - cd_off;
    uint8_t eocd[22] = { 0 };
    eocd[0] = 0x50; eocd[1] = 0x4B; eocd[2] = 0x05; eocd[3] = 0x06;
    uint16_t cnt = 2;
    memcpy(eocd + 8, &cnt, 2);
    memcpy(eocd + 10, &cnt, 2);
    memcpy(eocd + 12, &cd_size, 4);
    memcpy(eocd + 16, &cd_off, 4);
    memcpy(out + p, eocd, 22); p += 22;
    return p;
}

static void test_crc_and_masks(void) {
    CHECK(arc_crc32_bytes("123456789", 9) == 0xCBF43926u);
    CHECK(arc_mask_match(NULL, L"a.txt", true) == true);
    CHECK(arc_mask_match(L"", L"a.txt", false) == false);
    CHECK(arc_mask_match(L"*.txt;*.md", L"docs\\readme.md", false) == true);
    CHECK(arc_mask_match(L"*.txt;*.md", L"docs\\photo.jpg", false) == false);
    CHECK(arc_mask_match(L"node_modules", L"app\\node_modules\\pkg\\index.js", false) == true);
    CHECK(arc_mask_match(L"docs\\*.pdf", L"docs\\spec.pdf", false) == true);
    CHECK(arc_mask_match(L"docs\\*.pdf", L"other\\spec.pdf", false) == false);
    CHECK(arc_mask_match(L"file?.c", L"src\\file1.c", false) == true);
    CHECK(arc_mask_match(L"file?.c", L"src\\file12.c", false) == false);
    CHECK(arc_filter_allows(L"*.c;*.h", L"*_test.c", L"src\\main.c") == true);
    CHECK(arc_filter_allows(L"*.c;*.h", L"*_test.c", L"src\\main_test.c") == false);
    CHECK(arc_filter_allows(L"*.c;*.h", NULL, L"src\\main.txt") == false);
}

static void test_formats_and_stems(void) {
    CHECK(arc_is_archive_ext(L"a.zip"));
    CHECK(arc_is_archive_ext(L"a.7z"));
    CHECK(arc_is_archive_ext(L"a.rar"));
    CHECK(arc_is_archive_ext(L"a.tar.gz"));
    CHECK(arc_is_archive_ext(L"a.tar.xz"));
    CHECK(arc_is_archive_ext(L"a.tar.bz2"));
    CHECK(arc_is_archive_ext(L"a.tar.zst"));
    CHECK(arc_is_archive_ext(L"a.iso"));
    CHECK(arc_is_archive_ext(L"a.cab"));
    CHECK(arc_is_archive_ext(L"a.wim"));
    CHECK(arc_is_archive_ext(L"a.dmg"));
    CHECK(arc_is_archive_ext(L"a.7z.001"));
    CHECK(arc_is_archive_ext(L"a.apk"));
    CHECK(!arc_is_archive_ext(L"notes.txt"));
    CHECK(!arc_is_archive_ext(L"photo.jpg"));
    CHECK(arc_is_split_first(L"big.7z.001"));
    CHECK(!arc_is_split_first(L"big.7z.002"));
    CHECK(arc_is_zip_ext(L"archive.zip"));
    CHECK(!arc_is_zip_ext(L"archive.7z"));

    const ArcFormatCaps *z = arc_caps_for_name(L"test.zip");
    CHECK(z && z->can_write && z->can_edit && z->can_comment && z->can_repair && !z->can_encrypt_headers);
    const ArcFormatCaps *s7 = arc_caps_for_name(L"test.7z");
    CHECK(s7 && s7->can_write && s7->can_edit && s7->can_solid && s7->can_encrypt_headers && !s7->can_comment);
    const ArcFormatCaps *rar = arc_caps_for_name(L"test.rar");
    CHECK(rar && !rar->can_write && !rar->can_edit);

    wchar_t stem[128];
    arc_stem_of(L"C:\\dir\\backup.tar.gz", stem, 128);
    CHECK(wcscmp(stem, L"backup") == 0);
    arc_stem_of(L"dump.7z.001", stem, 128);
    CHECK(wcscmp(stem, L"dump") == 0);
}

static void test_zip_comment_and_repair(const wchar_t *dir) {
    uint8_t zip_buf[4096];
    uint32_t zip_len = build_stored_zip(zip_buf, false);
    wchar_t zip_path[PLAT_PATH_MAX];
    swprintf(zip_path, PLAT_PATH_MAX, L"%ls\\sample.zip", dir);
    CHECK(write_bytes(zip_path, zip_buf, zip_len));

    wchar_t *cmt = NULL;
    uint32_t err = 0;
    CHECK(arc_zip_read_comment(zip_path, &cmt, &err));
    CHECK(cmt == NULL);

    CHECK(arc_zip_set_comment(zip_path, L"Conqueror archive note — OK!", &err));
    CHECK(arc_zip_read_comment(zip_path, &cmt, &err));
    CHECK(cmt && wcscmp(cmt, L"Conqueror archive note — OK!") == 0);
    free(cmt);

    CHECK(arc_zip_set_comment(zip_path, L"", &err));
    cmt = NULL;
    CHECK(arc_zip_read_comment(zip_path, &cmt, &err));
    CHECK(cmt == NULL);

    /* Repair a ZIP whose Central Directory and EOCD were completely stripped */
    uint32_t broken_len = build_stored_zip(zip_buf, true);
    wchar_t broken_path[PLAT_PATH_MAX], repaired_path[PLAT_PATH_MAX];
    swprintf(broken_path, PLAT_PATH_MAX, L"%ls\\broken.zip", dir);
    swprintf(repaired_path, PLAT_PATH_MAX, L"%ls\\repaired.zip", dir);
    CHECK(write_bytes(broken_path, zip_buf, broken_len));

    ArcRepairResult rr = arc_zip_repair(broken_path, repaired_path, NULL, NULL, NULL);
    CHECK(rr.ok);
    CHECK(rr.recovered == 2);
    CHECK(rr.skipped == 0);
    /* Repaired ZIP now has a valid EOCD and accepts a comment */
    PlatFile *held = plat_file_open(repaired_path, PLAT_OPEN_READ | PLAT_SHARE_READ);
    PlatThread *t = held ? plat_thread_start(hold_file, held) : NULL;
    CHECK(t != NULL);
    bool set = arc_zip_set_comment(repaired_path, L"Recovered", &err);
    if (!set) printf("  the comment failed with the error %u\n", err);
    CHECK(set);
    if (t) { CHECK(plat_thread_join(t, 5000)); plat_thread_free(t); }
    CHECK(arc_zip_read_comment(repaired_path, &cmt, &err));
    CHECK(cmt && wcscmp(cmt, L"Recovered") == 0);
    free(cmt);
}

static void test_split_and_combine(const wchar_t *dir) {
    wchar_t src[PLAT_PATH_MAX], prefix[PLAT_PATH_MAX], part1[PLAT_PATH_MAX], combined[PLAT_PATH_MAX];
    swprintf(src, PLAT_PATH_MAX, L"%ls\\data.bin", dir);
    swprintf(prefix, PLAT_PATH_MAX, L"%ls\\data.bin", dir);
    swprintf(part1, PLAT_PATH_MAX, L"%ls\\data.bin.001", dir);
    swprintf(combined, PLAT_PATH_MAX, L"%ls\\data-restored.bin", dir);

    const uint32_t total = 10000;
    uint8_t *orig = malloc(total);
    CHECK(orig != NULL);
    for (uint32_t i = 0; i < total; i++) orig[i] = (uint8_t)((i * 37u + 13u) & 0xFFu);
    CHECK(write_bytes(src, orig, total));

    ArcSplitResult sr = arc_file_split(src, prefix, 3500, false, NULL, NULL, NULL);
    CHECK(sr.ok);
    CHECK(sr.parts == 3);
    CHECK(sr.bytes == total);

    ArcSplitResult cr = arc_file_combine(part1, combined, false, NULL, NULL, NULL);
    CHECK(cr.ok);
    /* an output that is there stays without replace */
    CHECK(arc_file_combine(part1, combined, false, NULL, NULL, NULL).error == PLAT_ERR_ALREADY_EXISTS);
    CHECK(arc_file_combine(part1, combined, true, NULL, NULL, NULL).ok);
    /* a part that is missing in the middle */
    wchar_t part2[PLAT_PATH_MAX];
    swprintf(part2, PLAT_PATH_MAX, L"%ls\\data.bin.002", dir);
    CHECK(plat_delete_file(part2));
    ArcSplitResult gap = arc_file_combine(part1, combined, true, NULL, NULL, NULL);
    CHECK(!gap.ok && gap.error == PLAT_ERR_FILE_NOT_FOUND && gap.parts == 1);
    CHECK(cr.parts == 3);
    CHECK(cr.bytes == total);
    CHECK(cr.crc32 == sr.crc32);

    uint32_t got_len = 0;
    uint8_t *got = read_all(combined, &got_len);
    CHECK(got && got_len == total && memcmp(got, orig, total) == 0);
    free(got);
    free(orig);
}

static uint64_t size_of(const wchar_t *p) { PlatStat st; return plat_stat(p, &st) ? st.size : UINT64_MAX; }

static void test_repair_and_split_keep_files(const wchar_t *dir) {
    wchar_t src[PLAT_PATH_MAX], dst[PLAT_PATH_MAX];
    swprintf(src, PLAT_PATH_MAX, L"%ls\\bad.zip", dir);
    swprintf(dst, PLAT_PATH_MAX, L"%ls\\mine.zip", dir);
    uint8_t zip[4096];
    uint32_t n = 0, len = 0;

    /* a repair that finds nothing leaves the file with the output name as it was */
    memset(zip, 'x', sizeof zip);
    CHECK(write_bytes(src, zip, sizeof zip) && write_bytes(dst, "mine", 4));
    CHECK(!arc_zip_repair(src, dst, NULL, NULL, NULL).ok);
    CHECK(size_of(dst) == 4);

    /* a streamed entry: no sizes in its header, and a descriptor without a signature */
    uint32_t good = build_stored_zip(zip, true), dlen = 17;
    uint32_t second = 30 + 9 + dlen;
    memmove(zip + second + 12, zip + second, good - second);
    memcpy(zip + second, zip + 14, 4);
    memcpy(zip + second + 4, &dlen, 4);
    memcpy(zip + second + 8, &dlen, 4);
    zip[6] = 8;
    memset(zip + 14, 0, 12);
    CHECK(write_bytes(src, zip, good + 12));
    CHECK(arc_zip_repair(src, dst, NULL, NULL, NULL).recovered == 2);
    uint8_t *b = read_all(dst, &len);
    CHECK(b && len > second);
    if (b) {
        uint32_t crc = arc_crc32_bytes("Hello, Conqueror!", 17);
        CHECK(!memcmp(b + 14, &crc, 4) && !memcmp(b + 18, &dlen, 4) && !memcmp(b + 22, &dlen, 4));
        CHECK(!memcmp(b + 39, "Hello, Conqueror!", 17) && !memcmp(b + second, "PK\3\4", 4));
    }
    free(b);

    /* parts that are there stay, unless the caller replaces them. Then the parts of a longer split go too. */
    wchar_t prefix[PLAT_PATH_MAX], p[5][PLAT_PATH_MAX];
    swprintf(prefix, PLAT_PATH_MAX, L"%ls\\sp.bin", dir);
    for (int i = 1; i < 5; i++) swprintf(p[i], PLAT_PATH_MAX, L"%ls.%03d", prefix, i);
    CHECK(write_bytes(src, zip, 4000) && write_bytes(p[3], "old", 3) && write_bytes(p[4], "old", 3));
    CHECK(arc_file_split(src, prefix, 2000, false, NULL, NULL, NULL).error == PLAT_ERR_ALREADY_EXISTS);
    CHECK(size_of(p[3]) == 3 && size_of(p[1]) == UINT64_MAX);
    ArcSplitResult r = arc_file_split(src, prefix, 2000, true, NULL, NULL, NULL);
    CHECK(r.ok && r.parts == 2 && size_of(p[3]) == UINT64_MAX && size_of(p[4]) == UINT64_MAX);

    /* the source has the name of the first part: it stays */
    n = 3000;
    CHECK(write_bytes(p[1], zip, n));
    CHECK(!arc_file_split(p[1], prefix, 1024, true, NULL, NULL, NULL).ok);
    CHECK(size_of(p[1]) == n);
}

static void test_password_vault(void) {
    arc_vault_clear();
    CHECK(arc_vault_count() == 0);
    arc_vault_add(L"alpha");
    arc_vault_add(L"alpha");   /* duplicate ignored */
    arc_vault_add(L"beta-123");
    CHECK(arc_vault_count() == 2);
    wchar_t buf[64];
    CHECK(arc_vault_get(0, buf, 64) && wcscmp(buf, L"alpha") == 0);
    char lbl[64];
    CHECK(arc_vault_label(1, lbl, 64) && strstr(lbl, "8 characters") != NULL && strstr(lbl, "beta") == NULL);
    arc_vault_add(L"x");
    CHECK(arc_vault_label(2, lbl, 64) && strstr(lbl, "(1 character)") != NULL);
    arc_vault_remove(2);
    arc_vault_remove(0);
    CHECK(arc_vault_count() == 1);
    CHECK(arc_vault_get(0, buf, 64) && wcscmp(buf, L"beta-123") == 0);
    arc_vault_clear();
    CHECK(arc_vault_count() == 0);
}

int main(void) {
    wchar_t dir[PLAT_PATH_MAX];
    make_temp_dir(dir, PLAT_PATH_MAX);
    test_crc_and_masks();
    test_formats_and_stems();
    test_zip_comment_and_repair(dir);
    test_split_and_combine(dir);
    test_repair_and_split_keep_files(dir);
    test_password_vault();
    plat_delete_tree_quiet(dir);
    return TEST_EXIT();
}
