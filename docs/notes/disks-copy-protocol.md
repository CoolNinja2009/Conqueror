# Protocol of the safe copy, version 1

`ConquerorDisk copy --jobs <folder>` copies files with a check of each file (docs/plans/m24-disk-suite.md, group C). It works only through the
file system, and it never opens a disk. It has the rights of Conqueror, and `ConquerorAdmin.exe` never starts it. The line format, `ready`,
`read`, `read_stop`, the events and the error codes are those of `disks-read-protocol.md`. `--jobs` is the folder that keeps the jobs
(`<state folder>/copies`). One process at a time uses it: a lock file `lock` in the folder is open without sharing. A second process answers
each request with `busy`.

A request line can be 4 MiB, because a selection of thousands of files is one `sources` list. At most 32 requests run at the same time, and the
next one gets `busy`. An argument that an operation does not know gives `protocol`.

## Rules for the safety of files

1. A copy goes to a new file `.cq-<job>-<n>.part` in the target folder. The final name comes last, with one rename. A stop, a crash or a full
   disk leaves the old file with that name as it was.
2. The program never writes to a source and never follows a link out of a source.
3. A rename replaces a file only when the conflict rule of the job says so, and only when the target file is still the one of the plan (size and
   time). A file that came after the plan makes the item fail with `changed`.
4. A move removes a source file only after the check of all its targets, and only when its size and time are those from before the read. A move
   always has the check `read_back`. A move removes a folder only when it is empty.
5. The program deletes no file of a target. A mirror gives the list, and Conqueror moves those files to the Recycle Bin after the copy. The
   plan can be old then, so the end of a mirror run examines each item of the list again (below).
6. "Copied" and "Checked" are two results. A file is `checked` only after a read of the target past the cache of the system.
7. One file or one target that fails does not stop the others. All failures are in the log.
8. A target inside a source, a source inside its own target place, and the same file as source and target are errors of the plan.

## Files of a job

`<jobs>/<job>/` has the files of one job. `<job>` is 16 hexadecimal digits. Each line of a `.jsonl` file is complete or ignored.

| File | Content |
|---|---|
| `job.json` | The request, the state and the totals. A new version replaces it with a rename |
| `plan.jsonl` | One line for each item, in the order of the work |
| `log.jsonl` | One line for each step that is complete: item, target, state, hash, bytes, time, error. Flushed at least each second |

States of a job: `planned`, `running`, `paused`, `interrupted` (the process ended), `stopped`, `done`. A `running` job without a process is
`interrupted`.

## Operations

| `op` | `args` | `row` | `done` |
|---|---|---|---|
| `copy_plan` | the request, below | problems: `problem`, `level` ("error", "warning"), `path`, `text` | `job` (null: the plan can't start), `files`, `folders`, `bytes`, `same`, `conflicts`, `deletes` (files and links), `delete_folders`, `delete_bytes`, `errors`, `targets`: a list of {`path`, `free`, `needs`, `fs`, `disk`, `removable`} |
| `copy_run` | `job`, `limit` (bytes for each second, 0: none), `retry` (only the items that failed), `shadow` (a list of {`volume`, `path`}) | each failure: `n`, `path`, `target`, `code`, `text`; and at the end of a target: `target`, `failed` | `copied`, `checked`, `bytes`, `skipped` (files that nothing wrote), `same` (those of `skipped` that each target has already), `failed` (files and folders), `in_use` (failures because a program uses the file), `deletes` (items that the run confirmed), `kept` (items of the list that stay), `seconds` |
| `copy_jobs` | | `job`, `title`, `mode`, `state`, `sources`, `targets`, `request`, `files`, `bytes`, `done_files`, `done_bytes`, `failed`, `in_use` (the failed files with the code `in_use`), `deletes`, `made`, `ended` (Unix ms), `eject`, `check`, `hash_file`; then for a long list: `job`, `list`, `values` | `count` |
| `copy_items` | `job`, `from`, `count` (at most 1000), `show` ("all", "failed", "conflict", "same", "delete", "remove") | `n`, `kind` ("file", "folder", "link", "delete"), `path`, `to`, `size`, `time`, `action` ("copy", "replace", "keep_both", "skip", "same", "delete", "link"), `state` ("", "copied", "checked", "failed", "deleted"), `code`, `hash`, `folder` | `total` |
| `copy_deleted` | `job`, `items`: a list of {`n`, `ok`, `text`} | | `count`. Conqueror tells which files of a mirror went to the Recycle Bin |
| `copy_report` | `job`, `format` ("html", "csv", "text"), `file` | | `file`. It never replaces a file |
| `copy_forget` | `job` | | `parts`: the number of `.part` files that it removed. A running job gives `busy` |
| `hash_make` | `folder`, `file`, `algorithm` | `path`, `code`, `text` for each failure | `files`, `bytes`, `failed` |
| `hash_check` | `file`, `folder` (default: the folder of the file) | `path`, `state` ("different", "missing", "failed", "new"), `text` | `same`, `different`, `missing`, `failed`, `new`, `bytes` |

- `files` of a plan and of a job counts only the files that a target gets. A file that each target has already is in `same`.
- `copy_jobs`: a job that runs in this process has the state "running", "waiting" or "paused".
- `copy_jobs`: `request` is the request of the plan without `sources` and `targets`. A row stays below 64 KiB: a long list of `sources`,
  `include` or `exclude` has its first part in the row. Each next part is a row with `job`, `list` (the name) and `values`, after the row of the job.
- `copy_items` gives one row for each item, also with more than one target. `state` is "failed" when one target failed, and "checked" when each
  target that gets the file has a checked copy. `action` and `to` are those of the first target that gets the file. `time` is Unix ms.
- `progress` of a run: `phase` ("waiting", "copy", "check", "paused"), `done`, `total` (bytes; the check counts as bytes too), `rate`, and also `files`,
  `file` (the path that is in work), `left_ms` (0: not known), `limited`: the target that is the slowest one, or null.
- `{"v":1,"id":7,"req":"read_say","word":"pause"}` talks to a running `copy_run`. Words: `pause`, `resume`, `first` (put a waiting job at the front),
  `limit` with a member `value`.
- `read_stop` stops a run after the block in work. The job is `stopped`, and a later `copy_run` continues it.

The operations `backup_...` of the same program are in `disks-backup-protocol.md`.

## Overwrite of files and free space

These operations change files on purpose. The rules 1 to 5 above are for copies. They make no job for `copy_jobs`. `read_stop` stops them, and `read_say` with `pause`
and `resume` works. The code is in `wipe_files.rs` and `wipe_free.rs`, and the tests are in `disk/tests/wipe.rs`.

| `op` | `args` | `row` | `done` |
|---|---|---|---|
| `wipe_plan` | `paths` (a list), `method` ("zeros", "random"), `passes` (1 to 7), `links` ("skip", "all"), `delete_anyway` | `path`, `problem`, and `text` or (refused) `why` | `plan`, `can_run`, `files`, `folders`, `links`, `bytes`, `delete_only`, `skipped`, `refused`, `hard_links`, `not_in_place`, `errors`, `method`, `passes` |
| `wipe_files` | the same, and `plan` | `path`, `problem` (a code), `text`, `partial` | `result`, `files`, `folders`, `links`, `delete_only`, `skipped`, `folders_left`, `errors`, `written`, `method`, `passes`, `seconds` |
| `wipe_free` | `root`, `method`, `limit` (the most bytes, for tests) | | `result`, `root`, `method`, `system`, `written`, `files`, `small`, `free` (before), `left`, `limited`, `removed`, `folder`, `failed`, `seconds` |

Defaults: `method` "zeros", `passes` 1, `links` "skip", `delete_anyway` false. `result` is "complete", "stopped" or "not_complete".

`wipe_plan` and `wipe_files`:

1. The plan only reads. `wipe_files` makes the plan again, and another value gives `changed`. It also examines the ID, the size and the time of each file after the open.
2. `problem` "refused" stops all of the work, and `wipe_files` gives the error `refused`. `why` is "root" (the root of a drive or of another volume, and on Linux each mount point) or "system": the Windows folder, Program
   Files and all in them, a user profile, the application data folders, the jobs folder, the folder of the program, and each folder that contains one of these. Linux has its own list. A path through
   a junction or a short name is compared as the real path.
3. A link or a junction in the list or in a folder goes. Its target stays.
4. "hard_link": the file has names outside of the list. With "skip" the file stays. With "all" the data goes, and the other names stay as empty files. A name that is new after
   the plan is the problem "changed", and the file stays.
5. "not_in_place": the new data would go to another place of the disk. This is for compressed (also `compact /exe`), sparse, encrypted (EFS), deduplicated and cloud files, seeds, and all files on
   ReFS, btrfs, ZFS, bcachefs and F2FS. The file stays, or it is only deleted with `delete_anyway` (`delete_only`).
6. For each file: the passes with a flush after each one, also over its data streams and to the end of the last cluster, then the size 0, a flush, a random name, and the delete.
7. After a write error or a stop the file stays. `partial` tells that a part of its data is overwritten.
8. A row is for one problem, at most 1000 for each kind. The counts are complete. `progress` has the phases "scan", "waiting", "wipe" and "paused".

The program can't reach old copies of the data: shadow copies, File History, the NTFS journal, and moved blocks of an SSD. The text for the user must tell it.

`wipe_free`:

1. It writes files into the folder `Conqueror wipe of free space <id>` in `root`, and removes them at the end, also after a stop or a failure. When it can't, `removed` is false and `folder` has the path.
2. A record `wipe-<id>.json` in the jobs folder exists before the folder. After a crash, the first operation of the next start removes the folder. It removes only files with its own names, and only on the
   volume with the same serial number. The record stays while the drive is away.
3. The last 100 MB stay free until the end. Then smaller pieces fill the rest. On NTFS small files also fill free records of the MFT, at most 200,000.
4. The volume of the running system and the volume of the jobs folder (`system`: true) always keep 1 GB free, and get no small files. A btrfs subvolume or
   a ZFS dataset that shares its free space with one of these is such a volume too. With less free space the error is `full`.
5. When zeros take no space, because the volume compresses them, the program changes to random data. A network share or a file system in memory gives `remote`.
6. When a quota or the reserve of the file system (ext4: 5%) keeps more than 100 MB from the program, `result` is "not_complete" and `failed` has the code `kept`.
7. `progress` has the phases "waiting", "fill", "last", "small", "remove" and "paused".

## The source and the list of a mirror

- The plan keeps a mark of each source: its volume and the ID of the file or folder. A run and a continue work only with the same source.
  When another drive, file or folder has the path, the items of that source fail with `gone`. A file system that gives a file a new number at
  each mount (FAT on Linux, a share) has the check of the volume only.
- The volume of an ID and of a mark is the volume GUID path and the serial number (Windows), or the device number and the UUID of the file
  system (Linux). A clone of a drive has the same serial number. An ID of 0 or of all ones is unknown. ReFS gives its IDs through `FileIdInfo`.
- In the modes `card` and `move`, an item whose size or time is not the one of the plan fails with `changed`.
- A name of a target that exists is examined: when it is the short name (8.3) of another file, the item takes the next free name. A folder
  that would go into another folder through a short name fails with `name`.
- At the end of a mirror run without a failure, the engine examines each item of the list of deletes: each source is there and is the one of
  the plan, no source has the name, and the target item is the one of the plan. `copy_items` with `show` "remove" gives only these items.
  Conqueror removes only these. A run with a failure confirms none.
- A folder that is only in the target is not one item: the list has each file below it, then the folders, the deepest one first. Conqueror
  removes a folder only when it is empty. A folder that holds something that the filters leave out is not on the list.
- A source folder that can't be read is a failure of that folder, in `run` and in `jobs`. A mirror then removes nothing.
- `copy_forget` of a move that did not end gives a source that has the name `.cq-<job>-<n>.moved` its own name first. When a source or its
  drive is away (`gone`), a new file has the name (`changed`), or the rename fails, it returns an error and the job stays.

## Problems of a plan

- A problem that stops the whole plan is an `error` row, and `done.job` is null. Nothing stays in the jobs folder. These are: an overlap of source
  and target, a target that is not there and can't be made, not enough space on one of the targets, and no readable source. For not enough space
  the user removes the target or picks fewer files.
- A problem of single files is an `error` row too: too large for the target, a name that the target does not permit, a file that can't be read.
  These files get the `action` "skip" with their `code`, `errors` counts them, and `job` is there: the others can go. A run counts them as failed.
- A name that is not valid Unicode (a lone surrogate on Windows, other bytes on Linux) can't go through JSON without a change. Such an item fails
  with the code `name`, and the path in the row shows U+FFFD.
- At most 200 problem rows come. Then one row with `problem` "more" tells the count of the others.

## The request of a plan

| Member | Values | Default |
|---|---|---|
| `title` | text | |
| `sources` | absolute paths of files and folders | |
| `targets` | absolute paths of folders, at most 8. A folder that does not exist is made at the start | |
| `mode` | `copy`, `move`, `changes` (only files with another size or time), `mirror` (`changes`, and a list of deletes), `card` (a camera card) | `copy` |
| `check` | `none`, `write` (hash of the source only), `read_back` | `read_back` |
| `algorithm` | `sha256`, `sha1`, `md5`, `xxh64` | `sha256` |
| `hash_file` | true: write `<title>.<algorithm>` in each target | false |
| `conflict` | `skip`, `replace`, `newer`, `different`, `keep_both` | `skip`; `replace` for `changes` and `mirror`; `keep_both` for `card` |
| `damaged` | `skip` (no target file), `fill` (the parts that can't be read are zeros, and the name gets " (damaged)") | `skip` |
| `permissions` | true: owner and access rights too | false |
| `include`, `exclude` | lists of masks (`*.jpg`, `cache/`) | |
| `min_size`, `max_size`, `after`, `before` | bytes, Unix ms | |
| `card_folders` | a pattern with `{yyyy}`, `{mm}`, `{dd}`, `{camera}` | `{yyyy}-{mm}-{dd}` |
| `eject` | kept for Conqueror | false |

- A file of the target with the same size and time as the source is `same`, and nothing writes it. Only `replace` in the modes `copy` and `move`
  writes it again. A move keeps the source of a `same` item, because no check compared the two.
- `keep_both` gives the new file the first free name "name (2)". A name with the same size and time is `same`, so a second run makes no third file.
- Two sources that would write one name of a target: the second one gets " (2)". Folders with one name come together.
- A conflict rule never replaces a folder or a link, and never replaces a file with a folder or a link. Only `keep_both` gives such an item
  another name. Without it, a file in the place of a folder (or the reverse) is a failure with the code `taken`. A link that points to
  another place is a skip with `skip`, and `taken` with the other rules.
- Masks of `include` and `exclude` compare without case on every system. A mask that ends with `/` is for folders and leaves out the whole tree.
  A mask with a `/` inside is for the path relative to the source, and others are for the name. `include` applies to files only (links too).
  With `include`, sizes or dates, a folder without one wanted file does not come.
- A mirror lists no delete when one of the sources is missing or a folder of a source can't be read.
- A source folder `D:\Photos` goes to `<target>\Photos`. A mirror looks for deletes only below that folder. The root of a drive goes to `<target>\Drive D`.
- `card`: the date is the date of the picture or video in the file (EXIF, TIFF, MP4 and MOV), or else the time of the file. The folders of the card
  (DCIM) go away. Two different files with one name: the second one gets " (2)". The same file, a second time, is `same`. A file with the
  same name, size and time is `same` only when its bytes are the same too.

## The copy of one file

1. Open the source without locks for others. Read it one time in blocks of 1 to 8 MiB, with a hash. All targets get the same blocks, each one
   from its own thread. A target that is slow by more than 64 MiB makes the read wait.
2. After a read error: read again in blocks of 64 KiB, then in sectors, three times each. Then `damaged` decides.
3. Flush each target to its disk. Read it again past the cache (`FILE_FLAG_NO_BUFFERING`, `O_DIRECT`, or `POSIX_FADV_DONTNEED` when the file system has no
   `O_DIRECT`), and compare the hash. A difference removes the part file and copies the file one more time. A second difference is a failure.
4. Give the target the times, the attributes, the alternate data streams or extended attributes, and with `permissions` the rights.
5. Rename. Then write the log line.

- Sparse files stay sparse where the target can do it. Files that are hard links of one file inside the job stay hard links.
- A move on one volume to one target is a rename of each file. It changes no byte, so the file is `checked` without a hash (with `hash_file`
  the hash is made before the rename). Other moves copy, check, and then remove the source.
- Before a move removes a source, it gives the source the name `.cq-<job>-<n>.moved` and examines each target again. When a target is the source
  itself under another path (a share of the same folder, for example), the name comes back. A continued job reads each target again and compares
  the hash before it removes a source.
- When a move can't remove a source that it has to remove (a program holds it, or it changed after the copy), the run gives a failure row and
  counts it in `failed` (and in `in_use`). The state of the copy stays "checked". The plan gives a `warning` row with `problem` "streams" for each
  target that can't keep the extra data of some files.
- A move keeps the source when the target can't keep its alternate data streams or extended attributes, also when a continued run finds
  the copy in its place. The mark of a download
  (`Zone.Identifier`) alone does not keep it.
- A file that was filled after a read error has a name of its own, replaces nothing, and counts as failed. A move keeps the source. A continue
  without `retry` does not read it again.
- A link and a junction are copied as links. A link that the system does not permit is a failure with its reason.
- Continue: a part file of the job is compared with the source from its start. The copy goes on at the first difference, so no part has
  to be believed.
- FAT32 has a limit of 4 GiB minus 1 byte for a file. The plan gives an error for each larger file, and the others go on.
- One disk works for one job at a time. A job that needs a disk of a running job is `waiting`.

The codes of a failure of an item: `in_use`, `denied`, `damaged` (read error), `different` (the check), `full`, `changed`, `name` (the target does
not permit the name), `taken` (another kind of item has the name), `too_large`, `gone`, `io`.
