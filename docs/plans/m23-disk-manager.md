# Milestone 23: Disk manager

Status: plan (2026-12-23). No code exists. The Disks view (`:disks`) shows each disk of the PC with its partitions and its
health, and it changes them. Conqueror has its own UI on all systems. A strong engine of each system does the work below it.

## 1. Decisions

| Topic | Decision | Reason |
|---|---|---|
| UI | Our own view and sheets, one model for all systems | Owner request, 2026-12-23. |
| Windows engine | disk-manage (`partmove.exe`, `ssdclone.exe`), version 0.6.6, commit `e7407a39ed96100d08fc746be94461d90ddc2852` | It moves partitions with their data, clones the running Windows and continues after a power loss. License: MIT or Apache-2.0. |
| Windows, MBR and blank disks | The Storage Management API of Windows (`MSFT_Disk`, `MSFT_Partition`, `MSFT_Volume`) in `ConquerorAdmin` | disk-manage refuses to create, delete or format on these disks. Most USB sticks are MBR. |
| Linux engine | UDisks2 through D-Bus. `partclone` for clones and images | UDisks2 is in most desktops. It asks for the password itself (polkit) and gives progress as jobs. |
| Linux, partition moves | The move engine of disk-manage with a Linux device below it, after a trial (step 8). Not `sfdisk --move-data` | The manual of sfdisk says that its move is "risky and not atomic". It has no resume. |
| macOS engine | `diskutil` with `-plist` | It is part of macOS. The macOS port is on hold, so this is the last step. |
| Reads | Conqueror reads the disk map itself, without administrator rights | disk-manage opens each disk for read, so it needs administrator rights to show a list. See section 4. |
| Source of disk-manage | CMake downloads the source of the fixed commit with a hash, applies our patches and builds with `cargo --locked` | The two patches in section 5 are necessary. An update is a decision, never automatic. |
| Its GUI, updater, installer, scheduler and WinPE media | Not built and not shipped | Conqueror has its own UI. Each part that we do not ship is a part that cannot fail. |

## 2. What the user sees

`:disks` opens the view in the place of the folder, as `:clean` and `:games` do. The right-click menu of a drive in This PC and in
the sidebar has "Manage disk", which opens the view with that partition selected.

```
Disks                                                        [Refresh]

 Samsung 980 PRO 1 TB     NVMe    Healthy   41 °C        Windows disk
 [EFI][ Windows (C:)  310 GB free of 780 GB  ######.. ][Rec][ Data (D:) ##.. ]

 SanDisk Ultra 64 GB      USB     No health data
 [ PHOTOS (E:)  12 GB free of 58 GB  ######.. ][      Unallocated 5 GB      ]

 Data (D:)   NTFS   198 GB   Partition 4 of disk 0
 [Format]  [Resize]  [Change letter]  [Rename]  [Delete]  [More]
```

- One bar shows one disk. The width of a part follows its size, but a small part keeps a minimum width.
- The fill of a part shows its used space. In Liquid, the fill is the liquid (`ui_vessel`). Nexus and Normal use their own bars.
- A click selects a part. The arrow keys move between the parts, Up and Down between the disks. F5 refreshes. Esc closes.
- A locked part has a lock and a reason, for example "Windows starts from this partition".
- Health shows Healthy, Watch this disk, Failing or No health data. A click opens the facts: temperature, hours, wear and errors.
- A failed read of one disk does not hide the other disks.

### Each change has the same four steps

1. **Choose.** A sheet takes the values. Resize has a slider on the bar and a field for the size.
2. **Plan.** The user selects Continue. Windows asks for administrator rights one time. The engine makes a dry run.
3. **Confirm.** The sheet shows the bar before and after, the list of steps, the checks and the data that goes away.
   When data goes away (format, delete, set up, clone, restore), the user types the last four characters of the serial number.
   A disk without a serial number uses the name of the disk.
4. **Run.** The view shows progress, speed and the current step. Only one disk job runs at a time on the PC.

There is no Undo. The sheet of a change that removes data says this in full words. The text follows `product-voice.md`, rule 1.3.

## 3. Scope

| Part | Windows | Linux | macOS |
|---|---|---|---|
| Disk map, health | Conqueror, step 1 and 2 | UDisks2, step 7 | `diskutil`, step 9 |
| Format, rename | disk-manage, or Windows for MBR | UDisks2 | `diskutil eraseVolume`, `rename` |
| Drive letter | disk-manage, or Windows for MBR | Mount and Unmount | Mount and Unmount |
| Create, delete | disk-manage, or Windows for MBR | UDisks2 | `diskutil` (APFS volumes also) |
| Shrink, extend | disk-manage (NTFS) | UDisks2, when `CanResize` permits it | `diskutil resizeVolume`, `apfs resizeContainer` |
| Set up a blank disk | Windows | UDisks2 | `diskutil eraseDisk` |
| Give a partition more space (with moves) | `partmove allocate`, step 5 | Step 8, only if the trial passes | Not possible |
| Clone a disk to a new disk | `ssdclone`, step 6 | `partclone`, step 8 | Later |
| Disk image, restore | `partmove backup`, `restore`, step 6 | `partclone`, step 8 | Later |

Not in this milestone: moves of C: at boot time (PreOS), WinPE media, MBR and GPT conversion, file system conversion, cluster size,
split and merge, secure wipe, recovery of deleted partitions, scheduled images, RAID, LVM, Storage Spaces and dynamic disks.
The view shows such disks, but it does not change them.

## 4. Reads without administrator rights (Windows)

A test on 2026-12-23 on this PC used a normal process and opened four disks with access 0 (no read and no write).

| Query | Result |
|---|---|
| `IOCTL_DISK_GET_DRIVE_LAYOUT_EX`, `IOCTL_DISK_GET_DRIVE_GEOMETRY_EX` | Works on all four disks |
| `IOCTL_STORAGE_QUERY_PROPERTY`, device property (model, serial, bus) | Works on all four disks |
| The same call, NVMe health log | Works on the NVMe disk. It fails on SATA and USB disks |
| Open for read (`GENERIC_READ`) | Error 5 (access denied) on all four disks |
| `MSFT_PhysicalDisk.HealthStatus` through WMI | Works on all four disks |

Thus the map and the NVMe health need no question. SATA and USB disks show the health status of Windows at first. The button "Read
details" asks for administrator rights and reads the SMART values with an ATA command. It gives "No health data" when a USB
bridge does not answer.

Volumes come from the volume functions (`FindFirstVolumeW`, `IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS`). A locked BitLocker volume
shows without its used space.

## 5. The Windows engine

### Facts from the source (version 0.6.6)

- `--json` gives one document for a list and JSON Lines for a job: `plan`, `warning`, `progress`, `done`, `error`. The
  specification is `docs/json-protocol.md` in its repository. Each document has `"version":1`.
- Without `--apply`, a command writes nothing. With `--json --apply` it also needs `--yes`.
- A `plan` event has `checks`: an `id`, a `status` (`ok`, `warn`, `fail`) and texts. The `id` values never change. The texts do.
- It refuses the partition of the running Windows and its EFI partition for delete and format, with each option.
- `move`, `allocate` and the file moves have a journal. `partmove resume` continues from it and checks the disk first.
- Its GUI stops a job with a kill of the process. It has no other stop.
- It has little use on physical disks, and version 0.6.6 corrected 12 data-safety faults of 0.6.5. Its label is "experimental".

### Patch 1: check the disk before each write

`--expect-device` has the size, the serial number, the disk GUID and the partitions of the confirmed plan. The parser accepts it for all
commands, but only `wipe`, `restore` and `ssdclone clone` compare it. `delete`, `format`, `create`, `resize`, `move` and
`allocate` ignore it without a message. A disk number can change when the user connects a disk between the plan and the run.

- Compare the value in `confirm::gate`, which each of these commands calls before its write, and again on the write handle.
- With `--json --apply` and no `--expect-device`, refuse. Thus a forgotten argument cannot write.
- `resume` is the exception, because a stopped move changed the partition table. It uses the disk GUID and the partition GUID of the
  journal, and refuses when they do not agree.
- Test each command with a changed size, serial number, disk GUID and partition. Each test must see zero writes.

### Patch 2: a stop at a safe place

- `--stdin-stop`: when the standard input ends, the job stops after the current block of a copy, or after the current step.
- The journal then has the correct position, and `resume` continues. The commands with one write have no stop.

### Later patches: a move that survives a bad disk

Two safety reviews found these faults. Each patch has a test that fails without it.

- **Before the first change.** The engine locks and releases each volume that must move, and it reads all source pieces and the full target
  range of all moves. A bad sector or an open file stops the job there, with the check `unreadable` or `in_use`. No journal is left.
- **During a move.** The engine reads back each piece and compares it before the journal counts it. A resumed move writes the last pieces
  again whose source is still whole: at most half the move distance and at most 256 MiB.
- **After a resize.** The engine compares the length in the table with the plan. A length that is not a whole number of MiB fails the plan
  (`length`), and so does a partition in the middle that is not NTFS (`move_fs`).
- **Restore and clone.** The data is flushed before the partition table changes, and the table before `done`. A restore over a partition
  empties the boot sector first and writes the real one last.
- **The journal.** Its last line is `end`. The engine, the helper and the view refuse a journal without it. Each place must be whole
  sectors. The engine tries the rename of the journal again for about 5 seconds.

Keep the patches in `cmake/patches/disk-manage/` with one subject in each file. Offer them to the project only after the owner agrees.

### The elevated session

One question of Windows must be sufficient for the plan and the run. Thus `ConquerorAdmin` gets a new job: `disks <pipe name>`.

1. Conqueror starts it with `plat_admin_pipe`, as for a clean, and sends requests as JSON lines.
2. The helper accepts only the requests of a fixed list, with typed values (disk number, partition number, size, label). It builds the
   command line itself. A request never contains a command line or the path of a program.
3. `plan` runs the dry run. The helper keeps the request and the disk identity of the `plan` event, and gives the plan a number.
4. `apply <number>` runs exactly that plan with `--expect-device`. The helper refuses each other `apply`. A plan works one time.
5. The helper sends the events of the engine to Conqueror without a change.
6. The helper stops when the sheet closes or when the pipe breaks. During a job, a broken pipe is a stop at a safe place.

The journal is `%ProgramData%\Conqueror\disks\partmove.journal`. Only administrators can write in this folder, because an elevated
process reads the file. All users can read it, so Conqueror can show an interrupted job. This place is also correct in portable
mode: the job belongs to the PC, not to the USB drive. The helper sets `DISK_MANAGE_LANG=en`.

Conqueror shows its own words for each known `id` of a check. For an unknown `id`, it shows the English text of the engine.

## 6. Safety rules

These rules apply to all engines. A step is not complete when one of them has no test.

1. Conqueror never writes to a disk without a plan of the engine on the screen first.
2. The disk of the run must be the disk of the plan. Compare the identity immediately before the write.
3. A check with `fail` stops the job. The UI has no "do it anyway". Conqueror never sends `--force-system`.
4. The disk of the running system is locked in steps 3 and 4. Step 5 opens it only for "Give C: more space"
   (`--allow-system-disk`).
5. No disk change starts from an automation rule, a Lua script, a plugin or a complete `:` line. A command only opens its sheet.
6. A folder of the disk that an instant copy, a transfer, an archive job or a video export uses makes the disk busy. Refuse with the reason.
7. While a journal exists, the only action on its disk is Continue. The view hides Format and Delete there. A partition in the middle of
   a move looks unknown to Windows, and a format would destroy it.
8. When Conqueror closes during a job, a sheet offers "Stop and continue later" and "Keep working". It never kills the engine.
9. The PC does not go to sleep during a job. On a battery below 50%, a long job does not start.
10. Steps 5 and 6 have the label "Experimental" and the text "Back up your files first" until the checks of section 10 pass.

## 7. Linux and macOS

**UDisks2.** `plat/linux/dbus.c` loads only the session bus today, so add the system bus and signals. One call of
`GetManagedObjects` gives all disks. The table shows the methods from its reference.

| Job | Call |
|---|---|
| Health | `Drive.Ata` (`SmartFailing`, `SmartTemperature`, `SmartNumBadSectors`), `NVMe.Controller` (`SmartCriticalWarning`, `SmartTemperature`) |
| Create | `PartitionTable.CreatePartitionAndFormat` |
| Delete, resize | `Partition.Delete`, `Partition.Resize`, `Filesystem.Resize` (since 2.7.2) |
| Format, label | `Block.Format`, `Filesystem.SetLabel` |
| What the PC can do | `Manager.CanFormat`, `Manager.CanResize`. They also name a missing program, for example `ntfsresize` |
| Progress, stop | The `Job` objects: `Progress`, `Cancel` |

- To shrink, resize the file system first and then the partition. To extend, use the opposite order. A stop between the two steps leaves
  a partition that is larger than its file system, which is safe. The next start offers to complete it.
- UDisks2 has no dry run. Conqueror makes the plan itself from the same model, with the same checks and `id` values.
- UDisks2 has no identity check. Read the serial number, the size and the UUID values again immediately before each call.
- A locked LUKS partition, LVM, RAID and btrfs with more than one disk are only for reading.
- Without UDisks2, the view shows the map from `/sys/block` and says which package is missing.

**partclone** has the license GPL-2.0. Conqueror starts it as a separate program and does not ship it. The view says which package is
missing. `ConquerorAdmin` for Linux starts it through `pkexec`.

**macOS.** The preview does not compile the `ui_*.c` files. It has an AppKit window. Thus macOS uses the model (`disks.c`) and its own AppKit view.
`diskutil list -plist` and `info -plist` give the map, and `resizeVolume <device> limits -plist` gives the range of a resize without a change.
Test on disk images only.

## 8. Files

| File | Job |
|---|---|
| `src/disks.c`, `src/disks.h` | The model without Bare and system calls: disks, partitions, free space, requests, plans, checks, layout before and after, the size of each bar part |
| `src/disks_job.c` | One job on a worker: plan, confirm, run, stop, resume, for each engine |
| `src/disks_partmove.c` | The requests, documents and events of disk-manage |
| `src/ui_disks.c` | The view, the sheets, the keys and the health facts |
| `src/plat/plat_disks.h` | The interface: `plat_disks_read`, `plat_disks_health`, `plat_disks_can`, and a session with `plan`, `apply`, `stop` and events |
| `src/plat/win/disks.c` | The reads of section 4, and change messages when a disk arrives or goes |
| `src/plat/win/disks_admin.c` | In `ConquerorAdmin`: the session, the start of the engine, SMART of SATA disks, the Windows functions for MBR and blank disks |
| `src/plat/linux/disks.c`, `src/plat/mac/disks.m` | UDisks2, and `diskutil` |
| `cmake/disks.cmake`, `cmake/patches/disk-manage/` | The download with a hash, the patches, the cargo build, the copy beside `Conqueror.exe`, the licenses |
| `docs/notes/m23-disks-wording.md` | The UI words, also one line for each `id` of a check |
| `tests/test_disks.c`, `tests/test_disks_job.c`, `tests/disks_stub.c` | The model, and the jobs with a fake engine that writes nothing |
| `tools/test_disks.ps1`, `tools/linux/test_disks.sh` | Real engines on virtual disks: VHDX files, and loop devices in the VM |

Small changes: `ui_commands.h` and `ui_commands.c` (group `disks`), `ui_tools.c` and `main.c` (the hooks, as for `ui_games_*`), `ui_context.c`,
`elevate.c`, both `admin_helper.c` files, `packaging.cmake`, `THIRD_PARTIES.md` and the code map in `CLAUDE.md`.

## 9. Steps

Each step ends with a build, its tests, a commit and an entry in HANDOFF.md. Do not start a step before the tests of the step before it pass.

| Step | Work | Complete when |
|---|---|---|
| 1. Map | `disks.c`, `plat_disks_read` for Windows, `ui_disks.c` in the three styles, `:disks`, "Manage disk" | The map of a PC and of six test layouts is correct. No question for administrator rights. No write code exists |
| 2. Health | NVMe log, Windows status, "Read details" for SATA | Correct with an NVMe, a SATA and a USB disk. A disk without data says so |
| 3. Engine | `disks.cmake`, both patches, the elevated session, `disks_job.c`, the stub | The tests of rules 1 to 4 pass with the stub and on VHDX files. No UI yet |
| 4. Daily work | Format, rename, letter, create, delete, shrink, extend, and "Set up this disk" for blank and MBR disks | `tools/test_disks.ps1` passes for GPT, MBR and blank disks. A disk that changes its number between plan and run gets no write |
| 5. More space | `allocate` with the list of steps, Stop, Continue after an interruption | 20 stops at random places on a VHDX: `resume` completes each one, and all file hashes are the same |
| 6. Clone and image | `ssdclone`, `backup`, `restore` | A clone starts in a virtual machine. A restored image has the same file hashes |
| 7. Linux, map and daily work | UDisks2 | `test_disks.sh` passes in the VM with ext4, btrfs, NTFS, exFAT and FAT32 |
| 8. Linux, large jobs | `partclone`. A trial of two days at most: the `Dev` interface of `engine.rs` with a Linux block device | The test of step 5 passes on a loop device. If not, Linux has no moves, and the view offers GParted when it is installed |
| 9. macOS | `diskutil` and the AppKit view | After the hold of the port ends |

Steps 1 and 2 are useful alone and carry no risk for data. They can go out before the others.

## 10. Tests

- **Never use a real disk in a test.** `tools/test_disks.ps1` makes its own VHDX files in a temporary folder. It continues only when the
  bus is "File Backed Virtual" and the disk belongs to a file that this run made. It needs an administrator, so it is not in `ctest`.
  Its cases include a dead engine and a detached disk in the middle of a copy, 4096-byte sectors, clusters of 64 KB, an exFAT partition
  that must move and an open file. `-RealDisk` reads the whole disk first. A bad area is reported with its place, and then no allocate runs.
- `ctest` has the model and the stub. The stub replays saved plans and events: a broken line, an unknown event, an unknown `id`, version 2,
  an error after `plan`, no end, and an exit code without an event.
- Use one VHDX for each case, so the cases can run at the same time.
- Layouts for the model: GPT with EFI and recovery, MBR with logical partitions, blank, dynamic, a disk with 4096-byte sectors, 128
  partitions, a disk of 1 GB and one of 20 TB, and a disk that goes away during the read.
- Capture the view in Liquid, Normal, Nexus, Compact and high contrast, and with 200% scaling. Test the sheets with the keyboard only.
- **Checks on real hardware (the owner decides when).** A spare SSD and a USB stick without important data: format, resize, `allocate`,
  a pulled cable, a power loss during a move, and a start from a clone. The label "Experimental" stays until these pass.

## 11. Risks

| Risk | Answer |
|---|---|
| A fault in disk-manage destroys data | One fixed version, our own tests before each update, no `--force-system`, the label "Experimental" for large jobs |
| The project stops. It is two months old and has almost one author | We have the source of a fixed commit and the license permits our own copy |
| The patches do not fit a new version | Each one is small and has one subject, and its tests fail without it |
| A security program blocks a tool that writes to disks | The programs are separate files. They have no signature, because the helper compares their hash. The map does not need them |
| The user stops the PC in the middle of a move | The journal continues. The next start of Conqueror shows "A disk job didn't finish" with Continue |
| A sector becomes bad during a move, after the read of all sectors | The move stops with its journal. The partition stays hidden until the sector reads again. No copy of the files exists in this case, so "Back up your files first" stays on the sheet |
| A USB bridge ignores a flush, and the power goes | Reduced. A resume writes the last pieces again. Open: a move of a short distance has only small pieces to write again, more than half the distance can be lost, and nothing repairs writes that get lost after the last piece, when the partition table changes. The read after a write can come from the cache of the disk |
| Another program replaces `partmove.exe` or `ssdclone.exe` in the folder of Conqueror, which a normal process can write in a per-user installation | `ConquerorAdmin.exe` has their SHA-256 and starts no other file. They need no DLL of that folder |
| Another program replaces `ConquerorAdmin.exe` itself, or `vcruntime140.dll` beside it, in a per-user installation | Open. The next UAC prompt then gives the rights to that program. The same is true for each program that a user installs for one account. Only an installation in Program Files prevents it |
| Rust or the download is missing | As with Ravager: a warning, no engine, and the view shows only the map and the health |

## 12. Not verified yet

Examine these points in the step that needs them.

- The engines are built, and their tests pass on disks in memory. The first elevated run of `tools/test_disks.ps1` (2026-12-23, virtual disks)
  proved the refusals for the disk of the running Windows, and that Windows makes a disk with 4096-byte sectors. All other cases stopped at
  the setup, because the helper did not know a blank disk. That is corrected. The third run proved setup, format, names and letters, and
  the exchange of a disk between the plan and the job. The fifth run proved all other operations on virtual disks, with stops, a killed
  engine and a disk that goes away in the middle of a move. Only a format without a drive letter failed (patch 0020, proved by the sixth run). A full NTFS format is not possible on a disk that takes its space when it needs it (a rule of Windows, found by the seventh run). A real disk must give the proof of a full NTFS format. The first run on a real disk (a USB stick) found faults
  that virtual disks do not show. HANDOFF.md has the list. The fifth run on that stick proved the corrections (119 checks, 0 failed). A real hard
  disk, a clone from a removable disk, a pulled cable and a power loss are not tested.
- **Programs that watch a volume.** Everything (the search program) keeps a read-only handle to each NTFS volume, for all time. Then
  `FSCTL_LOCK_VOLUME` fails, and with it each job on that volume. `format.com /x` and Disk Management dismount such a volume by force.
  The helper does the same (`disks_users.c`), but only when it finds no file, folder or mapped file of the volume in use, no handle that can write,
  no file that the network uses and no attached virtual disk on it. Else the job stops and names the program. Limit: Windows gives no
  program the handles of protected processes (the system, a virus scanner). The fourth run
  showed that an open file stops format and delete with the name of the program. The fifth run proved the release (case `users`).
- A Windows that starts from a VHDX file: the disk with that file is not marked as a disk of Windows. A job that needs the lock of its
  volume must fail, because the file is open. Nobody tested this. The label and the letter need no lock.
- A disk behind a RAID controller gets the same rules as other disks, because Windows shows it as one disk. Nobody tested this.
- Sleep during a job (step 5). `win.rs` has no call that prevents it, so the helper must do this (rule 9).
- A resize of NTFS and exFAT through UDisks2 on the systems that we support (step 7).
- The `asr` program for clones on macOS (after step 9).

Sources: [disk-manage](https://github.com/tsuyoshi-otake/disk-manage) (README, `docs/json-protocol.md`, `docs/recovery.en.md` and source at
version 0.6.6), the [UDisks2 reference](https://storaged.org/udisks/docs/), the
[manual of sfdisk](https://man.archlinux.org/man/sfdisk.8.en), the [manual of partclone](https://man.archlinux.org/man/extra/partclone/partclone.8.en)
and the [manual of diskutil](https://keith.github.io/xcode-man-pages/diskutil.8.html).
