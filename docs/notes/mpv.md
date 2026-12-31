# mpv IPC and the Windows player build

Sources are mpv's manual at <https://mpv.io/manual/master/> (cited by section) and the mpv source at the
commit Conqueror ships, `afd386480c`, on GitHub (`https://github.com/mpv-player/mpv/tree/afd386480c`).
Conqueror's adapter is `src/player.c`; `Conqueror Player` is `src/play/` using libmpv from that build.

## Starting mpv with a private pipe

- `--input-ipc-server=<filename>` enables the JSON IPC server. On Windows the path is in the pipe namespace,
  `\\.\pipe\<name>`; if the prefix is missing mpv adds it, so `--input-ipc-server=/tmp/mpvsocket` and
  `--input-ipc-server=\\.\pipe\tmp\mpv-socket` are equivalent on Windows. Manual: **OPTIONS → `--input-ipc-server`**.
- Each launch gets its own pipe. Conqueror uses `\\.\pipe\conqueror-mpv-<32 hex digits>` from 128 bits of
  `BCryptGenRandom` (`player_play` in `src/player.c`), so two launches and other users' processes cannot guess or
  reuse it. The JSON IPC protocol has no authentication or encryption and exposes commands such as `run`
  (manual: **JSON IPC** warning); it is for a local player under our control only.
- Conqueror connects with `CreateFileW`, and when it started the process itself it checks
  `GetNamedPipeServerProcessId` against `GetProcessId` of the child (`connect_pipe` in `src/player.c`), so a process
  that grabs the pipe name first is not followed. Named pipes exist only while a server instance is open; after mpv
  exits the name can be created again.
- A private pipe name should not be reused across launches if an old mpv might still be alive; a fresh random name
  per launch also avoids guessing.

## JSON IPC protocol

Manual: **JSON IPC**. The wire format is UTF-8 JSON (RFC 8259) with one message per line terminated by `\n`; `\n`
must not appear inside a message. Every message is either a command, a reply or an event:

- **Command:** `{ "command": ["command_name", "param1", "param2", ...] }`. Parameters are native JSON values.
  Named arguments are also accepted when `command` is an object (manual: **Commands with named arguments**).
- **Reply:** `{ "error": "success", "data": ... }`. `error` is a string; `data` is command-specific (may be
  `null`). If the command included `request_id`, an integer in `-2^63..2^63-1`, it is copied into the reply;
  otherwise replies carry `"request_id": 0` (manual: **Protocol**). Users of `request_id` match replies to
  commands, since events can interleave.
- **Event:** `{ "event": "event_name", ... }`, with event-specific fields. Examples: `file-loaded`, `seek`,
  `playback-restart`, `end-file`, `shutdown`, and `property-change`.
- **Asynchronous commands:** `"async": true` on the command lets other commands run while it executes; its reply
  can arrive out of order based on `request_id` (manual: **Asynchronous commands**).
- **Data flow:** mpv does not service IPC while executing a command and writing its reply; replies to messages are
  sent in sequence. Events may be queued before a reply, so clients must read and ignore events while waiting for a
  command reply (manual: **Data flow**).
- **Observing properties:** `{"command":["observe_property",1,"time-pos"]}` registers numeric id `1`; when the
  property changes mpv sends `{"event":"property-change","id":1,"name":"time-pos","data":...}` (manual:
  **Commands → `observe_property`**). The connection must stay open: closing it destroys the IPC client and
  unregisters its observed properties. `observe_property_string` always sends the value as a string.
- **`keypress <name> [scale]`:** sends a key event through mpv's input handler using the `input.conf` naming
  scheme, triggering whatever binding is configured; `scale` feeds scalable commands (manual: **List of Input
  Commands → `keypress`**). `keydown`/`keyup` keep a KEYDOWN flag for repeatable bindings. Conqueror Player uses
  `keypress` to forward its own keyboard and wheel input to mpv (see `README.md` for the key translation).

The properties Conqueror observes (`observe` in `src/player.c`; names from manual **Properties**):

| Property | Type | Meaning |
| --- | --- | --- |
| `path` | string | Path of the current file (may be relative; resolve against mpv's working directory) |
| `time-pos` | number (seconds) | Current playback position |
| `duration` | number (seconds) | File duration |
| `pause` | bool | Paused state |
| `eof-reached` | bool | End of playback reached; mainly useful with `--keep-open` (manual **Properties → `eof-reached`**), since with a playlist mpv otherwise moves on or exits at once |

Conqueror also observes `media-title`, `fullscreen`, `track-list`, `chapter-list`, `playlist`, `playlist-pos`,
`playlist-count`, `idle-active`, `speed`, `dwidth`, `dheight`, `ab-loop-a`, `ab-loop-b`, `chapter` and
`loop-file` for the player UI. `time-pos` is read each frame with `get_property` instead of observing it, because
mpv reports it on every video frame and each wake draws a UI frame (`read_clock` in `src/play/play.c`).

## Events the adapter uses

Manual: **List of Events** (the names are what `mpv_event_to_node()` and JSON IPC expose).

- `file-loaded`: after a file was loaded and begins playback.
- `seek`: emitted on seeking, including internal seeks (for example ordered-chapter segment changes).
- `playback-restart`: start of playback after a seek or after a file was loaded.
- `end-file`: after a file was unloaded. It has `reason` with exactly these values:
  - `eof` — the file ended (can include incomplete files or broken network connections in some cases).
  - `stop` — ended by a command.
  - `quit` — ended by the quit command.
  - `error` — an error happened.
  - `redirect` — playlists and similar (details in `MPV_END_FILE_REASON_REDIRECT`).
  - `unknown` — normally doesn't happen; could appear if a script API is out of sync.
  - It also has `playlist_entry_id`, `file_error`, and for `redirect` the `playlist_insert_id` /
    `playlist_insert_num_entries` fields.
- `shutdown`: sent when the player quits; the script/client should terminate.

Conqueror's handling (`handle` in `src/player.c`):

- On `property-change` for `path`, the path is resolved against the directory of the file Conqueror asked mpv to
  play, normalized, and if it differs from the tracked file the old file is checkpointed and a new watch session
  starts (`watch_begin`). `time-pos` checkpoints every 5 s while ready and not paused; `duration` records the
  length; `pause` true checkpoints immediately; `eof-reached` true also marks the file watched as a fallback for
  `--keep-open`.
- On `file-loaded`, `ready` is cleared until mpv reaches its start position so a temporary 0:00 does not erase saved
  progress. On `seek`, `seeking` is set. On `playback-restart`, the first restart after loading marks `ready`; a
  later restart after a seek checkpoints the committed position.
- On `end-file`, reason `eof` is saved as `WATCH_ENDED` (watched); every other reason is saved as
  `WATCH_PROGRESS`. `shutdown` saves a final checkpoint and stops following.
- A read failure (pipe broken) also saves the last known position and stops following, which is how a crashed or
  killed mpv keeps its latest checkpoint.

## Seeking after the right file loads

Two mechanisms, both documented in the manual:

- **`--start=<relative time>`** is an option read at load: `--start=5`, `--start=00:56`, `--start=-56` (from the
  end), `--start=50%`, or `--start='#2'` chapter (manual: **OPTIONS → `--start`**). Conqueror passes
  `--start=<seconds>.<milliseconds>` on mpv's command line before the file and also passes
  `--resume-playback=no` so mpv's own watch-later positions do not interfere (`player_play` in `src/player.c`).
  Because `--start` applies when the file loads, no command race exists before `file-loaded`.
- **The `seek` command** after load, for example `{"command":["seek","12.5","absolute+exact"]}`; mpv signals the
  completed seek with `seek` then `playback-restart` events. This is used for later seeks, and by the VLC helper
  (`seek_to` in `src/plat/win/apps/vlc_helper.c`) which has no equivalent start-on-command-line option.

For both, do not save a position until `playback-restart` after the initial `file-loaded` (Conqueror's `ready`
gate): mpv can emit `time-pos` near 0 before it reaches `--start`.

## Pipe when mpv crashes or is killed

The manual states that the IPC protocol is insecure and local, and that closing the connection unregisters
observed properties; it does **not** specify what happens to the named-pipe server when mpv crashes. [INFERENCE]
from Win32 named-pipe semantics: the pipe instance is owned by the mpv process; on a normal exit, crash or
`TerminateProcess` the kernel closes its handles, so:
- a client already connected sees its pending or next `ReadFile`/`WriteFile` fail with `ERROR_BROKEN_PIPE` (or return
  zero bytes), and
- a new client's `CreateFileW` gets `ERROR_FILE_NOT_FOUND` until a new process creates the pipe.

`src/player.c` treats a read failure as the player disappearing and saves a `WATCH_PROGRESS` checkpoint. This is
covered by `tests/test_player.c` (`a_crash_keeps_the_latest_position`, a fake pipe server that drops the pipe).
`--input-ipc-server` itself warns that mpv can output invalid UTF-8 in corner cases (manual: **JSON IPC → UTF-8**);
Conqueror's minimal JSON reader copies UTF-8 runs through `MultiByteToWideChar` rather than rejecting them.

## Which mpv build to ship

- mpv's official installation page (<https://mpv.io/installation/>) says all Windows binary packages are
  unofficial third-party builds except first-party CI builds. It lists shinchiro's git builds at
  <https://github.com/shinchiro/mpv-winbuild-cmake/releases>, zhongfly's builds, and GitHub CI.
- Conqueror Player ships libmpv from shinchiro's `mpv-dev-x86_64-20261208-git-afd386480c` build; the files needed
  to run it are `ConquerorPlayer.exe` and `mpv\libmpv-2.dll` next to it (`src/play` loads the DLL at run time). The
  compile-time header is `third_party/mpv/client.h` (mpv's ISC-licensed client API header).
- License: mpv is GPL-2.0-or-later by default (or LGPL-2.1-or-later for builds configured that way); this
  shinchiro build is GPLv2-or-later. `third_party/mpv/LICENSE.GPL`, `Copyright` and `SOURCE.txt` ship with the
  player; `SOURCE.txt` points to the mpv source at commit `afd386480c` and the shinchiro build recipe. If the
  libmpv binary changes, update those files and the notices (`THIRD_PARTIES.md`).
- `mpv.exe` installed by the user (or winget's `shinchiro.mpv`) is not redistributed by Conqueror; it is only
  launched as a child when present. The installer's **Conqueror Player** option (on by default) installs the
  `player/` files; when unticked, Conqueror uses mpv.exe or VLC if present, else the get-a-player sheet.
- The VLC helper and Conqueror Player both receive mpv's IPC events. Conqueror Player serves the same IPC commands
  and events on a pipe given with `--input-ipc-server` so Conqueror follows it exactly like mpv.exe.

## Unconfirmed

- Whether mpv on Windows removes a stale pipe name after an unclean exit; Conqueror avoids the question by using a
  fresh random pipe name per launch.
- The exact value of mpv's internal JSON IPC read/write chunking for very large lines; Conqueror caps a line at
  1 MiB and drops absurd lines (`LINE_MAX_BYTES` in `src/player.c`).
- Whether every third-party Windows libmpv build has the same license flags; the shipped `SOURCE.txt` records the
  exact build used.
