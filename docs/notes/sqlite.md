# SQLite on Windows research note

Reference compiled from `sqlite.org` for Milestone S1 (`src/db.c` / `src/db.h`). Documents only; anything not verified directly on `sqlite.org` or tested live on Windows is listed under **Unconfirmed / runtime-only items**.

---

## 1. Current stable release, amalgamation zip, and SHA3-256

From [SQLite Download Page](https://sqlite.org/download.html):

- **Current stable release**: **3.54.1**
- **Amalgamation archive**: `sqlite-amalgamation-3540100.zip` (`2.85 MiB` / `2,990,966` bytes), containing `sqlite3.c` and `sqlite3.h`.
  - **URL**: `https://sqlite.org/2026/sqlite-amalgamation-3540100.zip`
  - **Published SHA3-256**: `92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30`
- **How SQLite publishes versions and hashes**:
  - Filenames encode `3.X.Y` as `3XXYY00` (for example `3.54.1` -> `3540100`).
  - Hashes on `download.html` are **SHA3-256** (not SHA-256).
  - The HTML source of `download.html` also embeds a stable machine-readable CSV comment (`PRODUCT,VERSION,RELATIVE-URL,SIZE-IN-BYTES,SHA3-HASH`) listing `PRODUCT,3.54.1,2026/sqlite-amalgamation-3540100.zip,2990966,92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30`.

---

## 2. Recommended compile-time options

From [Compile-time Options](https://sqlite.org/compile.html):

### SQLite's "Recommended Compile-time Options" (Section 2)

SQLite documents a tested reduced-overhead configuration (~3% smaller, ~5% fewer CPU cycles), noting that **not every option fits every app** (especially `SQLITE_THREADSAFE=0` and `SQLITE_OMIT_*`):

| Option | Effect & BareSplorer fit |
| --- | --- |
| `SQLITE_DQS=0` | Disables double-quoted string literals (catches SQL bugs where `"..."` is used instead of `'...'`). Safe and recommended. |
| `SQLITE_THREADSAFE=0` | Omits all mutexes and locks SQLite to **one thread at a time globally** (cannot be raised at runtime). **Do NOT use `=0` for BareSplorer** if a background writer thread and a separate reader/UI connection run concurrently — use `SQLITE_THREADSAFE=2` (multi-thread) or `SQLITE_THREADSAFE=1` (serialized default). |
| `SQLITE_DEFAULT_MEMSTATUS=0` | Disables `sqlite3_status()` memory accounting inside `sqlite3_malloc()`, speeding up allocations. Safe unless tracking SQLite heap stats. |
| `SQLITE_DEFAULT_WAL_SYNCHRONOUS=1` | Sets `PRAGMA synchronous=NORMAL` (1) by default in WAL mode instead of `FULL` (2). Database integrity is still guaranteed against power loss in WAL mode (`NORMAL` may roll back recent transactions on power loss, whereas `FULL` syncs every commit); commits are much faster. |
| `SQLITE_LIKE_DOESNT_MATCH_BLOBS` | `LIKE` and `GLOB` return `FALSE` on BLOB operands, simplifying and speeding up `LIKE` optimization. |
| `SQLITE_MAX_EXPR_DEPTH=0` | Disables parse-tree depth checks (faster/smaller; safe when SQL comes only from BareSplorer itself). |
| `SQLITE_OMIT_DECLTYPE` | Omits `sqlite3_column_decltype()` to shrink prepared statements. |
| `SQLITE_OMIT_DEPRECATED` | Omits deprecated C interfaces and pragmas (`count_changes`, `case_sensitive_like`, etc.). |
| `SQLITE_OMIT_PROGRESS_CALLBACK` | Removes `sqlite3_progress_handler()` check from the bytecode inner loop. |
| `SQLITE_OMIT_SHARED_CACHE` | Removes shared-cache conditionals (shared-cache mode is discouraged anyway; [open.html](https://sqlite.org/c3ref/open.html)). |
| `SQLITE_OMIT_AUTOINIT` | Removes per-API initialization checks; **requires calling `sqlite3_initialize()` explicitly before any other SQLite call** (otherwise crashes). |
| `SQLITE_STRICT_SUBTYPE=1` | Raises an error if a custom SQL function calls `sqlite3_result_subtype()` without `SQLITE_RESULT_SUBTYPE`. |

### Other useful options in `compile.html`

- `SQLITE_DEFAULT_FOREIGN_KEYS=1` (Section 4): enables `PRAGMA foreign_keys` enforcement by default on every new connection (otherwise it defaults to `OFF` and must be enabled per connection).
- `SQLITE_CUSTOM_INCLUDE=myconfig.h` (Section 2): lets `sqlite3.c` include a custom header early without stuffing every `-D` flag onto the compiler command line.
- Windows-specific options (Section 11): `SQLITE_WIN32_HEAP_CREATE` (creates a private Win32 heap for SQLite allocations) and `SQLITE_WIN32_MALLOC_VALIDATE` (runs `HeapValidate()` when `assert()` is enabled).

---

## 3. Threading modes and one writer + separate reader under WAL

From [Using SQLite In Multi-Threaded Applications](https://sqlite.org/threadsafe.html), [Write-Ahead Logging](https://sqlite.org/wal.html), and [Opening A New Database Connection](https://sqlite.org/c3ref/open.html):

- **Threading modes**:
  - **Single-thread (`SQLITE_THREADSAFE=0`)**: all mutexes omitted; unsafe across more than one thread at once, and cannot be overridden at start-time or run-time.
  - **Multi-thread (`SQLITE_THREADSAFE=2`, or `SQLITE_OPEN_NOMUTEX` per connection)**: safe for multiple threads provided **no single `sqlite3*` connection or derived `sqlite3_stmt*` is used by two threads concurrently**.
  - **Serialized (`SQLITE_THREADSAFE=1`, the default, or `SQLITE_OPEN_FULLMUTEX`)**: mutexes serialize access to each connection and statement even if shared across threads.
- **One writer thread + separate read connection under WAL**:
  - Compile with `SQLITE_THREADSAFE=2` (or default `1`), and give the writer thread and the reader thread **separate `sqlite3*` connections** (opened with `SQLITE_OPEN_NOMUTEX` if using `=1`, and `SQLITE_OPEN_READONLY` for the reader if read-only).
  - Under `PRAGMA journal_mode=WAL`:
    - Readers do not block the writer, and the writer does not block readers (`wal.html` §1, §2.2). Each reader captures an "end mark" in `-wal` for snapshot isolation while the writer appends commits.
    - `PRAGMA journal_mode=WAL` is **persistent** in the database header (unlike `DELETE`/`TRUNCATE` or `synchronous` / `foreign_keys` / `busy_timeout`, which must be set per connection).
  - **Operational caveats under WAL (`wal.html` §6, §9)**:
    - **Automatic checkpointing**: occurs by default at 1000 WAL pages (~4 MB) during the committing `COMMIT` and when the last connection closes. Long-lived open read transactions cause **checkpoint starvation** (the checkpointer cannot reset `-wal` past an active reader's end mark), so keep read transactions short.
    - **`SQLITE_BUSY` can still happen in WAL mode**: notably when the last connection is closing and cleaning up `-wal`/`-shm`, or when another connection opens first after a crash and holds an exclusive recovery lock (`wal.html` §9). Always set `PRAGMA busy_timeout` (or retry on `SQLITE_BUSY`).

---

## 4. Opening paths with non-Latin characters on Windows

From [Opening A New Database Connection](https://sqlite.org/c3ref/open.html):

- **Explicit Windows rule**: *"Note to Windows users: The encoding used for the filename argument of `sqlite3_open()` and `sqlite3_open_v2()` must be UTF-8, not whatever codepage is currently defined. Filenames containing international characters must be converted to UTF-8 prior to passing them into `sqlite3_open()` or `sqlite3_open_v2()`."*
- **BareSplorer integration**:
  - Convert the UTF-16 Windows path (`%LOCALAPPDATA%\BareSplorer\state.db` or `BARESPLORER_STATE_DIR`) via `u8_from_w` and pass it to `sqlite3_open_v2(path_u8, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_EXRESCODE, NULL)`.
  - Prefer `sqlite3_open_v2` (UTF-8) over `sqlite3_open16` (UTF-16), because `sqlite3_open16` sets a newly created database's internal text encoding to UTF-16 instead of UTF-8.
  - `SQLITE_OPEN_EXRESCODE` enables extended result codes immediately (including on the `sqlite3_open_v2()` return value itself).

---

## 5. WAL on network or redirected folders

From [Write-Ahead Logging](https://sqlite.org/wal.html) and [How To Corrupt An SQLite Database File](https://sqlite.org/howtocorrupt.html):

- **Network filesystems**: WAL **does not work over a network filesystem** (`wal.html` §1, §2.2). The `-shm` wal-index uses an mmapped file in the database's directory (`wal.html` §7), so processes on different machines cannot share memory, and network filesystems (such as NFS or buggy remote locks) can cause corruption if two clients access the same DB (`howtocorrupt.html` §2.1).
- **Read-only / permission failure**: opening a WAL database requires write access to `-shm` (or to the containing directory to create `-shm`/`-wal`), unless opened with `immutable=1` on truly static media (`wal.html` §1, §5).
- **Redirected folders (e.g., Windows Folder Redirection onto a UNC share)**:
  - If `state.db` lives on a local drive (`%LOCALAPPDATA%` on local NTFS), normal WAL works normally.
  - If `%LOCALAPPDATA%` or `BARESPLORER_STATE_DIR` resolves to a network/UNC path:
    1. `wal.html` §8 documents **WAL without shared memory**: setting `PRAGMA locking_mode=EXCLUSIVE` *before* the first WAL-mode access avoids creating `-shm` / calling `xShm*` methods (using heap memory instead), though **no other process or separate connection** can access the DB while held in `EXCLUSIVE` mode (note: BareSplorer's separate read connection would get `SQLITE_BUSY` if the writer holds `EXCLUSIVE`!).
    2. Otherwise, falling back to `PRAGMA journal_mode=DELETE` (or `TRUNCATE`) when the target path is a network share avoids `-shm` entirely while allowing multiple connections.

---

## 6. `PRAGMA integrity_check` and `quick_check` cost

From [PRAGMA Statements](https://sqlite.org/pragma.html):

- **`PRAGMA integrity_check`** (`integrity_check(N)` or `integrity_check(TABLENAME)`):
  - Checks out-of-order table/index entries, misformatted records, missing pages, missing/surplus index entries, `UNIQUE`/`CHECK`/`NOT NULL` violations, freelist integrity, and overlapping/unreferenced sections. Does **not** check `FOREIGN KEY` constraints (use `PRAGMA foreign_key_check` for those).
  - **Complexity**: **$O(N \log N)$** where $N$ is total rows.
- **`PRAGMA quick_check`** (`quick_check(N)` or `quick_check(TABLENAME)`):
  - Identical to `integrity_check` except it skips `UNIQUE` constraint checks and verifying that index contents match table contents.
  - **Complexity**: **$O(N)$** (much faster; recommended for startup checks, optionally with `(1)` to stop at the first error).
- Both return a single row `'ok'` when clean, or up to `N` (default `100`) problem strings.

---

## 7. Detecting and recovering a corrupt database

From [How To Corrupt An SQLite Database File](https://sqlite.org/howtocorrupt.html), [Recovering Data From A Corrupt SQLite Database](https://sqlite.org/recovery.html), and [Opening A New Database Connection](https://sqlite.org/c3ref/open.html):

- **Detection**:
  - `sqlite3_open_v2()` alone does **not** verify the file contents (an empty or garbage file often opens with `SQLITE_OK` until the first schema read). Run an immediate probe on startup (e.g., `PRAGMA schema_version;` followed by `PRAGMA quick_check(1);` or `sqlite_schema` / migration check).
  - Treat `SQLITE_CORRUPT` (`11`), `SQLITE_NOTADB` (`26`), or non-`'ok'` `quick_check` results as damaged.
- **Quarantine / moving aside cleanly (`howtocorrupt.html` §1.3–1.4)**:
  - A database's state spans `state.db` **and** its sidecars (`state.db-wal`, `state.db-shm`, `state.db-journal`). Copying or replacing `state.db` while leaving an old `-wal` or `-journal` file causes mispairing and corruption.
  - Close any open handles first, then move/rename `state.db` **plus** any existing `-wal`, `-shm`, and `-journal` files aside together before creating a fresh `state.db`.
- **Salvage / recovery API (`recovery.html`)**:
  - CLI: `sqlite3 corrupt.db .recover > data.sql` (supports `--ignore-freelist` to avoid resurrecting deleted rows, `--lost-and-found TABLE`, `--no-rowids`).
  - Embedded C API: include `sqlite3recover.c`, `sqlite3recover.h`, and `dbdata.c` from SQLite's source tree, compile `sqlite3.c` with `-DSQLITE_ENABLE_DBPAGE_VTAB`, and run `sqlite3_recover_init()` -> `sqlite3_recover_step()` / `sqlite3_recover_run()` -> `sqlite3_recover_finish()`.
  - **Caveats (`recovery.html` §1.1)**: recovery is best-effort salvage — deleted rows may reappear (without `--ignore-freelist`), column types or values may change, and `UNIQUE`/`CHECK`/`FOREIGN KEY`/`STRICT` constraints may be violated. For `state.db`, moving the corrupt set aside and starting fresh (as specified in S1) is safer unless an explicit salvage pass validates every recovered row.

---

## Unconfirmed / runtime-only items

- **SQLite inside BareSplorer's MSVC + MinGW-w64 builds**: compiling `sqlite3.c` warning-free under `/W4` and `-Wall -Wextra -Wpedantic -Wshadow` (project rules in `README.md`) usually requires suppressing third-party warnings on `sqlite3.c` in CMake; exact warnings emitted by `3.54.1` under those flags were not tested.
- **CMake hash verification for SHA3-256**: `sqlite.org/download.html` publishes **SHA3-256**, so if fetched by CMake (`FetchContent` / `file(DOWNLOAD)`), verify whether the pinned CMake version (3.24+) accepts `SHA3_256=...` cleanly on this build environment.
- **Windows Folder Redirection / Offline Files (CSC) on `%LOCALAPPDATA%`**: `sqlite.org/wal.html` covers network filesystems generally; exact behavior of Windows Offline Files / redirected UNC `%LOCALAPPDATA%` with WAL under a single process was not tested live.
