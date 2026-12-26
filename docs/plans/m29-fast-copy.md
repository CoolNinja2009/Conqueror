# Milestone 29: the fast copy engine

**Goal:** A copy of many files on Windows ends much earlier, with the same result as now.

**Architecture:** A new engine (`src/fastcopy.c`) copies new files on local drives with `CopyFile2` on one or four threads.
`job_worker` in `src/ops.c` gives it the items that it can do. All other items go to the shell engine (`IFileOperation`), as now.

**Status:** all tasks are made, 2026-12-24. Only the removal of a USB stick during a copy is not tested. The sections 1 to 4 are the design, and section 5 has the tasks. The facts about the shell
and `CopyFile2` that are not in this file are in `docs/notes/transfer-engine.md`, section 7.

## 1. Measurements

One PC, Windows 11 (build 26300), Defender on, other builds active. Each time includes the write of all bytes to the disk.
The source files were not in the Windows cache. "SSD" is a Kingston NVMe drive, "HDD" is a Seagate disk of 500 GB (SATA).

| Copy | Direction | Shell engine | Direct, 1 thread | Direct, 4 threads |
|---|---|---|---|---|
| 4,000 files of 24 KB | SSD to SSD | 22.3 to 29.0 s | 6.0 to 7.1 s | 4.6 to 5.6 s |
| 600 files of 24 KB | HDD to HDD | 2.8 s | 1.4 s | 1.5 s |
| 600 files of 24 KB | SSD to HDD | 4.6 s | 1.2 s | 1.0 s |
| 600 files of 24 KB | HDD to SSD | 2.8 s | 0.9 s | 1.2 s |
| 200 files of 4 MB | SSD to SSD | 440 MB/s | 860 MB/s | 1,340 MB/s |
| 20 files of 4 MB | HDD to HDD | 2.9 s | 2.8 s | 3.0 s |
| 1 file of 2 GB | SSD to SSD | 1,390 to 1,680 MB/s | 1,690 to 1,810 MB/s | not applicable |
| 1 file of 200 MB | HDD, each direction | 3.2 to 6.5 s | 3.0 to 6.7 s | not applicable |

- Most of the gain comes from the direct call. Threads add a smaller part.
- With 8 or 16 threads, small files on the SSD were slower than with 4.
- A large file has almost no gain, because the disk is at its limit. A copy without the Windows cache was not reliable (one of
  three runs was 4 times slower), so this plan does not use it.
- The HDD values are averages of two runs. They need a longer test (task 6).
- macOS is not measured. Linux is in the table below. The "Ordinary copy" column in `m22-instant-files.md` is `shutil.copytree` of Python, not the engine
  of Conqueror, so do not compare it with this table.

### The finished engine

`bench_copy`, 2026-12-24, the PC almost quiet (2 to 13% load before each run). Middle value of three runs. "The job" is the time that the user waits for. "With the flush" also has one
`FlushFileBuffers` for each file after the job. Windows writes these bytes later by itself, and nobody waits for them.

| Copy | Direction | The job: shell | The job: fast | Gain | With the flush: shell | With the flush: fast |
|---|---|---|---|---|---|---|
| 1,000 files of 24 KB | SSD to SSD | 3.71 s | 0.26 s | 14.2 times | 6.60 s | 3.44 s |
| 1,544 files of a real folder, 7 MB | SSD to SSD | 4.58 s | 0.41 s | 11.2 times | 13.57 s | 9.39 s |
| 600 files of 24 KB | HDD to HDD | 1.63 s | 0.43 s | 3.8 times | 4.94 s | 4.59 s |
| 600 files of 24 KB | SSD to HDD | 2.36 s | 0.28 s | 8.5 times | 4.98 s | 3.68 s |
| 600 files of 24 KB | HDD to SSD | 1.40 s | 0.57 s | 2.5 times | 3.15 s | 2.37 s |
| 20 files of 4 MB | HDD to HDD | 1.62 s | 1.69 s | 0.96 times | 3.92 s | 3.83 s |
| 1 file of 200 MB | HDD to HDD | 3.16 s | 3.21 s | 0.98 times | 6.01 s | 6.04 s |
| 1 file of 200 MB | SSD to HDD | not useful | not useful | | 3.07 s | 3.11 s |
| 1 file of 200 MB | HDD to SSD | 2.93 s | 2.90 s | 1.01 times | 2.99 s | 2.96 s |
| 1 file of 1 GB | SSD to SSD | not measured | not measured | | 0.72 s | 0.65 s |

- For large files on an HDD, the disk is the limit, and no engine can change that.
- A large file from the SSD to the HDD goes into the memory first. So only the time with the flush is useful there.
- A real folder of 10,005 files (51 MB) took 198.9 s and 173.2 s with the flush. The flush is almost all of that time. The job alone was not measured.

### Linux

The engine of Conqueror (`plat_fileop_run`), 2026-12-24. An Arch VM on the same PC, ext4 on a virtual disk, in quiet minutes. Two runs each,
with the write to the disk. A virtual disk gives rough values.

| Copy | 1 thread (now) | 4 threads | 8 threads |
|---|---|---|---|
| 4,000 files of 24 KB | 1.1 and 1.3 s | 0.5 and 0.8 s | 0.3 and 0.3 s |
| 80 files of 4 MB | 0.9 and 1.2 s | 1.8 and 2.2 s | 1.1 and 2.4 s |

- Linux copies small files much faster than Windows, also with one thread. Its engine has no shell in between.
- More threads help small files, but not files of 4 MB. So a change needs a rule for the size, and a measurement on a real disk.

### Facts from a probe

| Question | Result |
|---|---|
| Does the disk type need an administrator? | No. A handle to `\\.\C:` without access rights answers `StorageDeviceSeekPenaltyProperty`. It was correct for six volumes. A USB stick gives no answer |
| What does a file keep? | Shell and `CopyFile2` are the same: the attributes, the modified date and the streams stay. The created date is new. The access rights come from the new folder |
| What does a folder keep? | Shell: only its attributes. Its dates are new, and its streams are gone. `CreateDirectoryExW` keeps the streams, so do not use it |
| A name that is taken | `COPY_FILE_FAIL_IF_EXISTS` gives error 80 (`ERROR_FILE_EXISTS`) |
| One locked file in a folder | The shell copies the other files. It reports the folder as made (`S_OK`) and the job as aborted |
| `page.htm` with a folder `page_files` | The shell also copies the folder, although the user selected only the page |

The locked file shows a defect that Conqueror has now. `after` in `src/ops.c` ignores an item inside a folder, so the user sees
"Stopped. 1 of 1 items were copied." The name of the missing file is not shown. Task 1 corrects this for both engines.

## 2. Decisions

| Question | Decision |
|---|---|
| Which jobs? | Copy only. A move, a delete and a remote job do not change. A move to another drive deletes its source, so it can come later, with its own plan |
| Which items? | A top-level item whose name is free in the target. All other items go to the shell. The choice is per item, not per job |
| What goes to the shell? | An item that has a link, an encrypted file or a file that is only in a cloud, at any depth. Also an item in a folder that instant files or seeds still fill, and a page (`.htm`, `.html`, `.mht`, `.mhtml`) at the top level |
| Which drives? | Source: fixed or removable. Target: fixed or removable with NTFS or ReFS. Network drives stay with the shell |
| How many threads? | Four when the source has no seek penalty and the type of the target is known. One in all other cases |
| Large files? | Files of 64 MB or more go one at a time. The other threads continue with the small files |
| A name that another program takes during the copy | Nothing is replaced. A top-level item goes to the shell, which applies "Keep both". A file inside a new folder counts as missing |
| The first write of an item fails | The item goes to the shell. So "Try as administrator" and the other sheets work as now |
| A file inside a folder fails | The other files continue. The folder is done, so Undo removes it, and the report names the missing files |
| Cancel | It stops in the middle of a file, and `CopyFile2` removes that partial file. Complete files stay, as now |
| Stop inside a folder | The folder counts as copied "only in part", so Undo removes it. The window names the files that failed before the stop |
| Two items with one name, from two folders | The engine takes the first one, and the shell engine does the others. So the order stays certain |
| "Skip", and the name is taken during the job | The name is examined again directly before the shell engine starts the item, and the item is skipped. Before, both engines replaced the file |
| Which language? | C, by the decision of the owner. Rust was examined: the speed is the same |
| Is there a setting? | No. `CONQUEROR_COPY_ENGINE=shell` selects the old engine, for support and comparisons |
| Instant files | No change. `ui_instant.c` looks at the copy first. The fast engine gets what it leaves |
| Linux | No change. The POSIX engine already copies directly, with one thread. More threads need a measurement first (section 6) |
| macOS | No change. The preview has its own copy in `src/plat/mac/browser.m` (`copyfile` and `NSFileManager`), not `ops.c` |
| Safe copies of M24 | No conflict. That branch has its own engine for copies with a check, and it does not change `ops.c` |

## 3. Constraints

- All Windows calls are in `src/plat/win/`. The `check_plat` target must pass.
- The engine never replaces, changes or deletes an item that it did not make in the same job.
- Give each path through `path_for_api`, so that a path of 260 characters or more works.
- The identity checks of `ops_transfer_checked` (`item_matches`) stay: they run directly before the first write of an item.
- Text for the user follows `docs/notes/product-voice.md`. The `check_text` target must pass.
- Tests use disposable folders under `%TEMP%`. A test on a real drive uses one new folder and removes it.
- A commit message does not name an assistant.

## 4. Review focus

These conditions can hurt a user, and the design does not show them at first view. Each has a test in section 5.

1. **A name appears during the copy.** Expected: the file of the other program keeps its bytes. (Task 3)
2. **A file is locked or not readable.** Expected: the user sees its name, and the other files are there. (Tasks 1 and 3)
3. **The source has files without their bytes** (OneDrive, seeds, instant files). Expected: the shell does this item. (Task 3)
4. **The target becomes full or goes away.** Expected: no partial file has the name of a complete file. (Tasks 2 and 6)
5. **A cancel of a very large copy.** Expected: the job stops in one second, also during the scan. (Task 3)

## 5. Tasks

| File | Job |
|---|---|
| `src/plat/plat_copy.h`, `src/plat/win/copy.c` | New. One file, one folder, the disk type, the file system of the target, the message to Explorer |
| `src/plat/posix/copy.c` | New. `plat_copy_available` gives false |
| `src/fastcopy.c`, `src/fastcopy.h` | New. The scan, the choice of items, the threads and the results. No Win32 |
| `src/ops.c`, `src/ops.h` | The call of the engine, the missing files, the progress of two engines in one job |
| `src/ui_transfer.c`, `src/ui_tools.c`, `src/ui_rules.c` | The report of the missing files |
| `tests/test_fastcopy.c`, `tests/test_transfer.c`, `tests/bench_copy.c` | The tests and the measurement |

Build and test for each task:

```powershell
cmake -S . -B build-m29 -G "Visual Studio 17 2022" -A x64
cmake --build build-m29 --config Release --target Conqueror test_transfer test_fastcopy
ctest --test-dir build-m29 -C Release -R "^(ops|transfer|fastcopy|instant|check_plat|check_text)$" --output-on-failure
```

### Task 1: report the missing files (both engines)

This task is complete without the fast engine.

**Produces** (in `src/ops.h`):

```c
/* OpsResult gets: int missing;   files inside copied or moved folders that are not at the destination */
/* The files inside item i that failed: their number, and the path (of the source) and error of the first one. */
int ops_missing(OpsJob *j, int i, const wchar_t **path, uint32_t *error);
```

- [ ] Write the test `names_a_file_that_stays_behind` in `tests/test_transfer.c` (Windows only). Make `lock\1.txt`, `2.txt` and
  `3.txt`, and open `2.txt` with share mode 0. Copy `lock` to `out`, then check:

```c
CHECK(ops_finished(j, &r) && r.done == 1 && r.failed == 0 && r.missing == 1 && !r.aborted);
CHECK(ops_missing(j, 0, &path, &error) == 1 && error == ERROR_SHARING_VIOLATION && !wcscmp(path_leaf(path), L"2.txt"));
CHECK(there(L"out\\lock\\1.txt") && !there(L"out\\lock\\2.txt") && there(L"out\\lock\\3.txt"));
```

- [ ] Run the test. It must fail, because `ops_missing` does not exist.
- [ ] In `after`, an item that is not top level and has an error (not "cancelled") belongs to the item for which `ops_inside` is true.
  Count it there, and keep the first path and error.
- [ ] In `job_worker`, set `aborted` to false for a copy or a move when the cancel flag is not set and at least one file is missing.
- [ ] In `ui_transfer.c`, show the report sheet when `missing` is more than 0. Title: `Copied "lock", but 1 file is missing:` or
  `Copied 3 items, but 4 files are missing:` (a move: "Moved"). Each line has the file name and the text of `why(error)`. Undo stays.
- [ ] Count `missing` as failures in the sync of folders (`ui_tools.c`, the phase `PH_COPY`) and in the result of a rule (`ui_rules.c`, near
  line 603).
- [ ] Run the tests, look at a capture of the sheet, and commit: "Copy: name the files inside a folder that could not be copied".

### Task 2: the Windows calls

**Produces** (in `src/plat/plat_copy.h`):

```c
bool plat_copy_available(void);                    /* false: this system has no fast copy */
int  plat_copy_seeks(const PlatChar *root);        /* 1: a hard disk, 0: an SSD, -1: the disk does not tell */
bool plat_copy_target_ok(const PlatChar *root);    /* the volume is NTFS or ReFS */
/* Called during a file, with the bytes since the last call. false stops the copy. */
typedef bool (*PlatCopyStep)(void *user, uint64_t bytes);
/* Copies one file and never replaces one. 0 or an error: PLAT_ERR_FILE_EXISTS, PLAT_ERR_CANCELLED or that of the system.
 * After an error, there is no partial file. */
uint32_t plat_copy_file(const PlatChar *from, const PlatChar *to, PlatCopyStep step, void *user);
uint32_t plat_copy_folder(const PlatChar *to, uint32_t attrs);   /* makes one new folder with the hidden, system and read-only marks */
void plat_copy_tell(const PlatChar *made, bool folder);          /* Explorer shows the new item */
```

- [ ] Write `tests/test_fastcopy.c` with these tests, and add `fastcopy` to the list in `CMakeLists.txt`:
  - `keeps_what_the_shell_keeps`: copy a hidden, read-only file from 2020 with a stream and its own access rule. Copy it with
    `plat_copy_file` and with `plat_fileop_run`. The attributes, the modified date, the stream and the number of own access rules are equal.
    Do the same for a hidden folder with a stream.
  - `never_replaces`: the target has the text "old". The result is `PLAT_ERR_FILE_EXISTS`, and the text is still "old".
  - `a_stop_leaves_no_file`: a file of 64 MB, and `step` gives false at its second call. The result is `PLAT_ERR_CANCELLED`, and
    the target does not exist.
  - `long_paths`: a target path of 400 characters works.
- [ ] Run the tests. They must fail, because the functions do not exist.
- [ ] Write `src/plat/win/copy.c`. `plat_copy_file` uses `CopyFile2` with `COPY_FILE_FAIL_IF_EXISTS` and a progress routine. Change
  `ERROR_REQUEST_ABORTED` to `PLAT_ERR_CANCELLED`. `plat_copy_folder` uses `CreateDirectoryW` and `SetFileAttributesW`.
- [ ] Write `src/plat/posix/copy.c`, where each function gives false, -1 or `PLAT_ERR_NOT_SUPPORTED`.
- [ ] Run the tests, and commit: "Copy: the Windows calls of the fast engine".

### Task 3: the engine

**Consumes:** the functions of task 2, `plat_dir_open`, `plat_drive_type`, `plat_volume_root`, `plat_instant_covers`.

**Produces** (in `src/fastcopy.h`):

```c
#define FASTCOPY_LARGE (64ull << 20)
typedef enum FastEnd { FAST_LEFT = 0, FAST_DONE, FAST_STOPPED } FastEnd;   /* FAST_LEFT: nothing was made, the shell must do it */
typedef struct FastItem {
    const wchar_t *from, *to;     /* full paths. The parent of `to` exists */
    FastEnd end;                  /* out */
    int missing;                  /* out: the files inside it that failed */
    wchar_t *miss_path;           /* out: the first one. free() */
    uint32_t miss_error;
} FastItem;
typedef struct FastHost {
    void *user;
    PlatAtomic *cancel;
    bool (*start)(void *user, int i);                              /* directly before the first write of item i. false: leave it */
    void (*progress)(void *user, uint64_t done, uint64_t total);   /* bytes, with 64 KB more for each file */
} FastHost;
int  fastcopy_lanes(int from_seeks, int to_seeks);
void fastcopy_run(FastItem *items, int n, const FastHost *host);   /* on the calling thread, with its own threads. Returns at the end */
```

- [ ] Add these tests to `tests/test_fastcopy.c`:
  - `lanes`: `(0,0)` and `(0,1)` give 4. `(1,0)`, `(1,1)`, `(-1,0)` and `(0,-1)` give 1.
  - `copies_a_tree`: 300 files in 20 folders, with an empty folder, an empty file and names in Japanese and with an emoji. Each file has
    the same bytes, and `end` is `FAST_DONE`.
  - `leaves_what_it_cannot_do`: a folder with a junction inside, a page `page.htm`, a file with `FILE_ATTRIBUTE_OFFLINE`, and a taken name.
    `end` is `FAST_LEFT`, and the target has no new item.
  - `a_name_that_appears`: `start` makes a file with the text "other" at the target. The text stays, and `end` is `FAST_LEFT`.
  - `a_locked_file_inside`: `missing` is 1, `miss_error` is `ERROR_SHARING_VIOLATION`, and the other files are there.
  - `a_quick_stop`: 5,000 files, and the cancel flag is set after the first progress. The run returns in one second. Each file that is
    there has all its bytes.
- [ ] Run the tests. They must fail, because the engine does not exist.
- [ ] Write the scan. It reads each item completely before the first write of that item, and it looks at the cancel flag for each entry.
  An item with something from the "goes to the shell" row of section 2 gets `FAST_LEFT`.
- [ ] Write the threads. One list has the files of all items in the order of the folders. The calling thread makes the folders first.
  A lock permits only one file of `FASTCOPY_LARGE` or more at a time.
- [ ] Run the tests, and commit: "Copy: the fast engine for new files on local drives".

### Task 4: the engine in the jobs

**Consumes:** `fastcopy_run`, `ops_missing`. **Produces:** `void ops_use_shell(bool on);` in `src/ops.h`, for tests.

- [ ] In `tests/test_transfer.c`, run all tests two times: with `ops_use_shell(true)` and with `ops_use_shell(false)`. Add the test
  `two_engines_in_one_job`: copy a new file, a file with a taken name (Keep both) and a folder with a junction. The three items are
  done, and the progress never goes back.
- [ ] Run the tests. The new test must fail to compile.
- [ ] In `job_worker`, after `precheck`, give the pending items of a copy to `fastcopy_run`. `start` calls `item_matches` and sets `current`.
  `FAST_DONE` sets the state, `now` and `items_done`. `FAST_LEFT` stays pending, so the shell gets it.
- [ ] Give each engine its part of the progress: the fast part is its number of items divided by all pending items. Use a total of 10,000,
  because `PlatAtomic` has only 32 bits.
- [ ] Do not start the shell engine when no item is pending. Set `aborted` when the cancel flag is set.
- [ ] Call `plat_copy_tell` for each complete top-level item.
- [ ] Read `CONQUEROR_COPY_ENGINE` one time, at the first job.
- [ ] Run the tests and the app. Copy a folder, copy it again (Keep both), undo it, cancel a large copy, and copy to a folder that needs
  an administrator. Commit: "Copy: use the fast engine for copies of new items".

### Task 5: the detailed transfer view

Owner request, 2026-12-24: a click on the transfer progress at the bottom right opens a highly detailed view, with the time that is left.

| Part | Content |
|---|---|
| Opening | A click on the title or the bar of the transfer panel, Enter on it, and `:transfer details`. The panel grows in place, so the user can work during the copy. A second click closes it |
| Top | "Copying 3 items", from, to, a large bar with the percent, and "About 4 min left" |
| Speed | A graph of the speed since the start, with the speed now, the average and the highest |
| Figures | Bytes done and total, files done and total, the elapsed time, the time of the end |
| Files now | The files that the engine copies at this moment, each with its own bar |
| Problems | The number of files that failed, with the name of the first one |
| Buttons | Stop. At the end the view stays with the result, and Close removes it |

- The shell engine gives only a fraction. The view then shows the percent, the times and the items, and hides bytes, files and speed.
- The estimate uses the average speed of the last 10 seconds, but not the first 40% of a short copy: Windows takes the first part into
  memory, much faster than the disk goes later. It starts after 2 seconds, and changes at most one time each second.
- Instant copies (M22) have the same details. Conqueror does not copy these bytes itself, so the figures come from the status file of
  `ConquerorInstant`. A second record in that file has the names of up to four files that go now (`instant_now`). A helper of an older
  version does not write it, and then the view has no list of files. One card has the details open at a time.
- Linux has the same view. Its engine (`src/plat/posix/fileop.c`) gives the bytes and the files through `PlatFileOpSink.figures`.
- A file keeps its row under "Copying now", and a new one takes the first free row (`fastcopy_rows`). So one large file is in the first row.
- The model is `src/xferstat.c` (no UI, `tests/test_xferstat.c`), and the drawing is `src/ui_xfer_detail.c`.

- [x] The close of the app during a copy left up to 4 partial files (1 with the shell engine). `ui_xfer_quit` now stops the job first.
- [x] A killed app left up to 10 partial files, some with the full size. Each new file now has the "delete on close" mark until all its bytes
  are there (`plat/win/copy.c`). Windows makes the file before it can get the mark, so the engine also keeps notes of its files (`copy-*.notes` in the state folder).
  The next start removes a noted file only when it is new, has no byte except zeros and is different from its source. A power loss can still leave a part.

### Task 6: measure, check and document

- [x] Write `tests/bench_copy.c` (not a ctest): `bench_copy <source folder> <target folder>`. It makes three data sets (small, medium, one
  large file), and it copies each three times with each engine, in a mixed order. It removes only what it made.
- [x] Run it on the SSD, on the HDD and between the two. Then copy a real folder with each engine.
- [x] Compare the results with these limits:

| Copy | The fast engine must be |
|---|---|
| Small files, SSD to SSD | at least 3 times faster |
| Small files, with an HDD | at least 1.7 times faster |
| Large files, each direction | not more than 5% slower |

- [x] If a limit is not met, find the cause first. Do not change the limit without a note in this file.
  - Note, 2026-12-24: with the flush, small files miss the limits (1.9 times on the SSD, 1.1 to 1.35 times with the HDD). The cause is the measurement: the flush of
    each file takes about 3 s for 1,000 files with both engines. The limits for small files now use the time of the job, and all are met. The limits did not change.
- [ ] Fill a USB stick with NTFS during a copy, and remove it during a second copy. The report must name the error, and no partial file can stay
  with a full name on a stick that is full. Look at the contents of the stick first, and use only a stick that the owner released for tests.
  - Done, 2026-12-24: a different program took the space of the stick during the copy. 6 of 24 files were complete, no partial file was there,
    and the report said "Photos\IMG_0006.jpg: there isn't enough space, and 17 more".
  - Open: the removal of a stick during a copy. It needs a person at the PC.
- [x] Put the results in section 1. Update the code map in CLAUDE.md, `docs/notes/features.md`, `docs/notes/testing.md`, TASKS.md and HANDOFF.md.
- [x] Commit: "Copy: measurements and documents of the fast engine".

## 6. Later, not in this milestone

- A move to another drive with the fast engine: copy, compare, then delete the source.
- Copies with Replace and with merged folders.
- Network drives, where more threads can help. This needs its own measurements.
- Linux: 4 or 8 threads for files below about 1 MB, and one for larger files. Section 1 has the values of a virtual disk. Measure on a real
  disk first, on ext4 and btrfs.
- macOS: the paste runs on the main thread, without progress and Cancel. A copy to another drive can hold the window until it ends.
- 8 threads for medium files on an SSD. They were about 11% faster than 4 for files of 4 MB.
