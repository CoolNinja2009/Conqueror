#!/bin/sh
# helpers.sh <work folder> <download folder> [fetch]: the programs of other projects in the package. "fetch" downloads them and
# checks their SHA-256, and builds ravager with Go to <work>/../tools (static, so it needs no old system). Without "fetch" it copies them to <work>/stage. ARCH is x86_64 (default) or aarch64.
set -e
work=$1; down=$2; arch=${ARCH:-x86_64}
case $arch in
x86_64)  rg=ripgrep-16.0.0-x86_64-unknown-linux-musl; rgsum=54268ab4643c00a290a29b0086066d64b3f56236dd805ec64629a86f9bd29fd0 ;;
aarch64) rg=ripgrep-16.0.0-aarch64-unknown-linux-musl; rgsum=374f1886be881e8e8683d7107278f7af1b6017fda75eb97de71f5783f42b0110 ;;
esac
get() {   # name, address, SHA-256
    [ -f "$down/$1" ] || curl -fsSLo "$down/$1" "$2"
    echo "$3  $down/$1" | sha256sum -c --quiet
}
if [ "$3" = fetch ]; then
    mkdir -p "$work"
    mkdir -p "$down"
    get appimagetool-x86_64.AppImage https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage \
        e8c1169c4af66c3184d7ee110713d4be04befe671fa358e2c1591ee840553b03
    case $arch in
    x86_64)  sum=617aa77314d57c8b8e4fae9c3f0b35af7b30d5529cb69e98f64f92510ed98a46 ;;
    aarch64) sum=9a72a744d221576c9347ec074243acc5c3c7568896b12714e0e82e9f0bf47900 ;;
    esac
    get "runtime-$arch" "https://github.com/AppImage/type2-runtime/releases/download/continuous/runtime-$arch" $sum
    top=$(cd "$work/.." && pwd); mkdir -p "$top/tools/licenses"
    case $arch in x86_64) go=amd64 ;; aarch64) go=arm64 ;; esac
    (cd "$top/Ravager"
     CGO_ENABLED=0 GOOS=linux GOARCH=$go go build -trimpath -ldflags=-s -o "$top/tools/ravager-$arch" ./cmd/ravager
     go list -deps -f '{{with .Module}}{{if not .Main}}{{.Path}} {{.Dir}}{{end}}{{end}}' ./cmd/ravager | sort -u | while read -r mod dir; do
         for l in "$dir"/LICENSE* "$dir"/NOTICE*; do
             [ -f "$l" ] && install -m 644 "$l" "$top/tools/licenses/ravager-$(echo "$mod" | tr / -)-$(basename "$l").txt"
         done
     done)
    get "$rg.tar.gz" "https://github.com/BurntSushi/ripgrep/releases/download/16.0.0/$rg.tar.gz" "$rgsum"
    exit
fi
tmp=$(mktemp -d)
tar -xzf "$down/$rg.tar.gz" -C "$tmp"
cp "$tmp/$rg/rg" "$work/stage/"; chmod 755 "$work/stage/rg"
mkdir -p "$work/stage/licenses/ripgrep"
cp "$tmp/$rg/COPYING" "$tmp/$rg/LICENSE-MIT" "$tmp/$rg/UNLICENSE" "$work/stage/licenses/ripgrep/"
rm -rf "$tmp"
