#!/bin/sh
# make-base.sh [image name]: makes a small Debian 13 image (default localhost/conqueror-debian) with debootstrap, in an Arch
# container. Use it when the image of the Debian project on a registry is not to be used: all files come from the Arch and Debian
# servers. Then: CQR_BASE=localhost/conqueror-debian sh build.sh ...
set -e
name=${1:-localhost/conqueror-debian}; PODMAN=${PODMAN:-podman}
# the capabilities: debootstrap makes mounts and device nodes in its new folder, which the user namespace of podman holds
$PODMAN run --rm -i --privileged docker.io/library/archlinux sh -s <<'END' | $PODMAN import - "$name"
set -e
pacman -Syu --noconfirm --needed debootstrap debian-archive-keyring >&2
debootstrap --variant=minbase --keyring=/usr/share/keyrings/debian-archive-keyring.gpg trixie /r http://deb.debian.org/debian >&2
rm /r/etc/apt/sources.list
printf 'Types: deb\nURIs: http://deb.debian.org/debian\nSuites: trixie trixie-updates\nComponents: main\nSigned-By: /usr/share/keyrings/debian-archive-keyring.gpg\n\nTypes: deb\nURIs: http://security.debian.org/debian-security\nSuites: trixie-security\nComponents: main\nSigned-By: /usr/share/keyrings/debian-archive-keyring.gpg\n' > /r/etc/apt/sources.list.d/debian.sources
# as the slim image: no manuals and documents, but the licenses
printf 'path-exclude /usr/share/doc/*\npath-include /usr/share/doc/*/copyright\npath-exclude /usr/share/man/*\npath-exclude /usr/share/info/*\n' > /r/etc/dpkg/dpkg.cfg.d/docker
rm -rf /r/var/cache/apt/archives/*.deb /r/var/lib/apt/lists/*
tar -C /r --numeric-owner -cf - .
END
