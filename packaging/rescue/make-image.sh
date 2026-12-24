#!/bin/sh
# make-image.sh <commit>: runs in the tools container. From /out/filesystem.squashfs, vmlinuz, initrd.img and packages.tsv it makes
# /out/conqueror-rescue-x86_64.img: GPT, a BIOS boot partition of 1 MiB and one EFI system partition (FAT32).
set -e
commit=$1; cd /out; img=conqueror-rescue-x86_64.img
part=$(cat /proc/sys/kernel/random/uuid)
tree=/tmp/esp; mkdir -p "$tree/EFI/BOOT" "$tree/boot/grub/i386-pc" "$tree/live"

# UEFI: shim of Debian (signed by Microsoft), then GRUB of Debian for removable media (signed by Debian). No fallback.efi:
# it writes start entries into the memory of the PC.
cp /usr/lib/shim/shimx64.efi.signed "$tree/EFI/BOOT/BOOTX64.EFI"
cp /usr/lib/grub/x86_64-efi-signed/gcdx64.efi.signed "$tree/EFI/BOOT/grubx64.efi"
cp /usr/lib/shim/mmx64.efi.signed "$tree/EFI/BOOT/mmx64.efi"
# For the start over the network (Conqueror reads it from the image): the GRUB of Debian that takes its files from the network.
mkdir -p "$tree/netboot"; cp /usr/lib/grub/x86_64-efi-signed/grubnetx64.efi.signed "$tree/netboot/grubnetx64.efi"
sed "s/@PART@/$part/g" /rescue/grub.cfg > "$tree/boot/grub/grub.cfg"
cp /usr/lib/grub/i386-pc/*.mod /usr/lib/grub/i386-pc/*.lst "$tree/boot/grub/i386-pc/"
: > "$tree/live/conqueror-rescue-$part"

cat > "$tree/LICENSES.txt" <<END
Conqueror rescue system, built from Conqueror commit $commit.

This stick has programs of other projects, unchanged, from the Debian 13 (trixie) archive: the Linux kernel, GRUB, shim and the
packages in PACKAGES.tsv (package, version, source package, source version). Firmware from non-free-firmware has its own licenses.

The license of each package is in the system, in /usr/share/doc/<package>/copyright.
The source of each package: https://snapshot.debian.org/package/<source package>/<source version>/
or "apt-get source <source package>=<source version>" with the Debian source archive.

Conqueror is under the AGPL-3.0-or-later. Its license and the licenses of its libraries are in /usr/share/doc/conqueror.
A person who gives this stick or its image to other persons must also give them the source of Conqueror and of the GPL packages.
END
cp packages.tsv "$tree/PACKAGES.tsv"
mv vmlinuz initrd.img filesystem.squashfs "$tree/live/"

# sizes in sectors of 512 bytes; 2048 sectors are 1 MiB
used=$(du -sb "$tree" | cut -f1)
esp=$(( (used + used / 50 + 48 * 1048576) / 1048576 ))
rm -f "$img"; truncate -s "$((esp + 4))M" "$img"
sfdisk -q "$img" <<END
label: gpt
start=2048, size=2048, type=21686148-6449-6E6F-744E-656564454649, name="BIOS start"
start=4096, size=$((esp * 2048)), type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, uuid=$part, name="CQRESCUE"
END
mkfs.fat -F 32 -n CQRESCUE --offset 4096 "$img" $((esp * 1024)) > /dev/null
export MTOOLS_SKIP_CHECK=1
mcopy -s -i "$img@@2M" "$tree"/* ::/

# BIOS start: boot.img in the protective MBR, core.img in the BIOS start partition. This does the work of grub-bios-setup on a file.
grub-mkimage -O i386-pc -o /tmp/core.img -p '(,gpt2)/boot/grub' biosdisk part_gpt fat search normal
python3 - "$img" /usr/lib/grub/i386-pc/boot.img /tmp/core.img <<'END'
import struct, sys
img, boot, core = sys.argv[1], open(sys.argv[2], "rb").read(), bytearray(open(sys.argv[3], "rb").read())
if len(core) > 1048576: sys.exit("core.img is larger than the BIOS start partition")
code = bytearray(boot[:440])
struct.pack_into("<Q", code, 0x5C, 2048)        # the first sector of core.img
code[0x66:0x68] = b"\x90\x90"                   # trust the drive number of the BIOS
struct.pack_into("<Q", core, 500, 2049)         # the block list of the first sector: where the rest of core.img is
with open(img, "r+b") as f:
    f.write(code)
    f.seek(2048 * 512); f.write(core)
END
