#!/bin/sh
set -eu
test_bin=$1
root=$(mktemp -d "${TMPDIR:-/tmp}/conqueror.XXXXXX")
mkdir "$root/mount"
mounted=no
cleanup() {
    if [ "$mounted" = yes ]; then hdiutil detach "$root/mount" || return 1; fi
    rm -f "$root/fixture.dmg"
    rmdir "$root/mount" "$root"
}
trap cleanup EXIT
for fs in APFS "Case-sensitive APFS"; do
    mode=insensitive
    if [ "$fs" = "Case-sensitive APFS" ]; then mode=sensitive; fi
    hdiutil create -quiet -size 128m -fs "$fs" -volname ConquerorFixture "$root/fixture.dmg"
    hdiutil attach -quiet -nobrowse -mountpoint "$root/mount" "$root/fixture.dmg"
    mounted=yes
    (cd "$root/mount" && "$test_bin" "$mode")
    hdiutil detach -quiet "$root/mount"
    mounted=no
    rm "$root/fixture.dmg"
done
