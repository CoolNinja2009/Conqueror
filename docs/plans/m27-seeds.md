# Milestone 27: Seeds

Owner request, 2026-12-23: Seeds with all features, on a branch of its own (`seeds`), for each system. The idea comes
from `docs/notes/instant-files.md`.

## What it is

A large file becomes a **seed**. It keeps its name, size, dates and place, but it uses no space. When a program opens it,
Conqueror makes the file again from its **source** and compares each byte with the saved hash. The program sees an ordinary file.

A source is one of these:

| Kind | Example | How the bytes come |
|---|---|---|
| Copy | The same file on a different drive | Read the copy |
| Archive | The ZIP or 7z from which the file came | Extract one item |
| Link | A download page with a hash of the publisher | HTTPS, from the start of the file |

## The first rule: never lose the only copy

Seeds removes good bytes. So each rule here is stronger than speed or space.

1. **Read the source completely before the bytes go.** The hash of the source must be equal to the hash of the file.
   A date, a size or a CRC finds a candidate. It never proves one. A link is also read completely.
2. **One lock for the hash and for the removal.** The file has a lock from the first byte of the hash until the bytes are
   gone. When a program opens the file in that time, Conqueror stops and the file stays as it is.
3. **The record comes first.** The hash, the sources and the state are on the disk before the bytes go. The identity (number,
   size, hash) is also in the seed itself.
4. **No byte without a check.** Each block of 4 MB has its own SHA-256. A block that is not correct never gets to a program. The next
   source then gives that block.
5. **A seed is never a source.** Two files that need each other would both be lost. A file that a seed needs cannot become a seed.
6. **The same file is not a second copy.** Hard links and other paths to the same file do not count.
7. **A failure leaves a seed or a complete file.** After a crash, the start of the helper looks at each file that was in work.
8. **Fail closed.** Without the helper, a program gets an error. It never gets zeros.
9. **Never unregister a folder with seeds** (Windows). `CfUnregisterSyncRoot` deletes each file that has no bytes.
10. **Tell before a source goes.** Conqueror asks before it deletes, moves or renames a source. The helper finds a source with a new
    name by its file number. When a source is gone, the seed gets the mark "At risk".

## What cannot become a seed

Files below 1 MB, files with more than one hard link, encrypted files, read-only and system files, files in a cloud folder,
files in the folder of the system or of installed programs, files directly in the root of a drive, files in a `.git` folder,
links, open files and files that a seed needs. The target must be NTFS on a fixed drive (Windows) or a local file system (Linux).

## Windows

Measured on 2026-12-23 with a throwaway program (build 26300, NTFS, normal user):

| Question | Result |
|---|---|
| Convert an ordinary file and remove its bytes | Works. The file uses 0 bytes. Named streams stay and can be read without a fetch |
| Remove the bytes while a program has the file open | Refused (error 32) |
| A file with two hard links, or read-only | Refused (0x8007018C, access denied) |
| Move a seed out of the root with Explorer | Windows asks for the bytes first. The moved file is an ordinary file |
| Move a folder with seeds out of the root | Windows moves it and asks for nothing. The helper must find it again |
| Delete a seed | Works, with a callback |
| Open a seed without the helper | Error 362, no zeros |
| Move a seed out without the helper | Refused (error 362) |
| Rename a folder above the root while the helper runs | Refused (error 5). The root itself: error 395 |
| `CfUnregisterSyncRoot` | Deletes each seed. A file with its bytes stays |
| `CopyFile` of a file that is partly there | Error 379, with each policy but `FULL` |
| 300 roots at one time | 1.9 seconds |

Decisions:

- **Policy `FULL`.** A program gets its first byte when the complete file is there. `PROGRESSIVE` gives errors 327 and 379 (see items
  10 and 16 of `docs/notes/instant-files.md`). A large video thus waits. Conqueror plays such a video from its source.
- **After the bytes are back, the file is an ordinary file** (`CfRevertPlaceholder`). So Windows can never remove the bytes again.
- **The root is the highest possible folder** below the drive or the user folder, for example `D:\Games` or `Downloads`. The user
  seldom renames these folders. When a cloud folder or a root of a different job is in it, the next lower folder is the root.
- **The helper stays.** It starts at sign-in while there are seeds, and it uses no processor time when nothing happens.

## Linux

- A seed is a symbolic link into one FUSE file system of the helper: `<data folder>/seeds/mnt/<identity>/<name>`. The user can
  rename or move the link. The folder of the user is not covered by a file system.
- Without the helper the link points to nothing: "No such file". No program sees zeros.
- The identity is in the target of the link: number, size, date, permissions and hash. So Conqueror shows the size without the helper.
- The first file itself stays without its bytes (they are holes) in a "shell" folder on the same disk: `<data folder>/seeds/shell`, or
  `.conqueror-seeds` in the highest folder of a different disk where the user can write. So its permissions, attributes and number are
  the same when it comes back.
- The change to a seed: a lease (`F_SETLEASE`) shows each open of another program. `RENAME_EXCHANGE` puts the link in the place of
  the file, the file moves to the shell folder, and only then its bytes go. A stop between the steps leaves a complete file.
- A read waits only for its own block, because each block has its hash. So a video plays at once. When the half is there, the helper gets
  the other blocks too.
- When all blocks are there, the complete file replaces the link in one step. When all programs close the file before that, the bytes go again.
- A write brings the complete file back to its place first. When that is not possible, a mark (`user.conqueror.changed`) on the shell
  tells that it is the only copy.
- No event tells that another program moved or deleted a seed. Conqueror tells the helper about its own changes (`JOB_SEEN`). For
  other programs the helper reads the folders near the last place, for 4 seconds at most.
- A seed belongs to one data folder. The helper of a portable copy does not touch the seeds of another copy.
- `fanotify` was refused: it needs administrator rights, and a program sees zeros when the helper ends.
- A mount over each single file was refused: a program could not rename or delete the file, and a limit of 1,000 mounts applies.
- FAT, exFAT, NTFS and network drives are refused: they have no links or no holes.
- A program in a Flatpak or Snap box perhaps cannot open the mount. It then gets "No such file".

macOS: `plat_seed_can` says "not supported". The menu does not show Seeds there.

## Features

1. **Shrink to a seed** in the right-click menu of files and folders, `:shrink`. A sheet shows the sources that Conqueror found, the space
   that you get, and each file that cannot become a seed, with the reason.
2. **Sources come by themselves.** Conqueror looks for the archive (same folder, folder above, Downloads), for a copy on other drives and in folders
   that the user names, and for the download address that the browser saved (`Zone.Identifier`, `user.xdg.origin.url`).
   A GitHub or Hugging Face address also gives the hash of the publisher.
3. **Seeds view** (`:seeds`): the space that you got, all seeds with source, safety and last use. Bring back one or all, check the sources.
4. **Safety mark**: Safe (two good sources or more), One source, At risk (no good source).
5. **Shrink again**: a file that came back can go back to a seed after 1, 7 or 30 days without use (off at the start).
6. **Seed packet** (`.cqseeds`): a small file with the names, sizes, hashes and links of a folder. On a different PC, **Plant** makes all
   files of the folder as seeds. They come from the internet when a program opens them. Only files with a link can be in a packet.
7. **Who opened it**: the log shows which program brought a file back.
8. **Space guard**: a file does not come back when less than 1 GB (2% on a drive below 50 GB) would stay free.
9. **Without Conqueror**: `ConquerorSeeds --bring-back <file or folder>` and `--bring-back-all`. The setup program asks before an uninstall.
   Both commands first stop the shrinks that wait or work there.

Not in this milestone: recipes (a converted video or a build output) because their bytes are seldom the same, and a git remote.

## Parts

| File | Job |
|---|---|
| `src/seeds.c`, `src/seeds.h` | The catalogue `seeds.db`: seeds, blocks, sources, jobs, log. Used by Conqueror and by the helper |
| `src/seedsrc.c`, `src/seedsrc.h` | The sources: read, compare, find. ZIP streams come through miniz, other archives through `ConquerorArc` |
| `src/seedserve.c`, `src/seedserve.h` | The helper: jobs, give the bytes to a program, start checks, shrink again, sources that moved |
| `src/seed_helper.c`, `cmake/seeds.cmake` | `ConquerorSeeds`: the program |
| `src/seedpack.c`, `src/seedpack.h` | The seed packet: write, read, checks |
| `src/seedfind.c`, `src/seedfind.h` | Finds sources: near the file, in the folders of the user, on all drives |
| `src/seedview.c`, `src/seedview.h` | The model of the window: a copy of the catalogue, the marks, new jobs |
| `src/ui_seeds.c`, `src/ui_seeds_sheet.c` | The view, the marks, the guards for sources and the commands; the sheets |
| `src/plat/plat_seed.h`, `plat/win/seed.c`, `plat/linux/seed.c`, `plat/linux/fusefs.c` | The system part |

## Tests

`tests/test_seeds.c` runs the complete chain with the real system part in a disposable folder: shrink, open by a different program, copy,
move, rename, delete, change of the file, wrong bytes in the source, a source that is gone, a second source, a stop of the helper at each step,
and packets. `tools/test_seeds.py` kills the helper at random times and compares all files after each round.
