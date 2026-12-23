# Protocol of the disk writer, version 1

`ConquerorDiskWrite` is a second program of the crate `disk/`. It clones disks, restores images and writes partition tables (docs/plans/m24-disk-suite.md,
groups D and E). It is the only program of the crate with code that writes to a disk. Only `ConquerorAdmin` starts it: on Windows after a
comparison of its SHA-256, as for `partmove.exe`. The rules of `disks-protocol.md` and the safety rules of Milestones 23 and 24 apply.

## One run

`ConquerorDiskWrite` takes no option. It reads one JSON line of at most 4 MiB from its input: the request. More lines on the input are `stop`, `pause` and
`resume`. The end of the input is a stop. It writes events as JSON lines, as in `disks-protocol.md`: `plan`, `progress`, `warning`, `done`, `stopped`, `error`.

`{"v":1,"do":"identify","path":...}` opens one disk for reading only and answers one event `done` with `serials` (a list), `model`, `size`,
`sector`, `guid` (null for a blank disk), `style` and `layout`: exactly the values that `expect` compares. No other member is permitted.
`ConquerorAdmin` compares them with what it read itself, and then uses them in `expect`. `expect.serial` is one of `serials`, or "" when the
list is empty.

`{"v":1,"do":"plan"|"apply","op":...,"source":{...},"targets":[{...}],"parts":[...],"options":{...},"plan":"<hash>"}`

- `do`: `plan` opens nothing for writing. It gives the event `plan` with `steps`, `checks`, `loses_data`, `parts` (the layout that a run makes), `min` (the smallest target)
  and `plan`: the SHA-256 of the canonical plan with the identities. An `apply` makes the plan again and compares: another value gives `identity` or `changed`,
  and it writes nothing.
- `source`: {`path`, `expect`} for a disk, or {`image`} with an image object of `disks-image-protocol.md`. `volumes` is optional: a list of {`number`, `path`}. The content
  of the partition `number` then comes from `path`: a shadow copy, or a file system that the caller locked. It must have
  the boot sector or the serial number of that partition (check `volume`), except when the partition has BitLocker.
  `numbers` is optional: a list of {`number`, `start`} with the partition numbers of the caller. Then `volumes`, `parts`, `grow` and each `from` of the
  answers use these numbers. Windows counts the partitions of an MBR without the empty entries and the extended partition, so its number 3 can be the
  number 5 of the table. Without `numbers`, all numbers are those of the table: the place in the GPT list, 1 to 4 in an MBR, 5 and more for logical ones.
- `targets`: a list of {`path`, `expect`}. `expect` has `serial`, `model`, `size`, `sector`, `guid`, `style`, and `layout`: the SHA-256 of the table areas of the disk
  as the caller read them. All members must agree with the open handle. `style` is "blank", "mbr" or "gpt". `guid` is the disk ID of a GPT, the
  signature of an MBR (8 hex digits), or null. All members are necessary.
- `layout` is the SHA-256 of these ranges, sorted by offset and without doubles: sector 0, sector 1, the last sector, sector 0 and each EBR of
  an MBR, both headers and both lists of entries of a GPT. For each range: the offset and the length (8 bytes each, little-endian), then the bytes.
- `parts`: a list of {`from` (partition number of the source), `start`, `length`}, in bytes of the target. Without `parts` the layout is the one of the
  source, with an alignment of 1 MiB. `grow`: the number of the partition that gets the rest. `parts` and `grow` do not go together.
- With more than one target, the smallest target decides the layout, and all targets get the same one. `clone_part`, `restore_part` and `compare`
  take one target. `clone_part` and `restore_part` take exactly one member of `parts`.
- `compare` takes `source` as a disk or an image. A partition of the source is compared with the partition of the target that has its number.

| `op` | Work | `options` |
|---|---|---|
| `clone` | The disk or the chosen partitions to one or more targets | `mode` ("used", "all"), `new_ids`, `check`, `delta`, `skip_bad` |
| `clone_part` | One partition into a partition or into free space of the target. The rest of the target stays as it is | the same |
| `restore` | An image of a disk to a disk | the same |
| `restore_part` | One partition of an image into a partition or into free space | the same |
| `table_write` | A saved table to a disk: `source` is {`table`} (below) | `check` |
| `compare` | Reads the source and the target, writes nothing | `mode` |

`check` is true when the request does not say otherwise. `mode` is "used" when the request does not say it. `clean` belongs to `mode` "used".

A saved table: {`v`: 1, `sector`, `size` (of the disk that it came from), `areas`: [{`offset`, `data` (hex)}]}. The areas are those of `layout`
(`write::tables::save` makes it). On a disk of another size, the GPT gets its backup at the new end.

## Events

- `plan`: `op`, `plan`, `can_apply`, `loses_data`, `steps` (`n`, `kind`: "wipe", "copy", "check", "table" or "compare", `partition`, `to`,
  `length`), `parts` (`from`, `number`, `start`, `length`, `min`), `min`, `checks` (`id`, `status`, `detail`, `fix`). The line stays below 200 KB:
  a source with more than 256 partitions is refused (check `table`).
- `done` of an apply: `seconds`, `written` (bytes), `checked`, `bad` ([{`partition`, `offset`, `length`}], offsets on the source disk), `targets`:
  [{`path`, `written`, `checked`, `parts`}]. `parts`: `from`, `number`, `start`, `length`, `fs` (or null) and `fs_size`: the size that the file
  system has now. The caller lets it grow to `length`. A target that failed has no `parts`; it has `failed`: {`code`, `message`}.
- `done` of a `compare`: `same`, `different` (bytes), `ranges` ([{`offset`, `length`}] on the target, at most 1000).
- `progress`: `phase` ("copy", "check"), `done`, `total`, `rate`, and `target` (the index) in a check.
- `error`: `code`, `message`, and `check` when a check refused. Codes of this program also: `changed` (the plan is not the same), `read` (a bad
  block of the source), `verify` (the target gives other data than the source).

The IDs of the checks: `same_disk`, `image_here` (the image is on the target), `system_disk`, `twice`, `unique`, `read_only`, `sector`, `table`, `volume`, `mounted`, `size`, `fs_size`, `fit`,
`alignment`, `overlap`, `logical` (all can fail), and `same_ids`, `boot` (warnings).

## Rules

1. The order of a run with a full disk as the target: (a) all checks with the open handles; (b) the lock and the dismount of each volume of the target;
   (c) the first and the last MiB of the target and the head of each target partition become zeros, and the system forgets the old layout;
   (d) the content of the partitions without their held ranges; (e) flush; (f) the check: a read of the target past the cache, block by block,
   against the hashes from the read of the source; (g) the held ranges (the first 128 KiB of each partition, with the new IDs, and the backup boot
   sector of NTFS), then the table: both lists and both headers of a GPT, a flush, and sector 0 last; (h) a read of the held ranges and of the
   table, and the system reads the layout again. A stop before (g) leaves a disk without a table and partitions without a file system, never a
   disk that looks complete. From (g) on, a stop has no effect. `clone_part` and `restore_part`
   write the backup GPT before the main GPT. A run that stopped between the two leaves two copies that differ only in that entry, or one damaged
   copy. The next run accepts this and writes both copies again. All other differences refuse the run (check `table`). A partition that gets the
   same partition GUID as one of the target gets a new one, made from the two IDs, so each run gives the same value.
   After the open for writing, the writer reads the serial number, the model and the table again. `table_write` of an MBR writes zeros to sector 1 and to the
   last sector only when a GPT header is there. The lists of a GPT are always at sector 2 and at the end of the disk: a table that has no room there, and a new
   partition on a target with its list at another place, are refused (check `table`).
2. `clone_part` and `restore_part` write only inside the range of the target partition, and one table entry when the partition is new. The writer has
   a fence: a list of the ranges that the plan permits. A write outside of it is a fault of the program: it does not go to the disk, and the job ends with `engine`.
3. The program refuses: a target that is the source, the disk of the running system or a disk with its page file; two targets with the same path; a target with an
   identity that is not unique; a disk with a table that it does not understand as the source of `used`; a target sector size that is not the one of the source.
4. A source is open for reading only. A source partition with a mounted file system needs `volumes` or a lock. Without both, the plan has a check with `fail`.
   The writer takes the lock itself, with a handle without write access (the plan too, and it ends it at once). Linux has no such lock.
5. `used` copies the blocks that the file system uses, and all blocks of a partition with an unknown file system. The other blocks of the target stay as they are, or
   become zeros with `clean`. All blocks also go over when the file system was not closed well, because its map can miss blocks: the dirty flag of NTFS, exFAT or
   ext, a journal that waits, and entries in the NTFS log when the source has no snapshot and no lock.
6. `delta`: read the block of the target too, and write only when it is different. This is how a stopped clone continues: the source can have changed
   meanwhile, and the result is correct also then. No journal is necessary.
7. A partition that becomes larger: the file system grows after the clone, with the functions of the system (the caller does this). A partition that becomes smaller: `min`
   is the limit. For NTFS, the writer moves the clusters behind the new end during the copy, only in the target (`ntfs_fit.rs`). For FAT, the last used
   cluster and the smallest number of clusters of its type are the limit: the writer changes the number of sectors. exFAT, ext2, ext3 and ext4 and
   other file systems cannot become smaller than the file system is. A caller that wants a smaller ext file system uses `resize2fs` before the clone.
8. `new_ids`: a new disk GUID (or MBR signature), new partition GUIDs, and new serial numbers of NTFS, FAT and exFAT volumes. A copy of
   a full disk gets the new values in its start files too: the BCD store, the drive letters in the hive `SYSTEM`, `fstab`, `crypttab` and the files of GRUB, systemd-boot and
   rEFInd (`disk/src/write/start.rs`). Each new value has the length of the old one. `done` gives `start_files` for each target: `changed` (a number of files) and `left` (the files
   that need new values and did not get them). Without `new_ids`, the check `same_ids` warns that both disks cannot be connected at the
   same time. With it, the check `boot` warns that a system disk may not start.
9. A bad block of the source: `read` ends the job, or with `skip_bad` the block of the target becomes zeros and it is in the list `bad`. The result is then
   not "checked" for this range.
10. More than one target: one read of the source, one writer for each target. A target that fails leaves the others in work.
11. The result says "written" and "checked" as two things.

## The session

On Windows, Conqueror does not start the writer. `ConquerorAdmin.exe` does, in the session of `disks-read-protocol.md` (`src/plat/win/disks_writer.c`). Two operations of the session go to it.
Both need administrator rights.

| `op` | `args` | `done` |
|---|---|---|
| `write_plan` | `op`, `source`, `targets`, and as options `volumes`, `parts`, `grow`, `options`. A disk is the identity of `disks-read-protocol.md`, not a path. A saved table is the full path of its file: `{"table": "C:\\t.json"}` | `write` (the number of the plan), `can_apply`, `battery` (the percent when it is too low, else -1), `plan` (the event `plan` of the writer) |
| `write_apply` | `write`: the number of the last plan | `seconds`, `result` (the event `done` of the writer) |

1. The helper finds each disk again by its identity, and makes the paths and the `expect` of the request itself. A request with a path of a disk is not valid.
2. A plan is good for one apply. A new plan replaces the old one.
3. The helper compares the SHA-256 of the program before each start.
4. `read_stop`, `pause` and `resume` go to the writer. The helper never ends the process by force.
5. After a good apply, NTFS volumes that are smaller than their partition grow to its size. A failure there is a `warning`, because the copy itself is good.

### Linux

`ConquerorDiskWrite session` (`disk/src/write/session.rs`) has the same two operations, codes and answers on its standard input and output.
`src/disks_read.c` starts it with `pkexec`, and only for `write_plan` and `write_apply`. The reads have their own session and their own question.
The action of polkit is `conqueror.diskwrite` (`packaging/linux/conqueror.policy`). It permits only the argument `session`.

1. The first line is `ready`. A program without root rights answers the error `denied` and ends.
2. The session looks at the disks in `/sys/block`. It compares the serial number, the size, the partition style and the GUID. Exactly one disk must agree.
   Two disks that agree give `identity`. The path of a request opens nothing. The model is not compared, because UDisks2 and the kernel give different texts.
3. A loop device has the identity of its file (`st_dev` and `st_ino`) in the place of a serial number.
4. The plan refuses a target with a holder (LUKS, LVM, RAID), with the check `mounted`. For one partition, the other partitions of the target must not be mounted.
5. The apply takes the lock `/run/conqueror-diskwrite.lock`, finds the disks again and compares them with the plan. `diskseq` tells about another disk in the same place.
6. Then it unmounts the file systems of the target, without force. A file system in use gives `locked`, and nothing is written. A plan unmounts nothing.
7. The writer opens the target with `O_EXCL` and takes `flock`, so no program mounts it and udev does not look at it during the job.
8. After the copy, Linux reads the table again (`BLKRRPART`). It tries for 5 seconds when udev has a partition open.
9. An ext file system in a larger partition grows (`e2fsck -f -p`, then `resize2fs`). Other file systems keep their size, and a `row` with a `warning` tells it.
10. The end of the input stops a job at a safe place. The session then ends.

The session removes its environment at the start. It starts only `e2fsck` and `resize2fs`, by their full path in `/usr/sbin` or `/usr/bin`.
It opens a saved table and an image only as a usual file, and not through a link (`O_NOFOLLOW`). It resolves the folders of an image first.
The disk of the running system can't be a target. Its clone has the older engine (`ConquerorAdmin disks`).

There are no snapshots on Linux. A mounted partition of the source fails the check `mounted`, so the user unmounts it first.

## Tests without a disk

A build with the cargo feature `devtools` (CMake: only with `CONQUEROR_DEV_TOOLS`) accepts a path to a usual file as a disk, with `sector` from
the request, only when the program has no administrator rights. The model of such a disk is "file" and its serial number is the file name. The
tests of the engine use disks in memory that fail, lie or lose writes (`disk/tests/write_common/`).
