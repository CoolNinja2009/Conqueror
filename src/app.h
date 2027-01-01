/* app.h: Conqueror's state, shared by the UI files.
 *
 * Everything the UI shows is drawn each frame from this state (Bare is
 * immediate mode). Folder contents come from fs.c listings, read through a
 * per-tab view (filter applied) that is rebuilt only when the listing or the
 * filter changes. */
#ifndef SPLORER_APP_H
#define SPLORER_APP_H

#include "theme.h"
#include "plat/plat.h"
#include "words.h"

#include "bare.h"

/* Text goes through ui_text_font (look.c): the UI font is Bare's built-in Inter, which has Latin only, so a string
 * with characters it lacks (Cyrillic, Greek, CJK, Arabic...) is drawn in a Windows font that has them. Every
 * bare_text and bare_input in the app passes through here. */
BareFont ui_text_font(BareFont font, const char *text);
static inline BareState ui_text_(const char *text, BareTextStyle *s, const char *file, int line) {
    s->font = ui_text_font(s->font, text);
    return bare_text_(text, s, file, line);
}
/* A text field shows its focus with its own border, in the accent colour, and has no focus ring (look.c). */
BareState ui_input_(char *buf, int cap, BareInput *in, const char *file, int line);
#undef bare_text
#define bare_text(str, ...) ui_text_((str), &(BareTextStyle){ __VA_ARGS__ }, __FILE__, __LINE__)
#undef bare_input
#define bare_input(buf, cap, ...) ui_input_((buf), (int)(cap), &(BareInput){ __VA_ARGS__ }, __FILE__, __LINE__)

#include "addr.h"
#include "cols.h"
#include "fs.h"
#include "media.h"
#include "photo.h"
#include "player.h"
#include "util.h"
#include "watch.h"
#include "ops.h"
#include "panes.h"

#define MAX_TABS 24
#define MAX_CLOSED 16
#define NAME_MAX_U8 1024

/* ---- looks (look.c) --------------------------------------------------------------- */

typedef enum Appearance { APPEAR_LIQUID = 0, APPEAR_NORMAL, APPEAR_NEXUS } Appearance;   /* the order of ThemeBase */

typedef struct Look {
    bool liquid, dark;              /* liquid: the layout of Liquid (panels), also for Nexus; else the one of Explorer */
    int part[TP_COUNT];             /* the form of each part of the window (theme.h), from the theme */
    BareColor search_glow, sel_glow;
    BareColor gradient[4];          /* TP_BACKDROP gradient: the four corners */
    BareColor text, muted, faint, accent, on_accent;
    BareColor window;               /* Normal: the window; Liquid: the fallback behind the glass */
    BareColor chrome;               /* Normal: tab strip */
    BareColor bar;                  /* Normal: toolbar and active tab */
    BareColor panel;                /* Normal: content; Liquid: a faint fill on the glass */
    BareColor side;                 /* Normal: sidebar */
    BareColor field;                /* address and search boxes */
    BareColor field_border;
    BareColor hairline;
    BareColor hover, press;
    BareColor sel, sel_hover, sel_border;
    BareColor danger;
    BareShadow text_shadow;         /* Liquid: keeps text legible over any wallpaper */
    BareShadow float_shadow;        /* floating panels and menus */
    BareGlass glass_window;         /* Liquid: the whole window, under the panels */
    BareGlass glass_panel;          /* sidebar, file area, preview */
    BareGlass glass_bar;            /* tool bar, tabs */
    BareGlass glass_knob;           /* sliding indicators */
    BareGlass glass_menu;
    BareGlass glass_side;           /* the sidebar: a slab over the window */
    BareGlass glass_dock;           /* the dock: the rows below it show through */
    BareGlass glass_strip;          /* the header, over rows that scroll under it: frost that dissolves downward */
    bool glassy;                    /* Liquid itself, not a theme with flat panels (Nexus): content has no frame */
    bool compact;                   /* TP_DENSITY: small controls */
    bool sheet;                     /* TP_SURFACES: all of the window is one plain sheet, and menus have a line around them */
    bool lines;                     /* TP_FILE_ICONS: line icons in place of the pictures of folders, files and drives */
    bool size_lines;                /* TP_SIZE_LINES: a line under each name shows its size next to the largest item */
    float corner_limit;             /* no corner is rounder than this, or below 0: no limit */
    BareColor edge;                 /* the border of a glass surface. Clear in dark Liquid: the glass draws its own edge */
    BareColor panel_edge;           /* the border of a content panel */
    BareShadow panel_shadow;
    float gap;                      /* around and between the panels */
    float ctl, btn;                 /* the height of a capsule or a field, and of a button in it */
    float radius;                   /* panels */
    float row_h, side_row_h;
    float font, caption, title;       /* text sizes */
    BareAnim fast, ui, panel_anim, slide;
    /* the visual system (Liquid): glass is kept for navigation, the dock, menus and the window; content
     * surfaces are flat tints with a hairline, and the accent rail marks where you are and what's selected */
    BareColor card, card_hover, card_border;   /* flat content surfaces (Home cards, widgets) */
    BareColor accent_soft;          /* the accent as a quiet tint (selection fill, chips) */
    BareColor rail;                 /* the accent rail */
    BareColor track;                /* empty part of meters */
    float r_card, r_control, r_chip;    /* corner radii by role (panels use radius) */
    BareColor warn;                 /* amber: getting full, needs a look */
    BareColor good;                 /* green: done, healthy */
    BareColor hue[6];               /* the places' own colours: Desktop, Downloads, Documents, Pictures, Music, Videos */
} Look;

extern Look L;
/* The liquid in a piece of glass: the level, and the waves that go on after a change of it. */
typedef struct UiVessel { float level, target, slosh, slosh_v, ripple, ripple_v; float rgb[3]; double at; bool set; } UiVessel;
/* Fills *g to a level from 0 (empty) to 1. push: the liquid gets a push although the level is the same.
 * force: the size of the waves, 1 for a tall panel and less for a thin bar. */
void ui_vessel(UiVessel *v, BareGlass *g, float level, BareColor colour, float force, bool push);
bool ui_xfer_fraction(float *done);     /* true while a copy or a move runs; *done: 0 to 1 */
extern float ui_list_top;          /* the height of the header that lies over the rows of the folder (ui_main), or 0 */
typedef struct Tab Tab;
void ui_folder_bars(Tab *t); /* the bars of the folder in that header: the filter and the columns (ui_files.c) */
void ui_more_menu(BareRect at);     /* the More menu, at a button */
float ui_pivot(float at, float from, float size);   /* .pivot: where `at` is in a box from `from`, 0 to 1 */
void look_choose(Appearance style);
/* The look of an appearance with a theme over it (NULL: none). It changes nothing: the theme cards draw with it. */
Look look_build(Appearance style, const Theme *theme);
/* The theme over the appearance (ui_theme.c), or NULL. look_set_theme copies it; the look changes before the next frame. */
const Theme *look_theme(void);
void look_set_theme(const Theme *theme);
int look_part(ThemePartId id);      /* also before the first look_update */
bool look_draws_on_processor(void); /* TP_DRAWING */
uint32_t ui_line_icon(const FsEntry *e);    /* the line icon of an item, by its extension (ui_files.c) */
void look_apply_pending(void);
void look_update(void);             /* from app.appear, app.dark, accent, motion and contrast settings */
/* The ring around the focused element. RING_BOX: it covers the border of the element, so only one line shows. RING_FIELD: a text
 * field, which shows the focus with its own border (ui_input_). RING_FILLED: a button in the accent colour, with a gap. */
enum { RING_BOX, RING_FIELD, RING_FILLED };
void look_focus_ring(int kind);

#include "command_icons.h"

/* An icon glyph as a text element. */
BareState ui_icon(uint32_t cp, float size, BareColor color);
/* A round (Liquid) or square (Normal) icon button; tip is its name for screen readers. */
BareState ui_icon_button(BareId id, uint32_t cp, bool enabled, const char *tip);
/* ... with help: a longer description for screen readers (why it is disabled, say). */
BareState ui_icon_button_help(BareId id, uint32_t cp, bool enabled, const char *tip, const char *help);
/* A button with an icon and a label (command bar, empty states). */
BareState ui_button(BareId id, uint32_t cp, const char *label, bool enabled, bool primary);
/* The same button with another name for screen readers: rows that each have a "Clear" button name it "Clear
 * <the row>", so the buttons can be told apart. */
BareState ui_button_named(BareId id, uint32_t cp, const char *label, const char *name, bool enabled, bool primary);
BareTextStyle ui_text(float size, BareColor color);
BareColor ui_fill_color(float used);    /* a meter's colour: the accent, amber past 85%, red past 90% */
BareColor ui_place_hue(uint32_t glyph); /* a known folder's colour, by its glyph */    /* the UI font with the look's shadow */

/* ---- shell (shell.c) ---------------------------------------------------------------- */

typedef struct ShellType {
    BareImage icon;                 /* 48 px class (SHIL_EXTRALARGE) */
    BareImage big;                  /* 256 px (SHIL_JUMBO), made on demand */
    char name[80];                  /* "Text Document" */
} ShellType;

void        shell_init(void);
void        shell_quit(void);
/* By folder / extension, cached. Never touches the file. */
void        shell_types_warm(void);      /* asks for the common file types now, on the worker: for a process that waits (plat_spare.h) */
ShellType  *shell_type(const FsEntry *e);
const char *shell_type_name(const FsEntry *e);   /* the text for the Type column */
ShellType  *shell_folder_type(void);
BareImage   shell_big_icon(const FsEntry *e);
BareImage   shell_path_icon(const wchar_t *path, bool big);   /* special folders and drives, cached */
void        shell_path_icon_prefetch(const wchar_t *path);   /* the slow shell lookup now, before the window */

typedef struct Place {
    wchar_t path[PLAT_PATH_MAX];   /* where Windows (and Explorer) has the folder now */
    wchar_t def[PLAT_PATH_MAX];    /* its default place (C:\Users\<name>\Music), "" if unknown */
    const char *key;               /* "music": what a pinned known folder is stored as, so it follows a move */
    char name[128];
    uint32_t glyph;
} Place;
int shell_places(Place *out, int max);   /* Desktop, Downloads, Documents, Pictures, Music, Videos */

/* A folder pinned to the sidebar. Until the user changes the list, it is the known folders. */
#define MAX_PINS 32
typedef struct Pin {
    wchar_t *path;                  /* heap; normalised */
    char name[128];
    uint32_t glyph;
    int place;                      /* the known folder (app.places) it is, which it follows when moved; -1 */
    const char *like;               /* key of the known folder whose icon it shows ("music"), or NULL */
} Pin;
void pins_load(void);               /* after db_open and shell_places */
void pins_follow_places(void);      /* every frame: known folders moved in Windows move here too (checks every 3 s) */
void pins_free(void);
int  pins_find(const wchar_t *path);   /* -1 when not pinned */
bool pins_add(const wchar_t *path);
bool pins_replace(int i, const wchar_t *path);   /* a different folder in the place of pin i */
void pins_remove(int i);
void pins_move(int i, int delta);   /* -1 up, +1 down */
int  pins_insert(const wchar_t *path, int at);   /* pin (or move a pin) before place at; returns the place after it */

/* The session (session.c): the open and closed tabs, kept as they change and restored at start. */
bool app_fast_start(void);          /* a process waits for the next start (plat_spare.h). Never in portable mode */
void app_fast_start_set(bool on);
bool app_fast_gpu(void);            /* the fast graphics card of a PC with two draws the window (the default). From the next start */
bool app_fast_gpu_set(bool on);     /* false: the choice could not be saved */
int  session_load(void);            /* restores open tabs if app.restore_session, and the closed list; returns tabs opened */
void session_save(bool now);        /* every frame: writes when tabs changed (at most every 2 s, or now) */
void session_clear_closed(void);    /* removes the saved closed list, also when this window did not load the session */
int  session_saved_closed(void);    /* the saved closed tabs that this window did not load (0 when it loaded them) */

/* Saved settings (main.c)
: read once at start, written when they change. */
void settings_load(void);
void settings_save(void);           /* every frame: writes only what changed */

typedef struct Drive {
    wchar_t root[PLAT_PATH_MAX];    /* "C:\", or the folder of a mounted disk on Linux */
    char label[128];                /* "Local Disk (C:)" */
    uint64_t total, free;
    PlatDriveType type;             /* PLAT_DRIVE_FIXED ... */
    bool ready;
} Drive;
#define DRIVES_MAX 26
int  shell_drives(Drive *out, int max);  /* the latest from the background refresh */
int  shell_drive_of(const Drive *d, int n, const wchar_t *path);   /* the drive that holds path, -1 when none does */
bool shell_is_drive(const wchar_t *path);   /* the root of a drive, or the folder of a mounted disk on Linux */
const char *shell_drive_tag(const Drive *d, char *out, int cap);   /* a short name: "C:", or the label on Linux */
void shell_refresh_drives(void);         /* asks the worker for fresh numbers */
BareImage shell_drive_icon(const wchar_t *root, bool big);   /* once the worker has read the drive */

const char *shell_error_text(uint32_t error);   /* "The disk is full"; the text stays until the next call (UI thread) */

typedef struct Recent {
    wchar_t lnk[PLAT_PATH_MAX];          /* the shortcut in the Recent folder (Windows) */
    wchar_t target[PLAT_PATH_MAX];
    char name[256];                 /* the target's name */
    char folder[PLAT_PATH_MAX * 3];      /* ... and its folder */
    uint64_t mtime;                 /* when it was last opened (FILETIME) */
} Recent;
int shell_recent(Recent *out, int max);   /* newest first, files only; -1: a worker still reads the first list */

/* The app icons. Graphite is the icon of the program file; the App icon setting can put another on the window. */
enum { APP_ICON_GRAPHITE, APP_ICON_AMBER, APP_ICON_TEAL, APP_ICON_COUNT };
BareImage shell_brand(void);           /* app.app_icon's brand image, embedded (0 if the build has none) */
void shell_app_icon_set(int icon);     /* sets app.app_icon (APP_ICON_*) and puts that icon on the window */
bool shell_dark_mode(void);
BareColor shell_accent(void);
bool shell_reduced_motion(void);
enum { MOTION_SYSTEM, MOTION_FULL, MOTION_REDUCED };
bool app_reduced_motion(void);       /* what app.motion says now: Windows' setting, or the user's choice */
bool shell_high_contrast(void);
const BareContrast *shell_contrast(void);   /* the colours from the last shell_high_contrast call */
void shell_copy_paths(const wchar_t *const *paths, int count);   /* Unicode text, one per line */

/* The shell's own context menu, at the mouse (shell_menu.c). paths: items, all in one folder; none: the empty
 * space of folder. Blocks while the menu is open. Rename comes back for the app to do. */
typedef enum ShellMenuResult { SHELL_MENU_NONE = 0, SHELL_MENU_RAN, SHELL_MENU_RENAME, SHELL_MENU_FAILED } ShellMenuResult;
ShellMenuResult shell_menu_show(const wchar_t *folder, const wchar_t *const *paths, int count);
bool shell_verb(const char *verb, const wchar_t *folder, const wchar_t *const *paths, int count);   /* "properties", "openas" */
bool shell_properties(const wchar_t *path);
bool shell_share(const wchar_t *const *paths, int count);   /* the share sheet; false if the items' menu lacks it */
bool shell_pick_folder(const wchar_t *initial, wchar_t *path, int cap);
int shell_pick_files(const wchar_t *initial, const wchar_t *title, wchar_t ***out);   /* several files; 0: none */
void ui_open_code(const wchar_t *const *paths, int n);
void ui_locate_code(void);
void ui_locate_mpv(void);
bool shell_can_share(void);                                  /* this Windows has the share sheet */

/* ---- tabs (tabs.c) ------------------------------------------------------------------ */

typedef enum LocKind { LOC_HOME = 0, LOC_THISPC, LOC_DIR } LocKind;
typedef enum ViewMode { VIEW_DETAILS = 0, VIEW_TILES, VIEW_LIST, VIEW_CONTENT, VIEW_TREE } ViewMode;   /* append-only for saved_views/session */
enum { ICONS_MEDIUM = 0, ICONS_LARGE, ICONS_EXTRA_LARGE };   /* app.icon_size: the pictures of Thumbnails */
/* Group by, as in Explorer: the list shows a heading over each group (tabs.c sorts the groups). */
typedef enum GroupBy { GROUP_NONE = 0, GROUP_NAME, GROUP_TYPE, GROUP_DATE, GROUP_SIZE, GROUP_RATING, GROUP_TAKEN } GroupBy;

typedef struct Visit {
    LocKind kind;
    wchar_t *path;                  /* LOC_DIR only */
    char focus[NAME_MAX_U8];        /* the item that had focus when we left */
    float scroll;
    char search[256];               /* the search box's text when we left ("" none): Back runs it again */
    bool content;                   /* ... searching inside files */
    FsSort search_sort;             /* ... with the results in this order */
    bool search_desc;
    bool continue_watching, last_watched;
} Visit;

typedef struct Sel { uint64_t *keys; int cap, count; } Sel;

typedef struct Tab {
    uint32_t uid;
    int pane;                       /* the pane it is in (App.panes) */
    Visit hist[64];
    int hist_count, pos;

    LocKind kind;
    wchar_t *path;                  /* LOC_DIR: the folder */
    bool arc;                       /* path is an archive, or a folder in one (arcview.h) */
    uint64_t arc_gen;               /* the archive view's gen the listing was made from */
    bool remote;                    /* path is a remote folder: "sftp://host/a" (rpath.h, remoteview.h) */
    bool remote_home;               /* go to the location's home folder when it connects */
    uint64_t remote_gen;            /* remoteview_touch when the listing was made */
    char path_u8[ADDR_MAX * 3];
    char title[NAME_MAX_U8];
    uint32_t nav;                   /* bumps on every navigation: keys the list's scroll box */

    FsListing *list, *next;         /* next: a refresh loading in the background */
    FsSnap snap;
    FsWatch *watch;
    bool asleep;                    /* restored and not on the screen since: it did not read its folder (tab_wake) */
    uint64_t changed_at;            /* a change was reported (debounce) */
    uint64_t changed_first;         /* the first change that no refresh has read yet: the longest wait starts here */
    uint64_t opened_at;

    char filter[256];               /* the search box: filters at once, then searches the subfolders */
    int *view;                      /* positions in snap order that pass the filter (NULL: all) */
    int view_count, view_cap;
    uint64_t view_version;
    uint64_t view_watch_revision;
    uint64_t view_photo_revision, view_photo_at;   /* the photo facts (photo.c) of the last order, group or filter */
    uint64_t view_sizes_revision, view_sizes_at;   /* sort by Size: folder totals (sizes.c) of the last order */
    char view_filter[256];
    bool continue_watching, last_watched;
    /* The folder filter (ui_tags.c): a bar above the list. It filters what the tab shows, in place, with the
     * terms of search (tag:, ext:, ...). It does not search the subfolders. */
    char qf[256];
    char view_qf[256];
    void *qf_query;                 /* qf parsed (struct Query), NULL when empty or wrong */
    char qf_err[160];               /* why qf could not be parsed */
    bool qf_open;                   /* the bar shows */
    uint64_t view_tags_revision;

    /* Search: the box's text runs, once typing pauses, as a search of this folder and everything below
     * it. Its results replace the filtered folder as soon as they arrive. */
    FsListing *shown;               /* what the view reads this frame: list, search or search_prev */
    FsListing *search;              /* the search for search_q */
    FsListing *search_prev;         /* the one before it, kept on screen until search has results */
    char search_q[256];             /* the query search runs ("" none) */
    char search_err[200];           /* search_q couldn't be parsed: why */
    char typed[256];                /* filter as last seen, to wait for typing to pause */
    uint64_t typed_at;
    FsSort search_sort;             /* relevance until a column is clicked */
    bool search_desc;
    FsSearchProgress progress;
    bool content;                   /* the box searches inside files (ripgrep) instead of names */
    bool search_content;            /* the mode search_q ran in */
    bool content_cloud;             /* the user agreed to read online-only files for cloud_q (downloads them) */
    char cloud_q[256];

    FsSort sort;
    bool desc;
    ViewMode mode;
    float col_w[COL_COUNT];
    int view_from;                  /* the saved view in use: VIEW_FROM_* */
    int view_fit;                   /* no saved view: the view that fits the content (VIEW_FIT_*, or a ViewFit) */
    GroupBy group;                  /* Group by */
    GroupBy view_group;             /* the group of the last view */
    int *group_start;               /* the view position where each group starts (group_count of them) */
    int group_count, group_cap;

    Sel sel;
    uint64_t focus;                 /* focused item's id (0 = none) */
    int anchor;                     /* range selection start (view position) */
    uint64_t sel_bytes;
    int sel_files, sel_dirs;
    bool sel_dirty;

    char pending_focus[NAME_MAX_U8];/* select this name once it's listed (Up, Back) */
    char soon[NAME_MAX_U8];         /* select this name when a refresh brings it (a new or renamed item) */
    uint64_t soon_at;
    float pending_scroll;           /* restore this once complete (< 0: none) */
    bool reveal;                    /* scroll the focus into view next frame */
    float scroll_y, view_h, view_w; /* the list box, last frame */
    int tile_cols;
    bool tree_bypass;               /* Show in folder revealed an item without wiping saved VIEW_TREE */
} Tab;

/* A tab as it can be kept: its history and how it was showing. Closed tabs and the saved session use it. */
/* Saved folder views (views.c): sort, view mode and column widths for one folder, a folder and everything below
 * it, or all folders. Entering a folder applies the nearest: its own, then the closest subtree, then all
 * folders. With none saved, Details. A layout change saves the folder's own view at once (as in Explorer). */
enum { VIEW_FROM_NONE = 0, VIEW_FROM_FOLDER, VIEW_FROM_SUBTREE, VIEW_FROM_ALL };
/* Views that match the content (viewrule.h, the setting `views.content`). The decision comes once for each visit. */
enum { VIEW_FIT_WAIT = -1 };        /* the list shows nothing until the content is known */
bool views_content_on(void);
void views_content_set(bool on);
void views_content_start(Tab *t);   /* a folder opened, after views_apply */
void views_content_update(Tab *t);  /* t->snap is new: decides when enough items are there */
void views_content_look(Tab *t);    /* the look changed: its start view, or the one that fits */
void views_load(void);
void views_free(void);
void views_apply(Tab *t);           /* on entering a folder (tabs.c) */
void views_set_mode(Tab *t, ViewMode mode);   /* a layout change of the user: kept for t's folder */
void views_set_group(Tab *t, GroupBy g);   /* Group by of the user: kept for t's folder */
void views_changed(Tab *t);         /* sort or column widths changed: updates the folder's own view, if any */
void views_save(Tab *t, int scope); /* VIEW_FROM_FOLDER, _SUBTREE or _ALL, from what t shows now */
bool views_has_own(const Tab *t);   /* a view saved at t's folder itself (this folder, or this folder and below) */
void views_forget(Tab *t);          /* drops those, and t takes what it inherits */
const char *views_source(const Tab *t, char *buf, int cap);   /* "Saved for this folder", ... ("" none) */

/* What was used lately (history.c): folders opened, searches run, commands run from the address bar. Newest
 * first, at most 100 each, kept between runs. Restoring an entry only fills a field; nothing runs. */
typedef enum HistKind { HIST_LOCATION = 0, HIST_SEARCH, HIST_COMMAND, HIST_KINDS } HistKind;
void history_load(void);
void history_free(void);
void history_add(HistKind k, const char *value);       /* UTF-8 */
void history_add_w(HistKind k, const wchar_t *value);
int  history_count(HistKind k);
const char *history_at(HistKind k, int i);             /* 0 is the newest */
int  history_match(HistKind k, const char *text, bool prefix, const char **out, int max);
void history_clear(HistKind k);
void history_clear_closed(void);                       /* the Ctrl+Shift+T list */
bool history_keeps_commands(void);
void history_keep_commands(bool on);                   /* off: new commands aren't remembered */

/* The Clear history sheet (ui_history.c). */
void ui_history_open(void);
bool ui_history_sheet_open(void);
void ui_history_sheet(void);

/* The Settings panel (ui_settings.c): every saved preference, in sections. */
void ui_settings_open(void);
void ui_settings_find(const char *text);   /* opens it with a search */
void ui_settings_open_profiles(void);   /* at the page Profiles (ui_setup.c) */
bool ui_settings_open_now(void);
void ui_settings_sheet(void);

typedef struct TabState {

    Visit *hist;                    /* heap, with heap paths */
    int count, pos;
    FsSort sort;
    bool desc;
    ViewMode mode;
    float col_w[COL_COUNT];
} TabState;
bool session_stage_tab(Tab *t, const char *token);
Tab *session_take_tab(const char *token);
void session_drop_staged_tab(const char *token);
void  tab_capture(Tab *t, TabState *out);       /* a copy, with the current scroll and focus */
Tab  *tab_restore(const TabState *s);           /* NULL if s is empty */
Tab  *tab_restore_asleep(const TabState *s);    /* the same, but it reads its folder when it comes on the screen */
void  tab_wake(Tab *t);
void  tabstate_free(TabState *s);

Tab  *tab_new(LocKind kind, const wchar_t *path);
void  tab_free(Tab *t);
void  tab_go(Tab *t, LocKind kind, const wchar_t *path, const char *focus);   /* a new history entry */
void  tab_back(Tab *t);
void  tab_forward(Tab *t);
void  tab_up(Tab *t);
void  tab_reload(Tab *t, bool keep_view);
void  tab_update(Tab *t);
BareId tab_list_id(const Tab *t);   /* the list's scroll box: new for every navigation */
void  tab_set_sort(Tab *t, FsSort sort, bool desc);
FsSort tab_sort(const Tab *t);      /* the order on screen: the folder's, or the search's */
bool tabs_use_goz(void);
void tabs_set_goz(bool on);
/* Search inside files: the text of PDF, Office and OpenDocument files, and the cache of that text (docsearch.h). */
bool tabs_search_documents(void);
void tabs_set_search_documents(bool on);
bool tabs_keep_document_text(void);
void tabs_set_keep_document_text(bool on);   /* off: deletes the kept text */
void tabs_refresh_global_search(void);
void tabs_catalog_updated(void);
int  search_pc_drives(Drive *out, int max);   /* the drives that a search in This PC covers */
void search_roots_load(void);
void search_roots_free(void);
int search_root_count(void);
const wchar_t *search_root_at(int index);
bool search_root_contains(const wchar_t *path);
void search_root_toggle(const wchar_t *path);
bool search_index_paused(void);
void search_index_pause(bool paused);
void search_index_reset(bool remove);
bool search_drives_on(void);            /* the name index of all drives (nameindex.h) */
void search_drives_set(bool on);
void tab_watch_filter(Tab *t, bool enabled);
void tab_watch_sort(Tab *t, bool enabled);
bool  tab_desc(const Tab *t);
bool  tab_searching(const Tab *t);  /* the view shows search results */
bool  tab_lists(const Tab *t);      /* the view is a list of items: a folder, or Home searching everywhere */
bool  tab_content_shown(const Tab *t);   /* ... and they're matches inside files, with snippets */
void  tab_set_content(Tab *t, bool on);  /* search inside files, or names */
void  tab_search_cloud(Tab *t);          /* runs this content search again with online-only files (after asking) */
bool  tab_search_pending(const Tab *t);   /* a search is waiting for typing to pause, or still running */
int   tab_count(const Tab *t);      /* items in the view */
const FsEntry *tab_at(Tab *t, int pos);
int tab_group_label(Tab *t, int g, char *out, int cap);   /* group g's heading; returns its first position */
int   tab_find(Tab *t, uint64_t id);    /* view position of an id, -1 */
bool  tab_selected(const Tab *t, uint64_t id);
void  tab_select(Tab *t, uint64_t id, bool on);
void  tab_select_none(Tab *t);
void  tab_select_all(Tab *t);
void  tab_select_range(Tab *t, int a, int b);
void  tab_entry_path(const Tab *t, const FsEntry *e, wchar_t *out, int cap);
/* A video's watch-history key from what the listing knows (no disk access); false for anything else. */
bool  tab_watch_key(const Tab *t, const FsEntry *e, WatchKey *k);
/* The rating, the picture size and the photo date of an item (photo.h). drawn: the item is on the screen in this frame, so
 * its file is read soon. False when there are none (yet). */
bool  tab_photo(Tab *t, const FsEntry *e, bool drawn, PhotoInfo *out);
void  tab_open(Tab *t, const FsEntry *e);   /* folder: go there; file: its default app */
void  tab_open_selection(Tab *t);
void  tab_select_soon(Tab *t, const char *name);   /* once it's listed, within a few seconds */
void  tab_reveal(Tab *t, const FsEntry *e);   /* a search result: open its folder with it selected */

/* ---- the app ------------------------------------------------------------------------ */

typedef enum Menu { MENU_NONE = 0, MENU_SORT, MENU_VIEW, MENU_MORE } Menu;

typedef struct App {
    Tab *tabs[MAX_TABS];
    int tab_count, active;
    /* The panes (ui_panes.c). tabs holds the tabs of all panes, and Tab.pane tells the pane. pane is the one with the
     * focus, and active is its tab on the screen: active_tab(), which every command, the address bar and the sidebar act on.
     * Show a tab with app_activate; do not write active, pane or pane_open. */
    PaneLayout panes;
    int pane;
    uint32_t pane_open[PANES_MAX];  /* the uid of the tab on the screen in each pane */
    uint32_t pane_used[PANES_MAX];  /* when each pane had the focus last, as a count; 0: never */
    bool nav_side;                  /* the keys are in the sidebar (F6) */
    TabState closed[MAX_CLOSED];    /* newest last: Ctrl+Shift+T */
    int closed_count;

    Appearance appear;
    bool dark, follow_system_theme;
    bool reduced_motion, high_contrast;
    bool clear_glass;               /* Liquid: clearer glass, less frost */
    bool opaque_glass;              /* Liquid: solid surfaces, no desktop behind (wins over clear_glass) */
    int motion;                     /* MOTION_*: follow Windows' Animation effects, or the user's own choice */
    bool show_hidden;
    bool show_ext;                  /* file name extensions show in the list (Explorer's View > Show) */
    uint32_t col_hidden;            /* a bit for each COL_* that the user hid (the header's menu) */
    int col_seq[COLS_MOVABLE];      /* the order of the columns that the user can drag (cols.h) */
    int icon_size;                  /* ICONS_*: Thumbnails */
    bool check_boxes;               /* item check boxes, as in Explorer */
    bool preview;
    bool details;                   /* the Details pane, in the place of the preview pane (ui_details.c) */
    bool sidebar;
    bool restore_session;           /* reopen last run's tabs at start */
    float col_w[COL_COUNT];
    bool show_length;
    bool size_binary;               /* sizes in 1,024s, as Explorer; default 1,000s (fmt_size_units) */
    bool live_glass;                /* Liquid: the backdrop follows every change behind (bare_window_backdrop_live) */
    int app_icon;                   /* APP_ICON_*: the icon on the window and beside the wordmark */

    BareFont font, font_semibold, icons;
    BareFont display;               /* headings, section labels, figures */
    BareFont wide, cjk, hangul;     /* fallbacks for text Inter can't draw (0: not loaded yet; see ui_text_font) */

    /* address bar */
    bool editing;
    bool addr_focus_pending;         /* a click creates the field in the next frame */
    char addr[ADDR_MAX * 3];       /* UTF-8: up to 3 bytes per UTF-16 unit */
    wchar_t addr_workdir[ADDR_MAX];/* folder shown in the command preview, captured when editing starts */
    char addr_seen[ADDR_MAX * 3];       /* what addr_classify last saw */
    AddrResult cls;
    wchar_t sugg[8][ADDR_MAX];
    char sugg_u8[8][ADDR_MAX * 3];
    bool sugg_cmd[8];               /* a command run before: picking it fills the field, it doesn't run */
    int sugg_recent;                /* sugg[sugg_recent..] come from history */
    int sugg_count, sugg_sel;
    bool paste_review;              /* a multi-line paste: Enter asks before running */
    bool review_open;
    char review_text[ADDR_MAX * 3];
    bool suggest_hovered;

    Menu menu;
    BareRect menu_at;               /* the button that opened it */

    char toast[512];
    double toast_at;
    bool toast_undo;                /* the toast offers Undo */
    bool toast_review;              /* the toast offers Review (a new rule file) */
    int toast_cmd;                  /* the toast offers this command (a UiCmd, ui_cmd) as a button; 0: none */
    const char *toast_cmd_label;    /* the text of that button */

    char type_ahead[64];
    double type_ahead_at;

    Place places[8];                /* the known folders (Home's tiles) */
    int place_count;
    Pin pins[MAX_PINS];             /* the sidebar's Pinned section, saved (pins.c) */
    int pin_count;
    char side_sel[64];              /* which sidebar item shows as current */

    BareImage backdrop;
    BareVec2 win;
    char title[NAME_MAX_U8 + 32];
} App;

extern App app;
extern uint32_t ui_pane;            /* the number of the pane being drawn: keeps the element IDs of the panes apart */
BareFont app_load_system_font(const wchar_t *regular, const wchar_t *semibold, const wchar_t *bold);   /* Windows\Fonts; 0 if missing */
void app_size_units(bool binary);   /* 1 KB is 1,024 bytes (binary) or 1,000; saved, every size redrawn */
/* The panes (ui_panes.c, docs/plans/m34-panes.md) */
bool app_is_split(void);            /* more than one pane */
void app_split(bool on);            /* opens a second pane at the right, or puts all tabs into the pane with the focus */
bool app_pane_split(PaneSide side); /* a new pane at a side of the one with the focus, with a copy of its tab */
void app_pane_close(int pane);      /* its tabs go to the closed list */
void app_pane_to_other(void);       /* the tab on the screen moves to the other pane */
void ui_focus_pane(int pane);       /* the pane the keys and commands act on */
Tab *app_pane_tab(int pane);        /* the tab on the screen in a pane; NULL: no such pane */
Tab *app_other_pane(void);          /* the tab of the pane that had the focus before this one; NULL with one pane */
bool app_tab_shown(const Tab *t);   /* it is the tab on the screen in its pane */
int  app_pane_tabs(int pane, int out[MAX_TABS]);   /* the indices of its tabs, in their order */
void app_activate(int i);           /* shows tab i, and its pane gets the focus */
void app_dock_tab(int i, const PaneDrop *to, bool copy);   /* tab i, or a copy of it, goes to an edge or the middle of a pane */
bool app_dock_copies(int i, const PaneDrop *to);            /* the drop makes a copy also without Ctrl: the pane must keep a tab */
void app_tab_to_pane(int i, int pane, int at, bool copy);  /* before the tab with the index at (-1: after the last one) */
void app_panes_settle(void);        /* after a change of app.tabs: empty panes close, and each pane has its tab */
Tab *app_tab_by_uid(uint32_t uid);

Tab *active_tab(void);
Tab  *front_tab(void);          /* the same tab, without a wake: only to compare it, or for its sort and widths */
void app_toast(const char *fmt, ...);
void app_show_files(void);          /* leave the workspace without closing its tab */
void app_new_tab(LocKind kind, const wchar_t *path, bool activate);
void app_close_tab(int i);
void app_move_tab_to_window(void);
bool app_tab_moving(void);          /* a tab is on its way to another window: no second one can go */
void app_move_tab_to_window_at(int i, bool at, int sx, int sy);   /* at: opens under the screen point */
void app_await_tab_move(PlatEvent *done, const char *token, int i);  /* another window takes tab i */
void app_adopt_tab(Tab *t, int pane, int at);   /* a tab from another window, as app_tab_to_pane; frees it when there is no space */
/* A workspace: the tabs now go to the closed list. layout can be NULL: one pane. open: the uid of the tab on the screen per pane. */
void app_replace_tabs(Tab *const *tabs, int n, int active, const PaneLayout *layout, const uint32_t open[PANES_MAX]);

/* Tab drag (ui_tabdock.c): a tab dragged in the tab bar changes its place; dragged out of the bar it opens in a new
 * window where it is released, or docks in the tab bar of another Conqueror window. */
void ui_tabdock_bar(int pane, BareRect r);  /* each frame per tab bar, before its tabs */
void ui_tabdock_tab(int i, BareState s);    /* each frame per folder tab, after the tab's row */
bool ui_tabdock_shows_panes(void);          /* a drag of a tab shows the panes in place of the tool of the tab */
bool ui_tabdock_keys(void);                 /* Esc stops the drag; true when it did */
void ui_tabdock_overlay(void);              /* the dragged tab at the pointer, and a tab that arrived */
void ui_tabdock_after_frame(void);          /* a drag that left the window goes on in the system's loop */
/* the drop target (ui_dnd.c) passes tab drags here: x, y logical window pixels */
uint32_t ui_tabdock_over(BareVec2 at, bool ctrl);
void ui_tabdock_leave(void);
uint32_t ui_tabdock_drop(const char *token, BareVec2 at);

/* Panel edges (ui_edges.c): the user drags them to change a panel's width, and a double-click resets the width.
 * The widths are kept in the settings. */
typedef enum UiEdge {
    UI_EDGE_SIDEBAR,      /* the navigation pane: its right edge */
    UI_EDGE_PREVIEW,      /* the preview pane: its left edge */
    UI_EDGE_CODER_FIND,   /* the editor's Find in folder panel: its right edge */
    UI_EDGE_VEDIT,        /* the video editor's Filters panel: its left edge */
    UI_EDGE_COUNT
} UiEdge;
float ui_edge_w(UiEdge e);                  /* the width now */
void ui_edge_set(UiEdge e, float w);        /* a width from a workspace; saved as after a drag */
BareAnim ui_edge_anim(UiEdge e, BareAnim normal);   /* no layout animation while the edge is dragged */
void ui_edge_panel(UiEdge e, BareRect panel, float gap);   /* the panel this frame (gap: the space beside the edge) */
void ui_edges_overlay(void);                /* the grips, over the panels */
void app_reopen_tab(void);
void app_begin_edit(void);           /* the address bar becomes editable with everything selected */
void app_end_edit(void);
void app_wake(void);                 /* thread-safe */
void app_frame_inside(void);         /* draws a frame while a loop of the system keeps the thread (a drag out of the window) */

/* ---- UI pieces ---------------------------------------------------------------------- */

void ui_titlebar(void);              /* tabs and window buttons */
void ui_pane_tabs(int pane, float w);           /* the tab bar of one pane, when there are two or more (ui_chrome.c) */
void ui_pane_content(Tab *t, bool home);        /* a folder or a place (ui_panels.c). home: the Home page of Liquid can show */
bool ui_full_view_shown(void);                  /* a tool, an editor or Downloads has the place of the panes (ui_panels.c) */
void ui_panes_draw(void);                       /* two or more panes, in the place of the one (ui_panes.c) */
void ui_panes_area(BareRect r);                 /* with one pane: where its content is in this frame, for the drop of a tab */
bool ui_panes_drop(BareVec2 at, int from, bool only, PaneDrop *out);   /* where a tab of pane `from` drops; false: no place */
void ui_panes_overlay(void);                    /* the grips between the panes, over the panels */
void ui_panes_map(void);                        /* the small picture of the panes in the title bar */
void ui_toolbar(void);               /* back, forward, up, refresh, address, search */
bool ui_sidebar_visible(void);
void ui_sidebar(void);
void ui_main(void);                  /* command bar, the folder, status line */
void ui_preview(void);
void ui_details_draw(Tab *t, const FsEntry *e, float w);   /* the Details pane content (ui_details.c) */
void ui_details_draw_path(Tab *t, const FsEntry *e, const wchar_t *explicit_path, float w);
void ui_overlays(void);
/* Drag and drop (ui_dnd.c). Files from Explorer or the desktop drop on folders, the list's own folder, pinned
 * folders and drives; selected items drag to those, and out to Explorer and other apps. */
void ui_dnd_frame(void);                    /* each frame, before the UI */
void ui_dnd_after_frame(void);              /* after it: a drag that left the window goes on in Windows's own loop */
void ui_dnd_zone(BareId id, BareRect r, const wchar_t *dir);   /* a folder things can be dropped into, where it was drawn */
void ui_dnd_exec_zone(BareId id, BareRect r, const wchar_t *path); /* a program that accepts dragged files */
void ui_dnd_peer_zone(BareId id, BareRect r, const char *device);  /* a paired computer: a drop sends (ui_net.c) */
void ui_dnd_clip(BareRect r);               /* zones after this are cut to r (a scrolled list) ... */
void ui_dnd_unclip(void);                   /* ... until this */
void ui_dnd_rest_zone(BareId id, BareRect r);   /* takes no files, but ui_dnd_over tells that a drag is on it (a Home tab) */
bool ui_dnd_hot(BareId id);                 /* a drag is over this zone and would drop there */
bool ui_dnd_over(BareId id);                /* a drag is over this zone, also when it would not drop there */
#define DND_REST_TAB 0.6      /* a drag rests this long (seconds) on a tab or a part of the address bar: it opens */
#define DND_REST_FOLDER 1.0   /* and this long on a folder or a drive, which also takes a drop */
bool ui_dnd_rested(BareId id, bool on, double least);   /* each frame: true one time, when a drag rested on this zone (on: it is open now) */
bool ui_dnd_held(void);                     /* a rest opened something, and the drag did not move away from there yet */
bool ui_dnd_of_place(void);                 /* the drag is a folder of the sidebar, which goes to a new place there */
bool ui_dnd_pointer(BareVec2 *at);          /* files are dragged over the window: where the pointer is (logical pixels) */
void ui_dnd_pin_zone(BareId id, BareRect r, int at);   /* the Pinned section: a drop pins folders before pin at */
int  ui_dnd_pin_hot(void);                  /* where a drop would pin now, or -1 */
void ui_dnd_bin_zone(BareId id, BareRect r);   /* the Recycle Bin: a drop deletes, after the usual question */
void ui_dnd_start_right(Tab *t);      /* the same, with the right button: the drop shows Move here, Copy here, ... */
void ui_dnd_start_folder(const wchar_t *path);   /* drags a sidebar folder: to the Pinned section, or out as a shortcut */
bool ui_dnd_active(void);                   /* one of ours is under way: clicks and keys wait */
bool ui_dnd_swallow(void);                  /* the click that ended a drag: ignore it */
bool ui_dnd_press(BareId id, bool pressed, BareRect r);   /* each frame per draggable item: true when its drag starts */
void ui_dnd_start(Tab *t);                  /* drags t's selection */
void ui_dnd_log(const char *fmt, ...);     /* CONQUEROR_DND_LOG=file: what the drag code decides */
void ui_dnd_overlay(void);                  /* what's being dragged, at the pointer */              /* menus, address suggestions, toast, review sheet */
void ui_files_keys(void);            /* keyboard selection in the list */
void ui_files_quit(void);            /* the tiles' scrubbing mpv lets go and stops */
/* The picture of a song (ui_files.c): the cover that the user chose, else the cover in the file (the picture
 * Windows gives), else a picture next to it or from the internet (covers.h). Each frame, as bare_picture. */
BareImage ui_song_picture(const wchar_t *song, uint64_t size, uint64_t mtime, bool cloud, int width, int height);
/* No player for Play (ui_getplayer.c): the default app plays it, and a sheet offers mpv or VLC in one click. */
void ui_getplayer_offer(const wchar_t *video);
bool ui_getplayer_open(void);
void ui_getplayer_sheet(void);
void ui_backdrop(void);              /* Liquid's light behind the glass when there's no desktop picture */
void ui_commandbar(void);            /* Normal: the command bar under the toolbar (Liquid puts it in ui_main) */
void ui_folder(Tab *t);              /* a folder's state, details or tiles */
void ui_places(Tab *t);              /* Home and This PC */
void ui_address_popup(void);         /* suggestions and what Enter will do */
/* The ":" line of the address bar (ui_cmdline.c). */
bool ui_cmdline_on(void);                              /* the text is a ":" command, or Ctrl+R is on */
bool ui_cmdline_field(Tab *t, BareState field);        /* after the field: keys and Enter; true when it had them */
void ui_cmdline_popup(Tab *t);                         /* inside the address popup */
bool ui_cmdline_review_run(Tab *t, const char *text);  /* the review sheet's Run for ":" text */
/* Completion for a program line in the address bar: programs, options, subcommands, files (ui_progline.c). */
bool ui_progline_on(void);                             /* the text is a program line (or a program name being typed) */
int  ui_progline_sel(void);                            /* the highlighted candidate, -1 for none */
bool ui_progline_field(Tab *t, BareState field);       /* after the field: keys; true when it took Enter or Tab */
void ui_progline_popup(Tab *t);                        /* inside the address popup, after what Enter does */
void ui_search_menu(void);           /* examples under the empty search box */

/* File operations (ui_ops.c): the sheets that ask for a name or confirm, and what follows. */
bool ui_ops_can_new(const Tab *t);
bool ui_ops_can_rename(const Tab *t);
/* Keys where there's no file list (ui_nav.c): the sidebar, Home and This PC, and the menus. */
enum { NAV_SIDE = 0, NAV_PAGE = 1 /* + the pane */, NAV_MENU = NAV_PAGE + PANES_MAX, NAV_REGIONS };
typedef struct NavState { bool ring, activate, menu; } NavState;
void ui_nav_frame(void);                        /* first thing each frame */
bool ui_nav_keys(int region);                   /* arrows, Home, End, Enter, Space, Shift+F10; true if one was used */
void ui_nav_enter(int region, BareId prefer);   /* the keys move to this region, at prefer if it's there */
bool ui_nav_ring(int region, BareId id);        /* id is the region's current item and the keys are in use */
NavState ui_nav_item(int region, BareId id, BareRect r);   /* registers an item; activate/menu: Enter/Shift+F10 on it */
bool ui_mouse_went_down(void);                  /* a mouse button went down this frame */
bool ui_menu_key(void);                         /* the keyboard's Menu key went down this frame */
void ui_ctx_place(float x, float y);            /* the next context menu opens here, keyed, not at the mouse */
void ui_ctx_columns(void);                      /* the column header: which columns show */
void ui_files_column_toggle(int c);              /* shows or hides a column (COL_*), and saves it */
void ui_files_load_columns(void);               /* at start: the saved order of the columns */
void ui_nav_reveal(int region, BareId scroller);   /* inside a scroll column: keep the keys' item in view */
static inline bool ui_nav_page_ring(BareId id) {
    return !app.nav_side && app.pane == (int)ui_pane && ui_nav_ring(NAV_PAGE + (int)ui_pane, id);
}
static inline NavState ui_nav_page(BareId id, BareRect r) { return ui_nav_item(NAV_PAGE + (int)ui_pane, id, r); }
BareId ui_side_current(void);                   /* the sidebar item of the focused tab's location, 0 if none */

bool ui_ops_can_share(const Tab *t);
void ui_ops_share(Tab *t);              /* the Windows share sheet for the selection */
/* Watch history for the selected videos (or the focused one). */
typedef struct WatchSel { int videos, with_progress, watched; } WatchSel;
WatchSel ui_ops_watch_sel(const Tab *t);
void ui_ops_mark_watched(Tab *t);
void ui_ops_clear_progress(Tab *t);
/* Play: the focused item if it's a video, else the first selected one (NULL: none). resume: from where it was left
 * (the start once watched); otherwise from the beginning. */
const FsEntry *ui_ops_play_target(const Tab *t);
bool ui_ops_can_resume(const Tab *t, const FsEntry *e);   /* some progress, not watched to the end */
void ui_ops_play(Tab *t, const FsEntry *e, bool resume, PlayerKind kind);
void ui_ops_play_file(const WatchKey *k, bool resume, PlayerKind kind);   /* the same for a video that is not in a list */
PlayerKind ui_ops_other_player(void);       /* the player that isn't the chosen one, if installed; else PLAYER_PREFERRED */
bool ui_ops_can_delete(const Tab *t);
void ui_ops_new_folder(Tab *t);
void ui_ops_new_text_file(Tab *t);   /* New > Text document: asks for the name */
void ui_ops_paste_text(Tab *t, wchar_t *text);
void ui_ops_paste_png(Tab *t, void *data, uint32_t count);
void ui_ops_group(Tab *t, const wchar_t *const *paths, int n);
void ui_ops_rename(Tab *t);
void ui_ops_delete(Tab *t, bool permanent);   /* asks first; permanent skips the Recycle Bin */
/* Deletes these items (copies the list). It asks first, but in the unattended mode of ui_commands.h it starts at
 * once, because the accepted dry run of the rule was the confirmation. It refuses permanent in that mode. */
void ui_ops_delete_paths(const wchar_t *const *paths, int n, bool permanent);
void ui_ops_delete_confirmed(const wchar_t *const *paths, int n, bool permanent);   /* no question: Retry */
bool ui_ops_busy(void);                       /* a delete job runs */
void ui_ops_search_cloud(Tab *t);             /* asks, then searches inside online-only files too */
bool ui_ops_sheet_open(void);
void ui_ops_sheet(void);                      /* with the overlays */
void ui_ops_update(void);                     /* each frame: a delete that finished */

/* Cut, Copy, Paste and Undo (ui_transfer.c): files on the Windows clipboard, the question about taken names, the
 * transfer panel, and Undo for New folder, Rename, Copy and Move. */
bool ui_xfer_can_copy(const Tab *t);
bool ui_xfer_can_paste(const Tab *t);
void ui_xfer_copy(Tab *t, bool cut);
void ui_xfer_paste(Tab *t);                   /* into the tab's folder */
/* Dropped items: copies or moves them into dest, asking first when names there are taken (copies the list). */
void ui_xfer_drop(const wchar_t *const *paths, int n, bool move, const wchar_t *dest);
typedef struct PlatClipData PlatClipData;
void ui_xfer_drop_virtual(PlatClipData *data, const wchar_t *dest);
int  ui_xfer_selection(Tab *t, wchar_t ***out);
struct OpsId;
uint32_t ui_xfer_group(Tab *t, wchar_t **paths, const struct OpsId *ids, int n, const wchar_t *parent, const wchar_t *name);
void ui_xfer_to_pane(bool move);    /* the focused pane's selection into the other pane's folder, after asking */   /* full paths of the selection (or the focused item); free each */
void ui_xfer_to_folder(Tab *t, const wchar_t *const *paths, int n, bool move);
bool ui_xfer_is_cut(const Tab *t, const FsEntry *e);   /* cut and not pasted yet: shown dimmed */
bool ui_xfer_busy(void);
/* Items were renamed or moved: their tags follow them (tags.h), and the lists with a tag filter are made again.
 * A NULL path is left out. */
void ui_xfer_tags_moved(const wchar_t *const *from, const wchar_t *const *to, int n);
void ui_xfer_quit(void);                      /* stops a job that runs, and waits for its end (at most 15 s) */
bool ui_xfer_details(void);                   /* shows or hides the detailed view. false: no copy or move runs */
bool ui_xfer_sheet_open(void);
void ui_xfer_overlay(void);
void ui_xfer_update(void);                    /* each frame */

/* The result of the last job that ended, for a rule run (ui_rules.c): the OpsResult, a sequence number that changes
 * with each job, and the first UI_JOB_PAIRS items with where each was and where it is now. The strings stay valid
 * until the next job of the same file ends. False when no job ended yet. */
#define UI_JOB_PAIRS 1000
typedef enum UiJobKind { UI_JOB_COPY, UI_JOB_MOVE, UI_JOB_UNDO, UI_JOB_DELETE, UI_JOB_DELETE_PERMANENT } UiJobKind;
typedef struct UiJobPair {
    const wchar_t *from, *to;               /* to: NULL when the item did not arrive (and for a delete) */
    OpsItemState state;
    uint32_t error;
} UiJobPair;
typedef struct UiJobOutcome {
    uint64_t seq;
    UiJobKind kind;
    OpsResult result;
    int pairs;
    const UiJobPair *pair;
} UiJobOutcome;
bool ui_xfer_last(UiJobOutcome *out);         /* copy, move and their undo */
bool ui_ops_last(UiJobOutcome *out);          /* delete */

/* A sheet, a menu or the palette is open (main.c): the keys go there, and rules wait. */
bool app_sheet_open(void);
/* Instant files (ui_instant.c): a large copy shows all its files at once, and the bytes follow. */
bool ui_instant_enabled(void);
void ui_instant_set_enabled(bool on);
bool ui_instant_offer(const wchar_t *const *paths, int n, const wchar_t *dest, uint32_t tab);   /* true: ask for the answer */
int  ui_instant_answer(void);                 /* 0: not yet, 1: it is an instant job, -1: make an ordinary copy */
void ui_instant_update(void);                 /* each frame */
void ui_instant_quit(void);                   /* the jobs go on */
bool ui_instant_undo(void);                   /* stops a copy that is the last thing that the user did */
bool ui_instant_needs(const wchar_t *const *paths, int n);   /* a job uses one of the items: tells the user */
const char *ui_instant_uses_drive(const wchar_t *root);      /* the name of the copy, or NULL */
bool ui_instant_covers(const wchar_t *dir);   /* items of dir can be files that still wait for their bytes */
bool ui_instant_panel_wanted(void);
int  ui_instant_panel_cards(void);
void ui_instant_panel(float room, float small_card);   /* in the transfer panel. room: the height for these cards, small_card: of one without details */
bool ui_instant_details(void);                /* opens or closes the details of the newest one. false: there is none */
void ui_xfer_plain_copy(const wchar_t *const *paths, int n, const wchar_t *dest, uint32_t tab);   /* never an instant copy */

bool ui_undo_available(void);
uint32_t ui_undo_mark(void);                  /* changes with each new Undo record */
bool ui_undo_copies(const wchar_t *const *to, int n, const char *what);   /* false: none of the items is there */
void ui_undo_toast(void);                     /* the toast on the screen offers Undo */
void ui_undo(void);
void ui_undo_new_folder(const wchar_t *path, const char *name);
void ui_undo_new_file(const wchar_t *path, const char *name);
void ui_undo_rename(const wchar_t *now, const wchar_t *old_name);
void ui_undo_renames(const wchar_t *const *now, const wchar_t *const *old_names, int n);   /* bulk rename */
/* Replace of the video editor (docs/plans/m13-export.md, section 2.6): the new video is at path, and the original is
 * at recycled in the Recycle Bin. Undo gives the new video a free "(edited)" name and puts the original back. */
void ui_undo_replace(const wchar_t *path, const wchar_t *recycled, const char *name);
/* A delete to the Recycle Bin: item i came from from[i] and is at recycled[i] now (ops_item). Undo puts back each item
 * that is still in the Recycle Bin. what: the name of one item, or "". False when no item
 * can be undone. */
bool ui_undo_recycle(const wchar_t *const *from, const wchar_t *const *recycled, int n, const char *what);
/* The same, with a hook: after the restore, Undo calls after(ctx, restored, n) with the original paths of the items
 * that came back (only when n > 0; the paths are valid during the call). drop(ctx) frees ctx when the record goes
 * (after an Undo, or when the list of undo steps is full). Returns the number of items in the record (an item whose
 * recycled path is empty or fails the identity check is not in it). When it is 0, drop(ctx) already ran. */
int ui_undo_recycle_then(const wchar_t *const *from, const wchar_t *const *recycled, int n, const char *what,
                          void (*after)(void *ctx, const wchar_t *const *restored, int n), void (*drop)(void *ctx),
                          void *ctx);
/* The undo of a tool (ui_tools.c): Ctrl+Z calls run(ctx), and run owns ctx then. drop(ctx) frees ctx when the record
 * goes without an undo (the list of undo steps is full). */
void ui_undo_custom(const char *what, void (*run)(void *ctx), void (*drop)(void *ctx), void *ctx);
/* Bulk rename (ui_rename.c): the sheet with a before and after preview, for a selection of more than one. */
void ui_rename_open(Tab *t);
bool ui_rename_open_now(void);
void ui_rename_sheet(void);
void ui_run_in_cmd(void);            /* runs the typed text in a Command Prompt */
void ui_review_run(void);            /* the review sheet's Run */
void ui_header(void);                /* Liquid: the folder title, trail, navigation and search */
void ui_address_strip(void);         /* Liquid: the address field above a full view, while it is edited */
void ui_home(Tab *t);                /* Liquid: Home as a dashboard (ui_home.c) */
/* A section label (Liquid): an index and a name in the display face, with a hairline running on ("01  QUICK
 * ACCESS ----"). */
void ui_section(const char *index, const char *label);

/* Right-click menus (ui_context.c), opened at the mouse: the selection, one place (Home, sidebar), or the
 * folder's empty space. "Show more options" opens the shell's own menu. */
void ui_ctx_selection(void);
void ui_ctx_tree(const wchar_t *path, bool dir);
void ui_dnd_start_path(const wchar_t *path, bool right);
void ui_xfer_copy_path(const wchar_t *path, bool cut);
void ui_xfer_paste_into(Tab *t, const wchar_t *dir);
void ui_ops_rename_path(Tab *t, const wchar_t *path);
void ui_tree_changed(void);
void ui_tree_changed_path(const wchar_t *path);
void ui_ctx_path(const wchar_t *path, bool dir);
void ui_ctx_view(int cmd);              /* a command that opens a view (Library, Downloads): Open, Open in new tab */
void ui_ctx_repo(const wchar_t *path);  /* a repository of Home: adds Git timeline, Code, Find in folder and Remove */
void ui_ctx_pin(const wchar_t *path);   /* a pinned folder in the sidebar: adds Move up and Move down */
void ui_ctx_space(void);
bool ui_ctx_open(void);
void ui_ctx_properties(void);       /* Alt+Enter */
void ui_ctx_more(const wchar_t *const *paths, int n);   /* the Windows menu, from the next frame (NULL: the selection) */
void ui_ctx_overlay(void);
void ui_open_terminal(const wchar_t *dir);   /* Windows Terminal, else Command Prompt, in dir */

/* The command palette (ui_palette.c), Ctrl+K. */
void ui_palette_toggle(void);
bool ui_palette_open(void);
void ui_palette(void);
void ui_summary(Tab *t, char *out, int cap);   /* "14 items  ·  2 selected" */
float ui_files_row_step(const Tab *t);         /* the height of one row in Details and List; 0 for tiles */
bool ui_files_focus_shown(void);               /* the focus ring shows: with no selection, commands act on that item */
bool tab_link_folder(const wchar_t *path, wchar_t *out, int cap);   /* a .lnk to a folder gives that folder (tabs.c) */

/* Archives (ui_arc.c; a folder in an archive is listed by arcview.c). */
enum { UI_ARC_CHANGE = 1, UI_ARC_SELECT, UI_ARC_RENAME, UI_ARC_DELETE };
/* ui_remote.c: remote locations (sftp://, ftp://, dav://, s3://, smb://): the sign-in and key sheets, :connect,
 * the sidebar's Network section, and opening remote files. */
void ui_remote_init(void);
void ui_remote_quit(void);
void ui_remote_update(void);                    /* each frame */
bool ui_remote_sheet_open(void);
void ui_remote_sheet(void);                     /* with the overlays */
void ui_remote_open_entry(Tab *t, const FsEntry *e);   /* downloaded to a temporary folder, then opened */
void ui_remote_connect(const char *args);       /* :connect [url]: opens the location in a new tab */
void ui_remote_side(void);                      /* the sidebar's Network section */
void ui_arc_init(void);                         /* at start: cleans up after interrupted archive jobs */
void ui_arc_quit(void);
void ui_arc_update(void);                       /* each frame */
bool ui_arc_sheet_open(void);
void ui_arc_sheet(void);                        /* with the overlays */
bool ui_arc_panel_wanted(void);
bool ui_arc_busy(void);                         /* an archive job reads or writes files now */
void ui_arc_panel(void);                        /* the archive jobs, in the transfer panel */
bool ui_arc_ready(const Tab *t);                /* t shows a folder of an archive that was listed */
bool ui_arc_can_extract(const Tab *t, bool selected);
void ui_arc_extract(Tab *t, bool selected);     /* Extract all… or Extract selected…: asks for the destination */
bool ui_arc_can_test(const Tab *t);
void ui_arc_test(Tab *t);
bool ui_arc_can_compress(const Tab *t);
void ui_arc_quick(Tab *t, bool seven);          /* Quick ZIP or Quick 7z of the selection, after a review */
void ui_arc_open_entry(Tab *t, const FsEntry *e);   /* extracted to a temporary folder, then opened */
void ui_arc_enter_password(Tab *t);             /* the locked archive's Enter password */
bool ui_arc_can_change(const Tab *t);           /* entries can be added, renamed and deleted (ZIP, 7z, tar) */
bool ui_arc_can_rename(const Tab *t);
bool ui_arc_can_delete(const Tab *t);
void ui_arc_rename(Tab *t);                     /* the one selected entry: asks for the new name */
void ui_arc_delete(Tab *t);                     /* the selected entries: asks first */
void ui_arc_add_files(Tab *t);                  /* Add files…: picks files, then adds them to t's folder */
void ui_arc_add(const wchar_t *dest, const wchar_t *const *paths, int n);   /* dest: a folder in an archive */
bool ui_arc_in_archive(const wchar_t *path);    /* path is an archive, or a folder in one */
void ui_arc_compress(Tab *t);                   /* Compress…: the sheet with every option */
const wchar_t *ui_arc_preview_path(Tab *t, const FsEntry *e);   /* a copy of a small entry, or NULL while it is made */
bool ui_arc_preview_busy(Tab *t, const FsEntry *e);   /* the copy of this entry for the preview is extracted now */
const char *ui_arc_why_not(const Tab *t, int action);   /* UI_ARC_*: why it is disabled here, or NULL */
/* A tooltip for a control drawn this frame (shown after a moment of hovering); text NULL: none. */
void ui_arc_tip(BareId id, BareState s, const char *text);
/* Dragging entries out of an archive tab. begin takes the selected entries (NULL, with a message, when they can't be
 * dragged); files extracts them once into a temporary folder, waiting for the end, and gives the extracted
 * top-level paths (the drag keeps them); ref adds an owner; end frees the drag when its last owner calls it. */
typedef struct ArcDrag ArcDrag;
ArcDrag *ui_arc_drag_begin(Tab *t);
int ui_arc_drag_files(ArcDrag *d, const wchar_t *const **paths);
ArcDrag *ui_arc_drag_ref(ArcDrag *d);
void ui_arc_drag_end(ArcDrag *d);
/* A drop of the dragged entries on a folder: the same extract job as Extract selected, without the sheet. */
void ui_arc_extract_drag_to(ArcDrag *d, const wchar_t *dest);
/* Extract bar shown above the file list when a tab is inside an archive (Normal, Liquid, Nexus). */
void ui_arc_bar(Tab *t);
/* One-click and batch archive actions (from right-click menus, Extract bar, and commands). */
void ui_arc_extract_here(Tab *t);
void ui_arc_extract_to_stem(Tab *t);
void ui_arc_extract_smart(Tab *t);
void ui_arc_extract_sel_here(Tab *t);
void ui_arc_extract_paths_here(const wchar_t *const *paths, int n);
void ui_arc_extract_paths_to(const wchar_t *const *paths, int n);
void ui_arc_extract_paths_dialog(const wchar_t *const *paths, int n);
void ui_arc_test_paths(const wchar_t *const *paths, int n);
void ui_arc_info_open(const wchar_t *archive);
void ui_arc_info_tab(Tab *t);
void ui_arc_comment_open(const wchar_t *archive);
void ui_arc_repair_open(const wchar_t *archive);
void ui_arc_convert_open(const wchar_t *archive);
void ui_arc_mkdir(Tab *t);
void ui_arc_split_open(const wchar_t *path);
void ui_arc_combine_open(const wchar_t *first_part);
void ui_arc_benchmark_open(void);
void ui_arc_passwords_open(void);

/* Folder sizes (ui_sizes.c; the engine is sizes.c). */
struct SizeInfo;
bool ui_sizes_info(Tab *t, const FsEntry *e, struct SizeInfo *out);   /* false for a file */
float ui_sizes_share(Tab *t, const FsEntry *e);   /* the length of a size line, 0 to 1. Below 0: the size is not known */
void ui_sizes_cell(Tab *t, const FsEntry *e, char *out, int cap);      /* "12.4 GB", "Calculating…", "" */
void ui_sizes_spoken(Tab *t, const FsEntry *e, char *out, int cap);    /* ", 12.4 GB" after "Folder" */
void ui_sizes_help(Tab *t, const FsEntry *e, char *out, int cap);      /* the tooltip text */
void ui_sizes_watch(const Tab *t, const wchar_t *dir);                 /* NULL: stop watching for t */
void ui_sizes_after_ops(void);                                         /* a file operation ended */
const char *ui_sizes_action(Tab *t);    /* "Calculate now", "Recalculate" or NULL (no folder selected) */
void ui_sizes_calculate(Tab *t);
void ui_sizes_toggle_auto(void);
bool ui_sizes_selection(Tab *t, char *out, int cap);
void ui_sizes_tip(uint64_t id, BareState s, bool keyboard, const char *text);   /* the list reports the cell */
void ui_sizes_overlay(void);                                                     /* draws the tooltip */

/* The code editor (ui_coder.c): the preview editor, the Editor tab (the workspace) and its documents. The workspace
 * is a flag, not a Tab: when it is shown, ui_main draws it in place of the folder and ui_preview draws nothing. */
void ui_coder_init(void);                       /* at start: the loader thread and the saved settings */
void ui_coder_quit(void);                       /* at the end: frees the documents and stops the loader */
void ui_coder_frame(void);                      /* each frame, before the keys: finished loads and the parse */
bool ui_timeline_multiline_focused(void);       /* the focus is in a multi-line field of ui_timeline.c */
bool ui_coder_shown(void);                      /* the workspace is shown */
bool ui_coder_text_focused(void);                /* the caret is in the text of the editor or the preview: it needs no focus ring */
void ui_coder_show(bool on);
bool ui_coder_tab_wanted(void);                 /* the tab strip shows the Editor tab */
bool ui_coder_open(const wchar_t *path);        /* opens a file in the workspace and shows it */
int  ui_coder_unsaved(void);                    /* documents with changes that are not saved */
void ui_coder_window_close(void);               /* closes the window, or asks about the changes first */
bool ui_coder_owns_keys(void);                  /* the workspace is shown or an editor has the focus */
bool ui_coder_keys(void);                       /* the editor's keys (Ctrl+S, Ctrl+W, ...); true when one was used */
bool ui_coder_focus_stop(void);                 /* F6: an editor is on the screen */
bool ui_coder_focused(void);
void ui_coder_focus(void);
/* The preview pane: true when the editor draws the pane for this entry (call it each frame). The decision is the
 * content of the file (a sniff of its first bytes); the name only decides what shows during the sniff. copy: the copy
 * of an archive entry, or NULL. copy_busy: the copy of this entry is extracted now (ui_arc_preview_busy). */
bool ui_coder_preview_wants(Tab *t, const FsEntry *e, bool show, const wchar_t *copy, bool copy_busy);
bool ui_coder_preview_wants_path(Tab *t, const FsEntry *e, const wchar_t *explicit_path, bool show,
                                 const wchar_t *copy, bool copy_busy);
void ui_coder_preview_draw(void);
void ui_coder_workspace(void);                  /* in place of the folder (ui_main) */
bool ui_coder_sheet_open(void);
void ui_coder_sheet(void);                      /* with the overlays */
bool ui_coder_run(int id, const char *const *argv, int argc);   /* the coder commands but UC_CODER (ui_commands.c) */
/* For the folder search (ui_coder_find.c): opens the file in the workspace and selects the bytes [col, col + len)
 * of the line (from 0) when it has loaded. */
bool ui_coder_open_at(const wchar_t *path, int line, int col, int len);
int  ui_coder_unsaved_paths(const wchar_t **out, int cap);   /* the files of the documents with changes */
void ui_coder_reload(const wchar_t *path);      /* loads the file again in each open document without changes */

/* The folder search panel of the workspace, its review sheet and its result sheet (ui_coder_find.c). */
bool ui_coder_find_open(const wchar_t *folder); /* shows the panel; folder NULL: the folder of the tab */
bool ui_coder_find_shown(void);
void ui_coder_find_panel(void);                 /* in the body of the workspace, at the left */
void ui_coder_find_frame(void);                 /* each frame: the published results, the end of a replace */
bool ui_coder_find_sheet_open(void);
void ui_coder_find_sheet(bool top);             /* top: no other sheet is above it, so it takes the keys */
void ui_coder_find_quit(void);                  /* cancels the workers and joins them */

/* The video editor (ui_vedit.c, docs/plans/m13-video-edit.md): the "Video editor" tab (the workspace) and one edit.
 * The workspace is a flag, not a Tab: when it shows, ui_main draws it in place of the folder and ui_preview draws
 * nothing. The Editor tab of the code editor and the workspace never show together. */
void ui_vedit_init(void);
void ui_vedit_quit(void);                       /* at the end: stops the export, the probes, the scans, the preview */
void ui_vedit_frame(void);                      /* each frame, before the keys: probes, the export, the play */
bool ui_vedit_shown(void);
void ui_vedit_show(bool on);                    /* on: hides the Editor tab of the code editor */
bool ui_vedit_tab_wanted(void);                 /* the tab strip shows the "Video editor" tab */
bool ui_vedit_open(const wchar_t *video);       /* a new edit; asks first when an edit has changes */
bool ui_vedit_dirty(void);                      /* the edit has changes (the edit is not saved) */
void ui_vedit_window_close(void);               /* asks about the edit first, then ui_coder_window_close */
bool ui_vedit_owns_keys(void);                  /* the workspace shows */
bool ui_vedit_keys(void);                       /* the keys of the workspace; true when one was used */
bool ui_vedit_focused(void);                    /* F6: the timeline has the focus */
void ui_vedit_focus(void);
void ui_vedit_workspace(void);                  /* in place of the folder (ui_main) */
bool ui_vedit_sheet_open(void);
void ui_vedit_sheet(void);                      /* with the overlays */
/* All UC_EDIT commands (ui_commands.c). paths: full paths for UC_EDIT and UC_EDIT_ADD, or NULL. */
bool ui_vedit_run(int id, Tab *t, const char *const *argv, int argc, const wchar_t *const *paths, int n);
/* The export queue of the video editor (ui_vedit_export.c, docs/plans/m13-export.md, section 2.7). */
bool ui_vedit_exporting(void);                  /* an export runs or waits: the close of the window asks first */
bool ui_vedit_panel_wanted(void);
void ui_vedit_panel(void);                      /* the exports, in the transfer panel */

/* The download manager (ui_download.c, docs/plans/m12-downloads.md): the "Downloads" tab (a workspace, as the video
 * editor is) and its sheets. ConquerorRemote.exe runs the downloads. The workspace never shows with the Editor tab or
 * the video editor. */
void ui_download_init(void);                    /* at start: the downloads that wait start 1.5 s later */
void ui_download_stop(void);                    /* before ui_remote_quit: the threads take no more work */
void ui_download_quit(void);                    /* after ui_remote_quit: the threads end */
void ui_download_frame(void);                   /* each frame, before the keys: events and request results */
bool ui_download_shown(void);
void ui_download_show(bool on);                 /* on: hides the Editor tab and the video editor */
bool ui_download_tab_wanted(void);              /* the tab strip shows the "Downloads" tab */
void ui_download_tab_add(void);                 /* the tab goes in the strip; the view that shows stays */
void ui_download_close_tab(void);               /* the X of the tab: the downloads go on */
bool ui_download_keys(void);                    /* the keys of the workspace; true when one was used */
void ui_download_workspace(void);               /* in place of the folder (ui_main) */
bool ui_download_sheet_open(void);
void ui_download_sheet(void);                   /* with the overlays */
void ui_download_add_sheet(const char *url);    /* the add sheet, with a link or NULL */
bool ui_download_good_link(const wchar_t *link);   /* a magnet link or the full path of a .torrent file */
void ui_download_open_link(const wchar_t *link);   /* Downloads with the add sheet (--download) */
void ui_download_install_ytdlp(void);
void ui_download_settings(void);                   /* the block Downloads of Settings > Files */
bool ui_download_drop(const wchar_t *text, wchar_t *const *paths, int count, const wchar_t *dir);   /* links or .torrent files dropped on the list; true: taken */
void ui_download_choose(uint32_t id);           /* the sheet that selects the links of a page */
/* The UC_DOWNLOAD commands (ui_commands.c). */
bool ui_download_run(int id, Tab *t, const char *const *argv, int argc);

/* The tools of a tab (ui_tools.c, docs/plans/m14-compare.md): Compare folders with the sync, Duplicate files and Disk
 * map. A tool shows in place of the folder view of one tab. */
void ui_tools_frame(void);                      /* each frame, before the keys: results, the sync steps */
void ui_tools_quit(void);
bool ui_tools_shown(void);                      /* the active tab shows a tool */
bool ui_tools_map_shown(void);                  /* the active tab shows Tree view (disk map) */
bool ui_tools_dupes_shown(void);                /* the active tab shows Duplicate files */
const char *ui_tools_tab_title(const Tab *t, uint32_t *glyph);   /* the tool in place of the folder of t, for the tab bar (NULL: none) */
/* Selected item in Tree view for Preview/Details/Inspect. Returns false if nothing is selected (or not in Tree). */
bool ui_tools_map_preview(wchar_t *path, int cap, FsEntry *entry_out, bool *is_combined, double *pct_out);
const wchar_t *ui_tools_map_dir(void);          /* currently viewed folder in Tree view, or NULL */
bool ui_tools_map_zoomed_dir(wchar_t *out, int cap); /* zoomed folder inside Tree view (cached), or false */
void ui_tools_view(void);                       /* in place of the folder (ui_main) */
bool ui_tools_map_on(const Tab *t);             /* this tab shows the Tree, also in a pane without the focus */
void ui_tools_map_body(void);                   /* Tree view body inside ui_main (with header, timeline, terminal, dock) */
bool ui_tools_keys(void);                       /* Esc, F5, Backspace; true when one was used */
bool ui_tools_sheet_open(void);
void ui_tools_sheet(void);                      /* with the overlays */
bool ui_tools_compare(Tab *t, const wchar_t *left, const wchar_t *right);
bool ui_tools_dupes(Tab *t, const wchar_t *root);
bool ui_tools_map(Tab *t, const wchar_t *root);
/* The UC_COMPARE, UC_DUPLICATES and UC_DISKMAP commands with full paths (b: the other folder of a compare). */
bool ui_tools_run(int id, Tab *t, const wchar_t *a, const wchar_t *b);

/* The Clean screen (ui_clean.c, docs/plans/m16-clean-screen.md): the runs of ravager.exe, the Undo record of a clean
 * and the feedback. The run object is made on first use. */
void ui_clean_frame(void);                      /* each frame, before the keys: the end of a run, the waiting jobs */
void ui_clean_quit(void);                       /* a clean gets its pipe closed; waits at most 5 s; never a kill */
bool ui_clean_shown(void);                      /* the active tab shows the Clean screen (step 3) */
void ui_clean_view(void);                       /* in place of the folder (step 3) */
bool ui_clean_keys(void);                       /* Esc, F5; true when one was used (step 3) */
void ui_clean_sheet(void);                      /* with the overlays (step 3) */
bool ui_clean_scan(const wchar_t *folder);      /* folder NULL: the PC. False when a run works or it cannot start */
bool ui_clean_dry_run(void);                    /* the dry run of the marked items, for the sheet "Move to Recycle Bin?"
                                                   (true also when it waits for the end of a feedback queue) */
bool ui_clean_confirm(bool admin);                    /* Move: the clean of the items of the dry run that still have a mark
                                                   (it can wait for a queue, as ui_clean_dry_run) */
void ui_clean_stop(void);                       /* Cancel or Stop of a scan, dry run or clean (a queue is not stopped) */
void ui_clean_keep(int item);                   /* Keep: `feedback keep`, and the row goes (an index in the model) */
void ui_clean_always_keep(int item);            /* Always keep: `feedback keep-always`, and the row goes */
void ui_clean_forget(const char *path);         /* Remove in "Kept items": `feedback forget`, then the list again */
void ui_clean_open_list(void);                  /* "Kept items": `feedback list` */
bool ui_clean_problem_text(char *buf, int cap); /* the wording-note text of a failed last run; false when it did not fail */
bool ui_clean_report(bool json, const wchar_t *to);   /* `:clean report`: the shown items as a file in a folder (NULL: asks) */
void ui_clean_level(int level);                 /* the level of the screen (0 Surface to 4 All); saved */
bool ui_clean_safe(const wchar_t *folder, int level, char *why, int cap);   /* `:clean safe|auto` (rules): scan, dry run, clean
                                                   of the safe items that no program uses; false and why when it can't start */
bool ui_clean_open(Tab *t, const wchar_t *folder);   /* `:clean [folder]`: shows the screen in the tab; scans, or shows the last result */
bool ui_clean_page(Tab *t, int page);           /* `:clean windows|apps|startup`: a CleanPage of ui_clean_pc.h, without a scan */
bool ui_clean_on(const Tab *t);                 /* the tab t has the screen */
void ui_clean_close(const Tab *t);              /* hides the screen when the tab t has it (another tool opens there); the model stays */
bool ui_clean_sheet_open(void);                 /* a sheet of the screen is open */

/* The Games view and the Games block of Home (ui_games.c, docs/plans/m23-games.md). ui_tools.c calls the view, as for Clean. */
bool ui_games_open(Tab *t);                     /* `:games`: shows the view in the tab, and looks for the games again */
bool ui_games_add(Tab *t, const wchar_t *dir);  /* a folder with games (NULL asks for it), or a program for the sheet */
bool ui_games_add_by_hand(Tab *t);              /* the sheet that adds one program as a game */
bool ui_games_online_on(void);                  /* the saved switch games.online: covers and details from the Steam store */
void ui_games_online_set(bool on);
bool ui_games_on(const Tab *t);                  /* the tab t has the view */
void ui_games_close(const Tab *t);              /* hides the view when the tab t has it */
bool ui_games_shown(void);                      /* the active tab shows the view */
void ui_games_frame(void);                      /* each frame, before the keys */
void ui_games_view(void);                       /* in place of the folder */
bool ui_games_keys(void);                       /* true when a key was used */
bool ui_games_sheet_open(void);                 /* the menu of a game is open */
void ui_games_sheet(void);                      /* with the overlays */
void ui_games_home(Tab *t, float w);            /* the block of Home; draws nothing when no game is found or the switch is off */
bool ui_games_home_on(void);                    /* the saved switch home.games */
void ui_games_home_set(bool on);
void ui_games_quit(void);

/* ---- the Disks view (ui_disks.c): `:disks`, docs/plans/m23-disk-manager.md ---- */
bool ui_disks_run(int cmd, Tab *t, const char *drive);   /* a UC_DISKS_* command: opens the view or a sheet, and never starts a change */
bool ui_disks_messages(void);                         /* messages about disks while the user does other work (ui_disks_watch.c) */
void ui_disks_set_messages(bool on);
bool ui_disks_guide(Tab *t, const char *word);         /* a guide on the page Tools: "ssd", "failing", "full" or "sale" */
bool ui_disks_where(Tab *t, const wchar_t *file);     /* the sheet that shows the sectors of a file. NULL: the user chooses it */
bool ui_disks_recover_file(Tab *t, const wchar_t *file);               /* lost files in this image */
bool ui_disks_stick(int cmd, Tab *t, const wchar_t *file);                      /* a stick that starts a PC, from this file */
bool ui_disks_on(const Tab *t);                  /* the tab t has the view */
void ui_disks_close(const Tab *t);              /* hides the view when the tab t has it */
bool ui_disks_shown(void);                      /* the active tab shows the view */
void ui_disks_frame(void);                      /* each frame, before the keys */
void ui_disks_view(void);                       /* in place of the folder */
bool ui_disks_keys(void);                       /* true when a key was used */
bool ui_disks_sheet_open(void);
void ui_disks_sheet(void);                      /* with the overlays */
bool ui_disks_busy(void);                       /* a change of a disk is in work: the window must not close */
void ui_disks_window_close(void);               /* asks "Stop and continue later" or "Keep working" */
void ui_disks_quit(void);

/* ui_disks_tasks.c: backup jobs */
void ui_backup_let_go(const wchar_t *drive);                       /* before an eject: closes the backup of this drive that the user looks at */
bool ui_backup_run(const char *name);                              /* starts the job now. A job erases nothing, so a rule can do it */
bool ui_disks_remote(Tab *t, const char *what);                     /* images on a remote location: what NULL, a file of an image, or "get" */
bool ui_backup_shutdown(const char *word);                          /* "Back up, then turn off": word off (also NULL), restart or signout (ui_disks_off.c) */

/* ui_images.c: images, virtual disks and ISO files (the page Images of the Disks view) */
void ui_image_cmd(int cmd, const wchar_t *path);                   /* UC_DISKS_IMAGE, UC_DISKS_IMAGE_OPEN, UC_DISKS_VDISK or UC_DISKS_ISO */
bool ui_is_media(const wchar_t *path);                             /* an ISO or a raw image that a start stick can take */
bool ui_is_image(const wchar_t *path);                             /* a name that can be an image, a virtual disk or an ISO file */
bool ui_images_busy(void);
void ui_images_frame(void);
void ui_images_quit(void);

/* ui_copies.c: copies with a check of each file, and hash files (the page Copy of the Disks view) */
void ui_copy_new(int cmd, const wchar_t *const *paths, int n, const wchar_t *to);     /* the sheet of a new copy: UC_DISKS_COPY, UC_DISKS_CARD or UC_DISKS_MIRROR. to: the target, or NULL */
bool ui_disks_wipe_files(const wchar_t *const *paths, int n);     /* the sheet that erases files. n 0: the user adds them there */
bool ui_copy_hashes(bool make, const wchar_t *path);               /* path: a folder to make a hash file for, or a hash file. NULL: the user chooses */
const char *ui_copies_use_drive(const wchar_t *drive);             /* the copy that runs and needs this drive, or NULL */
bool ui_copies_busy(void);
void ui_copies_frame(void);
void ui_copies_quit(void);
int  ui_copies_panel_cards(void);
bool ui_copies_panel_wanted(void);
void ui_copies_panel(void);                                        /* in the transfer panel */

/* The hex view of a document (ui_hex.c): a window of 4 MB of the file, read-only. */
typedef struct UiHex UiHex;
UiHex   *ui_hex_open(const wchar_t *path, uint32_t uid);   /* NULL and the last error when the file cannot be read */
void     ui_hex_free(UiHex *h);
uint64_t ui_hex_size(const UiHex *h);
bool     ui_hex_draw(UiHex *h);                 /* true: Escape asks to leave the hex view */

/* The large-file view of a document (ui_bigtext.c): the read-only text of a file that is larger than 16 MB or that
 * has a line longer than 32 KB. A worker thread (src/ed/edbig.c) reads the file; the view never waits for it. */
typedef struct UiBig UiBig;
struct EdBigInfo;
enum { UI_BIG_LIST, UI_BIG_FIND, UI_BIG_GOTO };   /* what ui_big_focus gives the focus to */
/* opened_at: the bare_time() of the open of the document (for the time to the first rows). NULL: no memory. */
UiBig *ui_big_open(const wchar_t *path, uint32_t uid, double opened_at);
void   ui_big_free(UiBig *v);                   /* cancels the worker and joins it */
bool   ui_big_info(UiBig *v, struct EdBigInfo *out);
bool   ui_big_binary(UiBig *v);                 /* the first 64 KB are not text: the hex view shows the file */
bool   ui_big_draw(UiBig *v);                   /* true: "Show in hex view" */
void   ui_big_draw_preview(UiBig *v);           /* the lines and the scroll bar only, for the preview pane */
void   ui_big_focus(UiBig *v, int what);
void   ui_big_go(UiBig *v, uint64_t line);      /* shows the line (from 0), now or when the index reaches it */

#endif
