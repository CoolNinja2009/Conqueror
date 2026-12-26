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

## 3. The start

- One hidden process waits for the next start (`plat_spare.h`). It has the window size of the last run.
- A cold start shows the window with the last picture before the setup of the app (`bare_window_early` in Bare).
- A folder of 100,000 files is read by two threads.

Conqueror / RustyFiles, in ms. Warm is with the waiting process, cold is without it.

| Start | Window | File list complete | All complete | Memory |
|---|---|---|---|---|
| Warm, empty folder | 36 / 34 | 42 / 62 | 65 / 62 | 80 / 25 MB |
| Warm, 100,000 files | 35 / 35 | 173 / 63 | 173 / 81 | 106 / 43 MB |
| Warm, 2,000 pictures | 35 / 35 | 64 / 65 | 219 / 65 | 81 / 21 MB |
| Cold, empty folder | 56 / 59 | 248 / 197 | 278 / 197 | 77 / 33 MB |
| Cold, 100,000 files | 45 / 74 | 367 / 228 | 367 / 228 | 105 / 65 MB |
| Cold, 2,000 pictures | 52 / 68 | 277 / 237 | 438 / 237 | 79 / 44 MB |

The warm start with 100,000 files changed a lot between runs: 65 to 191 ms here, and a median of 95 ms in the run before.

- A cold start needs about 200 ms for the graphics driver (D3D12, NVIDIA). RustyFiles needs less, because its window uses less of it.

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
- [ ] Push the branch `fast-start` of Bare, and put its commit into `.github/pins.env`.
- [ ] The Linux build of this branch.
- [ ] A cold start is slower than RustyFiles until the file list is complete.
- [ ] Memory: 77 MB with an empty folder. RustyFiles has 33 MB.
