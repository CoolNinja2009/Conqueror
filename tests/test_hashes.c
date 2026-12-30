/* test_hashes.c: the hashes of data and of files, the cancel, and the check of a pasted hash (hashes.h). */
#include "test.h"
#include "hashes.h"

#include <stdlib.h>

static void wait_job(HashJob *j) {
    for (int i = 0; i < 3000 && hash_job_state(j, NULL, NULL) == HASH_JOB_RUNNING; i++) Sleep(10);
}

TEST(known_values) {
    char h[HASH_KINDS][65];
    CHECK(hashes_of_data("", 0, h));
    CHECK(!strcmp(h[HASH_MD5], "d41d8cd98f00b204e9800998ecf8427e"));
    CHECK(!strcmp(h[HASH_SHA1], "da39a3ee5e6b4b0d3255bfef95601890afd80709"));
    CHECK(!strcmp(h[HASH_SHA256], "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK(hashes_of_data("abc", 3, h));
    CHECK(!strcmp(h[HASH_MD5], "900150983cd24fb0d6963f7d28e17f72"));
    CHECK(!strcmp(h[HASH_SHA1], "a9993e364706816aba3e25717850c26c9cd0d89d"));
    CHECK(!strcmp(h[HASH_SHA256], "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    char *m = malloc(1000000);
    memset(m, 'a', 1000000);
    CHECK(hashes_of_data(m, 1000000, h));
    CHECK(!strcmp(h[HASH_MD5], "7707d6ae4e027c70eea2a935c2296f21"));
    CHECK(!strcmp(h[HASH_SHA1], "34aa973cd4c4daa4f61eeb2bdbad27316534016f"));
    CHECK(!strcmp(h[HASH_SHA256], "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
    free(m);
}

static void write_bytes(const wchar_t *rel, const void *data, DWORD n) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    HANDLE f = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w;
    if (f != INVALID_HANDLE_VALUE) { WriteFile(f, data, n, &w, NULL); CloseHandle(f); }
}

TEST(file_job) {
    /* 3.5 MB: more than one part of the read */
    DWORD n = 3 * 1024 * 1024 + 512 * 1024;
    unsigned char *b = malloc(n);
    for (DWORD i = 0; i < n; i++) b[i] = (unsigned char)(i * 31 + (i >> 9));
    write_bytes(L"data.bin", b, n);
    char want[HASH_KINDS][65];
    CHECK(hashes_of_data(b, n, want));
    free(b);
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"data.bin");
    HashJob *j = hash_job_start(p, NULL);
    CHECK(j != NULL);
    if (!j) return;
    wait_job(j);
    uint64_t done = 0, total = 0;
    CHECK(hash_job_state(j, &done, &total) == HASH_JOB_DONE);
    CHECK(done == n && total == n);
    for (int k = 0; k < HASH_KINDS; k++) CHECK(!strcmp(hash_job_hex(j, k), want[k]));
    hash_job_free(j);

    /* an empty file and a file that does not exist; a non-Latin name */
    write_bytes(L"\x043F\x0443\x0441\x0442\x043E.txt", "", 0);
    fx_path(p, L"\x043F\x0443\x0441\x0442\x043E.txt");
    j = hash_job_start(p, NULL);
    wait_job(j);
    CHECK(hash_job_state(j, NULL, NULL) == HASH_JOB_DONE);
    CHECK(!strcmp(hash_job_hex(j, HASH_SHA256), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    hash_job_free(j);
    fx_path(p, L"missing.bin");
    j = hash_job_start(p, NULL);
    wait_job(j);
    CHECK(hash_job_state(j, NULL, NULL) == HASH_JOB_FAILED);
    CHECK(hash_job_error(j)[0] != 0);
    CHECK(hash_job_hex(j, HASH_MD5)[0] == 0);
    hash_job_free(j);
}

TEST(cancel) {
    DWORD n = 64u * 1024 * 1024;
    unsigned char *b = calloc(1, n);
    write_bytes(L"big.bin", b, n);
    free(b);
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"big.bin");
    HashJob *j = hash_job_start(p, NULL);
    hash_job_cancel(j);
    wait_job(j);
    uint64_t done = 0;
    CHECK(hash_job_state(j, &done, NULL) == HASH_JOB_CANCELLED);
    CHECK(done < n);
    CHECK(hash_job_hex(j, HASH_SHA1)[0] == 0);
    hash_job_free(j);
    /* free while it runs: it stops and the thread ends */
    j = hash_job_start(p, NULL);
    hash_job_free(j);
    CHECK(1);
}

TEST(check) {
    const char *hex[HASH_KINDS] = { "900150983cd24fb0d6963f7d28e17f72", "a9993e364706816aba3e25717850c26c9cd0d89d",
                                    "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" };
    CHECK(hash_check("900150983cd24fb0d6963f7d28e17f72", hex) == HASH_MD5);
    CHECK(hash_check("  A9993E364706816ABA3E25717850C26C9CD0D89D\r\n", hex) == HASH_SHA1);
    CHECK(hash_check("sha256:ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", hex) == HASH_SHA256);
    CHECK(hash_check("SHA-256=ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", hex) == HASH_SHA256);
    CHECK(hash_check("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  abc.iso", hex) == HASH_SHA256);
    CHECK(hash_check("90 01 50 98 3c d2 4f b0 d6 96 3f 7d 28 e1 7f 72", hex) == HASH_MD5);
    CHECK(hash_check("90:01:50:98:3c:d2:4f:b0:d6:96:3f:7d:28:e1:7f:72", hex) == HASH_MD5);
    CHECK(hash_check("900150983cd24fb0d6963f7d28e17f73", hex) == -1);   /* one digit differs */
    CHECK(hash_check("hello", hex) == -2);
    CHECK(hash_check("", hex) == -2);
    CHECK(hash_check("90015098", hex) == -2);                           /* no hash has 8 digits */
    CHECK(hash_check("900150983cd24fb0d6963f7d28e17f72  cafe", hex) == HASH_MD5);   /* a name of hex digits */
    const char *none[HASH_KINDS] = { "", "", "" };
    CHECK(hash_check("900150983cd24fb0d6963f7d28e17f72", none) == -1);
    char out[80];
    CHECK(hash_clean("MD5: 90015098 3cd24fb0", out, (int)sizeof out) == 16 && !strcmp(out, "900150983cd24fb0"));
}

int main(void) {
    fx_begin(L"hashes");
    RUN(known_values);
    RUN(file_job);
    RUN(cancel);
    RUN(check);
    fx_end();
    return TEST_EXIT();
}
