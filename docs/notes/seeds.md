# Seeds

A seed is a file that takes no space on the disk. It keeps its name, its size, its place and its dates. Its content is in a
different place: a copy, an archive or a download address. When a program opens the seed, the content comes back from there.

The design and the reasons are in `docs/plans/m27-seeds.md`. The words of the app are in `docs/notes/seeds-wording.md`.

## Use

1. Select files or folders. Right-click and choose **Shrink to seed**, or type `:shrink`.
2. Read the list. It shows the source of each file and how safe the file is.
3. Choose **Shrink**. Ctrl+Z brings the files back.

`:seeds` shows all seeds. **Bring back** makes ordinary files of them. **Check sources** reads each source completely.

A file comes back when a program reads it. It then stays an ordinary file. The setting "Shrink seeds again" (Settings > Files) makes it a
seed again after 1, 7 or 30 days without use. It is off at the start.

A video that has a copy plays from the copy, so the seed stays small.

## Where the sources come from

- The same folder, the folder above it, Downloads and the folders that you chose with **Look in folder**.
- **Look on all drives** reads all fixed and removable drives. It leaves out large compressed archives in Downloads, because each of them must be
  read from its start.
- The address that the browser saved with a download. A file with only such a source is not selected in the list: select it yourself.

Conqueror reads the complete source and compares it with the file before it removes anything.

## Safety

- **Safe**: two sources or more. **One source**: keep it. **At risk**: no source is good, so the content perhaps cannot come back.
- Conqueror asks before it deletes, moves or replaces a source. On Windows the helper also stops other programs (Settings > Files).
- Each block of 4 MB has a checksum. A program gets the correct bytes or an error. It never gets wrong bytes or zeros.
- **A backup or a disk image of a seed has no content.** Bring the files back before you make one, or save the sources too.
- Without Conqueror's helper, a seed gives an error when you open it. The helper starts when you sign in.
- An uninstall brings all seeds back first (Windows). On Linux a package manager cannot do that: run
  `ConquerorSeeds --bring-back-all` before you remove the package. If you did not, install Conqueror again. The seeds then work.
- On Windows a deleted seed does not go to the Recycle Bin. Windows removes it at once. Undo makes it again, and so does the tab Deleted in
  the Seeds view. A folder with seeds in it goes to the Recycle Bin as usual.
- A copy of a seed to a different folder is an ordinary, complete file. An archive, an upload and a send have its content too.
  On Linux this is true for copies that Conqueror makes, and for `cp`. A program that copies the link itself (`cp -a`, `cp -r`, some file managers) makes a
  second name of the same seed. You can read through it, but a change through it gets an error after the seed came back.
- A source must be on a real disk. A file in memory (`/tmp` on many Linux systems) or in a temporary folder cannot be a source.
- Linux does not tell Conqueror when a different program moves or deletes a seed. Conqueror looks for it. The list shows **Not found** for a seed
  that it does not find, and its sources stay protected for 30 days. Remove it from the list, or make it again.

## Seed packets

**Save a seed packet** (`:seeds pack`) writes a small text file with names, sizes, checksums and links. On a different PC, **Plant** makes the
same files as seeds. Only files with a link are in a packet. A packet has no paths of your PC.

## Limits

- Windows: only NTFS on a fixed drive. Not in a cloud folder, not directly in the root of a drive.
- Linux: not on FAT, exFAT, NTFS or a network drive. A seed is a symbolic link, so a program shows it as a link. A program in a Flatpak or Snap box
  perhaps cannot open it. A program that opens the file with `O_NONBLOCK` can get the error "try again". When the disk is full, a read gives
  a general input error.
- Linux gives a new creation date to a file, because the system has no function to set it.
- Files below 1 MB, read-only files, encrypted files and files with more than one name cannot become seeds.
- Two data folders of Conqueror cannot have seeds below the same top folder (error 378).
- macOS has no seeds.

## Facts for developers

- The Windows shell deletes a seed for good without a word when it is an item of the list. `ui_seeds_not_in_bin` tells it to the delete sheet.
- `CfGetSyncRootInfoByPath` is also true for the folders of seeds and instant files. `plat_cloud_root` leaves them out, by the provider name.
- A virus scanner opens a file that came back, and Windows then takes the lock of the helper away. So a job tries again for 4 seconds.
- A copy and a player that ask for thumbnails, media tags or picture facts bring a seed back. Code that shows a file must use
  `.cached_only` or skip files with `PLAT_ATTR_RECALL_ON_DATA_ACCESS`.
- The helper ends when no seed and no job is left. `--count`, `--quit`, `--bring-back <path>` and `--bring-back-all` are for the
  setup program and for repairs.
- `--bring-back-all` first stops the jobs that make seeds: shrink, shrink again, make again and plant. A job that waits ends at once. A job that
  works ends safely, and its file stays complete or comes back. Only then does it read the list of seeds. So after exit code 0, no job from
  before makes a seed. `--bring-back <path>` does the same for the jobs at the path and below it, and the other jobs continue. "Bring back
  all seeds" in the window stops the jobs that came before it.
