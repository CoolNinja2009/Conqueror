#!/bin/sh
# make-deb.sh <parent folder> <output folder>: makes the Conqueror .deb in a Debian container with no network.
# The parent folder has the same content as for packaging/linux/all.sh (Conqueror-linux or this checkout, Bare-linux, Ravager, deps,
# downloads, tools/rust, tools/ravager-x86_64, cargo-home). The output folder must be in the parent folder.
set -e
here=$(cd "$(dirname "$0")" && pwd); src=$(cd "$here/../.." && pwd); top=$(cd "$1" && pwd); mkdir -p "$2"; out=$(cd "$2" && pwd)
PODMAN=${PODMAN:-podman}; name=$(basename "$src")
case $out in "$top"/*) ;; *) echo "The output folder must be in $top."; exit 1 ;; esac
$PODMAN image exists localhost/conqueror-rescue-deb || $PODMAN build -t conqueror-rescue-deb -f "$here/Containerfile.deb" "$here"
# shellcheck disable=SC2086
$PODMAN run --rm --network=none -v "$top:/work" $CQR_DEB_MOUNTS localhost/conqueror-rescue-deb sh -c \
    "CONQUEROR_ANY_GLIBC=1 sh /work/$name/packaging/linux/build.sh /work/pack-rescue && sh /work/$name/packaging/linux/package.sh /work/pack-rescue /work/${out#"$top"/} deb"
