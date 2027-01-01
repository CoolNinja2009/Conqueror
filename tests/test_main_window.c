/* test_main_window.c: how the platform code finds its own window (win_main_window in src/plat/win/win.h). The window of a file dialog
 * belongs to a window of the app that asked. Drag and drop, previews and the icon must find it. All windows are on a desktop that
 * nobody sees. */
#include "test.h"
#include "../src/plat/win/win.h"
#include "../src/plat/plat_dnd.h"

static HDESK desk;
static HANDLE ready;
static HWND app_window;

static HWND window(HWND owner) {
    return CreateWindowExW(0, L"STATIC", L"x", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 300, 200, owner, NULL, NULL, NULL);
}

/* The app that asked for a file: its window is in a thread of its own. */
static DWORD WINAPI app(void *stop) {
    MSG m;
    SetThreadDesktop(desk);
    app_window = window(NULL);
    SetEvent(ready);
    while (MsgWaitForMultipleObjects(1, (HANDLE *)&stop, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1)
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    DestroyWindow(app_window);
    return 0;
}

static DWORD WINAPI dialog(void *unused) {
    static const PlatDropTarget target = { 0 };
    (void)unused;
    SetThreadDesktop(desk);
    OleInitialize(NULL);
    CHECK(app_window != NULL);
    CHECK(!win_main_window() && !plat_dnd_register(&target));   /* no window yet: the next frame asks again */

    HWND main = window(NULL);
    CHECK(win_main_window() == main);
    SetWindowLongPtrW(main, GWLP_HWNDPARENT, (LONG_PTR)app_window);
    CHECK(GetWindow(main, GW_OWNER) == app_window);
    HWND popup = window(main);                                  /* in front of the main window, and never the main window */
    CHECK(win_main_window() == main);
    CHECK(plat_dnd_register(&target));
    CHECK(GetPropW(main, L"OleDropTargetInterface") != NULL && !GetPropW(popup, L"OleDropTargetInterface"));
    RevokeDragDrop(main);
    DestroyWindow(popup);
    DestroyWindow(main);
    OleUninitialize();
    return 0;
}

TEST(a_window_of_another_app_owns_it) {
    HANDLE stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    desk = CreateDesktopW(L"ConquerorTestMainWindow", NULL, NULL, 0, GENERIC_ALL, NULL);
    CHECK(desk != NULL);
    if (!desk) return;
    HANDLE a = CreateThread(NULL, 0, app, stop, 0, NULL);
    WaitForSingleObject(ready, 10000);
    HANDLE d = CreateThread(NULL, 0, dialog, NULL, 0, NULL);
    CHECK(WaitForSingleObject(d, 20000) == WAIT_OBJECT_0);
    SetEvent(stop);
    WaitForSingleObject(a, 10000);
    CloseHandle(d);
    CloseHandle(a);
    CloseDesktop(desk);
}

int main(void) {
    RUN(a_window_of_another_app_owns_it);
    return TEST_EXIT();
}
