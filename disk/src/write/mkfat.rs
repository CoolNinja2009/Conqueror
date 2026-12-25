//! A new FAT32 file system, by the FAT specification of Microsoft (fatgen103). This file only makes bytes. The boot sector is apart from the
//! rest, because it goes to the disk last.
//!
//! The areas: 32 or more reserved sectors, two FATs, the clusters. Cluster 2 is the root folder. The clusters start at a multiple of
//! their size, so a partition at a whole MiB has all clusters at whole blocks of the disk.
use super::change::{no, Put, Stop, MIB};
use crate::fs::fat;

/// The specification: a volume with fewer clusters is FAT16. The 16 more are the distance that it recommends.
const LEAST: u64 = 65_525 + 16;
const MOST: u64 = 0x0FFF_FFF5;
const RESERVED: u64 = 32;
const BACKUP: u64 = 6;
/// 1980-01-01, the first date of FAT.
const DATE: u16 = 0x0021;

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Shape {
    pub sector: u64,
    /// The sectors of one cluster.
    pub per: u64,
    /// The sectors of the volume.
    pub total: u64,
    pub reserved: u64,
    /// The sectors of one FAT.
    pub fat: u64,
    pub clusters: u64,
}

/// The areas of a volume of `total` sectors with `per` sectors in a cluster. None: it has no space for them.
fn areas(sector: u64, per: u64, total: u64) -> Option<Shape> {
    let entries = sector / 4;
    // each FAT sector has `entries` clusters, and both FATs need it. The two first entries are not clusters
    let fat = (total.checked_sub(RESERVED)? + 2 * per).div_ceil(entries * per + 2);
    let reserved = (RESERVED + 2 * fat).next_multiple_of(per) - 2 * fat;
    let clusters = total.checked_sub(reserved + 2 * fat)? / per;
    Some(Shape { sector, per, total, reserved, fat, clusters })
}

/// The table of the specification: (the largest volume, the cluster size).
fn automatic(length: u64) -> u64 {
    match length {
        n if n <= 260 * MIB => 512,
        n if n <= 8 << 30 => 4096,
        n if n <= 16 << 30 => 8192,
        n if n <= 32 << 30 => 16384,
        _ => 32768,
    }
}

/// The smallest partition for this cluster size, in whole MiB. 0: the smallest cluster.
pub fn smallest(sector: u64, cluster: u64) -> u64 {
    let per = (cluster / sector).max(1);
    let fat = ((LEAST + 2) * 4).div_ceil(sector) + 1;
    ((LEAST * per + 2 * fat + RESERVED + per) * sector).next_multiple_of(MIB)
}

pub fn shape(sector: u64, length: u64, cluster: u64) -> Result<Shape, Stop> {
    let sectors = length / sector;
    // a partition of exactly 2 TB has one sector more than the volume can name
    if sectors > 1 << 32 {
        return no("size", format!("FAT32 works only up to {} bytes on this disk.", (1u64 << 32) * sector), "Choose a smaller partition or exFAT.");
    }
    let total = sectors.min(u64::from(u32::MAX));
    if length < smallest(sector, 0) && areas(sector, 1, total).is_none_or(|s| s.clusters < LEAST) {
        return no("size", format!("FAT32 needs at least {} bytes on this disk.", smallest(sector, 0)), "Choose a larger partition.");
    }
    if cluster != 0 {
        let fits = Some(cluster / sector).filter(|p| (1..=128).contains(p)).and_then(|p| areas(sector, p, total)).filter(|s| (LEAST..=MOST).contains(&s.clusters));
        return match fits {
            Some(s) => Ok(s),
            None => no("cluster", format!("Clusters of {cluster} bytes don't work for this partition: FAT32 has from {LEAST} to {MOST} clusters."), "Choose another cluster size, or let Conqueror choose it."),
        };
    }
    let mut per = (automatic(length) / sector).max(1);
    loop {
        match areas(sector, per, total) {
            Some(s) if s.clusters > MOST && per < 128 => per *= 2,
            Some(s) if s.clusters >= LEAST => return Ok(s),
            _ if per > 1 => per /= 2,
            _ => return no("size", format!("FAT32 needs at least {} bytes on this disk.", smallest(sector, 0)), "Choose a larger partition."),
        }
    }
}

/// A volume label as FAT has it: 11 bytes. None: a character that FAT does not permit.
pub fn label(text: &str) -> Option<[u8; 11]> {
    let text = text.trim();
    let ok = text.len() <= 11 && text.bytes().all(|c| (0x20..0x7F).contains(&c) && !b"\"*+,./:;<=>?[\\]|".contains(&c));
    ok.then(|| {
        let mut l = [b' '; 11];
        l.iter_mut().zip(text.bytes()).for_each(|(to, c)| *to = c.to_ascii_uppercase());
        l
    })
}

fn put(b: &mut [u8], at: usize, v: &[u8]) {
    b[at..at + v.len()].copy_from_slice(v);
}

impl Shape {
    pub fn volume(&self) -> u64 {
        self.total * self.sector
    }
    /// The first byte of the clusters.
    pub fn data(&self) -> u64 {
        (self.reserved + 2 * self.fat) * self.sector
    }

    /// The ranges that become zeros first: the reserved sectors, both FATs and the root folder, and the last MiB, where other file systems
    /// have copies of their first sector.
    pub fn zeros(&self, length: u64) -> Vec<(u64, u64)> {
        let head = (self.data() + self.per * self.sector).max(MIB);
        let tail = (length - MIB).max(head);
        vec![(0, head), (tail, length - tail)]
    }

    /// The boot sector. `hidden`: the first sector of the partition on the disk.
    pub fn boot(&self, hidden: u64, serial: [u8; 4], label: Option<[u8; 11]>) -> Vec<u8> {
        let mut b = vec![0; self.sector as usize];
        put(&mut b, 0, &[0xEB, 0x58, 0x90]);
        put(&mut b, 3, b"MSDOS5.0");
        put(&mut b, 11, &(self.sector as u16).to_le_bytes());
        b[13] = self.per as u8;
        put(&mut b, 14, &(self.reserved as u16).to_le_bytes());
        b[16] = 2;
        b[21] = 0xF8;
        put(&mut b, 24, &63u16.to_le_bytes());
        put(&mut b, 26, &255u16.to_le_bytes());
        put(&mut b, 28, &u32::try_from(hidden).unwrap_or(u32::MAX).to_le_bytes());
        put(&mut b, 32, &(self.total as u32).to_le_bytes());
        put(&mut b, 36, &(self.fat as u32).to_le_bytes());
        put(&mut b, 44, &2u32.to_le_bytes());
        put(&mut b, 48, &1u16.to_le_bytes());
        put(&mut b, 50, &(BACKUP as u16).to_le_bytes());
        b[64] = 0x80;
        b[66] = 0x29;
        put(&mut b, 67, &serial);
        put(&mut b, 71, &label.unwrap_or(*b"NO NAME    "));
        put(&mut b, 82, b"FAT32   ");
        // int 18h: the BIOS tries the next disk. Then hlt, in a loop
        put(&mut b, 90, &[0xCD, 0x18, 0xF4, 0xEB, 0xFD]);
        put(&mut b, 510, &[0x55, 0xAA]);
        debug_assert!(fat::looks_like(&b));
        b
    }

    /// The copy of the boot sector and the two FSInfo sectors. `free`: the free clusters, `next`: where the search for them starts.
    pub fn reserved(&self, boot: &[u8], free: u64, next: u64) -> Vec<Put> {
        let empty = || vec![0u8; self.sector as usize];
        let mut info = empty();
        put(&mut info, 0, &0x4161_5252u32.to_le_bytes());
        put(&mut info, 484, &0x6141_7272u32.to_le_bytes());
        put(&mut info, 488, &(free as u32).to_le_bytes());
        put(&mut info, 492, &(next as u32).to_le_bytes());
        put(&mut info, 508, &0xAA55_0000u32.to_le_bytes());
        let mut third = empty();
        put(&mut third, 508, &0xAA55_0000u32.to_le_bytes());
        let at = |sector: u64, data: Vec<u8>| Put::new(sector * self.sector, data);
        vec![at(1, info.clone()), at(2, third.clone()), at(BACKUP, boot.to_vec()), at(BACKUP + 1, info), at(BACKUP + 2, third)]
    }

    /// Everything that is not zero, without the boot sector: its copy, the two FSInfo sectors, the FATs and the label.
    pub fn body(&self, boot: &[u8], label: Option<[u8; 11]>) -> Vec<Put> {
        let empty = || vec![0u8; self.sector as usize];
        let mut table = empty();
        for (i, v) in [0x0FFF_FFF8u32, 0x0FFF_FFFF, 0x0FFF_FFFF].into_iter().enumerate() {
            put(&mut table, i * 4, &v.to_le_bytes());
        }
        let at = |sector: u64, data: Vec<u8>| Put::new(sector * self.sector, data);
        // the root folder has one cluster
        let mut puts = self.reserved(boot, self.clusters - 1, 3);
        puts.extend([at(self.reserved, table.clone()), at(self.reserved + self.fat, table)]);
        if let Some(l) = label {
            let mut root = empty();
            put(&mut root, 0, &l);
            root[11] = 0x08;
            put(&mut root, 24, &DATE.to_le_bytes());
            puts.push(at(self.reserved + 2 * self.fat, root));
        }
        puts
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn each_shape_is_a_valid_fat32() {
        for sector in [512u64, 4096] {
            for cluster in [0u64, 512, 1024, 4096, 32768, 65536] {
                for length in [33 * MIB, 34 * MIB, 100 * MIB, 259 * MIB, 261 * MIB, 600 * MIB, 5000 * MIB, 32 << 30, 1 << 40, (2 << 40) - MIB, 2 << 40, 16 << 40] {
                    let Ok(s) = shape(sector, length, cluster) else { continue };
                    let at = format!("{sector} {cluster} {length} {s:?}");
                    assert!((LEAST..=MOST).contains(&s.clusters) && s.total <= length / sector, "{at}");
                    assert!((s.clusters + 2) * 4 <= s.fat * sector, "the FAT has a place for each cluster: {at}");
                    // no more than one sector of the FAT is without a use
                    assert!((s.clusters + 2) * 4 + 2 * sector > s.fat * sector, "{at}");
                    assert!(s.reserved >= 32 && s.reserved < 32 + 128 && (s.reserved + 2 * s.fat) % s.per == 0, "{at}");
                    assert!(s.reserved + 2 * s.fat + s.clusters * s.per <= s.total && s.reserved + 2 * s.fat + (s.clusters + 1) * s.per > s.total, "{at}");
                    assert!(cluster == 0 || s.per * sector == cluster, "{at}");
                }
                if cluster == 0 || cluster >= sector {
                    let least = smallest(sector, cluster);
                    assert!(shape(sector, least, cluster).is_ok(), "{sector} {cluster}");
                    assert!(shape(sector, least - 3 * MIB, cluster).is_err(), "{sector} {cluster}");
                }
            }
        }
        // the sizes of the specification
        for (length, cluster) in [(200 * MIB, 512), (4 << 30, 4096), (12 << 30, 8192), (20 << 30, 16384), (1 << 40, 32768), (2 << 40, 32768)] {
            assert_eq!(shape(512, length, 0).ok().map(|s| s.per * 512), Some(cluster));
        }
        assert!(shape(512, (2 << 40) + MIB, 0).is_err());
        assert_eq!(shape(4096, 300 * MIB, 0).ok().map(|s| s.per), Some(1));
    }

    #[test]
    fn labels() {
        assert_eq!(label(" usb stick "), Some(*b"USB STICK  "));
        for bad in ["twelve chars", "a/b", "ü", "a\nb"] {
            assert_eq!(label(bad), None, "{bad}");
        }
    }
}
