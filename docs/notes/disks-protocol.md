# Protocol of the disk engines, version 1

The Disks view (docs/plans/m23-disk-manager.md) starts one session for each sheet that changes a disk. The two sides send JSON lines (UTF-8,
one object in each line: a request has 64 KiB or less, an answer 1 MiB or less). The view does not know which engine works. All sizes and offsets are bytes.

| System | The other side |
|---|---|
| Windows | `ConquerorAdmin.exe disks <pipe name>`, elevated. It starts `partmove.exe` and `ssdclone.exe`, or calls Windows for MBR and blank disks |
| Linux | A thread in Conqueror that calls UDisks2. Large jobs: `ConquerorAdmin disks` through `pkexec` |
| Tests | `disks_stub`, when `CONQUEROR_DISKS_STUB` has its path. It writes nothing to a disk |

## Requests

`{"v":1,"id":7,"req":"plan","op":"format","disk":{...},"part":{...},"args":{...}}`

- `id`: a number that the client chooses. Each event of the answer has the same `id`.
- `req`: `plan`, `apply`, `stop`, `resume`, `status`, `health` or `close`.
- `disk`: what the user saw: `number` (Windows) or `path` (Linux, `/dev/sdb`), `serial`, `size`, `guid` (or null), `style` ("blank", "mbr", "gpt"), `model`.
- `part`: `number`, `start`, `length`, `guid` (or null). Not present when `op` works on the full disk.
- An unknown `req`, `op` or member of `args` gives an `error`. The engine never guesses.

| `op` | `args` | Data goes away |
|---|---|---|
| `format` | `fs`, `label`, `full`, and optional `cluster` (bytes; 0 or not present: automatic). Linux: only 0, and optional `password` (8 characters or more; the partition gets LUKS2 and the file system is in it; not with `swap`) | yes |
| `label` | `label` | no |
| `letter` | `letter` ("E"), or null to remove it. Linux: `mount` true or false | no |
| `create` | `offset`, `size`, `fs`, `label`, `letter` ("auto", "none" or a letter) | no |
| `delete` | | yes |
| `resize` | `size`. Without `size`: only the range | no |
| `setup` | `style` ("gpt" or "mbr"), `fs`, `label`: a new table and one partition | yes |
| `allocate` | `from` (partition number), `from_start` (the first byte of that partition), `size`: gives `part` more space, with moves | no |
| `clone` | `target` (a `disk` object), `grow` | yes, on the target |
| `backup` | `file` | no |
| `restore` | `file`, `offset` | yes, when `part` is present |
| `move` | `offset`: the new start of `part`, in the free space directly next to it | no |
| `split` | `folders` (1 to 16 names of folders in the root), `label`, `letter` ("auto", "none" or a letter): a new partition gets these folders | no |
| `merge` | `from` (the number of the next partition), `from_start` (its first byte): `part` gets its files and its place | no |
| `cluster` | `size` (bytes), `stage` (an empty folder on another volume) | no |
| `convert` | `style` ("gpt" or "mbr") of the full disk | no |
| `convert_fs` | `fs` ("ntfs" or "fat32"). Only for "fat32": `stage`, and optional `accept_loss` | only with `accept_loss` |
| `repair` | | no |

- `apply` has `plan` (the number of a plan). It carries no other value. A plan works one time, in the session that made it, and only when
  it is the newest plan.
- `resume` has `plan` too. A `plan` with `"op":"resume"` comes before it.
- `stop` stops a job at a safe place. The answer is the last event of the job.

## Jobs that keep the files

These are `move`, `split`, `merge`, `cluster`, `convert`, `convert_fs` and `repair`. Linux has only `repair`. It answers `unsupported` to the others. `disk_can` in `src/disks.c` has all rules of the table. The helper uses the same function on the disk that it read.

| `op` | Which partition | Not possible |
|---|---|---|
| `move` | NTFS on GPT, with 1 MB or more of free space next to it | A volume with BitLocker, also when it is open |
| `split` | NTFS on GPT | A full partition table, or too little free space |
| `merge` | NTFS on GPT. The next partition is NTFS too | The files of the next partition do not fit in the free space of `part` |
| `cluster` | NTFS on GPT | A size that is not a power of two from 512 to 65,536, or more than 2^32 clusters |
| `convert` | All partitions stay at their place | To MBR: more than four partitions, or an end after 2 TB. To GPT: no space at the start or the end of the disk |
| `convert_fs` | On GPT. To NTFS: FAT or FAT32. To FAT32: NTFS from 32 MB to 32 GB | exFAT |
| `repair` | NTFS, FAT or exFAT on GPT and MBR, with a drive letter on MBR | The partition of the running Windows |

- All of them refuse a failing disk, a locked partition, and a recovery, EFI or reserved partition.
- `merge`, `cluster`, `convert` and `convert_fs` remove a file system or a table. So they need a disk with a serial number or a GUID (rule 2).
- `split`, `cluster`, `convert_fs` and `merge` refuse a volume with BitLocker too, also when it is open: the files would come to a place without encryption.
- `from` and `from_start` name the second partition of `merge` and `allocate`. Windows counts the partitions again when one goes away, so the number
  alone can be another partition. When they do not agree with the disk, the answer is `identity`.
- `folders` has names only. A name with a backslash, `..`, a `$` at the start or `System Volume Information` gives `protocol`.
- The helper examines each folder before the plan and before the apply. The folder must be there, on the correct volume, and not a link.
- `stage` must be empty. The engine marks it, moves the files into it, and removes it at the end.
- `accept_loss` lets the engine leave out what FAT32 cannot hold: permissions, streams, links, encrypted files, and files and folders with a name or a path that FAT32
  does not permit. Those files go away. Without it, each of them stops the plan. A file of 4 GB or more stops the plan always.
- The `plan` of a job with files also has `files` and `bytes`. A step of the kind `files` moves files. The kind `move` moves a partition.
- The other new kinds of a step are `create`, `resize`, `stage`, `restore` and `convert`. The number 0 is a partition that is not there yet.
- `convert` to MBR removes the reserved partition of Microsoft, because MBR has none. The plan shows it as a step `delete`.

`repair` has two dry runs. The first examines if the repair can start. The second is `chkdsk` without `/f`, which only reads. Its result is the
check `errors` (`ok` or `warn`) or `cleanup` (`warn`). A `warn` does not stop the repair. An apply ends with `done` when Windows repaired all
errors, and with `engine` when errors stay.

The partition of the running Windows gets no repair. Windows can do it only at its next start, and Conqueror does not order that.

On Linux, `repair` is for ext2, ext3, ext4, XFS, exFAT and FAT, through `Filesystem.Repair` of UDisks2 (`e2fsck`, `xfs_repair`, `fsck.exfat`, `fsck.fat`).
The steps are `unmount`, `repair` and `mount`. A mounted partition is mounted again also after an error. There is no dry run. `check` with the id `tool`
tells about a missing program. NTFS has no repair there, because `ntfsfix` only removes the mark that makes Windows examine the volume. Btrfs has none,
because `btrfs check --repair` can make the damage larger.

`format` and `create` on Linux also know `f2fs` and `swap`. A swap partition gets its partition type and is not mounted. `setup` refuses `swap`.

### An interrupted job

| `op` | Journal | What a crash leaves |
|---|---|---|
| `move` | yes | The only whole copy is in the old and the new place together. The disk waits for `resume` |
| `split`, `merge` | yes | Each file is whole in one of the two partitions |
| `cluster`, `convert_fs` to FAT32 | yes | After the format, the only copy of the files is in `stage` |
| `convert` of a data disk | no | One write of one sector changes the style. The same request again completes the work |
| `convert` of the Windows disk, `convert_fs` to NTFS, `repair` | no | The programs of Windows do the work. They have no stop and no resume |

- A `resume` needs `part` null, as before. The `op` of `status` is the word of the interrupted job.
- There is one journal on the PC. While a journal is there, no other job with a journal starts, also not on another disk (`busy`).
- A journal of `cluster` or `convert_fs` stops all changes on all disks. Its folder can be on each of them.
- A `resume` on the Windows disk works only for `allocate`.

## Events

Each event has its name in the member `event`: `{"event":"plan","id":7,...}`. `ready` has `v` and no `id`. An `error` before `ready` can
have no `id`. The `stop` request has the `id` of its job.

| Event | Members |
|---|---|
| `ready` | `v`, `engine` ("disk-manage 0.6.6"), `ops` (the list of `op` that work here) |
| `plan` | `plan`, `op`, `loses_data`, `can_apply`, `steps` (`n`, `kind`, `partition`, `from`, `to`, `length`), `checks`, `min`, `max` (range of a resize) |
| `progress` | `phase`, `step`, `steps`, `done`, `total`, `rate` |
| `warning` | `message` |
| `done` | `seconds` |
| `stopped` | `resumable` |
| `status` | `job`: null, or `op`, `disk`, `part`, `done`, `total`, `error` |
| `health` | the members of `DiskHealth` in `src/plat/plat_disks.h`. `level` is "none", "good", "watch" or "failing" |
| `error` | `code`, `message` (English, from the engine), and `check` (optional): the id of the check that refused the job before its first change |

- The `phase` `examine` is the read of all that a move will read and write. It comes before the first change.
- A check has `id`, `status` (`ok`, `warn` or `fail`), `detail` and `fix`. `can_apply` is false when one check has `fail`.
- Linux adds the check `chkdsk` (`warn`) to a new size of NTFS: `ntfsresize` marks the volume, and Linux possibly cannot mount it before
  Windows examined it. A second new size before that gives `error` with the code `check`.
- On Linux, `error` comes after the cleanup of a job (for example, after a partition is mounted again).
- The last event of a `plan` is `plan` or `error`. The last event of a job is `done`, `stopped` or `error`.
- `code`: `identity` (the disk is not the disk of the request), `busy`, `locked`, `check`, `denied`, `unsupported`, `engine`, `io`, `protocol`.
- `locked`: BitLocker locks the partition, or a program uses files on it. `message` names the program when the helper knows it.

## Rules for each engine

1. Before each write, compare the disk with the identity of the plan again: the serial number, the size, the GUID and all partitions. On a
   difference, write nothing and send `identity`.
2. When a disk has no serial number and no GUID, the engine refuses each `op` that loses data, except `setup`. For `setup`, compare the size,
   the model and the device path.
3. The disk of the running system is locked for each `op` except `label`, `backup`, `allocate` and the source of `clone`. On Windows, `convert`
   from MBR to GPT is permitted too: `mbr2gpt` of Windows does it. The disk then has three primary partitions or less and no logical partition.
4. When the session ends during a job, stop at a safe place. Never kill the engine during a step with one write.
5. No request contains a command line or the path of a program.
6. When two disks have the same serial number, size, model and GUID, refuse each `op` that writes to one of them (`identity`). Do this
   also when both have no serial number.
7. Refuse a disk that has no serial number, no GUID and no known place (`identity`).

## Windows

`src/plat/win/disks_admin.c` is the engine side in `ConquerorAdmin.exe`.

- `ops` in `ready` has only what works: without `partmove.exe` there is no `allocate`, `backup`, `restore` and no job that keeps the files, without `ssdclone.exe` no `clone`.
- One job works at a time on the PC. An `apply` during the job of another window gets `busy`.
- The `error` of `status` is null for a job in work, `interrupted` for a job that can continue, or `unreadable` for a damaged journal. A journal without its last line
  `end` is damaged.
- A new `plan` ends the dry run of the plan before it. That one gets `busy`.
- A `stop` during an operation with one write (for example a format) has no effect. The last event is then `done`.
- `clone` erases the target first, also when it has partitions. A stop after that leaves an empty target, and `resumable` is false.
- A `resume` on a disk with a new number changes only the number in the journal. The GUID of the disk must be the one of the journal.
- MBR and blank disks, names and letters do not use the engine, except `convert`. A `repair` on an MBR disk starts `chkdsk.exe` directly. All other work is a run of `partmove.exe` or `ssdclone.exe`.

The rules of the helper for the programs and the disks:

- `ConquerorAdmin.exe` has the SHA-256 of `partmove.exe` and `ssdclone.exe` from the build. It compares the file right before each start and
  keeps it open until the end, so nobody can change it. Another file gives `engine`. The programs that ship have no signature: it would
  change the hash.
- The two programs and the helper load DLLs only from System32. The two programs have the C runtime inside. They start the tools of Windows
  by their full path.
- The helper holds the disk open during the engine, so its number goes to no other disk.
- The engine keeps the lock of the job. The lock is free only after the engine ended, also when the helper ended first.
- `--allow-system-disk` goes to the engine only for `allocate`, its `resume`, and `convert` to GPT. The helper never gives `--force-system`.
- `repair` and `convert_fs` to NTFS take the volume from all programs. When a program has files open there, the job does not start (`locked`).
- A job looks for a stop right before the first write. A stop during the examination writes nothing.
- When Windows does not tell on which disk a volume is, an erase or a delete does not start (`engine`): that volume can be on the disk.

Tests without rights: `CONQUEROR_DISKS_PLAIN=1` starts the helper without a prompt, `CONQUEROR_DISKS_ADMIN` names the helper,
`CONQUEROR_DISKS_DIR` has the journal, `CONQUEROR_DISKS_FIXTURE` is a JSON file with disks (also `folders`, `chkdsk` and `chkdsk_repair`) and `CONQUEROR_DISKS_HASH` is the SHA-256 of the
program in the place of the engine. An elevated helper ignores the last three. A build with `CONQUEROR_DEV_TOOLS=OFF` (the installer) has
none of these variables, and also not `CONQUEROR_DISKS_STUB` and `CONQUEROR_DISKS_JOURNAL`.
Real writes: `tools/test_disks.ps1`.
