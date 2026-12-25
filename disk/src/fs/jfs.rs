//! JFS (the JFS2 of IBM) as Linux and OS/2 write it, with blocks of 512 bytes to 4 KB. All numbers on the disk are little-endian.
//!
//! The reader does not read the log. After a crash, the folders can be older than the last changes, and the note tells it.
//! It does not read JFS of AIX (big-endian, another signature), volumes with compression, extended attributes and access lists.
use std::collections::HashSet;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::tree::{self, Folders, Id};
use super::*;

const SUPER: u64 = 0x8000;
const SUPER2: u64 = 0xf000;
/// The first extent of the table with the inodes of the system.
const TABLE: u64 = 0xb000;
/// The inode in that table that maps the inodes of the files.
const FILESET: u32 = 16;
const ROOT: u64 = 2;
const PAGE: u64 = 4096;
const INODE: usize = 512;
/// The place of the root of a tree (extents or names) in an inode.
const TREE: usize = 224;
/// The folder entries have a 4-byte index at their end, so 11 characters of the name are in the first slot and not 13.
const DIR_INDEX: u32 = 0x20_0000;
const LEAF: u8 = 2;
const INTERNAL: u8 = 4;
const NOT_RECORDED: u8 = 8;
/// A compressed or a shared extent.
const STRANGE: u8 = 0x14;
const MOST_DEPTH: u32 = 8;
const MOST_EXTENTS: usize = 1 << 20;

const UNCLEAN: &str = "This JFS volume is in use, or the last system did not close it correctly. The newest changes can be missing.";
const UNCLEAN_MISSED: &str = "This JFS volume is in use, or the last system did not close it correctly. Some files are not in the list, and the newest changes can be missing.";

struct Super {
    bs: u64,
    blocks: u64,
    flags: u32,
    state: u32,
    compress: bool,
    /// The first block of the second table with the inodes of the system.
    table2: u64,
    label: String,
}

/// Length and address of an extent, in blocks.
fn pxd(b: &[u8], at: usize) -> (u64, u64) {
    let a = u64::from(u32le(b, at));
    (a & 0xff_ffff, a >> 24 << 32 | u64::from(u32le(b, at + 4)))
}

fn superblock(dev: &dyn Dev, at: u64) -> Option<Super> {
    if dev.size() < SUPER2 + PAGE {
        return None;
    }
    let s = read_bytes(dev, at, 512).ok()?;
    let version = u32le(&s, 4);
    let bs = u64::from(u32le(&s, 16));
    let sector = u64::from(u32le(&s, 24));
    let log2 = |v: u64, at: usize| v.is_power_of_two() && u32::from(u16le(&s, at)) == v.trailing_zeros();
    let bytes = u64le(&s, 8).checked_mul(sector)?;
    if !s.starts_with(b"JFS1") || !(1..=2).contains(&version) || !(512..=PAGE).contains(&bs) || !(512..=bs).contains(&sector) || !log2(bs, 20) || !log2(sector, 28) || bytes < SUPER2 + PAGE || u32le(&s, 40) > 0xf {
        return None;
    }
    // the short name of version 1 is the only one that OS/2 knows
    let long = &s[152..168];
    let name = if version == 1 || long[0] == 0 { &s[101..112] } else { long };
    let name = &name[..name.iter().position(|c| *c == 0).unwrap_or(name.len())];
    Some(Super {
        bs,
        blocks: bytes / bs,
        flags: u32le(&s, 36),
        state: u32le(&s, 40),
        compress: u32le(&s, 44) != 0,
        table2: pxd(&s, 48).1,
        label: text(name).trim_end().to_string(),
    })
}

/// UTF-8, or Latin-1 when it is not UTF-8.
fn text(b: &[u8]) -> String {
    std::str::from_utf8(b).map_or_else(|_| b.iter().map(|c| char::from(*c)).collect(), String::from)
}

/// Linux without the option `iocharset` writes each byte of a UTF-8 name as one character.
fn name(units: &[u8]) -> String {
    let bytes: Option<Vec<u8>> = units.as_chunks::<2>().0.iter().map(|c| (c[1] == 0).then_some(c[0])).collect();
    match bytes {
        Some(b) => text(&b),
        None => utf16(units),
    }
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    if dev.size() < SUPER2 + PAGE || !read_bytes(dev, SUPER, 4).is_ok_and(|b| b == b"JFS1") || superblock(dev, SUPER).or_else(|| superblock(dev, SUPER2)).is_none() {
        return false;
    }
    // the map of free space of JFS starts here. The superblock of UFS2 or ReiserFS in its place tells that JFS is only a rest.
    let Ok(b) = read_bytes(dev, SUPER2 + PAGE, 1376) else { return false };
    !b[52..].starts_with(b"ReIsEr") && !matches!(u32le(&b, 1372), 0x1954_0119 | 0x1901_5419)
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    let s = superblock(&*dev, SUPER).or_else(|| superblock(&*dev, SUPER2)).ok_or_else(|| damaged("the superblock of JFS is wrong"))?;
    if s.compress {
        return Err(Fail::unsupported("This JFS volume uses compression. Conqueror cannot read it."));
    }
    if s.blocks * s.bs > dev.size() {
        return Err(damaged("the JFS volume is larger than its partition"));
    }
    let f = Jfs::new(dev, s).filter(|f| f.root()).ok_or_else(|| damaged("the first folder of JFS is wrong"))?;
    Ok(Box::new(f))
}

/// An extent in blocks.
#[derive(Clone, Copy)]
struct Run {
    at: u64,
    block: u64,
    count: u64,
    unwritten: bool,
}

pub struct Jfs {
    dev: Arc<dyn Dev>,
    s: Super,
    /// The file with the map of the inodes.
    map: Vec<Run>,
    cache: Cache,
    /// The pages of folders that the walk in work read, so a damaged folder cannot make it read one again and again.
    seen: Mutex<HashSet<u64>>,
    missed: AtomicBool,
}

impl Jfs {
    fn new(dev: Arc<dyn Dev>, s: Super) -> Option<Jfs> {
        let mut f = Jfs { dev, s, map: Vec::new(), cache: Cache::new(), seen: Default::default(), missed: AtomicBool::new(false) };
        f.map = f.fileset(TABLE).or_else(|| f.fileset(f.s.table2.checked_mul(f.s.bs)?))?;
        Some(f)
    }

    /// The extents of the map of the inodes, from one of the two tables of the system.
    fn fileset(&self, table: u64) -> Option<Vec<Run>> {
        let i = read_bytes(&*self.dev, table.checked_add(u64::from(FILESET) * INODE as u64)?, INODE).ok()?;
        let (runs, whole) = self.runs(&i);
        (u32le(&i, 8) == FILESET && u32le(&i, 4) == 1 && whole && !runs.is_empty()).then_some(runs)
    }

    fn root(&self) -> bool {
        self.inode(ROOT).is_some_and(|i| u32le(&i, 52) & 0xf000 == 0x4000)
    }

    /// The place of `count` blocks from `block`.
    fn place(&self, block: u64, count: u64) -> Option<u64> {
        (block > 0 && count > 0 && block.checked_add(count)? <= self.s.blocks).then(|| block * self.s.bs)
    }

    fn inode(&self, ino: u64) -> Option<Vec<u8>> {
        // one page of the map has 4096 inodes in 128 extents. The first page of the file is a control page.
        let at = ((ino >> 12) + 1) * PAGE;
        let block = at / self.s.bs;
        let r = self.map.get(self.map.partition_point(|r| r.at + r.count <= block))?;
        if r.at > block || r.unwritten || r.at + r.count < block + PAGE / self.s.bs {
            return None;
        }
        let page = self.cache.get(&*self.dev, (r.block + block - r.at) * self.s.bs, PAGE as usize).ok()?;
        if u64::from(u32le(&page, 8)) != ino >> 12 {
            return None;
        }
        let (count, first) = pxd(&page, 3072 + (ino >> 5 & 127) as usize * 8);
        if count * self.s.bs != 32 * INODE as u64 {
            return None;
        }
        let from = self.place(first, count)?;
        let data = self.cache.get(&*self.dev, from + (ino & 31) / 8 * PAGE, PAGE as usize).ok()?;
        let i = data.get((ino & 7) as usize * INODE..)?.get(..INODE)?;
        // an inode knows its own number. One without a name is free.
        (u32le(i, 4) == FILESET && u64::from(u32le(i, 8)) == ino && u32le(i, 40) != 0).then(|| i.to_vec())
    }

    /// The extents below one page of the tree of extents. False: a part is missing.
    fn extents(&self, page: &[u8], most: usize, depth: u32, seen: &mut HashSet<u64>, out: &mut Vec<Run>) -> bool {
        let count = usize::from(u16le(page, 18));
        let kind = page[16] & (LEAF | INTERNAL);
        if !(2..=most).contains(&count) || !matches!(kind, LEAF | INTERNAL) {
            return false;
        }
        for x in page.chunks_exact(16).take(count).skip(2) {
            let at = u64::from(x[3]) << 32 | u64::from(u32le(x, 4));
            let (len, block) = pxd(x, 8);
            let Some(place) = self.place(block, len) else { return false };
            if kind == LEAF {
                if x[0] & STRANGE != 0 || out.last().is_some_and(|l| l.at + l.count > at) || out.len() >= MOST_EXTENTS {
                    return false;
                }
                out.push(Run { at, block, count: len, unwritten: x[0] & NOT_RECORDED != 0 });
                continue;
            }
            if depth == 0 || len * self.s.bs != PAGE || !seen.insert(block) {
                return false;
            }
            let Ok(child) = self.cache.get(&*self.dev, place, PAGE as usize) else { return false };
            // each page knows its own place
            if pxd(&child, 24).1 != block || !self.extents(&child, 256, depth - 1, seen, out) {
                return false;
            }
        }
        true
    }

    /// The extents of a file. False in the second value: a part is missing.
    fn runs(&self, inode: &[u8]) -> (Vec<Run>, bool) {
        let mut out = Vec::new();
        let whole = self.extents(&inode[TREE..], 18, MOST_DEPTH, &mut HashSet::new(), &mut out);
        (out, whole)
    }

    /// One name of a leaf page. The name continues in other slots.
    fn leaf_name(&self, page: &[u8], slot: usize) -> Option<(String, Id)> {
        let e = &page[slot * 32..slot * 32 + 32];
        let (mut next, mut left) = (e[4] as i8, usize::from(e[5]));
        let first = left.min(if self.s.flags & DIR_INDEX != 0 { 11 } else { 13 });
        let mut units = e[6..6 + first * 2].to_vec();
        left -= first;
        while left > 0 {
            let s = page.get(usize::try_from(next).ok().filter(|n| *n > 0)? * 32..)?.get(..32)?;
            let take = left.min(15);
            units.extend_from_slice(&s[2..2 + take * 2]);
            left -= take;
            next = s[0] as i8;
        }
        (e[5] > 0).then(|| (name(&units), (0, u64::from(u32le(e, 0)))))
    }

    /// The names below one page of a folder. `table` is the place of the list of its entries. False: a part is missing.
    fn names(&self, page: &[u8], table: usize, most: usize, depth: u32, out: &mut Vec<(String, Id)>) -> bool {
        let slots = page.len() / 32;
        let count = usize::from(page[17]);
        let kind = page[16] & (LEAF | INTERNAL);
        if count > most || !matches!(kind, LEAF | INTERNAL) {
            return false;
        }
        let mut whole = true;
        for n in &page[table..table + count] {
            let slot = usize::from(*n);
            if slot == 0 || slot >= slots {
                whole = false;
                continue;
            }
            if kind == LEAF {
                match self.leaf_name(page, slot) {
                    Some(e) => out.push(e),
                    None => whole = false,
                }
                continue;
            }
            let (len, block) = pxd(page, slot * 32);
            whole &= depth > 0 && self.child(block, len, depth - 1, out);
        }
        whole
    }

    fn child(&self, block: u64, len: u64, depth: u32, out: &mut Vec<(String, Id)>) -> bool {
        let size = len * self.s.bs;
        let Some(place) = self.place(block, len).filter(|_| size.is_power_of_two() && size <= PAGE) else { return false };
        if !self.seen.lock().unwrap_or_else(|p| p.into_inner()).insert(block) {
            return false;
        }
        let Ok(page) = self.cache.get(&*self.dev, place, size as usize) else { return false };
        let (slots, table) = (size as usize / 32, usize::from(page[21]));
        // the list of the entries has one byte for each slot
        let room = slots.div_ceil(32);
        usize::from(page[20]) == slots && pxd(&page, 24).1 == block && table > 0 && table + room <= slots && self.names(&page, table * 32, slots, depth, out)
    }
}

impl Folders for Jfs {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let mut out = Vec::new();
        let whole = self.inode(folder.1).filter(|i| u32le(i, 52) & 0xf000 == 0x4000).is_some_and(|i| self.names(&i[TREE..], 24, 8, MOST_DEPTH, &mut out));
        if !whole {
            self.missed.store(true, Relaxed);
        }
        Ok(out)
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let i = self.inode(id.1)?;
        let mode = u32le(&i, 52) & 0xffff;
        let kind = mode & 0xf000;
        let time = |at: usize| Some(i64::from(u32le(&i, at) as i32));
        let mut e = Entry {
            id: id.1,
            mark: id.0,
            accessed: time(56),
            modified: time(72),
            created: time(80),
            attributes: mode,
            folder: kind == 0x4000,
            link: kind == 0xa000,
            other: !matches!(kind, 0x4000 | 0x8000 | 0xa000),
            ..Default::default()
        };
        if kind != 0x8000 {
            return Some(e);
        }
        // the largest file of JFS has 2^52 bytes
        e.size = u64le(&i, 24).min(1 << 62);
        e.valid = e.size;
        let (runs, whole) = self.runs(&i);
        e.broken = !whole || e.size > 1 << 52;
        for r in runs {
            push(&mut e.extents, r.at * self.s.bs, Some(r.block * self.s.bs), r.count * self.s.bs, r.unwritten);
        }
        Some(e)
    }
}

impl FileSystem for Jfs {
    fn kind(&self) -> Kind {
        Kind::Jfs
    }
    fn layout(&self) -> Layout {
        Layout { cluster_size: self.s.bs, clusters: self.s.blocks, first: 0 }
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of JFS."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.seen.lock().unwrap_or_else(|p| p.into_inner()).clear();
        tree::walk(self, (0, ROOT), what, false, self.total(), tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.seen.lock().unwrap_or_else(|p| p.into_inner()).clear();
        tree::walk(self, (0, ROOT), Walk::default(), true, self.total(), tick, visit)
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
        match (self.s.state != 0, self.missed.load(Relaxed)) {
            (true, true) => Some(UNCLEAN_MISSED),
            (true, false) => Some(UNCLEAN),
            (false, missed) => missed.then_some(tree::MISSED),
        }
    }
    fn label(&self) -> String {
        self.s.label.clone()
    }
}

impl Jfs {
    /// About the number of the inodes, for the progress.
    fn total(&self) -> u64 {
        self.map.last().map_or(0, |r| (r.at + r.count) * self.s.bs / PAGE).saturating_sub(1).min(self.s.blocks * self.s.bs / PAGE) * PAGE
    }
}
