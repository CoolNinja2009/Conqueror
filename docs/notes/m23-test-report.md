# Milestone 23: test report of the five profile features

Date: 2026-12-23. Base: `master` at `01db9ff`. The fixes are on top of this commit.

The features are: Repositories on Home, Continue watching and the Library, the photo columns, the text search in
documents, and Games. The plans are `docs/plans/m23-*.md`.

## 1. Summary

- All five features do what their plans promise on Windows. The tests found nine faults of the app. All nine are fixed (section 2).
- All five features also start and work on Linux. This was the first Linux build of the merged code (section 9).
- Ten points need a decision of the owner (section 10). They are not faults of the code.
- Section 11 lists what was not tested. Real devices, real launchers and real camera files are the largest part.

**How the app was tested.** Most checks are captures of the real program with recorded mouse and keyboard events
(`BARE_EVENTS`), a state folder of its own and made-up files. "Live" in the tables means this. "Unit test" means that only
an automated test shows the result. "Code" means that only the source code was read.

**Appearances.** Each view was captured in Liquid, Normal and Nexus, with dark and light colours, and in a small and a large window.
The single actions of a view were tested in Normal with dark colours. They were not repeated in each appearance.

## 2. Faults that are fixed

| No. | Feature | Fault | Commit | Test |
|---|---|---|---|---|
| 1 | Continue watching | In split view with Home in both panes, the window drew without a stop: 3,562 frames and 9.3 s of CPU time in 9 s. Now it is 285 frames, and 0.0 s after the start. "Show all" also stays in its own pane. | `198c189` | Live |
| 2 | Continue watching | A card showed the raw file name. It shows "The Glass Harbor (2019)" or "Tidewater S01E02" now. | `87ee88e` | `labels` in `test_libname` |
| 3 | Repositories | When the block was off and Home was open, `:repos` gave the keys to Quick access. | `6d71033` | Live |
| 4 | Photo columns | After a rating of more than 16 files, the selection was gone. The next command then had no files. | `4dd6c99` | Live |
| 5 | Library | A new file below a hidden folder came into an open library. The full scan does not add such a file. | `83ca232` | `change_in_hidden_folder` in `test_library` |
| 6 | Repositories | One repository in the temp folder started a scan of the temp folder. Home then showed repositories that nobody opened. | `a2b0c08` | `no_scan_of_the_temp_folder` in `test_repos` |
| 7 | Games | `:games add` accepted a file that is not a program, for example a text file. | `212270b` | Live |
| 8 | Filter (`rating:` and others) | The Enter that ran `:filter` also selected the first file of the full list. The filter could then hide this file, but the status line still counted it. | `d4be6d8` | Live |
| 9 | Linux build | A developer build did not know `CONQUEROR_DEV_TOOLS`. `CONQUEROR_GAMES_ROOT` had no effect, so a test run read the real Steam folder. | `559dd41` | Live on Linux |

Two checks of `test_games` were not correct for Linux and failed there. They are correct now (`e697b77`).

## 3. The three things that were seen in captures

| Observation | Result |
|---|---|
| Continue watching shows raw file names | A fault. Fixed (no. 2). |
| Repositories shows a repository of the temp folder that nobody opened | A fault. Fixed (no. 6). A repository in the temp folder that a tab opened still shows. |
| In Liquid, the right half of the Games view is lighter | Not a fault. The glass shows the content behind the window. The area changes with that content, and Home has it too. |

## 4. Programmer: Repositories (`m23-home-repositories.md`)

| Promise | How | Result |
|---|---|---|
| The block shows after Quick access in all three appearances, and nothing shows without a repository | Live | Pass |
| A row has icon, name, branch, path, changes and age | Live | Pass |
| A click opens the folder | Live | Pass |
| A middle click opens a new tab | Code. The test events have no middle button | Not tested live |
| Six rows, "Show all (14)", two columns in a wide window, one column in a narrow window | Live, 14 repositories | Pass |
| The right-click menu has Git timeline, Open with Code, Find in folder and Remove from this list | Live. Remove was used, the other three were only seen | Pass |
| `:repos` shows all rows and gives the keys to the first row | Live | Pass after fix 3 |
| `:repos <name>` opens it. An unknown name gives a message | Live | Pass |
| `:repos remove` removes it, and Ctrl+Z brings it back | Live | Pass |
| The switch in Settings > Layout > Home | Live, all combinations of the three switches | Pass |
| The scan looks one level deep next to known repositories, one time in 10 minutes | Live: 11 repositories came at the next start | Pass |
| A visit counts for the root. Worktrees, submodules and temporary copies follow their rules | Unit test | Pass |
| Clear recent locations clears the list | Live | Pass |
| Without `git.exe`, only the change mark is not there | Unit test of the files that it reads, and code | Not tested live |

## 5. Media fan: Continue watching and the Library (`m23-media-library.md`)

| Promise | How | Result |
|---|---|---|
| One row of cards on Home, "Show all" opens the rest, the newest is first | Live | Pass after fixes 1 and 2 |
| The limits for time and percent, 24 videos at most | Unit test | Pass |
| Remove with the button and with Delete hides the card and keeps the position | Live | Pass |
| Private playback hides the block | Live | Pass |
| Clear playback history empties the block | Live | Pass |
| A file that is gone gives one message, and its card goes away | Live | Pass |
| A drive that is not connected, a remote location | Unit test for the drive, code for the remote location | Not tested with a device |
| `:library`, the row in the sidebar and its switch | Live, with the mouse | Pass |
| Nothing is scanned before the user adds a folder | Live | Pass |
| Films, Series and Music, the pages of a series and an artist, search, sort, keys, Esc and Backspace | Live | Pass |
| "Other videos" for clips without a year | Live | Pass |
| Continue on the page of a series | Live. A stub replaced the player | Pass |
| The menu is the menu of the file. No action changes a file | Live and code | Pass |
| A change in the folder comes into the open view | Unit test | Pass after fix 5 |
| A folder that is not connected shows a message and keeps its cache | Live and unit test | Pass |
| A damaged `library.cache` starts a new scan | Live | Pass |
| 30 of 60 folders disappear during the scan | Live | Pass, no message and no crash |
| The program closes during the scan and continues at the next start | Live | Pass |

## 6. Creator: the photo columns (`m23-photo-columns.md`)

| Promise | How | Result |
|---|---|---|
| Three columns that the header menu shows. Sort. Files without a value come last | Live | Pass |
| Group by rating and by month | Live | Pass |
| The user drags a column to a new place. It stays there after a restart | Live | Pass |
| The row of stars shows only for files that can hold a rating | Live | Pass |
| A click on a star, and a second click on the same star | Live. The value in the file was read again | Pass |
| `:rate 4` on 22 different files | Live: 15 changed. The message counted the 7 that could not change | Pass after fix 4 |
| `:rate 9`, no selection, a PNG file | Live: a clear message for each | Pass |
| Ctrl+Z after a rating | Live | Pass |
| A file that is read-only, and a folder that refuses writes | Live: a message. All files stay as they were | Pass |
| Tags stay after a rating | Live | Pass |
| Stars on thumbnails | Live | Pass |
| `rating:>=4` and `rating:none` | Live | Pass after fix 8 |
| Dimensions follow the EXIF orientation | Live: orientation 3, 6 and 8 | Pass |
| A TIFF file keeps its pixels, pages and bit depth | Six types of TIFF, compared by a script | Pass, but see section 10 |
| The saved column state of an older version | Unit test | Pass |

**Orientation.** With the current Bare, thumbnails, the preview pane and Quick look show a photo upright
(orientation 3, 6 and 8). The open item in the task list is closed.

## 7. Student or office: text search (`m23-document-search.md`)

| Promise | How | Result |
|---|---|---|
| Text in PDF, DOCX, XLSX, PPTX and OpenDocument files, with the page, slide or sheet | Live, 1,000 documents | Pass |
| No match gives a clear message. Esc stops the search | Live | Pass |
| Damaged, empty, encrypted and locked files, and a 300 MB ZIP bomb | Live: "18 documents not fully read". The 4 correct files gave results. No stop | Pass |
| A path of 437 characters and an unusual name | Live | Pass |
| Limits for time and text, a helper that hangs or ends | Unit test, on Windows and Linux | Pass |
| The memory limit of a helper | Code. The helper works below the limit on Windows and Linux | The limit itself was not reached |
| The second search uses the cache | Live and measured | Pass |
| "Search inside documents" off | Live: no document result and no cache file | Pass |
| "Keep document text" off | Live: results, and no `doctext.db` | Pass |
| Clear document text | Unit test. The row was seen in the sheet | Pass |
| Files on removable drives and EFS files are not kept | Code | Not tested |

Nexus shows search results as cards. A card has no place for the line and the page. This comes from the Nexus layout.

## 8. Gamer: Games (`m23-games.md`)

| Promise | How | Result |
|---|---|---|
| Steam, Epic Games, GOG, Xbox and game folders | Live, 21 made-up games | Pass |
| Damaged manifests, add-ons and tools do not show | Unit test | Pass |
| Sort, search, keys, the totals of the drives, a drive that is not connected | Live | Pass |
| A double-click opens the folder and starts no game | Live | Pass |
| Add a program, add a folder, a path that does not exist | Live | Pass after fix 7 |
| Edit, and Remove from Games. The files stay | Live | Pass |
| Mods and saved games show only when the folder is sure | Unit test. The menu was seen | Pass |
| Play | Live in test mode, which starts no program. The time of the last play is saved | Pass |
| Play time | Unit test | Pass |
| Uninstall | Seen in the menu only | Not tested |
| The Home block: last played, or the largest games. A click opens the view | Live | Pass |
| The switch `home.games` | Live | Pass |

### What goes to the internet

| Question | Answer |
|---|---|
| Hosts | `store.steampowered.com`, `api.steampowered.com` and `shared.akamai.steamstatic.com` |
| What is sent | The name of a game without a cover, or its number in the store. The language and the country are fixed values. There is no account |
| When | When Games or its Home block needs a cover or details, and when the sheet "Add game" opens |
| Seen live, switch on | Connections only to addresses of these hosts. Port 443 only |
| Seen live, switch off | No connection, also after a click on a game. No cache file |

## 9. Tests across the features

| Test | Result |
|---|---|
| Home with all combinations of the three switches, in all appearances, 1280 x 1000 and 760 x 900 | Pass |
| Library, Games, Clean, Recycle Bin, Editor, a folder and the sidebar one after the other | Pass. The correct view always shows. `:clean` over the Recycle Bin also works |
| Split view and several tabs | Pass after fix 1 |
| High contrast: Home, Library and Games | Pass |
| Each new switch in Settings | Seen. Four were changed with the mouse and saved. The others were changed in the saved settings |
| Clear history | Pass. Each list asks before it is cleared |
| Restart | Pass. Folders, switches and session stay |
| Portable mode | Pass. All state is next to the program |
| `state.db` from version 15 and 16 | Pass. It becomes version 17. The videos and repositories stay |

### Linux

The Arch VM of `tools/linux/` was on, so its setup did not change. The merged code was built there in a folder of its own.

- The build has no error. It has warnings, for example `-Wpedantic` in `src/play/mpvlib.c`. The Linux build had such warnings before.
- All 76 tests pass. `edfixture` needs `CONQUEROR_TEXT_FIXTURE`, and passes with it.
- Captures show Home, the Library, Games, the columns, `:rate`, thumbnails and a document result.
- This closes the Linux build checks of all five features. A real computer and real launchers stay open.

### Measurements

Other builds used the PC during the tests. The first column of results is from a time with 30 to 60% load, the second from a time with 60 to 87% load.

| Measurement | Plan | Less load | High load |
|---|---|---|---|
| 10,000 photos, all values for Sort by rating | 1.5 s | 1.5 to 1.8 s | More than 9 s for new files that the virus scanner did not know |
| UI pass, scroll with the columns off (typical, 99%) | 0.54, 2.8 ms | 0.35, 0.62 ms | 0.61, 4.5 ms |
| UI pass, scroll with the columns on | 0.58, 1.2 ms | 0.42, 0.88 ms | 0.93, 12.0 ms |
| UI pass, scroll with Sort by rating, first read | 0.57, 1.0 ms | 0.71, 2.3 ms | 0.87, 9.4 ms |
| 10,000 photos: memory, time to quit | none | 161 to 170 MB, 0.13 to 0.22 s | 160 to 170 MB, 0.3 to 1.0 s |
| 1,000 documents, first search (first result, all) | 0.23, 1.7 s | 0.18, 1.3 s | 0.35, 8.4 s |
| 1,000 documents, second search | 0.13, 0.13 s | 0.11, 0.11 s | 0.2 to 0.3, 1.0 s |
| 1,000 documents, cache file | 27.8 MB | 27.8 MB | 27.7 MB |
| Library, 50,000 files: UI pass (typical, 99%, longest) | 0.6, none, 37 ms | not measured | 0.31 to 0.46, 13, 48 ms |
| Library, 50,000 files: memory, time to quit | none | not measured | 212 to 222 MB, 0.3 to 1.6 s |
| Library, 50,000 files: tags and lengths | 80 files each second | not measured | about 30 files each second |

The first read of the tags in a library of 50,000 files takes 10 minutes or more. It runs in the background, uses about half of one
processor core, saves its work, and continues at the next start. The view is usable during this time.

## 10. Points for a decision

These points work as they are written. A change is a product decision, so nothing was changed.

1. "Find game covers online" is on by default. The first Home with the Games block can send the names of games.
2. The sheet "Add game" sends the name of the folder before the user agrees to it.
3. Clear history has no row for games (times and covers) and no row for the library cache.
4. "Clear thumbnails" also counts the values of photos, but its text says "video lengths".
5. A program that the user added and then removed from Games can come back, when it is in a usual games folder.
6. A rating writes a TIFF file again with LZW compression. The pixels stay the same, but the size changes.
7. The Library and Games show in one tab at a time.
8. After the Recycle Bin closes, the view that was open before shows again.
9. A date in a sheet is a number in the file. A search for the date on the screen finds nothing.
10. In Nexus, a search result shows no line and no page.

## 11. Not tested

- **Devices:** a USB drive that goes away, a network drive, a phone, and an online-only file of a real cloud service.
- **Files:** RAW photos of real cameras (CR2, CR3, NEF, ARW, DNG), HEIC, EFS files, and documents that Office or LibreOffice saved.
- **Games:** a real launcher, a real game, Uninstall, and play time with a real process in the app.
- **Mouse:** the middle click, and a new width for the new columns.
- **Programs:** the setup program, macOS (it does not have these features), and a real Linux computer.
- **A PC without other work:** all measurements had other programs at the same time. The Library has no measurement with less load.
- `arcengine` failed one time in an earlier session, for an unknown reason. It did not fail in this one.

## 12. How to do these tests again

1. Set `CONQUEROR_STATE_DIR` to a temporary folder. Set `CONQUEROR_NET_SHEET=none`.
2. Set `CONQUEROR_MPV` to a program that does nothing. A click on a card then starts no player.
3. Make the files with `tools/make_media_fixture.py`, `tools/make_documents_fixture.py` and `tools/make_games_fixture.ps1`.
4. Set `CONQUEROR_GAMES_ROOT` to the games fixture, and `games.online` to 0.
5. Record with `BARE_EVENTS`, `BARE_CAPTURE` and `BARE_CAPTURE_FRAMES`. Give `BARE_FIXED_DT` in seconds (0.0167), not in milliseconds.
