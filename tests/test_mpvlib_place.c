/* Where libmpv is: the folder mpv of the program first, then the folder of the program (the layout of 1.0.6 and older). */
#include "test.h"
#include "play/mpvlib.h"
#include "util.h"

#ifdef _WIN32
#define LIB L"libmpv-2.dll"
#else
#define LIB L"libmpv.so.2"
#endif

TEST(the_folder_mpv_is_first) {
    wchar_t app[MAX_PATH * 2], in[MAX_PATH * 2], beside[MAX_PATH * 2], out[MAX_PATH * 2];
    fx_dir(L"app");
    fx_dir(L"app\\mpv");
    fx_path(app, L"app");
    fx_path(in, L"app\\mpv\\" LIB);
    fx_path(beside, L"app\\" LIB);
    CHECK(!mpvlib_find(app, out, countof(out)));
    fx_file(L"app\\" LIB, "1");
    CHECK(mpvlib_find(app, out, countof(out)));
    CHECK_WSTR(out, beside);
    fx_file(L"app\\mpv\\" LIB, "1");
    CHECK(mpvlib_find(app, out, countof(out)));
    CHECK_WSTR(out, in);
    CHECK(!mpvlib_find(app, out, 8));      /* no place for the path */
}

TEST(a_folder_with_the_name_is_not_the_library) {
    wchar_t app[MAX_PATH * 2], out[MAX_PATH * 2];
    fx_dir(L"other");
    fx_dir(L"other\\" LIB);
    fx_path(app, L"other");
    CHECK(!mpvlib_find(app, out, countof(out)));
}

int main(void) {
    SetConsoleOutputCP(CP_UTF8);
    fx_begin(L"mpvlib_place");
    RUN(the_folder_mpv_is_first);
    RUN(a_folder_with_the_name_is_not_the_library);
    fx_end();
    return TEST_EXIT();
}
