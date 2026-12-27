# Plan: milestone 13, background export of the video editor

Task: the task list, milestone 13, second item ("Background export with progress and cancel, never overwriting the
original, no partial file on failure; the ffmpeg build's notices"). Spec: PRODUCT_SPEC.md, section "Video editor"
("The editor never overwrites the original ... a failed export leaves no partial file"), and exit test 13 ("a
cancelled export leaves no partial file").

Read first: `docs/plans/m13-video-edit.md` (section 2.7, the plan interface), `docs/notes/video-editor.md` (the
section "What the export task must do"), `docs/notes/m13-wording.md`, and the two newest work log entries.

Build folder: `build-m13-edit`. Fixtures: folders under `%TEMP%` only. State: `CONQUEROR_STATE_DIR` set to a folder
under `%TEMP%` for each live run. Close each test window by its process id only.

## 1. Decisions

1. **One export runs at a time. Up to 8 exports wait in a queue.** ffmpeg uses all processor cores, and two encodes
   on one disk make each slower. Each queued export holds its own `VeditPlan` (a copy of the edit at the time of
   Export). Thus the user can change the edit, close it, or open another video while exports run or wait.
2. **The export runs at below normal priority** (`VEDIT_RUN_LOW_PRIORITY`), so the window stays responsive during
   an encode.
3. **Where the files are.** The temporary folder `<target folder>\.conqueror-edit-<GUID>` (as now) is in the target
   folder. The final rename is thus on one volume, and it is atomic. The temporary folder gets the hidden attribute.
4. **A recovery journal for each export**, in `<state folder>\video-exports\vedit-<GUID>.job` (the state folder is
   the folder of `db_file()`, so `CONQUEROR_STATE_DIR` works). No export starts without its journal. The running
   export keeps the journal file open with read sharing only. This is the lock: a second Conqueror process can
   not open it for write, so its recovery skips a live export.
5. **Recovery runs at each start of Conqueror** (`ui_vedit_init`), on a thread. It handles only the journals in the
   journal folder, and in each temporary folder only the file names that the export makes (section 2.4). No new
   export starts before the recovery ends.
6. **Cancel kills the process tree** of ffmpeg (the job object, and a walk of the child processes by process id
   when the job object is not there). Then the export deletes each temporary file by name and removes the empty
   folder.
7. **The check before the publish**: ffprobe opens the temporary output, it has a video stream (and an audio
   stream when the plan has sound), and its duration is near the length of the plan (section 2.5).
8. **Replace** is a choice in the export sheet. It is available only when all clips come from one video, the
   output has the extension of that video, and the target is the folder of that video. The original goes to the
   Recycle Bin through `ops_delete` (src/ops.c, the same path as Delete). The Undo stack of `src/ui_transfer.c`
   gets an `UNDO_REPLACE` record. Undo gives the new video a free "(edited)" name and moves the original back from
   the Recycle Bin. The new video is never deleted by Undo.
9. **A normal export is also an Undo step**: `ui_undo_new_file(path, name)` after the publish. Undo of it sends the
   new file to the Recycle Bin, as Undo of a copy does.
10. **A typed name with another video extension** (nit b): the plan replaces a known video extension that does not
    match the container with the extension of the container, and sets `ext_changed`. An unknown extension (for
    example "my.video") stays in the name, and the plan adds the extension of the container. The sheet tells the
    user. The plan builder never chooses a muxer from the typed name.
11. **The open of the first video is not an Undo step** (nit d): `vedit_add_source` does not push an undo step when
    the list has no clip.
12. **Commands**: one new row, `UC_EDIT_STOP` (`edit stop [all]`). The Stop buttons in the editor and in the
    transfer panel call it with `ui_cmd`. "Replace" is an option of the export sheet, not a command.
13. **No new third-party code.** The notices of the libraries in the bundled ffmpeg are text files in
    `third_party/ffmpeg/notices/`. The coder reads them from the official sources (read only, with WebFetch). The
    pinned ffmpeg build does not change.

## 2. Design

### 2.1 Files

New files:

| File | Contents |
|---|---|
| `src/vedit/journal.c` | The recovery journal of an export: write, change of state, read, recovery (section 2.4). |
| `src/ui_vedit_export.c` | The export queue, the panel in the transfer panel, the progress strip of the editor, the result notices, the recovery at start, the Replace hand-over (section 2.7). |
| `tests/test_vedit_export.c` | The failure tests with ffmpeg and the fake tool (section 3, step 3). |
| `tests/vedit_fake_ffmpeg.c` | A small program that acts as ffmpeg for the failure tests (section 2.8). |
| `third_party/ffmpeg/NOTICES.md`, `third_party/ffmpeg/notices/*.txt` | The license notices of the libraries in the bundled build (section 2.9). |

Files that change: `src/vedit/vedit.h`, `src/vedit/export.c` (new contents), `src/vedit/run.c`,
`src/vedit/parse.c`, `src/vedit/plan.c`, `src/vedit/edl.c`, `cmake/vedit.cmake`, `tests/test_vedit.c`,
`tests/test_vedit_cut.c`, `src/plat/plat_proc.h`, `src/plat/win/proc.c`, `src/plat/plat_fileop.h`,
`src/plat/win/fileop.c`, `src/ops.c`, `src/ops.h`, `tests/test_ops.c`, `src/ui_vedit.c`, `src/ui_vedit.h`,
`src/app.h`, `src/main.c`, `src/ui_transfer.c`, `src/ui_commands.c`, `src/ui_commands.h`,
`docs/notes/commands.md`, `docs/notes/m13-wording.md`, `docs/notes/video-editor.md`, `cmake/packaging.cmake`,
`third_party/ffmpeg/SOURCE.txt`, `THIRD_PARTIES.md`, `tools/test_installer.ps1`, the work log.

### 2.2 Platform additions (`src/plat/`)

`plat_proc.h`, Windows code in `src/plat/win/proc.c`:

```c
/* Ends the process and all processes that it started: the job object when the process has one, then a walk of
 * the child processes by process id (a child must have a creation time after its parent, so a reused id is not
 * killed). Returns at once; wait for the process with plat_wait. */
void plat_proc_kill_tree(PlatProc *p, uint32_t code);
/* The same by process id only (no handle). False when no process has this id. */
bool plat_proc_kill_tree_id(uint32_t pid, uint32_t code);
```

Use `CreateToolhelp32Snapshot` for the walk. Kill the deepest children first.

`plat_fileop.h`, Windows code in `src/plat/win/fileop.c`:

- `sk_post_delete` gives `made` to `after` (today it gives NULL). For a delete to the Recycle Bin, `made` is the
  item in the Recycle Bin. For a permanent delete it is NULL.
- New:

```c
/* Moves an item from the Recycle Bin (recycled: "<drive>\$Recycle.Bin\<SID>\$R...") back to `to`, with no
 * replace, and deletes the "$I..." file of the same item. Refuses a path that is not a "$R" item in a
 * "$Recycle.Bin" folder. Returns 0 or a Win32 error (ERROR_ALREADY_EXISTS when `to` is taken). */
uint32_t plat_recycle_restore(const PlatChar *recycled, const PlatChar *to);
```

If `GetDisplayName(SIGDN_FILESYSPATH)` of the item in the Recycle Bin fails, add a second function
`plat_recycle_find(original, deleted_after, out, cap)`. It reads the `$I` files of the Recycle Bin of the volume
(format version 2: version, size, the delete time, the length of the name, the original path) and gives the `$R`
path of the newest match. Use it only then.

`src/ops.c`, `after`: a delete with `made` keeps the path in the Recycle Bin in `it->now`. `src/ops.h`: tell that
`ops_item` gives this path as `now` for a delete to the Recycle Bin, and NULL for a permanent delete. Check
`src/ui_ops.c` and `src/ui_transfer.c`: both call `ops_item` with `now` NULL for a delete, so nothing else changes.

### 2.3 The export engine (`src/vedit/export.c`, `src/vedit/run.c`, `src/vedit/parse.c`)

The interface in `vedit.h` (it replaces the minimal export section; the plan interface stays):

```c
typedef enum VeditExportState {
    VEDIT_EXPORT_RUNNING, VEDIT_EXPORT_READY_TO_REPLACE, VEDIT_EXPORT_DONE, VEDIT_EXPORT_FAILED, VEDIT_EXPORT_STOPPED
} VeditExportState;

typedef struct VeditProgress {
    int64_t  done_us, total_us;   /* the sum over all steps */
    double   speed;               /* ffmpeg's speed= of the step that runs (media seconds for each second), 0 unknown */
    int64_t  left_us;             /* the time left, -1 when it is not known yet */
    int      step, nsteps;
    uint32_t pid;                 /* the ffmpeg that runs, 0 between steps */
    int      phase;               /* VEDIT_PHASE_RUN, _CHECK, _PUBLISH */
} VeditProgress;

typedef struct VeditExportOptions {
    const wchar_t *ffprobe;       /* for the check */
    const wchar_t *journal_dir;   /* required: no export without a journal */
    bool  replace;                /* put the output in place of the only source (section 2.6) */
    void *owner;                  /* the window for the shell's own question (an item too large for the Recycle Bin) */
    void (*wake)(void *user); void *wake_user;   /* at most 4 times in a second, and at each change of state */
} VeditExportOptions;

typedef struct VeditResult {
    wchar_t done_path[VEDIT_PATH];     /* the published file */
    wchar_t original[VEDIT_PATH];      /* replace: the path of the original */
    wchar_t recycled[VEDIT_PATH];      /* replace: the original in the Recycle Bin, "" when it was not recycled */
    bool    replaced, original_deleted, replace_fell_back;
    char    err[512];                  /* English, from the wording note */
} VeditResult;

VeditExport     *vedit_export_start(VeditPlan *plan, const VeditExportOptions *o);   /* owns the plan after success */
VeditExportState vedit_export_poll(VeditExport *x, VeditProgress *p, VeditResult *r); /* r: after the end only */
void             vedit_export_continue(VeditExport *x);   /* after READY_TO_REPLACE: the UI let go of the original */
void             vedit_export_stop(VeditExport *x);       /* returns at once */
void             vedit_export_free(VeditExport *x);       /* stops, joins, frees the plan */
/* The same work on the calling thread (the tests). progress (can be NULL) runs on that thread. In replace mode
 * without a UI, the run goes on at once after READY_TO_REPLACE. */
typedef void (*VeditProgressFn)(void *user, const VeditProgress *p);
VeditExportState vedit_export_run(const VeditPlan *plan, const VeditExportOptions *o, volatile long *stop,
                                  VeditProgressFn progress, void *user, VeditResult *out);
/* Test faults: see section 3, step 3. */
typedef enum VeditFault { VEDIT_FAULT_NONE, VEDIT_FAULT_NO_SPACE, VEDIT_FAULT_HANG_RUN, VEDIT_FAULT_HANG_PUBLISH,
                          VEDIT_FAULT_HANG_REPLACED } VeditFault;
void vedit_export_test_fault(VeditFault f);
```

The sequence of `vedit_export_run`:

1. Refuse a plan where an output of a step is not inside `temp_dir`, or is the path of a source (compare full
   paths without case).
2. Check each source: the same size and write time as the plan (as now).
3. Check the free space of the target volume (`plat_disk_space`): the estimate times 1.1 plus 64 MB, and times 2
   for a copy with more than one clip (the parts and the joined output). Refuse with the "no space" text.
4. Write the journal with state "writing" (section 2.4) and keep it open.
5. Make `temp_dir` with `plat_make_dir` (it fails when the name is there; never use a folder that is there). Set
   the hidden attribute. Write the list file with `PLAT_CREATE_NEW`.
6. Run each step with `vedit_run_ex(..., VEDIT_RUN_LOW_PRIORITY, ...)`. The stdout callback gives the bytes to
   `vedit_progress_feed`. The progress callback reports the pid of the child (add an out parameter or a callback
   for the pid to `vedit_run_ex`).
7. On stop: `plat_proc_kill_tree`, then `plat_wait` 2 s at most. Map the stderr text of ffmpeg to a clear reason:
   "No space left on device" gives the "no space" text; "Permission denied" gives the "folder" text.
8. The check (section 2.5). A failed check is a failed export.
9. Open the temporary output and flush it (`plat_file_flush`), so that the data is on the disk before the rename.
10. Check the sources again.
11. Without replace: set the journal state to "publishing", then `plat_move(temp, final, 0)`. When the name is taken
    at that moment, take the next free name (as now, 20 tries). Never use `PLAT_MOVE_REPLACE`.
12. With replace: section 2.6.
13. Delete each other temporary file by name (retries for 10 s at most, because a killed program can hold a file
    for a short time), remove the empty folder, close and delete the journal.

On failure or stop at any point: delete each temporary file by name, remove the folder, delete the journal. When a
temporary file can not be deleted in 10 s, keep the journal: the next start removes the file. The error text then
tells this.

`run.c`: on stop, call `plat_proc_kill_tree` in place of `plat_proc_kill`. Give the pid to the caller.

`parse.c`, the progress parser (pure, a stream parser like `vedit_keys_feed`):

```c
typedef struct VeditProgressParse { char line[256]; int n; int64_t out_us; double speed; bool end; } VeditProgressParse;
void vedit_progress_feed(VeditProgressParse *p, const char *bytes, size_t n);
```

It reads `out_time_us=` (and `out_time_ms=`, which ffmpeg also writes in microseconds), `speed=1.25x`,
`progress=continue|end`. `N/A` keeps the last value. A line can be cut between two calls.

`done_us` = the sum of `length_us` of the finished steps + the `out_us` of the step that runs, clamped to its
`length_us`. `left_us`: from the rate of `done_us` over the wall clock in the last 5 seconds (not from `speed=`,
because a copy step is very fast). It is -1 during the first 1.5 seconds.

### 2.4 The journal (`src/vedit/journal.c`)

The format is binary, on the model of `src/arc/journal.c`: the magic `CONQVED1`, the state (1 writing,
2 publishing, 3 replacing, 4 replaced), then lengths and UTF-16 texts: `temp_dir`, the leaf names of the temporary
files, `final_path`, the original path (replace), and the path in the Recycle Bin (replace, written later).

- Make it with `PLAT_CREATE_NEW | PLAT_OPEN_WRITE | PLAT_OPEN_READ | PLAT_OPEN_WRITE_THROUGH` and
  `PLAT_SHARE_READ` only. Flush after each write. A change of state writes one field at a fixed offset and flushes.
  The path in the Recycle Bin is added at the end, then the state changes to 4.
- `int vedit_recover(const wchar_t *journal_dir, VeditRecoverFn report, void *user)`: for each `vedit-*.job` file:
  1. Open it for read and write with no sharing. A sharing violation means a live export: skip the file.
  2. Refuse the entry (keep the journal, touch nothing) when: the leaf of `temp_dir` is not
     `.conqueror-edit-` and a GUID (8-4-4-4-12 hexadecimal digits); a temporary leaf is not `list.ffconcat`,
     `part<N><ext>` or `out<ext>` (`<ext>` is a dot and 1 to 10 letters or digits); a path is relative.
  3. State 1: delete each listed temporary file that is in `temp_dir`, then remove `temp_dir` when it is empty.
  4. State 2: when the temporary output is there, move it to `final_path` if that name is free, else to the next
     free "(edited N)" name. Never replace. Then as state 1.
  5. State 3 and 4: when the temporary output is there, move it to the original path if that name is free (the
     original is in the Recycle Bin), else to a free "(edited)" name. Then as state 1. The original stays in the
     Recycle Bin. The user can restore it there (the Undo stack is not kept over a restart).
  6. Delete the journal. Report each entry (what was done, and the name of a published file).
- Never delete a folder tree. Never delete a file that is not in the list. A folder that is not empty after the
  clean stays.

### 2.5 The check of the output

Run `ffprobe -v error -protocol_whitelist file -show_entries format=duration:stream=codec_type -of flat <temp>`
(through `vedit_run`; the path through `path_for_api`). Parse it with `vedit_parse_source` or a small new parser.
The output passes when:

- the size of the file is more than 0, and ffprobe ends with code 0;
- it has a video stream, and an audio stream when the plan has sound (add `has_audio` to the plan if it is not
  there);
- `|duration - plan.length_us| <= max(500 ms, 2 % of the length) + 100 ms for each clip`.

Check that `plan.length_us` is the length after the speed filter. Correct `plan.c` if it is not.

### 2.6 Replace

Availability (`VeditReplaceCheck vedit_replace_check(const VeditList *l, bool encode)` in `plan.c`, with a text
for each reason): all clips come from source 0; for an encode, the source has the extension `.mp4` (case not
important), because the encode always makes MP4; the target folder is the folder of the source. The plan keeps
`final_path` as a free "(edited)" name: this is the fallback.

The sequence on the export thread, after step 10 of section 2.3:

1. State "replacing" in the journal, with the original path.
2. Set the state `VEDIT_EXPORT_READY_TO_REPLACE` and wake the UI. Wait for `vedit_export_continue` or stop. (The UI
   lets go of the original first: the preview mpv, `thumbs` and the keyframe scan keep it open, and Windows does
   not let a file go to the Recycle Bin while another program has it open without delete sharing.)
3. Check the original again: the same size and write time as the plan.
4. `ops_delete(&original, 1, true, owner, NULL)`, wait for `ops_finished`, read `ops_item`.
   - Done with a path in the Recycle Bin: write the path to the journal (state 4).
   - Done with no path (the shell asked about an item too large for the Recycle Bin, and the user chose a
     permanent delete): set `original_deleted`. No Undo record is possible.
   - Failed, skipped or stopped: the original stays. Publish to the fallback name (step 11 of section 2.3) and set
     `replace_fell_back`. The result text says why.
5. `plat_move(temp, original, 0)`. When the name is taken at that moment, publish to the fallback name.
6. Clean up as in section 2.3, step 13.

Undo (`src/ui_transfer.c`): a new kind `UNDO_REPLACE`, with a new field `wchar_t *recycled` in `Undo`, and a new
function `ui_undo_replace(const wchar_t *path, const wchar_t *recycled, const char *name)` (it records the identity
of the new file). `ui_undo` for it, on the UI thread (both moves are on one volume and fast):

1. The file at `path` must still have the recorded identity. Else: "left alone" message.
2. Rename the new file to a free "<stem> (edited)<ext>" name (`vedit_free_name`, then `ops_rename`).
3. `plat_recycle_restore(recycled, path)`. If it fails, rename the new file back and show the reason.
4. Show the result. Select the original in the tab when the tab shows the folder.

### 2.7 The UI (`src/ui_vedit_export.c`, `src/ui_vedit.c`)

Private interface in `src/ui_vedit.h`: `vx_init`, `vx_quit`, `vx_frame`, `vx_enqueue(VeditPlan *, bool replace,
int source_for_replace)`, `vx_busy`, `vx_count`, `vx_stop(bool all)`, `vx_strip` (the editor strip), and the hooks
that tell `ui_vedit.c` to let go of a source. Public in `src/app.h`: `bool ui_vedit_exporting(void)`,
`bool ui_vedit_panel_wanted(void)`, `void ui_vedit_panel(void)`.

- The queue: one running `VeditExport` and up to 8 waiting plans. `vx_frame` (from `ui_vedit_frame`) polls the
  running export, handles `READY_TO_REPLACE`, shows the result, pushes the Undo record, and starts the next plan.
  The wake of the export calls `app_wake` (thread-safe) at most 4 times in a second.
- The recovery: `ui_vedit_init` starts a thread with `vedit_recover(<folder of db_file()>\video-exports)`. Its
  reports go to the UI thread and show as one toast. The queue starts no export before the recovery ends.
- The export sheet: Export builds the plan, calls `vx_enqueue` and closes the sheet at once. The sheet has no
  "running" state now. New in the sheet: the "Where" choice (`Save as a new file` · `Replace the original`) with
  the reason when Replace is off; the note for Replace; the note when `ext_changed`. When Replace is on, the name
  field shows the name of the original and can not be changed.
- The editor stays usable: remove the `T_BUSY` checks for changes, for `:edit add`, for `ui_vedit_open` and the
  Close button. `edit_free` no longer frees the export.
- The editor strip (in the workspace, under the header, while an export runs or waits): a progress bar with
  `BARE_ROLE_PROGRESS`, the progress line, and Stop (`ui_cmd(UC_EDIT_STOP, t)`).
- The panel: `ui_vedit_panel()` in `transfer_panel` of `src/ui_transfer.c`, next to `ui_arc_panel()`, in the same
  style: the title, the progress line, the bar, "{n} more wait", Stop (`ui_cmd`). Change the first condition of
  `transfer_panel` so the panel shows when `ui_vedit_panel_wanted()`.
- `READY_TO_REPLACE`: when the open edit uses that file, stop its keyframe scan, close the preview file
  (`vprev_open(NULL, 0)`) and `thumbs_open("")`, and mark the source as replaced (no new open of it). Then call
  `vedit_export_continue`. After the end: a source that was replaced shows the "Source changed" text of the wording
  note in the workspace. When the replace fell back, the source opens again in the next frame as usual.
- The results: "Saved {name}." with Show in folder (as now) and `ui_undo_new_file`; for Replace, the Replace text
  with Undo (`app.toast_undo`) and `ui_undo_replace`.
- The window close: `src/main.c` line `bare_window_guard_close(...)` gets `|| ui_vedit_exporting()`.
  `ui_vedit_window_close` first shows the sheet "Stop the export?" when exports run or wait. Its "Stop and close"
  stops all, then goes on with the close as now.
- `ui_vedit_quit` calls `vx_quit`: it stops the export, joins (the clean-up runs) and frees the waiting plans.
- `UC_EDIT_STOP` (`edit stop [all]`): stops the running export (the next one then starts); `all` also removes the
  waiting exports. Without an export: the message "No export runs.".

Nits in `src/ui_vedit.c`:

- (a) `sheet_estimate`: make the key a hash (FNV-1a) of the options, the typed name, `changes`, `on_keys`, and for
  each source `vedit_keys_count` and `vedit_keys_is_done`. Thus the copy check changes when the scan ends while
  the sheet is open.
- (b) The estimate passes the typed name too, so the sheet shows the final name and the `ext_changed` note.
- (c) `video_ok` and the archive checks of `UC_EDIT` and `UC_EDIT_ADD` call `plat_attrs` through `path_for_api`
  (a buffer of `VEDIT_PATH + 8`). Search the file for other raw `plat_attrs` calls and change them the same way.
- (d) is in `edl.c` (decision 11). `ui_vedit.c` keeps `V.clean = V.list->changes` after the first open.

### 2.8 The fake tool (`tests/vedit_fake_ffmpeg.c`)

A console program, built only for the tests. It takes the arguments of a step. The last argument is the output.
The mode comes from the variable `VEDIT_FAKE_MODE`:

| Mode | What it does |
|---|---|
| `nospace` | Writes 1 MB to the output, writes progress lines, prints "No space left on device" to stderr, ends with code 1. |
| `hang` | Writes progress lines and a part of the output, starts one copy of itself in mode `child` (it writes its pid to the file in `VEDIT_FAKE_PIDS`), and waits for ever. |
| `child` | Writes its pid to `VEDIT_FAKE_PIDS` and waits for ever. |
| `crash` | Writes 1 MB, then ends at once with code 3 (as a kill from outside). |
| `noout` | Ends with code 0 and makes no output. |

The test sets `plan->ffmpeg` to the path of the fake tool.

### 2.9 The notices of the bundled ffmpeg

The `-version` output of the bundled build has `--enable-version3` and these libraries (from the configuration
line): amf, chromaprint, cuda-llvm, ffnvcodec, fontconfig, gmp, iconv, lcms2, libaom, libaribb24, libaribcaption,
libass, libbluray, libdav1d, libfreetype, libfribidi, libgme, libharfbuzz, libjxl, libkvazaar, liblcevc-dec,
libmp3lame, liboapv, libopencore-amrnb, libopencore-amrwb, libopenh264, libopenjpeg, libopenmpt, libopus,
libplacebo, librav1e, librist, librsvg, libshaderc, libsnappy, libsoxr, libsrt, libssh, libsvtav1, libtheora,
libtwolame, libuavs3d, libvmaf, libvorbis, libvpl, libvpx, libvvenc, libwebp, libxml2, libzimg, libzmq, lv2, lzma,
openal, opencl, sdl2, vulkan, zlib. The `LICENSE.txt` of the zip has only the LGPL 3 text.

1. Read the build scripts of the BtbN repository at the tag `autobuild-2026-11-30-12-45` (`scripts.d/`). For each
   library, note the repository and the commit or version that the script pins, and the libraries that it pulls
   in (for example cairo, pango, glib, pixman, libpng and expat for librsvg; libogg for libvorbis and libtheora;
   brotli, bzip2 and libpng for freetype; libudfread for libbluray; the crypto library of libssh; the
   mingw-w64 runtime and winpthreads).
2. For each library, write `third_party/ffmpeg/notices/<name>.txt`: the copyright lines and the full license text
   from the license file of that library at that commit. Add the patent license files where a library has one
   (libaom, SVT-AV1, libvmaf).
3. Write `third_party/ffmpeg/NOTICES.md`: a table with the library, the version or commit, the license (SPDX), the
   file name, and the source URL.
4. `third_party/ffmpeg/SOURCE.txt`: add where the source of each LGPL library is (the BtbN scripts at the tag pin
   them).
5. `cmake/packaging.cmake`: install `NOTICES.md` and the `notices` folder to `licenses/ffmpeg` (component `app`).
6. `THIRD_PARTIES.md`: the FFmpeg row names `licenses/ffmpeg/NOTICES.md`.
7. `tools/test_installer.ps1`: check `licenses\ffmpeg\NOTICES.md` and one notice file after the install.

If a license file can not be read, write "not confirmed" in `NOTICES.md` for that library and list it in the
the work log entry. Do not guess a license text.

### 2.10 Wording (`docs/notes/m13-wording.md`, a new section "Export")

| Where | Text |
|---|---|
| Panel, title | `Exporting "{name}"` |
| Panel and strip, line | `{done} of {total} · {speed}× · About {left} left` (no `{left}` part while it is not known) |
| Panel, start | `Conqueror starts the export.` |
| Panel, check | `Conqueror checks the new video.` |
| Panel, queue | `1 more export waits.` · `{n} more exports wait.` |
| Strip | `Export: {percent}%` |
| Buttons | `Stop` · `Stopping` |
| Queued | `The export started.` · `The export waits for {n} other exports.` |
| Queue full | `Eight exports wait. Wait for one to end.` |
| No export | `No export runs.` |
| Where | `Save as a new file` · `Replace the original` |
| Replace, note | `The original goes to the Recycle Bin. Undo puts it back.` |
| Replace off: clips | `Replace is not available: the clips come from more than one video.` |
| Replace off: format | `Replace is not available: Encode again makes an MP4 file, and the original is not MP4.` |
| Extension changed | `The name ends in {ext}, because the video format needs it.` |
| Replaced | `Replaced {name}. The original is in the Recycle Bin.` with the action `Undo` |
| Replaced, no bin | `Replaced {name}. The original was too large for the Recycle Bin, and it was deleted.` |
| Replace fell back | `Conqueror could not put the original in the Recycle Bin. The new video is saved as {name}.` |
| Undo of Replace | `The original "{name}" is back. The new video is now "{new}".` |
| Undo of Replace failed | `Conqueror could not put the original back: "{name}" is taken now.` |
| No space | `The export failed. The disk does not have enough free space. No file was made.` |
| Folder | `The export failed. Conqueror can not write to this folder. No file was made.` |
| Check failed | `The export failed. The new video did not pass the check. No file was made.` |
| ffmpeg killed | `The export failed. ffmpeg stopped. No file was made.` |
| Temporary file kept | `The export stopped. Conqueror removes a temporary file at the next start.` |
| Recovery, cleaned | `Conqueror removed the temporary files of an export that was cut off.` |
| Recovery, finished | `Conqueror finished an export that was cut off: {name}.` |
| Close sheet | `Stop the export?` · `An export runs. When you close the window, the export stops and no file is made.` · `Stop and close` · `Keep exporting` |

Command row (`src/ui_commands.c`, id before `UC_COUNT`; and `docs/notes/commands.md`):

| Id | Text | Label | Help |
|---|---|---|---|
| `UC_EDIT_STOP` | `edit stop [all]` | Stop export | Stops the export that runs and removes its temporary files. With "all", the exports that wait also stop. |

## 3. Steps

### Step 1 (hard: Win32, COM, the Recycle Bin): the platform additions

Files: `src/plat/plat_proc.h`, `src/plat/win/proc.c`, `src/plat/plat_fileop.h`, `src/plat/win/fileop.c`,
`src/ops.c`, `src/ops.h`, `tests/test_ops.c`.

1. Add `plat_proc_kill_tree` and `plat_proc_kill_tree_id` (section 2.2).
2. Give `made` to `after` in `sk_post_delete`. Keep the path in `ops.c` `after` for a delete.
3. Add `plat_recycle_restore` (and `plat_recycle_find` only if the made path has no file system path).
4. Tests in `tests/test_ops.c`, with a fixture file under `%TEMP%` only: recycle it with `ops_delete(..., true,
   ...)`; `ops_item` gives a `now` under `$Recycle.Bin` that starts with `$R`; the `$R` file is there;
   `plat_recycle_restore` puts it back with the same bytes; the `$I` file is gone; a second restore fails; a
   restore to a taken name fails and changes nothing; a path outside the Recycle Bin is refused. A permanent
   delete gives `now` NULL.

Checks: build; `ctest -R "ops|check_plat|plat"` passes; no fixture item stays in the Recycle Bin after the test
(the test restores it and deletes the fixture folder).

### Step 2 (hard: threads, child processes, files that can lose data): the export engine

Files: `src/vedit/vedit.h`, `src/vedit/export.c`, `src/vedit/journal.c`, `src/vedit/run.c`, `src/vedit/parse.c`,
`src/vedit/plan.c`, `src/vedit/edl.c`, `cmake/vedit.cmake`, `tests/test_vedit.c`, `tests/test_vedit_cut.c`.

1. Write the interface of section 2.3 in `vedit.h`.
2. `run.c`: the tree kill and the pid (section 2.3).
3. `parse.c`: `vedit_progress_feed`.
4. `journal.c`: section 2.4, with `vedit_recover`.
5. `export.c`: the new engine, the thread, the replace hand-over (section 2.6), the faults.
6. `plan.c`: decision 10 (`ext_changed`), `vedit_replace_check`, `has_audio`, and the length after the speed filter
   if it is wrong.
7. `edl.c`: decision 11.
8. `cmake/vedit.cmake`: add `journal.c`.
9. `tests/test_vedit_cut.c`: use the new interface. The existing checks stay.
10. `tests/test_vedit.c`: the progress parser (lines cut in the middle, `N/A`, `out_time_ms`, `progress=end`);
    the extension rule (".mkv" typed for an MP4 copy gives ".mp4" and `ext_changed`; "my.video" gives
    "my.video.mp4"; a matching extension in another case stays); `vedit_replace_check` for each reason; the
    journal format (write, change of state, read back, a refused leaf, a refused folder name, a journal that is
    locked by an open handle is skipped); an open of one video gives `vedit_undo` false (nit d); an add of a
    second video is one undo step.

Checks: build with no new warning; `ctest -R "vedit|check_plat"` passes two times in sequence.

### Step 3 (hard: data safety, process kills): the failure tests

Files: `tests/test_vedit_export.c`, `tests/vedit_fake_ffmpeg.c`, `cmake/vedit.cmake`, and small corrections in
`src/vedit/` when a test finds a fault.

`cmake/vedit.cmake`: the test program `test_vedit_export` (linked to `conq_vedit`) and the program
`vedit_fake_ffmpeg`, `add_test(NAME vedit_export ...)`, `SKIP_RETURN_CODE 77`, timeout 600 s. The test finds the
fake tool next to itself.

Each test has its own fixture folder under `%TEMP%\conq-vexp-<pid>\<test>`, with the source video (the fixture
command of `docs/plans/m13-video-edit.md` step 2) and two other files ("other.txt" and "other.mp4"). The journal
folder is in the same fixture. Before the export, the test records the name, size, write time and SHA-256 of each
file of the folder. After each case, the common check is:

- the source and the other files have the same name, size, write time and hash;
- no file or folder is in the fixture folder that was not there before, except the published file in a case that
  passes;
- no file matches `.conqueror-edit-*` in the folder;
- the journal folder is empty;
- no process that the case started still runs (check each pid that the progress reported, and the pids in
  `VEDIT_FAKE_PIDS`, with `OpenProcess` and `GetExitCodeProcess`).

The cases:

1. ffmpeg error: a step argument changed to `-c:v nosuchcodec`. FAILED, the text has the ffmpeg line.
2. Cancel: stop at the first progress report of an encode of a 60 s fixture. STOPPED within 3 s of the stop.
3. Kill of ffmpeg from outside: `plat_proc_kill_tree_id(pid)` at the first progress report. FAILED.
4. The process tree: the fake tool in mode `hang`, stop after 500 ms. STOPPED. The child pid does not run.
5. Target folder read-only: a deny entry for `FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY` on the target folder (as
   `tests/test_edfile.c` does). FAILED with the "folder" text. Remove the entry after the case.
6. Disk full, simulated in two ways: `VEDIT_FAULT_NO_SPACE` (the free-space check sees 0 bytes), and the fake tool
   in mode `nospace` (a partial file is made, then the error). FAILED with the "no space" text both times.
7. A target name that appears during the export: at the first progress report, the test makes a file with the
   final name and known bytes. DONE, the output has the next free name, and the file of the test keeps its bytes.
8. The source deleted during the export: a copy plan with two clips (three steps). At the first progress report of
   the last step, the test tries to delete the source, again each 50 ms until it works or the step ends. FAILED.
   (When the delete works only after ffmpeg, the check of the sources before the publish refuses it.)
9. A truncated output: `-fs 20000` added before the output of an encode step (ffmpeg ends with code 0). FAILED with
   the "check" text. This proves the check.
10. The fake tool in mode `crash` and in mode `noout`. FAILED.
11. A crash of Conqueror: the test starts a copy of itself with `--child <case>`; the child runs an export with a
    fault that waits for ever at a point; the parent kills the child with `TerminateProcess` and then runs
    `vedit_recover`:
    - `VEDIT_FAULT_HANG_RUN` (during an encode): after the kill, ffmpeg does not run (the job object of the child
      ended it). The recovery removes all temporary files and the journal. No output.
    - `VEDIT_FAULT_HANG_PUBLISH` (state 2): the recovery publishes the output to the final name. ffprobe opens it.
    - `VEDIT_FAULT_HANG_REPLACED` (state 4, replace): the recovery puts the output at the original path. The
      original is in the Recycle Bin. The test restores it to a new name with `plat_recycle_restore` and compares
      its hash with the original hash, then deletes the fixture.
    - A live export: while a child export runs, `vedit_recover` in the parent skips its journal and changes no
      file.
12. Replace without faults: DONE, `replaced` is true, the file at the original path is the new video, `recycled`
    is under `$Recycle.Bin`. Then `plat_recycle_restore` to a new name gives the bytes of the original. (Undo is
    checked in the app in step 6.)
13. Replace when the original is open by another handle without delete sharing: the recycle fails, the output
    goes to the fallback name, the original keeps its bytes.

Checks: `ctest -R vedit_export -V` passes two times in sequence; `ctest --test-dir build-m13-edit -C Release`
passes; no fixture item stays in the Recycle Bin.

### Step 4 (hard: threads, shared window code): the UI

Files: `docs/notes/m13-wording.md`, `src/ui_vedit_export.c`, `src/ui_vedit.c`, `src/ui_vedit.h`, `src/app.h`,
`src/main.c`, `src/ui_transfer.c`, `src/ui_commands.c`, `src/ui_commands.h`, `docs/notes/commands.md`,
`cmake/vedit.cmake`.

1. Add the strings of section 2.10 to `docs/notes/m13-wording.md` first.
2. Write `src/ui_vedit_export.c` (section 2.7). Add it to `target_sources` in `cmake/vedit.cmake`.
3. Change `src/ui_vedit.c`: the sheet, the strip, the free editor, the hand-over, the close sheet, the nits a, b
   and c.
4. Add `UC_EDIT_STOP` to `src/ui_commands.h`, `src/ui_commands.c` and `docs/notes/commands.md`.
5. `src/ui_transfer.c`: `UNDO_REPLACE`, `ui_undo_replace`, and the panel hook. `src/app.h`: the declarations.
   `src/main.c`: the one condition of the close guard. Read each shared file again just before each edit. Add
   lines; do not move other lines.

Checks: the build has no new warning; `ctest` passes; `:edit stop` runs from the ":" line and shows in Ctrl+K.

### Step 5 (hard: installer, third-party notices): the notices and the installer check

Files: `third_party/ffmpeg/NOTICES.md`, `third_party/ffmpeg/notices/*.txt`, `third_party/ffmpeg/SOURCE.txt`,
`cmake/packaging.cmake`, `THIRD_PARTIES.md`, `tools/test_installer.ps1`.

Do section 2.9.

Checks:

- `bin\Release\ffmpeg.exe -version`: the configuration line has `--enable-version3`, and no `--enable-gpl` and no
  `--enable-nonfree`. Each `--enable-lib...` name of that line has a row in `NOTICES.md`.
- `cmake --install build-m13-edit --config Release --component app --prefix %TEMP%\conq-install-<pid>`: the
  folder has `ffmpeg.exe`, `ffprobe.exe` and `licenses\ffmpeg` with `LICENSE.txt`, `COPYING.GPLv3`, `SOURCE.txt`,
  `NOTICES.md` and each file of `notices`. Delete the folder after the check.
- The CPack file list: run `cpack` in `build-m13-edit` with the ZIP generator into a `%TEMP%` folder (`-B`). The
  list of the archive has the same files as the install folder. Do not run `tools/test_installer.ps1`: a real
  install is on this account. Do not change or remove the real install.

### Step 6 (normal): the live checks, the notes and the handoff

Files: `docs/notes/video-editor.md`, the work log, and small corrections in the files of step 4 when a live check
finds a fault.

Use a fixture video of 60 s under `%TEMP%`, `CONQUEROR_STATE_DIR` under `%TEMP%`, and `CONQUEROR_FRAMETIMES`.
Close each test window by its process id.

1. Export with Encode again: the panel and the editor strip show the percent, the speed and the time left. The
   result is next to the source. The source is not changed.
2. During that export: scrub, split, undo in the editor, and change folders. Record the frame times: the median,
   the 95th percentile and the worst frame build, and the worst interval. The target is no frame build over
   16 ms. Write the numbers in the work log entry.
3. Two exports in sequence: the second waits, then runs.
4. Stop in the middle (`:edit stop` and the Stop button): no file and no temporary folder stay.
5. A failed export: a target folder with a deny entry (as in step 3); and a Copy export with
   `CONQUEROR_FFMPEG` set to the fake tool and `VEDIT_FAKE_MODE=nospace` (the simulated full disk). No file stays,
   and the panel shows the "no space" text.
6. Replace: the original goes to the Recycle Bin, the new video has the name of the original. The toast Undo gives
   the original back, and the new video has an "(edited)" name. Then delete the fixture items, and check that the
   Recycle Bin has no fixture item.
7. A crash: start an export, kill the test Conqueror by its process id, start it again: the recovery toast shows,
   and no temporary file stays.
8. Close the window during an export: the "Stop the export?" sheet shows. "Keep exporting" keeps the window.
9. Navigation still works (the project rules): an empty folder, a nested folder, an invalid path, Back and Up.
10. Take a Bare capture of the panel and the strip (Liquid dark, Normal light) and a short recording with real
    interactions (export, progress, stop). Keep them under `%TEMP%`.
11. `docs/notes/video-editor.md`: replace "What the export task must do" with a section "The export" (the queue,
    the sequence, the journal and recovery, Replace and Undo, the check, the limits).
12. Add the work log entry at the top (Changed, Checked, Open). Correct the text of the `:edit` entry in the new
    entry: the bundled build has no libx264, and `build_encode` uses `libopenh264`, then `h264_mf`, then `mpeg4`.
    It never chooses a hardware encoder. Do not set the task to done in the task list.

Checks: all prose is in ASD-STE100 Simplified Technical English; `git status` shows changes only in the files of
this plan.

## 4. Risks

Data loss:

- **The original.** No step writes outside `temp_dir` (check 1 of section 2.3), each command has `-n`, and no move
  uses a replace flag, also in the recovery. Replace removes the original only through `ops_delete` to the Recycle
  Bin, and only after the new video passed the check and was flushed. When the recycle fails, the original stays
  and the new video gets a free name.
- **The shell's question for a large item.** `FOF_WANTNUKEWARNING` asks the user before a permanent delete. Only
  the user can choose it. Then no Undo is possible, and the text tells it.
- **A half file with the final name.** The data is flushed before the rename, and the rename is atomic on one
  volume. A crash or a power loss leaves the output under its temporary name; the journal tells the recovery what
  to do.
- **The recovery deletes wrong files.** It deletes only listed leaf names that match the patterns, only in a folder
  whose name matches the GUID pattern, never a tree, and never a file of a live export (the lock).
- **Undo of Replace.** It checks the identity of the new file, renames it to a free name (never deletes it), and
  restores the original with no replace. When the restore fails, it renames the new file back.
- **The source changes during the export.** The sources are checked before the start, after the steps and before
  the recycle.

Threads:

- The export thread owns the plan. The UI reads only the progress and the result under a lock.
- The replace hand-over: the export thread waits on an event for `vedit_export_continue` or the stop. The UI
  answers in the next frame. At quit, the stop wins.
- `ops_delete` runs on its own worker with COM. The export thread only waits for it.
- At quit: stop the export, join (the kill, then the clean-up of at most 10 s), then free the queue.

Process isolation and security:

- ffmpeg and ffprobe get three handles only, `-protocol_whitelist file`, and full paths through `win_arg_append`.
- The tree kill checks the creation time, so a reused process id is not killed.
- `plat_recycle_restore` accepts only a `$R` item in a `$Recycle.Bin` folder.
- The journal is in the state folder of the user. The recovery refuses a relative path and a name that does not
  match a pattern.

Other:

- The `made` item of a delete may have no file system path on some Windows builds. Then `plat_recycle_find` reads
  the `$I` files (section 2.2).
- A network folder has no Recycle Bin. The shell then asks about a permanent delete (see above).
- The notices are many (about 60 libraries and their dependencies). Mark each text that could not be confirmed.
- The live "disk full" check is simulated. A real full disk needs a small volume (for example a VHD), and that
  needs an administrator.

## 5. What needs the owner

- A Narrator run of the panel, the editor strip, the new sheet choices and the close sheet.
- A legal review of `licenses/ffmpeg` (the notices and the source offer of the LGPL libraries).
- `tools/test_installer.ps1` on a clean machine or account (a real install is on this account).
- A real full disk (a small USB drive or a VHD), and Replace on a network folder (no Recycle Bin).
