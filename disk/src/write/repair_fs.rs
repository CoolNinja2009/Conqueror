//! The repairs of the first sectors of a file system: the boot sector of NTFS, FAT32 and exFAT, the first records of the MFT, a FAT, and the
//! superblock of ext with its group descriptors. This file only reads, and makes the new bytes. `repair.rs` does the rest.
//!
//! The proof of each repair is a structure in another place: the MFT, the FAT, the folders or the root folder.
use std::sync::Arc;

use super::change::{no, Random, Stop};
use super::repair::What;
use crate::dev::{read_bytes, Dev};
use crate::fs::{self, u16le, u32le, u64le, u8at, Bits, FileSystem, Walk};
use crate::image::crc32c;
use crate::recover::patch::Patch;
use crate::recover::volume::{ext_copies, ext_length, ext_place, ext_sum, fat_proof, fat_start, mft_record, ntfs_shape, NtfsShape};

/// The new bytes of a repair, in stages: (place in the partition, whole sectors).
pub struct Fix {
    pub step: &'static str,
    pub fs: &'static str,
    pub stages: Vec<(u64, Vec<u8>)>,
    pub notes: Vec<(&'static str, String)>,
}

type Part = Arc<dyn Dev>;
const GOOD: &str = "This part of the file system is good.";
const NO_COPY: &str = "The copy is damaged too, or it is missing.";
const RECOVER: &str = "Copy the files to another disk with Recover files.";

pub fn make(what: &What, part: &Part, hidden: u64, random: &mut Random) -> Result<Fix, Stop> {
    match what {
        What::Boot { values: false } => boot_from_copy(part),
        What::Boot { values: true } => boot_from_values(part, hidden, random),
        What::Mirror => mirror(part),
        What::Fat => fat(part),
        _ => ext(part),
    }
}

/// The bytes at `at`. Empty when the disk can't read them.
fn get(part: &Part, at: u64, len: u64) -> Vec<u8> {
    read_bytes(&**part, at, len as usize).unwrap_or_default()
}

/// The bytes at `at`. A sector that the disk can't read is zeros, and the sectors around it keep their bytes.
fn pieces(part: &Part, at: u64, len: u64) -> Vec<u8> {
    let whole = get(part, at, len);
    if !whole.is_empty() {
        return whole;
    }
    let sector = u64::from(part.sector());
    let (from, end) = (at / sector * sector, (at + len).next_multiple_of(sector));
    let all: Vec<u8> = (from..end).step_by(sector as usize).flat_map(|at| Some(get(part, at, sector)).filter(|b| !b.is_empty()).unwrap_or_else(|| vec![0; sector as usize])).collect();
    all[(at - from) as usize..(at - from + len) as usize].to_vec()
}

/// The sector at `at` with `head` as its first bytes. The rest stays.
fn over(part: &Part, at: u64, head: &[u8]) -> Vec<u8> {
    let sector = u64::from(part.sector());
    let len = (head.len() as u64).next_multiple_of(sector);
    let mut b = get(part, at, len);
    b.resize(len as usize, 0);
    b[..head.len()].copy_from_slice(head);
    b
}

/// True when the file system opens with the new bytes, and its root folder is there.
fn proved(part: &Part, new: &[(u64, Vec<u8>)]) -> bool {
    let Ok(f) = fs::open(Arc::new(Patch::new(part.clone(), new.to_vec()))) else { return false };
    let mut root = false;
    let _ = f.walk(Walk::default(), &mut |_, _| Ok(()), &mut |e| {
        root |= e.folder && !e.extents.is_empty();
        Err(crate::job::Fail::stopped())
    });
    root || matches!(f.kind(), fs::Kind::Fat12 | fs::Kind::Fat16)
}

/// The MFT or its mirror is where the boot sector says.
fn ntfs_proof(part: &Part, b: &[u8]) -> Option<NtfsShape> {
    let s = ntfs_shape(b).filter(|s| s.sectors.checked_mul(s.sector).is_some_and(|n| n <= part.size()))?;
    let there = |c: u64| c.checked_mul(s.cluster).is_some_and(|at| mft_record(&get(part, at, s.record), 0));
    (there(s.mft) || there(s.mirror)).then_some(s)
}

fn fat32(b: &[u8]) -> bool {
    fs::fat::looks_like(b) && u16le(b, 510) == 0xAA55 && u16le(b, 22) == 0
}

/// A file system of another kind that starts here. An old copy at the end, or an old MFT, stays after a format with another file system.
fn other(part: &Part, kind: &str) -> Option<String> {
    let head = pieces(part, 0, 2048);
    if head.get(3..11) == Some(b"-FVE-FS-") {
        return Some("BitLocker".into());
    }
    if (0..4).any(|n| get(part, n * 512, 512).starts_with(b"LABELONE")) {
        return Some("LVM".into());
    }
    let ext = head.get(1024..).is_some_and(|s| ext_place(s).is_some_and(|p| p.0 == 1024) && ext_sum(s) && ext_length(s).is_some_and(|n| n <= part.size()));
    let found = crate::recover::parts::at(part, 0).map(|f| f.fs).or(ext.then_some("ext4"));
    found.filter(|f| !f.starts_with(kind)).map(str::to_string)
}
/// Stops a repair when more than one kind of file system could be the right one.
fn only(part: &Part, kind: &str) -> Result<(), Stop> {
    match other(part, kind) {
        None => Ok(()),
        Some(o) => no("other_fs", format!("This partition also has the start of another file system ({o}). A repair could damage it, so Conqueror changes nothing."), RECOVER),
    }
}

/// The boot region of exFAT at `at`, when its checksum is right and the FAT is at its place.
fn exfat_at(part: &Part, bps: u64, at: u64) -> Option<Vec<u8>> {
    let r = get(part, at, 12 * bps);
    let sum = r.len() as u64 == 12 * bps && r.get(3..11) == Some(b"EXFAT   ") && u16le(&r, 510) == 0xAA55 && 1u64 << u8at(&r, 108).min(20) == bps && crate::boot::exfat_checksum(&r[..11 * bps as usize]) == u32le(&r, 11 * bps as usize);
    let fat = (u64::from(u32le(&r, 80))).saturating_mul(bps);
    (sum && get(part, fat, 8).starts_with(&[0xF8, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF])).then_some(r)
}
/// The boot sector is good.
fn boot_ok(part: &Part, head: &[u8]) -> bool {
    ntfs_proof(part, head).is_some() || fat32(head) && fat_proof(&**part, head) || exfat_sizes(part).any(|b| exfat_at(part, b, 0).is_some())
}
fn exfat_sizes(part: &Part) -> impl Iterator<Item = u64> {
    let sector = u64::from(part.sector());
    [512u64, 1024, 2048, 4096].into_iter().filter(move |b| b % sector == 0)
}

fn boot_from_copy(part: &Part) -> Result<Fix, Stop> {
    let sector = u64::from(part.sector());
    let head = get(part, 0, 512);
    let make = |fs, stages: Vec<(u64, Vec<u8>)>| {
        if !proved(part, &stages) {
            return no("proof", "The copy of the boot sector doesn't lead to a file system that Conqueror can read.", RECOVER);
        }
        Ok(Fix { step: "boot", fs, stages, notes: Vec::new() })
    };
    // a good boot sector stays, also when its copy is different
    if boot_ok(part, &head) {
        return no("good", GOOD, "");
    }
    if fs::fat::looks_like(&head) && u16le(&head, 510) == 0xAA55 && u16le(&head, 22) != 0 {
        return no("no_copy", "FAT12 and FAT16 have no copy of the boot sector.", RECOVER);
    }
    let end = (part.size() / sector - 1) * sector;
    let last = get(part, end, sector);
    if ntfs_proof(part, &last).is_some() {
        only(part, "ntfs")?;
        return make("ntfs", vec![(0, last)]);
    }
    for bps in exfat_sizes(part) {
        if let Some(r) = exfat_at(part, bps, 12 * bps) {
            only(part, "exfat")?;
            return make("exfat", vec![(0, r)]);
        }
    }
    for bps in [512, sector] {
        let copy = get(part, 6 * bps, 512);
        if fat32(&copy) && u64::from(u16le(&copy, 11)) == bps && fat_proof(&**part, &copy) {
            only(part, "fat32")?;
            let mut stages = vec![(0, over(part, 0, &copy))];
            // the second sector tells the free space, and the third one has more start code
            let info = |b: &[u8]| u32le(b, 0) == 0x4161_5252 && u32le(b, 484) == 0x6141_7272 && u16le(b, 510) == 0xAA55;
            let second = get(part, 7 * bps, 512);
            if bps == sector && u16le(&copy, 48) == 1 && !info(&get(part, bps, 512)) && info(&second) {
                stages.push((bps, over(part, bps, &second)));
            }
            return make("fat32", stages);
        }
    }
    no("no_copy", "Conqueror finds no good copy of a boot sector in this partition.", "Try the repair from the values of the file system.")
}

fn put(b: &mut [u8], at: usize, v: &[u8]) {
    b[at..at + v.len()].copy_from_slice(v);
}

/// int 18h: the BIOS tries the next disk. Then hlt, in a loop. The start code of Windows is not in a new boot sector.
const NO_START: [u8; 5] = [0xCD, 0x18, 0xF4, 0xEB, 0xFD];

fn boot_from_values(part: &Part, hidden: u64, random: &mut Random) -> Result<Fix, Stop> {
    if boot_ok(part, &get(part, 0, 512)) {
        return no("good", GOOD, "");
    }
    let (fs, stages) = match (ntfs_values(part, hidden, random)?, fat_values(part, hidden, random)?) {
        (Some(_), Some(_)) => return no("other_fs", "This partition has the structures of NTFS and of FAT32. Conqueror can't know which one is old.", RECOVER),
        (Some(s), None) => ("ntfs", s),
        (None, s) => match s {
            Some(s) => ("fat32", s),
            None => return no("values", "Conqueror doesn't find the MFT of NTFS or the FATs and folders of FAT32 at a usual place.", RECOVER),
        },
    };
    only(part, fs)?;
    if !proved(part, &stages) {
        return no("proof", "The new boot sector doesn't lead to a file system that Conqueror can read.", RECOVER);
    }
    let note = "The new boot sector has no start code and a new serial number. A Windows on this partition needs its start files again.";
    Ok(Fix { step: "boot", fs, stages, notes: vec![("new_boot", note.into())] })
}

/// An attribute of an MFT record: (name length, the bytes of the attribute).
fn attributes(r: &[u8], kind: u32) -> Vec<&[u8]> {
    let mut list = Vec::new();
    let mut at = usize::from(u16le(r, 20));
    while at + 16 <= r.len() && u32le(r, at) != u32::MAX {
        let len = u32le(r, at + 4) as usize;
        if len < 24 || len % 8 != 0 || at + len > r.len() {
            break;
        }
        if u32le(r, at) == kind {
            list.push(&r[at..at + len]);
        }
        at += len;
    }
    list
}
/// The first run of an attribute with its own clusters: (first cluster, number of clusters).
fn first_run(a: &[u8]) -> Option<(u64, u64)> {
    let at = usize::from(u16le(a, 32));
    let (n, o) = (usize::from(u8at(a, at) & 15), usize::from(u8at(a, at) >> 4));
    if u8at(a, 8) != 1 || !(1..=8).contains(&n) || !(1..=8).contains(&o) || at + 1 + n + o > a.len() {
        return None;
    }
    let value = |b: &[u8]| b.iter().rev().fold(0u64, |v, c| v << 8 | u64::from(*c));
    let (len, first) = (value(&a[at + 1..at + 1 + n]), value(&a[at + 1 + n..at + 1 + n + o]));
    (first < 1 << 48 && len > 0 && len < 1 << 48).then_some((first, len))
}

/// The bytes of a record with its fixups done.
fn fixed(mut r: Vec<u8>) -> Vec<u8> {
    let (at, count) = (usize::from(u16le(&r, 4)), usize::from(u16le(&r, 6)));
    for i in 1..count {
        let two = [u8at(&r, at + i * 2), u8at(&r, at + i * 2 + 1)];
        if let Some(b) = r.get_mut(i * 512 - 2..i * 512) {
            b.copy_from_slice(&two);
        }
    }
    r
}

/// NTFS: the MFT describes itself. Its first record tells the first cluster of the MFT, and the place of that record tells the cluster size.
fn ntfs_values(part: &Part, hidden: u64, random: &mut Random) -> Result<Option<Vec<(u64, Vec<u8>)>>, Stop> {
    let bps = u64::from(part.sector());
    let sizes = || (9..=21u32).map(|n| 1u64 << n).filter(|c| *c >= bps);
    // the places that the format of Windows uses for the MFT and for its mirror
    let mut places: Vec<u64> = sizes().flat_map(|c| [2 * c, 4 * c, 786_432 * c, part.size() / bps / (c / bps) / 2 * c]).filter(|p| *p + 4096 <= part.size()).collect();
    places.sort_unstable();
    places.dedup();
    let mut found = Vec::new();
    for place in places {
        for record in [1024u64, 4096] {
            let r = get(part, place, record);
            if !mft_record(&r, 0) || u64::from(u32le(&r, 28)) != record {
                continue;
            }
            let r = fixed(r);
            let Some((mft, length)) = attributes(&r, 0x80).into_iter().find(|a| u8at(a, 9) == 0).and_then(first_run) else { continue };
            for cluster in sizes() {
                let Some(at) = mft.checked_mul(cluster).filter(|a| *a < part.size()) else { continue };
                // nine records in one piece: the MFT itself, its mirror, the root folder and the list of bad clusters
                if length * cluster < 9 * record || !mft_record(&get(part, at, record), 0) {
                    continue;
                }
                let one = |n: u64| Some(get(part, at + n * record, record)).filter(|r| mft_record(r, n as u32) && n != 0).map(fixed);
                let (Some(second), Some(root), Some(bad)) = (one(1), one(5), one(8)) else { continue };
                let Some((mirror, _)) = attributes(&second, 0x80).into_iter().find_map(first_run) else { continue };
                if !mirror.checked_mul(cluster).is_some_and(|m| mft_record(&get(part, m, record), 0)) {
                    continue;
                }
                // the stream $Bad is as long as all clusters together
                let clusters = attributes(&bad, 0x80).iter().filter(|a| u8at(a, 8) == 1 && u8at(a, 9) == 4).map(|a| u64le(a, 48) / cluster).next().unwrap_or(0);
                let index = attributes(&root, 0x90).first().map_or(0, |a| u32le(a, usize::from(u16le(a, 20)) + 8));
                let per = cluster / bps;
                if clusters == 0 || clusters > part.size() / cluster || !index.is_power_of_two() || !(512..=65536).contains(&index) {
                    continue;
                }
                let all = part.size() / bps - 1;
                let total = if all / per == clusters { all } else { clusters * per };
                let v = (cluster, record, mft, mirror, total, index);
                if !found.contains(&v) {
                    found.push(v);
                }
            }
        }
    }
    let [(cluster, record, mft, mirror, total, index)] = found[..] else { return Ok(None) };
    let mut serial = [0; 8];
    random(&mut serial)?;
    let mut b = vec![0; bps as usize];
    // a size that is smaller than a cluster is a power of two, as a negative number
    let size = |n: u64| if n >= cluster { (n / cluster) as u8 } else { (n.trailing_zeros() as u8).wrapping_neg() };
    put(&mut b, 0, &[0xEB, 0x52, 0x90]);
    put(&mut b, 3, b"NTFS    ");
    put(&mut b, 11, &(bps as u16).to_le_bytes());
    let per = cluster / bps;
    b[13] = if per <= 128 { per as u8 } else { (per.trailing_zeros() as u8).wrapping_neg() };
    b[21] = 0xF8;
    put(&mut b, 24, &63u16.to_le_bytes());
    put(&mut b, 26, &255u16.to_le_bytes());
    put(&mut b, 28, &u32::try_from(hidden).unwrap_or(u32::MAX).to_le_bytes());
    put(&mut b, 36, &[0x80, 0, 0x80, 0]);
    put(&mut b, 40, &total.to_le_bytes());
    put(&mut b, 48, &mft.to_le_bytes());
    put(&mut b, 56, &mirror.to_le_bytes());
    b[64] = size(record);
    b[68] = size(u64::from(index));
    put(&mut b, 72, &serial);
    put(&mut b, 84, &NO_START);
    put(&mut b, 510, &[0x55, 0xAA]);
    // the copy is at the sector after the last one of the volume. It is outside of all clusters only when the volume fills the partition.
    let mut stages = Vec::new();
    if total == part.size() / bps - 1 {
        stages.push((total * bps, b.clone()));
    }
    stages.push((0, b));
    Ok(Some(stages))
}

/// FAT32: two FATs that start the same tell their own places. The first folders tell the cluster size.
fn fat_values(part: &Part, hidden: u64, random: &mut Random) -> Result<Option<Vec<(u64, Vec<u8>)>>, Stop> {
    let bps = u64::from(part.sector());
    let near = get(part, 0, (8192 * bps).min(part.size() / bps * bps));
    let is_start = |b: &[u8]| u8at(b, 0) >= 0xF0 && u8at(b, 1) == 0xFF && u8at(b, 2) == 0xFF && u8at(b, 3) & 0x0F == 0x0F && u32le(b, 4) & 0x03FF_FFFF == 0x03FF_FFFF && u32le(b, 8) & 0x0FFF_FFFF >= 2;
    let step = bps as usize;
    let Some(first) = (8..near.len() / step).find(|i| is_start(&near[i * step..])) else { return Ok(None) };
    let mark = near[first * step..(first + 1) * step].to_vec();
    // the second FAT
    let limit = (part.size() / bps * bps).min((first as u64 * bps).saturating_add(1 << 30));
    let mut at = (first as u64 + 1) * bps;
    let mut second = None;
    while at < limit && second.is_none() {
        let len = (1 << 20).min(limit - at);
        let b = get(part, at, len);
        second = b.chunks_exact(step).position(|s| s == mark).map(|i| at / bps + i as u64);
        at += len;
    }
    let Some(second) = second else { return Ok(None) };
    let (reserved, fat) = (first as u64, second - first as u64);
    let data = second + fat;
    let total = (part.size() / bps).min(u64::from(u32::MAX));
    let mut good = Vec::new();
    for per in (0..8).map(|n| 1u64 << n) {
        let clusters = total.saturating_sub(data) / per;
        if clusters == 0 || clusters + 2 > fat * bps / 4 {
            continue;
        }
        // each folder starts with an entry "." that has its own cluster
        let root = get(part, data * bps, per * bps);
        let folders: Vec<u64> = root.chunks_exact(32).take_while(|e| e[0] != 0).filter(|e| e[0] != 0xE5 && e[11] & 0x3F != 0x0F && e[11] & 0x18 == 0x10).map(|e| u64::from(u16le(e, 20)) << 16 | u64::from(u16le(e, 26))).take(16).collect();
        let right = |c: &u64| (3..clusters + 2).contains(c) && {
            let e = get(part, (data + (c - 2) * per) * bps, 32);
            e.starts_with(b".          ") && u8at(&e, 11) & 0x10 != 0 && u64::from(u16le(&e, 20)) << 16 | u64::from(u16le(&e, 26)) == *c
        };
        if !folders.is_empty() && folders.iter().all(right) {
            good.push(per);
        }
    }
    let [per] = good[..] else { return Ok(None) };
    let mut serial = [0; 4];
    random(&mut serial)?;
    let shape = super::mkfat::Shape { sector: bps, per, total, reserved, fat, clusters: (total - data) / per };
    let mut b = shape.boot(hidden, serial, None);
    b[21] = mark[0];
    let mut info = vec![0; step];
    put(&mut info, 0, &0x4161_5252u32.to_le_bytes());
    put(&mut info, 484, &0x6141_7272u32.to_le_bytes());
    // not known: the system counts the free space again
    put(&mut info, 488, &[0xFF; 8]);
    put(&mut info, 508, &0xAA55_0000u32.to_le_bytes());
    Ok(Some(vec![(6 * bps, b.clone()), (7 * bps, info.clone()), (bps, info), (0, b)]))
}

/// The names of the first four records of the MFT.
const FIRST: [&str; 4] = ["$MFT", "$MFTMirr", "$LogFile", "$Volume"];

/// The first four records of the MFT from the mirror.
fn mirror(part: &Part) -> Result<Fix, Stop> {
    let head = get(part, 0, 512);
    let Some(s) = ntfs_shape(&head).filter(|s| s.sectors.checked_mul(s.sector).is_some_and(|n| n <= part.size())) else {
        return no("boot", "This is no NTFS volume with a good boot sector.", "Repair the boot sector first.");
    };
    let good = |r: &[u8], n: usize| {
        let name: Vec<u8> = FIRST[n].encode_utf16().flat_map(u16::to_le_bytes).collect();
        // the length of the name is two bytes before it
        let named = r.windows(name.len() + 2).any(|w| usize::from(w[0]) == name.len() / 2 && w[2..] == name[..]);
        r.len() as u64 == s.record && mft_record(r, n as u32) && u64le(r, 32) == 0 && named
    };
    let (main_at, copy_at) = (s.mft * s.cluster, s.mirror * s.cluster);
    let read = |at: u64, n: usize| get(part, at + n as u64 * s.record, s.record);
    // a good record keeps its bytes, also when the disk can't read the one next to it
    let mut new = pieces(part, main_at, 4 * s.record);
    let mut bad = Vec::new();
    for (n, name) in FIRST.iter().enumerate() {
        if good(&read(main_at, n), n) {
            continue;
        }
        let copy = read(copy_at, n);
        if !good(&copy, n) {
            return no("no_copy", format!("The record of {name} is damaged in the MFT and in its mirror."), RECOVER);
        }
        put(&mut new, n * s.record as usize, &copy);
        bad.push(*name);
    }
    if bad.is_empty() {
        return no("good", "The first records of the MFT are good.", "");
    }
    // whole sectors: a record of 1024 bytes on a disk with sectors of 4096 bytes takes a part of one
    let sector = u64::from(part.sector());
    if main_at % sector != 0 {
        return no("place", "The MFT is not at a whole sector.", RECOVER);
    }
    let new = over(part, main_at, &new);
    let stages = vec![(main_at, new)];
    // the first record tells where the MFT is: the four records must be in its first piece
    let first = fixed(stages[0].1[..s.record as usize].to_vec());
    let run = attributes(&first, 0x80).into_iter().find(|a| u8at(a, 9) == 0).and_then(first_run);
    if !run.is_some_and(|r| r.0 == s.mft && r.1 * s.cluster >= 4 * s.record) || !proved(part, &stages) {
        return no("proof", "The mirror of the MFT doesn't belong to this volume.", RECOVER);
    }
    Ok(Fix { step: "mft", fs: "ntfs", stages, notes: vec![("records", format!("The mirror replaces the records of {}.", bad.join(", ")))] })
}

/// The largest FAT that the repair compares. Both FATs are in memory.
const MOST_FAT: u64 = 128 << 20;

/// Why a FAT has a fault. None: each chain has an end, and no two chains have the same cluster.
fn fat_fault(b: &[u8], boot: &[u8], bits: u32, clusters: u64) -> Option<&'static str> {
    if !fat_start(b, boot) {
        return Some("its start is damaged");
    }
    let mask = match bits {
        12 => 0xFFF,
        16 => 0xFFFF,
        _ => 0x0FFF_FFFFu32,
    };
    let entry = |c: u64| match bits {
        12 => u32::from(u16le(b, (c + c / 2) as usize)) >> (4 * (c & 1)) & mask,
        16 => u32::from(u16le(b, c as usize * 2)),
        _ => u32le(b, c as usize * 4) & mask,
    };
    let last = clusters + 2;
    let mut pointed = Bits::new(last);
    let mut used = 0u64;
    for c in 2..last {
        let v = entry(c);
        if v == 0 || v == mask - 8 {
            continue;
        }
        used += 1;
        if v >= mask - 7 {
            continue;
        }
        let next = u64::from(v);
        if next < 2 || next >= last {
            return Some("a chain leaves the volume");
        }
        if matches!(entry(next), 0) || entry(next) == mask - 8 {
            return Some("a chain goes to a free cluster");
        }
        if !pointed.take(next) {
            return Some("two chains have the same cluster");
        }
    }
    // a chain without a start is a ring
    let mut seen = 0u64;
    for c in (2..last).filter(|c| entry(*c) != 0 && entry(*c) != mask - 8) {
        if !pointed.has(c) {
            let mut at = c;
            loop {
                seen += 1;
                let v = entry(at);
                if v >= mask - 7 {
                    break;
                }
                at = u64::from(v);
            }
        }
    }
    (seen != used).then_some("a chain is a ring")
}

/// One FAT from the other one, when exactly one is right.
fn fat(part: &Part) -> Result<Fix, Stop> {
    let boot = get(part, 0, 512);
    if !fs::fat::looks_like(&boot) || u16le(&boot, 510) != 0xAA55 {
        return no("boot", "This is no FAT volume with a good boot sector.", "Repair the boot sector first.");
    }
    let (bps, per) = (u64::from(u16le(&boot, 11)), u64::from(u8at(&boot, 13)));
    let each = if u16le(&boot, 22) == 0 { u64::from(u32le(&boot, 36)) } else { u64::from(u16le(&boot, 22)) };
    let total = if u16le(&boot, 19) != 0 { u64::from(u16le(&boot, 19)) } else { u64::from(u32le(&boot, 32)) };
    let reserved = u64::from(u16le(&boot, 14));
    if u8at(&boot, 16) != 2 || u16le(&boot, 22) == 0 && u16le(&boot, 40) & 0x80 != 0 {
        return no("one_fat", "This volume uses only one FAT.", RECOVER);
    }
    let length = each * bps;
    if length == 0 || length > MOST_FAT || bps % u64::from(part.sector()) != 0 {
        return no("size", "The FAT of this volume is too large for this repair, or its sectors don't fit the disk.", RECOVER);
    }
    let folder = (u64::from(u16le(&boot, 17)) * 32).div_ceil(bps);
    let Some(clusters) = total.checked_sub(reserved + 2 * each + folder).map(|n| n / per).filter(|n| *n > 0 && total * bps <= part.size()) else {
        return no("boot", "The values of the boot sector are wrong.", "Repair the boot sector first.");
    };
    let bits = if u16le(&boot, 22) == 0 { 32 } else if clusters < 4085 { 12 } else { 16 };
    if (clusters + 2) * u64::from(bits) > length * 8 {
        return no("boot", "The values of the boot sector are wrong.", "Repair the boot sector first.");
    }
    let places = [reserved * bps, (reserved + each) * bps];
    let both = places.map(|at| {
        let mut b = get(part, at, length);
        // a sector that the disk can't read becomes zeros, and then the FAT has a fault
        if b.is_empty() {
            b = vec![0; length as usize];
            for (i, s) in b.chunks_mut(bps as usize).enumerate() {
                let one = get(part, at + i as u64 * bps, bps);
                if !one.is_empty() {
                    s.copy_from_slice(&one);
                }
            }
        }
        b
    });
    let fault = |b: &Vec<u8>| -> Option<String> {
        if let Some(f) = fat_fault(b, &boot, bits, clusters) {
            return Some(f.into());
        }
        // the folders tell the first cluster and the size of each file: its chain must be as long
        let Ok(f) = fs::fat::Fat::open(Arc::new(Patch::new(part.clone(), vec![(places[0], b.clone())]))) else { return Some("the volume doesn't open with it".into()) };
        let mut broken = 0u64;
        let walk = f.walk(Walk::default(), &mut |_, _| Ok(()), &mut |e| {
            broken += u64::from(e.broken || e.extents.is_empty() && (e.folder && e.path != "/" || e.size > 0));
            Ok(())
        });
        (walk.is_err() || broken > 0).then(|| format!("{broken} files or folders have no complete chain in it"))
    };
    let start = bits as usize / 8 * 2 + usize::from(bits == 12);
    if both[0][start..] == both[1][start..] && fat_start(&both[0], &boot) && fat_start(&both[1], &boot) {
        return match fault(&both[0]) {
            None => no("good", "Both FATs are good.", ""),
            Some(f) => no("no_copy", format!("Both FATs are the same, and both have a fault: {f}."), "Repair the file system."),
        };
    }
    let (from, to) = match (fault(&both[0]), fault(&both[1])) {
        (None, None) => return no("unsure", "The two FATs are different, and Conqueror can't tell which one is right.", "Repair the file system."),
        (Some(a), Some(b)) => return no("no_copy", format!("Both FATs have a fault. The first: {a}. The second: {b}."), RECOVER),
        (Some(_), None) => (1, 0),
        (None, Some(_)) => (0, 1),
    };
    let [a, b] = both;
    let step = if to == 0 { "fat_1" } else { "fat_2" };
    Ok(Fix { step, fs: match bits { 12 => "fat12", 16 => "fat16", _ => "fat32" }, stages: vec![(places[to], if from == 0 { a } else { b })], notes: Vec::new() })
}

/// CRC-32C without the last step, from a start value.
fn crc_from(start: u32, data: &[&[u8]]) -> u32 {
    data.iter().flat_map(|d| d.iter()).fold(start, |c, b| (0..8).fold(c ^ u32::from(*b), |c, _| if c & 1 != 0 { c >> 1 ^ 0x82F6_3B78 } else { c >> 1 }))
}
fn crc16(data: &[&[u8]]) -> u16 {
    data.iter().flat_map(|d| d.iter()).fold(!0u16, |c, b| (0..8).fold(c ^ u16::from(*b), |c, _| if c & 1 != 0 { c >> 1 ^ 0xA001 } else { c >> 1 }))
}

/// What the group descriptors need from the superblock.
struct Groups {
    first: u64,
    per: u64,
    bs: u64,
    blocks: u64,
    count: u64,
    size: usize,
    table: u64,
    uuid: Vec<u8>,
    seed: u32,
    metadata: bool,
    sums: bool,
}
impl Groups {
    fn of(s: &[u8]) -> Option<Groups> {
        let (incompat, ro) = (u32le(s, 96), u32le(s, 100));
        let bs = ext_place(s)?.1;
        let (first, per) = (u64::from(u32le(s, 20)), u64::from(u32le(s, 32)));
        let blocks = ext_length(s)? / bs;
        let size = if incompat & 0x80 != 0 { usize::from(u16le(s, 254)).max(32) } else { 32 };
        let count = blocks.checked_sub(first)?.div_ceil(per);
        let inode = if u32le(s, 76) == 0 { 128 } else { u64::from(u16le(s, 88)) };
        let table = (u64::from(u32le(s, 40)) * inode).div_ceil(bs);
        let uuid = s[104..120].to_vec();
        let seed = if incompat & 0x2000 != 0 { u32le(s, 0x270) } else { crc_from(!0, &[&uuid]) };
        (size.is_power_of_two() && size <= 1024 && count > 0 && count <= 1 << 20 && table > 0).then_some(Groups { first, per, bs, blocks, count, size, table, uuid, seed, metadata: ro & 0x400 != 0, sums: ro & 0x410 != 0 })
    }
    fn bytes(&self) -> u64 {
        (self.count * self.size as u64).next_multiple_of(self.bs)
    }
    fn at(&self, group: u64) -> u64 {
        (self.first + group * self.per + 1) * self.bs
    }
    /// The block bitmap, the inode bitmap and the inode table of a group.
    fn places(&self, d: &[u8]) -> [u64; 3] {
        [0, 4, 8].map(|i| u64::from(u32le(d, i)) | if self.size >= 64 { u64::from(u32le(d, 32 + i)) << 32 } else { 0 })
    }
    fn sum(&self, n: u64, d: &[u8]) -> u16 {
        let group = (n as u32).to_le_bytes();
        if self.metadata {
            return crc_from(self.seed, &[&group, &d[..30], &[0, 0], &d[32..]]) as u16;
        }
        crc16(&[&self.uuid, &group, &d[..30], &d[32..]])
    }
    fn good(&self, n: u64, d: &[u8]) -> bool {
        let p = self.places(d);
        let inside = |b: u64, len: u64| b > self.first && b.checked_add(len).is_some_and(|e| e <= self.blocks);
        inside(p[0], 1) && inside(p[1], 1) && inside(p[2], self.table) && p[0] != p[1] && (!self.sums || u16le(d, 30) == self.sum(n, d))
    }
}

/// The main superblock and the group descriptors from a copy. A part that is good stays: the copies are as old as the format.
fn ext(part: &Part) -> Result<Fix, Stop> {
    let main = get(part, 1024, 1024);
    let main_ok = ext_place(&main).is_some_and(|p| p.0 == 1024) && ext_sum(&main) && ext_length(&main).is_some_and(|n| n <= part.size()) && Groups::of(&main).is_some() && main.get(90..92) == Some(&[0, 0]);
    let copies = ext_copies(&**part);
    let copy = copies.iter().find(|c| !main_ok || c.2[104..120] == main[104..120] && [0, 4, 20, 24, 32, 40].iter().all(|i| c.2[*i..i + 4] == main[*i..i + 4]));
    let mut sb = match (main_ok, copy) {
        (true, _) => main.clone(),
        (false, Some(c)) => c.2.clone(),
        (false, None) => return no("no_copy", "Conqueror finds no ext file system here: its superblock and all copies are damaged or missing.", RECOVER),
    };
    let Some(g) = Groups::of(&sb) else { return no("values", "The values of the superblock are wrong.", RECOVER) };
    if u32le(&sb, 96) & 0x10 != 0 {
        return no("meta_bg", "The group descriptors of this file system are in an unusual place.", "Repair the file system.");
    }
    if g.bytes() > super::repair::MOST {
        return no("size", "This file system is too large for this repair.", "Repair the file system.");
    }
    if !main_ok {
        only(part, "ext")?;
        if copies.iter().any(|c| c.2[104..120] != sb[104..120]) {
            return no("other_fs", "The copies of the superblock are from different file systems. Conqueror can't know which one is old.", RECOVER);
        }
        // group 0, and "has errors": the system must check it before it writes
        put(&mut sb, 90, &[0, 0]);
        let state = u16le(&sb, 58) & !1 | 2;
        put(&mut sb, 58, &state.to_le_bytes());
        if u32le(&sb, 100) & 0x400 != 0 {
            let sum = !crc32c(&sb[..1020]);
            put(&mut sb, 1020, &sum.to_le_bytes());
        }
    }
    let mut list = pieces(part, g.at(0), g.bytes());
    let second = copy.map(|c| get(part, g.at(c.0), g.bytes())).filter(|l| !l.is_empty());
    let mut from_copy = 0u64;
    for n in 0..g.count {
        let at = n as usize * g.size..(n as usize + 1) * g.size;
        let other = second.as_ref().map(|l| &l[at.clone()]).filter(|d| g.good(n, d));
        let own = &list[at.clone()];
        // without checksums, only the copy proves the places
        if g.good(n, own) && (g.sums || other.is_none_or(|o| g.places(o) == g.places(own))) {
            continue;
        }
        let Some(other) = other else { return no("no_copy", format!("The descriptor of group {n} is damaged. {NO_COPY}"), RECOVER) };
        let mut d = other.to_vec();
        // the copy does not know that the bitmaps and the inodes are in use now
        d[18] &= !3;
        put(&mut d, 28, &[0, 0]);
        if g.size >= 64 {
            put(&mut d, 50, &[0, 0]);
        }
        if g.sums {
            let sum = g.sum(n, &d);
            put(&mut d, 30, &sum.to_le_bytes());
        }
        list[at].copy_from_slice(&d);
        from_copy += 1;
    }
    if main_ok && from_copy == 0 {
        return no("good", "The superblock and the group descriptors are good.", "");
    }
    // the superblock can be in the same sector as the descriptors: one range has both
    let sector = u64::from(part.sector());
    let from = 1024 / sector * sector;
    let end = (g.at(0) + g.bytes()).next_multiple_of(sector);
    let mut new = pieces(part, from, end - from);
    put(&mut new, (1024 - from) as usize, &sb);
    put(&mut new, (g.at(0) - from) as usize, &list);
    let stages = vec![(from, new)];
    let opens = fs::ext4::Ext::open(Arc::new(Patch::new(part.clone(), stages.clone())));
    let Ok(f) = opens else { return no("proof", "The file system doesn't open with the copy.", RECOVER) };
    if !f.entry_ok() {
        return no("proof", "The copy doesn't lead to the root folder.", RECOVER);
    }
    let mut notes = vec![("check_next", "Repair the file system next: the copy doesn't know the free space.".to_string())];
    if from_copy > 0 {
        notes.push(("groups", format!("The copy replaces {from_copy} of {} group descriptors.", g.count)));
    }
    Ok(Fix { step: "superblock", fs: f.kind().name(), stages, notes })
}
