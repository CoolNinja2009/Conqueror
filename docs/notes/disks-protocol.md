# Protocol of the disk engines, version 1

The Disks view (docs/plans/m23-disk-manager.md) starts one session for each sheet that changes a disk. The two sides send JSON lines (UTF-8,
one object in each line, 64 KiB or less). The view does not know which engine works. All sizes and offsets are bytes.

| System | The other side |
|---|---|
| Windows | `ConquerorAdmin.exe disks <pipe name>`, elevated. It starts `partmove.exe` and `ssdclone.exe`, or calls Windows for MBR and blank disks |
| Linux | A thread in Conqueror that calls UDisks2. Large jobs: `ConquerorAdmin disks` through `pkexec` |
| Tests | `disks_stub`, when `CONQUEROR_DISKS_STUB` has its path. It writes nothing to a disk |

## Requests

`{"v":1,"id":7,"req":"plan","op":"format","disk":{...},"part":{...},"args":{...}}`

- `id`: a number that the client chooses. Each event of the answer has the same `id`.
- `req`: `plan`, `apply`, `stop`, `resume`, `status`, `health` or `close`.
- `disk`: what the user saw: `number` (Windows) or `path` (Linux, `/dev/sdb`), `serial`, `size`, `guid` (or null), `style` ("blank", "mbr", "gpt"), `model`.
- `part`: `number`, `start`, `length`, `guid` (or null). Not present when `op` works on the full disk.
- An unknown `req`, `op` or member of `args` gives an `error`. The engine never guesses.

| `op` | `args` | Data goes away |
|---|---|---|
| `format` | `fs`, `label`, `full` | yes |
| `label` | `label` | no |
| `letter` | `letter` ("E"), or null to remove it. Linux: `mount` true or false | no |
| `create` | `offset`, `size`, `fs`, `label`, `letter` ("auto", "none" or a letter) | no |
| `delete` | | yes |
| `resize` | `size`. Without `size`: only the range | no |
| `setup` | `style` ("gpt" or "mbr"), `fs`, `label`: a new table and one partition | yes |
| `allocate` | `from` (partition number), `size`: gives `part` more space, with moves | no |
| `clone` | `target` (a `disk` object), `grow` | yes, on the target |
| `backup` | `file` | no |
| `restore` | `file`, `offset` | yes, when `part` is present |

- `apply` has `plan` (the number of a plan). It carries no other value. A plan works one time, in the session that made it, and only when
  it is the newest plan.
- `resume` has `plan` too. A `plan` with `"op":"resume"` comes before it.
- `stop` stops a job at a safe place. The answer is the last event of the job.

## Events

Each event has its name in the member `event`: `{"event":"plan","id":7,...}`. `ready` has `v` and no `id`. An `error` before `ready` can
have no `id`. The `stop` request has the `id` of its job.

| Event | Members |
|---|---|
| `ready` | `v`, `engine` ("disk-manage 0.6.6"), `ops` (the list of `op` that work here) |
| `plan` | `plan`, `op`, `loses_data`, `can_apply`, `steps` (`n`, `kind`, `partition`, `from`, `to`, `length`), `checks`, `min`, `max` (range of a resize) |
| `progress` | `phase`, `step`, `steps`, `done`, `total`, `rate` |
| `warning` | `message` |
| `done` | `seconds` |
| `stopped` | `resumable` |
| `status` | `job`: null, or `op`, `disk`, `part`, `done`, `total`, `error` |
| `health` | the members of `DiskHealth` in `src/plat/plat_disks.h`. `level` is "none", "good", "watch" or "failing" |
| `error` | `code`, `message` (English, from the engine) |

- A check has `id`, `status` (`ok`, `warn` or `fail`), `detail` and `fix`. `can_apply` is false when one check has `fail`.
- The last event of a `plan` is `plan` or `error`. The last event of a job is `done`, `stopped` or `error`.
- `code`: `identity` (the disk is not the disk of the request), `busy`, `locked`, `check`, `denied`, `unsupported`, `engine`, `io`, `protocol`.

## Rules for each engine

1. Before each write, compare the disk with the identity of the plan again: the serial number, the size, the GUID and all partitions. On a
   difference, write nothing and send `identity`.
2. When a disk has no serial number and no GUID, the engine refuses each `op` that loses data, except `setup`. For `setup`, compare the size,
   the model and the device path.
3. The disk of the running system is locked for each `op` except `label`, `backup`, `allocate` and the source of `clone`.
4. When the session ends during a job, stop at a safe place. Never kill the engine during a step with one write.
5. No request contains a command line or the path of a program.
6. When two disks have the same serial number, size, model and GUID, refuse each `op` that writes to one of them (`identity`).

## Windows

`src/plat/win/disks_admin.c` is the engine side in `ConquerorAdmin.exe`.

- `ops` in `ready` has only what works: without `partmove.exe` there is no `allocate`, `backup` and `restore`, without `ssdclone.exe` no `clone`.
- One job works at a time on the PC. An `apply` during the job of another window gets `busy`.
- The `error` of `status` is null for a job in work, `interrupted` for a job that can continue, or `unreadable` for a damaged journal.
- A new `plan` ends the dry run of the plan before it. That one gets `busy`.
- A `stop` during an operation with one write (for example a format) has no effect. The last event is then `done`.
- `clone` erases the target first, also when it has partitions. A stop after that leaves an empty target, and `resumable` is false.
- A `resume` on a disk with a new number changes only the number in the journal. The GUID of the disk must be the one of the journal.
- MBR and blank disks, names and letters do not use the engine. All other work is a run of `partmove.exe` or `ssdclone.exe`.

Tests without rights: `CONQUEROR_DISKS_PLAIN=1` starts the helper without a prompt, `CONQUEROR_DISKS_ADMIN` names the helper,
`CONQUEROR_DISKS_DIR` has the journal and `CONQUEROR_DISKS_FIXTURE` is a JSON file with disks. An elevated helper ignores the last two.
Real writes: `tools/test_disks.ps1`.
