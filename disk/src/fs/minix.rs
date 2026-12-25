//! Minix, version 1 and version 2 (names of 14 or 30 characters) and version 3 (60 characters), with little-endian and
//! big-endian numbers. A zone is one or more blocks, and a file has direct, indirect, double and triple indirect zones.
//!
//! The signature has only 2 bytes. So the reader accepts a volume only when all numbers of the superblock, the inode of
//! the top folder and the first two names in it agree.
use std::collections::HashSet;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::tree::{self, Folders, Id};
use super::*;

const ROOT: u64 = 1;
const DIRECT: usize = 7;

/// The numbers of the superblock. All readers of the structures are here, because `looks_like` has no `Arc` of the device.
#[derive(Clone, Copy)]
struct Shape {
    big: bool,
    version: u8,
    /// The length of an entry of a folder: the number of the inode and the name.
    slot: usize,
    bs: u64,
    zone: u64,
    zones: u64,
    first: u64,
    inodes: u64,
    /// The first byte of the table of inodes.
    table: u64,
    /// Linux marks a volume of version 1 and 2 that it closed. In version 3 only Minix does it, so no mark tells nothing there.
    closed: bool,
    /// Version 3 has flags that a reader must know. None are known.
    strange: bool,
}

struct Inode {
    mode: u16,
    size: u64,
    times: [Option<i64>; 2],
    pointers: Vec<u64>,
}

impl Shape {
    fn n16(&self, b: &[u8], at: usize) -> u64 {
        u64::from(if self.big { u16be(b, at) } else { u16le(b, at) })
    }
    fn n32(&self, b: &[u8], at: usize) -> u64 {
        u64::from(if self.big { u32be(b, at) } else { u32le(b, at) })
    }
    fn inode_size(&self) -> u64 {
        if self.version == 1 { 32 } else { 64 }
    }

    /// None: this is not Minix, or a part of the superblock or of the top folder is wrong.
    fn read(dev: &dyn Dev) -> Option<Shape> {
        let s = read_bytes(dev, 1024, 32).ok()?;
        let (big, version, name) = [false, true].into_iter().find_map(|big| {
            let n = |at| if big { u16be(&s, at) } else { u16le(&s, at) };
            match (n(16), n(24)) {
                (_, 0x4d5a) => Some((big, 3, 60)),
                (0x137f, _) => Some((big, 1, 14)),
                (0x138f, _) => Some((big, 1, 30)),
                (0x2468, _) => Some((big, 2, 14)),
                (0x2478, _) => Some((big, 2, 30)),
                _ => None,
            }
        })?;
        let mut m = Shape { big, version, slot: name + if version == 3 { 4 } else { 2 }, bs: 1024, zone: 0, zones: 0, first: 0, inodes: 0, table: 0, closed: true, strange: false };
        // version 3 has a longer first number, so the places are different
        let shift = if version == 3 { 2 } else { 0 };
        let (inode_map, zone_map, first, log) = (m.n16(&s, 4 + shift), m.n16(&s, 6 + shift), m.n16(&s, 8 + shift), m.n16(&s, 10 + shift));
        if version == 3 {
            m.inodes = m.n32(&s, 0);
            m.bs = m.n16(&s, 28);
            m.strange = m.n16(&s, 14) & 0xff00 != 0;
        } else {
            m.inodes = m.n16(&s, 0);
            m.closed = m.n16(&s, 18) & 3 == 1;
        }
        m.zones = if version == 1 { m.n16(&s, 2) } else { m.n32(&s, 20) };
        if !m.bs.is_power_of_two() || !(1024..=32768).contains(&m.bs) || log > 5 || m.inodes == 0 || inode_map == 0 || zone_map == 0 {
            return None;
        }
        m.zone = m.bs << log;
        // block 0 is for the start code, block 1 for the superblock
        let table = 2 + inode_map + zone_map;
        let least = (table + (m.inodes * m.inode_size()).div_ceil(m.bs)).div_ceil(1 << log);
        // on a large volume the number does not fit, and 0 stands for it
        m.first = if first == 0 && version == 3 && least > 0xffff { least } else { first };
        m.table = table * m.bs;
        let bits = m.bs * 8;
        if m.first < least || m.first >= m.zones || m.zones * m.zone > dev.size() || inode_map * bits < m.inodes + 1 || zone_map * bits < m.zones - m.first + 1 {
            return None;
        }
        let root = m.inode(&read_bytes(dev, m.table, 64).ok()?);
        let slot = m.slot as u64;
        if root.mode & 0xf000 != 0x4000 || root.size < 2 * slot || !root.size.is_multiple_of(slot) || !(m.first..m.zones).contains(&root.pointers[0]) {
            return None;
        }
        let names = read_bytes(dev, root.pointers[0] * m.zone, 2 * m.slot).ok()?;
        let (one, two) = names.split_at(m.slot);
        (m.slot_of(one) == (ROOT, b".") && m.slot_of(two) == (ROOT, b"..")).then_some(m)
    }

    fn inode(&self, b: &[u8]) -> Inode {
        let time = |at| Some(i64::from(self.n32(b, at) as u32 as i32));
        if self.version == 1 {
            let pointers = (0..DIRECT + 2).map(|i| self.n16(b, 14 + i * 2)).collect();
            return Inode { mode: self.n16(b, 0) as u16, size: self.n32(b, 4), times: [time(8), None], pointers };
        }
        let pointers = (0..DIRECT + 3).map(|i| self.n32(b, 24 + i * 4)).collect();
        Inode { mode: self.n16(b, 0) as u16, size: self.n32(b, 8), times: [time(16), time(12)], pointers }
    }

    /// The number of the inode and the name of an entry of a folder.
    fn slot_of<'a>(&self, b: &'a [u8]) -> (u64, &'a [u8]) {
        let (number, name) = if self.version == 3 { (self.n32(b, 0), &b[4..]) } else { (self.n16(b, 0), &b[2..]) };
        (number, &name[..name.iter().position(|c| *c == 0).unwrap_or(name.len())])
    }
}

pub struct Minix {
    dev: Arc<dyn Dev>,
    m: Shape,
    cache: Cache,
    /// The zones of folders that the walk in work read, so a damaged folder cannot make it read one again and again.
    seen: Mutex<HashSet<u64>>,
    missed: AtomicBool,
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    Shape::read(dev).is_some()
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    let m = Shape::read(&*dev).ok_or_else(|| damaged("the superblock or the top folder of Minix is wrong"))?;
    if m.strange {
        return Err(Fail::unsupported("This Minix volume uses a feature that Conqueror does not know."));
    }
    Ok(Box::new(Minix { dev, m, cache: Cache::new(), seen: Default::default(), missed: AtomicBool::new(false) }))
}

/// The state of a walk through the pointers of one file.
struct Zones {
    /// The next zone of the file, and the number of zones of the file.
    at: u64,
    need: u64,
    /// How many zones the file can still use: it cannot have more than the volume.
    budget: u64,
    out: Vec<Extent>,
}

impl Minix {
    fn inode(&self, number: u64) -> Option<Inode> {
        if number == 0 || number > self.m.inodes {
            return None;
        }
        let size = self.m.inode_size();
        let at = self.m.table + (number - 1) * size;
        let block = self.cache.get(&*self.dev, at / self.m.bs * self.m.bs, self.m.bs as usize).ok()?;
        let from = (at % self.m.bs) as usize;
        Some(self.m.inode(block.get(from..from + size as usize)?))
    }

    /// Adds what a pointer stands for. Level 0 is a zone of the file, a higher level a block of pointers. False: it is wrong.
    fn pointer(&self, zone: u64, level: u32, z: &mut Zones) -> bool {
        if z.at >= z.need {
            return true;
        }
        let width = if self.m.version == 1 { 2 } else { 4 };
        let each = self.m.bs / width;
        if zone == 0 {
            let n = each.pow(level).min(z.need - z.at);
            push(&mut z.out, z.at * self.m.zone, None, n * self.m.zone, false);
            z.at += n;
            return true;
        }
        if !(self.m.first..self.m.zones).contains(&zone) || z.budget == 0 {
            return false;
        }
        z.budget -= 1;
        if level == 0 {
            push(&mut z.out, z.at * self.m.zone, Some(zone * self.m.zone), self.m.zone, false);
            z.at += 1;
            return true;
        }
        // a zone of pointers uses only its first block
        let Ok(b) = self.cache.get(&*self.dev, zone * self.m.zone, self.m.bs as usize) else { return false };
        (0..each as usize).all(|i| self.pointer(if width == 2 { self.m.n16(&b, i * 2) } else { self.m.n32(&b, i * 4) }, level - 1, z))
    }

    /// The extents of an inode. False in the second value: a part is missing.
    fn extents(&self, i: &Inode) -> (Vec<Extent>, bool) {
        let mut z = Zones { at: 0, need: i.size.div_ceil(self.m.zone), budget: self.m.zones, out: Vec::new() };
        let good = i.pointers.iter().enumerate().all(|(n, p)| self.pointer(*p, n.saturating_sub(DIRECT - 1) as u32, &mut z));
        (z.out, good && z.at >= z.need)
    }
}

/// UTF-8, or Latin-1 when the bytes are not UTF-8.
fn text(b: &[u8]) -> String {
    std::str::from_utf8(b).map_or_else(|_| b.iter().map(|c| char::from(*c)).collect(), str::to_string)
}

impl Folders for Minix {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let mut out = Vec::new();
        let miss = || self.missed.store(true, Relaxed);
        let Some(i) = self.inode(folder.1).filter(|i| i.mode & 0xf000 == 0x4000) else {
            miss();
            return Ok(out);
        };
        let (extents, whole) = self.extents(&i);
        if !whole {
            miss();
        }
        for x in extents {
            let Some(from) = x.offset else { continue };
            for n in 0..x.length / self.m.zone {
                let (at, in_file) = (from + n * self.m.zone, x.file_offset + n * self.m.zone);
                let len = self.m.zone.min(i.size.saturating_sub(in_file)) as usize;
                let fresh = self.seen.lock().unwrap_or_else(|p| p.into_inner()).insert(at);
                let Some(b) = read_bytes(&*self.dev, at, len).ok().filter(|_| fresh) else {
                    miss();
                    continue;
                };
                for (number, name) in b.chunks_exact(self.m.slot).map(|s| self.m.slot_of(s)).filter(|s| s.0 != 0) {
                    out.push((text(name), (0, number)));
                }
            }
            if out.len() > 1 << 22 {
                return Err(Fail::new("too_large", "A folder has too many files to read."));
            }
        }
        Ok(out)
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let i = self.inode(id.1)?;
        let kind = i.mode & 0xf000;
        let mut e = Entry {
            id: id.1,
            modified: i.times[0],
            accessed: i.times[1],
            attributes: u32::from(i.mode),
            folder: kind == 0x4000,
            link: kind == 0xa000,
            other: matches!(kind, 0x1000 | 0x2000 | 0x6000 | 0xc000),
            ..Default::default()
        };
        if e.folder || e.link || e.other {
            return Some(e);
        }
        // an inode that is not in use, or a type that does not exist
        if kind != 0x8000 {
            return None;
        }
        e.size = i.size;
        e.valid = e.size;
        let (extents, whole) = self.extents(&i);
        e.extents = extents;
        e.broken = !whole;
        Some(e)
    }
}

impl FileSystem for Minix {
    fn kind(&self) -> Kind {
        Kind::Minix
    }
    fn layout(&self) -> Layout {
        Layout { cluster_size: self.m.zone, clusters: self.m.zones, first: 0 }
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of Minix."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.seen.lock().unwrap_or_else(|p| p.into_inner()).clear();
        tree::walk(self, (0, ROOT), what, false, self.m.inodes, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.seen.lock().unwrap_or_else(|p| p.into_inner()).clear();
        tree::walk(self, (0, ROOT), Walk::default(), true, self.m.inodes, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        // zeros in the place of a missing extent would look like the content
        if entry.broken {
            return Err(damaged("a part of the file is missing"));
        }
        read_extents(&*self.dev, entry, offset, buf)
    }
    fn clean(&self) -> bool {
        false
    }
    fn note(&self) -> Option<&'static str> {
        if self.missed.load(Relaxed) {
            Some(tree::MISSED)
        } else if !self.m.closed {
            Some("This volume has no mark that a computer closed it correctly. Some files can be old or missing.")
        } else {
            None
        }
    }
}
