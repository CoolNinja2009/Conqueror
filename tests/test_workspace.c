/* Workspaces: names, save and load across a restart, replace with another case, the second pane, a long path,
 * delete and the list. state.db is under %TEMP%. */
#include "test.h"
#include "db.h"
#include "workspace.h"

#include <stdlib.h>

static void restart(void) {
    db_close();
    db_open();
}

static void set_tab(WsTab *t, WsKind kind, const wchar_t *path, int sort, int mode) {
    memset(t, 0, sizeof *t);
    t->kind = kind;
    t->path = path ? _wcsdup(path) : NULL;
    t->sort = sort;
    t->mode = mode;
    for (int i = 0; i < WS_COLS; i++) t->col_w[i] = 100.0f + (float)i;
}

TEST(names) {
    CHECK(ws_name_ok("Work"));
    CHECK(ws_name_ok("Photos 2026"));
    CHECK(!ws_name_ok(""));
    CHECK(!ws_name_ok("   "));
    CHECK(!ws_name_ok("tab\there"));
    CHECK(!ws_name_ok(NULL));
    char long_name[80];
    memset(long_name, 'a', sizeof long_name);
    long_name[60] = 0;
    CHECK(ws_name_ok(long_name));
    long_name[60] = 'a';
    long_name[61] = 0;
    CHECK(!ws_name_ok(long_name));
}

TEST(save_and_load) {
    WsLayout l;
    memset(&l, 0, sizeof l);
    set_tab(&l.tabs[0], WS_HOME, NULL, 0, 0);
    set_tab(&l.tabs[1], WS_DIR, L"C:\\Data\\Projects", 2, 1);
    l.tabs[1].desc = true;
    set_tab(&l.tabs[2], WS_THISPC, NULL, 0, 2);
    set_tab(&l.tabs[3], WS_DIR, L"D:\\Media", 1, 0);
    l.ntabs = 4;
    l.active = 3;
    strcpy(l.panes, "r400(0,d500(2,1))");
    l.tabs[1].open = true;
    l.tabs[2].pane = 2;
    l.tabs[2].open = true;
    l.tabs[3].pane = 1;
    l.tabs[3].open = true;
    l.sidebar = true;
    l.preview = true;
    l.sidebar_w = 260;
    l.preview_w = 380;
    CHECK(ws_save("Work", &l));
    ws_layout_free(&l);

    restart();
    WsLayout r;
    char name[WS_NAME_MAX];
    CHECK(ws_load("work", &r, name));   /* any case */
    CHECK(!strcmp(name, "Work"));
    CHECK(r.ntabs == 4);
    CHECK(r.active == 3);
    CHECK(r.tabs[0].kind == WS_HOME && !r.tabs[0].path);
    CHECK(r.tabs[1].kind == WS_DIR && r.tabs[1].path && !wcscmp(r.tabs[1].path, L"C:\\Data\\Projects"));
    CHECK(r.tabs[1].sort == 2 && r.tabs[1].desc && r.tabs[1].mode == 1);
    CHECK(r.tabs[1].col_w[0] == 100.0f && r.tabs[1].col_w[7] == 107.0f);
    CHECK(r.tabs[2].kind == WS_THISPC && r.tabs[2].mode == 2);
    CHECK(!strcmp(r.panes, "r400(0,d500(2,1))"));
    CHECK(r.tabs[3].kind == WS_DIR && r.tabs[3].path && !wcscmp(r.tabs[3].path, L"D:\\Media"));
    CHECK(r.tabs[0].pane == 0 && !r.tabs[0].open && r.tabs[1].pane == 0 && r.tabs[1].open);
    CHECK(r.tabs[2].pane == 2 && r.tabs[2].open && r.tabs[3].pane == 1 && r.tabs[3].open);
    CHECK(r.sidebar && r.preview);
    CHECK(r.sidebar_w == 260.0f && r.preview_w == 380.0f);
    ws_layout_free(&r);
    CHECK(!ws_load("Nothing", &r, NULL));
}

TEST(replace_and_case) {
    WsLayout l;
    memset(&l, 0, sizeof l);
    set_tab(&l.tabs[0], WS_DIR, L"C:\\Other", 0, 0);
    l.ntabs = 1;
    CHECK(ws_save("WORK", &l));   /* replaces "Work", and takes the new case */
    ws_layout_free(&l);
    WsLayout r;
    char name[WS_NAME_MAX];
    CHECK(ws_load("Work", &r, name));
    CHECK(!strcmp(name, "WORK"));
    CHECK(r.ntabs == 1 && !r.panes[0] && r.tabs[0].pane == 0);
    CHECK(r.tabs[0].path && !wcscmp(r.tabs[0].path, L"C:\\Other"));
    ws_layout_free(&r);
    WsInfo list[8];
    CHECK(ws_list(list, 8) == 1);
}

static bool old_rows(sqlite3 *db, void *ctx) {
    (void)ctx;
    return sqlite3_exec(db, "INSERT INTO workspaces (name, active, split, pane, created_at, updated_at) VALUES ('old', 1, 1, 1, 1, 1), ('old left', 1, 1, 0, 1, 1);"
                            "INSERT INTO workspace_tabs (workspace, position, kind, path) VALUES ('old', -1, 'dir', 'D:\\Media'), ('old', 0, 'home', NULL),"
                            " ('old', 1, 'dir', 'C:\\Data'), ('old left', -1, 'thispc', NULL), ('old left', 0, 'home', NULL), ('old left', 1, 'home', NULL);",
                        NULL, NULL, NULL) == SQLITE_OK;
}

/* Versions to 1.1.1 kept one second pane, as the tab at position -1. */
TEST(workspace_of_an_older_version) {
    CHECK(db_call(old_rows, NULL));
    WsLayout r;
    CHECK(ws_load("old", &r, NULL));
    CHECK(!strcmp(r.panes, "r500(0,1)"));
    CHECK(r.ntabs == 3 && r.active == 2);           /* the second pane had the focus */
    CHECK(r.tabs[2].pane == 1 && r.tabs[2].open && r.tabs[2].path && !wcscmp(r.tabs[2].path, L"D:\\Media"));
    CHECK(r.tabs[1].pane == 0 && r.tabs[1].open && !r.tabs[0].open);
    ws_layout_free(&r);
    CHECK(ws_load("old left", &r, NULL));
    CHECK(r.ntabs == 3 && r.active == 1 && r.tabs[1].open && r.tabs[2].pane == 1 && r.tabs[2].kind == WS_THISPC);
    ws_layout_free(&r);
    CHECK(ws_delete("old") && ws_delete("old left"));
}

TEST(long_path_and_unicode) {
    wchar_t path[1200] = L"C:\\";
    for (int i = 0; i < 80; i++) wcscat(path, L"folder-name\\");
    wcscat(path, L"\x00E9t\x00E9 \x4E2D\x6587");
    WsLayout l;
    memset(&l, 0, sizeof l);
    set_tab(&l.tabs[0], WS_DIR, path, 0, 0);
    l.ntabs = 1;
    CHECK(ws_save("Caf\xC3\xA9", &l));
    ws_layout_free(&l);
    WsLayout r;
    CHECK(ws_load("Caf\xC3\xA9", &r, NULL));
    CHECK(r.ntabs == 1 && r.tabs[0].path && !wcscmp(r.tabs[0].path, path));
    ws_layout_free(&r);
}

TEST(list_and_delete) {
    WsLayout l;
    memset(&l, 0, sizeof l);
    set_tab(&l.tabs[0], WS_HOME, NULL, 0, 0);
    set_tab(&l.tabs[1], WS_HOME, NULL, 0, 0);
    l.ntabs = 2;
    CHECK(ws_save("alpha", &l));
    ws_layout_free(&l);
    WsInfo list[8];
    int n = ws_list(list, 8);
    CHECK(n == 3);
    CHECK(n == 3 && !strcmp(list[0].name, "alpha") && list[0].ntabs == 2);
    CHECK(n == 3 && !strcmp(list[1].name, "Caf\xC3\xA9"));
    CHECK(n == 3 && !strcmp(list[2].name, "WORK") && list[2].ntabs == 1);
    CHECK(ws_exists("ALPHA"));
    CHECK(ws_delete("Alpha"));
    CHECK(!ws_exists("alpha"));
    CHECK(!ws_delete("alpha"));   /* not there */
    restart();
    CHECK(ws_list(list, 8) == 2);
}

TEST(many_tabs) {
    WsLayout l;
    memset(&l, 0, sizeof l);
    for (int i = 0; i < WS_MAX_TABS; i++) {
        wchar_t p[32];
        _snwprintf(p, 32, L"C:\\T%d", i);
        set_tab(&l.tabs[i], WS_DIR, p, 0, 0);
    }
    l.ntabs = WS_MAX_TABS;
    l.active = WS_MAX_TABS - 1;
    CHECK(ws_save("Big", &l));
    ws_layout_free(&l);
    WsLayout r;
    CHECK(ws_load("Big", &r, NULL));
    CHECK(r.ntabs == WS_MAX_TABS && r.active == WS_MAX_TABS - 1);
    CHECK(r.tabs[63].path && !wcscmp(r.tabs[63].path, L"C:\\T63"));
    ws_layout_free(&r);
}

int main(void) {
    fx_begin(L"workspace");
    fx_dir(L"state");
    wchar_t dir[MAX_PATH * 2];
    fx_path(dir, L"state");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
    CHECK(db_open() == DB_OK);
    RUN(names);
    RUN(save_and_load);
    RUN(replace_and_case);
    RUN(workspace_of_an_older_version);
    RUN(long_path_and_unicode);
    RUN(list_and_delete);
    RUN(many_tabs);
    db_close();
    fx_end();
    return TEST_EXIT();
}
