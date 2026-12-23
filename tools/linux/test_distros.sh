#!/bin/bash
# test_distros.sh <folder with the packages> <folder for results> [names]: installs the package in a container of each system, starts
# the app under Xvfb, makes a capture and removes the package. One container at a time. It needs podman, and qemu-user for arm64.
#
# A container uses the kernel and the devices of the host. So this checks the libraries and the packages, not real drivers:
# the picture comes from the software renderer of Mesa (lavapipe).
pack=$(cd "$1" && pwd); mkdir -p "$2"; out=$(cd "$2" && pwd); shift 2
# name | image | kind | commands that install Xvfb and the software renderer
systems='
debian12|docker.io/library/debian:12|deb|
debian13|docker.io/library/debian:13|deb|
ubuntu2204|docker.io/library/ubuntu:22.04|deb|
ubuntu2404|docker.io/library/ubuntu:24.04|deb|
ubuntu2604|docker.io/library/ubuntu:26.04|deb|
mint|docker.io/linuxmintd/mint22-amd64:latest|deb|
fedora43|registry.fedoraproject.org/fedora:43|rpm|dnf -y -q install xorg-x11-server-Xvfb mesa-vulkan-drivers
fedora44|registry.fedoraproject.org/fedora:44|rpm|dnf -y -q install xorg-x11-server-Xvfb mesa-vulkan-drivers
tumbleweed|registry.opensuse.org/opensuse/tumbleweed:latest|zypper|zypper -n -q install xvfb-run libvulkan_lvp
rocky9|docker.io/library/rockylinux:9|rpm|dnf -y -q install xorg-x11-server-Xvfb mesa-vulkan-drivers
arch|docker.io/library/archlinux:latest|arch|pacman -Sy --noconfirm --needed xorg-server-xvfb vulkan-swrast
void|ghcr.io/void-linux/void-glibc:latest|tar|xbps-install -y xorg-server-xvfb mesa-vulkan-lavapipe vulkan-loader libX11 libXext libXcursor libXi libXrandr libXfixes
gentoo|docker.io/gentoo/stage3:latest|tar|
alpine|docker.io/library/alpine:latest|musl|apk add xvfb mesa-vulkan-swrast vulkan-loader font-dejavu
arm64|docker.io/library/debian:13|arm64|
'
cat > "$out/inside.sh" <<'IN'
# inside.sh <kind> <commands>: runs in the container
kind=$1; tools=$2; cd /tmp; export LC_ALL=C.UTF-8 DEBIAN_FRONTEND=noninteractive
say() { echo "== $*"; }
one() { set -- $1; [ -f "$1" ] && echo "$1"; }
prog=conqueror
case $kind in
deb|arm64)
    apt-get update -qq > /dev/null || exit 3
    a=amd64; [ $kind = arm64 ] && a=arm64
    apt-get install -y -qq --no-install-recommends "$(one "/pack/conqueror_*_$a.deb")" > /tmp/log 2>&1 || { tail -5 /tmp/log; exit 3; }
    [ $kind = arm64 ] || apt-get install -y -qq --no-install-recommends xvfb mesa-vulkan-drivers > /tmp/log 2>&1 || { tail -5 /tmp/log; exit 4; } ;;
rpm)    dnf -y -q --setopt=install_weak_deps=False install "$(one '/pack/conqueror-*.x86_64.rpm')" > /tmp/log 2>&1 || { tail -5 /tmp/log; exit 3; } ;;
zypper) zypper -n -q install --no-recommends --allow-unsigned-rpm "$(one '/pack/conqueror-*.x86_64.rpm')" > /tmp/log 2>&1 || { tail -5 /tmp/log; exit 3; } ;;
arch)   pacman -Sy --noconfirm > /dev/null 2>&1; pacman -U --noconfirm "$(one '/pack/conqueror-*-x86_64.pkg.tar.zst')" > /tmp/log 2>&1 || { tail -5 /tmp/log; exit 3; } ;;
tar|musl)
    command -v xbps-install > /dev/null && { xbps-install -Syu xbps > /tmp/log 2>&1; xbps-install -Sy tar gzip > /tmp/log 2>&1 || { tail -5 /tmp/log; exit 4; }; }   # Void has no tar at first
    s=; [ $kind = musl ] && s=-musl
    mkdir -p /opt; tar -xzf "$(one "/pack/conqueror-*-linux-x86_64$s.tar.gz")" -C /opt || exit 3
    d=$(echo /opt/conqueror-*); sh "$d/install.sh" || exit 3
    prog=$d/Conqueror ;;
esac
say "installed"
$prog --version || exit 5
bad=0
dir=/usr/lib/conqueror; [ -n "$d" ] && dir=$d
for f in "$dir"/*; do   # each program and library finds its libraries
    case $f in *.txt|*.sh) continue ;; esac
    [ -f "$f" ] && ldd "$f" 2>/dev/null | grep 'not found' | sed "s|^|== $(basename "$f"): |" > /tmp/missing && [ -s /tmp/missing ] && { cat /tmp/missing; bad=1; }
done
[ -n "$tools" ] && { sh -c "$tools" > /tmp/log 2>&1 || { tail -5 /tmp/log; exit 4; }; }
capture() {   # name, program
    mkdir -p "/tmp/$1/net" /tmp/run /tmp/files/folder; chmod 700 /tmp/run; echo text > /tmp/files/text.txt
    CONQUEROR_STATE_DIR=/tmp/$1 CONQUEROR_NET_DIR=/tmp/$1/net CONQUEROR_PORTABLE=1 CONQUEROR_NET_SHEET=none CONQUEROR_PROFILE_PANEL=none SDL_AUDIODRIVER=dummy SDL_VIDEODRIVER=x11 \
        XDG_RUNTIME_DIR=/tmp/run DISPLAY=:9 BARE_CAPTURE=/out/$name-$1.png BARE_CAPTURE_FRAMES=90 timeout 90 "$2" /tmp/files > /tmp/log 2>&1 || { say "$1: exit code $?"; tail -5 /tmp/log; return 1; }
    n=$(gzip -c "/out/$name-$1.png" 2>/dev/null | wc -c); say "$1: a picture of $((n / 1024)) KB after gzip"   # an empty picture has about 4 KB
    [ "$n" -gt 60000 ]
}
if [ $kind != arm64 ]; then
    if command -v Xvfb > /dev/null; then
        Xvfb :9 -screen 0 1280x800x24 > /dev/null 2>&1 & sleep 2
        capture app "$prog" || bad=1
        if [ $kind = tar ]; then
            cp /pack/Conqueror-*-x86_64.AppImage /tmp/c.AppImage; chmod 755 /tmp/c.AppImage
            APPIMAGE_EXTRACT_AND_RUN=1 capture appimage /tmp/c.AppImage || bad=1
        fi
    else say "no Xvfb here: only the start with --version"
        if [ $kind = tar ]; then cp /pack/Conqueror-*-x86_64.AppImage /tmp/c.AppImage; chmod 755 /tmp/c.AppImage; APPIMAGE_EXTRACT_AND_RUN=1 /tmp/c.AppImage --version || bad=1; fi
    fi
fi
case $kind in
deb|arm64) apt-get remove -y -qq conqueror > /dev/null 2>&1 || bad=1 ;;
rpm) dnf -y -q remove conqueror > /dev/null 2>&1 || bad=1 ;;
zypper) zypper -n -q remove conqueror > /dev/null 2>&1 || bad=1 ;;
arch) pacman -R --noconfirm conqueror > /dev/null 2>&1 || bad=1 ;;
tar|musl) sh "$d/install.sh" remove; rm -r "$d" ;;
esac
left=$(find /usr /opt -iname '*conqueror*' 2>/dev/null | head -3); [ -z "$left" ] || { say "left after the removal: $left"; bad=1; }
say "removed"
exit $bad
IN
bad=0
while IFS='|' read -r name image kind tools; do
    [ -n "$name" ] || continue
    if [ $# -gt 0 ]; then case " $* " in *" $name "*) ;; *) continue ;; esac; fi
    platform=linux/amd64; [ "$kind" = arm64 ] && platform=linux/arm64
    podman run --rm --platform $platform -e name="$name" -v "$pack:/pack:ro" -v "$out:/out" "$image" sh /out/inside.sh "$kind" "$tools" > "$out/$name.log" 2>&1
    rc=$?; [ $rc = 0 ] && r=PASS || { r="FAIL ($rc)"; bad=1; }
    printf '%-12s %-10s %s\n' "$name" "$r" "$(grep '^==\|^Conqueror [0-9]' "$out/$name.log" | sed 's/^== //' | tr '\n' ';' | cut -c1-200)"
    [ -n "$KEEP_IMAGES" ] || podman rmi -f "$image" > /dev/null 2>&1
done <<END
$systems
END
exit $bad
