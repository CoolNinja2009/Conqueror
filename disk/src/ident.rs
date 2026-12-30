//! `identify`: what the first sectors of each partition are.
use serde_json::{json, Value};

use crate::dev::{read_bytes, Dev};
use crate::fs::{fat, u16le, u32le, u8at};
use crate::job::{Fail, Job};
use crate::table::{self, Partition};

#[derive(Debug, Clone, PartialEq)]
pub struct Found {
    pub kind: &'static str,
    pub text: String,
}
fn found(kind: &'static str, text: impl Into<String>) -> Found {
    Found { kind, text: text.into() }
}

const BITLOCKER_GO: [u8; 16] = [0x3b, 0xd6, 0x67, 0x49, 0x29, 0x2e, 0xd8, 0x4a, 0x83, 0x99, 0xf6, 0xa3, 0x39, 0xe3, 0xd0, 0x01];
const RAID_MAGIC: u32 = 0xa92b_4efc;

/// Bytes at `at` of the device. Empty when they cannot be read.
fn get(dev: &dyn Dev, at: u64, len: u64) -> Vec<u8> {
    let len = len.min(dev.size().saturating_sub(at));
    read_bytes(dev, at, len as usize).unwrap_or_default()
}
/// The first 256 KiB, and true when all of it is readable. A sector that nobody can read must not hide the marks before and behind it: it
/// becomes zeros. A disk can need seconds for each bad sector, so after some of them a bad block of 4 KiB becomes zeros as a whole.
fn start(dev: &dyn Dev) -> (Vec<u8>, bool) {
    let most = dev.size().min(256 * 1024);
    let head = get(dev, 0, most);
    if head.len() as u64 == most {
        return (head, true);
    }
    let mut head = Vec::new();
    let mut left = 16u32;
    for size in (0..most).step_by(4096).map(|at| (most - at).min(4096)) {
        let at = head.len() as u64;
        let part = get(dev, at, size);
        if !part.is_empty() {
            head.extend(part);
            continue;
        }
        if left == 0 {
            head.resize(head.len() + size as usize, 0);
            continue;
        }
        let sector = u64::from(dev.sector().max(512));
        for n in (0..size).step_by(sector as usize) {
            let len = (size - n).min(sector);
            let one = get(dev, at + n, len);
            left = left.saturating_sub(u32::from(one.is_empty()));
            head.extend(if one.is_empty() { vec![0; len as usize] } else { one });
        }
    }
    (head, false)
}
fn has(b: &[u8], at: usize, what: &[u8]) -> bool {
    b.get(at..at + what.len()) == Some(what)
}

/// True when a volume that looks like FAT is a drive of BitLocker To Go.
pub fn bitlocker_go(head: &[u8]) -> bool {
    has(head, 3, b"MSWIN4.1") && [160, 424].iter().any(|at| has(head, *at, &BITLOCKER_GO))
}

/// The signature at the start of the device.
fn at_start(head: &[u8]) -> Option<Found> {
    if has(head, 0, b"LUKS\xba\xbe") {
        let version = u16::from_be_bytes([u8at(head, 6), u8at(head, 7)]);
        return Some(found("luks", format!("LUKS {version} encryption")));
    }
    if has(head, 3, b"-FVE-FS-") {
        return Some(found("bitlocker", "BitLocker encryption"));
    }
    if bitlocker_go(head) {
        return Some(found("bitlocker", "BitLocker To Go encryption"));
    }
    if (0..4).any(|s| has(head, s * 512, b"LABELONE") && has(head, s * 512 + 24, b"LVM2 001")) {
        return Some(found("lvm", "LVM physical volume"));
    }
    if has(head, 3, b"NTFS    ") {
        return Some(found("ntfs", "NTFS"));
    }
    if has(head, 3, b"EXFAT   ") {
        return Some(found("exfat", "exFAT"));
    }
    if has(head, 3, b"ReFS\0\0\0\0") {
        return Some(found("refs", "ReFS"));
    }
    if has(head, 0, b"XFSB") {
        return Some(found("xfs", "XFS"));
    }
    if has(head, 0, b"hsqs") {
        return Some(found("squashfs", "SquashFS"));
    }
    if has(head, 32, b"NXSB") {
        return Some(found("apfs", "APFS container"));
    }
    if has(head, 0x10040, b"_BHRfS_M") {
        return Some(found("btrfs", "Btrfs"));
    }
    if head.len() >= 1028 && u32le(head, 1024) == 0xF2F5_2010 {
        return Some(found("f2fs", "F2FS"));
    }
    if has(head, 1024, b"H+\x00\x04") || has(head, 1024, b"HX\x00\x05") {
        return Some(found("hfsplus", "HFS+"));
    }
    if [4096usize, 8192, 16384, 65536].iter().any(|p| has(head, p - 10, b"SWAPSPACE2") || has(head, p - 10, b"SWAP-SPACE")) {
        return Some(found("swap", "Linux swap"));
    }
    if has(head, 32769, b"CD001") {
        return Some(found("iso9660", "ISO 9660 (CD or DVD image)"));
    }
    if u16le(head, 1080) == 0xEF53 && u32le(head, 1048) <= 6 {
        let (compat, incompat) = (u32le(head, 1116), u32le(head, 1120));
        let name = if incompat & 0x2C0 != 0 { "ext4" } else if compat & 4 != 0 { "ext3" } else { "ext2" };
        return Some(found("ext", name));
    }
    if u16le(head, 510) == 0xAA55 && fat::looks_like(head) {
        let name = if u16le(head, 22) == 0 { "FAT32" } else if has(head, 54, b"FAT12") { "FAT12" } else { "FAT16" };
        return Some(found("fat", name));
    }
    None
}

/// Linux software RAID. Version 1.1 is at the start, 1.2 at 4 KiB, 1.0 and 0.90 near the end.
fn mdraid(dev: &dyn Dev, head: &[u8]) -> Option<Found> {
    let raid = |version: &str| Some(found("mdraid", format!("Linux RAID member (version {version})")));
    let one = |b: &[u8]| b.len() >= 8 && u32le(b, 0) == RAID_MAGIC && u32le(b, 4) == 1;
    if head.len() >= 4104 && one(&head[4096..]) {
        return raid("1.2");
    }
    if one(head) {
        return raid("1.1");
    }
    let sectors = dev.size() / 512;
    if sectors >= 256 {
        if one(&get(dev, ((sectors - 16) & !7) * 512, 4096)) {
            return raid("1.0");
        }
        let old = get(dev, ((sectors & !127) - 128) * 512, 4096);
        if old.len() >= 8 && u32le(&old, 0) == RAID_MAGIC && u32le(&old, 4) == 0 {
            return raid("0.90");
        }
    }
    None
}

/// What has the bytes of a partition in which the start of an old file system is still there: an encryption, a volume group, a RAID member, a
/// pool, or a second file system. The map of the old file system does not say which bytes are in use then. A RAID member with its mark at the
/// end is not in the list, because its file system is in use. None: the file system at the start has the bytes, or there is none.
pub fn over(dev: &dyn Dev) -> Option<String> {
    let head = start(dev).0;
    let one = |at: usize| u32le(&head, at) == RAID_MAGIC && u32le(&head, at + 4) == 1;
    if one(0) || one(4096) {
        return Some("a Linux RAID".into());
    }
    if zfs(&head) {
        return Some("a ZFS pool".into());
    }
    let first = at_start(&head)?;
    if matches!(first.kind, "luks" | "lvm") {
        return Some(first.text);
    }
    let old = matches!(first.kind, "ntfs" | "exfat" | "fat") || first.kind == "ext" && u16le(&head, 510) == 0xAA55 && fat::looks_like(&head);
    let second = u16le(&head, 1080) == 0xEF53 && u32le(&head, 1048) <= 6 || u32le(&head, 1024) == 0xF2F5_2010 || has(&head, 1024, b"H+\x00\x04") || has(&head, 1024, b"HX\x00\x05");
    (old && second).then(|| "more than one file system".into())
}

/// The labels of ZFS: the uberblocks are in the second half of the first 256 KiB.
fn zfs(head: &[u8]) -> bool {
    head.get(128 * 1024..).is_some_and(|u| u.as_chunks::<1024>().0.iter().any(|c| c[..8] == 0x00ba_b10c_u64.to_le_bytes() || c[..8] == 0x00ba_b10c_u64.to_be_bytes()))
}

/// Bits of entropy for each byte.
fn entropy(b: &[u8]) -> f64 {
    let mut count = [0u32; 256];
    for c in b {
        count[usize::from(*c)] += 1;
    }
    let n = b.len() as f64;
    count.iter().filter(|c| **c > 0).map(|c| f64::from(*c) / n).map(|p| -p * p.log2()).sum()
}

/// What the device (a partition or a full disk) has.
pub fn identify(dev: &dyn Dev) -> Result<Found, Fail> {
    // give the error of the read, before the search for good sectors: a disk that is gone has none
    read_bytes(dev, 0, dev.size().min(512) as usize)?;
    let (head, whole) = start(dev);
    if let Some(f) = mdraid(dev, &head) {
        return Ok(f);
    }
    if let Some(f) = at_start(&head) {
        return Ok(f);
    }
    if zfs(&head) {
        return Ok(found("zfs", "ZFS pool member"));
    }
    // samples from the start, the middle and near the end
    let third = dev.size() / 2 / 4096 * 4096;
    let samples = [head[..head.len().min(64 * 1024)].to_vec(), get(dev, third, 64 * 1024), get(dev, dev.size().saturating_sub(128 * 1024) / 4096 * 4096, 64 * 1024)];
    let full: Vec<&Vec<u8>> = samples.iter().filter(|s| s.len() >= 4096).collect();
    if whole && !head.is_empty() && samples.iter().chain([&head]).all(|s| s.iter().all(|c| *c == 0)) {
        return Ok(found("empty", "Empty (zeros)"));
    }
    if !full.is_empty() && full.iter().all(|s| entropy(s) > 7.9) {
        return Ok(found("random", "Random data: it can be encrypted (VeraCrypt) or erased"));
    }
    Ok(found("unknown", "Unknown content"))
}

/// Storage Spaces and dynamic disks have their names only in the type of the partition.
pub fn by_type(p: &Partition) -> Option<Found> {
    if p.mbr_type == Some(0x42) {
        return Some(found("ldm", "Windows dynamic disk"));
    }
    match p.type_guid.map(|g| table::guid_name(&g)) {
        Some("Storage Spaces") => Some(found("spaces", "Storage Spaces member")),
        Some("Windows dynamic disk data" | "Windows dynamic disk metadata") => Some(found("ldm", "Windows dynamic disk")),
        _ => None,
    }
}

pub fn run(job: &Job) -> Result<Value, Fail> {
    job.only(&[])?;
    let dev = job.open()?;
    read_bytes(&*dev, 0, dev.size().min(512) as usize)?;
    let t = table::read(&*dev);
    let mut parts = t.partitions(&*dev);
    if let Some(one) = job.part {
        parts.retain(|p| p.start == one.start);
    } else if t.style == table::Style::None {
        parts.push(Partition { n: 0, start: 0, length: dev.size(), mbr_type: None, type_guid: None, name: String::new() });
    }
    let count = parts.len();
    for (i, p) in parts.into_iter().enumerate() {
        job.alive()?;
        job.progress("identify", i as u64, count as u64, 0);
        let window = crate::dev::Window::new(dev.clone(), p.start, p.length);
        let f = match by_type(&p) {
            Some(f) => f,
            None => identify(&window).unwrap_or_else(|_| found("unknown", "The start of the partition cannot be read")),
        };
        job.row(json!({"part": p.n, "start": p.start, "kind": f.kind, "text": f.text}));
    }
    Ok(json!({"count": count}))
}
