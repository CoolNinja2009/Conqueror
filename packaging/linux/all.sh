#!/bin/sh
# all.sh <parent folder> <output folder> [targets]: makes all packages and SHA256SUMS. Targets: x86_64 aarch64 musl.
# The parent folder has Conqueror-linux, Bare-linux and Ravager. It needs podman, Go, curl, and makepkg for the Arch package.
# Run it as a normal user. The builds run in containers. With <parent>/deps (the sources of the libraries) they use no network.
set -e
here=$(cd "$(dirname "$0")" && pwd); src=$(cd "$here/../.." && pwd); top=$(cd "$1" && pwd); mkdir -p "$2"; out=$(cd "$2" && pwd); shift 2
name=$(basename "$src"); version=$(sed -n 's/^project(Conqueror VERSION \([0-9.]*\).*/\1/p' "$src/CMakeLists.txt")
case $out in "$top"/*) ;; *) echo "The output folder must be in $top."; exit 1 ;; esac
image() { podman image exists "localhost/$1" || podman build -q -t "$1" -f "$here/$2" "$here"; }
net=; [ -d "$top/deps" ] && net=--network=none
arch_package() {   # machine, work folder
    command -v makepkg > /dev/null || { echo "No makepkg: no Arch package."; return 0; }
    mkdir -p "$2/arch"; sed "s/@VERSION@/$version/" "$here/PKGBUILD" > "$2/arch/PKGBUILD"
    (cd "$2/arch"; sed "s/^CARCH=.*/CARCH=$1/; s/^CHOST=.*/CHOST=$1-linux-gnu/" /etc/makepkg.conf > makepkg.conf
     CONQUEROR_WORK=$2 PKGDEST=$out makepkg --config "$PWD/makepkg.conf" -df > ../makepkg.log 2>&1 || { tail -5 ../makepkg.log; exit 1; })
}
image conqueror-build Containerfile
[ -d "$top/tools/rust" ] || sh "$here/rust.sh" "$top"
for t in ${*:-x86_64 aarch64 musl}; do
    echo "== $t"
    b=/work/$name/packaging/linux; o=/work/${out#"$top"/}
    case $t in
    x86_64|aarch64)
        i=conqueror-build; objdump=objdump
        [ $t = aarch64 ] && { i=conqueror-build-arm64; objdump=aarch64-linux-gnu-objdump; image $i Containerfile.arm64; }
        ARCH=$t sh "$here/helpers.sh" "$top/pack-$t" "$top/downloads" fetch
        podman run --rm $net -v "$top:/work" -e ARCH=$t -e CONQUEROR_ACOUSTID_KEY localhost/$i sh $b/build.sh /work/pack-$t
        podman run --rm $net -v "$top:/work" -e ARCH=$t -e OBJDUMP=$objdump localhost/$i sh $b/package.sh /work/pack-$t "$o"
        arch_package $t "$top/pack-$t" ;;
    musl)
        image conqueror-build-alpine Containerfile.alpine
        sh "$here/helpers.sh" "$top/pack-x86_64" "$top/downloads" fetch
        podman run --rm $net -v "$top:/work" -e LIBC=-musl -e ONLY=remote localhost/conqueror-build sh $b/build.sh /work/pack-x86_64-musl
        podman run --rm $net -v "$top:/work" -e LIBC=-musl -e CONQUEROR_ACOUSTID_KEY localhost/conqueror-build-alpine sh $b/build.sh /work/pack-x86_64-musl
        podman run --rm $net -v "$top:/work" -e LIBC=-musl localhost/conqueror-build sh $b/package.sh /work/pack-x86_64-musl "$o" tar ;;
    esac
done
cd "$out"; rm -f SHA256SUMS; sha256sum -- *onqueror* > SHA256SUMS; cat SHA256SUMS
