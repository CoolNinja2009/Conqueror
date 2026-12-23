#!/bin/bash
# disks_guest.sh <build folder> [test_disks.sh arguments]: runs test_disks.sh as root in a small guest system, without root on this PC.
#
# The guest is a qemu machine in a rootless podman container. Its disks are files that this script makes, so no disk of this PC is
# in reach. The first run downloads Arch Linux packages for the container (about 2 GB). CPU emulation is slow: allow 15 minutes.
#   DISKS_WORK=<folder>   the work folder (default: ~/.cache/conqueror-disks-guest)
#   DISKS_IMAGE=<name>    the name of the container image (default: conqueror-disks-guest)
# "podman rmi conqueror-disks-guest" and a delete of the work folder remove everything.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
build=$(cd "${1:?the build folder}" && pwd); shift
work=${DISKS_WORK:-$HOME/.cache/conqueror-disks-guest}
image=${DISKS_IMAGE:-conqueror-disks-guest}
mkdir -p "$work/share"

if ! podman image exists "$image"; then
    mkdir -p "$work/image"
    cat > "$work/image/init.service" <<'U'
[Unit]
Description=The disk tests of Conqueror
After=multi-user.target udisks2.service dbus.service
[Service]
Type=oneshot
ExecStart=/bin/bash /usr/local/bin/guest-run
StandardOutput=tty
StandardError=tty
TTYPath=/dev/ttyS0
ExecStopPost=/usr/bin/systemctl poweroff --force --force
[Install]
WantedBy=multi-user.target
U
    cat > "$work/image/guest-run" <<'U'
#!/bin/bash
mkdir -p /share
mount -t 9p -o trans=virtio,version=9p2000.L,msize=262144 share /share || exit 1
cd /share
bash /share/run.sh > /share/out.log 2>&1
echo $? > /share/rc
sync
U
    cat > "$work/image/Containerfile" <<'U'
FROM docker.io/library/archlinux:latest
RUN pacman -Syu --noconfirm --needed udisks2 udisks2-btrfs dosfstools ntfs-3g ntfsprogs exfatprogs btrfs-progs e2fsprogs xfsprogs partclone cryptsetup \
        lvm2 mdadm polkit dbus python-gobject qemu-system-x86 linux mkinitcpio && pacman -Scc --noconfirm
RUN useradd -m tester && systemctl enable udisks2.service && systemctl mask systemd-firstboot.service systemd-networkd-wait-online.service && systemd-machine-id-setup
COPY init.service /etc/systemd/system/disks-test.service
COPY guest-run /usr/local/bin/guest-run
RUN systemctl enable disks-test.service
RUN k=$(ls /usr/lib/modules | head -1) && printf 'MODULES=(virtio_pci virtio_blk ext4)\nHOOKS=(base)\nCOMPRESSION="cat"\n' > /etc/mkinitcpio-guest.conf && \
    mkinitcpio -k $k -c /etc/mkinitcpio-guest.conf -g /initrd-guest && cp /usr/lib/modules/$k/vmlinuz /vmlinuz-guest
U
    podman build -t "$image" "$work/image"
fi

if [ ! -f "$work/root.img" ]; then
    podman run --rm -v "$work:/work" "$image" bash -ec '
        mkdir /r; tar -C / --one-file-system --exclude=./r --exclude=./work --exclude=./initrd-guest --exclude=./vmlinuz-guest --exclude=./proc --exclude=./sys --exclude=./dev \
            --exclude=./usr/share/qemu --exclude="./usr/bin/qemu*" --exclude=./run -cf - . | tar -C /r -xf -
        mkdir -p /r/proc /r/sys /r/dev /r/run; : > /r/etc/resolv.conf; : > /r/etc/fstab; rm -f /r/etc/hostname
        truncate -s 5G /work/root.tmp; mkfs.ext4 -q -d /r /work/root.tmp; mv /work/root.tmp /work/root.img'
fi

rm -rf -- "${work:?}/share"; mkdir -p "$work/share/bin"
cp "$here/test_disks.sh" "$here/test_disks_admin.py" "$work/share/"
for f in test_linux_disks ConquerorAdmin; do cp "$build/bin/$f" "$work/share/bin/"; done
printf 'export CONQUEROR_BIN=/share/bin DISKS_GUEST=1\nexec bash /share/test_disks.sh %s\n' "$*" > "$work/share/run.sh"
truncate -s 64M "$work/nvme.img" "$work/sata.img"        # only for the health values
podman run --rm -v "$work:/work" "$image" timeout "${DISKS_TIMEOUT:-3000}" qemu-system-x86_64 -accel tcg,thread=multi -cpu max -smp 4 -m 2048 \
    -kernel /vmlinuz-guest -initrd /initrd-guest -append "root=/dev/vda rw console=ttyS0 quiet systemd.show_status=0 mitigations=off no_timer_check tsc=reliable panic=1" \
    -drive file=/work/root.img,if=none,id=root,format=raw,snapshot=on -device virtio-blk-pci,drive=root,serial=GUESTROOT \
    -drive file=/work/nvme.img,if=none,id=nv,format=raw,snapshot=on -device nvme,drive=nv,serial=GUESTNVME \
    -device ich9-ahci,id=ahci -drive file=/work/sata.img,if=none,id=sa,format=raw,snapshot=on -device ide-hd,bus=ahci.0,drive=sa,serial=GUESTSATA \
    -virtfs local,path=/work/share,mount_tag=share,security_model=none -nographic -no-reboot -net none > "$work/console.log" 2>&1 || true
[ -f "$work/share/rc" ] || { tail -40 "$work/console.log"; echo "the guest gave no result"; exit 1; }
cat "$work/share/out.log"
exit "$(cat "$work/share/rc")"
