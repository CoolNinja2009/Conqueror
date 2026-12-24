//! btrfs on one device, with the profiles single and DUP. Subvolumes and snapshots are folders.
//!
//! The reader does not read the log tree, so a file that a program synchronized just before a crash can be older.
//! It does not compare checksums.
use std::collections::BTreeMap;
use std::io::Read;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::tree::{self, Folders, Id};
use super::*;

const SUPER: u64 = 0x10000;
const MAGIC: &[u8] = b"_BHRfS_M";
const HEAD: usize = 101;
const INODE_ITEM: u8 = 1;
const DIR_INDEX: u8 = 96;
const EXTENT_DATA: u8 = 108;
const ROOT_ITEM: u8 = 132;
const ROOT_REF: u8 = 156;
const CHUNK_ITEM: u8 = 228;
const TOP: u64 = 5;
/// MIXED_BACKREF, DEFAULT_SUBVOL, MIXED_GROUPS, LZO, ZSTD, BIG_METADATA, EXTENDED_IREF, SKINNY_METADATA, NO_HOLES,
/// METADATA_UUID, RAID1C34 and SIMPLE_QUOTA.
const KNOWN: u64 = 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x20 | 0x40 | 0x100 | 0x200 | 0x400 | 0x800 | 0x10000;
/// The profile bits of a chunk that need more than one device.
const PROFILES: u64 = 0x8 | 0x10 | 0x40 | 0x80 | 0x100 | 0x200 | 0x400;
/// The longest content of a compressed extent.
const UNIT: u64 = 128 << 10;
const MOST_CHUNKS: usize = 1 << 20;
const MOST_EXTENTS: usize = 1 << 20;

type Key = (u64, u8, u64);

#[derive(Clone)]
enum Data {
    /// The content is in the tree.
    Inline(Arc<Vec<u8>>),
    /// A hole, or space that is not written.
    Zeros,
    Plain(u64),
    Packed { at: u64, length: u64, ram: u64, skip: u64, method: u8 },
}

struct Piece {
    at: u64,
    length: u64,
    data: Data,
}

struct File {
    pieces: Vec<Piece>,
    broken: bool,
    encrypted: bool,
}

pub struct Btrfs {
    dev: Arc<dyn Dev>,
    layout: Layout,
    sector: u64,
    node: usize,
    root: u64,
    /// Logical start to (length, place in the partition).
    chunks: BTreeMap<u64, (u64, u64)>,
    label: String,
    log: bool,
    cache: Cache,
    /// The extents of the file that was read last.
    last: Mutex<Option<(Id, Arc<File>)>>,
    /// The content of the compressed extent that was read last.
    unpacked: Mutex<Option<(u64, Arc<Vec<u8>>)>>,
    missed: AtomicBool,
}

/// True when the partition has the signature of btrfs.
pub(crate) fn looks_like(dev: &dyn Dev) -> Result<bool, Fail> {
    Ok(dev.size() >= SUPER + 4096 && read_bytes(dev, SUPER + 0x40, 8)? == MAGIC)
}

fn key(b: &[u8], at: usize) -> Key {
    (u64le(b, at), u8at(b, at + 8), u64le(b, at + 9))
}

/// The state of one search: the last key, the nodes that are left and if a part of the tree was damaged.
struct Search {
    start: Key,
    last: Option<Key>,
    budget: u64,
    broken: bool,
}

impl Btrfs {
    pub fn open(dev: Arc<dyn Dev>) -> Result<Btrfs, Fail> {
        let s = read_bytes(&*dev, SUPER, 4096)?;
        let bad = || damaged("the superblock of btrfs is wrong");
        if s[0x40..0x48] != *MAGIC || u64le(&s, 48) != SUPER {
            return Err(bad());
        }
        if u64le(&s, 188) & !KNOWN != 0 {
            return Err(Fail::unsupported("This btrfs volume uses RAID 5, RAID 6 or a feature that Conqueror does not know."));
        }
        if u64le(&s, 136) != 1 {
            return Err(Fail::unsupported("This btrfs volume is on more than one device. Conqueror cannot read it."));
        }
        let sector = u64::from(u32le(&s, 144));
        let node = u64::from(u32le(&s, 148));
        let total = u64le(&s, 112);
        let array = u32le(&s, 160) as usize;
        if !sector.is_power_of_two() || !(512..=65536).contains(&sector) || !node.is_power_of_two() || !(sector..=65536).contains(&node) || total < SUPER + 4096 || total > dev.size() || array > 2048 {
            return Err(bad());
        }
        let device = u64le(&s, 201);
        let name = &s[299..299 + 256];
        let label = String::from_utf8_lossy(&name[..name.iter().position(|c| *c == 0).unwrap_or(256)]).into_owned();
        let mut fs = Btrfs {
            layout: Layout { cluster_size: sector, clusters: total / sector, first: 0 },
            sector,
            node: node as usize,
            root: u64le(&s, 80),
            chunks: BTreeMap::new(),
            label,
            log: u64le(&s, 96) != 0,
            dev,
            cache: Cache::new(),
            last: Default::default(),
            unpacked: Default::default(),
            missed: AtomicBool::new(false),
        };
        // the chunks of the system are in the superblock: they are necessary to read the tree of all chunks
        let list = &s[811..811 + array];
        let mut at = 0;
        while at + 17 + 48 <= list.len() {
            let k = key(list, at);
            let stripes = usize::from(u16le(list, at + 17 + 44));
            let size = 48 + stripes * 32;
            let item = list.get(at + 17..at + 17 + size).filter(|_| k.1 == CHUNK_ITEM && stripes > 0).ok_or_else(bad)?;
            fs.chunk(k.2, item, device, total)?;
            at += 17 + size;
        }
        let mut items = Vec::new();
        let broken = fs.search(u64le(&s, 88), (256, CHUNK_ITEM, 0), &mut |k, v| {
            if k.0 != 256 || k.1 != CHUNK_ITEM || items.len() >= MOST_CHUNKS {
                return false;
            }
            items.push((k.2, v.to_vec()));
            true
        });
        if broken || items.is_empty() {
            return Err(damaged("the tree of chunks can't be read"));
        }
        for (logical, item) in items {
            fs.chunk(logical, &item, device, total)?;
        }
        Ok(fs)
    }

    fn chunk(&mut self, logical: u64, item: &[u8], device: u64, total: u64) -> Result<(), Fail> {
        let length = u64le(item, 0);
        let kind = u64le(item, 24);
        if kind & PROFILES != 0 {
            return Err(Fail::unsupported("This btrfs volume uses RAID. Conqueror cannot read it."));
        }
        // DUP has two copies on the same device: the first one is used
        let stripes = usize::from(u16le(item, 44)).min(item.len().saturating_sub(48) / 32);
        let place = (0..stripes).map(|n| 48 + n * 32).find(|at| u64le(item, *at) == device).map(|at| u64le(item, at + 8));
        let good = place.filter(|p| length > 0 && logical.checked_add(length).is_some() && p.checked_add(length).is_some_and(|e| e <= total));
        let place = good.ok_or_else(|| damaged("a chunk is not on the volume"))?;
        self.chunks.insert(logical, (length, place));
        Ok(())
    }

    /// The place in the partition of `length` bytes at a logical address.
    fn map(&self, logical: u64, length: u64) -> Option<u64> {
        let (start, (size, place)) = self.chunks.range(..=logical).next_back()?;
        let inside = logical - start;
        (inside.checked_add(length)? <= *size).then(|| place + inside)
    }

    /// Gives the items of a tree from `start` in the order of their keys, until `f` says stop.
    /// True: a part of the tree could not be read, so items can be missing.
    fn search(&self, root: u64, start: Key, f: &mut dyn FnMut(Key, &[u8]) -> bool) -> bool {
        let mut s = Search { start, last: None, budget: self.layout.end() / self.node as u64 + 16, broken: false };
        self.visit(root, None, &mut s, f);
        s.broken
    }

    /// False: the search ends here.
    fn visit(&self, logical: u64, level: Option<u8>, s: &mut Search, f: &mut dyn FnMut(Key, &[u8]) -> bool) -> bool {
        let block = self.map(logical, self.node as u64).and_then(|at| self.cache.get(&*self.dev, at, self.node).ok());
        let Some(b) = block.filter(|b| u64le(b, 48) == logical && s.budget > 0) else {
            s.broken = true;
            return s.budget > 0;
        };
        s.budget -= 1;
        let count = u32le(&b, 96) as usize;
        let own = u8at(&b, 100);
        let size = if own == 0 { 25 } else { 33 };
        // the level goes down by one for each step, so the tree has no loop
        if own > 8 || level.is_some_and(|l| l != own) || count > (self.node - HEAD) / size || (count == 0 && level.is_some()) {
            s.broken = true;
            return true;
        }
        if own > 0 {
            // the last child whose first key is not after the start
            let first = (1..count).take_while(|i| key(&b, HEAD + i * size) <= s.start).last().unwrap_or(0);
            return (first..count).all(|i| self.visit(u64le(&b, HEAD + i * size + 17), Some(own - 1), s, f));
        }
        for i in 0..count {
            let at = HEAD + i * size;
            let k = key(&b, at);
            if k < s.start {
                continue;
            }
            // keys that do not rise are damage: the same leaf could come again and again
            if s.last.is_some_and(|l| k <= l) {
                s.broken = true;
                return false;
            }
            s.last = Some(k);
            let (offset, len) = (u32le(&b, at + 17) as usize, u32le(&b, at + 21) as usize);
            let Some(data) = HEAD.checked_add(offset).and_then(|a| b.get(a..a.checked_add(len)?)) else {
                s.broken = true;
                continue;
            };
            if !f(k, data) {
                return false;
            }
        }
        true
    }

    /// The first item with this object and type.
    fn item_of(&self, root: u64, object: u64, kind: u8) -> Option<Vec<u8>> {
        let mut out = None;
        self.search(root, (object, kind, 0), &mut |k, v| {
            if k.0 == object && k.1 == kind {
                out = Some(v.to_vec());
            }
            false
        });
        out
    }

    /// The root node and the root folder of a subvolume.
    fn subvolume(&self, id: u64) -> Option<(u64, u64)> {
        let item = self.item_of(self.root, id, ROOT_ITEM)?;
        (item.len() >= 239).then(|| (u64le(&item, 176), u64le(&item, 168)))
    }

    fn file(&self, id: Id) -> Arc<File> {
        if let Some((_, f)) = self.last.lock().unwrap_or_else(|p| p.into_inner()).as_ref().filter(|l| l.0 == id) {
            return f.clone();
        }
        let mut file = File { pieces: Vec::new(), broken: false, encrypted: false };
        if let Some((root, _)) = self.subvolume(id.0) {
            let broken = self.search(root, (id.1, EXTENT_DATA, 0), &mut |k, v| {
                if k.0 != id.1 || k.1 != EXTENT_DATA {
                    return false;
                }
                if file.pieces.len() >= MOST_EXTENTS {
                    file.broken = true;
                    return false;
                }
                file.encrypted |= u8at(v, 17) != 0;
                match self.piece(k.2, v) {
                    Some(p) if file.pieces.last().is_none_or(|l| l.at.saturating_add(l.length) <= p.at) => file.pieces.push(p),
                    _ => file.broken = true,
                }
                true
            });
            file.broken |= broken;
        } else {
            file.broken = true;
        }
        let file = Arc::new(file);
        *self.last.lock().unwrap_or_else(|p| p.into_inner()) = Some((id, file.clone()));
        file
    }

    fn piece(&self, at: u64, v: &[u8]) -> Option<Piece> {
        let ram = u64le(v, 8);
        let method = u8at(v, 16);
        if v.len() < 21 || method > 3 || u8at(v, 17) != 0 || u16le(v, 18) != 0 || at >= 1 << 62 {
            return None;
        }
        let kind = u8at(v, 20);
        if kind == 0 {
            let data = &v[21..];
            let content = match method {
                0 => data.to_vec(),
                _ => self.unpack(data, method, ram)?,
            };
            return Some(Piece { at, length: content.len() as u64, data: Data::Inline(Arc::new(content)) });
        }
        if v.len() < 53 || kind > 2 {
            return None;
        }
        let (disk, size, skip, length) = (u64le(v, 21), u64le(v, 29), u64le(v, 37), u64le(v, 45));
        if length == 0 || length >= 1 << 50 {
            return None;
        }
        let data = if disk == 0 || kind == 2 {
            Data::Zeros
        } else if method == 0 {
            let from = disk.checked_add(skip)?;
            Data::Plain(self.map(from, length)?)
        } else {
            if size == 0 || size > UNIT || ram > UNIT || skip.checked_add(length)? > ram {
                return None;
            }
            Data::Packed { at: self.map(disk, size)?, length: size, ram, skip, method }
        };
        Some(Piece { at, length, data })
    }

    /// The content of a compressed extent: at most `ram` bytes.
    fn unpack(&self, data: &[u8], method: u8, ram: u64) -> Option<Vec<u8>> {
        if ram == 0 || ram > UNIT {
            return None;
        }
        let most = ram as usize;
        let mut out = Vec::with_capacity(most);
        match method {
            1 => {
                flate2::read::ZlibDecoder::new(data).take(ram).read_to_end(&mut out).ok()?;
            }
            // btrfs splits the content into sectors, each one with its length
            2 => {
                let sector = self.sector as usize;
                let total = (u32le(data, 0) as usize).min(data.len());
                let mut at = 4;
                while at < total && out.len() < most {
                    // a length never crosses the end of a sector
                    if sector - at % sector < 4 {
                        at = at.next_multiple_of(sector);
                    }
                    let n = u32le(data, at) as usize;
                    at += 4;
                    let part = data.get(at..at.checked_add(n)?).filter(|_| n > 0)?;
                    out.extend(lzo::decompress(part, sector.min(most - out.len()))?);
                    at += n;
                }
            }
            3 => {
                let mut d = zstd::stream::read::Decoder::with_buffer(data).ok()?.single_frame();
                d.window_log_max(23).ok()?;
                d.take(ram).read_to_end(&mut out).ok()?;
            }
            _ => return None,
        }
        Some(out)
    }

    fn packed(&self, at: u64, length: u64, ram: u64, method: u8) -> Result<Arc<Vec<u8>>, Fail> {
        if let Some((_, d)) = self.unpacked.lock().unwrap_or_else(|p| p.into_inner()).as_ref().filter(|u| u.0 == at) {
            return Ok(d.clone());
        }
        let data = read_bytes(&*self.dev, at, length as usize)?;
        let out = Arc::new(self.unpack(&data, method, ram).ok_or_else(|| damaged("compressed content is wrong"))?);
        *self.unpacked.lock().unwrap_or_else(|p| p.into_inner()) = Some((at, out.clone()));
        Ok(out)
    }
}

impl Folders for Btrfs {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let mut found = Vec::new();
        let Some((root, _)) = self.subvolume(folder.0) else {
            self.missed.store(true, Relaxed);
            return Ok(Vec::new());
        };
        let mut broken = self.search(root, (folder.1, DIR_INDEX, 0), &mut |k, v| {
            if k.0 != folder.1 || k.1 != DIR_INDEX || found.len() > 1 << 22 {
                return false;
            }
            let len = usize::from(u16le(v, 27));
            if let Some(name) = v.get(30..30 + len) {
                found.push((String::from_utf8_lossy(name).into_owned(), key(v, 0)));
            }
            true
        });
        let mut out = Vec::with_capacity(found.len());
        for (name, location) in found {
            match location.1 {
                INODE_ITEM => out.push((name, (folder.0, location.0))),
                // a subvolume. A snapshot has the entry of a subvolume below it without the subvolume: it has no reference.
                ROOT_ITEM => {
                    let mut here = false;
                    broken |= self.search(self.root, (folder.0, ROOT_REF, location.0), &mut |k, _| {
                        here = k == (folder.0, ROOT_REF, location.0);
                        false
                    });
                    match self.subvolume(location.0).filter(|_| here) {
                        Some((_, top)) => out.push((name, (location.0, top))),
                        None => broken |= here,
                    }
                }
                _ => {}
            }
        }
        if broken {
            self.missed.store(true, Relaxed);
        }
        Ok(out)
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let (root, _) = self.subvolume(id.0)?;
        let i = self.item_of(root, id.1, INODE_ITEM).filter(|i| i.len() >= 160)?;
        let mode = u32le(&i, 52);
        let kind = mode & 0xf000;
        let time = |at: usize| Some(u64le(&i, at) as i64);
        let mut e = Entry {
            id: id.1,
            mark: id.0,
            accessed: time(112),
            modified: time(136),
            created: time(148),
            attributes: mode,
            folder: kind == 0x4000,
            link: kind == 0xa000,
            other: !matches!(kind, 0x4000 | 0x8000 | 0xa000),
            ..Default::default()
        };
        if kind != 0x8000 {
            return Some(e);
        }
        e.size = u64le(&i, 16).min(1 << 62);
        e.valid = e.size;
        let file = self.file(id);
        e.broken = file.broken;
        e.encrypted = file.encrypted;
        for p in &file.pieces {
            match &p.data {
                Data::Inline(_) => e.resident = true,
                Data::Zeros => push(&mut e.extents, p.at, None, p.length, false),
                Data::Plain(at) => push(&mut e.extents, p.at, Some(*at), p.length, false),
                Data::Packed { at, length, .. } => {
                    e.compressed = true;
                    push(&mut e.extents, p.at, Some(*at), *length, false);
                }
            }
        }
        Some(e)
    }
}

impl FileSystem for Btrfs {
    fn kind(&self) -> Kind {
        Kind::Btrfs
    }
    fn layout(&self) -> Layout {
        self.layout
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of btrfs."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        let top = self.subvolume(TOP).ok_or_else(|| damaged("the top folder is not there"))?;
        tree::walk(self, (TOP, top.1), what, false, 0, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        let top = self.subvolume(TOP).ok_or_else(|| damaged("the top folder is not there"))?;
        tree::walk(self, (TOP, top.1), Walk::default(), true, 0, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        if offset >= entry.size || buf.is_empty() {
            return Ok(0);
        }
        if entry.encrypted {
            return Err(Fail::unsupported("The file is encrypted."));
        }
        let file = self.file((entry.mark, entry.id));
        // zeros in the place of a missing extent would look like the content
        if entry.broken || file.broken {
            return Err(damaged("a part of the file is missing"));
        }
        let n = (entry.size - offset).min(buf.len() as u64) as usize;
        buf[..n].fill(0);
        let end = offset + n as u64;
        let first = file.pieces.partition_point(|p| p.at.saturating_add(p.length) <= offset);
        for p in file.pieces[first..].iter().take_while(|p| p.at < end) {
            let from = offset.max(p.at);
            let to = end.min(p.at.saturating_add(p.length));
            let (inside, target) = (from - p.at, &mut buf[(from - offset) as usize..(to - offset) as usize]);
            // compressed content can be shorter than its range: the rest is zeros
            let copy = |content: &[u8], skip: u64, target: &mut [u8]| {
                let part = content.get((skip + inside) as usize..).unwrap_or(&[]);
                let n = part.len().min(target.len());
                target[..n].copy_from_slice(&part[..n]);
            };
            match &p.data {
                Data::Zeros => {}
                Data::Inline(d) => copy(d, 0, target),
                Data::Plain(at) => target.copy_from_slice(&read_bytes(&*self.dev, at + inside, target.len())?),
                Data::Packed { at, length, ram, skip, method } => copy(&self.packed(*at, *length, *ram, *method)?, *skip, target),
            }
        }
        Ok(n)
    }
    fn clean(&self) -> bool {
        false
    }
    fn note(&self) -> Option<&'static str> {
        if self.missed.load(Relaxed) {
            return Some(tree::MISSED);
        }
        self.log.then_some("Conqueror does not read the log of btrfs. Files that changed just before a crash can be old.")
    }
    fn label(&self) -> String {
        self.label.clone()
    }
}
