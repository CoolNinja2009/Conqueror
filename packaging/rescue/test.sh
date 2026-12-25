#!/bin/sh
# test.sh <image> <output folder> [modes]: starts the rescue image in qemu in a container and checks it (test.py).
# Modes: secureboot uefi bios. The default is all three. The test writes only in the output folder. It works on a copy of the image.
# Without /dev/kvm qemu emulates the processor, and one start can take 10 minutes.
set -e
[ $# -ge 2 ] || { sed -n 2,4p "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd); img=$(realpath "$1"); mkdir -p "$2"; out=$(cd "$2" && pwd); shift 2
PODMAN=${PODMAN:-podman}
$PODMAN image exists localhost/conqueror-rescue-test || $PODMAN build ${CQR_BASE:+--build-arg BASE="$CQR_BASE"} -t conqueror-rescue-test -f "$here/Containerfile.test" "$here"
kvm=; [ -w /dev/kvm ] && kvm="--device /dev/kvm"
# shellcheck disable=SC2086
$PODMAN run --rm --network=none $kvm -v "$img:/image.img:ro" -v "$out:/out" -v "$here/test.py:/test.py:ro" localhost/conqueror-rescue-test python3 /test.py "$@"
