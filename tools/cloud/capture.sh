#!/bin/bash
# capture.sh <picture.png> [folder]: starts build-cloud/bin/Conqueror without a screen and saves a picture of its window.
# The state is in a new temporary folder. BARE_EVENTS (mouse and keys by frame), BARE_CAPTURE_FRAMES and
# CONQUEROR_APPEARANCE work as docs/notes/testing.md tells.
set -euo pipefail
src=$(cd "$(dirname "$0")/../.." && pwd)
out=$1; folder=${2:-$src}
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
mkdir -m 700 "$t/run"
env -u DISPLAY -u WAYLAND_DISPLAY SDL_VIDEODRIVER=offscreen SDL_AUDIODRIVER=dummy XDG_RUNTIME_DIR="$t/run" \
    CONQUEROR_STATE_DIR="$t/state" CONQUEROR_NET_DIR="$t/net" CONQUEROR_NET_SHEET=none CONQUEROR_PROFILE_PANEL=none \
    BARE_CAPTURE="$t/window.bmp" BARE_CAPTURE_FRAMES="${BARE_CAPTURE_FRAMES:-90}" \
    timeout 120 "$src/build-cloud/bin/Conqueror" "$folder"
convert "$t/window.bmp" "$out"
echo "$out"
