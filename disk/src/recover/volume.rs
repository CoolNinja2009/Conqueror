//! Opens a file system whose first sectors are damaged: the copies that the file system keeps take their place in memory.
use std::sync::Arc;

use super::patch::Patch;
use crate::boot;
use crate::dev::{read_bytes, Dev};
use crate::fs::{self, u16le, u32le, u64le, u8at, FileSystem};
use crate::job::Fail;

/// The sizes of an NTFS boot sector: (cluster, record, first cluster of the MFT, first cluster of the mirror, sectors, sector size).
pub struct NtfsShape {
    pub cluster: u64,
    pub record: u64,
    pub mft: u64,
    pub mirror: u64,
    pub sectors: u64,
    pub sector: u64,
}

pub fn ntfs_shape(b: &[u8]) -> Option<NtfsShape> {
    let sector = u64::from(u16le(b, 11));
    let spc = match u8at(b, 13) {
        n @ 1..=0x80 => u64::from(n),
        0 => return None,
        n => 1u64 << (256 - u32::from(n)).min(40),
    };
    let cluster = sector.checked_mul(spc)?;
    let record = match u8at(b, 0x40) as i8 {
        n @ 1.. => cluster.checked_mul(n as u64)?,
        n => 1u64 << u32::from(n.unsigned_abs()).min(40),
    };
    let good = b.get(3..11) == Some(b"NTFS    ") && u16le(b, 510) == 0xAA55 && matches!(sector, 256 | 512 | 1024 | 2048 | 4096) && spc.is_power_of_two() && cluster <= 2 << 20 && matches!(record, 512..=65536) && record.is_power_of_two();
    let s = NtfsShape { cluster, record, mft: u64le(b, 0x30), mirror: u64le(b, 0x38), sectors: u64le(b, 0x28), sector };
    let clusters = s.sectors / spc;
    (good && clusters > 0 && s.sectors < 1 << 54 && s.mft < clusters && s.mirror < clusters).then_some(s)
}

/// True when the bytes are a whole MFT record with this number, or with the name `$MFT` for record 0.
pub fn mft_record(r: &[u8], n: u32) -> bool {
    let (at, count) = (usize::from(u16le(r, 4)), usize::from(u16le(r, 6)));
    if !r.starts_with(b"FILE") || count != r.len() / 512 + 1 || at + count * 2 > 510 {
        return false;
    }
    (1..count).all(|i| r[i * 512 - 2..i * 512] == r[at..at + 2]) && (n != 0 || r.windows(8).any(|w| w == b"$\0M\0F\0T\0")) && u16le(r, 22) & 1 != 0
}

/// The boot sectors that can be the one of this partition: the first sector, then the copies.
fn ntfs_boots(dev: &dyn Dev) -> Vec<Vec<u8>> {
    let sector = u64::from(dev.sector().max(512));
    let last = (dev.size() / sector).saturating_sub(1) * sector;
    [0, last].iter().filter_map(|at| read_bytes(dev, *at, 512).ok()).filter(|b| ntfs_shape(b).is_some_and(|s| s.sectors.saturating_mul(s.sector) <= dev.size())).collect()
}

fn padded(mut b: Vec<u8>, sector: usize) -> Vec<u8> {
    b.resize(b.len().next_multiple_of(sector), 0);
    b
}

fn ntfs(dev: &Arc<dyn Dev>) -> Option<(Box<dyn FileSystem>, &'static str)> {
    let sector = dev.sector().max(512) as usize;
    for b in ntfs_boots(&**dev) {
        let s = ntfs_shape(&b)?;
        let read = |cluster: u64| read_bytes(&**dev, cluster * s.cluster, s.record as usize).ok().filter(|r| mft_record(r, 0));
        let mut parts = vec![(0, padded(b, sector))];
        let mut note = "The boot sector comes from its copy.";
        if read(s.mft).is_none() {
            // record 0 of the MFT is in the mirror too
            parts.push((s.mft * s.cluster, padded(read(s.mirror)?, sector)));
            note = "The start of the MFT comes from its mirror.";
        }
        if let Ok(f) = fs::ntfs::Ntfs::open(Arc::new(Patch::new(dev.clone(), parts))) {
            return Some((Box::new(f), note));
        }
    }
    None
}

fn exfat(dev: &Arc<dyn Dev>) -> Option<Box<dyn FileSystem>> {
    for shift in 9..=12u32 {
        let bps = 1u64 << shift;
        let Ok(r) = read_bytes(&**dev, 12 * bps, (12 * bps) as usize) else { continue };
        if u8at(&r, 108) != shift as u8 || r.get(3..11) != Some(b"EXFAT   ") || u32le(&r, 11 * bps as usize) != boot::exfat_checksum(&r[..11 * bps as usize]) {
            continue;
        }
        if let Ok(f) = fs::exfat::Exfat::open(Arc::new(Patch::new(dev.clone(), vec![(0, r)]))) {
            return Some(Box::new(f));
        }
    }
    None
}

/// True when a FAT starts with the entries that each format writes: the media byte, then ones.
pub fn fat_start(b: &[u8], boot: &[u8]) -> bool {
    let fat32 = u16le(boot, 22) == 0;
    let media = u8at(boot, 21);
    u8at(b, 0) == media && media >= 0xF0 && u8at(b, 1) == 0xFF && u8at(b, 2) == 0xFF && (!fat32 || u8at(b, 3) & 0x0F == 0x0F)
}

/// The first bytes of each FAT.
fn fats(dev: &dyn Dev, b: &[u8]) -> Vec<(u64, Vec<u8>)> {
    let (bps, reserved) = (u64::from(u16le(b, 11)), u64::from(u16le(b, 14)));
    let each = if u16le(b, 22) == 0 { u64::from(u32le(b, 36)) } else { u64::from(u16le(b, 22)) };
    (0..u64::from(u8at(b, 16)).min(4)).filter_map(|i| {
        let at = (reserved + i * each) * bps;
        read_bytes(dev, at, 4).ok().map(|f| (at, f))
    }).collect()
}

/// True when one FAT of the volume starts as it must.
pub fn fat_proof(dev: &dyn Dev, b: &[u8]) -> bool {
    fats(dev, b).iter().any(|f| fat_start(&f.1, b))
}

fn fat(dev: &Arc<dyn Dev>) -> Option<(Box<dyn FileSystem>, &'static str)> {
    let bps = u64::from(dev.sector().max(512));
    let mut boots = Vec::new();
    for at in [0, 6 * 512, 6 * bps] {
        let Ok(b) = read_bytes(&**dev, at, 512) else { continue };
        if fs::fat::looks_like(&b) && u16le(&b, 510) == 0xAA55 && fat_proof(&**dev, &b) {
            boots.push((at, b));
        }
    }
    for (at, b) in boots {
        let mut parts = Vec::new();
        let mut note = "The boot sector comes from its copy.";
        let list = fats(&**dev, &b);
        // the first FAT is overwritten and the second one is good: the reader uses the second one
        if list.len() > 1 && !fat_start(&list[0].1, &b) && fat_start(&list[1].1, &b) {
            let len = (list[1].0 - list[0].0).min(1 << 30);
            parts.push((list[0].0, read_bytes(&**dev, list[1].0, len as usize).ok()?));
            note = "The FAT comes from its copy.";
        } else if at == 0 {
            continue;
        }
        parts.push((0, padded(b, dev.sector().max(512) as usize)));
        if let Ok(f) = fs::fat::Fat::open(Arc::new(Patch::new(dev.clone(), parts))) {
            return Some((Box::new(f), note));
        }
    }
    None
}

/// The place in the file system of the superblock in `s`, from its group number. None: it is not a superblock.
pub fn ext_place(s: &[u8]) -> Option<(u64, u64)> {
    let (log, per) = (u32le(s, 24), u64::from(u32le(s, 32)));
    if s.len() < 1024 || u16le(s, 56) != 0xEF53 || log > 6 || !(256..=1 << 26).contains(&per) || u32le(s, 40) == 0 || u32le(s, 20) > 1 {
        return None;
    }
    let group = u64::from(u16le(s, 90));
    let bs = 1024u64 << log;
    let at = if group == 0 { 1024 } else { (u64::from(u32le(s, 20)) + group * per) * bs };
    Some((at, bs))
}

fn ext_blocks(s: &[u8]) -> u64 {
    u64::from(u32le(s, 4)) | if u32le(s, 96) & 0x80 != 0 { u64::from(u32le(s, 336)) << 32 } else { 0 }
}
/// The length of the file system of a superblock in bytes.
pub fn ext_length(s: &[u8]) -> Option<u64> {
    ext_blocks(s).checked_mul(1024u64 << u32le(s, 24).min(6)).filter(|n| *n > 0)
}

/// The superblock checksum of ext4. True also when the file system has no checksums.
pub fn ext_sum(s: &[u8]) -> bool {
    u32le(s, 100) & 0x400 == 0 || !crate::image::crc32c(&s[..1020]) == u32le(s, 1020)
}

/// The groups that can have a copy of the superblock, with the block sizes and group sizes of mkfs.
pub const GROUPS: [u64; 12] = [1, 3, 5, 7, 9, 25, 27, 49, 81, 125, 243, 343];

/// The good copies of the superblock: (group, block size, superblock).
pub fn ext_copies(dev: &dyn Dev) -> Vec<(u64, u64, Vec<u8>)> {
    let good = |s: &[u8], at: u64| ext_place(s).filter(|p| p.0 == at && at != 1024 && ext_sum(s) && ext_length(s).is_some_and(|n| n <= dev.size())).map(|p| p.1);
    let main = read_bytes(dev, 1024, 1024).unwrap_or_default();
    // the sizes of the main superblock first, then the usual ones
    let own = ext_place(&main).map(|p| (p.1, u64::from(u32le(&main, 32))));
    for (bs, per) in own.into_iter().chain([4096u64, 1024, 2048, 65536].map(|b| (b, 8 * b))) {
        let mut list = Vec::new();
        for group in GROUPS {
            let at = (u64::from(bs == 1024) + group * per) * bs;
            let Some(s) = at.checked_add(1024).filter(|e| *e <= dev.size()).and_then(|_| read_bytes(dev, at, 1024).ok()) else { continue };
            if good(&s, at).is_some() {
                list.push((group, bs, s));
            }
        }
        if !list.is_empty() {
            return list;
        }
    }
    // a file system with groups of an unusual size: the first copy is near the start
    let end = dev.size().min(32 << 20);
    let mut at = 0;
    while at < end {
        let b = read_bytes(dev, at, (end - at).min(1 << 20) as usize).unwrap_or_default();
        for (i, s) in b.as_chunks::<1024>().0.iter().enumerate() {
            if u16le(s, 56) == 0xEF53 {
                if let Some(bs) = good(s, at + i as u64 * 1024) {
                    return vec![(u64::from(u16le(s, 90)), bs, s.to_vec())];
                }
            }
        }
        at += 1 << 20;
    }
    Vec::new()
}

fn ext(dev: &Arc<dyn Dev>) -> Option<(Box<dyn FileSystem>, &'static str)> {
    let main = read_bytes(&**dev, 1024, 1024).unwrap_or_default();
    let main_ok = ext_place(&main).is_some() && ext_sum(&main);
    for (group, bs, s) in ext_copies(&**dev) {
        let mut head = read_bytes(&**dev, 0, 4096).unwrap_or_else(|_| vec![0; 4096]);
        head[1024..2048].copy_from_slice(if main_ok { &main } else { &s });
        let mut parts = vec![(0, head)];
        let (first, per) = (u64::from(u32le(&s, 20)), u64::from(u32le(&s, 32)));
        // the group descriptors follow the superblock. With META_BG they are in other places, and stay as they are.
        if u32le(&s, 96) & 0x10 == 0 {
            let desc = if u32le(&s, 96) & 0x80 != 0 { u64::from(u16le(&s, 254)).max(32) } else { 32 };
            let count = ext_blocks(&s).saturating_sub(first).div_ceil(per);
            let len = count.saturating_mul(desc).div_ceil(bs).saturating_mul(bs);
            if len > 256 << 20 {
                continue;
            }
            let from = (first + group * per + 1) * bs;
            if let Ok(d) = read_bytes(&**dev, from, len as usize) {
                parts.push(((first + 1) * bs, d));
            }
        }
        if let Ok(f) = fs::ext4::Ext::open(Arc::new(Patch::new(dev.clone(), parts))) {
            // the root folder proves that the group descriptors are right
            if f.entry_ok() {
                return Some((Box::new(f), "The superblock and the group descriptors come from a copy."));
            }
        }
    }
    None
}

/// Opens the file system of a partition, also when its first sectors are damaged. The text tells what came from a copy.
pub fn open(dev: Arc<dyn Dev>) -> Result<(Box<dyn FileSystem>, Option<&'static str>), Fail> {
    let first = fs::open(dev.clone());
    // the search for lost files does not know these file systems: it goes on by the types of the files
    let first = first.and_then(|f| if f.kind().list_only() { Err(Fail::unsupported("Conqueror cannot search this file system for lost files.")) } else { Ok(f) });
    if let Ok(f) = &first {
        let good = match f.kind() {
            fs::Kind::Ext2 | fs::Kind::Ext3 | fs::Kind::Ext4 => fs::ext4::Ext::open(dev.clone()).is_ok_and(|e| e.entry_ok()),
            fs::Kind::Fat12 | fs::Kind::Fat16 | fs::Kind::Fat32 => read_bytes(&*dev, 0, 512).is_ok_and(|b| fats(&*dev, &b).first().is_some_and(|x| fat_start(&x.1, &b))),
            _ => true,
        };
        if good {
            return first.map(|f| (f, None));
        }
    }
    if let Some((f, note)) = ntfs(&dev).or_else(|| exfat(&dev).map(|f| (f, "The boot sector comes from its copy."))).or_else(|| ext(&dev)).or_else(|| fat(&dev)) {
        return Ok((f, Some(note)));
    }
    first.map(|f| (f, None))
}
