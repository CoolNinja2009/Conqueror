# Protocol of RAID, volume groups, Btrfs, ZFS and folders (Linux)

Three operations of the session `ConquerorDiskWrite session` (`disks-write-protocol.md`, "The session", "Linux") read and change them. The code is in
`disk/src/write/pools/`. Windows and macOS answer `unsupported`. `src/disks_read.c` sends each operation that starts with `pool_` to this session.

| `op` | `args` | `done` |
|---|---|---|
| `pool_state` | none | `tools` (`mdadm`, `lvm`, `btrfs`, `zfs`, `ext4`, `xfs`: true when the program is there), `problems` (a list of texts). The `row` events come first |
| `pool_plan` | `op` and the members of the table below | `pool` (the number of the plan), `can_apply`, `loses_data`, `steps`, `checks`, `facts` |
| `pool_apply` | `pool`: the number of the last plan | `seconds`, and for a folder `saved` (the copy of `/etc/fstab`) |

`pool_state` and `pool_plan` change nothing. A check has `id`, `status` ("warn" or "fail") and `detail`, an English sentence that the view shows as it is.
A plan with a failed check has no steps and `can_apply` false.

An error of a step has the member `check`: "first" when nothing changed, "later" when a part of the work is done.

## Rows of `pool_state`

| `kind` | Members |
|---|---|
| `md` | `dev` ("md127"), `name`, `uuid`, `fs`, `level` ("raid1"), `size`, `disks`, `degraded`, `state`, `action` ("idle", "recover", "resync", "check"), `done` and `total` (sectors), `speed` (KiB in a second), `members` ({`dev`, `slot`, `state`, `can_fail`}), `system`, `points` |
| `vg` | `uuid`, `name`, `size`, `free`, `extent`, `missing`, `disks`, `system` |
| `lv` | `uuid`, `group` (the ID of the group), `name`, `path`, `size`, `fs`, `origin`, `snapshot`, `plain`, `broken`, `merging`, `used` (percent of a snapshot, or null), `snapshots`, `points` |
| `btrfs` | `uuid`, `label`, `size`, `devices`, `points`, `system`, `scrub` and `balance` ({`state`, `percent`}; `scrub` also has `errors`) |
| `sub` | `fs` (the ID of the file system), `sub` (its number), `parent`, `uuid`, `path`, `snapshot`, `read_only`, `default`, `points` |
| `zpool` | `name`, `uuid` (the GUID), `size`, `used`, `health`, `scrub` |
| `folder` | A line of `/etc/fstab` that Conqueror made: `uuid`, `folder`, `fs`, `mounted`, `here` |

`points` is the list of folders where the volume is mounted. `system`: the running system uses it.

## Operations of `pool_plan`

A member of a new array or group is {`disk`, `part`}. `disk` is an identity as in `disks-read-protocol.md`. `part` is {`number`, `start`, `length`}, or null for the full disk.

| `op` | Members | Work |
|---|---|---|
| `md_create` | `name`, `level` (0, 1, 5, 6, 10), `members`, `fs` (optional) | `mdadm --create`, then the file system |
| `md_add` | `array`, `members` (one) | A new disk. A RAID with a missing disk copies its data to it |
| `md_fail`, `md_remove` | `array`, `device`, `slot` | One disk of the array |
| `vg_create`, `vg_add` | `name` or `group`, `members` | `pvcreate`, then `vgcreate` or `vgextend` |
| `vg_remove` | `group` | Only an empty group |
| `lv_create` | `group`, `name`, `size` (0: all the free space), `fs` (optional) | |
| `lv_grow` | `volume`, `size` | The volume, then its file system (ext4 always, XFS and Btrfs only when mounted) |
| `lv_shrink` | `volume`, `size` | Only ext4, see below |
| `lv_snapshot` | `volume`, `name`, `size` | |
| `lv_merge` | `volume` (the snapshot) | The origin goes back to the state of the snapshot |
| `lv_remove` | `volume` | |
| `sub_create`, `sub_snapshot` | `fs`, `sub` (5: the top), `name`, `read_only` | A snapshot goes to `.snapshots/<name>` in the subvolume |
| `sub_delete` | `fs`, `sub`, `uuid` | |
| `scrub_start`, `scrub_stop`, `balance_stop` | `fs` | |
| `balance_start` | `fs`, `usage` (1 to 100 percent) | 100 moves all data |
| `zfs_scrub`, `zfs_stop` | `pool` (the GUID) | |
| `folder_add` | `disk` and `part`, or `array`, or `volume`; `folder` | See below |
| `folder_remove` | `folder`, `uuid` | |

`array`, `group`, `volume` and `fs` are the IDs of the rows, never a name or a path.

## Rules

1. An apply takes the lock of the session, makes the plan again from the disks as they are now, and compares the SHA-256 of the steps, checks, facts and
   members. Another value gives `identity`, and nothing is written. A plan is good for one apply.
2. Each member disk stays open from the check to the end, and `diskseq` tells about another disk in its place.
3. The session starts a program only by its full path in `/usr/sbin`, `/usr/bin`, `/sbin` or `/bin`, with a list of arguments, without a shell and with an empty environment.
   A name has 1 to 30 letters (A to Z), digits, "-" or "_", and starts with a letter or a digit. An ID must have the form of its program.
4. A disk of the running system, a disk in use, a line for it in `/etc/fstab` or `/etc/crypttab`, a member of an array, a group, a pool or a Btrfs over several disks, and content that `blkid` can't tell clearly: each of them
   refuses the plan. The user removes the disk from its old array first. No option forces it. Without `btrfs-progs`, a disk with Btrfs refuses too, because nobody can tell
   if it has more disks. `lv_remove` has the same refusals. All members are unmounted before the first one is erased.
5. Two members on one disk give an error, because one failed disk takes both. `md_add` refuses (`same`) a disk that has a working member of the array.
   A disk with larger sectors than the array, or with other sectors than the group, refuses the plan (`sector`).
6. An array of the running system keeps its good disks: `md_fail` is not possible for them. A failed disk can go, and a new disk can come.
   A group of the running system permits no change. Subvolumes, snapshots, a scrub and a balance are permitted there.
   `sub_delete` refuses (`system`) a subvolume that is a folder of the system (for example in `/var` or `/usr`), `/home` or the home folder of a user, also without its own mount.
   A subvolume below `.snapshots` can go.
7. `md_fail` refuses a disk that the array needs: the check uses the level, the slots and the copy in work.
   It also refuses during a change of the layout (`reshape`), while a copy waits (`resync_start`), for a journal, and when the disks that stay have bad blocks.
8. The order of `lv_shrink`: unmount, `e2fsck -f -p`, `resize2fs`, read the size of the file system again (`dumpe2fs`), `lvreduce` only when it fits, `e2fsck -f -n`.
   A volume with a snapshot, a striped volume, and a volume with other content than ext4 do not get smaller.
   LVM can round the size of a striped volume down, and this would cut the file system.
9. An unmount has no force. A file system in use gives `locked`.
10. For a subvolume, the session mounts the file system in a private folder `/run/conqueror-btrfs-<pid>` and unmounts it at the end, also after an error. An unmount that fails there does not make the change an error.
11. `folder_add` writes one line at the end of `/etc/fstab`: the UUID, `nofail`, a time limit of 10 seconds, and the mark `x-conqueror.folder`. The old file stays as
    `/etc/fstab.conqueror-<n>`. The new file has the same owner and mode, and takes the place of the old one in one step. When the mount fails, the old table comes back.
    `folder_remove` removes only a line with this mark. All other bytes stay.
12. Data that goes away and `lv_shrink` need the power supply or a battery above the limit of `write_apply`.
13. A program that a later step needs, and that is not there, refuses the plan (check `missing`).

## Tests

- `disk/tests/write_pools.rs`: all operations, refusals and failed steps on each system, with a false Linux that writes down the programs.
- The tests in `linux.rs` start false programs and change a false `fstab` (Linux only).
- `tools/linux/pools_guest.sh <ConquerorDiskWrite>`: the real `mdadm`, LVM and Btrfs in a small qemu guest, without root and without a disk of the PC.
- ZFS has no test with a real pool: its kernel module is not in the guest.
