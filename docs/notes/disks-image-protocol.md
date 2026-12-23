# Protocol of the images, version 1

`ConquerorDisk image` makes, checks, converts and opens image files and virtual disks (docs/plans/m24-disk-suite.md, group E). The line format,
`ready`, `read`, `read_stop`, `read_say`, the events and the error codes are those of `disks-read-protocol.md` and `disks-copy-protocol.md`.

`ConquerorAdmin.exe` starts `ConquerorDisk serve`, and `serve` mode also has `image_make`, `image_compare` and `image_info`. In `serve` mode the
source of `image_make` and `image_compare` must be a disk. One function (`image::ops::operation`) knows the operations of both modes.

It reads disks and files. It writes only to new files and folders that the request names. It has no code that writes to a disk: a restore is
in the program `ConquerorDiskWrite` (`disks-write-protocol.md`), which uses the readers of this one. The mode runs with the rights of Conqueror for
work on files. For a disk as the source it needs the rights of a read.

## Rules

1. A source is never open for writing.
2. A target is a new file. The program refuses a name that exists (`exists`). It writes to `<name>.part` (for each part file) and renames at the end, after
   the check. A stop or a failure removes the `.part` files that this job made.
3. The result says "written" and "checked" as two things. `check` true reads the target again past the cache of the system and compares all hashes.
4. An image that is damaged never gives wrong data without an error. Each block has a hash. A block that fails gives `damaged` with its place.
5. The sizes, offsets and lengths in a file come from outside. Each one is checked before its use: no overflow, no read past the end, no allocation
   larger than a limit, no loop. A damaged file gives `damaged`, never a crash.
6. A path in an image never leaves the target folder at an extract: no `..`, no absolute path, no drive, no reserved name (`CON`), no stream (`a:b`).
   A link is not followed and not made: it is in the list of the skipped items.
7. A password is never in an argument of a process, in a log or in an answer. It is in the request only, and the program clears its memory after use.
8. The program checks the free space of the target before the start (`no_space`), and FAT32 with a file above 4 GB (`too_large`, unless there are parts).

## The formats

| `format` | Read | Write | Files |
|---|---|---|---|
| `cqimg` | yes | yes | Conqueror's own image, below |
| `raw` | yes | yes | `.img`, `.dd`, `.raw`. Zero blocks become holes when the file system permits it |
| `vhd` | yes | yes | fixed and dynamic, at most 2,040 GB. Differencing files: `unsupported` |
| `vhdx` | yes | yes | fixed and dynamic, 512 and 4096 bytes. A log that is not empty is replayed in memory. Differencing files: `unsupported` |
| `vmdk` | yes | no | monolithic sparse, flat with a descriptor, stream-optimized |
| `qcow2` | yes | no | versions 2 and 3, zlib and zstd clusters. A backing file, encryption or an external data file: `unsupported` |
| `vdi` | yes | no | VirtualBox, version 1.1, dynamic and fixed. A snapshot or another disk that needs a parent: `unsupported` |
| `ewf` | yes | no | EWF version 1 (`.E01`, `.E02` …), with the checksum of each chunk. `.Ex01`, `.L01` and `.s01`: no |
| `partclone` | yes | no | One volume without a partition table: image versions 0001 and 0002, not packed, gzip or zstd, in one file or split (`.aa`, `.ab` …) |
| `clonezilla` | yes | no | A folder of Clonezilla as one disk with 512-byte sectors |
| `iso` | yes | `iso_make` | ISO 9660 with Joliet or Rock Ridge, and UDF 1.02 to 2.60 (`disk/src/image/udf.rs`). When a disc has both, UDF is read. UDF with a virtual or a sparable partition (CD-RW, packet writes): `unsupported` |

The program finds the format from the content and not from the name. A raw file is a raw image only when `format` says so or its name has a known ending.

### `cqimg`, versions 1 and 2

Version 2 is an incremental image ("Chains of images", below). A full image has version 1.
All numbers are little-endian. At most 2^24 blocks (16 TiB). The least size of a part is 64 KiB, and there are at most 10,000 parts.
The check of the key is `BLAKE3-keyed(key, "cqimg key check v1")`. The additional data of a block is the UUID and the number of the block; of the
index it is the header; of the meta it is the UUID. The nonce prefixes are `blk\0`, `idx\0` and `met\0`. The file is one stream. With `part_size` the stream is cut into files `name.cqimg`, `name.cqimg.002`, `name.cqimg.003`
and so on; each has only bytes of the stream.

| Part | Content |
|---|---|
| Header, 4096 bytes | `CQIMG\r\n\x1a`, version (u32), flags (u32: 1 encrypted, 2 incremental), block size (u32, 1 MiB), sector (u32), size of the source (u64), UUID of the image (16), UUID of the parent (16, zeros), UUID of the chain (16), time (i64, Unix ms), KDF salt (16), KDF memory, passes and lanes (u32 each), check of the key (32), then the values of a chain (below), CRC-32 of the header at its end |
| Blocks | one after another, each compressed with zstd, or as it is when that is smaller, then encrypted when the image has a password |
| Index | for each block of the source: kind (u8: 0 not used, 1 zeros, 2 data, 3 in the parent, 4 could not be read), flag (u8: 1 zstd), stored length (u32), offset (u64), hash (32, BLAKE3 of the plain block). The index is compressed, and encrypted as a block |
| Meta | JSON: computer, disk (model, serial number, size, style), partitions (number, start, length, type, file system, name, used bytes), the table areas, the program version. Compressed and encrypted as a block |
| Trailer, 512 bytes | `CQIMGEND`, offset and length of index and meta, BLAKE3 of the stored bytes of each, total length of the stream, number of parts, CRC-32 |

The values of a chain in the header. An image from before they were there has zeros:

| Offset | Value |
|---|---|
| 148 | Digest of the parent (32): BLAKE3 of the header of the parent, the hash of its index and the hash of its facts |
| 180 | Length of the file name of the parent (u16), then the name (UTF-8, at most 1024 bytes) |
| 1206 | Number of the images that this one stands for (u16, at most 32), then UUID (16) and digest (32) of each |
| 2744 | Source (16): the first bytes of BLAKE3 of model, serial number and size of the disk. Zeros: no serial number |

- An index entry of kind 3 has the hash of the plain block, and zeros as its place.
- "Not used" blocks come from the bitmap of the file system. A read gives zeros. The reader can tell them from real zeros.
- Encryption: AES-256-GCM. The key comes from Argon2id (64 MiB, 3 passes, 1 lane, values in the header, upper limits at the read: 1 GiB, 20, 8). The nonce is
  a prefix of 4 bytes for the kind and the number of the block (u64). The additional data is the UUID of the image and the number. The header is
  additional data of the index. Each image has its own salt, so a key never makes two images. A wrong password gives `password`.
- An image without its trailer is not complete: `damaged`, with a text that says so.

## Images of other programs

The path of `vdi`, `ewf` and `partclone` is a file; for a set of files it can be any of them. The path of `clonezilla` is the folder. It can also be one of the files `clonezilla-img`, `parts` or
`disk` in it, or `<disk>-pt.sf`. A folder with more than one disk gives the error `choose`, and the text has the names of the `-pt.sf` files.

- **Operations.** `image_info`, `image_list`, `image_extract`, `image_verify`, `image_compare`, `image_diff` and `image_make` (conversion) work. ConquerorDiskWrite refuses these four formats with `unsupported`: convert
  the image first.
- **`meta`.** `ewf`: `md5`, `sha1` (hex or null). `partclone`: `fs`, `used` (bytes), `checks` (false: the image has no checksums that Conqueror can compare). `clonezilla`: `name`, `partitions` (`name`, `start`, `length`, `fs`) and
  `without` (`name`, `start`, `text`): partitions whose content is not in the folder, or is in a form that Conqueror does not read (LVM, ntfsclone, partimage, bzip2, xz, lz4 and others).
- **A partition in `without`** gives an error when something reads it, and not zeros. So a conversion of the disk stops, `image_verify` tells "damaged", and the other partitions still open. Show the list to the user.
- **`image_verify`** of an `ewf` with an MD5 also compares the MD5 of the disk. `done` has `md5` (true, false), and a wrong one is a row with `block` and `offset` null. Without a stored MD5, `done` has no `md5`.
- **Old images of partclone** (0001) have a weak checksum: it covers only the first byte of each block. gzip and zstd have their own checksum, and Conqueror compares it when a read comes to the end of the file.
- **Speed.** A gzip or zstd file has no index. The first read of a place reads the file up to there. zstd starts again from the start of the file for a read back, so the file list of a large zstd image can take
  minutes, and a stop waits for the end of the current read. A conversion reads in one pass.
- **Logical partitions.** Clonezilla keeps their places only as text. Conqueror makes the chain of their tables new, so these sectors are not a copy.

## Chains of images

An incremental image has only the blocks that are different from its parent, and it needs the parent for the others. A parent can also be incremental. A chain has at most 200 images.

- **Where.** All images of a chain are in one folder, and their names end with `.cqimg`. The reader looks for the parent under its old name, then in each `.cqimg` file of
  the folder. The UUID and the digest must fit, so a rename does no harm. A link is not followed.
- **What a digest proves.** The digest covers the index, and the index has the hash of each block. So a child knows the exact content of its parent and, through the
  digests, of the whole chain. A reader also compares the hash of each block that it takes from a parent.
- **Errors.** `parent_gone`: a parent is not in the folder. `parent_changed`: the image with this UUID has other content. `damaged`: a file of the chain is damaged. Each text has the
  name of the file. All operations with `image` (also a restore) give these errors, before they do something.
- **Password.** All images of a chain have the same password, or none. Each has its own salt and key.
- **Joined images.** `image_join` makes a new image. It has the time of its last image and "stands for" that one, so a later image finds its blocks after the old files are gone.
- **A read.** `image_info`, `image_list`, `image_extract`, `image_verify`, `image_compare`, `image_make` (conversion) and a restore of ConquerorDiskWrite take the path of any image of a chain and give
  the disk of that time. `image_verify` reads each block of that time, also from the parents.

`image_make` with `base` (the path of an earlier image in the folder of the target) makes an incremental image. `base_kind` "last" (default): the parent is `base`. "full": the
parent is the full image at the end of the chain of `base` (a differential image). The program reads all used blocks of the source and compares their hashes with the index of the parent.
It does not use the change journal of NTFS. The password of `target` is also the password of `base`.

When an increment is not possible, the job sends one `row` {`reason`} and the error `base` with a sentence. Nothing is written, and the caller decides about a full image. The reasons: `size`,
`sector`, `identity` (another model, serial number or disk ID), `layout` (other partitions), `format`, `folder`, `password` (the earlier image has none), `length` (200 images).

`done` of `image_make` has three more members: `uuid` (of a `cqimg`, else null), `parent` (file name or null) and `unchanged` (the bytes of the source that the parent has). `checked` is about the new file only.

## Operations

`image` is an object: {`path`, `format` (optional), `password` (optional)}. `source` is {`path`...} as an image, or {`disk`} with the disk object of a read and
optionally `parts`: a list of partition numbers. All paths are absolute.

A `source` that is a disk has two more members, for `image_make` and `image_compare`:

- `volumes`: a list of {`number`, `path`}. The content of partition `number` comes from `path`, opened for reading only, and not from the disk. On
  Windows the path is a shadow copy (`\\?\GLOBALROOT\Device\HarddiskVolumeShadowCopy7`), on Linux a device (`/dev/...`). A test with a file as
  the disk can name a file. The volume can be a little shorter than the partition: the rest comes from the disk.
- `numbers`: a list of {`number`, `start`} with the partition numbers of the caller. Then `parts`, `volumes` and `live` use these numbers. Windows
  counts the partitions of an MBR without the empty entries and the extended partition. A number of `parts` or `volumes` without a partition at its
  start gives `identity`, and nothing starts. Without `numbers`, all numbers are those of the table.
- `lock` (default true): each other partition of the source with a mounted file system gets a lock for the time of the read: `FSCTL_LOCK_VOLUME`
  on Windows (never a dismount), an open with `O_EXCL` on Linux (which fails for each mounted one). If a lock fails, the error is `locked` with the
  drive in the text, and nothing starts. The volume of the target can't get a lock. With false, the job goes on, and `done` has `live`: the
  numbers of the mounted partitions that have no lock.

| `op` | `args` | `row` | `done` |
|---|---|---|---|
| `image_info` | `image` | partitions: `number`, `start`, `length`, `fs`, `label`, `used`, `type` | `format`, `kind` ("fixed", "dynamic", ...), `size`, `file_size`, `parts`, `block`, `sector`, `encrypted`, `time`, `meta` or null, `uuid`, `parent`, `style`, `chain` (null, or a list of {`file`, `uuid`, `time`, `size`}: this image first, the full one last), `protected`, `source` (null: not known) |
| `image_make` | `source`, `target` {`path`, `format`, `kind` ("dynamic", "fixed"), `password`, `level` (zstd 1 to 19, 0 none; default 3), `part_size`}, `mode` ("used" (default), "all"), `check` (default true), `skip_bad` (true: put kind 4 for a block that cannot be read, false: `read`) | `bad`: {`offset`, `length`} | `written`, `size`, `file_size`, `parts`, `checked`, `bad` (the number of rows), `seconds`, `hash` (BLAKE3 of all block hashes), `live`, `uuid`, `parent`, `unchanged` |
| `image_verify` | `image` | `block`, `offset`, `text`, `file` (the earlier image that has the block, or null) for each fault (at most 1000) | `result` ("ok", "damaged"), `blocks`, `bad`, `uuid` (of a `cqimg`, or null) |
| `image_compare` | `image`, `source` | `offset`, `length` of each different range (at most 1000) | `same`, `different` (bytes), `live`. The ranges that the image left out as not used do not count |
| `image_list` | `image`, `part`, `folder` ("" is the root), `from`, `count` (at most 1000) | `name`, `kind` ("file", "folder", "link", "other"), `size`, `time` (Unix ms), `attributes`, `file` (its number in the file system) | `total`, `fs` |
| `image_extract` | `image`, `part`, `items` (paths in the file system), `folder` (an existing folder), `conflict` ("skip", "keep_both") | `path`, `code`, `text` for each failure or skip | `files`, `folders`, `bytes`, `failed`, `skipped` |
| `image_join` | `image` (the last image), `from` (optional path: the first image that goes in), `target` {`path`, `part_size`} | | `written`, `checked` (always true), `uuid`, `size`, `file_size`, `parts`, `parent` (null: the result is a full image), `joined` (the UUIDs, the last one first), `seconds` |
| `image_prune_plan` | `folder`, `keep` {`last`, `days`, `weeks`, `months`, `max_bytes`}, `verified` (UUIDs), `one_source`, `joins`, `utc_offset` | see below | `plan`, `images`, `remove`, `joins`, `before`, `after` (bytes; `after` is an estimate), `fits` |
| `image_prune` | the same, `plan`, `password` | see below | `removed`, `joined`, `freed` (bytes), `left` (files) |
| `image_diff` | `old`, `new` (two images), `part`, `most` (default 100,000 rows) | see below | `new`, `gone`, `changed`, `renamed`, `unknown`, `rows`, `partitions` |
| `image_protect` | `path`, `on` (true, false; without it, only the state) | | `protected`, `files` (that changed) |
| `vdisk_new` | `path`, `format`, `kind`, `size` | | `file_size` |
| `vdisk_resize` | `image`, `size` | | `size`. Only larger, in place, for VHD and VHDX: first the new structures, then one write of the header. A smaller size gives `unsupported` |
| `vdisk_compact` | `image`, `target` (a new path), `check` | | `before`, `after`. It leaves out zeros and blocks that no file system uses |
| `iso_make` | `folder`, `path`, `label` | `path`, `text` for each file that it changed or left out | `files`, `bytes`, `file_size` |
| `iso_read` | `drive` (a CD or DVD drive), `path`, `check` | `bad` | as `image_make` |

- `bad` with `skip_bad`: a `cqimg` image gets kind 4 for the whole block of 1 MiB, and the row is that block. The other formats get the sectors that
  can be read, zeros for the others, and the rows are those sectors. `iso_read` always goes on after a bad place.
- The check of the free space needs the used bytes; a compressed `cqimg` image needs a third of them at the start. A full disk later gives `no_space`.
- The size of a `vhd` or `vhdx` target is rounded up to whole sectors.
- A file system that was not closed correctly (NTFS dirty bit, exFAT dirty bit, ext with a journal to replay) counts as fully used with `mode` "used". An NTFS volume with
  changes in its log counts so too, when it has no snapshot and no lock.
- A disc, and a disk without a partition table, has one partition with the number 0.
- `iso_read`: `drive` is "E:" or "/dev/sr0". A process without rights also takes a file (for tests).
- `vdisk_resize` is the one operation that writes to an existing file. It locks the file against other programs, and writes nothing before all checks pass.
- `image_make` with an image as the source is the conversion (114, 115). A `cqimg` source with "not used" blocks gives zeros in the other formats.
- `progress`: `phase` ("write", "check"; the read and the write are one phase), `done`, `total`, `rate`, `left_ms`. `read_say` with `pause` and `resume` works for `image_make`.
- More codes: `base`, `parent_gone`, `parent_changed`, `choose`, `locked`, `read`, `changed`, `exists`, `no_space`, `too_large`, `password` (needed or wrong), `damaged`, `in_use`.
- `sector` and `size` of a target follow the source. VHD gives `unsupported` for a source with sectors of 4096 bytes.

### `image_join`

Without `from`, the result is a full image that needs no other file, and it can be in any folder. With `from`, the images from `from` to `image` become one image, and its parent is the image before
`from`. Then it must stay in the folder. The program does not read a disk. It checks each block with its hash, copies it without a new compression, reads the new file again and opens the new
chain. It never changes an old file. The caller can remove the joined images after `done`.

### `image_prune_plan` and `image_prune`

The plan changes nothing. It looks at the `.cqimg` files of `folder` without a password. A rule with 0 is off. Without a rule, each point in time stays, so the plan is also a list of the images of a folder.
Only an image that a joined image in the folder stands for goes (`remove`), also without a rule: the same point in time is there two times.

- `last`: the newest N images. `days`, `weeks`, `months`: the newest image of each of the last N days, weeks (from Monday) and months that have an image. An image stays when one rule keeps it.
  `utc_offset`: minutes from UTC to the time of the user, for the start of a day.
- `max_bytes`: the oldest images go until the rest fits. When even the images that must stay are larger, this rule does nothing, and `fits` is false.
- The rules apply to the images of each source. A disk without a serial number has no source: then each chain is one source. `one_source` true: the request is from one job, and all images without a source are
  from one source. When the folder has images of more than one source, the images of a source without a good image all stay (`other`): another PC can save to the same folder.
- **Rule 14.** For each source, the newest image and the newest good one always stay. An image is good when its UUID is in `verified`, or when it stands for such an image. The caller keeps this list
  from `done` of `image_make` with `checked` true and of `image_verify` with `result` "ok". Without a good one, the newest image counts.
  The first UUID in `verified` is the one of the last check. This image always stays, also when the clock of the PC was wrong and its time is old.
- An image with a time more than one day after now stays (`future`), and it is not the newest one. An image is never older than the image before it.
- A protected image always stays (`protected`). It can go into a join, and the new file is protected.
- A joined image takes the place of the old one only when it is complete.
- A file `<name>.cqimg.part` that is not older than two days counts as an image that a job makes now: the image that it names stays, with all before it.
- An image that a kept image needs goes into a join, or it stays with `why` "needed": when two or more kept images need it, and with `joins` false.
- An image with a missing parent, a damaged file, a copy of an image, and all that such a file needs always stay.

A row of the plan: `file`, `uuid`, `time`, `size`, `parts`, `encrypted`, `verified`, `parent` (UUID or null), `source`, `action`, `why`, `with`. The actions:

| `action` | Meaning |
|---|---|
| `keep` | It stays. `why`: "newest", "good", "last", "day", "week", "month", "no_rule", "protected", "future", "other", "needed" |
| `join` | The point in time stays. A new file takes its place, and it has the blocks of the images in `with` (UUIDs, the oldest first) |
| `remove` | It goes |
| `broken` | An image that it needs is missing. It stays |
| `ignored` | Not a complete image. The row has only `file`, `action` and `text` |

`image_prune` gets the same arguments and `plan`. It makes the plan again. Another value gives `changed`, and nothing happens. An encrypted chain with a join needs `password`. The order:

1. It opens each chain that it will join.
2. It removes the images that no file of the folder needs, the newest first.
3. For each join: it makes and checks the new image under the name `<name>.joined.cqimg`, removes the old files, and gives the new image the old name.

Before each removal it reads the folder again. A file goes only when the plan names it, its size, time, UUID and digest are the same, each other image still finds its parent, and each kept point in time is
there. The files do not go to the Recycle Bin. A stop or a full disk leaves all kept images complete, and the next run goes on. A row: `file`, `action` ("removed", "joined" with the new `uuid`,
"left" with `code` and `text`), `size`. A joined image has a new UUID: add it to the list of the good images. Do not start `image_make` with `base` and `image_prune` in one folder at the same time.

### `image_diff`

It compares each partition of `new` with the partition of `old` at the same start. NTFS files are the same when their reference is the same. In the other file systems, the path decides.

A row: `part` (number in `new`), `change` ("new", "gone", "changed", "renamed"), `path`, `old_path` (null: the same path), `kind`, `what`, `size`, `time`, `old_size`, `old_time` (Unix ms or null).
`what` is a list: "size", "time", "data" (other bytes with the same size and time), "unknown" (the content can't be read, for example of an encrypted file that moved). "renamed" (NTFS only) is a new name or a new
folder, and `what` tells if the content is also different. A folder has a row only when it is new, gone or renamed. Named streams have no row. A file with more than one name has a row for each name.
`partitions`: {`number`, `start`, `state`, `fs`}, with `state` "compared", "new", "gone", "formatted" (another file system) or "unreadable".

### `image_protect`

It protects all files of one image, not its chain. Windows: the attribute "read-only", and an entry in the access list that denies a write, a delete and a change of the attributes to the group
"Users". `on` false removes exactly this entry. FAT32 and exFAT have only the attribute. Linux: it removes the write permission. `image_prune` never removes a protected
image. When it joins one, it removes the protection of the old file, and the new file gets it.

It stops a delete in Explorer, a program that overwrites its files, and most malware that encrypts files. It does **not** stop:

- a program that changes the access list first: the owner of a file can always do that, as Conqueror does,
- an administrator, the system account, another operating system, and a format or an erase of the drive,
- a rename of the file or of its folder on Windows, when the user has all rights on the folder (a rename in the folder does no harm to a chain),
- a delete on Linux: that is a right of the folder.

Only a drive that is not connected protects against these.

### A restore of only the changed blocks

ConquerorDiskWrite takes any image of a chain as the source of `restore`. With `options.delta` true, it compares each block with the target and writes only the different ones. It reads the full target.

## Attach a virtual disk

`src/plat/win/vdisk.c` and `src/plat/linux/vdisk.c` attach and detach. An ISO file on Windows and an image on Linux need no more rights, so Conqueror calls them on a
worker. A VHD or VHDX on Windows needs an administrator: the read `vdisk_attach` of the session with rights has `path` and `attach` (true or false). `done` has `mount`
(the drive, "" when there is none). The errors are `format`, `denied`, `in_use`, `attached`, `not_attached` and `io`. The path must be a full path of a usual file.
A detach locks each volume first. A program with an open file gives `in_use`, and nothing changes. The virtual disk stays attached until a detach or a restart.
