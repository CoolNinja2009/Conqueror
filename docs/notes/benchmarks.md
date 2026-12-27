# Benchmarks

Conqueror 1.0.0 and RustyFiles 1.3.4 (the latest version on that day), measured on 2026-12-27. The comparison with Arke is [below](#arke-0151).

## The PC

AMD Ryzen 7 7700X (16 threads), 32 GB of memory, GeForce RTX 5070, NVMe SSD, Windows 11 (build 26300) with Microsoft Defender on.
Other programs were open, such as a browser. The PC was not in a special state.

## Engines

The times are in ms. The two programs took turns on the same files. The first run of each did not count. "Range" is the fastest and the slowest run.

| Work | Runs | Conqueror | Range | RustyFiles | Range |
|---|---:|---:|---|---:|---|
| Find `notepad` in the names of `C:\Windows` (both found 71) | 5 | 1,015 | 1,004 to 1,144 | 1,279 | 1,254 to 1,316 |
| Delete 10,000 files of 4 KB permanently | 5 | 401 | 314 to 468 | 480 | 464 to 661 |
| Unpack a ZIP with the same 10,000 files | 5 | 1,762 | 1,637 to 1,795 | 1,826 | 1,798 to 2,081 |
| Copy the same 10,000 files | 7 | 1,448 | 1,403 to 1,525 | 1,466 | 1,395 to 1,575 |
| Copy one file of 1 GB | 7 | 469 | 454 to 494 | 457 | 427 to 524 |

- `tests/bench_engine.c` calls the engines of Conqueror. A small Rust program calls the engines in the source of RustyFiles 1.3.4. No window
  is open, so the times do not include the work of a window.
- The number of files was checked after each copy and each unpack.
- The ranges overlap for all work but the search. The delete shows a difference in the median, and its ranges touch.

## Start

The times are in ms from the start of the program, medians of 9 starts. `tests/bench_open.c` starts the programs in turns and reads the pictures of
their windows (1200 x 800).

- **Window:** a window is visible.
- **Files:** the middle of the file list looks like its end.
- **Whole window:** all of the window looks like its end. No colour is more than 4 of 255 away. In Conqueror this includes the storage graph.
- **Exact end:** the last change of any pixel. Conqueror changes from the processor to the graphics card then, which you can't see.
- **Memory:** the private working set of the process with the window.

### Cold: no process of the program runs before

| Folder | Program | Window | Files | Whole window | Exact end | Memory |
|---|---|---:|---:|---:|---:|---:|
| Empty folder | Conqueror | 54 | 69 | 163 | 301 | 58 MB |
| Empty folder | RustyFiles | 73 | 242 | 242 | 242 | 32 MB |
| 1,000 files | Conqueror | 53 | 72 | 169 | 293 | 60 MB |
| 1,000 files | RustyFiles | 76 | 242 | 242 | 242 | 43 MB |
| 100,000 files | Conqueror | 53 | 153 | 153 | 285 | 85 MB |
| 100,000 files | RustyFiles | 76 | 244 | 244 | 244 | 63 MB |
| 2,000 pictures | Conqueror | 51 | 161 | 164 | 278 | 60 MB |
| 2,000 pictures | RustyFiles | 82 | 260 | 260 | 260 | 43 MB |

### Warm: a process of the program waits in the background

| Folder | Program | Window | Files | Whole window | Exact end | Memory |
|---|---|---:|---:|---:|---:|---:|
| Empty folder | Conqueror | 64 | 70 | 71 | 71 | 64 MB |
| Empty folder | RustyFiles | 33 | 63 | 63 | 63 | 16 MB |
| 1,000 files | Conqueror | 66 | 74 | 74 | 74 | 65 MB |
| 1,000 files | RustyFiles | 34 | 64 | 77 | 77 | 18 MB |
| 100,000 files | Conqueror | 65 | 77 | 77 | 185 | 90 MB |
| 100,000 files | RustyFiles | 34 | 64 | 699 | 820 | 34 MB |
| 2,000 pictures | Conqueror | 65 | 74 | 74 | 83 | 65 MB |
| 2,000 pictures | RustyFiles | 34 | 63 | 66 | 66 | 20 MB |

In the warm start with 100,000 files, the window of RustyFiles was complete after 90 to 834 ms. An earlier run on the same day gave 80 ms for both
programs. Thus we make no claim from that row.

## Limits

- This is one PC. Another disk, virus scanner or graphics driver gives other numbers.
- The starts of Conqueror are in the look Normal. The default look, Liquid, hides its window from captures while it reads the desktop behind it, so
  the tool can't measure it. The log of the app shows its first picture at about the same time as in Normal. Liquid also needs more memory
  (see [memory.md](memory.md)).
- The tests do not say which program is better. The two have different features.

## Arke 0.15.1

Measured on 2026-12-27 on the same PC, with the same rules. A game and Microsoft Defender used the processor during the tests.

### File work

"Before" is the shell engine of Windows, which did the deletes to the Recycle Bin and the moves until this day. A small Rust program calls the engine
in the source of Arke. The times are medians in ms.

| Work | Runs | Conqueror | Range | Arke | Range | Before |
|---|---:|---:|---|---:|---|---:|
| Folder with 20,000 files to the Recycle Bin | 3 | 508 | 488 to 517 | 534 | 522 to 639 | 6,014 |
| 300 files to the Recycle Bin | 4 | 272 | 258 to 277 | 302 | 253 to 420 | 3,996 |
| 3,000 files to the Recycle Bin | 3 | 2,558 | 2,549 to 2,618 | 2,765 | 2,761 to 2,799 | |
| Move 300 files on one drive | 3 | 175 | 168 to 198 | 185 | 180 to 187 | 5,784 |
| Move 3,000 files on one drive | 4 | 1,357 | 1,345 to 1,374 | 1,521 | 1,480 to 1,544 | |
| Copy 20,000 files | 10 | 3,169 | 3,091 to 3,247 | 3,263 | 3,118 to 3,302 | |
| Delete 20,000 files permanently | 10 | 820 | 707 to 944 | 775 | 634 to 904 | |
| List 100,000 files, sorted | 18 | 56 | 47 to 79 | 71 | 56 to 103 | |
| USB stick: copy 300 files to it | 3 | 3,858 | 3,346 to 4,191 | 4,889 | 4,712 to 6,472 | 4,560 |
| USB stick: move 300 files | 16 | 2,198 | 1,806 to 6,282 | 2,557 | 2,176 to 3,397 | 4,090 |
| USB stick: delete 300 files | 3 | 984 | 918 to 1,308 | 1,073 | 1,012 to 1,120 | 1,697 |
| USB stick: copy one file of 150 MB | 2 | 20,592 | 19,282 to 21,902 | 19,922 | 17,524 to 22,320 | 17,661 |

- Only two rows have ranges that do not touch: 3,000 files to the Recycle Bin and the move of 3,000 files. The other rows with Arke are close.
- The stick is a Generic Flash Disk with 29.5 GB (NTFS). The speed of the stick limits the large file.
- Do not measure in a folder of a cloud program or of Seeds. The fast engine leaves such a folder to the shell. In the first runs, an old test
  registration of Seeds on `%TEMP%\claude` made all programs slow.

### Start

The official `arke.exe`, the look Normal, medians of 7 starts in ms.

| Start | Folder | Program | Window | Files | Whole window | Memory |
|---|---|---|---:|---:|---:|---:|
| Cold | Empty folder | Conqueror | 62 | 138 | 154 | 60 MB |
| Cold | Empty folder | Arke | 248 | 417 | 417 | 42 MB |
| Cold | 3,000 files | Conqueror | 62 | 81 | 81 | 63 MB |
| Cold | 3,000 files | Arke | 248 | 274 | 373 | 47 MB |
| Cold | 100,000 files | Conqueror | 62 | 81 | 81 | 63 MB |
| Cold | 100,000 files | Arke | 278 | 618 | 618 | 62 MB |
| Warm | Empty folder | Conqueror | 62 | 90 | 90 | 66 MB |
| Warm | Empty folder | Arke | 31 | 40 | 355 | 33 MB |

### Search

Conqueror has an index of the names on all NTFS drives since this comparison (`src/nameindex.c`). It is off until the user turns it on.
The time of one Arke search was not measured, so the second table compares only the index with a read of all folders.

| Work | Conqueror | Arke |
|---|---:|---:|
| Make the index of all drives, one of them a slow hard disk | 94 s, 1.95 million names, 59 MB | 59 s, 2.2 million names, 63 MB |
| Make the index of `C:\` only | 8 to 13 s | |
| Open the saved index at the next start | 0.13 s | |

| Search of `C:\` (2.4 million names) | Results | With the index | All folders read |
|---|---:|---:|---:|
| `notepad` | 83 | 30 ms | 2,919 ms |
| `report` | 1,296 | 33 ms | 2,663 ms |
| `*.psd` | 11 | 20 ms | 2,415 ms |
| `ext:dll d3d` | 352 | 9 ms | 2,486 ms |
| `regex:^index\d*\.js$` | 1,570 | 27 ms | 2,529 ms |

- The results of both ways were the same, item by item.
- A search of all drives needs 90 to 115 ms. About 40 ms of it is the read of a FAT32 drive, which has no index.
- The first search after a pause of 2 minutes loads the index and needs up to 0.25 s. The private memory is then about 110 MB. It is free again after 2 minutes.
- The index only tells which folders can have a result. Conqueror then reads these folders, so size, date and permissions are never old.
- Run the comparison outside of the Claude app. That app shows its programs a private copy of `AppData`, and then the two ways do not agree there.
  The index of all drives in the first table was made in that app, so it has fewer names.
- `BENCH_WALK=1 bench_engine names <index folder> C:\ notepad` compares the two ways.

### Why a delete and a move are fast now

- The Recycle Bin gets an item with one rename and one small record (`src/fastbin.c`, `src/plat/win/bin.c`). The shell visits each file of a folder.
- One thread does the renames. In a test with 5,000 renames, one thread needed 2.0 s, two needed 7.2 s and four needed 30 s.
- The shell still does all that is not usual: links, cloud files, a full bin, a policy, a taken name, a file in use.
- An item in the bin keeps its permissions. The shell gives it those of the bin. No other user gets more rights.
- A rename keeps the permissions of the old folder. Thus a move uses it only when both folders give the same permissions to their items. If not, the
  shell does the move.

## Run them again

```powershell
cmake --build build-msvc --config Release --target bench_engine bench_open
build-msvc\bin\Release\bench_engine.exe search C:\Windows notepad
build-msvc\bin\Release\bench_open.exe 9 <folder> -- <Conqueror.exe> <rustyfiles.exe>
```

The comments at the top of the two source files have the other options.
