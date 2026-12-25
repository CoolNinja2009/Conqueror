# Protocol of the disk reader, version 1

`ConquerorDisk` (`disk/`, Rust) reads disks for the Disks view: facts, tables, sectors, maps, scans, speed and health
(docs/plans/m24-disk-suite.md, stage 1). It never writes to a disk. This note continues `disks-protocol.md`: the same line format, the same
`disk` and `part` objects, the same error codes.

## Who starts it

| Case | Start |
|---|---|
| Windows, with administrator rights | `ConquerorAdmin.exe disks <pipe>` starts one `ConquerorDisk.exe serve` for its session, after a comparison of the SHA-256. It sends each `read` and `read_stop` line to it, and each answer back |
| Linux, with the password | `pkexec ConquerorDisk serve` |
| Without rights | Conqueror starts `ConquerorDisk serve` itself. Only the operations with "no" in the table below work there |
| Tests | `ConquerorDisk serve --images`: a `disk` can be `{"image":"<path>","sector":512}`. A process with administrator rights refuses `--images` |

`ConquerorDisk serve` reads requests from the standard input and writes events to the standard output. Its first line is
`{"event":"ready","v":1,"engine":"ConquerorDisk 0.1.0"}`. The end of the input stops all work
and ends the program.

## Requests

`{"v":1,"id":7,"req":"read","op":"smart","disk":{...},"part":{...},"args":{...}}`

- `read_stop` with the `id` of a running read stops it. The answer is the last event of that read.
- Each read runs in its own thread. At most 8 run at the same time. The next one gets `busy`.
- The program opens the disk for reading and compares its size, serial number and model with the request. A difference gives `identity`.
- `part` has `number`, `start` and `length`. All offsets in answers are bytes from the start of the disk.
- An unknown `op` or member of `args` gives `protocol`.

## Answers

| Event | Members |
|---|---|
| `row` | One result. The members depend on `op`. Many can come |
| `progress` | `phase`, `done`, `total`, `rate` (bytes for each second, or 0) |
| `done` | The result. The members depend on `op` |
| `stopped` | The read ended early after a `read_stop` |
| `error` | `code`, `message` |

The last event is `done`, `stopped` or `error`. A line is at most 60,000 bytes: a long result comes in more rows. A value that is not known
is `null`, and it is never 0 in its place.

## Operations

| `op` | Rights | `args` | `row` | `done` |
|---|---|---|---|---|
| `facts` | no, more with rights | | | `firmware`, `rpm` (0: no moving parts), `link`: {`now`, `max`, `slow`}, `trim`, `native_size` (with the hidden area), `dco_size`, `hpa`, `bridge` |
| `identify` | yes | | `part`, `start`, `kind`, `text` (what the first sectors of each partition are: `luks`, `bitlocker`, `lvm`, `mdraid`, `zfs`, `random` ..., and the names of the file systems in `MORE` of `disk/src/fs/mod.rs`) | `count` |
| `table` | yes | | `area` ("mbr", "gpt", "gpt_copy"), `name`, `value`, `offset`, `length`; or `area` "entry" with `n`, `type`, `type_name`, `guid`, `first`, `last`, `flags`, `name` | `style`, `main` ("ok", "bad", "none"), `copy` (the same), `differences` (a list of texts), and with `args` {`save`: true} `saved`: a text with the saved table of `disks-write-protocol.md` |
| `boot` | yes | (needs `part`) | `area` ("boot"), `name`, `value`, `offset`, `length` | `fs`, `main`, `copy` ("same", "different", "bad", "none") |
| `sectors` | yes | `offset`, `length` (whole sectors, at most 16 KiB) | | `offset`, `hex` |
| `map` | yes | `cells` (at most 8192), needs `part` | `at` (first cell), `used`, `system`, `broken` (lists, 0 to 100 percent for each cell; `broken`: in files with more than one piece) | `fs`, `cluster`, `clusters`, `used`, `files`, `fragmented`, `pieces`, `largest_free`, `worst` (a list of `path`, `pieces`) |
| `who` | yes | `ranges`: a list of `offset`, `length` (at most 256) | `offset`, `length`, `what` ("file", "system", "free", "table", "unallocated"), `path`, `size` | `count` |
| `file` | no | `path` | `at` (in the file), `offset`, `length` | `size`, `pieces` |
| `scan` | yes | `mode` ("read", "verify", "butterfly"), `offset`, `length`, `block` | `at`, `block`, `ms` (a list, -1: this block has an error) or `bad`: {`offset`, `length`} | `read`, `seconds`, `counts` (under 5, 20, 50, 150, 500 ms, more), `bad`, `bad_bytes` |
| `speed` | yes | `kind` ("sequential", "random", "curve", "response"), `seconds`, `block`, `depth`, `points` | `curve`: `offset`, `rate` | `rate`, `iops`, `us_avg`, `us_50`, `us_95`, `us_99`, `us_max`, `slowest` (a list of `offset`, `us`) |
| `speed_file` | no | `folder`, `size`, `seconds` | `kind` ("read", "write", "random_read", "random_write"), `rate`, `iops`, `us_avg` | `file_removed`, `written` (bytes, for the wear of an SSD) |
| `smart` | yes | | `n`, `name`, `value`, `worst`, `limit`, `raw`, `raw_text`, `state` ("ok", "watch", "bad") | the members of `DiskHealth`, `starts`, `bytes_read`, `cable_errors`, `spare_percent`, `life_left_percent`, `kind` ("ata", "nvme", "scsi"), `selftest`: {`running`, `percent_done`, `minutes_short`, `minutes_long`} |
| `selftest` | yes | `action` ("start", "stop", "status"), `kind` ("short", "long") | `kind`, `result`, `ok`, `hours`, `offset` | `running`, `percent_done`, `minutes` |
| `check` | yes | (needs `part`) | `text` | `result` ("ok", "errors", "unknown"), `exit_code` |
| `events` | no | `days` | `time` (Unix seconds), `level` ("error", "warning", "info"), `source`, `code`, `text` | `count` |
| `fs_list` | yes | `folder` ("" is the root), `from`, `count` (at most 1000); needs `part` | `name`, `kind` ("file", "folder", "link", "other"), `size`, `time` (Unix ms), `attributes`, `file` (its number in the file system) | `total`, `fs`, and sometimes `note` |
| `fs_read` | yes | `path` (a file, in the file system), `offset`, `length` (at most 16 MiB, 0: only the facts); needs `part` | `offset`, `data` (base64 of at most 43,008 bytes) | `kind`, `size`, `time`, `attributes` |
| `fs_extract` | yes | `items` (paths in the file system), `folder` (an existing folder on another disk), `conflict` ("skip", "keep_both"); needs `part` | `path`, `code`, `text` for each failure or skip | `files`, `folders`, `bytes`, `failed`, `skipped` |
| `users` | yes | | `name`, `files`, `watchers`, `mount` | `count`. On Windows, `ConquerorAdmin` answers this one itself |
| `shadow` | no | `volumes`: drive letters, for example `["C:"]` | `volume`, `path` (the device of the shadow copy) | None. The read stays in work until `read_stop`, then `ConquerorAdmin` removes its shadow copies and answers `stopped`. Windows only, and `ConquerorAdmin` answers it itself |
| `care` | yes | `do`: "trim", "state" (`offline`, `read_only`), "sleep", "power" (`apm`, `aam`: 0 is off, 1 to 254; without them it only reads), "folder" (`folder`, `on`), "defrag", "cache" (`on`; without it it only reads), "hibernate" (`on`), "keeps", "bitlocker" (`step`: "read", "key", "unlock", "lock", "prepare", "cancel", "encrypt", "decrypt", "pause", "resume"; `secret` with "unlock" and "encrypt"; `id` and `full` with "encrypt"), "devdrive" (`label`: 1 to 32 letters, digits, spaces, "-" and "_"). "trim", "folder", "defrag", "bitlocker" and "devdrive" need `part` | | `apm`, `aam` after "power" (-1: the disk has no such level), `on` after "cache", `used` and `most` after "keeps" (bytes of the restore points; `most` -1: no limit). "defrag" sends `progress` with `done` of 100. `ConquerorAdmin` does this one itself (`disks_care.c`). While a job of any window works, all but the reads (levels, cache, "keeps") give `busy`, and no job starts while the care works. A dynamic disk or a disk of a pool cannot become offline, read-only or a Dev Drive (`unsupported`). "folder" is only for a partition with files of the user. Only "devdrive" erases: it formats the partition with `format.com /DevDrv`, and the helper refuses the disk of Windows, a failing, read-only, offline or removable disk, a USB disk, a locked partition and less than 50 GB. "defrag" is only for a hard disk: not for a disk without seek time, of an unknown kind, removable or failing. The programs of Windows start with their full path. No stop ends a format. The code `folder`: not an empty folder on a local NTFS drive |
| `media_info` | no | `file`: a full path. The request has no `disk` | | What an image file is (section "Start media") |
| `start_entries` | yes | | `number`, `name`, `active`, `order` (place in `BootOrder`, or null), `next`, `current`, `partition` (GUID, or null), `file` (or null), `readable` | `uefi` (false: the PC started in BIOS mode, and there are no rows), `timeout` (seconds, or null) |
| `media_check` | yes | | | `uefi`, `bios`, `secure`, `reasons` (a list of texts): if a PC can start from this disk |

- `find_partitions`, `find_files`, `peek` and `recover_files` are in `disks-recover-protocol.md`.
- "bitlocker" of `care` answers `state` ("off", "on", "encrypting", "decrypting", "locked", "unknown"), `percent`, `stands` (the work has a pause), `protects`, `restart` (the test of the TPM waits for a restart),
  `drive` ("windows", "fixed", "removable"), `tpm`, `password` and `keys` (`id`, and `key` only after "key" and "prepare"). "prepare" makes a recovery key and encrypts nothing. "encrypt" needs the `id` of
  this key, so no drive is encrypted before the user got the key. It gives `changed` when the drive has another recovery key, a password or a TPM key already. "resume" gives `check` when only a TPM opens the drive. No secret goes into a log or into the text of an error. The codes of its errors: `password`, `weak`, `locked`, `denied`, `in_use`, `check`.
- `fs_list` and `fs_extract` are `image_list` and `image_extract` of `disks-image-protocol.md` for a partition of a disk. They only read the disk.
  They read the file systems of `file-systems.md`. `fs_extract` refuses a target folder on the source disk.
  Names follow the rules of `image_extract`: a name that Windows does not permit is skipped with a row.
  `fs_list` reads the file system again for the first page of the root (`from` 0). Other requests use that read. `fs_extract` reads it each time.
  `fs_read` gives a part of one file for the read-only drives (`src/rodrives.c`). It uses the read of `fs_list`, so it reads the file system only when
  there is no such read. The program keeps the reads of the last 3 partitions. A row after the end of the file does not come. Codes: `gone` (no such file),
  `unsupported` (a link, a device, a compression that the reader does not know), `damaged`.
  `note` is a sentence about what the list can miss (a journal with changes, an encrypted volume, damage). `image_list` has it too.
  `fs` is the name of `Kind::name` in `disk/src/fs/mod.rs`. All but NTFS, FAT, exFAT and ext only list and copy. No clone, image or search for lost files leaves out data
  because of them, and `map` gives `unsupported` for them, but not for HFS+. The error of `fs_list` is a sentence for the user when no reader can open the drive. Limits: btrfs on one device (single or DUP) without the log tree; XFS without
  its log and without realtime files; HFS+ without a journal replay; APFS without encrypted volumes, sealed volumes, snapshots and Fusion. LZVN and
  LZFSE files give `unsupported`.
- `start_entries` has no `disk`. It reads the variables of the firmware (Windows: `Boot0000` to `Boot00FF` and each number that `BootOrder`,
  `BootNext` or `BootCurrent` names; Linux: `efivarfs`). The rows of `BootOrder` come first, in its sequence. An entry with `readable` false is
  damaged: `name`, `partition` and `file` are then not of use. An MBR partition has `partition` null. A change is in `disks-write-protocol.md`.
- `smart` and `selftest`: an NVMe disk on Windows answers also without rights. The other disks give `denied`, and then the client asks for
  rights.
- `map`: `clusters`, `used` and `largest_free` are counts of clusters. The cells cover the file system from the start of the partition. There
  are fewer cells than the request asks for when there are fewer clusters.
- `table`: each `value` is text. In an `entry` row, `first` and `last` are sector numbers and `flags` is text.
- `boot`: `fs` is "ntfs", "fat" (FAT12 and FAT16), "fat32", "exfat", "ext" or "none".
- `who`: `part` is optional. It stops at 20,000 rows. A partition with a file system that the program cannot read gives "system".
- `scan` with `mode` "verify": SATA, SCSI and most USB disks. An NVMe disk gives `unsupported`.

## Storage pools (`pool`, Windows only)

`ConquerorAdmin` does this with the WMI classes `MSFT_StoragePool`, `MSFT_PhysicalDisk` and `MSFT_VirtualDisk` of `ROOT\Microsoft\Windows\Storage` (`src/plat/win/disks_spaces.c`, the COM layer
is `disks_wmi.c`, tests `tests/test_disks_wmi.c` with a made-up Windows). It needs rights, and the request has no `disk`. `args` has `do`:

| `do` | Members | Work |
|---|---|---|
| `list` | | `pools` (`id`, `name`, `size`, `used`, `health`, `read_only`, `disks`, `spaces`), `free` (the disks that can go into a pool) and `work` (percent of a repair, -1: none) |
| `new_pool` | `name`, `disks` | A pool from free disks. Their contents go away |
| `new_space` | `pool`, `name`, `layout` ("simple", "mirror", "parity"), `size` (0: all) | A space with a fixed size |
| `add_disk` | `pool`, `disks` (one) | A free disk goes into the pool. Its contents go away |
| `retire` | `pool`, `disks` (one), `on` | Windows writes nothing new to the disk, or uses a retired disk again |
| `remove_disk` | `pool`, `disks` (one) | Only a retired disk without data of a space |
| `repair` | `pool`, `space` | Windows writes the missing copies. The answer does not wait for the end |
| `delete_space` | `pool`, `space` | The files of the space go away |
| `delete_pool` | `pool` | Only a pool without spaces |

- A disk has `id`, `name`, `serial`, `number`, `size`, `used`, `usage` (1: automatic, 4: retired), `health` (0: good, 1: warning, 2: bad), `lost` and `media`. A space has `id`, `name`, `layout`, `size`, `used`,
  `health`, `detached`, `number` and `system`.
- Each change has two requests: `"step":"plan"` answers `plan` (16 hex digits), `loses`, `warn` ("", "no_copy", "room") and `most` (bytes). `"step":"apply"` with this `plan` does the change. The number comes from
  all that the plan read. When one value is different at the apply, the answer is `changed` and nothing happens.
- The error `check` has `check`: `cluster`, `read_only`, `unknown`, `system`, `partitions`, `health`, `can_pool`, `name`, `count`, `room`, `size`, `retire`, `job`, `repair`, `data`, `spaces`.
  A disk with partitions is refused, so the user removes them first with the usual confirmation. The disk of the running Windows is refused, and so is each change of a pool
  that has a space of the running Windows. `data` also stops `delete_pool` when a disk still has data of a space: the list of the spaces can be late.
- A value that Windows does not give counts as the bad one: without `IsBoot`, a disk is a disk of Windows. The pool of a disk comes from `MSFT_StoragePoolToPhysicalDisk` and from
  `StoragePoolUniqueId` of the disk.
- A change takes the lock of the disk jobs. While one works, the others give `busy`.

## Network disks (`iscsi`)

On Windows, `ConquerorAdmin` does this with the `MSFT_iSCSI...` classes of the same namespace (`src/plat/win/disks_iscsi.c`). On Linux, `ConquerorDiskWrite session` does it with `iscsiadm` of open-iscsi
(`disk/src/write/iscsi.rs`, `linux_net.rs`). It needs rights, and the request has no `disk`.

| `do` | Members | Work |
|---|---|---|
| `list` | | |
| `find` | `address`, `port` | Asks the server for its targets, and keeps the server in the list. On Linux, a new target gets `node.startup` manual, also when `iscsid.conf` says automatic |
| `forget` | `address`, `port` | Removes the server from the list. Not while one of its disks is connected (Linux) |
| `connect` | `address`, `port`, `target`, `user` and `secret` (optional, CHAP), `start` | `start`: also at each start of the PC |
| `disconnect` | `target` | Also ends the connection at each start |

- Each one answers the list: `service` (false: the service of Windows does not run, and there is nothing in the list), `portals` (`address`, `port`) and `targets` (`name`, `address`, `port`, `connected`, `start`, `system`,
  `disks` with `size` and `number` or `path`). `list` does not start the service of Windows. The other requests start it.
- The codes: `password`, `weak` (12 to 16 characters), `network`, `changed`, `in_use`, `system`, `service`, `denied`, `unsupported`, `engine`.
- A password is never in a command line, a log, the text of an error or the state of Conqueror. On Windows it goes to WMI. On Linux it goes into the record of the target, which only root can read (mode 0600),
  and leaves it after the connection, except with `start`. When the change for `start` fails, it leaves too.
- `disconnect` refuses a disk of the running system. It unmounts the file systems first, and stops when a program uses one.
  When the system does not tell which disks the connection has, the answer is `engine` and the disk stays connected.

## Start media

The code is in `disk/src/media/`. Nothing here writes. The writes are in `disks-write-protocol.md`, section "Start media".

`{"v":1,"id":7,"req":"read","op":"media_info","args":{"file":"C:\\Users\\a\\w.iso"}}` ends with `done`:

| Member | Value |
|---|---|
| `kind` | "windows", "linux", "pi" or "other" |
| `name`, `version`, `arch` | Texts, for example "Windows 11 Pro", "10.0.26100", "x64". An empty text: not known |
| `label` | The name of the disc, or "" |
| `size` | The bytes that go to a disk with `media_raw`. null: a packed file that does not tell it |
| `file_size`, `pack` | The bytes of the file, and "none", "xz", "gz", "zst" or "zip" |
| `uefi`, `bios`, `secure` | If a stick from this file starts. For a disc that is not `hybrid`, this is the way by files, so `bios` is false |
| `hybrid` | true: `media_raw` can write the file as it is. It is also true for a raw image |
| `needs_split` | true: `install.wim` is too large for FAT32. `media_windows` divides it |
| `persist` | "casper", "debian" or null: the `kind` for `media_linux` |
| `sum`, `sum_file` | The SHA-256 from a list next to the file (`SHA256SUMS`, `<file>.sha256` and forms like them), and the name of the list. Both can be null. The program does not compare: give `sum` as `sha256` to the writer |
| `reasons` | Texts for `uefi`, `bios` and `secure` |
| `by_files` | {`uefi`, `bios`, `secure`, `reasons`} of a stick that `media_files` or `media_windows` makes. null: this is not a disc image, or it is packed |

`editions` is [{`index`, `name`, `size`}] for a Windows image: its editions, with the bytes of their files. It is empty for all others. `win_usb` takes the `index`.

The operation to offer: "windows" is `media_windows`. "pi" is `media_pi`. A `hybrid` file is `media_raw`, and with `persist` also `media_linux`. A Linux disc that
is not `hybrid` is `media_files` when `by_files.uefi` is true. The program can read the files of a disc only when the file is not packed.
Some discs have a file system of their own (TempleOS). `by_files` is then null, `reasons` tells it, and `media_files` ends with the error `damaged`.

`secure` tells that the start file has a signature of Microsoft. The program does not check the signature itself, and it does not know the certificates of the PC.

Formats that it refuses with `unsupported`: 7z, RAR, bzip2, a ZIP with no image or more than one image, and the images of virtual machines (they go to a disk with `restore`).

`speed_file` is the only operation that writes to a file system. It writes one temporary file in the folder of the request through the file system, and
removes it at the end, also after a stop.
