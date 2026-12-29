# Milestone 16, Part B: the Clean screen

Status: plan (2026-12-20). This is step 8 of `..\Ravager\DESIGN.md`. Read `docs/plans/m16-cleaner.md` for the goal
and `..\Ravager\DESIGN.md` sections 7 (output), 8 (clean) and 9.5 (feedback) for the tool. The UI words are in
`docs/notes/m16-cleaner-wording.md`.

## 1. Decisions

1. **Ravager moves the items.** Conqueror starts `ravager clean --from <file> --json`. It does not delete the items
   with `ops_delete`. This replaces the line of the draft plan that gave the removal to Conqueror. The reasons:
   - Ravager examines each item again immediately before its move, in the same process as the move.
   - Ravager keeps an item that does not fit in the Recycle Bin. `ops_delete` lets Windows ask for a permanent
     delete (`FOF_WANTNUKEWARNING`), and Windows removes old items of a full bin with no question.
   - Ravager can move a folder with long paths (deep `node_modules`). The shell can only delete such a folder
     permanently.
   - Conqueror has no journal for a delete, so the draft plan gained nothing there.
2. **Undo stays the same for the user.** Each `clean` line of a moved item has `bin_path` (the `$R` path). Conqueror
   makes one Undo record from these paths. Ctrl+Z and the Undo button of the toast restore the items with
   `plat_recycle_restore`, as for a normal delete.
3. **Conqueror never deletes permanently in this screen, and it never empties the Recycle Bin.** An item that
   Ravager keeps stays, and the screen tells why.
4. **A dry run comes before each clean.** `ravager clean --dry-run` gives the list for the confirmation sheet.
5. **Only `safe` items that no program uses have a check mark at the start.** A `review` item moves only when the
   user sets its check mark. Conqueror gives `--review` only when the file has a `review` item.
6. **The quarantine is not built.** The Recycle Bin does this job (decision of Ravager version 1).
7. **Not in this version** (each is a later task): the candidates on the disk space map, the scheduled clean as an
   automation rule, an elevated clean, and a menu item "Find space to clean here".

## 2. What the user sees

- `:clean` shows the Clean screen in the place of the folder view of the active tab (as Duplicates does) and starts
  a scan of the PC. `:clean <folder>` scans one folder. F5 scans again. Esc closes the screen.
- During the scan: a progress line (folders, files, the current path) and Cancel. Candidates show when they arrive.
- After the scan: two groups, "Safe to clean" and "Review first", each with a check box and a total. In a group,
  one heading for each category (with a check box and a total), then the rows, largest first. The Review group
  starts closed. A row has a check box, the name, the folder, the app or rule, the size and the reason (`text`).
- A row that a program uses shows "In use by {app}" and has no check box.
- The right-click menu of a row: Show in folder (new tab), Keep, Always keep.
- The button "Clean {count} items ({size})" starts the dry run, then the sheet "Move to Recycle Bin?" with the
  items that will move and the items that stay (with the reason). "Move" starts the clean.
- After the clean: a toast with Undo. The cleaned rows go. A kept row shows its reason.
- A line tells that the disk space comes back when the user empties the Recycle Bin, with a button that opens the
  Recycle Bin view.
- "Kept items" opens a sheet with the Always keep list. Each row has Remove.

## 3. The interface to Ravager

Find the program with `fs_find_tool(L"CONQUEROR_RAVAGER", L"ravager.exe", ...)`. Start it with `plat_launch_helper`
(no window, kill on close, standard output and standard error as pipes). All text is UTF-8.

| Job | Command line | Notes |
|---|---|---|
| Scan | `ravager scan [folder] --json` | Read lines until the end. Exit code 0 or 2 is a success |
| Stop a scan | Kill the process | A scan only reads |
| Dry run | `ravager clean --from <file> --dry-run --json [--review]` | Lines `clean` with `would_clean` or `kept` |
| Clean | `ravager clean --from <file> --json --stdin-cancel [--review]` | Lines `clean`, `error`, `done` |
| Stop a clean | Close the standard input pipe of the process | Never kill a clean: a move can be in work |
| Feedback | `ravager feedback <keep or clean or keep-always or forget> <path> --json` | One process for each path |
| The list | `ravager feedback list --json` | Lines `exclude` |
| After Undo | `ravager unfold <folder> --json` | Only for an item whose `clean` line had `folded` |

- The file of `--from` is a new file in the state folder of Conqueror (`clean\run-<number>.jsonl`). It has the
  `candidate` lines of the chosen items, byte for byte as Ravager wrote them. Thus Ravager compares the rule, the
  group and the kind again. Remove the file after the run.
- Check the `hello` line: `"tool":"ravager"` and `"v":1`. Ignore a line with an unknown `type`. Ignore unknown
  fields. Refuse a different `v` with the text of the wording note.
- `--stdin-cancel` and the variable `RAVAGER_DATA_DIR` are new in Ravager (2026-12-20, asked for this step). With
  `--stdin-cancel`, Ravager cancels the run when its standard input reaches the end: it completes the item in
  work and keeps the others (`cancelled`). `RAVAGER_DATA_DIR` (an absolute path) replaces the data folder.
- Conqueror sets `RAVAGER_DATA_DIR` for the process only in two cases: portable mode (a folder `ravager` in the
  portable data folder) and a run with `CONQUEROR_STATE_DIR` (a folder `ravager` in that folder). Else Ravager
  uses its own data folder, so the command line and Conqueror share the decisions.
- After a clean, write `feedback clean` for each cleaned path. "Keep" writes `feedback keep` and removes the row.
  "Always keep" writes `feedback keep-always` and removes the row. After an Undo, write `feedback keep` for each
  restored path. A feedback call that fails gives no message; it only changes the sort order of later scans.

## 4. Files

| File | Job |
|---|---|
| `src/clean.h`, `src/clean.c` | The model: line splitter, line parser, candidates, groups, rows, marks, totals, reason texts, and the runs of Ravager on a worker thread. No Bare. Windows calls only through `plat_*` |
| `src/ui_clean.c` | The screen, its sheets, its keys and its Undo record |
| `tests/test_clean.c` | Headless tests of the model with saved lines. No process |
| `tests/test_clean_run.c` | Runs the real `ravager.exe` on a fixture folder: scan and dry run only. Skipped (77) with no program |
| `cmake/ravager.cmake` | Builds `ravager.exe` with Go from `..\Ravager` and copies it next to `Conqueror.exe` |
| `docs/notes/m16-cleaner-wording.md` | The UI words |

Small changes in other files: `ui_commands.h` and `ui_commands.c` (the command `clean`), `ui_tools.c` and `main.c`
(the hooks, in the same way as `ui_safety_*`), `ui_transfer.c` and `app.h` (the Undo hook), `CMakeLists.txt`,
`cmake/packaging.cmake`, `THIRD_PARTIES.md`, `portable.c`, and the code map.

## 5. Steps

Other sessions change `ui_commands.c`, the code map, the work log and the task list now. Use small, exact edits in
those files. Do not commit.

### Step 1 (normal): the model and its tests

- `clean.h`, `clean.c`: `clean_feed(model, bytes, n)` takes chunks and gives complete lines to the parser (a part
  of a line stays for the next chunk; a line longer than 1 MiB is skipped). The parser uses `json.c`.
- A candidate keeps: id, path, kind, size, files, group, category, app, rule, text, reasons, `blocked_by`,
  `score_want`, `project`, and the raw line. Keep the paths as UTF-8 and convert when a `plat_*` call needs one.
- Rows: group heading, category heading, item. Order: `safe` then `review`; categories by total size; items by
  size. Closed headings hide their rows. Marks: an item, a category and a group can change. A blocked item never
  has a mark. Totals of the marked items (count and bytes).
- `clean_write_list(model, file path)`: the raw lines of the marked items.
- `clean_apply(model, clean line)`: a `cleaned` item leaves the list and its `bin_path` and `folded` go to the
  result; a `kept` item keeps its row and gets the reason text.
- `clean_why_text(code, blocked_by, buffer)`: the table of the wording note. An unknown code gives the generic row.
- `test_clean.c`: all line types, a line in two chunks, `\r\n`, a broken line, a missing field, `\u` escapes and
  a path that is not ASCII, the row order, the marks and totals, a blocked item, the list file, the apply of
  `cleaned`, `kept` and `error`, and one text for each why code of `..\Ravager\DESIGN.md` section 7.
- `cmake/ravager.cmake` (model: `cmake/remote.cmake`): `find_program` for Go; a warning and no target when Go or
  `..\Ravager` is not there; `SPLORER_RAVAGER_DIR` and `SPLORER_RAVAGER_EXE` (a program that is already built).
  `go build -trimpath -o <exe> ./cmd/ravager`. Add the install line and the license text to the installer.

### Step 2 (hard): the runs, the cancel and the Undo hook

- In `clean.c`: one worker thread for a run. It starts the process, reads standard output in chunks, feeds the
  model under a lock, counts a revision and calls the wake function. It keeps the last lines of standard error
  for the error text. It gives the exit code. Model for the loop: `run_core` in `vedit/run.c` and the reader of
  `rg` in `fs.c`.
- The runs: scan, dry run, clean, feedback (a queue of paths on the same worker, after the clean), list, unfold.
  One run at a time.
- A scan stops with a kill. A clean has a pipe as its standard input. To stop it, close the write end. Then read
  to the end. Never kill a clean, also not at quit: at quit, close the pipe and wait for the process.
- The Undo hook in `ui_transfer.c`: a recycle record can have a function that Conqueror calls after the restore,
  with the original paths that came back. `ui_clean.c` uses it to start `unfold` for the folded items and to
  write `feedback keep`. Do not change what a normal delete does.
- `portable.c`: set `RAVAGER_DATA_DIR` as section 3 tells.
- `test_clean_run.c`: make a small project folder with the fixture helpers of `tests/test.h`, run a scan and a
  dry run of it, check the `hello` and `done` lines and the exit codes, and check that a stop of the scan ends
  the thread. This test never starts a clean without `--dry-run`.

### Step 3 (normal): the screen

- `ui_clean.c` with the hooks `ui_clean_shown`, `ui_clean_view`, `ui_clean_keys`, `ui_clean_frame`,
  `ui_clean_sheet`, `ui_clean_quit`, connected where the `ui_safety_*` hooks are.
- The command row `clean` with an optional folder, and its case in the `switch`. No shortcut.
- The list is virtual (`bare_visible`): a real scan gives more than 1,000 rows.
- The sheets: "Move to Recycle Bin?" (from the dry run), "Clean stopped" (an `error` line), "Kept items".
- The result of the last scan stays in memory until the next scan. When the screen opens again, remove the rows
  whose path is not there now.
- Liquid and Normal as `ui_tools_view` does it. Nexus uses the Liquid branch.

## 6. Risks and checks

- **WARNING: Never start a clean of real items in a test or a capture.** Use `:clean <fixture folder>` with a
  folder that `go run ./tools/mkfixture <folder>` made (in `..\Ravager`). A scan of the PC only reads, but its
  list has personal names: keep it out of commits and captures.
- A clean of fixture items uses the real Recycle Bin. Do it only by hand, with a few small items, and do not empty
  the Recycle Bin.
- Set `CONQUEROR_STATE_DIR` on each test run, so no run writes to the real `feedback.jsonl`.
- A `bin_path` must pass `ops_identity` before it goes into the Undo record. An item without one is not in the
  record, and the toast tells the number of items that Undo can restore.
- The process can end with no `done` line (a crash). Then the screen tells that the run stopped and scans again.
- Checks before the task is done: the build of the Conqueror target, ctest, `check_plat`, a capture of the screen
  in Liquid and in Normal with a fixture scan, a short recording of scan, marks, dry run sheet and Cancel, and
  by hand: one clean of fixture items, Undo, and a folded item (a fixture with a long path) with Undo.

## 7. The elevated clean and the marks on the Tree map (2026-12-22)

- Ravager gives `needs_admin` for an item that this user can not move. The result sheet then offers "Move as administrator".
- Conqueror starts `ConquerorAdmin.exe` one time for the clean. Windows asks for permission. The helper starts `ravager.exe`
  with the same list, and the same checks run again before each move. The Undo of these items also needs administrator rights.
- The Tree map has the switch "Space to clean". It starts a scan that only reads. `cleanmap.c` adds the sizes below each tile.
  A tile shows "Safe to clean" or "Review first". "Open Clean here" opens the Clean screen for that folder.
- This work needs Ravager 84ca62a or later. It is on `main` of Ravager since 2026-12-22.

## 8. The filters, the report and the other pages (2026-12-30)

- **Filters.** Smallest size, age and category are parts of `CleanView`, next to the level and the search. A hidden item is never in the list of a clean.
- **Report.** `clean_report` writes the items that the view shows as CSV or JSON. A cell that a spreadsheet would run as a formula gets a `'` first.
- **The page Windows** (`winclean.h`). The previous version of Windows, the cache of Delivery Optimization and the component store. `ConquerorAdmin.exe
  windows <pipe>` starts only `cleanmgr /autoclean`, `Delete-DeliveryOptimizationCache -Force` and `Dism /StartComponentCleanup`, with their full paths. It
  cleans only an item that the check of the same session found. It never uses `/ResetBase`, never deletes a file itself and never stops a tool. The tools get
  a fixed environment, because a user can change the one of the helper.
  `SoftwareDistribution` has no documented tool for a clean, so the page shows its size and opens Storage Sense.
- **WSL and Docker.** The page shows the size of each disk file and opens the instructions of the maker. A compact of a disk needs all distributions to stop
  and can damage the file when the power fails, so it is not a part of this page.
- **The page Apps** (`pcapps.h`). The entries of the Uninstall keys. The size comes from the entry, else from a measurement of its folder. The last use comes from
  `UserAssist`, which Microsoft does not document, so it can be absent. Conqueror starts the own uninstaller of the app with its windows, never a silent one.
  When the entry is gone, a scan with `--removed <app>` finds the folders with the name of the app, with no age limit. A folder with only one word of the name needs 30 days without use, because
  other apps can use it. They are in "Review first" and have no mark. The app counts as gone after three looks without its entry, when the uninstaller has ended and no entry has its name.
- **The page Startup.** The switch writes the value of Task Manager (`StartupApproved`) for the entries of this user. The entry itself does not change. For the entries
  of all users, the page opens Settings.
- **Tests.** `test_winclean` has a false Windows and is its own helper. `test_pcapps` maps the registry to a private hive. A hidden test and
  `CONQUEROR_PC_SAMPLE=1` (developer tools) show made-up lists, and no button changes the PC. The tools of Windows did not run on a real PC: test them in a
  virtual PC with a snapshot.
