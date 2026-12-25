# File systems

This note tells which file systems Conqueror can read and write, who does the work, and what a test proved.
The readers are in `disk/src/fs/`. Each one only reads: it has no code that writes to a disk.

## Who opens a drive

1. The system has a driver: the drive is a normal drive with a letter or a mount. Conqueror reads and writes it through the system, without
   the mark "Read-only". This is also true for a driver that the user installed, for example WinBtrfs on Windows.
2. The system has no driver, and Conqueror has a reader: the drive opens as normal folders with the mark "Read-only". The user can open and
   copy the files. Conqueror refuses each change.
3. No reader knows the drive: Conqueror tells the reason, for example "This drive is encrypted. Unlock it first."

Conqueror has no writers of its own for the file systems of rule 2. A wrong write can destroy all files of a drive, so a writer needs its own
plan and tests with the real programs of each file system.

## Support

"Own test volumes" means that only volumes from our own test code proved the reader. The same person wrote both, so a wrong idea of the format
can be in both. "Real volume" means a volume of the real program. Nearly all of the real volumes are empty: they prove the start of
the volume and the root folder, but not the content of files.

| File system | Write | Read by Conqueror | Proof on a real volume |
|---|---|---|---|
| NTFS | Windows, Linux | Yes | The same script and test |
| FAT12, FAT16, FAT32, exFAT | Windows, Linux | Yes | `tools/linux/make_disk_images.sh` makes volumes with files for `fs_real.rs` |
| ReFS | Windows, on the editions that have it | No. Conqueror tells the user that Windows opens it | None |
| ext2, ext3, ext4 | Linux | Yes | The same script and test |
| XFS | Linux | Yes, without the log and realtime files | Empty volumes of version 4 and 5 |
| Btrfs | Linux, WinBtrfs | Yes, on one device, without the log tree | Empty volume |
| HFS+, HFSX | macOS | Yes, without a replay of the journal | Empty volume |
| APFS | macOS | Yes. Not: encrypted, sealed or Fusion volumes, snapshots, and files with LZVN or LZFSE | Empty volume |
| HFS | No | Yes. The resource forks are not in the list | Empty volume |
| F2FS | Linux | Yes, on one device, at the last checkpoint | Empty volume |
| NILFS2 | Linux | Yes, the newest state only | Empty volume |
| JFS | Linux | Yes, for Linux and OS/2, without the log. Not: AIX | Empty volume |
| ReiserFS | Old Linux | Formats 3.5 and 3.6, with the journal in memory | Empty volume |
| Reiser4 | Linux with a patch | Format 4, also with compressed files. Not: format 5 | Empty volume |
| UFS1, UFS2 | FreeBSD | Yes. Not: HP-UX, compressed files of Solaris | Only the start of a volume |
| ZFS | Linux, FreeBSD | One device or a mirror. Not: RAID-Z, more devices, encrypted datasets, snapshots | Only the labels of a pool |
| HPFS | Old Linux | Yes, without the extended attributes | Only the start of a volume |
| Minix | Linux | Versions 1, 2 and 3 | Empty volumes |
| Bcachefs | Linux with a module | Versions 0.13 to 1.40 on one device, also after a crash. Not: encrypted volumes | Volumes without files |
| EROFS | No (made one time) | Yes, on one device, all compressions | Volumes with folders and one empty file |
| SquashFS | No (made one time) | Versions 1 to 4, all compressions | Versions 3 and 4 with gzip: 3 items each, read without an error |
| ISO 9660 | No (made one time) | Yes, the first session | Three discs with 4 files each |
| UDF | Windows, Linux, macOS | Yes, also on a stick or a hard disk | Two discs of Windows with 64 files (`disk/tests/data`), one file compared |
| JFFS2 | Linux | Dumps without the spare areas. Not: Rubin compression | None |
| UBIFS | Linux | Volumes and UBI images. Not: encrypted files, authentication | Volume with 5 items |
| YAFFS2, YAFFS1 | Linux with a patch | Dumps with the spare areas | None |

## What the user must know

- Before a user relies on a reader for data that has no other copy, compare some files with the original system.
- A volume that its system did not close correctly can show an old state. The note above the list then tells it.
- Conqueror finds a file system only at the start of a partition. It does not read the inner tables of BSD and Solaris ("slices"), so only the
  first file system of such a partition can open.
- A damaged part never gives wrong bytes without a sign, when the format has a checksum. YAFFS2 and the old file systems have none for the content of files.
- No clone, image or search for lost files leaves out data because of a reader of rule 2 (`Kind::list_only`). They copy each block.

## For the next reader

1. Write `disk/src/fs/<name>.rs` with `looks_like` and `open`, through `tree::Folders` and `tree::walk`.
2. Add the kind and one row in `MORE` in `disk/src/fs/mod.rs`. `identify` then knows it too. A weak signature goes near the end.
3. Give each entry its `extents`, or set `resident`. The comparison of two images reads the content of all other files (`image/diff.rs`).
4. Write a builder in `disk/tests/common/<name>.rs` and the tests in `disk/tests/fs_<name>.rs`, also with damaged volumes and correct checksums.
5. `disk/tests/fs_tools.rs` reads real images from the folder `CONQUEROR_FS_IMAGES`. Do not put these images into Git.
6. The source of the Linux kernel is GPL-2.0-only. Learn the format from it, and copy no code.
