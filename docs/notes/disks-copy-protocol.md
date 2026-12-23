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
5. The program deletes no file of a target. A mirror gives the list, and Conqueror moves those files to the Recycle Bin after the copy.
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
| `copy_plan` | the request, below | problems: `problem`, `level` ("error", "warning"), `path`, `text` | `job` (null: the plan can't start), `files`, `folders`, `bytes`, `same`, `conflicts`, `deletes`, `delete_bytes`, `errors`, `targets`: a list of {`path`, `free`, `needs`, `fs`, `disk`, `removable`} |
| `copy_run` | `job`, `limit` (bytes for each second, 0: none), `retry` (only the items that failed), `shadow` (a list of {`volume`, `path`}) | each failure: `n`, `path`, `target`, `code`, `text`; and at the end of a target: `target`, `failed` | `copied`, `checked`, `bytes`, `skipped`, `failed`, `in_use` (failures because a program uses the file), `deletes`, `seconds` |
| `copy_jobs` | | `job`, `title`, `mode`, `state`, `sources`, `targets`, `files`, `bytes`, `done_files`, `done_bytes`, `failed`, `in_use` (the failed files with the code `in_use`), `deletes`, `made`, `ended` (Unix ms), `eject`, `check`, `hash_file` | `count` |
| `copy_items` | `job`, `from`, `count` (at most 1000), `show` ("all", "failed", "conflict", "same", "delete") | `n`, `kind` ("file", "folder", "link", "delete"), `path`, `to`, `size`, `time`, `action` ("copy", "replace", "keep_both", "skip", "same", "delete", "link"), `state` ("", "copied", "checked", "failed", "deleted"), `code`, `hash` | `total` |
| `copy_deleted` | `job`, `items`: a list of {`n`, `ok`, `text`} | | `count`. Conqueror tells which files of a mirror went to the Recycle Bin |
| `copy_report` | `job`, `format` ("html", "csv", "text"), `file` | | `file`. It never replaces a file |
| `copy_forget` | `job` | | `parts`: the number of `.part` files that it removed. A running job gives `busy` |
| `hash_make` | `folder`, `file`, `algorithm` | `path`, `code`, `text` for each failure | `files`, `bytes`, `failed` |
| `hash_check` | `file`, `folder` (default: the folder of the file) | `path`, `state` ("different", "missing", "failed", "new"), `text` | `same`, `different`, `missing`, `failed`, `new`, `bytes` |

- `copy_jobs`: a job that runs in this process has the state "running", "waiting" or "paused".
- `copy_items` gives one row for each item, also with more than one target. `state` is "failed" when one target failed, and "checked" when each
  target that gets the file has a checked copy. `action` and `to` are those of the first target that gets the file. `time` is Unix ms.
- `progress` of a run: `phase` ("waiting", "copy", "check", "paused"), `done`, `total` (bytes; the check counts as bytes too), `rate`, and also `files`,
  `file` (the path that is in work), `left_ms` (0: not known), `limited`: the target that is the slowest one, or null.
- `{"v":1,"id":7,"req":"read_say","word":"pause"}` talks to a running `copy_run`. Words: `pause`, `resume`, `first` (put a waiting job at the front),
  `limit` with a member `value`.
- `read_stop` stops a run after the block in work. The job is `stopped`, and a later `copy_run` continues it.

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
| `conflict` | `skip`, `replace`, `newer`, `different`, `keep_both` | `skip`; `replace` for `changes` and `mirror` |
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
- A conflict rule never replaces a folder or a link, and never replaces a file with a folder or a link. Only `keep_both` gives such an item another name.
- Masks of `include` and `exclude` compare without case on every system. A mask that ends with `/` is for folders and leaves out the whole tree.
  A mask with a `/` inside is for the path relative to the source, and others are for the name. `include` applies to files only (links too).
  With `include`, sizes or dates, a folder without one wanted file does not come.
- A mirror lists no delete when one of the sources is missing, or below a folder that can't be read. A folder of the target that holds something
  that the filters leave out is not listed as one item: each of its other files is listed by itself.
- A source folder `D:\Photos` goes to `<target>\Photos`. A mirror looks for deletes only below that folder. The root of a drive goes to `<target>\Drive D`.
- `card`: the date is the date of the picture or video in the file (EXIF, TIFF, MP4 and MOV), or else the time of the file. The folders of the card
  (DCIM) go away. Two different files with one name: the second one gets " (2)". The same file, a second time, is `same`.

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
- A move keeps the source when the target can't keep its alternate data streams or extended attributes. The mark of a download
  (`Zone.Identifier`) alone does not keep it.
- A file that was filled after a read error has a name of its own, replaces nothing, and counts as failed. A move keeps the source. A continue
  without `retry` does not read it again.
- A link and a junction are copied as links. A link that the system does not permit is a failure with its reason.
- Continue: a part file of the job is compared with the source from its start. The copy goes on at the first difference, so no part has
  to be believed.
- FAT32 has a limit of 4 GiB minus 1 byte for a file. The plan gives an error for each larger file, and the others go on.
- One disk works for one job at a time. A job that needs a disk of a running job is `waiting`.

The codes of a failure of an item: `in_use`, `denied`, `damaged` (read error), `different` (the check), `full`, `changed`, `name` (the target does
not permit the name), `too_large`, `gone`, `io`.
