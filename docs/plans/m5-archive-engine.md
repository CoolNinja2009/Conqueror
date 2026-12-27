# Plan: Milestone 5, archive engine

Task (the task list, milestone 5): pinned 7-Zip source built into `7z.dll` by CMake, a worker process with a small
C++ adapter and a narrow C ABI, passwords over the private pipe only; list, test and extract with
`arc_path_check`/`arc_path_inside` before and during writes and a byte limit; create and update through a sibling
temporary archive that is verified before it replaces the original; split volumes staged together.

Sources: PRODUCT_SPEC.md "Bundled archive manager" and the "Archives" row of "Implementation and dependencies";
`docs/notes/7zip.md` (7-Zip 26.06); `src/arcpath.h`; `src/ops.h` (job style); `tools/make_archive_fixture.ps1`;
the work log entries "Archive path safety", "Archive fixture script" and the review of M5 work.

The archive UI (tab, sheets, password prompt, transfer panel, associations, capability table) is the next task. This
task makes the engine and its host API only. No UI file changes.

## Design

### Layers

1. **7z.dll** (7-Zip 26.06, bundle `Format7zF`, unchanged source). It is loaded only by the worker.
2. **Adapter** `src/arc/adapter.cpp` (C++, the only C++ file). It implements the 7-Zip callback interfaces and
   streams, and translates them to the C ABI in `src/arc/arc7.h`. It holds no policy: no path checks, no file
   names, no conflict rules. It does not open files except through handles and callbacks that the C side gives.
3. **Engine** `src/arc/engine.h`, `src/arc/engine.c` (C). All policy: format choice, path checks, conflicts,
   byte limit, temporary outputs, verification, publication and the recovery journal. It calls only `arc7.h`.
4. **Worker** `ConquerorArc.exe` (`src/arc/worker.c`, C). It reads one request from the private pipe, runs it
   through the engine, sends events, and exits. One worker for each job.
5. **Host API** `src/arc.h`, `src/arc.c` (C, in `splorer_core`). It starts the worker, owns the pipes, keeps the
   job state, and has the same style as `ops.h`: a job object with `owner` and `wake`, polling for progress,
   questions and the result. The UI task uses only this API.

### Narrow C ABI (`src/arc/arc7.h`)

Keep it small. Proposed functions (the coder can change names, not the scope):

- `arc7_load(const wchar_t *dll_path)`: `LoadLibraryExW` with `LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
  LOAD_LIBRARY_SEARCH_SYSTEM32`, and `GetProcAddress` for `CreateObject`, `GetNumberOfFormats`,
  `GetHandlerProperty2`. Reads the format table once (name, class ID, extensions, `kUpdate`, signature).
- `arc7_open(stream, format_index, const Arc7Callbacks *cb, Arc7 **out)`: the C side supplies the input as a
  read/seek/size callback set (so the adapter never opens a path). The callbacks include `password` (asked on
  demand), `volume` (open a sibling volume by leaf name; the C side checks the name) and `progress` (returns
  false to cancel, mapped to `E_ABORT`).
- `arc7_count`, `arc7_item(index, Arc7Item *)`: path (UTF-16 copy), is_dir, size, pack size, mtime, attrib,
  posix mode, encrypted, link target present (`kpidSymLink`/`kpidHardLink`), alt stream, anti item, error flags.
  `arc7_info`: format, error and warning flags, volume count, header encryption.
- `arc7_extract(arc, sorted indices or all, test, const Arc7ExtractCallbacks *)`: `begin(index, mode)` returns
  a C write sink or none, `write(sink, data, len)` returns false to stop, `end(index, op_result)`.
- `arc7_update(arc or NULL for a new archive, format_index, const Arc7Prop *props, count, out sink with seek and
  set size, volume sizes, const Arc7UpdateCallbacks *)`: per output item `info(i, &new_data, &new_props,
  &old_index)`, `prop(i, id, value)`, `open_source(i)` returns a C read sink or skip, `password2`.
- `arc7_close`. Every string crosses the ABI as a copy. The adapter frees all `PROPVARIANT` and `BSTR` values.

Adapter notes: include `CPP/Common/MyInitGuid.h` first in `adapter.cpp`, then the interface headers from the
fetched source (`CPP/7zip/Archive/IArchive.h`, `IPassword.h`, `IStream.h`, `PropID.h`). Use the headers only; do
not compile 7-Zip `.cpp` files into Conqueror. Write the `IUnknown` reference counts by hand. For an update of an
existing archive, query `IOutArchive` on the same opened `IInArchive` object (note, "Creating and updating" 2).
Progress calls can come from other threads: the cancel flag and the byte counters are atomic.

### Operations (engine)

**Open and list.** Open the archive with `FILE_SHARE_READ` only (no write or delete sharing) for the duration of
the job. Choose the format by extension, then by the signatures from `GetHandlerProperty2`. A name `x.ext.001` is
read through a concatenated stream of `x.ext.001`, `.002`, ... (all consecutive siblings that exist). The
`volume` callback for format-native volumes (ZIP `.z01`, RAR `.partN.rar`) accepts only one leaf name with no
separator, no wildcard and a pass from `arc_path_check`, in the archive's own folder. For each item the engine
runs `arc_path_check` and keeps the result: a list shows refused entries with their reason, it does not hide them.

**Test.** `arc7_extract` with `test = 1`. One result per item.

**Extract.** Inputs: archive, destination root, indices or all, conflict rule (ask, replace, skip, keep both),
byte limit, password.

- Preflight, before any write:
  - Open the root with `FILE_SHARE_READ | FILE_SHARE_WRITE` (no `FILE_SHARE_DELETE`) and keep the handle until the
    end, so nobody can rename or remove the root during the job. Refuse a root that is not a folder.
  - Each selected item goes through `arc_path_check`. Refuse (and report, with the reason): a failed check; a
    link entry (link target present, `FILE_ATTRIBUTE_REPARSE_POINT`, or posix mode `S_IFLNK`); an alt stream;
    an anti item. Links are never made. (The fixture's `unsafe/link.tar` expects `link.txt` refused.)
  - Two selected items that map to the same path without regard to case (`CompareStringOrdinal`, ignore case),
    or a file whose path is a folder prefix of another item, are a conflict inside the job. The conflict rule
    applies to them as to an existing file.
  - Sum of declared sizes greater than the byte limit, or greater than the free space minus a reserve of
    64 MiB: refuse before the start. The byte limit is `min(limit from the host, free space - reserve)`.
- During writes, for each item (in `begin`):
  - Make the parent folders one component at a time. After each `CreateDirectoryW` (or an existing folder),
    call `arc_path_inside(root, partial)`. A false result refuses the item.
  - Write the data to a temporary sibling `<leaf>.conq-<job>-<index>.part` with `CREATE_NEW`. After the create,
    call `arc_path_inside(root, temporary rel)` again: it now resolves the new file by handle.
  - `write` counts the real bytes. When the total is more than the byte limit, stop the job with "limit". Every
    64 MiB, read the free space again; below the reserve, stop the job with "disk full".
  - In `end` with `kOK`: set the modified time and only the read-only, hidden and archive attributes; close;
    check `arc_path_inside` for the parent once more; then `MoveFileExW` to the final name (with
    `MOVEFILE_REPLACE_EXISTING` only when the rule for this item is replace). With any other result, or on
    cancel: delete the temporary file. A final name is never half written.
  - Conflicts with the rule "ask": the engine calls the host's question callback and waits for the answer
    (replace, skip, keep both, cancel; once or for all). Keep both uses the `name (2)` style of `ops.h`.
- Result: per item done, skipped, refused (reason), failed (7-Zip result or Win32 error); totals; partial
  results stay on disk and are reported.
- Wrong password: one result `ARC_WRONG_PASSWORD` for all cases of the note ("Things not confirmed here"): the
  ZIP `kWrongPassword`, a data or CRC error on an encrypted item, and a failed open of an archive with encrypted
  headers after a password was given. The host can ask again and run the job again.

**Create.** Inputs: format (zip, 7z, tar, tar.gz), sources (path and archive path), final path, options (level
Store/Fast/Normal/Ultra as `x` = 0/1/5/9, method, dictionary, threads `mt`, solid `s` for 7z, volume size,
password, header encryption `he` for 7z only). A ZIP with a password always uses `em=AES256` (never ZipCrypto
by default). The engine walks source folders with `FindFirstFileExW`; it does not follow reparse points (it
reports them as skipped).

- If the final file (or any final volume `.001`, `.002`, ...) exists, refuse unless the host says replace. The
  UI asks before the start.
- Write the journal (below), then write the archive to a hidden temporary sibling in the destination folder:
  `<final>.conq-<random>.tmp`, or for volumes `<final>.NNN.conq-<random>.tmp`. All volumes stay temporary until
  all of them pass verification.
- tar.gz: write the tar to a first temporary file, then the gzip of it to a second temporary file; verify both;
  delete the first.
- Verify: open the temporary output with a new handler (for volumes, through a stream that maps the final volume
  names to the temporary names), require no error flags, the planned number of items and the planned paths, and
  `test` all items with the password. Only then publish.
- Publish: set the journal state to "publishing", rename each temporary file to its final name in volume order
  (`MoveFileExW` with `MOVEFILE_WRITE_THROUGH`), then delete the journal.

**Update** (add, rename, delete; zip, 7z, tar only). Refuse with a reason: a format without `kUpdate`, RAR, a
gzip/bzip2/xz single stream (tar.gz included), a split or multi-volume archive, an archive with error or warning
flags, and an archive whose size or modified time is not the value the host listed (it changed since). The host
gives the plan as an output list in 7-Zip terms (note, "Update operations by format"). An encrypted archive asks
for its password to read; new items use the same password and the same encryption settings. Write the output to
a temporary sibling and verify it as for create (the planned item list). Then close the original (release the
handler and its file handle) and publish with `MoveFileExW(temp, original, MOVEFILE_REPLACE_EXISTING |
MOVEFILE_WRITE_THROUGH)`; apply the original's attributes to the result. On cancel, worker failure, disk full or
a failed verification, the original is not touched and the temporary file is deleted.

**Journal and recovery.** The host gives a journal folder (`%LOCALAPPDATA%\Conqueror\arc-pending` in the app; a
`%TEMP%` folder in tests). Before the first byte of a create or update, the engine writes one journal file for the
job: the state ("writing"), and each temporary path with its final path. It writes it with
`FILE_FLAG_WRITE_THROUGH` and `FlushFileBuffers`. Before publication it replaces the journal (write a new file,
then `MoveFileExW` replace) with the state "publishing". It deletes the journal at the end. `arc_recover(dir)`
reads each journal left over: "writing" deletes the temporary files; "publishing" finishes the renames (the
output was verified, so it goes forward), then deletes the journal. The host calls it at start and after a worker
that stopped without a result.

### Worker and private pipe

- The host makes two anonymous pipes (`CreatePipe`). Only the two child ends are inheritable, and
  `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` gives the worker only those two handles. The command line is
  `ConquerorArc.exe --pipe <in> <out>` (handle values only). No path, option or password is on the command line.
- `ConquerorArc.exe` is next to `Conqueror.exe`; the host finds it with `GetModuleFileNameW`. The worker loads
  `7z.dll` from its own folder by full path, after `SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)`. It
  calls `SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX)`.
- The host puts the worker in a job object with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` and
  `JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION` (the same pattern as `rg.exe` in `fs.c`).
- Frames: `uint32 length` (at most 1 MiB; a larger value is a protocol error that stops the job), `uint32 type`,
  payload. Strings are `uint32 count` plus UTF-16 units. Host to worker: START (the whole request), PASSWORD (or
  no password, which cancels), ANSWER (conflict choice, for all or once), CANCEL. Worker to host: ITEMS (list
  records, in batches), PROGRESS (phase: read, compress, verify, publish; input bytes, output bytes, total),
  ASK_PASSWORD (first or wrong), ASK_CONFLICT (path, both sizes and times), ITEM_RESULT, DONE (status and counts).
- The worker has a reader thread. It sets the atomic cancel flag on CANCEL and gives answers to the engine through
  one slot and an event. The engine thread waits on that event or the cancel flag.
- Passwords: they go only through PASSWORD frames. The host copies the password into the frame, sends it and
  calls `SecureZeroMemory` on its copy and the frame. The worker keeps it in one buffer, makes the `BSTR` for
  7-Zip when 7-Zip asks, and clears its buffer at the end of the job. No frame content is ever logged. Presets
  never hold a password (UI task).
- Cancel: CANCEL makes the next callback return `E_ABORT`. If no DONE arrives in 10 seconds, the host calls
  `TerminateJobObject` and then `arc_recover` for that job's journal. A broken pipe on either side stops the job.

### Host API (`src/arc.h`)

Same style as `ops.h` (`owner`, `wake`, polling, any thread for cancel):

- `ArcJob *arc_start(const ArcRequest *r, void *owner, void (*wake)(void))` with `ArcRequest` = operation
  (list, test, extract, create, update), paths, options, conflict rule, byte limit, journal folder.
- `bool arc_question(ArcJob *, ArcQuestion *)`; `arc_answer_password(ArcJob *, const wchar_t *pw)` (NULL cancels);
  `arc_answer_conflict(ArcJob *, ArcConflict, bool all)`; `arc_cancel(ArcJob *)`.
- `arc_progress(ArcJob *, ArcProgress *)` (phase, bytes in, bytes out, total, items done).
- `arc_items(ArcJob *, int *count)` for a list; `arc_item_result(ArcJob *, int i, ...)` after the end.
- `bool arc_finished(ArcJob *, ArcResult *)`; `arc_free(ArcJob *)`; `int arc_recover(const wchar_t *journal_dir)`.
- A reader thread for each job fills the state under an `SRWLOCK` and calls `wake`. `wake` runs on that thread;
  the UI posts to its own thread (UI task).

### Build (CMake)

- `FetchContent_Declare(sevenzip URL https://www.7-zip.org/a/7z2606-src.tar.xz URL_HASH
  SHA256=a4e374c8f864f51df48c2cfd0e1413ec3b2ea030deae852d6a655402ebb61ac4 DOWNLOAD_EXTRACT_TIMESTAMP ON)`. The
  hash is the one in `docs/notes/7zip.md` (taken from the GitHub release file). If CMake reports a different
  hash for the www.7-zip.org file, stop and report it. Do not put a new hash in. Download nothing else.
- 7-Zip builds with its own `nmake` makefiles. Find `vcvars64.bat` from `CMAKE_C_COMPILER`
  (`.../VC/Tools/MSVC/<v>/bin/Hostx64/x64/cl.exe` to `.../VC/Auxiliary/Build/vcvars64.bat`). An
  `add_custom_command` runs `cmd /c call vcvars64.bat && cd /d <bundle> && nmake /nologo PLATFORM=x64` for
  `CPP/7zip/Bundles/Format7zF` (output `x64/7z.dll`) and copies `7z.dll` to `bin/`. The static runtime (`-MT`,
  the 7-Zip default) stays, so `7z.dll` needs no other DLL.
- A second custom target, `sevenzip_console`, not in ALL: `CPP/7zip/UI/Console` (output `x64/7z.exe`), copied to
  `build-arc/tools/7z/7z.exe` with a copy of `7z.dll` next to it. It is for the fixture script only. It is never
  installed.
- `option(SPLORER_ARCHIVES "Build the 7-Zip archive engine" ON)`. With OFF, no fetch, no worker, and `arc_start`
  returns a job that ends with "not available".
- `enable_language(CXX)` only for the adapter. New targets: `conq_arcengine` (static: `engine.c`,
  `adapter.cpp`, links `splorer_core` for `arcpath.c` and `ops_check_name`), `ConquerorArc` (WIN32,
  `worker.c`, links `conq_arcengine`), dependency `Conqueror -> ConquerorArc`.
- Install (`cmake/packaging.cmake`): `ConquerorArc.exe` and `7z.dll` next to `Conqueror.exe`; `licenses/7-zip/`
  with `License.txt`, `copying.txt`, `unRarLicense.txt`, `readme.txt` from the source `DOC/` folder.
  THIRD_PARTIES.md: one row for 7-Zip 26.06 (LGPL 2.1 or later, unRAR restriction, BSD parts; source from
  www.7-zip.org, checked by SHA-256; shipped unchanged).

## Steps

### Step 1. 7-Zip build and packaging (hard)

Files: `CMakeLists.txt` (FetchContent, nmake commands, option, `sevenzip_console`), `cmake/packaging.cmake`
(install rules for `7z.dll` and the licenses only; `ConquerorArc.exe` comes in step 3), `THIRD_PARTIES.md`
(one row), `README.md` (build note: the Visual Studio C++ tools give `nmake` and `ml64`; the first build of
`7z.dll` takes some minutes), the task list (mark the task started), the work log.

Shared files: `CMakeLists.txt`, `cmake/packaging.cmake`, `README.md` and `THIRD_PARTIES.md` have other sessions'
changes. Add new blocks only. Put the 7-Zip block after the ripgrep block. Do not move other text.

Checks:
- `cmake -S . -B build-arc -G "Visual Studio 17 2022" -A x64` downloads only `7z2606-src.tar.xz` and the hash
  passes. `cmake --build build-arc --config Release` makes `build-arc/bin/7z.dll`.
- `dumpbin /exports build-arc\bin\7z.dll` shows `CreateObject`, `GetNumberOfFormats`, `GetHandlerProperty2`.
  `dumpbin /dependents` shows only system DLLs.
- `cmake --build build-arc --config Release --target sevenzip_console`; `7z.exe i` lists the formats of the note.
- `tools/make_archive_fixture.ps1 -Path %TEMP%\conq-arc-fixture -SevenZip build-arc\tools\7z\7z.exe` ends
  with exit 0 (this also is the open check from the work log: "run the fixture script once with a 7-Zip").
- `cmake --install build-arc --config Release --prefix %TEMP%\conq-arc-install` puts `7z.dll` and
  `licenses\7-zip\*` there. Remove that folder after the check.
- `ctest --test-dir build-arc -C Release` passes as before.
- A configure with `-DSPLORER_ARCHIVES=OFF` in a second disposable folder under `%TEMP%` downloads no 7-Zip.

### Step 2. Adapter and engine, tested in process (hard)

Files: new `src/arc/arc7.h`, `src/arc/adapter.cpp`, `src/arc/engine.h`, `src/arc/engine.c`,
`tests/test_arcengine.c`; `CMakeLists.txt` (targets `conq_arcengine` and `test_arcengine`, `SKIP_RETURN_CODE 77`
for the fixture part if it is a separate test); the work log.

The engine has a C callback struct for questions and progress, so the same engine runs in the test (in process)
and in the worker (step 3). The test loads `bin/7z.dll`.

Checks (`tests/test_arcengine.c`, all in `%TEMP%\conq-arcengine-<pid>`, removed at the end):
- Round trip: a tree with Cyrillic, CJK and emoji names, an empty folder, a 0-byte file, a 10-level folder and a
  5 MB random file. Create zip, 7z (solid), 7z AES-256 with `he`, AES-256 zip, tar and tar.gz; list; extract to
  new folders; SHA-256 (bcrypt) of every file equals the source.
- Split: 7z with 1 MiB volumes; all volumes published, no `.tmp` left; extract matches. Remove `.002`: open or
  extract fails as broken, and the destination has no final file of the failed item and no `.part` file.
- Update on zip, 7z and tar: add, rename and delete in one job; list matches the plan; extract matches.
- Refusals: update of a tar.gz, of a split archive, of an archive changed since listing: refused, file unchanged.
- Wrong password on 7z with `he`, on 7z data and on AES zip: `ARC_WRONG_PASSWORD`; the right one works.
- Truncated copy of a 7z: broken; nothing with a final name in the destination.
- Byte limit: limit smaller than the data: job stops with "limit"; items finished before stay; no `.part` left.
- Cancel during update (progress callback cancels after some bytes): the original has the same SHA-256 as before;
  no temporary file and no journal left.
- Interrupted publication: make a journal in state "publishing" with one rename done and one to do;
  `arc_recover` finishes it. A journal in state "writing": `arc_recover` deletes its temporary files.
- Containment before writes: a junction `a` in the destination to an outside folder; extract an archive with
  `a\x.txt`: refused, the outside folder stays empty.
- Containment during writes: the test's item callback replaces the folder `b` (made by an earlier item) with a
  junction to an outside folder; the next item `b\y.txt` is refused, the outside folder stays empty.
- Case collision `Case.txt`/`case.txt` with the rules skip, replace and keep both.
- Fixture part: when `CONQ_ARC_FIXTURE` names a folder made by `tools/make_archive_fixture.ps1`, check each
  archive in its list (the archive names are fixed in the script, so the test does not parse JSON): `opens`
  extracts and matches `source\` by SHA-256; `needs_password` asks, then works with `fixture-pass`; `broken`
  fails with no final file; `unsafe/unsafe.zip` refuses the 7 unsafe names and reports the case collision;
  `unsafe/link.tar` refuses `link.txt`. Without the variable, this part returns 77 (skipped).
- Build Release with no new warnings at `/W4`; `ctest` passes.

### Step 3. Worker process, private pipe and host API (hard)

Files: new `src/arc/proto.h`, `src/arc/worker.c`, `src/arc.h`, `src/arc.c`, `tests/test_arc.c`;
`CMakeLists.txt` (`ConquerorArc` target, `src/arc.c` in `splorer_core`, `arc` in the test list, dependency
`Conqueror -> ConquerorArc`); `cmake/packaging.cmake` (install `ConquerorArc.exe`); the task list (tick the task);
the work log. Do not touch `src/main.c` or any `ui_*.c` file: the call to `arc_recover` at start and all UI
belong to the archive UI task. Say so in the work log.

Checks (`tests/test_arc.c`, through `ConquerorArc.exe`, in `%TEMP%\conq-arc-<pid>`):
- List, test, extract, create and update work through the worker with the same results as step 2 (a short set:
  one round trip each for zip and 7z AES with `he`, one update).
- Password: the worker asks; `arc_answer_password` with a wrong one gives `ASK_PASSWORD` (wrong) again; the right
  one works; NULL cancels. The command line that `arc.c` built (a test-only accessor) has no password and no
  path, only `--pipe` and two numbers.
- Conflict question: "ask" gives `ASK_CONFLICT`; the answers once and for all work.
- Cancel during update: `arc_cancel`; the original has the same SHA-256; no temporary file; no journal.
- Worker failure: the test starts an update and kills the worker (`TerminateProcess` on the worker's process
  handle, which `arc.c` exposes to tests only). The job ends with "worker stopped"; `arc_recover` removes the
  temporary file; the original is unchanged.
- A frame with a length over 1 MiB from the host makes the worker stop with a protocol error (a test-only call).
- Manual, with the console 7-Zip from step 1: `7z.exe t` passes on a zip and a 7z that the engine made; a plain
  zip that the engine made opens with PowerShell `Expand-Archive` (Windows ZIP support) and matches the source.
- Run `test_arcengine` again with `CONQ_ARC_FIXTURE=%TEMP%\conq-arc-fixture`. Build Release; `ctest` passes.
- The job object and the handle list are checked by reading the code in review (no extra tools).

## Risks

- **Data loss.** A failed or cancelled update must keep the original. Mitigation: output only to a temporary
  sibling; verify before publish; the original stays open without write sharing until publish; journal and
  `arc_recover` for a crash during publish. Extraction never writes to a final name before the item is complete.
  Replace on extract only replaces after the new data is complete.
- **Path escape.** 7z.dll does not clean paths (note). Mitigation: `arc_path_check` in preflight and again in
  `begin`; `arc_path_inside` after each folder and after each create; links never made; the root handle is held
  without delete sharing. Volume names from an archive are single leaf names in the archive's folder.
- **Expansion bombs and disk full.** Declared sizes can be false. Mitigation: count real bytes; byte limit; free
  space checks; temporary files deleted on stop.
- **Passwords.** Only in PASSWORD frames; never in command lines, logs, journal files or presets; buffers cleared.
  7-Zip frees the `BSTR` it gets; the engine cannot clear that copy (state it in the work log).
- **Threading.** 7-Zip calls progress from other threads; cancel and counters are atomic. Questions block the
  engine thread on an event that CANCEL and a broken pipe also release. The host reader thread holds the job lock
  only to copy state, never while it calls `wake`.
- **Process isolation.** A crash or memory exhaustion (Ultra with a large dictionary) stops only the worker. The
  job object kills the worker when Conqueror ends. The worker inherits only its two pipe handles.
- **DLL planting.** `7z.dll` is loaded by full path from the worker's folder with safe search flags.
- **Build.** nmake needs the MSVC environment; `vcvars64.bat` is found from the compiler path. A Visual Studio
  layout where that fails must stop configure with a clear message.
- **Licensing.** LGPL 2.1 source arrangement and the unRAR restriction need the owner's review before release.

## Not in this task

The archive tab, sheets, password prompt, transfer panel jobs, associations and the README capability table (the
archive UI task); the call to `arc_recover` at start (also the UI task); signing (installer follow-ups).
