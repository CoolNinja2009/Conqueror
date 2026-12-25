#!/bin/sh
# Makes small real file system images, without root, for the test disk/tests/fs_real.rs.
# Use: tools/linux/make_disk_images.sh <folder>
# Then: CONQUEROR_DISK_IMAGES=<folder> cargo test --release --test fs_real -- --nocapture
# Each image <name>.img has <name>.manifest: SHA-256, size and path of each file.
# Tools: e2fsprogs (mke2fs, debugfs), dosfstools and mtools, ntfs-3g (mkntfs, ntfscp), exfatprogs.
# NTFS gets folders only when ntfs-3g can mount an image as this user. exFAT needs mount.exfat-fuse.
# A missing tool skips its images.
set -eu
out=${1:?"Use: $0 <folder>"}
mkdir -p "$out"
out=$(cd "$out" && pwd)
work=$(mktemp -d)
mounted=""
cleanup() {
    [ -z "$mounted" ] || fusermount -u "$mounted" 2>/dev/null || true
    rm -rf "$work"
}
trap cleanup EXIT

have() { command -v "$1" >/dev/null 2>&1; }
random() { head -c "$2" /dev/urandom >"$1"; }
# note <manifest> <source file> <path in the image>
note() {
    printf '%s\t%s\t%s\n' "$(sha256sum "$2" | cut -d' ' -f1)" "$(stat -c %s "$2")" "$3" >>"$1"
}

src=$work/src
mkdir -p "$src"
random "$src/small" 300
random "$src/medium" 70001
random "$src/big" 1500000
random "$src/block" 16384
: >"$src/empty"
# data, a hole, data
random "$src/sparse" 8192
truncate -s 2M "$src/sparse"
printf 'end of the sparse file' >>"$src/sparse"
yes 'a line that compresses well' | head -c 300000 >"$src/text" || true
long='a long name with spaces, ümlauts and 漢字 that needs more than one entry.bin'

# A folder tree on a mounted file system: nested folders, fragmented and deleted files.
fill_mounted() {
    root=$1
    manifest=$2
    mkdir -p "$root/Docs/Ordner ü 漢字"
    for name in small medium empty text; do
        cp "$src/$name" "$root/Docs/$name"
        note "$manifest" "$src/$name" "/Docs/$name"
    done
    cp "$src/medium" "$root/Docs/Ordner ü 漢字/$long"
    note "$manifest" "$src/medium" "/Docs/Ordner ü 漢字/$long"
    cp --sparse=always "$src/sparse" "$root/sparse"
    note "$manifest" "$src/sparse" "/sparse"
    # two files that grow in turns have more than one piece
    : >"$work/a"
    : >"$work/b"
    i=0
    while [ $i -lt 40 ]; do
        for f in a b; do
            random "$work/piece" 16384
            cat "$work/piece" >>"$work/$f"
            cat "$work/piece" >>"$root/frag_$f"
            sync "$root/frag_$f"
        done
        i=$((i + 1))
    done
    note "$manifest" "$work/a" "/frag_a"
    note "$manifest" "$work/b" "/frag_b"
    cp "$src/medium" "$root/Docs/deleted"
    sync
    rm "$root/Docs/deleted"
}

if have mke2fs && have debugfs; then
    for kind in ext2 ext3 ext4 ext4inline; do
        img=$out/$kind.img
        manifest=$out/$kind.manifest
        rm -f "$img" "$manifest"
        truncate -s 48M "$img"
        case $kind in
        ext4inline) mke2fs -q -F -t ext4 -O inline_data -I 256 "$img" ;;
        ext2) mke2fs -q -F -t ext2 -b 1024 "$img" ;;
        *) mke2fs -q -F -t "$kind" "$img" ;;
        esac
        {
            echo 'mkdir Docs'
            echo 'mkdir "Docs/Ordner ü 漢字"'
            for name in small medium big empty text; do
                echo "write $src/$name Docs/$name"
            done
            echo "write $src/medium \"Docs/Ordner ü 漢字/$long\""
            echo "write $src/sparse sparse"
            # holes between small files, then a large file that fills them
            i=0
            while [ $i -lt 60 ]; do
                echo "write $src/block fill$i"
                i=$((i + 1))
            done
            i=0
            while [ $i -lt 60 ]; do
                echo "rm fill$i"
                i=$((i + 2))
            done
            echo "write $src/big fragmented"
        } >"$work/commands"
        debugfs -w -f "$work/commands" "$img" >/dev/null 2>&1
        for name in small medium big empty text; do
            note "$manifest" "$src/$name" "/Docs/$name"
        done
        note "$manifest" "$src/medium" "/Docs/Ordner ü 漢字/$long"
        note "$manifest" "$src/sparse" "/sparse"
        note "$manifest" "$src/big" "/fragmented"
        i=1
        while [ $i -lt 60 ]; do
            note "$manifest" "$src/block" "/fill$i"
            i=$((i + 2))
        done
    done
else
    echo "no mke2fs or debugfs: no ext images"
fi

if have mkfs.vfat && have mcopy; then
    for bits in 12 16 32; do
        img=$out/fat$bits.img
        manifest=$out/fat$bits.manifest
        rm -f "$img" "$manifest"
        case $bits in
        12) size=8M per=8 ;;
        16) size=32M per=2 ;;
        32) size=48M per=1 ;;
        esac
        truncate -s $size "$img"
        mkfs.vfat -F $bits -s $per "$img" >/dev/null
        export MTOOLS_SKIP_CHECK=1 LC_ALL=C.UTF-8
        mmd -i "$img" ::/Docs "::/Docs/Ordner ü 漢字"
        for name in small medium empty; do
            mcopy -i "$img" "$src/$name" "::/Docs/$name"
            note "$manifest" "$src/$name" "/Docs/$name"
        done
        mcopy -i "$img" "$src/medium" "::/Docs/Ordner ü 漢字/$long"
        note "$manifest" "$src/medium" "/Docs/Ordner ü 漢字/$long"
        i=0
        while [ $i -lt 60 ]; do
            mcopy -i "$img" "$src/block" "::/fill$i"
            i=$((i + 1))
        done
        i=0
        while [ $i -lt 60 ]; do
            mdel -i "$img" "::/fill$i"
            note "$manifest" "$src/block" "/fill$((i + 1))"
            i=$((i + 2))
        done
        mcopy -i "$img" "$src/big" ::/fragmented
        note "$manifest" "$src/big" "/fragmented"
    done
else
    echo "no mkfs.vfat or mcopy: no FAT images"
fi

mnt=$work/mnt
mkdir -p "$mnt"
if have mkntfs; then
    img=$out/ntfs.img
    manifest=$out/ntfs.manifest
    rm -f "$img" "$manifest"
    truncate -s 48M "$img"
    mkntfs -q -F -Q "$img" >/dev/null 2>&1
    if have ntfs-3g && ntfs-3g -o compression "$img" "$mnt" 2>/dev/null; then
        mounted=$mnt
        fill_mounted "$mnt" "$manifest"
        # many names make the folder use an index in clusters
        mkdir "$mnt/many" "$mnt/packed"
        i=0
        while [ $i -lt 300 ]; do
            cp "$src/small" "$mnt/many/a file with a long name, number $i"
            note "$manifest" "$src/small" "/many/a file with a long name, number $i"
            i=$((i + 1))
        done
        # the compression flag of a folder goes to its new files
        if have setfattr && setfattr -h -v 0x00000810 -n system.ntfs_attrib_be "$mnt/packed" 2>/dev/null; then
            cp "$src/text" "$mnt/packed/text"
            note "$manifest" "$src/text" "/packed/text"
        fi
        fusermount -u "$mnt"
        mounted=""
    elif have ntfscp; then
        echo "no NTFS mount: ntfs.img has files in the root folder only"
        for name in small medium big empty text; do
            ntfscp -q "$img" "$src/$name" "$name"
            note "$manifest" "$src/$name" "/$name"
        done
    fi
else
    echo "no mkntfs: no NTFS image"
fi

if have mkfs.exfat && have mount.exfat-fuse; then
    img=$out/exfat.img
    manifest=$out/exfat.manifest
    rm -f "$img" "$manifest"
    truncate -s 48M "$img"
    mkfs.exfat "$img" >/dev/null
    if mount.exfat-fuse "$img" "$mnt" 2>/dev/null; then
        mounted=$mnt
        fill_mounted "$mnt" "$manifest"
        fusermount -u "$mnt"
        mounted=""
    else
        echo "no exFAT mount: no exFAT image"
        rm -f "$img"
    fi
else
    echo "no mkfs.exfat or mount.exfat-fuse: no exFAT image"
fi

ls -l "$out"
