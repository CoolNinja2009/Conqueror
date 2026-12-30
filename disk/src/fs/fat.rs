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
            Kind::Fat12 => ((clusters + 2) * 3).div_ceil(2),
            Kind::Fat16 => (clusters + 2) * 2,
            _ => (clusters + 2) * 4,
        };
        let fat_bytes = fat_sectors * bps;
        if need > fat_bytes || need > MOST_FAT {
            return Err(damaged("the FAT is too small for the clusters"));
        }
        // FAT32 without mirrors names the FAT that is in use
        let flags = u16le(&b, 40);
        let single = fat32 && flags & 0x80 != 0;
        let active = if single { u64::from(flags & 15) } else { 0 };
        if active >= fats {
            return Err(damaged("the active FAT does not exist"));
        }
        let read = |n: u64| read_bytes(&*dev, (reserved + n * fat_sectors) * bps, need as usize);
        // the other FATs are copies of the first one: a bad sector in one of them loses nothing
        let table = read(active).or_else(|e| (1..fats).filter(|_| !single).find_map(|n| read(n).ok()).ok_or(e))?;
        let root_cluster = if fat32 { u64::from(u32le(&b, 44)) } else { 0 };
        let layout = Layout { cluster_size: spc * bps, clusters, first: data * bps };
        Ok(Fat { dev, kind, layout, table, reserved: reserved * bps, fats, fat_bytes, root_at: (reserved + fats * fat_sectors) * bps, root_bytes: root_entries * 32, root_cluster })
    }

    /// The FAT entry of a cluster of the disk (2 or more).
    fn next(&self, c: u64) -> u64 {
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
            c = self.next(c);
        }
        list
    }

    /// The first cluster of a deleted folder. Windows clears the high half of the number in the entry on FAT32, but the entry "." of the
    /// folder has the full number.
    fn folder_start(&self, first: u64, tries: &mut u32) -> u64 {
        let own = |c: u64| {
            let b = read_bytes(&*self.dev, self.place(c), 32).unwrap_or_default();
            b.starts_with(b".          ") && u64::from(u16le(&b, 20)) << 16 | u64::from(u16le(&b, 26)) == c
        };
        if self.kind != Kind::Fat32 || first >> 16 != 0 || (self.valid(first) && own(first)) {
            return first;
        }
        let mut c = first + (1 << 16);
        while self.valid(c) && *tries > 0 {
            *tries -= 1;
            if self.next(c) == 0 && own(c) {
                return c;
            }
            c += 1 << 16;
        }
        first
    }

    /// The clusters of a deleted folder: from its first cluster on, while the clusters are free and have entries. Empty: it is not a folder now.
    fn lost_folder(&self, first: u64, claimed: &mut Bits) -> Vec<Extent> {
        let cs = self.layout.cluster_size;
        let mut list = Vec::new();
        let mut c = first;
        while self.valid(c) && self.next(c) == 0 && !claimed.has(c) {
            let Ok(data) = read_bytes(&*self.dev, self.place(c), cs as usize) else { break };
            let start = c == first;
            if start && !(data.starts_with(b".          ") && data.get(32..43) == Some(b"..         ")) || !start && !folder_like(&data) {
                break;
            }
            claimed.take(c);
            push(&mut list, (c - first) * cs, Some(self.place(c)), cs, false);
            // an entry that starts with 0 is the end of the folder
            if data.as_chunks::<32>().0.iter().any(|e| e[0] == 0) || (c - first) >= 256 {
                break;
            }
            c += 1;
        }
        list
    }

    /// The name of the volume: its entry in the root folder, or the one of the boot sector.
    pub fn volume_label(&self) -> Option<[u8; 11]> {
        let root = match self.kind {
            Kind::Fat32 => self.chain(self.root_cluster, &mut Bits::new(self.layout.clusters + 2)),
            _ => vec![Extent { file_offset: 0, offset: Some(self.root_at), length: self.root_bytes, unwritten: false }],
        };
        'root: for x in &root {
            let Ok(data) = read_bytes(&*self.dev, x.offset?, x.length as usize) else { break };
            for e in data.as_chunks::<32>().0 {
                if e[0] == 0 {
                    break 'root;
                }
                if e[0] != 0xE5 && e[11] & 0x3F != 0x0F && e[11] & 0x08 != 0 {
                    return e[..11].try_into().ok();
                }
            }
        }
        let b = read_bytes(&*self.dev, 0, 512).ok()?;
        let at = if self.kind == Kind::Fat32 { 71 } else { 43 };
        b.get(at..at + 11)?.try_into().ok().filter(|l: &[u8; 11]| l != b"NO NAME    " && b[at - 5] == 0x29 && l.iter().all(|c| *c >= b' '))
    }

    /// False: the name of this entry has only the short form, with characters that depend on the language of the system that made it.
    pub fn sure_name(&self, e: &Entry) -> bool {
        let Ok(b) = read_bytes(&*self.dev, e.mark, 32) else { return false };
        let plain = b[..11].iter().all(|c| *c < 0x80 && *c != 0x05);
        plain || e.path.rsplit('/').next() != Some(&short_name(&b))
    }

    /// How many files and folders `walk` must give in this folder. None: a part of the folder can't be read, or its chain of clusters is damaged,
    /// so it can have more of them.
    pub fn children(&self, folder: &Entry) -> Option<usize> {
        let mut n = 0;
        for x in &folder.extents {
            let mut at = 0;
            while at < x.length {
                let take = (x.length - at).min(64 * 1024);
                let data = read_bytes(&*self.dev, x.offset? + at, take as usize).ok()?;
                at += take;
                for e in data.as_chunks::<32>().0 {
                    if e[0] == 0 {
                        return Some(n);
                    }
                    n += usize::from(e[0] != 0xE5 && e[0] != b'.' && e[11] & 0x3F != 0x0F && e[11] & 0x08 == 0);
                }
            }
        }
        // all clusters are full: then the chain must end with its mark. The root folder of FAT12 and FAT16 has no chain.
        let last = folder.extents.last()?;
        let end = match self.kind {
            Kind::Fat12 | Kind::Fat16 if last.offset == Some(self.root_at) => return Some(n),
            Kind::Fat12 => 0xFF8,
            Kind::Fat16 => 0xFFF8,
            _ => 0x0FFF_FFF8,
        };
        let cluster = (last.offset? + last.length - self.layout.first) / self.layout.cluster_size + 1;
        (self.next(cluster) >= end).then_some(n)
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

/// True when each entry of a cluster can be an entry of a folder.
fn folder_like(data: &[u8]) -> bool {
    let mut any = false;
    for e in data.as_chunks::<32>().0.iter().take_while(|e| e[0] != 0) {
        let long = e[11] == 0x0F && e[12] == 0 && e[26] == 0 && e[27] == 0;
        let short = e[11] & 0xC0 == 0 && e[11] & 0x0F != 0x0F && e[1..11].iter().all(|c| *c >= b' ');
        if !long && !short {
            return false;
        }
        any = true;
    }
    any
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
        // Windows writes the name only to the root folder: the boot sector then says "NO NAME"
        let own = self.volume_label().or_else(|| {
            let at = if self.kind == Kind::Fat32 { 71 } else { 43 };
            read_bytes(&*self.dev, 0, 512).ok()?.get(at..at + 11)?.try_into().ok()
        });
        let name: String = own.unwrap_or_default().iter().map(|c| char::from(*c)).collect();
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
            if self.next(i + 2) != 0 {
                runs.add(i, 1, f)?;
            }
        }
        runs.end(f)
    }

    fn entry(&self, _id: u64, mark: u64) -> Option<Entry> {
        let e = read_bytes(&*self.dev, mark, 32).ok()?;
        let high = if self.kind == Kind::Fat32 { u64::from(u16le(&e, 20)) << 16 } else { 0 };
        let first = high | u64::from(u16le(&e, 26));
        if matches!(e[0], 0 | b'.') || e[11] & 0x18 != 0 {
            return None;
        }
        let size = u64::from(u32le(&e, 28));
        // the cluster of an entry in a deleted folder is free also when the entry has no mark
        let deleted = e[0] == 0xE5 || (self.valid(first) && self.next(first) == 0);
        let extents = if deleted { self.guess(first, size) } else { self.chain(first, &mut Bits::new(self.layout.clusters + 2)) };
        let have: u64 = extents.iter().map(|x| x.length).sum();
        Some(Entry { id: first, size, valid: size, extents, deleted, modified: dos_time(u16le(&e, 24), u16le(&e, 22)), attributes: u32::from(e[11]), mark, broken: have < size, ..Default::default() })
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
        // (path, extents, deleted) of the folders that wait
        let mut queue: Vec<(String, Vec<Extent>, bool)> = Vec::new();
        // the deleted folders come after all others, so they can't claim a cluster of a folder that is there
        let mut late: Vec<(String, u64)> = Vec::new();
        let mut tries = 1u32 << 16;
        let mut root = Entry { path: "/".into(), folder: true, ..Default::default() };
        root.extents = if self.kind == Kind::Fat32 {
            root.id = self.root_cluster;
            self.chain(self.root_cluster, &mut claimed)
        } else {
            vec![Extent { file_offset: 0, offset: Some(self.root_at), length: self.root_bytes, unwritten: false }]
        };
        queue.push(("/".into(), root.extents.clone(), false));
        visit(root)?;
        let mut done = 0;
        loop {
            let Some((folder, extents, gone)) = queue.pop() else {
                let Some((folder, first)) = late.pop() else { break };
                let extents = self.lost_folder(self.folder_start(first, &mut tries), &mut claimed);
                queue.push((folder, extents, true));
                continue;
            };
            let mut long = Long::default();
            'folder: for x in &extents {
                let Some(start) = x.offset else { continue };
                let mut at = 0;
                while at < x.length {
                    let take = (x.length - at).min(64 * 1024);
                    let Ok(data) = read_bytes(&*self.dev, start + at, take as usize) else { break 'folder };
                    let place = start + at;
                    at += take;
                    done += take / self.layout.cluster_size;
                    tick(done.min(total), total)?;
                    for (i, e) in data.as_chunks::<32>().0.iter().enumerate() {
                        if e[0] == 0 {
                            break 'folder;
                        }
                        let deleted = gone || e[0] == 0xE5;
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
                            queue.push((path.clone(), extents.clone(), false));
                        } else if is_folder && late.len() < 1 << 20 {
                            late.push((path.clone(), first));
                        }
                        let have: u64 = extents.iter().map(|x| x.length).sum();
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
                            mark: place + i as u64 * 32,
                            broken: have < size,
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
