/* ui_plugins.c: plugins in the app (ui_plugins.h; docs/plans/m14-workspaces.md, section 3), and :portable.
 *
 * Load: the plugin folder is <state folder>\plugins (next to state.db, so portable mode moves it too). plugins_load
 * reads all files one time and keeps the bytes. The commands of the plugins that run are registered with
 * cmd_register_extra. A change in the folder gives a reload one second later.
 *
 * Runs: a column runs one time for each complete folder listing (its key is the tab, its navigation and the count of
 * items), a previewer one time for each file, a sidebar section at each load. They run with no_commands, so they can
 * read but not change files. A plugin command goes to ui_rules_run_plugin: the dry run, the command calls and the
 * run log of a rule. */
#include "plat/plat_text.h"
#include "ui_plugins.h"
#include "ui_commands.h"
#include "ui_rules.h"
#include "rules_engine.h"
#include "plugins.h"
#include "portable.h"
#include "script.h"
#include "cmd.h"
#include "db.h"
#include "plat/plat_watch.h"
#include "plat/plat_sync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFS_MAX       (PLUGIN_MAX * PLUGIN_CMD_MAX)
#define CACHE_MAX      16      /* column results that are kept */
#define SHOWN_COLS     8       /* plugin columns in one view, at most */
#define COL_ITEMS      5000    /* items that a column script gets */
#define REFRESH_WAIT   2.0     /* seconds between the runs of a column for refreshes of one folder */
#define PREVIEW_SHOW   (64 * 1024)
#define REVIEW_SHOW    (64 * 1024)   /* bytes of each file that the review sheet shows */
#define RUN_TIME_MS    2000
#define RUN_MEMORY_MB  32

/* ---- the state ---------------------------------------------------------------------------------------------------- */

typedef struct Cell { char *name, *text; } Cell;

typedef struct ColCache {
    bool used;
    uint32_t uid, nav;
    int count;
    const void *list;             /* the listing of the last run: a refresh makes a new one (only compared) */
    double started;
    char pid[PLUGIN_ID_MAX], digest[65];
    int col;
    Script *run;
    char err[200];
    Cell *cells;
    int ncells;
    uint64_t touched;
} ColCache;

typedef struct SideRun {
    char pid[PLUGIN_ID_MAX];
    int side;
    char label[61];
    Script *run;
    char **labels, **paths;
    int n;
} SideRun;

static struct {
    bool loaded;
    wchar_t folder[ADDR_MAX];
    CmdDef defs[DEFS_MAX];
    struct { char pid[PLUGIN_ID_MAX]; int cmd; } map[DEFS_MAX];
    int ndefs;
    PlatWatch *watch;
    double reload_at;             /* 0: none */
    uint64_t frame;
    ColCache cc[CACHE_MAX];
    SideRun side[PLUGIN_MAX * PLUGIN_SIDE_MAX];
    int nside;
    /* the previewer */
    struct {
        wchar_t path[ADDR_MAX];
        char pid[PLUGIN_ID_MAX], digest[65];
        Script *run;
        bool done;
        uint64_t shown;           /* the frame that showed it last */
        char err[200];
        char *text;
        int *lines, nlines;
    } pv;
} P;

/* The sheets: the list of plugins, and the review of one plugin. */
static struct {
    bool open;
    char review[PLUGIN_ID_MAX];   /* "" : the list */
    char digest[65];              /* the digest that the review shows */
    bool from_list;
    char *text;                   /* the files as lines */
    int *lines, nlines;
    unsigned char *head;          /* 1: a line is the name of a file */
} S;

static void wake(void *ctx) { (void)ctx; app_wake(); }
static BareColor with_alpha_c(BareColor c, int a) { c.a = (uint8_t)a; return c; }

/* ---- small helpers ------------------------------------------------------------------------------------------------- */

static const char *ext_of(const char *name) {
    const char *dot = strrchr(name, '.'), *sep = strrchr(name, PLAT_SEPC);
    if (!dot || (sep && dot < sep) || dot == name) return "";
    return dot + 1;
}

static const char *base_of(const char *path) {
    const char *a = strrchr(path, PLAT_SEPC), *b = strrchr(path, '/');
    const char *s = a > b ? a : b;
    return s ? s + 1 : path;
}

/* Text as lines for bare_visible: tabs become four spaces and each line ends in NUL. The review sheet must not hide
 * code: Lua starts a new line at a CR without a LF, and text after a NUL byte does not show. So such a CR ends the
 * line here too, and a NUL byte becomes <NUL>. */
static bool split_lines(const char *in, size_t len, char **text, int **lines, int *nlines) {
    size_t more = 0, nl = 1;
    for (size_t i = 0; i < len; i++) {
        if (in[i] == '\t') more += 3;
        if (!in[i]) more += 4;
        if (in[i] == '\n' || in[i] == '\r') nl++;
    }
    char *t = malloc(len + more + 1);
    int *l = malloc(nl * sizeof *l);
    if (!t || !l) { free(t); free(l); return false; }
    size_t k = 0;
    int n = 0;
    l[n++] = 0;
    for (size_t i = 0; i < len; i++) {
        char c = in[i];
        if (c == '\r') {
            if ((i + 1 < len && in[i + 1] == '\n') || (i && in[i - 1] == '\n')) continue;
            c = '\n';
        }
        if (!c) { memcpy(t + k, "<NUL>", 5); k += 5; continue; }
        if (c == '\t') { memcpy(t + k, "    ", 4); k += 4; continue; }
        if (c == '\n') { t[k++] = 0; l[n++] = (int)k; continue; }
        t[k++] = c;
    }
    t[k] = 0;
    *text = t;
    *lines = l;
    *nlines = n;
    return true;
}

static ScriptStart run_spec(const Plugin *p, const char *script, const char *trigger, const char *const *paths, int n) {
    ScriptStart s = { 0 };
    s.name = script;
    s.text = plugins_script(p, script, &s.len);
    s.rule = p->id;
    s.trigger = trigger;
    s.paths = paths;
    s.npaths = n;
    s.no_commands = true;
    s.limits.time_ms = RUN_TIME_MS;
    s.limits.memory_mb = RUN_MEMORY_MB;
    s.wake = wake;
    return s;
}

/* The state of a run: true when it ended (it is freed then, and ok tells whether it gave its pairs). */
static bool run_ended(Script **run, bool *ok, char *err, int cap) {
    const ScriptCall *call = NULL;
    ScriptState st = script_poll(*run, &call);
    if (st == SCRIPT_CALL) {   /* no_commands answers in the script; a call here is refused all the same */
        ScriptAnswer a = { .ok = false };
        snprintf(a.message, sizeof a.message, "A plugin column, previewer or sidebar section can't run commands.");
        script_answer(*run, &a);
        return false;
    }
    if (st == SCRIPT_RUNNING) {
        if (script_overdue(*run)) {
            script_free(*run);
            *run = NULL;
            *ok = false;
            snprintf(err, (size_t)cap, "The script didn't stop in time.");
            return true;
        }
        return false;
    }
    *ok = st == SCRIPT_DONE;
    if (!*ok) snprintf(err, (size_t)cap, "%s", script_error(*run));
    return true;
}

/* ---- columns ------------------------------------------------------------------------------------------------------ */

static void cache_clear(ColCache *c) {
    if (c->run) script_free(c->run);
    for (int i = 0; i < c->ncells; i++) { free(c->cells[i].name); free(c->cells[i].text); }
    free(c->cells);
    memset(c, 0, sizeof *c);
}

static int cell_cmp(const void *a, const void *b) { return _stricmp(((const Cell *)a)->name, ((const Cell *)b)->name); }

static bool col_view(const Tab *t) {
    return t && t->kind == LOC_DIR && !t->arc && !t->remote && !tab_searching(t) && t->list && t->mode == VIEW_DETAILS;
}

typedef struct Shown { const Plugin *p; int col; ColCache *c; } Shown;

static ColCache *cache_for(Tab *t, const Plugin *p, int col) {
    int count = t->snap.count;
    ColCache *old = NULL;
    for (int i = 0; i < CACHE_MAX; i++) {
        ColCache *c = &P.cc[i];
        if (c->used && c->uid == t->uid && c->col == col && !strcmp(c->pid, p->id) && !strcmp(c->digest, p->digest)) {
            if (c->nav == t->nav && c->count == count) {
                c->touched = P.frame;
                /* a refresh of the folder, for example after a rename: again, but not for each write in a busy folder */
                double wait = c->list == t->list ? 0 : c->started + REFRESH_WAIT - bare_time();
                if (c->list == t->list || c->run) return c;
                if (wait > 0) { bare_wake_in((float)wait + 0.05f); return c; }
            }
            old = c;   /* the same column of an earlier listing: it shows until the new run ends */
        }
    }
    if (t->snap.status != FS_READY) return old;
    if (old && old->run) return old;   /* one run for each column and tab */
    ColCache *c = old;
    if (!c)
        for (int i = 0; i < CACHE_MAX; i++)
            if (!P.cc[i].used || (!c || P.cc[i].touched < c->touched)) { c = &P.cc[i]; if (!c->used) break; }
    /* the run gets the full paths of the listing */
    int n = count < COL_ITEMS ? count : COL_ITEMS;
    char **paths = calloc((size_t)(n ? n : 1), sizeof *paths);
    if (!paths) return old;
    int k = 0;
    wchar_t w[ADDR_MAX];
    for (int i = 0; i < n; i++) {
        const FsEntry *e = fs_at(t->list, &t->snap, i);
        if (!e) continue;
        tab_entry_path(t, e, w, ADDR_MAX);
        char *u = malloc(ADDR_MAX * 3);
        if (!u) break;
        u8_from_w(u, ADDR_MAX * 3, w, -1);
        paths[k++] = u;
    }
    ScriptStart s = run_spec(p, p->col[col].script, "column", (const char *const *)paths, k);
    Script *run = s.text ? script_start(&s) : NULL;
    for (int i = 0; i < k; i++) free(paths[i]);
    free(paths);
    if (c == old) {   /* keep the old cells until the run ends */
        c->run = run;
        c->nav = t->nav;
        c->count = count;
        c->list = t->list;
        c->started = bare_time();
        c->touched = P.frame;
        if (!run) snprintf(c->err, sizeof c->err, "The script didn't start.");
        return c;
    }
    cache_clear(c);
    c->used = true;
    c->uid = t->uid;
    c->nav = t->nav;
    c->count = count;
    c->col = col;
    snprintf(c->pid, sizeof c->pid, "%s", p->id);
    snprintf(c->digest, sizeof c->digest, "%s", p->digest);
    c->run = run;
    c->list = t->list;
    c->started = bare_time();
    c->touched = P.frame;
    if (!run) snprintf(c->err, sizeof c->err, "The script didn't start.");
    return c;
}

static void cache_done(ColCache *c) {
    bool ok = false;
    if (!run_ended(&c->run, &ok, c->err, (int)sizeof c->err)) return;
    for (int i = 0; i < c->ncells; i++) { free(c->cells[i].name); free(c->cells[i].text); }
    free(c->cells);
    c->cells = NULL;
    c->ncells = 0;
    if (c->run) {
        const char *key, *val;
        int n = script_output(c->run, 0, &key, &val);
        if (ok && n > 0 && (c->cells = calloc((size_t)n, sizeof *c->cells)) != NULL) {
            for (int i = 0; i < n; i++) {
                if (script_output(c->run, i, &key, &val) <= 0 || !key || !val) continue;
                Cell *cl = &c->cells[c->ncells];
                cl->name = _strdup(base_of(key));
                cl->text = _strdup(val);
                if (cl->name && cl->text) c->ncells++;
                else { free(cl->name); free(cl->text); }
            }
            qsort(c->cells, (size_t)c->ncells, sizeof *c->cells, cell_cmp);
        }
        script_free(c->run);
        c->run = NULL;
    }
    if (ok) c->err[0] = 0;
    bare_wake();
}

static int shown_columns(Tab *t, Shown *out) {
    if (!col_view(t)) return 0;
    int n = 0;
    for (int i = 0; i < plugins_count() && n < SHOWN_COLS; i++) {
        const Plugin *p = plugins_at(i);
        if (!plugins_runs(p)) continue;
        for (int c = 0; c < p->ncol && n < SHOWN_COLS; c++) out[n++] = (Shown){ p, c, NULL };
    }
    return n;
}

void ui_plugins_header(Tab *t) {
    Shown s[SHOWN_COLS];
    int n = shown_columns(t, s);
    for (int i = 0; i < n; i++) {
        const PluginColumn *col = &s[i].p->col[s[i].col];
        ColCache *c = cache_for(t, s[i].p, s[i].col);
        char help[300] = "";
        if (c && c->err[0]) snprintf(help, sizeof help, "The plugin \"%s\" didn't fill this column: %s",
                                           s[i].p->name, c->err);
        else snprintf(help, sizeof help, "From the plugin \"%s\".", s[i].p->name);
        bare_row(.id = BARE_IDI("pcol", t->uid * 64u + (uint32_t)i), .width = col->width > 0 ? col->width : 100.0f,
                 .height = 28, .align = BARE_CENTER, .pad = { 0, 0, 0, 8 }, .radius = L.liquid ? 8.0f : 0.0f,
                 .a11y = { .role = BARE_ROLE_HEADER_ITEM, .label = col->name, .help = help, .disabled = true }) {
            bare_text(col->name, .font = app.font, .size = L.liquid ? 10.5f : 12.0f, .color = L.liquid ? L.faint : L.muted,
                      .nowrap = true, .ellipsis = true, .weight = L.liquid ? BARE_SEMIBOLD : BARE_REGULAR,
                      .transform = L.liquid ? BARE_UPPERCASE : BARE_TRANSFORM_NONE,
                      .letter_spacing = L.liquid ? 0.7f : 0, .shadow = L.text_shadow);
            if (c && c->err[0]) { bare_box(.width = 6); ui_icon(IC_WARN, 10, L.warn); }
        }
    }
}

void ui_plugins_cells(Tab *t, const FsEntry *e) {
    Shown s[SHOWN_COLS];
    int n = shown_columns(t, s);
    for (int i = 0; i < n; i++) {
        const PluginColumn *col = &s[i].p->col[s[i].col];
        const char *text = "";
        for (int k = 0; k < CACHE_MAX; k++) {
            ColCache *c = &P.cc[k];
            if (!c->used || c->uid != t->uid || c->col != s[i].col || strcmp(c->pid, s[i].p->id)) continue;
            Cell key = { (char *)e->name, NULL };
            Cell *hit = c->ncells ? bsearch(&key, c->cells, (size_t)c->ncells, sizeof *c->cells, cell_cmp) : NULL;
            if (hit) text = hit->text;
            break;
        }
        bare_row(.width = col->width > 0 ? col->width : 100.0f, .pad = { 0, 8, 0, 8 }, .a11y = { BARE_ROLE_CELL }) {
            bare_text(text, .font = app.font, .size = L.font, .color = L.muted, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
        }
    }
}

/* ---- the previewer ------------------------------------------------------------------------------------------------ */

static void preview_clear(void) {
    if (P.pv.run) script_free(P.pv.run);
    free(P.pv.text);
    free(P.pv.lines);
    memset(&P.pv, 0, sizeof P.pv);
}

static const Plugin *previewer_of(const char *name, int *which) {
    const char *ext = ext_of(name);
    if (!ext[0]) return NULL;
    for (int i = 0; i < plugins_count(); i++) {
        const Plugin *p = plugins_at(i);
        if (!plugins_runs(p)) continue;
        for (int v = 0; v < p->nprev; v++)
            for (int x = 0; x < p->prev[v].next; x++) {
                const char *want = p->prev[v].ext[x];
                if (want[0] == '.') want++;
                if (!_stricmp(want, ext)) { *which = v; return p; }
            }
    }
    return NULL;
}

static void preview_done(void) {
    bool ok = false;
    if (!run_ended(&P.pv.run, &ok, P.pv.err, (int)sizeof P.pv.err)) return;
    P.pv.done = true;
    if (P.pv.run) {
        const char *key, *val;
        int n = script_output(P.pv.run, 0, &key, &val);
        for (int i = 0; ok && i < n; i++)
            if (script_output(P.pv.run, i, &key, &val) > 0 && key && !strcmp(key, "text") && val) {
                size_t len = strlen(val);
                if (len > PREVIEW_SHOW) len = PREVIEW_SHOW;
                split_lines(val, len, &P.pv.text, &P.pv.lines, &P.pv.nlines);
                break;
            }
        script_free(P.pv.run);
        P.pv.run = NULL;
    }
    if (ok && !P.pv.text) snprintf(P.pv.err, sizeof P.pv.err, "The script gave no text.");
    bare_wake();
}

bool ui_plugins_preview(const wchar_t *path) {
    if (!path || !path[0]) return false;
    char u[ADDR_MAX * 3];
    u8_from_w(u, (int)sizeof u, path, -1);
    int v = 0;
    const Plugin *p = previewer_of(base_of(u), &v);
    if (!p) return false;
    /* a preview that shows again after a pause reads the file again: it can have changed */
    bool again = P.pv.done && P.frame - P.pv.shown > 1;
    if (again || wcscmp(P.pv.path, path) || strcmp(P.pv.pid, p->id) || strcmp(P.pv.digest, p->digest)) {
        preview_clear();
        wcsncpy(P.pv.path, path, ADDR_MAX - 1);
        snprintf(P.pv.pid, sizeof P.pv.pid, "%s", p->id);
        snprintf(P.pv.digest, sizeof P.pv.digest, "%s", p->digest);
        const char *one[1] = { u };
        ScriptStart s = run_spec(p, p->prev[v].script, "preview", one, 1);
        P.pv.run = s.text ? script_start(&s) : NULL;
        if (!P.pv.run) { P.pv.done = true; snprintf(P.pv.err, sizeof P.pv.err, "The script didn't start."); }
    }
    P.pv.shown = P.frame;
    char note[300];
    if (!P.pv.done) {
        snprintf(note, sizeof note, "The plugin \"%s\" makes the preview.", p->name);
        bare_text(note, .font = app.font, .size = 13, .color = L.muted);
        return true;
    }
    if (!P.pv.text) {
        snprintf(note, sizeof note, "The plugin \"%s\" couldn't make a preview. %s", p->name, P.pv.err);
        bare_text(note, .font = app.font, .size = 13, .color = L.muted);
        return true;
    }
    snprintf(note, sizeof note, "Preview from the plugin \"%s\"", p->name);
    bare_text(note, .font = app.font, .size = 12, .color = L.faint, .nowrap = true);
    float rh = 19;
    bare_column(.id = BARE_ID("ql_plugin"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_BOTH,
                .padding = 14, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1,
                .border_color = L.hairline, .a11y = { .role = BARE_ROLE_TEXT, .label = "Plugin preview" }) {
        bare_visible(i, P.pv.nlines, rh) {
            bare_row(.height = rh, .align = BARE_CENTER) {
                bare_text(P.pv.text + P.pv.lines[i], .font = app.font, .size = 13, .color = L.text, .nowrap = true);
            }
        }
    }
    return true;
}

/* ---- sidebar sections --------------------------------------------------------------------------------------------- */

static void side_clear(void) {
    for (int i = 0; i < P.nside; i++) {
        SideRun *s = &P.side[i];
        if (s->run) script_free(s->run);
        for (int k = 0; k < s->n; k++) { free(s->labels[k]); free(s->paths[k]); }
        free(s->labels);
        free(s->paths);
    }
    memset(P.side, 0, sizeof P.side);
    P.nside = 0;
}

static void side_start(void) {
    side_clear();
    for (int i = 0; i < plugins_count(); i++) {
        const Plugin *p = plugins_at(i);
        if (!plugins_runs(p)) continue;
        for (int k = 0; k < p->nside && P.nside < (int)(sizeof P.side / sizeof P.side[0]); k++) {
            SideRun *s = &P.side[P.nside++];
            snprintf(s->pid, sizeof s->pid, "%s", p->id);
            snprintf(s->label, sizeof s->label, "%s", p->side[k].label);
            s->side = k;
            /* the one item of a sidebar run is the folder of the plugin */
            wchar_t folder[ADDR_MAX], name[260];
            char u[ADDR_MAX * 3];
            w_from_u8(name, 260, p->folder_name, -1);
            if (!path_join(folder, ADDR_MAX, plugins_folder(), name)) folder[0] = 0;
            u8_from_w(u, (int)sizeof u, folder, -1);
            const char *one[1] = { u };
            ScriptStart st = run_spec(p, p->side[k].script, "sidebar", one, folder[0] ? 1 : 0);
            s->run = st.text ? script_start(&st) : NULL;
        }
    }
}

static void side_done(SideRun *s) {
    bool ok = false;
    char err[200];
    if (!run_ended(&s->run, &ok, err, (int)sizeof err)) return;
    if (s->run) {
        const char *key, *val;
        int n = ok ? script_output(s->run, 0, &key, &val) : 0;
        if (n > 64) n = 64;   /* a sidebar section shows 64 places at most */
        if (n > 0) {
            s->labels = calloc((size_t)n, sizeof *s->labels);
            s->paths = calloc((size_t)n, sizeof *s->paths);
        }
        for (int i = 0; s->labels && s->paths && i < n; i++) {
            if (script_output(s->run, i, &key, &val) <= 0 || !key || !val) continue;
            s->labels[s->n] = _strdup(key);
            s->paths[s->n] = _strdup(val);
            if (s->labels[s->n] && s->paths[s->n]) s->n++;
            else { free(s->labels[s->n]); free(s->paths[s->n]); }
        }
        script_free(s->run);
        s->run = NULL;
    }
    bare_wake();
}

const char *ui_plugins_side_label(int i) {
    for (int si = 0; si < P.nside; si++) if (P.side[si].n && i-- == 0) return P.side[si].label;
    return NULL;
}

void ui_plugins_side(bool (*section)(const char *label)) {
    Tab *t = active_tab();
    int go_s = -1, go_i = -1;
    for (int si = 0; si < P.nside; si++) {
        SideRun *s = &P.side[si];
        if (!s->n) continue;
        if (!section(s->label)) continue;
        for (int i = 0; i < s->n; i++) {
            char help[ADDR_MAX * 3 + 64];
            snprintf(help, sizeof help, "%s (from a plugin)", s->paths[i]);
            bare_row(.id = BARE_IDI("side_plugin", (uint32_t)(si * 64 + i)), .width = BARE_GROW, .height = L.side_row_h,
                     .pad = { 0, 10, 0, 12 }, .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? L.r_control : 4,
                     .hover = { .color = L.hover }, .focusable = true,
                     .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = s->labels[i], .help = help }, .animate = L.fast) {
                if (bare_this().clicked) { go_s = si; go_i = i; }
                ui_icon(IC_FOLDER, 14, L.muted);
                bare_row(.width = BARE_GROW, .clip = true) {
                    bare_text(s->labels[i], .font = app.font, .size = L.font, .color = L.text, .nowrap = true,
                              .ellipsis = true, .shadow = L.text_shadow);
                }
            }
        }
    }
    if (go_s >= 0 && t) {
        wchar_t *w = w_dup_u8(P.side[go_s].paths[go_i]);
        if (w) {
            app_end_edit();
            tab_go(t, LOC_DIR, w, NULL);
            free(w);
        }
    }
}

/* ---- load and commands -------------------------------------------------------------------------------------------- */

static bool taken(const char *word) { return cmd_find(word, NULL) != NULL || cmd_has_subs(word); }

static void register_commands(void) {
    cmd_register_extra(NULL, 0);
    P.ndefs = 0;
    for (int i = 0; i < plugins_count(); i++) {
        const Plugin *p = plugins_at(i);
        if (!plugins_runs(p)) continue;
        for (int c = 0; c < p->ncmd && P.ndefs < DEFS_MAX; c++) {
            CmdDef *d = &P.defs[P.ndefs];
            memset(d, 0, sizeof *d);
            d->id = UC_PLUGIN_BASE + P.ndefs;
            d->name = p->id;
            d->sub = p->cmd[c].word;
            d->label = p->cmd[c].label;
            d->help = p->cmd[c].help;
            d->keys = "";
            d->icon = IC_PLUGIN;
            d->flags = CMD_SELECTION;
            d->args[0] = (CmdArg){ "items", CMD_ARG_PATH, false, true, NULL };
            d->arg_count = 1;
            snprintf(P.map[P.ndefs].pid, sizeof P.map[P.ndefs].pid, "%s", p->id);
            P.map[P.ndefs].cmd = c;
            P.ndefs++;
        }
    }
    if (P.ndefs) cmd_register_extra(P.defs, P.ndefs);
}

/* After a change of trust: the commands, the sidebar and the columns again. */
static void refresh(void) {
    register_commands();
    side_start();
    for (int i = 0; i < CACHE_MAX; i++) cache_clear(&P.cc[i]);
    preview_clear();
    bare_wake();
}

static int needs_review(void) {
    int n = 0;
    for (int i = 0; i < plugins_count(); i++) if (plugins_at(i)->state == PLUGIN_NEEDS_REVIEW) n++;
    return n;
}

static void watch_start(void) {
    if (P.watch) { plat_watch_close(P.watch); P.watch = NULL; }
    const wchar_t *f = plugins_folder();
    if (!f || !f[0]) return;
    wchar_t api[ADDR_MAX + 8];
    path_for_api(api, ADDR_MAX + 8, f);
    P.watch = plat_watch_start(api, true, PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME | PLAT_WATCH_SIZE | PLAT_WATCH_WRITE);
}

static void load(void) {
    cmd_register_extra(NULL, 0);   /* the table points into the plugins */
    P.ndefs = 0;
    side_clear();
    for (int i = 0; i < CACHE_MAX; i++) cache_clear(&P.cc[i]);
    preview_clear();
    plugins_load(P.folder, taken);
    refresh();
    watch_start();
}

static void folder_init(void) {
    if (P.folder[0]) return;
    const wchar_t *db = db_file();
    if (!db || !db[0]) return;
    wchar_t dir[ADDR_MAX];
    wcsncpy(dir, db, ADDR_MAX - 1);
    dir[ADDR_MAX - 1] = 0;
    wchar_t *sep = wcsrchr(dir, PLAT_SEP);
    if (!sep) return;
    *sep = 0;
    path_join(P.folder, ADDR_MAX, dir, L"plugins");
}

static void review_toast(void) {
    int n = needs_review();
    if (!n) return;
    app_toast(n == 1 ? "A plugin needs a review before it runs." : "%d plugins need a review before they run.", n);
    app.toast_cmd = UC_PLUGIN_REVIEW;
    app.toast_cmd_label = "Review";
    bare_wake_in(8.2f);
}

void ui_plugins_init(void) {
    if (P.loaded) return;
    folder_init();
    if (!P.folder[0]) return;
    P.loaded = true;
    load();
    review_toast();
}

void ui_plugins_reload(bool toast) {
    if (!P.loaded) { ui_plugins_init(); return; }
    load();
    P.reload_at = 0;
    if (!toast) return;
    int n = plugins_count(), r = needs_review();
    if (r) review_toast();
    else app_toast(n == 1 ? "Read 1 plugin." : "Read %d plugins.", n);
}

void ui_plugins_update(void) {
    if (!P.loaded) return;
    P.frame++;
    for (int i = 0; i < CACHE_MAX; i++) if (P.cc[i].run) cache_done(&P.cc[i]);
    if (P.pv.run) preview_done();
    for (int i = 0; i < P.nside; i++) if (P.side[i].run) side_done(&P.side[i]);
    double now = bare_time();
    if (P.watch) {
        void *w = P.watch;
        if (plat_wait_any(&w, 1, 0) == 0) {
            if (!plat_watch_next(P.watch)) { plat_watch_close(P.watch); P.watch = NULL; }
            P.reload_at = now + 1.0;   /* one reload after the writes stop */
            bare_wake_in(1.05f);
        }
    }
    if (P.reload_at > 0 && now >= P.reload_at && !S.review[0]) {
        P.reload_at = 0;
        int before = needs_review();
        load();
        if (needs_review() > before) review_toast();
    }
    /* runs that go on wake the frame loop when they end (wake); this is the watchdog */
    bool busy = P.pv.run != NULL;
    for (int i = 0; i < CACHE_MAX && !busy; i++) busy = P.cc[i].run != NULL;
    for (int i = 0; i < P.nside && !busy; i++) busy = P.side[i].run != NULL;
    if (busy) bare_wake_in(0.5f);
}

void ui_plugins_quit(void) {
    if (P.watch) { plat_watch_close(P.watch); P.watch = NULL; }
    cmd_register_extra(NULL, 0);
    side_clear();
    for (int i = 0; i < CACHE_MAX; i++) cache_clear(&P.cc[i]);
    preview_clear();
    free(S.text); free(S.lines); free(S.head);
    memset(&S, 0, sizeof S);
    plugins_free();
    P.loaded = false;
}

bool ui_plugins_run(int id, Tab *t, const char *const *argv, int argc, const wchar_t *const *paths, int n) {
    int k = id - UC_PLUGIN_BASE;
    if (k < 0 || k >= P.ndefs) return false;
    const Plugin *p = plugins_find(P.map[k].pid);
    if (!p || !plugins_runs(p)) { app_toast("This plugin isn't trusted. Review it first."); return false; }
    const PluginCommand *c = &p->cmd[P.map[k].cmd];
    /* the items: the menu's, the typed paths (relative to the folder of the tab), else the selection */
    char **list = calloc(RULES_RUN_MAX_ITEMS, sizeof *list);
    if (!list) return false;
    int nl = 0;
    wchar_t w[ADDR_MAX];
    if (paths && n > 0) {
        for (int i = 0; i < n && nl < RULES_RUN_MAX_ITEMS; i++)
            if (paths[i] && (list[nl] = malloc(ADDR_MAX * 3)) != NULL) u8_from_w(list[nl++], ADDR_MAX * 3, paths[i], -1);
    } else if (argc > 0) {
        for (int i = 0; i < argc && nl < RULES_RUN_MAX_ITEMS; i++) {
            wchar_t word[ADDR_MAX];
            w_from_u8(word, ADDR_MAX, argv[i], -1);
            bool full = plat_has_root(word);
            if (full || t->kind != LOC_DIR || !t->path) wcsncpy(w, word, ADDR_MAX - 1), w[ADDR_MAX - 1] = 0;
            else if (!path_join(w, ADDR_MAX, t->path, word)) continue;
            if ((list[nl] = malloc(ADDR_MAX * 3)) != NULL) u8_from_w(list[nl++], ADDR_MAX * 3, w, -1);
        }
    } else {
        for (int i = 0; i < tab_count(t) && nl < RULES_RUN_MAX_ITEMS; i++) {
            const FsEntry *e = tab_at(t, i);
            if (!tab_selected(t, e->id)) continue;
            tab_entry_path(t, e, w, ADDR_MAX);
            if ((list[nl] = malloc(ADDR_MAX * 3)) != NULL) u8_from_w(list[nl++], ADDR_MAX * 3, w, -1);
        }
    }
    char label[160];
    snprintf(label, sizeof label, "%s: %s", p->name[0] ? p->name : p->id, c->label[0] ? c->label : c->word);
    UiPluginRun r = { p->id, c->word, c->script, p->digest, label, (const char *const *)list, nl };
    bool ok = ui_rules_run_plugin(&r);
    for (int i = 0; i < nl; i++) free(list[i]);
    free(list);
    return ok;
}

/* ---- the sheets --------------------------------------------------------------------------------------------------- */

bool ui_plugins_sheet_open(void) { return S.open; }

static void review_text_free(void) {
    free(S.text); free(S.lines); free(S.head);
    S.text = NULL; S.lines = NULL; S.head = NULL;
    S.nlines = 0;
}

/* The files of the plugin as one list of lines: the name of each file, then its text. */
static void review_text(const Plugin *p) {
    review_text_free();
    size_t all = 0;
    for (int i = 0; i < p->nfiles; i++) all += (p->files[i].len < REVIEW_SHOW ? p->files[i].len : REVIEW_SHOW) + 200;
    char *joined = malloc(all + 1);
    if (!joined) return;
    size_t k = 0;
    for (int i = 0; i < p->nfiles; i++) {
        const PluginFile *f = &p->files[i];
        size_t len = f->len < REVIEW_SHOW ? f->len : REVIEW_SHOW;
        k += (size_t)snprintf(joined + k, all + 1 - k, f->len == 1 ? "\x01%s (%zu byte)\n" : "\x01%s (%zu bytes)\n", f->name, f->len);
        for (size_t j = 0; j < len; j++)   /* the marks of this list (below) are not from a file */
            joined[k++] = f->text[j] == '\x01' || f->text[j] == '\x02' ? '?' : f->text[j];
        if (len < f->len) k += (size_t)snprintf(joined + k, all + 1 - k, "\n\x02The first 64 KB show here. Open the folder to read all of the file.");
        joined[k++] = '\n';
    }
    if (split_lines(joined, k, &S.text, &S.lines, &S.nlines) && (S.head = calloc((size_t)S.nlines, 1)) != NULL) {
        for (int i = 0; i < S.nlines; i++) {
            char *line = S.text + S.lines[i];
            if (line[0] == '\x01' || line[0] == '\x02') { S.head[i] = (unsigned char)line[0]; S.lines[i]++; }
        }
    }
    free(joined);
}

static void open_review(const Plugin *p, bool from_list) {
    S.open = true;
    S.from_list = from_list;
    snprintf(S.review, sizeof S.review, "%s", p->id);
    snprintf(S.digest, sizeof S.digest, "%s", p->digest);
    review_text(p);
}

static void back_or_close(void) {
    review_text_free();
    S.review[0] = 0;
    if (!S.from_list) S.open = false;
}

void ui_plugins_show(void) {
    if (!P.loaded) ui_plugins_init();
    S.open = true;
    S.review[0] = 0;
    review_text_free();
}

bool ui_plugins_review(const char *id) {
    if (!P.loaded) ui_plugins_init();
    const Plugin *p = NULL;
    if (id && id[0]) p = plugins_find(id);
    else
        for (int i = 0; i < plugins_count() && !p; i++)
            if (plugins_at(i)->state == PLUGIN_NEEDS_REVIEW) p = plugins_at(i);
    if (!p) {
        if (id && id[0]) app_toast("There is no plugin \"%s\".", id);
        else app_toast("No plugin needs a review.");
        return false;
    }
    open_review(p, false);
    return true;
}

bool ui_plugins_off(const char *id) {
    const Plugin *p = id ? plugins_find(id) : NULL;
    if (!p) { app_toast("There is no plugin \"%s\".", id ? id : ""); return false; }
    char name[81];
    snprintf(name, sizeof name, "%s", p->name[0] ? p->name : p->id);
    if (!plugins_turn_off(p->id, p->digest)) { app_toast("Couldn't turn off the plugin \"%s\".", name); return false; }
    refresh();
    app_toast("Turned off the plugin \"%s\". Review it to turn it on again.", name);
    return true;
}

bool ui_plugins_open_folder(void) {
    if (!P.loaded) ui_plugins_init();
    const wchar_t *f = plugins_folder();
    if (!f || !f[0]) { app_toast("There is no plugin folder."); return false; }
    app_new_tab(LOC_DIR, f, true);
    return true;
}

bool ui_plugins_new(const char *raw) {
    if (!P.loaded) ui_plugins_init();
    const wchar_t *f = plugins_folder();
    if (!f || !f[0]) { app_toast("There is no plugin folder."); return false; }
    char id[PLUGIN_ID_MAX];
    if (raw && raw[0]) snprintf(id, sizeof id, "%s", raw);
    else {   /* sample, sample-2, ... */
        snprintf(id, sizeof id, "sample");
        for (int k = 2; plugins_find(id) && k < 100; k++) snprintf(id, sizeof id, "sample-%d", k);
    }
    char why[200];
    if (!plugins_write_sample(f, id, why, (int)sizeof why)) { app_toast("%s", why); return false; }
    P.reload_at = 0;
    load();
    const Plugin *p = plugins_find(id);
    if (!p || !plugins_mark_created(p->id, p->digest)) {
        app_toast("Created the plugin \"%s\", but it has an error. Show the plugins to see it.", id);
        return false;
    }
    refresh();
    wchar_t folder[ADDR_MAX], wid[PLUGIN_ID_MAX];
    w_from_u8(wid, PLUGIN_ID_MAX, id, -1);
    if (path_join(folder, ADDR_MAX, f, wid)) app_new_tab(LOC_DIR, folder, true);
    app_toast("Created the plugin \"%s\". Change its files, then choose Review.", id);
    return true;
}

bool ui_plugins_portable(const char *word) {
    bool now = portable_on(), next = portable_next_start();
    char data[ADDR_MAX * 3];
    if (!word || !word[0]) {
        u8_from_w(data, (int)sizeof data, portable_data_dir(), -1);
        if (now && next) app_toast("Portable mode is on. Your data is in %s.", data);
        else if (now) app_toast("Portable mode stops at the next start.");
        else if (next) app_toast("Portable mode starts at the next start.");
        else app_toast("Portable mode is off. Enter :portable on to keep your data next to the app.");
        return true;
    }
    bool on = !_stricmp(word, "on");
    if (!on && _stricmp(word, "off")) { app_toast("Enter :portable on or :portable off."); return false; }
    if (on == next) { app_toast(on ? "Portable mode is already on." : "Portable mode is already off."); return true; }
    char why[300];
    if (!portable_set(on, why, (int)sizeof why)) { app_toast("%s", why); return false; }
    if (on) {
        wchar_t d[ADDR_MAX];
        if (path_join(d, ADDR_MAX, portable_exe_dir(), PORTABLE_DATA)) u8_from_w(data, (int)sizeof data, d, -1);
        else data[0] = 0;
        wchar_t state[ADDR_MAX], seeds[ADDR_MAX];
        db_state_dir(state, ADDR_MAX);
        bool seeded = !portable_on() && path_join(seeds, ADDR_MAX, state, L"seeds" PLAT_SEPW L"seeds.db") &&
                      plat_attrs(seeds) != PLAT_ATTR_INVALID;
        const char *rest = seeded ? " Your seeds don't move with it." : "";
        if (portable_copied() == PORTABLE_COPIED)
            app_toast("Portable mode starts at the next start. Your data was copied to %s.%s", data, rest);
        else if (portable_copied() == PORTABLE_KEPT)
            app_toast("Portable mode starts at the next start. It uses the older data that is already in %s.%s", data, rest);
        else app_toast("Portable mode stays on at the next start.");
    } else {
        app_toast("Portable mode stops at the next start. The files in ConquerorData don't change.");
    }
    return true;
}

static const char *state_help(const Plugin *p) {
    switch (p->state) {
    case PLUGIN_NEEDS_REVIEW: return "It doesn't run until you review it.";
    case PLUGIN_TRUSTED: return "You trust this version.";
    case PLUGIN_PUBLISHER: return "You trust its publisher.";
    case PLUGIN_CREATED: return "You made it here.";
    case PLUGIN_OFF: return "It is off.";
    case PLUGIN_BAD_SIGNATURE: case PLUGIN_ERROR: return p->error;
    }
    return "";
}

static void what_line(const char *text) {
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_START) {
        bare_text("\xE2\x80\xA2", .font = app.font, .size = 13, .color = L.muted);
        bare_text(text, .font = app.font, .size = 13, .color = L.text);
    }
}

/* What the plugin adds, in words. */
static void adds(const Plugin *p) {
    char t[600];
    for (int i = 0; i < p->ncmd; i++) {
        snprintf(t, sizeof t, "The command :%s %s, \"%s\". It can change files, so a dry run shows before "
                 "its first run.",
                 p->id, p->cmd[i].word, p->cmd[i].label);
        what_line(t);
    }
    for (int i = 0; i < p->ncol; i++) {
        snprintf(t, sizeof t, "The column \"%s\" in the details view. It reads the items of the folder.", p->col[i].name);
        what_line(t);
    }
    for (int i = 0; i < p->nprev; i++) {
        int k = snprintf(t, sizeof t, "A preview in Quick look for");
        for (int x = 0; x < p->prev[i].next && k < (int)sizeof t - 20; x++)
            k += snprintf(t + k, sizeof t - (size_t)k, "%s .%s", x ? "," : "", p->prev[i].ext[x][0] == '.' ? p->prev[i].ext[x] + 1 : p->prev[i].ext[x]);
        snprintf(t + k, sizeof t - (size_t)k, " files.");
        what_line(t);
    }
    for (int i = 0; i < p->nside; i++) {
        snprintf(t, sizeof t, "The sidebar section \"%s\".", p->side[i].label);
        what_line(t);
    }
    if (!p->ncmd && !p->ncol && !p->nprev && !p->nside) what_line("Nothing.");
}

static void keep_off(const Plugin *p) {
    if (p->state != PLUGIN_ERROR && p->state != PLUGIN_BAD_SIGNATURE) plugins_turn_off(p->id, S.digest);
    refresh();
    app_toast("The plugin \"%s\" stays off.", p->name[0] ? p->name : p->id);
}

static void review_sheet(const Plugin *p) {
    bool bad = p->state == PLUGIN_ERROR || p->state == PLUGIN_BAD_SIGNATURE;
    bool changed = strcmp(p->digest, S.digest) != 0;   /* a reload came while the sheet was open */
    char title[200], facts[400], sig[300];
    snprintf(title, sizeof title, "Review the plugin \"%s\"", p->name[0] ? p->name : p->id);
    snprintf(facts, sizeof facts, ":%s  \xC2\xB7  version %s%s%s", p->id, p->version[0] ? p->version : "?",
             p->publisher[0] ? "  \xC2\xB7  from " : "", p->publisher);
    if (!p->has_sig) snprintf(sig, sizeof sig, "It isn't signed, so Conqueror can't tell who made it.");
    else if (p->sig_ok) snprintf(sig, sizeof sig, "Signed by %s. The signature matches the files%s", p->sig_publisher,
                                 p->key_trusted ? ", and you trust this publisher." : ".");
    else snprintf(sig, sizeof sig, "The signature does not match the files. Do not use this plugin.");
    bare_row(.gap = 10, .align = BARE_CENTER) {
        ui_icon(IC_PLUGIN, 18, L.accent);
        bare_text(title, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
    }
    bare_text(facts, .font = app.font, .size = 12.5f, .color = L.muted, .nowrap = true, .ellipsis = true);
    if (p->description[0]) bare_text(p->description, .font = app.font, .size = 13, .color = L.text);
    bare_row(.width = BARE_GROW, .gap = 10, .padding = 10, .radius = L.liquid ? 10.0f : 4.0f, .align = BARE_START,
             .color = with_alpha_c(L.warn, 28), .border = 1, .border_color = with_alpha_c(L.warn, 90)) {
        ui_icon(IC_WARN, 14, L.warn);
        bare_text("A plugin is a program. It can read your files, and its commands can change them. Trust it only when "
                  "you know where it comes from.", .font = app.font, .size = 13, .color = L.text);
    }
    bare_text(sig, .font = app.font, .size = 13, .color = p->has_sig && !p->sig_ok ? L.danger : L.muted);
    if (bad) bare_text(p->error, .font = app.font, .size = 13, .color = L.danger);
    bare_text("It adds:", .font = app.font, .size = 13, .weight = BARE_SEMIBOLD, .color = L.text);
    adds(p);
    bare_text("Its files:", .font = app.font, .size = 13, .weight = BARE_SEMIBOLD, .color = L.text);
    float rh = 18, fh = app.win.y - 500;   /* the sheet fits the window: the file text gets what is left */
    fh = fh < 90 ? 90 : fh > 320 ? 320 : fh;
    bare_column(.id = BARE_ID("plugin_files"), .width = BARE_GROW, .height = fh, .scroll = BARE_SCROLL_BOTH, .padding = 10,
                .radius = L.liquid ? 10.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline,
                .a11y = { .role = BARE_ROLE_TEXT, .label = "The files of the plugin" }) {
        bare_visible(i, S.nlines, rh) {
            bare_row(.height = rh, .align = BARE_CENTER) {
                bool head = S.head && S.head[i] == 1, note = S.head && S.head[i] == 2;
                bare_text(S.text + S.lines[i], .font = app.font, .size = 12.5f, .nowrap = true,
                          .weight = head ? BARE_SEMIBOLD : BARE_REGULAR, .color = head ? L.accent : note ? L.faint : L.text);
            }
        }
    }
    if (changed) bare_text("The files changed while this sheet was open. Close it and review the plugin again.",
                           .font = app.font, .size = 13, .color = L.danger);
    bool can = !bad && !changed;
    int act = bare_key_pressed(BARE_KEY_ESCAPE) ? 1 : 0;   /* 1 Keep off (or Close), 2 Trust this version, 3 the publisher */
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .justify = BARE_END) {
        if (can && p->sig_ok && !p->key_trusted &&
            ui_button(BARE_ID("plugin_trust_key"), 0, "Trust the publisher", true, false).clicked)
            act = 3;
        bool off = can && !plugins_runs(p);   /* a plugin that runs already: the button only closes */
        if (ui_button(BARE_ID("plugin_keep_off"), 0, off ? "Keep off" : "Close", true, false).clicked) act = 1;
        if (can && ui_button(BARE_ID("plugin_trust"), IC_CHECK, "Trust this version", true, true).clicked) act = 2;
    }
    if (!act) return;
    char name[81];
    snprintf(name, sizeof name, "%s", p->name[0] ? p->name : p->id);
    if (act == 1) {
        if (can && !plugins_runs(p)) keep_off(p);
    } else if (plugins_trust(p->id, S.digest, act == 3)) {
        if (act == 3) app_toast("You trust the publisher %s. The plugin \"%s\" is on.", p->sig_publisher, name);
        else app_toast("The plugin \"%s\" is on.", name);
        refresh();
    } else {
        app_toast("Couldn't save your trust in the plugin \"%s\".", name);
    }
    back_or_close();
}

static void list_row(int i) {
    const Plugin *p = plugins_at(i);
    bool runs = plugins_runs(p);
    char info[400];
    snprintf(info, sizeof info, "%s  \xC2\xB7  %s", plugins_state_word(p->state), state_help(p));
    bare_row(.id = BARE_IDI("plugin_row", (uint32_t)i), .width = BARE_GROW, .height = 48, .gap = 10, .pad = { 0, 10, 0, 10 },
             .align = BARE_CENTER, .radius = L.liquid ? 10.0f : 4.0f, .hover = { .color = L.hover }, .animate = L.fast,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = p->name[0] ? p->name : p->id, .help = info }) {
        ui_icon(IC_PLUGIN, 15, runs ? L.accent : L.muted);
        bare_column(.width = BARE_GROW, .gap = 2) {
            bare_text(p->name[0] ? p->name : p->id, .font = app.font, .size = 14, .color = L.text, .nowrap = true, .ellipsis = true);
            bare_text(info, .font = app.font, .size = 12, .nowrap = true, .ellipsis = true,
                      .color = p->state == PLUGIN_NEEDS_REVIEW ? L.warn : p->state >= PLUGIN_BAD_SIGNATURE ? L.danger : L.muted);
        }
        if (runs) {
            if (ui_button(BARE_IDI("plugin_off", (uint32_t)i), 0, "Turn off", true, false).clicked) {
                char id[PLUGIN_ID_MAX];
                snprintf(id, sizeof id, "%s", p->id);
                const char *one[1] = { id };
                ui_cmd_run(UC_PLUGIN_OFF, active_tab(), one, 1, NULL, 0);
            }
        } else if (ui_button(BARE_IDI("plugin_review", (uint32_t)i), 0, "Review", true,
                             p->state == PLUGIN_NEEDS_REVIEW).clicked) {
            open_review(p, true);
        }
    }
}

static void list_sheet(void) {
    bare_row(.gap = 10, .align = BARE_CENTER) {
        ui_icon(IC_PLUGIN, 18, L.accent);
        bare_text("Plugins", .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text,
                  .shadow = L.text_shadow);
    }
    bare_text("A plugin adds commands, columns, previews and sidebar sections. It runs only after you review it.",
              .font = app.font, .size = 13, .color = L.muted);
    bare_column(.id = BARE_ID("plugin_list"), .width = BARE_GROW, .height = BARE_FIT, .max_height = 340,
                .scroll = BARE_SCROLL_Y, .gap = 2, .a11y = { .role = BARE_ROLE_LIST, .label = "Plugins" }) {
        if (!plugins_count())
            bare_text("You have no plugins. Put a plugin in the plugin folder, or choose Make a sample.",
                      .font = app.font, .size = 13, .color = L.faint);
        for (int i = 0; i < plugins_count(); i++) list_row(i);
    }
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
        if (ui_button(BARE_ID("plugin_folder"), IC_FOLDER, "Open the folder", true, false).clicked) {
            S.open = false;
            ui_cmd(UC_PLUGIN_FOLDER, active_tab());
        }
        if (ui_button(BARE_ID("plugin_sample"), IC_ADD, "Make a sample", true, false).clicked) {
            S.open = false;
            ui_cmd(UC_PLUGIN_NEW, active_tab());
        }
        if (ui_button(BARE_ID("plugin_reload"), IC_REFRESH, "Reload", true, false).clicked) ui_cmd(UC_PLUGIN_RELOAD, active_tab());
        bare_box(.width = BARE_GROW);
        if (ui_button(BARE_ID("plugin_close"), 0, "Close", true, false).clicked) S.open = false;
    }
}

void ui_plugins_sheet(void) {
    if (!S.open) return;
    const Plugin *rp = S.review[0] ? plugins_find(S.review) : NULL;
    if (S.review[0] && !rp) back_or_close();   /* the plugin went away */
    if (!S.open) return;
    if (!rp && bare_key_pressed(BARE_KEY_ESCAPE)) { S.open = false; return; }
    bare_stack(.id = BARE_ID("plugin_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_DIALOG, .label = rp ? "Review the plugin" : "Plugins" },
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("plugin_sheet"), .width = rp ? 680.0f : 600.0f, .padding = 22, .gap = 10,
                    .radius = L.liquid ? 26.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                    .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,
                    .shadow = L.float_shadow, .animate = L.ui) {
            if (rp) review_sheet(rp);
            else list_sheet();
        }
    }
}
