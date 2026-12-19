/* ui_timeline.c: the Git timeline strip (see ui_timeline.h, docs/plans/m14-git-timeline-strip.md, section 5).
 *
 * The strip is a row between the command bar and the file list: the Older arrow, the range chip, the axis, the Now
 * chip, the Newer arrow and the expand button. The axis box lays out the date labels and takes the input. The marks
 * are drawn on the GPU (src/shaders/timeline.glsl) into a canvas that ui_timeline_overlay() shows above the axis,
 * 12 px larger above and below, so the lens can grow the marks out of the strip, as the Dock does. When the canvas or
 * the shaders fail, the marks are Bare boxes (the fallback of the design).
 *
 * The model (the time scale, the lens, the hit test, the motion) is pure, in gitlog.c. The log comes from the log
 * service of git.c. This file asks for frames only while something moves. */
#include "ui_timeline.h"
#include "db.h"
#include "git.h"
#include "gitedit.h"
#include "gitlog.h"
#include "ui_git.h"
#include "ui_gitdiff.h"
#include "util.h"
#include "plat/plat_file.h"
#include "plat/plat_time.h"
#include "timeline_shaders.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>

#define STRIP_H 56.0f      /* the height of the strip */
#define OVER 12.0f         /* the canvas goes this far above and below the axis */
#define PAD_L 14.0f        /* the time scale starts this far from the left of the axis */
#define PAD_R 28.0f        /* and ends this far from the right, so the Now dot is not at the edge */
#define LINE_DY 6.0f       /* the line is this far below the centre of the axis */
#define LENS_R 120.0f
#define HIT_D 14.0f
#define GROUP_PX 2.0f
#define PEEK_W 300.0f
#define MAX_TICKS 96

typedef struct Inst { float a[4], b[4], c[4]; } Inst;   /* one shape: see timeline.glsl */

enum { SH_CAPSULE = 0, SH_OUTLINE, SH_DOT, SH_DIAMOND, SH_RING, SH_LINE, SH_GLOW, SH_BRIGHT, SH_COLUMN };
enum { R_WEEK = 0, R_MONTH, R_3M, R_6M, R_YEAR, R_ALL, R_COUNT };
enum { MENU_NONE_ = 0, MENU_RANGE, MENU_EMPTY, MENU_MARK };

static const char *const range_code[R_COUNT] = { "week", "month", "3m", "6m", "year", "all" };
static const char *const range_name[R_COUNT] = { "Past week", "Past month", "Past 3 months", "Past 6 months",
                                                 "Past year", "All" };
static const double range_span[R_COUNT] = { 7 * 86400.0, 30 * 86400.0, 91 * 86400.0, 182 * 86400.0, 365 * 86400.0, 0 };

static struct {
    bool loaded, on;                 /* the setting */
    uint64_t frame, shown_frame;     /* shown_frame == frame: the strip drew this frame */

    /* the repository and its log */
    wchar_t root[1024];
    char statkey[400];
    char root_key[1200];             /* "timeline.range:<root>" */
    uint64_t gen;                    /* the generation of the log that the arrays are for */
    bool failed;
    double tmin, tmax, now;
    int utc_off;

    /* the view */
    TlAxis ax;
    bool view_set;
    int range;                       /* the preset of the view */
    bool custom;                     /* a zoom or a pan changed the view */
    bool save_due;
    double save_at;

    /* for each commit of the log */
    float *bx, *x, *g, *h, *w;
    int cap;
    int lo, hi;                      /* the marks near the view */
    float now_bx, now_x, now_g;
    bool now_live;

    /* the axis */
    BareRect rect;                   /* the axis box (last frame) */
    float width;                     /* the width of the time scale */
    float cx;                        /* the x of the lens, in the axis */
    bool hover;
    int focus;                       /* the mark at the lens: an index, TL_NOW or -1 */
    int kfocus;                      /* the mark of the keyboard */
    bool kactive;                    /* the axis has the keyboard focus */
    int group[8];
    int group_n;                     /* the marks of the group: the total; group[] keeps the first 8 */
    char a11y[400];

    /* a press on the axis */
    bool down, dragging, drag_frame;
    float down_x, last_x;
    double last_t, still_since;

    /* the peek card */
    int peek_cand, peek;
    double peek_since, peek_gone;
    bool peek_on;
    float peek_x, peek_v;

    /* the Now dot */
    int mod_n, new_n;
    bool counts_known;
    double pulse_at;

    /* the menu */
    int menu, menu_mark;
    float menu_x, menu_y;
    uint64_t menu_frame;

    /* the GPU */
    bool gpu_tried, gpu_bad;
    BareShader sh, rs;
    BareImage ca, cb;
    int cw, chh;
    uint64_t drawn;
    Inst *inst;
    int inst_n, inst_cap, inst_over;  /* inst_over: the instances of the first draw */

    /* pass 2 */
    uint64_t sizes_rev;
    double sizes_at;

    /* the large view */
    bool big, in_big;                /* big: open or opening. in_big: the axis of this frame is the large one */
    float bigp;                      /* the motion: 0 closed, 1 open */
    BareRect strip_rect;             /* where the panel grows from */
    int selected;                    /* the selected commit: an index, TL_NOW, or -1 */
    char sel_oid[41];
    int author_filter;               /* the author whose marks stay bright, -1 for none */
    int *auth_count;
    int auth_cap;
    bool scope_folder;               /* "This folder": only the commits that changed the folder of the tab */
    char scope_rel[1024], tab_rel[1024];
    uint8_t *live;                   /* for each commit: in the scope */
    int live_cap;
    bool live_on;
    uint64_t t_scope, scope_gen;
    bool edit_after_open;            /* "Edit message" in the menu: start the edit when the message is read */

    /* the commit edits (gitedit.c) */
    int edit;                        /* ED_NONE, ED_MESSAGE, ED_AUTHOR, ED_SQUASH */
    char ed_oid[41];
    char ed_msg[GE_MSG_MAX], ed_name[256], ed_email[256];
    char ed_err[320];
    bool ed_focus;                   /* give the field the focus in the next frame */
    uint64_t t_squash;               /* the message of the first parent, for a squash */
    GeJob *job;
    GeRequest *rq;                   /* the request of the job */
    GeCheck chk;
    bool confirm;                    /* the confirm sheet is open */
    struct { GeResult r; char old_oid[41]; } undo[GE_UNDO_KEEP];
    int undo_n;
    bool reselect;                   /* a new log: select TL.sel_oid in the diff columns too */
    char vt[200];                    /* the toast of the large view */
    double vt_at;
    bool vt_undo;
    uint64_t t_flash;                /* the commits with a new hash, for the flash */
    char flash_tip[41], flash_first[41];
    char *flash_txt;
    int16_t *flash;                  /* for each commit: its place in the flash, -1 for none */
    int flash_cap, flash_n;
    bool flash_on;
    double flash_t0;
} TL = { .focus = -1, .kfocus = -1, .peek_cand = -1, .peek = -1, .selected = -1, .author_filter = -1 };

/* ---- small helpers ------------------------------------------------------------------------------------------ */

#define FLASH_S 0.6   /* the flash of one mark, in seconds */

static float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }

/* The y of the line in the axis: in the large view it is lower, so that tall marks and the area chart fit. */
static float line_y(void) { return TL.in_big ? TL.rect.h * 0.66f : TL.rect.h * 0.5f + LINE_DY; }

/* The commit is in the scope ("This folder"). */
static bool in_scope(int i) { return !TL.live_on || (TL.live && TL.live[i]); }

static void scope_ask(void);
static void big_close(bool now);
static void edit_cancel(void);
static void scope_tick_all(struct GitLog *log);

static BareColor with_alpha(BareColor c, float a) {
    c.a = (uint8_t)clampf(a * 255.0f + 0.5f, 0, 255);
    return c;
}

static void col4(BareColor c, float alpha, float out[4]) {
    out[0] = c.r / 255.0f, out[1] = c.g / 255.0f, out[2] = c.b / 255.0f, out[3] = alpha;
}

static int utc_offset_s(void) {
    time_t t = time(NULL);
    struct tm g;
#ifdef _MSC_VER
    if (gmtime_s(&g, &t)) return 0;
#else
    if (!gmtime_r(&t, &g)) return 0;
#endif
    g.tm_isdst = -1;
    time_t back = mktime(&g);
    return back == (time_t)-1 ? 0 : (int)(t - back);
}

static GitLog *cur_log(void) {
    bool failed = false;
    GitLog *log = TL.root[0] ? git_log_get(TL.root, &failed) : NULL;
    return log && log->gen == TL.gen ? log : NULL;
}

static const char *pool(const GitLog *log, uint32_t off) { return log->pool + off; }

static BareColor author_color(const GitLog *log, int i) {
    if (app.high_contrast) {
        const BareContrast *c = shell_contrast();
        return c ? c->text : L.text;
    }
    const GitAuthor *a = &log->authors[log->c[i].author];
    if (a->me) return L.accent;
    uint8_t rgb[3];
    gl_palette(a->hue, L.dark, rgb);
    return BARE_RGB(rgb[0], rgb[1], rgb[2]);
}

static BareColor focus_color(const GitLog *log, int i) {
    if (app.high_contrast) {
        const BareContrast *c = shell_contrast();
        return c ? c->highlight : L.accent;
    }
    return author_color(log, i);
}

/* ---- the setting and the saved view ------------------------------------------------------------------------- */

bool ui_timeline_on(void) {
    if (!TL.loaded) {
        TL.loaded = true;
        TL.on = db_get_bool("timeline.show", true);
    }
    return TL.on;
}

void ui_timeline_set_on(bool on) {
    ui_timeline_on();
    TL.on = on;
    db_set_bool("timeline.show", on);
    bare_wake();
}

static void make_root_key(void) {
    char u[1024];
    int n = u8_from_w(u, (int)sizeof u, TL.root, -1);
    if (n < 0) n = 0;
    u[n < (int)sizeof u ? n : (int)sizeof u - 1] = 0;
    for (char *p = u; *p; p++) {
        if (*p >= 'A' && *p <= 'Z') *p = (char)(*p - 'A' + 'a');
        if (*p == '/') *p = '\\';
    }
    snprintf(TL.root_key, sizeof TL.root_key, "timeline.range:%s", u);
}

static void save_view(void) {
    char v[160];
    const char *scope = TL.scope_folder ? "folder" : "repo";
    if (!TL.custom) snprintf(v, sizeof v, "range=%s scope=%s", range_code[TL.range], scope);
    else {
        TlView t = tl_axis_target(&TL.ax);
        snprintf(v, sizeof v, "range=custom span=%.0f end=%.0f scope=%s", t.t1 - t.t0, t.t1, scope);
    }
    db_set_text(TL.root_key, v);
}

static void preset_view(int r, float secs) {
    TL.range = r;
    TL.custom = false;
    TlView v;
    if (r == R_ALL || range_span[r] <= 0) v = (TlView){ TL.tmin, TL.tmax };
    else v = (TlView){ TL.tmax - range_span[r], TL.tmax };
    tl_axis_set(&TL.ax, v, app_reduced_motion() ? 0 : secs);
    TL.save_due = true;
    TL.save_at = bare_time() + 1.0;
    bare_wake();
}

/* The first view of a log: the saved one of the root, else Past 6 months (All when that has fewer than 5 commits). */
static void first_view(const GitLog *log) {
    char v[160];
    if (db_get_text(TL.root_key, v, sizeof v)) {
        TL.scope_folder = strstr(v, "scope=folder") != NULL;
        if (TL.scope_folder) {
            snprintf(TL.scope_rel, sizeof TL.scope_rel, "%s", TL.tab_rel);
            scope_ask();
        }
        double span = 0, end = 0;
        if (!strncmp(v, "range=custom", 12) && sscanf(v, "range=custom span=%lf end=%lf", &span, &end) == 2 &&
            span > 0) {
            TL.custom = true;
            tl_axis_set(&TL.ax, (TlView){ end - span, end }, 0);
            return;
        }
        for (int r = 0; r < R_COUNT; r++) {
            char want[32];
            snprintf(want, sizeof want, "range=%s", range_code[r]);
            size_t n = strlen(want);
            if (!strncmp(v, want, n) && (v[n] == 0 || v[n] == ' ')) { preset_view(r, 0); TL.save_due = false; return; }
        }
    }
    int recent = 0;
    for (int i = log->n - 1; i >= 0 && log->c[i].at >= TL.tmax - range_span[R_6M]; i--) recent++;
    preset_view(recent < 5 ? R_ALL : R_6M, 0);
    TL.save_due = false;
}

/* ---- the repository and the log ----------------------------------------------------------------------------- */

static bool tab_root(const Tab *t, wchar_t *root, int cap) {
    if (!t || t->kind != LOC_DIR || !t->path || t->arc || t->remote || tab_searching(t)) return false;
    if (!git_available()) return false;
    return git_root_of(t->path, root, cap);
}

bool ui_timeline_in_repo(const Tab *t) {
    wchar_t root[1024];
    return tab_root(t, root, 1024);
}

static bool grow_arrays(int n) {
    if (n <= TL.cap) return true;
    int cap = TL.cap ? TL.cap : 256;
    while (cap < n) cap *= 2;
    float **all[5] = { &TL.bx, &TL.x, &TL.g, &TL.h, &TL.w };
    for (int i = 0; i < 5; i++) {
        float *p = realloc(*all[i], sizeof(float) * (size_t)cap);
        if (!p) return false;
        *all[i] = p;
    }
    TL.cap = cap;
    return true;
}

static void on_new_log(const GitLog *log) {
    TL.gen = log->gen;
    TL.author_filter = -1;   /* the author indexes of the new log are not the same */
    if (TL.selected >= 0) TL.selected = TL.sel_oid[0] ? gl_find(log, TL.sel_oid) : -1;
    if (TL.reselect && TL.sel_oid[0]) {
        int i = gl_find(log, TL.sel_oid);
        if (i >= 0) {
            TL.selected = i;
            TL.reselect = false;
            if (TL.big) ui_gitdiff_select(TL.root, log->c[i].oid, log->c[i].parents);
        }
    }
    TL.flash_on = false;
    TL.live_on = false;
    if (TL.scope_folder) scope_ask();
    TL.focus = TL.kfocus = TL.peek = TL.peek_cand = -1;
    TL.peek_on = false;
    if (TL.menu == MENU_MARK) TL.menu = MENU_NONE_;
    double first = log->n ? (double)log->c[0].at : TL.now - 7 * 86400.0;
    double hist = TL.now - first;
    if (hist < 86400.0) hist = 86400.0;
    TL.tmin = TL.now - hist - 0.02 * hist;
    TL.tmax = TL.now;
    tl_axis_bounds(&TL.ax, TL.tmin, TL.tmax, TL.width);
    if (!TL.view_set) {
        TL.view_set = true;
        first_view(log);
    } else if (!TL.custom) {
        preset_view(TL.range, 0);   /* "now" moved */
        TL.save_due = false;
    } else {
        tl_axis_set(&TL.ax, tl_clamp(tl_axis_target(&TL.ax), TL.tmin, TL.tmax, TL_MINSPAN), 0);
    }
    TL.sizes_at = 0;
}

/* The key of the status of the root: a new commit, branch, upstream or ahead count reads the log again. */
static void check_status(const Tab *t) {
    char rel[1024];
    const GitStatus *st = git_folder(t->path, rel, (int)sizeof rel);
    snprintf(TL.tab_rel, sizeof TL.tab_rel, "%s", rel);
    if (TL.scope_folder && strcmp(TL.scope_rel, rel)) {   /* the tab went to another folder */
        snprintf(TL.scope_rel, sizeof TL.scope_rel, "%s", rel);
        scope_ask();
    }
    if (!st) return;
    char key[sizeof TL.statkey];
    snprintf(key, sizeof key, "%s|%s|%s|%d|%d", st->oid, st->branch, st->upstream, st->ahead, st->behind);
    if (TL.statkey[0] && strcmp(key, TL.statkey)) git_log_want(TL.root, true);
    snprintf(TL.statkey, sizeof TL.statkey, "%s", key);
    int mod = 0, add = 0;
    for (int i = 0; i < st->count; i++) {
        int s = st->items[i].state;
        if (s == GIT_UNTRACKED) add++;
        else if (s == GIT_MODIFIED || s == GIT_DELETED || s == GIT_RENAMED || s == GIT_ADDED || s == GIT_CONFLICT) mod++;
    }
    if (TL.counts_known && (mod != TL.mod_n || add != TL.new_n) && !app_reduced_motion()) TL.pulse_at = bare_time();
    TL.mod_n = mod, TL.new_n = add;
    TL.counts_known = true;
}

/* Pass 2: the sizes of the commits near the view, the newest first, while the view does not move. */
static void want_sizes(const GitLog *log, bool moving) {
    if (moving || TL.dragging || !log->n) return;
    double now = bare_time();
    if (TL.sizes_rev == git_log_revision() && now - TL.sizes_at < 0.5) return;
    TL.sizes_rev = git_log_revision();
    TL.sizes_at = now;
    TlView v = TL.ax.view;
    double span = v.t1 - v.t0;
    int lo, hi;
    tl_range(log, v.t0 - span, v.t1 + span, &lo, &hi);
    int idx[256], n = 0;
    for (int i = hi - 1; i >= lo && n < 256; i--)
        if (!(log->c[i].flags & (GL_SIZED | GL_MERGE))) idx[n++] = i;
    if (n) git_log_sizes_want(log, idx, n);
}

/* ---- the input ---------------------------------------------------------------------------------------------- */

static void mark_custom(void) {
    TL.custom = true;
    TL.save_due = true;
    TL.save_at = bare_time() + 1.0;
}

static void pan_frac(float f) {
    TlView v = tl_axis_target(&TL.ax);
    double d = (v.t1 - v.t0) * f;
    tl_axis_set(&TL.ax, (TlView){ v.t0 + d, v.t1 + d }, app_reduced_motion() ? 0 : 0.15f);
    mark_custom();
    bare_wake();
}

static void go_now(void) {
    TlView v = tl_axis_target(&TL.ax);
    double span = v.t1 - v.t0;
    tl_axis_set(&TL.ax, (TlView){ TL.tmax - span, TL.tmax }, app_reduced_motion() ? 0 : 0.2f);
    if (TL.custom) mark_custom();
    bare_wake();
}

/* A click on a group: zoom so that the group fills 60% of the axis (3 hours at least). */
static void zoom_group(const GitLog *log) {
    if (TL.group_n < 2) return;
    /* the marks are sorted by time, so the group is the run group[0] .. group[0] + group_n - 1 */
    int last = TL.group[0] + TL.group_n - 1;
    if (last >= log->n) last = log->n - 1;
    double a = (double)log->c[TL.group[0]].at, b = (double)log->c[last].at;
    double span = (b - a) / 0.6;
    if (span < 3 * 3600.0) span = 3 * 3600.0;
    double mid = (a + b) * 0.5;
    tl_axis_set(&TL.ax, (TlView){ mid - span * 0.5, mid + span * 0.5 }, app_reduced_motion() ? 0 : 0.25f);
    mark_custom();
    bare_wake();
}

static void open_menu(int kind, float x, float y, int mark) {
    TL.menu = kind;
    TL.menu_x = x, TL.menu_y = y;
    TL.menu_mark = mark;
    TL.menu_frame = TL.frame;
    bare_wake();
}

static void axis_input(BareState s, const GitLog *log) {
    BareVec2 m = bare_mouse();
    double now = bare_time();
    TL.cx = m.x - s.rect.x;
    TL.hover = s.hovered || TL.dragging;
    TL.drag_frame = false;

    if (s.hovered && log) {   /* the wheel: zoom at the cursor; sideways (or Shift) moves */
        BareVec2 w = bare_wheel();
        bool shift = bare_key_down(BARE_KEY_SHIFT);
        if (w.y != 0 && !shift) {
            float steps = clampf(-w.y / 100.0f, -3, 3);
            float frac = clampf((TL.cx - PAD_L) / TL.width, 0, 1);
            tl_axis_zoom_at(&TL.ax, frac, pow(1.2, steps), app_reduced_motion() ? 0 : 0.15f);
            mark_custom();
        } else if (w.x != 0 || (shift && w.y != 0)) {
            float d = w.x != 0 ? w.x : w.y;
            tl_axis_pan_px(&TL.ax, -d * 0.6f, TL.width);
            mark_custom();
        }
    }

    if (s.pressed && !TL.down) {
        TL.down = true;
        TL.dragging = false;
        TL.down_x = TL.last_x = m.x;
        TL.last_t = TL.still_since = now;
        TL.ax.vel = 0;
    } else if (TL.down && s.pressed) {
        if (!TL.dragging && fabsf(m.x - TL.down_x) > 3) {
            TL.dragging = true;
            TL.ax.dragging = true;
            TL.peek_on = false;
        }
        if (TL.dragging) {
            float dx = m.x - TL.last_x;
            float dt = (float)((now - TL.last_t) * 1000.0);
            if (dx != 0) {
                tl_axis_drag(&TL.ax, dx, dt, TL.width);
                TL.still_since = now;
                mark_custom();
            }
            TL.last_x = m.x;
            TL.last_t = now;
        }
    } else if (TL.down && !s.pressed) {
        TL.down = false;
        if (TL.dragging) {
            TL.dragging = false;
            TL.ax.dragging = false;
            TL.drag_frame = true;   /* the click of this release is not a click */
            if (now - TL.still_since > 0.09 || app_reduced_motion()) TL.ax.vel = 0;
        }
    }

    if (!log) return;
    if (s.clicked && !TL.drag_frame && !TL.dragging) {
        if (TL.focus >= 0 && TL.group_n > 1) zoom_group(log);
        else if (TL.focus >= 0) ui_timeline_open(TL.focus);
        else if (TL.focus == TL_NOW) ui_timeline_open(-1);
    }
    if (s.double_clicked && TL.focus == -1) {
        float frac = clampf((TL.cx - PAD_L) / TL.width, 0, 1);
        tl_axis_zoom_at(&TL.ax, frac, 2.0, app_reduced_motion() ? 0 : 0.2f);
        mark_custom();
    }
    if (s.right_clicked) open_menu(TL.focus >= 0 ? MENU_MARK : MENU_EMPTY, m.x, m.y, TL.focus);
}

/* ---- the model of one frame --------------------------------------------------------------------------------- */

static float mark_rest_h(const GitLog *log, int i, bool *growing) {
    const GitCommit *c = &log->c[i];
    float lo = TL.in_big ? 10.0f : 8.0f, hi = TL.in_big ? 34.0f : 18.0f;
    if (!(c->flags & GL_SIZED)) return lo;
    float full = gl_mark_h(c->ins + c->del, lo, hi);
    uint64_t at = git_log_sized_at(i);
    if (!at || app_reduced_motion()) return full;
    float p = (float)(plat_ticks_ms() - at) / 200.0f;
    if (p >= 1) return full;
    *growing = true;
    float e = 1 - (1 - p) * (1 - p) * (1 - p);
    return lo + (full - lo) * e;
}

/* The positions, the lens, the focus and the group. Gives true while a mark grows. */
static bool layout_marks(const GitLog *log) {
    TlView v = TL.ax.view;
    double span = v.t1 - v.t0;
    if (span <= 0) span = 1;
    double ppm = TL.width / span;
    double margin = (LENS_R + 40) / ppm;
    tl_range(log, v.t0 - margin, v.t1 + margin, &TL.lo, &TL.hi);
    float k = TL.ax.k, cx = TL.cx;
    if (TL.kactive && !TL.hover) {   /* the keyboard focus mark holds the lens */
        if (TL.kfocus >= 0 && TL.kfocus < log->n) cx = PAD_L + (float)((log->c[TL.kfocus].at - v.t0) * ppm);
        else if (TL.kfocus == TL_NOW) cx = PAD_L + (float)((TL.now - v.t0) * ppm);
    }
    TL.cx = cx;
    bool growing = false;
    for (int i = TL.lo; i < TL.hi; i++) {
        const GitCommit *c = &log->c[i];
        float bx = PAD_L + (float)((c->at - v.t0) * ppm);
        float g = 0;
        TL.bx[i] = bx;
        TL.x[i] = tl_lens(bx, cx, k, LENS_R, &g);
        TL.g[i] = g;
        float kg = k * g;
        if (c->flags & GL_MERGE) {
            TL.w[i] = TL.h[i] = 4 + 6 * kg;
        } else {
            float h = mark_rest_h(log, i, &growing) * (1 + 2.0f * kg);
            TL.h[i] = fminf(h, TL.in_big ? 90.0f : TL.rect.h + 2 * OVER - 4);
            TL.w[i] = ((c->flags & GL_UNPUSHED) ? 3.0f : 1.5f) + 3.5f * kg;
        }
    }
    TL.now_bx = PAD_L + (float)((TL.now - v.t0) * ppm);
    TL.now_x = tl_lens(TL.now_bx, cx, k, LENS_R, &TL.now_g);
    TL.now_live = TL.now_x > -8 && TL.now_x < TL.rect.w + 8;

    TL.group_n = 0;
    if (TL.hover && !TL.dragging) {
        float d = 0;
        TL.focus = tl_hit(TL.x, TL.live_on ? TL.live : NULL, TL.lo, TL.hi, TL.cx, HIT_D, TL.now_x, TL.now_live, &d);
    } else if (TL.kactive) {
        TL.focus = TL.kfocus;
    } else {
        TL.focus = -1;
    }
    if (TL.focus >= 0)
        TL.group_n = tl_group(TL.bx, TL.live_on ? TL.live : NULL, TL.lo, TL.hi, TL.focus, GROUP_PX, TL.group, 8);
    return growing;
}

static void describe(const GitLog *log, int i, char *out, size_t cap) {
    if (i == TL_NOW) { snprintf(out, cap, "Now, not committed"); return; }
    if (!log || i < 0 || i >= log->n) { snprintf(out, cap, "No commit"); return; }
    char age[48];
    gl_age(age, (int)sizeof age, (int64_t)TL.now, log->c[i].at);
    snprintf(out, cap, "%s, %s, %s", pool(log, log->authors[log->c[i].author].name), age, pool(log, log->c[i].subject));
}

/* The date labels above the line, and the tag names below it. */
static void labels(const GitLog *log) {
    static TlTick ticks[MAX_TICKS];
    TlView v = TL.ax.view;
    double span = v.t1 - v.t0;
    if (span <= 0) return;
    float ppm = (float)(TL.width / span);
    int n = tl_ticks(v, ppm, 72, TL.utc_off, ticks, MAX_TICKS);
    float last = -1e9f, k = TL.ax.k;
    float ly = line_y();
    float half = TL.rect.w * 0.5f;   /* BARE_TOP: x counts from the top centre of the axis */
    for (int i = 0; i < n; i++) {
        float x = PAD_L + (float)((ticks[i].t - v.t0) * ppm);
        if (x < 18 || x > TL.rect.w - 18 || x - last < 72) continue;
        last = x;
        float op = 1;
        if (k > 0.01f && fabsf(x - TL.cx) < 60) op = 1 - 0.7f * k;
        bare_text(ticks[i].text, .font = app.font, .size = 11, .color = L.muted, .opacity = op, .nowrap = true,
                  .position = BARE_ABSOLUTE, .anchor = BARE_TOP, .x = x - half, .y = TL.in_big ? 10.0f : 5.0f,
                  .letter_spacing = 0.2f);
    }
    if (!log) return;
    float tag_last = -1e9f;
    int shown = 0;
    for (int i = TL.lo; i < TL.hi && shown < 16; i++) {
        const GitCommit *c = &log->c[i];
        if (!(c->flags & GL_TAG) || !c->refs || !in_scope(i)) continue;
        float x = TL.x[i];
        if (x < 18 || x > TL.rect.w - 18 || x - tag_last < 56) continue;
        tag_last = x;
        shown++;
        char name[40];
        snprintf(name, sizeof name, "%s", pool(log, c->refs));
        char *comma = strchr(name, ',');
        if (comma) *comma = 0;
        float op = 1 - 0.6f * TL.ax.k * TL.g[i];
        bare_text(name, .font = app.font, .size = 10, .color = L.muted, .opacity = op, .nowrap = true,
                  .position = BARE_ABSOLUTE, .anchor = BARE_TOP, .x = x - half, .y = ly + 9);
    }
}

/* ---- the strip ---------------------------------------------------------------------------------------------- */

static bool chip(BareId id, const char *label, bool dot, BareRect *rect) {
    bool clicked = false;
    BareColor fill = L.dark ? BARE_RGBA(255, 255, 255, 16) : BARE_RGBA(0, 0, 0, 10);
    BareColor hot = L.dark ? BARE_RGBA(255, 255, 255, 28) : BARE_RGBA(0, 0, 0, 18);
    bare_row(.id = id, .height = 26, .pad = { 0, dot ? 11.0f : 9.0f, 0, dot ? 9.0f : 11.0f }, .gap = 6,
             .align = BARE_CENTER, .radius = 13, .color = fill, .border = 1, .border_color = L.hairline,
             .hover = { .color = hot }, .press = { .scale = 0.97f }, .animate = L.fast, .cursor = BARE_CURSOR_HAND,
             .focusable = true, .a11y = { .role = BARE_ROLE_BUTTON, .label = label }) {
        clicked = bare_this().clicked;
        if (rect) *rect = bare_this().rect;
        if (dot) bare_box(.width = 6, .height = 6, .radius = 3, .color = L.accent, .passthrough = true);
        bare_text(label, .font = app.font, .size = 12, .color = L.text, .nowrap = true);
        if (!dot) ui_icon(IC_CHEVRON_D, 10, L.muted);
    }
    return clicked;
}

static void range_label(char *out, size_t cap) {
    if (!TL.custom) { snprintf(out, cap, "%s", range_name[TL.range]); return; }
    TlView v = tl_axis_target(&TL.ax);
    gl_span_words(out, (int)cap, v.t1 - v.t0);
}

static void axis(GitLog *log) {
    describe(log, TL.focus, TL.a11y, sizeof TL.a11y);
    bare_stack(.id = TL.in_big ? BARE_ID("tl_axis_big") : BARE_ID("tl_axis"), .width = BARE_GROW, .height = BARE_GROW, .focusable = true,
               .cursor = TL.dragging ? BARE_CURSOR_DEFAULT : BARE_CURSOR_HAND,
               .a11y = { .role = BARE_ROLE_SLIDER, .label = "Git timeline", .value = TL.a11y }) {
        BareState s = bare_this();
        if (s.rect.w != TL.rect.w || s.rect.x != TL.rect.x || s.rect.y != TL.rect.y || s.rect.h != TL.rect.h)
            bare_wake();   /* the canvas follows the box on the next frame */
        TL.rect = s.rect;
        TL.width = fmaxf(s.rect.w - PAD_L - PAD_R, 40);
        tl_axis_bounds(&TL.ax, TL.tmin, TL.tmax, TL.width);
        axis_input(s, log);
        TL.ax.on = (TL.hover && !TL.dragging) || TL.kactive;
        bool moving = tl_axis_step(&TL.ax, bare_time(), bare_dt(), app_reduced_motion(), TL.tmin, TL.tmax);
        bool growing = false;
        if (log && log->n && grow_arrays(log->n)) growing = layout_marks(log);
        else { TL.lo = TL.hi = 0; TL.focus = TL.hover && !TL.dragging ? TL_NOW : -1; }
        if (log && !log->n) TL.focus = -1;
        labels(log);
        if (!log || !log->n) {
            const char *msg = TL.failed ? "Git could not read the history of this repository." :
                              log ? "No commits yet" : "";
            if (msg[0])
                bare_text(msg, .font = app.font, .size = 12, .color = L.muted, .nowrap = true,
                          .position = BARE_ABSOLUTE, .anchor = BARE_MIDDLE);
        }
        if (log) want_sizes(log, moving);
        bool pulse = TL.pulse_at > 0 && bare_time() - TL.pulse_at < 2.1;
        if (moving || growing || pulse) bare_wake();
        if (TL.save_due && !moving && !TL.dragging && bare_time() >= TL.save_at) {
            TL.save_due = false;
            save_view();
        } else if (TL.save_due) {
            bare_wake_in(0.25f);
        }
    }
}

static void strip_items(Tab *t, GitLog *log, bool big) {
    if (ui_icon_button(BARE_ID("tl_older"), IC_BACK, log != NULL, "Older commits").clicked) pan_frac(-0.8f);
    char lab[48];
    range_label(lab, sizeof lab);
    bare_box(.width = 2);
    BareRect r = { 0 };
    if (chip(BARE_ID("tl_range"), lab, false, &r)) {
        open_menu(MENU_RANGE, r.x, r.y + r.h + 4, -1);
    }
    axis(log);
    if (chip(BARE_ID("tl_now"), "Now", true, NULL)) go_now();
    bare_box(.width = 2);
    if (ui_icon_button(BARE_ID("tl_newer"), IC_FORWARD, log != NULL, "Newer commits").clicked) pan_frac(0.8f);
    if (!big)
        bare_column(.height = BARE_GROW, .pad = { 2, 0, 0, 0 }) {
            if (ui_icon_button(BARE_ID("tl_expand"), IC_MAX, log != NULL, "Open the large view").clicked)
                ui_timeline_open(log && log->head >= 0 ? log->head : log && log->n ? log->n - 1 : -1);
        }
    (void)t;
}

/* The inside of the strip row. While the large view is open, the strip is empty: it grew into the panel. */
static void strip_body(Tab *t, GitLog *log) {
    TL.strip_rect = bare_this().rect;
    if (TL.big || TL.bigp > 0) return;
    TL.in_big = false;
    strip_items(t, log, false);
}

void ui_timeline_strip(Tab *t) {
    TL.frame++;
    wchar_t root[1024];
    if (!ui_timeline_on() || !tab_root(t, root, 1024)) {
        TL.kactive = false;
        if (TL.big || TL.bigp > 0) big_close(true);
        return;
    }
    ui_git_tick();
    TL.now = (double)time(NULL);
    if (wcscmp(root, TL.root)) {   /* another repository */
        wcscpy(TL.root, root);
        make_root_key();
        TL.statkey[0] = 0;
        TL.view_set = false;
        TL.gen = 0;
        TL.counts_known = false;
        TL.pulse_at = 0;
        TL.menu = MENU_NONE_;
        TL.utc_off = utc_offset_s();
    }
    git_log_want(TL.root, false);
    check_status(t);
    bool failed = false;
    GitLog *log = git_log_get(TL.root, &failed);
    TL.failed = failed;
    if (log && log->gen != TL.gen) on_new_log(log);
    scope_tick_all(log);
    TL.tmax = TL.now;
    TL.shown_frame = TL.frame;

    if (!L.liquid) {
        bare_row(.id = BARE_ID("tl_strip"), .width = BARE_GROW, .height = STRIP_H, .pad = { 0, 8, 0, 8 }, .gap = 2,
                 .align = BARE_CENTER, .color = L.bar) {
            strip_body(t, log);
        }
        bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    } else {
        bare_row(.width = BARE_GROW, .pad = { 6, 10, 2, 10 }) {
            bare_row(.id = BARE_ID("tl_strip"), .width = BARE_GROW, .height = STRIP_H, .pad = { 0, 10, 0, 10 },
                     .gap = 2, .align = BARE_CENTER, .radius = STRIP_H * 0.5f, .glass = L.glass_bar,
                     .color = BARE_CLEAR, .border = 1, .border_color = L.hairline) {
                strip_body(t, log);
            }
        }
    }
}

/* ---- the canvas --------------------------------------------------------------------------------------------- */

static Inst *push(void) {
    if (TL.inst_n == TL.inst_cap) {
        int cap = TL.inst_cap ? TL.inst_cap * 2 : 512;
        Inst *p = realloc(TL.inst, sizeof *p * (size_t)cap);
        if (!p) return NULL;
        TL.inst = p;
        TL.inst_cap = cap;
    }
    Inst *s = &TL.inst[TL.inst_n++];
    memset(s, 0, sizeof *s);
    return s;
}

/* One shape, in axis pixels (y from the top of the axis); the canvas scale and offset are applied here. */
static void shape(int kind, float x, float y, float w, float h, BareColor c, float alpha, float stroke, float e1,
                  float e2) {
    Inst *s = push();
    if (!s) return;
    float sc = bare_pixel_scale();
    s->a[0] = x * sc, s->a[1] = (y + OVER) * sc, s->a[2] = w * sc, s->a[3] = h * sc;
    col4(c, alpha, s->b);
    s->c[0] = (float)kind, s->c[1] = stroke * sc, s->c[2] = e1 * sc, s->c[3] = e2;
}

/* The large view: a faint area chart of the commits for each step of 6 px, behind the marks. */
static void area_chart(const GitLog *log, float W, float ly) {
    enum { STEP = 6, MAXB = 1024 };
    static float cnt[MAXB], sm[MAXB];
    int nb = (int)(W / STEP) + 1;
    if (nb > MAXB) nb = MAXB;
    if (nb < 3) return;
    memset(cnt, 0, sizeof(float) * (size_t)nb);
    for (int i = TL.lo; i < TL.hi; i++) {
        if (!in_scope(i) || (TL.author_filter >= 0 && log->c[i].author != TL.author_filter)) continue;
        int b = (int)(TL.bx[i] / STEP);
        if (b >= 0 && b < nb) cnt[b] += 1;
    }
    float mx = 0;
    for (int b = 0; b < nb; b++) {
        float l = b ? cnt[b - 1] : cnt[b], r = b + 1 < nb ? cnt[b + 1] : cnt[b];
        sm[b] = (l + 2 * cnt[b] + r) * 0.25f;
        if (sm[b] > mx) mx = sm[b];
    }
    if (mx <= 0) return;
    if (mx < 3) mx = 3;   /* one commit alone is not a peak */
    float room = (ly - 34) * 0.75f;
    for (int b = 0; b < nb; b++) {
        if (sm[b] <= 0) continue;
        float h = room * sqrtf(sm[b] / mx);
        shape(SH_COLUMN, b * STEP + STEP * 0.5f, ly - h * 0.5f, STEP, h, L.text, L.dark ? 0.075f : 0.06f, 0, 0, 0);
    }
}

static void build_shapes(const GitLog *log) {
    TL.inst_n = 0;
    float W = TL.rect.w, ly = line_y(), k = TL.ax.k;
    bool hc = app.high_contrast;
    if (TL.in_big && log && TL.hi > TL.lo) area_chart(log, W, ly);
    BareColor line = hc ? L.text : L.muted;
    float la = hc ? 0.8f : (L.dark ? 0.34f : 0.42f);

    /* 1. the line: solid up to the newest pushed mark, dotted after it */
    float xu = W;
    if (log && log->n && log->newest_pushed < log->n - 1) {
        int up = log->newest_pushed;
        xu = up >= TL.lo && up < TL.hi ? TL.x[up] : (up >= 0 && up < TL.lo ? -1 : up < 0 ? -1 : W);
        xu = clampf(xu, 0, W);
    }
    if (xu > 0) shape(SH_LINE, xu * 0.5f, ly, xu, 1, line, la, 0, 36, xu < W ? 4.0f : 0.0f);
    if (xu < W) shape(SH_LINE, (xu + W) * 0.5f, ly, W - xu, 1, line, la, 0, 36, 3.0f);   /* dotted, no fade at the left end */

    /* 2. the marks, oldest first, so newer marks are on top; the focus mark last */
    if (log) {
        for (int i = TL.lo; i < TL.hi; i++) {
            float x = TL.x[i];
            if (i == TL.focus || x < -12 || x > W + 12 || !in_scope(i)) continue;
            const GitCommit *c = &log->c[i];
            BareColor col = author_color(log, i);
            float a = hc ? 1.0f : 0.8f;
            if (TL.author_filter >= 0 && c->author != TL.author_filter) a = 0.14f;
            if (c->flags & GL_MERGE) shape(SH_DOT, x, ly, TL.w[i], TL.h[i], col, a, 0, 0, 0);
            else if (c->flags & GL_UNPUSHED) shape(SH_OUTLINE, x, ly, TL.w[i], TL.h[i], col, a, 1, 0, 0);
            else shape(SH_CAPSULE, x, ly, TL.w[i], TL.h[i], col, a, 0, 0, 0);
        }
        if (TL.focus >= 0 && TL.focus < log->n) {
            int i = TL.focus;
            const GitCommit *c = &log->c[i];
            BareColor col = focus_color(log, i);
            int kind = (c->flags & GL_MERGE) ? SH_DOT : (c->flags & GL_UNPUSHED) ? SH_OUTLINE : SH_CAPSULE;
            shape(kind, TL.x[i], ly, TL.w[i], TL.h[i], col, 1, 1.25f, 0, 0);
        }
        /* 3. the HEAD ring and the tag diamonds */
        int hd = log->head;
        if (hd >= TL.lo && hd < TL.hi && in_scope(hd))
            shape(SH_RING, TL.x[hd], ly, TL.w[hd] + 6, TL.h[hd] + 6, L.text, hc ? 1 : 0.85f, 1.5f, 0, 0);
        int sl = TL.selected;
        if (TL.in_big && sl >= TL.lo && sl < TL.hi) {   /* the selected commit: a ring and a line down */
            float bottom = TL.rect.h + OVER;
            float top = ly + TL.h[sl] * 0.5f + 5;
            if (bottom > top) shape(SH_CAPSULE, TL.x[sl], (top + bottom) * 0.5f, 1.5f, bottom - top, L.accent, 0.55f, 0, 0, 0);
            shape(SH_RING, TL.x[sl], ly, TL.w[sl] + 9, TL.h[sl] + 9, L.accent, 1, 2, 0, 0);
        }
        for (int i = TL.lo; i < TL.hi; i++) {
            if (!(log->c[i].flags & GL_TAG) || !in_scope(i)) continue;
            float x = TL.x[i];
            if (x < -8 || x > W + 8) continue;
            shape(SH_DIAMOND, x, ly - TL.h[i] * 0.5f - 6, 7, 8, L.text, hc ? 1 : 0.9f, 0, 0, 0);
        }
    }
    /* 4. the Now dot */
    if (TL.now_live) {
        bool changes = TL.mod_n + TL.new_n > 0;
        float r = (changes ? 3.5f : 2.5f) + 3 * k * TL.now_g;
        if (TL.in_big && TL.selected == TL_NOW) shape(SH_RING, TL.now_x, ly, 2 * r + 9, 2 * r + 9, L.accent, 1, 2, 0, 0);
        BareColor c = changes ? L.accent : L.muted;
        if (TL.focus == TL_NOW && hc) c = shell_contrast() ? shell_contrast()->highlight : L.accent;
        shape(SH_DOT, TL.now_x, ly, 2 * r, 2 * r, c, changes ? 0.95f : 0.7f, 0, 0, 0);
    }
    TL.inst_over = TL.inst_n;

    /* draw 2 (added light): the glow, the bright line, the pulse of the Now dot */
    if (!hc) {
        if (log && TL.focus >= 0 && TL.focus < log->n) {
            int i = TL.focus;
            shape(SH_GLOW, TL.x[i], ly, TL.w[i], TL.h[i], author_color(log, i), L.liquid ? 0.55f : 0.4f, 0, 12, 0);
        }
        if (k > 0.01f) shape(SH_BRIGHT, TL.cx, ly, 160, 1.5f, L.accent, 0.35f * k, 0, 0, 0);
        if (TL.now_live && TL.focus == TL_NOW) shape(SH_GLOW, TL.now_x, ly, 8, 8, L.accent, 0.5f, 0, 10, 0);
        if (TL.flash_on && log && TL.flash && TL.flash_cap >= log->n) {   /* the commits with a new hash, one after the other */
            double ft = bare_time() - TL.flash_t0, step = TL.flash_n > 1 ? fmin(0.03, 1.2 / TL.flash_n) : 0;
            for (int i = TL.lo; i < TL.hi; i++) {
                if (TL.flash[i] < 0 || !in_scope(i)) continue;
                double f = ft - TL.flash[i] * step;
                if (f < 0 || f > FLASH_S) continue;
                float a = sinf(3.14159265f * (float)(f / FLASH_S));
                shape(SH_GLOW, TL.x[i], ly, TL.w[i], TL.h[i], L.accent, 0.85f * a, 0, 14, 0);
                shape(SH_RING, TL.x[i], ly, TL.w[i] + 6, TL.h[i] + 6, L.accent, a, 1.5f, 0, 0);
            }
        }
        double ph = bare_time() - TL.pulse_at;
        if (TL.pulse_at > 0 && ph >= 0 && ph < 2.1 && TL.now_live) {
            float p = (float)fmod(ph, 0.7) / 0.7f, r = 3.5f + 2 + p * 12;
            shape(SH_RING, TL.now_x, ly, 2 * r, 2 * r, L.accent, 0.55f * (1 - p), 1.5f, 0, 0);
        }
    }
}

static bool gpu_ready(int cw, int ch) {
    if (TL.gpu_bad) return false;
    if (!TL.gpu_tried) {
        TL.gpu_tried = true;
        TL.sh = bare_shader(&timeline_shader);
        TL.rs = bare_shader(&timeline_resolve_shader);
        if (!TL.sh || !TL.rs) { TL.gpu_bad = true; return false; }
    }
    if (cw != TL.cw || ch != TL.chh || !TL.ca || !TL.cb) {
        if (TL.ca) bare_image_free(TL.ca);
        if (TL.cb) bare_image_free(TL.cb);
        TL.ca = bare_canvas(.width = cw, .height = ch, .format = BARE_RGBA16F);
        TL.cb = bare_canvas(.width = cw, .height = ch);
        TL.cw = cw, TL.chh = ch;
        TL.drawn = 0;
        if (!TL.ca || !TL.cb) { TL.gpu_bad = true; return false; }
    }
    return true;
}

static uint64_t hash_shapes(int cw, int ch) {
    uint64_t h = 1469598103934665603ull;
    const unsigned char *p = (const unsigned char *)TL.inst;
    size_t n = sizeof(Inst) * (size_t)TL.inst_n;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    h ^= (uint64_t)cw * 31 + (uint64_t)ch * 131 + (uint64_t)TL.inst_over * 7919;
    return h ? h : 1;
}

/* The fallback: the marks as Bare boxes (at most 600, the newest first). */
static void boxes(const GitLog *log) {
    float ly = line_y() + OVER;
    bare_stack(.id = BARE_ID("tl_boxes"), .position = BARE_ABSOLUTE, .x = TL.rect.x, .y = TL.rect.y - OVER,
               .width = TL.rect.w, .height = TL.rect.h + 2 * OVER, .passthrough = true) {
        bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = ly - 0.5f, .width = TL.rect.w, .height = 1,
                 .color = with_alpha(L.muted, 0.35f), .passthrough = true);
        int drawn = 0;
        for (int i = TL.hi - 1; log && i >= TL.lo && drawn < 600; i--) {
            float x = TL.x[i];
            if (x < -8 || x > TL.rect.w + 8 || !in_scope(i)) continue;
            drawn++;
            bool f = i == TL.focus;
            BareColor c = with_alpha(f ? focus_color(log, i) : author_color(log, i), f ? 1 : 0.8f);
            bare_box(.position = BARE_ABSOLUTE, .x = x - TL.w[i] * 0.5f, .y = ly - TL.h[i] * 0.5f, .width = TL.w[i],
                     .height = TL.h[i], .radius = TL.w[i] * 0.5f, .color = c, .passthrough = true,
                     .shadow = f ? (BareShadow){ 0, 0, 12, 0, with_alpha(c, 0.45f) } : (BareShadow){ 0 });
        }
        if (TL.now_live) {
            bool ch = TL.mod_n + TL.new_n > 0;
            float r = ch ? 3.5f : 2.5f;
            bare_box(.position = BARE_ABSOLUTE, .x = TL.now_x - r, .y = ly - r, .width = 2 * r, .height = 2 * r,
                     .radius = r, .color = ch ? L.accent : L.muted, .passthrough = true);
        }
    }
}

static void canvas(const GitLog *log) {
    if (TL.rect.w < 8 || TL.rect.h < 8) return;
    float sc = bare_pixel_scale();
    int cw = (int)ceilf(TL.rect.w * sc), ch = (int)ceilf((TL.rect.h + 2 * OVER) * sc);
    if (!gpu_ready(cw, ch)) { boxes(log); return; }
    build_shapes(log);
    if (TL.inst_n > 0) {
        uint64_t h = hash_shapes(cw, ch);
        if (h != TL.drawn) {
            TL.drawn = h;
            float res[4] = { (float)cw, (float)ch, 0, 0 };
            bare_draw(.target = TL.ca, .shader = TL.sh, .clear = true, .vertex_count = 6, .instances = TL.inst,
                      .instance_size = (int)sizeof(Inst), .instance_count = TL.inst_over, .blend = BARE_BLEND_OVER,
                      BARE_PARAMS(res));
            if (TL.inst_n > TL.inst_over)
                bare_draw(.target = TL.ca, .shader = TL.sh, .vertex_count = 6, .instances = TL.inst + TL.inst_over,
                          .instance_size = (int)sizeof(Inst), .instance_count = TL.inst_n - TL.inst_over,
                          .blend = BARE_BLEND_ADD, BARE_PARAMS(res));
            bare_pass(.target = TL.cb, .shader = TL.rs, .inputs = { TL.ca });
        }
    }
    bare_box(.id = BARE_ID("tl_canvas"), .position = BARE_ABSOLUTE, .x = TL.rect.x, .y = TL.rect.y - OVER,
             .width = TL.rect.w, .height = TL.rect.h + 2 * OVER, .image = TL.cb, .passthrough = true);
}

/* ---- the peek card ------------------------------------------------------------------------------------------ */

static void peek_state(void) {
    double now = bare_time();
    int f = TL.dragging || TL.menu ? -1 : TL.focus;
    if (f != -1) {
        if (f != TL.peek_cand) { TL.peek_cand = f; TL.peek_since = now; }
        if (TL.peek_on || now - TL.peek_since >= 0.06) {
            if (!TL.peek_on) TL.peek_x = TL.rect.x + (f == TL_NOW ? TL.now_x : TL.x[f]), TL.peek_v = 0;
            TL.peek_on = true;
            TL.peek = f;
        } else {
            bare_wake_in((float)(0.061 - (now - TL.peek_since)));
        }
        TL.peek_gone = 0;
    } else {
        TL.peek_cand = -1;
        if (TL.peek_on) {
            if (!TL.peek_gone) TL.peek_gone = now;
            if (now - TL.peek_gone >= 0.13 || TL.dragging) TL.peek_on = false;
            else bare_wake_in(0.14f);
        }
    }
}

static void peek_spring(void) {
    float target = TL.rect.x + (TL.peek == TL_NOW ? TL.now_x : TL.x[TL.peek]);
    if (app_reduced_motion()) { TL.peek_x = target; TL.peek_v = 0; return; }
    float dt = fminf(bare_dt(), 0.05f) * 0.5f;
    const float K = 700, D = 2 * sqrtf(700) * 0.92f;
    for (int s = 0; s < 2; s++) {
        float a = K * (target - TL.peek_x) - D * TL.peek_v;
        TL.peek_v += a * dt;
        TL.peek_x += TL.peek_v * dt;
    }
    if (fabsf(target - TL.peek_x) < 0.2f && fabsf(TL.peek_v) < 1) TL.peek_x = target, TL.peek_v = 0;
    else bare_wake();
}

static void avatar(const GitLog *log, int ci, float size) {
    const GitAuthor *a = &log->authors[log->c[ci].author];
    BareColor c = author_color(log, ci);
    bare_row(.width = size, .height = size, .radius = size * 0.5f, .color = with_alpha(c, 0.9f), .align = BARE_CENTER,
             .justify = BARE_CENTER, .passthrough = true) {
        bare_text(a->initials, .font = app.font_semibold, .size = size * 0.42f, .color = BARE_RGB(18, 18, 22),
                  .nowrap = true);
    }
}

static void peek_commit(const GitLog *log, int i) {
    const GitCommit *c = &log->c[i];
    const GitAuthor *au = &log->authors[c->author];
    char age[48];
    gl_age(age, (int)sizeof age, (int64_t)TL.now, c->at);
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
        avatar(log, i, 24);
        bare_text(pool(log, au->name), .font = app.font_semibold, .size = 13, .color = L.text, .nowrap = true,
                  .ellipsis = true);
        bare_box(.width = BARE_GROW);
        bare_text(age, .font = app.font, .size = 11, .color = L.muted, .nowrap = true);
    }
    bare_text(pool(log, c->subject), .font = app.font, .size = 13, .color = L.text, .max_lines = 2, .ellipsis = true);
    bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER) {
        char sh[8];
        snprintf(sh, sizeof sh, "%.7s", c->oid);
        bare_text(sh, .font = BARE_MONO, .size = 11, .color = L.muted, .nowrap = true);
        if (c->flags & GL_SIZED && !(c->flags & GL_MERGE)) {
            char files[32], ins[16], del[16];
            snprintf(files, sizeof files, "\xC2\xB7  %d %s", c->files, c->files == 1 ? "file" : "files");
            snprintf(ins, sizeof ins, "+%d", c->ins);
            snprintf(del, sizeof del, "\xE2\x88\x92%d", c->del);
            bare_text(files, .font = app.font, .size = 11, .color = L.muted, .nowrap = true);
            bare_text(ins, .font = app.font, .size = 11, .color = L.good, .nowrap = true);
            bare_text(del, .font = app.font, .size = 11, .color = L.danger, .nowrap = true);
            int tot = c->ins + c->del, g = tot ? (int)lroundf(5.0f * (float)c->ins / (float)tot) : 0;
            bare_row(.gap = 2, .align = BARE_CENTER, .passthrough = true) {
                for (int k = 0; k < 5; k++)
                    bare_box(.width = 6, .height = 6, .radius = 1.5f,
                             .color = !tot ? L.track : k < g ? L.good : L.danger, .passthrough = true);
            }
        }
        bare_box(.width = BARE_GROW);
        BareColor fill = L.dark ? BARE_RGBA(255, 255, 255, 18) : BARE_RGBA(0, 0, 0, 12);
        if (c->flags & GL_TAG && c->refs) {
            char tag[40];
            snprintf(tag, sizeof tag, "%s", pool(log, c->refs));
            char *comma = strchr(tag, ',');
            if (comma) *comma = 0;
            bare_row(.height = 18, .pad = { 0, 7, 0, 7 }, .radius = 9, .color = fill, .align = BARE_CENTER) {
                bare_text(tag, .font = app.font, .size = 10.5f, .color = L.text, .nowrap = true);
            }
        }
        if (c->flags & GL_UNPUSHED)
            bare_row(.height = 18, .pad = { 0, 7, 0, 7 }, .radius = 9, .color = with_alpha(L.accent, 0.16f),
                     .align = BARE_CENTER) {
                bare_text("Not pushed", .font = app.font, .size = 10.5f, .color = L.accent, .nowrap = true);
            }
    }
}

static void peek_group(const GitLog *log) {
    char head[40];
    snprintf(head, sizeof head, "%d commits here", TL.group_n);
    bare_text(head, .font = app.font_semibold, .size = 13, .color = L.text, .nowrap = true);
    int kept = TL.group_n < 8 ? TL.group_n : 8, shown = kept < 4 ? kept : 4;
    for (int k = 0; k < shown; k++) {
        int i = TL.group[0] + TL.group_n - 1 - k;   /* the newest first (the run is consecutive) */
        if (i < 0 || i >= log->n) break;
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_box(.width = 6, .height = 6, .radius = 3, .color = author_color(log, i));
            bare_text(pool(log, log->c[i].subject), .font = app.font, .size = 12, .color = L.text, .nowrap = true,
                      .ellipsis = true);
        }
    }
    if (TL.group_n > shown) {
        char more[32];
        snprintf(more, sizeof more, "and %d more", TL.group_n - shown);
        bare_text(more, .font = app.font, .size = 11, .color = L.muted, .nowrap = true);
    }
    bare_text("Click or use the wheel to separate them", .font = app.font, .size = 11, .color = L.muted,
              .nowrap = true);
}

static void peek_card(const GitLog *log) {
    peek_state();
    if (!TL.peek_on || TL.peek == -1) return;
    if (TL.peek >= 0 && (!log || TL.peek >= log->n || TL.peek < TL.lo || TL.peek >= TL.hi)) return;
    peek_spring();
    float x = clampf(TL.peek_x - PEEK_W * 0.5f, 8, app.win.x - 8 - PEEK_W);
    float y = TL.rect.y + TL.rect.h + (L.liquid ? 12.0f : 8.0f);
    BareColor bg = L.liquid ? BARE_CLEAR : L.bar;
    bare_column(.id = BARE_ID("tl_peek"), .position = BARE_ABSOLUTE, .x = x, .y = y, .width = PEEK_W, .padding = 12,
                .gap = 7, .radius = L.liquid ? 14.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                .color = bg, .border = 1, .border_color = L.hairline, .shadow = L.float_shadow, .passthrough = true,
                .a11y = { .role = BARE_ROLE_NONE }) {
        if (TL.peek == TL_NOW) {
            char s[96];
            if (TL.mod_n + TL.new_n)
                snprintf(s, sizeof s, "Not committed: %d modified, %d new", TL.mod_n, TL.new_n);
            else
                snprintf(s, sizeof s, "No changes that are not committed");
            bare_row(.gap = 8, .align = BARE_CENTER) {
                bare_box(.width = 8, .height = 8, .radius = 4, .color = TL.mod_n + TL.new_n ? L.accent : L.muted);
                bare_text("Now", .font = app.font_semibold, .size = 13, .color = L.text, .nowrap = true);
            }
            bare_text(s, .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true);
        } else if (TL.group_n > 1) {
            peek_group(log);
        } else {
            peek_commit(log, TL.peek);
        }
    }
}

/* ---- the menu ----------------------------------------------------------------------------------------------- */

bool ui_timeline_menu_open(void) { return TL.menu != MENU_NONE_ || TL.big; }

static bool menu_row(BareId id, const char *label, bool checked) {
    bool c = false;
    bare_row(.id = id, .width = BARE_GROW, .height = 30, .pad = { 0, 14, 0, 10 }, .gap = 8, .align = BARE_CENTER,
             .radius = L.liquid ? 10.0f : 4.0f, .hover = { .color = L.hover }, .animate = L.fast,
             .a11y = { .role = BARE_ROLE_MENU_ITEM, .label = label, .checked = checked }) {
        c = bare_this().clicked;
        bare_stack(.width = 16, .height = 16, .align = BARE_CENTER, .passthrough = true) {
            if (checked) ui_icon(IC_CHECK, 12, L.accent);
        }
        bare_text(label, .font = app.font, .size = L.font, .color = L.text, .nowrap = true);
    }
    return c;
}

static void menu(const GitLog *log) {
    if (!TL.menu) return;
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { TL.menu = MENU_NONE_; return; }
    if (TL.frame != TL.menu_frame &&
        bare_box(.id = BARE_ID("tl_menu_catcher"), .position = BARE_ABSOLUTE, .width = BARE_GROW,
                 .height = BARE_GROW).clicked) {
        TL.menu = MENU_NONE_;
        return;
    }
    float w = 220, h = TL.menu == MENU_MARK ? 134.0f : TL.menu == MENU_EMPTY ? 231.0f : 192.0f;
    float x = clampf(TL.menu_x, 8, app.win.x - 8 - w), y = clampf(TL.menu_y, 8, app.win.y - 8 - h);
    int pick = -2;
    bare_column(.id = BARE_ID("tl_menu"), .position = BARE_ABSOLUTE, .x = x, .y = y, .width = w, .padding = 6,
                .radius = L.liquid ? 18.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.hairline,
                .shadow = L.float_shadow, .a11y = { .role = BARE_ROLE_MENU, .label = "Git timeline" }) {
        if (TL.menu == MENU_MARK) {
            if (menu_row(BARE_ID("tl_m_open"), "Open", false)) pick = 100;
            if (menu_row(BARE_ID("tl_m_hash"), "Copy hash", false)) pick = 101;
            if (menu_row(BARE_ID("tl_m_msg"), "Copy message", false)) pick = 102;
            if (menu_row(BARE_ID("tl_m_edit"), "Edit message", false)) pick = 103;
        } else {
            for (int r = 0; r < R_COUNT; r++)
                if (menu_row(BARE_IDI("tl_m_range", r), range_name[r], !TL.custom && TL.range == r)) pick = r;
            if (TL.menu == MENU_EMPTY) {
                bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline, .passthrough = true);
                if (menu_row(BARE_ID("tl_m_hide"), "Hide the Git timeline", false)) pick = 200;
            }
        }
    }
    if (pick == -2) return;
    int mark = TL.menu_mark;
    TL.menu = MENU_NONE_;
    if (pick >= 0 && pick < R_COUNT) preset_view(pick, 0.25f);
    else if (pick == 200) ui_timeline_set_on(false);
    else if (log && mark >= 0 && mark < log->n) {
        if (pick == 100) ui_timeline_open(mark);
        else if (pick == 101) { bare_set_clipboard(log->c[mark].oid); app_toast("Hash copied"); }
        else if (pick == 102) { bare_set_clipboard(pool(log, log->c[mark].subject)); app_toast("Message copied"); }
        else if (pick == 103) { ui_timeline_open(mark); TL.edit_after_open = true; }
    }
}

static void big_view(GitLog *log);

static void edit_tick(GitLog *log);

void ui_timeline_overlay(void) {
    if (TL.shown_frame != TL.frame || !TL.shown_frame) return;
    GitLog *log = cur_log();
    edit_tick(log);
    if (TL.big || TL.bigp > 0) { big_view(log); return; }
    canvas(log);
    peek_card(log);
    menu(log);
}

/* ---- the large view ----------------------------------------------------------------------------------------- */

/* "This folder": git rev-list HEAD -- <folder> on the log thread gives the commits in the scope. */
static void scope_ask(void) {
    git_query_forget(TL.t_scope);
    TL.t_scope = 0;
    TL.live_on = false;
    if (!TL.scope_folder || !TL.root[0]) return;
    wchar_t rel[1024];
    w_from_u8(rel, 1024, TL.scope_rel[0] ? TL.scope_rel : ".", -1);
    const wchar_t *a[] = { L"rev-list", L"HEAD", L"--", rel };
    TL.t_scope = git_query(TL.root, a, 4, (size_t)16 << 20);
    TL.scope_gen = TL.gen;
    bare_wake();
}

static void scope_tick_all(GitLog *log) {
    if (!TL.t_scope) return;
    GitOutput o;
    bool failed = false;
    if (!git_query_take(TL.t_scope, &o, &failed)) return;
    TL.t_scope = 0;
    if (!failed && o.code == 0 && log && TL.scope_gen == log->gen) {
        if (log->n > TL.live_cap) {
            uint8_t *v = realloc(TL.live, (size_t)log->n);
            if (v) TL.live = v, TL.live_cap = log->n;
        }
        if (TL.live && log->n <= TL.live_cap) {
            memset(TL.live, 0, (size_t)log->n);
            const char *s = o.data, *end = o.data + o.len;
            while (s + 40 <= end) {
                char oid[41];
                memcpy(oid, s, 40);
                oid[40] = 0;
                int i = gl_find(log, oid);
                if (i >= 0) TL.live[i] = 1;
                const char *nl = memchr(s, '\n', (size_t)(end - s));
                if (!nl) break;
                s = nl + 1;
            }
            TL.live_on = true;
            TL.drawn = 0;
        }
    }
    git_output_free(&o);
    bare_wake();
}

static void set_scope(bool folder) {
    if (folder == TL.scope_folder) return;
    TL.scope_folder = folder;
    snprintf(TL.scope_rel, sizeof TL.scope_rel, "%s", TL.tab_rel);
    scope_ask();
    TL.save_due = true;
    TL.save_at = bare_time() + 1.0;
}

static void big_close(bool now) {
    if (!TL.job) edit_cancel();
    TL.big = false;
    if (now || app_reduced_motion()) TL.bigp = 0;
    TL.peek_on = false;
    TL.menu = MENU_NONE_;
    ui_gitdiff_close();
    bare_wake();
}

/* Keep commit i (or Now) 40 px inside the view. */
static void keep_in_view(const GitLog *log, int i) {
    TlView v = tl_axis_target(&TL.ax);
    double t = i == TL_NOW ? TL.now : (double)log->c[i].at, span = v.t1 - v.t0;
    double edge = 40.0 * span / fmax(TL.width, 40);
    float secs = app_reduced_motion() ? 0 : 0.2f;
    if (t < v.t0 + edge) tl_axis_set(&TL.ax, (TlView){ t - edge, t - edge + span }, secs);
    else if (t > v.t1 - edge) tl_axis_set(&TL.ax, (TlView){ t + edge - span, t + edge }, secs);
}

static void big_select(const GitLog *log, int i) {
    if (i >= log->n) i = log->n - 1;
    if (i < 0 && i != TL_NOW) i = TL_NOW;
    if (TL.edit && !TL.job && (i < 0 || strcmp(log->c[i].oid, TL.ed_oid))) edit_cancel();
    TL.selected = i;
    if (i >= 0) {
        memcpy(TL.sel_oid, log->c[i].oid, 41);
        ui_gitdiff_select(TL.root, log->c[i].oid, log->c[i].parents);
    } else {
        TL.sel_oid[0] = 0;
        ui_gitdiff_select(TL.root, NULL, 0);
    }
    if (log->n || i == TL_NOW) keep_in_view(log, i);
    bare_wake();
}

/* The next commit in the scope: dir -1 is older, +1 is newer (after the newest commit comes Now). */
static int step_sel(const GitLog *log, int from, int dir) {
    if (from == TL_NOW) {
        if (dir > 0) return TL_NOW;
        from = log->n;
    }
    int i = from + dir;
    while (i >= 0 && i < log->n && !in_scope(i)) i += dir;
    if (i >= log->n) return TL_NOW;
    return i < 0 ? from : i;
}

/* ---- the commit edits (gitedit.c) ------------------------------------------------------------------------------ */

enum { ED_NONE, ED_MESSAGE, ED_AUTHOR, ED_SQUASH };

static void view_toast(const char *text, bool undo) {
    snprintf(TL.vt, sizeof TL.vt, "%s", text);
    TL.vt_at = bare_time();
    TL.vt_undo = undo;
    bare_wake();
    bare_wake_in(undo ? 8.2f : 3.2f);
}

static void edit_cancel(void) {
    TL.edit = ED_NONE;
    TL.ed_err[0] = 0;
    TL.confirm = false;
    git_query_forget(TL.t_squash);
    TL.t_squash = 0;
    TL.edit_after_open = false;
}

/* The first parent of the selected commit, from its detail ("" when the detail is not read). */
static bool first_parent(const GlDetail *d, char out[41]) {
    out[0] = 0;
    if (!d || !d->parents || strlen(d->parents) < 40) return false;
    memcpy(out, d->parents, 40);
    out[40] = 0;
    return true;
}

static void edit_start(const GitLog *log, int kind) {
    int i = TL.selected;
    if (!log || i < 0 || i >= log->n || TL.job) return;
    const GitCommit *c = &log->c[i];
    bool failed = false;
    const GlDetail *d = ui_gitdiff_detail(&failed);
    if (d && strcmp(d->oid, c->oid)) d = NULL;
    edit_cancel();
    TL.edit = kind;
    memcpy(TL.ed_oid, c->oid, 41);
    TL.ed_focus = true;
    const char *msg = d ? d->message : pool(log, c->subject);
    snprintf(TL.ed_msg, sizeof TL.ed_msg, "%s", msg);
    if (kind == ED_AUTHOR) {
        const GitAuthor *au = &log->authors[c->author];
        snprintf(TL.ed_name, sizeof TL.ed_name, "%s", d ? d->author : pool(log, au->name));
        snprintf(TL.ed_email, sizeof TL.ed_email, "%s", d ? d->email : pool(log, au->email));
    } else if (kind == ED_SQUASH) {   /* the message of the parent first, then this message */
        char par[41];
        if (first_parent(d, par)) {
            wchar_t w[48];
            w_from_u8(w, 48, par, -1);
            const wchar_t *a[] = { L"show", L"-s", L"--no-color", L"--format=%B", w, L"--" };
            TL.t_squash = git_query(TL.root, a, countof(a), (size_t)1 << 20);
        }
    }
    bare_wake();
}

static void edit_save(void) {
    if (TL.job || TL.edit == ED_NONE || TL.t_squash) return;
    if (!TL.rq && !(TL.rq = malloc(sizeof *TL.rq))) return;
    memset(TL.rq, 0, sizeof *TL.rq);
    TL.rq->kind = TL.edit == ED_MESSAGE ? GE_MESSAGE : TL.edit == ED_AUTHOR ? GE_AUTHOR : GE_SQUASH;
    memcpy(TL.rq->oid, TL.ed_oid, 41);
    snprintf(TL.rq->message, sizeof TL.rq->message, "%s", TL.ed_msg);
    snprintf(TL.rq->name, sizeof TL.rq->name, "%s", TL.ed_name);
    snprintf(TL.rq->email, sizeof TL.rq->email, "%s", TL.ed_email);
    TL.ed_err[0] = 0;
    TL.job = ge_job_start(GE_JOB_CHECK, TL.root, TL.rq, NULL, NULL);
    if (!TL.job) snprintf(TL.ed_err, sizeof TL.ed_err, "Conqueror could not start the change.");
    bare_wake();
}

static void edit_run(void) {
    TL.confirm = false;
    if (TL.job || !TL.rq) return;
    TL.job = ge_job_start(GE_JOB_RUN, TL.root, TL.rq, &TL.chk, NULL);
    if (!TL.job) snprintf(TL.ed_err, sizeof TL.ed_err, "Conqueror could not start the change.");
    bare_wake();
}

static void edit_undo(void) {
    if (TL.job || !TL.undo_n) return;
    TL.job = ge_job_start(GE_JOB_UNDO, TL.root, NULL, NULL, &TL.undo[TL.undo_n - 1].r);
    TL.vt_undo = false;
    bare_wake();
}

static void reload_after_edit(const char *select_oid) {
    if (select_oid && select_oid[0]) {
        snprintf(TL.sel_oid, sizeof TL.sel_oid, "%s", select_oid);
        TL.reselect = true;
    }
    git_log_want(TL.root, true);
    git_refresh(TL.root);
}

/* The flash: the commits that got a new hash, in the order of the log. */
static void flash_apply(const GitLog *log) {
    if (!TL.flash_txt || !log || gl_find(log, TL.flash_tip) < 0) return;
    if (app_reduced_motion() || app.high_contrast) { free(TL.flash_txt); TL.flash_txt = NULL; return; }
    if (log->n > TL.flash_cap) {
        int16_t *v = realloc(TL.flash, sizeof *v * (size_t)log->n);
        if (!v) return;
        TL.flash = v;
        TL.flash_cap = log->n;
    }
    for (int i = 0; i < log->n; i++) TL.flash[i] = -1;
    const char *s = TL.flash_txt;
    int fi = gl_find(log, TL.flash_first);
    if (fi >= 0) TL.flash[fi] = 0;
    while (strlen(s) >= 40) {
        char oid[41];
        memcpy(oid, s, 40);
        oid[40] = 0;
        int i = gl_find(log, oid);
        if (i >= 0) TL.flash[i] = 0;
        s = strchr(s, '\n');
        if (!s) break;
        s++;
    }
    TL.flash_n = 0;
    for (int i = 0; i < log->n; i++)
        if (TL.flash[i] >= 0) TL.flash[i] = (int16_t)(TL.flash_n < 32767 ? TL.flash_n++ : 32767);
    free(TL.flash_txt);
    TL.flash_txt = NULL;
    TL.flash_on = TL.flash_n > 0;
    TL.flash_t0 = bare_time();
}

static void edit_tick(GitLog *log) {
    GitOutput o;
    bool failed = false;
    if (TL.t_squash && git_query_take(TL.t_squash, &o, &failed)) {
        TL.t_squash = 0;
        if (!failed && o.code == 0 && TL.edit == ED_SQUASH) {
            char mine[GE_MSG_MAX];
            snprintf(mine, sizeof mine, "%s", TL.ed_msg);
            while (o.len && (o.data[o.len - 1] == '\n' || o.data[o.len - 1] == '\r')) o.data[--o.len] = 0;
            snprintf(TL.ed_msg, sizeof TL.ed_msg, "%s\n\n%s", o.data, mine);
        }
        git_output_free(&o);
        bare_wake();
    }
    if (TL.t_flash && git_query_take(TL.t_flash, &o, &failed)) {
        TL.t_flash = 0;
        free(TL.flash_txt);
        TL.flash_txt = !failed && o.code == 0 && o.data ? _strdup(o.data) : NULL;
        git_output_free(&o);
    }
    flash_apply(log);
    if (TL.flash_on) {
        double end = FLASH_S + 0.05 + (TL.flash_n > 1 ? fmin(0.03, 1.2 / TL.flash_n) * TL.flash_n : 0);
        if (bare_time() - TL.flash_t0 > end) TL.flash_on = false;
        TL.drawn = 0;
        bare_wake();
    }
    if (TL.edit_after_open && log && TL.selected >= 0 && TL.selected < log->n) {
        const GlDetail *d = ui_gitdiff_detail(&failed);
        if (failed || (d && !strcmp(d->oid, log->c[TL.selected].oid))) {
            TL.edit_after_open = false;
            edit_start(log, ED_MESSAGE);
        }
    }
    if (!TL.job) return;
    bare_wake_in(0.05f);
    if (!ge_job_done(TL.job)) return;
    GeJob *j = TL.job;
    TL.job = NULL;
    if (ge_job_kind(j) == GE_JOB_CHECK) {
        TL.chk = *ge_job_check(j);
        if (TL.chk.refused) snprintf(TL.ed_err, sizeof TL.ed_err, "%s", TL.chk.reason);
        else if (TL.chk.upstream[0] || TL.chk.keep[0] || TL.chk.signed_n) TL.confirm = TL.ed_focus = true;
        else edit_run();
    } else if (ge_job_kind(j) == GE_JOB_RUN) {
        const GeResult *r = ge_job_result(j);
        if (r->ok) {
            if (TL.undo_n == GE_UNDO_KEEP) {
                memmove(&TL.undo[0], &TL.undo[1], sizeof TL.undo[0] * (GE_UNDO_KEEP - 1));
                TL.undo_n--;
            }
            TL.undo[TL.undo_n].r = *r;
            memcpy(TL.undo[TL.undo_n].old_oid, TL.ed_oid, 41);
            TL.undo_n++;
            GeKind kind = ge_job_request(j)->kind;
            edit_cancel();
            reload_after_edit(r->new_oid);
            memcpy(TL.flash_tip, r->new_tip, 41);
            memcpy(TL.flash_first, r->new_oid, 41);
            char range[100];
            wchar_t w[100];
            snprintf(range, sizeof range, "%s..%s", r->new_oid, r->new_tip);
            w_from_u8(w, 100, range, -1);
            const wchar_t *a[] = { L"rev-list", L"--ancestry-path", w };
            git_query_forget(TL.t_flash);
            TL.t_flash = git_query(TL.root, a, countof(a), (size_t)64 << 20);
            view_toast(kind == GE_MESSAGE ? "Message changed" : kind == GE_AUTHOR ? "Author changed" : "Commits squashed", true);
        } else {
            snprintf(TL.ed_err, sizeof TL.ed_err, "%s", r->err);
        }
    } else {
        const GeResult *r = ge_job_result(j);
        if (r->ok) {
            TL.undo_n--;
            reload_after_edit(TL.undo[TL.undo_n].old_oid);
            view_toast("Change undone", false);
        } else {
            view_toast(r->err[0] ? r->err : "Conqueror could not undo the change.", false);
        }
    }
    ge_job_free(j);
    bare_wake();
}

/* The confirm sheet: the commit is pushed, other refs keep it, or signatures go. "Cancel" has the focus. */
static void confirm_sheet(BareRect panel) {
    if (!TL.confirm) return;
    char title[96], up[400], keep[600], sig[96];
    snprintf(title, sizeof title, TL.chk.count == 1 ? "Change 1 commit?" : "Change %d commits?", TL.chk.count);
    up[0] = keep[0] = sig[0] = 0;
    if (TL.chk.upstream[0])
        snprintf(up, sizeof up, "This commit is on %s. Other people can have it. After this change, a push needs force.",
                 TL.chk.upstream);
    if (TL.chk.keep[0]) {
        bool many = strstr(TL.chk.keep, " and ") || strchr(TL.chk.keep, ',');
        snprintf(keep, sizeof keep, "%s %s the old commit.", TL.chk.keep, many ? "keep" : "keeps");
    }
    if (TL.chk.signed_n == 1) snprintf(sig, sizeof sig, "1 commit loses its signature.");
    else if (TL.chk.signed_n > 1) snprintf(sig, sizeof sig, "%d commits lose their signature.", TL.chk.signed_n);
    bare_box(.id = BARE_ID("tl_cf_scrim"), .position = BARE_ABSOLUTE, .x = panel.x, .y = panel.y, .width = panel.w,
             .height = panel.h, .radius = L.liquid ? 14.0f : 8.0f, .color = BARE_RGBA(0, 0, 0, 90));
    float w = 440;
    if (TL.ed_focus) { bare_focus(BARE_ID("tl_cf_cancel")); TL.ed_focus = false; }
    bare_column(.id = BARE_ID("tl_confirm"), .position = BARE_ABSOLUTE, .x = panel.x + (panel.w - w) * 0.5f,
                .y = panel.y + panel.h * 0.32f, .width = w, .pad = { 20, 22, 18, 22 }, .gap = 10,
                .radius = L.liquid ? 22.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.hairline,
                .shadow = L.float_shadow, .a11y = { .role = BARE_ROLE_DIALOG, .label = title }) {
        bare_row(.gap = 10, .align = BARE_CENTER) {
            ui_icon(IC_WARN, 18, L.warn);
            bare_text(title, .font = app.font_semibold, .size = 16, .color = L.text);
        }
        if (up[0]) bare_text(up, .font = app.font, .size = 13, .color = L.text, .line_height = 1.4f);
        if (keep[0]) bare_text(keep, .font = app.font, .size = 13, .color = L.text, .line_height = 1.4f);
        if (sig[0]) bare_text(sig, .font = app.font, .size = 13, .color = L.text, .line_height = 1.4f);
        bare_text("The work tree and the staged files do not change. Undo moves the branch back.", .font = app.font,
                  .size = 12, .color = L.muted, .line_height = 1.4f);
        bare_box(.height = 4);
        bare_row(.width = BARE_GROW, .gap = 8) {
            bare_box(.width = BARE_GROW);
            if (ui_button(BARE_ID("tl_cf_cancel"), 0, "Cancel", true, true).clicked) TL.confirm = false;
            if (ui_button(BARE_ID("tl_cf_ok"), 0, "Change", true, false).clicked) edit_run();
        }
    }
}

/* The toast of the large view, at the bottom of the panel. */
static void view_toast_draw(BareRect panel) {
    double life = TL.vt_undo ? 8.0 : 3.0, age = bare_time() - TL.vt_at;
    if (!TL.vt[0] || age > life + 0.3) return;
    bool shown = age < life;
    bare_row(.position = BARE_ABSOLUTE, .x = panel.x, .y = panel.y + panel.h - 64, .width = panel.w,
             .justify = BARE_CENTER, .passthrough = true) {
        bare_row(.id = BARE_ID("tl_vtoast"), .pad = { 8, 10, 8, 16 }, .gap = 12, .align = BARE_CENTER,
                 .radius = L.liquid ? 18.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                 .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.hairline,
                 .shadow = L.float_shadow, .opacity = shown ? 1.0f : BARE_ZERO,
                 .offset = { 0, shown ? 0.0f : 10.0f }, .passthrough = !shown, .animate = L.ui,
                 .a11y = { .label = TL.vt }) {
            ui_icon(IC_CHECK, 14, L.accent);
            bare_text(TL.vt, .font = app.font, .size = 13, .color = L.text, .nowrap = true);
            if (TL.vt_undo && TL.undo_n && ui_button(BARE_ID("tl_vt_undo"), 0, "Undo", shown && !TL.job, false).clicked)
                edit_undo();
        }
    }
}

static void date_text(int64_t t, char *out, size_t cap) {
    time_t tt = (time_t)t;
    struct tm lt;
#ifdef _MSC_VER
    if (localtime_s(&lt, &tt)) { snprintf(out, cap, "?"); return; }
#else
    if (!localtime_r(&tt, &lt)) { snprintf(out, cap, "?"); return; }
#endif
    strftime(out, cap, "%d %b %Y, %H:%M", &lt);
}

static void small_chip(const char *text, BareColor fg, BareColor bg) {
    bare_row(.height = 20, .pad = { 0, 8, 0, 8 }, .radius = 10, .color = bg, .align = BARE_CENTER) {
        bare_text(text, .font = app.font, .size = 11, .color = fg, .nowrap = true);
    }
}

/* A small button of the commit column. */
static bool pill_button(BareId id, uint32_t icon, const char *label, bool enabled, const char *help) {
    bool clicked = false;
    bare_row(.id = id, .height = 26, .pad = { 0, 10, 0, 8 }, .gap = 6, .align = BARE_CENTER, .radius = 13,
             .color = L.dark ? BARE_RGBA(255, 255, 255, 14) : BARE_RGBA(0, 0, 0, 9), .border = 1,
             .border_color = L.hairline, .hover = { .color = enabled ? L.hover : BARE_CLEAR }, .animate = L.fast,
             .opacity = enabled ? 1.0f : 0.45f, .cursor = enabled ? BARE_CURSOR_HAND : BARE_CURSOR_DEFAULT,
             .focusable = enabled, .a11y = { .role = BARE_ROLE_BUTTON, .label = label, .help = help }) {
        clicked = enabled && bare_this().clicked;
        if (icon) ui_icon(icon, 12, L.muted);
        bare_text(label, .font = app.font, .size = 12, .color = L.text, .nowrap = true);
    }
    return clicked;
}

static void edit_form(void) {
    bool busy = TL.job != NULL || TL.t_squash != 0;
    if (TL.ed_focus && !TL.confirm) {   /* before the field is built this frame, or the request is dropped */
        bare_focus(TL.edit == ED_AUTHOR ? BARE_ID("tl_ed_name") : BARE_ID("tl_ed_msg"));
        TL.ed_focus = false;
    }
    if (TL.edit == ED_AUTHOR) {
        bare_text("Name", .font = app.font, .size = 12, .color = L.muted);
        bare_input(TL.ed_name, sizeof TL.ed_name, .id = BARE_ID("tl_ed_name"), .width = 284, .placeholder = "Name",
                   .label = "Author name", .read_only = busy);
        bare_text("E-mail", .font = app.font, .size = 12, .color = L.muted);
        bare_input(TL.ed_email, sizeof TL.ed_email, .id = BARE_ID("tl_ed_email"), .width = 284,
                   .placeholder = "E-mail", .label = "Author e-mail", .read_only = busy);
        bare_text("The date of the commit stays.", .font = app.font, .size = 12, .color = L.muted);
    } else {
        const char *hint = "Put the subject on the first line. Leave one empty line before the details.";
        if (TL.edit == ED_SQUASH)
            bare_text("This commit and the commit before it become one commit.", .font = app.font, .size = 12,
                      .color = L.muted, .line_height = 1.4f);
        bare_input(TL.ed_msg, sizeof TL.ed_msg, .id = BARE_ID("tl_ed_msg"), .width = 284, .multiline = true,
                   .lines = 6, .label = "Commit message", .help = hint, .read_only = busy,
                   .placeholder = TL.t_squash ? "Reading the messages\xE2\x80\xA6" : "Message");
        bare_text(hint, .font = app.font, .size = 12, .color = L.muted, .line_height = 1.4f);
    }
    if (TL.ed_err[0]) bare_text(TL.ed_err, .font = app.font, .size = 12, .color = L.danger, .line_height = 1.4f);
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
        if (TL.job) bare_text("Saving\xE2\x80\xA6", .font = app.font, .size = 12, .color = L.muted, .nowrap = true);
        bare_box(.width = BARE_GROW);
        if (ui_button(BARE_ID("tl_ed_cancel"), 0, "Cancel", !TL.job, false).clicked) edit_cancel();
        if (ui_button(BARE_ID("tl_ed_save"), 0, "Save", !busy, true).clicked) edit_save();
    }
}

static void commit_column(GitLog *log) {
    int i = TL.selected;
    BareColor fill = L.dark ? BARE_RGBA(255, 255, 255, 18) : BARE_RGBA(0, 0, 0, 12);
    bare_column(.id = BARE_ID("tl_commit"), .width = 320, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                .pad = { 16, 18, 14, 18 }, .gap = 10) {
        if (i == TL_NOW) {
            char s[96];
            snprintf(s, sizeof s, "%d modified, %d new", TL.mod_n, TL.new_n);
            bare_row(.gap = 10, .align = BARE_CENTER) {
                bare_box(.width = 12, .height = 12, .radius = 6, .color = TL.mod_n + TL.new_n ? L.accent : L.muted);
                bare_text("Not committed", .font = app.font_semibold, .size = 16, .color = L.text, .nowrap = true);
            }
            bare_text(s, .font = app.font, .size = 13, .color = L.text);
            bare_text("The changes in the work tree, against HEAD.", .font = app.font, .size = 12, .color = L.muted);
        } else if (log && i >= 0 && i < log->n) {
            const GitCommit *c = &log->c[i];
            const GitAuthor *au = &log->authors[c->author];
            bool failed = false;
            const GlDetail *d = ui_gitdiff_detail(&failed);
            if (d && strcmp(d->oid, c->oid)) d = NULL;
            bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                avatar(log, i, 40);
                bare_column(.width = BARE_GROW, .gap = 2) {
                    bare_text(pool(log, au->name), .font = app.font_semibold, .size = 14, .color = L.text,
                              .nowrap = true, .ellipsis = true);
                    bare_text(pool(log, au->email), .font = app.font, .size = 12, .color = L.muted, .nowrap = true,
                              .ellipsis = true);
                }
            }
            char date[64], age[48], line[160];
            date_text(c->at, date, sizeof date);
            gl_age(age, (int)sizeof age, (int64_t)TL.now, c->at);
            snprintf(line, sizeof line, "%s  \xC2\xB7  %s", date, age);
            bare_text(line, .font = app.font, .size = 12, .color = L.muted, .nowrap = true);
            if (d && (strcmp(d->committer, d->author) || strcmp(d->cemail, d->email))) {
                char cage[48], cl[300];
                gl_age(cage, (int)sizeof cage, (int64_t)TL.now, d->ct);
                snprintf(cl, sizeof cl, "Committed by %s, %s", d->committer, cage);
                bare_text(cl, .font = app.font, .size = 12, .color = L.muted);
            }
            bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER) {
                bare_row(.width = BARE_GROW) {
                    bare_text(c->oid, .font = BARE_MONO, .size = 10.5f, .color = L.muted, .nowrap = true, .ellipsis = true);
                }
                if (ui_icon_button(BARE_ID("tl_copy_hash"), IC_COPY, true, "Copy hash").clicked) {
                    bare_set_clipboard(c->oid);
                    app_toast("Hash copied");
                }
            }
            bare_row(.gap = 6, .align = BARE_CENTER) {
                if (c->flags & GL_HEAD) {
                    const GitStatus *st = git_folder(TL.root, NULL, 0);
                    small_chip(st && st->branch[0] ? st->branch : "HEAD", L.text, fill);
                }
                if ((c->flags & GL_TAG) && c->refs) {
                    char tag[40];
                    snprintf(tag, sizeof tag, "%s", pool(log, c->refs));
                    char *comma = strchr(tag, ',');
                    if (comma) *comma = 0;
                    small_chip(tag, L.text, fill);
                }
                if (c->flags & GL_MERGE) small_chip("Merge", L.text, fill);
                if (c->flags & GL_UNPUSHED) small_chip("Not pushed", L.accent, with_alpha(L.accent, 0.16f));
            }
            bool editing = TL.edit != ED_NONE && !strcmp(TL.ed_oid, c->oid);
            if (!editing) {
                bare_row(.gap = 6, .align = BARE_CENTER) {
                    if (pill_button(BARE_ID("tl_ed_b_msg"), IC_RENAME, "Edit message", d != NULL && !TL.job,
                                    "Changes the message of this commit. F2"))
                        edit_start(log, ED_MESSAGE);
                    if (pill_button(BARE_ID("tl_ed_b_author"), 0, "Edit author", d != NULL && !TL.job,
                                    "Changes the author name and e-mail of this commit"))
                        edit_start(log, ED_AUTHOR);
                    if (pill_button(BARE_ID("tl_ed_b_squash"), 0, "Squash", d != NULL && c->parents == 1 && !TL.job,
                                    c->parents == 1 ? "Squash into previous: joins this commit and the commit before it"
                                                    : "Only a commit with one parent can be squashed"))
                        edit_start(log, ED_SQUASH);
                }
            }
            bare_box(.height = 2);
            if (editing) {
                edit_form();
            } else {
                char subject[512];
                const char *body = "";
                if (d) gl_message_split(d->message, subject, (int)sizeof subject, &body);
                else snprintf(subject, sizeof subject, "%s", pool(log, c->subject));
                bare_column(.id = BARE_ID("tl_msg"), .width = BARE_GROW, .gap = 10) {
                    if (bare_this().double_clicked && d && !TL.job) edit_start(log, ED_MESSAGE);
                    bare_text(subject, .font = app.font_semibold, .size = 16, .color = L.text);
                    if (body[0]) bare_text(body, .font = app.font, .size = 13, .color = L.text, .line_height = 1.45f);
                }
                if (failed) bare_text("Git could not read the message.", .font = app.font, .size = 12, .color = L.muted);
            }
        }
        bare_box(.height = BARE_GROW);
        if (log && !TL.edit) {   /* an edit needs the room */
            int older = i == -1 ? -1 : step_sel(log, i, -1), newer = i == -1 ? -1 : step_sel(log, i, 1);
            bare_row(.width = BARE_GROW, .gap = 8) {
                if (ui_button(BARE_ID("tl_sel_older"), IC_BACK, "Older", older != i && i != -1, false).clicked)
                    big_select(log, older);
                bare_box(.width = BARE_GROW);
                if (ui_button(BARE_ID("tl_sel_newer"), IC_FORWARD, "Newer", newer != i && i != -1, false).clicked)
                    big_select(log, newer);
            }
        }
    }
}

/* The five authors with the most commits near the view; a click dims the marks of all other authors. */
static void author_chips(GitLog *log) {
    if (!log || !log->author_n) return;
    if (log->author_n > TL.auth_cap) {
        int *v = realloc(TL.auth_count, sizeof *v * (size_t)log->author_n);
        if (!v) return;
        TL.auth_count = v, TL.auth_cap = log->author_n;
    }
    memset(TL.auth_count, 0, sizeof *TL.auth_count * (size_t)log->author_n);
    int seen = 0;
    for (int i = TL.lo; i < TL.hi; i++)
        if (in_scope(i) && TL.auth_count[log->c[i].author]++ == 0) seen++;
    int top[5], n = 0;
    for (int k = 0; k < 5; k++) {
        int best = -1;
        for (int a = 0; a < log->author_n; a++) {
            bool used = false;
            for (int j = 0; j < n; j++) used |= top[j] == a;
            if (!used && TL.auth_count[a] > 0 && (best < 0 || TL.auth_count[a] > TL.auth_count[best])) best = a;
        }
        if (best < 0) break;
        top[n++] = best;
    }
    for (int k = 0; k < n; k++) {
        int a = top[k];
        const GitAuthor *au = &log->authors[a];
        char first[48];
        snprintf(first, sizeof first, "%s", pool(log, au->name));
        char *sp = strchr(first, ' ');
        if (sp) *sp = 0;
        bool on = TL.author_filter == a;
        uint8_t rgb[3];
        gl_palette(au->hue, L.dark, rgb);
        BareColor col = au->me ? L.accent : BARE_RGB(rgb[0], rgb[1], rgb[2]);
        char label[160];
        snprintf(label, sizeof label, "Show only %s", pool(log, au->name));
        bare_row(.id = BARE_IDI("tl_auth", a), .height = 26, .pad = { 0, 10, 0, 8 }, .gap = 6, .align = BARE_CENTER,
                 .radius = 13, .color = on ? with_alpha(col, 0.22f) : (L.dark ? BARE_RGBA(255, 255, 255, 14) : BARE_RGBA(0, 0, 0, 9)),
                 .border = 1, .border_color = on ? with_alpha(col, 0.7f) : L.hairline, .hover = { .color = L.hover },
                 .animate = L.fast, .cursor = BARE_CURSOR_HAND, .focusable = true,
                 .a11y = { .role = BARE_ROLE_BUTTON, .label = label, .checked = on }) {
            if (bare_this().clicked) { TL.author_filter = on ? -1 : a; TL.drawn = 0; bare_wake(); }
            bare_box(.width = 8, .height = 8, .radius = 4, .color = col, .passthrough = true);
            bare_text(first, .font = app.font, .size = 12, .color = L.text, .nowrap = true);
        }
    }
    if (seen > n) {
        char more[16];
        snprintf(more, sizeof more, "+%d", seen - n);
        bare_text(more, .font = app.font, .size = 12, .color = L.muted, .nowrap = true);
    }
}

static void scope_switch(void) {
    BareColor track = L.dark ? BARE_RGBA(255, 255, 255, 14) : BARE_RGBA(0, 0, 0, 9);
    BareColor knob = L.dark ? BARE_RGBA(255, 255, 255, 34) : BARE_RGB(255, 255, 255);
    static const char *const names[2] = { "Repository", "This folder" };
    bare_row(.height = 28, .pad = { 2, 2, 2, 2 }, .gap = 2, .radius = 14, .color = track, .align = BARE_CENTER) {
        for (int k = 0; k < 2; k++) {
            bool on = (k == 1) == TL.scope_folder;
            bare_row(.id = BARE_IDI("tl_scope", k), .height = 24, .pad = { 0, 12, 0, 12 }, .radius = 12,
                     .align = BARE_CENTER, .color = on ? knob : BARE_CLEAR, .hover = { .color = on ? knob : L.hover },
                     .shadow = on && !L.dark ? (BareShadow){ 0, 1, 3, 0, BARE_RGBA(0, 0, 0, 40) } : (BareShadow){ 0 },
                     .animate = L.fast, .cursor = BARE_CURSOR_HAND, .focusable = true,
                     .a11y = { .role = BARE_ROLE_BUTTON, .label = names[k], .checked = on }) {
                if (bare_this().clicked) set_scope(k == 1);
                bare_text(names[k], .font = on ? app.font_semibold : app.font, .size = 12, .color = L.text,
                          .nowrap = true);
            }
        }
    }
}

static void top_band(GitLog *log) {
    bare_row(.width = BARE_GROW, .height = 54, .pad = { 0, 12, 0, 20 }, .gap = 10, .align = BARE_CENTER) {
        bare_text("Timeline", .font = app.font_semibold, .size = 17, .color = L.text, .nowrap = true);
        char name[256];
        u8_from_w(name, (int)sizeof name, path_leaf(TL.root), -1);
        bare_text(name, .font = app.font, .size = 13, .color = L.muted, .nowrap = true);
        const GitStatus *st = git_folder(TL.root, NULL, 0);
        if (st && st->branch[0]) {
            char br[160];
            if (st->ahead || st->behind)
                snprintf(br, sizeof br, "%s  \xE2\x86\x91%d \xE2\x86\x93%d", st->branch, st->ahead, st->behind);
            else
                snprintf(br, sizeof br, "%s", st->branch);
            bare_row(.height = 24, .pad = { 0, 10, 0, 8 }, .gap = 6, .radius = 12, .align = BARE_CENTER,
                     .color = with_alpha(L.accent, 0.14f)) {
                bare_box(.width = 7, .height = 7, .radius = 3.5f, .color = L.accent);
                bare_text(br, .font = app.font_semibold, .size = 12, .color = L.text, .nowrap = true);
            }
        }
        bare_box(.width = 4);
        scope_switch();
        bare_box(.width = BARE_GROW);
        author_chips(log);
        bare_box(.width = 4);
        if (ui_icon_button(BARE_ID("tl_collapse"), IC_RESTORE, true, "Close the large view").clicked) big_close(false);
    }
}

static void open_file(Tab *t, const char *rel) {
    wchar_t w[2048], folder[2048];
    int n = (int)wcslen(TL.root);
    if (n + 2 >= 2048) return;
    wcscpy(w, TL.root);
    if (n && w[n - 1] != L'\\') w[n++] = L'\\';
    w_from_u8(w + n, 2048 - n, rel, -1);
    for (wchar_t *c = w; *c; c++) if (*c == L'/') *c = L'\\';
    if (plat_attrs(w) == PLAT_ATTR_INVALID) { app_toast("This file is not on the disk now."); return; }
    if (!t || !path_parent(w, folder, 2048)) return;
    char name[NAME_MAX_U8];
    u8_from_w(name, NAME_MAX_U8, path_leaf(w), -1);
    big_close(true);
    tab_go(t, LOC_DIR, folder, name);
}

static void big_content(Tab *t, GitLog *log) {
    bare_column(.width = BARE_GROW, .height = BARE_GROW) {
        top_band(log);
        bare_row(.width = BARE_GROW, .height = 172, .pad = { 0, 12, 0, 10 }, .gap = 2, .align = BARE_CENTER) {
            TL.in_big = true;
            strip_items(t, log, true);
        }
        bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
        bare_row(.width = BARE_GROW, .height = BARE_GROW) {
            commit_column(log);
            bare_box(.width = 1, .height = BARE_GROW, .color = L.hairline);
            bare_column(.width = 260, .height = BARE_GROW) {
                const char *path = ui_gitdiff_files();
                if (path) open_file(t, path);
            }
            bare_box(.width = 1, .height = BARE_GROW, .color = L.hairline);
            ui_gitdiff_pane();
        }
    }
}

static void big_keys(GitLog *log) {
    if (TL.menu || !TL.big) return;
    bool ctrl = bare_key_down(BARE_KEY_CTRL);
    if (TL.confirm) {   /* Esc closes the sheet first, then the edit, then the view */
        if (bare_key_pressed(BARE_KEY_ESCAPE)) TL.confirm = false;
        return;
    }
    if (TL.edit) {
        if (bare_key_pressed(BARE_KEY_ESCAPE) && !TL.job) edit_cancel();
        else if (ctrl && bare_key_pressed(BARE_KEY_ENTER)) edit_save();
        return;
    }
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { big_close(false); return; }
    if (ctrl && bare_key_pressed(BARE_KEY_Z)) { edit_undo(); return; }
    if (bare_key_pressed(BARE_KEY_F2) && log && TL.selected >= 0) { edit_start(log, ED_MESSAGE); return; }
    if (bare_focused() == BARE_ID("gd_diff") || !log) return;
    if (bare_key_pressed(BARE_KEY_LEFT) && TL.selected != -1) big_select(log, step_sel(log, TL.selected, -1));
    else if (bare_key_pressed(BARE_KEY_RIGHT) && TL.selected != -1) big_select(log, step_sel(log, TL.selected, 1));
    else ui_gitdiff_keys();
}

static void big_view(GitLog *log) {
    float target = TL.big ? 1.0f : 0.0f, dt = fminf(bare_dt(), 0.05f);
    if (app_reduced_motion()) TL.bigp = target;
    else if (TL.bigp < target) TL.bigp = fminf(1, TL.bigp + dt / 0.26f);
    else if (TL.bigp > target) TL.bigp = fmaxf(0, TL.bigp - dt / 0.26f);
    if (TL.bigp != target) bare_wake();
    if (TL.bigp <= 0) { TL.in_big = false; return; }
    float p = TL.bigp, e = 1 - (1 - p) * (1 - p) * (1 - p);
    float W = (float)app.win.x, H = (float)app.win.y;
    float pw = fminf(W - 32, fmaxf(880, W * 0.8f)), ph = fminf(H - 32, fmaxf(560, H * 0.8f));
    BareRect to = { (W - pw) * 0.5f, (H - ph) * 0.5f, pw, ph };
    BareRect from = TL.strip_rect.w > 8 ? TL.strip_rect : (BareRect){ to.x + to.w * 0.25f, to.y, to.w * 0.5f, STRIP_H };
    BareRect r = { from.x + (to.x - from.x) * e, from.y + (to.y - from.y) * e, from.w + (to.w - from.w) * e,
                   from.h + (to.h - from.h) * e };
    float r0 = L.liquid ? STRIP_H * 0.5f : 0, r1 = L.liquid ? 14.0f : 8.0f;
    bool full = TL.big && p >= 1;
    if (bare_box(.id = BARE_ID("tl_scrim"), .position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = W, .height = H,
                 .color = BARE_RGBA(0, 0, 0, (uint8_t)(115 * e))).clicked && full)
        big_close(false);
    Tab *t = active_tab();
    bare_column(.id = BARE_ID("tl_big"), .position = BARE_ABSOLUTE, .x = r.x, .y = r.y, .width = r.w, .height = r.h,
                .radius = r0 + (r1 - r0) * e, .clip = true, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                .color = L.liquid ? BARE_CLEAR : L.panel, .border = 1, .border_color = L.hairline,
                .shadow = L.float_shadow, .a11y = { .role = BARE_ROLE_DIALOG, .label = "Git timeline" }) {
        /* The content has its final size and place from the start; the panel that grows shows more of it. */
        if (TL.big) {
            float fade = clampf((e - 0.35f) / 0.65f, 0, 1);
            bare_column(.width = to.w, .height = to.h, .offset = { to.x - r.x, to.y - r.y },
                        .opacity = fade > 0.001f ? fade : BARE_ZERO) {
                big_content(t, log);
            }
        }
    }
    if (!full) return;
    ui_gitdiff_tick();
    canvas(log);
    peek_card(log);
    view_toast_draw(to);
    confirm_sheet(to);
    big_keys(log);
    menu(log);
}

/* ---- the keys, the command and the large view --------------------------------------------------------------- */

bool ui_timeline_keys(void) {
    if (TL.big) return false;   /* the large view takes its keys in big_view */
    if (TL.shown_frame != TL.frame || bare_focused() != BARE_ID("tl_axis")) { TL.kactive = false; return false; }
    GitLog *log = cur_log();
    bool left = bare_key_pressed(BARE_KEY_LEFT), right = bare_key_pressed(BARE_KEY_RIGHT);
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { TL.kactive = false; bare_focus(0); return true; }
    if (!log || !log->n) return left || right;
    if (bare_key_pressed(BARE_KEY_ENTER)) {
        if (TL.kactive && TL.kfocus != -1) ui_timeline_open(TL.kfocus == TL_NOW ? -1 : TL.kfocus);
        return true;
    }
    if (!left && !right) return false;
    int n = log->n, f = TL.kfocus;
    if (!TL.kactive || f == -1 || f >= n) f = TL.hi > TL.lo ? TL.hi - 1 : n - 1;
    else if (left) f = f == TL_NOW ? n - 1 : f > 0 ? f - 1 : 0;
    else f = f == TL_NOW ? TL_NOW : f + 1 >= n ? TL_NOW : f + 1;
    TL.kfocus = f;
    TL.kactive = true;
    /* keep the mark 30 px inside the view */
    TlView v = tl_axis_target(&TL.ax);
    double t = f == TL_NOW ? TL.now : (double)log->c[f].at, span = v.t1 - v.t0;
    double edge = 30.0 * span / TL.width;
    if (t < v.t0 + edge) tl_axis_set(&TL.ax, (TlView){ t - edge, t - edge + span }, app_reduced_motion() ? 0 : 0.15f);
    else if (t > v.t1 - edge) tl_axis_set(&TL.ax, (TlView){ t + edge - span, t + edge }, app_reduced_motion() ? 0 : 0.15f);
    bare_wake();
    return true;
}

void ui_timeline_open(int commit) {
    GitLog *log = cur_log();
    if (!log || TL.shown_frame != TL.frame) return;
    if (!TL.big) {
        TL.big = true;
        TL.menu = MENU_NONE_;
        TL.peek_on = false;
        TL.kactive = false;
        if (app_reduced_motion()) TL.bigp = 1;
        bare_focus(0);
    }
    big_select(log, commit < 0 ? TL_NOW : commit);
}

bool ui_timeline_run(int id, Tab *t, const char *const *argv, int argc) {
    (void)id;
    const char *w = argc > 0 && argv[0] ? argv[0] : "";
    bool in_repo = ui_timeline_in_repo(t);
    if (!strcmp(w, "open")) {
        if (!git_available()) { app_toast("Git is not installed. Conqueror needs git.exe on the search path."); return false; }
        if (!in_repo) { app_toast("This folder is not in a Git repository."); return false; }
        if (!ui_timeline_on()) ui_timeline_set_on(true);
        GitLog *log = cur_log();
        ui_timeline_open(log && log->head >= 0 ? log->head : log && log->n ? log->n - 1 : -1);
        return true;
    }
    bool on = !strcmp(w, "show") ? true : !strcmp(w, "hide") ? false : !ui_timeline_on();
    ui_timeline_set_on(on);
    if (on && !git_available()) app_toast("Git is not installed. Conqueror needs git.exe on the search path.");
    else if (on && !in_repo) app_toast("This folder is not in a Git repository.");
    return true;
}
