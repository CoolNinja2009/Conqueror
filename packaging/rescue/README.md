# Conqueror rescue stick

This folder makes `conqueror-rescue-x86_64.img`, a raw disk image of about 700 MB. A user writes it to a USB stick. A PC starts from the
stick into a small Debian 13 (trixie) system that shows Conqueror with the Disks view. There the user can copy and restore the disk that
Windows starts from, because Windows does not run at that time. This is feature 196 of `docs/plans/m24-disk-suite.md`.

## Build

You need podman (without root is sufficient). The build makes no loop device and no mount.

1. Make the Conqueror package for Debian. Use `packaging/linux/` or `make-deb.sh` (same parent folder as `packaging/linux/all.sh`).
2. Run `sh packaging/rescue/build.sh <conqueror.deb> <work folder>`.

The image and its SHA-256 are in the work folder, with `conqueror-rescue-x86_64.packages.tsv`. The build downloads only the Debian image
`debian:trixie-slim` and packages from the Debian archive. It needs about 4 GB of free space for podman and the work folder, and the test needs about 2 GB more.

`make-deb.sh <parent folder> <output folder>` builds in a container without a network. It needs the sources that `packaging/linux/all.sh`
puts in the parent folder: `deps`, `downloads`, `tools` (Rust and ravager), `cargo-home` and `Ravager`. Set `CQR_DEB_MOUNTS` to add `-v`
options of podman when a folder is in a different place. The package needs the glibc of Debian 13, so it is only for the stick.

`CQR_BASE` names another base image of Debian 13, for example the one of `make-base.sh`, which takes all files from the Arch and
Debian servers. `CQR_SMALL=1` is for a small disk:
the system is made in one container and not as an image (`steps.sh`).

`PODMAN` can name a command with options, for example other storage folders.

## Write the stick

Write the image to the full stick, not to a partition. **The write erases the stick.** On Linux use
`dd if=conqueror-rescue-x86_64.img of=/dev/sdX bs=4M conv=fsync`. On Windows use a program that writes raw images.

## What is in the image

| Part | Content |
|---|---|
| Partition table | GPT |
| Partition 1, 1 MiB | BIOS start partition: GRUB for legacy BIOS |
| Partition 2, FAT32 `CQRESCUE` | The EFI system partition: shim, GRUB, kernel, initramfs, `live/filesystem.squashfs`, `LICENSES.txt`, `PACKAGES.tsv` |

- **Secure Boot.** shim of Debian (signed by Microsoft), GRUB and kernel of Debian (signed by Debian). No own keys.
- **System.** The squashfs is read-only. Changes go to RAM and are lost at power off. When the PC has sufficient RAM, the system copies
  itself to RAM, and the user can remove the stick. The start menu can keep the stick in use.
- **Session.** One user `rescue` without a password, the compositor labwc, and Conqueror. The polkit rule gives this user all rights.
- **Disk programs.** udisks2, partclone, ntfs-3g, exfatprogs, dosfstools, e2fsprogs, btrfs-progs, xfsprogs, smartmontools, nvme-cli,
  cryptsetup, fdisk, gdisk.
- **Network.** NetworkManager, with firmware of non-free-firmware. There is no SSH server and no telemetry.
- **RAID, LVM, iSCSI and network folders.** mdadm, lvm2, thin-provisioning-tools, open-iscsi, cifs-utils, nfs-common, sshfs.

## Use

- The start menu has: the normal start, safe graphics (when the screen stays black), "keep the stick in the PC", firmware settings,
  restart and power off.
- Press **F12** or **Ctrl+Alt+Delete** for the menu of the session: network (Wi-Fi), terminal, restart and power off.
- The power button also powers the PC off. When you close Conqueror, a menu shows.
- **Network folder** in the session menu connects a Windows share (SMB), an NFS folder or an SSH folder below `/media`. The mount
  programs ask for the password themselves, so it is in no file and in no list of processes.
- **Drivers.** Make a folder `drivers` on the stick and put Debian packages (`.deb`) or kernel modules (`.ko`) into it. At the start
  the system shows the files and asks. Only `y` loads them. With Secure Boot the kernel refuses a module without a signature.
- For a different keyboard layout, press `e` in the start menu and add `cqr.keymap=de` (or a different code) to the `linux` line.

## Without a stick: the start menu of the PC

On Windows, **Disks > Tools > Rescue on this PC** (`:disks rescuemenu`) takes the files of a rescue stick. It copies the kernel and the
system to `C:\ConquerorRescue`, which only administrators can change, and the start programs to the EFI system partition. The new start
entry goes to the end of the start order, so the PC starts Windows as before. It refuses a drive with BitLocker and a PC in BIOS mode.
The same sheet removes all of it.

## Safety of the internal disks

The system does not change a disk at start. It uses these means:

- The initramfs opens only the partition of the stick, by its partition ID, and read-only (`rootfs/etc/initramfs-tools/scripts/rescue`).
- No swap and no resume: `noresume`, `systemd.swap=0`, `systemd.gpt_auto=0`, and the GPT generator of systemd is masked.
- A system on the disk of the PC opens only the Windows partition. It makes the device read-only, then mounts it, and lets it go
  after the copy to RAM. With too little memory the partition stays mounted, and Conqueror then writes nothing to that disk.
- No automatic mount and no automatic start of RAID or LVM. The initramfs has no RAID, LVM or iSCSI programs. The timers for trim and ext4 checks are masked.
- No suspend and no hibernate. The image has no `fallback.efi`, so shim writes no start entry into the PC.

A disk changes only when the user tells Conqueror to change it.

## Test

`sh packaging/rescue/test-pc.sh <image> <grub.cfg> <output folder>` tests the start from `C:\ConquerorRescue` in qemu: see the first lines
of the script.

`sh packaging/rescue/test-scripts.sh` tests the scripts for network folders and drivers without a container.

`sh packaging/rescue/test.sh <image> <output folder> [secureboot] [uefi] [bios]` starts a copy of the image in qemu in a container. It
needs no qemu on the PC. It makes a GPT disk (with NTFS, ext4 and a swap partition) and an MBR disk with NTFS. It then checks:

- the report of the system: firmware, Secure Boot state, no swap, no mounted disk, one Conqueror process, rights of the user;
- after power off by the power button, that the stick and both test disks are byte-for-byte the same as before.

The report comes through a virtio port that only the test machine has (`rootfs/usr/local/bin/rescue-report`). The test saves a picture of
the screen (`screen.png`). **Look at the picture**: it must show the Disks view with the three disks. The report tells only that the
window is there. Without `/dev/kvm` one start takes about 10 minutes. `test.py` has a second control socket
(`/tmp/qmp-hand.sock`) to send keys to a start that fails.

## Limits

- Only x86_64.
- Not tested yet: an image with these packages, a start from `C:\ConquerorRescue`, and a real driver.

## Licenses and sources

`LICENSES.txt` on the stick tells where the source of each Debian package is. The license files are in `/usr/share/doc` of the system.
**If you give the image to other persons, also give them the source of Conqueror and of the GPL packages.** This is a condition of the
AGPL and the GPL.
