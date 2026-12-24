# Disks wording (milestone 24)

The words of the disk suite: the pages of the Disks view and the tools. The code is `src/ui_disks_tools.c`, `src/ui_disks_health.c`,
`src/ui_disks_watch.c` and `src/disks_doc.c`. The design is `docs/plans/m24-disk-suite.md`. The terms and the words of the changes are in
`docs/notes/m23-disks-wording.md`. The rules for all areas are in `docs/notes/product-voice.md`. A name in braces is a value.

## Terms

| Use | Not | Meaning |
| --- | --- | --- |
| bad place, bad sector | defect, surface error | A part of a disk that can't be read |
| piece | fragment, extent | One part of a file that is in one place on the disk |
| life used | wear, percentage used | How much of the planned life of an SSD is gone |
| health value | SMART attribute | A value that the disk counts |
| self-test | DST | The disk tests itself |
| copy of the GPT | secondary header | The second partition table at the end of a disk |
| hidden area | HPA, DCO | A part of a disk that the disk does not show |
| check | fsck, chkdsk | A look at a file system for errors |

The names of file systems, tables and connections stay as they are (NTFS, GPT, NVMe, BitLocker, LVM).

## The pages

| Where | Text |
| --- | --- |
| Pages | `Disks` · `Copy` · `Images` · `Backup` · `Health` · `Tools` |
| Groups of tools | `Look` · `Test` · `Reports` |
| Tools | `Facts` · `Partition table` · `Boot sector` · `Sector viewer` · `Map` · `What is in a sector` · `Where is a file` · `Pools and encryption` · `Programs` · `Largest files` · `Clean` · `Surface scan` · `Speed test` · `Self-test` · `All health values` · `Check the file system` · `System events` · `Report` · `Changes of the partitions` |
| A tool that can't start | `Select a disk first.` · `Select a partition first.` · `Select a drive that you can open first.` · `This drive is locked. Unlock it first.` |

## Rights

| Where | Text |
| --- | --- |
| Why | `Conqueror needs to read the disk directly for this. It only reads.` |
| The one question | `Windows asks for administrator rights once. They apply until you close Disks.` (Linux: `The system asks for your password once. …`) |
| Buttons | `Continue` · in Health: `Read values` |
| The user said no | `Without administrator rights, the disk can't be read directly.` |

## A read that fails

| Reason | Text |
| --- | --- |
| Another job | `The disk is busy with another job. Try again when it finishes.` |
| Another disk | `This isn't the disk that was in the list. Refresh the disks.` |
| No rights | `This disk can only be read with administrator rights.` |
| Damaged data | `The data on the disk is damaged, so it can't be shown.` |
| Gone | `The disk is gone. Connect it again.` |
| Not possible | `This disk or its file system doesn't support that.` · USB: `This disk or its USB adapter doesn't support that.` |
| No program | `The program that reads disks isn't here. Install Conqueror again.` |
| No space | `There isn't enough free space for the test file.` |
| Read error | `The disk couldn't be read.` |

## Health

| Where | Text |
| --- | --- |
| Card, watch or failing | the reason, then `Copy the files that you want to keep to another disk.` |
| Graphs | `Temperature` · `Life used` · `Written` · `Bad sectors` · `Cable errors` |
| No graph | `No values yet.` · `The graph starts with the next reading.` |
| Life, from the history | `At the rate of the last months, the flash memory lasts from {time} to {time}.` · `… lasts about {time}.` · `… lasts more than {time}.` |
| Life, from the average | `At the average rate since it was new, the flash memory lasts from {n} to {n} more hours of use.` |
| No values | `This disk gives its values only with administrator rights.` · `This disk or its USB adapter doesn't give its health data.` |
| Buttons | `All values` · `Self-test` · `Surface scan` · `Speed test` · `System events` · `Save report…` |

## Tests

| Where | Text |
| --- | --- |
| Scan, range | `Full disk` · `{part}` · `A range` · `From … GB to … GB` · error: `Enter two places in GB, the smaller one first.` |
| Scan, how | `Read`: `Reads all data of the range, in order.` · `Verify`: `The disk checks itself and sends no data, so the cable can't slow it down.` · `Butterfly`: `Reads from both ends in turn. It moves the heads of a hard disk a lot.` |
| Scan, legend | `Not read` · `Under 20 ms` · `20 to 50 ms` · `50 to 150 ms` · `Slower` · `Bad` |
| Scan, result | `{n} bad places` · button `Files there` |
| Speed | `Quick test`: `Reads for about 20 seconds. It writes nothing.` · `Full disk`: `Reads 128 places from the start to the end. A hard disk is slower at the end.` · `With a file`: `Writes and reads one file of 1 GB on this drive, then removes it.` |
| Speed, results | `One large file` · `Small reads, one at a time` · `Small reads, 32 at a time` · `Response time` · `Earlier results` |
| Self-test | `Short test` · `Long test` · `Stop the test` · `A self-test is running · {n}%` · `You can use the disk and close this sheet. The disk goes on by itself.` |
| Check | `Reads the file system and changes nothing. You can use the drive meanwhile, and then the check can report small errors that aren't there.` |
| Events | `Warnings and errors` · `All messages` · `No warnings in the last 90 days.` · `{n} messages of normal work aren't in the list.` |
| Buttons | `Scan` · `Measure` · `Find` · `Check` · `Stop` · `Close` · `Copy` · `Save…` · `Text` · `HTML` · `JSON` |

## Changes of the partitions

`Partition {n} is new: {size}, {fs}` · `Partition {n} is gone: {size}, {label}` · `Partition {n} is at another place` · `Partition {n} is larger: {size}, before {size}` ·
`Partition {n} is smaller: …` · `Partition {n} has a new name: {name}, before {name}` · `Partition {n} has a new file system: …` · `Partition {n} has another type` ·
`The disk has a new partition table` · `No changes since {date}, when Conqueror saw this disk first.`

## Messages while the user does other work

`{disk} connected, {size}.` · `{disk} is gone.` · `{drive} is almost full: {size} free.` · `{disk} has new bad sectors. Copy the files that you want to keep.` ·
`{disk} has new read or write errors. …` · `{disk} has new errors on its cable. Try a different cable or port.` · `{disk} used {n}% of its planned life.` ·
`{disk} is hot: {n} °C.` · `{disk} is failing. Copy the files that you want to keep.` The button is `Show`. The switch is `Messages about disks` in Settings > Files.

## The page Copy

| Where | Text |
| --- | --- |
| Buttons above the list | `New copy` · `Camera card` · `Check with a hash file` · `Make a hash file` |
| No copies | `No copies yet.` · `Conqueror can check each file after it copies it, and continue after a restart.` |
| A copy, not finished | `Not finished: {n} of {n} files.` · button `Continue` |
| A copy, finished | `{n} of {n} files finished.` · with failures `{n} items failed.` · buttons `Try failed files`, `Files in use`, `Copy again…`, `Files` |
| A copy in work | `Pause` · `Continue` · `Start next` · `Stop` |
| `Files in use`, tip | `Copies files that programs use, from a snapshot of the drive. Windows asks for administrator rights.` |
| No snapshot | `Windows couldn't make a snapshot of the drive. Close the programs that use the files, then try again.` |

A **snapshot** is a shadow copy (Volume Shadow Copy Service). Do not write "shadow copy" or "VSS" in the app.

## The end of a copy

| Part | Words |
|---|---|
| Copied | `{n} files copied and checked.` · `{n} files copied.` · `{n} files moved and checked.` |
| Nothing copied | `Everything was already there.` (only when each skipped file is in the target) · `No files copied.` · `No files to copy.` |
| Skipped, failed | `{n} files skipped.` · `{n} items failed.` (files and folders) |
| Mirror, removes | `{n} items moved to the Recycle Bin.` · `{n} items deleted permanently, because the drive has no Recycle Bin.` · `{n} items stayed in the mirror.` |
| Mirror, only folders | `{n} empty folders aren't in the source any more.` |
| A file in the place of a folder | `The target has a file in the place of a folder, or a folder in the place of a file.` |

## The sheet of a copy

| Where | Text |
| --- | --- |
| Kinds | `Copy`: `Copies everything. The originals stay.` · `Move` · `Only changes` · `Mirror` · `Camera card` |
| Mirror | `Keeps the copy the same as the source. Files that aren't in the source any more go to the Recycle Bin, after you see their list.` |
| To, one source | `The copy goes to {target}\{name}.` |
| Check | `Read the copy again`: `Reads each copy from the disk and compares it with the original. This takes about twice as long.` · `During the copy` · `No check` |
| Files with the same name | `Skip` · `Keep the newer one` · `Replace if different` · `Replace` · `Keep both` |
| More options | `Save a file with all hashes next to the copy` · `Keep damaged files, with zeros in the parts that can't be read` · `Copy the owner and the permissions too` · `Eject the target drive when the copy finishes` |
| Plan | title `Before the copy starts` · `{n} files to copy ({size}). {n} files are already there. {n} files have the same name as other files there.` |
| Plan, filters | `All files` · `Failed` · `Same name` · `Already there` · `To remove` |
| Plan, buttons | `Back` · `Start copy` · `Start move` · `Start mirror` |
| Right-click menu | `Copy with a check…` · `Check the files` (a hash file) · `Copy camera card…` (a removable drive) |

Write "hash", not "checksum" or "digest", for the value of a file. The partition table keeps "checksum", because that is its name there.

## The page Images

| Place | Text |
|---|---|
| Buttons of the page | New image, Open image, New virtual disk, ISO from a folder |
| No images | No images yet. / An image is one file with a full disk. You can restore it, or take single files from it. |
| Formats | Conqueror image, VHDX, VHD, Raw image |
| Compression | Fast, Normal, Smallest, No compression |
| Size of each file | One file, 4 GB (FAT32), 4.6 GB (DVD), 24.9 GB (Blu-ray) |
| Password | Without this password, nobody can open the image. Conqueror can't recover it. |
| Buttons of an image | Files, Check, Attach, Detach, Convert…, Larger…, Compact, Restore… |
| Start in a virtual PC | Button `Start in a virtual PC…`. Sheet: The image doesn't change. The virtual PC writes to a temporary file, and Conqueror deletes that file when you turn off the virtual PC. / Memory / The disk connects with: SATA, NVMe / Connect it to the network |
| No VirtualBox | This needs VirtualBox, a free program. Install it, then try again. |
| The end of a virtual PC | The virtual PC is off. "PC.vhd" didn't change. |
| A good check | The image is complete, and all its data is right. |
| A bad check | This image is damaged: 3 of 900 blocks are wrong. |
| A stop | Stopped. No file is left. A copy of files: Stopped. The files copied so far stay in the folder. |

Say "image" for a file with the content of a disk, and "virtual disk" for a VHD or VHDX that Windows or a virtual PC uses. Say "attach" and "detach", not "mount".
Say "snapshot", not "shadow copy".

## Clone, restore and compare

| Place | Text |
|---|---|
| Titles | Clone a disk, Clone a partition, Restore an image, Restore a partition, Compare disks |
| Groups | From, To, With (a comparison), Partitions, Place (one partition) |
| A disk that can't be the target | This PC runs from it · Read-only · Too small · Another sector size · It has no serial number · It has no partition table · It's failing · Couldn't read this disk |
| Sizes | Drag the edge of a partition to change its size. |
| Logical partitions | This disk has logical partitions, so all partitions keep their place and size. |
| Options | Read the target again and check it at the end · New IDs, so both disks can stay connected · Include empty space, for a later recovery of deleted files · Erase the empty space of the target, so no old files stay there · Go on when a part can't be read |
| Before the start | {n} to write. · {n} checks passed · This can't start. Correct what is below, then check again. |
| The word | As in M23: the end of the serial number, or the model. One field for each target. |
| In work | Cloning, Restoring, Comparing, Checking, Paused, Stopping |
| The end | Cloned and checked. {n} written. · Cloned to {n} disks. · Both are the same. · They're different in {n}. |
| After a stop | Stopped. The target isn't complete. The button `Continue` writes only what is missing. |

Say "the target", not "the destination disk". Say "New IDs", not "GUIDs" or "signature". A clone shows `Experimental` until it has a test with real disks.

At the end: `Turn off this PC at the end` · `This PC turns off in {n} seconds.` · `Keep it on` · `Eject`. Start files that did not change: `Its start files still have the old IDs, so the copy may not start.`

## A saved partition table

Buttons in the tool `Partition table`: `Save table…` · `Restore…`. Before the start: `The saved table takes the place of the partition table of {disk}. You can't open files on partitions that the saved table
doesn't have.` The end: `The partition table is back.`

## Planned changes

In the sheet of a change: `Add to list`, next to `Continue`. When the disk has planned changes, only `Add to list` shows. The strip above the disks: `{n} changes are planned for {disk}.` with `Show the list`.

| Place | Text |
|---|---|
| Title | Planned changes |
| Pictures | Now · After {n} |
| Rows | Delete {name} · Resize {name} to {size} · New partition "{name}", {size}, {file system} · Give {name} {size} from {name} |
| Buttons of a row | Earlier · Later · Remove from the list |
| Note | Conqueror checks each change again right before it starts. If one can't run, the rest stays in the list. |
| Buttons | Clear the list · Close · Run all · Erase and run |
| An order that isn't possible | Remove "{change}" first. It needs this change. · "{change}" isn't possible in that order. |
| In work | {n} of {n} · Stop after this · Hide |
| The end | All {n} changes are done. · The list stopped at "{change}". {why} {n} changes are done. The rest stays in the list. |
| The disk changed | {disk} changed, so its planned changes are gone. |

## The care of a disk

The group Care on the page Tools. Only Dev Drive changes files: it formats, so it asks for the word. The others change no file. There is no plan. The button has the shield when Windows asks.

| Tile | Second line | In the sheet | Button | At the end |
|---|---|---|---|---|
| TRIM | Keeps an SSD fast | Tells the SSD which space is free, so it can prepare that space for new files. Your files don't change. | Run TRIM | The SSD knows which space is free. |
| Disk state | Offline or read-only | Offline: The drives of the disk go away until you turn this off. Read-only: No app can change or delete a file on the disk. | Change | The disk has its new state. |
| Show in a folder | A drive without a letter | The drive shows in an empty folder on another drive. It keeps its letter too. | Show there, Remove | The drive shows in the folder. |
| Noise and power | Levels of a hard disk | Some hard disks have levels for noise and power. Many disks go back to their own levels when the PC restarts. | Read levels, Change | The disk has its new levels. |
| Stop the motor | For a hard disk at rest | Conqueror writes the cache of the disk first, then the motor stops. It starts again when an app opens a file on the disk. | Stop motor | The motor stops. |
| Defragment | For a hard disk | Puts the pieces of each file together, so a hard disk reads them faster. Your files don't change. This can take hours. Keep Disks open: when you close it, the work stops. | Defragment, Stop | The drive is defragmented. |
| Write cache | Speed or safety | With the cache on, the disk says that data is written before it is. A power cut or a pulled cable can then lose files or damage the drive. Some disks go back to their own setting when the PC restarts. | Read the setting, Change | The disk has the new setting. |
| Compress a folder | Apps and games take less space | Apps open the files as before, and a file that an app changes gets its full size again. Method: Fast, Balanced, Smaller, Smallest. | Compress, Undo compression, Stop | "{n} files compressed.", "{a} before, {b} now." |
| Space that Windows keeps | Hibernation, page file, restore points | The sizes of the three files and of the restore points. Before hibernation goes off: fast startup goes away too. | Read the restore points, Restore point settings, Page file settings, Turn off hibernation, Turn on hibernation | (the sheet shows the new sizes) |
| Dev Drive | A faster drive for code | The loss box of a format, the name and the word. It needs a current Windows 11 and 50 GB or more. It can't stop. | Format as Dev Drive | The Dev Drive is ready. |

The tile TRIM has the second line "Weekly optimization: on", "off" or "not this drive". Its sheet tells the same and has "Open Optimize Drives". Conqueror makes no schedule of its own.

On Linux, "Show in a folder" isn't there, and Disk state has only Read-only: "No app can change or delete a file on the disk. Its drives unmount first." and
"The disk is writable again after a restart, or when you connect it again." TRIM says "Many Linux systems do this each week."

## Changes of the partition table

The group Change on the page Tools has twelve tiles. Move, Split, Merge, Repair, Cluster size, Change the file system, and GPT or MBR use the sheets of `ui_disks.c`. Partition values, Serial
number, Format with FAT32, New layout and Remove all partitions use the sheet of the disk writer. The menu of a disk has "More changes…", which opens
this page. The steps Plan, Confirm, Run and End are those of a clone, without "You can stop it": a change of a table ends in a second.

- **Move.** To the front, To the end, To a clean start (only when the start is not at a full MiB). "All its files move with it. For a large partition this takes hours."
- **Split.** "Add folder…" takes folders in the root of the drive only: "Choose a folder directly on this drive, not inside another folder."
- **Merge.** The next partition goes away: "[F:] gets the files and the space of [G:]."
- **Cluster size** and **NTFS to FAT32** need an empty folder on another drive: "Folder for the files meanwhile".
- **NTFS to FAT32** has the choice "Leave out what FAT32 can't keep". Its note names what goes away: permissions, hidden streams, links, encrypted files, and files and folders with
  a name that FAT32 doesn't permit. With the choice, the sheet asks for the word, and the loss box says: "What FAT32 can't keep on {part} will be deleted: links, encrypted
  files, and files and folders with a name that FAT32 doesn't permit. There is no undo." It never says that all is erased. A file of 4 GB or more stops the plan in each case.
- **Stop.** Move, Split and Merge say "Stop waits for a safe place. You can continue later.", and the question at the close of the window offers "Stop and continue later".
- **Repair.** Windows does it. "This can take a while and can't stop halfway." On Linux: "Linux looks for errors…". The folder is lost+found for ext and xfs; for FAT and exFAT: "Damaged files can get new names."
- **Linux** has Repair and the five tiles of the disk writer. Its file systems have two more notes: f2fs "For memory cards and SSDs that stay with Linux.", swap "Linux moves
  memory there when it is full. It holds no files."
- **GPT or MBR.** For the disk of Windows only to GPT, with the note about UEFI.
- The buttons: Move, Split, Merge, Repair, Change. All have "Experimental", except Repair.
- **Partition values.** "What it's for" has chips: Files, Start of the PC (EFI), Recovery, Linux, Linux swap, Linux LVM. The marks: Hidden, Read-only, Needed by the PC, Active (MBR). "Read values"
  has the shield. Without a change: "Nothing is different yet."
- **Serial number.** An empty field means that Conqueror makes one. The note tells that some apps ask for their license again.
- **Format with FAT32.** The note tells the limit of 4 GB for a file. "Write zeros to all of it" is the full format.
- **New layout.** One partition, Equal partitions, Start partition and files, From a file. The disk writer makes FAT32 only. For another file system the user formats the partition later.
- **Remove all partitions.** The table that stays: GPT, MBR, for older devices, or None.
- The buttons: Change, Format, Make partitions, Remove all. The ends: "The partition has its new values.", "The drive has its new serial number.", "The drive is ready.", "The partitions are
  ready.", "The disk has no partitions."

## Sleep time of hard disks

In "Noise and power" on Windows: `Stop the motor after` with `5 minutes` · `10 minutes` · `20 minutes` · `1 hour` · `Never`. Below: `For all hard disks of this PC. The change is immediate.`

## Space for the SSD

In Resize, for an SSD: the chip `Leave 10% for the SSD`. Below it: `Free space helps an SSD stay fast and last longer when the drive is almost full.` Without enough space: `The drive has too many files to leave 10% free.`

## The guides

Tiles: `Move Windows to a new SSD` · `Save a failing disk` · `Make space on C:` · `Practice on a virtual disk` · `Sell or give away this PC`. The texts of the steps are in `src/ui_disks_guide.c`. The name of a step tells what to do, and its text tells why it
comes now. A guide never says that a step has no risk. Below the steps: `Mark each step when it's done. Conqueror remembers the marks.`

## The log of disk jobs

Tile `Disk jobs`: `What Conqueror changed, step by step`. Rows: `Disk` · `Started` · `Step {n}` · `Result` · `Time`. A job without an end: `Not finished, or
Conqueror closed during it`. No jobs: `No disk jobs yet. Each format, resize, clone or other change of a disk gets a row here.`

## Erase and start sticks

The group "Erase and start" on the page Tools has two tiles. The sheets have the steps of a clone.

- **Erase.** The user selects what to erase: "Full disk", the partition, or "Unallocated space". With a selected partition, the sheet starts with that partition. The methods: "Command of the disk"
  (Linux only), "Remove the BitLocker key", "Write zeros", "Write random data", "Erase and test". "How often": Once, 3 times, 7 times. "Check at the end": None, Samples, Everything.
- For an SSD: "An SSD keeps some old data in areas that no app can reach."
- The end: "The disk is erased and checked." A target that is not complete: "{disk} isn't erased completely. Old data can still be there." A stop: "{disk}: stopped. Only a part is erased."
- **Certificate.** "Save certificate…" with HTML, Text and JSON. It has the disk, the method, the check, the times and each bad place. "Purge" is only there when a command of the disk completed and its
  check passed. An overwrite is "Clear".
- A stick from the files of a disc: "The stick starts PCs with UEFI. Each PC for Windows 11 has it." A file that can't start: "A PC can't start from this file. Choose another file." A packed Windows file: "The file is packed.
  Unpack it, then choose the file in it."
- **Answers for Windows Setup** (feature 269): "Answer some questions of Windows Setup", then "Use an account on the PC, not a Microsoft account", "Turn off the optional data for Microsoft" and "Let Windows 11 install on a PC
  without TPM 2.0 or Secure Boot". The file never chooses a disk and never accepts the license terms. It has no password.
- **Start stick.** Only USB and removable disks show until "Show all disks". The right-click menu of an ISO or IMG file has "Make a start stick…".
- **Stick with several systems** (`:disks multistick`). "Add the ISO files of Windows and Linux. The stick shows a menu with all of them." Each file has a row with its name, its size, Remove, and for Ubuntu and
  Debian "Space that keeps your files and settings": None, 4 GB, 8 GB, 16 GB, 32 GB. A file that can't go to the stick shows the reason in its row, for example "A stick can have only one Windows".
  Without a menu: "Each system starts from the start menu of the PC." The end: "The stick is ready and checked. To start from it, open the boot menu of the PC, then choose a system."
- **Windows on a USB disk** (`:disks winusb`, only on Windows). File, Edition, USB disk. "This Windows starts from the disk on each PC with UEFI. It doesn't open the disks in the PC, so your files there stay as
  they are." "Use an SSD in a USB case. Windows is very slow on a usual stick. Windows needs a license on each PC." The run shows a percentage. Don't use the name "Windows To Go".

## Recover

The group "Recover" on the page Tools has two tiles. Both only read the disk.

- **Rescue a damaged disk.** "How far": Good parts only, Up to the bad places, Everything. The map has four colours: Read, Can't be read, Not finished, Not tried. The end: "All of the disk is in the image." or
  "{n} couldn't be read. All the rest is in the image." Then: "Recover files…". "Damaged files" lists each file with a bad place, with `File`, `Size`, `Missing` ("All of it" when nothing is left).
- **Deleted files of an image.** The button `Deleted files…` in the Files view of an image opens the same search. It needs no administrator rights.
- **Recover files.** "Stop using this disk now. Each new file on it can overwrite a lost one." The search: Deleted files, All files, Files by their type. "Look for lost partitions" adds the partitions that
  the table does not have, with "Looks complete", "Partly there" or "Not certain".
- The state of a file: Complete, Damaged, Overwritten, Not known. The button is "Copy {n} to a folder…". It is not "Restore", because the files never go back to the same disk.
- For a folder on the same disk: "This folder is on the damaged disk. Choose a folder on another disk, or the lost files can be overwritten."
- For an SSD that cleared its data: "This SSD has probably cleared deleted files already. Many of them are empty, and no app can bring them back."

## Erase files and free space

- **Erase files** (`:disks erasefiles`). "Conqueror overwrites the data of the files, then deletes them. They don't go to the Recycle Bin, and there is no undo." The user enters the word `erase`.
  "Overwrite with": Zeros, Random data. "How often": Once, 3 times, 7 times.
- The limits, always on the sheet: "On an SSD or a memory card, old copies of the data can stay in areas that no app can reach. Only an erase of the full disk covers more."
- A file that is only deleted does not count as erased, so the end has no tick: "{n} files are only deleted."
- **Erase free space** (`:disks erasefree`). "Conqueror fills the free space with files of its own, then removes them." No word is necessary, because no file of the user goes away.

## Repair damage

Tile in the group "Recover": `Repair damage` with `Table, boot sector, file table`. The user selects one repair. Each line tells what the user sees when this part is damaged, then which copy Conqueror uses.

- The repairs: `Partition table` · `Boot sector` · `New boot sector` · `Start of the NTFS file table` · `FAT table` · `Superblock of ext4` · `Start code of an MBR disk` · `Take back a repair`.
- A repair that isn't for the file system of the partition doesn't show. The others show why they can't work: `Only for MBR disks`, `Select a partition first`.
- Below: `Conqueror saves the old sectors in a file on another disk first, so you can take the repair back.` The button: `Repair`. The job: `Repairing`.
- A lost partition in Recover files has the button `Put it back…`. The text says to copy the files first.
- The ends: `Both partition tables are good again.` · `The drive has its boot sector back.` · `The old sectors are back.`

## How this PC starts

Tile in "Erase and start": `How this PC starts`, `Start order, entries, start files`. The words: "start entry" for an entry of UEFI, "start order" for `BootOrder`. The app doesn't say "boot".

- The marks of an entry: `Started this time` · `Next start` · `Off` · `Not in the order`. The buttons: `Earlier` · `Later` · `Start once` · `Turn off` · `Rename…` · `Remove`.
- The entry that started the PC: `This PC started with this entry, so you can't turn it off or remove it.`
- Before a change: one sentence with the result, for example `The next start uses ubuntu. After that, the PC starts as usual.` Then `Conqueror saves the old values first, so you can take this back.`
- With BitLocker: `BitLocker can ask for the recovery key at the next start. Have it ready first.`
- A PC in the BIOS mode: `This PC started in the old BIOS mode, so it has no start entries.`
- `New start files for Windows…`: `Use this when a PC doesn't find Windows, for example after a clone or when the start partition is damaged.`

## Start check

Tile in "Test": `Start check`, `Can a PC start from this disk?` The rows: `New PCs (UEFI)`, `Secure Boot`, `Old PCs (BIOS)`. The last line: `Conqueror looks at the files. Only a start of a PC proves that it works.`

## The page Backup

"Backup" is the noun and the page, "back up" is the verb and the button. A saved task is a "job". One result of a job is "a backup", never "a version" or "a snapshot".

- The buttons: `Back up files` · `Back up a disk` · `Open a backup` · `Import` · `Export`. Empty: `No backup jobs yet.` `A job saves your files or a disk again and again. You can go back to each day.`
- A card: the name, from where to where, the last result with its time, and the schedule. `Due` · `Its drive isn't connected` · `Only when you start it`.
- The sheet: `Back up`, `Save to`, `Name`, `When` (`By hand`, `Each day`, `Each week`, `Each month`), `Also when its drive connects, once a day at most`, `Old backups`, `More options`.
- The rule for old backups in one sentence: `Keeps the last 5, and one for each of 14 days, 8 weeks and 12 months. The last good one always stays.` When another PC saves to the same folder, its backups are not part of the rule: `Backups of other PCs stay.`
- The password: `Conqueror asks for the password at each backup, and doesn't save it. Nobody can open the backup without it.`
- A program after a backup needs a second mark: `I trust this program, and it can start by itself`.
- The list of backups: `What changed`, `Damaged`, `{n} missing`. The files of one: `Other versions`, `Put back`, `Copy to…`.
- `Put back` tells what happens to the files of today: `A file that's there now stays, and the restored one gets a new name.`
- `Remove this job?` `Its schedule stops. The backups that it made stay in their folder.`
- `Turn off this PC after a good backup` shows `This PC turns off in {n} seconds.` with `Cancel`.

## The image sheet: chains, changes and images of other programs

- An incremental image: `This image has only what changed. It needs the image before it, in the same folder.`
- `What changed` compares with the image before it. For an image without one, `What changed…` asks for the older image. The rows start with `New`, `Changed`, `Renamed` or `Deleted`.
- `Keep this image, also when a rule removes old backups`.
- The formats of other programs: `VDI` · `E01` · `Partclone image` · `Clonezilla folder`. Conqueror only reads them, so Restore doesn't show. Convert the image first.
- `Conqueror can't read these partitions of the folder: sda2, sda3`.

## Primary or logical, and a copy as GPT

- Tile in "Change": `Primary or logical`, `For an MBR disk with many partitions`. The end: `The partition is a logical one, with all its files.` The text tells that the number of the partition changes.
- In "More options" of a clone and a restore of an MBR disk: `Partition table of the copy`: `MBR, as it is` · `GPT`. With GPT: `For disks above 2 TB and new PCs. A PC starts from the copy only with UEFI, and Windows or Linux on it can need new start files.` and
  `Add an empty partition for start files (260 MB)`.
- A target with other sectors: `This target has sectors of 4096 bytes, and the source has 512. Conqueror can't copy NTFS to it. Leave out Data (D:), then copy its files.`

## BitLocker

Tile in "Care": `BitLocker`, `Encrypt, lock or unlock a drive`. A locked drive has the button `Unlock…` in place of `Open`. The words: "lock", "unlock", "turn on", "turn off", "encrypt", "decrypt". "Recovery key" is the key of 48 digits.

- Without rights: `BitLocker encrypts a drive, so nobody can read its files without the password or the key. Windows shows its state only to an administrator.` `Show state`.
- Locked: `This drive is locked. Enter its password, or its recovery key of 48 digits.` The error: `That isn't the password or the recovery key of this drive.`
- Off: `Only the used space` (`Fast. For a new drive`) · `The full drive` (`For a drive that had files before`) · `Continue`.
- The recovery key: `Save this recovery key first. If you forget the password or the PC breaks, this is the only way to your files. Nobody can make a new one, also not Microsoft.` The check box: `I saved the recovery key outside this drive`. Without it, `Encrypt` stays off.
- On: `Recovery key` · `Pause until restart` · `Protect again` · `Turn off…` · `Lock`.
- `Protect again` on a drive that only the TPM opens: `This drive has no recovery key and no password, so a fault of the TPM would lock you out. Add a recovery key in the settings of Windows first.`
- Without a key from Windows: `Windows gave no recovery key. Nothing changed.` The key on the encrypted drive itself: `Choose a folder on another drive.`
- The drive of Windows: `Restart this PC. Windows first tests that the TPM can open the drive. Then it encrypts, and you can use the PC meanwhile.` `Don't encrypt`.
- In work: `Encrypting: {n}%`. `You can close this and use the drive. Windows goes on, also after a restart.`

## Encryption on Linux

Tile in "Care": `Encryption`, `Encrypt, lock or unlock a drive`. A locked drive has the button `Unlock…`. The command is `:disks encrypt`. The sheet has the title `Encryption`.

- Locked: `This drive is locked. Enter its password.` BitLocker: `BitLocker locked this drive. Enter its password, or its recovery key of 48 digits.`
- The errors: `That isn't the password of this drive.` · `That isn't the password or the recovery key of this drive.` · `An app uses a file on this drive. Close it, then try again.` · `This drive changed since the list. Close this and select it again.`
- Unlocked: `This drive is unlocked` with `Lock it, and nobody can read its files without the password.` Buttons: `Change password…` (LUKS only), `Lock`.
- The drive of the running system: `The running system uses this drive, so it stays unlocked.`
- New password: `Old password`, `New password`, `Again`, `Change`. The errors: `The passwords are different.` · `Use at least 8 characters.`
- Not encrypted: `This drive isn't encrypted. A drive gets encryption when you format it, which erases its files.` `Format…`
- The Format sheet: the check box `Encrypt with a password`, the fields `Password` and `Again`, and the warning `Windows can't open this drive. A lost password can't be replaced, so nobody can open the drive again.`
- The messages: `{drive} is unlocked.` · `{drive} is unlocked, but it couldn't be mounted.` · `{drive} is locked.` · `The password of {drive} is changed.`

## Files of a partition

Tile in "Look": `Files`, `Also from Linux and Mac drives`. A partition without a letter has the button `Files` in place of `Open`. The line below the title: `{file system} · {size}, only to read`. The buttons: `Copy…` · `Close`.

- `Conqueror can't read this file system. It reads NTFS, FAT, exFAT, ext4, XFS, Btrfs, HFS+ and APFS, but not encrypted drives and not drives over several disks.`
- `Choose a folder on another disk.`

## Messages on a paired device

The switch is in the sheet of a paired computer (`src/ui_net.c`). It is off until the user turns it on, and both
computers must turn it on.

| Where | Text |
| --- | --- |
| Switch | `Messages about finished backups and disk jobs` |
| Message on the other computer | `{computer}: {message}` |
| Backup | `Backup "{name}" is done` · `Backup "{name}" isn't complete` · `Backup "{name}" didn't finish` |
| Clone | `The clone is done` · `The clone isn't complete` · `The clone didn't finish` |
| Restore | `The restore is done` · `The restore isn't complete` · `The restore didn't finish` |
| Erase | `The erase is done` · `The erase isn't complete` · `The erase didn't finish` |

A message has the name of a backup job and no other detail of the job: no path, serial number or error.

## Back up, then turn off

Command `:disks shutdown [off|restart|signout]`. Button on the page Backup: `Back up, then turn off`. The schedule of a job: `Before turn-off`, in words `Before you turn off the PC`.

- Title: `Back up, then turn off` · `Back up, then restart` · `Back up, then sign out`.
- Run: `Backing up {name} ({n} of {m})…` · button `Don't turn off` (`Don't restart`, `Don't sign out`).
- Countdown: `This PC turns off in {n} seconds.` · `This PC restarts in {n} seconds.` · `Conqueror signs you out in {n} seconds.`
- A job that isn't good: `The PC stays on.` and `{name}: {reason}`.
- A change of a disk or a copy in work keeps the PC on: `A change of a disk is in work, so the PC stays on.` · `A copy is in work, so the PC stays on.` On the screen of the system: `A change of a disk is in work. Turn off this PC after it ends, or you can lose files. Select Cancel.`
- After a try to turn off: `You started to turn off this PC. A backup needs to run first.` Buttons: `Not now` · `Back up, then turn off`.
- On the screen of the system: `A backup runs before this PC turns off. Select Cancel. Then select Back up, then turn off in Conqueror.`

## Images on a remote location

Command `:disks remoteimage`. Button on the page Images: `Remote location`. In the sheet of a new image: `Then copy it to a remote location`.

- Titles: `Copy an image to a remote location` · `Get an image from a remote location`.
- Fields: `Image` · `Remote folder` · `Save to`. Check box: `Remove the image from this PC after the copy is checked`. Buttons: `Copy` · `Show images` · `Stop` · `Hide`.
- End: `The image is at the location, and all parts are right.` · `The image is on this PC: {path}` · `Stopped. Copy it again to go on where it was.`
- `Open this location in a tab first and sign in. Then try again.` · `Another image with this name is at the location. Choose another folder.`

## Start the copy in a virtual PC

Command `:disks trial`. Tile on the page Tools: `Try a copy`, `Does a copied disk start?`. After a clone: `Try it in a virtual PC…`.

- Title: `Start the copy in a virtual PC`. Fields: `Disk with the copy` · `Folder for the temporary file`. Buttons: `Make the file and start` · `Stop` · `Hide`.
- `It needs up to {size}. The folder has {size} free.` · `The folder is on the disk with the copy. Choose a folder on another disk.` · `This PC runs from this disk. Choose the disk with the copy.` · `This needs VirtualBox, and it isn't on this PC.`
## RAID and volumes (Linux)

Tile in "Erase and start": `RAID and volumes`, `RAID, LVM, Btrfs, ZFS, folders`. Command: `:disks volumes`. The sheet is `src/ui_disks_pools.c`, and most texts are in `src/disk_pools.c`.
The words: a "RAID" (not "array"), a "volume group" or "group", a "volume", a "snapshot", a "subvolume". A disk in a RAID "fails", and the RAID "copies data" to a new disk. A scrub is "Check all data".

- First: `Here you see the RAIDs, volume groups, Btrfs drives and ZFS pools of this PC, and you can make and change them.`
- Empty: `This PC has no RAID and no volume group. A RAID with copies keeps your files when one disk fails. A volume group makes one large space of more than one disk.`
- Headings: `RAID` · `Volume groups (LVM)` · `Btrfs drives` · `ZFS pools` · `Drives in a folder`
- Buttons below the list: `New RAID…` · `New volume group…` · `Open a drive in a folder…`
- Actions: `Add a disk…` · `Mark as failed` · `Remove disk` · `New volume…` · `Make larger…` · `Make smaller…` · `New snapshot…` · `Go back to it` · `New subvolume…` · `Check all data` · `Stop the check` · `Balance…` · `Open in a folder…` · `Remove from the folder`
- The reason why an action isn't possible is one line below the buttons, for example `The RAID needs this disk.` · `Wait until the copy is complete.` · `Only ext4 can get smaller.` · `Remove its snapshots first.`
- The kinds of a RAID: `Each disk has all files. One good disk is enough.` · `One disk can fail. It needs three disks or more, and the space of one disk is for safety.` · `Fast, with the space of all disks, but one failed disk destroys all files.`
- Loss of files: `All files on these disks go away: {disk}, {disk}.` The user enters the end of the serial number of each disk, or the name of the volume (`Enter {name} to confirm.`).
- Go back to a snapshot: `The volume goes back to the state of this snapshot. All that changed after it goes away, and the snapshot too.`
- After an error: `{reason} Nothing changed.` or `{reason} A part of the work is done. Look at the list to see the state now.`
## Rescue system on this PC

The code is `src/ui_disks_bootmenu.c`. The texts of the checks come from `disk/src/write/rescue_menu.rs`.

| Use | Not | Meaning |
| --- | --- | --- |
| rescue system | live system, recovery environment | The small system of the rescue stick |
| rescue stick | recovery drive, boot stick | A USB stick with the rescue system |
| start menu (of the PC) | boot menu | The list of systems that the PC can start |
| partition CQRESCUE | rescue partition | The FAT32 partition of the PC that gets the system |

| Where | Text |
| --- | --- |
| Command and title | `Rescue system on this PC` · tile: `Rescue on this PC`, `In the start menu, without a stick` |
| Buttons | `Select drive…` · `Continue` · `Add` · `Remove` · `Remove from this PC` · `Done` |
| Check box | `Start it one time at the next restart` |
| BitLocker, in the first step | `Does drive C: have BitLocker? Keep its recovery key at hand. The rescue system needs it to open C:, and Windows can ask for it after a change of the start menu.` |
| Name of the start entry | `Conqueror rescue` |
## Dynamic disks

Tile in "Change" (Windows): `Dynamic to basic`, `The files stay`. The command is `:disks basic`. Without a dynamic disk: `This isn't a dynamic disk of Windows.`
"Basic" and "dynamic" are the words of Windows Disk Management, so the user can compare them.

## Storage pools

Tile in "Change" (Windows): `Storage pools`, `Some disks as one`. The command is `:disks spaces`. Terms: a `pool` has disks, a `space` is in a pool.

- No pool: `This PC has no storage pool. A pool joins two or more disks. A space in it is a disk for your files, and it can keep each file on two disks.`
- The kinds: `Simple` · `Mirror` · `Parity`. The state: `OK` · `Needs a repair` · `Damaged` · `Not connected` · `Retired`.
- The buttons: `New pool…` · `New space…` · `Add disk…` · `Retire…` · `Use again…` · `Remove…` · `Repair…` · `Delete…`.
- A loss: `Windows erases {disk} and {disk}.` with the end of the serial number of the first disk as the word. A list that is too long becomes `Windows erases these {n} disks.`, and the rows below it name each disk. `All files in the space {name} go away.` with the name of the space as the word.
- Retire: `Windows writes nothing new to {disk}. Repair the spaces after this, and Windows moves the data to the other disks. Keep the disk connected until that ends. Then you can remove it.`
- A pool with a space of the running Windows has `Windows uses it` in its line, and its buttons are off. The helper says: `Windows uses a space of this pool, so Conqueror doesn't change the pool.`
- The warnings: `A simple space keeps no second copy. When one disk of the pool fails, all its files are lost.` · `The other disks have too little room for the data of this disk. Add a disk to the pool first.`

## Network disks

Tile in "Change": `Network disks`, `iSCSI of a server or a NAS`. The command is `:disks iscsi`. The sheet has the title `Network disks (iSCSI)`. The word `target` is not in the texts: a user sees a disk of a server.

- The buttons: `Search` · `Connect…` · `Disconnect…` · `Remove from the list`.
- Connect: `Connect it at each start of the PC` · `The server asks for a password (CHAP)` · `Connect a disk to only one PC at a time. Two PCs that write to one disk damage its files.`
- With both: `The system keeps this password, so it can connect the disk at each start. Conqueror doesn't save it.`
- Disconnect: `Close the files on {disk} first. A file that an app writes now can be damaged.` · `The files stay on the server. The disk doesn't connect at the next start.`
- The errors: `The server didn't answer. Check the address, and that the server is on.` · `The server didn't accept the sign-in. Check the name and the password.` · `The password needs 12 to 16 letters, digits or signs.` · `An app uses a file on this disk. Close it, then try again.` · `Install open-iscsi to use network disks.` (Linux)
## Windows for a new PC (`ui_disks_newpc.c`)

| Term | Meaning |
|---|---|
| Windows for a new PC | The tool that prepares a restored or cloned Windows for other hardware |
| standard disk drivers | The drivers of Windows for NVMe, SATA and IDE disks |
| old registry | The copy of the SYSTEM registry file from before the change |

Buttons: "Prepare Windows" starts the change. "Take back" at the end puts the old registry back. "For a new PC" at the end of a restore opens the tool.
