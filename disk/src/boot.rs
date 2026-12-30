//! `boot`: the fields of the boot sector (or superblock) of a partition, and the state of its copy.
use serde_json::{json, Value};

use crate::dev::{read_bytes, Dev};
use crate::fs::{fat, u16le, u32le, u64le, u8at};
use crate::job::{Fail, Job};
use crate::table::guid_text;

struct Field {
    name: &'static str,
    at: usize,
    len: usize,
    form: Form,
}
#[derive(Clone, Copy)]
enum Form {
    Number,
    Hex,
    Text,
    Id,
    Power,
    Signed,
}

const fn f(name: &'static str, at: usize, len: usize, form: Form) -> Field {
    Field { name, at, len, form }
}
use Form::{Hex, Id, Number, Power, Signed, Text};

const NTFS: &[Field] = &[
    f("Name of the system", 3, 8, Text),
    f("Bytes per sector", 11, 2, Number),
    f("Sectors per cluster", 13, 1, Number),
    f("Media descriptor", 21, 1, Hex),
    f("Sectors per track", 24, 2, Number),
    f("Heads", 26, 2, Number),
    f("Hidden sectors", 28, 4, Number),
    f("Total sectors", 40, 8, Number),
    f("First cluster of the MFT", 48, 8, Number),
    f("First cluster of the MFT mirror", 56, 8, Number),
    f("Size of a file record", 64, 1, Signed),
    f("Size of an index block", 68, 1, Signed),
    f("Serial number", 72, 8, Hex),
    f("Signature", 510, 2, Hex),
];
const BPB: [Field; 9] = [
    f("Name of the system", 3, 8, Text),
    f("Bytes per sector", 11, 2, Number),
    f("Sectors per cluster", 13, 1, Number),
    f("Reserved sectors", 14, 2, Number),
    f("Number of FATs", 16, 1, Number),
    f("Root folder entries", 17, 2, Number),
    f("Total sectors (16-bit)", 19, 2, Number),
    f("Media descriptor", 21, 1, Hex),
    f("Hidden sectors", 28, 4, Number),
];
const FAT16: &[Field] = &[
    f("Sectors per FAT", 22, 2, Number),
    f("Total sectors (32-bit)", 32, 4, Number),
    f("Drive number", 36, 1, Hex),
    f("Serial number", 39, 4, Hex),
    f("Label", 43, 11, Text),
    f("File system name", 54, 8, Text),
    f("Signature", 510, 2, Hex),
];
const FAT32: &[Field] = &[
    f("Total sectors (32-bit)", 32, 4, Number),
    f("Sectors per FAT", 36, 4, Number),
    f("Flags", 40, 2, Hex),
    f("Version", 42, 2, Hex),
    f("First cluster of the root folder", 44, 4, Number),
    f("Sector of FSInfo", 48, 2, Number),
    f("Sector of the boot sector copy", 50, 2, Number),
    f("Drive number", 64, 1, Hex),
    f("Serial number", 67, 4, Hex),
    f("Label", 71, 11, Text),
    f("File system name", 82, 8, Text),
    f("Signature", 510, 2, Hex),
];
const EXFAT: &[Field] = &[
    f("Name of the system", 3, 8, Text),
    f("Partition offset (sectors)", 64, 8, Number),
    f("Volume length (sectors)", 72, 8, Number),
    f("First sector of the FAT", 80, 4, Number),
    f("Sectors per FAT", 84, 4, Number),
    f("First sector of the clusters", 88, 4, Number),
    f("Number of clusters", 92, 4, Number),
    f("First cluster of the root folder", 96, 4, Number),
    f("Serial number", 100, 4, Hex),
    f("Revision", 104, 2, Hex),
    f("Flags", 106, 2, Hex),
    f("Bytes per sector", 108, 1, Power),
    f("Sectors per cluster", 109, 1, Power),
    f("Number of FATs", 110, 1, Number),
    f("Percent in use", 112, 1, Number),
    f("Signature", 510, 2, Hex),
];
/// Offsets from the start of the superblock.
const EXT: &[Field] = &[
    f("Inodes", 0, 4, Number),
    f("Blocks", 4, 4, Number),
    f("Reserved blocks", 8, 4, Number),
    f("Free blocks", 12, 4, Number),
    f("Free inodes", 16, 4, Number),
    f("First data block", 20, 4, Number),
    f("Block size (1024 shifted by)", 24, 4, Number),
    f("Blocks per group", 32, 4, Number),
    f("Inodes per group", 40, 4, Number),
    f("Last mount (Unix time)", 44, 4, Number),
    f("Last write (Unix time)", 48, 4, Number),
    f("Mounts since the last check", 52, 2, Number),
    f("Magic number", 56, 2, Hex),
    f("State", 58, 2, Hex),
    f("Revision", 76, 4, Number),
    f("Size of an inode", 88, 2, Number),
    f("Group of this superblock", 90, 2, Number),
    f("Compatible features", 92, 4, Hex),
    f("Incompatible features", 96, 4, Hex),
    f("Read-only compatible features", 100, 4, Hex),
    f("ID", 104, 16, Id),
    f("Label", 120, 16, Text),
    f("Last mounted on", 136, 64, Text),
];

fn text_of(b: &[u8], x: &Field) -> String {
    let Some(v) = b.get(x.at..x.at + x.len) else { return String::new() };
    let number = v.iter().take(8).rev().fold(0u64, |n, c| n << 8 | u64::from(*c));
    match x.form {
        Number => number.to_string(),
        Hex => format!("0x{number:0width$x}", width = x.len.min(8) * 2),
        Text => v.iter().take_while(|c| **c != 0).map(|c| if c.is_ascii_graphic() || *c == b' ' { char::from(*c) } else { '.' }).collect::<String>().trim_end().into(),
        Id => v.try_into().map(guid_text).unwrap_or_default(),
        Power => (1u64 << number.min(40)).to_string(),
        Signed => {
            let n = v[0] as i8;
            if n < 0 { format!("{} bytes", 1u64 << u32::from(n.unsigned_abs()).min(40)) } else { format!("{n} clusters") }
        }
    }
}

/// What a partition has, and where its boot data is.
pub struct Boot {
    pub fs: &'static str,
    pub main_ok: bool,
    /// "same", "different", "bad" (the copy is not valid) or "none" (there is no copy).
    pub copy: &'static str,
    /// The place of the main data in the partition, and of the copy.
    pub main_at: u64,
    pub copy_at: Option<u64>,
}

fn get(dev: &dyn Dev, at: u64, len: usize) -> Vec<u8> {
    read_bytes(dev, at, len).unwrap_or_default()
}

fn ntfs_ok(b: &[u8]) -> bool {
    b.len() >= 512 && &b[3..11] == b"NTFS    " && u16le(b, 510) == 0xAA55 && u16le(b, 11).is_power_of_two() && u8at(b, 13) != 0 && u64le(b, 40) != 0
}
fn fat_ok(b: &[u8]) -> bool {
    b.len() >= 512 && u16le(b, 510) == 0xAA55 && fat::looks_like(b)
}

/// The checksum of the exFAT boot region: sectors 0 to 10 without the flags and the percent in use.
pub fn exfat_checksum(region: &[u8]) -> u32 {
    region.iter().enumerate().filter(|(i, _)| !matches!(i, 106 | 107 | 112)).fold(0u32, |s, (_, c)| s.rotate_right(1).wrapping_add(u32::from(*c)))
}
/// The 12 sectors of an exFAT boot region at `at`, and true when its checksum is correct.
fn exfat_region(dev: &dyn Dev, at: u64, bps: u64) -> (Vec<u8>, bool) {
    let r = get(dev, at, (12 * bps) as usize);
    let bps = bps as usize;
    let ok = r.len() == 12 * bps && &r[3..11] == b"EXFAT   " && u32le(&r, 11 * bps) == exfat_checksum(&r[..11 * bps]);
    (r, ok)
}

fn ext_ok(s: &[u8]) -> bool {
    s.len() >= 1024 && u16le(s, 56) == 0xEF53 && u32le(s, 24) <= 6 && u32le(s, 32) >= 256 && u32le(s, 40) != 0
}
/// The values of a superblock that a copy must share with the main one.
fn ext_shape(s: &[u8]) -> Vec<u8> {
    let mut v = Vec::new();
    for (at, len) in [(0, 8), (20, 8), (32, 4), (40, 4), (88, 2), (100, 20)] {
        v.extend_from_slice(&s[at..at + len]);
    }
    v.extend_from_slice(&(u32le(s, 96) & !4).to_le_bytes());
    v
}
/// The place of the first backup superblock of a file system with blocks of `bs` bytes and `per` blocks in a group.
fn ext_backup(bs: u64, per: u64, group: u64) -> u64 {
    (u64::from(bs == 1024) + per * group).saturating_mul(bs)
}

pub fn look(dev: &dyn Dev) -> Option<Boot> {
    let sector = u64::from(dev.sector().max(512));
    let size = dev.size();
    let head = get(dev, 0, size.min(2048) as usize);
    let last = (size / sector).saturating_sub(1) * sector;
    let pair = |fs, main_ok: bool, copy_at: Option<u64>, copy: Option<(bool, bool)>| {
        let copy_text = match copy {
            None => "none",
            Some((false, _)) => "bad",
            Some((true, true)) => "same",
            Some((true, false)) => "different",
        };
        Some(Boot { fs, main_ok, copy: copy_text, main_at: 0, copy_at })
    };

    // NTFS: the copy is in the last sector. A volume that is smaller than the partition has it after its total sectors.
    let mut ntfs_at = last;
    let mut ntfs_copy = get(dev, last, 512);
    if !ntfs_ok(&ntfs_copy) && ntfs_ok(&head) {
        let at = u64le(&head, 40).saturating_mul(u64::from(u16le(&head, 11)));
        let other = get(dev, at, 512);
        if ntfs_ok(&other) {
            (ntfs_at, ntfs_copy) = (at, other);
        }
    }
    let main_named = |name: &[u8]| head.len() >= 512 && head.get(3..11) == Some(name);
    // a format with a different file system leaves the old copies of NTFS and exFAT: a copy alone counts only when the start has nothing good
    let other = fat_ok(&head) || head.get(1024..2048).is_some_and(ext_ok);
    if main_named(b"NTFS    ") || (ntfs_ok(&ntfs_copy) && last > 0 && !other && !main_named(b"EXFAT   ")) {
        let main_ok = ntfs_ok(&head);
        let same = main_ok && ntfs_copy.get(..512) == head.get(..512);
        return pair("ntfs", main_ok, Some(ntfs_at), Some((ntfs_ok(&ntfs_copy), same)));
    }

    // exFAT: the copy is at sector 12
    let shift = u8at(&head, 108);
    let bps = if main_named(b"EXFAT   ") && (9..=12).contains(&shift) { 1u64 << shift } else { sector };
    let (copy, copy_ok) = exfat_region(dev, 12 * bps, bps);
    if main_named(b"EXFAT   ") || (copy_ok && !other) {
        let (main, main_ok) = exfat_region(dev, 0, bps);
        let same = main_ok && copy_ok && exfat_checksum(&main[..11 * bps as usize]) == exfat_checksum(&copy[..11 * bps as usize]);
        return pair("exfat", main_ok, Some(12 * bps), Some((copy_ok, same)));
    }

    // ext
    let sb = get(dev, 1024, 1024);
    let main_ok = ext_ok(&sb);
    let mut places = Vec::new();
    if main_ok {
        let bs = 1024u64 << u32le(&sb, 24);
        let per = u64::from(u32le(&sb, 32));
        let group = if u32le(&sb, 92) & 0x200 != 0 { u64::from(u32le(&sb, 588)) } else { 1 };
        if group > 0 && u64::from(u32le(&sb, 4)) > per.saturating_mul(group) {
            places.push(ext_backup(bs, per, group));
        }
    } else {
        // the usual places of mkfs
        places.extend([1024u64, 2048, 4096].map(|bs| ext_backup(bs, 8 * bs, 1)));
    }
    let backup = places.iter().find_map(|at| {
        let s = get(dev, *at, 1024);
        ext_ok(&s).then_some((*at, s))
    });
    let is_fat = fat_ok(&head);
    if main_ok || (u16le(&sb, 56) == 0xEF53 && !is_fat) || (backup.is_some() && !is_fat) {
        let copy = match (&backup, places.is_empty()) {
            (_, true) => None,
            (None, false) => Some((false, false)),
            (Some((_, s)), false) => Some((true, main_ok && ext_shape(s) == ext_shape(&sb))),
        };
        let at = backup.map(|b| b.0).or_else(|| places.first().copied());
        let mut b = pair("ext", main_ok, at, copy)?;
        b.main_at = 1024;
        return Some(b);
    }

    // FAT32 has a copy at the sector that the BPB names; FAT12 and FAT16 have none
    let fat32 = is_fat && u16le(&head, 22) == 0;
    let copy_sector = if fat32 { u64::from(u16le(&head, 50)) } else { 6 };
    let bps = if is_fat { u64::from(u16le(&head, 11)) } else { sector };
    let copy = get(dev, copy_sector * bps, 512);
    let copy_is_fat32 = fat_ok(&copy) && u16le(&copy, 22) == 0;
    if is_fat && !fat32 {
        return pair("fat", true, None, None);
    }
    if fat32 || copy_is_fat32 {
        if fat32 && (copy_sector == 0 || copy_sector == 0xFFFF) {
            return pair("fat32", true, None, None);
        }
        let same = fat32 && copy.get(..512) == head.get(..512);
        return pair("fat32", fat32, Some(copy_sector * bps), Some((copy_is_fat32, same)));
    }
    None
}

pub fn run(job: &Job) -> Result<Value, Fail> {
    job.only(&[])?;
    let (dev, part) = job.open_part()?;
    read_bytes(&*dev, 0, dev.size().min(512) as usize)?;
    job.alive()?;
    let Some(b) = look(&*dev) else { return Ok(json!({"fs": "none", "main": "none", "copy": "none"})) };
    // the fields come from the main data, or from the copy when the main data is bad
    let at = if b.main_ok { b.main_at } else { b.copy_at.unwrap_or(b.main_at) };
    let data = get(&*dev, at, if b.fs == "ext" { 1024 } else { 512 });
    let fields: Vec<&Field> = match b.fs {
        "ntfs" => NTFS.iter().collect(),
        "exfat" => EXFAT.iter().collect(),
        "ext" => EXT.iter().collect(),
        "fat32" => BPB.iter().chain(FAT32).collect(),
        _ => BPB.iter().chain(FAT16).collect(),
    };
    for x in fields {
        if data.len() >= x.at + x.len {
            job.row(json!({"area": "boot", "name": x.name, "value": text_of(&data, x), "offset": part.start + at + x.at as u64, "length": x.len}));
        }
    }
    let main = if b.main_ok { "ok" } else { "bad" };
    Ok(json!({"fs": b.fs, "main": main, "copy": b.copy}))
}
