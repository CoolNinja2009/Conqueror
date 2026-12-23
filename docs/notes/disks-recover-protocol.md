# Found partitions and lost files

`ConquerorDisk serve` finds partitions that are not in the table, and files that the file system does not show any more. The code is
`disk/src/recover/`. It opens the source for reading only. The lines, the session and the errors are those of `disks-read-protocol.md`.
The repairs of a table or a file system are in `disks-write-protocol.md`.

## The source

- `disk`: the disk object of the reads. These operations need rights for a real disk.
- `image` in `args`: an image object of `disks-image-protocol.md` (`path`, `format`, `password`). Then the request needs no `disk` and no rights.
- `part` in `args`: `{start, length}` in bytes. Without `part`, the source is the full disk. `find_partitions` has no `part`.
- One line has at most 65,536 bytes. A row has at most 200 files and 40,000 bytes.

## Operations

All members are in `args`.

| `op` | `args` | Rows | `done` |
|---|---|---|---|
| `find_partitions` | `deep` (true or false) | `n` (from 1), `start`, `length`, `fs`, `label`, `score` (0 to 100), `why` (a list of sentences), `overlaps` (the numbers of partitions of the table) | `count` |
| `find_files` | `part`, `how` ("deleted", "all" or "types"), `types` (only for "types"), `filter` (optional) | `files`: a list of files, see below | `count`, `trim` |
| `peek` | `part`, `id`, `offset` (default 0) | | `size`, `data` (base64 of at most 40,960 bytes), `bad_bytes` |
| `recover_files` | `part`, `items` (a list of ids) or `all_of` (a filter), `how` and `types` (only with `all_of`), `to`, `keep_folders`, `hashes` | Only for a file with a problem: `file` (its id), `path`, `ok`, `bad_bytes`, `code`, `text` | `files`, `bytes`, `bad` |

- The number of a found partition is `n`, because `id` of each event is the number of the request.
- `find_files` and `recover_files` send `progress` events. The ones of `recover_files` also have `files` (the number of files that are done) and
  `file` (the name of the file in work).
- `read_stop` ends a search. The rows before it stay correct.

### A file

| Member | Value |
|---|---|
| `id` | A text. It is enough for `peek` and `recover_files` in the same session or a later one, with the same source and the same `part` |
| `path`, `name` | The folder with "/" between its parts, or "". The name |
| `size`, `modified` | Bytes. Milliseconds since 1970 in UTC, or null |
| `state` | "complete", "partly", "gone" or "unknown" |
| `why` | One sentence about the state. It is not there for a complete file |
| `lost` | True when the parent folder is not known. Files by type are always `lost` |

- "complete": no file uses the clusters now. "partly": other files use some of them. "gone": other files use all of them, or the disk has
  only zeros there. "unknown": the file system does not keep enough facts, or two deleted files had the same space.
- `trim` is true when most of the samples of deleted files have only zeros. A solid state disk clears the space of deleted files.
- Links, folders and named streams of NTFS are not in the list.

### `how`

- "deleted": NTFS from the MFT (also the records of an MFT before a quick format, when the new one does not cover them), FAT12, FAT16,
  FAT32 and exFAT from the deleted entries of the folders, ext4 from old copies of the inodes in the journal, and ext2 from the inodes.
- "all": the files that are there. This is for a found partition.
- "types": files by the marks of their format, in the free space only when there is a file system. `types` is a list of endings, for example
  `["jpg", "pdf"]`. An empty list or no list means all. The types: `jpg`, `png`, `gif`, `webp`, `mp4` (also `mov`, `m4a`, `3gp`, `heic`, `avif`, `cr3`), `pdf`,
  `zip` (also Office, OpenDocument and EPUB), `ole` (`doc`, `xls`, `ppt`), `mp3`, `flac`, `ogg` (also `opus`), `wav`, `avi`, `mkv` (also `webm`), `sqlite`, `7z` and
  `rar`. The structure of the format gives the length. The search takes only files in one piece.

A file system with a damaged start opens from its own copies in memory: the boot sector, the start of the MFT, the first FAT, the superblock and the
group descriptors. Nothing goes to the source.

### A filter

An object with any of these members. A file must agree with all of them.

- `name`: a part of the name, or a pattern with `*` and `?`. Small and capital letters are the same.
- `kinds`: a list of "pictures", "videos", "sounds", "documents", "archives", "other".
- `states`: a list of states.
- `min`, `max`: the size in bytes. `after`, `before`: the time in milliseconds since 1970.

### `recover_files`

1. `to` is a full path of a folder that is there. A folder on the source disk gives the error `same_disk`.
2. A name from a damaged file system is not trusted. Each part of a path becomes a plain name: no "..", no "/" or "\", no device names, no control
   characters, at most 200 bytes. The result is always in `to`.
3. With `keep_folders`, the files go into their folders. A lost file goes into the folder "Lost".
4. A file with the same name stays. The new file gets a number: "name (2).txt".
5. A long list can come in more than one request. A second request with an id that is already done writes no second file.
6. A file first has the name `.cq-recover-<process>-<n>.part`. It gets its name when all bytes are saved. Its time is `modified`.
7. A sector that the disk cannot read becomes zeros. `bad_bytes` counts these bytes, and the bytes in clusters that another file uses now.
   Such a file has a row with `ok` true. A file that is not saved has a row with `ok` false, `code` and `text`.
8. `hashes` true writes "Recovered files.sha256" with the SHA-256 of each file into `to`.

`bad` in `done` counts the files with a row.

## Checks for a real use

The tests work on images. No test used a real SSD with TRIM, a real camera card or a disk that Windows formatted two times.
