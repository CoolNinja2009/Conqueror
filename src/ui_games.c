/* ui_games.c: the Games view (`:games`) and the Games block of Home (docs/plans/m23-games.md).
 *
 * The view shows in place of the folder of one tab, as the Clean screen does (ui_tools.c calls it). The worker of games_scan.c finds
 * the games; the UI thread owns the list that it takes. GOG and Xbox save no size, so sizes.h calculates it.
 * Conqueror never changes a game: Play and Uninstall open the launcher, Windows or the uninstaller of the game. */
#include "app.h"
#include "ui_seeds.h"
#include "db.h"
#include "games_online.h"
#include "games_play.h"
#include "games_scan.h"
#include "picker.h"
#include "sizes.h"
#include "ui_library.h"
#include "ui_safety.h"
#include "ui_commands.h"
#include "util.h"
#include "plat/plat_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IC_GAME 0xE7FCu
#ifdef _WIN32
#define GAMES_FROM "Games from Steam, Epic Games, GOG and Xbox show up here, and so do folders with games."
#else
#define GAMES_FROM "Games from Steam and folders with games show up here."
#endif
#define ELL "\xE2\x80\xA6"
#define DOT "  \xC2\xB7  "
#define DRIVE_W 110
#define PLAYED_W 120
#define SIZE_W 150
#define ACT_W 112
#define TIME_W 90
#define ID_MAX 3072        /* the id of a game without a launcher is its path */

typedef enum Act { ACT_NONE, ACT_PLAY, ACT_OPEN, ACT_MODS, ACT_SAVES, ACT_TREE, ACT_COPY, ACT_MEASURE, ACT_REMOVE, ACT_EDIT, ACT_HIDE } Act;

static struct {
    bool open;
    uint32_t tab, nav;         /* the tab of the view; it closes when the tab goes or navigates */
    GameList *list;            /* the newest list, NULL before the first scan gives one */
    char *choices;             /* the saved text of games_choice, NULL before the first scan */
    bool again;                /* the choices changed during a scan: one more */
    wchar_t *added;            /* the folder that the user added; its games are counted at the end of the scan */
    double scanned_at;         /* the start of the last scan (bare_time), 0: never */
    bool loaded;               /* the saved sort is read */
    GameSort sort;
    char filter[128];
    wchar_t drive[260];        /* only this drive, "" for all */
    int *order, n_order, cap_order;
    bool stale;                /* the order must be made again */
    GameStore sel_store;       /* the selected game: a new list can have it at a different index */
    char sel_id[ID_MAX];
    int sel_show;              /* not 0: scroll to the selected row. It counts some frames, because the details bar makes the list lower */
    float list_h, list_scroll;
    BareRect sel_rect;
    bool menu;                 /* the right-click menu of a game (menu_store, menu_id) */
    float menu_x, menu_y;
    GameStore menu_store;
    char menu_id[ID_MAX];
    uint64_t frame, menu_frame;
} U;

/* The sheet that adds a game by hand, or changes the name, the cover and the program of a game. */
static struct {
    bool open, add, manual, loose, focus, searched;
    bool ready;                   /* the Enter key that opened the sheet is up */
    char key[ID_MAX], old_name[200], name[200], error[96];
    wchar_t exe[ADDR_MAX], old_exe[ADDR_MAX], dir[ADDR_MAX];
    char picture[ADDR_MAX * 3];   /* the cover that the user chose, "" for the usual one */
    char usual[ADDR_MAX * 3];     /* the cover of the launcher, "" when there is none */
    uint32_t app, old_app;
} E;

/* ---- the list ------------------------------------------------------------------------------------------------ */

/* The folder of CONQUEROR_GAMES_ROOT, or NULL. With it, no launcher and no uninstaller starts. */
static const wchar_t *fake_root(void) {
#ifdef CONQUEROR_DEV_TOOLS
    static wchar_t root[1024];
    static bool read;
    if (!read) { read = true; if (plat_env_get(L"CONQUEROR_GAMES_ROOT", root, countof(root)) <= 0) root[0] = 0; }
    return root[0] ? root : NULL;
#else
    return NULL;
#endif
}

static void scan(void) {
    if (games_running()) return;
    U.again = false;
    if (!U.choices) {
        static char t[65536];
        if (!db_get_text("games.choices", t, sizeof t)) t[0] = 0;
        U.choices = malloc(strlen(t) + 1);
        if (U.choices) strcpy(U.choices, t);
    }
    if (!U.scanned_at) {
        wchar_t state[ADDR_MAX], w[ADDR_MAX];
        db_state_dir(state, ADDR_MAX);
        if (path_join(w, ADDR_MAX, state, L"games")) games_online_start(w, app_wake);
        games_online_set_enabled(db_get_bool("games.online", true));
    }
    U.scanned_at = bare_time() + 0.001;
    games_start(fake_root(), U.choices, app_wake);
}

typedef struct Choice { char kind; const char *key, *value; bool add; char *out; } Choice;

/* On the writer thread, in its transaction: the saved value can have the changes of a different window, so the change goes into it. */
static bool choose_job(sqlite3 *db, void *ctx) {
    Choice *c = ctx;
    sqlite3_stmt *get = NULL, *set = NULL;
    bool ok = sqlite3_prepare_v2(db, "SELECT value FROM settings WHERE key = 'games.choices'", -1, &get, NULL) == SQLITE_OK;
    const int row = ok ? sqlite3_step(get) : SQLITE_ERROR;
    if (row == SQLITE_ROW || row == SQLITE_DONE)
        c->out = games_choose(row == SQLITE_ROW ? (const char *)sqlite3_column_text(get, 0) : NULL, c->kind, c->key, c->value, c->add);
    sqlite3_finalize(get);
    ok = c->out && sqlite3_prepare_v2(db, "INSERT INTO settings (key, value, updated_at) VALUES ('games.choices', ?1, ?2) "
                                          "ON CONFLICT(key) DO UPDATE SET value = excluded.value, updated_at = excluded.updated_at",
                                      -1, &set, NULL) == SQLITE_OK &&
         sqlite3_bind_text(set, 1, c->out, -1, SQLITE_STATIC) == SQLITE_OK && sqlite3_bind_int64(set, 2, db_now()) == SQLITE_OK &&
         sqlite3_step(set) == SQLITE_DONE;
    sqlite3_finalize(set);
    return ok;
}

/* Changes the saved choices (games_choose), and looks again. value NULL: only the key. */
static void choose_key(char kind, const char *key, const char *value, bool add) {
    Choice c = { kind, key, value, add, NULL };
    if (!db_call(choose_job, &c)) {                      /* not saved: the change stays for this run */
        if (!c.out) c.out = games_choose(U.choices, kind, key, value, add);   /* else it has the saved value with the change */
        if (!c.out) return;
        db_set_text("games.choices", c.out);
    }
    free(U.choices);
    U.choices = c.out;
    U.again = true;
}
static void choose(char kind, const wchar_t *path, bool add) {
    char p[ADDR_MAX * 3];
    u8_from_w(p, sizeof p, path, -1);
    choose_key(kind, p, NULL, add);
}

/* What Conqueror saves of a game that it started: "games.played." is the last time, "games.time." the seconds of play. */
static void saved_key(const char *what, const char *key, char *out, size_t cap) {
    uint64_t h = 1469598103934665603ull;
    for (const char *c = key; *c; c++) h = (h ^ (uint8_t)*c) * 1099511628211ull;
    snprintf(out, cap, "games.%s.%016llx", what, (unsigned long long)h);
}

/* The last play and the play time that Conqueror saved. The time of a launcher already has the plays from Conqueror. */
static void add_saved(Game *g) {
    char key[ID_MAX], k[64];
    games_key(g, key, sizeof key);
    saved_key("played", key, k, sizeof k);
    uint64_t t = (uint64_t)db_get_int(k, 0);
    if (t > g->played) g->played = t;
    saved_key("time", key, k, sizeof k);
    uint32_t minutes = (uint32_t)((db_get_int(k, 0) + 59) / 60);
    if (minutes > g->minutes) g->minutes = minutes;
}

/* A game has a new key: its last play and play time go with it. */
static void move_saved(const char *from, const char *to) {
    static const char *const what[] = { "played", "time" };
    for (int i = 0; i < countof(what); i++) {
        char a[64], b[64];
        saved_key(what[i], from, a, sizeof a);
        saved_key(what[i], to, b, sizeof b);
        int64_t v = db_get_int(a, 0);
        if (v) db_set_int(b, v);
    }
}

/* The time that the counter found since the last frame. */
static void count_play(void) {
    char key[ID_MAX], own[ID_MAX], k[64];
    uint32_t seconds;
    while (games_play_take(key, sizeof key, &seconds)) {
        saved_key("time", key, k, sizeof k);
        db_set_int(k, db_get_int(k, 0) + seconds);
        saved_key("played", key, k, sizeof k);
        db_set_int(k, (int64_t)plat_time_now());
        for (int i = 0; U.list && i < U.list->n; i++) {
            games_key(&U.list->v[i], own, sizeof own);
            if (!strcmp(own, key)) { add_saved(&U.list->v[i]); U.stale = true; }
        }
    }
}

static bool below(const wchar_t *path, const wchar_t *dir) {   /* also true for the same folder */
    size_t n = wcslen(dir);
    wchar_t w[ADDR_MAX];
    if (n >= ADDR_MAX || wcslen(path) < n) return false;
    wmemcpy(w, path, n);
    w[n] = 0;
    return !plat_path_cmp(w, dir) && (!path[n] || path[n] == PLAT_SEPC || (n && dir[n - 1] == PLAT_SEPC));
}

/* The scan after "Add folder" ended: tells what is in the folder. A folder without a game is not kept. */
static void added_done(void) {
    int n = 0;
    for (int i = 0; U.list && i < U.list->n; i++) n += below(U.list->v[i].dir, U.added);
    if (n) app_toast(n == 1 ? "Found %d game in that folder." : "Found %d games in that folder.", n);
    else { app_toast("Couldn't find a game in that folder."); choose('+', U.added, false); U.again = false; }
    free(U.added);
    U.added = NULL;
}

/* Scans when the last scan is older than this, and takes the list of the worker. */
static void refresh(double seconds) {
    bool busy = games_running();   /* before games_take: the last list comes before the end */
    GameList *l = games_take();
    if (l) {
        games_free(U.list);
        U.list = l;
        U.stale = true;
        for (int i = 0; i < l->n; i++) add_saved(&l->v[i]);
    }
    if (busy) return;
    if (U.added && !U.again) added_done();
    if (U.again || !U.scanned_at || bare_time() - U.scanned_at > seconds) scan();
}

/* The sizes that no launcher saves: the total of the folder from sizes.h. It reads memory only, and queues what is missing. */
static void measure(void) {
    for (int i = 0; U.list && i < U.list->n; i++) {
        Game *g = &U.list->v[i];
        if (!g->volume || g->offline) continue;
        sizes_want(g->volume, g->file_id, g->dir, sizes_place(g->dir));
        SizeInfo s = sizes_get(g->volume, g->file_id);
        if (s.has_total && (!g->size_known || g->size != s.bytes)) { g->size = s.bytes; g->size_known = true; U.stale = true; }
    }
}

static void make_order(void) {
    int n = U.list ? U.list->n : 0;
    if (n > U.cap_order) {
        int *v = realloc(U.order, (size_t)n * sizeof *v);
        if (!v) return;
        U.order = v;
        U.cap_order = n;
    }
    U.n_order = games_order(U.list, U.sort, U.filter, U.drive, U.order);
    U.stale = false;
}

static Game *game_of(GameStore store, const char *id) {
    int i = id[0] ? games_find(U.list, store, id) : -1;
    return i >= 0 ? &U.list->v[i] : NULL;
}
static Game *selected(void) { return game_of(U.sel_store, U.sel_id); }
static void select_game(const Game *g) {
    U.sel_store = g->store;
    snprintf(U.sel_id, sizeof U.sel_id, "%s", g->id);
}

static void set_sort(GameSort s) { U.sort = s; U.stale = true; db_set_int("games.sort", s); }

/* ---- open and close ------------------------------------------------------------------------------------------- */

bool ui_games_open(Tab *t) {
    if (!t) return false;
    if (!U.loaded) {
        U.loaded = true;
        int64_t s = db_get_int("games.sort", GAME_SORT_SIZE);
        U.sort = s >= 0 && s < GAME_SORTS ? (GameSort)s : GAME_SORT_SIZE;
    }
    if (t == active_tab()) app_show_files();   /* each other full view would hide this one */
    ui_safety_close(t);
    ui_clean_close(t);
    ui_library_close(t);
    ui_disks_close(t);
    ui_seeds_close(t);
    U.open = true;
    U.tab = t->uid;
    U.nav = t->nav;
    U.menu = false;
    U.filter[0] = 0;
    U.drive[0] = 0;
    U.stale = true;
    app_end_edit();
    refresh(5);
    return true;
}

static void close_view(void) { U.open = U.menu = false; }

bool ui_games_on(const Tab *t) { return U.open && t && t->uid == U.tab && t->nav == U.nav; }
void ui_games_close(const Tab *t) { if (ui_games_on(t)) close_view(); }
bool ui_games_shown(void) { return ui_games_on(active_tab()); }

bool ui_games_sheet_open(void) { return U.menu || E.open; }

void ui_games_frame(void) {
    U.frame++;
    count_play();
    if (!U.open) return;
    Tab *t = app_tab_by_uid(U.tab);
    if (!t || t->nav != U.nav) { close_view(); E.open = false; }   /* the tab went, or it opened another folder */
}

void ui_games_quit(void) {
    games_play_quit();
    count_play();
    games_online_quit();
    games_quit();
    games_free(U.list);
    free(U.order);
    free(U.choices);
    free(U.added);
    memset(&U, 0, sizeof U);
}

/* ---- the actions ----------------------------------------------------------------------------------------------- */

static void open_folder(const wchar_t *dir, bool tree) {
    uint32_t a = dir ? plat_attrs(dir) : PLAT_ATTR_INVALID;
    if (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY)) { app_toast("That folder is gone."); return; }
    app_new_tab(LOC_DIR, dir, true);   /* a new tab: the Games view stays in its tab */
    Tab *t = active_tab();
    if (tree && t) ui_cmd_on(UC_DISKMAP, t, &dir, 1);
}

static bool start(const wchar_t *what, const wchar_t *args, const wchar_t *dir) {
    if (fake_root()) {   /* made-up games: show the address and start nothing */
        char a[700], b[900] = "";
        u8_from_w(a, sizeof a, what, -1);
        if (args) u8_from_w(b, sizeof b, args, -1);
        app_toast("Test data: %s %s", a, b);
        return true;
    }
    return plat_ui_shell_open(NULL, what, args, dir, true);
}

static bool can(const Game *g, Act a) {
    switch (a) {
    case ACT_PLAY: return g->play && !g->offline;
    case ACT_OPEN: case ACT_TREE: return !g->offline;
    case ACT_MODS: return g->mods != NULL;
    case ACT_SAVES: return g->saves != NULL;
    case ACT_REMOVE: return g->remove && !g->offline;
    case ACT_MEASURE: return g->volume && !g->size_known;
    case ACT_HIDE: return g->loose;
    case ACT_EDIT: return !g->offline;
    default: return true;
    }
}

static bool online(void) { return db_get_bool("games.online", true); }
bool ui_games_online_on(void) { return online(); }
void ui_games_online_set(bool on) { db_set_bool("games.online", on); games_online_set_enabled(on); }

static void hide(const Game *g) {
    int i = games_find(U.list, g->store, g->id);
    if (g->manual) for (const char *k = "!#@$"; *k; k++) choose_key(*k, g->id, NULL, false);
    else { choose('+', g->dir, false); choose('-', g->dir, true); }
    bool manual = g->manual;
    if (i >= 0) {   /* gone at once; the next scan leaves it out */
        games_free_one(&U.list->v[i]);
        memmove(&U.list->v[i], &U.list->v[i + 1], (size_t)(--U.list->n - i) * sizeof *U.list->v);
        U.stale = true;
    }
    app_toast(manual ? "Removed from Games. Its files stay." : "Removed from Games, and its files stay. Add the folder to show it again.");
}

static void edit_open(const Game *g) {   /* NULL: add a game */
    memset(&E, 0, sizeof E);
    E.open = true;
    E.add = !g;
    E.focus = g != NULL;
    U.menu = false;
    if (!g) return;
    E.manual = g->manual;
    E.loose = g->loose;
    games_key(g, E.key, sizeof E.key);
    snprintf(E.name, sizeof E.name, "%s", g->name);
    snprintf(E.old_name, sizeof E.old_name, "%s", g->name);
    if (g->exe && wcslen(g->exe) < ADDR_MAX) { wcscpy(E.exe, g->exe); wcscpy(E.old_exe, g->exe); }
    if (wcslen(g->dir) < ADDR_MAX) wcscpy(E.dir, g->dir);
    if (g->picture) snprintf(g->own_picture ? E.picture : E.usual, sizeof E.usual, "%s", g->picture);
    if (g->store == GAME_XBOX && !g->own_picture) E.usual[0] = 0;   /* a square logo is no cover */
    E.app = E.old_app = g->app;
}

static void edit_use_program(const wchar_t *exe) {   /* also gives a new game its name */
    if (exe != E.exe) swprintf(E.exe, ADDR_MAX, L"%ls", exe);
    E.error[0] = 0;
    if (!E.add || !path_parent(E.exe, E.dir, ADDR_MAX)) return;
    if (!E.name[0] || !strcmp(E.name, E.old_name)) {   /* the name of the folder, without "bin" and "x64" */
        wchar_t d[ADDR_MAX], up[ADDR_MAX];
        char leaf[800];
        wcscpy(d, E.dir);
        for (int i = 0; i < 4; i++) {
            u8_from_w(leaf, sizeof leaf, path_leaf(d), -1);
            if (!games_part_folder(leaf) || !path_parent(d, up, ADDR_MAX)) break;
            wcscpy(d, up);
        }
        u8_from_w(leaf, sizeof leaf, path_leaf(d), -1);
        games_title(leaf, E.name, sizeof E.name);
        snprintf(E.old_name, sizeof E.old_name, "%s", E.name);
        if (online()) { games_online_search(E.name); E.searched = true; }
    }
    E.focus = true;
}

static void edit_program(void) {
    static const PlatFileType types[] = { { L"Programs", W_WIDE("*" W_EXE) } };
    if (picker_one(E.dir[0] ? E.dir : NULL, false, L"Choose the program that starts the game", types, 1, E.exe, ADDR_MAX)) edit_use_program(E.exe);
}

static void edit_picture(void) {
    static const PlatFileType types[] = { { L"Pictures", L"*.jpg;*.jpeg;*.png;*.webp;*.bmp" } };
    wchar_t w[ADDR_MAX];
    if (picker_one(E.dir[0] ? E.dir : NULL, false, L"Choose a cover", types, 1, w, ADDR_MAX)) u8_from_w(E.picture, sizeof E.picture, w, -1);
}

static void edit_save(void) {
    char exe[ADDR_MAX * 3], number[16];
    for (char *c = E.name; *c; c++) if ((unsigned char)*c < 32) *c = ' ';
    char *name = E.name;
    while (*name == ' ') name++;
    uint32_t a = E.exe[0] ? plat_attrs(E.exe) : PLAT_ATTR_INVALID;
    bool program = a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY);
    if ((E.add || E.manual) && !program) { snprintf(E.error, sizeof E.error, "Choose the program of the game first."); return; }
    if ((E.add || E.manual) && !name[0]) { snprintf(E.error, sizeof E.error, "Enter a name."); E.focus = true; return; }
    u8_from_w(exe, sizeof exe, E.exe, -1);
    if (!U.choices) scan();
    bool moved = E.manual && strcmp(E.key, exe);   /* the program is the key of a game that the user added */
    if (E.add || E.manual) {
        if (moved) {
            for (const char *k = "!#@$"; *k; k++) choose_key(*k, E.key, NULL, false);
            move_saved(E.key, exe);
        }
        snprintf(E.key, sizeof E.key, "%s", exe);
        choose_key('!', E.key, name, true);
        U.sel_store = GAME_FOLDER;
        snprintf(U.sel_id, sizeof U.sel_id, "%s", E.key);
        U.sel_show = 1;
    } else {
        if (strcmp(name, E.old_name)) choose_key('#', E.key, name, name[0] != 0);   /* an empty name gives the usual one */
        if (E.loose && program && plat_path_cmp(E.exe, E.old_exe)) choose_key('=', E.key, exe, true);
    }
    choose_key('@', E.key, E.picture, E.picture[0] != 0);
    snprintf(number, sizeof number, "%u", E.app);
    if (E.app != E.old_app || (moved && E.app)) choose_key('$', E.key, number, E.app != 0);
    if (E.add) app_toast("Added %s to Games.", name);
    E.open = false;
}

/* `:games add` with no folder. */
bool ui_games_add_by_hand(Tab *t) {
    if (!ui_games_shown() && !ui_games_open(t)) return false;
    edit_open(NULL);
    return true;
}

/* `:games add <folder or program>`: dir NULL asks for a folder. A program opens the sheet. */
bool ui_games_add(Tab *t, const wchar_t *dir) {
    wchar_t w[ADDR_MAX], n[ADDR_MAX];
    if (!dir && !shell_pick_folder(NULL, w, ADDR_MAX)) return true;
    uint32_t a = plat_attrs(dir ? dir : w);
    if (dir && a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY) && path_normalize(n, ADDR_MAX, dir)) {   /* a program */
        size_t len = wcslen(n), end = wcslen(W_WIDE(W_EXE));
        if (len <= end || _wcsicmp(n + len - end, W_WIDE(W_EXE))) { app_toast("Choose a program or a folder of games."); return false; }
        if (!ui_games_add_by_hand(t)) return false;
        edit_use_program(n);
        return true;
    }
    if (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY) || !path_normalize(n, ADDR_MAX, dir ? dir : w)) {
        app_toast("Couldn't find that folder.");
        return false;
    }
    if (!ui_games_shown() && !ui_games_open(t)) return false;
    if (!U.choices) scan();
    for (const char *c = U.choices; c && *c; ) {   /* what the user removed below this folder comes back */
        char line[ADDR_MAX * 3];
        size_t k = strcspn(c, "\n");
        snprintf(line, sizeof line, "%.*s", (int)k, c);
        wchar_t p[ADDR_MAX];
        if (line[0] == '-' && w_from_u8(p, ADDR_MAX, line + 1, -1) > 0 && below(p, n)) { choose('-', p, false); c = U.choices; continue; }
        c += k + (c[k] == '\n');
    }
    choose('+', n, true);
    free(U.added);
    U.added = w_dup(n);
    return true;
}

static void act_run(const Game *g, Act a) {
    if (!g || a == ACT_NONE || !can(g, a)) return;
    wchar_t in[ADDR_MAX] = L"";
    char key[ID_MAX], k[64];
    switch (a) {
    case ACT_PLAY:
        /* a program starts in its own folder: many games look for their files there */
        if (g->exe && !g->play_args && !plat_path_cmp(g->play, g->exe) && !path_parent(g->exe, in, ADDR_MAX)) in[0] = 0;
        if (!start(g->play, g->play_args, in[0] ? in : NULL)) {
            if (g->loose) app_toast("Couldn't start %s.", g->name);
            else app_toast("Couldn't open %s. Open it in %s.", g->name, games_store_name(g->store));
            break;
        }
        if (!fake_root()) app_toast("Opening %s" ELL, g->name);
        games_key(g, key, sizeof key);
        saved_key("played", key, k, sizeof k);
        db_set_int(k, (int64_t)plat_time_now());
        /* a program that the user added can be in a folder of many programs: then only the program itself counts */
        games_play_start(key, g->dir, g->manual && g->exe && games_shared_folder(g->dir) ? g->exe : NULL, app_wake);
        { int i = games_find(U.list, g->store, g->id); if (i >= 0) { U.list->v[i].played = plat_time_now(); U.stale = true; } }
        break;
    case ACT_OPEN: open_folder(g->dir, false); break;
    case ACT_MODS: open_folder(g->mods, false); break;
    case ACT_SAVES: open_folder(g->saves, false); break;
    case ACT_TREE: open_folder(g->dir, true); break;
    case ACT_COPY: {
        char p[ADDR_MAX * 3];
        u8_from_w(p, sizeof p, g->dir, -1);
        bare_set_clipboard(p);
        app_toast("Path copied");
        break;
    }
    case ACT_MEASURE: sizes_calculate(g->volume, g->file_id, g->dir); break;
    case ACT_REMOVE:
        if (!start(g->remove, NULL, NULL)) {
            if (g->loose) app_toast("Couldn't open the uninstaller.");
            else app_toast("Couldn't open the uninstaller. Uninstall the game in %s.", games_store_name(g->store));
        } else if (fake_root() || g->loose) break;
        else if (g->store == GAME_EPIC) app_toast("Uninstall the game in the Epic Games library.");
        else if (g->store == GAME_XBOX) app_toast("Uninstall the game in the list of installed apps.");
        break;
    case ACT_EDIT: edit_open(g); break;
    case ACT_HIDE: hide(g); break;
    default: break;
    }
}

static void menu_open(const Game *g, float x, float y) {
    U.menu = true;
    U.menu_x = x;
    U.menu_y = y;
    U.menu_store = g->store;
    snprintf(U.menu_id, sizeof U.menu_id, "%s", g->id);
    U.menu_frame = U.frame;
}

/* ---- drawing helpers ------------------------------------------------------------------------------------------- */

static void text(const char *s, float size, BareColor c, bool strong) {
    char b[1024];
    bare_text(name_for_view(s, b, sizeof b), .font = app.font, .size = size, .weight = strong ? BARE_SEMIBOLD : BARE_REGULAR, .color = c,
              .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
}

static BareColor alpha(BareColor c, int a) { c.a = (uint8_t)a; return c; }

/* What the store knows of a game. facts: also ask for the details. "" in pic: no cover. */
static bool store_facts(const Game *g, bool facts, GameFacts *f, char *pic, size_t cap) {
    char key[ID_MAX];
    games_key(g, key, sizeof key);
    return games_online_get(key, g->name, g->app, facts, f, pic, cap);
}

/* A picture in the shape of a cover (2:3). Without one: the square logo or the icon of the program, else a game controller. */
static void cover_box(const char *picture, const char *logo, const wchar_t *exe, float h, bool faded) {
    float w = (float)(int)(h * 2 / 3 + 0.5f);
    bare_stack(.width = w, .height = h, .radius = L.liquid ? 7.0f : 3.0f, .clip = true, .align = BARE_CENTER, .justify = BARE_CENTER,
               .color = L.track, .passthrough = true, .opacity = faded ? 0.45f : 1.0f) {
        BareImage img = 0;
        int side = h > 100 ? 480 : 240;
        if (picture && picture[0]) {
            img = bare_picture(picture, .width = side * 2 / 3, .height = side, .still = true);
            if (img) bare_box(.width = w, .height = h, .image = img);
        }
        if (!img && logo && logo[0]) {
            img = bare_picture(logo, .width = 128, .height = 128, .still = true);
            if (img) bare_box(.width = w, .height = w, .image = img);
        }
        if (!img && exe && exe[0] && !faded) {   /* not from a drive that is away: this call reads the file */
            img = shell_path_icon(exe, true);
            float side_px = h > 100 ? 64 : w * 0.8f;
            if (img) bare_box(.width = side_px, .height = side_px, .image = img);
        }
        if (!img) ui_icon(IC_GAME, h * 0.32f, L.muted);
    }
}

static void cover(const Game *g, float h) {
    bool logo = g->store == GAME_XBOX && !g->own_picture;
    char pic[ADDR_MAX * 3] = "";
    GameFacts f;
    if (!g->picture || logo) store_facts(g, false, &f, pic, sizeof pic);   /* the store only when the PC has no cover */
    cover_box(g->picture && !logo ? g->picture : pic, logo ? g->picture : NULL, g->exe, h, g->offline);
}

static void size_text(const Game *g, char *out, int cap) {
    out[0] = 0;
    if (g->size_known) { fmt_size(out, cap, g->size); return; }
    if (!g->volume) return;
    SizeInfo s = sizes_get(g->volume, g->file_id);
    if (s.state == SIZE_CALCULATING) snprintf(out, (size_t)cap, "Calculating" ELL);
}

/* The label of a drive: "Local Disk (C:)" when Conqueror knows it, else its root. */
static const Drive *drive_of(const wchar_t *root) {
    static Drive d[DRIVES_MAX];
    int n = shell_drives(d, DRIVES_MAX), i = shell_drive_of(d, n, root);
    return i >= 0 ? &d[i] : NULL;
}
static void drive_short(const wchar_t *root, char *out, int cap) {
    const Drive *d = drive_of(root);
    if (d) { const char *t = shell_drive_tag(d, out, cap); if (t != out) snprintf(out, (size_t)cap, "%s", t); return; }
    u8_from_w(out, cap, root, -1);
    size_t n = strlen(out);
    if (n > 1 && out[n - 1] == PLAT_SEPC) out[n - 1] = 0;
}

static void games_count(char *out, size_t cap, int n) { snprintf(out, cap, n == 1 ? "%d game" : "%d games", n); }

/* ---- the drives ------------------------------------------------------------------------------------------------- */

/* One drive: the space of its games, and a bar with the games (accent), the other files (grey) and the free space. A click shows only
 * the games of this drive. */
static void drive_card(const GameDrive *d, int i, float w) {
    const Drive *disk = d->offline ? NULL : drive_of(d->root);
    char label[160], size[32], count[32], line[160];
    if (disk) snprintf(label, sizeof label, "%s", disk->label);
    else drive_short(d->root, label, sizeof label);
    fmt_size(size, sizeof size, d->bytes);
    games_count(count, sizeof count, d->count);
    if (d->unknown == d->count) snprintf(line, sizeof line, "%s", count);
    else snprintf(line, sizeof line, "%s%s in %s", d->unknown ? "At least " : "", size, count);
    bool on = U.drive[0] && !plat_path_cmp(U.drive, d->root);
    bare_column(.id = BARE_IDI("gm_drive", (uint32_t)i), .width = w, .pad = { 10, 14, 11, 14 }, .gap = 6, .radius = L.liquid ? L.r_card : 6.0f,
                .color = on ? L.accent_soft : L.card, .border = 1, .border_color = on ? L.accent : L.card_border,
                .hover = { .color = on ? L.accent_soft : L.card_hover }, .animate = L.fast, .focusable = true,
                .a11y = { .role = BARE_ROLE_CHECKBOX, .label = label, .value = line, .checked = on, .help = "Show only the games on this drive" }) {
        if (bare_this().clicked) {
            if (on) U.drive[0] = 0;
            else wcscpy(U.drive, d->root);
            U.stale = true;
        }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW, .clip = true) { text(label, L.font, L.text, true); }
            if (d->offline) text("Not connected", 11.5f, L.warn, false);
        }
        bare_row(.width = BARE_GROW, .height = 5, .radius = 2.5f, .color = L.track, .clip = true) {
            if (disk && disk->ready && disk->total) {
                double total = (double)disk->total, used = total - (double)disk->free, games = (double)d->bytes;
                if (games > used) games = used;
                float inner = w - 28;
                bare_box(.width = inner * (float)(games / total), .height = 5, .color = L.accent);
                bare_box(.width = inner * (float)((used - games) / total), .height = 5, .color = alpha(L.muted, 110));
            }
        }
        text(line, 12, L.muted, false);
    }
}

static void drives_bar(float w) {
    GameDrive d[DRIVES_MAX];
    int n = games_drives(U.list, d, DRIVES_MAX);
    if (!n) return;
    float gap = 10, inner = w - 28;
    int cols = (int)((inner + gap) / (200 + gap));
    if (cols < 1) cols = 1;
    if (cols > n) cols = n;
    float cw = (inner - gap * (float)(cols - 1)) / (float)cols;
    if (cw > 300) cw = 300;
    bare_column(.width = BARE_GROW, .pad = { 4, 14, 6, 14 }, .gap = gap, .a11y = { .role = BARE_ROLE_GROUP, .label = "Drives" }) {
        for (int r = 0; r * cols < n; r++)
            bare_row(.width = BARE_GROW, .gap = gap) {
                for (int c = 0; c < cols && r * cols + c < n; c++) drive_card(&d[r * cols + c], r * cols + c, cw);
            }
    }
}

/* ---- the list --------------------------------------------------------------------------------------------------- */

typedef struct Cols { bool drive, played, time, acts; } Cols;

static void head_cell(const char *label, GameSort sort, float w, bool right) {
    bool on = U.sort == sort;
    bare_row(.id = BARE_IDI("gm_head", (uint32_t)sort), .width = w > 0 ? w : BARE_GROW, .height = 26, .gap = 4, .align = BARE_CENTER,
             .justify = right ? BARE_END : BARE_START, .radius = 4, .hover = { .color = L.hover }, .focusable = true,
             .a11y = { .role = BARE_ROLE_RADIO, .label = label, .checked = on, .help = "Sort the list" }) {
        if (bare_this().clicked) set_sort(sort);
        text(label, 12, on ? L.accent : L.muted, on);
        if (on) ui_icon(sort == GAME_SORT_NAME ? IC_CHEVRON_U : IC_CHEVRON_D, 9, L.accent);
    }
}

static void game_row(const Game *g, int k, float row_h, uint64_t largest, Cols c, Act *act, const Game **on) {
    char size[64], played[64], time[32], drive[160], label[500], line[96], key[ID_MAX];
    bool sel = U.sel_id[0] && g->store == U.sel_store && !strcmp(g->id, U.sel_id);
    size_text(g, size, sizeof size);
    games_key(g, key, sizeof key);
    bool runs = games_play_runs(key);
    if (runs) snprintf(played, sizeof played, "Playing now");
    else games_played_text(played, sizeof played, g->played, plat_time_now());
    games_time_text(time, sizeof time, g->minutes);
    drive_short(g->drive, drive, sizeof drive);
    snprintf(line, sizeof line, "%s%s", games_store_name(g->store), g->offline ? DOT "Not connected" : "");
    snprintf(label, sizeof label, "%s, %s, %s%s%s%s%s", g->name, line, size, played[0] ? ", last played " : "", played, time[0] ? ", play time " : "", time);
    bare_row(.id = BARE_IDI("gm_row", (uint32_t)k), .width = BARE_GROW, .height = row_h, .pad = { 0, 14, 0, 10 }, .gap = 12, .align = BARE_CENTER,
             .radius = L.liquid ? 10.0f : 4.0f, .color = sel ? L.sel : BARE_CLEAR, .hover = { .color = sel ? L.sel_hover : L.hover },
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = label, .selected = sel, .index = k + 1, .count = U.n_order }) {
        BareState s = bare_this();
        bool child = false;
        if (sel) U.sel_rect = s.rect;
        cover(g, row_h - 10);
        bare_column(.width = BARE_GROW, .gap = 2, .clip = true) {
            text(g->name, L.font + 0.5f, g->offline ? L.muted : L.text, true);
            text(line, 12, g->offline ? L.warn : L.muted, false);
        }
        if (c.acts) bare_row(.width = ACT_W, .justify = BARE_END, .align = BARE_CENTER, .gap = 2) {
            if (s.hovered || sel) {
                Act a = ACT_NONE;
                if (g->play && ui_icon_button(BARE_IDI("gm_play", (uint32_t)k), IC_PLAY, can(g, ACT_PLAY), "Play").clicked) a = ACT_PLAY;
                if (ui_icon_button(BARE_IDI("gm_open", (uint32_t)k), IC_FOLDER, can(g, ACT_OPEN), "Open folder").clicked) a = ACT_OPEN;
                BareState m = ui_icon_button(BARE_IDI("gm_more", (uint32_t)k), IC_MORE, true, "More");
                if (m.clicked) { select_game(g); menu_open(g, m.rect.x, m.rect.y + m.rect.h + 4); child = true; }
                if (a) { *act = a; *on = g; child = true; }
            }
        }
        if (c.drive) bare_row(.width = DRIVE_W, .clip = true) { text(drive, L.font, L.muted, false); }
        if (c.played) bare_row(.width = PLAYED_W, .clip = true) { text(played, L.font, runs ? L.accent : L.muted, false); }
        if (c.time) bare_row(.width = TIME_W, .clip = true) { text(time, L.font, L.muted, false); }
        bare_column(.width = SIZE_W, .gap = 5, .align = BARE_END) {
            text(size, L.font, g->size_known ? L.text : L.muted, false);
            /* the share of the largest game in the list */
            bare_row(.width = SIZE_W, .height = 4, .radius = 2, .color = L.track, .justify = BARE_END) {
                if (g->size_known && largest)
                    bare_box(.width = SIZE_W * (float)((double)g->size / (double)largest), .height = 4, .radius = 2,
                             .color = g->offline ? L.faint : L.accent);
            }
        }
        if (child) continue;
        if (s.clicked) select_game(g);
        if (s.double_clicked) { *act = ACT_OPEN; *on = g; }   /* as a file list: a double-click opens the folder, it does not start the game */
        if (s.right_clicked) { BareVec2 m = bare_mouse(); select_game(g); menu_open(g, m.x, m.y); }
    }
}

static void empty_text(uint32_t glyph, const char *title, const char *line) {
    bare_column(.width = BARE_GROW, .pad = { 64, 20, 0, 20 }, .gap = 8, .align = BARE_CENTER) {
        ui_icon(glyph, 34, L.faint);
        text(title, 15, L.text, true);
        if (line) text(line, L.font, L.muted, false);
    }
}

static void list_view(float w, Act *act, const Game **on) {
    Cols c = { .drive = w > 640, .played = w > 780, .time = w > 880, .acts = w > 540 };
    float row_h = L.compact ? 52.0f : 66.0f, side = L.liquid ? 6.0f : 4.0f;
    uint64_t largest = 0;
    for (int i = 0; i < U.n_order; i++) if (U.list->v[U.order[i]].size > largest) largest = U.list->v[U.order[i]].size;
    if (U.n_order)
        bare_row(.width = BARE_GROW, .pad = { 0, side + 14, 2, side + 10 }, .gap = 12, .align = BARE_CENTER) {
            head_cell("Name", GAME_SORT_NAME, 0, false);
            if (c.drive) bare_row(.width = DRIVE_W) { text("Drive", 12, L.muted, false); }
            if (c.played) head_cell("Last played", GAME_SORT_PLAYED, PLAYED_W, false);
            if (c.time) head_cell("Play time", GAME_SORT_TIME, TIME_W, false);
            head_cell("Size", GAME_SORT_SIZE, SIZE_W, true);
        }
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    bare_column(.id = BARE_ID("gm_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 4, side, 8, side },
                .a11y = { .role = BARE_ROLE_LIST, .label = "Games" }) {
        BareState ls = bare_this();
        U.list_h = ls.rect.h;
        U.list_scroll = ls.scroll.y;
        if (U.sel_show && U.list_h > row_h) {
            bool found = false;
            for (int k = 0; k < U.n_order; k++) {
                const Game *g = &U.list->v[U.order[k]];
                if (g->store != U.sel_store || strcmp(g->id, U.sel_id)) continue;
                float y = 4 + (float)k * row_h;
                found = true;
                if (++U.sel_show > 5) U.sel_show = 0;
                if (y < U.list_scroll) bare_scroll_to(BARE_ID("gm_list"), -1, y - 4, true);
                else if (y + row_h > U.list_scroll + U.list_h) bare_scroll_to(BARE_ID("gm_list"), -1, y + row_h - U.list_h + 8, true);
                break;
            }
            if (!found && !U.again && !games_running()) U.sel_show = 0;   /* a new game shows up after the scan */
        }
        if (!U.n_order) {
            if (U.list && U.list->n) empty_text(IC_SEARCH, "No games match the search.", NULL);
            else if (games_running() || !U.list) empty_text(IC_GAME, "Looking for games" ELL, NULL);
            else {
                empty_text(IC_GAME, "No games found.", GAMES_FROM);
                bare_row(.width = BARE_GROW, .pad = { 14, 0, 0, 0 }, .justify = BARE_CENTER) {
                    if (ui_button(BARE_ID("gm_add_first"), IC_ADD, "Add game", true, true).clicked) edit_open(NULL);
                }
            }
        }
        bare_visible(k, U.n_order, row_h) { game_row(&U.list->v[U.order[k]], k, row_h, largest, c, act, on); }
    }
}

/* ---- the parts of the view ---------------------------------------------------------------------------------------- */

static void title_bar(void) {
    char sum[96] = "", size[32], count[32];
    if (U.list && U.list->n) {
        uint64_t total = 0;
        for (int i = 0; i < U.list->n; i++) if (U.list->v[i].size_known) total += U.list->v[i].size;
        fmt_size(size, sizeof size, total);
        games_count(count, sizeof count, U.list->n);
        snprintf(sum, sizeof sum, "%s" DOT "%s", count, size);
    }
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .pad = { 8, 10, 4, 14 }) {
        ui_icon(IC_GAME, 18, L.accent);
        text("Games", 16, L.text, true);
        text(sum, 12.5f, L.muted, false);
        bare_box(.width = BARE_GROW);
        if (U.list && U.list->n) {
            BareBox fb = { .padding = 7, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline };
            BareState f = bare_input(U.filter, sizeof U.filter, .id = BARE_ID("gm_filter"), .style = &fb, .width = 210, .caret = L.accent,
                                     .placeholder = "Search games", .label = "Search games");
            if (f.changed) U.stale = true;
        }
        if (U.list && U.list->n && ui_button_named(BARE_ID("gm_add"), IC_ADD, "Add game", "Add a game that is not in the list", true, false).clicked)
            edit_open(NULL);
        if (ui_icon_button(BARE_ID("gm_scan"), IC_REFRESH, !games_running(), "Look for games again (F5)").clicked) scan();
        if (ui_icon_button(BARE_ID("gm_close"), IC_CLOSE, true, "Close (Esc)").clicked) close_view();
    }
}

/* The selected game: its folder and all its actions. */
static void details_bar(float w, Act *act, const Game **on) {
    const Game *g = selected();
    if (!g) return;
    static const struct { Act act; uint32_t glyph; const char *label; } b[] = {
        { ACT_PLAY, IC_PLAY, "Play" }, { ACT_OPEN, IC_FOLDER, "Open folder" }, { ACT_MODS, 0xE90F /* Repair */, "Mods folder" },
        { ACT_SAVES, 0xE74E /* Save */, "Saved games" }, { ACT_TREE, IC_TILES, "Show in Tree" }, { ACT_EDIT, IC_RENAME, "Edit" },
        { ACT_REMOVE, IC_DELETE, "Uninstall" } };
    char path[ADDR_MAX * 3];
    u8_for_view(path, sizeof path, g->dir);
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    bare_column(.id = BARE_ID("gm_details"), .width = BARE_GROW, .pad = { 9, 14, 11, 14 }, .gap = 8,
                .a11y = { .role = BARE_ROLE_GROUP, .label = g->name }) {
        GameFacts f = { 0 };
        char pic[ADDR_MAX * 3], line[320], time[32];
        store_facts(g, true, &f, pic, sizeof pic);
        games_time_text(time, sizeof time, g->minutes);
        int n = 0;
        line[0] = 0;
        if (f.developer[0]) n += snprintf(line + n, sizeof line - (size_t)n, "%s", f.developer);
        if (f.year) n += snprintf(line + n, sizeof line - (size_t)n, "%s%d", n ? DOT : "", f.year);
        if (time[0]) snprintf(line + n, sizeof line - (size_t)n, "%s%s of play", n ? DOT : "", time);
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .clip = true) {
            text(g->name, L.font, L.text, true);
            text(line, 12, L.text, false);
            bare_row(.width = BARE_GROW, .clip = true) { text(path, 12, L.muted, false); }   /* only the path gets shorter */
        }
        if (f.about[0] && app.win.y > 620)
            bare_text(f.about, .font = app.font, .size = 12.5f, .color = L.muted, .max_lines = 2, .ellipsis = true, .shadow = L.text_shadow);
        int shown = 0;
        if (g->offline) text("Connect the drive to use this game.", L.font, L.muted, false);
        else bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            for (int i = 0; i < countof(b); i++) {
                if (!can(g, b[i].act)) continue;   /* mods and saved games show only when their folder is there */
                if (w < 760 && ++shown > 3) continue;
                if (ui_button(BARE_IDI("gm_act", (uint32_t)i), b[i].glyph, b[i].label, true, b[i].act == ACT_PLAY).clicked) { *act = b[i].act; *on = g; }
            }
            if (w < 760) {
                BareState m = ui_icon_button(BARE_ID("gm_act_more"), IC_MORE, true, "More");
                if (m.clicked) menu_open(g, m.rect.x, m.rect.y);
            }
        }
    }
}

static void body(void) {
    refresh(300);
    measure();
    if (U.stale) make_order();
    float w = bare_this().rect.w;
    if (w < 200) w = app.win.x - 300;
    Act act = ACT_NONE;
    const Game *on = NULL;
    title_bar();
    if (U.stale) make_order();   /* the search text changed */
    drives_bar(w);
    if (U.stale) make_order();   /* a drive was selected */
    list_view(w, &act, &on);
    details_bar(w, &act, &on);
    act_run(on, act);   /* at the end: it can open a tab */
}

void ui_games_view(void) {
    if (!L.liquid) {
        bare_column(.id = BARE_ID("games_ws"), .width = BARE_GROW, .height = BARE_GROW, .color = L.panel,
                    .a11y = { .role = BARE_ROLE_PANE, .label = "Games" }) { body(); }
        return;
    }
    bare_column(.id = BARE_ID("games_ws"), .width = BARE_GROW, .height = BARE_GROW, .radius = L.radius, .clip = true, .glass = L.glass_panel,
                .color = L.panel, .border = 1, .border_color = L.panel_edge, .shadow = L.panel_shadow, .animate = L.panel_anim,
                .pad = { 6, 4, 4, 4 }, .a11y = { .role = BARE_ROLE_PANE, .label = "Games" }) { body(); }
}

/* ---- the keys ------------------------------------------------------------------------------------------------------ */

static void move(int step, bool edge) {
    if (U.stale) make_order();   /* the Home block of the other pane can have a new, shorter list */
    if (!U.n_order) return;
    int at = -1;
    for (int k = 0; k < U.n_order; k++) {
        const Game *g = &U.list->v[U.order[k]];
        if (g->store == U.sel_store && !strcmp(g->id, U.sel_id)) at = k;
    }
    int to = edge ? (step < 0 ? 0 : U.n_order - 1) : at < 0 ? 0 : at + step;
    if (to < 0) to = 0;
    if (to >= U.n_order) to = U.n_order - 1;
    select_game(&U.list->v[U.order[to]]);
    U.sel_show = 1;
}

/* True when a key was used. The search field keeps its own keys. */
bool ui_games_keys(void) {
    if (!ui_games_shown() || U.menu) return false;
    bool ctrl = bare_key_down(BARE_KEY_CTRL), shift = bare_key_down(BARE_KEY_SHIFT);
    bool typing = bare_focused() == BARE_ID("gm_filter");
    if (bare_key_pressed(BARE_KEY_ESCAPE)) {
        if (U.filter[0]) { U.filter[0] = 0; U.stale = true; }
        else if (typing) bare_focus(0);
        else close_view();
        return true;
    }
    if (bare_key_pressed(BARE_KEY_F5)) { scan(); return true; }
    if (ctrl && bare_key_pressed(BARE_KEY_F)) { bare_focus(BARE_ID("gm_filter")); return true; }
    if (bare_key_pressed(BARE_KEY_DOWN)) { if (typing) bare_focus(0); move(1, false); return true; }
    if (typing) return true;
    int page = (int)(U.list_h / (L.compact ? 52 : 66)) - 1;
    if (page < 1) page = 1;
    if (bare_key_pressed(BARE_KEY_UP)) { move(-1, false); return true; }
    if (bare_key_pressed(BARE_KEY_PAGE_DOWN)) { move(page, false); return true; }
    if (bare_key_pressed(BARE_KEY_PAGE_UP)) { move(-page, false); return true; }
    if (bare_key_pressed(BARE_KEY_HOME)) { move(-1, true); return true; }
    if (bare_key_pressed(BARE_KEY_END)) { move(1, true); return true; }
    const Game *g = selected();
    if (!g) return false;
    if (bare_key_pressed(BARE_KEY_ENTER) && !bare_focused()) { act_run(g, ACT_OPEN); return true; }   /* a button with the focus takes Enter */
    if (ctrl && bare_key_pressed(BARE_KEY_C)) { act_run(g, ACT_COPY); return true; }
    if ((shift && bare_key_pressed(BARE_KEY_F10)) || ui_menu_key()) {
        menu_open(g, U.sel_rect.x + 60, U.sel_rect.y + U.sel_rect.h - 6);
        return true;
    }
    return false;
}

/* ---- the menu ------------------------------------------------------------------------------------------------------ */

static void label(const char *s) { text(s, 12, L.muted, false); }

static void edit_sheet(void) {
    float cover_h = 210;
    bare_stack(.id = BARE_ID("gm_edit_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = E.add ? "Add a game" : "Edit the game" }, .align = BARE_CENTER,
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110))
        bare_column(.id = BARE_ID("gm_edit"), .width = app.win.x < 664 ? app.win.x - 24 : 640, .padding = 22, .gap = 14, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1,
                    .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            bare_row(.gap = 10, .align = BARE_CENTER) {
                ui_icon(IC_GAME, 18, L.accent);
                text(E.add ? "Add a game" : "Edit the game", 17, L.text, true);
            }
            bare_row(.width = BARE_GROW, .gap = 18, .align = BARE_START) {
                bare_column(.gap = 8, .align = BARE_CENTER) {
                    char pic[ADDR_MAX * 3] = "";
                    GameFacts f;
                    if (!E.picture[0] && (!E.usual[0] || E.app != E.old_app) && E.name[0] && (!E.add || E.app))
                        games_online_get("?edit", E.name, E.app, false, &f, pic, sizeof pic);   /* its own key: the list asks for the game too */
                    cover_box(E.picture[0] ? E.picture : pic[0] ? pic : E.usual, NULL, E.exe, cover_h, false);
                    if (ui_button(BARE_ID("gm_edit_pic"), 0, "Choose cover", true, false).clicked) edit_picture();
                    if (E.picture[0] && ui_button(BARE_ID("gm_edit_nopic"), 0, "Reset cover", true, false).clicked) E.picture[0] = 0;
                }
                bare_column(.width = BARE_GROW, .gap = 8) {
                    if (E.add || E.loose) {
                        char p[ADDR_MAX * 3];
                        u8_for_view(p, sizeof p, E.exe[0] ? path_leaf(E.exe) : L"");
                        label("Program");
                        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                            bare_row(.width = BARE_GROW, .clip = true) { text(p[0] ? p : "No program yet", L.font, p[0] ? L.text : L.faint, false); }
                            if (ui_button(BARE_ID("gm_edit_exe"), IC_FOLDER, p[0] ? "Change" : "Choose program", true, !p[0]).clicked) edit_program();
                        }
                    }
                    label("Name");
                    BareBox box = { .padding = 8, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.field_border };
                    if (E.focus) { E.focus = false; bare_focus(BARE_ID("gm_edit_name")); bare_edit(BARE_ID("gm_edit_name"), BARE_EDIT_SELECT_ALL); }
                    bool find = false, save = false;
                    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                        BareState n = bare_input(E.name, sizeof E.name, .id = BARE_ID("gm_edit_name"), .style = &box, .width = BARE_GROW,
                                                 .caret = L.accent, .placeholder = "Name of the game", .label = "Name of the game");
                        if (n.changed) E.error[0] = 0;
                        if (!bare_key_down(BARE_KEY_ENTER)) E.ready = true;
                        save = n.submitted && E.ready;
                        if (online() && ui_button(BARE_ID("gm_edit_find"), IC_SEARCH, "Find online", E.name[0] != 0, false).clicked) find = true;
                    }
                    if (find) { games_online_search(E.name); E.searched = true; }
                    if (E.searched) {
                        GameHit hits[6];
                        int state, k = games_online_results(hits, countof(hits), &state);
                        label(state == 1 ? "Looking in the Steam store" ELL : state == 3 ? "The Steam store didn't answer. Try again later."
                              : k ? "Choose the game for its cover and details:" : "No game with that name in the Steam store.");
                        bare_column(.width = BARE_GROW, .gap = 2, .a11y = { .role = BARE_ROLE_LIST, .label = "Results" }) {
                            for (int i = 0; i < k; i++) {
                                bool on = E.app == hits[i].app;
                                bare_row(.id = BARE_IDI("gm_hit", (uint32_t)i), .width = BARE_GROW, .height = 28, .pad = { 0, 10, 0, 10 }, .gap = 8,
                                         .align = BARE_CENTER, .radius = L.liquid ? 9.0f : 4.0f, .color = on ? L.sel : BARE_CLEAR,
                                         .hover = { .color = on ? L.sel_hover : L.hover }, .focusable = true,
                                         .a11y = { .role = BARE_ROLE_RADIO, .label = hits[i].name, .checked = on }) {
                                    if (bare_this().clicked) {
                                        E.app = hits[i].app;
                                        E.picture[0] = 0;
                                        if (E.add || E.loose) snprintf(E.name, sizeof E.name, "%s", hits[i].name);
                                    }
                                    bare_row(.width = BARE_GROW, .clip = true) { text(hits[i].name, L.font, L.text, on); }
                                    if (on) ui_icon(IC_CHECK, 12, L.accent);
                                }
                            }
                        }
                    }
                    if (E.error[0]) text(E.error, L.font, L.danger, false);
                    if (save) edit_save();
                }
            }
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                bool folder = E.add && ui_button(BARE_ID("gm_edit_folder"), IC_FOLDER, "Add a folder", true, false).clicked;
                bare_box(.width = BARE_GROW);
                if (ui_button(BARE_ID("gm_edit_cancel"), 0, "Cancel", true, false).clicked) E.open = false;
                if (ui_button(BARE_ID("gm_edit_ok"), 0, E.add ? "Add" : "Save", true, true).clicked) edit_save();
                if (folder) { E.open = false; ui_games_add(active_tab(), NULL); }
            }
        }
}

void ui_games_sheet(void) {
    static bool was_down;
    bool down = bare_key_down(BARE_KEY_ESCAPE), esc = down && !was_down;
    was_down = down;
    if (E.open) {
        if (esc) E.open = false;
        else edit_sheet();
        return;
    }
    if (!U.menu) return;
    const Game *g = game_of(U.menu_store, U.menu_id);
    if (esc || !g) { U.menu = false; return; }
    if (U.frame != U.menu_frame) {
        BareState c = bare_box(.id = BARE_ID("gm_menu_catcher"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW);
        if (c.clicked || c.right_clicked) { U.menu = false; return; }
    }
    static const struct { Act act; const char *label; bool line; } rows[] = {
        { ACT_PLAY, "Play" }, { ACT_OPEN, "Open folder", true }, { ACT_MODS, "Open the mods folder" }, { ACT_SAVES, "Open the saved games folder" },
        { ACT_TREE, "Show in Tree" }, { ACT_MEASURE, "Calculate size" }, { ACT_COPY, "Copy path" },
        { ACT_EDIT, "Edit" ELL, true }, { ACT_HIDE, "Remove from Games" }, { ACT_REMOVE, "Uninstall", true } };
    int n = 0, lines = 0;
    for (int i = 0; i < countof(rows); i++) if (can(g, rows[i].act)) { n++; lines += rows[i].line; }
    float w = 260, h = (float)(n * 30 + lines + 12), x = U.menu_x, y = U.menu_y;
    if (x > app.win.x - 8 - w) x = app.win.x - 8 - w;
    if (y > app.win.y - 8 - h) y = app.win.y - 8 - h;
    if (x < 8) x = 8;
    if (y < 8) y = 8;
    Act pick = ACT_NONE;
    bare_column(.id = BARE_ID("gm_menu"), .position = BARE_ABSOLUTE, .x = x, .y = y, .width = w, .padding = 6,
                .radius = L.liquid ? 18.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge, .shadow = L.float_shadow,
                .a11y = { .role = BARE_ROLE_MENU, .label = g->name }) {
        for (int i = 0; i < countof(rows); i++) {
            if (!can(g, rows[i].act)) continue;
            if (rows[i].line) bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline, .passthrough = true);
            bare_row(.id = BARE_IDI("gm_menu_row", (uint32_t)i), .width = BARE_GROW, .height = 30, .pad = { 0, 14, 0, 14 }, .align = BARE_CENTER,
                     .radius = L.liquid ? 10.0f : 4.0f, .hover = { .color = L.hover }, .animate = L.fast,
                     .a11y = { .role = BARE_ROLE_MENU_ITEM, .label = rows[i].label }) {
                if (bare_this().clicked) pick = rows[i].act;
                text(rows[i].label, L.font, L.text, false);
            }
        }
    }
    if (!pick) return;
    U.menu = false;
    act_run(g, pick);
}

/* ---- Home --------------------------------------------------------------------------------------------------------- */

bool ui_games_home_on(void) { return db_get_bool("home.games", true); }
void ui_games_home_set(bool on) { db_set_bool("home.games", on); }

static void home_tile(Tab *t, const Game *g, int i, float w, bool by_played, Act *act, const Game **on) {
    BareId id = BARE_IDI("gm_home", (uint32_t)(ui_pane * 16u) + (uint32_t)i);
    bool ring = ui_nav_page_ring(id);
    char line[64];
    if (by_played) games_played_text(line, sizeof line, g->played, plat_time_now());
    else size_text(g, line, sizeof line);
    bare_row(.id = id, .width = w, .height = 76, .pad = { 0, 10, 0, 8 }, .gap = 12, .align = BARE_CENTER,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = g->name, .value = line, .focused = ring },
             .radius = L.liquid ? L.r_card : 6.0f, .color = L.card, .border = ring ? 2.0f : 1.0f, .border_color = ring ? L.accent : L.card_border,
             .hover = { .color = L.card_hover, .offset = { 0, L.liquid ? -1.5f : 0 } }, .press = { .scale = 0.985f }, .animate = L.ui) {
        BareState s = bare_this();
        NavState ns = ui_nav_page(id, s.rect);
        bool child = false;
        cover(g, 60);
        bare_column(.width = BARE_GROW, .gap = 3, .clip = true) {
            text(g->name, L.font, L.text, true);
            text(line, 11.5f, L.muted, false);
        }
        if (s.hovered && can(g, ACT_PLAY) &&
            ui_icon_button(BARE_IDI("gm_home_play", (uint32_t)(ui_pane * 16u) + (uint32_t)i), IC_PLAY, true, "Play").clicked) {
            *act = ACT_PLAY;
            *on = g;
            child = true;
        }
        if (!child && (s.clicked || ns.activate) && ui_games_open(t)) { select_game(g); U.sel_show = 1; }   /* the view, with this game selected */
        if (!child && (s.right_clicked || ns.menu)) { BareVec2 m = bare_mouse(); menu_open(g, ns.menu ? s.rect.x + 40 : m.x, ns.menu ? s.rect.y + 40 : m.y); }
    }
}

void ui_games_home(Tab *t, float w) {
    if (picker_active() || !ui_games_home_on()) return;
    refresh(300);
    int v[4];
    bool by_played;
    int n = games_home(U.list, v, countof(v), &by_played);
    if (U.list && !by_played) { measure(); n = games_home(U.list, v, countof(v), &by_played); }   /* the largest: also the games with no saved size */
    if (!n) return;
    float gap = 10;
    int cols = (int)((w + gap) / (210 + gap));
    cols = cols >= 4 ? 4 : cols >= 2 ? 2 : 1;
    float cw = (w - gap * (float)(cols - 1)) / (float)cols;
    Act act = ACT_NONE;
    const Game *on = NULL;
    bare_column(.width = BARE_GROW, .gap = 12, .a11y = { .role = BARE_ROLE_LIST, .label = "Games" }) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
            bare_column(.width = BARE_GROW) { ui_section(NULL, "Games"); }
            if (ui_button_named(BARE_IDI("gm_home_all", ui_pane), 0, "Show all", "Show all games", true, false).clicked) ui_cmd_click(UC_GAMES, t);
        }
        for (int r = 0; r * cols < n; r++)
            bare_row(.width = BARE_GROW, .gap = gap) {
                for (int c = 0; c < cols && r * cols + c < n; c++) home_tile(t, &U.list->v[v[r * cols + c]], r * cols + c, cw, by_played, &act, &on);
            }
    }
    act_run(on, act);
}
