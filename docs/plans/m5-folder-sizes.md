# Plan: Milestone 5, folder sizes

Task: the task list, Milestone 5, "Folder sizes". Specification: PRODUCT_SPEC.md, "Folder sizes at a glance".
Wording: `docs/notes/m5-wording.md`, section "Folder sizes at a glance". Use the strings exactly as written there.
Manual test: `docs/notes/m5-manual-test.md`, step 10.

## 1. What exists now

- `src/dirsize.c` / `dirsize.h`: `dirsize_scan` gives bytes, files, folders, skipped and `complete`. It opens no
  file. It does not follow junctions or directory symlinks. It polls a cancel flag.
- `src/fs.c`: `fs_watch_start` watches one folder only (not its subtree). `FsEntry.id` is the file ID, or a hash
  of the name if the volume gives no ID. `fs_volume` gives the volume serial number.
- `src/db.c`: one writer thread, numbered migrations (the last one is 10), settings in memory.
- `src/watch.c` is the video watch history. It is not the folder watcher. This task does not change it.
- `src/ui_files.c`: the Size cell is empty for folders. `src/ui_panels.c` (`ui_summary`) adds the sizes of the
  selected files only. Conqueror has no tooltip component.
- `src/ops.h`: `ops_identity` gives the volume and file ID of a path. `ops_inside` tests path containment.
- `src/util.h`: `fmt_size` formats a size ("12.4 GB"). It follows the unit setting (key `sizes.binary`,
  `app.size_binary`, `fmt_size_units`). `util.c` is in `splorer_core`, so `sizes.c` can call it.
- The More menu is in `src/ui_panels.c` (`MENU_MORE`), not in `ui_chrome.c`.
- File-operation jobs end in two places: `src/ui_ops.c` (`ops_finished`, near line 467) and `src/ui_transfer.c`
  (`ops_finished`, near line 778).

## 2. Design decisions

### 2.1 One new core module: `src/sizes.c`, `src/sizes.h`

The module is in `splorer_core` (no Bare), so a headless test can link it. It owns the cache, the queue, the
worker threads, the subtree watcher and the display text. The UI thread never waits for the disk in this module.

Public interface (the coder can adjust names, but must keep the behavior):

```c
typedef enum SizeState { SIZE_NONE, SIZE_CALCULATING, SIZE_COMPLETE, SIZE_PARTIAL, SIZE_UNAVAILABLE } SizeState;
typedef enum SizeWhy { SIZE_WHY_NONE, SIZE_WHY_AUTO_OFF, SIZE_WHY_ON_DEMAND, SIZE_WHY_CHANGED,
                       SIZE_WHY_DENIED, SIZE_WHY_OFFLINE, SIZE_WHY_GONE } SizeWhy;
typedef enum SizePlace { SIZE_PLACE_LOCAL, SIZE_PLACE_ON_DEMAND } SizePlace;
typedef struct SizeInfo {
    SizeState state; SizeWhy why;
    bool has_total;        /* bytes, files, folders, skipped are valid */
    bool cached;           /* the total was not calculated in this run */
    bool recalculating;    /* a new calculation is queued or in progress; the old total stays visible */
    uint64_t bytes, files, folders, skipped;
    uint32_t duration_ms;
} SizeInfo;

void      sizes_load(void (*wake)(void));        /* after db_open */
void      sizes_free(void);                      /* before db_close */
bool      sizes_auto(void);  void sizes_set_auto(bool on);     /* setting "sizes.auto", default on */
uint64_t  sizes_revision(void);                  /* changes when a visible value can change */
SizePlace sizes_place(const wchar_t *dir);       /* cached for each folder; no network access */
SizeInfo  sizes_get(uint32_t volume, uint64_t id);             /* memory only */
bool      sizes_get_path(const wchar_t *path, SizeInfo *out);  /* memory only; for search results */
void      sizes_want(uint32_t volume, uint64_t id, const wchar_t *path, SizePlace place);  /* a visible folder */
void      sizes_calculate(uint32_t volume, uint64_t id, const wchar_t *path);   /* Calculate now, Recalculate */
void      sizes_watch(const wchar_t *dir);  void sizes_unwatch(const wchar_t *dir);  /* counted references */
void      sizes_invalidate_path(const wchar_t *path);          /* the folder at path and all its ancestors */
int       sizes_distinct_roots(const wchar_t *const *paths, int n, bool *keep);   /* overlapping roots once */
/* Text, UTF-8, from docs/notes/m5-wording.md. Format each size with fmt_size (util.h), so that folders and
   files use the same unit setting. Make the text each frame; do not keep formatted text in the cache. */
void      sizes_cell_text(const SizeInfo *s, char *out, int cap);
void      sizes_spoken_text(const SizeInfo *s, char *out, int cap);
void      sizes_tooltip_text(const char *folder, const SizeInfo *s, char *out, int cap);
```

### 2.2 Cache

- Key: volume serial number and the 64-bit file ID of the folder. The database is per Windows user
  (`%LOCALAPPDATA%\Conqueror\state.db`), which gives the user scope.
- New migration in `src/db.c` (the next free number; 11 if no other session added one):

  ```sql
  CREATE TABLE folder_sizes (
    volume INTEGER NOT NULL, folder_id INTEGER NOT NULL, path TEXT NOT NULL,
    bytes INTEGER NOT NULL, files INTEGER NOT NULL, folders INTEGER NOT NULL, skipped INTEGER NOT NULL,
    duration_ms INTEGER NOT NULL, calculated_at INTEGER NOT NULL, stale INTEGER NOT NULL DEFAULT 0,
    PRIMARY KEY (volume, folder_id)) WITHOUT ROWID;
  CREATE INDEX idx_folder_sizes_when ON folder_sizes (calculated_at);
  ```

  The table stays in `state.db`, as `media_cache` does. `docs/notes/schema.md` recommends a separate `cache.db`;
  that is not necessary now, because the table can be deleted and built again without loss.
- `sizes_load` reads all rows into memory with `db_call` (as `watch_load` does). If there are more than 20,000
  rows, delete the oldest rows first. `sizes_get` reads memory only, so the file list can call it for each row
  in each frame.
- A second index in memory maps the normalized path (lower case, no `\\?\` prefix, no trailing separator) to the
  key. It is used for ancestors and for search results.
- The worker gets the identity again with `ops_identity(path)` before it scans. If that identity is not the same
  as the requested key (a name hash, or the path now names a different folder), the result is kept in memory for
  this run only and is not written to the database.
- Only complete and partial totals are written. "Unavailable" is kept in memory only.
- If the path of a known key changes (a rename or a move on the same volume), update the path and keep the total.
- If the database is not saved (`DB_NOT_SAVED`), the module works in memory only.

### 2.3 Flags of a cache entry

- `stale`: the watcher or a file operation reported a change below this folder. It is written to the database.
- `verified`: the total was calculated in this run, and the parent folder was watched from then until now.
  An entry read from the database starts as not verified. `sizes_unwatch` clears `verified` for the children of
  that folder, because changes can be missed after that.

Result for the display (`sizes_get`):

| Entry | Automatic on, local | Automatic off, or on-demand place |
| --- | --- | --- |
| None | `SIZE_CALCULATING` after `sizes_want` | `SIZE_NONE`, why `AUTO_OFF` or `ON_DEMAND` |
| Total, verified | the total | the total |
| Total, not verified | the total, `cached`, `recalculating` (low priority) | the total, `cached` |
| Total, stale | the total, `recalculating` | `SIZE_NONE`, why `CHANGED` (the cell is empty) |
| Failed in this run | `SIZE_UNAVAILABLE` with the reason | the same |

Only `complete` with zero bytes shows `0 KB`. A partial total always shows `At least …`.

### 2.4 Queue and workers (bounded)

- Two worker threads. One lock (`SRWLOCK` or `CRITICAL_SECTION`) protects the map, the queue and the watch list.
  No lock is held during a scan, a database call or the wake callback.
- At most 256 requests wait. A request has a priority: forced (Calculate now, Recalculate), then missing totals,
  then stale totals, then not-verified totals. In one priority, the request that was wanted last is first.
- `sizes_want` is called for each visible folder row in each frame. It only updates a "last wanted" time and adds
  a request if one is necessary. It does no input or output.
- An automatic request that was not wanted for 2 s is removed before it starts. An automatic scan in progress is
  cancelled (the `cancel` flag of `dirsize_scan`) if its folder was not wanted for 3 s. A forced scan continues
  until it is complete, the drive goes away, or the application closes.
- Automatic scans run with `THREAD_MODE_BACKGROUND_BEGIN` (low input/output priority) so that the folder listing
  stays fast. Forced scans run at normal priority.
- An automatic scan runs at full speed for 0.5 s. After that it works for a quarter of the time (`dirsize_rest`), so the
  fans stay quiet.
- A total that is stale or not verified is calculated again not earlier than `max(5 s, 40 × the last duration)` after its
  last scan, and after one hour at most. This is also true after a restart and when the user comes back to a folder. A stale
  folder must also have 2 s without a new change. Until then the old total shows as a cached result.
- A change wakes the window only when a total becomes stale, not for each write. One timed wake (`S.due`) comes when a visible
  total can be calculated again.
- After a scan: `DIRSIZE_NOT_FOUND` gives "gone"; `DIRSIZE_DENIED` gives "denied"; `DIRSIZE_NOT_A_FOLDER` gives
  "gone". If the result has skipped folders, examine the root again (`GetFileAttributesW`): if the root is gone
  or the device is not ready, the result is "offline" and is not cached (a drive that was removed during the
  scan). A cancelled scan stores nothing.
- Each result increases `sizes_revision` and calls `wake` (thread-safe `app_wake`).
- `sizes_free`: set all cancel flags, stop the watcher, wait for the threads for 2 s at most. If a thread is
  still in a slow network call, do not free the shared state (the process exits immediately after).

### 2.5 Places that are on demand

`sizes_place(dir)` gives `SIZE_PLACE_LOCAL` only if the path has a drive letter, `GetDriveTypeW` of the root is
`DRIVE_FIXED`, and the folder is not in a cloud sync root. UNC paths, `DRIVE_REMOTE`, `DRIVE_REMOVABLE`,
`DRIVE_CDROM`, `DRIVE_RAMDISK` and unknown types are on demand. For UNC paths decide from the path text only (no
network access). Cloud: read the sync root paths one time from
`HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\SyncRootManager\*\UserSyncRoots` (wide registry API) and
compare path prefixes; also treat a folder row with `FS_ATTR_OFFLINE` or `FS_ATTR_RECALL` as on demand. The
result for a folder is cached in memory. On-demand places are never scanned automatically and never watched.

### 2.6 Invalidation

- The module has its own watcher thread. `sizes_watch(dir)` opens the folder with `FILE_LIST_DIRECTORY` and
  `FILE_FLAG_OVERLAPPED | FILE_FLAG_BACKUP_SEMANTICS` and calls `ReadDirectoryChangesW` with the subtree flag, a
  64 KB buffer, and the filters for file name, folder name, size and last write. At most 32 folders are watched.
  If there is no free slot, the folder is not watched and its children stay not verified.
- For each record: the first path component names a child of the watched folder. Mark the entry of that child
  stale. Mark the watched folder and all its ancestors stale (path index). A move between two folders in the
  watched tree gives a "removed" record and an "added" record, so both parents become stale. A rename in one
  folder (old name, new name) makes that parent stale one time.
- Overflow (`ERROR_NOTIFY_ENUM_DIR`, or zero bytes returned): mark all cached children of the watched folder
  stale, and the ancestors.
- File operations of Conqueror: when a transfer, delete, rename or new-item job ends, the UI calls
  `sizes_invalidate_path` for the parent folder of each source and for each destination folder (each distinct
  folder one time). This gives both parents of a move, also when one of them is not watched.
- Changes made when Conqueror did not run, or outside watched trees: the entry is not verified, so it is
  calculated again at low priority when it is visible (automatic on). The old total stays on the screen.
- `tabs.c` calls `sizes_watch` / `sizes_unwatch` at the two places where it calls `fs_watch_start` /
  `fs_watch_stop`, for local places only.

### 2.7 User interface

New file `src/ui_sizes.c` holds all new UI code. Other UI files get small calls only.

- **Size cell and tile line** (`ui_files.c`): for a folder row in a folder listing (`t->shown == t->list`,
  `LOC_DIR`), call `sizes_want` (only when the listing is not `FS_LOADING`) and `sizes_get`, then show
  `sizes_cell_text` in the Size column (Details) and as a muted line below or beside the name (List and
  Thumbnails). The text can be longer than the column (`At least 4.2 GB (1 folder skipped)`): use ellipsis; the
  tooltip has the full text. File rows do not change.
- **Search results**: no automatic calculation. A folder row shows a cached total if `sizes_get_path` finds one.
  Calculate now works there.
- **Screen reader** (`spoken_details`): after "Folder", add `sizes_spoken_text` without the folder name
  ("Folder, 12.4 GB, modified …", "Folder, calculating size, …"). Set `.a11y.help` of the row to the tooltip text.
- **Tooltip**: `ui_sizes.c` draws one floating panel (role `BARE_ROLE_TOOLTIP`) with `sizes_tooltip_text`. It
  appears after the pointer stays on the Size cell or tile line for 500 ms, and for the row with keyboard focus
  after 800 ms without input. Esc, a key press, a click or scrolling closes it. Draw it at the same level as the
  context menu so that the list does not clip it. Keep it inside the window. Use the motion values of `look.c`.
- **Sort by Size** (`tabs.c`): `fs.c` sorts folders with size 0. When the sort key is Size and the tab shows a
  folder listing, build `t->view` so that folders are in order of their bytes (`desc` applies; folders without a
  total come after all folders with a total). Build it again when `sizes_revision` changes, but not more often
  than each 500 ms. After each new order, map `t->anchor` and keep the focused or selected row at the same
  position on the screen (adjust the scroll by the row's displacement). Results that arrive when the sort key is
  not Size change text only, so rows do not move.
- **Selection total** (`tabs.c` `update_sel_stats`, `ui_panels.c` `ui_summary`): add to `Tab` the fields
  `sel_dir_bytes`, `sel_dir_skipped`, `sel_dir_state` and `sel_sizes_revision`. Build the paths of the selected
  items, call `sizes_distinct_roots`, and add only the kept roots (a file in a selected folder is not added
  again). Text from the wording note: `{count} folders selected: {size}` when only folders are selected,
  `Selected: {size}` for a mix, `Selected: at least {size} ({count} folders skipped)`,
  `Calculating selected size…`, `Selected: size unavailable`. If no selected folder has a total and none is in
  progress, keep the text that exists now. Calculate again when the selection or `sizes_revision` changes.
- **Actions**: `ui_sizes_calculate(Tab *t, bool again)` in `ui_sizes.c`. Context menu (`ui_context.c`): a row
  `Calculate now` when a selected folder has no total, or `Recalculate` when it has one. Palette
  (`ui_palette.c`): `Calculate now` and `Recalculate` with the descriptions of the wording note. The four toasts
  of the wording note (no folder selected, gone, no permission, offline) go through `app_toast`. Do a fast
  `fs_kind` examination of a local folder before the request, so that "gone" shows immediately.
- **Setting**: `Calculate folder sizes automatically`, default On, key `sizes.auto`. `sizes.c` reads and writes
  it (`db_get_bool` / `db_set_bool`), so `main.c` needs no settings code. Add a toggle in the Files card of
  `ui_settings.c`, an entry in the palette, and an entry in the More menu (`MENU_MORE` in `ui_panels.c`). When it
  changes to On, visible folders without a total start (the next frame's `sizes_want` does this).
- **`main.c`**: two lines only: `sizes_load(app_wake);` after `watch_load();` and `sizes_free();` before
  `watch_free();`.
- Both appearances use the same code. Do not add an animation to recycled rows.

### 2.8 Limits that this plan accepts

- A volume without file IDs has no saved cache (memory only).
- An external USB hard disk can report `DRIVE_FIXED`; it is then treated as local.
- The fixed-GB unit preference is not built (the wording note says so).
- The 128-bit file IDs of ReFS are cut to 64 bits, as in `fs.c`.

## 3. Steps

### Step 1 (hard): the size engine, cache and invalidation

Reasons for "hard": threads, overlapped Win32 change notifications, a database migration.

Files: new `src/sizes.c`, `src/sizes.h`, `tests/test_sizes.c`; `src/db.c` (append one migration only);
`CMakeLists.txt` (add `src/sizes.c` to `splorer_core` and `sizes` to the test list: two small edits).
The last migration in `db.c` is 10 now, so the new one is 11. `tests/test_db.c` uses `db_schema_latest()`, so it
needs no change.

Work: sections 2.1 to 2.6, and the three text functions with the exact strings of the wording note (singular
and plural forms, `Calculated just now.` / `Cached result. Choose Recalculate to update it.` /
`Recalculating…`, the six reasons, the line `Automatic size calculation is off.` for a cached total when the
setting is off, durations such as `0.8 s`).

Checks (`tests/test_sizes.c`, fixture below `%TEMP%`, `CONQUEROR_STATE_DIR` set to a fixture folder):

1. A nested tree with known sizes: `sizes_calculate`, wait for the revision, the total is complete and correct.
   After `sizes_free`, `db_close`, `db_open`, `sizes_load`, the same total is there with `cached` true.
2. An empty folder is complete with 0 bytes and the cell text `0 KB`. A folder with a denied child (`icacls`
   deny, as `tests/test_dirsize.c` does) is partial, with `At least … (1 folder skipped)`, never `0 KB`.
3. A junction cycle and hard links give the totals that `test_dirsize` expects.
4. Watcher: watch `P`, calculate `P\a` and `P\b`, write a file in `P\a\deep`: `P\a` becomes stale in 3 s and
   `P\b` does not. An ancestor entry of `P` becomes stale.
5. Move `P\a\x` to `P\b\x` (`MoveFileExW`): `P\a` and `P\b` are both stale.
6. `sizes_invalidate_path` marks the folder and each ancestor that has an entry.
7. Automatic off: `sizes_want` adds no request and `sizes_get` gives `SIZE_NONE` with `AUTO_OFF`;
   `sizes_calculate` still works. A stale total with automatic off gives `SIZE_NONE` with `CHANGED`.
8. `sizes_place`: `\\server\share\x` and a `DRIVE_REMOVABLE` style path that does not exist give on demand
   without a delay (measure less than 50 ms); the fixture folder gives local. `sizes_want` with on demand adds
   no request.
9. A folder deleted before the scan gives `SIZE_UNAVAILABLE` with `GONE`, and no database row.
10. Drive removed during a scan: `subst` a free letter to a fixture with many files, start `sizes_calculate`,
    remove the `subst` from the progress of the scan (or after a short sleep): the result is unavailable or a
    correct total, never a wrong complete total in the cache. Skip the case with a message if `subst` fails.
11. Rename a calculated folder: `sizes_want` with the new path keeps the total.
12. `sizes_distinct_roots`: `{A, A\B, A\B\c.txt, AB, a\}` keeps `A` and `AB` only (case does not matter).
13. 1,000 calls to `sizes_want` for different folders: at most 256 wait; `sizes_free` returns in 3 s.
14. Each cell, spoken and tooltip string is compared with the wording note for each state.

Then `cmake --build build-sizes --config Release` with no new warnings and `ctest --test-dir build-sizes -C
Release` with all tests passed. Run `test_sizes` 20 times in a loop to find timing faults.

### Step 2 (normal): the interface

Files: new `src/ui_sizes.c`; `CMakeLists.txt` (add `src/ui_sizes.c` to `Conqueror`: one line); `src/app.h`
(new `Tab` fields and the `ui_sizes_*` declarations); `src/tabs.c`; `src/ui_files.c`; `src/ui_panels.c`;
`src/ui_context.c`; `src/ui_palette.c`; `src/ui_settings.c`; `src/ui_panels.c` (also the More menu entry);
`src/main.c` (two lines); `src/ui_ops.c` and `src/ui_transfer.c` (the `sizes_invalidate_path` calls after
`ops_finished` only).

Other sessions change `src/main.c`, `src/ui_settings.c`, `src/ui_files.c` and other `src/ui_*.c` files at this
time. Read each file again immediately before each edit. Make each edit a few lines that call into
`ui_sizes.c`. Do not move or format other text.

Work: section 2.7.

Checks:

1. Build `build-sizes` (Release); `ctest` passes. If the build fails in a file of another session, wait one
   minute and build again (five times at most) and report it.
2. Make a fixture below `%TEMP%` (a nested folder, an empty folder, a folder with a denied child, a folder with
   many files) and a fixture state folder (`CONQUEROR_STATE_DIR`). Start `build-sizes\bin\Release\Conqueror.exe`
   on the fixture.
3. Bare capture and a short recording with real input, in Normal and in Liquid: `Calculating…` changes to a
   size; `0 KB`; `At least … (1 folder skipped)`; the tooltip by pointer and by keyboard focus; Details, List and
   Thumbnails; the selection total for two folders.
4. `Recalculate` from Ctrl+K: the old size stays until the new one arrives and the focused row does not move.
   `Calculate now` from the context menu with the setting Off. The four toasts.
5. Sort by Size during calculation: folders are in order of bytes, folders without a total are last, and the
   selected row stays at the same position on the screen.
6. Setting Off: a new folder has an empty cell and the correct tooltip; cached totals stay. Setting On again:
   visible folders start.
7. Navigation checks from the project rules: an empty folder, a nested folder, an invalid path, Back and Up. Start the
   application again: cached totals show in the first frame of the listing.
8. Move a folder between two visible folders with Conqueror (cut and paste): the two parents show new totals.

### Step 3 (normal): measurement, acceptance and records

Files: `README.md` (a short "Folder sizes" part: what is counted, on-demand places, the setting, the limits of
section 2.8), the work log (append one entry at the top position that the file uses; do not change other
entries), the task list (mark this one task `[x]`; no other line).

Work and checks:

1. Measure live frame times (not a fixed-clock recording) in a folder with 200 subfolders while totals arrive,
   and with idle totals: no redraw when nothing changes (the queue is empty and no tooltip shows).
2. Measure the first-row time of a large fixture (`tools/make_fixture.ps1`, `bench_fs` and `fs_timing`) with
   cold totals, automatic On and Off. The difference must be in the noise; record the numbers in the work log.
3. Do step 10 of `docs/notes/m5-manual-test.md` in the two appearances, without the network and removable part.
4. Acceptance list of the specification: empty folder, junction cycle, hard links, denied children, a rename
   across parents, a drive removed during calculation (the `subst` test). Record each result.
5. Look for leftovers: no fixture or state folder stays below `%TEMP%`; no build output, capture or listing of
   personal folders is added to the repository.

## 4. Risks

Data loss
- The feature only reads the file system. It writes only to its own table. `dirsize_scan` opens no file, so
  online-only cloud files are not downloaded.
- The migration only creates a table. Never edit a migration that exists. If another session adds a migration
  with the same number at the same time, take the next number and tell the coordinator.
- A wrong total can cause a wrong decision by the user (for example, to delete a folder). So: a partial result
  always says `At least`; a cancelled or failed scan stores nothing; zero shows only for a complete empty folder.

Threading
- Race between the UI thread, two workers, the watcher thread and the database writer: one lock, no lock held
  during input/output or callbacks; copy the path into the request.
- A watcher record can arrive during a scan of the same folder: keep a "changed during scan" flag and store the
  result as stale, so that it is scanned again later.
- Stopping: a scan in a slow network call must not block the exit (2 s limit in `sizes_free`).
- `sizes_free` must run before `db_close`; a job that is refused after the close must still free its context.
- Scan storms: the 2 s quiet time and the `10 × duration` limit of section 2.4.

Security and privacy
- Paths in the table are the user's folder names. They stay in the per-user database. Do not write them to a
  log, a capture or a commit.
- A junction or symlink must not cause a scan outside the folder: `dirsize_scan` skips them; the worker also
  opens the root with `FILE_FLAG_OPEN_REPARSE_POINT` semantics through `ops_identity` and does not scan a root
  that is a link.
- Use bound parameters in all SQL. Use wide Win32 calls and `\\?\` paths for long names.
- Never scan or watch a network, removable or cloud place automatically (traffic, cost, credentials prompts).

Shared work
- `src/main.c`, `src/ui_files.c`, `src/ui_settings.c`, `src/ui_panels.c`, `src/app.h`, `src/db.c` and
  `CMakeLists.txt` are changed by other sessions. Small edits only; never write a full file again.

## 5. Parts that need the owner at the machine

- Narrator reading of the size states and the tooltip (accessible name and description) in the two appearances.
- A real network share, a real removable drive and a OneDrive (cloud) folder: cells stay empty until Calculate
  now; no placeholder is downloaded; a real drive removed during a calculation gives `Unavailable`.
