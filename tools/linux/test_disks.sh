#!/bin/bash
# test_disks.sh [part or file system...]: the disk manager of Conqueror with the real UDisks2 and partclone, on loop devices.
#
# It makes files in a folder of its own, makes loop devices from them, and changes only these. own() checks each device before each
# program that writes, and test_linux_disks refuses a device whose file is not in that folder. No other disk is written.
#   CONQUEROR_BIN=<folder>   test_linux_disks and ConquerorAdmin (default: build-linux/bin)
#   DISKS_GUEST=1            also the tests that mount on /home, use swap, LUKS, LVM and btrfs with two disks: only in disks_guest.sh
# As root all of it runs. As a normal user, polkit asks for the password again and again: use tools/linux/disks_guest.sh.
set -u
here=$(cd "$(dirname "$0")" && pwd)
bin=${CONQUEROR_BIN:-$here/../../build-linux/bin}
T=$bin/test_linux_disks
[ -x "$T" ] || { echo "no $T"; exit 2; }
W=$(mktemp -d "${TMPDIR:-/var/tmp}/conqueror-disks.XXXXXX") || exit 2
export DISKS_ONLY_BELOW=$W
chmod 755 "$W"
root=0; [ "$(id -u)" = 0 ] && root=1
guest=${DISKS_GUEST:-0}
good=0; bad=0; loops=()
ok()   { good=$((good + 1)); echo "ok    $*"; }
no()   { bad=$((bad + 1)); echo "FAIL  $*"; [ -s "$W/out" ] && sed 's/^/      | /' "$W/out" | cut -c1-600 | tail -12; }
is()   { local text=$1; shift; if "$@" > "$W/is" 2>&1; then ok "$text"; else cp "$W/is" "$W/out"; no "$text"; fi; }

# True only for a loop device (or its partition) whose file this script made.
own() {
    local d=$1 name back
    [ -b "$d" ] || return 1
    name=$(basename "$(readlink -f "$d")")
    [[ $name =~ ^(loop[0-9]+)(p[0-9]+)?$ ]] || return 1
    name=${BASH_REMATCH[1]}
    back=$(cat "/sys/block/$name/loop/backing_file" 2>/dev/null) || return 1
    case $back in "$W"/*) [ -f "$back" ] ;; *) return 1 ;; esac
}
need() { own "$1" || { echo "STOP: $1 is not a loop device of this test"; exit 3; }; }

clean() {
    set +e
    if [ "$guest" = 1 ]; then vgchange -an cqtest; cryptsetup close cqopen; fi >/dev/null 2>&1
    for d in "${loops[@]}"; do
        own "$d" || continue
        for p in "$d" "$d"p*; do
            [ -b "$p" ] && own "$p" && { umount -A "$p" 2>/dev/null || udisksctl unmount -b "$p" --no-user-interaction >/dev/null 2>&1; }
        done
        losetup -d "$d" 2>/dev/null || udisksctl loop-delete -b "$d" --no-user-interaction >/dev/null 2>&1
    done
    case ${W:?} in */conqueror-disks.??????) rm -rf --one-file-system -- "${W:?}" ;; esac
}
trap clean EXIT

# disk <name> <size>: a new empty disk. The device is in $D.
disk() {
    local file="${W:?}/${1:?}.img" out
    rm -f -- "${W:?}/${1:?}.img"
    truncate -s "$2" "$file"
    out=$(udisksctl loop-setup -f "$file" 2>&1) || { echo "udisksctl: $out"; exit 4; }
    D=$(grep -o '/dev/loop[0-9]*' <<< "$out" | head -1)
    for _ in $(seq 50); do own "$D" && break; sleep 0.1; done
    need "$D"
    loops+=("$D")
    udevadm settle 2>/dev/null
    for _ in $(seq 50); do "$T" tool list | grep -q "^disk $D " && return; sleep 0.2; done
    echo "UDisks2 does not show $D"; exit 4
}
gone() {
    need "$1"
    for p in "$1" "$1"p*; do [ -b "$p" ] && own "$p" && { umount "$p" 2>/dev/null || udisksctl unmount -b "$p" --no-user-interaction >/dev/null 2>&1; }; done
    losetup -d "$1" 2>/dev/null || udisksctl loop-delete -b "$1" >/dev/null 2>&1
    udevadm settle
}
# again <device> <file of this test>: the file in the same loop device
again() {
    [ -b "$1" ] || { echo "STOP: no $1"; exit 3; }
    case $1 in /dev/loop[0-9]*) ;; *) exit 3 ;; esac
    losetup -P "$1" "$2" || { echo "STOP: losetup $1"; exit 3; }
    need "$1"; udevadm settle; sleep 1
}

# try <exit code> <text> <device> <partition> <op> <args> [stop ms]. 0 done, 2 a check failed, 3 error, 4 stopped
try() {
    local want=$1 text=$2 got; shift 2
    need "$1"
    "$T" tool run "$@" > "$W/out" 2>&1; got=$?
    if [ $got = "$want" ]; then ok "$text"; else no "$text: exit $got, not $want"; fi
}
says() { if grep -q -- "$1" "$W/out"; then ok "  $2"; else no "  no '$1': $2"; fi; }
line() { "$T" tool list | grep "^part $1 $2 "; }
value() { sed -n "s/.* $1=\([^ ]*\).*/\1/p" <<< "$2"; }
where() { line "$1" "$2" | sed -n 's/.* mount=//p'; }
sum() { sha256sum < "$1"; }

fill() {        # files with different sizes, and their sums
    local m i; m=$(where "$1" "$2"); [ -n "$m" ] || { no "$1 $2 is not mounted"; return; }
    mkdir -p "$m/data/deep"
    head -c 30000000 /dev/urandom > "$m/data/large.bin"
    for i in $(seq 60); do head -c $((i * 997)) /dev/urandom > "$m/data/deep/f$i"; done
    echo text > "$m/data/a b.txt"
    (cd "$m" && find data -type f -print0 | sort -z | xargs -0 sha256sum) > "$W/sums"; sync -f "$m"
}
same() {        # same <text> <device> <partition>: all files are there with their bytes
    local m; m=$(where "$2" "$3")
    if [ -z "$m" ]; then try 0 "  mount for the check" "$2" "$3" letter '{"mount":true}'; m=$(where "$2" "$3"); fi
    if [ -n "$m" ] && [ -s "$W/sums" ] && (cd "$m" && sha256sum --quiet -c "$W/sums") > "$W/out" 2>&1; then ok "$1: all files are the same"; else no "$1: the files are different"; fi
}
check() {       # the tool of the file system finds no error. It only reads
    local p=$1p$2 fs=$3; [ $root = 1 ] || return 0
    need "$p"
    [ -n "$(where "$1" "$2")" ] && try 0 "  unmount for the check" "$1" "$2" letter '{"mount":false}'
    case $fs in
    ext4) is "  e2fsck: no error" e2fsck -fn "$p" ;;
    btrfs) is "  btrfs check: no error" btrfs check --readonly "$p" ;;
    xfs) is "  xfs_repair -n: no error" xfs_repair -n "$p" ;;
    NTFS) is "  ntfsfix -n: no error" ntfsfix -n "$p" ;;
    exFAT) is "  fsck.exfat: no error" fsck.exfat -n "$p" ;;
    FAT32) is "  fsck.fat: no error" fsck.fat -n "$p" ;;
    esac
}
M=$((1024 * 1024))
# ntfsresize marks the volume for a check by Windows, and Linux does not mount it before that. Conqueror keeps the mark.
# There is no Windows here, so ntfsfix -d takes its place, on our own loop device only.
windows_check() {
    [ "$3" = NTFS ] || return 0
    [ $root = 1 ] || return 0
    need "$1p$2"
    try 3 "  NTFS after a new size: refused until Windows examined it" "$1" "$2" resize "{\"size\":$(($(value length "$(line "$1" "$2")") + 10 * M))}"
    says 'Start Windows one time' "the message tells what to do"
    is "  the check of Windows (ntfsfix -d)" ntfsfix -d "$1p$2"
}

one_fs() {
    local fs=$1 A B l img before
    echo "== $fs"
    disk "a-$fs" 1500M; A=$D
    try 0 "$fs: set up a blank disk with GPT" "$A" 0 setup "{\"style\":\"gpt\",\"fs\":\"$fs\",\"label\":\"ONE\"}"
    l=$(line "$A" 1)
    [ "$(value fs "$l")" = "$fs" ] && [ "$(value label "$l")" = ONE ] && [ -n "$(where "$A" 1)" ] && [ "$(value system "$l")" = 0 ] && ok "$fs: the list shows it, mounted" || { echo "$l" > "$W/out"; no "$fs: the list"; }
    fill "$A" 1
    try 0 "$fs: a new label" "$A" 1 label '{"label":"TWO"}'
    [ "$(value label "$(line "$A" 1)")" = TWO ] && ok "$fs: the label is TWO" || no "$fs: the label"
    same "$fs, label" "$A" 1
    try 0 "$fs: unmount" "$A" 1 letter '{"mount":false}'
    [ -z "$(where "$A" 1)" ] && ok "$fs: it is not mounted" || no "$fs: still mounted"
    try 0 "$fs: mount" "$A" 1 letter '{"mount":true}'
    same "$fs, mount" "$A" 1

    # shrink, use the space, give it back
    case $fs in
    xfs|exFAT)
        try 2 "$fs: no shrink" "$A" 1 resize "{\"size\":$((700 * M))}"; says '"status":"fail"' "the reason is in the checks"
        same "$fs, no shrink" "$A" 1 ;;
    *)
        try 0 "$fs: shrink to 700 MB" "$A" 1 resize "{\"size\":$((700 * M))}"
        [ "$(value length "$(line "$A" 1)")" = $((700 * M)) ] && ok "$fs: the partition has 700 MB" || no "$fs: the length"
        windows_check "$A" 1 "$fs"
        same "$fs, shrink" "$A" 1; check "$A" 1 "$fs"
        try 0 "$fs: create a partition in the space" "$A" 0 create "{\"offset\":$((800 * M)),\"size\":$((400 * M)),\"fs\":\"ext4\",\"label\":\"x\",\"letter\":\"auto\"}"
        [ "$(value start "$(line "$A" 2)")" = $((800 * M)) ] && ok "$fs: the new partition is at 800 MB" || no "$fs: the place"
        try 2 "$fs: no extend over the next partition" "$A" 1 resize "{\"size\":$((900 * M))}"
        try 0 "$fs: delete it" "$A" 2 delete '{}'
        [ -z "$(line "$A" 2)" ] && ok "$fs: it is gone" || no "$fs: it is still there"
        try 0 "$fs: extend to 1200 MB" "$A" 1 resize "{\"size\":$((1200 * M))}"
        windows_check "$A" 1 "$fs"
        same "$fs, extend" "$A" 1; check "$A" 1 "$fs" ;;
    esac
    if [ "$fs" = xfs ]; then       # xfs can only grow
        disk g-xfs 1500M; B=$D
        cp "$W/sums" "$W/sums.a"
        try 0 "xfs: a second disk" "$B" 0 setup '{"style":"gpt","fs":"ext4","label":"G"}'
        try 0 "xfs: delete its partition" "$B" 1 delete '{}'
        try 0 "xfs: create with 500 MB" "$B" 0 create "{\"offset\":$M,\"size\":$((500 * M)),\"fs\":\"xfs\",\"label\":\"G\",\"letter\":\"auto\"}"
        fill "$B" 1
        try 0 "xfs: extend to 1000 MB" "$B" 1 resize "{\"size\":$((1000 * M))}"
        same "xfs, extend" "$B" 1; check "$B" 1 xfs
        cp "$W/sums.a" "$W/sums"; gone "$B"
    fi

    [ $root = 1 ] || { echo "skip  clone, backup and restore need root"; gone "$A"; return; }
    # an image, and back into the same partition
    img=$W/$fs.pcl
    [ -n "$(where "$A" 1)" ] || try 0 "$fs: mount" "$A" 1 letter '{"mount":true}'
    try 0 "$fs: backup" "$A" 1 backup "{\"file\":\"$img\"}"
    [ -s "$img" ] && [ "$(stat -c %s "$img")" -lt $((600 * M)) ] && ok "$fs: the image has $(($(stat -c %s "$img") / M)) MB" || no "$fs: the image"
    is "$fs: partclone.chkimg accepts the image" partclone.chkimg -s "$img" -L /dev/null
    [ -n "$(where "$A" 1)" ] && ok "$fs: the source is mounted again" || no "$fs: the source is not mounted"
    try 0 "$fs: format it as ext4" "$A" 1 format '{"fs":"ext4","label":"EMPTY","full":false}'
    before=$(sum "$W/a-$fs.img")
    try 0 "$fs: restore" "$A" 1 restore "{\"file\":\"$img\",\"offset\":$M}"
    [ "$(value fs "$(line "$A" 1)")" = "$fs" ] && ok "$fs: the file system is back" || no "$fs: the type after the restore"
    [ "$before" = "$(sum "$W/a-$fs.img")" ] && no "$fs: the restore wrote nothing" || ok "$fs: the restore wrote"
    same "$fs, restore" "$A" 1; check "$A" 1 "$fs"
    # an image with an error: no write
    [ -s "$img" ] || { gone "$A"; return; }
    cp "$img" "$W/broken.pcl"; printf 'XXXXXXXXXXXXXXXX' | dd of="$W/broken.pcl" bs=1 seek=$(($(stat -c %s "$img") / 2)) conv=notrunc status=none
    before=$(sum "$W/a-$fs.img")
    "$T" tool run "$A" 1 restore "{\"file\":\"$W/broken.pcl\"}" > "$W/out" 2>&1; l=$?
    [ $l = 2 ] || [ $l = 3 ] && ok "$fs: an image with an error is refused" || no "$fs: an image with an error: exit $l"
    [ "$before" = "$(sum "$W/a-$fs.img")" ] && ok "$fs: no byte changed" || no "$fs: the broken image was written"
    # a clone to a larger disk
    disk "b-$fs" 1800M; B=$D
    [ -n "$(where "$A" 1)" ] && try 0 "$fs: unmount" "$A" 1 letter '{"mount":false}'
    if [ "$fs" = ext4 ]; then      # the image into free space: a new partition
        try 0 "ext4: set up the second disk" "$B" 0 setup '{"style":"gpt","fs":"ext4","label":"B"}'
        try 0 "ext4: delete its partition" "$B" 1 delete '{}'
        try 0 "ext4: restore into free space" "$B" 0 restore "{\"file\":\"$img\",\"offset\":$((200 * M))}"
        [ "$(value start "$(line "$B" 1)")" = $((200 * M)) ] && ok "ext4: the new partition is at 200 MB" || no "ext4: the place of the restored partition"
        same "ext4, restore into free space" "$B" 1; check "$B" 1 ext4
    fi
    before=$(sum "$W/a-$fs.img")
    if [ "$fs" = btrfs ]; then
        try 2 "btrfs: no clone, because Linux cannot keep two copies apart" "$A" 0 clone "{\"target\":@TARGET:$B@,\"grow\":true}"; says '"id":"guid","status":"fail"' "the check is there"
        gone "$B"; gone "$A"; return
    fi
    try 0 "$fs: clone to a larger disk" "$A" 0 clone "{\"target\":@TARGET:$B@,\"grow\":true}"
    [ "$before" = "$(sum "$W/a-$fs.img")" ] && ok "$fs: no byte of the source changed" || no "$fs: the source changed"
    l=$(value length "$(line "$B" 1)")
    case $fs in exFAT|xfs) ;; *) [ "${l:-0}" -gt $((1700 * M)) ] && ok "$fs: the clone uses the full disk" || no "$fs: the clone has $l bytes" ;; esac
    if [ "$fs" = NTFS ]; then need "${B}p1"; is "  the check of Windows (ntfsfix -d)" ntfsfix -d "${B}p1"; fi
    same "$fs, clone" "$B" 1; check "$B" 1 "$fs"
    try 0 "$fs: setup removes the clone" "$B" 0 setup '{"style":"mbr","fs":"FAT32","label":"M"}'
    gone "$B"; gone "$A"
    rm -f -- "${W:?}/${fs:?}.pcl" "${W:?}/broken.pcl" "${W:?}/a-${fs:?}.img" "${W:?}/b-${fs:?}.img"
}

# hook <lines>: a program that runs between the plan and the apply
hook() { printf '#!/bin/bash\n%s\n' "$1" > "$W/hook"; }
untouched() { [ "$(cat "$W/before")" = "$(sum "$1")" ] && ok "  no byte of $2 changed" || no "  $2 changed"; }

wrong_disk() {
    echo "== another disk between the plan and the apply"
    local A B f op
    disk w1 300M; A=$D
    try 0 "a disk with a partition" "$A" 0 setup '{"style":"gpt","fs":"ext4","label":"W"}'
    try 0 "unmount" "$A" 1 letter '{"mount":false}'
    cp --sparse=always "$W/w1.img" "$W/w2.img"
    if [ $root = 1 ]; then
        # another file in the same loop device: the same size, the same GUIDs, the same partitions
        hook "losetup -d $A && losetup -P $A $W/w2.img && udevadm settle && sleep 2; sha256sum < $W/w2.img > $W/before"
        for op in 'format {"fs":"ext4"}' 'delete {}' 'label {"label":"q"}' "resize {\"size\":$((100 * M))}"; do
            gone "$A"; again "$A" "$W/w1.img"
            DISKS_BEFORE_APPLY="bash $W/hook" try 3 "a copy of the disk in its place: ${op%% *}" "$A" 1 "${op%% *}" "${op#* }"; says '"code":"identity"' "the code is identity"
            untouched "$W/w2.img" "the other disk"
        done
        gone "$A"; again "$A" "$W/w1.img"
        try 0 "make room" "$A" 1 resize "{\"size\":$((200 * M))}"
        hook "echo 'start=460800,size=20480' | sfdisk --append -q --no-reread --no-tell-kernel $A; partx -a -n 2 $A; udevadm settle; sleep 2; sync; sha256sum < $W/w1.img > $W/before"
        DISKS_BEFORE_APPLY="bash $W/hook" try 3 "a new partition after the plan" "$A" 1 format '{"fs":"ext4"}'; says '"code":"identity"' "the code is identity"
        untouched "$W/w1.img" "the disk"
        hook "mkfs.ext4 -q -F ${A}p1; udevadm settle; sleep 2; sync; sha256sum < $W/w1.img > $W/before"
        DISKS_BEFORE_APPLY="bash $W/hook" try 3 "another file system after the plan" "$A" 1 delete '{}'; says '"code":"identity"' "the code is identity"
        untouched "$W/w1.img" "the disk"
        # the target of a clone
        disk w3 400M; B=$D
        truncate -s 400M "$W/w4.img"; mkfs.ext4 -q -F "$W/w4.img"
        hook "losetup -d $B && losetup -P $B $W/w4.img && udevadm settle && sleep 2; sha256sum < $W/w4.img > $W/before"
        DISKS_BEFORE_APPLY="bash $W/hook" try 3 "another target of a clone" "$A" 0 clone "{\"target\":@TARGET:$B@,\"grow\":false}"; says '"code":"identity"' "the code is identity"
        untouched "$W/w4.img" "the target"
        gone "$B"
    fi
    # a file that is open: busy, and nothing is written
    [ -n "$(where "$A" 1)" ] || try 0 "mount" "$A" 1 letter '{"mount":true}'
    f=$(where "$A" 1)/open; echo x > "$f"; exec 9< "$f"
    try 3 "format with an open file" "$A" 1 format '{"fs":"ext4"}'; says '"code":"busy"' "the code is busy"
    exec 9<&-
    [ "$(cat "$f" 2>/dev/null)" = x ] && ok "  the file is still there" || no "  the file is gone"
    gone "$A"
}

helper_alone() {
    [ $root = 1 ] || return 0
    echo "== ConquerorAdmin disks, with jobs that the session does not send"
    local A before; disk h1 300M; A=$D
    try 0 "a disk with a partition" "$A" 0 setup '{"style":"gpt","fs":"ext4","label":"H"}'
    try 0 "unmount" "$A" 1 letter '{"mount":false}'
    sync; before=$(sum "$W/h1.img")
    is "each wrong value gives a refusal" python3 "$here/test_disks_admin.py" "$bin/ConquerorAdmin" "$A" "$W"
    sed 's/^/      /' "$W/is"
    [ "$before" = "$(sum "$W/h1.img")" ] && ok "no byte of the disk changed" || no "the disk changed"
    gone "$A"
}

old_tables() {
    echo "== MBR, a file system without a table, swap"
    local A B
    disk m1 1200M; A=$D
    try 0 "set up with MBR" "$A" 0 setup '{"style":"mbr","fs":"FAT32","label":"MBR"}'
    fill "$A" 1
    try 0 "shrink FAT32 in MBR" "$A" 1 resize "{\"size\":$((400 * M))}"
    same "MBR, shrink" "$A" 1
    if [ $root = 1 ]; then
        need "$A"
        { echo "start=$((450 * 2048)),size=$((600 * 2048)),type=5"; echo "start=$((1060 * 2048)),size=$((50 * 2048)),type=82"; echo "start=$((451 * 2048)),size=$((150 * 2048)),type=83"; } > "$W/t"
        sfdisk --append -q --no-reread --no-tell-kernel "$A" < "$W/t" > "$W/out" 2>&1 || no "sfdisk"
        partx -u "$A"; partx -a "$A" 2>/dev/null; udevadm settle; sleep 1
        need "${A}p3"; mkswap "${A}p3" > /dev/null; udevadm settle; sleep 1
        try 0 "format a logical partition" "$A" 5 format '{"fs":"ext4","label":"L1"}'
        try 0 "create a logical partition" "$A" 0 create "{\"offset\":$((700 * M)),\"size\":$((150 * M)),\"fs\":\"ext4\",\"label\":\"L2\",\"letter\":\"none\"}"
        [ "$(value logical "$(line "$A" 6)")" = 1 ] && ok "  it is logical, number 6" || no "  the logical partition"
        try 0 "delete the first logical partition" "$A" 5 delete '{}'
        [ "$(value label "$(line "$A" 5)")" = L2 ] && ok "  L2 has number 5 now" || no "  the number of L2"
        same "MBR, logical partitions" "$A" 1
        disk m2 1200M; B=$D
        try 0 "clone MBR with swap to a disk of the same size" "$A" 0 clone "{\"target\":@TARGET:$B@,\"grow\":false}"
        same "MBR, clone" "$B" 1
        [ -n "$(blkid -p -o value -s UUID "${A}p3")" ] && [ "$(blkid -p -o value -s UUID "${A}p3")" = "$(blkid -p -o value -s UUID "${B}p3")" ] && ok "  the swap has its UUID" || no "  the UUID of the swap"
        gone "$B"
        gone "$A"
        disk f1 200M; A=$D; need "$A"; mkfs.vfat -n WHOLE "$A" >/dev/null; udevadm settle; sleep 1
        [ "$(value start "$(line "$A" 1)")" = 0 ] && ok "a file system without a table is partition 1" || no "a file system without a table"
        try 2 "  delete is refused" "$A" 1 delete '{}'
        try 0 "  format as ext4" "$A" 1 format '{"fs":"ext4","label":"W2"}'
        [ "$(value fs "$(line "$A" 1)")" = ext4 ] && ok "  it is ext4" || no "  the type"
    fi
    gone "$A"
}

stops() {
    echo "== stops"
    local A B
    disk s1 3000M; A=$D
    try 0 "a disk with 3 GB" "$A" 0 setup '{"style":"gpt","fs":"ext4","label":"S"}'
    try 4 "stop a full format" "$A" 1 format '{"fs":"ext4","label":"Z","full":true}' 900
    [ -n "$(line "$A" 1)" ] && ok "  the partition is still there" || no "  the partition is gone"
    if [ $root = 1 ]; then
        try 0 "format" "$A" 1 format '{"fs":"ext4","label":"S"}'
        [ -n "$(where "$A" 1)" ] || try 0 "mount" "$A" 1 letter '{"mount":true}'
        fill "$A" 1
        head -c 700000000 /dev/urandom > "$(where "$A" 1)/more"; sync
        disk s2 3000M; B=$D
        try 4 "stop a clone" "$A" 0 clone "{\"target\":@TARGET:$B@,\"grow\":false}" 3000
        same "stop a clone, source" "$A" 1
        pgrep -a partclone > "$W/out" && no "partclone still runs" || ok "  partclone has ended"
        try 4 "stop a backup" "$A" 1 backup "{\"file\":\"$W/s.pcl\"}" 3000
        [ -e "$W/s.pcl" ] && no "  the image that is not complete is still there" || ok "  the image that is not complete is gone"
        gone "$B"
    fi
    gone "$A"
}

system_use() {
    [ "$guest" = 1 ] && [ $root = 1 ] || { echo "skip  the tests of the running system: only in the guest"; return; }
    echo "== disks of the running system, encryption, LVM and btrfs with two disks"
    local A B before got
    "$T" tool list > "$W/out"; cat "$W/out"
    grep -q "^disk /dev/vda .*serial=GUESTROOT .*system=1" "$W/out" && ok "the disk of / is a system disk" || no "the disk of /"
    grep -q "^disk /dev/nvme0n1 .*serial=GUESTNVME .*system=0 health=good" "$W/out" && ok "health of the NVMe disk" || no "health of NVMe"
    "$T" tool health /dev/sda > "$W/out"        # UDisks2 reads SMART of a SATA disk only on a request or after some minutes
    grep -q '"level":"good","detailed":true' "$W/out" && ok "health of the SATA disk" || { busctl call org.freedesktop.UDisks2 "$(busctl tree --list org.freedesktop.UDisks2 | grep 'drives/.*GUESTSATA')" org.freedesktop.UDisks2.Drive.Ata SmartUpdate 'a{sv}' 0 >> "$W/out" 2>&1
        # the SATA disk of QEMU has no SMART data for UDisks2: this is not a pass
        if grep -q "Operation not supported" "$W/out"; then echo "skip  health of SATA: UDisks2 cannot read SMART of this disk"; else no "health of SATA"; fi; }
    "$T" tool run /dev/vda 0 setup '{"style":"gpt"}' > "$W/out"; [ $? = 65 ] && ok "the test refuses /dev/vda" || no "the test does not refuse /dev/vda"
    disk y1 900M; A=$D
    try 0 "a disk" "$A" 0 setup '{"style":"gpt","fs":"ext4","label":"Y"}'
    try 0 "shrink" "$A" 1 resize "{\"size\":$((300 * M))}"; try 0 "unmount" "$A" 1 letter '{"mount":false}'
    need "${A}p1"; mount "${A}p1" /home; sleep 1
    try 2 "/home: format is locked" "$A" 1 format '{"fs":"ext4"}'; says '"id":"windows","status":"fail"' "the check is there"
    try 2 "/home: setup is locked" "$A" 0 setup '{"style":"gpt","fs":"ext4"}'
    umount /home
    mkdir -p "$W/m"; mount "${A}p1" "$W/m"; dd if=/dev/zero of="$W/m/swap" bs=1M count=40 status=none; chmod 600 "$W/m/swap"; mkswap "$W/m/swap" >/dev/null; swapon "$W/m/swap"; sleep 1
    try 2 "a swap file: delete is locked" "$A" 1 delete '{}'
    swapoff "$W/m/swap"; umount "$W/m"
    try 0 "create for LUKS" "$A" 0 create "{\"offset\":$((310 * M)),\"size\":$((200 * M)),\"fs\":\"ext4\",\"label\":\"c\",\"letter\":\"none\"}"
    need "${A}p2"; echo -n secret > "$W/key"; cryptsetup luksFormat -q --pbkdf pbkdf2 --pbkdf-force-iterations 1000 "${A}p2" "$W/key"; udevadm settle; sleep 2
    [ "$(value locked "$(line "$A" 2)")" = 1 ] && ok "LUKS is locked" || no "LUKS is locked"
    try 2 "locked LUKS: format is refused" "$A" 2 format '{"fs":"ext4"}'; says '"id":"bitlocker","status":"fail"' "the check is there"
    cryptsetup open --key-file "$W/key" "${A}p2" cqopen; mkfs.ext4 -q /dev/mapper/cqopen; udevadm settle; sleep 2
    [ "$(value locked "$(line "$A" 2)")" = 0 ] && [ "$(value encrypted "$(line "$A" 2)")" = 1 ] && ok "LUKS is open" || no "LUKS is open"
    mount /dev/mapper/cqopen /home; sleep 1
    try 2 "/home in LUKS: delete is locked" "$A" 2 delete '{}'; says '"id":"windows","status":"fail"' "the check is there"
    umount /home
    try 0 "open LUKS: format closes it first" "$A" 2 format '{"fs":"ext4","label":"p"}'
    [ -e /dev/mapper/cqopen ] && no "  LUKS is still open" || ok "  LUKS is closed"
    try 0 "create for LVM" "$A" 0 create "{\"offset\":$((520 * M)),\"size\":$((300 * M)),\"fs\":\"ext4\",\"label\":\"v\",\"letter\":\"none\"}"
    need "${A}p3"; wipefs -qa "${A}p3"; pvcreate -qqy "${A}p3" >/dev/null; vgcreate -qq cqtest "${A}p3" >/dev/null; lvcreate -qq -y -L 100M -n v cqtest >/dev/null; mkfs.ext4 -q /dev/cqtest/v; udevadm settle; sleep 2
    try 2 "LVM: delete is refused" "$A" 3 delete '{}'; says '"id":"raid","status":"fail"' "the check is there"
    mount /dev/cqtest/v /home; sleep 1
    try 2 "/home in LVM: the other partitions are locked too" "$A" 1 format '{"fs":"ext4"}'; says '"id":"windows","status":"fail"' "the check is there"
    umount /home; vgchange -qq -an cqtest >/dev/null 2>&1; vgremove -qqf cqtest >/dev/null 2>&1
    gone "$A"
    disk z1 400M; A=$D; disk z2 400M; B=$D; need "$A"; need "$B"
    mkfs.btrfs -q "$A" "$B"; udevadm settle; btrfs device scan >/dev/null; mount "$A" /home; udevadm settle; sleep 2
    try 2 "/home on btrfs with two disks: the first is locked" "$A" 0 setup '{"style":"gpt","fs":"ext4"}'
    try 2 "/home on btrfs with two disks: the second is locked" "$B" 0 setup '{"style":"gpt","fs":"ext4"}'; says '"id":"windows","status":"fail"' "the check is there"
    umount /home; sleep 1
    try 2 "btrfs with two disks is only for reading" "$B" 0 setup '{"style":"gpt","fs":"ext4"}'; says '"id":"raid","status":"fail"' "the check is there"
    gone "$A"; gone "$B"
    # a user without rights and without a desktop: polkit refuses
    disk n1 200M; A=$D; before=$(sum "$W/n1.img")
    runuser -u tester -- env DISKS_ONLY_BELOW="$W" "$T" tool run "$A" 0 setup '{"style":"gpt","fs":"ext4"}' > "$W/out" 2>&1; got=$?
    [ $got = 3 ] && ok "a normal user without a password gets no write" || no "a normal user without a password: exit $got"; says '"code":"denied"' "the code is denied"
    [ "$before" = "$(sum "$W/n1.img")" ] && ok "  no byte changed" || no "  the disk changed"
    gone "$A"
}

"$T" tool run /dev/sda 0 setup '{"style":"gpt"}' > /dev/null; [ $? = 65 ] || { echo "STOP: the guard of the test does not work"; exit 3; }
if [ $# -gt 0 ]; then for a in "$@"; do case $a in wrong_disk|helper_alone|old_tables|stops|system_use) $a ;; *) one_fs "$a" ;; esac; done
else
    system_use; wrong_disk; helper_alone; old_tables; stops
    for fs in ext4 btrfs xfs NTFS exFAT FAT32; do one_fs "$fs"; done
fi
echo "$good ok, $bad failed"
[ $bad = 0 ]
