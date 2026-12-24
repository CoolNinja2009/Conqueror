#!/bin/sh
# test-pc.sh <image> <grub.cfg> <output folder>: tests the rescue system on a partition of a PC (rescue_menu, feature 232). It makes
# <output folder>/pc.img: an empty EFI system partition and a FAT32 partition CQRESCUE with the files that rescue_menu copies.
# Then test.sh starts it with Secure Boot and checks that no byte of the disk changed.
# <grub.cfg> is a file of write/rescue_menu.rs: CQR_CFG_OUT=<file> with the test adds_and_removes_and_windows_stays_first
# writes one. The firmware starts the path for removable media of the partition, as the start entry of rescue_menu does.
# It needs the images conqueror-rescue-tools (of build.sh) and conqueror-rescue-test (of test.sh).
set -e
[ $# -ge 3 ] || { sed -n 2,7p "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd); img=$(realpath "$1"); cfg=$(realpath "$2"); mkdir -p "$3"; out=$(cd "$3" && pwd)
PODMAN=${PODMAN:-podman}
part=5e0c0000-1111-4222-8333-944445555666
cp "$cfg" "$out/grub.in"
$PODMAN run --rm --network=none -v "$img:/image.img:ro" -v "$out:/out" localhost/conqueror-rescue-tools sh -ec "
    export MTOOLS_SKIP_CHECK=1
    mkdir /tmp/t; cd /tmp/t; mcopy -s -i /image.img@@2M ::/EFI ::/live .
    rm live/conqueror-rescue-*; : > live/conqueror-rescue-$part
    mkdir -p boot/grub; sed 's/[0-9a-f]\{8\}-[0-9a-f]\{4\}-[0-9a-f]\{4\}-[0-9a-f]\{4\}-[0-9a-f]\{12\}/$part/g' /out/grub.in > boot/grub/grub.cfg
    mib=\$(( \$(du -sm . | cut -f1) + 64 ))
    truncate -s \$((mib + 104))M /out/pc.img
    printf 'label: gpt\nstart=2048, size=204800, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B\nstart=206848, size=%s, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, uuid=$part\n' \$((mib * 2048)) | sfdisk -q /out/pc.img
    mkfs.fat -F 32 --offset 2048 /out/pc.img 102400 > /dev/null
    mkfs.fat -F 32 -n CQRESCUE --offset 206848 /out/pc.img \$((mib * 1024)) > /dev/null
    mcopy -s -i /out/pc.img@@101M EFI boot live ::/"
sh "$here/test.sh" "$out/pc.img" "$out/run" secureboot
