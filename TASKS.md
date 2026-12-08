# Tasks

Shared task list for every assistant working on BareSplorer. Read AGENTS.md first, then this file,
then HANDOFF.md.

## Who does what

| Agent | Takes | Never touches |
| --- | --- | --- |
| **claude** (Claude Code) | All UI: `src/ui_*.c`, `src/look.c`, layout, motion, Liquid/Normal appearance. Complex work: threading, Win32/COM, search integration, file operations, anything that can lose user data. Reviews every other agent's diff before it is kept. | — |
| **freebuff** (CLI) | Small, fully specified non-UI edits: test cases, fixture scripts, tools. One task at a time. | UI files, `src/fs.c`, `src/shell.c`, `CMakeLists.txt` |
| **gemini** (Antigravity) | Reading and research over large amounts of code or docs. Writes notes under `docs/notes/`. May write new tests when the task says so. | UI files, existing `src/` files |
| **chatgpt** (app) | Writing that needs no repo access: test plans, checklists, research summaries, wording. Output is pasted into the file the task names. | The repo directly |

Each agent's full instructions, and where to paste them, are in `docs/agents/`.

Rules for every agent:

- Do only the task you claimed. Touch only the files it names.
- Mark a task `[~]` with your name when you start, `[x]` when done, and write a short entry in HANDOFF.md.
- Do not change UI files, the build, or file-handling code unless the task is yours and says so.
- Build and run the tests after a code change (`cmake --build build-msvc --config Release`, then
  `ctest --test-dir build-msvc -C Release`). Say in HANDOFF.md if you could not.
- Work in disposable folders under `%TEMP%`. Never run against real user folders.
- Do not commit. The user commits after claude has reviewed the diff.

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
- [ ] `[claude]` Check the navigation states against AGENTS.md: empty folder, nested folder, invalid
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
- [ ] `[claude]` Content search follow-ups: ship or download rg.exe with the app (a decision for the user), and
  a way to include online-only files after asking, since reading them downloads them.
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
- [ ] `[freebuff]` **Drop and transfer edge cases.** In `tests/test_transfer.c` only, add cases through `ops_transfer`:
  a folder moved into its own subfolder (`OPS_ITEM_INTO_ITSELF`, nothing changed on disk); a copy into the folder
  it's already in (the copy gets a free name, the original is untouched); a move into the folder it's already in
  (skipped, untouched); five files from three different folders moved into one folder in one job, two of them with
  a taken name and `OPS_KEEP_BOTH`; the same with `OPS_SKIP`; Cyrillic, CJK and emoji names moved and moved back.
  Fixtures only under `fixture_root`. Leave a failing case in with `// FAILS:` and the output; don't change `src/ops.c`.
- [ ] `[freebuff]` **Bulk rename tests.** `src/rename.h` is in (`rename_plan`, `rename_apply`). Write
  `tests/test_rename.c` only, plus its line in the test list in `CMakeLists.txt`: the cases listed at the top of
  `src/rename.h`.
- [ ] `[chatgpt]` **Wording for drag and drop, bulk rename and split view.** Write `docs/notes/m3-wording.md`: the
  drag label at the pointer ("Move to Documents", "Copy to D:", "Can't go inside itself"), each drop refusal, the
  bulk rename sheet (find and replace, numbering, case, extension kept or changed, the preview's columns, a name
  that's taken or refused, and the toast after), and split view (opening and closing the second pane, the
  question before a transfer across panes, and which pane commands act on). Use the "File management" section of
  PRODUCT_SPEC.md and `docs/notes/file-ops-wording.md` for tone. Sentence case, no exclamation marks. Documents only.
- [ ] `[chatgpt]` **Manual test script for drag and drop and bulk rename.** Write `docs/notes/m3-manual-test.md`:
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
  It opens `%LOCALAPPDATA%\BareSplorer\state.db`, or the folder `BARESPLORER_STATE_DIR` names (tests and fixtures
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

- [ ] `[gemini]` **mpv IPC research note.** Write `docs/notes/mpv.md` from mpv's own manual (cite each page and
  section): starting mpv with `--input-ipc-server` on a named pipe on Windows and choosing a private pipe name; the
  JSON IPC protocol (commands, `request_id`, replies, async events); `observe_property` for `path`, `time-pos`,
  `duration`, `pause`, `eof-reached`; the `file-loaded`, `seek`, `playback-restart` and `end-file` events with every
  `reason`; how to seek only after the right file has loaded (`--start` versus a `seek` command); what happens to
  the pipe when mpv crashes or is killed; and which mpv build to ship (where Windows builds come from, their license,
  and the files needed). Mark anything you couldn't confirm. Documents only.
- [ ] `[gemini]` **LibVLC research note.** Write `docs/notes/libvlc.md` from videolan.org and the LibVLC API docs:
  the current stable LibVLC major version and how its Windows SDK and runtime are published, the files and plugin
  folder a helper needs (and `plugins.dat`), the events for media changes, time changes and the end of playback,
  setting the start time, audio and subtitle track lists, fullscreen with an app's own window, and the LGPL
  obligations for shipping it. Mark anything you couldn't confirm. Documents only.
- [ ] `[gemini]` **Thumbnail and poster research note.** Write `docs/notes/thumbnails.md` from Microsoft's docs and
  ffmpeg.org: `IShellItemImageFactory::GetImage` and `IThumbnailCache` flags, especially how to never download an
  online-only file (`SIIGBF_INCACHEONLY`, `WTS_INCACHEONLY` and the placeholder attributes); how long they can block;
  reading a video's duration from the property system (`System.Media.Duration`) without opening the file; and as the
  fallback, ffmpeg and ffprobe command lines for one poster frame and the duration, with timeouts, plus which FFmpeg
  build (LGPL or GPL) fits an AGPL app. Mark anything you couldn't confirm. Documents only.
- [ ] `[freebuff]` **Media fixture script.** Write `tools/make_media_fixture.ps1` only. It takes `-Path` and an ffmpeg
  path (`-Ffmpeg`, or stops with a clear message when there's none) and makes, inside that folder only: short test
  videos made with ffmpeg's `testsrc` and `sine` sources of 5 s, 61 s and 5 min 30 s in mp4, mkv and webm; one with
  a Cyrillic and one with an emoji name; a 0-byte `.mp4`; a file of random bytes named `.mkv`; and a video in a
  10-level nested folder. It writes `expected.json` with each file's name and duration in seconds. Running it twice
  works. Done when it runs clean in a fresh `%TEMP%` folder.
- [ ] `[chatgpt]` **Media wording and manual test.** Write `docs/notes/media-wording.md`: the text for Play, Resume
  and Start over, the progress label ("24 of 90 minutes", unknown duration, watched), Mark watched and Clear
  progress, Continue watching (heading and empty state), choosing mpv or VLC, a player that's missing or crashed,
  private playback, and the Clear playback history button. Then numbered manual test steps for the spec's "Media
  recovery" row and for resuming after a rename and a restart, in both appearances. Use the "Video thumbnails and
  playback" section of PRODUCT_SPEC.md. Sentence case, no exclamation marks. Documents only.
- [x] `[claude]` Watch history: the `watch_history` table (identity by volume and file ID, path and fingerprint as the
  fallback, session order), checkpoints, Mark watched, Clear progress, and its Clear button.
- [x] `[claude]` Posters and durations: Windows thumbnails for visible tiles, a bounded background queue that drops
  scrolled-away requests, the progress bar on video tiles.
- [ ] `[claude]` Poster follow-ups: the ffmpeg fallback once `docs/notes/thumbnails.md` is in, decoding in a worker
  process with a timeout, and an optional Length column in Details.
- [x] `[claude]` mpv adapter; Play, Resume and Start over (tile hover, context menu, palette).
- [x] `[claude]` The VLC helper: BareSplorerVLC.exe on LibVLC 3.0 with its own window, track menus, fullscreen and
  keys, sending mpv's IPC events; choosing mpv or VLC (palette, and the other player in the context menu).
- [x] `[claude]` BareSplorer Player (`src/play`): libmpv in a window of our own with Bare's controls (seek-bar
  frames, chapters, A-B loop, tracks, speed, playlist, Up next, picture in picture, every mpv option, command and
  key), mpv's command line and IPC so BareSplorer follows it like mpv.exe; scrubbing video tiles; the get-a-player
  sheet (default app, one-click winget mpv or VLC, Don't show again); the installer's BareSplorer Player option.
- [x] `[claude]` BareSplorer Player: anti-aliased controls over the video (a layered face window showing Bare's
  frames, `bare_window_frames`, in place of the jagged window region).
- [ ] `[claude]` BareSplorer Player follow-ups: check by hand with a real mouse the seek-bar frames, the options
  panel, the playlist menu, Up next, dragging and edge-resizing the window, dropping files, and scrubbing tiles
  (posted messages don't reach SDL, so captures only covered what my own window code handles); the installer with
  the player option unticked; a real winget install from the sheet.
- [ ] `[claude]` Continue watching and sort by last watched; a way to choose mpv's path in the UI; check the mpv
  adapter against `docs/notes/mpv.md` and the VLC helper against `docs/notes/libvlc.md` once they're written
  (especially the LGPL notes for shipping `vlc/`, and whether a GPL plugin should be left out of it); the overlay
  strip in the helper's fullscreen wasn't checked by eye.

## Distribution

- [x] `[claude]` Per-user setup wizard with CPack and NSIS (`cmake/packaging.cmake`, `cmake/NSIS.template.in`,
  `tools/make_installer.ps1`): shortcuts, Installed apps entry, update and uninstall, license notices.
- [ ] `[claude]` Installer follow-ups: remove files an older version had but a newer one drops, sign the
  installer and the app, and the opt-in elevated search service for goz (needs the goz adapter first).
- [x] `[freebuff]` **Installer smoke test script.** Write `tools/test_installer.ps1` only: it runs the setup
  exe given as its argument with `/S /D=%TEMP%\BareSplorer-setup-test\app`, checks the files, the HKCU
  Uninstall key and the Start menu shortcut, then runs the uninstaller with `/S` and checks all of them are
  gone. It must refuse to run if `HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\BareSplorer`
  already exists, so a real install is never touched.

## Done

- [x] `[claude]` Milestone 1 core: enumeration, tabs and history, selection, views, preview pane,
  address bar, Liquid and Normal appearances.
