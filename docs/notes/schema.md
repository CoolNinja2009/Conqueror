# SQLite schema draft

Draft relational schema for BareSplorer's per-user persistent state, derived from `PRODUCT_SPEC.md` ("Persistent state", "The main window", "Video thumbnails and playback", "File management", "Usability requirements from public reports") and current runtime types in `src/app.h` / `src/fs.h`.

This is a design draft for `claude` to refine when implementing persistence.

## Storage conventions and pragmas

- **Database file**: per-Windows-user path such as `%LOCALAPPDATA%\BareSplorer\state.db`.
  - Keep disposable caches (poster thumbnails, folder-size cache, fallback filename index) in a separate `cache.db` (or clearly isolated tables) so cache eviction or rebuilding never risks losing settings, favorites, or watch history (`PRODUCT_SPEC.md`: *"Cache evictions must preserve bookmarks and watch history."*).
- **Write model** (`PRODUCT_SPEC.md`): SQLite amalgamation, single dedicated write queue/thread, explicit transactions (`BEGIN IMMEDIATE ... COMMIT`), and startup pragmas:

  ```sql
  PRAGMA journal_mode = WAL;
  PRAGMA synchronous = NORMAL;
  PRAGMA foreign_keys = ON;
  PRAGMA busy_timeout = 5000;
  ```

- **Encoding**: store strings and paths as UTF-8 (`TEXT`), matching the Bare UI boundary (`src/util.h`).
- **Path canonicalization**: before storing or looking up `norm_path`, normalize via `path_normalize` (absolute, backslashes, no trailing backslash except roots like `C:\` or `\\server\share\`) and fold case consistently (e.g. Windows ordinal/invariant lowercase) so opening the same folder from Home, a drive path, or a restored tab hits the same row.
- **Timestamps**: Unix epoch milliseconds in UTC (`INTEGER`, e.g. `1796381268000`) for app events; Win32 `FILETIME` (`INTEGER`, 100-ns ticks since 1601-01-01 UTC) where matching directly against `FsEntry.mtime` / filesystem metadata.

---

## 1. Schema migrations (`schema_migrations`)

Tracks applied forward-only migrations in order. On startup, check `MAX(version)` (and/or `PRAGMA user_version`), then apply pending migrations inside a transaction.

```sql
CREATE TABLE IF NOT EXISTS schema_migrations (
    version     INTEGER PRIMARY KEY,
    name        TEXT    NOT NULL,
    applied_at  INTEGER NOT NULL
);
```

---

## 2. Settings (`settings`)

Typed-as-text key/value store for user preferences, appearance (`src/app.h`), layout defaults, and privacy/clear controls. Keeping this key/value avoids a migration for every new preference flag.

```sql
CREATE TABLE IF NOT EXISTS settings (
    key         TEXT    PRIMARY KEY,
    value       TEXT    NOT NULL,   -- JSON scalar/object or canonical string ("1", "0", "liquid")
    updated_at  INTEGER NOT NULL
);
```

Expected initial keys (matching `App` in `src/app.h` and `PRODUCT_SPEC.md`):

- Appearance & layout: `appear` (`liquid` | `normal`), `dark` (`0` | `1`), `follow_system_theme`, `reduced_motion`, `high_contrast`, `clear_glass`, `preview`, `sidebar`, `show_hidden`, `col_widths` (JSON array `[name, modified, type, size, duration]`).
- Startup & navigation: `restore_session` (`0` | `1`), `command_history_enabled`, `units_mode` (`adaptive_decimal` | `fixed_gb` | `binary`), `auto_folder_sizes`.
- Search & integrations: `whole_volume_search_opt_in`, `search_roots` (JSON array), `vscode_path`, `hidden_context_actions` (JSON), `pinned_context_actions` (JSON).
- Media: `hover_video_preview`, `private_playback`, `preferred_player` (`mpv` | `vlc`).

---

## 3. Tabs, windows, and history (`windows`, `tabs`, `tab_history`, `closed_tabs`)

Supports restoring the previous session, split view (two panes per window, each with its own tabs and history), moving tabs between windows, and reopening closed tabs (`Ctrl+Shift+T`).

```sql
CREATE TABLE IF NOT EXISTS windows (
    id            INTEGER PRIMARY KEY,
    x             INTEGER NOT NULL,
    y             INTEGER NOT NULL,
    width         INTEGER NOT NULL,
    height        INTEGER NOT NULL,
    maximized     INTEGER NOT NULL DEFAULT 0,
    split_enabled INTEGER NOT NULL DEFAULT 0,
    split_ratio   REAL    NOT NULL DEFAULT 0.5,
    focused_pane  INTEGER NOT NULL DEFAULT 0 CHECK (focused_pane IN (0, 1)),
    active_tab_l  INTEGER,  -- active tab id in left/single pane
    active_tab_r  INTEGER,  -- active tab id in right split pane (NULL when not split)
    updated_at    INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS tabs (
    id            INTEGER PRIMARY KEY,
    window_id     INTEGER NOT NULL REFERENCES windows(id) ON DELETE CASCADE,
    pane_index    INTEGER NOT NULL DEFAULT 0 CHECK (pane_index IN (0, 1)),
    position      INTEGER NOT NULL,   -- tab strip order within pane
    loc_kind      TEXT    NOT NULL CHECK (loc_kind IN ('home', 'thispc', 'dir', 'search', 'archive')),
    path          TEXT,               -- normalized path for 'dir'/'archive'; NULL for virtual views
    title         TEXT    NOT NULL,
    filter_text   TEXT    NOT NULL DEFAULT '',
    sort_col      TEXT    NOT NULL DEFAULT 'name' CHECK (sort_col IN ('name', 'date', 'type', 'size', 'duration', 'watched')),
    sort_desc     INTEGER NOT NULL DEFAULT 0,
    view_mode     TEXT    NOT NULL DEFAULT 'details' CHECK (view_mode IN ('details', 'list', 'tiles')),
    scroll_y      REAL    NOT NULL DEFAULT 0.0,
    focus_name    TEXT    NOT NULL DEFAULT '',  -- focused item name for restore
    hist_pos      INTEGER NOT NULL DEFAULT 0,   -- index into tab_history.seq
    updated_at    INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_tabs_window_pane_pos
    ON tabs(window_id, pane_index, position);

CREATE TABLE IF NOT EXISTS tab_history (
    id            INTEGER PRIMARY KEY,
    tab_id        INTEGER NOT NULL REFERENCES tabs(id) ON DELETE CASCADE,
    seq           INTEGER NOT NULL,   -- 0..N navigation order (oldest = 0)
    loc_kind      TEXT    NOT NULL CHECK (loc_kind IN ('home', 'thispc', 'dir', 'search', 'archive')),
    path          TEXT,
    focus_name    TEXT    NOT NULL DEFAULT '',
    scroll_y      REAL    NOT NULL DEFAULT 0.0,
    UNIQUE(tab_id, seq)
);

CREATE TABLE IF NOT EXISTS closed_tabs (
    id            INTEGER PRIMARY KEY,
    closed_at     INTEGER NOT NULL,
    loc_kind      TEXT    NOT NULL CHECK (loc_kind IN ('home', 'thispc', 'dir', 'search', 'archive')),
    path          TEXT,
    title         TEXT    NOT NULL,
    sort_col      TEXT    NOT NULL DEFAULT 'name',
    sort_desc     INTEGER NOT NULL DEFAULT 0,
    view_mode     TEXT    NOT NULL DEFAULT 'details',
    scroll_y      REAL    NOT NULL DEFAULT 0.0,
    focus_name    TEXT    NOT NULL DEFAULT '',
    hist_pos      INTEGER NOT NULL DEFAULT 0,
    history_json  TEXT    NOT NULL DEFAULT '[]'  -- serialized Visit list for reopen
);

CREATE INDEX IF NOT EXISTS idx_closed_tabs_recent ON closed_tabs(closed_at DESC);
```

Notes:
- Reopening a closed tab pops the newest row from `closed_tabs`, recreates a `tabs` + `tab_history` entry, and trims `closed_tabs` to `MAX_CLOSED` (currently `16` in `src/app.h`).
- Moving a tab between windows updates `tabs.window_id`, `pane_index`, and `position`.

---

## 4. Favorites (`favorites`)

Stores left-pane pinned folders and pinned searches (`PRODUCT_SPEC.md`: *"The left pane contains Home, pinned folders, known folders, This PC..."* and *"Power features include pinned searches"*).

```sql
CREATE TABLE IF NOT EXISTS favorites (
    id            INTEGER PRIMARY KEY,
    kind          TEXT    NOT NULL CHECK (kind IN ('folder', 'search')),
    label         TEXT    NOT NULL,
    norm_path     TEXT,               -- target folder (for 'folder') or search root (for 'search')
    display_path  TEXT,               -- original casing for UI display
    query_json    TEXT,               -- NULL for 'folder'; serialized query/scope/filters for 'search'
    position      INTEGER NOT NULL,   -- sidebar order
    created_at    INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_favorites_kind_pos ON favorites(kind, position);
```

---

## 5. Saved folder views (`saved_views`)

Satisfies the folder-view requirements in `PRODUCT_SPEC.md`:

- Scopes: **"This folder"** (`folder`), **"This folder and subfolders"** (`subtree`), and **"All folders"** (`global`).
- Persists `group_by` (including `none`), visible columns, column widths, density, view mode, and sort order.
- Resolving known folders (like Downloads opened from Home) to their canonical `norm_path` before lookup ensures Home -> Downloads, `C:\Users\...\Downloads`, and a restored tab after restart resolve to the exact same saved view.

```sql
CREATE TABLE IF NOT EXISTS saved_views (
    id            INTEGER PRIMARY KEY,
    scope         TEXT    NOT NULL CHECK (scope IN ('folder', 'subtree', 'global')),
    norm_path     TEXT    NOT NULL DEFAULT '',  -- canonical path for 'folder'/'subtree'; '' for 'global'
    view_mode     TEXT    NOT NULL DEFAULT 'details' CHECK (view_mode IN ('details', 'list', 'tiles')),
    sort_col      TEXT    NOT NULL DEFAULT 'name' CHECK (sort_col IN ('name', 'date', 'type', 'size', 'duration', 'watched')),
    sort_desc     INTEGER NOT NULL DEFAULT 0,
    group_by      TEXT    NOT NULL DEFAULT 'none' CHECK (group_by IN ('none', 'name', 'date', 'type', 'size')),
    density       TEXT    NOT NULL DEFAULT 'standard' CHECK (density IN ('compact', 'standard', 'comfortable')),
    columns_json  TEXT    NOT NULL,   -- e.g. [{"id":"name","w":320},{"id":"date","w":160},{"id":"type","w":140},{"id":"size","w":100}]
    show_hidden   INTEGER,            -- NULL = inherit app setting, 0/1 = explicit folder override
    updated_at    INTEGER NOT NULL,
    UNIQUE(scope, norm_path)
);
```

### Lookup precedence

When opening a folder `P` (with canonical `norm_path`):

1. **Exact folder match**: `scope = 'folder' AND norm_path = P` (explicit folder override always wins over inherited settings).
2. **Nearest ancestor subtree match**: `scope = 'subtree'` where `norm_path` equals `P` or is a path-component ancestor of `P` (e.g., `P` starts with `norm_path || '\'`, or `norm_path` is a root `C:\` and `P` starts with `C:\`), picking the row with the greatest `LENGTH(norm_path)`.
3. **All folders default**: `scope = 'global' AND norm_path = ''`.
4. **Built-in fallback**: `view_mode = 'details'`, `group_by = 'none'`, `sort_col = 'name'`, `sort_desc = 0`, `density = 'standard'`.

---

## 6. Transfer outcomes (`transfer_jobs`, `transfer_items`)

Records copy, move, rename, recycle, delete, group-into-folder, and archive jobs (`PRODUCT_SPEC.md`: *"A transfer panel shows per-job source, destination, bytes or item counts, conflicts, cancellation and final outcome... Show which items completed after partial failure. Offer undo only for operations with a valid inverse and recheck identity before reversing."*).

```sql
CREATE TABLE IF NOT EXISTS transfer_jobs (
    id                  INTEGER PRIMARY KEY,
    kind                TEXT    NOT NULL CHECK (kind IN (
                            'copy', 'move', 'rename', 'recycle', 'delete',
                            'new_folder', 'group_folder',
                            'archive_create', 'archive_extract', 'archive_update'
                        )),
    status              TEXT    NOT NULL CHECK (status IN (
                            'running', 'completed', 'partial_failure', 'failed', 'canceled'
                        )),
    dest_dir            TEXT,               -- normalized destination folder (if applicable)
    total_items         INTEGER NOT NULL DEFAULT 0,
    completed_items     INTEGER NOT NULL DEFAULT 0,
    failed_items        INTEGER NOT NULL DEFAULT 0,
    skipped_items       INTEGER NOT NULL DEFAULT 0,
    total_bytes         INTEGER NOT NULL DEFAULT 0,
    done_bytes          INTEGER NOT NULL DEFAULT 0,
    output_bytes        INTEGER,            -- archive jobs: compressed output size
    conflict_policy     TEXT    CHECK (conflict_policy IN ('prompt', 'replace', 'skip', 'keep_both')),
    undoable            INTEGER NOT NULL DEFAULT 0, -- 1 only if a valid inverse exists
    undone_at           INTEGER,            -- NULL until undone
    created_folder_path TEXT,               -- for 'new_folder' / 'group_folder' undo check
    error_code          INTEGER,            -- Win32 / HRESULT / 7-Zip code on failure
    error_message       TEXT,
    started_at          INTEGER NOT NULL,
    finished_at         INTEGER
);

CREATE INDEX IF NOT EXISTS idx_transfer_jobs_started ON transfer_jobs(started_at DESC);

CREATE TABLE IF NOT EXISTS transfer_items (
    id                  INTEGER PRIMARY KEY,
    job_id              INTEGER NOT NULL REFERENCES transfer_jobs(id) ON DELETE CASCADE,
    src_path            TEXT,
    dst_path            TEXT,
    src_volume_id       TEXT,               -- volume serial/GUID for identity recheck before undo
    src_file_id         BLOB,               -- 64-bit or 128-bit NTFS file ID when available
    dst_volume_id       TEXT,
    dst_file_id         BLOB,
    is_dir              INTEGER NOT NULL DEFAULT 0,
    size_bytes          INTEGER NOT NULL DEFAULT 0,
    outcome             TEXT    NOT NULL CHECK (outcome IN ('completed', 'skipped', 'failed', 'canceled')),
    conflict_resolution TEXT    NOT NULL DEFAULT 'none' CHECK (conflict_resolution IN ('none', 'replace', 'skip', 'keep_both')),
    error_code          INTEGER,
    error_message       TEXT
);

CREATE INDEX IF NOT EXISTS idx_transfer_items_job ON transfer_items(job_id);
```

Notes:
- For `group_folder` ("Add to New Folder…") across search results from multiple parents, each `transfer_items` row retains its original `src_path` parent plus `dst_volume_id`/`dst_file_id` so Undo can move each item back to its original parent and remove `created_folder_path` only if it is still the same folder and empty.
- Before executing Undo, recheck `dst_volume_id`/`dst_file_id` (or path + size/mtime when IDs are unavailable) and mark `transfer_jobs.undone_at` on success.

---

## 7. Watch history (`watch_history`)

Tracks video playback position, completion, and session ordering independently of the disposable poster cache (`PRODUCT_SPEC.md`: *"Use volume identity and file ID to follow local renames. Use a normalized path and size/modification fingerprint where IDs are unavailable. Detect replacements before attaching old progress... Track session order so an old player closing cannot overwrite a newer session."*).

```sql
CREATE TABLE IF NOT EXISTS watch_history (
    id               INTEGER PRIMARY KEY,
    volume_id        TEXT,               -- persistent volume identifier (e.g. volume GUID / serial), NULL if unavailable
    file_id          BLOB,               -- 8-byte or 16-byte Win32 file ID (FILE_ID_128), NULL on filesystems without stable IDs
    norm_path        TEXT    NOT NULL,   -- latest known normalized path (UTF-8)
    file_size        INTEGER NOT NULL,   -- bytes, used as replacement fingerprint
    mtime_utc        INTEGER NOT NULL,   -- FILETIME UTC, used as replacement fingerprint
    position_ms      INTEGER NOT NULL DEFAULT 0,
    duration_ms      INTEGER,            -- NULL when duration is unknown
    completed        INTEGER NOT NULL DEFAULT 0,  -- 1 = watched to natural completion or Mark watched
    last_player      TEXT    CHECK (last_player IN ('mpv', 'vlc')),
    session_id       INTEGER NOT NULL DEFAULT 0,
    session_seq      INTEGER NOT NULL DEFAULT 0,  -- monotonic sequence; reject writes with older session_seq
    last_watched_at  INTEGER NOT NULL,
    created_at       INTEGER NOT NULL
);

CREATE UNIQUE INDEX IF NOT EXISTS idx_watch_vol_file
    ON watch_history(volume_id, file_id)
    WHERE volume_id IS NOT NULL AND file_id IS NOT NULL;

CREATE INDEX IF NOT EXISTS idx_watch_norm_path
    ON watch_history(norm_path);

CREATE INDEX IF NOT EXISTS idx_watch_recent
    ON watch_history(last_watched_at DESC);
```

Notes:
- **Lookup and rename/replacement handling**:
  1. When `volume_id` and `file_id` are available, match on `(volume_id, file_id)` first; update `norm_path` if the file was renamed/moved locally. If `file_size` or `mtime_utc` changed unexpectedly (file replaced in-place), do not silently attach stale progress — reset or treat as a new file per policy.
  2. When `file_id` is unavailable (for example exFAT or some network shares), match on `norm_path` *and* verify `(file_size, mtime_utc)` matches before restoring progress.
- **Session-order guard**: updates from mpv/VLC checkpoints include `session_seq`; SQL `UPDATE ... WHERE session_seq <= :incoming_seq` ensures a slow-closing older player cannot clobber a newer session's progress.
- **Clear progress / private mode**: "Clear progress" deletes the row (or resets `position_ms = 0, completed = 0`); "Private playback" skips all inserts/updates to `watch_history`.

---

## Scope note: other SQLite tables in `PRODUCT_SPEC.md`

`PRODUCT_SPEC.md` also calls for a per-user fallback filename index (`search_roots` / `fallback_entries`) and cached recursive folder sizes (`folder_sizes`). Keeping those rebuildable tables in a separate `cache.db` (with its own `schema_migrations`) is recommended so users or low-disk cleanup can purge caches independently of `state.db`.
