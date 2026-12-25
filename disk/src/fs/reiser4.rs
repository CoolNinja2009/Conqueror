//! Reiser4, format 4.0, with large and short keys and with nodes with or without a checksum. All numbers on the disk are little-endian.
//!
//! The reader gives files of extents, of tails or of both, and compressed files (LZO, deflate and zstd). It applies the finished
//! transactions of the journal in memory and never writes them. It does not read format 5 (volumes with more than one disk),
//! encrypted files, and folders with the old uncompressed items, which no known tool makes.
use std::collections::{BTreeMap, HashMap, HashSet};
use std::io::Read;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::tree::{self, Folders, Id};
use super::*;
use crate::image::{crc32c, ewf::adler32};

const MASTER: u64 = 64 << 10;
const NODE: u32 = 0x5234_4653;
const LOST_LOG: &str = "Conqueror cannot read the journal of this volume. Some files can be old, or not in the list.";
const MOST_EXTENTS: usize = 1 << 20;
const MOST_LOG: usize = 1 << 20;
const CACHE: usize = 24 << 20;

// the kinds of items
const STAT: u16 = 0;
const NAMES: u16 = 2;
const POINTER: u16 = 3;
const EXTENT: u16 = 5;
const TAIL: u16 = 6;
const PACKED: u16 = 7;

// the lowest four bits of the first number of a key
const NAME_KEY: u64 = 0;
const STAT_KEY: u64 = 1;
const BODY_KEY: u64 = 4;

/// Folder and kind, order, object, offset. A short key has no order: it is 0 here.
type Key = [u64; 4];
const ROOT: Key = [41 << 4 | STAT_KEY, 0, 42, 0];

pub struct Reiser4 {
    dev: Arc<dyn Dev>,
    bs: u64,
    blocks: u64,
    files: u64,
    root: u64,
    height: u8,
    large: bool,
    /// Blocks with a newer copy in the journal: the block, and the block of the copy.
    newer: BTreeMap<u64, u64>,
    lost_log: bool,
    /// The compression of a file that does not tell its own: the one of the root folder.
    method: u16,
    label: String,
    nodes: Mutex<HashMap<u64, Arc<Node>>>,
    /// The content of the compressed unit that was read last, by its place.
    unpacked: Mutex<Option<(u64, Arc<Vec<u8>>)>>,
    missed: AtomicBool,
}

struct Node {
    level: u8,
    data: Vec<u8>,
    /// The place in the partition.
    at: u64,
    items: Vec<Item>,
}

#[derive(Clone, Copy)]
struct Item {
    key: Key,
    kind: u16,
    start: usize,
    end: usize,
}

/// What the stat data of an object tells.
struct Stat {
    mode: u16,
    size: u64,
    times: Option<(i64, i64)>,
    cipher: bool,
    method: Option<u16>,
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    read_bytes(dev, MASTER, 64).is_ok_and(|m| {
        let bs = u16le(&m, 18);
        m.starts_with(b"ReIsEr4\0\0\0\0\0\0\0\0\0") && bs.is_power_of_two() && (512..=32768).contains(&bs)
    })
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    Ok(Box::new(Reiser4::open(dev)?))
}

impl Reiser4 {
    pub fn open(dev: Arc<dyn Dev>) -> Result<Reiser4, Fail> {
        let bad = || damaged("the superblock of Reiser4 is wrong");
        if !looks_like(&*dev) {
            return Err(bad());
        }
        let master = read_bytes(&*dev, MASTER, 64)?;
        if u16le(&master, 16) != 0 {
            return Err(Fail::unsupported("Conqueror can read Reiser4 volumes of format 4.0 only."));
        }
        let bs = u64::from(u16le(&master, 18));
        let name = &master[36..52];
        let mut r = Reiser4 {
            blocks: 0,
            files: 0,
            root: 0,
            height: 0,
            large: false,
            newer: BTreeMap::new(),
            lost_log: false,
            method: 0,
            label: String::from_utf8_lossy(&name[..name.iter().position(|c| *c == 0).unwrap_or(16)]).into_owned(),
            nodes: Default::default(),
            unpacked: Mutex::new(None),
            missed: AtomicBool::new(false),
            dev,
            bs,
        };
        let place = MASTER / bs + 1;
        let read = |r: &Reiser4| {
            let s = read_bytes(&*r.dev, r.place(place), 512)?;
            let blocks = u64le(&s, 0);
            if &s[52..68] != b"ReIsEr40FoRmAt\0\0" || blocks <= place + 4 || blocks.checked_mul(bs).is_none_or(|n| n > r.dev.size()) {
                return Err(bad());
            }
            Ok((s, blocks))
        };
        r.blocks = read(&r)?.1;
        match r.replay(place + 2) {
            Some(newer) => r.newer = newer,
            None => r.lost_log = true,
        }
        // the journal can have a newer superblock too
        let (s, blocks) = read(&r)?;
        r.blocks = blocks.min(r.blocks);
        r.files = u64le(&s, 32);
        r.root = u64le(&s, 16);
        r.large = u64le(&s, 72) & 1 != 0;
        if u32le(&s, 84) > 1 {
            return Err(Fail::unsupported("This Reiser4 volume uses a feature that Conqueror does not know."));
        }
        r.height = u8::try_from(u16le(&s, 68)).ok().filter(|h| (2..=16).contains(h)).ok_or_else(bad)?;
        if r.root == 0 || r.root >= r.blocks {
            return Err(bad());
        }
        if let Some((_, stat)) = r.find(ROOT).and_then(|p| r.stat(p)) {
            r.method = stat.method.unwrap_or(0);
        }
        Ok(r)
    }

    /// Where a block is: in its place, or in the journal.
    fn place(&self, block: u64) -> u64 {
        self.newer.get(&block).copied().unwrap_or(block) * self.bs
    }

    fn block(&self, n: u64) -> Option<Vec<u8>> {
        (n > 0 && n < self.blocks).then(|| read_bytes(&*self.dev, n * self.bs, self.bs as usize).ok())?
    }

    /// The blocks of the transactions that are complete, but perhaps not in their places. `head` is the block with the last complete
    /// transaction. The block after it has the last one that is in its place. None: the journal is damaged.
    fn replay(&self, head: u64) -> Option<BTreeMap<u64, u64>> {
        let (last, done) = (u64le(&self.block(head)?, 0), u64le(&self.block(head + 1)?, 0));
        let mut seen = HashSet::new();
        let mut chain = Vec::new();
        let mut at = last;
        while at != done {
            let b = self.block(at)?;
            if !b.starts_with(b"TxMagic4") || !seen.insert(at) || seen.len() > MOST_LOG {
                return None;
            }
            chain.push((at, u32le(&b, 16), u64le(&b, 32)));
            at = u64le(&b, 24);
        }
        let mut newer = BTreeMap::new();
        // the oldest one first
        for (start, total, mut at) in chain.into_iter().rev() {
            let mut records = 1;
            while at != start {
                let b = self.block(at)?;
                if !b.starts_with(b"LogMagc4") || !seen.insert(at) || seen.len() > MOST_LOG {
                    return None;
                }
                records += 1;
                for pair in b[32..].chunks_exact(16) {
                    let (to, from) = (u64le(pair, 0), u64le(pair, 8));
                    if from == 0 {
                        break;
                    }
                    if to == 0 || to >= self.blocks || from >= self.blocks || newer.len() > MOST_LOG {
                        return None;
                    }
                    newer.insert(to, from);
                }
                at = u64le(&b, 24);
            }
            if records != total {
                return None;
            }
        }
        Some(newer)
    }

    /// A node of the tree with its items. None: it is damaged.
    fn node(&self, block: u64, level: Option<u8>) -> Option<Arc<Node>> {
        if block == 0 || block >= self.blocks {
            return None;
        }
        let right = |n: &Arc<Node>| level.is_none_or(|l| l == n.level);
        if let Some(n) = self.nodes.lock().unwrap_or_else(|p| p.into_inner()).get(&block) {
            return Some(n.clone()).filter(right);
        }
        let at = self.place(block);
        let b = read_bytes(&*self.dev, at, self.bs as usize).ok()?;
        let head = match u16le(&b, 0) {
            0 => 28,
            1 => {
                let mut covered = b[..28].to_vec();
                covered.extend_from_slice(&b[32..]);
                // the sum has no final inversion
                if !crc32c(&covered) != u32le(&b, 28) {
                    return None;
                }
                32
            }
            _ => return None,
        };
        let (count, free) = (usize::from(u16le(&b, 2)), usize::from(u16le(&b, 6)));
        let size = if self.large { 38 } else { 30 };
        let room = b.len().checked_sub(count * size).filter(|r| *r >= head)?;
        if u32le(&b, 8) != NODE || count == 0 || free < head || free > room {
            return None;
        }
        let mut items: Vec<Item> = Vec::with_capacity(count);
        for i in 0..count {
            let h = b.len() - (i + 1) * size;
            let key = self.key(&b, h);
            let start = usize::from(u16le(&b, h + size - 6));
            if let Some(l) = items.last_mut() {
                l.end = start;
                if l.end <= l.start || l.key > key {
                    return None;
                }
            } else if start != head {
                return None;
            }
            items.push(Item { key, kind: u16le(&b, h + size - 2), start, end: free });
        }
        if items.last().is_some_and(|l| l.end <= l.start) {
            return None;
        }
        let n = Arc::new(Node { level: u8at(&b, 26), data: b, at, items });
        let mut nodes = self.nodes.lock().unwrap_or_else(|p| p.into_inner());
        if nodes.len() >= CACHE / self.bs as usize {
            nodes.clear();
        }
        nodes.insert(block, n.clone());
        Some(n).filter(right)
    }

    fn key(&self, b: &[u8], at: usize) -> Key {
        if self.large {
            [u64le(b, at), u64le(b, at + 8), u64le(b, at + 16), u64le(b, at + 24)]
        } else {
            [u64le(b, at), 0, u64le(b, at + 8), u64le(b, at + 16)]
        }
    }

    /// Gives the items with keys from `from` to `to`, in their order, with their block and number. `range` is the range that the keys of
    /// the node must have. Two names of a folder can have the same key, so `seen` stops a second read of a block. False: a part is damaged.
    fn scan(&self, block: u64, level: u8, range: (Key, Key), from: &Key, to: &Key, seen: &mut HashSet<u64>, f: &mut dyn FnMut(&Node, &Item, u64) -> bool) -> bool {
        if !seen.insert(block) {
            return false;
        }
        let Some(n) = self.node(block, Some(level)) else { return false };
        let mut whole = true;
        for (i, item) in n.items.iter().enumerate() {
            // the first key on the left side of the tree can be larger than the smallest key below it
            let low = if i == 0 { range.0 } else { item.key };
            if item.key < range.0 || item.key > range.1 {
                return false;
            }
            if item.kind == POINTER {
                let high = n.items.get(i + 1).map_or(range.1, |next| next.key);
                if level < 2 || item.end - item.start != 8 {
                    return false;
                }
                if low <= *to && high >= *from {
                    whole &= self.scan(u64le(&n.data, item.start), level - 1, (low, high), from, to, seen, f);
                }
            } else if level > 2 || (level == 2) != (item.kind == EXTENT) {
                return false;
            } else if item.key >= *from && item.key <= *to {
                whole &= f(&n, item, block << 16 | i as u64);
            }
        }
        whole
    }

    fn items(&self, from: &Key, to: &Key, f: &mut dyn FnMut(&Node, &Item, u64) -> bool) -> bool {
        self.scan(self.root, self.height, ([0; 4], [u64::MAX; 4]), from, to, &mut HashSet::new(), f)
    }

    /// The place of the stat data with this key: the block and the number of the item.
    fn find(&self, key: Key) -> Option<u64> {
        let mut found = None;
        self.items(&key, &key, &mut |_, i, place| {
            if i.kind == STAT {
                found = Some(place);
            }
            true
        });
        found
    }

    /// The key and the stat data at a place that `find` gave.
    fn stat(&self, place: u64) -> Option<(Key, Stat)> {
        let n = self.node(place >> 16, Some(1))?;
        let item = n.items.get((place & 0xffff) as usize).filter(|i| i.kind == STAT)?;
        let d = &n.data[item.start..item.end];
        let mask = u16le(d, 0);
        // a file without a mode has the values of its folder: no tool makes one
        if mask & 1 == 0 || d.len() < 16 {
            return None;
        }
        let mut s = Stat { mode: u16le(d, 2), size: u64le(d, 8).min(1 << 62), times: None, cipher: mask & 0x80 != 0, method: None };
        let mut at = 16usize;
        if mask & 2 != 0 {
            d.get(at..at + 28)?;
            s.times = Some((i64::from(u32le(d, at + 8)), i64::from(u32le(d, at + 12))));
            at += 28;
        }
        if mask & 4 != 0 {
            at += 12;
        }
        if mask & 8 != 0 {
            // the target of a link, with a zero after it
            at = at.checked_add(usize::try_from(s.size).ok()?)?.checked_add(1)?;
        }
        if at > d.len() {
            return None;
        }
        if mask & 16 != 0 {
            let count = usize::from(u16le(d, at));
            for slot in d.get(at + 2..at + 2 + count * 4)?.chunks_exact(4) {
                match u16le(slot, 0) {
                    8 => s.cipher |= u16le(slot, 2) != 0,
                    10 => s.method = Some(u16le(slot, 2)),
                    _ => {}
                }
            }
        }
        Some((item.key, s))
    }

    /// Adds the range of one item to a file. `end` is the end of the content before it. False: the item is wrong.
    fn content(&self, n: &Node, i: &Item, e: &mut Entry, end: &mut u64) -> bool {
        let from = i.key[3];
        let d = &n.data[i.start..i.end];
        if from < *end || e.extents.len() >= MOST_EXTENTS {
            return false;
        }
        if i.kind == PACKED {
            let shift = u64::from(d[0]);
            // each piece of a compressed file tells the size of its unit
            let mark = 1 << 32 | shift << 16 | (e.mark & 0xffff);
            let first = e.extents.is_empty();
            if !(12..=16).contains(&shift) || d.len() < 2 || (first && *end != 0) || (!first && e.mark != mark) {
                return false;
            }
            e.mark = mark;
            e.compressed = true;
            let len = d.len() as u64 - 1;
            push(&mut e.extents, from, Some(n.at + i.start as u64 + 1), len, false);
            *end = from.saturating_add(len);
            return true;
        }
        if e.compressed {
            return false;
        }
        // the tree has no item for this range: Linux reads a hole
        push(&mut e.extents, *end, None, from - *end, false);
        *end = from;
        if i.kind == TAIL {
            push(&mut e.extents, from, Some(n.at + i.start as u64), d.len() as u64, false);
            *end = from.saturating_add(d.len() as u64);
            return true;
        }
        if i.kind != EXTENT || d.len() % 16 != 0 || from % self.bs != 0 {
            return false;
        }
        for unit in d.chunks_exact(16) {
            let (start, count) = (u64le(unit, 0), u64le(unit, 8));
            let Some(bytes) = count.checked_mul(self.bs).filter(|b| *b > 0 && end.checked_add(*b).is_some()) else { return false };
            if start == 0 {
                push(&mut e.extents, *end, None, bytes, false);
                *end += bytes;
                continue;
            }
            // 1 and 2: Linux did not give the content a place before the crash
            if start < 3 || start.checked_add(count).is_none_or(|n| n > self.blocks) {
                return false;
            }
            let mut at = start;
            for (&block, &copy) in self.newer.range(start..start + count) {
                push(&mut e.extents, *end, Some(at * self.bs), (block - at) * self.bs, false);
                *end += (block - at) * self.bs;
                push(&mut e.extents, *end, Some(copy * self.bs), self.bs, false);
                *end += self.bs;
                at = block + 1;
                if e.extents.len() >= MOST_EXTENTS {
                    return false;
                }
            }
            push(&mut e.extents, *end, Some(at * self.bs), (start + count - at) * self.bs, false);
            *end += (start + count - at) * self.bs;
            if e.extents.len() >= MOST_EXTENTS {
                return false;
            }
        }
        true
    }

    /// The names of one item of a folder, with the keys of their stat data. False: a name is wrong, so the names after it are missing.
    fn names(&self, d: &[u8], out: &mut Vec<(String, Key)>) -> bool {
        let count = usize::from(u16le(d, 0));
        // the key without its first number, in a name and in its head
        let id = if self.large { 24 } else { 16 };
        let heads = 2 + count * (id + 2);
        if heads > d.len() || count == 0 {
            return false;
        }
        for i in 0..count {
            let h = 2 + i * (id + 2);
            let at = usize::from(u16le(d, h + id));
            let end = if i + 1 < count { usize::from(u16le(d, h + id + 2 + id)) } else { d.len() };
            if at < heads || end > d.len() || at + id > end {
                return false;
            }
            let mut key = self.key(d, at);
            // the bytes after the numbers of the key are the name, not an offset
            key[3] = 0;
            let long = u8at(d, h + 7) & 1 != 0;
            let name: Vec<u8> = if long {
                let text = &d[at + id..end];
                let Some(stop) = text.iter().position(|c| *c == 0) else { return false };
                text[..stop].to_vec()
            } else {
                // the key has all of a short name: seven bytes of its first number, and the other numbers, with the highest byte first
                d[h..h + id].chunks_exact(8).flat_map(|w| w.iter().rev()).skip(1).copied().take_while(|c| *c != 0).collect()
            };
            // the name of the folder itself is empty here
            if !name.is_empty() && name != b".." {
                out.push((String::from_utf8_lossy(&name).into_owned(), key));
            }
        }
        true
    }

    /// The content of one unit of a compressed file.
    fn unit(&self, entry: &Entry, start: u64, size: u64) -> Result<Arc<Vec<u8>>, Fail> {
        let bad = || damaged("compressed content is wrong");
        let first = entry.extents.partition_point(|x| x.file_offset < start);
        let parts = entry.extents[first..].iter().take_while(|x| x.file_offset - start < size);
        let want = size.min(entry.size - start) as usize;
        let mut data = Vec::new();
        let mut place = 0;
        for x in parts {
            let at = x.offset.ok_or_else(bad)?;
            if data.is_empty() {
                place = at;
                if let Some((p, b)) = &*self.unpacked.lock().unwrap_or_else(|p| p.into_inner()) {
                    if *p == at && b.len() == want {
                        return Ok(b.clone());
                    }
                }
            }
            if x.file_offset != start + data.len() as u64 || data.len() as u64 + x.length > size {
                return Err(bad());
            }
            data.extend_from_slice(&read_bytes(&*self.dev, at, x.length as usize)?);
        }
        if data.is_empty() {
            return Ok(Arc::new(vec![0; want]));
        }
        // a unit that compression does not make smaller is there as it is
        let out = if data.len() == want {
            data
        } else {
            let packed = data.len().checked_sub(4).filter(|n| *n > 0 && data.len() < want).ok_or_else(bad)?;
            if adler32(&data[..packed]) != u32le(&data, packed) {
                return Err(bad());
            }
            data.truncate(packed);
            let mut out = Vec::new();
            match entry.mark & 0xffff {
                0 => out = lzo::decompress(&data, want).ok_or_else(bad)?,
                1 => {
                    flate2::read::DeflateDecoder::new(&data[..]).take(want as u64 + 1).read_to_end(&mut out).map_err(|_| bad())?;
                }
                2 => {
                    let d = zstd::stream::read::Decoder::with_buffer(&data[..]).map_err(|_| bad())?.single_frame();
                    d.take(want as u64 + 1).read_to_end(&mut out).map_err(|_| bad())?;
                }
                _ => return Err(Fail::unsupported("This file has a compression that Conqueror does not know.")),
            }
            if out.len() != want {
                return Err(bad());
            }
            out
        };
        let out = Arc::new(out);
        *self.unpacked.lock().unwrap_or_else(|p| p.into_inner()) = Some((place, out.clone()));
        Ok(out)
    }
}

/// An `Id` is the place of the stat data (0: it is not there) and the number of the object.
impl Folders for Reiser4 {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let mut out = Vec::new();
        let mut many = false;
        let mut items = 0;
        let first = folder.1 << 4 | NAME_KEY;
        let whole = folder.1 >> 60 == 0
            && self.items(&[first, 0, 0, 0], &[first, u64::MAX, u64::MAX, u64::MAX], &mut |n, i, _| {
                many |= out.len() > 1 << 22;
                items += 1;
                many || (i.kind == NAMES && self.names(&n.data[i.start..i.end], &mut out))
            });
        if many {
            return Err(Fail::new("too_large", "A folder has too many files to read."));
        }
        // each folder has at least the names "." and ".."
        if !whole || items == 0 {
            self.missed.store(true, Relaxed);
        }
        Ok(out.into_iter().map(|(name, key)| (name, (self.find(key).filter(|_| key[0] & 15 == STAT_KEY).unwrap_or(0), key[2]))).collect())
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let (key, s) = self.stat(id.0)?;
        // both bits: Linux did not finish the change between tails and extents
        let mode = if s.mode & 0xf000 == 0x9000 { s.mode & !0x1000 } else { s.mode };
        let kind = mode & 0xf000;
        let mut e = Entry {
            id: id.1,
            accessed: s.times.map(|t| t.0),
            modified: s.times.map(|t| t.1),
            attributes: u32::from(mode),
            folder: kind == 0x4000,
            link: kind == 0xa000,
            other: !matches!(kind, 0x4000 | 0x8000 | 0xa000),
            ..Default::default()
        };
        if kind != 0x8000 {
            return Some(e);
        }
        e.size = s.size;
        e.valid = e.size;
        if s.cipher {
            (e.encrypted, e.broken) = (true, true);
            return Some(e);
        }
        e.mark = u64::from(s.method.unwrap_or(self.method));
        let body = key[0] & !15 | BODY_KEY;
        let mut end = 0;
        let whole = self.items(&[body, key[1], key[2], 0], &[body, key[1], key[2], u64::MAX], &mut |n, i, _| self.content(n, i, &mut e, &mut end));
        e.broken = !whole;
        if !e.compressed {
            e.mark = 0;
        }
        Some(e)
    }
}

impl FileSystem for Reiser4 {
    fn kind(&self) -> Kind {
        Kind::Reiser4
    }
    fn layout(&self) -> Layout {
        Layout { cluster_size: self.bs, clusters: self.blocks, first: 0 }
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of Reiser4."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        tree::walk(self, (self.find(ROOT).unwrap_or(0), ROOT[2]), what, false, self.files, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        tree::walk(self, (self.find(ROOT).unwrap_or(0), ROOT[2]), Walk::default(), true, self.files, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        if entry.encrypted {
            return Err(Fail::unsupported("This file is encrypted. Conqueror cannot read it."));
        }
        if entry.broken {
            return Err(damaged("a part of the file is missing"));
        }
        if !entry.compressed {
            return read_extents(&*self.dev, entry, offset, buf);
        }
        // `content` puts the size of a unit into the mark
        let shift = entry.mark >> 16 & 0xff;
        if !(12..=16).contains(&shift) {
            return Err(damaged("compressed content is wrong"));
        }
        let size = 1u64 << shift;
        let mut n = 0;
        while n < buf.len() && offset.saturating_add(n as u64) < entry.size {
            let at = offset + n as u64;
            let unit = self.unit(entry, at & !(size - 1), size)?;
            let skip = (at & (size - 1)) as usize;
            let take = (unit.len() - skip).min(buf.len() - n);
            buf[n..n + take].copy_from_slice(&unit[skip..skip + take]);
            n += take;
        }
        Ok(n)
    }
    fn clean(&self) -> bool {
        false
    }
    fn note(&self) -> Option<&'static str> {
        if self.lost_log {
            return Some(LOST_LOG);
        }
        self.missed.load(Relaxed).then_some(tree::MISSED)
    }
    fn label(&self) -> String {
        self.label.clone()
    }
}
