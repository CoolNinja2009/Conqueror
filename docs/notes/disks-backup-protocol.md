# Protocol of the file backups, version 1

These are operations of `ConquerorDisk copy --jobs <folder>` (`disks-copy-protocol.md`): the lines, `read_stop`, `read_say` and the events are the same. The bytes of a store are
in `disks-backup-format.md`. The code is in `disk/src/backup/`. The tests are `disk/tests/backup.rs` and `disk/tests/backup_process.rs`.

## Rules

1. A backup only reads the sources. It never follows a link out of a source.
2. A version is there only when all its packs are on the drive and were read back. A stop, a crash, a full drive or a removed drive leaves the versions before it as they were.
3. A file that can't be read does not stop the run. The version then says `complete` false.
4. A prune never removes the last good version of a name. It removes nothing when it can't read what another version needs.
5. A restore checks each file by its hash before the file gets its name. It never writes through a link, and it does not trust a name of the store.
6. Each failure is a row. A result never says "ok" for a part that nobody read.

## Members that each request has

| Member | Meaning |
|---|---|
| `store` | The absolute path of the folder of the backup |
| `store_id` | Optional: the ID of the store from an earlier `done`. Another store at this place gives `other_store`, and an empty place gives `gone` or `not_store`. Conqueror gives it for each planned run, because another stick can have the same drive letter |
| `password` | Optional text. It goes only through the pipe, and nothing writes it to a file |

A path in a row is text. When a name is not valid Unicode, the row also has `raw`: the bytes in hexadecimal. A request takes a path as text or as `{"raw": "<hex>"}`. A path is
that of the source, for example `D:\Photos\a.jpg`. For a version from Windows, the case and the kind of slash do not matter.

## Operations

| `op` | `args` | `row` | `done` |
|---|---|---|---|
| `backup_run` | `sources`, `filters`, `name`, `full_read`, `limit`, `level`, `shadow` | `level` ("error", "warning"), `code`, `path`, `raw`, `text`, and `count` for `more` | `store_id`, `version`, `files`, `folders`, `links`, `bytes`, `read_files`, `read_bytes`, `same`, `new_bytes`, `stored_bytes`, `failed`, `in_use`, `online`, `complete`, `checked`, `seconds` |
| `backup_list` | `name` | a version, the newest one first | `store_id`, `count`, `encrypted`, `made`, `packs`, `stored`, `free` |
| `backup_browse` | `version`, `path`, `from`, `count` | an item, and `name`, `path`, `raw` | `total`, `path`, `raw`, and the members of the item when `path` is given |
| `backup_versions` | `path`, `name` | an item, and `version`, `made`, `complete`, `name` (of the backup), `state`, `path`, `raw` | `count`, `unread` |
| `backup_problems` | `version`, `from`, `count` | as `backup_run` | `total` |
| `backup_diff` | `a`, `b`, `from`, `count` | `state`, `kind`, `path`, `raw`, `size`, `time`, `size_before`, `time_before` | `total`, `new`, `changed`, `deleted`, `attributes`, `bytes` |
| `backup_restore` | `version`, `paths`, `to`, `conflict`, `limit` | `level` ("error", "warning", "info"), `code`, `path`, `raw`, `to`, `text`, and `count` for `more` | `files`, `folders`, `links`, `bytes`, `same`, `skipped`, `renamed`, `failed`, `checked`, `complete`, `seconds` |
| `backup_check` | `read`, `limit` | `problem`, `version`, `path`, `raw`, `text`, and `count` for `more` | `result`, `versions`, `versions_good`, `packs`, `packs_read`, `blocks`, `bytes`, `bytes_read`, `damaged_blocks`, `missing_blocks`, `files`, `unused`, `marked`, `problems`, `seconds` |
| `backup_prune` | `keep` or `versions`, `name`, `dry`, `limit` | a version, and `action` ("keep", "delete"), `why` | `dry`, `kept`, `deleted`, `freed`, `stored`, `packs_removed`, `written`, `seconds` |
| `backup_repair` | | `problem` ("pack", "version", "lost", "more"), `version`, `path`, `text` | `packs`, `blocks`, `packs_repaired`, `packs_damaged`, `damaged_blocks`, `versions`, `versions_restored`, `versions_lost`, `seconds` |
| `backup_close` | (no member, also not `store`) | | |

- `from` starts at 0, and `count` is at most 1000 (the default).
- A run, a restore and a check give at most 1,000 rows of problems. Then one row `more` has the `count` of the others. `backup_problems` has all problems of a run.
- `path` and `size` numbers are bytes, and times are Unix ms. `seconds` is a number with a fraction.
- `progress` has the members of a copy. `phase`: "waiting", "index", "scan", "read", "check" (a run); "write", "check" (a restore); "index", "read", "versions" (a check);
  "index", "versions", "write" (a prune); and "paused". In "scan", `files` counts up and `total` is 0. `left_ms` 0: not known.
- `read_stop` works at each point, and the answer is `stopped`. One point is too late: when the last pack of a `backup_run` has its name, the record of the version is on the drive. Then the run
  writes the small file of the version and answers `done`. The words `pause`, `resume`, `first` and `limit` of `read_say` work.

### A version in a row

`version` (the ID), `n`, `name`, `made`, `ended`, `machine`, `system`, `engine`, `sources`, `source_count`, `filters`, `full_read`, `shadow`, `files`, `folders`, `links`, `bytes`, `read_files`,
`read_bytes`, `new_bytes`, `stored_bytes`, `failed`, `in_use`, `online`, `complete`, `damaged`. When the file of the version is damaged, only `version`, `n`, `damaged` (true) and `complete`
(false) come. A list of sources above 16 KB has only its first five here, and `filters` is then `{"long": true}`.

### An item in a row

`kind` ("file", "folder", "link"), `size`, `count` (files and links in a folder), `time`, `born`, `attributes`, `hash` (BLAKE3 of a file, or ""), `streams` (number of
streams or extended attributes), and for a link `target`.

## `backup_run`

| Member | Values | Default |
|---|---|---|
| `sources` | A list of absolute paths of files and folders | |
| `filters` | `include`, `exclude`, `min_size`, `max_size`, `after`, `before`, as in a copy | none |
| `name` | The name of this backup, at most 400 bytes. A prune works for each name alone | "" |
| `full_read` | true: read all files, also those that look unchanged | false |
| `limit` | Bytes for each second, 0: none | 0 |
| `level` | zstd, 0 to 19. 0: no compression | 3 |
| `shadow` | A list of {`volume`, `path`}, as in `copy_run`: the bytes come from a shadow copy | none |

- The folder of the store must not exist, or be empty, or have a store. A folder with other files gives `not_store`. So Conqueror makes a folder of its own on a drive.
- A file is not read when the last version with this source has the same size, time of change, time of birth and file ID, and the store still has all its blocks. The size and the ID are not
  enough for a file that was changed less than 3 seconds before the read, so the next run reads it again. A program that sets the old time back after a change hides the change:
  `full_read` finds it.
- `same` is the number of files that nobody had to read. `new_bytes` is the size of the new blocks, and `stored_bytes` is the size that they take.
- `checked` is true when each new pack was read back past the cache of the system. The packs are compared in all cases.
- `complete` is false when `failed` is more than 0. A warning does not change it.

| `code` | Level | Meaning |
|---|---|---|
| `in_use`, `denied`, `gone`, `damaged`, `io` | error | The file or folder could not be read |
| `changed` | error | The file changed two times during its read |
| `loop` | error | A folder contains itself |
| `store` | warning | The store is inside a source and stays out |
| `online` | warning | The bytes are only in the cloud. Nothing loads them. `online` in `done` counts them |
| `special` | warning | A device, a socket or a pipe |
| `more` | warning | `count` more problems |

Errors of the request: `gone` (none of the sources is there, or the drive of the store is away), `inside` (a source is in the store), `sources` (a source comes two times or is in another
one), `not_store`, `other_store`, `password` (missing or wrong), `no_password` (the store has none, but a password came), `busy` (another process changes the store), `full`, `different` (the
drive gives back other bytes than it got, two times), `denied`, `unsupported` (a newer format), `damaged`, `protocol`.

## `backup_versions`, `backup_diff`

- `backup_versions` gives only the versions in which the item is another one than before: `state` "new", "changed" or "deleted", the newest one first. A row "deleted" has only `path`, `version`,
  `made`, `complete`, `name` and `state`. A version without this source says nothing. `unread` counts the versions that are damaged here.
- `backup_diff` compares `a` (before) with `b` (after). `state`: "new", "changed", "deleted", or "attributes" (the same bytes, but another time or attribute). A new or deleted folder gives a row for each item in it.
  `bytes` is the size of the new and changed files. The first page and each later page cost the same work.

## `backup_restore`

- `paths`: null for all of the version, or a list of items. An item inside another item of the list comes one time.
- `to`: a folder. An item goes to `<to>\<name>`, and the root of a drive goes to `<to>\Drive D`. Null: the old place. A version of another system needs `to`.
- `conflict`: `keep_both` (default: "name (2)"), `skip`, `replace`, `newer` (only when the version has the newer time), `different` (only another size or time). A file with the same size and time is
  `same`, and only `replace` writes it again. A rule never replaces a folder or a link: such an item fails with `taken`, but `keep_both` gives it another name. Folders with one name come together.
- Each file goes to `.cq-r<id>-<n>.part` in its folder. After the flush, a read past the cache and the comparison of the hash it gets its name. `checked` is false when a drive can't read past the cache.
- After a crash, the first request that uses the jobs folder (for example `copy_jobs`) removes the part files.
- Times, attributes, streams and links come back. Extra data that the target can't keep is a warning `extra`. `renamed` is a row with the level "info", and `to` has the new path.
- `complete` is that of the version. `failed` 0 and `complete` false together mean: all that the version has is there, but the version itself has missing files.
- Other codes: `gone` (not in the version), `damaged` (in the store), `name` (the target can't have this name), `too_large`, `full`, `changed` (the file in the target changed at this moment), `inside` (the target is in
  the store), `unsupported`.

## `backup_check`

- `read`: "index" (default: each version, each folder list, and that each block and pack is there), "all" (also each byte of each pack), or a number from 1 to 100: a random part of the packs in percent.
- `result`: "ok"; "repair": all files of all versions are good, but the store has damage that `backup_repair` puts in order; "damaged": `files` counts the lost items. With "index" or a part of the
  packs, "ok" says only that nothing is missing. A store that has lists of versions but not their files is "repair" too, because `backup_repair` makes the files again. The text for the user must tell it, and `bytes_read` has the size of the part.
  A stop of `backup_run` never leaves a store that is "repair". A crash or a failure of the drive between the last pack and the file of the version can.
- `problem`: "file" and "folder" (an item of `version`), "version" (its file is damaged), "pack" and "list" (`path` is the pack), "weak" (wrong bytes at the first read, correct bytes at the second one), "more".
- The check notes damaged blocks in the store. Then the next `backup_run` reads the files with these blocks again, and the versions are good again when a source still has the bytes.
  `marked` false: the drive is read-only, so the store has no note.
- `unused`: bytes that no version needs. A prune frees them.

## `backup_prune`

- `keep`: {`last`, `days`, `weeks`, `months`, `years`}. Each number keeps that many versions: the last ones, and the newest one of each of the last days, weeks (from Monday), months and years that have a
  version. The local time of this PC decides. A day with a complete version keeps the newest complete one. An empty `keep` gives `protocol`.
- `versions`: a list of IDs that go. Exactly one of `keep` and `versions` is necessary. `name`: the rule is for this name only.
- A rule removes only versions that this PC made. Two PCs can save to one store with the same name, and each one has its own last good version. A version of another PC, or of this PC before it got a
  new name, has the `why` "other". It goes only when `versions` names it.
- `why` of a version that stays: "newest", "last", "day", "week", "month", "year", "good" (the last version of its name that is complete and has all its blocks), "other" (the request is not about it), "damaged". An
  ID in `versions` that has "good" stays too. An ID with "damaged" goes. Repair the backup before, because a repair can make this version good again.
- When no version of a name has all its blocks, each one stays.
- `dry`: nothing changes, and `freed` and `stored` are an estimate.
- A pack with less than 80% used bytes, with damage, or with the record of an old version is written again. Many small packs come together. The new packs are checked before an old one goes. So the drive needs up to the size of `written` as free space.
- `damaged`: a version that stays has a list that can't be read. Nothing was removed.

## `backup_repair`

It makes the head, the index and the files of the versions again from the packs, and writes the good blocks of damaged packs into new packs. The damaged packs stay as `.bad` until the next prune. It can't bring back
a lost block: `backup_run` does that. A row "lost" is a version whose record is not in the packs.

## `backup_close`

A read keeps the store open: the index in memory, and up to 16 packs. Conqueror sends `backup_close` when the view closes and before it ejects the drive.

## What a backup does not have

- The owner and the access rights (Linux: the numbers of the user and group are in the store, but a restore does not set them). The last access.
- The bits for set-user-ID and set-group-ID do not come back.
- Hard links: each name comes back as a file of its own. The store has the bytes one time.
- A file with EFS encryption is in the store as readable data. Use a password for the store.
- A file that a program holds needs a shadow copy. Without one, two files of one program can be from different moments.

## Measured use

A PC with 16 threads and an NVMe SSD, with Windows Defender on. 100,000 files with 320 MB in 1,011 folders:

| Work | Time |
|---|---|
| The first version | 13 to 28 s |
| A second version without a change | 3 to 6 s |
| A version with `full_read` | 11 to 19 s |
| `backup_check`, "index" and "all" | 0.3 s and 0.6 s |
| A restore of all files | 185 to 260 s. Most of it is the wait at the open of each new file for its read-back. The probable cause is the virus scan: files with equal bytes open three times faster in a test program |

The most memory of all this was 142 MiB. An index of three million blocks (2 TB of large files and one million small files) takes 161 MiB in memory, 263 MiB at most while it loads. A run also keeps the IDs of its new
blocks, about 50 to 80 bytes for each one (calculated), and all names of one folder at a time. So a first backup of one million files and 2 TB needs less than 700 MiB. This last number is calculated, not measured.
