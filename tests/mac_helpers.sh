#!/bin/sh
set -eu
root=$(mktemp -d "${TMPDIR:-/tmp}/conqueror-tools.XXXXXX")
root=$(cd "$root" && pwd -P)
trap 'rm -rf "$root"' EXIT
for name in rg 7zz; do
    cp "$1/$name" "$root/"
done
cp "$2" "$root/test"
cp "$2" "$root/mpv"
mkdir "$root/fixture"
"$root/test" --helpers "$root/fixture"
for ext in zip 7z; do
    "$root/7zz" x -o"$root/$ext" -- "$root/fixture/file name 雪.txt.$ext"
    cmp "$root/fixture/file name 雪.txt" "$root/$ext/file name 雪.txt"
done
