#!/bin/bash
# vm_setup.sh: prepares the Arch VM for the Linux build of Conqueror. tools/linux/prepare.ps1 starts it, one time.
# It asks for the sudo password. After it, the build needs no administrator rights.
set -u
want="base-devel git cmake ninja clang python python-pillow python-fonttools rsync zip unzip
podman passt fuse-overlayfs dpkg rpm-tools squashfs-tools desktop-file-utils appstream
vulkan-swrast vulkan-tools vulkan-headers vulkan-icd-loader mesa libx11 libxext libxcursor libxi libxrandr libxss libxtst libxfixes
wayland wayland-protocols libxkbcommon libdecor alsa-lib libpulse libpipewire
xorg-server-xvfb xorg-xauth xorg-xwayland weston xdotool xclip wl-clipboard imagemagick
ffmpeg mpv 7zip ripgrep aria2 yt-dlp fontconfig freetype2 noto-fonts noto-fonts-cjk
dbus libsecret gnome-keyring udisks2 polkit xdg-utils curl openssh
aarch64-linux-gnu-gcc aarch64-linux-gnu-glibc qemu-user-static qemu-user-static-binfmt"
command -v go >/dev/null || want="$want go"
command -v cargo >/dev/null || want="$want rust"

sudo -v || { echo "sudo did not accept the password."; exit 1; }
sudo pacman -Sy >/dev/null || { echo "pacman cannot read its package lists. Is the network on?"; exit 1; }
# prepare.ps1 -DiskGB made the disk larger: give the new space to the root partition when it is the last one
root=$(findmnt -no SOURCE /); disk=/dev/$(lsblk -no PKNAME "$root" | head -1); part=$(cat "/sys/class/block/${root##*/}/partition")
last=$(lsblk -lnpo NAME,TYPE "$disk" | awk '$2=="part"{n=$1} END{print n}')
if [ "$(findmnt -no FSTYPE /)" = ext4 ] && [ "$root" = "$last" ] &&
   [ $(( $(lsblk -bdno SIZE "$disk") - $(lsblk -bno SIZE "$disk" | tail -n +2 | awk '{s+=$1} END{print s}') )) -gt 5000000000 ]; then
    echo "Making $root larger."
    sudo pacman -S --needed --noconfirm cloud-guest-utils && sudo growpart "$disk" "$part" && sudo resize2fs "$root"
fi
have=""
for p in $want; do
    if pacman -Si "$p" >/dev/null 2>&1 || pacman -Sg "$p" >/dev/null 2>&1; then have="$have $p"; else echo "Not in the package lists, skipped: $p"; fi
done
# a full update: Arch does not support new packages on an old system
sudo pacman -Su --needed --noconfirm $have || { echo "pacman stopped with an error. Read the lines above."; exit 1; }
grep -q "^$USER:" /etc/subuid || sudo usermod --add-subuids 100000-165535 --add-subgids 100000-165535 "$USER"
sudo loginctl enable-linger "$USER"
sudo systemctl enable sshd >/dev/null 2>&1
free=$(df --output=avail -BG "$HOME" | tail -1 | tr -dc 0-9)
echo "Free disk space: $free GB"
[ "$free" -ge 12 ] || echo "WARNING: The build needs about 12 GB. Remove files in the VM, or make its disk larger, before you start the run."
echo "Setup is complete. The VM restarts now."
sudo systemctl reboot
