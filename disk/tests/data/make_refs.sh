#!/bin/sh
# How the files of this folder were made (qemu-img 10.0.13 in a Debian 13 container, 2026-12-23). flat-flat.vmdk has the
# same bytes as disk.img, so it is not kept. Run in an empty folder /work:
# apt-get install qemu-utils dosfstools mtools e2fsprogs fdisk
set -eu
cd /work
rm -rf tree refs && mkdir -p tree/sub refs
i=0; while [ $i -lt 200 ]; do echo "line $i of a text that compresses well"; i=$((i+1)); done > tree/text.txt
# bytes that are the same on each run and do not compress
python3 -c 'import random,sys; random.seed(7); sys.stdout.buffer.write(bytes(random.getrandbits(8) for _ in range(40000)))' > tree/sub/noise.bin
truncate -s 8M raw.img
printf 'label: dos\nstart=2048, size=8192, type=6\nstart=10240, size=6144, type=83\n' | sfdisk -q raw.img
mkfs.vfat --offset 2048 -F 12 -i 1234ABCD -n FATPART raw.img 4096
mcopy -i raw.img@@1M -s tree/text.txt tree/sub ::
mke2fs -q -t ext4 -L extpart -d tree -E offset=5242880 -b 1024 -N 64 -O ^has_journal raw.img 3m
c() { out=$1; shift; qemu-img convert -f raw "$@" raw.img "refs/$out"; }
c fixed.vhd -O vpc -o subformat=fixed,force_size
c dynamic.vhd -O vpc -o subformat=dynamic,force_size
c dynamic.vhdx -O vhdx -o subformat=dynamic,block_size=1M
c fixed.vhdx -O vhdx -o subformat=fixed,block_size=1M
c sparse.vmdk -O vmdk -o subformat=monolithicSparse
c stream.vmdk -O vmdk -o subformat=streamOptimized
c flat.vmdk -O vmdk -o subformat=monolithicFlat
c v2.qcow2 -O qcow2 -o compat=0.10
c v3.qcow2 -O qcow2 -o compat=1.1
c zlib.qcow2 -c -O qcow2
c zstd.qcow2 -c -O qcow2 -o compression_type=zstd
cp raw.img refs/disk.img
for f in refs/*; do gzip -9 -n "$f"; done
ls -l refs
qemu-img --version | head -1
# The files media_* are the references for the start media (2026-12-24, on Windows 11). media_plain*.bin are made texts with numbers of x86
# calls. media_lzx15.bin and media_lzx21.bin are the data of a CAB file: makecab /D CompressionType=LZX /D CompressionMemory=15 (or 21).
# media_wim.lzx is such data without its header of 33 bits and with the block size as a WIM has it. media_xpress.bin comes from
# RtlCompressBuffer with COMPRESSION_FORMAT_XPRESS_HUFF. media_udf*.iso are discs of IMAPI2FS with UDF 1.02 and 2.50.
# ext4_4k.img (2026-12-24): mkfs.ext4 1.47.4 -b 4096 -I 256 -L FOURK -d <folder with folder/file1.txt to file40.txt and numbers.txt> with 24 MiB.
