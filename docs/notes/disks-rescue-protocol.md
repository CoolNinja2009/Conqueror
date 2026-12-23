# Rescue of a damaged disk, version 1

`ConquerorDisk serve` copies a damaged disk or partition into a raw image file (`disk/src/rescue/`). It reads the source only.
`ConquerorDiskWrite restore` puts the image on a new disk later. The line format, the `disk` and `part` objects and the error codes are
those of `disks-read-protocol.md`.

## Files

For the target `<image>` the rescue makes three files in one folder.

| File | Content |
|---|---|
| `<image>` | The raw image, with the length of the source. It has holes where the source has zeros or where nothing is read |
| `<image>.map` | The map, in the text format of the map file of GNU ddrescue. A map and an image of ddrescue work also (`import`) |
| `<image>.cqrescue` | JSON: `v`, `size`, `sector`, `source` (`model`, `serial`, `part`: {`start`, `length`} or null; or `image`: true), `marked` |

The map has the states `?` (not tried), `*` (failed, not trimmed), `/` (not scraped), `-` (bad sector), `+` (read). Its second line has
the current position, the current state (`?` copy, `*` trim, `/` scrape, `-` retry, `+` finished) and the pass. A comment line
`# cq tier N` tells which group of areas was in work. The program writes the map at most each 5 s and at each stop: first the data of
the image goes to the disk, then a new map file gets the name of the old one.

## Requests

All four are reads: `{"v":1,"id":7,"req":"read","op":"rescue","disk":{...},"part":{...},"args":{...}}`. `read_stop` stops them.
`rescue` answers `stopped` after it saved the map. A later `rescue` with the same source and target goes on.

### `rescue`

It needs administrator rights for a real disk. `disk` is the source; `part` is optional and then the image holds only that partition.
For an image file as the source, leave `disk` and `part` out and give `args.image`.

| Member of `args` | Value | Default |
|---|---|---|
| `target` | Absolute path of the image. Necessary | |
| `image` | {`path`, `sector`}: an image file as the source | |
| `import` | true: take a map that has no `.cqrescue` record (a map of ddrescue). Its end must be the size of the source | false |
| `block` | Bytes of one read in the copy passes, whole sectors, at most 16 MiB | 131072 |
| `phases` | "quick" (two copy passes that jump over bad areas), "copy" (also the third pass), "trim", "scrape", "all" (also the retries) | "all" |
| `reverse` | true: each direction is the other one | false |
| `retries` | Passes over the bad sectors, one forward, the next backward. At most 1000 | 1 |
| `max_errors` | The run ends when more reads than this fail in this run | no limit |
| `min_rate` | Bytes for each second. A slower read in the first two passes makes a jump | 0 (off) |
| `max_rate` | Bytes for each second | 0 (off) |
| `timeout_s` | The run ends when no read was good for this many seconds | 0 (off) |
| `max_temp` | Degrees Celsius. At this temperature the run pauses until the disk is 5 degrees cooler | 0 (off) |
| `slow_ms`, `rest_s` | When each read takes `slow_ms` or more for 60 s, the run pauses for `rest_s` seconds | 0 (off), 60 |
| `first` | "used": the used areas of the file systems come before the rest | |
| `only_used` | true: read only the used areas and the files. The rest stays `?` | false |
| `files` | List of folders and files inside a file system of the source, for example `["/Users/Ann/Documents"]`. Their areas come first. At most 1000 | |
| `cells` | 1 to 4096: each second a `row` with a picture of the map | 0 (off) |

The order of the areas is: `files`, then the used areas (with `first` or `only_used`), then the rest (not with `only_used`). Each copy
pass reads all groups one after the other, then the trim, the scrape and the retries do. When a file system cannot be read, a warning
row says so and the rescue goes on without it. With `only_used`, all of such a file system counts as used. A file system that was not
closed correctly (or an NTFS with work in its log) also counts as used in full with `only_used`, because its list of free clusters can be
old.

`read_say` with `word` "pause", "resume" or "limit" (`value`: bytes for each second, 0: no limit) talks to a rescue in work.

### `rescue` events

| Event | Members |
|---|---|
| `progress` with `phase` "files" | `done`, `total`, `rate`: the program reads the list of files |
| `progress` with `phase` "copy", "trim", "scrape", "retry" | `pass`, `tier`, `done` and `total` (bytes read and bytes asked), `rate` (bytes for each second), `left_ms` (0: not known), `at` (position), `rescued`, `bad` (bytes of bad sectors), `failed` (bytes of `*` and `/`), `untried`, `errors` (failed reads of this run) |
| `row` with `area` "state" | `state`: "no_answer" (a read has had no answer for 10 s), "paused", "hot" (with `celsius`), "rest", "running"; `celsius` is else null |
| `row` with `area` "map" | `cells`: one character for each part of the source, its worst state (`-`, `/`, `*`, `?`, `+`) |
| `row` with `area` "warning" | `code` ("file_system", "used", "files", "temperature"), `text` |
| `done` | `ended`, `size`, `rescued`, `bad`, `failed`, `untried`, `asked`, `left` (bytes of `asked` that are not read), `errors`, `seconds`, `target`, `map` |
| `stopped` | After `read_stop`. The map is saved |
| `error` | `code`, `message` |

`ended` is "complete" (all phases are done), "phases" (the `phases` member ended the run), "max_errors", "timeout" or "gone" (the
disk is not there; no sector that it did not answer counts as bad). After each of these, a new `rescue` goes on.

Error codes of this operation: `same_disk` (the image would be on the source disk, the disk of the folder is not known, or the target is
the source file), `exists` (a file with the name of the target has no map), `identity` (the map is for another source, or has no
record and `import` is not set), `damaged` (a bad map or record, or an image that is shorter than its map), `locked` (another rescue
writes this image), `no_space`, `too_large` (FAT32 and 4 GB or more), `io`, `denied`, `protocol`, `unsupported`.

### `rescue_info`

No disk, no rights. `args`: `target`, `cells`. A `row` with `area` "map" (with `cells`), then `done`: `size`, `sector`, `rescued`,
`bad`, `failed`, `untried`, `phase` ("copy", "trim", "scrape", "retry", "finished"), `pass`, `at`, `source` (of the record, or null),
`marked`.

### `rescue_mark`

No disk. `args`: `target`, `on` (true: write the marker, false: remove it), `untried` (true: also into the areas that were not tried;
then the image can lose its holes). The marker is the text `CONQUEROR:UNREAD-SECTOR `, again and again in each sector that is not read.
Events: `progress` with `phase` "mark", then `done`: `bytes`, `marked`. The next `rescue` removes the marker before it reads.

### `rescue_report`

No disk. `args`: `target`. It reads the file systems in the image (and takes each area that is not read as zeros).

| Event | Members |
|---|---|
| `progress` | `phase` "files", `done`, `total` |
| `row` with `area` "file" | `part` (number, 0: the image is one partition), `kind` ("file", "folder", "system"), `path`, `size`, `missing` (bytes not read), `at` (first missing byte in the file) |
| `row` with `area` "warning" | `code` ("file_system", "files"), `part`, `text` |
| `done` | `files` (files with missing bytes), `missing` (their missing bytes), `unread` (bytes not read in the image), `fs` (kinds), `listed` (rows, at most 20,000) |

A file whose record is in an unread sector is not in the list, because the image does not have its name. Show `unread` also.

## What the client must do

- Send `read_stop` and wait for `stopped` before the program ends. A killed process loses at most the last 5 s of work.
- Do not start a disk job that writes to the source disk while a rescue reads it.
- `ConquerorAdmin` sends `read_say` only to its writer now (`disks_reader.c`). To pause a rescue or to change its limit through it,
  it must send the line to `ConquerorDisk` also.

## How the algorithm works

1. Copy pass 1 reads forward in blocks. A failed block gets `*`, and the pass jumps over some bytes. Each next failure doubles the
   jump. A good read sets the jump back.
2. Copy pass 2 does the same backward. Pass 3 reads all that the jumps left, with no jumps.
3. The trim reads each `*` area sector by sector from both ends up to the first bad sector. The middle gets `/`.
4. The scrape reads each `/` sector. A bad one gets `-`.
5. The retries read each `-` sector again, forward and backward in turn.

No sector with `+` is read again. One exception: after 32 failed reads with no good one, the program reads one good sector again. When
that read fails too, the disk is gone, and the last failures do not go into the map.

The reads go past the cache of the system, on a second thread. A read that has no answer cannot be stopped; the program leaves it, and
the run can still end.
