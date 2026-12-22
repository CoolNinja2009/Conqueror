#!/bin/sh
# Make universal command line tools in the build folder.
set -eu
out=$1
cache=${CONQUEROR_DOWNLOADS:-"$out/downloads"}
mkdir -p "$cache" "$out/licenses"
fetch() {
    file=$cache/${1##*/}
    if [ ! -f "$file" ]; then
        curl -fSL --retry 3 -o "$file.part" "$1"
        mv "$file.part" "$file"
    fi
    echo "$2  $file" | shasum -a 256 -c -
}
for arch in x86_64 aarch64; do
    case $arch in
        x86_64) sha=aa9183b0e0bfac03c5818895ad18b75001c402d230063898abfe5a58cd413caa ;;
        aarch64) sha=5a145656d5067144001bfce6648767fd3254599aa736f1ffdb7fb907760b8ca1 ;;
    esac
    pkg=ripgrep-16.0.0-$arch-apple-darwin
    fetch "https://github.com/BurntSushi/ripgrep/releases/download/16.0.0/$pkg.tar.gz" "$sha"
    tar xf "$file" -C "$out"
    cp "$out/$pkg/LICENSE-MIT" "$out/licenses/ripgrep.txt"
done
lipo -create "$out"/ripgrep-16.0.0-*-apple-darwin/rg -output "$out/rg"
fetch https://github.com/ip7z/7zip/releases/download/26.06/7z2606-src.tar.xz a4e374c8f864f51df48c2cfd0e1413ec3b2ea030deae852d6a655402ebb61ac4
mkdir -p "$out/source"
tar xf "$file" -C "$out/source"
cp "$out/source/DOC/License.txt" "$out/licenses/7zip.txt"
cp "$out/source/DOC/unRarLicense.txt" "$out/licenses/"
echo '7-Zip 26.06 source: https://github.com/ip7z/7zip/releases/download/26.06/7z2606-src.tar.xz' > "$out/licenses/source.txt"
dir=$out/source/CPP/7zip/Bundles/Alone2
for arch in x64 arm64; do
    make -C "$dir" -j"${JOBS:-4}" -f "../../cmpl_mac_$arch.mak"
done
lipo -create "$dir/b/m_x64/7zz" "$dir/b/m_arm64/7zz" -output "$out/7zz"
for tool in rg 7zz; do
    lipo "$out/$tool" -verify_arch x86_64 arm64
    codesign --force --sign - "$out/$tool"
done
