/* test_toolfind.c: where a program of the user is found (src/toolfind.c), and the output of a program (src/runout.c). */
#include "test.h"

#include <stdlib.h>

#include "plat/plat_base.h"
#include "runout.h"
#include "toolfind.h"

#define NAME L"cq-no-such-tool"
#define EXE NAME PLAT_EXE
#ifdef _WIN32
#define HOME_VARIABLE L"LOCALAPPDATA"
#define HOME_DIR L"local\\Microsoft\\WinGet\\Links"
#define MORE_PATH L";C:\\"
#else
#define HOME_VARIABLE L"HOME"
#define HOME_DIR L"local\\.local\\bin"
#define MORE_PATH L":/"
#endif

static bool finds(const wchar_t *program, const wchar_t *want) {
    wchar_t out[1024] = L"", full[1024], base[1024] = L"";
    if (program) fx_path(base, program);
    bool found = tool_find_in(NAME, L"CQ_TEST_TOOL", program ? base : NULL, out, 1024);
    if (!want) return !found;
    fx_path(full, want);
    if (_wcsicmp(out, full)) printf("    %ls, not %ls\n", out, full);
    return found && !_wcsicmp(out, full);
}

TEST(order) {
    static const wchar_t *const dirs[] = { L"app", L"app\\tools", L"app\\player", L"local", L"local\\Microsoft", L"local\\Microsoft\\WinGet", L"local\\.local", HOME_DIR, L"path", L"own" };
    wchar_t local[1024], path[2200], own[1024];
    for (int i = 0; i < (int)(sizeof dirs / sizeof *dirs); i++) fx_dir(dirs[i]);
    fx_path(local, L"local");
    fx_path(path, L"path");
    fx_path(own, L"own\\" EXE);
    wcscat(path, MORE_PATH);
    SetEnvironmentVariableW(HOME_VARIABLE, local);
    SetEnvironmentVariableW(L"PATH", path);
    CHECK(finds(L"app\\Conqueror.exe", NULL));
    fx_file(L"path\\" EXE, "x");
    CHECK(finds(L"app\\Conqueror.exe", L"path\\" EXE));
    fx_file(HOME_DIR L"\\" EXE, "x");
    CHECK(finds(NULL, HOME_DIR L"\\" EXE));
    fx_file(L"app\\" EXE, "x");
    CHECK(finds(L"app\\Conqueror.exe", L"app\\" EXE));
    CHECK(finds(L"app\\player\\ConquerorPlayer.exe", L"app\\" EXE));
    fx_file(L"app\\tools\\" EXE, "x");
    CHECK(finds(L"app\\Conqueror.exe", L"app\\tools\\" EXE));
    CHECK(finds(L"app\\player\\ConquerorPlayer.exe", L"app\\tools\\" EXE));
    SetEnvironmentVariableW(L"CQ_TEST_TOOL", own);      /* a variable that names no file: no program */
    CHECK(finds(L"app\\Conqueror.exe", NULL));
    fx_file(L"own\\" EXE, "x");
    CHECK(finds(L"app\\Conqueror.exe", L"own\\" EXE));
    SetEnvironmentVariableW(L"CQ_TEST_TOOL", NULL);
    /* a hidden test: the variable only */
    wchar_t out[1024];
    CHECK(tool_find(NAME, L"CQ_TEST_TOOL", out, 1024));
    _putenv("BARE_TEST=x");
    CHECK(!tool_find(NAME, L"CQ_TEST_TOOL", out, 1024));
    _putenv("BARE_TEST=");
}

static bool at_once(void *ctx) { (void)ctx; return true; }

/* This program itself is the child: see main. */
TEST(output) {
    wchar_t exe[1024];
    GetModuleFileNameW(NULL, exe, 1024);
    RunOut out;
    const wchar_t *big[] = { exe, L"--big", L"a \"b\" c\\" }, *slow[] = { exe, L"--slow" }, *none[] = { L"C:\\cq-none\\x.exe" };
    CHECK(run_output(big, 3, 1 << 20, 20000, NULL, NULL, &out) == RUN_ENDED);
    CHECK(out.code == 3 && out.size == 300000 && out.text[0] == 'x' && out.text[299999] == 'x' && !out.text[300000]);
    CHECK(strstr(out.errors, "the end: a \"b\" c\\") != NULL);
    free(out.text);
    CHECK(run_output(big, 3, 1000, 20000, NULL, NULL, &out) == RUN_TOO_LONG);
    free(out.text);
    DWORD t = GetTickCount();
    CHECK(run_output(slow, 2, 1000, 300, NULL, NULL, &out) == RUN_TOO_LONG);
    free(out.text);
    CHECK(run_output(slow, 2, 1000, 20000, at_once, NULL, &out) == RUN_STOPPED);
    free(out.text);
    CHECK(GetTickCount() - t < 5000);
    CHECK(run_output(none, 1, 1000, 20000, NULL, NULL, &out) == RUN_NOT_STARTED);
    free(out.text);
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--slow")) { Sleep(15000); return 0; }
    if (argc > 1 && !strcmp(argv[1], "--big")) {
        for (int i = 0; i < 300000; i++) putchar('x');
        for (int i = 0; i < 300; i++) fprintf(stderr, "a line of an error\n");
        fprintf(stderr, "the end: %s", argv[2]);
        return 3;
    }
    fx_begin(L"toolfind");
    RUN(order);
    RUN(output);
    fx_end();
    return TEST_EXIT();
}
