# Benchmarks

Conqueror 1.0.0 and RustyFiles 1.3.4 (the latest version on that day), measured on 2026-12-27.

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

## Run them again

```powershell
cmake --build build-msvc --config Release --target bench_engine bench_open
build-msvc\bin\Release\bench_engine.exe search C:\Windows notepad
build-msvc\bin\Release\bench_open.exe 9 <folder> -- <Conqueror.exe> <rustyfiles.exe>
```

The comments at the top of the two source files have the other options.
