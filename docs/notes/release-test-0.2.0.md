# Release test of Conqueror 0.2.0

This version is now **1.0.0** (`docs/notes/release-0.2.0.md`). Read 1.0.0 for each 0.2.0 below.

This is the full test before the first public release. Run it on the **main PC** (the PC with the Linux VM `Arch` and the spare 2 TB drive).
Do not run it on the second PC (user folder `MKS`): it has no spare disk, and the task list forbids disk tests there.

A Claude Code session can run most of this file. Give it this text:

> Run docs/notes/release-test-0.2.0.md on this PC. Start at section 1. Do the steps marked A. Stop and ask me at each step marked O.
> Correct the faults with the procedure in section 11. Keep the report of section 13 up to date after each part.

| Mark | Who |
|---|---|
| A | The assistant, without a question |
| O | The owner: hands, eyes, a password, an administrator prompt, or a decision |
| A+O | The assistant prepares and checks. The owner does the physical step |

## 0. Decide this first

**Two releases, two gates.** The release checklist (`docs/notes/release-0.2.0.md`) gives the date 2026-12-26. The default setup program cannot
change a disk (`CONQUEROR_DISK_WRITES=OFF`). Keep that default for 0.2.0:

| Gate | What it permits | Parts that must pass |
|---|---|---|
| **G1** | Publish 0.2.0, which only looks at disks | 1 to 5, 9 and 10 |
| **G2** | A later release that can change disks | G1, and 6 to 8 |

The reason is time. One complete read of a 2 TB drive takes hours, and an erase with a check needs two passes. A fault in the disk writer
also needs a correction, a review and a new run of all disk tests. That does not fit in one day together with the rest.

| Average speed of the drive | One pass of 2 TB | Erase with a check |
|---|---|---|
| 100 MB/s (USB hard disk) | 5.6 hours | 11.1 hours |
| 150 MB/s | 3.7 hours | 7.4 hours |
| 400 MB/s (USB SSD) | 1.4 hours | 2.8 hours |

**No test can prove that a program has no faults.** This plan finds the faults that lose data, stop the app or stop a usual task.
Section 12 lists what stays untested.

### Order of the day

| Block | Parts | Can run at the same time |
|---|---|---|
| 1 | 1 (prepare), 2 (build and tests) | The Linux build in the VM (part 9), after the Windows build ends |
| 2 | 3 (start time) | **Nothing.** A busy PC makes the numbers wrong |
| 3 | 4 (workflows), 5 (failures without a spare disk) | Part 9 in the VM |
| 4 | 10 (setup program), then the decision G1 | |
| 5 | 6 (virtual disks) | No other disk program |
| 6 | 7 and 8 (the 2 TB drive) | No other disk program. Start R2 or R12 in the evening |

Stop at the first fault of severity S0 (section 11). Do not go on with the plan until it is corrected.

## 1. Prepare

### 1.1 Get the correct source

On 2026-12-25, nine changed files were only on the second PC and not in a commit: the licenses of the Rust crates and of Ravager, with their notes. This plan and
`tools/measure_start.ps1` are there too.
Commit and push all of them there first. Without them, the setup program has wrong license data.

| ID | Who | Step | Pass |
|---|---|---|---|
| P1 | O | Commit and push the open changes of the second PC | `git status` is clean there |
| P2 | A | On the main PC: `git pull --ff-only`, then `git status -sb` | Clean, and level with `origin/master` |
| P3 | A | Compare the HEAD of `..\Bare` and `..\Ravager` with `.github/pins.env` | Both are the same as the pins |
| P4 | A | Look for `..\libmpv\libmpv-2.dll`, NSIS 3, Visual Studio 2022, `cargo`, `go`, `python` | All are there. Without libmpv the setup program has no player, and no error tells you |
| P5 | A | Free space: 60 GB on the build drive, 20 GB on the drive of `%TEMP%` | Yes. The disk suite needs 15 GB in `%TEMP%` |
| P6 | O | Make a backup of the important files **outside this PC**, and open one file from it | The file opens. Without this, do not start parts 6 to 8 |
| P7 | O | Connect the power supply. Turn off sleep and automatic restarts of Windows Update for the day | Done |

### 1.2 Keep the real settings safe

Close Conqueror first. This copy is also the state for the test T2.

```powershell
$app = Join-Path $env:LOCALAPPDATA 'Conqueror'
$copy = Join-Path $env:USERPROFILE 'conqueror-state-before-test'
if (Test-Path -LiteralPath $copy) { throw "$copy is already there. Choose another name." }
if (Get-Process Conqueror -ErrorAction SilentlyContinue) { throw 'Close Conqueror first.' }
if (Test-Path -LiteralPath $app) { Copy-Item -LiteralPath $app -Destination $copy -Recurse }
```

All tests use a new state folder, except where a test says otherwise. Set these variables in each test window:

```powershell
$env:CONQUEROR_STATE_DIR = (New-Item -ItemType Directory -Force "$env:TEMP\cq-release\state").FullName
$env:CONQUEROR_NET_SHEET = 'none'
$env:CONQUEROR_PROFILE_PANEL = 'none'
```

### 1.3 Make a folder for the results

Put all logs, captures and JSON files in `%USERPROFILE%\cq-release-results`. Do not commit them: they can hold names of files and serial numbers.

### 1.4 The permission for the 2 TB drive

The scripts accept a real disk only with its exact serial number, model and size. The owner fills in this table. The assistant never fills in
the last two rows.

| Question | Answer of the owner |
|---|---|
| Model, as `Get-Disk` shows it | |
| Serial number | |
| Exact size in bytes | |
| Bus | Must be `USB` for `tools\test_disks.ps1` |
| Is it a hard disk or an SSD? | |
| "All data on this drive can be lost forever" | yes / no |
| Permission for this drive and this day, with the date | |

If the drive is inside the PC (SATA or NVMe), `tools\test_disks.ps1 -RealDisk` refuses it. Put it in a USB case. **Do not remove this
check from the script**: it protects the internal disks.

Disconnect all other USB disks before parts 6 to 8. Fewer disks mean fewer wrong targets.

## 2. Build and automatic tests

### 2.1 Three builds

| Build | Folder | Settings | Use |
|---|---|---|---|
| Development | `build-rel-dev` | The defaults: developer tools and disk writes on | The tests, and parts 6 to 8 |
| Release | `build-rel` | `tools\make_installer.ps1 -Build build-rel` | Parts 3, 4 and 10. **This is what users get** |
| Linux | in the VM | Part 9 | Part 9 |

The release build crashed at its start one time while all tests of the development build passed. So do parts 3 and 4 with the **release** build.

```powershell
cmake -S . -B build-rel-dev -G "Visual Studio 17 2022" -A x64
```
```powershell
cmake --build build-rel-dev --config Release --parallel
```
```powershell
tools\make_installer.ps1 -Build build-rel
```

### 2.2 The tests

```powershell
ctest --test-dir build-rel-dev -C Release -j 4 --output-on-failure --output-junit "$env:USERPROFILE\cq-release-results\ctest.xml"
```

Some tests have limits of time and can fail on a busy PC (`edsearch`, `gitedit`, `disks_admin`, `seeds`, `vedit_export` did that before). So run
the failed ones again, one at a time:

```powershell
ctest --test-dir build-rel-dev -C Release -j 1 --rerun-failed --output-on-failure
```

| ID | Who | Test | Pass |
|---|---|---|---|
| B1 | A | The full `ctest` above. It includes the disk tests with false engines | 0 failures after the second run. Write down each test that needed it |
| B2 | A | The failed tests of the first run, 5 times each, alone | 5 of 5. A test that fails one time in 5 is a fault, not bad luck |
| B3 | A | `edfixture` with `CONQUEROR_TEXT_FIXTURE` set to a folder of `tools\make_text_fixture.ps1` | Pass, and not skipped |
| B4 | A | `media` and `player` with `CONQUEROR_TEST_VIDEO` set to a video | Pass |
| B5 | A | `python tools\test_instant.py build-rel-dev\bin\Release`, then with `--drives` | No partial file after a kill |
| B6 | A | `python tools\test_seeds.py build-rel-dev\bin\Release` | No wrong bytes |
| B7 | A | `python tools\test_stale_list.py <Conqueror.exe>` and `python tools\test_tab_drag.py <Conqueror.exe>` | All cases pass |
| B8 | A | `tools\test_picker.ps1 -Exe <Conqueror.exe>` | Pass |
| B9 | A | `tools\test_dialogs.ps1 -Bin <folder>`, again with `-X86`, and `python tools\test_dialog_catch.py <folder>` | Pass. It registers the dialog DLL for a short time, so close other apps with open dialogs |
| B10 | A | `tools\a11y_keys.ps1 -Exe <Conqueror.exe>` | Each capture shows the expected sheet and a visible focus |
| B11 | A | In GitHub Actions: Build, Lint and Helpers for the commit to release | Green. Only names in `known_failures` can fail |

Write down each **skipped** test with its reason. A skipped test is not a pass.

## 3. Start time

The target is a warm start of 300 ms or less. The last measurement was 250 ms (2026-12-17, `docs/notes/m5-release-pass.md`). Many features came after it.

`tools/measure_start.ps1` starts the app, closes it, and shows the slowest phases. Let the PC rest for 5 minutes first, and stop all builds and the VM.

```powershell
tools\measure_start.ps1 -Exe build-rel\bin\Release\Conqueror.exe -Runs 11 -Out "$env:USERPROFILE\cq-release-results\start-new.csv"
```

| ID | Who | Case | Pass |
|---|---|---|---|
| T1 | A | A new state folder (the command above) | Median 300 ms or less, and no run above 600 ms |
| T2 | A | `-State` with a **second copy** of the real state from 1.2 | At most 100 ms more than T1. This is what a user has after some weeks |
| T3 | A | `-Folder` with 100,000 files (`tools\make_fixture.ps1`) | At most 50 ms more than T1 |
| T4 | A+O | Restart the PC, wait 2 minutes, then run with `-Runs 2`. Read run 1 | 1.5 s or less. Do it 3 times |
| T5 | A+O | The saved session has a tab on a USB drive. Remove the drive, then start | The window comes in the usual time. The tab shows that the folder is not available |
| T6 | A+O | A pinned folder on a network computer that is off | The usual time. A wait of 5 to 30 s is a typical fault here |
| T7 | A+O | The 2 TB drive sleeps (wait until its motor stops), then start on Home and on This PC | The window does not wait for the motor |
| T8 | O | Disconnect the internet, then start | No difference |
| T9 | A | The installed app: with `:fm on`, open a folder from the desktop and with Win+E | The folder shows in about the time of T1. No Explorer window flashes |
| T10 | A | `Conqueror.exe --version`, then `--picker open` | The picker shows in 500 ms or less |
| T11 | A | Quit: the column `exit` of T1 to T3 | 500 ms or less, and 3 s or less with work in progress. No process of Conqueror stays, except helpers with work |
| T12 | A | The app at rest for 10 minutes on Home | CPU near 0%. No frames in Normal. Liquid makes 1 frame each 2 s by design. The memory does not grow |

### When a start is slow

The script names the phase. Each name is a `mark(...)` in `main` of `src/main.c`, and the time of a phase ends at its mark.

| Slow phase | Look here first |
|---|---|
| `ole` | Portable mode, `bare_prepare` |
| `db` | Size of `state.db`, a migration, the virus scanner |
| `settings`, `shell`, `places` | A drive or network folder that does not answer |
| `folder icons` | Pins on a slow drive, shell icons that are asked for on the UI thread |
| `loads` | History, views, tags, sizes, tree cache or storage records that read too much before the window |
| `arc` | The start of profiles, rules, plugins, editor, downloads, remote |
| `window` | The graphics driver (about 165 ms are normal), the first use of a new driver |
| `fonts`, `look`, `open` | The restored tabs, a theme file |
| `frame 1 built` | Work inside the first frame: icons, `stat` calls, `git` |

How to correct it:

1. Prove the cause: change one thing in the state folder (for example, remove `state.db` from the copy) and measure again.
2. Move the work after the first frame or to a worker. Never remove a check of data to make the start faster.
3. A file call on the UI thread for a path that can be on a network or a sleeping drive is always a fault, even when it is fast today.
4. Measure T1 to T3 again with 11 runs each. Accept the change only when the median is better by more than the spread of the runs.

### Speed after the start

| ID | Who | Test | Pass |
|---|---|---|---|
| T20 | A | `bench_fs <folder of 100,000 files> 6` | First rows in 200 ms or less |
| T21 | A | Scroll these files with `CONQUEROR_FRAMETIMES` (procedure in `m5-release-pass.md`) in Liquid, Normal and Nexus | 95% of the intervals are 16.7 ms or less |
| T22 | A | The same in a folder of 3,000 photos as thumbnails | The same |
| T23 | A | `bench_copy <source> <target>` | The fast engine is not slower than the shell engine |
| T24 | A | A script opens and closes 200 tabs, then changes the folder 1,000 times | The memory returns to within 20% of its start value. The count of handles does not grow |

## 4. Workflows

Use the **release** build. Each row is something that a user does, from start to end. Do the group "each day" in Liquid **and** Normal, and one
time in Nexus. Use fixtures (`tools\make_*_fixture.*`), not personal files. `docs/notes/m3-manual-test.md`,
`file-ops-manual-test.md`, `m5-manual-test.md` and `search-test-plan.md` have more detailed steps.

For each row write: pass, fail or not done, the time, and a capture when it fails.

### 4.1 First start

| ID | Workflow | Pass |
|---|---|---|
| W1 | Clean PC or Windows Sandbox: install, start, answer the profile panel, open a folder, copy a file, open an archive, play a video, uninstall | No missing DLL, no error, no file left except your own |
| W2 | Start with each of the 7 profiles, then `:profile none` | The view changes as the panel says, and goes back. No feature is gone |
| W3 | Skip the panel | The app works. The panel does not come again |
| W4 | A Windows user name with spaces and with letters such as `ü` or `अ` | Start, copy, archive, preview and player work |
| W5 | A standard user without administrator rights | Everything except disk work and protected folders works. The questions are clear |

### 4.2 Each day (Liquid and Normal)

| ID | Workflow | Pass |
|---|---|---|
| W10 | Address bar: a path, `%TEMP%`, `C:/Windows`, a quoted path, a path that does not exist, an empty folder, a folder without permission | The correct folder or a clear message. Back and Up work after each one |
| W11 | Paste 5 lines of text with `;` and `:delete` in them into the address bar, and do not press Enter | **Nothing runs** |
| W12 | 10 tabs, split view, drag a tab to a new window and back, close, reopen, quit, start | All tabs come back with their folder and view |
| W13 | New folder, rename (also `CON`, `a:b`, a name with a dot at its end, 255 letters), delete, Undo | The bad names are refused with a reason. Undo brings the file back |
| W14 | Copy 5,000 small files and one file of 10 GB at the same time. Pause, stop one, let the other end | Equal hashes. No partial file of the stopped copy |
| W15 | Copy onto existing names: Replace, Skip, Keep both, for one and for all | The result agrees with each choice. No file is lost |
| W16 | Move between two drives, and stop in the middle | Each file is complete in the source or in the target. **None is missing in both** |
| W17 | Drag and drop with Explorer, a browser and an e-mail app, in both directions, with left and right button | Correct copy, move or link |
| W18 | Bulk rename of 500 files, with a cycle (a to b, b to a), then Undo | Correct names, and the old names after Undo |
| W19 | Delete a file that is open in Word, and a folder that a terminal uses | The name of the program. Nothing is half deleted |
| W20 | Recycle Bin: restore one item, restore to a folder that is gone, empty | Correct. Empty asks first |
| W21 | Names: 300 characters of path, emoji, Arabic, two names that differ only in Unicode form, a space at the end | Open, copy, rename, delete and archive work |
| W22 | Sort, Group by, columns, layouts, filter, hidden files, extensions. Quit and start | Each folder keeps its view |
| W23 | Right-click on a file, a folder, empty space, a drive, a pin and a tab. Open "Show more options" | Each item does what it says. No crash from a shell extension |
| W24 | F11, two monitors with different scaling, 100%, 150%, 200%, a monitor that is removed | Sharp text. The window is never outside the screens |

### 4.3 Find, look and read

| ID | Workflow | Pass |
|---|---|---|
| W30 | Name search in a folder, in all drives, with `rating:>=4`, a regular expression and a bad expression | Correct results compared with `Get-ChildItem`. The bad one has an explanation |
| W31 | Content search in 1,000 documents (`tools\make_documents_fixture.py`) | Each `docmark` word is found with its page, slide or sheet |
| W32 | Stop a search, change the folder during it, delete a found file | No crash, no old results |
| W33 | Quick look (Space) and preview (Alt+P) for the fixture of `make_quicklook_fixture.ps1`, plus real DOCX, XLSX, PPTX, PDF, HEIC and RAW files | A picture or a clear "no preview". A damaged file never stops the app |
| W34 | Metadata editor: change EXIF and ID3, then Undo. `:rate 5` on a JPEG, PNG and TIFF | The picture data stays the same. Other programs read the values |
| W35 | Thumbnails of 5,000 photos and 200 videos, with a fast scroll | No freeze, correct orientation |

### 4.4 Archives

| ID | Workflow | Pass |
|---|---|---|
| W40 | `make_archive_fixture.ps1`: open, extract and test each archive | Results as in `expected.json` |
| W41 | The archives in `unsafe\` | **No file outside the target folder** |
| W42 | Make ZIP, 7z, a split 7z and an encrypted 7z. Open them in 7-Zip | Equal hashes |
| W43 | Stop a compression, and end `ConquerorArc.exe` in Task Manager | A clear message. The original archive is not changed. No temporary file stays |
| W44 | Extract to a drive with too little space | A clear message, no hang |

### 4.5 Tools

| ID | Workflow | Pass |
|---|---|---|
| W50 | Clean: each of the 5 levels on a **fixture folder**. Read "Why is it here?" for 20 items. Clean, then Undo | Only marked items go to the Recycle Bin, and all come back |
| W51 | Clean on the real user folder: **scan only**. The owner reads the items of Surface and Mid-level | No document, no key, no saved game and no source of a Git repository in the list |
| W52 | Tree on a drive with 500,000 files, zoom, filters, delete a file in it from Explorer | The total agrees with `dir /s` within the skipped folders. The map updates |
| W53 | Storage graph: folder, drive, This PC, CSV export, limit, note | The last point agrees with the used space in Windows |
| W54 | Duplicates and Compare with `make_compare_fixture.ps1`, then a sync | As in `expected.json`. The sync shows its list first |
| W55 | Seeds: `:shrink` for a file with a copy, open it, delete the source, `:seeds back-all` | Always the correct bytes, or a clear error. Conqueror warns before the source goes |
| W56 | Instant copy of 20 GB. Play a video from it at once. Quit Conqueror during the copy | The video plays, the copy ends, the hashes are equal |
| W57 | Tags, labels, smart folders, workspaces, folder icons, hashes, terminal, `:whoami` | Each one works and is there after a new start |
| W58 | Rules: a rule that moves files, its dry run, a real run, Undo, and a rule with a fault | The dry run changes nothing. The fault has a line number |
| W59 | Plugins: install, review, change one byte of a signed plugin | The changed plugin does not run |
| W60 | Portable mode: from a USB stick, on a second user account | All state is on the stick |

### 4.6 Media, code and Git

| ID | Workflow | Pass |
|---|---|---|
| W70 | Play in Conqueror Player, mpv and VLC. Pause, close, resume. Kill the player during play | It resumes at the place, or at most one checkpoint (5 s) before |
| W71 | Library and Continue watching with `make_media_fixture.py`, then with a real folder | Correct groups. No file is changed |
| W72 | Video editor: trim, split, join, crop, speed, fade, export with a hardware encoder and without | The video has the correct length, picture and sound |
| W73 | Stop an export, and close the app during an export | A question, or a continue. The source is not changed |
| W74 | Editor: each file of `make_text_fixture.ps1`: open, change, save | Encoding, BOM and line endings stay |
| W75 | Editor: change the file in another program, then save. Then a read-only file and a full disk | A question. No text is lost |
| W76 | Find and replace in 2,000 files of a fixture | The sheet says that you cannot undo it. Only the matches change, and the encoding of each file stays |
| W77 | Git timeline on `make_git_fixture.ps1`, then on a **clone** of a large real repository: search, compare, branch, squash, rebase, conflict, Undo | The history is correct, and Undo restores it. Never test on the only copy of a repository |

### 4.7 Network, downloads and Windows

| ID | Workflow | Pass |
|---|---|---|
| W80 | SFTP, FTP, WebDAV and S3 on the test servers of the VM (part 9): browse, copy both ways, rename, delete, a wrong password, a changed host key | Equal hashes. The changed key stops with a warning |
| W81 | Conqueror network between two PCs (or the PC and the VM): pair, send 1 GB, share, sync, disconnect in the middle | It continues or ends with a clear state. A device that is not paired gets nothing |
| W82 | Downloads: a file, a torrent of a Linux system, a video page, pause, new start, no internet | It continues. No partial file has the final name |
| W83 | A phone with a cable (ADB and MTP): copy 100 photos | Equal sizes and dates |
| W84 | `:fm on`: Win+E, "Show in folder" of a browser, a folder from the Start menu, then `:fm off` | Conqueror opens. After off, all goes to Explorer as before |
| W85 | Open and Save dialogs of Notepad, Word, a browser, Paint and one 32-bit app | The picker returns the correct file. If Conqueror fails, the app gets the Windows dialog |
| W86 | End `Conqueror.exe` in Task Manager while an app waits for the picker | The app does not hang |
| W87 | O: Settings > Startup > File Explorer > Restart, 3 times, and one time with a copy in work | The taskbar comes back in 5 s or less each time |
| W88 | Games with real launchers: list, Play, play time, Show in Tree. **Do not test Uninstall with a game that you want to keep** | Correct names and sizes |

### 4.8 Accessibility and look

| ID | Workflow | Pass |
|---|---|---|
| W90 | O: Narrator: a file row, the sidebar headers, the profile panel, the volume of the player, a delete question | Name, state and buttons are read |
| W91 | Do W10, W13 and W14 with the keyboard only | All steps are possible. The focus is always visible |
| W92 | Contrast theme, reduced motion, light, dark, and a change of theme while the app runs | All text is readable. No wrong colours stay |
| W93 | Each theme, and a damaged `.cqtheme` file | The damaged file is refused. The app never becomes unusable |
| W94 | Read all text of the main screens and sheets | No spelling mistakes, no placeholder, no cut text |

## 5. Failures that need no spare disk

| ID | Who | Failure | Pass |
|---|---|---|---|
| F1 | A | End `Conqueror.exe` in Task Manager during: a copy, a rename of 500 files, a rating, a save in the editor. 5 times each | No damaged file. The next start works and restores the session |
| F2 | A | End each helper during its work: `ConquerorArc`, `ConquerorDoc`, `ConquerorRemote`, `ConquerorInstant`, `ConquerorSeeds`, `ConquerorPlayer`, `ravager` | A message or a new start of the helper. The app stays |
| F3 | A | A damaged `state.db`: cut in half, 0 bytes, random bytes, read-only, from a newer version | The app starts and tells the problem. It does not delete the old file |
| F4 | A | Rename each helper program, one at a time | Only that feature is missing, and the message names it |
| F5 | A+O | A USB stick: fill it during a copy. Then remove it during a copy, a delete and an extract | The report names the files. No hang. The stick opens again |
| F6 | A+O | Disconnect the network during a copy from a share and during a remote copy | It ends or continues with a clear state in 60 s or less |
| F7 | O | Sleep and hibernate during a copy, a download and a video | All continue, or say why not |
| F8 | O | Sign out and restart during an instant copy | The copy continues at the next sign-in. Equal hashes |
| F9 | A | Set the clock one year forward, then back | No crash. No rule deletes old backups. The storage graph stays usable |
| F10 | A | Two windows of Conqueror change the same folder and the same settings | No crash, no lost settings |
| F11 | A | 8 hours at night with 10 tabs, a folder that changes each second, and a player in pause | No crash. The memory grows by less than 20% |
| F12 | A | After each day: search the Windows log for crashes with the command below | No entry |

```powershell
Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Id = 1000, 1002; StartTime = (Get-Date).Date } -ErrorAction SilentlyContinue |
    Where-Object { $_.Message -match 'Conqueror|partmove|ssdclone|ravager' } | Format-List TimeCreated, Message
```

## 6. Disks, step 1: virtual disks

**No real disk gets a write in this part.** Read the safety rules at the start of `tools/test_disk_suite.ps1` before you start.

Save the state of all disks now. Load these two functions in the window of parts 6 to 8:

```powershell
function Get-DiskMap {
    foreach ($d in Get-Disk | Where-Object BusType -ne 'File Backed Virtual' | Sort-Object SerialNumber, Size) {
        "$($d.FriendlyName)|$("$($d.SerialNumber)".Trim())|$($d.Size)|$($d.PartitionStyle)|$($d.Guid)"
        Get-Partition -DiskNumber $d.Number -ErrorAction SilentlyContinue | Sort-Object Offset | ForEach-Object {
            "    $($_.Offset)|$($_.Size)|$($_.Type)|$($_.Guid)|$($_.DriveLetter)" }
    }
}
function Compare-DiskMap([string[]]$before) {
    $diff = Compare-Object $before @(Get-DiskMap)
    if ($diff) { $diff | Format-Table -AutoSize | Out-String | Write-Host; throw 'STOP. The disks are not the same as before.' }
    'The disks are the same as before.'
}
$before = @(Get-DiskMap)
$before | Set-Content "$env:USERPROFILE\cq-release-results\disks-before.txt" -Encoding utf8
```

After each step below, run `Compare-DiskMap $before`. In part 6, a difference is an S0 fault. In parts 7 and 8, only the lines of the 2 TB drive can be different.

| ID | Who | Step | Pass |
|---|---|---|---|
| V1 | A | `tools\test_disk_suite.ps1 -DryRun -Bin build-rel-dev\bin\Release -Out <results>\dry.json` | Exit code 0 |
| V2 | A+O | In a window with administrator rights: the suite with `-Only read` | Exit code 0, and the disks are the same |
| V3 | A+O | `-Only system`. It only makes plans for the disk of Windows | Each forbidden plan is refused |
| V4 | A+O | All cases: `tools\test_disk_suite.ps1 -Bin build-rel-dev\bin\Release -Out <results>\suite.json` | Exit code 0. No virtual disk is left |
| V5 | A+O | `tools\test_disks.ps1 -Bin build-rel-dev\bin\Release -Out <results>\disks.json -Stops 20` | Exit code 0. It includes a killed engine and a disk that goes away during a move |
| V6 | A+O | V4 and V5 two more times | The same result. A case that fails one time in three is a fault |

**Do not start V4 and V5 at the same time**: only one disk job can work on a PC.

### 6.1 Sizes that a 2 TB drive does not test

A "2 TB" drive has about 2,000,398,934,016 bytes. The old 32-bit limits are at 2,199,023,255,552 bytes (2 TiB), so **the real drive does not reach them**. Test
them with a virtual disk that takes space only when it needs it. In `diskpart`, with a file in the results folder:

```text
create vdisk file="C:\cq-big\big.vhdx" maximum=3145728 type=expandable
attach vdisk
```

| ID | Who | Test on this disk of 3 TiB | Pass |
|---|---|---|---|
| V10 | A+O | `:disks setup` with GPT, one partition | Its full size, not 1 TiB or 2 TiB |
| V11 | A+O | Set it up with MBR, and convert GPT to MBR with a partition that ends after 2 TiB | Refused with the reason |
| V12 | A+O | Make a partition that starts after 2 TiB, write files, read their hashes | Equal hashes |
| V13 | A+O | Move, resize and image of that partition | Equal hashes |
| V14 | A+O | `:disks fat32` for a partition above 2 TiB | Refused |
| V15 | A+O | Remove the disk: `detach vdisk`, then delete the file | The disk is gone from the view in some seconds |

**Go on to part 7 only when V1 to V6 pass.** Use the same build: `ConquerorAdmin.exe` has the hashes of its engines and refuses others.

## 7. Disks, step 2: the 2 TB drive, normal use

### 7.1 Prove the target

Run this with the drive connected and again with the drive disconnected. Only one line must go away, and that line is the drive.

```powershell
Get-Disk | Select-Object Number, FriendlyName, SerialNumber, Size, BusType, IsBoot, IsSystem, PartitionStyle | Format-Table -AutoSize
```

1. Compare the serial number, model and size with the table in 1.4 and with the label on the drive.
2. Put a sticker on the drive and its cable.
3. Never use the disk number to identify the drive. Windows can change it after each connect.

### 7.2 The script

```powershell
tools\test_disks.ps1 -RealDisk -Serial '<serial>' -Size <bytes> -Model '<model>' -Bin build-rel-dev\bin\Release -Out "$env:USERPROFILE\cq-release-results\real.json"
```

**This erases the drive.** The script stops when the drive has files or partitions that you did not name. Read its header for
`-ExpectPartitions` and `-EraseNames`. Do not use `-AllowRaw` or `-AllowUnreadable` to get past an error that you do not understand.

| ID | Who | Test | Pass |
|---|---|---|---|
| R1 | A+O | `tools\test_disks.ps1 -CheckSession -Bin ... -Out ...` | Exit code 0. No write |
| R2 | A+O | The script above. Its first step reads the full drive | Exit code 0, no bad area. **If it finds one, go to 7.4** |
| R3 | A+O | R2 again with `-SurfaceClean` on the same day | The same result without the long read |

### 7.3 By hand, in the app

Make four partitions on the drive after R2: `A` 100 GB NTFS, `B` 100 GB NTFS, `C` 32 GB FAT32, `D` 100 GB exFAT. Leave the rest free. Small partitions make each
test short, and the free space permits moves. Put 20 GB of files with a hash file (`:disks hashes`) on `A`.
After each change, check the hash file (`:disks verify`) and run `chkdsk <letter>:` without options.

| ID | Test | Pass |
|---|---|---|
| R10 | Disks shows the drive: size, health, temperature, partitions. Compare with CrystalDiskInfo and Disk Management | The same values, or "This disk or its USB adapter doesn't give its health data" |
| R11 | Format, name, letter, new, delete and resize, for NTFS, FAT32 and exFAT | As Disk Management shows |
| R12 | A full NTFS format (not quick) of a partition of 100 GB. For the full drive, do it at night | Complete. No virtual disk can prove this |
| R13 | `:disks space`, `move`, `split`, `merge`, `cluster` | Equal hashes. `chkdsk` finds no fault |
| R14 | `:disks convertfs` and `:disks convert` in both directions | Equal hashes, or a refusal with the reason |
| R15 | `:disks planned`: five changes in one list | All run in order after one confirmation |
| R16 | `:disks image` of `A` in each format, then look at files in it, check it and restore it to `B` | Equal hashes |
| R17 | `:disks clonepart` from `A` to free space, and `:disks compare` | No difference |
| R18 | `:disks backups`: a job with a password, 3 versions, a run when the drive connects, a restore of one old file | The correct version. A wrong password is refused |
| R19 | `:disks copy` and `:disks mirror` with 100,000 files | Equal hashes. Files that go from the mirror are in the Recycle Bin |
| R20 | `:disks speed`, `scan`, `check`, `selftest`, `map`, `where`, `events`, `report` | Each ends, each can stop, and none writes to the drive |
| R21 | `:disks bitlocker` on `B` (Windows Pro only): on, lock, unlock with the password and with the recovery key, off | Conqueror shows the key first. Write it down before you continue |
| R22 | `:disks stick` with a Windows ISO and with a Linux ISO. **O**: start a PC from it | The PC starts to the first screen. **Do not install anything** |
| R23 | The label "Experimental" and "Back up your files first" on the large jobs | They are there |

### 7.4 If the drive has bad areas

Then it is a real damaged disk, and that is useful. Do not run R2, R13 or R14 on it. Do D30 to D35, and use a different drive for the rest.

## 8. Disks, step 3: disasters

Each case has the same procedure:

1. Write fresh test files with hashes on the partition, and one more partition with files that the job must **not** touch.
2. Start the job. Cause the failure at the given time. Write the time and the percentage.
3. Read what Conqueror says. Then connect, start or continue as it tells you.
4. Check the hashes of **both** partitions, run `chkdsk`, and run `Compare-DiskMap $before`.

**The rule for all cases:** the files are complete at the old place or at the new place, or Conqueror says clearly that the job is not complete and how to continue.
A success message with wrong files is the worst fault in this plan (S0).

While a move is not complete, Windows can offer to format the partition. **Select Cancel.** The only copy of the files is in it.

### 8.1 The drive goes away

"Pull" means: remove the USB cable without Eject.

| ID | Who | Failure | Pass |
|---|---|---|---|
| D1 | A+O | Pull during `move` at about 5%, 50% and 95%. Connect again | "A disk job didn't finish" with Continue. Equal hashes after it |
| D2 | A+O | As D1, but connect to a different USB port, so that the disk gets another number | The job finds the drive by its identity, not by its number |
| D3 | A+O | As D1, but connect a **different** drive first | That drive gets no write. Continue waits for the correct drive |
| D4 | A+O | As D1, but restart the PC before you connect the drive | Continue is still there |
| D5 | A+O | Pull again during Continue | Continue works a second time |
| D6 | A+O | Pull during `space`, `split`, `merge`, `cluster`, `resize`, `convertfs` | The files are complete, or Continue completes them |
| D7 | A+O | Pull during the format, `setup` and `layout` | An error. A new setup works after that |
| D8 | A+O | Pull the **target** during a clone, a restore and an image | The source is the same as before. The target is never called complete |
| D9 | A+O | Pull the **source** during a clone, an image and a backup | The same |
| D10 | A+O | Pull during a backup version, then run the job again | The older versions are complete. The new run works |
| D11 | A+O | Pull during `:disks copy`, a `mirror` and a move of files with a check. Connect, Continue | Equal hashes. The move removed no source file without a check |
| D12 | A+O | Pull during a scan, a speed test and the file list of a partition | A message in 30 s or less. The app does not hang |
| D13 | A+O | Pull and connect 10 times fast, with the Disks view open | No crash, and the correct list at the end |
| D14 | A+O | A loose cable: connect through a USB hub and turn the hub off for 1 second during a copy | As D11 |

### 8.2 The program or the PC stops

| ID | Who | Failure | Pass |
|---|---|---|---|
| D20 | A | End `Conqueror.exe` during a move | The helper stops at a safe place. Continue is there |
| D21 | A | End `ConquerorAdmin.exe`, then in a new test the engine (`partmove.exe`), during a move | As D1 |
| D22 | A | Close the window during a job | The question "Stop and continue later" or "Keep working" |
| D23 | O | Restart Windows from the Start menu during a move | Windows waits or the job continues later |
| D24 | O | Hold the power button during a move **on the 2 TB drive**. This can damage open files of Windows, so save all work first and do it only with the backup of P6. One time is enough | Windows starts. Continue completes the move |
| D25 | O | Remove the power supply of a drive that has its own | As D1 |
| D26 | O | Sleep during a move. On a laptop also: battery below 50% | The PC stays awake during the job. A long job does not start on a low battery |
| D27 | A | Damage a **copy** of the journal (`%ProgramData%\Conqueror\disks\partmove.journal`): cut it, empty it. Do this only after a job on a **virtual** disk | "Unreadable". No write |

### 8.3 The disk has damage

Do not make damage on a disk with files that you need. `tools\test_disk_suite.ps1 -Only repair` makes the damage in a virtual disk. Pass it first.

For the real drive, connect it to the VM (VirtualBox > Devices > USB). There it is the only real disk, so a wrong command cannot reach a disk of the PC.
Find its name with `ls -l /dev/disk/by-id/usb-*`. Always use that name, never `/dev/sdb`. Save the first MiB before each test:

```sh
D=/dev/disk/by-id/usb-REPLACE_WITH_THE_NAME
sudo dd if="$D" of=first-mib.bin bs=1M count=1
```

| ID | Who | Damage | Pass |
|---|---|---|---|
| D30 | A+O | The main GPT: `sudo dd if=/dev/zero of="$D" bs=512 seek=1 count=33 conv=fsync` (drives with 512-byte sectors) | `:disks fix` finds the copy and repairs it. "Take back a repair" restores the damage |
| D31 | A+O | The boot sector of an NTFS partition: `sudo dd if=/dev/zero of="$D-part1" bs=512 count=1 conv=fsync` | `:disks fix` repairs it from the copy. Equal hashes |
| D32 | A+O | All of the first MiB | `:disks recover` finds the partitions, and `:disks fix` puts them back |
| D33 | A | Delete 100 files of different types. Then `:disks recover` to another disk | On a hard disk: most files come back, and the state of each file is honest. On an SSD with TRIM: Conqueror says that the content is gone |
| D34 | A | Quick format of a partition with files, then `:disks recover` | The old files are found, or "gone" with the reason |
| D35 | A+O | `:disks rescue` of a partition: stop 3 times, pull the drive one time, continue. If the drive has bad areas, do it for these areas | The image is equal to the good areas. **The source gets no write** |
| D36 | A | Save a table with Tools > Partition table, remove all partitions, restore it | All partitions and files are back |
| D37 | A | Use the damaged drive as the target of its own rescue or recovery | Refused |

**Bad sectors without a bad disk.** The Linux kernel module `scsi_debug` makes a disk in memory that gives read errors. In the VM:

```sh
modinfo -p scsi_debug | grep medium_error
sudo modprobe scsi_debug dev_size_mb=512 medium_error_start=200000 medium_error_count=64 opts=2
```

| ID | Who | Test on that disk (it must be in the list of Disks) | Pass |
|---|---|---|---|
| D40 | A+O | Scan, rescue, image and clone | The bad sectors are named with their place. The rescue gets all others |
| D41 | A+O | A disk with `sector_size=4096` | Setup, format and clone work or are refused with the reason |
| D42 | A+O | Remove the module: `sudo modprobe -r scsi_debug` during a read | An error, no hang |

These commands were not run before this plan was written. If the module or a parameter is missing, write "not done".

### 8.4 No space, wrong target, two jobs

| ID | Who | Failure | Pass |
|---|---|---|---|
| D50 | A | Fill a partition to 0 bytes. Then image, split, merge, smaller size | Refused **before** the first write |
| D51 | A | An image to a target drive that becomes full, and to FAT32 with more than 4 GB | A clear message. No image is called complete |
| D52 | A | Restore and clone to a smaller target that is too small | Refused in the plan |
| D53 | A | Each destructive command with the disk of Windows as its target | Refused, or not in the list. **Never confirm to see what happens** |
| D54 | A | Open the plan, change a partition in Disk Management, then select Run | `identity` error, no write |
| D55 | A+O | Open the plan, exchange the 2 TB drive with another drive, then select Run | No write |
| D56 | A | Start a second job from a second window | "Busy" |
| D57 | A | A file of the partition is open in Word, and a video plays from it | The job does not start and names the program |
| D58 | A+O | Clone the drive to a virtual disk with the same size, without new IDs. Both are connected | A warning before. No write to the wrong one after |
| D59 | A | Try to start a format from a rule, a Lua script, a plugin and a complete `:` line | Only the sheet opens, or it is refused. Nothing runs |
| D60 | A | Answer "No" at the administrator prompt, and wait 2 minutes at the prompt | A clear message. The view works |

### 8.5 The last tests: these erase all

| ID | Who | Test | Pass |
|---|---|---|---|
| D70 | A+O | `:disks erase` of partition `D`. Then read it with `:disks sectors` and `:disks recover` | Only zeros or random data. The other partitions are complete |
| D71 | A+O | Pull the drive during an erase | The certificate says "not complete" |
| D72 | A+O | `:disks erase` of the full drive with a check, at night | A certificate with the correct serial number, size and times |
| D73 | A+O | Setup after D72, copy 100 GB, verify | Equal hashes |

After part 8, look at the health values again. New reallocated or pending sectors mean that the drive becomes bad. Then the results of part 8 need a new run on a different drive.

## 9. Linux

The VM is `Arch` in VirtualBox. `ssh conqueror-arch true` must work. If it does not, run `tools\linux\prepare.ps1 -User <name>`. Make a snapshot of the VM first.
Edit files only on Windows. In the VM, use `~/build-conqueror`. Do not change `~/src`: it is the folder of the owner.

| ID | Who | Test | Pass |
|---|---|---|---|
| L1 | A | Put the exact release commits of Conqueror, Bare and Ravager in `~/build-conqueror`, and compare the three commits | The same as in P2 and P3 |
| L2 | A | Build with Ninja in `build-linux` (`docs/notes/linux.md`) | No error |
| L3 | A | `ctest --test-dir build-linux -j 4`, then the failed tests alone | 0 failures. `edfixture` needs its folder |
| L4 | A | `tools/linux/test_a11y.sh`, `test_look.sh`, `test_open.sh`, `test_drag.sh x11`, `test_drag.sh wayland`. They share `/tmp/xs-*`, so run them **one after the other** | All pass |
| L5 | A | `tools/linux/servers/run.sh <test_servers> <ConquerorRemote>` | All four servers pass. Use them also for W80 |
| L6 | A | `test_instant.py --drives` and `test_seeds.py --full` with `unshare -Urm` | Pass |
| L7 | A | The start time: the loop below, 10 times | No limit is set for Linux yet. Write the number. In a VM the graphics are slow |
| L8 | O | In the desktop of the VM: W1, W10 to W16, W22, W30, W40, W74 and W92 | As on Windows, with the differences in README.md |
| L9 | A | `packaging/linux/all.sh` and `tools/linux/test_distros.sh` | Each system installs, starts, shows the window and removes the package |

```sh
CONQUEROR_STATE_DIR=$(mktemp -d) CONQUEROR_NET_SHEET=none CONQUEROR_PROFILE_PANEL=none BARE_CAPTURE_FRAMES=30 \
BARE_CAPTURE=/tmp/start.bmp CONQUEROR_FRAMETIMES=/tmp/start.txt ~/build-conqueror/build-linux/bin/Conqueror
grep '^#' /tmp/start.txt
```

### 9.1 Disks on Linux (gate G2)

| ID | Who | Test | Pass |
|---|---|---|---|
| L20 | A | `tools/linux/disks_guest.sh <build folder>`: the real UDisks2 in a small guest | Pass |
| L21 | A | `tools/linux/pools_guest.sh <ConquerorDiskWrite>`: RAID, LVM, Btrfs | Pass |
| L22 | A | `tools/linux/make_disk_images.sh <folder>`, then the Rust test `fs_real` with `CONQUEROR_DISK_IMAGES` | Pass |
| L23 | A+O | The 2 TB drive in the VM: setup, ext4, LUKS (`:disks encrypt`), clone, image, restore | Equal hashes |
| L24 | A+O | A real power loss: during a clone to the 2 TB drive, `VBoxManage controlvm Arch poweroff` | The VM starts. The target is not called complete. The source is the same |
| L25 | A | A move of a partition | The app says that Linux does not have it |
| L26 | A | The rescue stick: `packaging/rescue/build.sh`, then `test.sh` | Pass, and the picture shows the disks |
| L27 | O | Start a real PC from the rescue stick, with Secure Boot on | Disks shows. No internal disk changed |

**The Linux packages always have the program that writes to disks.** So they need G2. Do not publish them with 0.2.0 when G2 is open.

## 10. The setup program

Use a PC or account without Conqueror. `tools\test_installer.ps1` refuses to run when it is installed.

| ID | Who | Test | Pass |
|---|---|---|---|
| I1 | A | `tools\ci\check_setup.ps1 -Setup <setup.exe> -Version 0.2.0` | Pass. It also proves that no disk writer is in the package |
| I2 | A | `tools\test_installer.ps1 -Setup <setup.exe>`, then with `-Older <an older setup>` | Pass |
| I3 | A | `python tools\test_setup_dialogs.py <folder of ConquerorOpen.exe>`, `python tools\test_setup_locked.py` | Pass |
| I4 | A | The folder `licenses` in the installed app | All are there, also `Ravager.txt` |
| I5 | A | Look at Disks in the **release** build: each page, each menu, the palette for "disks" | It looks at disks. No command that changes a disk is there or runs |
| I6 | O | W1 in Windows Sandbox or on a clean PC | Pass. Write what SmartScreen shows |
| I7 | A+O | Uninstall while `:fm on`, dialogs, seeds and the settings of File Explorer are on | Windows opens folders with Explorer. The dialogs are normal. All seeds have their bytes |
| I8 | A+O | Update during an instant copy, and with Conqueror open | Setup waits or refuses. No file is lost |
| I9 | O | Send the setup program to a virus check before you publish it. This makes the file public | No wrong alarm. If there is one, do not publish before you know the reason |
| I10 | O | Make the draft with the workflow Release, download it, compare `SHA256SUMS`, and do I1 and W1 with **that** file | Pass. Publish only this file |

## 11. Correct a fault

### Severity

| Level | Meaning | Action |
|---|---|---|
| S0 | Lost or wrong user data, a write to the wrong disk, a false "complete", a security hole | Stop all tests. No release before it is corrected |
| S1 | A crash, a hang, no start, or a usual task that is not possible | No release before it is corrected |
| S2 | A feature fails, and there is another way | Correct it, or hide the feature in 0.2.0, or write it in the release notes |
| S3 | Looks, words, small delays | Put it in the task list for 0.2.1 |

### Procedure for each fault

1. Write the ID of the test, the exact steps, the commit and the files (log, capture, JSON). Do not change anything first.
2. Do the steps again. Write how many times of 5 it fails.
3. Find the cause in the code. A guess is not a cause. For a fault that you cannot repeat, write what you know and add a log.
4. Write a test that fails because of the fault. Then correct the code. Then the test passes.
5. Run the full `ctest`, the test that failed, and all tests of the same group.
6. Look for the same mistake in other files.
7. Make one commit for one fault, and add it to the work log.

Three more rules:

- **Never make a check weaker to get a pass.** Do not raise a limit, skip a test or remove a refusal without a decision of the owner.
- **A change in disk code** (`disk/`, `src/plat/win/disks_*`, the patches of the engines) makes parts 6 to 8 invalid. Do a review by an agent that did not write the change, and start again at V1.
- **After 18:00 on the release day, correct only S0 and S1.** A late change of anything else is a larger risk than the fault.

When a feature stays bad, hide it. A smaller first release that works is better than a complete one that loses a file.

## 12. What this plan does not prove

- PCs with other graphics cards, ARM, old Windows 10 versions, and languages that write from right to left.
- RAID controllers, dynamic disks on real hardware, iSCSI servers, ZFS, SCSI, and NVMe erase commands.
- `:disks pcstart`, `rescuemenu` and the BitLocker of the Windows drive. **They change how this PC starts, so do not test them on the main PC.** Use a spare PC.
- macOS: it is a preview.
- Years of use: a very large history, thousands of rules, a full record of the storage graph.

Two things reduce this risk: give the draft to 5 to 10 people for some days before the public release, and write in the release notes how to report a fault.

## 13. Report

Copy this table to `%USERPROFILE%\cq-release-results\report.md`, and fill in one row for each ID. "Not done" is an honest result. An empty row is not.

| ID | Result (pass, fail, not done) | Runs | Time | Fault, commit of the correction, file with the proof |
|---|---|---|---|---|

### Decision

| Gate | Condition | Yes or no |
|---|---|---|
| G1 | P1 to P7 and B1 to B11 pass | |
| G1 | T1 to T3 pass, and no T case waits for a drive or a network | |
| G1 | W1, W10 to W24, W41, W50, W51 and W85 pass. All other W rows have a result | |
| G1 | F1 to F6 and F12 pass | |
| G1 | L1 to L3 pass, or no Linux package is published | |
| G1 | I1 to I10 pass | |
| G1 | No open S0 or S1 | |
| G2 | V1 to V15, R1 to R23 and D1 to D73 pass, or the feature of the failed row is hidden | |
| G2 | L20 to L24 pass, for Linux packages | |
| G2 | The last change of disk code is older than the last full run of parts 6 to 8 | |
| G2 | The owner agrees to `-DiskWrites` | |

One "no" in G1 stops the release. One "no" in G2 keeps the disk writes off, and 0.2.0 can still go out.

### Clean up

1. Remove `%TEMP%\cq-release` and the folder of the virtual disk of 6.1.
2. Restore the snapshot of the VM, or keep it.
3. Turn on sleep and Windows Update again.
4. Start the real Conqueror and look at the pins, tabs and settings. If they are not correct, use the copy from 1.2.
5. Put the results without serial numbers and personal names in the work log.
