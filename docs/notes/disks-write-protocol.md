# Protocol of the disk writer, version 1

`ConquerorDiskWrite` is a second program of the crate `disk/`. It clones disks, restores images and writes partition tables (docs/plans/m24-disk-suite.md,
groups D and E). It is the only program of the crate with code that writes to a disk. Only `ConquerorAdmin` starts it: on Windows after a
comparison of its SHA-256, as for `partmove.exe`. The rules of `disks-protocol.md` and the safety rules of Milestones 23 and 24 apply.

## One run

`ConquerorDiskWrite` takes no option. It reads one JSON line of at most 4 MiB from its input: the request. More lines on the input are `stop`, `pause` and
`resume`. The end of the input is a stop. It writes events as JSON lines, as in `disks-protocol.md`: `plan`, `progress`, `warning`, `done`, `stopped`, `error`.

`{"v":1,"do":"plan"|"apply","op":...,"source":{...},"targets":[{...}],"parts":[...],"options":{...},"plan":"<hash>"}`

- `do`: `plan` opens nothing for writing. It gives the event `plan` with `steps`, `checks`, `loses_data`, `parts` (the layout that a run makes), `min` (the smallest target)
  and `plan`: the SHA-256 of the canonical plan with the identities. An `apply` makes the plan again and compares: another value gives `identity` or `changed`,
  and it writes nothing.
- `source`: {`path`, `expect`} for a disk, or {`image`} with an image object of `disks-image-protocol.md`. `volumes` is optional: a list of {`number`, `path`}. The content
  of the partition `number` then comes from `path`: a shadow copy, or a file system that the caller locked.
- `targets`: a list of {`path`, `expect`}. `expect` has `serial`, `model`, `size`, `sector`, `guid`, `style`, and `layout`: the SHA-256 of the table areas of the disk
  as the caller read them. All members must agree with the open handle.
- `parts`: a list of {`from` (partition number of the source), `start`, `length`}, in bytes of the target. Without `parts` the layout is the one of the
  source, with an alignment of 1 MiB. `grow`: the number of the partition that gets the rest.

| `op` | Work | `options` |
|---|---|---|
| `clone` | The disk or the chosen partitions to one or more targets | `mode` ("used", "all"), `new_ids`, `check`, `delta`, `start_files`, `skip_bad` |
| `clone_part` | One partition into a partition or into free space of the target. The rest of the target stays as it is | the same |
| `restore` | An image of a disk to a disk | the same |
| `restore_part` | One partition of an image into a partition or into free space | the same |
| `table_write` | A saved table (`table_save` of the reader) to a disk | `check` |
| `compare` | Reads the source and the targets, writes nothing | `mode` |

## Rules

1. The order of a run with a full disk as the target: (a) all checks with the open handles; (b) the lock and the dismount of each volume of the target;
   (c) the first and the last MiB of the target become zeros, and the system forgets the old layout; (d) the content of the partitions; (e) flush;
   (f) the check: a read of the target past the cache, block by block, against the hashes from the read of the source; (g) the changed boot sectors and the
   table, the main header last; (h) flush, a read of the table, and the system reads the layout again. A stop before (g) leaves a disk without
   a table, never a disk that looks complete.
2. `clone_part` and `restore_part` write only inside the range of the target partition, and one table entry when the partition is new. The writer has
   a fence: a list of the ranges that the plan permits. A write outside of it is a fault of the program: it does not go to the disk, and the job ends with `engine`.
3. The program refuses: a target that is the source, the disk of the running system or a disk with its page file; two targets with the same path; a target with an
   identity that is not unique; a disk with a table that it does not understand as the source of `used`; a target sector size that is not the one of the source.
4. A source is open for reading only. A source partition with a mounted file system needs `volumes` or a lock. Without both, the plan has a check with `fail`.
5. `used` copies the blocks that the file system uses, and all blocks of a partition with an unknown file system. The other blocks of the target stay as they are, or
   become zeros with `clean`.
6. `delta`: read the block of the target too, and write only when it is different. This is how a stopped clone continues: the source can have changed
   meanwhile, and the result is correct also then. No journal is necessary.
7. A partition that becomes larger: the file system grows after the clone, with the functions of the system (the caller does this). A partition that becomes smaller: `min`
   is the limit. For NTFS, the writer moves the clusters behind the new end during the copy, only in the target (`ntfs_fit.rs`). For FAT and exFAT, the last used
   cluster is the limit. For ext2, ext3 and ext4, `resize2fs` of the caller. Other file systems keep their size.
8. `new_ids`: a new disk GUID (or MBR signature), new partition GUIDs, and new serial numbers of NTFS, FAT and exFAT volumes. When `start_files` is true, the
   writer also puts the new values into the BCD store of the clone. Without it, a system disk keeps its values, and the check `same_ids` warns that both
   disks cannot be connected at the same time.
9. A bad block of the source: `read` ends the job, or with `skip_bad` the block of the target becomes zeros and it is in the list `bad`. The result is then
   not "checked" for this range.
10. More than one target: one read of the source, one writer for each target. A target that fails leaves the others in work.
11. The result says "written" and "checked" as two things.

## Tests without a disk

A build with `CONQUEROR_DEV_TOOLS` accepts a path to a usual file as a disk, with `sector` from the request, only when the program has no administrator
rights. The tests use a layer over the file that counts, delays, fails or loses writes.
