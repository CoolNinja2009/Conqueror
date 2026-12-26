# Milestone 30: speed, updates and the About page

**Goal:** Conqueror is as fast as RustyFiles 1.3.4 or faster in the work of each day, and an installed copy updates itself.

**Status:** the code is made, 2026-12-26. Section 6 has the open points.

## 1. How it was measured

One PC, Windows 11 (build 26300), 16 processor threads, NVMe SSD, Defender on. The programs took turns on the same files, and the first
run did not count. Each number is a median.

- `tests/bench_open.c` starts the programs and reads the picture of their windows. "Files" is the last change in the middle of the file
  list. "Settled" is the last change in the whole window, so it includes the storage graph, which RustyFiles does not have.
- `tests/bench_engine.c` calls our engines. A small Rust program called the engines in the source of RustyFiles. The two programs did the
  same work, but without a window. The number of files was checked after each run.
- The small files are 10,000 files of 4 KB in 100 folders.

## 2. The engines

| Work | Before | Now | RustyFiles |
|---|---|---|---|
| Name search in `C:\Windows` | 12,286 ms | 1,203 ms | 1,384 ms |
| Permanent delete of the small files | 3,502 ms | 328 ms | 497 ms |
| Copy of the small files | 2,592 ms | 1,391 ms | 1,400 ms |
| Copy of one file of 1 GB | 321 ms | 321 ms | 320 ms |
| ZIP with the small files, unpacked | 16,003 ms | 1,736 to 2,473 ms | 1,799 to 1,975 ms |

- **Search** (`walk_run` in `src/fs.c`). Up to 16 threads read folders. Almost all of the time goes to the opening of folders, which waits
  for the disk and the virus scanner. A hard disk gets 2 threads. The thread of the listing only publishes. `wcsncpy` filled 64 KB with
  zeros three times for each folder; it is gone from this path.
- **Delete** (`src/fastdelete.c`). Only a permanent delete, and only on local drives. It never enters a link. Folders that Windows knows,
  web pages with their folder, and all that it cannot remove go to the shell engine. The Recycle Bin always uses the shell engine.
- **Copy** (`put_in_order` in `src/fastcopy.c`). NTFS locks the folder of a new file, so threads in one folder wait for each other. The
  engine now takes one file from each folder in turn, with 16 threads from an SSD to an SSD. The idea comes from the documentation of the
  RustyFiles source. The code is ours.
- **Archives** (the pool in `src/arc/engine.c`). Files up to 1 MB are unpacked to memory, and up to 48 threads make them. Each new file has
  its last name from the start and is marked to go when it closes, until its data is complete. When the process ends early, Windows removes
  the file. Its place comes from its open handle. These two checks cost about 5%, and they stay.

The copy and the archives are at the limit of NTFS and Defender. More threads did not help.

Later on the same day, these loops of our own became faster (100,000 files, `tests/bench_fs.c`):

| List and sort | Before | Now |
|---|---|---|
| By type | 58 to 71 ms | 28 to 29 ms |
| By size | 47 ms | 29 to 30 ms |
| By date | 36 ms | 30 to 31 ms |

- **Sort** (`item_of` in `src/fs.c`). Each item has two numbers: the value of the order and the start of the name. Most comparisons end there.
- **Text** (`w_find` and `u8_contains_ci` in `src/util.c`, `plat_lower`). SSE2 compares 8 or 16 places at once. A name search became only 0 to 5%
  faster, because Windows needs most of the time to read the folders.
- The return of free heap memory to Windows after the start gave nothing (70 MB before and after), so it is not in the code.

## 3. The start

- One hidden process waits for the next start (`plat_spare.h`). It has the window size of the last run.
- **The CPU draws the first frames** (`soft.c` in Bare). The graphics driver needs about 200 ms, so a thread makes the device in that time. Then the
  GPU gets all resources and continues. The two pictures differ by 5 of 255 at most, in all looks. `BARE_SOFT=0` turns this off, and
  `BARE_SOFT=only` never uses the GPU. When no GPU comes, the CPU stays.
- The shell setup runs on a thread beside the window (`early_shell` in `src/main.c`).
- A restored tab reads its folder when it comes on the screen (`tab_restore_asleep` in `src/tabs.c`). Before, all tabs read at the start.
- The names and icons of up to 256 file types stay in `types.cache` (`src/shell.c`). A worker checks them after the start.
- Small storage graphs come from the CPU (`draw_small` in `src/ui_storage_draw.c`).
- A folder of 100,000 files is read by two threads.

Conqueror / RustyFiles, in ms, look Normal, medians of 7 starts, 2026-12-26. Warm is with the waiting process, cold is without it. Both programs
had one earlier run, so their caches were there. "Files" and "all" are the first moment from which the middle of the list and the whole
window look like the end (no colour is more than 4 of 255 away).

| Start | Window | Files | All | Memory |
|---|---|---|---|---|
| Cold, empty folder | 44 / 59 | 64 / 198 | 118 / 198 | 58 / 33 MB |
| Cold, 1,000 files | 44 / 75 | 63 / 228 | 118 / 228 | 60 / 43 MB |
| Cold, 100,000 files | 57 / 73 | 120 / 227 | 120 / 227 | 84 / 65 MB |
| Cold, 2,000 pictures | 52 / 76 | 86 / 258 | 141 / 258 | 59 / 42 MB |
| Warm, empty folder | 49 / 39 | 52 / 62 | 54 / 62 | 64 / 26 MB |
| Warm, 1,000 files | 36 / 34 | 48 / 58 | 63 / 58 | 62 / 21 MB |
| Warm, 100,000 files | 36 / 34 | 66 / 60 | 66 / 80 | 89 / 54 MB |
| Warm, 2,000 pictures | 35 / 33 | 48 / 63 | 64 / 63 | 62 / 21 MB |

- With an exact comparison of the pixels, a cold start of Conqueror ends later (247 to 316 ms against 198 to 258 ms). This is the change from
  the CPU to the GPU, which nobody can see.
- The mouse pointer must not be over the measured window (40, 40, 1200 x 800). The fade of the row below it makes "all" about 60 ms later.
- After the merge of `main` in Bare: cold 106 and 119 ms (empty, 1,000 files), warm 56 to 65 ms. This is the same as before the merge.
- The warm starts of the two programs are equal within the spread of the measurement.
- **Liquid has no such numbers.** It takes its window out of captures while it reads the desktop behind it (about 470 ms), so the tool sees nothing.
  The log of the app (`CONQUEROR_FRAMETIMES`) shows its first frame after 97 to 99 ms, the same as Normal. It was 136 ms before the threads of
  the CPU renderer shared the rows.
- About 37 MB of our memory is the graphics driver: 70 MB of private memory with the GPU, 34 MB without it.

## 4. Updates

- `src/update.c` reads the releases of `CONQUEROR_UPDATE_REPO` from GitHub, 20 seconds after the start and at most once in 20 hours.
- It downloads the setup program and compares its SHA-256 with `SHA256SUMS` of the same release. This finds a damaged file. It does not
  protect against a person who can change the release. Only a code signature does that.
- The setup program runs when Conqueror closes, or at once with "Restart and update". Settings > About has the switch.
- Only a copy that setup installed updates itself. A portable copy and Linux show the new version.
- **The repository must be public.** GitHub gives no releases of a private repository without a key, and the app has no key.

## 5. Tests

`test_update`, `tools/test_update.py` (a local server), `test_ops` (junctions, files in use, read-only files), `test_fastcopy`, `test_search`,
`test_roots`, `test_arcengine`.

## 6. Open

- [ ] A real update through the setup program on a PC. It changes the installed copy, so the owner must agree first.
- [x] Push the branch `fast-start` of Bare, and put its commit into `.github/pins.env`.
- [ ] The Linux build of this branch.
- [x] Merge the two newer commits of `main` in Bare into `fast-start` (several windows, fallback fonts).
- [x] Merge `fast-start` into `main` of Bare, and `speed-update-about` into `master`.
- [ ] Memory: 58 MB with an empty folder. RustyFiles has 33 MB. Most of the difference is the graphics driver.
- [ ] No test makes the graphics device fail. Only `BARE_SOFT=only` shows the path without a GPU.
