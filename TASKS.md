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
- [ ] `[claude]` goz adapter: a persistent async client, 100-row pages, dropping replies to superseded
  queries. `docs/notes/goz.md` is in.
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
- [ ] `[claude]` Transfer engine, undo, clipboard and drag/drop (COM/OLE), and all their UI.
- [ ] `[freebuff]` **Name and rename edge cases.** In `tests/test_ops.c` only, add cases for: `COM0` and `LPT0`,
  the superscript forms `COM¹` `COM²` `COM³` (U+00B9, U+00B2, U+00B3; Windows reserves these too), `CON.tar.gz`,
  a name of exactly 255 characters made into a real folder, an emoji name made into a folder and renamed back,
  renaming a folder to a name that differs only in case, renaming to a name taken by a folder, and `ops_free_name`
  when "New folder" through "New folder (5)" exist. Write fixtures only under `fixture_root`. Never call
  `ops_delete` with `recycle` true. Leave a failing case in with a `// FAILS:` comment and the output; don't change
  `src/ops.c`. Done when it builds and the other cases pass.
- [ ] `[gemini]` **Transfer engine research note.** Write `docs/notes/transfer-engine.md` from Microsoft's docs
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

## Distribution

- [x] `[claude]` Per-user setup wizard with CPack and NSIS (`cmake/packaging.cmake`, `cmake/NSIS.template.in`,
  `tools/make_installer.ps1`): shortcuts, Installed apps entry, update and uninstall, license notices.
- [ ] `[claude]` Installer follow-ups: remove files an older version had but a newer one drops, sign the
  installer and the app, and the opt-in elevated search service for goz (needs the goz adapter first).
- [ ] `[freebuff]` **Installer smoke test script.** Write `tools/test_installer.ps1` only: it runs the setup
  exe given as its argument with `/S /D=%TEMP%\BareSplorer-setup-test\app`, checks the files, the HKCU
  Uninstall key and the Start menu shortcut, then runs the uninstaller with `/S` and checks all of them are
  gone. It must refuse to run if `HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\BareSplorer`
  already exists, so a real install is never touched.

## Done

- [x] `[claude]` Milestone 1 core: enumeration, tabs and history, selection, views, preview pane,
  address bar, Liquid and Normal appearances.
