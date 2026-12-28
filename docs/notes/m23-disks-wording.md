# Disks wording (milestone 23)

The words of the Disks view (`:disks`) and its sheets. The code is `src/ui_disks.c`. The design is `docs/plans/m23-disk-manager.md`.
The rules for all areas are in `docs/notes/product-voice.md`. This note replaces a value with a name in braces: `{part}` is
"Data (D:)", `{disk}` is "Samsung 980 PRO", `{size}` is "198 GB".

## Terms

| Use | Not | Meaning |
| --- | --- | --- |
| disk | drive, device | The piece of hardware, with all its partitions |
| partition | volume, slice | One part of a disk |
| drive | | A partition with a letter, as in the sidebar |
| erase | wipe, destroy, lose | The files of a partition or a disk go away. Only Disks uses this word, because the Recycle Bin can't help here |
| unallocated | free, empty | Space of a disk that no partition uses. "Free" is only for the space in a partition |
| letter | drive letter | In a button or a sheet of a drive |
| image | backup file | A file with the content of a partition |
| engine | | Never on the screen |

A line about a loss tells the drive, its size and the disk, and that there is no undo.

## The view

| Where | Text |
| --- | --- |
| Title, count | `Disks` · `1 disk` · `{n} disks` |
| Tooltips | `Refresh (F5)` · `Close (Esc)` · `More` · `Show the health of this disk` |
| Loading | `Reading disks…` |
| Empty | `No disks found.` · `Connect a disk, then refresh.` |
| Error | `Couldn't read the disks (error {n}).` · button `Try again` |
| One disk fails | `Couldn't read this disk (error {n}).` · `It may be failing, or another app may be using it.` |
| Connection | `NVMe` · `SATA` · `USB` · `SD card` · `Virtual disk` |
| Tags | `Windows disk` (Linux: `System disk`) · `Read-only` · `Offline` |
| Health | `Healthy` · `Watch this disk` · `Failing` · `No health data` |
| Partitions without a name | `EFI system` · `Microsoft reserved` · `Recovery` · `Swap` · `Unfinished move` · `Unknown partition` · `No name` |
| No partition | `Unallocated` · a new disk: `Not set up` |
| In a bar | `{size} free of {size}` · `Locked` |
| Details line | `{fs}` · `{size}` · `{size} free` · `Partition {n} of disk {n}` |
| For a screen reader | `{part}, {fs}, {size}, {size} free` |
| Actions | `Open` · `Format` · `Resize` · `Change letter` · `Rename` · `Delete` · `New partition` · `Restore image` · `Set up disk` · `More` |
| Menu | `Open` · `Format…` · `Resize…` · `More space…` · `Change letter…` · `Rename…` · `Save image…` · `Restore image…` · `Delete…` · `New partition…` · `Clone disk…` · `Set up disk…` · `Health` |
| Menu of a drive | `Manage disk` · `Format…` · `Rename…` · `BitLocker…` (Linux: `Encryption…`) · `Disk tools` · `Eject` · `Disconnect` |
| Disk tools in that menu | `Check for errors…` · `Repair…` · `Optimize` · `Change letter…` · `Resize…` · `More space…` · `Clone partition…` · `Save image…` · `Speed test…` · `Health` |

## Why an action isn't possible

| Reason | Text |
| --- | --- |
| Another part of the system disk | `This PC runs from this disk, so it stays as it is.` |
| A partition of the running system | `This PC needs this partition to start, so it stays as it is.` |
| Locked | `This drive is locked. Unlock it first.` · full disk: `A drive on this disk is locked. Unlock it first.` |
| Blank disk | `Set up this disk first.` |
| MBR | `This works only on disks with the GPT layout. This disk has MBR.` |
| Another layout | `The system manages this disk, so Conqueror can't change it.` |
| File system | `This doesn't work with {fs}.` · `This partition has no file system.` |
| Kind of partition | `The system needs this partition, so it stays as it is.` |
| Space | `There isn't enough space for this.` · more space: `No other partition on this disk has space to give.` |
| Read-only | `This disk is read-only.` · `This disk is offline.` |
| No identity | `This disk has no serial number, so a mix-up is possible. You can only set it up.` |
| Unfinished job | `A job on this disk didn't finish. Continue it first.` · disk not known: `A disk job didn't finish, and its disk isn't known. So no disk can change now.` |
| No engine | `A part of Conqueror is missing. Install Conqueror again.` · Linux: `Install {package} to do this.` |
| A disk that can't be read | `Conqueror can't read this disk, so it can't change it.` |
| Wrong selection | `Select a partition first.` · `Select unallocated space first.` · `Select a partition or unallocated space first.` |
| Not on this system | `This isn't available on this system.` |
| Disk job | `Another disk job is running. Wait until it finishes.` · eject: `A disk job is running. Wait until it finishes.` |
| Other jobs | `Files are being copied. Wait until the copy finishes.` · `Files are being deleted. Wait until it finishes.` · `{name} is still being copied. Wait until the copy finishes.` · `An archive job is running. Wait until it finishes.` · `A video is being exported. Wait until the export finishes.` |

## Unfinished job

| Where | Text |
| --- | --- |
| Banner | `A disk job on {disk} didn't finish ({n} of {n} steps). Continue it before you change this disk.` · a move: `({size} of {size})` · button `Continue` |
| Banner, bad record | `A disk job on {disk} didn't finish, and its record can't be read. Copy your files from this disk before you use it again.` |
| Banner, disk not known | `A disk job didn't finish, and Conqueror can't tell which disk it changed. Copy the files that you want to keep before you use a disk again.` |
| Banner, disk not connected | `A disk job didn't finish, and its disk isn't connected. Connect it to continue.` |
| Toast at the start | `A disk job didn't finish.` · button `Show` |

## Health

| Where | Text |
| --- | --- |
| Title | `Health of {disk}` |
| Level | the words of the view, then the reason of the disk |
| Replaced blocks | An SSD with 1 to 10 and no other trouble is `Healthy`: `The disk replaced {n} weak blocks with spare memory. This is normal for an SSD.` · Other disks, or more: `The disk replaced {n} bad sectors.` · With 1: `1 weak block`, `1 bad sector` |
| Facts | `Temperature` · `Life used` · `Time in use` · `Written in total` · `Bad sectors` · `Read and write errors` · `Unsafe shutdowns` · `Serial number` · `Connection` · `Size` · `Layout` |
| Values | `41 °C` · `4%` · `2,310 hours` · `Not known` |
| Layouts | `GPT` · `MBR` · `Not set up` · `Managed by the system` |
| Only the level | `Windows reports only the status of this disk.` (Linux: `The system reports only the status of this disk.`) |
| Buttons | `Read details` · `Close` |
| Work and errors | `Reading…` · `This disk doesn't give its health data.` |

## The sheets

| Action | Title | Button of the last step |
| --- | --- | --- |
| Format | `Format {part}` | `Erase and format` |
| Rename | `Rename {part}` | `Rename` |
| Letter | `Change the letter of {part}` | `Change letter` |
| Linux: mount | `Mount {part}` · `Unmount {part}` | `Mount` · `Unmount` |
| New | `New partition` | `Create` |
| Delete | `Delete {part}` | `Erase and delete` |
| Resize | `Resize {part}` | `Resize` |
| Set up | `Set up {disk}` | `Erase and set up` · blank disk: `Set up` |
| More space | `Give {part} more space` | `Move the space` |
| Clone | `Clone {disk}` | `Erase and clone` |
| Save image | `Save an image of {part}` | `Save image` |
| Restore | `Restore an image` | `Erase and restore` · to unallocated space: `Restore` |
| Continue | `Continue the disk job` | `Continue` |

### Choose

| Where | Text |
| --- | --- |
| File system | `File system` · `NTFS` `For disks that stay with Windows.` · `exFAT` `Works with Windows, macOS, Linux, cameras and TVs.` · `FAT32` `For old devices. Files can't be larger than 4 GB.` |
| Name | `Name` · `The name is too long, or it has a character that {fs} doesn't permit.` |
| Full format | `Check the whole disk for bad sectors (slower)` |
| Letter | `Letter` · `Choose for me` · `No letter` · `Without a letter, the drive doesn't show in This PC.` |
| Size | `Size` · `From {size} to {size}` · `Enter a size from {size} to {size}.` |
| Resize | `The rest becomes unallocated space.` · `It has no space after it to grow into.` |
| Delete | `Deletes the partition and erases everything on it. Its space becomes unallocated.` |
| Set up | `Makes one empty partition on the whole disk.` · `Layout` · `GPT` `For PCs of the last ten years.` · `MBR` `For older PCs and devices, up to 2 TB.` |
| More space | `Take the space from` · `{size} free` · `Add` |
| Clone | `Clone to` · `Connect a second disk to clone to.` · `Too small` · `This PC runs from it` · `Use all the space of the new disk` |
| Image | `Save to` · `Choose a place` · `Choose a place outside {part}.` · `Image` · `Choose an image` |
| Restore | `Puts the content of an image on {part} and erases what is there now.` · `Makes a partition from an image in the unallocated space.` |
| Continue | `The last job stopped before it finished. It continues from the place where it stopped, and your files stay.` |
| Label of large jobs | `Experimental` · `Back up your files first.` |
| Buttons | `Continue` · `Cancel` |

### Plan and confirm

| Where | Text |
| --- | --- |
| Plan | `Checking the disk…` · `Nothing changes yet. Windows can ask for permission.` |
| Bars | `Now` · `After` |
| Headings | `What happens` · `Checks` · `1 check passed` · `{n} checks passed` |
| Loss, partition | `Everything on {part} will be erased. It is {size} on {disk}, with {size} of files. There is no undo.` |
| Loss, disk | `Everything on {disk} ({size}) will be erased, with all its partitions: {parts}. There is no undo.` |
| Loss, safe choice | `Copy the files that you want to keep to another disk first.` |
| Loss, one seed needs a file here | `A seed on another drive needs a file here. Its content will be lost too. Bring the seed back first to keep it.` |
| Loss, more seeds | `{n} seeds on other drives need files here. Their content will be lost too. Bring the seeds back first to keep them.` |
| No loss | `Your files stay.` |
| The word | `Enter {word} to confirm. It's the end of the serial number of {disk}.` · `Enter {word} to confirm. It's the model of the disk.` |
| A check fails | `This can't start. Correct what is below, then check again.` |
| Buttons | `Back` · `Check again` · `Cancel` · `More details` · `Less details` |

### Run and end

| Where | Text |
| --- | --- |
| Phases | `Checking the disk` (the read before a move) · `Formatting` · `Copying` · `Moving` · `Checking the copy` · `Making a snapshot` · `Changing the layout` · `Working` |
| Progress | `{size} of {size}` · `{size}/s` · `About {n} min left` · `About {n} h left` · `Less than a minute left` · `Step {n} of {n}` |
| Stop, safe | `Stop waits for a safe place. You can continue later.` |
| Stop, clone | `If you stop, the new disk isn't complete.` |
| Stop, image | `If you stop, there is no image.` |
| Stop, restore | `If you stop, the partition isn't complete.` |
| No stop | `This takes a moment and can't stop halfway.` |
| Buttons | `Stop` · `Hide` · `Show` · `Done` |
| Stopping | `Stopping at a safe place…` |
| Keep the PC on | `Keep this PC on and the disk connected.` |
| Done | `{part} is formatted.` · `Renamed to "{name}".` · `The drive is now {letter}.` · `The letter is gone.` · `The partition is ready.` · `The partition is gone.` · `{part} has its new size.` · `{disk} is ready to use.` · `{part} has more space.` · `The clone is ready.` · `The image is saved.` · `The image is restored.` · `The disk job is finished.` |
| Stopped | `The job stopped. Continue it later in Disks.` · `The job stopped before it was complete.` |

### Errors

| Code | Text |
| --- | --- |
| `cancelled` | `Windows needs your permission to change a disk. Nothing changed.` |
| `identity` | `This isn't the disk that you chose. It changed or was replaced, so nothing was written. Refresh, then try again.` |
| `busy` | `Another app is using this disk. Close its files, then try again.` |
| `locked` | `A program uses this drive, or the drive is locked. Close its files or unlock it, then try again.` |
| `check` | `A check failed, so nothing changed.` |
| `denied` | `The system didn't allow the change.` |
| `unsupported` | `This disk can't do that.` |
| `io` | `The disk couldn't read or write some data. It may be failing, so copy your files from it.` |
| others | before the start: `Couldn't check the disk. Nothing changed.` · after it: `The disk job failed.` |
| a refusal of a check before the first change | the text of the check, then `Nothing changed.` |
| `protocol`, after the start | `Conqueror lost the connection to the disk job, so the result isn't known. Look at the disk before you use it.` |
| `identity`, after the start | `The disk changed or was replaced, so the job stopped. Look at the disk before you use it.` |
| `check`, after the start | `A check failed, so the job stopped. Look at the disk before you use it.` |
| `busy`, after the start | `Another app used the disk, so the job stopped. Look at the disk before you use it.` |
| `locked`, after the start | `A program uses the drive, or the drive is locked, so the job stopped. Look at the disk before you use it.` |
| `denied`, after the start | `The system didn't allow a change, so the job stopped. Look at the disk before you use it.` |
| `unsupported`, after the start | `The disk didn't accept a change, so the job stopped. Look at the disk before you use it.` |
| `io`, after the start | `The disk couldn't read or write some data, so the job stopped. It may be failing, so copy your files from it.` |
| Other codes, after the start | `The disk job failed. Look at the disk before you use it.` |
| A clone, at the end of each text after the start | `The disk that you cloned to can be empty now.` |

### Close the window during a job

| Where | Text |
| --- | --- |
| Title | `A disk job is running` |
| Body | `Conqueror can stop it at a safe place and continue later.` |
| Body, no resume | the line of Stop for that job |
| Body, no stop | `It can't stop halfway. Conqueror closes when it finishes.` |
| Buttons | `Stop and continue later` · `Stop` · `Close when it finishes` · `Keep working` |

## Steps

| Kind | Text |
| --- | --- |
| `shrink`, `extend`, `resize` | `Make {part} smaller, from {size} to {size}` · `Make {part} larger, from {size} to {size}` |
| `move` | `Move {part} by {size}, with its files` |
| `winre_disable`, `winre_enable` | `Turn off Windows recovery for the move` · `Turn on Windows recovery again` |
| `create` | `Make a partition of {size}` |
| `delete` | `Delete {part}` |
| `format` | `Format {part}` |
| `table` | `Make a new partition table` |
| `copy` | `Copy {size}` |
| `verify` | `Check the copy` |
| `label`, `letter` | `Change the name` · `Change the letter` |
| other | `{kind}` |

## Checks

The view shows the text of a check that fails or warns. The line below it is the detail of the engine, in "More details".
An unknown `id` shows the text of the engine alone.

| `id` | Name when it passes | Text when it fails or warns |
| --- | --- | --- |
| `size` | `Size` | `The size isn't possible here.` |
| `fit`, `room`, `position` | `Space` | `There isn't enough space for this.` |
| `slot` | `Partition table` | `The disk has no place for one more partition.` |
| `part`, `parts`, `type` | `Partition` | `This partition can't change in this way.` |
| `fs`, `donor_fs`, `target_fs` | `File system` | `This works only with NTFS.` |
| `unreadable` | `Unreadable areas` | `The disk has an area that can't be read.` |
| `in_use` | `No open files` | `A file is open on a partition that must move. Close the apps that use it.` |
| `move_fs` | `File systems between them` | `A partition between these two can't move, because it doesn't use NTFS.` |
| `length` | `Whole sizes` | `A partition has an uneven size. Make it a little smaller or larger first.` |
| `label` | `Name` | `The name isn't possible.` |
| `letter` | `Letter` | `Another drive uses this letter.` |
| `bitlocker` | `BitLocker` | `BitLocker protects this drive. Unlock it or turn BitLocker off first.` |
| `system`, `windows` | `Not the running Windows` | `Windows runs from this partition.` |
| `boot_esp`, `esp` | `Not a start partition` | `This PC starts from this partition.` |
| `msr`, `recovery` | `Not a system partition` | `Windows needs this partition.` |
| `winre` | `Windows recovery` | `Windows recovery is on this partition. It's off during the move.` |
| `moving` | `No unfinished job` | `A job on this partition didn't finish. Continue it first.` |
| `pagefile`, `pagefile_sys`, `swapfile`, `blocker_pagefile` | `Page file` | `Windows keeps its page file on this drive. Move it to another drive in the Windows settings, then restart.` |
| `hibernation`, `blocker_hibernation` | `Hibernation` | `The hibernation file is in the way. Turn off hibernation, then try again.` |
| `blocker_shadow` | `Restore points` | `Restore points are in the way. Delete them in System Protection, then try again.` |
| `blocker_other`, `shrink_offline` | `Files that can't move` | `A file that can't move is in the way, so the partition can't get smaller.` |
| `shrink`, `donor_room` | `Room to shrink` | `The partition can't get that small.` |
| `extend`, `grow` | `Room to grow` | `The partition can't get that large.` |
| `volume` | `Drive` | `The drive isn't ready. Close the files that are open on it.` |
| `flags` | `Partition details` | `Windows can't read the details of this partition.` |
| `same_disk` | `Two different disks` | `Choose a different disk.` |
| `sector_size` | `Sector size` | `The two disks have different sector sizes.` |
| `source` | `Source` | `The source can't be read.` |
| `commit` | `Order of the writes` | `The new partition shows up only after the copy is complete.` |
| `out_on_source` | `Place of the image` | `The image can't be on the partition that it copies.` |
| `dest_space` | `Space for the image` | `There isn't enough space for the image.` |
| `base`, `chain` | `Image` | `Parts of this image are missing or damaged.` |
| `guid` | `Identity` | `A copy of this disk is already connected.` |
| `style` | `Layout` | `The layout of the disk doesn't permit this.` |
| `contents` | `Content` | `The disk is part of a group that the system manages.` |
| `battery`, `power` | `Power` | `The battery is low. Connect the charger first.` |
| `full` | `Bad sectors` | `Windows can't check this type of disk for bad sectors. Turn off that option.` |
| `mounted`, `busy` | `Not in use` | `Another app is using this drive. Close its files first.` |
| `identity`, `serial` | `Identity` | `The disk doesn't have a clear identity.` |

## Other texts of the sheets

Toasts and announcements:

| When | Text |
|---|---|
| A command needs a selection | `Select a disk first.` |
| The drive of a command isn't in the list | `Couldn't find {drive} in Disks.` |
| `:disks continue` without a job | `No disk job is unfinished.` |
| The journal is damaged | `The record of the job can't be read.` |
| The disk of the job isn't here | `Connect the disk of the unfinished job first.` |
| The job didn't start | `The disk job didn't start. Nothing changed.` |
| The user refused the permission | `The system needs your permission to change a disk. Nothing changed.` |
| A rename ended | `Renamed to "{name}".` or `The name is gone.` |
| A mount ended (Linux) | `{drive} is mounted.` or `{drive} is unmounted.` |
| The plan is ready (screen reader) | `Check the plan, then confirm.` |
| A job stopped or failed halfway | `Finished before it stopped: {step}` |

Choose:

| Place | Text |
|---|---|
| Plan note on Linux and macOS | `Nothing changes yet. The system can ask for your password.` |
| Size slider | `Space to add`, `Left and Right change the size.` |
| File system ext4 | `For disks that stay with Linux.` |
| Letter | `Choose the letter for me` |
| Mount (Linux) | `Mount it, so it shows in the sidebar`, `Makes the files of this partition available.`, `The files aren't available until you mount it again.` |
| More space | `Only empty space moves. Your files stay, but some of them move to a new place on the disk.` |
| A drive that can't give space | `No space to give`, `A job on it didn't finish` |
| Clone | `Choose the disk to clone to.`, and `Can't be a clone` on a disk that isn't possible |
| Image | `Choose a place for the image.`, `Name of the image`, `Enter a name for the image.`, `No place yet`, `No image yet` |

Steps in the words of the view, when it knows the names:

| Step | Text |
|---|---|
| Rename | `Change the name to "{name}"`, `Remove the name` |
| Letter | `Change the letter to {letter}:. Shortcuts and apps that use the old letter can't find it.`, `Remove the letter. Apps can't find files on this drive after that.` |
| New, set up | `Make a partition of {size} and format it as {fs}`, `Make a new partition table and one partition with {fs}` |
| Image | `Copy the content of {drive} to "{image}"`, `Copy the content of the image to the partition` |
| Clone | `Copy all partitions to the new disk` |
| More space | `Move {size} of empty space`, `Continue the move` |
| Loss, when the used space isn't known | `Everything on {drive} ({size}) will be erased. There is no undo.` |
