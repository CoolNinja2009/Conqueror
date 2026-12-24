# Protocol of the disk writer, version 1

`ConquerorDiskWrite` is a second program of the crate `disk/`. It clones disks, restores images, writes partition tables and changes partitions (docs/plans/m24-disk-suite.md,
groups D and E). It is the only program of the crate with code that writes to a disk. Only `ConquerorAdmin` starts it: on Windows after a
comparison of its SHA-256, as for `partmove.exe`. The rules of `disks-protocol.md` and the safety rules of Milestones 23 and 24 apply.

## One run

`ConquerorDiskWrite` takes no option. It reads one JSON line of at most 4 MiB from its input: the request. More lines on the input are `stop`, `pause` and
`resume`. The end of the input is a stop. It writes events as JSON lines, as in `disks-protocol.md`: `plan`, `progress`, `warning`, `done`, `stopped`, `error`.

`{"v":1,"do":"identify","path":...}` opens one disk for reading only and answers one event `done` with `serials` (a list), `model`, `size`,
`sector`, `guid` (null for a blank disk), `style` and `layout`: exactly the values that `expect` compares. No other member is permitted.
`ConquerorAdmin` compares them with what it read itself, and then uses them in `expect`. `expect.serial` is one of `serials`, or "" when the
list is empty.

`{"v":1,"do":"plan"|"apply","op":...,"source":{...},"targets":[{...}],"parts":[...],"options":{...},"plan":"<hash>"}`

- `do`: `plan` opens nothing for writing. It gives the event `plan` with `steps`, `checks`, `loses_data`, `parts` (the layout that a run makes), `min` (the smallest target)
  and `plan`: the SHA-256 of the canonical plan with the identities. An `apply` makes the plan again and compares: another value gives `identity` or `changed`,
  and it writes nothing.
- `source`: {`path`, `expect`} for a disk, or {`image`} with an image object of `disks-image-protocol.md`. `volumes` is optional: a list of {`number`, `path`}. The content
  of the partition `number` then comes from `path`: a shadow copy, or a file system that the caller locked. It must have
  the boot sector or the serial number of that partition (check `volume`), except when the partition has BitLocker.
  `numbers` is optional: a list of {`number`, `start`} with the partition numbers of the caller. Then `volumes`, `parts`, `grow` and each `from` of the
  answers use these numbers. Windows counts the partitions of an MBR without the empty entries and the extended partition, so its number 3 can be the
  number 5 of the table. Without `numbers`, all numbers are those of the table: the place in the GPT list, 1 to 4 in an MBR, 5 and more for logical ones.
- `targets`: a list of {`path`, `expect`}. `expect` has `serial`, `model`, `size`, `sector`, `guid`, `style`, and `layout`: the SHA-256 of the table areas of the disk
  as the caller read them. All members must agree with the open handle. `style` is "blank", "mbr" or "gpt". `guid` is the disk ID of a GPT, the
  signature of an MBR (8 hex digits), or null. All members are necessary.
- `layout` is the SHA-256 of these ranges, sorted by offset and without doubles: sector 0, sector 1, the last sector, sector 0 and each EBR of
  an MBR (each sector of the chain with a signature, also one without a partition), both headers and both lists of entries of a GPT. For each range: the offset and the length (8 bytes each, little-endian), then the bytes.
- `parts`: a list of {`from` (partition number of the source), `start`, `length`}, in bytes of the target. Without `parts` the layout is the one of the
  source, with an alignment of 1 MiB. `grow`: the number of the partition that gets the rest. `parts` and `grow` do not go together.
- With more than one target, the smallest target decides the layout, and all targets get the same one. `clone_part`, `restore_part` and `compare`
  take one target. `clone_part` and `restore_part` take exactly one member of `parts`.
- `compare` takes `source` as a disk or an image. A partition of the source is compared with the partition of the target that has its number.

| `op` | Work | `options` |
|---|---|---|
| `clone` | The disk or the chosen partitions to one or more targets | `mode` ("used", "all"), `clean`, `new_ids`, `check`, `delta`, `skip_bad`, `style`, `efi` |
| `clone_part` | One partition into a partition or into free space of the target. The rest of the target stays as it is | the same, without `style` and `efi` |
| `restore` | An image of a disk to a disk | the same as `clone` |
| `restore_part` | One partition of an image into a partition or into free space | the same as `clone_part` |
| `table_write` | A saved table to a disk: `source` is {`table`} (below) | `check` |
| `compare` | Reads the source and the target, writes nothing | `mode` |

`check` is true when the request does not say otherwise. `mode` is "used" when the request does not say it. `clean` belongs to `mode` "used".

`style` is "gpt": an MBR disk becomes a GPT disk on the target. `efi` is the length of a new and empty EFI partition in bytes, in whole MiB, and needs `style`. Without it or
with 0, there is no new partition. 260 MiB is a good value: the smallest one is about 33 MiB with sectors of 512 bytes, and about 260 MiB with sectors of 4096 bytes. The answers
have the new partition in `parts` with `from` 0.

A saved table: {`v`: 1, `sector`, `size` (of the disk that it came from), `areas`: [{`offset`, `data` (hex)}]}. The areas are those of `layout`
(`write::tables::save` makes it). On a disk of another size, the GPT gets its backup at the new end.

## Operations without a source

These operations change a disk without a copy. The code is in `change.rs` (the common order), `edit.rs`, `logical.rs`, `layout.rs` and `mkfat.rs`. The request has no `source`, no
`parts` of a clone and no `options`. An unknown member is an error. `edit`, `serial`, `logical` and `format_fat32` take one target. `clear` and `layout` take 1 to 16 targets.

| `op` | Work | Members | `loses_data` |
|---|---|---|---|
| `edit` | Changes values of partitions in the table | `edits` | false |
| `serial` | Gives a volume a new serial number or UUID | `number`, `serial` | false |
| `logical` | A primary partition of an MBR disk becomes a logical one, or a logical one becomes a primary one. It stays at its place | `number`, `start`, `to`: "logical" or "primary" | false |
| `clear` | Removes all partitions | `style`: "none", "gpt" or "mbr" | true |
| `layout` | Writes a new table, with FAT32 volumes when the request asks for them | `style`, and `parts` or `from_table` | true |
| `format_fat32` | Makes an empty FAT32 volume in a partition | `number`, `label`, `cluster`, `full` | true |

```
{"v":1,"do":"plan","op":"edit","targets":[{...}],"edits":[{"number":1,"name":"Data","guid":"new","hidden":true}]}
{"v":1,"do":"plan","op":"serial","targets":[{...}],"number":1,"serial":"1A2B-3C4D"}
{"v":1,"do":"plan","op":"logical","targets":[{...}],"number":2,"start":1074790400,"to":"logical"}
{"v":1,"do":"plan","op":"clear","targets":[{...},{...}],"style":"gpt"}
{"v":1,"do":"plan","op":"layout","targets":[{...}],"style":"gpt","parts":[{"size":314572800,"type":"efi","fs":"fat32","label":"EFI"},{"share":50},{}]}
{"v":1,"do":"plan","op":"format_fat32","targets":[{...}],"number":1,"label":"USB","cluster":0,"full":false}
```

- `edits`: a list of {`number`, `start`, and one or more of the members below}. A partition is in the list one time.
- `start` (`edit`, `serial`, `logical` and `format_fat32`): the first byte of the partition. Windows counts partitions without the empty entries of the table, so its number can be the one of
  another partition. With `start`, the program finds the partition by its place, and `number` is only the name in the answers. `ConquerorAdmin` refuses a request without it.
  - `type`: a GUID for GPT, or two hex digits for MBR ("0x07"). It does not go with `hidden` on an MBR partition.
  - `name` (GPT): at most 36 units of UTF-16. `guid` (GPT): "new" or a GUID.
  - `attributes` (GPT): {`set`: [...], `clear`: [...]} with `required`, `no_block_io`, `legacy_boot`, `read_only`, `hidden`, `no_letter` and `shadow`.
  - `active` (primary partition of an MBR): true removes the flag from the other partitions.
  - `hidden`: on GPT the attributes `hidden` and `no_letter`. On MBR the types 0x01, 0x04, 0x06, 0x07, 0x0B, 0x0C and 0x0E and their forms with 0x10.
- `serial`: "new", or the hex digits as the user reads them. Dashes are permitted. NTFS has 16 digits, FAT and exFAT have 8, and ext2, ext3 and ext4 have 32.
  `number` 0 is the volume of a disk without a table.
- `logical`: `parts` of the answers has the partition with its new number of the table (5 and more for a logical one).
- `parts` of a `layout`: a list of {`size` in bytes, or `share` in percent, or neither; `type`, `name`, `fs`, `label`, `cluster`}. The fixed sizes go first. A share is a part of
  the space that they leave. The parts without a size divide the rest. `type` is "data", "efi", "msr", "recovery", "linux", "swap" or a GUID. `fs` is "fat32" or null: the
  system makes the other file systems later. Each part starts at a multiple of 1 MiB, with sectors of 512 and of 4096 bytes.
- `from_table`: a saved table (above). The new table has the same number of partitions, the same types, names and attributes, and new GUIDs. The sizes stay when they fit.
  If they do not fit, the EFI, MSR, recovery and BIOS boot partitions keep their sizes and the others become smaller in proportion. If that is not possible, all become smaller.
- `cluster`: 0 lets the program choose. Other values are powers of two from 512 to 65536. `full` writes zeros over all of the partition and reads them.

### Repairs

These operations put a damaged part of a table or of a file system right. The code is in `repair.rs` and `repair_fs.rs`. Each has one target, and `loses_data` is false. `undo` is
the full path of a new file on a local disk that is not the target. The program saves the old bytes there before its first write.

| `op` | Work | Members |
|---|---|---|
| `table_add` | A found partition becomes an entry of the table. A disk without a table gets a new one | `start`, `length`, `type` (optional: a GUID, or a number such as "0x07"), `undo` |
| `gpt_repair` | One copy of a GPT from the other one, and the protective MBR | `keep`: null, "main" or "backup"; `undo` |
| `boot_repair` | The boot sector of NTFS, FAT32 or exFAT from its copy, or a new one of NTFS or FAT32 from the MFT or the FATs | `number`, `start`, `from`: "backup" or "values"; `undo` |
| `mbr_code` | New start code in sector 0 of an MBR disk with sectors of 512 bytes. The disk ID and the table stay | `undo` |
| `mft_mirror` | The damaged ones of the first four records of the MFT from `$MFTMirr` | `number`, `start`, `undo` |
| `fat_repair` | One FAT from the other one, when exactly one is right | `number`, `start`, `undo` |
| `ext4_super` | The superblock and the group descriptors of ext2, ext3 or ext4 from a copy | `number`, `start`, `undo` |
| `to_basic` | A dynamic disk of Windows becomes a basic one (`dynamic.rs`). Only the table changes | `style`: null (the kind of table that the disk has) or "gpt"; `undo` |
| `undo` | The old bytes of one of these repairs | `file`: the file that `undo` named |

```
{"v":1,"do":"plan","op":"table_add","targets":[{...}],"start":1048576,"length":104857600,"undo":"D:\\undo.json"}
{"v":1,"do":"plan","op":"boot_repair","targets":[{...}],"number":1,"start":1048576,"from":"backup","undo":"D:\\undo.json"}
{"v":1,"do":"plan","op":"undo","targets":[{...}],"file":"D:\\undo.json"}
```

The undo file is a saved table (`v`, `sector`, `size`, `areas`) with `kind` "undo", and each area also has `new`: the bytes of the repair. A sector that the disk could not read is not in it.
`marks` (a list of `offset` and `data`) has the disk ID and the serial number or the UUID of the volume, when the repair does not write to them. `undo` compares them first, because two disks of one kind can
have the same size and the same bytes at the places of the repair.

A repair of a file system stops with `other_fs` when the partition also has the start of a file system of another kind, LUKS, LVM or BitLocker. An old NTFS copy in the last sector stays there after a format with
another file system. For the same reason, `gpt_repair` and `table_add` refuse a disk that is one volume without a table (`style`, `table`). `table_add` without `type` makes an MBR when the sectors of a new GPT have
bytes that are not from a GPT.

## Erase and purge

The code is in `erase.rs`, `purge.rs` and `keys.rs`. Both operations have no source, and `loses_data` is true. An unknown member gives `protocol`.

```
{"v":1,"do":"plan","op":"erase","targets":[{...},{...}],"what":"disk","method":"random","passes":1,"verify":"sample"}
{"v":1,"do":"plan","op":"erase","targets":[{...}],"what":"partition","number":2,"start":1048576,"method":"zeros"}
{"v":1,"do":"plan","op":"purge","targets":[{...}],"method":"auto"}
{"v":1,"do":"plan","op":"purge","targets":[{...}],"method":"bitlocker_key","number":2,"start":1048576}
```

| Member of `erase` | Values |
|---|---|
| `what` | "disk" (1 to 8 targets), "partition" (one target) or "gaps" (all unallocated space of one target). Necessary |
| `method` | "zeros", "random" or "test". Necessary. "test" writes the address of each sector into it, reads it, and then writes zeros |
| `passes` | 1 to 7, default 1. "test" takes only 1 |
| `verify` | "none", "sample" or "full" (default). It is for the last pass |
| `number`, `start` | The partition and its first byte. Necessary for "partition", and an error for the others |

| Member of `purge` | Values |
|---|---|
| `method` | "auto", "nvme_format_user", "nvme_format_crypto", "nvme_sanitize_block", "nvme_sanitize_crypto", "nvme_sanitize_overwrite", "ata_secure", "ata_enhanced", "bitlocker_key" or "luks_key". Necessary |
| `passes` | 1. The two keys take 1 to 7 |
| `number`, `start` | Necessary for the two keys, and an error for the others. Both are 0 for a volume on a disk without a table |

A command of the disk takes 1 to 8 targets, and a key takes one. "auto" takes the first command that the disk has and that nothing blocks now: NVMe sanitize crypto,
sanitize block, format crypto, format user; ATA enhanced, then normal. The hash of the plan contains the command that it chose. When no command works, the check
`method` fails and its detail has the reasons. On Windows each command of a disk fails with the check `method`, because Windows does not send them outside of
Windows PE. The two keys work on Windows and on Linux.

The event `plan` of both has these members too: `what` (`purge`: "disk" or "key"), `method`, `passes`, `verify` and `targets`. `purge` also has `asked`: the method of the request.
`method` is null when no command works. The kinds of `steps` are "wipe", "test", "erase", "check", "command" and "key".

- `targets` of `erase`: {`target`, `method`, `bytes`, `check_bytes`, `ranges` (a count), `level`: "clear"}.
- `targets` of `purge` with a command: {`target`, `method`, `level`, `seconds` (the time that the disk tells, or null)}. With a key: {`target`, `method`, `bytes`, `level`: "key", `volume` (a text)}.

Checks that can fail: `system_disk`, `twice`, `unique`, `read_only`, `mounted`, `pool`, `table`, `number`, `size`, `method`, `namespaces` (the command would erase more than one
namespace). Warnings:

| ID | Meaning |
|---|---|
| `ssd` | An overwrite does not reach all of the flash memory |
| `verify` | The request has no check |
| `boot_area` | "gaps" leaves data before the first MiB of an MBR disk, because it can be a boot loader |
| `extended` | "gaps" leaves the space inside an extended partition |
| `stop` | The command cannot stop after its start |
| `power` | What a loss of power does. During an ATA erase it leaves the password `ConquerorErase` on the disk |
| `key` | Only the key goes. The encrypted data stays, and a saved copy of the header can open it |
| `plain` | The volume can have data that was never encrypted |

`progress`: `phase`, `target`, `pass`, `passes`, `done`, `total`, `rate`, `bad` (the count of bad ranges). Phases: "wipe" (the table), "test_write", "test_read", "erase", "check",
"before" (samples before a purge), "command" and "key". In "command", `seconds` is the time since the start. `total` is then 1000 (a part of the told time), 65536 (the value of the sanitize
log) or 0 (not known).

`done`: `op`, `result`, `program`, `start`, `end` (UTC), `seconds`, `written`, `checked`, `bad` (always empty) and `targets`. `result` is "stopped" when one target stopped, else "not_complete" when
one is not complete, else "complete". The exit code is 0 for all three. A stop before the first write gives the event `stopped`. When all targets failed before
a write, the event is `error`. Each target:

| Member | Meaning |
|---|---|
| `path`, `serial`, `serials`, `model`, `size`, `sector` | The identity |
| `method`, `passes`, `verify` | The work. `method` is the chosen command, not "auto" |
| `result` | "complete", "stopped" or "not_complete" |
| `level` | "clear" (overwrite, `ata_secure`, and `ata_enhanced` on an SSD or an unknown type), "purge" (a command that completed and passed its check), "key" (only the key). Null when the result is not "complete" |
| `note` | "ssd", "maybe_ssd" (the system does not tell the type) or null |
| `bytes`, `erased` | The size of the work, and the bytes that have the new data |
| `bytes_written`, `bytes_read`, `samples` | All writes, all reads of the check, and the count of samples |
| `written`, `checked` | true only with the result "complete". `checked` also needs a check |
| `phase`, `pass`, `phase_done`, `phase_total` | How far the target came |
| `bad`, `bad_count`, `bad_bytes` | At most 200 ranges {`kind`: "write", "read" or "data", `offset`, `length`}, and the totals of all |
| `start`, `end` | UTC |
| `reread` | false when the system did not read the table again |
| `speed` | "test" only: {`write`: {`average`, `slowest`}, `read`: {the same}} in bytes for each second |
| `failed` | {`code`, `message`}, only after an error. Codes: `verify`, `bad_disk`, `io`, `changed`, `method`, `password`, `engine` |
| `command`, `completed`, `samples_data` | A command of a purge: its name, if it completed, and the count of samples that had data before |
| `continues` | Only after a stop, true: the disk continues its sanitize after the stop |
| `password` | The password (a text), only when the disk still has it after the erase. A person must remove it with a tool such as `hdparm` |

The order and the rules:

1. All checks with the open handles, then the lock of the volumes, as for the other operations.
2. The table and its backup and both ends of the range become zeros first and are read back. A stop never leaves a table that points to empty partitions. An erase of a partition keeps its entry.
3. The passes. "random" is a ChaCha20 stream, and the check makes it again from its seed. The first and the last 64 KiB of the range get zeros, so no random data looks like a table.
4. The check of the last pass past the cache. "sample" reads the first and the last 64 MiB and two places in each of 1000 equal parts (NIST SP 800-88).
5. A bad place goes into the list and the work continues. The target stops after 100 bad ranges in a row or when the device is gone. Other targets continue.
6. "partition" and "gaps" compare the table every two seconds. Another table ends the work with `changed`.
7. A purge reads samples before and after the command. When a sample still has the old data, the result is "not_complete" with `verify`. A disk without data in its samples gets random marks first.
8. The ATA erase removes its password at the end, also after a failure. A disk that already has a password is refused.

An overwrite does not reach remapped sectors, the spare area of an SSD, or an HPA. No command was tested on a real disk: the tests use simulated disks.

## Start media

These operations make a stick that starts a PC or a Raspberry Pi. The code is in `media.rs` (requests, plan, run), `fatfill.rs` (FAT32 with files), `mkext4.rs` and `pi.rs`, and
the reads are in `disk/src/media/`. `media_info` of `disks-read-protocol.md` tells which operation fits a file. The request has no `source`, no `parts` and no `options`. An
unknown member is an error. Each operation takes 1 to 8 targets at the same time, and `loses_data` is always true.

`{"v":1,"do":"plan"|"apply","op":"media_raw","file":"<full path>","sha256":"<64 hex digits>","targets":[{"path":...,"expect":{...}}],"plan":"<hash>"}`

| `op` | Work | Members, also `targets`, `file` and `sha256` |
|---|---|---|
| `media_raw` | A hybrid ISO or a raw image as it is, also packed: `.xz`, `.gz`, `.zst`, or `.zip` with one image | |
| `media_windows` | A FAT32 stick with the files of a Windows ISO | `label`, `scheme`, `unattend` |
| `media_files` | The same for a Linux ISO that starts by its files | `label`, `scheme` |
| `media_linux` | `media_raw`, and one more ext4 partition for the changes of a live system | `persist`, `kind`, `label` |
| `media_pi` | `media_raw`, and the settings of the first start | `host`, `user`, `password`, `ssid`, `psk`, `country`, `ssh` |

- `sha256` (optional): the program reads the whole file and compares it before the first write. For a packed file, it is the hash of the packed file. A difference
  is an `error` with `check` "sha256", and the disk is not changed. The plan does not compare.
- `label` of a FAT32 volume (optional): at most 11 characters. The default is "WINDOWS" or "LINUX".
- `scheme` (optional): "gpt" or "mbr". The default is "gpt" for `media_windows` and "mbr" for `media_files`.
- `unattend` (optional): the XML text of an answer file. It becomes `autounattend.xml` on the stick and replaces the one of the disc.
- `persist`: bytes. 0 is all of the space behind the image. The least is 64 MiB. `kind`: "casper" (Ubuntu and systems like it) or "debian".
  `label` (optional): "casper-rw", "writable" or "persistence". Without it, the program chooses by the version of the system.
- `media_pi`: all members are optional. `user` and `password` go together. `ssid` needs `country` (two letters). `psk` has 8 to 63 characters, or 64 hex digits. Without `psk`, the network is
  open. `ssh` is true or false. A value that is not possible is an `error` with the code `protocol` and a message for the user, without the value.
- `password`, `psk` and `unattend` are secrets. They come as plain text on the input of the program. They are not in an event, in the plan or in the text for the hash of the
  plan: "set" is there in their place. A caller that changes only a secret after the plan gets no `changed`. The stick gets `password` only as a SHA-512-crypt hash. It gets `psk` and
  `unattend` as plain text, because the system there needs them.

The event `plan` has the members of the other operations and these: `method` ("raw" or "files"), `size` (bytes of the content), `start` ({`uefi`, `bios`, `secure`, `reasons`} of the
stick), `persist` ({`label`, `word`, `added`} or null) and `first_start` ("cloud-init", "custom.toml", "files" or null). `method` is there also when the file is refused, and `size` and `start` are then null.
The kinds of `steps`: "wipe", "partition", "image", "files", "check", "persist", "first_start" and "table". `persist.added` is false when the user must add the word at the start.
A plan of a `.gz` or `.zst` file can be slow: the program unpacks all of it one time to find the size. A `.xz` or `.zip` file tells it.

`progress` has `phase` "read" (the size of a packed file, `total` is 0), "hash" (`sha256`), and "copy" and "check" with `target`.

The event `done`: `seconds`, `written`, `checked`, `sha256` (the value that was compared, or null), `bad` (always empty) and `targets`: [{`path`, `written`, `checked`, `parts`, `reread`, `start`}]. `start` is the answer
of `media_check` for the finished stick. A target that failed has `failed`: {`code`, `message`} in place of `parts`, `reread` and `start`, and `checked` of the event is then false.

| Check | Meaning |
|---|---|
| `start`, `secure`, `bios` | What the stick starts. Never a fail: `warn` for nothing that starts, for a start file without a signature of Microsoft, and for a Windows stick, which starts only with UEFI |
| `not_hybrid` | Fail: `media_raw` with a disc that starts only as a disc |
| `not_disc`, `not_windows`, `not_pi` | Fail: the file is of another kind |
| `packed` | Fail: the program reads the files of a disc only when the file is not packed |
| `empty` | Fail: the image has no bytes |
| `no_uefi` | Fail: the disc has no start file for UEFI |
| `split` | Ok: `install.wim` goes to the stick in parts |
| `wim_solid` | Fail: `install.wim` or `install.esd` is above 4 GiB and the program cannot divide it |
| `large_file`, `names` | Fail: FAT32 cannot have a file of 4 GiB or more, or one of the names |
| `links` | Warning: links of the disc do not go to the stick |
| `label` | Fail: the start files look for a disc with another name than `label` |
| `persist`, `persist_word` | Fail: the kind is another one, or the table has no free entry. Warning: the user must add the word |
| `first_start` | Warning: a setting that this image cannot use |
| `sector` | Fail: a raw image on a disk with sectors of 4096 bytes |
| `size`, `twice`, `unique`, `read_only`, `system_disk`, `mounted`, `image_here` | As for the other operations |

### `media_multi`: a stick with several systems

`{"v":1,"do":"plan","op":"media_multi","items":[{"file":"<full path>","sha256":null,"persist":0}],"targets":[...]}`. `items` has 1 to 8 ISO files, and `targets` 1 to 8 disks.
There is no `label` and no `scheme`. The code is in `multi.rs`, and `media/grub.rs` reads the start programs. The events and the other checks are those of `media_windows`.

- The stick has a GPT table. Each ISO file gets its own FAT32 partition with its files. A system with `persist` (bytes, at least 64 MiB) also gets an ext4 partition. The boot sectors of the volumes and the
  table go last, so a stick that is not complete starts nothing.
- **The menu.** Conqueror has no start program of its own. It takes the signed shim (`EFI/BOOT/BOOTX64.EFI`) and the signed GRUB (`grubx64.efi`) of one of the ISO files, with their bytes unchanged, for each
  processor. The pair with the highest generation in `.sbat` wins, because a PC can refuse an old one. The two files and `grub.cfg` go to a first small partition "START MENU".
- The program reads the prefix, the internal configuration and the modules from the section `mods` of GRUB. It uses only a GRUB with the modules that the menu needs, and with a prefix that is a plain path.
  `grub.cfg` is in the folder of the prefix, in `/boot/grub` and in `/EFI/BOOT`.
- Each entry of the menu finds its partition by the serial number of the FAT32 volume, and starts the usual start file there with `chainloader`. The serial numbers come from the request, so the plan and the
  apply have the same bytes.
- Without such a pair, or when it does not fit the processor of one of the systems, the stick has no menu (check `menu`, a warning). The start menu of the PC then shows the partitions.
- **Names.** A partition keeps the name of the disc when FAT32 can have it and no other partition has it. Else the program replaces the name with the serial number, only in the forms that dracut, anaconda
  and GRUB know with both (`root=live:CDLABEL=`, `root=live:LABEL=`, `inst.stage2=hd:LABEL=`, `inst.ks=hd:LABEL=`, `search --label`). When the name is also in another form, the plan is refused (check `label`).
- **Changes.** `persist` works for systems with casper (the word `persistent`, the names `writable` or `casper-rw`) and live-boot (`persistence`, with `persistence.conf`). The word goes behind the path of the
  kernel in each start entry of the live system, and the lists of hashes on the disc get the new values. casper knows only one name, so only one system of the Ubuntu family can have it (check
  `persist_twice`). A second system with live-boot gets its own name with `persistence-label=`. Fedora, Arch and all others are refused (check `persist`).
- Two live systems of the same family: each one gets `live-media=/dev/disk/by-uuid/<serial>`, so it takes the files of its own partition. When this is not possible, the plan is refused (check `same_kind`).
- More checks, all fail: `two_windows` (the setup of one Windows can take the files of the other), `not_disc`, `packed`, `no_uefi`.

### `win_usb` (Windows only)

`{"v":1,"do":"plan","op":"win_usb","file":"C:\\i\\win11.iso","index":6,"targets":[disk]}` puts a Windows on one USB disk, so it starts there without a setup. `file` is an ISO file, a `.wim` or an `.esd` file. `index`
is the edition (`editions` of `media_info`). On Linux the answer is `unsupported`. The code is in `win_usb.rs` and `win_usb_sys.rs`.

1. The ISO file opens as a drive for reading, before the first write.
2. The operation `layout` makes a GPT table with an EFI partition (100 MiB, or 300 MiB with sectors of 4096 bytes, FAT32) and a data partition.
3. Windows formats the data partition with NTFS (`FormatEx` of `fmifs.dll`).
4. `dism.exe /English /Apply-Image /ImageFile: /Index: /ApplyDir: /Verify` writes the files.
5. `dism.exe /Apply-Unattend:` sets `SanPolicy` 4: this Windows keeps the disks in a PC offline. `Windows\System32\Sysprep\unattend.xml` removes the recovery environment at the first start.
6. `bcdboot.exe <W>:\Windows /s <S>: /f UEFI /nofirmwaresync` makes the start files. The start entries of this PC stay as they are.

- `dism.exe` and `bcdboot.exe` start from `System32` with a list of arguments, without a shell. Only the path of the file, the number of the edition and the drive letters come into it.
- After step 2, the program keeps the disk open. Before the format, before `dism` and before `bcdboot` it compares the disk with the request, with the table that it made, and with the ID of this table (`identity`).
- `dism` works for many minutes, and a drive letter can go to another drive in that time. Before each program, the job compares the volume of each letter with the volume of the partition (`identity`).
- A stop ends `dism` at the files. At the settings and at the start files, the job waits for the end of the program (at most 5 minutes), because the program has the registry of the new Windows or its start
  entries open in this Windows. `dism` goes on during a `pause`, so the program shows no Pause button.
- Before `done`, the job puts the last files of both volumes on the disk (`FlushFileBuffers`).
- Checks: `internal` (fail: only a disk on USB, a card or removable media. A disk with another or an unknown connection is refused), `image_here`, `not_windows`, `edition` (also when the file does not tell the size of the edition), `arch` (the processor of this PC), `size`,
  `small` (a warning below 32 GB), and the checks of `layout`.
- `progress` has the `phase` "copy" and `total` 1000: `dism` tells only its part. `{"event":"step","kind":"format"|"settings"|"start_files"}` tells the short steps.
- A failure or a stop after step 2 leaves a disk that does not start. A new run makes it again from the start.

## How the PC starts

Two operations write no sector. They have no source. The code is in `disk/src/write/pc_start.rs`, `start_entries.rs` and `win_start.rs`.
The plan has the same event `plan` (`loses_data` is false, `parts` is empty), and `apply` needs its `plan` hash. A change of a value that the
plan read gives `changed`.

### `start_entries`

`{"v":1,"do":"plan","op":"start_entries","change":{...},"undo":"C:\\Users\\a\\old.json"}` has no `targets`. `change` has one member:

| `change` | Meaning |
|---|---|
| {"order": [numbers]} | The new `BootOrder` |
| {"next": number or null} | `BootNext`: the entry of the next start only. null removes it |
| {"active": [number, true or false]} | The attribute "active" of an entry |
| {"rename": [number, "text"]} | 1 to 100 characters. The path and the optional data stay byte for byte |
| {"remove": number} | The entry leaves the order, then it goes |
| {"add": {"name", "partition", "file"}} | A new entry for a GPT partition (its GUID) and a file such as `\\EFI\\name\\start.efi`. It goes to the end of the order |

- `undo` is a full path of a file that is not there. It is necessary with `change`. The apply saves all start variables in it before the first
  write. `{"op":"start_entries","restore":"<file>"}` (also with an `undo`) puts them back, and removes the entry that the change made, when
  nothing changed it since then.
- The plan also has `entries` (the rows of `start_entries` of the reader, as they are after the change) and `order`. A step is
  {`n`, `kind`: "variable", `name`, `remove`}.
- `done`: `written` (count of variables), `undo` (the file, or null), `entries`, `order`. `entries` has at most 40,000 bytes of rows.
- Checks: `exists`, `damaged`, `order`, `current` (the entry of `BootCurrent` is not removed, made inactive or left out of the order), `active`
  (one active entry stays in the order. Both are also for the end of a `restore` and for a new order), `partition`, `twin`, `full`, `protected`, and the warnings `esp`, `file`, `same`. A damaged `BootOrder`
  stops all changes of the order.
- The sequence of the writes keeps the PC able to start after a loss of power: a new entry before the order that names it, and the order without an
  entry before the entry goes. Each write is read back (`verify`).
- A PC that started in BIOS mode gives `unsupported`.

### `win_start` (Windows only)

On Linux the answer is `unsupported`.

`{"v":1,"do":"plan","op":"win_start","windows":"D:\\Windows","firmware":"UEFI","targets":[disk],"number":1,"start":1048576,"undo":"C:\\Users\\a\\old"}`

- `firmware`: "UEFI", "BIOS" or "ALL". `number` and `start` name the start partition. `undo` is a folder that is not there.
- Checks: `windows` (`System32\winload.efi`, and `winload.exe` for BIOS and ALL), `arch` (UEFI and ALL: the processor of this PC), `twin`,
  `disk` (read-only), `volume`, `format` (UEFI: FAT32. BIOS: NTFS or FAT32), `active` (BIOS and ALL: the active partition of an MBR disk),
  `space` (40 MiB for the first start files, else 8 MiB), `copy` (the folder is there), and the warnings `system` and `esp`. The disk of the
  running Windows is permitted, because the operation writes only files.
- The apply copies the old files (`EFI\Microsoft\Boot` and `EFI\Boot`, because bcdboot also writes `bootx64.efi`, and for BIOS also `Boot` and `bootmgr`) into `undo`. When Windows has the BCD store
  open, `bcdedit /export` saves it as `BCD` in `undo`. Then it gives the partition a drive letter when it has none, runs
  `%SystemRoot%\System32\bcdboot.exe <windows> /s <letter> /f <firmware>`, and removes the letter, also after a failure.
- `done`: `firmware`, `copy` (the folder), `output` (the text of bcdboot). A failure of bcdboot is `engine`, with its code and text. The writer
  does not put the old files back by itself.
- A kill of the writer between the letter and its removal leaves the letter until the user removes it.

## Events

- `plan`: `op`, `plan`, `can_apply`, `loses_data`, `steps` (`n`, `kind`: "wipe", "copy", "check", "table" or "compare", `partition`, `to`,
  `length`), `parts` (`from`, `number`, `start`, `length`, `min`), `min`, `checks` (`id`, `status`, `detail`, `fix`). The line stays below 200 KB:
  a source with more than 256 partitions is refused (check `table`).
- `done` of an apply: `seconds`, `written` (bytes), `checked`, `bad` ([{`partition`, `offset`, `length`}], offsets on the source disk), `targets`:
  [{`path`, `written`, `checked`, `parts`}]. `parts`: `from`, `number`, `start`, `length`, `fs` (or null) and `fs_size`: the size that the file
  system has now. The caller lets it grow to `length`. A target that failed has no `parts`; it has `failed`: {`code`, `message`}.
- The operations without a source use the same event `plan`. The kinds of `steps` are "wipe", "format", "serial", "table" and "check". The steps are those of the first target. Each member of
  `parts` has `target` (the index), and `from` is 0. `min` is the smallest size of the disk (`layout`) or of the partition (`format_fat32`).
- The event `done` of these operations has the same form as that of a clone. Each target also has `reread`. It is false when the system did not read the table again because
  another volume of the disk is in use. The new values are on the disk, and a `warning` tells it.
- `done` of a `compare`: `same`, `different` (bytes), `ranges` ([{`offset`, `length`}] on the target, at most 1000).
- `progress`: `phase` ("copy", "check"), `done`, `total`, `rate`, and `target` (the index) in a check.
- `error`: `code`, `message`, and `check` when a check refused. Codes of this program also: `changed` (the plan is not the same), `read` (a bad
  block of the source), `verify` (the target gives other data than the source).

The IDs of the checks: `same_disk`, `image_here` (the image is on the target), `system_disk`, `twice`, `unique`, `read_only`, `sector`, `table`, `volume`, `mounted`, `size`, `fs_size`, `fit`,
`alignment`, `overlap`, `logical` (all can fail), and `same_ids`, `boot`, `new_fs` (warnings). These IDs of a clone and a restore are about another sector size or another style:

| ID | Meaning |
|---|---|
| `sector` | Fail: a partition has a content that does not work with the sector size of the target (one check for each partition; the user can leave it out with `parts`). Or the targets have different sector sizes, or `compare` and `table_write` got another sector size |
| `new_fs` | Warning: the target gets a new FAT32 with the files of this FAT volume |
| `logical` | Fail: a disk with logical partitions and a target with another sector size. `style` "gpt" makes the copy possible |
| `style` | Fail: the source has no table or is a GPT disk already, or a partition has an MBR type without a known GUID |
| `efi` | Fail: the EFI partition is too small, has no space, or the source has one |
| `boot` | Warning: a GPT copy starts only with UEFI, and Windows needs new start files (`start_files` in "How the PC starts"). An MBR copy with other sectors has no start code |

The operations without a source also use these IDs. All can fail, and `table`, `volume` and `mounted` can also be warnings:

| ID | Meaning |
|---|---|
| `number` | The disk has no partition with this number, or it is the extended partition |
| `style` | The value is not possible with this style of table (for example a name on MBR) |
| `type` | The program does not give a partition this type, or the type has no hidden form |
| `guid_used` | The disk or another partition has this GUID |
| `active` | A logical partition cannot be active. An active partition does not become a logical one |
| `extended` | `logical`: a primary partition is between this one and the extended partition, or a logical one is between two others. A disk has only one extended partition |
| `place` | `logical`: a logical partition needs a free sector before it, and there is none. The space behind the MBR counts only when it has no boot loader |
| `full` | `logical`: the table has no free entry for one more primary partition |
| `serial_form` | The number of digits is not the one of this file system |
| `uuid_sums` | The checksums or the encryption of this ext file system use its UUID. `tune2fs -U` can change it |
| `volume` | Fail: the file system is damaged, or its journal has open changes. Warning: a copy of the boot sector is missing |
| `fs` | The partition has no serial number that this program can change |
| `cluster` | This cluster size gives no valid FAT32 in this partition |
| `count` | Too many partitions: more than 4 on MBR, 128 on GPT, or 1024 on all targets together |

The repairs also use these IDs. All in the first part fail:

| ID | Meaning |
|---|---|
| `good` | There is nothing to repair. The plan has no writes |
| `no_copy` | The copy is damaged or missing too |
| `proof` | The new bytes do not lead to a file system that the program can read |
| `keep` | Both copies of the GPT are complete and different, or the one of `keep` is damaged |
| `unsure` | Both FATs are different, and both can be right |
| `values` | `boot_repair` from "values": the program does not find the MFT or the FATs and folders at a usual place |
| `other_fs` | Another file system also starts in this partition, or the copies are from different file systems |
| `boot` | The boot sector is damaged, and this repair needs it. Or the volume is of another type |
| `fs` | `table_add`: no file system starts there, or it does not fit |
| `place`, `full` | `table_add`: the range is not possible, or the table has no free entry |
| `one_fat`, `meta_bg`, `size` | The repair does not work for this form of the file system. One repair changes at most 16 MiB |
| `undo` | The file for the old bytes is there already, on the target, or in no folder |
| `file`, `other_disk`, `changed` | `undo`: the file is damaged, from another disk or volume, or the sectors changed after the repair |
| `new_table`, `new_boot`, `old_code`, `active`, `records`, `groups`, `check_next` | Warnings. `check_next`: repair the file system next |

The kinds of `steps` of the repairs: "table", "gpt_from_main", "gpt_from_backup", "boot", "start_code", "mft", "fat_1", "fat_2", "superblock", "undo" and "check".

## Rules

1. The order of a run with a full disk as the target: (a) all checks with the open handles; (b) the lock and the dismount of each volume of the target;
   (c) the first and the last MiB of the target and the head of each target partition become zeros, and the system forgets the old layout;
   (d) the content of the partitions without their held ranges; (e) flush; (f) the check: a read of the target past the cache, block by block,
   against the hashes from the read of the source; (g) the held ranges (the first 128 KiB of each partition, with the new IDs, and the backup boot
   sector of NTFS), then the table: both lists and both headers of a GPT, a flush, and sector 0 last; (h) a read of the held ranges and of the
   table, and the system reads the layout again. A stop before (g) leaves a disk without a table and partitions without a file system, never a
   disk that looks complete. From (g) on, a stop has no effect. `clone_part` and `restore_part`
   write the backup GPT before the main GPT. A run that stopped between the two leaves two copies that differ only in that entry, or one damaged
   copy. The next run accepts this and writes both copies again. All other differences refuse the run (check `table`). A partition that gets the
   same partition GUID as one of the target gets a new one, made from the two IDs, so each run gives the same value.
   After the open for writing, the writer reads the serial number, the model and the table again. `table_write` of an MBR writes zeros to sector 1 and to the
   last sector only when a GPT header is there. The lists of a GPT are always at sector 2 and at the end of the disk: a table that has no room there, and a new
   partition on a target with its list at another place, are refused (check `table`).
2. `clone_part` and `restore_part` write only inside the range of the target partition, and one table entry when the partition is new. The writer has
   a fence: a list of the ranges that the plan permits. A write outside of it is a fault of the program: it does not go to the disk, and the job ends with `engine`.
3. The program refuses: a target that is the source, the disk of the running system or a disk with its page file; two targets with the same path; a target with an
   identity that is not unique; a disk with a table that it does not understand as the source of `used`; a target sector size that is not the one of the source, except for a clone and a restore (rules 35 to 37).
4. A source is open for reading only. A source partition with a mounted file system needs `volumes` or a lock. Without both, the plan has a check with `fail`.
   The writer takes the lock itself, with a handle without write access (the plan too, and it ends it at once). Linux has no such lock.
5. `used` copies the blocks that the file system uses, and all blocks of a partition with an unknown file system. The other blocks of the target stay as they are, or
   become zeros with `clean`. All blocks also go over when the file system was not closed well, because its map can miss blocks: the dirty flag of NTFS, exFAT or
   ext, a journal that waits, and entries in the NTFS log when the source has no snapshot and no lock.
   A partition that is there keeps its place, its ID and its name, and its type when the type fits the new file system. A type that does not fit changes to the one of
   the source or to the usual one (`disk/src/write/kinds.rs`): the entry of the GPT or the MBR, or the EBR of a logical partition, in the last writes of the job.
6. `delta`: read the block of the target too, and write only when it is different. This is how a stopped clone continues: the source can have changed
   meanwhile, and the result is correct also then. No journal is necessary.
7. A partition that becomes larger: the file system grows after the clone, with the functions of the system (the caller does this). A partition that becomes smaller: `min`
   is the limit. For NTFS, the writer moves the clusters behind the new end during the copy, only in the target (`ntfs_fit.rs`). For FAT, the last used
   cluster and the smallest number of clusters of its type are the limit: the writer changes the number of sectors. exFAT, ext2, ext3 and ext4 and
   other file systems cannot become smaller than the file system is. A caller that wants a smaller ext file system uses `resize2fs` before the clone.
8. `new_ids`: a new disk GUID (or MBR signature), new partition GUIDs, and new serial numbers of NTFS, FAT and exFAT volumes. Each target gets its own. A copy of
   a full disk gets the new values in its start files too: the BCD store, the drive letters in the hive `SYSTEM`, `fstab`, `crypttab` and the files of GRUB, systemd-boot and
   rEFInd (`disk/src/write/start.rs`). Each new value has the length of the old one. `done` gives `start_files` for each target: `changed` (a number of files) and `left` (the files
   that need new values and did not get them). Without `new_ids`, the check `same_ids` warns that both disks cannot be connected at the
   same time. With it, the check `boot` warns that a system disk may not start.
9. A bad block of the source: `read` ends the job, or with `skip_bad` the block of the target becomes zeros and it is in the list `bad`. The result is then
   not "checked" for this range.
10. More than one target: one read of the source, one writer for each target. A target that fails leaves the others in work.
11. The result says "written" and "checked" as two things.

Rules of the operations without a source:

12. Each target has its own run. It is a list of stages: the writes, a flush, and a read of the same ranges past the cache. The next stage starts only when the read is correct.
    The ranges of all stages are in the plan and in the fence. A target that fails leaves the others in work. When all fail, the job ends with the error of the first.
13. `edit` writes the copy of the GPT first and then the main table. After a power loss, one of the two is complete, with the old or the new values. The next run of the same
    `edit` accepts two copies that differ only in the values of this `edit`, and completes them. All other damage refuses the run (check `table`). Fields and entries that the program does not know stay.
    On an MBR it writes the sectors of the logical partitions first and sector 0 last. Only single bytes change.
14. `serial` writes the copies first and the main boot sector or superblock last. It changes all copies of the superblock. It refuses an ext file system
    with `metadata_csum` and without `metadata_csum_seed`, with `uninit_bg`, or with `stable_inodes` (check `uuid_sums`).
15. `clear` and `layout` write zeros over the first and the last MiB of the disk, all areas of the old table, the first MiB of each old and new partition, and the second boot sector of an NTFS volume.
    Then they write the FAT32 volumes, and the table last. Other bytes of old files stay on the disk: this is not a safe erase.
16. `format_fat32` makes the old volume invalid first and writes the boot sector last. It corrects the type of the partition: a GPT partition gets the type "basic data" when its type is not
    valid for FAT32, and an MBR partition gets 0x0C. The largest volume is 2 TiB with sectors of 512 bytes.
17. `edit`, `serial` and `format_fat32` lock only the volumes that they change. The other volumes of the disk stay in use. `logical` locks its partition and all logical partitions.
    `logical` never writes to a sector of the old chain (EBR). Each sector of the chain that changes gets a new place: a free sector in the same gap before its partition. Then one write of
    sector 0 names the new chain. So the old or the new table is complete at each moment, and the saved table (`table_write`) is the undo. The program reads the new table in memory
    before the first write, and all partitions must be there with their places and types. The check `boot` always warns, because the number of the partition changes.
    A free sector with zeros comes before one with old data. A chain with a sector that can't be read, an entry without a length and a hidden extended partition (0x15, 0x1F, 0x91, 0x9B) refuse the change.
    An extended partition starts at the first sector of its chain after the change. Free space in it before the first logical partition, or behind the last one that leaves it, can become free space outside of it.
18. The disk of the running system refuses all these operations. The exception is an `edit` of a partition that the system does not use (`Facts::system_parts`).
    It refuses the EFI partition and a change of the active flag, and all of them when the facts do not tell what the system uses.

Rules of the start media:

19. The order on each target: the identity with the open handle, the lock, zeros over the first and the last MiB, the content, a flush, a read of all content against the SHA-256 of each
    MiB of the source, then the FATs and folders, and last the start of the disk with sector 0 as the last sector. A stop or a failure before that leaves a disk without a table.
20. The file is open without a permission for others to write. The plan has its size and its time. A file that changed gives `changed`.
21. An image that is smaller than the disk: a valid GPT gets its copy at the end of the disk, and its usable range grows. A damaged GPT stays as it is.
22. The parts of a split Windows image have at most 4,000 MiB. The program reads them back from one target, unpacks each resource and compares its SHA-1 with the lookup table. A resource
    with LZMS compression is compared only by the SHA-256 of its bytes. The other targets are compared by the SHA-256 of each MiB, so all have the same bytes.
23. A Windows stick starts only with UEFI. The start code for BIOS needs a test on a PC, so it is not there, and the plan says so.
24. `media_linux` changes " quiet splash" in the start entries to the word for the changes, with the same length, and corrects `md5sum.txt` and `sha256sum.txt`. It changes nothing when
    the disc has signatures (`.sig`) of its GRUB files.
25. `media_pi` writes to the start partition after the check of the image and before the table. The files depend on the image: `user-data` and `network-config`, or `custom.toml`, or `userconf.txt`,
    `ssh` and `wpa_supplicant.conf`.

Rules of the repairs:

26. A repair writes only the sectors that differ. A repair of a good part has no writes, and the plan refuses it (check `good`).
27. A repair has a proof in another place before it writes: the MFT or its mirror, the FAT, the size of each file and its chain, the root folder, or a checksum. Without the proof it refuses.
28. The undo file is on its own disk, saved, before the first write. When the file cannot be made, nothing changes. After a power loss each sector has the old or the new bytes, and `undo` accepts both.
29. `undo` writes only when each sector has the bytes of the repair or the old ones. A later change of one sector refuses all of it.
30. `gpt_repair` writes the damaged copy first. It refuses a disk with an MBR that has partitions, and a disk with one file system from its first sector: their GPT is an old one.
31. `table_add` needs a file system that starts at `start` and is not longer than `length`. It adds no logical partition. Without `type`, the type is the usual one of the file system. A disk
    without a table gets a GPT when there is room for it, or an MBR when `type` is a number. The first 440 bytes of sector 0 stay.
32. `ext4_super` keeps each part that is good, because a copy is as old as the format. A superblock from a copy has the state "has errors", so the system checks the volume before it
    writes. A descriptor from a copy loses the marks "not in use yet", because the program cannot know them.
33. `boot_repair` from "values" gives a new serial number and no start code. It finds the MFT only at the places that the format of Windows uses.
34. All repairs refuse the disk of the running system, and lock the volume (`gpt_repair` and `undo` of a table: all volumes of the disk).

Rules of `to_basic` (`disk/src/write/dynamic.rs`, tests `disk/tests/write_dynamic.rs`):

- It reads the records of the Logical Disk Manager: `PRIVHEAD` and its copies, `TOCBLOCK`, `VMDB` and `VBLK`. The copies must agree. A damaged record gives the check `database`,
  and a change that Windows did not complete gives `unfinished`.
- Each volume of the disk must be simple and in one piece. A spanned, striped, mirrored or RAID-5 volume, and a simple volume that the user extended to a second place, are refused.
- The file system at the start of each volume must fit in the volume (`fs_size`). A volume without a known file system gives the note `no_fs`.
- The disk must be offline, because Windows uses the database while the disk is online. With a mounted volume the plan has the failed check `online`, and the apply looks again.
  On Windows, `ConquerorAdmin` refuses the disk before that when it is online. Each `undo` that brings a dynamic disk back needs an offline disk too, also the second one after a stop.
- A volume that changed between the plan and the apply gives `changed`, although the partition table is the same.
  Windows never has the disk of the running system offline, and the usual check of the system disk applies too.
- An MBR has room for 4 volumes. With `style` "gpt", the first 34 and the last 33 sectors must be free of volumes, and the note `boot` tells that a PC with BIOS does not start from it.
- The program reads the new table in memory before the first write. Each volume and each other partition must be at its old place, to the sector.
- The old records stay on an MBR disk, but nothing names them. `undo` makes the disk dynamic again, while nobody changed the table.
  A change to a GPT that stopped can leave a dynamic disk. "Take back a repair" works on it, and the other repairs do not.
- Other disks of the same group show this disk as missing (note `group`).
- Sectors of 4096 bytes are refused.

Rules of a copy to another sector size or another style (`disk/src/write/convert.rs`):

35. A target with another sector size gets the table with new LBA values. Each partition starts at a multiple of 1 MiB. The content decides for each partition:
    - ext2, ext3 and ext4 with blocks of at least one sector of the target, swap, the reserved partition of Microsoft and the BIOS start partition go over byte for byte.
    - FAT12, FAT16 and FAT32 become a new FAT32 with the same files, folders, long names, attributes, times of change, label and serial number. The start code, the short names and the
      times of creation and of access do not come to the copy. A volume with a damaged file or folder, or with a short name in an old character set, is refused.
      A FAT volume of a Linux RAID is refused too.
    - NTFS and exFAT are refused, except when the volume was made for the sector size of the target. A 4Kn disk needs an NTFS with file records of 4096 bytes, so a change is a new
      MFT, and no test here can prove one.
    - BitLocker, LUKS and unknown contents are refused.
    - The start of an old file system can stay in a partition of a Linux RAID (version 1.1 or 1.2), LUKS, LVM or ZFS. Its map does not say which bytes are in use. So such a partition is
      refused here, and a copy with the same sector size, an image and a rescue take all of its bytes. The BIOS start partition and the reserved partition of Microsoft are always copied completely.
    A copy with the table of the source has each sector of the chain, also the ones without a partition. When the chain is damaged or an entry of the MBR has no length, partitions can be
    missing: then a copy to another sector size or style refuses, and a copy with the same table warns (check `table`).
36. The start code of an MBR and the space behind it do not go to a disk with another sector size.
37. With `style`, each type becomes a GUID, and a hidden type also gets the marks "hidden" and "no drive letter". When the type and the file system do not agree, the file system decides.
    The partitions keep their numbers, so a logical one has 5 or more. The disk and each partition get new GUIDs. The MBR has no start code. The new EFI partition is at the end of the
    disk, or with `parts` in the first space that is large enough. It gets the first free number.
    The program does not change start files that name the MBR signature (`PARTUUID=<signature>-<number>` in `fstab`, the BCD store): the user makes new start files.

## The session

On Windows, Conqueror does not start the writer. `ConquerorAdmin.exe` does, in the session of `disks-read-protocol.md` (`src/plat/win/disks_writer.c`). Two operations of the session go to it.
Both need administrator rights.

| `op` | `args` | `done` |
|---|---|---|
| `write_plan` | An operation without a source has `op`, `targets` and the members of the section "Operations without a source". They go to the writer as they are, and `from_table` is the full path of the file. The others have `op`, `source`, `targets`, and as options `volumes`, `parts`, `grow`, `options`. A disk is the identity of `disks-read-protocol.md`, not a path. A saved table is the full path of its file: `{"table": "C:\\t.json"}` | `write` (the number of the plan), `can_apply`, `battery` (the percent when it is too low, else -1), `plan` (the event `plan` of the writer) |
| `write_apply` | `write`: the number of the last plan | `seconds`, `result` (the event `done` of the writer) |

1. The helper finds each disk again by its identity, and makes the paths and the `expect` of the request itself. A request with a path of a disk is not valid.
2. A plan is good for one apply. A new plan replaces the old one.
3. The helper compares the SHA-256 of the program before each start.
4. `read_stop`, `pause` and `resume` go to the writer. The helper never ends the process by force.
5. After a good apply, NTFS volumes that are smaller than their partition grow to its size. A failure there is a `warning`, because the copy itself is good.

### Linux

`ConquerorDiskWrite session` (`disk/src/write/session.rs`) has the same two operations, codes and answers on its standard input and output. It also answers `care` and `iscsi`.
`src/disks_read.c` starts it with `pkexec`, and only for `write_plan`, `write_apply`, `care` and `iscsi`. The reads have their own session and their own question.
The action of polkit is `conqueror.diskwrite` (`packaging/linux/conqueror.policy`). It permits only the argument `session`.

1. The first line is `ready`. A program without root rights answers the error `denied` and ends.
2. The session looks at the disks in `/sys/block`. It compares the serial number, the size, the partition style and the GUID. Exactly one disk must agree.
   Two disks that agree give `identity`. The path of a request opens nothing. The model is not compared, because UDisks2 and the kernel give different texts.
3. A loop device has the identity of its file (`st_dev` and `st_ino`) in the place of a serial number.
4. The plan refuses a target with a holder (LUKS, LVM, RAID), with the check `mounted`. For one partition, the other partitions of the target must not be mounted.
5. The apply takes the lock `/run/conqueror-diskwrite.lock`, finds the disks again and compares them with the plan. `diskseq` tells about another disk in the same place.
   The operations without a source follow the rules of `parse_change` in `src/plat/win/disks_writer.c`: `edit`, `serial`, `logical` and `format_fat32` need `start`, for one disk. The number and
   the start must be the ones of the table on the disk, else the code is `identity`. `clear` and `layout` take 1 to 16 disks. Here the other partitions of the disk can stay mounted.
   The session refuses all of them for the disk of the running system (`check`), also an `edit` that the engine permits.
6. Then it unmounts the file systems of the target, without force. An `edit`, a `serial`, a `logical` and a `format_fat32` unmount only the partitions that they change. A file system in use gives `locked`, and nothing is written. A plan unmounts nothing.
7. The writer opens the target with `O_EXCL` and takes `flock`, so no program mounts it and udev does not look at it during the job.
8. After the copy, Linux reads the table again (`BLKRRPART`). It tries for 5 seconds when udev has a partition open.
9. An ext file system in a larger partition grows (`e2fsck -f -p`, then `resize2fs`). Other file systems keep their size, and a `row` with a `warning` tells it.
10. The end of the input stops a job at a safe place. The session then ends.

The session removes its environment at the start. It starts only `e2fsck` and `resize2fs`, by their full path in `/usr/sbin` or `/usr/bin`.
It opens a saved table and an image only as a usual file, and not through a link (`O_NOFOLLOW`). It resolves the folders of an image first.
The disk of the running system can't be a target. Its clone has the older engine (`ConquerorAdmin disks`).

`care` (`disk/src/write/care.rs`, `docs/notes/disks-read-protocol.md`) has no plan. The session finds the disk by its identity as for an apply, and takes the same lock, except to
read the levels. The disk of the running system permits only TRIM and the levels.

- "trim": the partition must agree by start and length. The folder comes from `/proc/self/mountinfo`, never from the request. `FITRIM` runs in parts of 1% or
  1 GiB, with a look for a stop between them. Btrfs gets one call, because its addresses are not places in the file system.
- "state": only `read_only`. The file systems of the disk unmount first, without force. Then `BLKROSET` sets the disk and each partition. The kernel forgets it at a restart.
- "sleep": only a disk with a motor. SYNCHRONIZE CACHE must be good before START STOP UNIT or STANDBY IMMEDIATE.
- "power": IDENTIFY DEVICE and SET FEATURES through SG_IO, as on Windows. UDisks2 is not used, because it saves such a level for each later start.

There are no snapshots on Linux. A mounted partition of the source fails the check `mounted`, so the user unmounts it first.

## Tests without a disk

A build with the cargo feature `devtools` (CMake: only with `CONQUEROR_DEV_TOOLS`) accepts a path to a usual file as a disk, with `sector` from
the request, only when the program has no administrator rights. The model of such a disk is "file" and its serial number is the file name. The
tests of the engine use disks in memory that fail, lie or lose writes (`disk/tests/write_common/`).

## `rescue_menu`: the rescue system in the start menu of the PC (Windows, feature 232)

No `source` disk and no `targets`: the writer finds the partitions itself. The code is `disk/src/write/rescue_menu.rs`.

Request: `{"v":1,"do":"plan"|"apply","op":"rescue_menu","action":"add"|"remove","source":"<root of a rescue stick>","once":true|false,
"undo":"<file for the old start values>","plan":"<hash>"}`. `source` and `once` belong only to `add`.

- The system goes to an empty FAT32 partition with the name `CQRESCUE` on a GPT disk, which the user makes. The signed GRUB reads no
  NTFS with Secure Boot, so the files can't be on the drive of Windows. The EFI system partition and Windows do not change.
- `add` writes the sign file `ConquerorRescue.txt`, then copies `EFI\BOOT`, `live\` and `LICENSES.txt`, then writes `boot\grub\grub.cfg`.
  It reads each copy back. Then it adds a start entry at the end of the order, and with `once` sets `BootNext`.
- A failed step removes the new files. The start order does not change before all files are there.
- `remove` works only on a partition that has the sign file, so it never deletes from a rescue stick. It takes the entry out of the
  order, removes the entry, then removes only the files that Conqueror made, and the sign file last. With two such partitions
  (a clone of the disk is connected) the check `twin` fails and nothing changes.
- Failed checks: `arch`, `present`, `partition`, `twin`, `source`, `space`, `current`, `damaged`, `copy`. Warnings: `letter`,
  `secureboot`. Errors: `unsupported` (BIOS mode, not Windows), `changed`.
- The done event has `added`, `number`, `once`, `warning`, `undo`, or `removed`, `stayed`, `left`.
## newpc: a restored Windows for other hardware

Request of `write_plan`: `{"op":"newpc","targets":[disk],"number":n,"start":bytes,"undo":file,"drivers":folder}`. `drivers` is not necessary.
The partition has the Windows in its folder `Windows`: the request has no path to it. `undo` is a new file for the old SYSTEM hive.

The plan has the steps `copy_old`, `start_drivers` and `add_drivers`, and `changes`: one line of text for each change of the registry.
Checks that fail: `system`, `twin`, `disk`, `volume`, `windows`, `asleep`, `dirty`, `hive`, `drivers`, `copy`, `nothing`.

For the control sets that `Select` names (Current, Default, LastKnownGood):

1. `stornvme`, `storahci` and `pciide` get `Start` = 0 when their file is in the Windows. The values of their `StartOverride` key go away: only the key
   changes, and the cells of the values stay allocated.
2. `iaStorVD` and `iaStorAVC` get `Start` = 4 when they have `Start` = 0 and their file is missing.

The program copies the old hive to `undo`, and its logs to `undo.LOG1` and `undo.LOG2`. It writes `SYSTEM.cqnew`, renames it to
`SYSTEM`, and then empties the logs. It reads each new file back. Then, with `drivers`, it starts
`dism.exe /Image:X:\ /Add-Driver /Driver:folder /Recurse` (Windows only). `done` has `changes`, `copy`, `drivers` and `output`.
A run refuses when its changes are not the changes of its plan.

A dirty hive is refused: a part of its changes is only in its logs. `RegLoadAppKeyW` can replay the logs of a copy without rights on the
live registry, but it gives error 1009 for each hive whose keys have more than one security descriptor. A real SYSTEM hive has many, so
this way works only with the hives of a test. The request can have `work` (the job folder of the helper), which nothing uses now.

The new hive has a sequence number above all entries of the old logs. So Windows ignores those logs, also after a stop before they are empty.

With `"restore":true` the program puts `undo`, `undo.LOG1` and `undo.LOG2` back: first the logs, then the hive. Added drivers stay. The
copy must be a complete and clean hive, and the hash of the plan has its bytes.

The program refuses the disk of the running system, a link or junction on the way to a file, a Windows in hibernation or with a hibernation
file that can't be read, and a dirty hive. On Linux, the partition must be mounted before the plan, and no other file system can be mounted
over the same folder.

On Windows, a disk is the disk of the running system when it has the system drive or a page file that is open. The page file of a Windows that
does not run does not count.

## exFAT and another sector size

`clone` and `restore` make the two boot regions of an exFAT volume again for the sector size of the target (`exfat_sector.rs`). All other
bytes stay. The volume needs clusters of 4096 bytes or more, one FAT, the FAT and the cluster heap at multiples of 4096 bytes, and the
FAT at 96 KiB or later. A volume without this is refused, and NTFS with another sector size is refused as before.
