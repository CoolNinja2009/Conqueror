# Milestone 24: Disk suite

Status: plan (2026-12-23). Owner request, 2026-12-23: the disk manager must have the features of all large disk managers and cloners,
for example a cloner, a cutter for partitions and safe transfers. Milestone 23 (`m23-disk-manager.md`) is the base. This plan adds to
it and does not repeat its rules. All safety rules of its section 6 apply here too.

## 1. Decisions

| Topic | Decision | Reason |
|---|---|---|
| Order | Features that only read come first, then copies to other disks, then changes in place | A fault in a read cannot destroy data |
| Engine | One Rust program of our own, `ConquerorDisk`, for reads, copies, images, rescue, erase and tests. disk-manage stays for moves and for the clone of the running Windows | No single project has all features. The `Dev` interface of disk-manage permits a test on a file in place of a disk |
| Programs with the GPL (ddrescue, TestDisk, partclone, ntfs-3g) | Use as a reference for behavior, never as a source of code. On Linux, start them as separate programs when the user has them | Conqueror does not take GPL code into its programs |
| File systems | Use the functions of the system for format and check. Read NTFS, FAT32, exFAT and ext4 with our own readers | A reader can have a fault and lose nothing. A writer cannot |
| UI | The Disks view gets five pages: Disks, Copy, Rescue, Health, Tools. Each feature is a command in the registry | 200 buttons in one view are not usable. Ctrl+K finds each feature by name |
| Administrator rights for speed | A job can ask for administrator rights (Windows) or the password (Linux) when they make it faster: a direct read of the MFT and of the full disk past the cache, scans, speed tests and copies. One question is for the full session, and the reason is in the sheet. The Disks view opens without a question, and "Continue without" uses the slower way when there is one | The owner decided this on 2026-12-23. A question at each step would teach the user to accept without a look |
| A feature that is not ready | It does not show | A disabled row for each future feature makes the view hard to read |
| Label | Each feature that writes to a disk starts as "Experimental" | It loses the label only after the tests of section 5 on real hardware |

"Done" for one feature means: its command, its sheet, its words, its test and its row in the table of its group have the state "done".
Do not count a feature that has only a command.

## 2. The features

W: Windows. L: Linux. (L): only when the trial of step 8 in Milestone 23 passes. The stage is in section 3. "M23" means that the feature is in Milestone 23.

### A. Map and facts (reads only)

| No. | Feature | On | Stage |
|---|---|---|---|
| 1 | Map of all disks with partitions and unallocated space | W L | M23 |
| 2 | Hidden, EFI, recovery and reserved partitions with their purpose | W L | M23 |
| 3 | Facts of a disk: model, serial number, firmware, bus, sector sizes, partition style | W L | 1 |
| 4 | Facts of a partition: type, GUID, flags, first and last sector, cluster size | W L | 1 |
| 5 | Link speed of a USB, SATA or NVMe disk, with a warning for a slow port | W L | 1 |
| 6 | Alignment check for SSD and 4K disks | W L | 1 |
| 7 | Sector viewer, for reading only | W L | 1 |
| 8 | Viewer for the MBR, the GPT and the boot sector, with names for the fields | W L | 1 |
| 9 | Comparison of the main GPT with its copy | W L | 1 |
| 10 | Cluster map: used, free, system and fragmented | W L | 1 |
| 11 | The file that uses a sector, and the sectors of a file | W L | 1 |
| 12 | Capacity that the disk reports, against the capacity on its label. Only 41 and 42 can prove the real capacity | W L | 1 |
| 13 | Report of all disks as text, HTML or JSON | W L | 1 |
| 14 | Export of the partition layout to a file | W L | 1 |
| 15 | History of the layout: what changed, and when | W L | 1 |
| 16 | Message when a disk arrives, goes or becomes full | W L | 1 |
| 17 | View of RAID, LVM, Storage Spaces and dynamic disks | W L | 1 |
| 18 | View of BitLocker, LUKS and VeraCrypt partitions | W L | 1 |
| 19 | List of the programs that use a disk | W L | 1 |
| 20 | The largest files and folders of a partition (opens Tree) | W L | 1 |

### B. Health and tests

| No. | Feature | On | Stage |
|---|---|---|---|
| 21 | Health of NVMe disks | W L | M23 |
| 22 | SMART values of SATA disks, with plain words | W L | M23 |
| 23 | SMART through common USB bridges | W L | 1 |
| 24 | All SMART attributes with raw values and limits | W L | 1 |
| 25 | Temperature now, and a graph | W L | 1 |
| 26 | Written data, hours and start count | W L | 1 |
| 27 | Estimate of the remaining life of an SSD, with its uncertainty | W L | 1 |
| 28 | History of the health values for each disk | W L | 1 |
| 29 | Warning when a value becomes worse | W L | 1 |
| 30 | Short self-test of the disk | W L | 1 |
| 31 | Long self-test, with progress | W L | 1 |
| 32 | Surface scan by reads, with a map of slow and bad blocks | W L | 1 |
| 33 | Scan of a range or of one partition | W L | 1 |
| 34 | List of the files in bad blocks | W L | 1 |
| 35 | Speed test: sequential read | W L | 1 |
| 36 | Speed test: random read with queue depths | W L | 1 |
| 37 | Speed test: writes in a temporary file, never on raw sectors | W L | 1 |
| 38 | Speed over the full disk as a curve | W L | 1 |
| 39 | Response time, with the slowest reads | W L | 1 |
| 40 | Comparison of speed results over time and between disks | W L | 1 |
| 41 | Test for false capacity by files on a stick (keeps the existing files) | W L | 2 |
| 42 | Full test for false capacity (erases the stick) | W L | 5 |
| 43 | Write and read test of a new disk (erases the disk) | W L | 5 |
| 44 | Check of the file system without a change | W L | 1 |
| 45 | Repair of the file system | W L | 4 |
| 46 | Export of a health report | W L | 1 |
| 47 | Error counters of the cable (CRC), with a hint to change the cable | W L | 1 |
| 48 | Events of the system log for one disk | W L | 1 |

### C. Safe transfers of files

| No. | Feature | On | Stage |
|---|---|---|---|
| 49 | Copy with a check of each file by its hash | W L | 2 |
| 50 | Check that reads the copy from the disk and not from the cache | W L | 2 |
| 51 | Move that removes the source only after the check | W L | 2 |
| 52 | Continue after a disconnected disk or a restart | W L | 2 |
| 53 | Try again with smaller blocks after a read error | W L | 2 |
| 54 | Skip a damaged file and continue, with a list at the end | W L | 2 |
| 55 | Copy to two or more targets with one read of the source | W L | 2 |
| 56 | File with all hashes beside the copy | W L | 2 |
| 57 | Check of an older copy against its hash file | W L | 2 |
| 58 | Report of a transfer for a client or an archive (HTML, CSV) | W L | 2 |
| 59 | Limit for the speed | W L | 2 |
| 60 | Pause and continue | W L | 2 |
| 61 | Queue with an order for each disk | W L | 2 |
| 62 | Times, attributes, permissions and streams stay the same | W L | 2 |
| 63 | Sparse files and hard links stay the same | W L | 2 |
| 64 | Copy of files that a program uses (shadow copy) | W | 2 |
| 65 | Copy of a camera card with a folder for each date | W L | 2 |
| 66 | Second copy of only the changed files | W L | 2 |
| 67 | Mirror with a preview of each delete | W L | 2 |
| 68 | Check for sufficient space and for file limits (FAT32: 4 GB) before the start | W L | 2 |
| 69 | Safe removal of the disk after the copy | W L | 2 |

### D. Clone

| No. | Feature | On | Stage |
|---|---|---|---|
| 70 | Clone of a disk to another disk | W L | M23 |
| 71 | Clone of the running Windows to a new SSD | W | M23 |
| 72 | Clone of one partition | W L | 3 |
| 73 | Clone of only the used blocks | W L | 3 |
| 74 | Clone of each sector, also the unknown ones | W L | 3 |
| 75 | Clone to a smaller disk when the data fits | W L | 3 |
| 76 | Clone to a larger disk, with the new space for a chosen partition | W L | 3 |
| 77 | Change of the partition sizes in the clone, by a drag on the bar | W L | 3 |
| 78 | Choice of the partitions to clone | W L | 3 |
| 79 | Alignment for SSD during the clone | W L | 3 |
| 80 | Clone from 512-byte to 4096-byte sectors, when the file system permits it | W L | 8 |
| 81 | New disk and partition GUIDs, so both disks can stay connected | W L | 3 |
| 82 | Correction of the start files of the clone | W L | 3 |
| 83 | Comparison of the clone with its source | W L | 3 |
| 84 | Continue a stopped clone | W L | 3 |
| 85 | Second run that copies only the changed blocks | W L | 7 |
| 86 | Clone to two or more disks at the same time | W L | 3 |
| 87 | Clone of a disk with bad sectors, with a list of the losses | W L | 6 |
| 88 | Clone of an MBR disk to a GPT disk | W L | 8 |
| 89 | Guide "Move Windows to a new SSD" | W | 3 |
| 90 | Trial start of the clone in a virtual machine, with a temporary layer that takes all writes. Needs Hyper-V or VirtualBox | W L | 3 |
| 91 | Power off or eject at the end | W L | 3 |

### E. Images and backup

| No. | Feature | On | Stage |
|---|---|---|---|
| 92 | Image of a disk or a partition | W L | M23 |
| 93 | Restore of an image | W L | M23 |
| 94 | Compression with zstd, with levels | W L | 3 |
| 95 | Encryption of an image with a password (AES-256) | W L | 3 |
| 96 | Image in parts of a fixed size | W L | 3 |
| 97 | Hash for each block of an image | W L | 3 |
| 98 | Check of an image without a restore | W L | 3 |
| 99 | Image as a folder: open it and copy single files | W L | 3 |
| 100 | Restore of one partition from an image of a disk | W L | 3 |
| 101 | Restore to a smaller or a larger disk | W L | 3 |
| 102 | Image of the running system through a shadow copy | W | 3 |
| 103 | Incremental image | W L | 7 |
| 104 | Differential image | W L | 7 |
| 105 | Merge of an incremental chain | W L | 7 |
| 106 | Full image made from the chain, without a new read of the disk | W L | 7 |
| 107 | Schedule by day, week, or arrival of a disk | W L | 7 |
| 108 | Rules for the number and the age of the images | W L | 7 |
| 109 | Images on a network folder or a remote location of Conqueror | W L | 7 |
| 110 | Protection of the images against a change by other programs | W L | 7 |
| 111 | Raw image (`.img`, `.dd`) | W L | 3 |
| 112 | VHD and VHDX: write and read | W L | 3 |
| 113 | VMDK and QCOW2: read | W L | 3 |
| 114 | Conversion between image formats | W L | 3 |
| 115 | Conversion of a disk to a virtual disk for Hyper-V or VirtualBox | W L | 3 |
| 116 | Attach and detach of a virtual disk | W L | 3 |
| 117 | New virtual disk, and a change of its size | W L | 3 |
| 118 | Smaller file for a dynamic virtual disk | W L | 3 |
| 119 | Mount of an ISO file | W L | 3 |
| 120 | ISO file from a CD, a DVD or a folder | W L | 3 |
| 121 | Copy of only the MBR, the GPT or the EFI partition | W L | 3 |
| 122 | List of the changed files between two images | W L | 7 |

### F. Partitions

| No. | Feature | On | Stage |
|---|---|---|---|
| 123 | Create, delete, format, rename, letter | W L | M23 |
| 124 | Shrink and extend | W L | M23 |
| 125 | More space from another partition, with moves | W | M23 |
| 126 | Set up of a blank disk | W L | M23 |
| 127 | Cut one partition into two, and choose the files for the new one | W (L) | 4 |
| 128 | Merge of two partitions, with all files | W L | 8 |
| 129 | Move of a partition to the left or to the right | W (L) | 4 |
| 130 | Move of the recovery partition out of the way | W | 4 |
| 131 | List of planned changes: collect, change the order, and run together | W L | 4 |
| 132 | Preview of the disk after each planned change | W L | 4 |
| 133 | Copy of a partition into unallocated space | W L | 4 |
| 134 | Hide and show a partition | W L | 4 |
| 135 | Active flag on MBR disks | W L | 4 |
| 136 | Type, name and GUID of a partition | W L | 4 |
| 137 | Correction of the alignment | W L | 4 |
| 138 | Other cluster size without a format. No documented method exists, so this needs a decision first | W | 8 |
| 139 | Primary and logical partitions: conversion | W L | 8 |
| 140 | MBR to GPT with all files: `mbr2gpt` for the Windows disk, our own converter for other disks | W L | 8 |
| 141 | GPT to MBR, when the layout permits it | W L | 8 |
| 142 | FAT32 to NTFS | W | 8 |
| 143 | NTFS to FAT32 or exFAT, through a copy | W L | 8 |
| 144 | FAT32 format for more than 32 GB, also on versions of Windows that refuse it | W L | 4 |
| 145 | Format with a chosen cluster size | W L | 4 |
| 146 | Format as ext4, btrfs, XFS or F2FS | L | 4 |
| 147 | Dev Drive (ReFS) | W | 4 |
| 148 | Quick and full format | W L | 4 |
| 149 | Mount in a folder in place of a letter | W L | 4 |
| 150 | Fixed letter for a disk | W | 4 |
| 151 | Online, offline and read-only state of a disk | W L | 4 |
| 152 | Free space for the SSD (over-provisioning) | W L | 4 |
| 153 | Same layout for many sticks from a layout file | W L | 4 |
| 154 | Swap partition | L | 4 |

### G. Rescue and recovery

All features of this group read the damaged disk and write to a different disk. Only 164 to 168 change the damaged disk.

| No. | Feature | On | Stage |
|---|---|---|---|
| 155 | Rescue copy of a failing disk: good areas first, difficult areas later | W L | 6 |
| 156 | Map of the rescue, and continue at each time | W L | 6 |
| 157 | Reads in the opposite direction, and a limit for the attempts | W L | 6 |
| 158 | Pause when the disk is too hot or answers slowly | W L | 6 |
| 159 | Rescue of only the used blocks or of chosen folders first | W L | 6 |
| 160 | Search for lost partitions | W L | 6 |
| 161 | List of the files in a lost partition before a change | W L | 6 |
| 162 | Recovery of deleted files on NTFS, FAT32, exFAT and ext4. On an SSD with TRIM, the data is usually gone, and the text says so | W L | 6 |
| 163 | Recovery by file type when the file system is gone | W L | 6 |
| 164 | Write of a lost partition into the partition table | W L | 6 |
| 165 | Repair of the main GPT from its copy | W L | 6 |
| 166 | Repair of a boot sector from its copy (NTFS, FAT32, exFAT) | W L | 6 |
| 167 | Restore of a saved partition table | W L | 6 |
| 168 | Repair of the start files of Windows | W | 6 |
| 169 | State of each file (complete, partly overwritten, gone), with a preview | W L | 6 |
| 170 | Filter by type, size, date and name | W L | 6 |
| 171 | Report of all files that a bad sector damaged | W L | 6 |
| 172 | Recovery from an image, so the damaged disk can rest | W L | 6 |
| 173 | Warning before a recovery to the same disk. Conqueror refuses it | W L | 6 |
| 174 | Read-only state for a damaged disk. The text says that it is not a write blocker | W L | 6 |

### H. Erase

| No. | Feature | On | Stage |
|---|---|---|---|
| 175 | Erase of a disk with zeros or random data | W L | 5 |
| 176 | Erase of one partition | W L | 5 |
| 177 | Erase of only the free space | W L | 5 |
| 178 | Erase of files and folders, with a clear text about SSD limits | W L | 5 |
| 179 | NVMe Format and Sanitize. On Windows, from the rescue stick | W L | 5 |
| 180 | ATA Secure Erase. On Windows, from the rescue stick | W L | 5 |
| 181 | Removal of the encryption key as a fast erase | W L | 5 |
| 182 | Profiles of known standards (NIST 800-88). The name "Purge" shows only when the disk completed a purge command | W L | 5 |
| 183 | Check of the erase by samples or by a full read | W L | 5 |
| 184 | Certificate of the erase (PDF or HTML), with the method that ran | W L | 5 |
| 185 | TRIM of all free space | W L | 4 |
| 186 | Erase of several disks at the same time, each with its own confirmation | W L | 5 |
| 187 | Clean of a stick: remove all partitions and start again | W L | 4 |

### I. Start media and rescue stick

| No. | Feature | On | Stage |
|---|---|---|---|
| 188 | Write of an ISO or a raw image to a stick, with a check | W L | 5 |
| 189 | Windows install stick, with UEFI and files above 4 GB | W L | 5 |
| 190 | Linux stick with a partition for data | W L | 5 |
| 191 | Image for a Raspberry Pi, with name, user and Wi-Fi | W L | 5 |
| 192 | Stick with several ISO files | W L | 9 |
| 193 | Check of the hash or the signature of an ISO before the write | W L | 5 |
| 194 | Several sticks at the same time | W L | 5 |
| 195 | Copy of a stick to an image, without its empty end | W L | 3 |
| 196 | Conqueror rescue stick with clone, restore and erase. Recovery comes with stage 6 | W L | 3 |
| 197 | List of the start entries (UEFI), their order and a new entry | W L | 6 |
| 198 | Check that a stick can start on UEFI and on BIOS | W L | 5 |

### J. Encryption, pools and other systems

| No. | Feature | On | Stage |
|---|---|---|---|
| 199 | Unlock and lock of BitLocker | W L | 9 |
| 200 | Turn BitLocker on or off, and save the recovery key | W | 9 |
| 201 | LUKS: create, unlock, and change of the password | L | 9 |
| 202 | Read of ext4, btrfs and XFS on Windows | W | 9 |
| 203 | Read of APFS and HFS+ | W L | 9 |
| 203a | Read of 19 more file systems (`docs/notes/file-systems.md`) | W L | After 1.0.0 |
| 204 | Storage Spaces: create, extend, and exchange of a disk | W | 9 |
| 205 | mdadm RAID: create, state, and exchange of a disk | L | 9 |
| 206 | LVM: volumes, new sizes and snapshots | L | 9 |
| 207 | btrfs: subvolumes, snapshots, scrub and balance | L | 9 |
| 208 | ZFS pools: state and scrub | L | 9 |
| 209 | Dynamic disk to basic disk | W | 9 |
| 210 | iSCSI: connect and disconnect | W L | 9 |

### K. Care and speed

| No. | Feature | On | Stage |
|---|---|---|---|
| 211 | TRIM for SSD on a schedule | W L | 4 |
| 212 | Defragmentation of hard disks. Conqueror does not offer it for SSD | W L | 4 |
| 213 | Fragmentation of a partition and of a file | W L | 1 |
| 214 | Write cache of a disk: state and change | W L | 4 |
| 215 | Sleep time of a hard disk | W L | 4 |
| 216 | Compression of folders without a change for programs (CompactOS) | W | 4 |
| 217 | Move of a folder to another disk, with a link in the old place | W L | 2 |
| 218 | Move of an app or a game to another disk | W | 2 |
| 219 | Space that Windows keeps: restore points, sleep file, page file | W | 4 |
| 220 | Search for the cause of a full disk (opens Clean) | W L | 1 |

### L. Work with all features

| No. | Feature | On | Stage |
|---|---|---|---|
| 221 | Command for each feature in Ctrl+K | W L | each |
| 222 | Log of each disk job, with the exact steps | W L | 2 |
| 223 | Saved profile for a job, for example "Weekly image" | W L | 7 |
| 224 | Rules can start only jobs that erase nothing | W L | 7 |
| 225 | Message at the end of a job, also on a paired device | W L | 7 |
| 226 | Command line for clones, images and checks | W L | 7 |
| 227 | Guides: new SSD, failing disk, full C:, sale of a PC | W L | 3 |
| 228 | Practice mode on a virtual disk that Conqueror makes. It cannot show health, bad areas or erase commands of a disk | W L | 4 |
| 229 | Copy of the partition table before each change | W L | 4 |
| 230 | Estimate of the time, with the speed of the slowest disk | W L | 2 |

### M. Added after the comparison with other products

The comparison is from 2026-12-23. The numbers continue, so a number never changes its meaning.

| No. | Feature | On | Stage |
|---|---|---|---|
| 231 | Drivers for disks and networks on the rescue stick | W | 3 |
| 232 | Entry for the rescue system in the start menu of the PC, without a stick | W | 3 |
| 233 | Network folders in the rescue system | W L | 3 |
| 234 | Restore of Windows to a PC with different hardware | W | 7 |
| 235 | Backup of files and folders, with versions | W L | 7 |
| 236 | Restore of one file or one version from a backup | W L | 7 |
| 237 | Restore of only the changed blocks | W L | 7 |
| 238 | Filters for copies and backups: name, size, date | W L | 2 |
| 239 | New attempt for only the failed files | W L | 2 |
| 240 | Preview of the full list before a copy | W L | 2 |
| 241 | Rules for conflicts before the start | W L | 2 |
| 242 | Program or power action after each job. The user confirms the program one time | W L | 7 |
| 243 | Message by e-mail or webhook | W L | 7 |
| 244 | Export and import of saved jobs | W L | 7 |
| 245 | Start of a job at sign-out, at shutdown or before an update | W L | 7 |
| 246 | Read of Clonezilla images, VDI and E01 | W L | 7 |
| 247 | Start of a system image in a virtual machine | W L | 7 |
| 248 | New start code for an MBR disk | W L | 6 |
| 249 | Repair of the NTFS file table from its mirror | W L | 6 |
| 250 | Repair of the FAT tables from their copy | W L | 6 |
| 251 | Repair of ext4 from a copy of its superblock | W L | 6 |
| 252 | New boot sector without a copy, from the values of the file system | W L | 6 |
| 253 | Import and export of a ddrescue map | W L | 6 |
| 254 | Marker in the areas that a rescue could not read | W L | 6 |
| 255 | Limits for the speed and the errors of a rescue | W L | 6 |
| 256 | Quick set up: some partitions of equal or chosen size in one step | W L | 4 |
| 257 | Delete of all partitions of a disk | W L | 4 |
| 258 | Change of the serial number or the UUID of a file system | W L | 4 |
| 259 | Flags of a GPT partition | W L | 4 |
| 260 | New size for an unlocked BitLocker partition | W | 9 |
| 261 | Noise and power level of a hard disk (AAM, APM) | W L | 4 |
| 262 | Stop of the motor and park of the heads | W L | 4 |
| 263 | Hidden areas of a disk (HPA, DCO), for reading only | W L | 1 |
| 264 | Health of SAS disks and of disks behind a RAID controller | W L | 1 |
| 265 | Scan with the verify command of the disk, without a transfer of data | W L | 1 |
| 266 | Butterfly scan for the mechanics of a hard disk | W L | 1 |
| 267 | Scan with write, read and check (erases the disk) | W L | 5 |
| 268 | Persistent data for Linux systems on a stick with several ISO files | W L | 9 |
| 269 | Windows installation with saved answers | W L | 9 |
| 270 | Secure Boot for the stick with several ISO files | W L | 9 |
| 271 | Windows that starts from a USB disk | W | 9 |
| 272 | Start over the network, and one image to many PCs | W L | 9 |

Not in the plan: a "repair" that remaps bad sectors, because it destroys data and hides a failing disk, and a reset of Windows passwords.

## 3. Stages

Each stage is one release. Do not start a stage before the tests of the stage before it pass. A stage that writes to disks also needs a
review of its safety rules by a person or an agent that did not write it.

| Stage | Content | Writes to a disk |
|---|---|---|
| 1 | Facts, health, scans, speed, reports | Only temporary files |
| 2 | Safe transfers | Files, through the system |
| 3 | Clone, image, virtual disks, the first rescue stick | A target disk that the user confirms |
| 4 | Partition work, the list of planned changes, care | Changes in place |
| 5 | Erase, start media, tests that erase | Erases a disk that the user confirms |
| 6 | Rescue and recovery | The damaged disk stays read-only, except for 164 to 168 |
| 7 | Incremental images, schedules, profiles | As stage 3, without a user at the PC |
| 8 | Conversions and merge | Changes in place, the highest risk |
| 9 | Encryption, pools, other file systems, sticks with several systems, network start | Different for each feature |

Windows cannot replace the disk that it runs from. Thus a restore of the Windows disk (93, 100, 101) needs the rescue stick (196) in the same
stage. Stage 5 needs it for 179 and 180.

Stages 1 and 2 do not depend on disk-manage. They can go out while the write functions of Milestone 23 are still "Experimental".

## 4. More safety rules

These rules continue the list of Milestone 23.

11. A copy, a clone or an image is complete only after a check of the target. The UI says "Copied" and "Checked" as two different results.
12. A rescue never writes to the damaged disk. The engine opens it without write access.
13. An erase shows only the disks that are not the system disk. Each disk has its own confirmation, also in a group.
14. A job without a user at the PC (stage 7) never deletes the last good image, and never formats, erases or restores.
15. An SSD can keep old data after an erase by overwrites. The text says so and recommends 179 to 181.
16. The list of planned changes stops at the first failure. It shows what is complete and what did not start.
17. A disk with the health "Failing" permits only a rescue copy, an image and an eject. A resize or a move can be its last work.

## 5. Tests

- Each feature has a test on a file or on a virtual disk before it goes to a real disk.
- The test for a write compares the full disk before and after. Only the sectors of the plan can be different.
- Clones, images and moves get a stop at 20 random places. After the continue step, all file hashes are the same.
- For stage 6, a layer over the test file returns read errors at chosen sectors and answers slowly.
- The spare disk of the owner (Milestone 23) is for stages 3 to 6, after the tests on virtual disks pass. Its bad areas, if it has them, are
  a real test for 32, 87 and 155.

## 6. Libraries

The licenses and the dates come from crates.io (2026-12-23). The quality is not examined. Compare each reader with the system on test images first.

| Need | First choice | License |
|---|---|---|
| NTFS, read | `ntfs` 0.4.0 (last release 2023-06) | MIT or Apache-2.0 |
| ext4, read | `ext4-view` 1.0.0 | MIT or Apache-2.0 |
| exFAT, FAT32 | `exfat-fs`, `fatfs` | MIT |
| btrfs, XFS, APFS, read | `btrfs-disk`, `xfs-core`, `apfs`. All are young | MIT or Apache-2.0 |
| GPT, MBR | `gptman`, `mbrman` | MIT or Apache-2.0 |
| VHDX, VMDK, QCOW2 | `vhdx-rs`, `vmdk-core`, `imago` | MIT, Apache-2.0 |
| ISO, UDF | `hadris-iso`, `hadris-udf` (release candidates) | MIT |

The libyal libraries (LGPL-3.0) and lwext4 (GPL-2.0) are not in the plan.

## 7. Facts from the documents of Microsoft

- [ATA Secure Erase](https://learn.microsoft.com/en-us/windows-hardware/drivers/storage/security-group-commands) and
  [NVMe Format](https://learn.microsoft.com/en-us/windows-hardware/drivers/storage/stornvme-command-set-support) work only in Windows PE. The
  sources do not agree on NVMe Sanitize.
- [`mbr2gpt`](https://learn.microsoft.com/en-us/windows/deployment/mbr-to-gpt) converts only the Windows disk, with three primary partitions at
  most and no logical ones. The user must then set the PC to UEFI.
- `format` makes FAT32 up to 2 TB since [KB5083631](https://support.microsoft.com/en-us/help/5083631). Older versions stop at 32 GB.
- `convert.exe` goes from FAT32 to NTFS only. There is no way back.

## 8. Not verified yet

- The comparison did not get the pages of Macrium, and little from GNOME Disks and Rufus. Read their manuals before stages 3 and 5.
- NVMe Sanitize from a running Windows 11. Test it on a spare NVMe disk.
- Which USB bridges give SMART values on Windows (23).
- The license terms for a rescue stick with Windows PE. A Linux system on the stick is the other choice.
- 71, 82 and 168 on PCs with Secure Boot and BitLocker.
- 226 needs a decision about administrator rights for schedules without a question.
