#!/bin/bash
# setup.sh: prepares a cloud session or a new Ubuntu 24.04 computer to build Conqueror for Linux. You can run it again.
#   bash tools/cloud/setup.sh
#   ninja -C build-cloud && ctest --test-dir build-cloud -j4 --output-on-failure
# It installs the packages, puts Bare and Ravager beside this repository, gets the pinned archives from the branch cloud-deps
# (a cloud session cannot download all of them), and configures build-cloud. The guide is docs/notes/cloud.md.
set -euo pipefail
src=$(cd "$(dirname "$0")/../.." && pwd); top=$(dirname "$src")
rust=1.100.1        # as packaging/linux/rust.sh
root=; [ "$(id -u)" = 0 ] || root=sudo
step() { echo "== $*"; }

step "Packages"
packages="build-essential cmake ninja-build git python3 pkg-config zip unzip xz-utils bzip2 imagemagick ripgrep ffmpeg fuse3 dbus
    libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxtst-dev libxfixes-dev libxkbcommon-dev
    libwayland-dev wayland-protocols libdecor-0-dev libdrm-dev libgbm-dev libgl1-mesa-dev libegl1-mesa-dev libgles-dev
    libdbus-1-dev libudev-dev libasound2-dev libpulse-dev libpipewire-0.3-dev
    libvulkan1 mesa-vulkan-drivers fontconfig fonts-dejavu-core"
# shellcheck disable=SC2086
if ! dpkg -s $packages >/dev/null 2>&1; then
    # another package source of the computer can be out of reach: the install shows if a package is really missing
    $root apt-get update -qq || echo "apt-get update had an error"
    # shellcheck disable=SC2086
    $root env DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends $packages >/dev/null
fi
if ! rustc --version 2>/dev/null | grep -q " $rust "; then
    if command -v rustup >/dev/null; then
        rustup toolchain install "$rust" --profile minimal && (cd "$src" && rustup override set "$rust")
    else
        echo "rustup is not here. The build uses: $(rustc --version 2>/dev/null || echo 'no Rust, thus no ConquerorRemote')"
    fi
fi

step "Bare and Ravager"
beside() {      # a folder that is there stays as it is: it can have work in it
    if [ -d "$top/$1" ]; then echo "$1: $(git -C "$top/$1" log -1 --format='%h %s')"; return; fi
    git clone -q "https://github.com/CoolNinja2009/$2.git" "$top/$1" || {
        echo "Cannot clone $2. In a cloud session, add the repository CoolNinja2009/$2 to the session, then run this script again." >&2; exit 1; }
}
beside Bare Bare
beside Ravager ravager

step "Pinned archives"
archives=$top/conqueror-archives
mkdir -p "$archives"
if git -C "$src" fetch -q --depth 1 origin cloud-deps; then
    git -C "$src" archive FETCH_HEAD | tar -x -C "$archives"
else
    echo "The branch cloud-deps is not there. CMake downloads the archives."
fi

step "Configure build-cloud"
cmake -S "$src" -B "$src/build-cloud" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBARE_DIR="$top/Bare" \
    -DCMAKE_PROJECT_TOP_LEVEL_INCLUDES="$src/tools/cloud/deps.cmake" -DCONQUEROR_ARCHIVES="$archives"
step "Ready. Build: ninja -C build-cloud    Test: ctest --test-dir build-cloud -j4 --output-on-failure"
