# M22: instant files

A copy shows all its files in the target folder in a moment. Any program can open them at once, and the bytes follow.
The reasons, the prior art and the first measurements are in `docs/notes/instant-files.md`.

## What the user gets

1. The user pastes a folder from a card or a slow drive.
2. All names, sizes and dates are in the target folder in about one second.
3. The user opens a video that is not there yet. The program waits only for the parts that it reads.
4. The panel shows "Ready to use" and the progress. It tells when the drive can go.
5. At the end, only ordinary files are left. Nothing of the mechanism stays.

## Scope of version 1

- Copy only. A move deletes its source, so a move stays an ordinary transfer.
- Only copies where no name is in the target. A copy with conflicts stays an ordinary transfer.
- Only copies where the user gains time (`instant_worth`): 32 MB or 500 files from a removable or network drive, 2 GB
  or 20,000 files from a fixed drive. An ordinary copy of less takes a few seconds, and it is faster for many small files.
- The target is NTFS on Windows, or ext4, btrfs, xfs, f2fs, tmpfs, zfs or bcachefs on Linux.
- Each problem before the start makes an ordinary copy without a message. The user never has to know why.

## Parts

| Part | File | Job |
|---|---|---|
| Engine | `src/instant.c`, `src/instant.h` | Scan, job file, order of the work, source reads, retries, stop, resume. Portable C11 |
| System interface | `src/plat/plat_instant.h` | Shows items without bytes, asks for bytes, makes ordinary files at the end |
| Windows | `src/plat/win/instant.c` | Cloud Files API on NTFS. No administrator rights, no own driver |
| Linux | `src/plat/linux/instant.c` | FUSE over the new folder. No root rights (`fusermount3`), no libfuse |
| POSIX files | `src/plat/posix/file_at.c` | Reads and writes at a place in a file |
| Helper | `src/instant_helper.c` | `ConquerorInstant`: one process for each state folder. It lives on when Conqueror closes |
| UI | `src/ui_instant.c` | The start from Paste and drop, the panel rows, the end of a job |

When the backend says `PLAT_ERR_NOT_SUPPORTED` (for example on an exFAT drive, or without `fusermount3`), the copy is an
ordinary copy. The macOS preview does not compile the engine. A backend there needs only the functions of
`plat_instant.h`.

### What the engine needs from a system

| Function | Meaning |
|---|---|
| `plat_instant_can` | Can this folder show items without bytes? |
| `plat_instant_open` | Shows the items, or continues an earlier job |
| `plat_instant_fill` | Asks for all bytes of one item. The backend gets them with the `read` call of the engine |
| `plat_instant_settle` | Makes ordinary files and removes the mechanism. It refuses while one item has no bytes |
| `plat_instant_files_only` | True on Linux: a root of loose files holds no folders, so each new folder is its own root |

The engine never knows how a system does it. The backend never knows where the bytes come from.

## A job

Conqueror scans the sources on a worker thread and writes `<state folder>/instant/<id>/job`. It then starts the helper.
The two processes talk only through small files in the job folder (`src/instant.h` lists them). There is no server and no
socket. This gives three properties: Conqueror can close, the helper can crash, and the computer can restart. In each
case the next helper reads the folder and continues. While a job is not complete, the helper starts at sign-in.

The states are: starting, copying (with the variants no source, no target and disk full), finishing, done, stopped and
refused.

### Order of the work

1. Requests of a program that waits.
2. Files that a program asked for.
3. All other files, in the order of the folders. Ten threads do small files (four for a removable or network drive). Files
   of 8 MB or more go one at a time.

### Safety rules

1. The engine never changes a source.
2. Windows deletes items without bytes when their folder stops to be a sync root. So `plat_instant_settle` walks the
   folder first and refuses while one such item is left.
3. The helper compares the size and the time of a source at its open and at its last read. A new version of the source
   starts the copy of that file again.
4. An error of a source counts only when its volume is still there with the same identity. A drive that is away makes the
   job wait.
5. A new job never starts in or above a cloud folder, or in the folder of a different job.
6. A stop keeps the complete files. A file that a program changed is made complete first.
7. The Mark of the Web is on each file that a program can run before the job says that it is ready.

8. The setup program ends the helper before it replaces its file (`--quit`), and starts it again. An uninstall asks the
   user and stops the copies (`--stop-all`), because a file without its bytes would never open again.

## Windows

The backend uses the Cloud Files API. Each new folder is a sync root, and each item is a placeholder. Windows asks the
helper for bytes in `on_fetch`. After its last byte, a file stops to be a placeholder (`CfRevertPlaceholder`). At the
end, `CfUnregisterSyncRoot` removes the root. Without the helper, an open of a file without bytes gives the error "The
cloud file provider is not running".

## Linux

The backend speaks the FUSE protocol of the kernel (version 7.31, with fixed record sizes). `fusermount3` mounts it.

- **A new folder** is a mount over the folder itself. The real folder below it holds only complete files. Thus a kill of
  the helper removes the mount (`auto_unmount`) and shows the complete files, and never a file with only a part.
- **Loose files** get a hidden folder `.conqueror-<id>` in the target with the mount, and a relative link for each file. The
  complete file replaces its link.
- **Part files** are in the hidden folder, in pieces of 256 KB. A map file keeps the pieces that are there. It continues
  after an ordinary end of the helper. After a kill, a file that was not complete starts again.
- A program can change, rename, move, delete and add items during the copy. A change makes the file complete first.
- `user.conqueror.waits` and `user.conqueror.mount` are extended attributes. They tell Conqueror which files wait.
- The start at sign-in is `~/.config/autostart/conqueror-instant-<number>.desktop`.
- The helper needs `/dev/fuse` and `fusermount3` (package `fuse3`). Without them the copy is an ordinary copy.
- A program that keeps a file open at the end of the copy keeps the mount alive. The job is done, and the mount goes when
  the program closes the file.

## Decisions

- Loose files make the target folder itself the root. New folders are each a root of their own, so that the other items
  of the target stay out of the job.
- `created` of a new file is the time of the copy, and `written` is the time of the source, as in Explorer.
- A security scan at the open of a large video asks for the full file. The backend refuses this one request, and the
  program then gets the ranges that it reads. This applies only to video and sound files of 64 MB or more. Programs,
  scripts, documents and archives always wait for the scan.
- Undo during a job is a stop and then the ordinary Undo of a copy (Recycle Bin).

## Later

- Seeds (files that Conqueror makes again when a program opens them) can use the same system interface. Its `read` call
  does not say where the bytes come from.
- macOS: File Provider or macFUSE behind the same interface.
- Moves, and jobs from remote locations and archives.

## Tests

- `tests/test_instant.c` (both systems) runs real jobs in a disposable folder: ready at once, reads by a second process,
  resume after an end of the helper, a renamed folder, a stop, a changed and a deleted source, a file that a program keeps
  open, and the requests of the setup program.
- `tests/posix/test_instant_fs.c` tests the Linux file system without the engine.
- `tools/test_instant.py <folder of the programs>` kills the real helper at random times and compares each file. `--drives`
  removes drives and fills a disk. `--speed` measures. Its first lines show the commands.
- `CONQUEROR_INSTANT_LIMIT=<KB per second>` makes the source slow, for tests and demonstrations. Conqueror then handles each
  source as a slow drive.

### Results, 2026-12-23

One PC with an SSD and Windows 11. The Linux numbers are from an Arch virtual machine on the same PC. The source was a
fast drive, so an ordinary copy is faster to its end. The gain is the time until the first use. "Ordinary copy" is
`shutil.copytree` of Python. The shell engine of Conqueror on Windows is slower for small files (`m29-fast-copy.md`, section 1).

| Copy | Names are there | Last bytes of the last file, when asked | End | Ordinary copy |
|---|---|---|---|---|
| Windows, 4 files, 1 GB | 0.4 s | 0.25 s | 1.0 s | 0.8 s |
| Windows, 5,000 files, 100 MB | 1.0 s | 0.02 s | 3.9 s | 2.2 s |
| Linux, 5,000 files, 100 MB | 0.04 s | not measured alone | 1.0 s | 0.3 s |
| Linux, 4 files, 1 GB | 2.0 s (1.8 s to look at the sources) | not measured alone | 9.9 s (each file goes to the disk) | 2.3 s |

- Kills: the helper was killed at random times, 36 times or more on each system. At the end all 161 files were the same as
  the sources, and no file ever showed only a part of its bytes as complete.
- Full disk and lost drives: the job waits and continues. Linux: a full disk, a lost source and a lost target. Windows: a
  lost source.
- Not tested: a restart of the computer (the command of the sign-in entry was started by hand), a real camera card, phone
  or server, a full or lost target drive on Windows, Windows Search and backup programs during a copy.
