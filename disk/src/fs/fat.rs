//! FAT12, FAT16 and FAT32, with long names.
use std::sync::Arc;

use super::*;

const MOST_FAT: u64 = 1 << 30;

pub fn looks_like(b: &[u8]) -> bool {
    let bps = u16le(b, 11);
    let spc = u8at(b, 13);
    (u8at(b, 0) == 0xEB || u8at(b, 0) == 0xE9)
        && matches!(bps, 512 | 1024 | 2048 | 4096)
        && spc.is_power_of_two()
        && u16le(b, 14) > 0
        && (1..=4).contains(&u8at(b, 16))
        && (u16le(b, 22) > 0 || (u32le(b, 36) > 0 && u16le(b, 17) == 0))
}

pub struct Fat {
    dev: Arc<dyn Dev>,
    kind: Kind,
    layout: Layout,
    /// The first FAT that is in use.
    table: Vec<u8>,
    reserved: u64,
    fats: u64,
    fat_bytes: u64,
    root_at: u64,
    root_bytes: u64,
    root_cluster: u64,
}

impl Fat {
    pub fn open(dev: Arc<dyn Dev>) -> Result<Fat, Fail> {
        let b = read_bytes(&*dev, 0, 512)?;
        if !looks_like(&b) {
            return Err(damaged("the boot sector is not FAT"));
        }
        let bps = u64::from(u16le(&b, 11));
        let spc = u64::from(u8at(&b, 13));
        let reserved = u64::from(u16le(&b, 14));
        let fats = u64::from(u8at(&b, 16));
        let root_entries = u64::from(u16le(&b, 17));
        let total = if u16le(&b, 19) != 0 { u64::from(u16le(&b, 19)) } else { u64::from(u32le(&b, 32)) };
        let fat32 = u16le(&b, 22) == 0;
        let fat_sectors = if fat32 { u64::from(u32le(&b, 36)) } else { u64::from(u16le(&b, 22)) };
        let root_sectors = (root_entries * 32).div_ceil(bps);
        let data = reserved + fats * fat_sectors + root_sectors;
        if total <= data || total * bps > dev.size() {
            return Err(damaged("the sizes of the boot sector are wrong"));
        }
        let clusters = (total - data) / spc;
        if clusters == 0 || clusters >= 0x0FFF_FFF5 {
            return Err(damaged("the number of clusters is wrong"));
        }
        let kind = if fat32 {
            Kind::Fat32
        } else if clusters < 4085 {
            Kind::Fat12
        } else {
            Kind::Fat16
        };
        let need = match kind {
            Kind::Fat12 => (clusters + 2) * 3 / 2 + 1,
            Kind::Fat16 => (clusters + 2) * 2,
            _ => (clusters + 2) * 4,
        };
        let fat_bytes = fat_sectors * bps;
        if need > fat_bytes || need > MOST_FAT {
            return Err(damaged("the FAT is too small for the clusters"));
        }
        // FAT32 without mirrors names the FAT that is in use
        let flags = u16le(&b, 40);
        let active = if fat32 && flags & 0x80 != 0 { u64::from(flags & 15) } else { 0 };
        if active >= fats {
            return Err(damaged("the active FAT does not exist"));
        }
        let table = read_bytes(&*dev, (reserved + active * fat_sectors) * bps, need as usize)?;
        let root_cluster = if fat32 { u64::from(u32le(&b, 44)) } else { 0 };
        let layout = Layout { cluster_size: spc * bps, clusters, first: data * bps };
        Ok(Fat { dev, kind, layout, table, reserved: reserved * bps, fats, fat_bytes, root_at: (reserved + fats * fat_sectors) * bps, root_bytes: root_entries * 32, root_cluster })
    }

    /// The FAT entry of a cluster of the disk (2 or more).
    fn entry(&self, c: u64) -> u64 {
        let c = c as usize;
        match self.kind {
            Kind::Fat12 => {
                let v = u16le(&self.table, c + c / 2);
                u64::from(if c & 1 == 0 { v & 0xFFF } else { v >> 4 })
            }
            Kind::Fat16 => u64::from(u16le(&self.table, c * 2)),
            _ => u64::from(u32le(&self.table, c * 4) & 0x0FFF_FFFF),
        }
    }
    fn valid(&self, c: u64) -> bool {
        c >= 2 && c - 2 < self.layout.clusters
    }
    fn place(&self, c: u64) -> u64 {
        self.layout.first + (c - 2) * self.layout.cluster_size
    }

    /// The extents of a chain. A cluster that another chain has ends the chain, so all chains of a walk are finite.
    fn chain(&self, mut c: u64, claimed: &mut Bits) -> Vec<Extent> {
        let cs = self.layout.cluster_size;
        let mut list = Vec::new();
        let mut at = 0;
        while self.valid(c) && claimed.take(c) {
            push(&mut list, at, Some(self.place(c)), cs, false);
            at += cs;
            c = self.entry(c);
        }
        list
    }

    /// The clusters of a deleted file: the FAT does not have its chain, so this takes them in one piece.
    fn guess(&self, c: u64, size: u64) -> Vec<Extent> {
        if !self.valid(c) || size == 0 {
            return Vec::new();
        }
        let n = size.div_ceil(self.layout.cluster_size).min(self.layout.clusters - (c - 2));
        vec![Extent { file_offset: 0, offset: Some(self.place(c)), length: n * self.layout.cluster_size, unwritten: false }]
    }
}

/// The long name entries that wait for their short entry.
#[derive(Default)]
struct Long {
    parts: Vec<[u16; 13]>,
    sum: u8,
    next: u8,
    deleted: bool,
}
impl Long {
    fn add(&mut self, e: &[u8]) {
        let deleted = e[0] == 0xE5;
        let (order, sum) = (e[0] & 0x1F, e[13]);
        let first = !deleted && e[0] & 0x40 != 0;
        if first || (deleted && (!self.deleted || sum != self.sum)) {
            self.parts.clear();
        } else if self.parts.is_empty() || sum != self.sum || deleted != self.deleted || (!deleted && order != self.next) {
            self.parts.clear();
            return;
        }
        if self.parts.len() >= 20 {
            self.parts.clear();
            return;
        }
        let mut p = [0u16; 13];
        for (i, at) in [1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30].into_iter().enumerate() {
            p[i] = u16le(e, at);
        }
        self.parts.push(p);
        (self.sum, self.deleted) = (sum, deleted);
        self.next = order.wrapping_sub(1);
    }
    /// The long name of a short entry, if it belongs to it.
    fn take(&mut self, short: &[u8]) -> Option<String> {
        let parts = std::mem::take(&mut self.parts);
        let deleted = short[0] == 0xE5;
        let sum = short[..11].iter().fold(0u8, |s, c| s.rotate_right(1).wrapping_add(*c));
        // the first byte of a deleted name is lost, so its sum cannot be checked
        if parts.is_empty() || deleted != self.deleted || (!deleted && (self.next != 0 || sum != self.sum)) {
            return None;
        }
        let units = parts.iter().rev().flatten().copied().take_while(|u| *u != 0 && *u != 0xFFFF);
        let name: String = char::decode_utf16(units).map(|c| c.unwrap_or('\u{fffd}')).collect();
        (!name.is_empty()).then(|| clean(name))
    }
}

fn short_name(e: &[u8]) -> String {
    let part = |b: &[u8], lower: bool| {
        let s: String = b.iter().map(|c| char::from(*c)).collect();
        let s = s.trim_end_matches(' ').to_string();
        if lower { s.to_ascii_lowercase() } else { s }
    };
    let mut head: [u8; 8] = e[..8].try_into().unwrap_or([b' '; 8]);
    match head[0] {
        0x05 => head[0] = 0xE5,
        0xE5 => head[0] = b'_',
        _ => {}
    }
    let name = part(&head, e[12] & 8 != 0);
    let ext = part(&e[8..11], e[12] & 16 != 0);
    clean(if ext.is_empty() { name } else { format!("{name}.{ext}") })
}

impl FileSystem for Fat {
    fn label(&self) -> String {
        let at = if self.kind == Kind::Fat32 { 71 } else { 43 };
        let b = read_bytes(&*self.dev, 0, 512).unwrap_or_default();
        let name: String = b.get(at..at + 11).unwrap_or_default().iter().map(|c| char::from(*c)).collect();
        let name = name.trim_end_matches([' ', '\0']);
        if name == "NO NAME" { String::new() } else { name.to_string() }
    }
    fn kind(&self) -> Kind {
        self.kind
    }
    fn layout(&self) -> Layout {
        self.layout
    }
    fn used(&self, f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        let mut runs = Runs::default();
        for i in 0..self.layout.clusters {
            if self.entry(i + 2) != 0 {
                runs.add(i, 1, f)?;
            }
        }
        runs.end(f)
    }

    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        let total = self.layout.clusters;
        let mut claimed = Bits::new(total + 2);
        let system = |path: &str, offset: u64, length: u64| Entry {
            path: path.into(),
            size: length,
            valid: length,
            extents: vec![Extent { file_offset: 0, offset: Some(offset), length, unwritten: false }],
            system: true,
            ..Default::default()
        };
        if what.system {
            visit(system("/$Boot", 0, self.reserved))?;
            for i in 0..self.fats {
                visit(system(&format!("/$FAT{}", i + 1), self.reserved + i * self.fat_bytes, self.fat_bytes))?;
            }
        }
        // (path, extents) of the folders that wait
        let mut queue: Vec<(String, Vec<Extent>)> = Vec::new();
        let mut root = Entry { path: "/".into(), folder: true, ..Default::default() };
        root.extents = if self.kind == Kind::Fat32 {
            root.id = self.root_cluster;
            self.chain(self.root_cluster, &mut claimed)
        } else {
            vec![Extent { file_offset: 0, offset: Some(self.root_at), length: self.root_bytes, unwritten: false }]
        };
        queue.push(("/".into(), root.extents.clone()));
        visit(root)?;
        let mut done = 0;
        while let Some((folder, extents)) = queue.pop() {
            let mut long = Long::default();
            'folder: for x in &extents {
                let Some(start) = x.offset else { continue };
                let mut at = 0;
                while at < x.length {
                    let take = (x.length - at).min(64 * 1024);
                    let Ok(data) = read_bytes(&*self.dev, start + at, take as usize) else { break 'folder };
                    at += take;
                    done += take / self.layout.cluster_size;
                    tick(done.min(total), total)?;
                    for e in data.as_chunks::<32>().0 {
                        if e[0] == 0 {
                            break 'folder;
                        }
                        let deleted = e[0] == 0xE5;
                        if e[11] & 0x3F == 0x0F {
                            long.add(e);
                            continue;
                        }
                        let name = long.take(e);
                        if e[11] & 0x08 != 0 || e[0] == b'.' || (deleted && !what.deleted) {
                            continue;
                        }
                        let name = name.unwrap_or_else(|| short_name(e));
                        let path = join(&folder, &name);
                        if name.is_empty() || name == "." || name == ".." || path.len() > PATH_MOST {
                            continue;
                        }
                        let high = if self.kind == Kind::Fat32 { u64::from(u16le(e, 20)) << 16 } else { 0 };
                        let first = high | u64::from(u16le(e, 26));
                        let is_folder = e[11] & 0x10 != 0;
                        let size = if is_folder { 0 } else { u64::from(u32le(e, 28)) };
                        let extents = if deleted {
                            self.guess(first, size)
                        } else {
                            self.chain(first, &mut claimed)
                        };
                        if is_folder && !deleted {
                            queue.push((path.clone(), extents.clone()));
                        }
                        visit(Entry {
                            id: first,
                            path,
                            size,
                            valid: size,
                            extents,
                            created: dos_time(u16le(e, 16), u16le(e, 14)),
                            modified: dos_time(u16le(e, 24), u16le(e, 22)),
                            accessed: dos_time(u16le(e, 18), 0),
                            folder: is_folder,
                            deleted,
                            attributes: u32::from(e[11]),
                            ..Default::default()
                        })?;
                    }
                }
            }
        }
        Ok(())
    }

    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        read_extents(&*self.dev, entry, offset, buf)
    }
}
