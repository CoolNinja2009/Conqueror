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
| `iso` | yes | `iso_make` | ISO 9660 with Joliet or Rock Ridge, and UDF 1.02 to 2.60 (`disk/src/image/udf.rs`). When a disc has both, UDF is read. UDF with a virtual or a sparable partition (CD-RW, packet writes): `unsupported` |

The program finds the format from the content and not from the name. A raw file is a raw image only when `format` says so or its name has a known ending.

### `cqimg`, version 1

All numbers are little-endian. At most 2^24 blocks (16 TiB). The least size of a part is 64 KiB, and there are at most 10,000 parts.
The check of the key is `BLAKE3-keyed(key, "cqimg key check v1")`. The additional data of a block is the UUID and the number of the block; of the
index it is the header; of the meta it is the UUID. The nonce prefixes are `blk\0`, `idx\0` and `met\0`. The file is one stream. With `part_size` the stream is cut into files `name.cqimg`, `name.cqimg.002`, `name.cqimg.003`
and so on; each has only bytes of the stream.

| Part | Content |
|---|---|
| Header, 4096 bytes | `CQIMG\r\n\x1a`, version (u32), flags (u32: 1 encrypted, 2 incremental), block size (u32, 1 MiB), sector (u32), size of the source (u64), UUID of the image (16), UUID of the parent (16, zeros), UUID of the chain (16), time (i64, Unix ms), KDF salt (16), KDF memory, passes and lanes (u32 each), check of the key (32), CRC-32 of the header at its end |
| Blocks | one after another, each compressed with zstd, or as it is when that is smaller, then encrypted when the image has a password |
| Index | for each block of the source: kind (u8: 0 not used, 1 zeros, 2 data, 3 in the parent, 4 could not be read), flag (u8: 1 zstd), stored length (u32), offset (u64), hash (32, BLAKE3 of the plain block). The index is compressed, and encrypted as a block |
| Meta | JSON: computer, disk (model, serial number, size, style), partitions (number, start, length, type, file system, name, used bytes), the table areas, the program version. Compressed and encrypted as a block |
| Trailer, 512 bytes | `CQIMGEND`, offset and length of index and meta, BLAKE3 of the stored bytes of each, total length of the stream, number of parts, CRC-32 |

- "Not used" blocks come from the bitmap of the file system. A read gives zeros. The reader can tell them from real zeros.
- Encryption: AES-256-GCM. The key comes from Argon2id (64 MiB, 3 passes, 1 lane, values in the header, upper limits at the read: 1 GiB, 20, 8). The nonce is
  a prefix of 4 bytes for the kind and the number of the block (u64). The additional data is the UUID of the image and the number. The header is
  additional data of the index. Each image has its own salt, so a key never makes two images. A wrong password gives `password`.
- An image without its trailer is not complete: `damaged`, with a text that says so.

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
| `image_info` | `image` | partitions: `number`, `start`, `length`, `fs`, `label`, `used`, `type` | `format`, `kind` ("fixed", "dynamic", ...), `size`, `file_size`, `parts`, `block`, `sector`, `encrypted`, `time`, `meta` or null, `uuid`, `parent`, `style` |
| `image_make` | `source`, `target` {`path`, `format`, `kind` ("dynamic", "fixed"), `password`, `level` (zstd 1 to 19, 0 none; default 3), `part_size`}, `mode` ("used" (default), "all"), `check` (default true), `skip_bad` (true: put kind 4 for a block that cannot be read, false: `read`) | `bad`: {`offset`, `length`} | `written`, `size`, `file_size`, `parts`, `checked`, `bad` (the number of rows), `seconds`, `hash` (BLAKE3 of all block hashes), `live` |
| `image_verify` | `image` | `block`, `offset`, `text` for each fault (at most 1000) | `result` ("ok", "damaged"), `blocks`, `bad` |
| `image_compare` | `image`, `source` | `offset`, `length` of each different range (at most 1000) | `same`, `different` (bytes), `live`. The ranges that the image left out as not used do not count |
| `image_list` | `image`, `part`, `folder` ("" is the root), `from`, `count` (at most 1000) | `name`, `kind` ("file", "folder", "link", "other"), `size`, `time` (Unix ms), `attributes`, `file` (its number in the file system) | `total`, `fs` |
| `image_extract` | `image`, `part`, `items` (paths in the file system), `folder` (an existing folder), `conflict` ("skip", "keep_both") | `path`, `code`, `text` for each failure or skip | `files`, `folders`, `bytes`, `failed`, `skipped` |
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
- More codes: `locked`, `read`, `changed`, `exists`, `no_space`, `too_large`, `password` (needed or wrong), `damaged`, `in_use`.
- `sector` and `size` of a target follow the source. VHD gives `unsupported` for a source with sectors of 4096 bytes.

## Attach a virtual disk

`src/plat/win/vdisk.c` and `src/plat/linux/vdisk.c` attach and detach. An ISO file on Windows and an image on Linux need no more rights, so Conqueror calls them on a
worker. A VHD or VHDX on Windows needs an administrator: the read `vdisk_attach` of the session with rights has `path` and `attach` (true or false). `done` has `mount`
(the drive, "" when there is none). The errors are `format`, `denied`, `in_use`, `attached`, `not_attached` and `io`. The path must be a full path of a usual file.
A detach locks each volume first. A program with an open file gives `in_use`, and nothing changes. The virtual disk stays attached until a detach or a restart.
