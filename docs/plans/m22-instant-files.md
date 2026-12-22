# M22: instant files

A copy shows all its files in the target folder in a moment. Any program can open them at once, and the bytes follow.
The reasons, the prior art and the first measurements are in `docs/notes/instant-files.md`.

## What the user gets

1. The user pastes a folder from a card or a slow drive.
2. All names, sizes and dates are in the target folder in about one second.
3. The user opens a video that is not there yet. The program waits only for the parts that it reads.
4. The panel shows "Ready to use" and the progress. It tells when the drive can go.
5. At the end, only ordinary files are left. Nothing of the mechanism stays.

## Scope of version 1

- Copy only. A move deletes its source, so a move stays an ordinary transfer.
- Only copies where no name is in the target. A copy with conflicts stays an ordinary transfer.
- Only copies where the user gains time (`instant_worth`): 32 MB or 500 files from a removable or network drive, 1 GB
  or 5,000 files from a fixed drive.
- Each problem before the start makes an ordinary copy without a message. The user never has to know why.

## Parts

| Part | File | Job |
|---|---|---|
| Engine | `src/instant.c`, `src/instant.h` | Scan, job file, order of the work, source reads, retries, stop, resume. Portable C11 |
| System interface | `src/plat/plat_instant.h` | Shows items without bytes, asks for bytes, makes ordinary files at the end |
| Windows | `src/plat/win/instant.c` | Cloud Files API on NTFS. No administrator rights, no own driver |
| Linux | `src/plat/linux/instant.c` | FUSE over the new folder. No root rights (`fusermount3`) |
| Helper | `src/instant_helper.c` | `ConquerorInstant`: one process for each state folder. It lives on when Conqueror closes |
| UI | `src/ui_instant.c` | The start from Paste and drop, the panel rows, the end of a job |

A system without a backend says `PLAT_ERR_NOT_SUPPORTED`, and the copy is an ordinary copy.

## A job

Conqueror scans the sources on a worker thread and writes `<state folder>/instant/<id>/job`. It then starts the helper.
The two processes talk only through small files in the job folder (`src/instant.h` lists them). There is no server and no
socket. This gives three properties: Conqueror can close, the helper can crash, and the computer can restart. In each
case the next helper reads the folder and continues. While a job is not complete, the helper starts at sign-in.

The states are: starting, copying (with the variants no source, no target and disk full), finishing, done, stopped and
refused.

### Order of the work

1. Requests of a program that waits.
2. Files that a program asked for.
3. All other files, in the order of the folders. Four threads do small files. Files of 8 MB or more go one at a time.

### Safety rules

1. The engine never changes a source.
2. Windows deletes items without bytes when their folder stops to be a sync root. So `plat_instant_settle` walks the
   folder first and refuses while one such item is left.
3. The helper compares the size and the time of a source at its open and at its last read. A new version of the source
   starts the copy of that file again.
4. An error of a source counts only when its volume is still there with the same identity. A drive that is away makes the
   job wait.
5. A new job never starts in or above a cloud folder, or in the folder of a different job.
6. A stop keeps the complete files. A file that a program changed is made complete first.
7. The Mark of the Web is on each file that a program can run before the job says that it is ready.

## Decisions

- Loose files make the target folder itself the root. New folders are each a root of their own, so that the other items
  of the target stay out of the job.
- `created` of a new file is the time of the copy, and `written` is the time of the source, as in Explorer.
- A security scan at the open of a large video asks for the full file. The backend refuses this one request, and the
  program then gets the ranges that it reads. This applies only to video and sound files of 64 MB or more. Programs,
  scripts, documents and archives always wait for the scan.
- Undo during a job is a stop and then the ordinary Undo of a copy (Recycle Bin).

## Later

- Seeds (files that Conqueror makes again when a program opens them) can use the same system interface. Its `read` call
  does not say where the bytes come from.
- macOS: File Provider or macFUSE behind the same interface.
- Moves, and jobs from remote locations and archives.

## Tests

`tests/test_instant.c` runs real jobs in a disposable folder: ready at once, reads by a second process, resume after an
end of the helper, a renamed folder, a stop, a changed and a deleted source, and a file that a program keeps open.
`CONQUEROR_INSTANT_LIMIT=<KB per second>` makes the source slow.
