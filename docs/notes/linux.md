# Conqueror on Linux

Conqueror for Linux has the features of the Windows version, with the exceptions in the list below. It runs in X11 and in Wayland.
It needs a Vulkan driver (Mesa has one for each common card, and `lavapipe` for a computer without one) and glibc 2.34 or later.

| System | Package |
|---|---|
| Debian 12 and 13, Ubuntu 22.04 and later, Linux Mint | `conqueror_<version>_amd64.deb` |
| Fedora, openSUSE, Rocky Linux 9 | `conqueror-<version>-1.x86_64.rpm` |
| Arch Linux | `conqueror-<version>-1-x86_64.pkg.tar.zst` |
| Void, Gentoo and other systems with glibc | `conqueror-<version>-linux-x86_64.tar.gz`, or the AppImage |
| Alpine Linux (musl) | `conqueror-<version>-linux-x86_64-musl.tar.gz` |

The same packages are there for arm64 (`arm64`, `aarch64`), but not for Alpine. For the `.tar.gz`, unpack the file where the program
stays, and run `install.sh` in the folder. It needs `libvulkan` and, in X11, `libX11`, `libXext`, `libXcursor`, `libXi`, `libXrandr` and
`libXfixes`. A desktop has them. `install.sh` adds the menu entry and the command `conqueror`. `install.sh remove` removes them.
The other packages install the command `conqueror [folder or file]`.

Some features use a program or a library of the system. Without it, only that feature is missing, and a message names it.

| Feature | Program or library |
|---|---|
| Conqueror Player | `libmpv.so.2` (mpv 0.35 or later). Ubuntu 22.04 and Rocky Linux 9 do not have it. There, Play uses the program `mpv` |
| Video editor, posters | `ffmpeg` and `ffprobe` |
| Git | `git` |
| Downloads | `aria2c`, `yt-dlp` |
| Change files as administrator | `pkexec` (not in the AppImage) |
| Disk manager: format, label, mount, create, delete, resize, repair | `udisks2`, and the tools of each file system: `e2fsprogs`, `dosfstools`, `exfatprogs`, `btrfs-progs`, `xfsprogs`, `f2fs-tools`, `ntfs-3g` |
| Disk manager: clone, restore and compare | `pkexec` (not in the AppImage), and `e2fsprogs` for an ext file system that becomes larger |
| Disk manager: clone of the system disk, and restore of an old backup | `partclone`, `sfdisk` (in `util-linux` or `fdisk`) and `pkexec` |
| Use a large copy right away | `fuse3` (`fusermount3`) and `/dev/fuse`. Without them, the copy is an ordinary copy |
| Saved passwords | a Secret Service, for example GNOME Keyring (tested) or KDE Wallet (not tested) |

Differences from Windows:

- There are no preview handlers of other programs, no shell menu, no previous versions, no cloud marks and no VLC.
- The Open and Save dialogs of other apps stay as they are.
- Properties shows the permissions, and "Open with" is a sheet of Conqueror.
- Windows shares (`smb://`) and phones through MTP: mount them with the system. Then they are in the sidebar. SFTP, FTP, WebDAV, S3 and
  ADB are the same as on Windows.
- A hidden item has a dot before its name. A delete goes to the trash of the desktop.
- The disk manager does not move partitions. Its bar shows the disks of a RAID, an LVM group and a btrfs with more than one disk only for reading. "RAID and volumes" (`:disks volumes`) changes them, with `mdadm`, `lvm2`, `btrfs-progs` or the ZFS tools.
  Linux possibly cannot mount an NTFS partition after a new size, until Windows examined it at its next start.
- Orca and other screen readers read the window through AT-SPI.

The settings are in `~/.local/state/conqueror`, and `CONQUEROR_STATE_DIR` changes the folder. The full list of decisions, tests and gaps
is in [the Linux log](linux-log.md).

To build it, you need GCC or Clang, CMake 3.24 or later, Ninja, Python 3, Cargo, Go and the development files of X11 and Wayland that
SDL 3 uses. `packaging/linux/Containerfile` has the list for Ubuntu.

```sh
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C build-linux
ctest --test-dir build-linux -j 8 --output-on-failure
build-linux/bin/Conqueror ~/Documents
```

`packaging/linux/all.sh <parent folder> <output folder>` makes all packages in containers (podman). `tools/linux/test_distros.sh` installs
each package on its systems, makes a picture of the window and removes the package.
