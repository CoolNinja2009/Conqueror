/* gitlog.h: the commit log of a repository and the model of the Git timeline strip (see
 * docs/plans/m14-git-timeline-strip.md, section 4.2).
 *
 * This file is pure: no Bare, no Windows headers. It has the parsers for the output of git, the author colours,
 * the time scale and the date labels, the lens (the Dock effect), the hit test and the motion of the axis.
 * tests/test_gitlog.c checks all of it without a window. The behaviour comes from the Axis class of
 * docs/superpowers/specs/2026-12-19-git-timeline-mockup.html. When the mockup and the design differ, the design
 * is correct. */
#ifndef CONQUEROR_GITLOG_H
#define CONQUEROR_GITLOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One level of ls-tree -z. Names stay in the owned buffer. */
typedef struct GlTreeEntry {
    char oid[41];
    char *name;
    bool folder, link, submodule, executable;
} GlTreeEntry;

typedef struct GlTree {
    char *data;
    GlTreeEntry *entries;
    int n;
} GlTree;

bool gl_tree_parse(const char *data, size_t len, GlTree *out);
bool gl_tree_parse_paths(const char *data, size_t len, bool recursive, GlTree *out);
void gl_tree_free(GlTree *tree);

/* Align runs of removed and added lines after a unified diff hunk header. */
typedef struct GlPair { int left, right; } GlPair;
int gl_diff_pairs(const char *kinds, int lines, GlPair *pairs);

/* ---- The log ---- */

enum { GL_MERGE = 1, GL_HEAD = 2, GL_TAG = 4, GL_UNPUSHED = 8, GL_SIZED = 16 };

typedef struct GitCommit {
    char oid[41];
    int64_t at, ct;            /* author time and committer time: unix seconds */
    int32_t author;            /* index in GitLog.authors */
    uint32_t subject, refs;    /* offsets in GitLog.pool (0-terminated). refs: the tag names, ", " between them */
    int32_t files, ins, del;   /* from pass 2 (GL_SIZED) */
    uint32_t parent_ids, decorations; /* offsets in the string pool */
    int row;                    /* position in the topological log */
    uint8_t parents, flags;
} GitCommit;

typedef struct GitAuthor {
    uint32_t name, email;      /* offsets in GitLog.pool */
    uint8_t hue;               /* gl_hue of the e-mail */
    bool me;                   /* the e-mail is the owner e-mail of the repository */
    char initials[8];          /* one or two characters, UTF-8 */
    int commits;
} GitAuthor;

enum { GL_LANES = 16 };
typedef struct GlGraphRow {
    int commit;
    uint32_t above, below, links;  /* occupied lanes and the destinations of this commit */
    int lane;
    bool boundary;                 /* a parent outside the loaded graph */
} GlGraphRow;

typedef struct GitLog {
    GlGraphRow *graph;
    int lanes;
    GitCommit *c;
    int n;                     /* sorted by author time, oldest first. A tie keeps the order of git log (older first) */
    GitAuthor *authors;
    int author_n;
    char *pool;                /* pool[0] is 0: offset 0 is the empty string */
    size_t pool_len;
    int head;                  /* index of HEAD, -1 when none */
    int newest_pushed;         /* index of the newest mark without GL_UNPUSHED, -1 when none */
    int page;
    bool more;
    uint64_t gen;              /* set by git.c: which read made it */
    int *hidx;                 /* the indexes of c[], sorted by oid (for gl_find) */
} GitLog;

/* The size of one commit (pass 2). */
typedef struct GlSize { char oid[41]; int files, ins, del; } GlSize;

/* Pass 1: the output of
 *   git log -z --format=%H%x1f%P%x1f%an%x1f%ae%x1f%at%x1f%ct%x1f%D%x1f%s
 * A record ends with a 0 byte. The fields are separated by 0x1F. The subject is the last field, so a 0x1F in a
 * subject stays in the subject. A record with a bad hash or a bad time is skipped. me_email can be NULL. Gives
 * NULL only when memory runs out. A log with no commit has n == 0. */
GitLog *gl_parse_log(const char *out, size_t len, const char *me_email);
void gl_free(GitLog *log);

/* The output of "git rev-list HEAD ^@{upstream}": one hash on each line. Sets GL_UNPUSHED and newest_pushed.
 * Gives the number of commits that it marked. */
int gl_mark_unpushed(GitLog *log, const char *out, size_t len);

/* Pass 2: the output of "git log --no-walk --shortstat --format=%x1e%H". Each record starts with 0x1E and the
 * hash, then an optional line like " 4 files changed, 120 insertions(+), 18 deletions(-)". A part can be missing.
 * A merge has no line (all 0). Gives the number of records written to sizes (at most cap). */
int gl_parse_shortstat(const char *out, size_t len, GlSize *sizes, int cap);

/* The index of the commit with this 40 character hash, or -1. */
int gl_find(const GitLog *log, const char *oid);

/* The height of a mark: hmin + (hmax - hmin) * min(1, log2(1 + lines) / 12). */
float gl_mark_h(int lines, float hmin, float hmax);

/* ---- Author colours ---- */

#define GL_HUES 12
/* FNV-1a (32 bit) of the e-mail in ASCII lower case, modulo 12. */
int gl_hue(const char *email);
/* The colour of a hue for a dark or a light theme. */
void gl_palette(int hue, bool dark, uint8_t rgb[3]);
/* The contrast ratio of two colours (WCAG): 1 to 21. */
double gl_contrast(const uint8_t a[3], const uint8_t b[3]);

/* ---- Words ---- */

/* "1 minute ago", "5 minutes ago", "3 hours ago", "2 days ago", "3 weeks ago", "5 months ago", "2 years ago". */
int gl_age(char *out, int cap, int64_t now, int64_t t);
/* The span of a view: "3 hours", "12 days", "3 weeks", "5 months". */
int gl_span_words(char *out, int cap, double seconds);

/* ---- The time scale ---- */

#define TL_MINSPAN 3600.0      /* the smallest view: one hour */

typedef struct TlView { double t0, t1; } TlView;   /* unix seconds */

/* Keeps the span between minspan and tmax - tmin, and the view inside [tmin, tmax]. */
TlView tl_clamp(TlView v, double tmin, double tmax, double minspan);
/* The x of a time, and the time of an x. x0 is the x of t0, width is the width of the view in pixels. */
double tl_x(TlView v, double t, float x0, float width);
double tl_t(TlView v, float x, float x0, float width);

typedef struct TlTick { double t; char text[16]; bool major; } TlTick;
/* The date labels of a view. px_per_s is the pixels for one second. The first step whose length gives min_px or
 * more wins (1, 3, 6, 12 hours; 1, 2 days; 1, 2 weeks; 1, 3 months; 1 year). The calendar is in UTC after a shift
 * by utc_offset_s. Weeks start on Monday. Gives at most cap ticks, all inside [t0, t1], in order. The caller drops
 * a tick that is nearer than min_px to the tick before it. */
int tl_ticks(TlView v, float px_per_s, float min_px, int utc_offset_s, TlTick *out, int cap);

/* ---- The lens ---- */

/* The x of a mark in the lens, and its weight g (1 at the cursor, 0 outside the radius). Keeps the order of the
 * marks, and gives the same x outside R (no jump). For k <= 0.001 it gives bx and g = 0. */
float tl_lens(float bx, float cx, float k, float R, float *g);

#define TL_NOW (-2)            /* tl_hit gives this for the Now dot */
/* The mark that is nearest to cx in lens positions (x[lo..hi)), within max_d. live can be NULL (all marks live).
 * The Now dot (at now_x, when now_live) wins when it is within 10 px, and nearer than the mark or the mark is out
 * of max_d. Gives the index, TL_NOW, or -1. d gets the distance. */
int tl_hit(const float *x, const uint8_t *live, int lo, int hi, float cx, float max_d, float now_x, bool now_live,
           float *d);
/* The marks within px of the base x of the focus mark (live can be NULL). Gives the total number (the focus mark
 * is one of them) and writes at most cap indexes in order. */
int tl_group(const float *bx, const uint8_t *live, int lo, int hi, int focus, float px, int *out, int cap);
/* The marks with t0 <= at <= t1 are c[*lo .. *hi). */
void tl_range(const GitLog *log, double t0, double t1, int *lo, int *hi);

/* ---- The motion of the axis ---- */

typedef struct TlTween {
    int kind;                  /* 0 none, 1 linear, 2 anchored (the span on a log scale) */
    TlView from, to;
    double tc, f0, f1, s0, s1;
    double start, dur;         /* start < 0: it starts at the next step */
} TlTween;

typedef struct TlAxis {
    TlView view;
    TlTween tw;
    double vel;                /* pixels for each millisecond, after a drag */
    float kp, k;               /* the progress of the lens, and its strength (ease out of kp) */
    bool on;                   /* the cursor, or the keyboard focus, is on the axis */
    bool dragging;
    double tmin, tmax;         /* the limits (set by tl_axis_step, or tl_axis_bounds) */
    float px;                  /* the width of the view in pixels (the caller sets it) */
} TlAxis;

void tl_axis_bounds(TlAxis *a, double tmin, double tmax, float px);
/* The view that the axis goes to: the end of the tween, or the view. */
TlView tl_axis_target(const TlAxis *a);
/* Go to a view in secs seconds (linear). With secs <= 0 the view changes at once. */
void tl_axis_set(TlAxis *a, TlView to, float secs);
/* Zoom by factor (more than 1 zooms in) with the time at frac (0 to 1 over the view) kept under the cursor. */
void tl_axis_zoom_at(TlAxis *a, float frac, double factor, float secs);
/* Move the view by dx pixels (positive dx shows earlier times). width is the width of the view in pixels. */
void tl_axis_pan_px(TlAxis *a, float dx, float width);
/* A drag step: pan by dx and set the velocity from dt_ms. */
void tl_axis_drag(TlAxis *a, float dx, float dt_ms, float width);
/* One frame. now is the time in seconds, dt the time since the last frame. Gives true while something moves, so
 * that the caller asks for the next frame. With reduced, k and the view change at once and there is no inertia. */
bool tl_axis_step(TlAxis *a, double now, float dt, bool reduced, double tmin, double tmax);

/* ---- The large view: one commit (docs/superpowers/specs/2026-12-19-git-timeline-design.md) ---- */

/* The details of one commit, from git show -s --format=%H%x00%an%x00%ae%x00%at%x00%cn%x00%ce%x00%ct%x00%P%x00%B.
 * The strings point into buf. The message has no line breaks at its end. */
typedef struct GlDetail {
    char oid[41];
    const char *author, *email, *committer, *cemail, *parents, *message;
    int64_t at, ct;
    char *buf;
} GlDetail;
bool gl_parse_detail(const char *data, size_t len, GlDetail *out);
void gl_detail_free(GlDetail *d);
/* The subject (the first line) and the body (the text after the first empty line) of a message. */
void gl_message_split(const char *msg, char *subject, int scap, const char **body);

enum { GL_FILE_BINARY = 1 };
/* One changed file. status: 'A', 'M', 'D', 'R', 'C', 'T' or '?' (not tracked). path and old are offsets in
 * GlChanges.pool; old is 0 when the file has no old name. */
typedef struct GlFile {
    char status;
    uint8_t flags;
    int32_t ins, del;
    uint32_t path, old;
} GlFile;

typedef struct GlChanges {
    GlFile *f;
    int n, cap;
    char *pool;                /* offset 0 is an empty string */
    uint32_t pool_len, pool_cap;
    int32_t ins, del;          /* the sums */
} GlChanges;
/* The output of git diff-tree (or git diff) -r -M -z --raw --numstat. Appends to out. False when it is not that
 * output. */
bool gl_parse_changes(const char *data, size_t len, GlChanges *out);
/* The output of git ls-files -z --others --exclude-standard: appends each file with status '?'. */
bool gl_add_untracked(const char *data, size_t len, GlChanges *out);
void gl_changes_free(GlChanges *c);
/* The name part of a path (the text after the last "/"). */
const char *gl_path_name(const char *path);

/* A diff text for the diff pane: binary is true for a binary file; the text is cut after max_lines lines (*cut
 * is then true). Gives the length to show. */
size_t gl_diff_view(const char *data, size_t len, int max_lines, bool *binary, bool *cut);

#endif
