/* workspace.h: named workspaces (PRODUCT_SPEC "Workspaces, plugins and portable mode"; docs/plans/m14-workspaces.md,
 * section 2). No Bare, no Win32.
 *
 * A workspace is a named layout: the open tabs (the location, sort, view and column widths of each), the active tab,
 * the panes and the tab on the screen in each, and the sidebar and the preview pane. A workspace keeps no Back and Forward
 * history. The UI (ui_workspace.c) makes a WsLayout from the window and opens one.
 *
 * The tables are workspaces and workspace_tabs (migration 15). Each function waits for the database (db_call): call
 * them on the UI thread for a command, not in each frame. Names are compared with no case. */
#ifndef CONQUEROR_WORKSPACE_H
#define CONQUEROR_WORKSPACE_H

#include <stdbool.h>
#include <wchar.h>

#include "panes.h"

#define WS_NAME_MAX 61              /* 60 characters (UTF-8 bytes) and the NUL */
#define WS_MAX_TABS 64
#define WS_COLS 10                  /* column widths kept for each tab (app.h COL_COUNT is not more than this) */
#define WS_MAX 200                  /* workspaces */

typedef enum WsKind { WS_HOME = 0, WS_THISPC = 1, WS_DIR = 2 } WsKind;

typedef struct WsTab {
    WsKind kind;
    wchar_t *path;                  /* WS_DIR: the folder (heap), else NULL */
    int sort;                       /* FsSort */
    bool desc;
    int mode;                       /* ViewMode */
    float col_w[WS_COLS];           /* 0: the width of a new tab */
    int pane;                       /* the number of its pane in the layout */
    bool open;                      /* it is the tab on the screen of its pane */
} WsTab;

typedef struct WsLayout {
    WsTab tabs[WS_MAX_TABS];
    int ntabs, active;              /* active: the tab on the screen of the pane with the focus */
    char panes[PANES_TEXT];         /* the layout (panes_write); "": one pane */
    bool sidebar, preview;
    float sidebar_w, preview_w;     /* 0: the width now */
} WsLayout;

typedef struct WsInfo {
    char name[WS_NAME_MAX];
    int ntabs;
    long long updated_at;           /* ms since 1970, UTC */
} WsInfo;

/* True when the name can be a workspace name: 1 to 60 bytes of UTF-8, no control characters, and not only spaces. */
bool ws_name_ok(const char *name);

/* Saves the layout under the name. It replaces a workspace with the same name (any case), and keeps the case of
 * the new name. False when the name is bad or the database refused it. */
bool ws_save(const char *name, const WsLayout *l);
/* Reads the workspace into *out (free it with ws_layout_free). False when there is no workspace of this name. name_out
 * (can be NULL, WS_NAME_MAX bytes) gets the saved case of the name. */
bool ws_load(const char *name, WsLayout *out, char *name_out);
bool ws_delete(const char *name);
bool ws_exists(const char *name);
/* The workspaces, in name order (no case). Returns the count (up to cap). */
int  ws_list(WsInfo *out, int cap);
void ws_layout_free(WsLayout *l);

#endif
