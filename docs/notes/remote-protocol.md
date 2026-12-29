# Remote locations: the process and its pipe protocol

This note describes `ConquerorRemote.exe` (the Rust code in `remote/`) and the protocol between it and
Conqueror. The C side of the protocol is `src/remote.c`. The tab side is `src/rpath.c`, `src/remoteview.c` and
`src/ui_remote.c`.

## Why a separate process

`ConquerorRemote.exe` is the only part of Conqueror that opens sockets, parses network data and holds passwords.
A crash or a bad server cannot stop the app: the app shows the remote tabs offline and starts the process again.
The Rust code has `#![deny(unsafe_code)]`. Only the module `remote/src/win.rs` (named pipes, Credential Manager,
`WNetAddConnection2`) can use `unsafe`.

## Start and the pipe

1. Conqueror starts the process on the first remote call, not at the start of the app.
2. Conqueror makes a random pipe name: `\\.\pipe\ConquerorRemote-<pid>-<24 hex digits>`.
3. The process makes the pipe with `FILE_FLAG_FIRST_PIPE_INSTANCE`, `PIPE_REJECT_REMOTE_CLIENTS` and the DACL
   `D:P(A;;GA;;;<user SID>)`. Only the same Windows user on the same computer can connect.
4. The process accepts only a client whose process ID is the `--parent` value.
5. Conqueror accepts only a server whose process ID is the ID of the process that it started
   (`plat_pipe_client_server_pid`).
6. Conqueror sends `HELLO` with the versions that it supports. The process replies `HELLO_OK` with the version
   that it uses, or `ERROR` with `E_PROTOCOL`.

Command line: `ConquerorRemote.exe --pipe <name> --parent <pid> [--test-root <folder>]`. The process refuses a
pipe name that does not start with `\\.\pipe\ConquerorRemote-`. `--test-root` lets `test://` addresses open a
local folder. Only the tests and the captures use it (`CONQUEROR_REMOTE_TEST_ROOT`).

When the process stops, all calls that wait fail with `REMOTE_E_GONE` and `remote_epoch()` changes. The next call
starts the process again, after a pause of 1 second. Each remote tab connects again and keeps its last listing on
the screen, marked offline, until then.

## Frames

All numbers are little-endian.

- A frame is a `u32` length and a body. The length is 6 to 4 MiB.
- A body is a `u16` message kind, a `u32` request ID and the payload.
- A string is a `u32` length and UTF-8 bytes. A string has no NUL and is 32 KiB or less.
- A `bool` is one byte, 0 or 1.
- A reply has the ID of its request. One request can have many replies (`ENTRIES` pages, `DATA` chunks). The
  last reply of a request is `OK`, `ERROR`, or a reply that says that it is the last one (`more` = 0, `eof` = 1).
- A data chunk is 1 MiB or less. A listing page has 2000 entries or less.

A frame that does not parse stops the connection. The process never trusts a length before it checks it.

## Requests

| Kind | Name | Payload |
|---|---|---|
| 1 | `HELLO` | min `u16`, max `u16`, client string |
| 2 | `PING` | none |
| 3 | `CANCEL` | the request ID to stop `u32` |
| 10 | `OPEN` | URL string |
| 11 | `CLOSE` | location `u32` |
| 12 | `LIST` | location `u32`, path string |
| 13 | `STAT` | location `u32`, path string |
| 14 | `READ` | location `u32`, path string, offset `u64`, length `u64` |
| 15 | `WRITE` | location `u32`, path string, offset `u64`, flags `u8`, data (`u32` length, bytes) |
| 16 | `MKDIR` | location `u32`, path string |
| 17 | `DELETE` | location `u32`, path string, recursive `bool` |
| 18 | `RENAME` | location `u32`, from string, to string |
| 19 | `SET_CREDENTIAL` | URL string, user string, secret string, save `bool` |
| 20 | `FORGET_CREDENTIAL` | URL string |
| 21 | `TRUST_HOST_KEY` | URL string, fingerprint string |
| 22 | `DEVICES` | nothing. The reply is `NET_TEXT`: one line for each device, the address, a tab and the name |
| 80 | `NETBOOT` | the start over the network: u8 op and three strings. The reply is `NET_TEXT` (`docs/notes/netboot-protocol.md`) |

Kinds 40 to 68 are the Conqueror network requests. See `docs/notes/network-protocol.md`. Kinds 70 to 75 are the
download requests (`DL_ADD`, `DL_WATCH`, `DL_CTRL`, `DL_DETAIL`, `DL_SET`, `DL_CHOOSE`, `DL_OPTIONS`), and kind 130 is their event
reply (`DL_EVENT`). See `docs/plans/m12-downloads.md`. `OPEN` of a
`peer://<device>/` URL opens the shared folders of a computer of the Conqueror network.

A path in a location is `/` or `/a/b`. The process refuses an empty part, `.`, `..` and `\`. It refuses `DELETE`
and `RENAME` of `/`.

`WRITE` flags: `W_BEGIN` (1) starts an upload, `W_END` (2) ends it. The chunks go to a staging file in
`%LOCALAPPDATA%\Conqueror\remote\staging`. At `W_END`, the process puts the file on the server under a temporary
name (`<name>.conqpart`), renames it, and checks the size with a stat. When the put fails, the process keeps the
staging file, so that the next `WRITE` can continue from its size.

## Replies

| Kind | Name | Payload |
|---|---|---|
| 101 | `HELLO_OK` | version `u16`, server string, process ID `u32` |
| 102 | `OK` | none |
| 103 | `ERROR` | code `u16`, message string |
| 104 | `OPENED` | location `u32`, capabilities `u32`, home string, display string |
| 105 | `ENTRIES` | more `bool`, offline `bool`, count `u32`, entries |
| 106 | `DATA` | offset `u64`, eof `bool`, data |
| 107 | `STAT_OK` | one entry |
| 108 | `AUTH_NEEDED` | user string, display string |
| 109 | `HOST_KEY` | fingerprint string, changed `bool` |
| 110 | `WRITTEN` | size `u64` |

Kinds 120 to 125 are the Conqueror network replies (`docs/notes/network-protocol.md`).

An entry is: name string, kind `u8` (0 file, 1 folder, 2 link), size `u64`, modification time `i64` (milliseconds
since 1970, UTC, 0 when not known), flags `u32` (1 read-only, 2 hidden).

Capabilities: `READ` 1, `WRITE` 2, `MKDIR` 4, `DELETE` 8, `RENAME` 16, `READ_RANGE` 32 (a download can continue
from an offset), `MTIME` 64, `OFFLINE` 1<<30 (the location shows its cached listings only).

Error codes: `E_PROTOCOL` 1, `E_NOT_FOUND` 2, `E_DENIED` 3, `E_AUTH` 4, `E_OFFLINE` 5, `E_UNSUPPORTED` 6,
`E_EXISTS` 7, `E_CANCELLED` 8, `E_INTERNAL` 9, `E_BAD_URL` 10, `E_NO_LOCATION` 11, `E_HOST_KEY` 12,
`E_NEEDS_PASSWORD` 13, `E_LOCKED` 14, `E_INVALID` 15.

## Addresses and backends

| Address | Backend | Crates |
|---|---|---|
| `sftp://user@host:port/path` | SFTP | `russh` (ring), `russh-sftp` |
| `ftp://`, `ftps://` | FTP, FTP with TLS | `suppaftp` (rustls with ring) |
| `dav://`, `davs://` (also `webdav://`, `webdavs://`) | WebDAV | `reqwest` (rustls), `quick-xml` |
| `s3://host:port/bucket`, `s3+http://` | S3-compatible storage, path style | own SigV4 signing (`hmac`, `sha2`) on `reqwest` |
| `smb://server/share` | SMB share that has no drive letter | `WNetAddConnection2`, then UNC paths |
| `adb://serial/sdcard` | Android device through adb (USB debugging) | `adb.exe` from the Android SDK Platform-Tools |
| `mtp://device/storage` | Phone, camera or player through MTP | Windows Portable Devices (`windows` crate, `src/win/wpd.rs`) |

Device addresses:

- `adb://` takes the device serial as the server: `adb://R58M123ABC/sdcard`, `adb://emulator-5554/`, or
  `adb://192.168.1.20:5555/` for a device on the network. `usb` and `emulator` select the one USB device or the one
  emulator. The process finds `adb.exe` on `PATH`, in `ANDROID_HOME` or `ANDROID_SDK_ROOT`, or in
  `%LOCALAPPDATA%\Android\Sdk`. Each operation is one adb command. The device shell gets each path in single
  quotes, so a file name cannot run a command on the device. An upload goes to `<name>.conqpart`, and moves to its
  name when the size is correct.
- `mtp://` takes a short form of the device name as the server: "Pixel 7" is `mtp://pixel-7/`. Two devices with the
  same name get `-2`, `-3`. The root of a device shows its storages as folders. MTP has object ids, not paths: the
  process finds the id of a path one part at a time and keeps the ids until a change. MTP cannot seek, so a read
  from an offset reads the data before it and drops it. Windows also shows USB drives as portable devices: the
  process does not list these, because they have a drive letter.
- The sidebar shows the connected devices under the Network section. The app asks for `DEVICES` every 4 seconds.
  The process lists adb devices only when an adb server runs: the list does not start one. An `adb://` address
  starts it.

In a tab, a remote folder is a path such as `sftp://me@host/home/me` (`src/rpath.h`). The root of the location
includes the bucket or the share. The path functions in `src/util.c` use `/` for remote paths, so Up, the
breadcrumb bar and the history work as they do for local folders.

## Passwords and server keys

- The process keeps passwords in Windows Credential Manager (`CRED_TYPE_GENERIC`). Each user of a server has a
  credential of its own, with the target `Conqueror/remote/<scheme>://<user>@<host>:<port>`, with
  `/<bucket or share>` for S3 and SMB. A second credential without the user name keeps the password of the last
  user, for an address that has no user name. An address with a user name uses only that user's credential. When
  the user does not select "Remember the password", the process removes the credential after the sign-in.
- `OPEN` replies `AUTH_NEEDED` when the server asks for a password and there is none. The app shows the sign-in
  sheet, sends `SET_CREDENTIAL` and opens the location again.
- SFTP checks the server key against `%LOCALAPPDATA%\Conqueror\remote\known_hosts` (SHA-256 fingerprints). An
  unknown or changed key gives `HOST_KEY`. The app shows the key sheet. A changed key has a warning, and Cancel is
  the primary button. Only `TRUST_HOST_KEY` adds a key.
- FTP and FTPS without a password and without a user name sign in as `anonymous`.
- TLS uses `rustls` with the `ring` provider and the Windows certificate store (`rustls-platform-verifier`).

## Offline listings

The process keeps the last listing of each folder in `%LOCALAPPDATA%\Conqueror\remote\cache`. The file name is
the first 16 bytes (in hex) of the SHA-256 of the location key and the path. When a location does not connect, `OPEN` gives the `OFFLINE`
capability, and `LIST` gives the cached listing with `offline` = 1. The app shows the folder and does not let
the user change it.

## Supply chain

- `cargo deny check` (`remote/deny.toml`): only crates.io, a list of allowed licenses, and no `aws-lc-rs`,
  `openssl-sys` or `native-tls`.
- `cargo audit`: the RustSec advisory database.
- The CMake target `remote_audit` runs both when `Cargo.lock` or `deny.toml` changes, if the tools are installed
  (`cargo install --locked cargo-deny cargo-audit`).
- `object_store` is not used, because its S3 support needs `aws-lc-rs`.

## Search

A name search in a remote folder uses `fs_search_walk` (`src/fs.h`) with the walk in `remoteview_search`
(`src/remoteview.c`). The walk lists the folders through the process, breadth first, on the listing's worker: one
`LIST` for each folder, at most 20000 folders. It uses the same query, ranking and result limit as a search on this
PC. It does not go into hidden folders, as on this PC. A folder that cannot be listed counts as skipped.

## Large S3 uploads

A file larger than 1 GB goes to S3 in parts (multipart upload). A part is 64 MiB, or larger when the file needs
more than 10000 parts. The parts go one after the other. When a part fails, the process aborts the upload, so the
bucket keeps no parts. The S3 copy that Rename uses has a limit of 5 GB.

## Not done yet

- Thumbnails and previews of remote files. A remote file opens from a copy in `%TEMP%\Conqueror-open`.
- A search inside the text of remote files. A name search works: see "Search" above.
- A delete on a server is permanent: servers have no Recycle Bin.
