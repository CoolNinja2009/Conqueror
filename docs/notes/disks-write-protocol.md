# Protocol of the disk writer, version 1

`ConquerorDiskWrite` is a second program of the crate `disk/`. It clones disks, restores images, writes partition tables and changes partitions (docs/plans/m24-disk-suite.md,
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

## Operations without a source

These operations change a disk without a copy. The code is in `change.rs` (the common order), `edit.rs`, `layout.rs` and `mkfat.rs`. The request has no `source`, no
`parts` of a clone and no `options`. An unknown member is an error. `edit`, `serial` and `format_fat32` take one target. `clear` and `layout` take 1 to 16 targets.

| `op` | Work | Members | `loses_data` |
|---|---|---|---|
| `edit` | Changes values of partitions in the table | `edits` | false |
| `serial` | Gives a volume a new serial number or UUID | `number`, `serial` | false |
| `clear` | Removes all partitions | `style`: "none", "gpt" or "mbr" | true |
| `layout` | Writes a new table, with FAT32 volumes when the request asks for them | `style`, and `parts` or `from_table` | true |
| `format_fat32` | Makes an empty FAT32 volume in a partition | `number`, `label`, `cluster`, `full` | true |

```
{"v":1,"do":"plan","op":"edit","targets":[{...}],"edits":[{"number":1,"name":"Data","guid":"new","hidden":true}]}
{"v":1,"do":"plan","op":"serial","targets":[{...}],"number":1,"serial":"1A2B-3C4D"}
{"v":1,"do":"plan","op":"clear","targets":[{...},{...}],"style":"gpt"}
{"v":1,"do":"plan","op":"layout","targets":[{...}],"style":"gpt","parts":[{"size":314572800,"type":"efi","fs":"fat32","label":"EFI"},{"share":50},{}]}
{"v":1,"do":"plan","op":"format_fat32","targets":[{...}],"number":1,"label":"USB","cluster":0,"full":false}
```

- `edits`: a list of {`number`, `start`, and one or more of the members below}. A partition is in the list one time.
- `start` (`edit`, `serial` and `format_fat32`): the first byte of the partition. Windows counts partitions without the empty entries of the table, so its number can be the one of
  another partition. With `start`, the program finds the partition by its place, and `number` is only the name in the answers. `ConquerorAdmin` refuses a request without it.
  - `type`: a GUID for GPT, or two hex digits for MBR ("0x07"). It does not go with `hidden` on an MBR partition.
  - `name` (GPT): at most 36 units of UTF-16. `guid` (GPT): "new" or a GUID.
  - `attributes` (GPT): {`set`: [...], `clear`: [...]} with `required`, `no_block_io`, `legacy_boot`, `read_only`, `hidden`, `no_letter` and `shadow`.
  - `active` (primary partition of an MBR): true removes the flag from the other partitions.
  - `hidden`: on GPT the attributes `hidden` and `no_letter`. On MBR the types 0x01, 0x04, 0x06, 0x07, 0x0B, 0x0C and 0x0E and their forms with 0x10.
- `serial`: "new", or the hex digits as the user reads them. Dashes are permitted. NTFS has 16 digits, FAT and exFAT have 8, and ext2, ext3 and ext4 have 32.
  `number` 0 is the volume of a disk without a table.
- `parts` of a `layout`: a list of {`size` in bytes, or `share` in percent, or neither; `type`, `name`, `fs`, `label`, `cluster`}. The fixed sizes go first. A share is a part of
  the space that they leave. The parts without a size divide the rest. `type` is "data", "efi", "msr", "recovery", "linux", "swap" or a GUID. `fs` is "fat32" or null: the
  system makes the other file systems later. Each part starts at a multiple of 1 MiB, with sectors of 512 and of 4096 bytes.
- `from_table`: a saved table (above). The new table has the same number of partitions, the same types, names and attributes, and new GUIDs. The sizes stay when they fit.
  If they do not fit, the EFI, MSR, recovery and BIOS boot partitions keep their sizes and the others become smaller in proportion. If that is not possible, all become smaller.
- `cluster`: 0 lets the program choose. Other values are powers of two from 512 to 65536. `full` writes zeros over all of the partition and reads them.

### Repairs

These operations put a damaged part of a table or of a file system right. The code is in `repair.rs` and `repair_fs.rs`. Each has one target, and `loses_data` is false. `undo` is
the full path of a new file on a local disk that is not the target. The program saves the old bytes there before its first write.

| `op` | Work | Members |
|---|---|---|
| `table_add` | A found partition becomes an entry of the table. A disk without a table gets a new one | `start`, `length`, `type` (optional: a GUID, or a number such as "0x07"), `undo` |
| `gpt_repair` | One copy of a GPT from the other one, and the protective MBR | `keep`: null, "main" or "backup"; `undo` |
| `boot_repair` | The boot sector of NTFS, FAT32 or exFAT from its copy, or a new one of NTFS or FAT32 from the MFT or the FATs | `number`, `start`, `from`: "backup" or "values"; `undo` |
| `mbr_code` | New start code in sector 0 of an MBR disk with sectors of 512 bytes. The disk ID and the table stay | `undo` |
| `mft_mirror` | The damaged ones of the first four records of the MFT from `$MFTMirr` | `number`, `start`, `undo` |
| `fat_repair` | One FAT from the other one, when exactly one is right | `number`, `start`, `undo` |
| `ext4_super` | The superblock and the group descriptors of ext2, ext3 or ext4 from a copy | `number`, `start`, `undo` |
| `undo` | The old bytes of one of these repairs | `file`: the file that `undo` named |

```
{"v":1,"do":"plan","op":"table_add","targets":[{...}],"start":1048576,"length":104857600,"undo":"D:\\undo.json"}
{"v":1,"do":"plan","op":"boot_repair","targets":[{...}],"number":1,"start":1048576,"from":"backup","undo":"D:\\undo.json"}
{"v":1,"do":"plan","op":"undo","targets":[{...}],"file":"D:\\undo.json"}
```

The undo file is a saved table (`v`, `sector`, `size`, `areas`) with `kind` "undo", and each area also has `new`: the bytes of the repair. A sector that the disk could not read is not in it.

## Events

- `plan`: `op`, `plan`, `can_apply`, `loses_data`, `steps` (`n`, `kind`: "wipe", "copy", "check", "table" or "compare", `partition`, `to`,
  `length`), `parts` (`from`, `number`, `start`, `length`, `min`), `min`, `checks` (`id`, `status`, `detail`, `fix`). The line stays below 200 KB:
  a source with more than 256 partitions is refused (check `table`).
- `done` of an apply: `seconds`, `written` (bytes), `checked`, `bad` ([{`partition`, `offset`, `length`}], offsets on the source disk), `targets`:
  [{`path`, `written`, `checked`, `parts`}]. `parts`: `from`, `number`, `start`, `length`, `fs` (or null) and `fs_size`: the size that the file
  system has now. The caller lets it grow to `length`. A target that failed has no `parts`; it has `failed`: {`code`, `message`}.
- The operations without a source use the same event `plan`. The kinds of `steps` are "wipe", "format", "serial", "table" and "check". The steps are those of the first target. Each member of
  `parts` has `target` (the index), and `from` is 0. `min` is the smallest size of the disk (`layout`) or of the partition (`format_fat32`).
- The event `done` of these operations has the same form as that of a clone. Each target also has `reread`. It is false when the system did not read the table again because
  another volume of the disk is in use. The new values are on the disk, and a `warning` tells it.
- `done` of a `compare`: `same`, `different` (bytes), `ranges` ([{`offset`, `length`}] on the target, at most 1000).
- `progress`: `phase` ("copy", "check"), `done`, `total`, `rate`, and `target` (the index) in a check.
- `error`: `code`, `message`, and `check` when a check refused. Codes of this program also: `changed` (the plan is not the same), `read` (a bad
  block of the source), `verify` (the target gives other data than the source).

The IDs of the checks: `same_disk`, `image_here` (the image is on the target), `system_disk`, `twice`, `unique`, `read_only`, `sector`, `table`, `volume`, `mounted`, `size`, `fs_size`, `fit`,
`alignment`, `overlap`, `logical` (all can fail), and `same_ids`, `boot` (warnings).

The operations without a source also use these IDs. All can fail, and `table`, `volume` and `mounted` can also be warnings:

| ID | Meaning |
|---|---|
| `number` | The disk has no partition with this number, or it is the extended partition |
| `style` | The value is not possible with this style of table (for example a name on MBR) |
| `type` | The program does not give a partition this type, or the type has no hidden form |
| `guid_used` | The disk or another partition has this GUID |
| `active` | A logical partition cannot be active |
| `serial_form` | The number of digits is not the one of this file system |
| `uuid_sums` | The checksums or the encryption of this ext file system use its UUID. `tune2fs -U` can change it |
| `volume` | Fail: the file system is damaged, or its journal has open changes. Warning: a copy of the boot sector is missing |
| `fs` | The partition has no serial number that this program can change |
| `cluster` | This cluster size gives no valid FAT32 in this partition |
| `count` | Too many partitions: more than 4 on MBR, 128 on GPT, or 1024 on all targets together |

The repairs also use these IDs. All in the first part fail:

| ID | Meaning |
|---|---|
| `good` | There is nothing to repair. The plan has no writes |
| `no_copy` | The copy is damaged or missing too |
| `proof` | The new bytes do not lead to a file system that the program can read |
| `keep` | Both copies of the GPT are complete and different, or the one of `keep` is damaged |
| `unsure` | Both FATs are different, and both can be right |
| `values` | `boot_repair` from "values": the program does not find the MFT or the FATs and folders at a usual place |
| `boot` | The boot sector is damaged, and this repair needs it. Or the volume is of another type |
| `fs` | `table_add`: no file system starts there, or it does not fit |
| `place`, `full` | `table_add`: the range is not possible, or the table has no free entry |
| `one_fat`, `meta_bg`, `size` | The repair does not work for this form of the file system. One repair changes at most 16 MiB |
| `undo` | The file for the old bytes is there already, on the target, or in no folder |
| `file`, `other_disk`, `changed` | `undo`: the file is damaged, from another disk, or the sectors changed after the repair |
| `new_table`, `new_boot`, `old_code`, `active`, `records`, `groups`, `check_next` | Warnings. `check_next`: repair the file system next |

The kinds of `steps` of the repairs: "table", "gpt_from_main", "gpt_from_backup", "boot", "start_code", "mft", "fat_1", "fat_2", "superblock", "undo" and "check".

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
   A partition that is there keeps its place, its ID and its name, and its type when the type fits the new file system. A type that does not fit changes to the one of
   the source or to the usual one (`disk/src/write/kinds.rs`): the entry of the GPT or the MBR, or the EBR of a logical partition, in the last writes of the job.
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

Rules of the operations without a source:

12. Each target has its own run. It is a list of stages: the writes, a flush, and a read of the same ranges past the cache. The next stage starts only when the read is correct.
    The ranges of all stages are in the plan and in the fence. A target that fails leaves the others in work. When all fail, the job ends with the error of the first.
13. `edit` writes the copy of the GPT first and then the main table. After a power loss, one of the two is complete, with the old or the new values. The next run of the same
    `edit` accepts two copies that differ only in the values of this `edit`, and completes them. All other damage refuses the run (check `table`). Fields and entries that the program does not know stay.
    On an MBR it writes the sectors of the logical partitions first and sector 0 last. Only single bytes change.
14. `serial` writes the copies first and the main boot sector or superblock last. It changes all copies of the superblock. It refuses an ext file system
    with `metadata_csum` and without `metadata_csum_seed`, with `uninit_bg`, or with `stable_inodes` (check `uuid_sums`).
15. `clear` and `layout` write zeros over the first and the last MiB of the disk, all areas of the old table, the first MiB of each old and new partition, and the second boot sector of an NTFS volume.
    Then they write the FAT32 volumes, and the table last. Other bytes of old files stay on the disk: this is not a safe erase.
16. `format_fat32` makes the old volume invalid first and writes the boot sector last. It corrects the type of the partition: a GPT partition gets the type "basic data" when its type is not
    valid for FAT32, and an MBR partition gets 0x0C. The largest volume is 2 TiB with sectors of 512 bytes.
17. `edit`, `serial` and `format_fat32` lock only the volumes that they change. The other volumes of the disk stay in use.
18. The disk of the running system refuses all these operations. The exception is an `edit` of a partition that the system does not use (`Facts::system_parts`).
    It refuses the EFI partition and a change of the active flag, and all of them when the facts do not tell what the system uses.

Rules of the repairs:

19. A repair writes only the sectors that differ. A repair of a good part has no writes, and the plan refuses it (check `good`).
20. A repair has a proof in another place before it writes: the MFT or its mirror, the FAT, the size of each file and its chain, the root folder, or a checksum. Without the proof it refuses.
21. The undo file is on its own disk, saved, before the first write. When the file cannot be made, nothing changes. After a power loss each sector has the old or the new bytes, and `undo` accepts both.
22. `undo` writes only when each sector has the bytes of the repair or the old ones. A later change of one sector refuses all of it.
23. `gpt_repair` writes the damaged copy first. It refuses a disk with an MBR that has partitions, and a disk with one file system from its first sector: their GPT is an old one.
24. `table_add` needs a file system that starts at `start` and is not longer than `length`. It adds no logical partition. Without `type`, the type is the usual one of the file system. A disk
    without a table gets a GPT when there is room for it, or an MBR when `type` is a number. The first 440 bytes of sector 0 stay.
25. `ext4_super` keeps each part that is good, because a copy is as old as the format. A superblock from a copy has the state "has errors", so the system checks the volume before it
    writes. A descriptor from a copy loses the marks "not in use yet", because the program cannot know them.
26. `boot_repair` from "values" gives a new serial number and no start code. It finds the MFT only at the places that the format of Windows uses.
27. All repairs refuse the disk of the running system, and lock the volume (`gpt_repair` and `undo` of a table: all volumes of the disk).

## The session

Conqueror does not start the writer. `ConquerorAdmin.exe` does, in the session of `disks-read-protocol.md` (`src/plat/win/disks_writer.c`). Two operations of the session go to it.
Both need administrator rights. The session does not have the operations without a source yet.

| `op` | `args` | `done` |
|---|---|---|
| `write_plan` | An operation without a source has `op`, `targets` and the members of the section "Operations without a source". They go to the writer as they are, and `from_table` is the full path of the file. The others have `op`, `source`, `targets`, and as options `volumes`, `parts`, `grow`, `options`. A disk is the identity of `disks-read-protocol.md`, not a path. A saved table is the full path of its file: `{"table": "C:\\t.json"}` | `write` (the number of the plan), `can_apply`, `battery` (the percent when it is too low, else -1), `plan` (the event `plan` of the writer) |
| `write_apply` | `write`: the number of the last plan | `seconds`, `result` (the event `done` of the writer) |

1. The helper finds each disk again by its identity, and makes the paths and the `expect` of the request itself. A request with a path of a disk is not valid.
2. A plan is good for one apply. A new plan replaces the old one.
3. The helper compares the SHA-256 of the program before each start.
4. `read_stop`, `pause` and `resume` go to the writer. The helper never ends the process by force.
5. After a good apply, NTFS volumes that are smaller than their partition grow to its size. A failure there is a `warning`, because the copy itself is good.

## Tests without a disk

A build with the cargo feature `devtools` (CMake: only with `CONQUEROR_DEV_TOOLS`) accepts a path to a usual file as a disk, with `sector` from
the request, only when the program has no administrator rights. The model of such a disk is "file" and its serial number is the file name. The
tests of the engine use disks in memory that fail, lie or lose writes (`disk/tests/write_common/`).
