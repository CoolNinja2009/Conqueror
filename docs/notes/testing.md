# Tests and measurements

## Run the tests

```powershell
ctest --test-dir build-msvc -C Release
```

All tests run in disposable folders under `%TEMP%`. The list below describes the main tests. `ctest` runs more
tests than this list.

| Test | What it checks |
|---|---|
| `test_addr` | Address bar rules: paths, quotes, `%VARS%`, commands, `>`, programs, protocols, UNC folders and suggestions. |
| `test_fs` | Folder loads: empty and invalid folders, natural order, a new sort, hidden items, identity after a rename, change watches, and release of a listing during a load. |
| `test_search` | Query syntax, its errors and ranks, and the search walker: nested results with their folders, filters and paths, hidden items, sort of all results, invalid roots and fast cancel. |
| `test_watch` | Watch history: checkpoints after a restart, a rename, a replaced file, session order, Mark watched, Clear progress, Clear playback history and private playback. |
| `test_media` | Video lengths from the property system, cache and invalidation, dropped requests, and Clear thumbnails. |
| `test_player` | A fake mpv pipe: checkpoints on pause, seek, end, crash and quit, playlists, private playback, and how Conqueror finds mpv and VLC. |
| `test_db` | Saved state: first open and migrations, settings after a reopen, queued jobs, and damaged, read-only and newer files. |
| `test_plat` | The platform layer through its interface only: Unicode names, long paths, hard links, junctions, a denied folder, a missing path, the watcher, threads, a process with a pipe, the environment, dates and icons. |
| `test_commands` | The `:` commands: `:edit` next to a folder `edit` and an `edit.exe` on PATH, subcommands and typed arguments, quotes, `;` and line breaks, placeholders and their errors, completion, and dangerous text that must never run. |
| `test_edlibs` | Each tree-sitter grammar loads, each query compiles, a sample of each language parses, and PCRE2 with UTF-8. |
| `test_edfile` | Text file types, each encoding and line ending, mixed line endings with edits and undo, the save after an edit, each save failure with proof that the bytes stay, a crash test that stops a save at random points, kept metadata, a symbolic link, the loader and the hex reader. |
| `test_eddiff` | The line diff: edge cases, the step limit and the time on 500,000 lines. |
| `test_edfixture` | Makes the text fixture of `tools\make_text_fixture.ps1` in `%TEMP%`, loads each file, checks its encoding, BOM and line endings, saves it without a change and compares the bytes. |
| `test_edwatch` | The file watch: a write, a new time, a rename, a move, a delete, a file that comes back, polled folders and a fast stop. |
| `test_edbig` | The large-file reader on a generated 40 MB file: line count, random lines, a line of 1 MB, UTF-16, find, copy, cancel and the close time. |
| `test_edsearch` | Regular expressions (literal text, case, whole word, groups, limits), folder search counts and skip reasons, cancel, and folder replace. |
| `test_edsyntax` | Syntax tokens of each language, edits against a new parse, the time budget and the symbols. |
| `check_plat` | Fails when a file outside `src/plat/` includes a Windows header. |

In the folder replace of `test_edsearch`, the bytes outside the matches stay. A replacement that is not valid
fails the file, and the test skips files that are open with changes.

### Tests that need more

- `test_search` also checks content search when it finds `rg.exe`. The build puts it beside the tests, and
  `CONQUEROR_RG` names a different one. It checks snippets and line numbers, hidden and binary files, names with
  glob characters, UTF-16 text, online-only files, long lines, errors of regular expressions, a pattern that looks
  like a flag, and a stop of rg. Without `rg.exe` (`-DSPLORER_SHIP_RG=OFF`), these checks do not run.
- `test_docsearch` makes documents of each format and searches them through `ConquerorDoc.exe` and `rg.exe`. It checks the
  place of a match, damaged and protected files, two ZIP bombs, helpers that hang, crash or send false data, a stop, and the
  text cache. To measure: `python tools/make_documents_fixture.py <new folder>`, then
  `test_docsearch --bench <folder> "quarterly lighthouse budget"`.
- With `CONQUEROR_TEST_VIDEO` set and ffmpeg available, `test_media` also checks an ffmpeg poster.
- With `CONQUEROR_TEST_VIDEO` set and the players installed, `test_player` also plays in mpv and VLC (Conqueror
  Player and the VLC helper). It stops and closes them, and checks resume after a rename and a restart.

- `python tools/test_instant.py <folder of the programs>` tests the helper of instant files with kills. `--drives` tests lost
  drives and a full disk, and `--speed` measures. The script works only in a new folder below the temporary folder.
- `python tools/test_seeds.py <folder of the programs>` tests the helper of seeds: it kills the helper at random times while programs
  read, and a local server gives errors, short answers and wrong bytes. `--seed <n>` repeats a run. `--full` (Linux) fills the disk.
- `test_seed_sys slow` needs 75 seconds. It is not in `ctest`.

### macOS

```sh
ctest --test-dir build-mac --output-on-failure
```

The APFS test makes and detaches two temporary disk images. Run it as a regular user to test denied access. The
Git timeline and visualiser tests cover their portable parts. Run the checks of the Windows service and the feed
on Windows.

## Test the app hidden (for agents)

`bare` runs Conqueror with no window, sound or mouse on the desktop, and gives a script real clicks and keys. One script takes about
1 second. A build with developer tools (the default) puts `bare.exe` next to `Conqueror.exe`.

1. Build the target Conqueror.
2. Run all scripts of `tests/bare/`: `python tools/test_hidden.py <build folder>`.
3. To see what is in the window, run `bare tree <Conqueror.exe> -- <folder>`. Each line starts with the name that a script uses.
4. Write a script for your change, and run it: `python tools/test_hidden.py <build folder> my.test`. Add it to `tests/bare/` when it tests a
   feature that stays.
5. Add `shot "a.png"` to a script to get a picture, and look at it after a visual change. The picture goes to the build folder.

The code editor has its own cases: `python tools/test_editor.py <build folder> [case]... [--shots <folder>]`. In all scripts, `wait` lets only the
time of the app pass. To wait for a real program, such as Git or a shell, use `expect`.

All commands of a script are in `../Bare/docs/TESTING.md`. These points are special to Conqueror:

- The app sees that it is a hidden test (`plat_test_run`). It uses a new state folder and its own clipboard. It does not start the helper of
  File Explorer, does not change the registry settings for folders, and does not end the session of Windows.
- Do not use `--keep-profile`: then the app uses the real state of the user.
- Files are real. A script that deletes puts the files into the real Recycle Bin. Use only disposable folders, as `test_hidden.py` does.
- Do not open a file with a program, start a task that needs an administrator, or change a disk. These show windows to the user.
- Drag from a name (`drag cell "notes.txt" to row "Alpha"`). The free part of a row starts a selection.
- Do not drag out of the window. Windows then uses the real mouse.
- `expect ... disabled` always fails on a gray button of Conqueror, and `click` on it passes, because the buttons set only `.a11y.disabled`.
  `bare tree` shows such a button as `disabled?`. In a script, click it and check that nothing changed.
- `CONQUEROR_APPEARANCE=normal`, `nexus` or `theme-ink` selects the look. `--gpu` also draws the shaders.
- `bare time <Conqueror.exe>` measures the start.

The scripts also run on Linux, without a display (`test_hidden.py`, `test_editor.py`, `test_player.py`, `test_video_editor.py`):

1. Build Conqueror. The build also puts `bare` into `<build folder>/bin`.
2. Run the scripts one after the other. A slow computer that does other work gives false failures.

A script with the line `# Windows only` does not run on Linux. `bare` drives the app without a window, so test the window itself with
`tools/linux/x11_session.sh`. A build in `/dev/shm` goes away when your last session ends (`RemoveIPC` of systemd): keep one session open.

### The pages of Clean

The pages Windows, Apps and Startup show made-up lists in a hidden test, and with `CONQUEROR_PC_SAMPLE=1` in a build with developer tools.
Then no button changes the PC. `tests/bare/clean_pages.test` goes through them. `test_winclean` has a false Windows, and `test_pcapps` has a private registry hive.

These parts run only on a real system. Test them by hand in a virtual PC with a snapshot, never on a PC with data that you need:

1. Install an update of Windows that leaves `C:\Windows.old`.
2. Open `:clean windows` and select "Check". Approve the question of Windows.
3. Compare the three sizes with "Storage" in the Settings of Windows.
4. Delete each item. Make sure that the page shows the progress and the space that it got back.
5. Select "No" at the question of Windows. The page must stay as it was.
6. Close Conqueror while an item is in work. The tool of Windows must finish its work.
7. In `:clean apps`, uninstall one app with an MSI package and one with an NSIS uninstaller. The question "Find what it left" must come after each one.
8. In `:clean startup`, turn off an app. Task Manager must show it as disabled. Turn it on again.

## Fixtures

- `tools\make_fixture.ps1` makes a folder of 100,000 files with mixed names, and empty and nested folders, for
  tests of large listings.
- `tools\make_media_fixture.ps1 -Path <folder> [-Ffmpeg <ffmpeg.exe>]` makes the video fixture for the media
  tests. It has clips of 5 s, 61 s and 5 min 30 s in mp4, mkv and webm, non-Latin names, broken files, a clip
  nested 10 levels deep, and `expected.json`.
- `tools\make_orientation_fixture.py <folder> [--many <number>]` makes JPEG photos with each of the eight EXIF
  orientations, smaller and larger than 1 MB, and three with bad EXIF data. A photo is correct when its arrow points
  up and its number reads normally. `--many 10000` adds a folder for a measurement of the scroll speed.
- `tools\test_pictures.py <build folder>` makes a small file of about 65 formats (RAW, PSD, 3D models, books) and checks the picture that
  `ConquerorDoc.exe` makes of each one. It needs Pillow. With files or folders after the build folder, it tells what each real file gives.

## Measure

- `bench_fs <folder>` measures the time to load a folder.
- `bench_fs <folder> <runs> <query>` measures a search of it. With `sort:type`, `sort:date` or `sort:size` in place of the query, it measures this order.
- `bench_copy <source folder> <target folder> [small files] [files of 4 MB] [MB of the large file]` compares the fast copy engine
  with the shell engine (Windows). The engines take turns. It shows the time of the job, and the time with the write to the disk. Do it on a quiet PC: on a
  busy one, both engines wait for the processor and the difference is smaller. `bench_copy --tree <folder> <target folder>` copies a
  real folder. It removes only what it made.
- `CONQUEROR_COPY_ENGINE=shell` starts the app with the shell engine only, for a comparison.
- `CONQUEROR_FRAMETIMES=<file>` records live frame times.

These results come from one PC with a warm cache, 100,000 files on an SSD and a 120 Hz display. They are not the
results of the reference PC in [PRODUCT_SPEC.md](../../PRODUCT_SPEC.md).

| Measurement | Result |
|---|---|
| First rows of a load (`bench_fs`) | 90 ms |
| All files loaded and sorted | 105 to 119 ms |
| Search of the same 100,000 files, with 0, 10,000 or 20,000 matches | 128 to 182 ms |
| UI pass during a fast scroll through the list | 1.1 ms typical, 1.6 ms maximum |
| Selection of all 100,000 items, then End and Home | less than 3.4 ms |
| Longest frame interval after start | one frame of 24 ms, during a reload of the 100,000 files on Back |

Frames keep pace with the display. A worker finds file types (name and icon), so a slow shell handler never stops
a frame.

## Check the visuals and record

- `BARE_CAPTURE`, `BARE_RECORD` and `BARE_EVENTS` of Bare work here. `BARE_EVENTS` gives mouse, wheel, keys and
  typed text by frame. In `text`, a backslash before a `;` types the `;`.
- `CONQUEROR_PROFILE_PANEL=none` never shows the profile panel of the first start. `=show` shows it at each plain start. Without it, the
  panel shows once with a new state folder. A run with `BARE_CAPTURE`, `BARE_RECORD` or `BARE_EVENTS` does not show it, unless
  the value is `show`. The network sheet waits until the panel has an answer. `CONQUEROR_NET_SHEET=none` turns that sheet off.
- `CONQUEROR_HOLD_TAB=1` is for hidden tests. The drag of a tab goes on after the release, until Enter. So a script can take a picture
  of the drop place. `key ctrl+enter` drops a copy, and `key escape` stops the drag.
- `CONQUEROR_APPEARANCE` selects the appearance of one run: `liquid` or `normal`, with `dark` or `light`.

## Logs for diagnosis

A run without these variables writes no log.

- `CONQUEROR_DND_LOG=<file>` records what the drag and drop code decides.
- `CONQUEROR_PREVIEW_LOG=<file>` records each change of the preview pane state, one line for each change. A line
  has the time in ms, the name, the class of the file (text, binary, unknown or none) and the state (classic,
  blank, frame, opening, editor, big or notice).
