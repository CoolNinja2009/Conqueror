#!/bin/sh
# test-pc.sh <image> <grub.cfg> <output folder>: tests the rescue system on the disk of a PC (rescue_menu, feature 232). It makes
# <output folder>/pc.img: an EFI system partition with the start programs and <grub.cfg>, and an NTFS partition with
# \ConquerorRescue. Then test.sh starts it with Secure Boot and checks that no byte of the disk changed.
# <grub.cfg> is a file of write/rescue_menu.rs: CQR_CFG_OUT=<file> with the test adds_and_removes_and_windows_stays_first
# writes one. Without /dev/kvm the start programs are at the path for removable media, in place of a start entry.
# It needs the images conqueror-rescue-tools (of build.sh) and conqueror-rescue-test (of test.sh), and /dev/fuse.
set -e
[ $# -ge 3 ] || { sed -n 2,7p "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd); img=$(realpath "$1"); cfg=$(realpath "$2"); mkdir -p "$3"; out=$(cd "$3" && pwd)
PODMAN=${PODMAN:-podman}
win=5e0c0000-1111-4222-8333-944445555666
sed "s/cqr.host=[0-9a-fA-F-]*/cqr.host=$win/" "$cfg" > "$out/grub.cfg"
grep -q "cqr.host=$win" "$out/grub.cfg"
# the files of the stick, and the two empty partitions
$PODMAN run --rm --network=none -v "$img:/image.img:ro" -v "$out:/out" localhost/conqueror-rescue-tools sh -ec '
    export MTOOLS_SKIP_CHECK=1
    mkdir /out/live /out/efi
    mcopy -i /image.img@@2M "::/live/*" /out/live/
    mcopy -i /image.img@@2M ::/EFI/BOOT/BOOTX64.EFI ::/EFI/BOOT/grubx64.efi ::/EFI/BOOT/mmx64.efi /out/efi/
    truncate -s 100M /out/esp.part; mkfs.fat -F 32 /out/esp.part > /dev/null
    mmd -i /out/esp.part ::/EFI ::/EFI/BOOT ::/boot ::/boot/grub
    mcopy -i /out/esp.part /out/efi/* ::/EFI/BOOT/
    id=$(ls /out/live/conqueror-rescue-*); sed -i "s/conqueror-rescue-[0-9a-f-]\{36\}/${id##*/}/" /out/grub.cfg
    mcopy -i /out/esp.part /out/grub.cfg ::/boot/grub/grub.cfg'
mib=$(( $(du -sm "$out/live" | cut -f1) + 120 ))
$PODMAN run --rm --network=none --device /dev/fuse --cap-add SYS_ADMIN -v "$out:/out" localhost/conqueror-rescue-test sh -ec "
    truncate -s ${mib}M /out/win.part; mkfs.ntfs -q -F -f /out/win.part 2> /dev/null
    mkdir /mnt/w; ntfs-3g /out/win.part /mnt/w
    mkdir -p /mnt/w/ConquerorRescue; cp -r /out/live /mnt/w/ConquerorRescue/; umount /mnt/w
    rm -rf /out/live /out/efi
    truncate -s $((mib + 104))M /out/pc.img
    printf 'label: gpt\nstart=2048, size=204800, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B\nstart=206848, size=$((mib * 2048)), type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, uuid=$win\n' | sfdisk -q /out/pc.img
    dd if=/out/esp.part of=/out/pc.img bs=1M seek=1 conv=notrunc,sparse status=none
    dd if=/out/win.part of=/out/pc.img bs=1M seek=101 conv=notrunc,sparse status=none
    rm /out/esp.part /out/win.part"
sh "$here/test.sh" "$out/pc.img" "$out/run" secureboot
