#!/bin/sh
# build.sh <work folder> [cmake options]: builds Conqueror in the container and puts the files of the package in <work>/stage.
#   podman run --rm --network=none -v <parent folder>:/work conqueror-build sh /work/Conqueror-linux/packaging/linux/build.sh /work/pack-x86_64
# The parent folder has Conqueror-linux, Bare-linux and deps (<name>-src of each library). Without deps, CMake downloads them.
set -e
src=$(cd "$(dirname "$0")/../.." && pwd); top=$(dirname "$src"); work=$1; shift
opts=""
for d in "$top"/deps/*-src; do
    [ -d "$d" ] && opts="$opts -DFETCHCONTENT_SOURCE_DIR_$(basename "$d" -src | tr a-z A-Z)=$d"
done
bare=$top/Bare-linux; [ -d "$bare" ] || bare=$top/Bare
# ravager is a static Go program: tools/ravager-<machine> is one that is already built (this container has no Go)
tool=$top/tools/ravager-${ARCH:-x86_64}
[ -f "$tool" ] && opts="$opts -DSPLORER_RAVAGER_EXE=$tool"
if [ -d "$top/tools/rust" ]; then     # packaging/linux/rust.sh
    export PATH="$top/tools/rust/bin:$PATH" CARGO_HOME="$top/cargo-home" CARGO_NET_OFFLINE=true
fi
mkdir -p "$work"
# shellcheck disable=SC2086
cmake -S "$src" -B "$work/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBARE_DIR="$bare" -DCONQUEROR_DEV_TOOLS=OFF $opts "$@" > "$work/cmake.log" 2>&1 || { tail -30 "$work/cmake.log"; exit 1; }
programs="Conqueror ConquerorAdmin ConquerorArc ConquerorDoc ConquerorPlayer ConquerorRemote"
for p in $CONQUEROR_PROGRAMS; do programs="$programs $p"; done
# shellcheck disable=SC2086
ninja -C "$work/build" $programs Ravager sevenzip_so > "$work/build.log" 2>&1 || { grep -E 'error|undefined' "$work/build.log" | head -40; exit 1; }
rm -rf "$work/stage"; mkdir -p "$work/stage/licenses"
strip=${STRIP:-strip}
for p in $programs; do $strip -o "$work/stage/$p" "$work/build/bin/$p"; chmod 755 "$work/stage/$p"; done
cp "$work/build/bin/ravager" "$work/stage/"; chmod 755 "$work/stage/ravager"
for f in 7z.so libpdfium.so; do $strip -o "$work/stage/$f" "$work/build/bin/$f"; chmod 644 "$work/stage/$f"; done
cp "$src/LICENSE" "$work/stage/LICENSE.txt"
cp "$src/THIRD_PARTIES.md" "$work/stage/licenses/"
# the license text of each library that is in the programs
for d in "$work"/build/_deps/*-src "$top"/deps/*-src "$bare"; do
    [ -d "$d" ] || continue
    n=$(basename "$d" -src)
    for f in LICENSE LICENSE.txt LICENSE.md License COPYING LICENCE LICENCE.md; do
        [ -f "$d/$f" ] && cp "$d/$f" "$work/stage/licenses/$n.txt" && break
    done
done
cp -r "$work/build/bin/licenses/." "$work/stage/licenses/"
python3 "$src/tools/linux/rust_notices.py" "$src/remote/Cargo.toml" "${ARCH:-x86_64}-unknown-linux-$([ -n "$MUSL" ] && echo musl || echo gnu)" "$work/stage/licenses/Rust crates (ConquerorRemote).txt"
mkdir -p "$work/stage/licenses/7-Zip"
for d in "$top/deps/sevenzip-src" "$work/build/_deps/sevenzip-src"; do [ -d "$d" ] && cp "$d"/DOC/License.txt "$d"/DOC/copying.txt "$d"/DOC/unRarLicense.txt "$work/stage/licenses/7-Zip/" && break; done
[ -d "$top/tools/licenses" ] && cp -r "$top/tools/licenses/." "$work/stage/licenses/"   # the Go modules of ravager
[ -d "$top/Ravager" ] && cp "$top/Ravager/LICENSE" "$work/stage/licenses/ravager.txt" && cp "$top/Ravager/NOTICE.md" "$work/stage/licenses/ravager-NOTICE.md"
cp "$src/packaging/linux/fluent-icons-license.txt" "$work/stage/licenses/Fluent UI System Icons.txt"
cp "$bare/assets/fonts/OFL.txt" "$work/stage/licenses/Inter (OFL).txt"
cp "$bare/assets/fonts/OFL-JetBrainsMono.txt" "$work/stage/licenses/JetBrains Mono (OFL).txt"
[ -f "$work/build/notices/lua.txt" ] && cp "$work/build/notices/lua.txt" "$work/stage/licenses/lua.txt"
sh "$src/packaging/linux/helpers.sh" "$work" "$top/downloads"
# Rocky Linux 9 has glibc 2.34, the oldest one of the supported systems
high=$(for f in "$work"/stage/*; do [ -f "$f" ] && ${OBJDUMP:-objdump} -T "$f" 2>/dev/null; done | grep -o 'GLIBC_[0-9.]*' | sort -Vu | tail -1)
echo "The programs need $high."
case $high in GLIBC_2.3[5-9]*|GLIBC_2.[4-9]?*|GLIBC_[3-9]*) echo "Too new: the limit is GLIBC_2.34."; [ -n "$MUSL" ] || exit 1 ;; esac
du -sh "$work/stage"
