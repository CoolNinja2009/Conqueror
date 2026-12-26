# Tasks

Shared task list for every assistant working on Conqueror. Read AGENTS.md first, then this file,
then HANDOFF.md.

## Who does what

| Agent | Takes | Never touches |
| --- | --- | --- |
| **claude** (Claude Code) | All UI: `src/ui_*.c`, `src/look.c`, layout, motion, Liquid/Normal appearance. Complex work: threading, Win32/COM, search integration, file operations, anything that can lose user data. Reviews every other agent's diff before it is kept. | — |
| **freebuff** (CLI) | Small, fully specified non-UI edits: test cases, fixture scripts, tools. One task at a time. | UI files, `src/fs.c`, `src/shell.c`, `CMakeLists.txt` |
| **gemini** (Antigravity) | Reading and research over large amounts of code or docs. Writes notes under `docs/notes/`. May write new tests when the task says so. | UI files, existing `src/` files |
| **deepseek** | Real engineering tasks: tests, core (non-UI) code with its tests, tools, and the documents that go with them. Claude reviews its diff. | UI files, `src/main.c`, `src/play/`, `cmake/`, the installer, unless the task names them |
| **chatgpt** (app) | Writing that needs no repo access: test plans, checklists, research summaries, wording. Output is pasted into the file the task names. | The repo directly |

Each agent's full instructions, and where to paste them, are in `docs/agents/` (`deepseek.md` for DeepSeek).

**2026-12-18 (owner):** gemini and freebuff are offline. claude takes their open tasks and does all of the work. A
task keeps its old tag. When claude starts it, claude marks it `[~]` and writes "(claude)" after the tag.

Rules for every agent:

- Do only the task you claimed. Touch only the files it names.
- Mark a task `[~]` with your name when you start, `[x]` when done, and write a short entry in HANDOFF.md.
- Do not change UI files, the build, or file-handling code unless the task is yours and says so.
- Build and run the tests after a code change (`cmake --build build-msvc --config Release`, then
  `ctest --test-dir build-msvc -C Release`). Say in HANDOFF.md if you could not.
- Work in disposable folders under `%TEMP%`. Never run against real user folders.
- Do not commit. The user commits after claude has reviewed the diff.

- [x] `[claude]` (Codex, owner request) Tree file actions and drag and drop.
  Files: src/app.h, src/ui_tools.c, src/ui_context.c, src/ui_commands.c, src/ui_dnd.c,
  src/ui_ops.c, src/ui_transfer.c, README.md, CLAUDE.md and HANDOFF.md.

- [x] `[claude]` (Codex, owner request) Tree disk usage view for local folders.
  Files: src/ui_tools.c, src/ui_context.c, src/ui_panels.c, src/ui_commands.c, src/ui_commands.h,
  CLAUDE.md, README.md and HANDOFF.md.

- [~] `[claude]` (Codex, owner request) Native Git overhaul. Track the phases in docs/notes/git-overhaul.md.
  Files: src/git.c, src/git.h, src/gitedit.c, src/gitedit.h, src/gitlog.c, src/gitlog.h, src/ui_timeline.c,
  src/ui_gitdiff.c, src/ui_gitdiff.h, src/ui_git.c, src/ui_commands.c, src/ui_commands.h,
  tests/test_git.c, tests/test_gitedit.c, tests/test_gitlog.c,
  docs/notes/git-overhaul.md, CLAUDE.md, HANDOFF.md.

- [x] `[claude]` (Codex, owner request) Reduce Git timeline motion, colour marks and open a separate commit copy with Back to latest.
  Files: src/gitlog.c, src/ui_timeline.c, src/ui_commands.c, src/ui_commands.h, tests/test_gitlog.c, CLAUDE.md, HANDOFF.md.

- [x] `[claude]` (Codex, owner request) Document and presentation previews with default-app opening. Files: src/doc_preview.c,
  src/doc_preview.h, src/doc_worker.c, src/plat/plat_doc_pdf.h, src/plat/win/apps/doc_pdf.c, src/ui_panels.c, src/main.c, CMakeLists.txt, cmake/sign_staged.cmake,
  README.md, THIRD_PARTIES.md, CLAUDE.md and HANDOFF.md.

## Milestone 1: Navigation (finishing)

- [x] `[freebuff]` **Address bar edge-case tests.** In `tests/test_addr.c` only, add cases for paths
  with `&` in the filename, paths with quotes and trailing spaces, `cmd /c` with an ampersand, and a UNC
  folder (`\\server\share\dir`). Follow the existing test style. Done when the new cases compile and
  `test_addr` passes. If a case fails, leave it in, mark it `// FAILS:` with the output, and do not
  change `src/addr.c`.
- [x] `[freebuff]` **Fixture variety.** Extend `tools/make_fixture.ps1` with an optional
  `-Variety` switch that also creates non-Latin names (Cyrillic, CJK, emoji), a hard link, a deeply
  nested chain (40 levels) and a read-only file. It must only write inside the target folder it is
  given. Done when running it twice in a fresh `%TEMP%` folder works without errors.
- [x] `[claude]` Check the navigation states against AGENTS.md: empty folder, nested folder, invalid
  path, Back and Up, with a capture and a short recording in both appearances.

## Milestone 2: Search (preparation)

- [x] `[gemini]` **goz research note.** goz is https://github.com/mustafaahci/goz (MIT, Rust, release
  v0.7.2). Read its source on GitHub, mainly `crates/goz-core` and `crates/goz-daemon`, plus `docs/USAGE.md`
  and `docs/DESIGN.md`. Don't install or run it. Write `docs/notes/goz.md` with:
  - the exact pipe name and who may connect to it;
  - every client message and reply: the `Hello`/`features` handshake, the query request with all its
    fields (query text, filters, sort keys, `want_*` flags, page size), the binary page layout with
    `iflags`, and the `Watch`/`Watching` frames;
  - paging (`more`, how to ask for the next page), and how ranking and sorting work across pages;
  - cancellation (closing the pipe; anything finer), and `generation`;
  - `volumes_incomplete`, `metadata_pending`, and what happens on journal loss, remount and a new drive
    letter;
  - how `gozd install` sets up the service, and what a standard user can do without it.
  Quote the file and line for each fact, and mark anything you couldn't confirm. No code changes.
- [x] `[gemini]` **ripgrep integration note.** Write `docs/notes/ripgrep.md`: the flags for
  JSON output, cancellation by killing the process, encoding handling, and how to limit to one folder
  tree. Include a sample `rg --json` output line.
- [x] `[chatgpt]` **Search test plan.** Write a test plan for milestone 2 from the "Search" and
  "Performance and release acceptance" sections of PRODUCT_SPEC.md (paste those sections into the
  chat). Cover correctness after create, move, rename, delete, journal loss and remount, plus 100
  representative queries for latency. The user saves it as `docs/notes/search-test-plan.md`.
- [x] `[claude]` Search core without an index: query syntax (`src/query.c`), a breadth-first search walker
  that reuses folder listings (`fs_search` in `src/fs.c`), ranking, the search UI, and `test_search`.
- [x] `[claude]` goz adapter: a persistent async client, 100-row pages, dropping replies to superseded
  queries. `docs/notes/goz.md` is in. (Folder searches use it; Ctrl+Shift+F still walks.)
- [x] `[claude]` Content search with ripgrep (follow `docs/notes/ripgrep.md`), with snippets in the results.
- [x] `[claude]` Content search: a way to include online-only files after asking, since reading them downloads them.
- [x] `[claude]` Ship rg.exe with the app: a pinned ripgrep release fetched by CMake, beside Conqueror.exe and in the installer.
- [x] `[claude]` Ctrl+Shift+F across configured locations, query examples in a search menu, and keeping the
  search when you come Back to it.
- [x] `[freebuff]` **Query edge-case tests.** In `tests/test_search.c` only, add query cases for non-Latin
  names, very long names, empty quotes `""`, a lone `-`, `ext:` with spaces and `size:` with decimals
  (`1.5mb`). Leave a failing case in with a `// FAILS:` comment and don't change `src/query.c`.
- [x] `[gemini]` **Check the search test plan against what shipped.** Read `docs/notes/search-test-plan.md`
  and the query syntax in README.md, and list in the plan which cases the current search (no index yet)
  can already be tested on and which wait for goz or ripgrep. No code changes.

## Milestone 3: Daily file operations (preparation)

- [x] `[chatgpt]` **File operation checklist.** From the "File management" and "Context actions"
  sections of PRODUCT_SPEC.md, write a release checklist of every case to test: collisions,
  cancellation, full disk, locked files, disconnected shares, partial failure and undo. The user saves
  it as `docs/notes/file-ops-checklist.md`.
- [x] `[gemini]` **SQLite schema draft.** Read the "Persistent state" row and the folder-view
  requirements in PRODUCT_SPEC.md and write `docs/notes/schema.md`: tables for settings, tabs,
  favorites, saved views (this folder / subfolders / all folders), transfer outcomes and watch history,
  with a migration-version table. A draft only; claude decides the final schema.
- [x] `[claude]` First file operations: New folder, Rename, Delete (Recycle Bin; Shift+Delete asks, then
  deletes permanently), through the Windows shell, with their UI.
- [x] `[claude]` Transfer engine, undo and clipboard (COM/OLE), and their UI.
- [x] `[claude]` Drag and drop: files from Explorer onto folders, the list, pinned folders and drives; dragging the
  selection inside the window and out to Explorer (`src/ui_dnd.c`).
- [x] `[claude]` Bulk rename with a before/after preview (core in `src/rename.c`, sheet in `src/ui_rename.c`).
- [x] `[claude]` Split view: two panes, each with its own location and history; commands act on the focused pane and
  a transfer across panes shows the destination first.
- [x] `[claude]` Share through the Windows share sheet where it's supported.
- [x] `[deepseek]` **Drop and transfer edge cases.** In `tests/test_transfer.c` only, add cases through `ops_transfer`:
  a folder moved into its own subfolder (`OPS_ITEM_INTO_ITSELF`, nothing changed on disk); a copy into the folder
  it's already in (the copy gets a free name, the original is untouched); a move into the folder it's already in
  (skipped, untouched); five files from three different folders moved into one folder in one job, two of them with
  a taken name and `OPS_KEEP_BOTH`; the same with `OPS_SKIP`; Cyrillic, CJK and emoji names moved and moved back.
  Fixtures only under `fixture_root`. Leave a failing case in with `// FAILS:` and the output; don't change `src/ops.c`.
- [x] `[deepseek]` **Bulk rename tests.** `src/rename.h` is in (`rename_plan`, `rename_apply`). Write
  `tests/test_rename.c` only, plus its line in the test list in `CMakeLists.txt`: the cases listed at the top of
  `src/rename.h`.
- [x] `[deepseek]` **Wording for drag and drop, bulk rename and split view.** Write `docs/notes/m3-wording.md`: the
  drag label at the pointer ("Move to Documents", "Copy to D:", "Can't go inside itself"), each drop refusal, the
  bulk rename sheet (find and replace, numbering, case, extension kept or changed, the preview's columns, a name
  that's taken or refused, and the toast after), and split view (opening and closing the second pane, the
  question before a transfer across panes, and which pane commands act on). Use the "File management" section of
  PRODUCT_SPEC.md and `docs/notes/file-ops-wording.md` for tone. Sentence case, no exclamation marks. Documents only.
- [x] `[deepseek]` **Manual test script for drag and drop and bulk rename.** Write `docs/notes/m3-manual-test.md`:
  numbered steps in a folder made by `tools/make_fixture.ps1 -Count 50 -Variety`, with the expected result of each,
  in both appearances: drag from Explorer onto a folder row, the list, a pinned folder and a drive (same drive
  moves, another drive copies, Ctrl copies, Shift moves); drag out to Explorer and the desktop; drag a folder onto
  itself; a drop with taken names; Esc during a drag; then bulk rename of 20 files with numbering and a taken name,
  and Undo. Documents only.
- [x] `[freebuff]` **Name and rename edge cases.** In `tests/test_ops.c` only, add cases for: `COM0` and `LPT0`,
  the superscript forms `COM¹` `COM²` `COM³` (U+00B9, U+00B2, U+00B3; Windows reserves these too), `CON.tar.gz`,
  a name of exactly 255 characters made into a real folder, an emoji name made into a folder and renamed back,
  renaming a folder to a name that differs only in case, renaming to a name taken by a folder, and `ops_free_name`
  when "New folder" through "New folder (5)" exist. Write fixtures only under `fixture_root`. Never call
  `ops_delete` with `recycle` true. Leave a failing case in with a `// FAILS:` comment and the output; don't change
  `src/ops.c`. Done when it builds and the other cases pass.
- [x] `[gemini]` **Transfer engine research note.** Write `docs/notes/transfer-engine.md` from Microsoft's docs
  (cite each page): IFileOperation's progress sink (`IFileOperationProgressSink`: which callbacks fire for copy, move
  and delete, and how to tell per-item success or failure), collision handling (`FOF_RENAMEONCOLLISION`,
  `FOFX_KEEPNEWERFILE`, and how to ask the user per conflict without the shell's dialog), cancellation, moves across
  volumes, long paths, `FOFX_ADDUNDORECORD` and what an app can and can't undo itself, `CopyFile2` with its progress
  callback as the alternative, and OLE drag and drop plus `CF_HDROP`/`Preferred DropEffect` on the clipboard for
  Cut/Copy/Paste with Explorer. Mark anything you couldn't confirm. Documents only.
- [x] `[chatgpt]` **Manual test script for the first file operations.** Write `docs/notes/file-ops-manual-test.md`:
  numbered steps a person follows in a disposable folder made by `tools/make_fixture.ps1 -Count 50 -Variety` to check
  New folder (Ctrl+Shift+N), Rename (F2) and Delete (Delete to the Recycle Bin, Shift+Delete permanently) as README.md's
  "File operations" section describes them, with the expected result of each step, in both appearances. Include a USB
  drive or other drive without a Recycle Bin for the too-big warning, a file held open by another app, and a
  read-only file. Documents only.
- [x] `[chatgpt]` **File operation wording.** Write `docs/notes/file-ops-wording.md`: the exact text of every
  message the file operations show, as a table (where it appears, title, body, buttons). Cover New folder
  and its name rules; Rename (empty name, characters Windows forbids: `\ / : * ? " < > |`, reserved names
  like CON or NUL, a name that's taken, a changed extension, a file that's open elsewhere); Delete to the
  Recycle Bin (one item, many, a folder, an item too big for the Bin); Shift+Delete permanent (one, many,
  "can't be undone"); access denied, a read-only or offline drive, a path that's too long; and the toast
  after each one ("Moved 3 items to the Recycle Bin", with Undo where Windows allows it). Keep it plain and
  short, sentence case, no exclamation marks, and say what to do next when something fails. Use
  `docs/notes/file-ops-checklist.md` and the "File management" section of PRODUCT_SPEC.md. Documents only.

## Saved state (SQLite), next up

Nothing persists between runs yet. Settings, pins, saved folder views, session restore and later watch history
all need this. `docs/notes/schema.md` is the draft. claude builds the core first. Every other task here waits
for it, except the two research and writing tasks.

Order: **S1** first, then S2 to S4 in any order. The tasks for other agents can start now or as soon as S1 is in.

- [x] `[claude]` **S1. Database core.** Bring in the SQLite amalgamation pinned by version and hash (how is the
  user's call: fetched by CMake or committed under `third_party/`). Add `src/db.c`/`src/db.h` in `splorer_core`.
  It opens `%LOCALAPPDATA%\Conqueror\state.db`, or the folder `CONQUEROR_STATE_DIR` names (tests and fixtures
  use that). It sets WAL and the pragmas, and applies migrations from `schema_migrations` in a transaction. One
  writer thread drains a queue, and the UI thread never waits on the disk. Writes are flushed on a clean exit. A
  file that won't open or is corrupt is moved aside, a fresh database is started, and the user is told once.
  Settings are typed key/value (`db_get_*`, `db_set_*`). Add a THIRD_PARTIES.md entry and the installer notice.
- [x] `[claude]` **S2. Settings and pins.** Load and save what `App` keeps now: appearance, theme, contrast and
  motion choices, clear glass, hidden items, preview, sidebar, column widths. Add pin and unpin for folders in the
  sidebar and in right-click menus, with reordering, into `favorites`. Known folders stay as defaults until
  the user changes the list.
- [x] `[claude]` **S3. Session restore and closed tabs.** Save tabs, their history (`Visit`), and the
  focused item and scroll position, behind a "Restore previous session" preference. Keep the closed-tab
  list (Ctrl+Shift+T) across restarts. A path that's gone opens its "not found" state, and the other
  restored tabs still open.
- [x] `[claude]` **S4. Saved folder views.** Remember sort, columns, widths and view mode per folder, with
  "This folder", "This folder and subfolders" and "All folders", using the lookup order in `schema.md`.
  Downloads must look the same opened from Home, from a drive path and from a restored tab.
- [x] `[claude]` **S5. Clear history controls.** Separate Clear buttons for recent locations, searches,
  closed tabs and (later) playback history and thumbnails. Clearing a cache never touches pins or watch
  history. Done with command history too; playback history and thumbnails join when they exist.
- [x] `[gemini]` **SQLite on Windows research note.** Write `docs/notes/sqlite.md` from sqlite.org (cite each
  page): the current stable release and how its amalgamation zip and SHA3-256 hash are published, the
  compile-time options recommended for an embedded app (`SQLITE_THREADSAFE`, `SQLITE_DQS=0`,
  `SQLITE_DEFAULT_WAL_SYNCHRONOUS`, `SQLITE_OMIT_DEPRECATED`, `SQLITE_DEFAULT_FOREIGN_KEYS` and others they
  list), threading modes and one writer with a separate read connection under WAL, opening a database whose
  path has non-Latin characters (UTF-8 to `sqlite3_open_v2`), what happens with WAL on network or redirected
  folders, `PRAGMA integrity_check` and `quick_check` cost, and how to detect and recover a corrupt file.
  Mark anything you couldn't confirm. Documents only.
- [x] `[chatgpt]` **Saved state wording and manual test.** Write `docs/notes/state-wording.md`. It needs the exact
  text for: the "Restore previous session" preference; the scope menu when saving a view ("This folder",
  "This folder and subfolders", "All folders", and resetting a folder to inherit); Pin and Unpin; each Clear
  button and what it says it keeps; the one-time notice when the settings file was damaged and a fresh one
  started; and a restored tab whose folder is gone. Then add numbered manual test steps for S2 to S4, including
  the spec's Downloads check (Home, drive path, restored tab after restart). Use the "Usability requirements"
  and "Implementation and dependencies" sections of PRODUCT_SPEC.md and `docs/notes/schema.md`. Sentence case,
  no exclamation marks. Documents only.
- [x] `[freebuff]` **More database tests.** S1 is in, and `tests/test_db.c` already covers first open, reopen,
  settings of each type with non-Latin text, a failing job, damaged, read-only and newer files. Add cases to
  `tests/test_db.c` only, each with its own state folder through `use_state_dir`, as the existing cases do:
  1,000 `db_post` jobs that each insert a row into a table one job creates (`CREATE TABLE IF NOT EXISTS
  scratch (n INTEGER)`), then `db_close`, reopen, and count 1,000 rows. 1,000 different setting keys
  survive a reopen. A `db_call` sees every `db_post` queued before it. Four threads calling `db_set_int` on
  their own keys 250 times each, then all 1,000 values are right after a reopen. A state folder name with
  Cyrillic, CJK and emoji opens with `DB_OK`. An empty (0-byte) `state.db` opens with `DB_OK`. A state folder
  path that is actually a file gives `DB_NOT_SAVED` and a non-empty `db_problem()`. Never point it at the real
  `%LOCALAPPDATA%`. Leave a failing case in with a `// FAILS:` comment and don't change `src/db.c`.

## Milestone 4: Media

The spec's "Video thumbnails and playback" section. Order: research and fixtures first, then claude builds watch
history (it's SQLite, so it can start now), posters, then the mpv adapter, then the VLC helper.

- [x] `[gemini]` **mpv IPC research note.** Write `docs/notes/mpv.md` from mpv's own manual (cite each page and
  section): starting mpv with `--input-ipc-server` on a named pipe on Windows and choosing a private pipe name; the
  JSON IPC protocol (commands, `request_id`, replies, async events); `observe_property` for `path`, `time-pos`,
  `duration`, `pause`, `eof-reached`; the `file-loaded`, `seek`, `playback-restart` and `end-file` events with every
  `reason`; how to seek only after the right file has loaded (`--start` versus a `seek` command); what happens to
  the pipe when mpv crashes or is killed; and which mpv build to ship (where Windows builds come from, their license,
  and the files needed). Mark anything you couldn't confirm. Documents only.
- [x] `[gemini]` **LibVLC research note.** Write `docs/notes/libvlc.md` from videolan.org and the LibVLC API docs:
  the current stable LibVLC major version and how its Windows SDK and runtime are published, the files and plugin
  folder a helper needs (and `plugins.dat`), the events for media changes, time changes and the end of playback,
  setting the start time, audio and subtitle track lists, fullscreen with an app's own window, and the LGPL
  obligations for shipping it. Mark anything you couldn't confirm. Documents only.
- [x] `[gemini]` **Thumbnail and poster research note.** Write `docs/notes/thumbnails.md` from Microsoft's docs and
  ffmpeg.org: `IShellItemImageFactory::GetImage` and `IThumbnailCache` flags, especially how to never download an
  online-only file (`SIIGBF_INCACHEONLY`, `WTS_INCACHEONLY` and the placeholder attributes); how long they can block;
  reading a video's duration from the property system (`System.Media.Duration`) without opening the file; and as the
  fallback, ffmpeg and ffprobe command lines for one poster frame and the duration, with timeouts, plus which FFmpeg
  build (LGPL or GPL) fits an AGPL app. Mark anything you couldn't confirm. Documents only.
- [x] `[freebuff]` **Media fixture script.** Write `tools/make_media_fixture.ps1` only. It takes `-Path` and an ffmpeg
  path (`-Ffmpeg`, or stops with a clear message when there's none) and makes, inside that folder only: short test
  videos made with ffmpeg's `testsrc` and `sine` sources of 5 s, 61 s and 5 min 30 s in mp4, mkv and webm; one with
  a Cyrillic and one with an emoji name; a 0-byte `.mp4`; a file of random bytes named `.mkv`; and a video in a
  10-level nested folder. It writes `expected.json` with each file's name and duration in seconds. Running it twice
  works. Done when it runs clean in a fresh `%TEMP%` folder.
- [x] `[chatgpt]` **Media wording and manual test.** Write `docs/notes/media-wording.md`: the text for Play, Resume
  and Start over, the progress label ("24 of 90 minutes", unknown duration, watched), Mark watched and Clear
  progress, Continue watching (heading and empty state), choosing mpv or VLC, a player that's missing or crashed,
  private playback, and the Clear playback history button. Then numbered manual test steps for the spec's "Media
  recovery" row and for resuming after a rename and a restart, in both appearances. Use the "Video thumbnails and
  playback" section of PRODUCT_SPEC.md. Sentence case, no exclamation marks. Documents only.
- [x] `[claude]` Watch history: the `watch_history` table (identity by volume and file ID, path and fingerprint as the
  fallback, session order), checkpoints, Mark watched, Clear progress, and its Clear button.
- [x] `[claude]` Posters and durations: Windows thumbnails for visible tiles, a bounded background queue that drops
  scrolled-away requests, the progress bar on video tiles.
- [x] `[claude]` Poster follow-ups: the ffmpeg fallback once `docs/notes/thumbnails.md` is in, decoding in a worker
  process with a timeout, and an optional Length column in Details.
- [x] `[claude]` mpv adapter; Play, Resume and Start over (tile hover, context menu, palette).
- [x] `[claude]` The VLC helper: ConquerorVLC.exe on LibVLC 3.0 with its own window, track menus, fullscreen and
  keys, sending mpv's IPC events; choosing mpv or VLC (palette, and the other player in the context menu).
- [x] `[claude]` Conqueror Player (`src/play`): libmpv in a window of our own with Bare's controls (seek-bar
  frames, chapters, A-B loop, tracks, speed, playlist, Up next, picture in picture, every mpv option, command and
  key), mpv's command line and IPC so Conqueror follows it like mpv.exe; scrubbing video tiles; the get-a-player
  sheet (default app, one-click winget mpv or VLC, Don't show again); the installer's Conqueror Player option.
- [x] `[claude]` Conqueror Player: anti-aliased controls over the video (a layered face window showing Bare's
  frames, `bare_window_frames`, in place of the jagged window region).
- [x] `[claude]` Conqueror Player follow-ups: check by hand with a real mouse the seek-bar frames, the options
  panel, the playlist menu, Up next, dragging and edge-resizing the window, dropping files, and scrubbing tiles
  (posted messages don't reach SDL, so captures only covered what my own window code handles). Done 2026-12-17:
  all of them checked with the real mouse; five faults found and fixed (see HANDOFF).
- [x] `[claude]` Conqueror Player: audio-only files show a visualiser, in step with mpv (owner request, 2026-12-17).
  Two styles: the ASCII spectrum of `..\Bare\examples\ascii.c`, more premium and with more options (a symmetric
  shape that starts and ends at zero, not lows on one side only), and a 3D particle visualiser in the NCS style
  (a ring spectrum with particles), ported from open-source code with a compatible license. No NCS logo.
  Done 2026-12-17: ASCII and Particles styles, a Visualiser tab, 3-hour file seeks in 45 to 62 ms; the measured numbers are in
  `docs/notes/player-visualiser.md`. Review fixes 2026-12-17: minimized 0.39% (ASCII) and 0.42% (Particles) of one
  core, pause with idle Off stops for the two styles, four 3-hour Particles runs kept a band of 6.0 MB or less (the
  rise is a one-time growth when the cursor first shows the seek-bar controls, not a growth from seeks).
- [x] `[owner]` Conqueror Player: the installer with the player option unticked. Done 2026-12-17 by claude, with
  the owner's consent and the real install's entries moved aside and put back: no Player files, 11.2 MB in place
  of 132.6 MB.
- [ ] `[owner]` Get-a-player sheet: decide what its mpv button installs. winget's `shinchiro.mpv` (0.42.0) is now
  a third-party Inno Setup repackage (github.com/0GMou/mpv2winget). It needs an administrator, installs to
  Program Files, and adds mpv to Open with for every audio and video type in HKLM. It registers no App Paths,
  PATH entry or winget link, so `player_find_mpv` doesn't find it after the install. The real winget install
  wasn't run for this reason. Then `[claude]` changes the sheet and its lookup to match.
- [x] `[claude]` Continue watching and sort by last watched; a way to choose mpv's path in the UI; check the mpv
  adapter against `docs/notes/mpv.md` and the VLC helper against `docs/notes/libvlc.md` once they're written
  (especially the LGPL notes for shipping `vlc/`, and whether a GPL plugin should be left out of it); the overlay
  strip in the helper's fullscreen was checked with a capture.
- [x] `[claude]` Conqueror Player: forward every key to mpv with mpv's Windows key names and modifiers (special
  keys, keypad with Num Lock on and off, punctuation, Ctrl/Alt/Shift, AltGr, media/browser keys, wheel modifiers
  and the mouse's Back/Forward buttons), so all default bindings and the user's `input.conf` bindings work.

## Milestone 5: Final product

The spec's delivery step 5: Liquid motion, accessibility, archives, folder sizes, installer, upgrade and uninstall,
then parity between appearances and a clean-machine test. Spec sections: "Bundled archive manager", "Folder sizes at a
glance", "Liquid and Normal appearance", "Performance and release acceptance", "Distribution" in "Implementation and
dependencies". Order: deepseek's research note and core pieces first (they unblock claude's archive and folder-size
work); claude starts with accessibility and motion, which need nothing from them.

- [x] `[deepseek]` **7-Zip research note.** Write `docs/notes/7zip.md` from 7-zip.org, the 7-Zip source package's own
  `DOC/` files and headers (cite each file): the current stable version and its source package; building `7z.dll`
  with MSVC x64 (which makefile, which formats it includes, and how `7z.dll` differs from `7za.dll` and `7zxa.dll`);
  the interfaces a host uses (`CreateObject`, `GetNumberOfFormats`, `IInArchive`, `IOutArchive`,
  `IArchiveOpenCallback`, `IArchiveExtractCallback`, `IArchiveUpdateCallback`, `ICryptoGetTextPassword` and
  `ICryptoGetTextPassword2`, `ISequentialOutStream`, `IArchiveOpenVolumeCallback` for split archives) with the order
  calls arrive in; how to read an entry's path, size, attributes, time, `kpidIsDir`, `kpidSymLink`/`kpidHardLink` and
  encrypted flag; how to cancel (`E_ABORT`); which update operations each format supports (add, rename, delete) for
  ZIP, 7z and tar; AES-256 for ZIP and 7z and 7z header encryption; what 7-Zip itself does about `..`, absolute paths
  and links when extracting; the license (LGPL parts, BSD parts, the unRAR restriction) and the files and notices to
  ship. Mark anything you couldn't confirm. Documents only.
- [x] `[deepseek]` **Archive path safety.** New `src/arcpath.h` and `src/arcpath.c`, new `tests/test_arcpath.c`;
  add `src/arcpath.c` to the `splorer_core` list and `arcpath` to the test list in `CMakeLists.txt` (those two lines
  only). Two functions:
  - `ArcPath arc_path_check(const wchar_t *entry, wchar_t *out, size_t cap)` turns an archive entry name into a
    safe relative path in `out` or refuses it. Accept `/` and `\` as separators and write `\`; drop empty and `.`
    components (`a//./b` becomes `a\b`). Refuse, each with its own `ArcPath` value: empty after that
    (`ARC_PATH_EMPTY`); a drive (`C:x`, `C:\x`), a leading separator, UNC or `\\?\`/`\\.\` (`ARC_PATH_ABSOLUTE`);
    any `..` component, even one that would stay inside (`ARC_PATH_TRAVERSAL`); any component that
    `ops_check_name` from `src/ops.h` refuses, which covers `:` streams, reserved device names, trailing dots and
    spaces and control characters (`ARC_PATH_BAD_NAME`, and put the `OpsName` reason in an optional out-parameter);
    a result longer than 32,000 characters or a `cap` too small (`ARC_PATH_TOO_LONG`). Don't call `ops.c` anything
    else and don't change it.
  - `bool arc_path_inside(const wchar_t *root, const wchar_t *rel)` checks, on disk, that `root\rel` stays inside
    `root`: open the deepest part of it that exists with `CreateFileW` and `FILE_FLAG_BACKUP_SEMANTICS`, take
    `GetFinalPathNameByHandleW` of it and of `root`, and compare them case-insensitively with a separator after the
    root (so `C:\out` doesn't contain `C:\outside`). This catches a junction an earlier entry planted.
  Tests, fixtures only under `fixture_root`: every refusal above with two or three spellings each (`..\x`, `a/../x`,
  `a\..`, `/x`, `\\server\s\x`, `C:x`, `con`, `CON.txt`, `com1 .zip`, `LPT¹`, `a:b`, `name.`, `name `, a tab);
  accepted names with Cyrillic, CJK, emoji, `...name`, `a..b`, a 250-character component; a junction inside the
  root pointing outside it (make it with `cmd /c mklink /J`, which needs no admin) gives `false` for a path through
  it and `true` for a sibling; a root given with and without a trailing `\`, and in different case.
- [x] `[deepseek]` **Folder size scanner.** New `src/dirsize.h` and `src/dirsize.c`, new `tests/test_dirsize.c`; add
  `src/dirsize.c` to `splorer_core` and `dirsize` to the test list in `CMakeLists.txt` (those two lines only). One
  function: `DirSizeStatus dirsize_scan(const wchar_t *root, volatile LONG *cancel, void (*progress)(const DirSize *,
  void *), void *ctx, DirSize *out)`, where `DirSize` holds `bytes`, `files`, `folders`, `skipped` (folders it couldn't
  read) and `complete` (true only when nothing was skipped or cancelled). Rules from the spec's "Folder sizes at a
  glance": logical size, the sum of each file's size from `FindFirstFileExW` (`FindExInfoBasic`,
  `FIND_FIRST_EX_LARGE_FETCH`) with no file ever opened, so online-only files are never downloaded; every named file
  counts, hard links included; never descend into a folder that is a reparse point (junctions, directory symlinks,
  mount points), and don't count it; an explicit stack rather than recursion, and `\\?\` paths so depth and length
  don't matter; a folder that gives access denied adds one to `skipped` and the scan goes on; `*cancel` checked at
  least every 1,000 entries; `progress` called at most every 100 ms with the running totals. Status values: OK,
  CANCELLED, NOT_FOUND, NOT_A_FOLDER, DENIED (the root itself). Tests, fixtures only under `fixture_root`: an empty
  folder (0 bytes, complete); a nested tree with known sizes including a 0-byte file; a junction cycle (`mklink /J`
  to an ancestor) finishes and isn't counted; a hard link (`CreateHardLinkW`) counted twice; a subfolder with a deny
  ACE for the current user (set with `SetNamedSecurityInfoW`, removed again before cleanup) gives `skipped == 1` and
  `complete == false` with the rest counted; cancel from inside `progress` gives CANCELLED; a path over 260
  characters; a missing root and a file as the root. Leave a failing case in with `// FAILS:`.
- [x] `[deepseek]` **Archive fixture script.** Write `tools/make_archive_fixture.ps1` only. It takes `-Path` and
  `-SevenZip` (path to `7z.exe`, or it stops with a clear message saying where to get 7-Zip) and makes, inside that
  folder only: a source tree (Cyrillic, CJK and emoji names, an empty folder, a 0-byte file, a 20 MB random file, a
  folder 10 levels deep); from it a ZIP, a 7z, a solid 7z, a tar.gz, a 7z with AES-256 and
  encrypted names and a ZIP with AES-256 (password `fixture-pass`), and a 7z split into 5 MB volumes; broken ones: a
  7z cut to half its length, the split 7z with its second volume missing, random bytes named `.zip`; unsafe ones,
  written with .NET's `System.IO.Compression.ZipArchive` so the entry names are exactly these: `..\evil.txt`,
  `a/../../evil.txt`, `C:\evil.txt`, `/evil.txt`, `CON.txt`, `a:stream.txt`, `name.` and two entries that differ
  only in case; and a tar with a symlink entry pointing to `../../outside` (its one header written by the script,
  no symlink privilege needed; 7-Zip makes everything else). It writes `expected.json` with each source file's relative path and SHA-256, and for
  each archive what should happen (opens, needs a password, broken, or which entries must be refused). Running it
  twice works. Done when it runs clean in a fresh `%TEMP%` folder.
- [x] `[deepseek]` **Installer upgrade checks.** In `tools/test_installer.ps1` only: check `rg.exe` and
  `licenses\ripgrep\` are installed and gone after uninstall; then an optional `-Older <setup.exe>`: install the
  older setup into the same test folder, put a user file in it, install the newer one over it, and check the
  Uninstall key's `DisplayVersion` is the newer one, the user file is kept, and any file the older install had that
  the newer one doesn't ship is gone (this one is expected to fail until claude's installer follow-up lands: print
  it as `KNOWN FAIL` and don't count it in the exit code). Keep the refusal to run when a real Conqueror install
  exists. Say in HANDOFF.md which two setups you ran it with.
- [x] `[deepseek]` **Milestone 5 wording and manual test.** Write `docs/notes/m5-wording.md`: the archive manager's
  text (Quick ZIP, Quick 7z, Compress… sheet with its fields and the encrypted-ZIP compatibility note, the password
  prompt and a wrong password, a broken or incomplete archive, entries refused as unsafe, extract conflicts, the
  capability table's "can't do this with a RAR" style explanations, the job in the transfer panel) and folder sizes
  (Calculating, cached, "At least 4.2 GB" with the skipped count, unavailable, the tooltip, Calculate now,
  Recalculate, the setting). Then `docs/notes/m5-manual-test.md`: numbered steps with expected results, in both
  appearances, for keyboard-only use, Narrator (selection, renames, dialogs, the transfer panel), high contrast,
  100/150/200% scaling and a DPI change while open, reduced motion and the manual motion setting; switching
  appearance during playback and during a copy; and a clean-machine run in Windows Sandbox as a standard user and
  as a second account on a shared PC: install, archive round trip, upgrade from 0.2.0, uninstall. Use the spec
  sections named at the top of this milestone. Sentence case, no exclamation marks. Documents only.
- [x] `[claude]` Accessibility, part 1: the UI Automation provider in Bare (`.a11y` roles, names and states,
  `bare_announce`, Invoke/Value/Toggle/SelectionItem/Selection/ExpandCollapse/RangeValue, focus and change events,
  screen-reader actions as next-frame clicks), and Conqueror's window buttons, tabs, navigation, breadcrumbs, address
  and search fields, sidebar, file rows and tiles, dock, menus, sheets and toasts.
- [x] `[claude]` Accessibility, part 2: Details column headers with sort state and Grid/Table patterns, cells;
  `ItemContainer`/`VirtualizedItem` so a screen reader reaches rows that aren't declared; ScrollItem; dialogs named
  by their title; Home (both appearances), the palette's results, the preview pane, the transfer panel and its
  progress bar, the sheets' fields, the rename preview; Conqueror Player's controls, menus, seek bar, volume and its
  mpv options panel.
- [ ] `[claude]` Accessibility, part 3: high contrast (Bare reports the system's high-contrast mode and colours;
  Conqueror draws both appearances from them, with focus rings that always show); setting a slider's value from a
  screen reader; then the keyboard-only, Narrator and high-contrast passes in both appearances
  (`docs/notes/m5-manual-test.md`) and an Accessibility Insights FastPass on every screen. The Narrator and
  FastPass runs need the owner at the machine. Done 2026-12-16: high contrast, the focus ring, Tab inside dialogs,
  the slider value and the scripted keyboard pass (`docs/notes/m5-a11y-keyboard-pass.md`). Done 2026-12-17: the
  FastPass automated checks (Axe.Windows) on 15 screens with 0 errors, after three fixes (the Text pattern for
  edits, "selection required" on tab lists, distinct names for the Clear history buttons; see
  `docs/notes/accessibility.md`). The Narrator run, 2026-12-17: the palette, search, Settings, the file table and
  Rename read correctly (`docs/notes/accessibility.md`). Left: the two Narrator findings below; a slider value
  set by Narrator; a real contrast theme and the Player in it stay with the owner.
- [x] `[claude]` Narrator findings: (1) file rows say "read-only" (their Value pattern); (2) Conqueror Player:
  Tab doesn't reach the controls and Volume, and a window under 560 pixels hides Volume. Done 2026-12-17: rows
  give their details as item status; the Player's controls take the focus, and a narrow Player has Volume in the
  Audio track menu. Checked through UI Automation, posted keys and Axe.Windows.
- [ ] `[owner]` Narrator check of these fixes: a file row without "read-only", and the Player's Volume set with
  Tab and the arrow keys while Narrator runs. It needs the PC for about 5 minutes.
- [x] `[claude]` Liquid motion: one motion system for every interaction (feedback 90–140 ms, panels 160–240 ms,
  retargeting from the current position, menus emerging from their control, no animation inherited by recycled
  rows), opaque surfaces and a manual motion setting, redraw only while something moves; measured frame times.
  Done 2026-12-16 (`docs/notes/m5-motion.md`). The release pass measures a Release build at 150% and 200%.
- [x] `[claude]` Folder sizes (after deepseek's scanner): the bounded background queue for visible local folders,
  the SQLite cache by volume and folder ID, invalidation from the folder watcher (both parents of a move), the Size
  column and tile line, the states and tooltip, Calculate now and Recalculate, the setting, selection totals with
  overlapping roots counted once. Done 2026-12-16. The owner must still do these checks at the machine: Narrator
  reads the size states and the tooltip; a real network share, a removable drive and a OneDrive folder stay empty
  until Calculate now, and a drive removed during a calculation gives Unavailable.
- [x] `[claude]` Archive engine (after the 7-Zip note): pinned 7-Zip source built into `7z.dll` by CMake, a worker
  process with a small C++ adapter and a narrow C ABI, passwords over the private pipe only; list, test and extract
  with `arc_path_check`/`arc_path_inside` before and during writes and a byte limit; create and update through a
  sibling temporary archive that is verified before it replaces the original; split volumes staged together.
  Done (2026-12-16): `src/arc/` (adapter, engine, journal, worker, protocol), `src/arc.h` host API,
  `ConquerorArc.exe`, tests `arcengine` and `arc`. The call to `arc_recover` at start is for the archive UI task.
- [x] `[claude]` Archive UI: an archive opens as a tab (browse, filter, preview, extract selected or all, add by paste
  or drop, rename, delete where the format allows), Quick ZIP / Quick 7z / Compress…, the password prompt, conflicts,
  jobs in the transfer panel; opt-in archive associations in the installer; the capability table in README.
  Part 1 done (2026-12-16): archive tabs (browse, filter, open an entry), Extract all and Extract selected, Test
  integrity, Quick ZIP and Quick 7z, the password prompt, conflicts, jobs in the transfer panel. Part 2 done
  (2026-12-16): Compress… sheet, add by Add files…, paste or drop, rename, delete, preview of entries, installer
  associations, README capability table. Drag out of an archive moved to the item below.
- [x] `[claude]` Archive follow-ups: drag out of an archive (a data object with delayed rendering, so the drop
  target gets the files when it asks for them); Method, Dictionary and Save preset… in the Compress… sheet (the
  engine needs fields for them first); the Some items changed check before compression. Done 2026-12-17.
- [x] `[claude]` Installer follow-ups: remove files an older version had but a newer one drops, and sign the
  installer and the app. Done 2026-12-17: an update runs the earlier uninstaller in place; signing is opt-in with
  `SPLORER_SIGN_SHA1`.
- [ ] `[owner]` Installer, owner items: sign a release with the real certificate (`-DSPLORER_SIGN_SHA1`) and check
  the signatures in the files' Properties. Done 2026-12-17 by claude: `tools/test_installer.ps1` on the new setup,
  34 checks, 0 failed (the real install's entries moved aside and put back). `-Older` wasn't run: there is no
  older setup with a different file list.
- [x] `[claude]` Installer: the opt-in elevated search service for goz (`gozd install`, see `docs/notes/goz.md`
  section 6). Done 2026-12-17: the wizard's *Fast search service (goz)* option (off by default) and the
  uninstaller's question; Conqueror uses goz while the setting is unchanged and the service is installed.
  Checked on this PC with the owner's consent: install, the prompt, a search "from the index", uninstall.
- [x] `[claude]` Release pass: feature parity between appearances (same folder, selection and window size captured
  in both, light and dark, 100/150/200%) and the spec's performance table measured and written down. Results and
  the list of owner items are in `docs/notes/m5-release-pass.md`.
- [ ] `[owner]` Release pass, owner items: the clean-machine run from `docs/notes/m5-manual-test.md`, media
  recovery, the goz one-million-name search, Narrator, and the measurements again on the 16 GB reference
  computer. (FastPass's automated checks: done 2026-12-17.)
- [x] `[claude]` Start time: a warm start took 301–339 ms to the first frame, just over the 300 ms aim. It is now
  242–272 ms (see `docs/notes/m5-release-pass.md`).

## Milestones 6 to 18 (after milestone 5)

The spec's sections "Cross-platform (macOS last)", from "Bare commands in the address bar" to "Open and Save dialogs of other apps", and its delivery sequence. Don't claim
any task here until milestones 1 to 5 have met their exit criteria. Research tasks may be claimed earlier only if the
user says so.

### Milestone 6: Platform layer

Conqueror keeps all Windows code behind one platform interface, so that later milestones write portable code and
the macOS port (milestone 17) adds a second implementation only. Spec section: "Cross-platform (macOS last)". This
milestone adds no features and changes no behaviour on Windows.

- [x] `[gemini]` **macOS port note.** Write `docs/notes/macos-port.md`. List each Win32, COM and Shell call in `src/`
  by subsystem (enumeration, file identity, the folder watcher, file operations, Recycle Bin, clipboard, drag and
  drop, shell menus, thumbnails, search, players, the installer). For each one, give the macOS equivalent (for
  example `getattrlistbulk`, `FSEvents`, `copyfile`/`clonefile`, `NSFileManager trashItemAtURL`, `NSPasteboard`,
  `QLThumbnailGenerator`, Launch Services, `NSAccessibility`) and the features that have no equivalent. Include the
  privacy rules (TCC, Full Disk Access) and security-scoped bookmarks. Cite Apple's documentation. Documents only.
- [x] `[claude]` **Platform layer.** Put each Windows call of Conqueror behind a small C interface in `src/plat/`
  (paths, enumeration, file identity, the folder watcher, file operations, trash, clipboard, drag and drop, shell
  actions, thumbnails, process and pipe IPC). Paths stay UTF-16 on Windows; the interface must also permit UTF-8
  paths. Windows is the only implementation in this milestone. Move one subsystem at a time, and pass ctest after
  each one.
- [x] `[deepseek]` **Platform layer tests.** New `tests/test_plat.c`: each interface function against fixtures under
  `fixture_root` (Unicode names, long paths, junctions, hard links, a denied folder, a missing path). The tests use
  only the interface, so they can run on macOS later. Leave failing cases in with `// FAILS:`.
- [x] `[claude]` **Use the layer in new code.** Add a rule to AGENTS.md: code outside `src/plat/` must not call
  Win32, COM or Shell APIs directly. Add a check to the build that finds such calls outside `src/plat/`.

Exit when no file outside `src/plat/` calls Win32, COM or Shell APIs, the build check passes, and the Windows build,
the tests and the milestone 1 to 5 checks give the same results as before.

### Milestone 7: Commands

- [x] `[claude]` The command registry (name, subcommands, typed arguments, help, whether it changes files) and moving
  every existing menu and palette action onto it.
- [x] `[claude]` The `:` dropdown in the address bar: commands, subcommands, argument hints, completion from the
  folder, peers and clipboard, `:help`, Ctrl+R history, `{sel}` `{dir}` `{clip}` placeholders and multi-command review.
- [x] `[freebuff]` **Command parser tests.** In a new `tests/test_commands.c`: `:` commands next to existing paths
  and programs with the same name (an `edit.exe` on PATH, a folder named `:edit`), quoting, placeholders, and text
  that must never execute on completion. Leave failing cases in with `// FAILS:`.

### Milestone 8: Remote locations

Remote locations and the network are Rust, in `ConquerorRemote.exe` (see the spec's Implementation and
dependencies). No `unsafe` outside its Windows-API module.

- [ ] `[gemini]` **Remote backends research note.** Write `docs/notes/remote.md` on the Rust crates: `russh` and
  `russh-sftp` (resume, permissions, host-key checks), `suppaftp`, WebDAV over `reqwest` with `rustls`, `object_store`
  versus the AWS SDK for S3-compatible storage, Windows Portable Devices through the `windows` crate, and what `adb`
  offers over MTP. Maintenance state, `unsafe` use and license of each. Documents only.
- [x] `[claude]` The Rust remote process and its pipe protocol: versioned, length-prefixed messages, start on first
  use, restart after a crash with remote tabs shown offline; the C client side in the app; `cargo audit`, `cargo
  deny` and the Rust build in CMake.
- [x] `[claude]` Backend interface in the file-operation layer, then SFTP, FTP, WebDAV, S3, unmapped SMB, MTP and ADB
  backends in the Rust process; Credential Manager; offline listings; `:connect` and the sidebar's Network section.
  Also done: the sidebar's device list, name search in remote folders, S3 uploads over 5 GB, one password for each
  user of a server, saved sidebar servers, New folder and Rename off the UI thread. The SFTP, FTP, WebDAV, S3 and
  adb backends have only unit tests: they need the remote fixture script or a phone to test against. MTP was read
  on a real device. See `docs/notes/remote-protocol.md`.
- [ ] `[freebuff]` **Remote fixture script.** `tools/make_remote_fixture.ps1` only: starts local test servers (SFTP,
  FTP, WebDAV, an S3-compatible one) on loopback with throwaway credentials and a copy of the media fixture.

### Milestone 9: Conqueror network

- [ ] `[gemini]` **Network research note.** Write `docs/notes/network.md`: the LocalSend protocol v2, Noise XX with
  `snow`, the RustCrypto crates the spec names and whether they are audited, CPace and `spake2` crates, Windows DNS-SD
  APIs and Windows Hello for unlocking a key through the `windows` crate. Documents only.
- [ ] `[chatgpt]` **Network wording and threat model.** Write `docs/notes/network-wording.md`: setup screens
  (username, password, visibility, the no-recovery warning), pairing, key-change warnings, accept and decline, and a
  threat model listing each attacker on the same network and what stops them. Documents only.
- [x] `[claude]` Setup: username, password, Argon2id-encrypted identity key per Windows user, Windows Hello unlock,
  password re-check for sensitive changes, recovery file. Nothing listens or announces before setup. An owner check
  is open: Windows Hello was not tested with a real user. See `docs/notes/network-protocol.md`.
- [x] `[claude]` Discovery, pairing with matching emoji or digits, key-change warnings, Noise XX sessions, encrypted
  and resumable chunked quick send, `:send`, Mark-of-the-Web, firewall rule in the installer.
  Done: all of it, with UDP multicast and DNS-SD discovery, six digits for pairing, folders in a quick send, a drop
  of files on a computer in the sidebar, and the license notices of the Rust crates in the installer. Not tested:
  discovery and sends between two real computers. See `docs/notes/network-protocol.md`.
- [x] `[claude]` Shared folders as tabs with per-peer permissions; guest codes with a PAKE; clipboard and
  watch-progress sync; streaming a peer's video.
  Done: `peer://` tabs, read or read-and-change permissions for each computer, 9-digit guest codes with SPAKE2,
  clipboard text and watch-progress sync, and a local stream for the player. Not tested: between two real
  computers. See `docs/notes/network-protocol.md`.
- [x] `[claude]` Commands on peers with an allowlist, automation across machines, peer remotes without credentials,
  LocalSend compatibility switch. Internet relay last and optional.
  Done: `:on COMPUTER COMMAND` and `COMMAND @COMPUTER` with an allowlist for each computer, `:on` in rules, shares
  of remote locations (the owner's credentials stay on the owner's computer), "Add by address" for VPNs, and a
  LocalSend v2 receiver. Not done: the internet relay (optional). Not tested: between two real computers and with
  a real LocalSend app.
- [ ] `[freebuff]` **Protocol fuzz harness.** `cargo fuzz` targets for the network message parser, the pipe
  protocol and each backend's listing parser once they exist, plus a C fuzz test for the app's side of the pipe.

### Milestone 10: Code editor

- [x] `[claude]` Bare text editor in the preview pane and `:coder`: tree-sitter highlighting, PCRE2 find and replace
  in the file and the folder, go to line and symbol, undo, wrap, indentation, brackets, minimap, tabs, hex view.
- [x] `[claude]` Safe saving: preserved encoding, BOM and line endings, `ReplaceFileW` atomic save, external-change
  detection, large-file mode.
  Done: steps 1 to 6 of `docs/plans/m10-safe-saving.md` and the review fixes (see HANDOFF.md). The symbol picker
  collects over frames (8 ms each). The save replaces the file with one POSIX rename (`ReplaceFileW` is not
  atomic). The save stays on the UI thread, as the plan says. Owner checks: Narrator, a network drive, an ANSI
  code page.
- [x] `[claude]` **Encoding fixtures.** (freebuff's task; the owner gave it to claude) `tools/make_text_fixture.ps1` only: UTF-8 with and without BOM, UTF-16 LE and
  BE, ANSI, mixed line endings, a 500 MB file, a binary file named `.txt`, non-Latin names.
- [x] `[claude]` Editor preview for all text files (owner request, 2026-12-17): every text file shows the code
  editor in the preview pane, not the large icon. This includes unknown extensions, names without an extension
  (`LICENSE`, `Makefile`), dot files and the time while the file loads. Binary files keep the classic preview.

### Milestone 11: Automation

- [x] `[claude]` **Automation examples.** (chatgpt's task; the owner gave it to claude) Write `docs/notes/automation-examples.md`: 20 rules people would actually
  use, in the spec's YAML format, with what each does. Documents only.
- [x] `[claude]` Rules engine: libyaml rules, triggers (folder, schedule, hotkey, context menu, download finished,
  received transfer, peer online), conditions, actions as registry commands, dry run, journal and run log, pause.
- [x] `[claude]` Lua 5.4 scripts on the registry with a time limit; rules from downloads, archives or peers stay
  disabled until reviewed.

### Milestone 12: Download manager

- [x] `[claude]` (Codex, owner request) Download into the current folder and expand queue actions, context menu,
  filtering and keyboard controls. Reveal folders when navigating from tools.
  Files: src/ui_download.c, src/ui_commands.c, src/ui_commands.h, src/app.h, src/main.c, src/tabs.c, src/ui_tools.c.

- [ ] `[gemini]` **Downloader research note.** Write `docs/notes/downloads.md`: aria2 JSON-RPC (methods, notifications,
  the stats the graphs need), yt-dlp's options and progress output, winget package names, and licenses. Documents only.
- [x] `[claude]` `:download` with aria2 and yt-dlp as child processes, page scanning for other links, Mark-of-the-Web,
  automation and peer hooks. (2026-12-18: done. A file download through aria2 is tested live; torrents and magnet
  links are not.)
- [~] `[claude]` The download window (`:download ui show`): list, detail pane with files, trackers and peers, speed
  graphs, limits, queue and schedule. (2026-12-18: done; the Peers and Trackers pages need a torrent and are not
  tested live.)

### Milestone 13: Video editor

- [x] `[claude]` `:edit` with a timeline on the player's seek-bar frames: trim, split, cut and paste on one track,
  join, filters, compression presets, stream copy on keyframes or frame-accurate re-encode.
- [x] `[claude]` Background export with progress and cancel, never overwriting the original, no partial file on
  failure; the ffmpeg build's notices.
- [x] `[claude]` Hardware export (owner request, 2026-12-17): GPU encoders of the bundled ffmpeg (NVENC, Quick Sync,
  AMF, D3D12, Media Foundation) for H.264, HEVC and AV1, found by a test encode, with a fall back to the software
  encoder and GPU decode where it helps.

### Milestone 14: Explorer replacement and power tools

- [x] `[gemini]` (claude) **Default file manager research note.** Write `docs/notes/default-fm.md`: the HKCU keys that make
  folder, drive and Win+E opens go to another app on Windows 10 and 11 (`Directory`, `Drive`, `Folder` shell verbs, the
  Home and This PC CLSIDs), which shell namespaces must still go to Explorer, what Windows updates have reset, how
  `SHOpenFolderAndSelectItems` and `explorer.exe /select,` behave, and what Files, Directory Opus and XYplorer do (cite
  their docs and issues). Mark anything you couldn't confirm. Documents only. (2026-12-18: done by claude.)
- [x] `[claude]` Default file manager: the launcher with Explorer fallback, the opt-in setting (per user, or every
  user when elevated) and its one-click undo, catching new Explorer windows through `ShellWindows` (measure how long
  the Explorer window flashes), uninstaller cleanup, detecting a reset association, the tray option, and the dialog-jump hotkey. (2026-12-18: built and tested with the private registry
  copy of the Claude app. Setup turns it on (owner's request), and Conqueror asks at most two times. Done:
  the live test in the session of the owner passed. Open: the selection of `SHOpenFolderAndSelectItems`. See
  `docs/plans/m14-default-fm.md`.)
- [x] `[claude]` Folder compare and sync with a preview, through the transfer engine and undo; the duplicate finder;
  the disk space map on the folder-size scanner. (2026-12-18: done. See `docs/plans/m14-compare.md`.)
- [x] `[claude]` Tags and color labels by file ID, the `tag:` filter, smart folders in the sidebar, filter-in-folder
  and column quick filters. (2026-12-18: done. See `docs/plans/m14-tags.md`.)
- [x] `[claude]` Quick look (Space) with preview handlers, images, PDF, fonts, audio and archives; EXIF/ID3 editing;
  batch image convert and resize. (2026-12-18: done. See `docs/plans/m14-quick-look.md`.)
- [x] `[claude]` Git status column and branch in the address bar; the ConPTY terminal pane; hashes in Properties.
  (2026-12-18: done. See `docs/plans/m14-git-terminal.md`. The hashes are in a Hashes sheet: Properties is a Windows
  dialog.)
- [x] `[claude]` **Git timeline 1: the strip.** The log model (`src/gitlog.c`), a general run of `git.exe` in `src/git.c`,
  the strip between the command bar and the file list, the lens (the Dock effect), the peek card, the axis input,
  `:timeline`, the setting and the saved range. Design: `docs/superpowers/specs/2026-12-19-git-timeline-design.md`.
- [x] `[claude]` **Git timeline 2: the large view.** The panel of 80% of the window that the strip grows into, the top
  band with the scope switch and the author chips, the commit column, the files column and the diff pane. Same design.
- [x] `[claude]` **Git timeline 3: commit edits.** "Edit message", "Edit author" and "Squash into previous" with
  `git commit-tree` and `git update-ref` only (`src/gitedit.c`), the refusals, the confirm sheet, the flash and Undo.
  Same design.
- [~] `[claude]` Locked-file processes through the Restart Manager, Previous Versions, the Recycle Bin view,
  per-operation elevation, cloud file states. (2026-12-18: done and recorded. See `docs/plans/m14-locked-files.md`.
  Open: a live check of the UAC prompt and of `:keep` and `:free` in a cloud folder. Both need the owner.)
- [x] `[claude]` Workspaces, the plugin API on the command registry, portable mode. (2026-12-18: done and recorded.
  See `docs/plans/m14-workspaces.md`. Open: a run from a real USB drive in portable mode.)
- [x] `[freebuff]` (claude) **Compare and duplicate fixtures.** `tools/make_compare_fixture.ps1` only: two folder trees under
  the given path with known differences (added, removed, newer, same size different content, renamed, hard links,
  non-Latin names) and duplicate sets, plus `expected.json`. Running it twice works. (2026-12-18: done by claude.)

### Milestone 15: Theme switcher and Theme SDK

- [~] `[claude]` The Appearance page (preview, import, apply, export, named variants, live switching that keeps tabs,
  selection, focus and jobs), the versioned theme package format with its schema, validation and last-working
  fallback, and the Theme SDK's component and command reference with starter themes.
  (2026-12-22: works, with 4 starter themes and `docs/theme-sdk/`. Not in it: component templates of an author, and themes for
  ConquerorPlayer. The design is in `docs/plans/m15-themes.md`.)
- [x] `[claude]` (Codex) **Nexus, the third built-in theme** (the user's reference: `docs/design/nexus-reference.webp`).
  Dark neon glass over a deep navy-to-teal backdrop. Tabs read as workspaces with an icon each; the breadcrumb is a
  line of glowing nodes; a large rounded search field with a violet outline. Left: a storage card (no heading, the owner removed it) (a ring
  gauge of the current drive, a read/write sparkline, other drives as small rings) above dynamic filter tag chips,
  and a slim icon rail (home, workspaces, pins, cloud, git, history). Centre: "Folders" as large
  colour-coded glowing folder tiles with a symbol per kind (design, code, media, 3D, audio, docs) and item counts,
  then "Files" as cards with live previews (code, image, JSON, Markdown, waveform, archive). Right: a
  tilted "Inspect" panel with a code preview, size, lines, last edit, git branch, an activity sparkline, tags, and
  Launch in VS Code, Diff changes and Share. Bottom: a floating command dock (Add, Cut, Copy, Delete, Sort, Matrix
  view, Terminal, Settings) over a status strip (items, selection, free space, git sync). Built on the Theme SDK
  as a complete theme, so it starts after the task above and needs the code preview (milestone 10), tags, git
  status and the terminal pane (milestone 14) and the Conqueror network for Share (milestone 9). Where one of those
  isn't there, the theme hides that control rather than showing a dead one.
  (2026-12-19, Codex: the owner requested Nexus before the SDK. The built-in style works now.
  See HANDOFF.md for the remaining work.)
  (2026-12-22: done as a theme file, with the drive graph, icon rail, waveforms, archive cards, sloped Inspect and commit graph.)

### Milestone 16: Cleaner

Owner request, 2026-12-18. Spec section: "Cleaner". The design is in `docs/plans/m16-cleaner.md`. Owner decisions
of the same day: the ranker is a hybrid of a neural network and a tree model, and the Cleaner is a separate,
lightweight command-line tool in one program file (Go). Conqueror builds its UI over the tool after it works alone. The ranker only sorts and explains. It
never removes an item, and it never marks an item Safe by itself.

Part A is done in the separate project, not in this repository.

- [x] `[owner]` Decide the name and the folder of the Cleaner project. (2026-12-18: Ravager, in `..\Ravager`, in Go.
  Its design and its sequence of work are in `..\Ravager\DESIGN.md`.)
- [x] `[claude]` **Cleaner research note.** The licenses and rule formats of BleachBit (CleanerML), winapp2.ini,
  kondo, npkill, Czkawka and Bulk Crap Uninstaller, what we can bundle, and the cache, model and session locations
  of the AI tools on Windows. Mark each item that you did not confirm. Documents only. (2026-12-18: done. See
  `..\Ravager\docs\research.md`.)
- [x] `[claude]` **Scanner, rule pack and project detectors.** The candidate model, a fast scanner that follows no
  junction, known locations (shader, app, browser, package manager and AI tool caches), marker-file detectors for
  build output with the git-ignore check, and the Safe, Review and Protected groups. (2026-12-18: done, steps 1 to 3
  of `..\Ravager\DESIGN.md`. 53 rules and 28 detectors, each with a source. The checks on a real PC are in
  `..\Ravager\docs\checks.md`.)
- [x] `[claude]` **Orphans and staleness.** The installed apps (the Uninstall keys and the Store packages), folders
  that an uninstalled app left, old installers, crash dumps, old logs, and files and folders that nobody used for a
  long time. (2026-12-18: done, step 4 of `..\Ravager\DESIGN.md`. Old logs and orphans in `%PROGRAMDATA%` are
  not done. They are item 10 of its section 12.)
- [x] `[claude]` **Hybrid ranker.** The label generator (rule databases, detectors, fixture machines), the small
  neural network for paths and file names, the gradient-boosted trees for the decision, the reason text, learning
  from Keep and Clean decisions, and inference code with no large runtime. Later and optional: a local language
  model (off by default) that sees names, sizes and dates only. (2026-12-19: done, steps 6 and 7 of
  `..\Ravager\DESIGN.md`. The local language model is not done.)
- [x] `[claude]` **Commands and output.** One program file with the rule pack and the models inside. The commands
  `scan`, `explain`, `clean` (with a dry run, to the Recycle Bin), `feedback` and `rules`, the exclusion list, and
  JSON lines with a version number on standard output for a host program. (2026-12-20: done, steps 5 and 7 of
  `..\Ravager\DESIGN.md`. Ravager also runs on macOS and Linux.)
- [x] `[deepseek]` **Cleaner fixtures and tests.** A script that makes a fake profile and project folders under the
  given path with seeded caches, build output, orphans, a junction, hard links and a protected set, plus
  `expected.json`. Then tests against it. Leave failing cases in with `// FAILS:`.
  (2026-12-22: Ravager has them: `..\Ravager\tools\mkfixture` with its `expected.json` and tests.)

Part B is done in this repository, after Part A meets the exit criteria of the plan.

- [x] `[claude]` **Client.** Ship the Cleaner program with Conqueror, and `clean.c`: start the program, read its
  JSON lines and keep the candidate model in Conqueror. (2026-12-20: done. `cmake/ravager.cmake` builds
  `ravager.exe` with Go. 2026-12-21: the installer ships the license texts of the Go modules in
  `licenses/ravager`.)
- [x] `[claude]` **Cleaner view and clean.** `:clean`, `ui_clean.c`, the dry run, the clean through the transfer engine
  with its journal and Undo, the quarantine with a retention time, the "owner app runs" skip, Keep always, the
  candidates on the disk space map, and the scheduled clean as an automation rule. Wording in
  `docs/notes/m16-cleaner-wording.md`. (2026-12-20: the first version is done: `:clean [folder]`, the dry run, the
  clean, Undo, the "in use" skip, Keep and Always keep. Ravager does the move, not the transfer engine: see
  `docs/plans/m16-clean-screen.md`. Open: the candidates on the disk space map, the scheduled clean, an elevated
  clean. The quarantine is dropped. 2026-12-21, branch `ravager-integration`: "Find space to clean here" in the
  right-click menus of a folder and of the folder background, and the scheduled clean as the rule command
  `clean safe [folder]`. Later the same day: five levels (Surface, Mid-level, Deep, Extreme, All) in Ravager and on
  the screen, `:clean <level>`, `:clean auto <level>`, search, sort, Group by, menus, the history, the space bar,
  Settings > Clean, "Find space" on Home and "Clean this every week". Still open: the candidates on the disk space
  map, after the Tree view work lands, and an elevated clean.)
  (2026-12-22: the marks on the Tree map and the elevated clean are done. A UAC prompt with a real person is not tested.)

Exit when the Cleaner finds all seeded Safe items, offers no item of the protected set, leaves the target of a
junction unchanged, and every clean that is not a permanent delete undoes cleanly.

### Milestone 17: macOS port

**On hold (owner, 2026-12-22).** A complete Linux version comes first. Its platform code stays as near to macOS as possible (POSIX, UTF-8
paths). The owner then completes the macOS port on the Mac of a friend. This replaces "Linux comes after macOS" below.

Conqueror runs on macOS 14 and later, on Apple silicon and Intel, with the same features where macOS permits them.
Linux comes after macOS. This milestone adds the macOS implementation of the milestone 6 platform layer. It needs
a Mac or a macOS CI runner, and the owner's Apple Developer account for signing.

"Cross-platform (macOS last)". Do the work in this order: the research note, Bare on macOS, the platform layer on
Windows (with no change in behaviour), then the macOS backends. The Windows build must stay as it is at each step.

The [macOS preview](README.md#macos-preview) builds on Intel with both architectures in the bundle.
The preview has its own browser model. See HANDOFF.md for the tested subset and the release checks that remain.

- [x] `[claude]` **Intel preview.** Build Bare and the Mac app. Check tabs, navigation, FSEvents, file identity,
  file copies, Spotlight with a fallback walk, ripgrep, archive creation and the local DMG on the VMware guest.
- [ ] `[deepseek]` **Core tests on macOS.** Make the tests in `tests/` run on macOS: POSIX fixture helpers (symbolic
  links, hard links, `chmod 000` folders), and case-sensitive and case-insensitive APFS volumes from `hdiutil` disk
  images. Leave failing cases in with `// FAILS:`.
  (2026-12-22: the themes, the Nexus pictures and the picker messages are also in the Mac tests. They compile and pass with GCC on
  Windows. They did not run on a Mac. `.github/workflows/macos.yml` runs the core tests on Apple silicon and Intel. Start it by hand.)
- [ ] `[claude]` **Search, media and archives on macOS.** The fallback walk and a Spotlight (`mdfind`) adapter in
  place of goz, ripgrep as a universal binary, mpv IPC over a Unix socket, the VLC helper with libVLC for macOS,
  and 7-Zip (`7zz`) built for arm64 and x86_64.
- [ ] `[claude]` **macOS packaging.** A universal `.app` bundle in a DMG, Developer ID signing and notarization, and
  the update check. Signing needs the owner's Apple developer account.

Exit when the macOS build passes the core tests on Apple silicon and on Intel, the checks of each earlier milestone
that apply to macOS pass on macOS 14 or later, and the Windows build and tests did not change in behaviour.

### Milestone 18: Open and Save dialogs (last)

Owner request, 2026-12-19. Spec section: "Open and Save dialogs of other apps". The design is in
`docs/plans/m18-file-dialogs.md`. Owner decisions of the same day: a full replacement on Windows (a per-user COM
registration and a DLL that wraps the real dialog), for Save, Open file, Open several files and Select folder,
with all that the Windows dialog offers. This milestone comes after the macOS port, so that it covers both
platforms. Do the steps in the order of section 10 of the design.

- [x] `[claude]` **Research and spike.** A pass-through DLL that only logs and calls the real dialog. Test which app
  kinds it reaches (64-bit and 32-bit COM apps, `GetOpenFileName` apps, packaged apps, elevated apps, Office) and
  record each `FOS_*` flag and each IID that apps ask for. Output: `docs/notes/file-dialogs.md`. Tell the owner if
  the dialog classes reach much fewer apps than the design expects.
  (2026-12-22: done. The table is in `docs/notes/file-dialogs.md`. Office, packaged and elevated apps are not tested.)
- [x] `[claude]` **The dialog DLL.** `src/plat/win/apps/dialog_shim.c`, x64 and x86: the proxy around the real
  dialog with all its interfaces, the trace, the fault guards and the fallback to the Windows dialog.
  (2026-12-22: done, x64 and x86.)
- [x] `[deepseek]` **Dialog DLL tests.** `tests/test_dialog_shim.c`: load the DLL without a registration and drive
  each interface, flag and event. Leave failing cases in with `// FAILS:`.
  (2026-12-22: done by claude in `tests/test_dialogs.c`, 95 checks, and `tools/test_dialogs.ps1`.)
- [x] `[claude]` **Protocol and picker model.** `docs/notes/dialog-protocol.md` and `src/picker.c` (filters, default
  extension, name checks, results), with tests.
  (2026-12-22: done. The messages are in `src/pickmsg.c`, the pipe in `src/pickpipe.c`.)
- [x] `[claude]` **The picker.** `Conqueror.exe --picker`, `src/ui_picker.c`, the warm picker in `ConquerorOpen.exe`:
  Open, Open several files, Select folder and Save, then the events, the app controls, the item filters and the
  Save properties. Wording in `docs/notes/m18-dialogs-wording.md`.
  (2026-12-22: done. There is no warm picker, see the note.)
- [x] `[claude]` **Setting and safety.** The setting, the registration and its undo, the DLL files with the version in
  the name, the repair at start, the exclusion list and the uninstaller.
  (2026-12-22: done. The installer steps are written, but no installer run tested them.)
- [ ] `[claude]` **macOS dialog panel.** A Conqueror panel beside the system Open and Save panel (Accessibility API)
  that moves it to pinned, recent and open folders.

Exit when the criteria of section 11 of the design pass.

### Milestone 19: Context engine

Owner request, 2026-12-21 (research brief "Agent Context Optimization"). The design, the hypotheses and the
phases are in `docs/plans/m19-context-engine.md`. The prior art is in `docs/notes/context-prior-art.md`. The
engine is the Rust crate `context/` (`ConquerorContext.exe`). It has no network code. Measure before each
reduction. A run that costs API money needs the approval of the owner first.

- [x] `[claude]` **Phase 0: inspection and plan.** Repository reuse, the Claude Code interfaces, the prior-art
  check, the design and the hypotheses. (2026-12-21: done.)
- [x] `[claude]` **Phase 1: the context profiler.** `ConquerorContext profile` reads the session transcripts and
  reports tokens, estimated list cost, cost by source and ten detectors. Then the baseline on the existing
  sessions. (2026-12-21: done. 32 tests pass. Results in section 7.1 of the design: Read results cause 8.1% of
  the estimated cost, the text of the model 42.3%. Three of eight hypotheses are false.)
- [x] `[claude]` **Free reports.** `--each` (comparison of projects), the prefix report, the round-trip report and
  the compaction simulation. (2026-12-21: done. 40 tests pass. Run on all 68 project folders: Read results cause
  5.3% of the estimated cost, the batch of read-only calls 0.8% at most. Results in section 7.3 of the design.)
- [x] `[claude]` **Decision.** (2026-12-21: section 7.4 of the design. The profiler stays. Range retrieval, the
  index, the AI summaries, the context pages and the compaction policy are closed and not built.)
- [x] `[claude]` **Fix the profiler price model.** (2026-12-25: done. `long_prompt` in `context/prices.json`, and `context/src/pictures.rs` for images.)
- [ ] `[claude]` **Profiler in Conqueror (optional).** A `:context` command that runs `ConquerorContext profile` on a
  folder and shows the cost by source. Do this only on an owner request.
- [x] `[deepseek]` (claude) **Profiler tests.** More trace cases for `context/`: broken lines, unknown record types, a
  thread with two compactions, a file with CRLF lines. Leave failing cases in with `// FAILS:`. (2026-12-23: done. 4
  cases in `context/tests/profiler.rs`, no case fails.)

The milestone is closed with the decision of section 7.4, except the open items above.

### Milestone 20: Production text

Owner request, 2026-12-22. The design, the audit and the voice rules are in `docs/plans/m20-production-text.md`.
The text of the app, the installer and README.md gets one voice, and the production build contains no development
material. This milestone changes text and package contents only. Part B needs Part A. Part F comes last.

- [x] `[claude]` **Part A: voice note and string list.** `docs/notes/product-voice.md` (the rules of section 4 and
  the term list) and `tools/list_text.ps1`. (2026-12-22: done.)
- [x] `[claude]` **Part B: the text of the app.** (2026-12-22: done in one commit, because a second session
  changed the same files at that time. About 950 literals changed in `src/`, with the tests and the wording notes.
  `ConquerorRemote.exe` messages changed where the C text changed. An Opus review found 16 items, all fixed.)
- [x] `[claude]` **Part C: installer and program properties.** (2026-12-22: done for the C programs:
  `src/version.rc.in` and `conqueror_version_info`. The copyright line is "Copyright (C) 2026 CoolN", from the Git
  user name; change `CONQUEROR_COPYRIGHT` in `CMakeLists.txt` for a different name.)
- [x] `[claude]` **Part C, rest: version data for `ConquerorRemote.exe`.** (2026-12-23: done. `remote/build.rs` writes
  the resource from `src/version.rc.in`, with no new crate. The values are those of the C programs.)
- [x] `[claude]` **Part C, rest: version data for `ravager.exe`.** (2026-12-25: done. `tools/version_syso` writes the
  resource from `src/version.rc.in`, and `cmake/ravager_build.cmake` builds a copy of the source. `..\Ravager` does not change.)
- [x] `[owner]` **License of `ConquerorRemote`.** (2026-12-25: the owner decided AGPL-3.0-or-later. The `license` field of `remote/`, `disk/`
  and `context/` has this value now. The version field of these crates stays 0.1.0, because they are not published.)
- [x] `[claude]` **Part D: contents of the production build.** (2026-12-22: done. `CONQUEROR_DEV_TOOLS`, the
  `export-ignore` lines and the commit rule in AGENTS.md.)
- [x] `[claude]` **Part D, rest.** `CONQUEROR_TEST_SNAPSHOTS` in `src/recover.c` can show false versions in a
  production build. Put it behind `CONQUEROR_DEV_TOOLS` (the definition must reach `splorer_core` and its tests).
  Search the staged install folder with a strings tool (Part D, step 4 of the design).
  (2026-12-23: done. The matches and their causes are in the HANDOFF.md entry of this date.)
- [x] `[claude]` **Build paths in the programs.** (2026-12-24: done.) `Conqueror.exe` (71 places) and `ConquerorPlayer.exe` (14 places) hold the
  full path of source files. The path gives the user name of the person who built the program.
- [x] `[claude]` **Part E: README.md.** (2026-12-22: done. 191 lines. The detail is in `docs/notes/features.md`,
  `build.md` and `testing.md`.)
- [x] `[deepseek]` (claude) **Part F, step 1: the text check.** (2026-12-22: done. `tools/check_text.cmake`, nine
  rules, target and test `check_text`.)
- [~] `[claude]` **Part F, steps 2 and 3: captures and clean machine.** (2026-12-22: Home in Liquid and Normal and
  Settings in both were captured and are correct. Not done: Nexus, the other screens, and the install on a clean
  machine, which needs a machine without Conqueror.)
- [x] `[claude]` **Count lines with no singular form.** The text pass found lines that can show "1 items" or
  "1 files" (for example in `ui_arc.c`, `ui_clean.c`, `ui_quick.c`, `ui_progline.c`, `ui_panels.c`). Each needs a
  singular line and a small code change.
  (2026-12-23: done in the Windows and Linux code. `ui_progline.c` had no such line. A count that can not be 1 keeps one
  form. The disk, sidebar, settings and first-start files were not read, because other branches change them.)
- [ ] `[claude]` **macOS text.** `src/plat/mac/*.m` has user text that the pass did not read. Do it on a Mac.

Exit when the criteria of section 7 of the design pass.

## Distribution

- [x] `[claude]` Per-user setup wizard with CPack and NSIS (`cmake/packaging.cmake`, `cmake/NSIS.template.in`,
  `tools/make_installer.ps1`): shortcuts, Installed apps entry, update and uninstall, license notices.
- [x] `[freebuff]` **Installer smoke test script.** Write `tools/test_installer.ps1` only: it runs the setup
  exe given as its argument with `/S /D=%TEMP%\Conqueror-setup-test\app`, checks the files, the HKCU
  Uninstall key and the Start menu shortcut, then runs the uninstaller with `/S` and checks all of them are
  gone. It must refuse to run if `HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\Conqueror`
  already exists, so a real install is never touched.
- [x] `[claude]` **GitHub workflows.** Build and tests, checks, version bump and draft releases (`.github/workflows/`, `tools/version.py`,
  `tools/ci/`). The guide is `docs/notes/ci.md`.
- [ ] `[claude]` **First runs on GitHub.** After the merge into `master` and the push: correct what fails in each workflow, then make the
  first draft with Release.
- [ ] `[claude]` **Tests that fail on a runner.** The list is `known_failures` in `tools/ci/tests.json`. Start with the crash of `instant_fs` on Linux.
- [ ] `[claude]` **Linux packages that only look at disks.** `packaging/linux/build.sh` always packs `ConquerorDiskWrite`, so Release makes Linux
  packages only with `disk_writes`.
- [ ] `[claude]` **Format and clippy for the Rust crates.** No crate passes `cargo fmt --check`. After a clean pass, make both checks of Helpers strict.

## Window basics (owner request)

- [x] `[claude]` **Tab docking.** Drag a tab in the tab bar to change its place. Drag it out of the bar and release it
  in the window or over the desktop to open it in a new window at the pointer. Release it on the tab bar of another
  Conqueror window to dock it there. A window that gives away its last tab closes. Esc stops the drag.
  (`src/ui_tabdock.c`, `src/plat/win/dnd.c`, `src/plat/win/window.c`)
- [x] `[claude]` **Resizable panel edges.** Drag the edge of the navigation pane, the preview pane, the Find in folder
  panel of the editor, the Filters panel of the video editor and the edge between the two panes. The pointer shows
  the resize cursor, an accent line shows the edge, a double-click puts back the default width, and the settings
  keep the width. (`src/ui_edges.c`)

## Done

- [x] `[claude]` Milestone 1 core: enumeration, tabs and history, selection, views, preview pane,
  address bar, Liquid and Normal appearances.

### Milestone 21: Linux version

Owner request, 2026-12-22. The plan is `docs/plans/m21-linux-port.md`. It is one unattended run of one lead session, with at most two other
sessions. The Open and Save dialogs of other apps are not in it (owner). Before the run, the owner runs `tools/linux/prepare.ps1` one time.

- [x] `[claude]` **Linux version.** Phases 0 to 10 of the plan, on the branch `linux-port` with the Bare branch `linux`. The log of the
  run is `docs/notes/linux-log.md`: decisions, tests, gaps.
- [x] `[claude]` **Merge.** `linux` is in `main` of Bare, and `linux-port` is in `master`, with the redesign of Liquid and the instant files.
- [ ] `[claude]` **Linux on real hardware.** A real desktop (GNOME, KDE), a real graphics card with VAAPI, two PCs in one network,
  a phone, KDE Wallet and Orca. No test of the run covers these.

### Milestone 24: Profiles

Owner request, 2026-12-23. The plan is `docs/plans/m24-profiles.md`.

- [x] `[claude]` **Profiles.** The panel of the first start, the table and the rule for more than one profile, Settings > Profiles, `:profile`,
  the order of Home with the blocks Tools and Recent, and views that match the content.
- [x] `[claude]` **Linux.** The build, `test_profiles`, and captures of the panel and of Settings > Profiles in the Arch VM.
- [ ] `[claude]` **Checks.** The panel with a screen reader and with reduced motion on.

### Milestone 23: Photo and media columns

Owner request, 2026-12-23, for people who make photos and videos. The plan is `docs/plans/m23-photo-columns.md`.

- [x] `[claude]` **Columns and rating.** Rating, Dimensions and Date taken in Details with Sort and Group by, stars in the
  right-click menu and on thumbnails, `:rate`, and `rating:` in search and in the folder filter.
- [ ] `[claude]` **Checks with real files.** RAW photos of real cameras (CR2, CR3, NEF, ARW, DNG), HEIC, and a file that is only in the
  cloud. The Linux build passed (`docs/notes/m23-test-report.md`).
- [x] `[claude]` **Thumbnails of photos on their side.** Bare turns them upright. Thumbnails, the preview pane and Quick look are checked.

### Milestone 22: Instant files

Owner request, 2026-12-22: a copy whose files are ready to use at once, on Windows and other systems. The plan is
`docs/plans/m22-instant-files.md`, and the reasons are in `docs/notes/instant-files.md`. The branch is `instant-files`.

- [x] `[claude]` **Instant copy.** The engine, the helper `ConquerorInstant`, the Windows backend (Cloud Files API), the Linux
  backend (FUSE), the panel, the setting, the guards for delete and eject, the setup program and the tests.
- [x] `[claude]` **Merge with the Linux version.** The branch `linux-port` has the commits.
- [ ] `[claude]` **Checks with real devices.** A restart of the PC during a copy, a camera card, a phone, a server, a full or lost
  target drive on Windows, Windows Search and a backup program during a copy.
- [x] `[claude]` **Copy from a folder with a large video.** Conqueror reads the files to their end before the copy. Explorer and robocopy can
  still fail with error 379 until the files are complete (items 16 and 17 of `docs/notes/instant-files.md`).
- [ ] `[claude]` **Extract at once.** The files of a ZIP are in the folder before they are extracted (same engine, new `read`).
- [x] `[claude]` **Seeds.** Files that Conqueror makes again from their source when a program opens them: see milestone 27.

### Milestone 23: Home for each profile

Owner request, 2026-12-23: the missing features of the profiles come first, and the profile menu comes later.

- [x] `[claude]` **Programmer: repositories on Home.** The plan is `docs/plans/m23-home-repositories.md`.
- [ ] `[claude]` **Repositories, open checks.** A repository on a real network drive. The build and the tests on Linux passed.

### Milestone 23: Text search in documents

Owner request, 2026-12-23: the profile "Student or office" needs a content search that finds text in documents. The plan is
`docs/plans/m23-document-search.md`.

- [x] `[claude]` **Text in PDF, Office and OpenDocument files.** The text mode of `ConquerorDoc`, the search of documents, the
  text cache, the switches in Settings > Search, the clear row, the tests and the measurement.
- [x] `[claude]` **Linux.** The build and `test_docsearch` pass in the Arch VM, with the memory limit (`RLIMIT_DATA`).
- [x] `[claude]` **Dates in sheets.** A date is a number in the file, so a search for the date on the screen finds nothing.
  (2026-12-23: done for XLSX. The names of months and days are English, so a sheet that shows them in another language
  still needs the English name. Tested with made workbooks, not with a file of Excel.)

### Milestone 23: Home blocks and the media library

The media part of the work for a later profile menu. The plan is `docs/plans/m23-media-library.md`.

- [x] `[claude]` **Continue watching on Home.** The block, its switch, Remove, the check of the files on a worker and the tests.
- [x] `[claude]` **Media library.** Films, Series and Music from the folders that the user chooses.

### Milestone 23: Games view

Owner request, 2026-12-23. The plan is `docs/plans/m23-games.md`.

- [x] `[claude]` **Games view.** Games of four launchers and games without a launcher, sizes, drives, actions, the Home block, a sheet to add and edit
  a game, covers and details from the Steam store, and play time.
- [ ] `[claude]` **Checks with real launchers.** Play, Uninstall and play time with real games of Steam, Epic Games, GOG Galaxy and Xbox.
  The build and a run with a made-up game on Linux passed.

### Milestone 23: Disk manager

Owner request, 2026-12-23: our own UI, with disk-manage below it on Windows and a strong engine on each other system. The plan is
`docs/plans/m23-disk-manager.md`. Read its safety rules (section 6) before each step. Never use a real disk in a test
without a permission of the owner for that disk. The code of the Windows engine, of the daily work and of the large jobs is complete. Its
tests with administrator rights passed on virtual disks and on one USB stick (2026-12-23). A real hard disk is open.

- [x] `[claude]` **Disk map and health.** Steps 1 and 2: `:disks`, the bars, health. No administrator rights and no write code.
- [x] `[claude]` **The Windows engine.** Step 3: the fixed version of disk-manage, two patches, the elevated session, the stub tests.
- [x] `[claude]` **Daily work.** Step 4: format, rename, letter, create, delete, resize, and the setup of blank and MBR disks.
- [x] `[claude]` **Large jobs.** Steps 5 and 6: more space for a partition, clone, image and restore, with the label "Experimental".
- [x] `[claude]` **Linux.** Steps 7 and 8: UDisks2, `partclone`, and a trial of the move engine (tested on virtual disks only).
- [ ] `[claude]` **macOS.** Step 9: `diskutil`. It waits for the end of the hold of the port.
- [ ] `[claude]` **Checks on real hardware.** The USB stick is done. Open: a hard disk, a clone from a stick, a pulled cable and a power loss (section 10).

### Milestone 24: Disk suite

Owner request, 2026-12-23: all features of the large disk managers and cloners. The plan is `docs/plans/m24-disk-suite.md`, with 272
numbered features in nine stages. The work starts when Milestone 23 is in master.

- [x] Compare the feature list with the current products, and correct the plan
- [x] Administrator rights for speed (owner request, 2026-12-23): one question for the full session, never when the view opens, and the
  slower way without rights (section 1 of the plan). Stage 1 uses it first.
- [x] Stage 1: facts, health, scans, speed and reports (reads only). Open: the reads with rights on real disks (HANDOFF.md)
- [x] Stage 2: safe transfers with a check of each file. Open: real sticks, network drives, a full or lost disk (HANDOFF.md), and Linux after the VM is repaired
- [x] Stage 3: clones, images, virtual disks and the first rescue stick. Open: real disks and PCs (HANDOFF.md)
- [x] Stage 4: partition work (cut, move, copy), the list of planned changes, care. Open: real disks (HANDOFF.md). 130 is refused, because it has no safe way back
- [x] Stage 5: erase and start media. Open: real disks, sticks and PCs (HANDOFF.md), and 179 and 180 on Windows (the commands of the disk work only in the rescue system)
- [x] Stage 6: rescue and recovery. Open: really damaged disks, and the firmware and `bcdboot` of real PCs (HANDOFF.md)
- [x] Stage 7: incremental images, backups with versions, schedules and profiles. Open: real drives, a real remote server, a restored Windows on other hardware and a real turn-off (HANDOFF.md)
- [x] Stage 8: conversions and merge. Open: real disks (HANDOFF.md). NTFS to a disk with another sector size is refused
- [x] Stage 9: encryption, pools, other file systems and sticks with several systems. Open: real pools, dynamic disks, iSCSI servers, ZFS, sticks and PCs (HANDOFF.md)

**Main PC only (owner, 2026-12-25).** Run all tests and programs of the disks on the main PC. Do not run them on the second PC (user folder
`MKS`, one NVMe disk and one 1 TB hard disk): it has no spare disk. This rule includes `ctest` with a false engine and the dry runs.
Do these steps in this order:

- [ ] `[claude]` **Disk tests of the merge.** The branch is `merge-disk-suite`, a merge of `master` (`160fdd0`) and
  `claude/disk-suite-61e1d0` (`379eb6b`). Do a Release build, and run the full `ctest` with all disk tests.
- [ ] `[claude]` **Dry run.** `tools\test_disk_suite.ps1 -DryRun -Bin <build>\bin\Release -Out <folder>\dry.json`. It needs no rights and no disk.
- [ ] `[claude]` **Virtual disks.** Read the safety rules at the start of `tools/test_disk_suite.ps1`. Ask the owner before you use administrator
  rights, and make sure that a backup exists outside the PC. Write down the partitions of all disks. Run one case (`-Only read`) and
  compare the partitions. Only if they are the same, run the other cases. The script needs 15 GB free on the drive of `%TEMP%`.
- [ ] `[claude]` **Real disks.** Only with a spare disk that the owner names and permits you to erase. The entries of Milestone 24 in HANDOFF.md
  have the list of what is open. Never use a partition of a disk that has files of the owner.
- [ ] `[claude]` **Release switch.** `tools\make_installer.ps1` makes a setup program that only looks at disks (`CONQUEROR_DISK_WRITES=OFF`,
  `src/disks_release.h`). Use `-DiskWrites` only after the steps above pass and the owner agrees.
  Owner, 2026-12-26: 1.0.0 only looks at disks. The goal is disk writes in the second or third version, after the tests above pass.
- [ ] `[claude]` **Merge into `master`.** Only after the first two steps pass. The features that write to a disk keep the label "Experimental" until the
  tests on real disks pass.
- [ ] `[claude]` **Gaps, after the merge.** Images on a remote location of Conqueror (109) and Windows on a PC with different hardware (234). First compare
  the code with HANDOFF.md, because its list of missing features is older than some commits.

### Milestone 25: Storage graph

Owner request, 2026-12-23. The plan is `docs/plans/m25-storage-graph.md`.

- [x] `[claude]` **Storage graph.** The strip, the drop-down with the Git timeline, the large view, the record, the commands and the settings.
- [x] `[claude]` **Checks on Linux.** The build, `test_storehist`, `test_storescan`, and captures of the strip and the large view in the Arch VM.
- [ ] `[claude]` **Checks with a real record.** Look at the solid line, "Removed" and the daily record after some days of use.

### Milestone 26: Less work for File Explorer

Owner request, 2026-12-23. The plan is `docs/plans/m26-explorer-relief.md`.

- [x] `[claude]` **Separate folder windows.** The Windows option with its undo, and a watch that connects again after a restart of Explorer.
- [ ] `[claude]` **CPU time on a quiet PC.** Measure Explorer for 10 minutes when no build or test runs.
- [x] `[claude]` **Test without Explorer.** It saves about 330 MB of RAM, but Settings, Store apps and notifications do not work. See section 8 of the plan.
- Game mode: the owner does not want it (2026-12-23). Do not build it.
- [x] `[claude]` **Memory keeper and drives.** (2026-12-25: built. Off by default, because no real restart of File Explorer was tested.)
- [ ] `[claude]` **Live test of the restart.** Ask the owner first. Do the tests of section 7 of the plan. If they pass, make Ask the default when
  Conqueror is the default file manager.
- [ ] `[claude]` **Change reports.** Count the shell notices during a copy, a move, a delete and an instant copy (section 5.1).

### Milestone 27: Seeds

Owner request, 2026-12-23. The plan is `docs/plans/m27-seeds.md`, and the facts for users and developers are in `docs/notes/seeds.md`. The branch
is `seeds`. It is in `master` since 2026-12-23.

- [x] `[claude]` **Seeds.** The helper, Windows (Cloud Files API), Linux (FUSE), sources in copies, archives and links, the sheet, the view, packets,
  the guards, the setup program, the tests.
- [ ] `[claude]` **Checks with real devices.** A restart of the PC, a USB drive with a source that the user ejects, a full target drive on Windows,
  a backup program, OneDrive next to a folder with seeds.
- [ ] `[claude]` **A real setup.** An update and an uninstall with seeds, with the complete setup program and with the Linux packages.
- [ ] `[claude]` **Later.** Recipes (a build output or a converted video), a git remote as a source, `:shrink` in rules.

### Milestone 28: Sidebar groups and changed lines

Owner request, 2026-12-23. The plan is `docs/plans/m28-ui-upgrade.md`. It needs the branch `ui-upgrade` of Bare (`BareEditor.marks`, `overview`).

- [x] `[claude]` **Sidebar groups.** Groups that collapse, move and hide, the group Tools, Settings > Sidebar, tools and width for each profile.
- [x] `[claude]` **Changed lines.** Marks in the code editor and the preview against the last commit.
- [x] `[claude]` **High contrast.** The headers have the text colour. Before, they had the colour of disabled text.
- [x] `[claude]` **Disks in the group Tools.** (2026-12-25: done.) The disk manager came into `master` after this branch started, so Tools has no row for `:disks`.
- [x] `[claude]` **Linux packages.** 87 of 87 tests on Linux, 11 packages, and 15 of 15 systems in `tools/linux/test_distros.sh`.
- [ ] `[claude]` **Packages for a release.** The packages and the setup program of 2026-12-24 are for tests. Make them again with the fix for the build paths (`4d1da13`).
- [ ] `[claude]` **Checks.** The new headers with a screen reader.

### Milestone 29: Fast copy engine

Owner request, 2026-12-24. The plan is `docs/plans/m29-fast-copy.md`, with the measurements and the steps of each task.

- [x] `[claude]` **Missing files.** Name the files inside a folder that a copy could not read. Before, the user saw only "Stopped".
- [x] `[claude]` **The Windows calls.** `plat_copy.h`, with tests against the result of the shell.
- [x] `[claude]` **The engine.** `fastcopy.c`: the scan, the choice of items and the threads.
- [x] `[claude]` **The engine in the jobs.** `ops.c` uses it for new items on local drives. The shell does all other items.
- [x] `[claude]` **The detailed transfer view.** A click on the transfer panel shows the time left, a graph of the speed, the figures and the files.
- [x] `[claude]` **Measurements and documents.** The limits are in the plan.
- [ ] `[claude]` Remove a USB stick during a copy, and read the report. It needs a person at the PC.

### Milestone 30: Speed, updates and the About page

Owner request, 2026-12-26. The plan is `docs/plans/m30-fast-start.md`, with the measurements against RustyFiles.

- [x] `[claude]` **Start.** The waiting process, the early window and the remembered window size.
- [x] `[claude]` **Engines.** Search, permanent delete, copy of small files and archives on several threads.
- [x] `[claude]` **Updates and About.** `update.c`, Settings > About, `:update`, `:about`.
- [x] `[claude]` **First frames from the CPU**, tabs that sleep until they show, saved icons of file types, faster sorts.
- [x] `[claude]` **Plain names in "What you are".**
- [ ] `[owner]` **A public repository for the releases.** Updates do not work before that.
- [ ] `[claude]` **A real update** with the setup program, after the owner agrees.
- [x] `[claude]` **Bare.** `fast-start` holds `main` and is pushed. `.github/pins.env` names its commit.
- [x] `[claude]` **Merge** `fast-start` into `main` of Bare, and `speed-update-about` into `master`.
- [ ] `[claude]` **Linux.** Build and test this branch.
