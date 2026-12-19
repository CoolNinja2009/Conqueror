# Git timeline: design

Date: 2026-12-19. Status: approved by the owner on 2026-12-19 ("Approve, build it"), after the mockup.

A mockup that you can use is next to this file: `2026-12-19-git-timeline-mockup.html`. The mockup shows the
motion and the layout. Its commits are sample data.

## Intent

A folder in a Git repository shows a timeline of the commits. The timeline is a thin strip between the command
bar and the file list. The owner wants it to be the best-looking part of Conqueror: the marks near the cursor
grow, as the icons of the macOS Dock do. A click on a mark shows the commit: the author, the message and the
changes. The owner can change a commit in the same place, without a terminal.

## Goals

- Show the history of the current branch as marks on a time axis, with the dates above the axis.
- Show at a glance who wrote each commit (one colour for each author) and how large it was (the mark height).
- Make each commit easy to point at, also in a dense group, with a lens that follows the cursor.
- Show a commit in full: author, dates, hash, message, changed files and the diff of each file.
- Change a commit in place: the message, the author, and "Squash into previous".
- Make each change safe: no change of the work tree, a warning for pushed commits, and Undo.
- A button at the top right of the strip opens the large view. The large view covers about 80% of the window.

## Non-goals and anti-goals

- No drop, no reorder and no split of commits. These edits can cause conflicts. They can come later.
- No stage, commit, push, pull, fetch, branch or merge commands. This design is about the history only.
- No libgit2. Conqueror runs `git.exe`, as the Git column does (see `docs/plans/m14-git-terminal.md`).
- No graph of all branches. The timeline shows the commits that HEAD can reach.
- An edit must never lose work. An edit that changes a file in the work tree or the index is a failure.
- The strip must not make the file list slow. A frame with the strip must not cost more than 0.5 ms for 5,000 marks.
- The strip must not request frames when the cursor is not on it and no animation runs.

## Approaches

**How to draw the marks.**

1. One Bare box for each mark. Simple, but slow for thousands of marks, and the lens needs a new layout each
   frame. A box has no blend mode, so the glow cannot add its light. Rejected.
2. One GPU canvas for the axis (`bare_canvas`, `bare_pass`, `bare_draw`, as the audio visualiser uses). The
   marks are quads in one draw call. One GLSL shader draws the capsules, the rings, the glow and the bright
   line. The glow and the bright line use additive blend. A pure model calculates the positions, the lens and the hit test, so the tests
   can check them. The labels, the chips and the cards are normal Bare elements. **Chosen.**
3. Bare boxes only for the marks in view, with a limit on their number, and a box shadow for the glow. This is
   the fallback when the canvas has a problem that the planner cannot solve.

Bare has no call for a line, a gradient or a path. This is the reason for the canvas.

**How to change a commit.**

1. `git rebase -i` with a script as the editor. It changes the work tree, it can stop on a conflict, it runs
   hooks, and it needs a clean work tree. Rejected.
2. Plumbing only: `git commit-tree` makes each commit again with the same tree, and `git update-ref` moves the
   branch. The edits of this design do not change a tree, so no conflict is possible, and the work tree and the
   index stay correct. **Chosen.**

**Where it shows.** The owner decided: the strip is between the command bar and the file list, and a button at
its top right opens the large view.

## The strip

The strip shows when the folder of the active tab is in a repository and `git.exe` is available. It does not
show in archives, remote folders, searches, Home and This PC. Its height is 56 px. In Normal it is a flat bar
with a hairline below it. In Liquid it is a glass capsule with a margin of 10 px.

From left to right:

| Part | Behaviour |
|---|---|
| Older arrow | Moves the range by 80% of its width to older commits |
| Range chip | "Past 6 months". A click opens a menu: Past week, Past month, Past 3 months, Past 6 months, Past year, All |
| Axis | The time axis with the date labels and the marks. It fills the free width |
| Now chip | "Now". A click moves the range so that the newest commit is at the right edge |
| Newer arrow | Moves the range by 80% of its width to newer commits |
| Expand button | Opens the large view. It is the last item, at the top right |

The default range is "Past 6 months". When that range has fewer than 5 commits, the default is "All".

### The axis

- A line of 1 px goes through the axis, 6 px below the centre. Its two ends fade out.
- Date labels are above the line (11 px, muted colour). The step between labels follows the zoom: hours, days,
  weeks, months or years. Two labels are never nearer than 72 px.
- Each commit is a mark on the line. A mark is a capsule (a rectangle with round ends), centred on the line.
- At rest a mark is 1.5 px wide. Its height is 8 px to 18 px, from the size of the commit:
  `8 + 10 * min(1, log2(1 + lines) / 12)`, where `lines` is insertions plus deletions.
- The colour of a mark is the colour of its author, at 80% opacity, with normal blend. Newer marks are above
  older marks. Only the glow, the bright line and the flash add their light. The first mockup added the light
  of the marks also: dense groups became white and lost the author colours.
- The sizes come after the commits (a second, slower `git log`). A mark starts at 8 px and grows to its height
  in 200 ms when its size arrives.

### Author colours

- The palette has 12 hues. Each hue has a value for the dark theme and a value for the light theme.
- The colour index of an author is a hash of the e-mail address in lower case, modulo 12.
- The commits of the owner (the e-mail of `git config user.email`) use the Windows accent colour.

### Special marks

| Mark | Look |
|---|---|
| HEAD | A ring of 1.5 px around the mark |
| Tag | A small diamond above the mark. The tag name shows below the line when there is space |
| Merge commit | A dot of 4 px in place of the capsule |
| Not pushed | The capsule is an outline, not filled. The line after the upstream commit is dotted |
| Now | A dot at the right end, after the newest commit. It shows the changes that are not committed |

The Now dot has the accent colour when the work tree has changes. It pulses three times after a change of the
status, then it stays still. With no changes it is a small muted dot.

### The lens (the Dock effect)

The lens makes the marks near the cursor larger and moves them apart. It has a strength `k` from 0 to 1.

- `k` goes to 1 in 140 ms (ease out) when the cursor comes on the axis. It goes to 0 in 220 ms when the cursor
  leaves. The centre of the lens is the x position of the cursor, with no delay.
- Radius `R` = 120 px. For a mark at distance `d` from the cursor, with `t = |d| / R` and `t < 1`:
  - Size: `g = exp(-(t * 2.2)^2)`. The height is `h * (1 + 2.0 * k * g)`. The width is `1.5 + 3.5 * k * g` px.
  - Position: `x' = cursor + sign(d) * R * f(t)`, where `f(t) = (m + 1) * t / (m * t + 1)` and `m = 6 * k`.
- Marks outside the radius do not move. The function `f` keeps the order of the marks, and it gives `f(1) = 1`,
  so there is no jump at the edge of the lens.
- The mark nearest to the cursor (in lens positions, within 14 px) is the focus mark. It has full opacity, and a
  soft glow in its colour (radius 12 px, 40% opacity).
- The line near the cursor is brighter: a gradient of 160 px in the accent colour, at 35% opacity times `k`.
- The lens can draw a mark outside the strip, 12 px above and below it at most. The Dock does the same.
- A date label within 60 px of the cursor fades to 30% opacity times `k`, so the tall marks stay clear.

With reduced motion, `k` changes at once and nothing pulses. With high contrast, the marks use the system text
colour, the focus mark uses the system highlight colour, and there is no glow.

### The peek card

The peek card shows the focus mark. It is a floating card (glass in Liquid), 300 px wide, 8 px below the strip,
with a small pointer to the mark.

```
 (AV)  Asha Rao                         2 days ago
 Sidebar: Recent as a section that opens and closes
 ddbfd6b  ·  4 files  ·  +120 −18  [▮▮▮▮▯]   Not pushed
```

- Row 1: the avatar (a circle of 24 px in the author colour, with the initials), the author name, and the age.
- Row 2: the subject of the commit, two lines at most.
- Row 3: the short hash, the number of files, the insertions and deletions with a bar of 5 parts, and chips
  for a tag and for "Not pushed".
- The card shows after the cursor stays for 60 ms. It fades in 90 ms. Between marks the card stays open and
  only its content changes. Its x position follows the mark with a stiff spring. It stays inside the panel.
- When more than one commit is within 2 px of the focus mark, the card says "4 commits here" and lists four
  subjects at most, with the line "Click or use the wheel to separate them".
- For the Now dot the card says, for example, "Not committed: 5 modified, 2 new".

### Input on the axis

| Input | Result |
|---|---|
| Wheel | Zooms the time range at the cursor, by 1.2 for each step, with a motion of 150 ms |
| Shift+wheel, horizontal wheel | Moves the range |
| Drag | Moves the range. It continues with inertia after the release |
| Double-click on an empty place | Zooms in by 2 at that place |
| Click on a mark | Selects the commit and opens the large view at it |
| Click on a group of marks | Zooms the range in 250 ms so that the group fills 60% of the axis width |
| Left, Right (axis has the focus) | Moves the focus mark to the older or newer commit |
| Enter | Opens the large view at the focus mark |
| Right-click on a mark | A menu: Open, Copy hash, Copy message, Edit message |
| Right-click on an empty place | A menu: the ranges, and "Hide the Git timeline" |

The zoom stops at the full history (out) and at one hour for the axis width (in).

## The large view

The large view is a panel in the centre of the window, 80% of its width and 80% of its height (880 by 560 px
at least). The window behind it gets a scrim of 45%. The strip grows into the panel: its rectangle moves to
the rectangle of the panel in 260 ms. The button at the top right of the panel, Esc, or a click on the scrim
closes it with the opposite motion.

```
+--------------------------------------------------------------------------------------------+
| Timeline   Conqueror   [main ↑2]   [Repository | This folder]   ● Asha ● Ben ● +3     [⤡] |
|  Nov 10          Nov 24            Dec 05          Dec 12          Dec 18                  |
| ◀ ──╂──┃──╂╂───────┃┃╂──╂───╂╂┃┃┃┃╂──╂───────╂──╂─────◆──╂╂──────────╂──┃───────────● Now ▶ |
|            (taller marks, and a faint area chart of the activity behind them)              |
+----------------------+----------------------+----------------------------------------------+
| (AV) Asha Rao        | 4 files  +120 −18    | src/ui_side.c                                |
| asha@example.com     |                      | @@ -210,7 +210,12 @@ static void recent(...)  |
| 17 Dec 2026, 14:03   | M src/ui_side.c  ▮▮▮ |  210  210    static void recent(void) {      |
| ddbfd6b [copy]       | M src/history.c  ▮   |  211       -     if (!open) return;          |
| [main] [Not pushed]  | A tests/test_rec ▮▮  |       211  +     if (!app.recent_open) {     |
|                      | M CLAUDE.md      ▮   |       212  +         draw_header();          |
| Sidebar: Recent as a |                      |                                              |
| section that opens   |                      |                                              |
| and closes       [✎] |                      |                                              |
|                      |                      |                                              |
| [Edit message]       |                      |                                              |
| [Edit author]        |                      |                                              |
| [Squash into prev.]  |                      |                                              |
| ← Older     Newer →  |                      |                                              |
+----------------------+----------------------+----------------------------------------------+
```

### The top band

- The title row: "Timeline", the name of the repository, the branch chip (as in the address bar), the scope
  switch, the author chips and the collapse button.
- The scope switch has "Repository" (all commits) and "This folder" (the commits that changed the folder of the
  tab). The default is "Repository".
- The author chips show the five authors with the most commits in the range. A click on a chip dims the marks
  of all other authors. A second click removes the filter.
- The axis is the same axis as in the strip, with more height: marks of 10 px to 34 px at rest, and 90 px at
  most in the lens. Behind the marks is a faint area chart of the commits for each time step.
- The selected commit keeps a ring and a thin vertical line down to the commit column.

### The commit column (320 px)

- The avatar (40 px), the author name, the e-mail (muted), and the author date with the age.
- A line for the committer, only when the committer is not the author.
- The full hash in a monospace font with a copy button, and chips for branches, tags and "Not pushed".
- The message: the subject (16 px, semibold) and the body (13 px).
- The actions: "Edit message", "Edit author", "Squash into previous", and "Older" and "Newer" to move.

### The files column (260 px)

- A header: "4 files changed", with the insertions and deletions.
- One row for each file: a dot with the colour of the Git column (added, modified, deleted, renamed), the file
  name, the folder in a muted colour, and a small bar for the insertions and deletions.
- A click selects the file. The first file is selected when the commit opens.
- A double-click closes the large view and selects the file in the tab, when the file is on disk.

### The diff pane

- The diff of the selected file in that commit (against the first parent), in unified form, as git gives it.
- It is a read-only `bare_editor` with a line highlighter, as the Compare document of the code editor is: a tint
  for added and removed lines, and a header line for each hunk. The hunk headers give the line numbers.
- A binary file shows "Binary file. No text diff."
- A diff of more than 5,000 lines shows the first 5,000 lines and a "Show all" button.
- No syntax colours and no marks inside a line in this version.

For the Now dot, the commit column shows "Not committed" and the files column shows the status of the work
tree. The diff is against HEAD. This view has no edit actions.

## Commit edits

### What the owner can change

| Edit | What changes |
|---|---|
| Edit message | The message of the commit |
| Edit author | The author name and the author e-mail |
| Squash into previous | The commit and its first parent become one commit, with a message that the owner edits |

"Edit message" changes the message block into a text field with the full message. The hint below the field is:
"Put the subject on the first line. Leave one empty line before the details." The buttons are "Save"
(Ctrl+Enter) and "Cancel" (Esc). "Edit author" does the same with two fields. A click on the pencil, a
double-click on the message, or F2 also starts the edit.

### How an edit runs

As built (task 3, `src/gitedit.c`): Conqueror makes the new commit objects itself, byte for byte, and writes them
with `git hash-object -t commit -w --no-filters`. Each hash that git gives must be the SHA-1 that Conqueror
calculated. This keeps all bytes of the later commits (also a CR or an old text encoding), which `commit-tree` with
environment variables can not do. The other steps are as below.

1. Read the commits from the edited commit to the tip of the branch (`git rev-list --topo-order --reverse`,
   on the ancestry path).
2. Make the edited commit again with `git commit-tree`: the same tree, the same parents, and the new message
   or author. The author date stays. The committer is the owner, and the committer date is the time of the edit.
3. Make each later commit again with `git commit-tree`: the same tree, the same message, the same author and
   committer fields, and the new parents.
4. Save the old tip as `refs/conqueror/undo/<number>`. Keep the last 20.
5. Move the branch with `git update-ref -m "conqueror: edit message" <branch> <new> <old>`. The `<old>` value
   makes git refuse the change when the branch moved in the meantime.

For a squash, step 2 makes one commit with the tree of the commit, the parents of its first parent, and the
message from the field. The trees of the later commits do not change.

The work tree and the index are never touched. The tree of the tip is the same before and after, so
`git status` gives the same result. No hooks run.

A test on a disposable repository proved this method on 2026-12-19 (git for Windows). The repository had a
merge after the edited commit, a staged file, a changed file and an untracked file. After the edit,
`git status --porcelain` had the same output, the tip had the same tree, and `git fsck` passed. An
`update-ref` with an old value that was not current failed, as it must. Undo gave the old tip.

Each `git commit-tree` gets the author and committer fields in the environment (`GIT_AUTHOR_NAME`,
`GIT_AUTHOR_EMAIL`, `GIT_AUTHOR_DATE`, and the three `GIT_COMMITTER_` variables, with the dates in raw form),
and the message from a file (`-F`). Read the old fields and the message byte for byte. Do not send a message
through a command line.

### When Conqueror refuses or warns

Conqueror refuses the edit, with the reason in the sheet, when:

- HEAD is detached, or the commit is not in the history of the current branch.
- A rebase, merge, cherry-pick, revert or bisect is in progress.
- The squash target is a merge commit, or the commit has no parent.

Conqueror shows a confirm sheet before the edit when one of these is true. The default button is "Cancel".

| Condition | Text in the sheet |
|---|---|
| The commit is in the upstream branch | "This commit is on origin/main. Other people can have it. After this change, a push needs force." |
| Other branches or tags contain the commit | "feature-x and v0.14 keep the old commit." |
| A commit in the range is signed | "3 commits lose their signature." |

When no condition is true (a commit that is not pushed), "Save" does the edit at once.

### After an edit

- The timeline reads the log again. The selection moves to the new commit.
- The marks from the edited commit to the tip flash one after the other (30 ms apart). This shows which
  commits have a new hash.
- A toast says "Message changed" with an "Undo" button. Ctrl+Z in the large view does the same.
- Undo moves the branch to the saved tip with `git update-ref` and the same check of the old value.

## Data and threads

- A worker thread runs `git log` for the repository of the active tab, as the status worker does. The UI thread
  owns the result. The watch of the repository that `git.c` has starts a new read after a change.
- Pass 1 (fast): hash, parents, author name, author e-mail, author time, committer time, subject and refs, for
  50,000 commits at most. The marks show after this pass.
- Pass 2 (slow): `--shortstat` for the commits in the visible range, in blocks. The mark heights follow.
- On demand: the full message, the list of files (`--numstat` and `--name-status`) and the patch of one file.
  The last 32 commits that the owner opened stay in a cache.
- "This folder" runs pass 1 again with the path of the folder.
- `git.c` can only run `git status` today. It gets one function that runs `git.exe` with a list of arguments and
  gives the output, with a time limit. The log, the diff and the edits all use it.
- The strip calls `bare_wake` only while `k` changes, a zoom or pan moves, or a pulse runs.

## Facts about the code that the design uses

- Reduced motion is `app_reduced_motion()`. The motion presets are `L.fast`, `L.ui`, `L.panel_anim`, `L.slide`.
- The strip goes in `ui_main()` of `src/ui_panels.c`, before `ui_folder(t)`. The peek card and the large view are
  absolute elements that `ui_overlays()` draws, so they are above the file list.
- The large view is a sheet for the key gate: add it to `app_sheet_open()` in `src/main.c`.
- A command has no "enabled" callback. Outside a repository, `:timeline` shows the toast "This folder is not in
  a Git repository."
- The text fields are `bare_input` (`.multiline = true` for the message).
- Another session changes the sidebar drag and drop now. Do not change `src/ui_side.c` for this feature.

## Commands, settings and saved state

- `:timeline` shows or hides the strip. `:timeline open` opens the large view. The View menu and the palette
  get both. The planner chooses a shortcut that is free.
- A setting "Show the Git timeline in repositories" in the Git or View section. It is on by default.
- Saved for each repository root: the range and the scope. Saved for the app: the setting.

## Appearances and accessibility

- Normal: a flat bar, the panel colours of the command bar, a radius of 8 px for the large view.
- Liquid: glass for the strip, the peek card and the large view, a radius of 14 px, and stronger glow.
- The axis is one element for a screen reader, with the role of a slider. Its value is the focus commit:
  "Asha Rao, 2 days ago, Sidebar: Recent as a section that opens and closes". Left and Right move it.
- All parts of the large view get the keyboard focus in order. Esc closes an edit first, then the view.

## Files (a proposal for the planner)

| File | Job |
|---|---|
| `src/gitlog.c`, `src/gitlog.h` | The log parsers, the time scale, the lens, the hit test, the label steps. Pure |
| `src/gitedit.c`, `src/gitedit.h` | The plan of an edit, its checks and its run through `plat_proc`. Pure but for the process |
| `src/ui_timeline.c`, `src/ui_timeline.h` | The strip, the peek card and the large view |
| `src/ui_gitdiff.c` | The files column and the diff pane |
| `tools/make_git_fixture.ps1` | A disposable repository: three authors, a merge, a tag, an upstream |
| `tests/test_gitlog.c`, `tests/test_gitedit.c` | The tests below |

## Tests

- `test_gitlog`: the parsers; the label steps; the lens keeps the order of the marks, has no jump at the
  radius, and is the identity for `k = 0`; the hit test finds the nearest mark.
- `test_gitedit`, on the fixture repository: after "Edit message" of a middle commit, each new commit has the
  tree of its old commit, `git status` has the same output, `git fsck` passes, and Undo gives the old tip. The
  same for a range with a merge, for "Edit author" and for a squash. The refusals each have one test.
- A Bare capture of the strip and of the large view in both appearances, and a short recording of the lens.
- A measure of the frame time with 5,000 marks, cursor on the axis.

## Left to the builder

- The exact palette of the 12 author hues, checked for contrast on both themes.
- The shortcut, and the names of the new platform functions if `plat_proc` does not have what the edits need.
- The order of the work. A good order is: the log model and the strip, the lens and the peek card, the large
  view with the diff, then the edits.
