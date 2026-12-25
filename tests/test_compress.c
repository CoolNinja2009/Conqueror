/* The compression of a folder (src/plat/win/pack.c) on real files in the folder of the test under %TEMP%. No rights. */
#include "test.h"

#include "plat/plat_care.h"

#ifdef _WIN32
#include <windows.h>
#include <winioctl.h>
#include <wofapi.h>

#include <stdlib.h>
#include <string.h>

static void file(const wchar_t *path, size_t n, unsigned seed) {      /* text that compresses well; seed 0: noise */
    FILE *f = _wfopen(path, L"wb");
    CHECK(f != NULL);
    if (!f) return;
    unsigned x = 12345;
    for (size_t i = 0; i < n; i++) {
        x = x * 1103515245u + 12345u;
        fputc(seed ? (int)("Conqueror keeps your files. "[(i + seed) % 28]) : (int)(x >> 16 & 0xFF), f);
    }
    fclose(f);
}

static char *bytes(const wchar_t *path, size_t n) {
    FILE *f = _wfopen(path, L"rb");
    char *b = calloc(1, n + 1);
    if (f && b) CHECK(fread(b, 1, n + 1, f) == n);
    else CHECK(!"the file can't be read");
    if (f) fclose(f);
    return b;
}

static int algorithm_of(const wchar_t *path) {
    BOOL external = FALSE;
    DWORD provider = 0;
    WOF_FILE_COMPRESSION_INFO_V1 info = { 0 };
    ULONG len = sizeof info;
    return SUCCEEDED(WofIsExternalFile(path, &external, &provider, &info, &len)) && external ? (int)info.Algorithm : -1;
}

static bool packed(const wchar_t *path) {
    BOOL external = FALSE;
    DWORD provider = 0;
    WOF_FILE_COMPRESSION_INFO_V1 info = { 0 };
    ULONG len = sizeof info;
    return SUCCEEDED(WofIsExternalFile(path, &external, &provider, &info, &len)) && external && provider == WOF_PROVIDER_FILE;
}

/* A junction, only to a folder of the test. */
static void junction(const wchar_t *link, const wchar_t *target) {
    wchar_t cmd[MAX_PATH * 3];
    swprintf(cmd, MAX_PATH * 3, L"cmd /c mklink /J \"%ls\" \"%ls\" >nul", link, target);
    CHECK(!_wsystem(cmd));
}

static PlatPackInfo run(const wchar_t *folder, PlatPack how) {
    PlatPackInfo i = { .state = PLAT_PACK_FAILED };
    PlatPackJob *j = plat_pack_start(folder, how, NULL);
    CHECK(j != NULL);
    if (!j) return i;
    for (int k = 0; k < 3000; k++) {
        plat_pack_info(j, &i);
        if (i.state == PLAT_PACK_DONE || i.state == PLAT_PACK_STOPPED || i.state == PLAT_PACK_FAILED) break;
        Sleep(10);
    }
    plat_pack_free(j);
    return i;
}

enum { LEN = 300000 };

TEST(refusals) {
    char why[200];
    wchar_t win[MAX_PATH], sys[MAX_PATH], missing[MAX_PATH];
    GetWindowsDirectoryW(win, MAX_PATH);
    GetSystemDirectoryW(sys, MAX_PATH);
    CHECK(!plat_pack_can(win, why, sizeof why) && strstr(why, "Windows"));
    CHECK(!plat_pack_can(sys, why, sizeof why) && strstr(why, "Windows"));
    CHECK(!plat_pack_can(L"C:\\", why, sizeof why) && strstr(why, "full drive"));
    fx_path(missing, L"not-there");
    CHECK(!plat_pack_can(missing, why, sizeof why) && !plat_pack_start(missing, PLAT_PACK_XPRESS8K, NULL));
    CHECK(!plat_pack_start(win, PLAT_PACK_LZX, NULL));
}

TEST(compress_and_undo) {
    wchar_t top[MAX_PATH], sub[MAX_PATH], a[MAX_PATH], b[MAX_PATH], noise[MAX_PATH], small[MAX_PATH], busy[MAX_PATH], outside[MAX_PATH], other[MAX_PATH], link[MAX_PATH],
        one[MAX_PATH], two[MAX_PATH];
    char why[200];
    fx_dir(L"app"); fx_dir(L"app\\data"); fx_dir(L"outside");
    fx_path(top, L"app"); fx_path(sub, L"app\\data"); fx_path(a, L"app\\a.txt"); fx_path(b, L"app\\data\\b.txt"); fx_path(noise, L"app\\noise.bin");
    fx_path(small, L"app\\small.txt"); fx_path(busy, L"app\\busy.log"); fx_path(outside, L"outside"); fx_path(other, L"outside\\other.txt");
    fx_path(link, L"app\\link"); fx_path(one, L"app\\one.txt"); fx_path(two, L"outside\\two.txt");
    file(a, LEN, 1); file(b, LEN, 7); file(noise, LEN, 0); file(small, 100, 1); file(busy, LEN, 3); file(other, LEN, 5); file(one, LEN, 9);
    CHECK(CreateHardLinkW(two, one, NULL));
    junction(link, outside);
    CHECK(plat_pack_can(top, why, sizeof why) && !why[0]);
    char *was_a = bytes(a, LEN), *was_b = bytes(b, LEN), *was_noise = bytes(noise, LEN);
    HANDLE writer = CreateFileW(busy, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(writer != INVALID_HANDLE_VALUE);

    PlatPackInfo i = run(top, PLAT_PACK_XPRESS8K);
    CHECK(i.state == PLAT_PACK_DONE && !i.error[0]);
    CHECK(i.total == 6 && i.files == 6 && i.in_use == 1 && i.linked == 1);      /* the junction is not followed */
    CHECK(packed(a) && packed(b) && !packed(small) && !packed(busy) && !packed(other) && !packed(one));
    CHECK(algorithm_of(a) == FILE_PROVIDER_COMPRESSION_XPRESS8K);
    CHECK(i.changed >= 2 && i.after < i.before);
    printf("  %llu files changed, %llu -> %llu bytes\n", (unsigned long long)i.changed, (unsigned long long)i.before, (unsigned long long)i.after);
    char *now = bytes(a, LEN);
    CHECK(!memcmp(now, was_a, LEN));
    free(now);
    now = bytes(noise, LEN);
    CHECK(!memcmp(now, was_noise, LEN));
    free(now);
    CloseHandle(writer);

    i = run(top, PLAT_PACK_UNDO);
    CHECK(i.state == PLAT_PACK_DONE && i.changed >= 2 && i.after > i.before);
    CHECK(!packed(a) && !packed(b) && !packed(noise));
    now = bytes(b, LEN);
    CHECK(!memcmp(now, was_b, LEN));
    free(now);

    /* LZX, the slowest and smallest */
    i = run(sub, PLAT_PACK_LZX);
    CHECK(i.state == PLAT_PACK_DONE && i.changed == 1 && algorithm_of(b) == FILE_PROVIDER_COMPRESSION_LZX);
    now = bytes(b, LEN);
    CHECK(!memcmp(now, was_b, LEN));
    free(now);
    free(was_a); free(was_b); free(was_noise);
    RemoveDirectoryW(link);
}

#ifdef CONQUEROR_DEV_TOOLS
TEST(a_file_that_reads_differently) {
    wchar_t top[MAX_PATH], a[MAX_PATH];
    fx_dir(L"fault");
    fx_path(top, L"fault"); fx_path(a, L"fault\\a.txt");
    file(a, LEN, 1);
    char *was = bytes(a, LEN);
    plat_pack_test_fault(L"a.txt");
    PlatPackInfo i = run(top, PLAT_PACK_XPRESS4K);
    plat_pack_test_fault(NULL);
    CHECK(i.state == PLAT_PACK_FAILED && strstr(i.error, "didn't read the same") && strstr(i.error, "expanded it again"));
    CHECK(!packed(a));
    char *now = bytes(a, LEN);
    CHECK(!memcmp(now, was, LEN));
    free(now); free(was);
}
#endif
#endif

static void sleep_test(void) {      /* only the read: the test changes no setting of the user */
    int m = plat_disks_sleep();
    CHECK(m >= -1 && m <= 366 * 24 * 60);
    CHECK(!plat_disks_sleep_set(-1));
    CHECK(!plat_disks_sleep_set(24 * 60 + 1));
}

int main(void) {
#ifdef _WIN32
    fx_begin(L"compress");
    RUN(refusals);
    RUN(sleep_test);
    RUN(compress_and_undo);
#ifdef CONQUEROR_DEV_TOOLS
    RUN(a_file_that_reads_differently);
#endif
    fx_end();
#endif
    return TEST_EXIT();
}
