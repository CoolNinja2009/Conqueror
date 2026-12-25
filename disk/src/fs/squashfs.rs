//! SquashFS, a compressed read-only file system: versions 1, 2 and 3 in both byte orders, and version 4.
//!
//! It reads the content with gzip, lzma, lzo, xz (also with filters for programs), lz4 and zstd. Versions 1 to 3 have gzip only.
//! It does not read extended attributes, the owners and the table for NFS.
use std::collections::HashMap;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::erofs::unpack::{self, Blocks, End};
use super::tree::{self, Folders, Id};
use super::*;

/// The size of a block of metadata before the compression.
const META: usize = 8192;
/// A size of a block with this bit: the block is not compressed.
const PLAIN: u32 = 1 << 24;
const NO_FRAGMENT: u32 = u32::MAX;
const MOST_BLOCKS: u64 = 1 << 23;
/// The blocks of a file come in groups, and only the places of the groups stay in memory.
const GROUP: u64 = 1024;
/// The most bytes for the names of one folder.
const MOST_NAMES: usize = 48 << 20;

const FOLDER: u8 = 1;
const FILE: u8 = 2;
const LINK: u8 = 3;

/// A block of metadata and the place of the next one.
type Meta = Arc<(Vec<u8>, u64)>;

pub struct Squashfs {
    dev: Arc<dyn Dev>,
    layout: Layout,
    major: u16,
    /// The numbers and bit fields are big-endian (versions 1 to 3 only).
    big: bool,
    method: u16,
    bs: u64,
    /// The bytes before the data of a block of metadata: its size, and one more byte with the option for checks.
    head: u64,
    inodes: u64,
    folders: u64,
    fragments: u32,
    fragment_table: u64,
    root: u64,
    count: u64,
    made: i64,
    end: u64,
    meta: Mutex<HashMap<u64, Meta>>,
    maps: Mutex<Vec<(u64, Arc<Map>)>>,
    /// The last groups, by the file and the number.
    groups: Mutex<Vec<((u64, u64), Group)>>,
    unpacked: Blocks<(u64, u32)>,
    missed: AtomicBool,
}

/// A place in a table of metadata: the block and the byte in it.
#[derive(Clone, Copy)]
struct Place {
    block: u64,
    at: usize,
}

struct Inode {
    kind: u8,
    mode: u16,
    modified: i64,
    size: u64,
    /// The first byte of the content, or the place of the names of a folder.
    start: u64,
    offset: u32,
    fragment: u32,
    /// The list of the blocks of a file.
    list: Place,
}

/// The blocks of a file.
struct Map {
    count: u64,
    /// For each group: the place in the list, and the first byte of its content.
    groups: Vec<(Place, u64)>,
}

/// The place, the size and the flag `PLAIN` of each block in a group.
type Group = Arc<Vec<(u64, u32)>>;

/// A bit field. A big-endian volume counts the bits from the highest one. A read past the end gives 0.
fn bits(b: &[u8], big: bool, at: usize, count: usize) -> u64 {
    let (first, inside) = (at / 8, at % 8);
    let Some(part) = b.get(first..first + (inside + count).div_ceil(8)) else { return 0 };
    let v = if big { part.iter().fold(0u128, |v, b| v << 8 | u128::from(*b)) >> (part.len() * 8 - inside - count) } else { part.iter().rev().fold(0u128, |v, b| v << 8 | u128::from(*b)) >> inside };
    (v & ((1 << count) - 1)) as u64
}

/// The version and the byte order from the start of a volume.
fn version(head: &[u8]) -> Option<(u16, u16, bool)> {
    let big = match head.get(..4)? {
        b"hsqs" => false,
        b"sqsh" => true,
        _ => return None,
    };
    let n = |at| if big { u16be(head, at) } else { u16le(head, at) };
    // the logarithm of the block size: the same place up to version 3, another one in version 4
    let log = if n(28) >= 4 { n(22) } else { n(34) };
    (n(28) > 0 && (n(28) > 4 || (9..=20).contains(&log))).then(|| (n(28), n(30), big))
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    dev.size() >= 119 && read_bytes(dev, 0, 119).is_ok_and(|h| version(&h).is_some())
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    Ok(Box::new(Squashfs::open(dev)?))
}

impl Squashfs {
    pub fn open(dev: Arc<dyn Dev>) -> Result<Squashfs, Fail> {
        let bad = || damaged("the superblock of SquashFS is wrong");
        let s = read_bytes(&*dev, 0, 119)?;
        let (major, minor, big) = version(&s).ok_or_else(bad)?;
        if major > 4 || minor > 1 || major == 4 && (minor != 0 || big) {
            return Err(Fail::unsupported(format!("Conqueror can read SquashFS version 1 to 4 only. This volume has version {major}.{minor}{}.", if big { " (big-endian)" } else { "" })));
        }
        let n = |at: usize, bytes: usize| bits(&s, big, at * 8, bytes * 8);
        let new = major == 4;
        let (log, size) = match major {
            1 => (n(34, 2), n(32, 2)),
            2 | 3 => (n(34, 2), n(51, 4)),
            _ => (n(22, 2), n(12, 4)),
        };
        let (end, inodes, folders, fragment_table) = match major {
            1 | 2 => (n(8, 4), n(20, 4), n(24, 4), n(59, 4)),
            3 => (n(63, 8), n(87, 8), n(95, 8), n(103, 8)),
            _ => (n(40, 8), n(64, 8), n(72, 8), n(80, 8)),
        };
        // version 1 has a block size of 16 bits, so 64 KiB is not possible
        if !(9..=20).contains(&log) || size != 1 << log || inodes >= folders || folders > end {
            return Err(bad());
        }
        if end > dev.size() {
            return Err(damaged("the volume is longer than its partition"));
        }
        let method = if new { n(20, 2) as u16 } else { 1 };
        if !(1..=6).contains(&method) {
            return Err(Fail::unsupported("This SquashFS volume uses a compression that Conqueror does not know."));
        }
        let f = Squashfs {
            layout: Layout { cluster_size: 4096, clusters: end.div_ceil(4096).min(dev.size() / 4096), first: 0 },
            major,
            big,
            method,
            bs: size,
            head: if !new && s[36] & 4 != 0 { 3 } else { 2 },
            inodes,
            folders,
            fragments: match major {
                1 => 0,
                2 | 3 => n(55, 4) as u32,
                _ => n(16, 4) as u32,
            },
            fragment_table,
            root: if new { n(32, 8) } else { n(43, 8) },
            count: n(4, 4),
            made: if new { n(8, 4) as i64 } else { i64::from(n(39, 4) as u32 as i32) },
            end,
            dev,
            meta: Default::default(),
            maps: Default::default(),
            groups: Default::default(),
            unpacked: Blocks::new(),
            missed: AtomicBool::new(false),
        };
        match f.inode(f.root) {
            Ok(i) if i.kind == FOLDER => Ok(f),
            _ => {
                // some makers of devices put LZMA into the old versions, and the volume does not tell it
                let start = read_bytes(&*f.dev, inodes, 4).unwrap_or_default();
                let size = bits(&start, big, 0, 16);
                if !new && size & 0x8000 == 0 && start.get(f.head as usize).is_some_and(|b| b & 15 != 8) {
                    return Err(Fail::unsupported("This SquashFS volume uses a compression that Conqueror does not know."));
                }
                Err(damaged("the top folder can't be read"))
            }
        }
    }

    fn unpack(&self, data: &[u8], most: usize) -> Option<Vec<u8>> {
        match self.method {
            1 => unpack::zlib(data, most),
            2 => unpack::lzma(data, most),
            3 => lzo::decompress(data, most),
            4 => unpack::xz(data, most),
            5 => unpack::lz4(data, most, End::Whole),
            _ => unpack::zstd(data, most, End::Whole),
        }
    }

    /// Bytes of the volume. Nothing after its end belongs to it.
    fn bytes(&self, at: u64, length: usize) -> Result<Vec<u8>, Fail> {
        if at.checked_add(length as u64).is_none_or(|end| end > self.end) {
            return Err(damaged("a place is outside the volume"));
        }
        Ok(read_bytes(&*self.dev, at, length)?)
    }

    fn meta_block(&self, at: u64) -> Result<Meta, Fail> {
        if let Some(b) = self.meta.lock().unwrap_or_else(|p| p.into_inner()).get(&at) {
            return Ok(b.clone());
        }
        let bad = || damaged("a block of metadata is wrong");
        let word = bits(&self.bytes(at, 2)?, self.big, 0, 16) as usize;
        let size = word & 0x7fff;
        if size == 0 || size > META {
            return Err(bad());
        }
        let data = self.bytes(at + self.head, size)?;
        let out = if word & 0x8000 != 0 { data } else { self.unpack(&data, META).filter(|o| !o.is_empty()).ok_or_else(bad)? };
        let block = Arc::new((out, at + self.head + size as u64));
        let mut held = self.meta.lock().unwrap_or_else(|p| p.into_inner());
        if held.len() >= 2048 {
            held.clear();
        }
        held.insert(at, block.clone());
        Ok(block)
    }

    /// Reads from a table of metadata and moves the place after it.
    fn meta(&self, place: &mut Place, length: usize) -> Result<Vec<u8>, Fail> {
        let mut out = Vec::with_capacity(length);
        while out.len() < length {
            let b = self.meta_block(place.block)?;
            if place.at > b.0.len() {
                return Err(damaged("a place in the metadata is wrong"));
            }
            let part = &b.0[place.at..b.0.len().min(place.at + length - out.len())];
            out.extend_from_slice(part);
            place.at += part.len();
            if place.at == b.0.len() {
                *place = Place { block: b.1, at: 0 };
            }
        }
        Ok(out)
    }

    /// The inode at a reference: the block from the start of the table, and 16 bits for the byte in it.
    fn inode(&self, id: u64) -> Result<Inode, Fail> {
        let bad = || damaged("an inode is wrong");
        let start = Place { block: self.inodes.checked_add(id >> 16).filter(|b| *b < self.folders).ok_or_else(bad)?, at: (id & 0xffff) as usize };
        let mut place = start;
        let base = self.meta(&mut place, match self.major {
            1 => 3,
            2 => 4,
            3 => 12,
            _ => 16,
        })?;
        let first = |at, n| bits(&base, self.big, at, n);
        let (mut kind, mode) = if self.major == 4 { (first(0, 16), first(16, 16)) } else { (first(0, 4), first(4, 12)) };
        if self.major == 1 && kind > 0 {
            // each user number above 15 moves the type by 5
            kind = (kind - 1) % 5 + 1;
        } else if self.major == 1 {
            // a pipe or a socket: its type comes after the owner
            kind = 6;
            let more = self.meta(&mut place, 1)?;
            if bits(&more, self.big, 0, 4) == 7 {
                kind = 7;
            }
        }
        // the length of the inode without its list
        let length = match (self.major, kind) {
            (1, 1) => 14,
            (1, 2) => 15,
            (2, 1) => 15,
            (2, 2) => 24,
            (2, 8) => 18,
            (3, 1) => 28,
            (3, 2) => 32,
            (3, 8) => 31,
            (3, 9) => 40,
            (4, 1 | 2) => 32,
            (4, 8) => 40,
            (4, 9) => 56,
            (_, 3..=7) | (4, 10..=14) => 0,
            _ => return Err(bad()),
        };
        let mut place = start;
        let i = self.meta(&mut place, length)?;
        // numbers by their first bit
        let n = |at, count| bits(&i, self.big, at, count);
        let old = |at| i64::from(n(at, 32) as u32 as i32);
        let modified = match (self.major, kind) {
            (1, 1) => old(56),
            (1, 2) => old(24),
            (2, 1) => old(64),
            (2, 2) => old(32),
            (2, 8) => old(72),
            (1 | 2, _) => self.made,
            (3, _) => i64::from(first(32, 32) as u32 as i32),
            _ => first(64, 32) as i64,
        };
        let (size, start, offset, fragment) = match (self.major, kind) {
            (1, 1) => (n(24, 19), n(88, 24), n(43, 13), 0),
            (1, 2) => (n(88, 32), n(56, 32), 0, u64::from(NO_FRAGMENT)),
            (2, 1) => (n(32, 19), n(96, 24), n(51, 13), 0),
            (2, 2) => (n(160, 32), n(64, 32), n(128, 32), n(96, 32)),
            (2, 8) => (n(32, 27), n(104, 24), n(59, 13), 0),
            (3, 1) => (n(128, 19), n(160, 32), n(147, 13), 0),
            (3, 2) => (n(224, 32), n(96, 64), n(192, 32), n(160, 32)),
            (3, 8) => (n(128, 27), n(168, 32), n(155, 13), 0),
            (3, 9) => (n(256, 64), n(128, 64), n(224, 32), n(192, 32)),
            (4, 1) => (n(192, 16), n(128, 32), n(208, 16), 0),
            (4, 2) => (n(224, 32), n(128, 32), n(192, 32), n(160, 32)),
            (4, 8) => (n(160, 32), n(192, 32), n(272, 16), 0),
            (4, 9) => (n(192, 64), n(128, 64), n(384, 32), n(352, 32)),
            _ => (0, 0, 0, 0),
        };
        if size > i64::MAX as u64 {
            return Err(bad());
        }
        let kind = if kind > 7 { kind - 7 } else { kind } as u8;
        Ok(Inode { kind, mode: mode as u16 & 0xfff, modified, size, start, offset: offset as u32, fragment: fragment as u32, list: place })
    }

    /// The names of a folder. An error leaves the names before it in `out`.
    fn names(&self, i: &Inode, out: &mut Vec<(String, Id)>) -> Result<(), Fail> {
        // versions 3 and 4 count "." and ".." as 3 bytes
        let size = if self.major >= 3 { i.size.saturating_sub(3) } else { i.size };
        let (header, entry) = match self.major {
            4 => (12, 8),
            3 => (9, 5),
            _ => (4, 3),
        };
        let mut place = Place { block: self.folders.checked_add(i.start).ok_or_else(|| damaged("a folder is wrong"))?, at: i.offset as usize };
        let (mut at, mut bytes) = (0, 0);
        while at < size {
            let h = self.meta(&mut place, header)?;
            let (count, start) = match self.major {
                4 => (bits(&h, false, 0, 32), bits(&h, false, 32, 32)),
                3 => (bits(&h, self.big, 0, 8), bits(&h, self.big, 8, 32)),
                _ => (bits(&h, self.big, 0, 8), bits(&h, self.big, 8, 24)),
            };
            at += header as u64;
            if count > 255 {
                return Err(damaged("a folder is wrong"));
            }
            for _ in 0..=count {
                let e = self.meta(&mut place, entry)?;
                let (offset, length) = if self.major == 4 { (bits(&e, false, 0, 16), bits(&e, false, 48, 16)) } else { (bits(&e, self.big, 0, 13), bits(&e, self.big, 16, 8)) };
                at += entry as u64 + length + 1;
                if length > 255 || at > size {
                    return Err(damaged("a folder is wrong"));
                }
                let name = self.meta(&mut place, length as usize + 1)?;
                bytes += name.len() + 48;
                out.push((String::from_utf8_lossy(&name).into_owned(), (0, start << 16 | offset)));
            }
            // the names before stay in the list, with the note that some are missing
            if bytes > MOST_NAMES {
                return Err(Fail::new("too_large", "A folder has too many files to read."));
            }
        }
        Ok(())
    }

    /// Reads the next blocks of a file, and moves both places after them.
    fn sizes(&self, place: &mut Place, at: &mut u64, count: u64) -> Result<Vec<(u64, u32)>, Fail> {
        let unit = if self.major == 1 { 2 } else { 4 };
        let words = self.meta(place, count.min(GROUP) as usize * unit)?;
        let mut out = Vec::with_capacity(words.len() / unit);
        for w in words.chunks_exact(unit) {
            let word = bits(w, self.big, 0, unit * 8) as u32;
            let (size, plain) = if self.major == 1 {
                // 15 bits: 0 is 32 KiB
                (if word & 0x7fff == 0 { 0x8000 } else { word & 0x7fff }, word & 0x8000 != 0)
            } else {
                (word & !PLAIN, word & PLAIN != 0)
            };
            let end = at.checked_add(u64::from(size)).filter(|end| *end <= self.end);
            // version 3 brought blocks of zeros, which have no size
            if u64::from(size) > self.bs || size == 0 && self.major < 3 || end.is_none() {
                return Err(damaged("the map of a file is wrong"));
            }
            out.push((*at, size | if plain { PLAIN } else { 0 }));
            *at = end.unwrap_or(*at);
        }
        Ok(out)
    }

    fn map(&self, id: u64, i: &Inode) -> Result<Arc<Map>, Fail> {
        if let Some(m) = self.maps.lock().unwrap_or_else(|p| p.into_inner()).iter().find(|m| m.0 == id) {
            return Ok(m.1.clone());
        }
        let count = if i.fragment == NO_FRAGMENT { i.size.div_ceil(self.bs) } else { i.size / self.bs };
        if count > MOST_BLOCKS {
            return Err(Fail::new("too_large", "The file is too large to read."));
        }
        let (mut place, mut at) = (i.list, i.start);
        let mut groups = Vec::new();
        for n in 0..count.div_ceil(GROUP) {
            groups.push((place, at));
            self.sizes(&mut place, &mut at, count - n * GROUP)?;
        }
        let made = Arc::new(Map { count, groups });
        let mut maps = self.maps.lock().unwrap_or_else(|p| p.into_inner());
        maps.insert(0, (id, made.clone()));
        maps.truncate(4);
        Ok(made)
    }

    fn group(&self, id: u64, map: &Map, n: u64) -> Result<Group, Fail> {
        if let Some(g) = self.groups.lock().unwrap_or_else(|p| p.into_inner()).iter().find(|g| g.0 == (id, n)) {
            return Ok(g.1.clone());
        }
        let (mut place, mut at) = *map.groups.get(n as usize).ok_or_else(|| damaged("the map of a file is wrong"))?;
        let made = Arc::new(self.sizes(&mut place, &mut at, map.count - n * GROUP)?);
        let mut groups = self.groups.lock().unwrap_or_else(|p| p.into_inner());
        groups.insert(0, ((id, n), made.clone()));
        groups.truncate(16);
        Ok(made)
    }

    fn block(&self, at: u64, word: u32) -> Result<Arc<Vec<u8>>, Fail> {
        self.unpacked.get((at, word), || {
            let size = (word & !PLAIN) as usize;
            if size == 0 || size as u64 > self.bs {
                return Err(damaged("the size of a block is wrong"));
            }
            let data = self.bytes(at, size)?;
            if word & PLAIN != 0 {
                return Ok(data);
            }
            self.unpack(&data, self.bs as usize).ok_or_else(|| damaged("compressed content is wrong"))
        })
    }

    /// The block with the ends of files, by its number.
    fn fragment(&self, n: u32) -> Result<Arc<Vec<u8>>, Fail> {
        if n >= self.fragments {
            return Err(damaged("the number of a fragment is wrong"));
        }
        let (entry, pointer) = if self.major == 2 { (8, 4) } else { (16, 8) };
        let at = n as usize * entry;
        let p = self.bytes(self.fragment_table.saturating_add((at / META * pointer) as u64), pointer)?;
        let mut place = Place { block: bits(&p, self.big, 0, pointer * 8), at: at % META };
        let e = self.meta(&mut place, entry)?;
        self.block(bits(&e, self.big, 0, pointer * 8), bits(&e, self.big, pointer * 8, 32) as u32)
    }
}

impl Folders for Squashfs {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let mut out = Vec::new();
        let done = self.inode(folder.1).and_then(|i| if i.kind == FOLDER { self.names(&i, &mut out) } else { Err(damaged("a folder is wrong")) });
        if done.is_err() {
            self.missed.store(true, Relaxed);
        }
        Ok(out)
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let i = self.inode(id.1).ok()?;
        let kind: u32 = match i.kind {
            FOLDER => 0x4000,
            FILE => 0x8000,
            LINK => 0xa000,
            4 => 0x6000,
            5 => 0x2000,
            6 => 0x1000,
            _ => 0xc000,
        };
        let mut e = Entry {
            id: id.1,
            mark: id.0,
            modified: Some(i.modified),
            attributes: kind | u32::from(i.mode),
            folder: i.kind == FOLDER,
            link: i.kind == LINK,
            other: i.kind > LINK,
            ..Default::default()
        };
        if i.kind == FILE {
            e.size = i.size;
            e.valid = i.size;
            // no extents, as for content in a record: only `read_file` gives this content
            e.compressed = true;
            e.resident = true;
        }
        Some(e)
    }
}

impl FileSystem for Squashfs {
    fn kind(&self) -> Kind {
        Kind::Squashfs
    }
    fn layout(&self) -> Layout {
        self.layout
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("SquashFS has no map of free space."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        tree::walk(self, (0, self.root), what, false, self.count, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        tree::walk(self, (0, self.root), Walk::default(), true, self.count, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        if entry.broken {
            return Err(damaged("a part of the file is missing"));
        }
        if offset >= entry.size || buf.is_empty() {
            return Ok(0);
        }
        let i = self.inode(entry.id)?;
        if i.kind != FILE || i.size != entry.size {
            return Err(Fail::new("gone", "The file is not there now."));
        }
        let n = (i.size - offset).min(buf.len() as u64) as usize;
        let map = self.map(entry.id, &i)?;
        let mut done = 0;
        while done < n {
            let at = offset + done as u64;
            let (number, inside) = (at / self.bs, (at % self.bs) as usize);
            // the bytes of the file in this block
            let size = (i.size - number * self.bs).min(self.bs) as usize;
            let take = (size - inside).min(n - done);
            let target = &mut buf[done..done + take];
            let block = if number < map.count { self.group(entry.id, &map, number / GROUP)?.get((number % GROUP) as usize).copied() } else { None };
            match block {
                Some((_, word)) if word & !PLAIN == 0 => target.fill(0),
                Some((place, word)) => {
                    let b = self.block(place, word)?;
                    if b.len() != size {
                        return Err(damaged("compressed content is wrong"));
                    }
                    target.copy_from_slice(&b[inside..inside + take]);
                }
                None => {
                    let b = self.fragment(i.fragment)?;
                    let part = (i.offset as usize).checked_add(size).and_then(|end| b.get(i.offset as usize..end));
                    target.copy_from_slice(&part.ok_or_else(|| damaged("the end of a file is wrong"))?[inside..inside + take]);
                }
            }
            done += take;
        }
        Ok(n)
    }
    fn clean(&self) -> bool {
        false
    }
    fn note(&self) -> Option<&'static str> {
        self.missed.load(Relaxed).then_some(tree::MISSED)
    }
}
