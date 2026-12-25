//! A small Minix volume from the format description: version 1, 2 or 3, both byte orders, zones of one or more blocks.
use crate::common::*;

#[derive(Clone, Copy)]
pub struct Options {
    pub version: u8,
    pub big: bool,
    /// The most characters of a name.
    pub name: usize,
    pub block: usize,
    pub log: u32,
    /// With a file that needs the triple indirect zone. It has a size of 64 MiB, nearly all of it a hole.
    pub triple: bool,
}

const TIME: u32 = 1_700_000_000;

struct Volume {
    o: Options,
    data: Vec<u8>,
    meta: Vec<(u64, u64)>,
    zone: usize,
    next: usize,
    table: usize,
    inodes: usize,
}

impl Volume {
    fn w16(&mut self, at: usize, v: usize) {
        let v = u16::try_from(v).unwrap();
        put(&mut self.data, at, &if self.o.big { v.to_be_bytes() } else { v.to_le_bytes() });
    }
    fn w32(&mut self, at: usize, v: u32) {
        put(&mut self.data, at, &if self.o.big { v.to_be_bytes() } else { v.to_le_bytes() });
    }
    fn width(&self) -> usize {
        if self.o.version == 1 { 2 } else { 4 }
    }
    fn pointer(&mut self, at: usize, v: usize) {
        if self.o.version == 1 { self.w16(at, v) } else { self.w32(at, v as u32) }
    }
    fn take(&mut self) -> usize {
        self.next += 1;
        assert!((self.next) * self.zone <= self.data.len());
        self.next - 1
    }
    /// Writes a tree of pointers for `zones` (0: a hole) and gives its top.
    fn tree(&mut self, zones: &[usize], level: u32) -> usize {
        if zones.iter().all(|z| *z == 0) {
            return 0;
        }
        if level == 0 {
            return zones[0];
        }
        let each = self.o.block / self.width();
        let at = self.take();
        self.meta.push(((at * self.zone) as u64, 64));
        for (i, part) in zones.chunks(each.pow(level - 1)).enumerate() {
            let p = self.tree(part, level - 1);
            self.pointer(at * self.zone + i * self.width(), p);
        }
        at
    }
    fn inode(&mut self, mode: usize, size: usize, zones: &[usize]) -> usize {
        self.inodes += 1;
        let number = self.inodes;
        self.set_inode(number, mode, size, zones);
        number
    }
    fn set_inode(&mut self, number: usize, mode: usize, size: usize, zones: &[usize]) {
        let each = self.o.block / self.width();
        let v1 = self.o.version == 1;
        let at = self.table + (number - 1) * if v1 { 32 } else { 64 };
        self.w16(at, mode);
        if v1 {
            self.w32(at + 4, size as u32);
            self.w32(at + 8, TIME);
            self.data[at + 13] = 1;
        } else {
            self.w16(at + 2, 1);
            self.w32(at + 8, size as u32);
            self.w32(at + 12, TIME + 1);
            self.w32(at + 16, TIME);
            self.w32(at + 20, TIME + 2);
        }
        let pointers = at + if v1 { 14 } else { 24 };
        for (i, z) in zones.iter().take(7).enumerate() {
            self.pointer(pointers + i * self.width(), *z);
        }
        let mut rest = zones.get(7..).unwrap_or(&[]);
        for level in 1..=if v1 { 2 } else { 3 } {
            let (now, later) = rest.split_at(rest.len().min(each.pow(level)));
            let top = if now.is_empty() { 0 } else { self.tree(now, level) };
            self.pointer(pointers + (6 + level as usize) * self.width(), top);
            rest = later;
        }
        assert!(rest.is_empty());
    }
    /// Writes a file. A zone with zeros only is a hole. `gap`: a zone of another file is between two zones.
    fn file(&mut self, content: &[u8], gap: bool) -> usize {
        let zone = self.zone;
        let mut zones = Vec::new();
        for part in content.chunks(zone) {
            if part.iter().all(|b| *b == 0) {
                zones.push(0);
                continue;
            }
            let z = self.take();
            put(&mut self.data, z * zone, part);
            if gap {
                self.take();
            }
            zones.push(z);
        }
        self.inode(0o100644, content.len(), &zones)
    }
    fn folder(&mut self, number: usize, parent: usize, names: &[(&str, usize)]) {
        let head = if self.o.version == 3 { 4 } else { 2 };
        let slot = head + self.o.name;
        let all: Vec<(&str, usize)> = [(".", number), ("..", parent), ("gone", 0)].into_iter().chain(names.iter().copied()).collect();
        let mut zones = Vec::new();
        for part in all.chunks(self.zone / slot) {
            let z = self.take();
            zones.push(z);
            self.meta.push(((z * self.zone) as u64, (part.len() * slot) as u64));
            for (i, (name, inode)) in part.iter().enumerate() {
                let at = z * self.zone + i * slot;
                if head == 4 { self.w32(at, *inode as u32) } else { self.w16(at, *inode) }
                assert!(name.len() <= self.o.name);
                put(&mut self.data, at + head, name.as_bytes());
            }
        }
        self.set_inode(number, 0o040755, all.len() * slot, &zones);
    }
}

pub fn build(o: Options) -> Image {
    let zone = o.block << o.log;
    let zones = (4 << 20) / zone;
    let count = 320;
    let inode = if o.version == 1 { 32 } else { 64 };
    let table = 4 * o.block;
    let first = (table + count * inode).div_ceil(zone);
    let mut v = Volume { o, data: vec![0; zones * zone], meta: vec![(1024, 32), (table as u64, 16 * inode as u64)], zone, next: first, table, inodes: 1 };
    let long = "a".repeat(o.name);
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let mut root: Vec<(String, usize)> = Vec::new();

    // the content of the holes is zeros
    let mut sparse = content(4, 40 * zone + 77);
    sparse[3 * zone..20 * zone].fill(0);
    let per = o.block / if o.version == 1 { 2 } else { 4 };
    let mut big = content(5, zone * (7 + per + 40) + 5);
    big[9 * zone..(per + 2) * zone].fill(0);
    let mut plain = vec![("empty", Vec::new(), false), ("small.txt", b"Hello, Minix".to_vec(), false), ("blocks.bin", content(3, 6 * zone + 100), true), ("sparse.bin", sparse, false), ("double.bin", big, true), (&long, content(6, 10), false)];
    if o.triple {
        let mut t = vec![0; (7 + per + per * per + per + 3) * o.block + 9];
        let n = t.len();
        t[n - 1500..].copy_from_slice(&content(7, 1500));
        plain.push(("triple.bin", t, false));
    }
    for (name, data, gap) in plain {
        let i = v.file(&data, gap);
        root.push((name.into(), i));
        files.push((format!("/{name}"), data));
    }
    root.push(("again".into(), root[1].1));
    root.push(("Größe".into(), v.file(b"umlaut", false)));
    files.push(("/Größe".into(), b"umlaut".to_vec()));
    let z = v.take();
    put(&mut v.data, z * zone, b"small.txt");
    root.push(("link".into(), v.inode(0o120777, 9, &[z])));
    root.push(("pipe".into(), v.inode(0o010644, 0, &[])));
    files.extend([("/link".into(), Vec::new()), ("/pipe".into(), Vec::new())]);

    v.inodes += 2;
    let (sub, deep) = (v.inodes - 1, v.inodes);
    root.push(("Folder".into(), sub));
    let mut names = vec![("deep".to_string(), deep)];
    for i in 0..200 {
        let data = format!("file {i}").into_bytes();
        names.push((format!("many {i}"), v.file(&data, false)));
        files.push((format!("/Folder/many {i}"), data));
    }
    let bottom = v.file(b"at the bottom", false);
    files.push(("/Folder/deep/bottom".into(), b"at the bottom".to_vec()));
    v.folder(deep, sub, &[("bottom", bottom)]);
    v.folder(sub, 1, &names.iter().map(|n| (n.0.as_str(), n.1)).collect::<Vec<_>>());
    v.folder(1, 1, &root.iter().map(|n| (n.0.as_str(), n.1)).collect::<Vec<_>>());

    let magic = match (o.version, o.name) {
        (1, 14) => 0x137f,
        (1, _) => 0x138f,
        (2, 14) => 0x2468,
        (2, _) => 0x2478,
        _ => 0x4d5a,
    };
    if o.version == 3 {
        v.w32(1024, count as u32);
        for (at, n) in [(6, 1), (8, 1), (10, first), (12, o.log as usize), (14, 1), (24, magic), (28, o.block)] {
            v.w16(1024 + at, n);
        }
        v.w32(1024 + 16, i32::MAX as u32);
        v.w32(1024 + 20, zones as u32);
    } else {
        for (at, n) in [(0, count), (2, if o.version == 1 { zones } else { 0 }), (4, 1), (6, 1), (8, first), (10, o.log as usize), (16, magic), (18, 1)] {
            v.w16(1024 + at, n);
        }
        v.w32(1024 + 12, i32::MAX as u32);
        v.w32(1024 + 20, if o.version == 1 { 0 } else { zones as u32 });
    }
    Image { data: v.data, meta: v.meta, files, folders: vec!["/Folder".into(), "/Folder/deep".into()], deleted: Vec::new(), cluster: zone as u64 }
}
