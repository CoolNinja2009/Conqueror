# Milestone 14: Git timeline 1, the strip

Date: 2026-12-19. Task: "Git timeline 1: the strip" in TASKS.md (Milestone 14).
Design (approved, do not change it): `docs/superpowers/specs/2026-12-19-git-timeline-design.md`.
Behaviour reference: the `Axis` class and the `peek` object in `docs/superpowers/specs/2026-12-19-git-timeline-mockup.html`.
When the mockup and the design do not agree, the design is correct (for example: the lens margin is 12 px, not 14 px,
and the label gap is 72 px, not 78 px).

## 1. Scope

In this task:

- The design sections "The strip", "The axis", "Author colours", "Special marks", "The lens", "The peek card",
  "Input on the axis", passes 1 and 2 of "Data and threads", "Commands, settings and saved state", and the strip
  parts of "Appearances and accessibility".
- One general function in `src/git.c` that runs `git.exe` with a list of arguments and a time limit, and gives the
  output.
- `tools/make_git_fixture.ps1` and `tests/test_gitlog.c`.

Not in this task (tasks 2 and 3): the large view, the files column, the diff pane, the scope switch, the author chips,
the commit edits, the flash after an edit. The expand button, a click on a single mark, the menu item "Open" and Enter
all call `ui_timeline_open(int commit)`. In this task that function only keeps the selected commit and shows the toast
"The large view is not ready." The menu item "Edit message" does not show yet. `:timeline open` calls the same
function.

## 2. Decisions

These are the decisions of the planner. The coder does not change them without a reason in the HANDOFF entry.

1. **Drawing.** One GPU canvas for the axis (design approach 2). Program `src/shaders/timeline.glsl` (a `bare_draw`
   program with a vertex half) draws all marks, lines, rings, diamonds, dots, the glow and the bright line as
   instanced quads. Each instance has three `vec4` slots (see section 5.3). The base line, the marks, the rings and
   the diamonds go in one draw with `BARE_BLEND_OVER` (premultiplied alpha). The glow of the focus mark, the bright
   line and the pulse of the Now dot go in a second draw with `BARE_BLEND_ADD`. A pass `src/shaders/timeline_resolve.glsl`
   then divides the colour by the alpha into a second canvas (RGBA8). Reason: Bare shows a canvas image as straight
   alpha (`premul(texture(...))` in `..\Bare\shaders\bare.glsl`), and a premultiplied canvas would show dark edges.
2. **Fallback.** If `bare_shader` or `bare_canvas` fails in the main window, `ui_timeline.c` sets a flag and draws the
   marks in view as Bare boxes (at most 600, the newest first, `.radius` for the capsule, `.shadow` for the glow of the
   focus mark), as design approach 3. The coder writes in the HANDOFF entry which path ran in the checks.
3. **Where the canvas shows.** The strip lays out the axis box and keeps its rectangle. `ui_timeline_overlay()`, the
   first call in `ui_overlays()`, shows the canvas as an absolute `.passthrough` box at that rectangle, 12 px larger
   above and below. So the lens can draw over the file list and the header (design: 12 px at most), and the address
   popup, the menus and the sheets stay above it. The rectangle is from the last frame (`BareState.rect`). When it
   changes, the strip calls `bare_wake()` once.
4. **The time of a mark** is the author time (`%at`). The marks are sorted by that time, oldest first. Ties keep the
   order of `git log` (older first). The draw order is the array order, so newer marks are above older marks. The
   committer time is kept for the large view.
5. **"Not pushed"** = the commits in `git rev-list HEAD ^@{upstream}`. With no upstream, no commit is "Not pushed".
   The dotted line starts at the x of the newest mark that is not "Not pushed" (as `upIdx()` in the mockup).
6. **When the log is read again.** The UI keeps a key of the status of the root: `oid`, `branch`, `upstream`,
   `ahead`, `behind`. When a new status result (the watch of `git.c` starts it) has a different key, the UI asks for
   pass 1 again. A change of the work tree only does not read the log again: the Now dot comes from the status. Known
   limit: a new tag without a new commit shows after the next change of HEAD, or after a click on the branch chip
   (which calls `git_refresh`; the UI then asks for pass 1 too).
7. **The Now dot** gets its counts from the `GitStatus` that `git_folder()` gives: "modified" = items with
   `GIT_MODIFIED`, `GIT_DELETED`, `GIT_RENAMED`, `GIT_ADDED` or `GIT_CONFLICT`; "new" = `GIT_UNTRACKED`. No extra git run.
8. **The shortcut** of `:timeline` (show or hide the strip) is Ctrl+Shift+G. It is free (checked in `ui_commands.c`,
   `main.c` and `ui_coder.c`). `:timeline open` has no shortcut.
9. **The setting** "Show the Git timeline in repositories" goes in the Layout section of `src/ui_settings.c` (there
   is no Git section). The key is `timeline.show` (bool, default true). `ui_timeline.c` owns the key, as `ui_tags.c`
   owns its column key, so `main.c` `settings_load` does not change.
10. **Saved state of a repository** uses one settings key for each root: `timeline.range:<root>`, where `<root>` is
    the UTF-8 root path in lower case with `\` separators. The value is text: `range=<code> scope=repo` or
    `range=custom span=<seconds> end=<unix seconds>`. The codes are `week`, `month`, `3m`, `6m`, `year`, `all`. No new
    table, so no schema change (other sessions can change the schema at the same time). Read `src/db.h` first: the
    settings calls are cached and never touch the disk on the UI thread.
11. **The log service** has its own worker thread in `src/git.c`, apart from the status worker. A long log then
    does not delay the Git column. The thread starts at the first `git_log_want()`, so it costs nothing when the strip
    never shows. Results go to the UI thread in `git_tick()`, as the status results do.
12. **The pure model** (parsers, time scale, label steps, lens, hit test, axis motion, author colour index, palette,
    ages) is in `src/gitlog.c` with no Bare and no Windows headers. `tests/test_gitlog.c` checks it headless.
13. **The right-click menu** of the axis is a small menu that `ui_timeline.c` draws itself (from `ui_timeline_overlay`),
    with the look of the menus in `ui_panels.c` (`L.glass_menu` in Liquid, `L.bar` in Normal, radius 18 or 8). Do not
    add a kind to `src/ui_context.c`. While it is open, `app_sheet_open()` is true (add `ui_timeline_menu_open()`).
14. **Author palette.** The 12 hues are data in `gitlog.c` (`tl_palette`), one RGB for the dark theme and one for the
    light theme. Start values (change a value only if the contrast test fails):
    - Dark: `#FF6B6B #FF9F43 #F5CD47 #A3D65C #4CD38A #2DD4BF #4CC9F0 #6C9BFF #8C8CFF #B48CFF #E07BE0 #FF7EB6`
    - Light: `#D13438 #CA5010 #9D7A00 #5C8A00 #107C41 #00827A #0078A8 #2B5FD9 #5A4FCF #8A3FD1 #B0279E #C2185B`

    The test checks a contrast ratio of 3:1 or more (WCAG 1.4.11, graphics) against the strip colour of each theme.
    The coder reads the real `L.bar` values of Normal (dark and light) from `look.c` and puts them in the test.
15. **The colour index** of an author is FNV-1a (32 bit) of the e-mail in ASCII lower case, modulo 12. The owner
    (`git config user.email`, compared without case) uses `L.accent`.
16. **Big histories.** Pass 1 reads 50,000 commits at most (`-n 50000`). "All" means all the commits that were read.
    The performance target is for 5,000 marks.

## 3. Words

Put these in a new `docs/notes/git-timeline-wording.md` (this task adds the file). The design gives most of them.

| Place | Text |
|---|---|
| Range chip and menu | Past week, Past month, Past 3 months, Past 6 months, Past year, All |
| Range chip after a zoom or a pan | The span, for example "12 days", "3 weeks", "5 months" (as `spanStr` in the mockup: hours, days, weeks, months) |
| Now chip | Now |
| Older arrow, Newer arrow (screen reader and tooltip) | Older commits, Newer commits |
| Expand button | Open the large view |
| Toast of `ui_timeline_open` | The large view is not ready. |
| Toast of `:timeline` outside a repository | This folder is not in a Git repository. |
| Toast when `git.exe` is not found | Git is not installed. Conqueror needs git.exe on the search path. |
| Axis name (screen reader) | Git timeline |
| Axis value (screen reader) | "Asha Rao, 2 days ago, Sidebar: Recent as a section that opens and closes"; for the Now dot "Now, not committed"; with no focus "No commit" |
| Peek card, group | "4 commits here", up to four subjects, "and 3 more", "Click or use the wheel to separate them" |
| Peek card, Now dot | "Not committed: 5 modified, 2 new"; with no changes "No changes that are not committed" |
| Peek card chips | Not pushed; the tag name |
| Peek card, sizes not known yet | Only the short hash shows in row 3 |
| Axis with no commits | No commits yet |
| Axis when pass 1 failed | Git could not read the history of this repository. |
| Right-click on a mark | Open, Copy hash, Copy message |
| Right-click on an empty place | The six ranges, a line, Hide the Git timeline |
| Toasts of the menu | Hash copied, Message copied |
| Setting | Show the Git timeline in repositories. Help: "A strip of the commits above the file list. Ctrl+Shift+G." |
| View menu, Show group | Git timeline (check item); Open the Git timeline (only in a repository) |
| Command `:timeline` | Label "Git timeline". Help: "Shows or hides the timeline of the commits above the file list. :timeline open opens the large view." |
| Ages | "1 minute ago", "5 minutes ago", "3 hours ago", "2 days ago", "3 weeks ago", "5 months ago", "2 years ago" |
| Date labels | Hours "14:00" (midnight shows "Dec 5"); days and weeks "Dec 5"; months "Dec" ("Jan 2026" for January); years "2026" |

## 4. Data and threads

### 4.1 The general run of git (`src/git.c`, `src/git.h`)

Add to `git.h`:

```c
typedef struct GitOutput { char *data; size_t len; uint32_t code; } GitOutput;   /* data ends with a 0 byte */
/* Runs git.exe in root with these arguments, on the calling thread: git -C <root> --no-optional-locks
 * -c core.quotepath=false -c core.fsmonitor=false -c color.ui=false -c log.showSignature=false
 * -c i18n.logOutputEncoding=UTF-8 <args>. True when git ran and ended (out->code has its exit code). False when
 * git did not start, ran longer than timeout_ms, wrote more than max_bytes, *cancel became nonzero, or memory ran
 * out (err gets the reason). Free out with git_output_free. */
bool git_exec(const wchar_t *root, const wchar_t *const *args, int argc, uint32_t timeout_ms, size_t max_bytes,
              const volatile long *cancel, GitOutput *out, char *err, int cap);
void git_output_free(GitOutput *o);
```

- Move the read loop of `git_run` (lines 236 to 308: the pipe, the two `NUL` handles, `plat_launch_helper`,
  `plat_pipe_available`, `plat_file_read`, the time limit, the "git ended but a child keeps the pipe" rule) into one
  static function. `git_run` and `git_exec` both call it. `git_cmdline` and the arguments of the status run do not
  change (`test_git` checks them).
- `git_exec` uses `git_exe()`. With no git.exe it returns false with "git is not installed".
- Each argument goes through `win_arg_append`. No argument comes from a shell string. Hashes that go on a command line
  come from git output and are checked: 40 characters, `0-9a-f` only.
- `cancel`: the loop reads it each 15 ms. When it is nonzero, the loop kills the process (`plat_proc_kill`) and returns
  false with "cancelled".

### 4.2 The log model (`src/gitlog.h`, `src/gitlog.c`, pure)

```c
enum { GL_MERGE = 1, GL_HEAD = 2, GL_TAG = 4, GL_UNPUSHED = 8, GL_SIZED = 16 };
typedef struct GitCommit {
    char oid[41];
    int64_t at, ct;            /* author time, committer time: unix seconds */
    int32_t author;            /* index in GitLog.authors */
    uint32_t subject, refs;    /* offsets in GitLog.pool (0-terminated); refs: the tag names, ", " between them */
    int32_t files, ins, del;   /* from pass 2 (GL_SIZED) */
    uint8_t parents, flags;
} GitCommit;
typedef struct GitAuthor { uint32_t name, email; uint8_t hue; bool me; char initials[8]; int commits; } GitAuthor;
typedef struct GitLog {
    GitCommit *c; int n;       /* sorted by author time, oldest first */
    GitAuthor *authors; int author_n;
    char *pool; size_t pool_len;
    int head;                  /* index of HEAD, -1 when none */
    int newest_pushed;         /* index of the newest mark without GL_UNPUSHED, -1 when none */
    uint64_t gen;              /* set by git.c: which read made it */
} GitLog;
```

Functions (all pure, all tested):

- `GitLog *gl_parse_log(const char *out, size_t len, const char *me_email)`: the output of pass 1 (see 4.3). Records end
  with a 0 byte (`-z`). Fields are separated by `\x1f`. The subject is the last field: a `\x1f` in a subject stays in
  the subject. A record with a bad hash or a bad time is skipped. `%D` gives `HEAD -> main, tag: v1.0, origin/main`:
  `HEAD` sets `GL_HEAD`, each `tag: x` adds x to the tag names and sets `GL_TAG`. Two or more parents set `GL_MERGE`.
  Authors are unique by e-mail without case; the name is the name of the newest commit of that author. Initials: the
  first letter of the first and of the last word of the name (UTF-8 aware, at most two characters), or of the e-mail.
- `int gl_mark_unpushed(GitLog *, const char *out, size_t len)`: the output of `rev-list HEAD ^@{upstream}` (one hash a
  line). Sets `GL_UNPUSHED` and `newest_pushed`. Returns the count. Use a sorted index of hashes (binary search), not a
  loop in a loop.
- `int gl_parse_shortstat(const char *out, size_t len, GlSize *sizes, int cap)`: records start with `\x1e` and the hash,
  then an optional line " 4 files changed, 120 insertions(+), 18 deletions(-)" (each part can be missing; "1 file
  changed", "1 insertion(+)"). A merge has no line: files = ins = del = 0. `GlSize { char oid[41]; int files, ins, del; }`.
- `int gl_find(const GitLog *, const char *oid)`: index by hash (a sorted index made once in `gl_parse_log`).
- `float gl_mark_h(int lines, float hmin, float hmax)`: `hmin + (hmax - hmin) * min(1, log2(1 + lines) / 12)`.
- `int gl_hue(const char *email)`: FNV-1a of the lower case e-mail, modulo 12.
- `void gl_palette(int hue, bool dark, uint8_t rgb[3])` and `double gl_contrast(const uint8_t a[3], const uint8_t b[3])`
  (the WCAG relative luminance ratio).
- `int gl_age(char *out, int cap, int64_t now, int64_t t)`: the words of section 3.
- `int gl_span_words(char *out, int cap, double seconds)`: "12 days" and so on.
- Time scale: `typedef struct TlView { double t0, t1; } TlView;` (unix seconds),
  `TlView tl_clamp(TlView v, double tmin, double tmax, double minspan)` (as `clampView` in the mockup; tmin is the first
  commit minus 2% of the history, tmax is now, minspan is 3600 s, maxspan is tmax - tmin),
  `double tl_x(TlView v, double t, float x0, float width)`, `double tl_t(TlView v, float x, float x0, float width)`.
- Label steps: `int tl_ticks(TlView v, float px_per_s, float min_px, int utc_offset_s, TlTick *out, int cap)` with
  `TlTick { double t; char text[16]; bool major; }`. The steps are those of `STEPS` in the mockup (1, 3, 6, 12 hours;
  1, 2 days; 1, 2 weeks; 1, 3 months; 1 year). The first step with `step_seconds * px_per_s >= min_px` wins. Calendar
  maths in UTC after the shift by `utc_offset_s` (days from civil, no CRT time calls), so the test does not depend on
  the time zone of the machine. Weeks start on Monday. At most 300 ticks. The caller drops a tick nearer than `min_px`
  (72) to the one before it.
- Lens: `float tl_lens(float bx, float cx, float k, float R, float *g)` returns `x'` and gives `g`:
  `t = |bx - cx| / R`; for `t < 1`: `g = exp(-(2.2 t)^2)`, `x' = cx + sign(bx - cx) * R * f(t)`,
  `f(t) = (m + 1) t / (m t + 1)`, `m = 6 k`. For `t >= 1` or `k <= 0.001`: `x' = bx`, `g = 0`.
- Hit test: `int tl_hit(const float *x, const uint8_t *live, int lo, int hi, float cx, float max_d, float *d)`: the
  nearest live mark in lens positions within `max_d` (14 px), or -1. The Now dot wins when it is nearer (within 10 px),
  as `compute()` in the mockup. `int tl_group(const float *bx, int lo, int hi, int focus, float px, int *out, int cap)`:
  the marks within 2 px of the base x of the focus mark.
- Visible range: `void tl_range(const GitLog *, double t0, double t1, int *lo, int *hi)` (binary search on `at`).
- Axis motion: `typedef struct TlAxis { TlView view; ...tween (kind, from, to, start, duration, anchor)...; double vel;
  float kp, k; bool on; } TlAxis;` with `tl_axis_set(TlAxis *, TlView to, float secs)`,
  `tl_axis_zoom_at(TlAxis *, float frac, double factor, float secs)` (the anchored zoom of `zoomAt`/`evalTw`: the span
  goes on a log scale, the time under the cursor stays under the cursor), `tl_axis_pan_px(TlAxis *, float dx, float width)`,
  and `bool tl_axis_step(TlAxis *, double now, float dt, bool reduced, double tmin, double tmax)`. `step` moves `kp`
  to 1 in 140 ms or to 0 in 220 ms, gives `k = ease_out(kp)`, runs the tween with ease out, runs the inertia (the
  velocity decays with `exp(-dt / 0.32 s)`, stops under 0.02 px/ms), and returns true while something moves. With
  `reduced`, `k` and the view change at once and there is no inertia.

### 4.3 The log service (`src/git.c`, its own thread)

The git commands (each with the base arguments of `git_exec`):

| Run | Arguments | Time limit | Output limit |
|---|---|---|---|
| Owner | `config --get user.email` (exit code 1: no e-mail) | 5 s | 4 KB |
| Pass 1 | `log -z --no-color --format=%H%x1f%P%x1f%an%x1f%ae%x1f%at%x1f%ct%x1f%D%x1f%s -n 50000 HEAD --` | 60 s | 64 MB |
| Not pushed | `rev-list HEAD ^@{upstream} --` (exit code not 0: none) | 20 s | 8 MB |
| Pass 2 block | `log --no-walk=unsorted --no-color --no-ext-diff --no-textconv --shortstat --format=%x1e%H <hash>...` (at most 256 hashes) | 30 s | 4 MB |

API in `git.h`:

```c
/* The log of the repository at root (UI thread). Asks for pass 1 when there is no log for root, or when again is
 * true. Only one root is wanted at a time: a new root cancels the run of the old one. */
void git_log_want(const wchar_t *root, bool again);
/* The latest log of root, NULL before the first one, or when pass 1 failed (*failed is then true). UI thread. The
 * UI thread owns it until the next git_tick that replaces it. */
GitLog *git_log_get(const wchar_t *root, bool *failed);
/* Pass 2: the sizes of these commits (indexes in the current log). At most one block is in flight; returns false
 * when a block is in flight. */
bool git_log_sizes_want(const GitLog *log, const int *idx, int n);
uint64_t git_log_revision(void);   /* goes up when a log or a block of sizes arrives */
```

- The worker waits on an event. A job is "pass 1 of root R, generation G" or "sizes of these hashes, generation G".
  The job data is copied under the lock. The worker never reads a `GitLog` that the UI owns.
- Pass 1 runs the owner run, the log run and the "not pushed" run, then `gl_parse_log` and `gl_mark_unpushed`, and
  posts the new `GitLog` with its generation.
- `git_tick()` also takes the log results: a new `GitLog` replaces the old one (the old one is freed on the UI
  thread). Size results of an old generation are dropped. Other size results are written into the current log on the
  UI thread (`GL_SIZED`, files, ins, del), with the time when each one arrived (for the 200 ms growth).
- A new root or `again` sets the cancel flag of the run in progress (`git_exec` kills git), then posts the new job.
- `git_quit()` stops the log thread too: quit flag, cancel flag, event, join (30 s), free.
- The log thread runs at `PLAT_PRIORITY_BELOW_NORMAL`, and `git_exec` starts git with `PLAT_PROC_LOW_PRIORITY`.

### 4.4 Which sizes the UI asks for (pass 2)

When the view does not move (no tween, no drag, no inertia), the UI takes the commits without `GL_SIZED` in
`[t0 - span, t1 + span]`, the newest first, at most 256, and calls `git_log_sizes_want`. It asks again after each block
until that range is complete. A merge commit gets size 0 (it is a dot).

## 5. The strip (`src/ui_timeline.c`, `src/ui_timeline.h`)

### 5.1 API

```c
void ui_timeline_strip(Tab *t);      /* ui_main(), before the folder: the strip when it shows */
void ui_timeline_overlay(void);      /* first call in ui_overlays(): the canvas, the peek card, the menu */
bool ui_timeline_keys(void);         /* main.c shortcuts(): the axis has the focus and took the key */
bool ui_timeline_menu_open(void);    /* for app_sheet_open() */
bool ui_timeline_on(void);           /* the setting */
void ui_timeline_set_on(bool on);
bool ui_timeline_run(int id, Tab *t, const char *const *argv, int argc);   /* UC_TIMELINE */
void ui_timeline_open(int commit);   /* this task: keeps the commit, toast "The large view is not ready." */
```

### 5.2 When it shows, and the layout

- It shows when `ui_timeline_on()`, `git_available()`, the tab is `LOC_DIR` with a path, not an archive, not remote,
  not a search, and `git_root_of()` finds a root. Else it takes no room.
- Height 56 px. Normal: a row with `.color = L.bar` (the command bar colour) and a hairline of 1 px below it.
  Liquid: a capsule (`.radius = 28`) with `.glass = L.glass_bar`, a margin of 10 px, `.border_color = L.hairline`.
- From left to right: Older arrow (icon button), the range chip (opens the range menu), the axis (`BARE_GROW`), the Now
  chip, the Newer arrow, the expand button (icon button, the last item).
- The axis box: `.id = BARE_ID("tl_axis")`, `.focusable = true`, `.a11y = { .role = BARE_ROLE_SLIDER, .label = "Git
  timeline", .value = <the value text of section 3> }`. The date labels are Bare text in the axis box, placed with
  `BARE_ABSOLUTE` at their x, 11 px, `L.muted`, above the line. The tag names are Bare text below the line, only where
  two names do not touch, at most 16. A label within 60 px of the cursor has the opacity `1 - 0.7 * k`.
- Positions inside the axis: a left pad of 14 px and a right pad of 28 px (as `pl` and `pr` in the mockup), so the Now
  dot is not at the edge. The line is 6 px below the centre of the strip.

### 5.3 The canvas

- Canvas A: `BARE_RGBA16F`, the axis size plus 24 px in height, in physical pixels (`bare_pixel_scale()`). Canvas B:
  RGBA8, the same size. Make them again only when the size changes. Make the two shaders once. Free them in a
  `ui_timeline_free()` from the exit path (or leave them to Bare at exit, as the player does, if there is no exit hook).
- Instance layout (48 bytes): `vec4 a = { x, y, w, h }` (canvas pixels, the centre and the size), `vec4 b = { r, g, b,
  alpha }` (straight colour; the shader premultiplies), `vec4 c = { shape, stroke, extra1, extra2 }`. Shapes: 0 filled
  capsule, 1 outline capsule (stroke 1 px), 2 dot, 3 diamond, 4 ring (stroke 1.5 px), 5 line with faded ends
  (extra1 = the fade length, extra2 = 1 for dotted: 1.5 px on, 3.5 px off), 6 glow (a soft capsule, extra1 = radius 12 px),
  7 bright line (a horizontal gradient of 160 px, peak alpha in b.a). The quad of each instance is the shape size plus
  the glow radius plus 1 px for the anti-aliasing. The fragment half uses a signed distance (the rounded box for the
  capsule) with 1 px of smoothing.
- Draw order: the line (solid up to the newest pushed mark, dotted after it), the marks in array order (the focus mark
  last), the HEAD ring, the tag diamonds, the Now dot (draw 1, OVER); then the glow of the focus mark, the bright line
  and the pulse of the Now dot (draw 2, ADD); then the resolve pass into canvas B.
- Redraw the canvas only when something changed: a hash of the view, `k`, the cursor x, the focus, the log revision,
  the sizes, the theme and the pulse phase. With no change there is no `bare_draw`.
- Mark sizes: rest width 1.5 px ("Not pushed" outline: 3 px, as `wu` in the mockup), height `gl_mark_h(ins + del, 8, 18)`,
  a merge is a dot of 4 px. Before its size arrives a mark is 8 px; it grows to its height in 200 ms (ease out) from
  the time of its arrival. Colour: the author hue (or `L.accent` for the owner) at 80% opacity; the focus mark 100%.
- Lens: for marks in `[lo, hi)` with a margin of `R + 40` px, `tl_lens` gives x' and g. Height `h * (1 + 2.0 * k * g)`,
  width `w + 3.5 * k * g`; a merge dot `4 + 6 * k * g`. Clamp the height to the canvas.
- Special marks: HEAD ring (1.5 px, 3 px out from the mark), tag diamond (7 px, 6 px above the top of the mark), Now
  dot (radius 3.5 px, `+ 3 * k * g` in the lens; accent with a change, a muted 2.5 px dot with none; three pulses of
  700 ms after a change of the status counts, none with reduced motion).
- Glow: the focus mark only, its colour at 40%, radius 12 px. Bright line: the accent at `0.35 * k`, 160 px wide at the
  cursor. In Liquid the glow is stronger: 55%.
- High contrast (`app.high_contrast`): marks in the system text colour, the focus mark in the system highlight colour
  (`shell_contrast()`), no glow, no bright line.

### 5.4 Motion and frames

- Each frame: `tl_axis_step(&axis, bare_time(), bare_dt(), app_reduced_motion(), tmin, tmax)`.
- `bare_wake()` only when one of these is true: `tl_axis_step` returned true, a mark grows, a pulse runs, the peek card
  spring moves, or the axis rectangle changed. For the dwell of 60 ms use `bare_wake_in(0.06f)`.
- The cursor x is `bare_mouse().x - rect.x`, with no delay. `axis.on` is the hover state of the axis box (or a drag).

### 5.5 Input (the design table)

- Wheel (axis hovered): `bare_wheel()`; vertical: `steps = clamp(-wheel.y / 100, -3, 3)`, zoom by `1.2^steps` at the
  cursor in 150 ms. Horizontal wheel, or Shift with the vertical wheel: pan by the wheel pixels.
- Drag: a press that moves more than 3 px is a drag. It pans by the mouse movement each frame. The velocity is
  `0.7 * vel + 0.3 * dx / dt_ms`. After the release, inertia, except when the mouse stopped for 90 ms before it.
  A drag hides the peek card and stops the lens growth (`lensOn` false while dragging, as in the mockup).
- A click (no drag) on a mark: `ui_timeline_open(index)`. On a group (more than one mark within 2 px): zoom in 250 ms
  so that the group fills 60% of the axis (the span is at least 3 hours). On the Now dot: `ui_timeline_open(-1)`.
- Double-click on an empty place: zoom in by 2 at that place.
- Right-click on a mark: the menu Open, Copy hash, Copy message (`bare_set_clipboard`, then the toast). On an empty
  place: the six ranges, a line, "Hide the Git timeline" (calls `ui_timeline_set_on(false)`).
- Keys, when the axis has the focus (`bare_focused() == BARE_ID("tl_axis")`): Left and Right move a keyboard focus mark
  to the older or newer commit (the Now dot is after the newest), and move the view when the mark is near an edge
  (30 px); Enter calls `ui_timeline_open`; Esc removes the focus. The keyboard focus mark turns the lens on at its x.
  In `main.c` `shortcuts()`, call `if (ui_timeline_keys()) return;` just after `if (in_field) return;`, before the
  `if (f)` block that gives the arrows back to the file list.
- Older and Newer arrows: pan by 80% of the span, 150 ms. Now chip: the view ends at now, same span. Range menu: the
  view `[now - span, now]`; All is the full history. The range chip shows the preset name, or the span words after a
  zoom or a pan.
- The default range: `6m`, or `all` when the last 6 months have fewer than 5 commits. A saved range of the root wins.
  Save the range when it changes and the view does not move for 1 s (so a drag does not write each frame).

### 5.6 The peek card

- Drawn in `ui_timeline_overlay()` as an absolute element, 300 px wide, 8 px below the strip, with a small pointer
  (a rotated square of 10 px) at the x of the mark. Normal: `L.bar`, a border `L.hairline`, radius 8, `L.float_shadow`.
  Liquid: `L.glass_menu`, radius 14.
- It shows when the same focus stays for 60 ms. It fades in 90 ms (`.animate = BARE_EASE(0.09f, BARE_EASE_OUT)` on
  the opacity). Between marks it stays open and only its content changes. It hides 130 ms after the focus is gone.
- Its x follows the mark with a stiff spring (K = 700, damping 0.92 of critical, two sub-steps a frame, as
  `peek.step` in the mockup). It stays inside the window (8 px from each edge). With reduced motion it jumps.
- Content: section 3 and the design layout. The avatar is a circle of 24 px in the author colour with the initials.
  The bar of 5 parts: `round(5 * ins / (ins + del))` parts green (`L.good`), the rest red (`L.danger`).
- All text from git (names, subjects, tag names) goes into Bare as data: always `snprintf(buf, n, "%s", text)` or
  direct `bare_text(text, ...)`, never as a format string.

### 5.7 Commands, menus and the setting

- `src/ui_commands.h`: `UC_TIMELINE` after `UC_TERM_PANE, UC_HASH` (a new line with a comment "the Git timeline
  (ui_timeline.c)"). Do not reorder the other ids.
- `src/ui_commands.c` `table[]`: `{ UC_TIMELINE, "timeline", NULL, "Git timeline", <help of section 3>, "Ctrl+Shift+G",
  IC_HISTORY, 0, { { "action", CMD_ARG_CHOICE, true, false, timeline_choices } }, 1 }` with
  `timeline_choices = { "open", "show", "hide", NULL }` (copy the form of `term_choices`). The `switch (id)`:
  `case UC_TIMELINE: ok = ui_timeline_run(id, t, argv, argc); break;`.
- `ui_timeline_run`: with no word it toggles the setting; "show" and "hide" set it; "open" calls `ui_timeline_open` at
  the HEAD commit. Outside a repository it shows the toast "This folder is not in a Git repository." and returns false.
- `src/main.c` `shortcuts()`: `if (ctrl() && shift() && bare_key_pressed(BARE_KEY_G)) { ui_cmd(UC_TIMELINE, t); return; }`
  next to the Ctrl+Shift+N line; `app_sheet_open()`: `|| ui_timeline_menu_open()`.
- `src/ui_panels.c`: in `ui_main()`, call `ui_timeline_strip(t)` in Normal before `if (split) panes();`, and in Liquid
  after `ui_header()`. In `ui_overlays()`, call `ui_timeline_overlay()` first. In the View menu, after "Video Length
  column": the check item "Git timeline" (`ui_cmd(UC_TIMELINE, t)`), and "Open the Git timeline" only when the tab is in
  a repository.
- `src/ui_settings.c` `layout()`: a toggle `BARE_ID("set_timeline")` with the words of section 3, after the Tags column.

## 6. The fixture (`tools/make_git_fixture.ps1`)

- Parameters: `-Root <folder under %TEMP%>` (default `%TEMP%\conq-git-fixture`), `-Commits 300`, `-Months 6`,
  `-Seed 7`. It refuses a root outside `%TEMP%`. It deletes the root first only when the root has the marker file
  `.conqueror-fixture` (it writes that file).
- It makes the history with `git fast-import` (a stream that the script writes), so 5,000 commits take seconds:
  4 authors (one of them has the e-mail that the script also sets as `user.email` of the repository, to check the
  owner colour), times spread over the months up to 1 hour ago, files under `src/` with changes of 1 to 400 lines
  (log-normal from the seed), one side branch with 6 commits and a merge commit, 3 tags (one annotated).
- The upstream: the script imports all commits but the last 4, runs `git clone --bare` into `<root>\origin.git`, adds
  it as `origin`, fetches, sets `main` to follow `origin/main`, then imports the last 4 commits. So 4 commits are not
  pushed.
- Then `git checkout -f main` in the work tree (the fixture only), and the uncommitted changes: 3 modified files and
  2 new files.
- It prints the root path. It uses `-c core.autocrlf=false` and sets `GIT_AUTHOR_*`/`GIT_COMMITTER_*` only in the
  stream, not in the environment of the user.

## 7. Tests (`tests/test_gitlog.c`)

Add `gitlog` to the `foreach` list of tests in `CMakeLists.txt` (line 447). Headless checks:

1. `gl_parse_log` on a fixed text: 5 records with a merge, a tag, HEAD, a subject with `\x1f` and UTF-8, a bad record
   (skipped); the sort by author time; the authors unique by e-mail without case; the initials; `me`.
2. `gl_mark_unpushed` and `newest_pushed`; `gl_parse_shortstat` with "1 file changed, 1 insertion(+)", only deletions,
   and a merge with no line.
3. `gl_mark_h` at 0, 1, 4095 and 100,000 lines (8, then 18 at most).
4. `tl_ticks`: each step is chosen at the right zoom; two ticks are never nearer than the step; labels in order; a
   year change gives "Jan 2026"; an offset of +5:30 and -8:00 gives local midnights.
5. Lens: the order of 1,000 random marks stays after `tl_lens` for k in {0.25, 0.5, 1}; `x' == bx` for k = 0; no jump
   at the radius (`|tl_lens(cx + R - e) - (cx + R - e)| < 0.01` for a small e); `g` is 1 at the cursor.
6. `tl_hit` finds the nearest mark, respects 14 px, and prefers the Now dot as the design says; `tl_group` finds marks
   within 2 px.
7. `tl_clamp` keeps the span between 1 hour and the full history and stays inside `[tmin, tmax]`; `tl_axis_zoom_at`
   keeps the time under the cursor; `tl_axis_step` reaches k = 1 after 140 ms and 0 after 220 ms, and at once with
   `reduced`; inertia stops.
8. `gl_hue` is stable and in 0..11; each palette colour has a contrast of 3:1 or more against the strip colour of its
   theme; `gl_age` and `gl_span_words` give the words of section 3.
9. When git.exe is found (else print a note, as `test_git` does): make a small repository under the fixture folder
   (3 commits, a tag), run `git_exec` with `rev-parse HEAD` (40 hex characters, code 0), with a bad argument (code not
   0, true), with `max_bytes = 8` (false), with a cancel flag already set (false); then the three pass 1 runs and
   `gl_parse_log` on the real output (3 commits, the tag, HEAD).

## 8. Risks

- **Threading.** Two worker threads in `git.c` share `git_exe()` (read only after `git_init`). The log thread has its
  own lock. The UI thread is the only owner of a `GitLog` after `git_tick`; the worker only makes new ones. The size
  results carry the generation, and old ones are dropped. A cancel must not leave a process: `git_exec` kills it and
  frees all handles on each path. Check: run `test_gitlog` and `test_git`; navigate between two repositories 20 times
  quickly in the app, then look in Task Manager for `git.exe` processes that stay (none must stay).
- **Data loss.** The strip only reads. No command in this task writes to a repository. `--no-optional-locks` on each
  read keeps git from writing the index. The fixture script deletes only a folder under `%TEMP%` with its marker file.
- **Security.** A repository can be hostile: its config can set options that run programs or change the output. The
  base arguments turn off fsmonitor, colour, signatures and external diffs, and force UTF-8. Hashes on a command line
  are checked hex. Text from git is never a format string. The output has size limits.
- **GPU.** The canvas is new in the main window. If it fails, the Bare fallback runs (decision 2). The resolve pass
  must give no dark edges (check in the captures).
- **Frames.** A mistake in the wake rules makes the app draw all the time. Check with `CONQUEROR_FRAMETIMES` that the
  window draws no frames with the mouse off the strip and nothing animating.
- **Shared files.** `src/ui_panels.c`, `src/main.c`, `src/ui_commands.c`, `src/ui_commands.h`, `src/ui_settings.c`,
  `CMakeLists.txt` and `CLAUDE.md` are also changed by other sessions. Use small exact edits. Do not touch
  `src/ui_side.c`.

## 9. Steps

### Step 1 (normal): the pure model, its tests and the fixture

Files: `src/gitlog.h`, `src/gitlog.c`, `tests/test_gitlog.c`, `tools/make_git_fixture.ps1`, `CMakeLists.txt` (add
`src/gitlog.c` to `splorer_core`, add `gitlog` to the test list).

Do section 4.2, section 6 and checks 1 to 8 of section 7.

Checks: `cmake --build build-m14-timeline --config Release --target test_gitlog`; `ctest --test-dir build-m14-timeline
-C Release -R "gitlog|check_plat"` passes. Run the fixture script with `-Commits 300` and with `-Commits 5000`, then
`git -C <root> log --oneline | Measure-Object` gives the counts, `git -C <root> status --porcelain` shows 5 lines, and
`git -C <root> rev-list HEAD ^@{upstream}` gives 4 hashes.

### Step 2 (hard): the general git run and the log service

Files: `src/git.h`, `src/git.c`, `tests/test_gitlog.c` (check 9).

Do sections 4.1, 4.3 and 4.4 (the `git.c` part). Keep `git_run`, `git_cmdline` and the status worker as they are,
except that `git_run` uses the shared read loop.

Checks: `test_git` and `test_gitlog` pass (all of `ctest`). In `test_gitlog`, add a service check: `git_log_want` on
the small repository, `git_tick` in a loop until `git_log_get` gives a log (10 s at most), then `git_log_sizes_want`
for all commits and a loop until all have `GL_SIZED`; a second `git_log_want` of another root during pass 1 cancels the
first one with no error. `git_quit` returns in less than 2 s.

### Step 3 (hard): the strip, the canvas and the lens

Files: `src/ui_timeline.h`, `src/ui_timeline.c`, `src/shaders/timeline.glsl`, `src/shaders/timeline_resolve.glsl`,
`src/generated/timeline_shaders.h` (made by the build), `CMakeLists.txt` (add `src/ui_timeline.c` to `Conqueror`; after
`add_executable(Conqueror ...)` add `bare_add_shaders(Conqueror OUTPUT ${CMAKE_CURRENT_SOURCE_DIR}/src/generated/timeline_shaders.h
SOURCES src/shaders/timeline.glsl src/shaders/timeline_resolve.glsl)`, as `cmake/vis.cmake` does), `src/ui_panels.c`
(the two calls), `src/ui_settings.c`, `src/ui_commands.h`, `src/ui_commands.c`, `src/main.c` (the shortcut and the key
gate), `docs/notes/git-timeline-wording.md`.

Do sections 5.1 to 5.4 and 5.7, and the saved range (decision 10). Read `src/play/vis_particles.c` (shaders, canvases,
`bare_draw` with instances) and `cmake/vis.cmake` before the shader code. The glslc and shadercross paths are found by
Bare's CMake (they are in the caches of the other build folders).

Checks: the build has no warnings in the new files; `check_plat` passes; ctest passes. Start the app on the 300-commit
fixture (section 10) and look at the captures at rest and with the lens in both appearances. Check also: an empty
folder outside a repository (no strip), a nested folder of the fixture (the strip of the root), an invalid path, Back
and Up (the strip follows the tab), an archive in the fixture (no strip), and `:timeline` (hides it, and it stays
hidden after a restart with the same state folder).

### Step 4 (hard): the peek card, the input and accessibility

Files: `src/ui_timeline.c`, `src/main.c` (only if step 3 did not add the key gate), `src/ui_panels.c` (the View menu
items).

Do sections 5.5 and 5.6, the right-click menus and the screen reader value.

Checks: a `BARE_EVENTS` script with a move onto the axis, a stay of 200 ms, a move along the axis, a wheel up of 3
steps, a drag with release, a double-click on an empty place, a right-click on a mark, and Esc. Look at a capture
after each part. With the keyboard: Tab to the axis, Left 5 times, Enter (the toast). With Narrator off, read the
accessibility value with Bare's capture of the tree if there is one; the Narrator run is for the owner.

### Step 5 (normal): visual check, performance and documents

Files: `docs/notes/git-timeline-wording.md` (fixes only), `CLAUDE.md` (code map rows and "What Conqueror offers"),
`HANDOFF.md` (one entry), `TASKS.md` (the state of the task line 607), and fixes in the files of steps 3 and 4.

Do section 10. Fix what is wrong before the review. Then write the documents.

- `CLAUDE.md`: in "Power tools", a new row for `gitlog.c`, `ui_timeline.c` (the log model, the time scale and the lens;
  the strip and the peek card); change the `git.c` row to "Git status and the log of folders on worker threads, and
  the general git run (`git_exec`)". In "What Conqueror offers", in "Power tools": "a Git timeline strip of the commits
  with a lens". In "Build and test", one line: the timeline shaders are in `src/shaders/`, and the header that the
  build makes is `src/generated/timeline_shaders.h` (keep it with the change).
- `HANDOFF.md`: what changed, which drawing path ran (canvas or fallback), the measurements, the captures folder under
  `%TEMP%`, and what is open (the large view, the edits, the Narrator run).

## 10. Visual check and performance

1. Make the fixture: `powershell -File tools\make_git_fixture.ps1 -Commits 300` (and a second root with `-Commits 5000`).
2. Start `build-m14-timeline\Release\Conqueror.exe <fixture root>` with `CONQUEROR_STATE_DIR=<new temp folder>`,
   `CONQUEROR_NET_SHEET=none`, `CONQUEROR_APPEARANCE=normal`, `CONQUEROR_WINDOW=1440x860`, `BARE_CAPTURE=<bmp>`, and
   `BARE_EVENTS` with a move onto the axis (take the axis y from a first capture). Make a capture at rest and one
   with the lens. Do it again with `CONQUEROR_APPEARANCE=liquid`.
3. Look at the pictures and compare them with the mockup: thin coloured marks on a line, the date labels in order and
   not nearer than 72 px, the outline marks of the 4 commits that are not pushed and the dotted line after them, the
   HEAD ring, the tag diamonds, the Now dot in the accent colour, the lens that makes the marks taller and moves them
   apart, the glow of the focus mark, and the peek card 8 px below the strip with its pointer at the mark. No dark
   edges on the marks. Fix what is wrong, then capture again.
4. Performance, on the 5,000-commit root, Release, the real clock, no `BARE_FIXED_DT`: run A with the strip and a
   `BARE_EVENTS` script that moves the mouse along the axis each frame for 300 frames (range "All", so all 5,000 marks
   are in view); run B is the same script with the strip hidden (hide it with Ctrl+Shift+G in a first run with the same
   state folder). Compare the mean and the 95th percentile of `build_ms` from `CONQUEROR_FRAMETIMES`. The difference
   must be less than 0.5 ms. Keep the real mouse away from the window during the runs.
5. Idle: with the mouse off the strip and nothing that moves, `CONQUEROR_FRAMETIMES` must show no frames for 5 s
   (Normal; Liquid draws one frame each 2 s for the glass, as before).
6. Keep the captures and logs under `%TEMP%`, not in the repository.

## 11. Done means

- All checks of the steps pass, all of `ctest` passes, and the captures in both appearances look as the mockup.
- The performance and idle results are in the HANDOFF entry.
- The code map in `CLAUDE.md` is correct.
- Nothing is committed (the orchestrator commits).
