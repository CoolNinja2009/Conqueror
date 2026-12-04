# goz integration research note (`v0.7.2`)

Source: `https://github.com/mustafaahci/goz` at tag `v0.7.2` (MIT, Rust). Research is from source and docs inspection only (`goz` was not installed or executed).

---

## 1. Named pipe and access control

- **Pipe name**: `\\.\pipe\goz-v1` (`crates/goz-core/src/proto/types.rs:21`, `PIPE_NAME`).
- **Server pipe flags & limits**:
  - First instance sets `first_pipe_instance(true)` and every instance sets `reject_remote_clients(true)` — local clients only (`crates/goz-daemon/src/server.rs:319-329`).
  - If another process holds `\\.\pipe\goz-v1` at startup (`ERROR_ACCESS_DENIED = 5` or `ERROR_PIPE_BUSY = 231`), `claim_first_instance` retries every `2 s` (`CLAIM_RETRY_EVERY`) while volumes continue indexing (`crates/goz-daemon/src/server.rs:132-137, 341-387`).
  - Concurrent general/query connections are capped at `MAX_CONNECTIONS = 64` via a semaphore (`crates/goz-daemon/src/server.rs:45, 178, 208-239`). `Request::Watch` drops its general connection permit and uses a separate watch pool (`crates/goz-daemon/src/server.rs:490-507`).
  - Idle timeout with no request: `IDLE_TIMEOUT = 30 s`; once a reply is sent or writing blocks: `WRITE_TIMEOUT = 5 min` (`crates/goz-daemon/src/server.rs:92, 100, 403-408, 603-607`).
- **Who may connect (pipe DACL)**:
  - `build_pipe_security` constructs SDDL `D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x12019b;;;AU)` (`crates/goz-winfs/src/pipe_sd.rs:22, 66-67`):
    - `SY` (LocalSystem) and `BA` (Built-in Administrators): `GA` (Generic All).
    - `AU` (Authenticated Users): `0x12019b` = `(FILE_GENERIC_READ | FILE_GENERIC_WRITE) & !FILE_CREATE_PIPE_INSTANCE (0x4)` (`crates/goz-winfs/src/pipe_sd.rs:6-8, 20-22, 116-131`).
  - Result: any authenticated local user can connect, send queries, and read metadata, but unelevated users cannot create a competing pipe instance once `gozd` holds the name (`docs/SECURITY.md:9`).
- **Client-side owner verification (squatter defense)**:
  - Before sending any request, `goz-cli` opens `\\.\pipe\goz-v1` with `SECURITY_SQOS_PRESENT` (anonymous impersonation by default, preventing a rogue server from impersonating the client) or `SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION` when sending `SetConfig` (`crates/goz-cli/src/client.rs:19-24, 68-77`).
  - It calls `GetSecurityInfo(..., SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, ...)` and requires the pipe's owner SID to match `WinLocalSystemSid` or `WinBuiltinAdministratorsSid`, failing closed on any error (`crates/goz-winfs/src/pipe_trust.rs:35, 50-94, 125-145`, `crates/goz-cli/src/client.rs:106-111`, `docs/SECURITY.md:11`). BareSplorer's client should perform this same check.
- **Privilege check on `SetConfig`**:
  - `gozd` checks `pipe_client_is_elevated_admin` on the pipe connection's token (requiring `SECURITY_IDENTIFICATION`) and refuses `SetConfig` from non-elevated callers with `ProtoError::Unsupported` (`"needs administrator..."`) (`crates/goz-daemon/src/server.rs:479-488, 1134-1147`, `docs/USAGE.md:181`).

---

## 2. Wire framing and every client/server message

### Framing (`crates/goz-core/src/proto/mod.rs:4-7`, `frame.rs:11-30, 126-199`)

- Every message on the pipe is `[payload_len: u32 LE][payload: payload_len bytes]`.
- Frame caps (`crates/goz-core/src/proto/types.rs:29, 32`):
  - Client -> server: `MAX_CLIENT_FRAME = 1 MiB` (`1 << 20`).
  - Server -> client: `MAX_SERVER_FRAME = 16 MiB` (`16 << 20`).
  - `FrameDecoder` rejects an oversize length prefix immediately and stays poisoned (`crates/goz-core/src/proto/frame.rs:87-108`).
- Client -> server payloads are UTF-8 JSON (`Request`, internally tagged `"t"`).
- Server -> client payloads are `[tag: u8][body]` (`crates/goz-core/src/proto/binary.rs:50-53`, `frame.rs:167-199`):
  - `tag = 0` (`RESP_TAG_JSON`): UTF-8 JSON (`Response`, internally tagged `"t"`).
  - `tag = 1` (`RESP_TAG_RESULTS`): compact binary `QueryResults` page.

### `Hello` and `features` handshake

- **Request**: `{"t":"Hello","proto_min":1,"proto_max":1,"client":"BareSplorer ..."}` (`crates/goz-core/src/proto/types.rs:48-55`).
  - `Hello` is optional for lockstep CLI builds, but external clients should send it first (`types.rs:42-47`, `docs/USAGE.md:176`).
  - `gozd` speaks exactly `PROTO_VERSION = 1` (`types.rs:18`); if `1` is outside `proto_min..=proto_max`, it replies `Response::Error { code: ProtoError::Unsupported, ... }` (`crates/goz-daemon/src/server.rs:1256-1264`).
- **Reply**: `Response::Hello { proto: u16, server: String, ready: bool, features: Vec<String> }` (`types.rs:320-332`, `server.rs:1265-1270`):
  - `ready`: `true` iff every indexed volume's `VolumePhase::is_complete()` is `true` (`server.rs:1268, 1277-1279`).
  - `features` (`types.rs:89-118`, `server.rs:1102-1130`):
    - Always listed in `v0.7.2`: `"watch"`, `"sort:extension"`, `"columns"`, `"config"`, `"sort:date_created"`, `"sort:date_accessed"`, `"sort:attributes"`, `"sort:date_recently_changed"`.
    - Conditionally listed: `"folder_sizes"` (while `index_folder_size` is on and settled across volumes), and `"indexed:date_created"`, `"indexed:date_accessed"`, `"indexed:attributes"`, `"indexed:recent_changes"` (while `volumes` is non-empty and every volume holds that column settled).

### `Query` request and all fields

`Request::Query(QueryRequest)` (`crates/goz-core/src/proto/types.rs:57, 279-313`):

| Field | Type | Meaning | Source |
| --- | --- | --- | --- |
| `query` | `String` | Search string in Everything 1.5 syntax (`docs/USAGE.md:96-143`) | `types.rs:281` |
| `scope` | `Option<String>` | Optional absolutized folder scope (matched against longest volume mount prefix) | `types.rs:283`, `server.rs:1366-1412` |
| `sort` | `SortSpec` | `{ key: SortKey, dir: SortDir }` | `types.rs:284, 58-88` |
| `offset` | `u32` | Leading merged matches to skip | `types.rs:286` |
| `limit` | `Option<u32>` | Max matches to return (`None` = all) | `types.rs:288` |
| `want_size` | `bool` | Populate `ResultItem::size` (bytes; folder total if `folder_sizes` on) | `types.rs:290, 410-414` |
| `want_mtime` | `bool` | Populate `ResultItem::mtime_ft` (raw Windows `FILETIME`, `i64`) | `types.rs:292, 415-418` |
| `match_case` | `bool` | Case-sensitive matching | `types.rs:293` |
| `want_total_size` | `bool` | Populate `QueryResults::total_size` (sum of matching file sizes; default `false`) | `types.rs:296-297, 389-397` |
| `want_ctime` | `bool` | Populate `ctime_ft` (requires `"columns"` feature; read from disk if unindexed) | `types.rs:298-302` |
| `want_atime` | `bool` | Populate `atime_ft` (requires `"columns"` feature) | `types.rs:304-305` |
| `want_attrib` | `bool` | Populate `attrib` (`FILE_ATTRIBUTE_*`; requires `"columns"` feature) | `types.rs:307-308` |
| `want_rtime` | `bool` | Populate `rtime_ft` (recent-change `FILETIME`, `None` unless `index_recent_changes` is on) | `types.rs:309-312` |

`SortKey` variants (`crates/goz-core/src/types.rs:58-88`): `Name`, `Path` (case-insensitive `(parent_path, name)`), `Size`, `DateModified`, `Extension` (requires `"sort:extension"`), `DateCreated` (`"sort:date_created"`), `DateAccessed` (`"sort:date_accessed"`), `Attributes` (`"sort:attributes"`), `DateRecentlyChanged` (`"sort:date_recently_changed"`). `SortDir`: `Asc`, `Desc`. Default `SortSpec`: `Name` `Asc` (`types.rs:108-113`).

### Binary `Results` page layout and `iflags`

Emitted by `stream_query_binary` (`crates/goz-daemon/src/server.rs:648, 825-933`) and specified in `crates/goz-core/src/proto/binary.rs:16-36, 51-66, 100-213, 297-351`:

```text
[tag: u8 = 1]               RESP_TAG_RESULTS
[total: u64 LE]             total match count across volumes (repeated per page)
[generation: u64 LE]        always 0 in QueryResults (see section 4)
[page_flags: u8]            bit 0 (0x01): more
                            bit 1 (0x02): volumes_incomplete
                            bit 2 (0x04): metadata_pending
                            bit 3 (0x08): has_total_size
[count: u32 LE]             number of items in this page
[total_size: u64 LE]        present iff (page_flags & 0x08) != 0

Repeat `count` times:
  [path_len: u32 LE]        byte length of raw path
  [path: u8[path_len]]      raw WTF-8 bytes including mount prefix (e.g. "C:\...")
  [iflags: u8]              bit 0 (0x01): is_dir
                            bit 1 (0x02): has_size
                            bit 2 (0x04): has_mtime
                            bit 3 (0x08): has_ctime
                            bit 4 (0x10): has_rtime
                            bit 5 (0x20): has_attrib
                            bit 6 (0x40): has_atime
  [size:   u64 LE]          present iff (iflags & 0x02) != 0
  [mtime:  i64 LE]          present iff (iflags & 0x04) != 0  (FILETIME)
  [ctime:  i64 LE]          present iff (iflags & 0x08) != 0  (FILETIME)
  [rtime:  i64 LE]          present iff (iflags & 0x10) != 0  (FILETIME)
  [attrib: u32 LE]          present iff (iflags & 0x20) != 0  (FILE_ATTRIBUTE_*)
  [atime:  i64 LE]          present iff (iflags & 0x40) != 0  (FILETIME)
```

Note on path encoding: `path` travels as raw WTF-8 bytes (`binary.rs:25, 42-45, 329-332`). If `path` is valid UTF-8, it can be used directly; if it contains unpaired UTF-16 surrogates, decoding WTF-8 to UTF-16 preserves exact Win32 path round-tripping.

### Control messages: `Status`, `GetConfig`, `SetConfig`, `Error`

- `Request::Status` -> `Response::Status(DaemonStatus)` (`types.rs:59, 336, 439-452`): returns `volumes: Vec<VolumeStatus>`, `volumes_incomplete`, `process_working_set`, `process_private_bytes`.
- `Request::GetConfig` -> `Response::Config(IndexConfig)` (`types.rs:62, 125-137, 339`): returns all 11 Everything-named index/fast-sort booleans (requires `"config"` feature).
- `Request::SetConfig(ConfigChange)` -> `Response::Config(IndexConfig)` or `Response::Error` (`types.rs:66, 224-247`, `server.rs:1134-1167`): updates changed options in `%SystemRoot%\Logs\goz\gozd.ini` (`config.rs:61-65`) if caller is elevated admin.
- `Response::Error { code: ProtoError, message: String }` (`types.rs:353-358, 555-565`): `ProtoError` is `BadQuery` (parse failure or 10 s per-volume budget exceeded), `Internal`, `TooLarge`, or `Unsupported`.

### `Watch` / `Watching` / `Changed` frames

- **Request**: `Request::Watch { volumes: Option<Vec<String>>, min_interval_ms: u32 }` (`types.rs:74-83`).
  - Requires `"watch"` in `Hello.features`. Must run on **its own pipe connection** (`watch.rs:4`, `server.rs:489-507`); pipelined or subsequent requests end the watch (`server.rs:497-499`, `watch.rs:11, 202`).
  - `volumes`: `None` watches all volumes (including ones added later); `Some([...])` matches mount points (`C:\`, `C:`, folder mounts) or GUID paths case-insensitively (`watch.rs:104-113`).
- **Limits** (`crates/goz-daemon/src/watch.rs:32-34, 77-98`): max `PER_PROCESS = 16` watches per PID and `PER_DAEMON = 64` total; exceeding either returns `Response::Error { code: ProtoError::Unsupported, ... }` and closes the pipe (`watch.rs:173-185`).
- **Replies**:
  1. Immediately replies `Response::Watching` (`{"t":"Watching"}`) (`types.rs:341`, `watch.rs:191`).
  2. Whenever any watched volume's `published_generation` changes (USN batch, live stat enrichment, hard-link reconcile, folder-size update, rebuild) or a watched volume is added/removed, replies `Response::Changed { volumes: Vec<VolumeGen> }` (`{ mount, generation }`, sorted by `mount`) (`types.rs:346-351, 363-368`, `watch.rs:132-148, 218`).
  3. Coalescing: changes are throttled so two `Changed` frames are never sent closer than `max(min_interval_ms, 100)` ms (`watch.rs:36, 187, 204-220`).
- **Ending**: close the pipe (or send any byte/request on it) (`watch.rs:10-11, 202`).

---

## 3. Paging, ranking, and sorting across pages

- **How paging works**:
  1. **Within one `Query` (`more`)**: `stream_query_binary` streams pages sequentially over the pipe. Each binary `Results` frame holds up to `PAGE_ROWS = 4096` rows (`types.rs:36`) **or** stops once the frame reaches `PAGE_BYTE_BUDGET = MAX_SERVER_FRAME / 2 = 8 MiB` (`server.rs:118, 846`). All pages except the last set `more = true` (`page_flags & 1`); the last page sets `more = false` (even for `total == 0`, one empty `more: false` frame is sent, `server.rs:631-633`). There is no "next page" request frame; the client simply loops reading frames until `!more` (`crates/goz-cli/src/reply.rs:121-143`).
  2. **Asking for the next 100-row page (`offset` / `limit`)**: A client such as BareSplorer requesting 100 rows at a time sends `offset: 0, limit: Some(100)` for page 1, then a new `Request::Query` with `offset: 100, limit: Some(100)` for page 2 (`types.rs:285-288`, `server.rs:676, 805-809, 860-862`).
     - **Important**: `gozd` holds no server-side query cursor between `Query` requests. Each `offset` request re-runs the query against the live index at that moment, so concurrent USN updates between page requests can shift offsets. (Alternatively, fetching `limit: Some(N)` or streaming `4096`-row chunks into an in-memory buffer avoids drift within a query.)
- **How sorting works across pages and volumes**:
  - Within each volume, `run_query_refs` produces up to `per_vol_limit = offset + limit` hits in global sort order (`server.rs:676, 711-721`; `crates/goz-core/src/query/engine.rs:700-760`), using either the pre-sorted name-order fast path (for name-only `SortKey::Name` queries), bounded top-k selection, or full sort before slicing.
  - Across volumes, `stream_query_binary` performs a global k-way merge across all per-volume sorted `Run`s (`server.rs:847-897, 1575-1658`), skipping the first `offset` merged rows (`server.rs:860-862`). Ties within a volume break by `Name`, and ties across volumes break stably in volume snapshot order (`server.rs:1571-1572, 1600-1652`).
  - Stale-row check at page build time: before encoding a row, `next_head` checks `entry_if_frn(h.idx, h.frn)` and `row_path` checks `PathStatus::Ok`; deleted/unpresentable entries are skipped (while still counting toward `consumed` and leaving `total` from the scan) (`server.rs:858-875, 1583-1591`).
- **Missing behavior — relevance ranking**:
  - `goz` has **no** exact/prefix/word-start relevance ranking (`SortKey` only supports `Name`, `Path`, `Size`, `DateModified`, `Extension`, `DateCreated`, `DateAccessed`, `Attributes`, `DateRecentlyChanged`, defaulting to `Name Asc`, `types.rs:58-113`).
  - Per `PRODUCT_SPEC.md`, BareSplorer's adapter (`src/search.c`) must implement default exact/prefix/word ranking itself (e.g., querying `goz` or merging/ranking the result set in the adapter when relevance order is selected).

---

## 4. Cancellation and `generation`

- **Cancellation**:
  - There is **no** `Cancel` message in `Request` (`types.rs:41-84`).
  - Closing the named pipe cancels the active query (`docs/USAGE.md:159`, `docs/SECURITY.md:10`, `server.rs:451-456, 555-591`).
  - While `relay_pages` streams pages, it concurrently polls `server.read(...)` via `tokio::select!` **only when `decoder.is_empty()`** (`server.rs:572, 585-591`). On pipe close (`Ok(0) | Err(_)`), `relay_pages` returns `RelayEnd::Gone`, sets `cancel.store(true, Relaxed)` (`server.rs:455`), and drops `rx`, aborting `stream_query_binary` at the next `Budget` check (`SEARCH_BUDGET = 10 s` per volume, `server.rs:130, 700, 770-786`) or next page emit.
  - **Crucial client rule**: if a client pipelines a second request on the same pipe while a query is still running, `relay_pages` buffers it into `decoder`, sets `watching = false`, and **stops watching for pipe close** (`server.rs:557-562, 585-590`)! For reliable, instant cancellation on superseding keystrokes, BareSplorer must **never pipeline queries**: either open one pipe per active query and `CloseHandle` it to cancel, or wait for `more == false` before reusing a connection.
- **`generation`**:
  - In `QueryResults` (binary or `--json`), `generation` is **always `0`** (`types.rs:385-388`, `server.rs:831`, `docs/USAGE.md:60`), kept only for wire compatibility because queries span multiple volumes.
  - Each `VolumeIndex` maintains its own monotonic `u64` `generation` (`crates/goz-core/src/index/volume.rs:376, 501-527, 876`), bumped on every USN batch, live stat update, link reconcile, compaction, and carried across MFT rebuilds via `continue_generation(before)` (`tail.rs:1173`). Per-volume generations are exposed in `DaemonStatus.volumes[].generation` (`types.rs:488`, `server.rs:1318`) and `Response::Changed` (`types.rs:363-368`).

---

## 5. `volumes_incomplete`, `metadata_pending`, journal loss, remount, and drive letters

- **`volumes_incomplete`**:
  - `true` in `QueryResults` and `DaemonStatus` whenever any targeted/indexed volume's `VolumePhase` is not `is_complete()` — i.e., `Bootstrapping`, `Rescanning`, `Offline`, or `Failed { .. }` (`types.rs:131-168, 379-381, 442-443`, `server.rs:688-690, 1281-1289`).
  - Both `Live` and `Snapshot` (a volume that permanently refused `FSCTL_CREATE_USN_JOURNAL` with `ERROR_INVALID_FUNCTION`, `ERROR_ACCESS_DENIED`, `ERROR_WRITE_PROTECT`, `ERROR_NOT_SUPPORTED`, or `ERROR_INVALID_PARAMETER`, `bootstrap.rs:320-334`) report `is_complete() == true` (`types.rs:166-168`) so `Snapshot` volumes do not permanently mark every query incomplete (their snapshot-only status appears in `Status`).
- **`metadata_pending`**:
  - `true` in `QueryResults` and `VolumeStatus` when at least one volume's latest MFT build had `FSCTL_QUERY_FILE_LAYOUT` stop early and fell back to `FSCTL_ENUM_USN_DATA`, leaving sizes/`mtime` unknown (`None`) for fallback entries (`bootstrap.rs:161-162, 224-262, 281`, `tail.rs:1174`, `server.rs:691-693`, `types.rs:382-384, 490`).
- **Startup & journal loss**:
  - **No disk persistence in `v0.7.2`**: `goz-core::usn::cursor::validate_cursor` is deliberately unwired (`crates/goz-core/src/usn/cursor.rs:6-13`, `usn/mod.rs:8-9`). On every `gozd` startup, each fixed NTFS volume cold-bootstraps from MFT (`FILE_LAYOUT`) and captures a fresh cursor before enumerating (`tail.rs:215-222, 978-1033`), sizing/growing the journal to `clamp(volume_bytes / 4096, 64 MiB, 1 GiB)` (`bootstrap.rs:26-29, 305-309`).
  - **Runtime journal loss** (`tail.rs:254-459, 948-1195`):
    - `ERROR_JOURNAL_ENTRY_DELETED` (1181, wrap/purge), `ERROR_JOURNAL_NOT_ACTIVE` (1179), `ERROR_JOURNAL_DELETE_IN_PROGRESS` (1178), or `ParserAnomaly` immediately trigger `bounded_rescan` (`tail.rs:256-278, 335-394`).
    - Other read errors (e.g. `ERROR_NOT_READY` during spin-up, or `ERROR_INVALID_PARAMETER` if deleted mid-read) retry with exponential backoff (`500 ms` to `30 s`). After `DEGRADE_AFTER = 5 s` (`tail.rs:71, 441-449`), the volume becomes `VolumePhase::Offline` (`volumes_incomplete = true`). After `ESCALATE_AFTER = 30 s` (`tail.rs:77, 417-439`), it escalates to `bounded_rescan`.
    - `bounded_rescan` allows `MAX_RESCANS = 3` consecutive rebuilds (reset on any healthy journal batch) before marking `VolumePhase::Failed` (`tail.rs:91, 333, 948-967`). While waiting for an unavailable journal (`wait_for_journal`, `tail.rs:1121-1159`) the phase is `Offline`; during the MFT rebuild (`rescan`, `tail.rs:1042-1109`) the phase is `Rescanning` and queries continue against the previous index flagged incomplete until `install` swaps in the new index and sets `Live` (or `Snapshot` if refused).
    - Wedged tail threads (`BEAT_STALL = 300 s`, `BUSY_STALL = 30 min`) get `CancelSynchronousIo` from the supervisor; dead tail threads are revived up to `MAX_REVIVES = 3` times, refunded after `HEALTHY_AFTER = 10 min` of `Live` beats (`crates/goz-daemon/src/supervisor.rs:74-186, 1048-1109`).
- **Remount & safe removal**:
  - Only `is_fixed && is_ntfs` volumes are indexed; removable/ReFS/exFAT/FAT32 volumes are ignored (`bootstrap.rs:67-69`, `docs/DESIGN.md:14`).
  - The supervisor scans volumes every `SCAN_INTERVAL = 30 s` via `enumerate_volumes()`, keyed by volume GUID path (`\\?\Volume{GUID}\`) (`supervisor.rs:63, 206-215, 511-545, 674-708`).
  - Safe removal (`supervisor.rs:33-39, 596-647, 1307-1324`): each opened volume registers `DeviceNotification`. On `QueryRemove`, the supervisor removes the volume from `VolumeRegistry`, stops its tail, and closes the volume handle before answering Windows; on `QueryRemoveFailed`, it triggers immediate re-discovery; on `Removed`, it drops the volume immediately.
  - On remount (reconnect of a previously removed fixed NTFS volume), `diff_volumes` sees a GUID not in `VolumeRegistry`, adds it as `Bootstrapping`, and runs a fresh MFT build (`supervisor.rs:527-544`). Note: `goz` drops unmounted volumes completely rather than keeping offline cached results (`supervisor.rs:549-551, 629-645`).
- **New drive letter**:
  - **Different disk at the old drive letter** (after original volume was removed): has a different `guid_path`, so `goz` drops the old volume and indexes the new one under its new GUID and mount — never attributing old results to the new disk (`supervisor.rs:206-215, 518-544`).
  - **Confirmed gap in `v0.7.2` — drive letter changed on an *already-indexed* volume without removal**: `diff_volumes` checks only `guid_path` (`supervisor.rs:206-215`), and `VolumeState.mounts` is set once in `VolumeState::found` (`supervisor.rs:534`, `volume_state.rs:90-93`) and never updated on subsequent `reconcile` scans (verified across all `.mounts` references in `crates/goz-daemon/src/*.rs`). If a mounted volume's drive letter changes while staying online, `gozd` keeps reporting its initial `mount_prefix()` until the volume is removed/re-added or `gozd` restarts.

---

## 6. Service setup (`gozd install`) and standard-user behavior

- **`gozd install`** (`crates/goz-daemon/src/service.rs:57-194`, `crates/goz-winfs/src/install.rs:26-58`, `docs/SECURITY.md:8`):
  1. Requires elevation (`ServiceManager::local_computer` with `CONNECT | CREATE_SERVICE`).
  2. Resolves `%ProgramFiles%` via `SHGetKnownFolderPath(FOLDERID_ProgramFiles, ...)` (ignoring user-editable `%ProgramFiles%` / `%ProgramW6432%` environment variables, `install.rs:26-58`), targeting `<ProgramFiles>\goz\gozd.exe` (`service.rs:74-82`).
  3. On upgrade (current exe != installed exe and service exists): stops the service (`stop_and_wait`), copies via `gozd.exe.new` -> atomic rename over `gozd.exe` (`service.rs:134-147, 178-194`).
  4. Registers/updates service `"goz"` (`SERVICE_NAME`, display `"goz file index"`): `OWN_PROCESS`, `AutoStart`, `ServiceErrorControl::Normal`, `LocalSystem` (`account_name: None`), command `<ProgramFiles>\goz\gozd.exe run --service` (`service.rs:40-70, 149-163`).
  5. Sets SCM crash recovery (`set_failure_actions`, `service.rs:291-314`): restart at `5 s`, `30 s`, `60 s`, reset after `86,400 s` (1 day), including non-crash non-zero exits.
  6. Starts the service immediately (`start_if_stopped`, `service.rs:167`).
  7. Logs and index options live in `%SystemRoot%\Logs\goz\gozd.log` and `gozd.ini`, readable by everyone and writable only by SYSTEM/Administrators (`service.rs:588-600`, `config.rs:1-65`).
- **What a standard (unelevated) user can do without `gozd install`**:
  - **If the service is already installed and running** (set up by an admin): a standard user can connect to `\\.\pipe\goz-v1`, run `Hello`, `Query`, `Status`, `GetConfig`, and `Watch` (`pipe_sd.rs:66-67`, `docs/SECURITY.md:9`), and inspect SCM service state (`crates/goz-winfs/src/service.rs:4-5, 130-149`). They **cannot** run `SetConfig` (`server.rs:479-488, 1134-1147`), nor install/start/stop/uninstall the service.
  - **Without the service installed/running and without elevation**: a standard user **cannot** run `gozd run` or `gozd scan` against real volumes (`open_volume` fails with `ERROR_ACCESS_DENIED` without raw-volume privileges, `bootstrap.rs:131-136`, `main.rs:138-141`, `run.rs:95-97`, `winfs/volume.rs:208-229`). `goz` itself has no non-elevated user-space indexer (the CLI only queries SCM state and prints instructions via `crates/goz-cli/src/not_running.rs:19-79`). Per `PRODUCT_SPEC.md`, BareSplorer must use its own user-token Win32 + SQLite fallback when `goz` is not installed/running or for removable/non-NTFS/network roots.

---

## Unconfirmed / runtime-only items

- No binaries were installed, built, or executed (`gozd` and `goz` were not run live); all protocol, timing, and error behaviors above are verified by reading `v0.7.2` source and unit tests on GitHub.
- Exact runtime interaction with BareSplorer's planned `src/search.c` C client (such as latency of `offset`+`limit: Some(100)` re-queries vs streaming into an adapter buffer, or WTF-8 surrogate handling over Win32 `CreateFileW` on `\\.\pipe\goz-v1`) remains to be verified when `claude` builds and tests the adapter.
