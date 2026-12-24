/* test_session_end.c: the hold on the end of a Windows session, and the flags of the request (src/plat/win/session_end.c). The call to
 * Windows that ends a session is replaced before anything runs: no check reaches the real one. The messages go to a window of this test
 * with SendMessage, which ends nothing. */
#include "test.h"

#include "../src/plat/win/session_end.c"

static UINT flags_seen;
static int calls;
static BOOL WINAPI false_exit(UINT flags, DWORD reason) { (void)reason; calls++; flags_seen = flags; return TRUE; }

static int woken;
static void woke(void) { woken++; }

TEST(end_requests) {
    CHECK(plat_session_end(PLAT_END_OFF) && calls == 1 && flags_seen == EWX_POWEROFF);
    CHECK(plat_session_end(PLAT_END_RESTART) && flags_seen == EWX_REBOOT);
    CHECK(plat_session_end(PLAT_END_SIGNOUT) && flags_seen == EWX_LOGOFF && calls == 3);
    CHECK(!(flags_seen & (EWX_FORCE | EWX_FORCEIFHUNG)));
}

TEST(hold) {
    HWND w = CreateWindowExW(0, L"STATIC", L"x", WS_OVERLAPPED, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
    PlatEnd how;
    CHECK(w != NULL);
    hold_on(w, "A backup runs first.", woke);
    wchar_t why[256] = L"";
    DWORD n = 256;
    CHECK(ShutdownBlockReasonQuery(w, why, &n) && !wcscmp(why, L"A backup runs first."));
    CHECK(!plat_session_tried(&how));
    CHECK(!SendMessageW(w, WM_QUERYENDSESSION, 0, 0));
    CHECK(woken == 1 && plat_session_tried(&how) && how == PLAT_END_OFF && !plat_session_tried(&how));
    CHECK(!SendMessageW(w, WM_QUERYENDSESSION, 0, (LPARAM)ENDSESSION_LOGOFF) && plat_session_tried(&how) && how == PLAT_END_SIGNOUT);
    /* a critical end and the Restart Manager never wait */
    CHECK(SendMessageW(w, WM_QUERYENDSESSION, 0, (LPARAM)ENDSESSION_CRITICAL));
    CHECK(SendMessageW(w, WM_QUERYENDSESSION, 0, (LPARAM)(ENDSESSION_CRITICAL | ENDSESSION_LOGOFF)));
    CHECK(SendMessageW(w, WM_QUERYENDSESSION, 0, (LPARAM)ENDSESSION_CLOSEAPP));
    CHECK(!plat_session_tried(&how));
    plat_session_hold(NULL, NULL);
    CHECK(SendMessageW(w, WM_QUERYENDSESSION, 0, 0) && !plat_session_tried(&how));
    n = 256;
    CHECK(!ShutdownBlockReasonQuery(w, why, &n));
    /* our own end lets go first */
    hold_on(w, "Again.", woke);
    CHECK(plat_session_end(PLAT_END_OFF) && SendMessageW(w, WM_QUERYENDSESSION, 0, 0));
    DestroyWindow(w);
}

int main(void) {
    exit_windows = false_exit;
    RUN(end_requests);
    RUN(hold);
    return TEST_EXIT();
}
