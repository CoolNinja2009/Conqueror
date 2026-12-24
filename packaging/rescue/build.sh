#!/bin/sh
# build.sh <conqueror.deb> <work folder> [image]: makes the raw disk image of the Conqueror rescue stick with podman, without root and
# without a loop device. The default image is <work folder>/conqueror-rescue-x86_64.img. It writes only files in the work folder
# (and the images of podman). PODMAN can name a command with options, for example "podman --root /tmp/x/storage --runroot /tmp/x/run".
set -e
[ $# -ge 2 ] || { sed -n 2,4p "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd); deb=$(realpath "$1"); mkdir -p "$2"; work=$(cd "$2" && pwd)
img=$(realpath -m "${3:-$work/conqueror-rescue-x86_64.img}")
PODMAN=${PODMAN:-podman}
commit=$(git -C "$here" rev-parse --short HEAD 2>/dev/null || echo unknown)
commit=${CQR_COMMIT:-$commit}
rm -rf "$work/context" "$work/out"; mkdir -p "$work/context" "$work/out"
cp -r "$here/Containerfile.root" "$here/Containerfile.tools" "$here/rootfs" "$work/context/"
cp "$deb" "$work/context/conqueror.deb"
# Builds without -t and tags after: "build -t" of an image that is in the cache copies it through /var/tmp.
image() {
    $PODMAN build ${CQR_BASE:+--build-arg BASE="$CQR_BASE"} --iidfile "$work/iid" -f "$work/context/$2" "$work/context"
    $PODMAN tag "$(cat "$work/iid")" "$1"
}
image conqueror-rescue-tools Containerfile.tools
$PODMAN rm -f conqueror-rescue-export > /dev/null 2>&1 || true
if [ -z "$CQR_SMALL" ]; then
    image conqueror-rescue-root Containerfile.root
    $PODMAN create --name conqueror-rescue-export localhost/conqueror-rescue-root /bin/true > /dev/null
else
    # CQR_SMALL: little free space. The steps of Containerfile.root run in one container, with no image and no copy of a layer,
    # and the downloaded packages stay in RAM. Without --no-hosts and --no-hostname, podman mounts its own files over two of ours.
    sh "$here/steps.sh" "$work/context/Containerfile.root" > "$work/context/steps.sh"
    $PODMAN run --name conqueror-rescue-export --no-hosts --no-hostname --tmpfs /var/cache/apt/archives:size=2g \
        -v "$work/context:/ctx:ro" "${CQR_BASE:-docker.io/library/debian:trixie-slim}" sh -e /ctx/steps.sh
fi
rm -f "$work/iid"
tools() { $PODMAN run --rm -i --network=none -v "$work/out:/out" -v "$here:/rescue:ro" localhost/conqueror-rescue-tools "$@"; }
echo "== squashfs"
$PODMAN export conqueror-rescue-export | tools sqfstar -comp zstd -Xcompression-level 19 -b 1M -no-progress /out/filesystem.squashfs
echo "== kernel and initramfs"
$PODMAN export conqueror-rescue-export | tools sh -c 'mkdir /tmp/r && cd /tmp/r && tar -x --wildcards "boot/vmlinuz-*" "boot/initrd.img-*" usr/share/conqueror-rescue/packages.tsv &&
    cp boot/vmlinuz-* /out/vmlinuz && cp boot/initrd.img-* /out/initrd.img && cp usr/share/conqueror-rescue/packages.tsv /out/'
$PODMAN rm conqueror-rescue-export > /dev/null
echo "== disk image"
tools sh /rescue/make-image.sh "$commit"
mv "$work/out/conqueror-rescue-x86_64.img" "$img"
cp "$work/out/packages.tsv" "${img%.img}.packages.tsv"
rm -rf "$work/context" "$work/out"
ls -l "$img"
(cd "$(dirname "$img")" && sha256sum "$(basename "$img")" | tee "$(basename "$img").sha256")
