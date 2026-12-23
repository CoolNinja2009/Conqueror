//! A small FAT reader that takes only the folders on the way to a file. The start of a packed image is enough for it, and `write/fatfill.rs`
//! uses its places to add files.
use std::sync::Arc;

use crate::dev::{read_bytes, Dev};
use crate::fs::{fat, u16le, u32le, utf16};
use crate::job::Fail;

const MOST_FOLDER: u64 = 2 << 20;

#[derive(Debug, Clone)]
pub struct Item {
    pub name: String,
    /// The 8.3 name as the entry has it.
    pub short: [u8; 11],
    pub folder: bool,
    pub cluster: u32,
    pub size: u64,
}

pub struct Volume {
    pub dev: Arc<dyn Dev>,
    /// The first byte of the volume on the device.
    pub start: u64,
    pub sector: u64,
    /// The bytes of a cluster.
    pub cluster: u64,
    pub reserved: u64,
    pub fats: u64,
    /// The sectors of one FAT.
    pub fat: u64,
    /// The entries of the root folder of FAT12 and FAT16. 0: FAT32.
    pub root_entries: u64,
    pub root_cluster: u32,
    /// The first sector of the clusters.
    pub data: u64,
    pub clusters: u64,
    pub info: u64,
    /// 12, 16 or 32.
    pub bits: u8,
}

fn damaged() -> Fail {
    Fail::new("damaged", "The FAT file system is damaged.")
}

impl Volume {
    /// The volume at this place. None: there is no FAT.
    pub fn open(dev: Arc<dyn Dev>, start: u64) -> Option<Volume> {
        let b = read_bytes(&*dev, start, 512).ok().filter(|b| fat::looks_like(b))?;
        let sector = u64::from(u16le(&b, 11));
        let cluster = u64::from(b[13]) * sector;
        let small = u64::from(u16le(&b, 19));
        let total = if small == 0 { u64::from(u32le(&b, 32)) } else { small };
        let short = u64::from(u16le(&b, 22));
        let size = if short == 0 { u64::from(u32le(&b, 36)) } else { short };
        let (reserved, fats, root_entries) = (u64::from(u16le(&b, 14)), u64::from(b[16]), u64::from(u16le(&b, 17)));
        if sector < 512 || cluster == 0 || size == 0 || fats == 0 {
            return None;
        }
        let data = reserved + fats * size + (root_entries * 32).div_ceil(sector);
        let clusters = total.checked_sub(data)? / u64::from(b[13]);
        let bits = match clusters {
            _ if short == 0 => 32,
            n if n < 4085 => 12,
            _ => 16,
        };
        if (clusters + 2) * u64::from(bits) > size * sector * 8 + u64::from(bits) * 8 {
            return None;
        }
        Some(Volume { dev, start, sector, cluster, reserved, fats, fat: size, root_entries, root_cluster: u32le(&b, 44), data, clusters, info: u64::from(u16le(&b, 48)), bits })
    }

    /// The place of a cluster on the device.
    pub fn place(&self, cluster: u32) -> Option<u64> {
        let n = u64::from(cluster).checked_sub(2).filter(|n| *n < self.clusters)?;
        Some(self.start + self.data * self.sector + n * self.cluster)
    }

    /// The entry of a cluster in the first FAT.
    pub fn entry(&self, cluster: u32) -> Result<u32, Fail> {
        let base = self.start + self.reserved * self.sector;
        let n = u64::from(cluster);
        Ok(match self.bits {
            12 => {
                let v = u16le(&read_bytes(&*self.dev, base + n * 3 / 2, 2)?, 0);
                u32::from(if n % 2 == 0 { v & 0xFFF } else { v >> 4 })
            }
            16 => u32::from(u16le(&read_bytes(&*self.dev, base + n * 2, 2)?, 0)),
            _ => u32le(&read_bytes(&*self.dev, base + n * 4, 4)?, 0) & 0x0FFF_FFFF,
        })
    }

    /// The clusters of a chain, at most `most` bytes of them.
    pub fn chain(&self, first: u32, most: u64) -> Result<Vec<u32>, Fail> {
        let mut list = Vec::new();
        let mut at = first;
        while (2..self.clusters + 2).contains(&u64::from(at)) {
            if list.len() as u64 * self.cluster >= most {
                break;
            }
            // a circle
            if list.len() as u64 > self.clusters {
                return Err(damaged());
            }
            list.push(at);
            at = self.entry(at)?;
        }
        Ok(list)
    }

    /// The bytes of a folder in pieces: (place on the device, bytes). None: the root folder.
    pub fn folder(&self, of: Option<&Item>) -> Result<Vec<(u64, Vec<u8>)>, Fail> {
        let first = match of {
            None if self.root_entries > 0 => {
                let at = self.start + (self.reserved + self.fats * self.fat) * self.sector;
                return Ok(vec![(at, read_bytes(&*self.dev, at, (self.root_entries * 32) as usize)?)]);
            }
            None => self.root_cluster,
            Some(i) => i.cluster,
        };
        let mut out = Vec::new();
        for c in self.chain(first, MOST_FOLDER)? {
            let at = self.place(c).ok_or_else(damaged)?;
            out.push((at, read_bytes(&*self.dev, at, self.cluster as usize)?));
        }
        Ok(out)
    }

    pub fn list(&self, of: Option<&Item>) -> Result<Vec<Item>, Fail> {
        let mut out = Vec::new();
        let mut long: Vec<u8> = Vec::new();
        for (_, data) in self.folder(of)? {
            for e in data.chunks_exact(32) {
                match (e[0], e[11] & 0x3F) {
                    (0, _) => return Ok(out),
                    (0xE5, _) => long.clear(),
                    (n, 0x0F) => {
                        if n & 0x40 != 0 {
                            long.clear();
                        }
                        // the last piece of the name comes first
                        long.splice(0..0, [&e[1..11], &e[14..26], &e[28..32]].concat());
                    }
                    (_, a) if a & 8 != 0 => long.clear(),
                    (_, a) => {
                        let short: [u8; 11] = e[..11].try_into().unwrap_or_default();
                        let text = |b: &[u8]| String::from_utf8_lossy(b).trim_end().to_string();
                        let (base, more) = (text(&short[..8]), text(&short[8..]));
                        let short_name = if more.is_empty() { base } else { format!("{base}.{more}") };
                        let name = match utf16(&long).split('\0').next() {
                            Some(l) if !l.is_empty() => l.to_string(),
                            _ => short_name,
                        };
                        long.clear();
                        if name != "." && name != ".." {
                            out.push(Item { name, short, folder: a & 0x10 != 0, cluster: u32::from(u16le(e, 20)) << 16 & 0x0FFF_0000 | u32::from(u16le(e, 26)), size: u64::from(u32le(e, 28)) });
                        }
                    }
                }
            }
        }
        Ok(out)
    }

    /// The items of a folder by its path, for example "efi/boot". Empty: it is not there or can't be read.
    pub fn at(&self, path: &str) -> Vec<Item> {
        let mut list = self.list(None).unwrap_or_default();
        for p in path.split('/').filter(|p| !p.is_empty()) {
            let Some(f) = list.into_iter().find(|i| i.folder && i.name.eq_ignore_ascii_case(p)) else { return Vec::new() };
            list = self.list(Some(&f)).unwrap_or_default();
        }
        list
    }

    pub fn read(&self, item: &Item, from: u64, len: u64) -> Result<Vec<u8>, Fail> {
        let end = (from + len).min(item.size);
        let mut out = Vec::new();
        for (i, c) in self.chain(item.cluster, end)?.into_iter().enumerate() {
            let at = i as u64 * self.cluster;
            let (a, b) = (from.max(at), end.min(at + self.cluster));
            if a < b {
                out.extend(read_bytes(&*self.dev, self.place(c).ok_or_else(damaged)? + a - at, (b - a) as usize)?);
            }
        }
        if out.len() as u64 == end.saturating_sub(from) { Ok(out) } else { Err(damaged()) }
    }

    /// A small text file. None: it is not there, or it can't be read.
    pub fn text(&self, path: &str) -> Option<String> {
        let (folder, name) = path.rsplit_once('/').unwrap_or(("", path));
        let i = self.at(folder).into_iter().find(|i| !i.folder && i.name.eq_ignore_ascii_case(name))?;
        self.read(&i, 0, i.size.min(1 << 20)).ok().map(|b| String::from_utf8_lossy(&b).into_owned())
    }
}
