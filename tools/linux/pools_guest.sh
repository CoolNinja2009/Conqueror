#!/bin/bash
# pools_guest.sh <ConquerorDiskWrite>: runs test_pools.py (RAID, LVM, Btrfs, folders) as root in a small guest system, without root on this PC.
#
# The guest is a qemu machine in a rootless podman container. Its four disks are files that this script makes, and their changes go away at the
# end, so no disk of this PC is in reach. The first run downloads Arch Linux packages for the container (about 500 MB, 1.4 GB on the disk).
#   POOLS_WORK=<folder>   the work folder (default: ~/.cache/conqueror-pools-guest, 0.8 GB)
# "podman rmi conqueror-pools-guest" and a delete of the work folder remove everything.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
exe=$(readlink -f "${1:?the path of ConquerorDiskWrite}")
work=${POOLS_WORK:-$HOME/.cache/conqueror-pools-guest}
image=conqueror-pools-guest
mkdir -p "$work/share"

if ! podman image exists "$image"; then
    mkdir -p "$work/image"
    cat > "$work/image/init.service" <<'U'
[Unit]
Description=The pool tests of Conqueror
After=multi-user.target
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
modprobe -a virtio_pci 9pnet_virtio 9p
for i in 1 2 3 4 5; do
    mount -t 9p -o trans=virtio,version=9p2000.L,msize=262144 share /share && break
    sleep 2
done
mountpoint -q /share || { dmesg | tail -30; ls /sys/bus/virtio/devices /sys/bus/virtio/drivers; lsmod; exit 1; }
cd /share
bash /share/run.sh > /share/out.log 2>&1
echo $? > /share/rc
sync
U
    cat > "$work/image/Containerfile" <<'U'
FROM docker.io/library/archlinux:latest
RUN pacman -Syu --noconfirm --needed btrfs-progs e2fsprogs xfsprogs lvm2 mdadm python qemu-system-x86 linux mkinitcpio && pacman -Scc --noconfirm
RUN systemctl mask systemd-firstboot.service systemd-networkd-wait-online.service systemd-resolved.service && systemd-machine-id-setup
COPY init.service /etc/systemd/system/pools-test.service
COPY guest-run /usr/local/bin/guest-run
RUN systemctl enable pools-test.service
RUN k=$(ls /usr/lib/modules | head -1) && printf 'MODULES=(virtio_pci virtio_blk ext4)\nHOOKS=(base)\nCOMPRESSION="cat"\n' > /etc/mkinitcpio-guest.conf && \
    mkinitcpio -k $k -c /etc/mkinitcpio-guest.conf -g /initrd-guest && cp /usr/lib/modules/$k/vmlinuz /vmlinuz-guest
U
    podman build -t "$image" "$work/image"
fi

if [ ! -f "$work/root.img" ]; then
    podman run --rm -v "$work:/work" "$image" bash -ec '
        mkdir /r; m="./usr/lib/modules/*/kernel"
        tar -C / --one-file-system --exclude=./r --exclude=./work --exclude=./initrd-guest --exclude=./vmlinuz-guest --exclude=./proc --exclude=./sys --exclude=./dev --exclude=./run \
            --exclude=./usr/share/qemu --exclude="./usr/bin/qemu*" --exclude=./usr/share/man --exclude=./usr/share/doc --exclude=./usr/share/locale --exclude=./usr/include --exclude=./usr/lib/firmware \
            --exclude="$m/drivers/gpu" --exclude="$m/drivers/net" --exclude="$m/drivers/media" --exclude="$m/sound" --exclude=./var/cache --exclude=./var/lib/pacman -cf - . | tar -C /r -xf -
        mkdir -p /r/proc /r/sys /r/dev /r/run /r/var/cache; : > /r/etc/resolv.conf; : > /r/etc/fstab; rm -f /r/etc/hostname
        truncate -s 2G /work/root.tmp; mkfs.ext4 -q -d /r /work/root.tmp; mv /work/root.tmp /work/root.img'
fi

rm -rf -- "${work:?}/share"; mkdir -p "$work/share"
cp "$here/test_pools.py" "$exe" "$work/share/"
printf 'exec python3 /share/test_pools.py /share/%s\n' "$(basename "$exe")" > "$work/share/run.sh"
args=()
for i in 1 2 3 4; do
    truncate -s 1G "$work/pool$i.img"
    args+=(-drive "file=/work/pool$i.img,if=none,id=p$i,format=raw,snapshot=on" -device "virtio-blk-pci,drive=p$i,serial=POOL$i")
done
podman run --rm -v "$work:/work" "$image" timeout "${POOLS_TIMEOUT:-2400}" qemu-system-x86_64 -accel tcg,thread=multi -cpu max -smp 2 -m 1536 \
    -kernel /vmlinuz-guest -initrd /initrd-guest -append "root=/dev/vda rw console=ttyS0 quiet systemd.show_status=0 mitigations=off no_timer_check tsc=reliable panic=1" \
    -drive file=/work/root.img,if=none,id=root,format=raw,snapshot=on -device virtio-blk-pci,drive=root,serial=POOLROOT "${args[@]}" \
    -virtfs local,path=/work/share,mount_tag=share,security_model=none -nographic -no-reboot -net none > "$work/console.log" 2>&1 || true
[ -f "$work/share/rc" ] || { tail -40 "$work/console.log"; echo "the guest gave no result"; exit 1; }
cat "$work/share/out.log"
exit "$(cat "$work/share/rc")"
