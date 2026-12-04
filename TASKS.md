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
- [ ] `[freebuff]` **Fixture variety.** Extend `tools/make_fixture.ps1` with an optional
  `-Variety` switch that also creates non-Latin names (Cyrillic, CJK, emoji), a hard link, a deeply
  nested chain (40 levels) and a read-only file. It must only write inside the target folder it is
  given. Done when running it twice in a fresh `%TEMP%` folder works without errors.
- [ ] `[claude]` Check the navigation states against AGENTS.md: empty folder, nested folder, invalid
  path, Back and Up, with a capture and a short recording in both appearances.

## Milestone 2: Search (preparation)

- [ ] `[gemini]` **goz research note.** Read the goz project's documentation and source (the
  user will provide the location) and write `docs/notes/goz.md`: how to start the service, its
  named-pipe protocol (message formats, query and cancel), how results are paged, and what it does
  on journal loss or remount. Quote file and line references. No code changes.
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
  queries. Needs `docs/notes/goz.md` first.
- [x] `[claude]` Content search with ripgrep (follow `docs/notes/ripgrep.md`), with snippets in the results.
- [ ] `[claude]` Content search follow-ups: ship or download rg.exe with the app (a decision for the user), and
  a way to include online-only files after asking, since reading them downloads them.
- [ ] `[claude]` Ctrl+Shift+F across configured locations, query examples in a search menu, and keeping the
  search when you come Back to it.
- [ ] `[freebuff]` **Query edge-case tests.** In `tests/test_search.c` only, add query cases for non-Latin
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
- [ ] `[claude]` Transfer engine, undo, clipboard and drag/drop (COM/OLE), and all their UI.

## Done

- [x] `[claude]` Milestone 1 core: enumeration, tabs and history, selection, views, preview pane,
  address bar, Liquid and Normal appearances.
