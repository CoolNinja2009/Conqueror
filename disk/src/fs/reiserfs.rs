//! ReiserFS, format 3.5 and format 3.6 (stat data, keys and file ends of both). All numbers on the disk are little-endian.
//!
//! The reader applies the finished transactions of the journal in memory, as Linux does when it mounts the volume. It never writes them.
//! A journal on another disk is not available, so the list of such a volume can be old. The reader does not read quotas and
//! extended attributes, and it does not read the pre-journal format before 3.5.
use std::collections::HashMap;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::Arc;

use super::tree::{self, Folders, Id};
use super::*;

/// The places of the superblock: the place before the version 3.5.10 comes first, as in Linux.
const PLACES: [u64; 2] = [8 << 10, 64 << 10];
const SUPER: usize = 204;
/// The folder that has the extended attributes. Linux hides it.
const PRIVATE: &str = ".reiserfs_priv";
const LOST_LOG: &str = "Conqueror cannot read the journal of this volume. Some files can be old, or not in the list.";
const MOST_EXTENTS: usize = 1 << 20;
const MOST_LOG: u64 = 1 << 20;

const STAT: u8 = 0;
const INDIRECT: u8 = 1;
const DIRECT: u8 = 2;
const NAMES: u8 = 3;

/// The folder and the object, the offset (the first byte of a file is 1), and the kind of the item.
type Key = (u64, u64, u8);

pub struct Reiserfs {
    dev: Arc<dyn Dev>,
    bs: u64,
    blocks: u64,
    used: u64,
    root: u64,
    /// The level of the root node. Leaves have level 1.
    top: u16,
    /// Blocks with a newer copy in the journal: the block, and the block of the copy.
    newer: HashMap<u64, u64>,
    log: Log,
    label: String,
    cache: Cache,
    missed: AtomicBool,
}

struct Item<'a> {
    offset: u64,
    kind: u8,
    /// The number of names in an item of a folder.
    count: usize,
    data: &'a [u8],
    /// The place of `data` in the partition.
    at: u64,
}

#[derive(Clone, Copy, PartialEq)]
enum Log {
    Good,
    Lost,
}

/// Which superblock a volume has: its place and its bytes.
fn superblock(dev: &dyn Dev) -> Option<(u64, Vec<u8>)> {
    PLACES.into_iter().find_map(|at| {
        let s = read_bytes(dev, at, SUPER).ok()?;
        let bs = u64::from(u16le(&s, 44));
        magic(&s)?;
        (bs.is_power_of_two() && (512..=32768).contains(&bs) && u32le(&s, 0) > 0).then_some((at, s))
    })
}

/// 1: format 3.5. 2: format 3.6. 3: a journal with its own place or size, and the format is in the version.
fn magic(s: &[u8]) -> Option<u8> {
    let m = s.get(52..62)?;
    if m.starts_with(b"ReIsErFs") {
        Some(1)
    } else if m.starts_with(b"ReIsEr2Fs") {
        Some(2)
    } else {
        m.starts_with(b"ReIsEr3Fs").then_some(3)
    }
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    superblock(dev).is_some()
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    Ok(Box::new(Reiserfs::open(dev)?))
}

fn key(b: &[u8], at: usize) -> Key {
    let object = u64::from(u32le(b, at)) << 32 | u64::from(u32le(b, at + 4));
    let v = u64le(b, at + 8);
    // the format of a key is not in the key: the kind of format 3.6 is in bits that are never 1, 2 or 3 in format 3.5
    match (v >> 60) as u8 {
        kind @ INDIRECT..=NAMES => (object, v & (u64::MAX >> 4), kind),
        _ => {
            let kind = match v >> 32 {
                0 => STAT,
                500 => NAMES,
                0xffff_ffff => DIRECT,
                0xffff_fffe => INDIRECT,
                _ => 15,
            };
            (object, v & 0xffff_ffff, kind)
        }
    }
}

impl Reiserfs {
    pub fn open(dev: Arc<dyn Dev>) -> Result<Reiserfs, Fail> {
        let bad = || damaged("the superblock of ReiserFS is wrong");
        let (place, first) = superblock(&*dev).ok_or_else(bad)?;
        let bs = u64::from(u16le(&first, 44));
        let blocks = u64::from(u32le(&first, 0));
        if blocks * bs > dev.size() || place + SUPER as u64 > blocks * bs {
            return Err(bad());
        }
        let mut r = Reiserfs {
            dev,
            bs,
            blocks,
            used: 0,
            root: 0,
            top: 0,
            newer: HashMap::new(),
            log: Log::Good,
            label: String::new(),
            cache: Cache::new(),
            missed: AtomicBool::new(false),
        };
        r.replay(&first);
        // the journal can have a newer superblock too
        let s = read_bytes(&*r.dev, r.place(place / bs) + place % bs, SUPER)?;
        let Some(magic) = magic(&s).filter(|_| u64::from(u16le(&s, 44)) == bs && u64::from(u32le(&s, 0)) == blocks) else { return Err(bad()) };
        if magic == 3 && !matches!(u16le(&s, 72), 0 | 2) {
            return Err(Fail::unsupported("Conqueror can read ReiserFS format 3.5 and format 3.6 only."));
        }
        r.root = u64::from(u32le(&s, 8));
        if r.root == 0xffff_ffff {
            return Err(Fail::unsupported("A repair of this ReiserFS volume did not end. Conqueror cannot read the volume before the repair ends."));
        }
        let height = u16le(&s, 68);
        if !(2..=12).contains(&height) || r.root == 0 || r.root >= blocks {
            return Err(bad());
        }
        r.top = height - 1;
        r.used = blocks - u64::from(u32le(&s, 4)).min(blocks);
        if magic == 2 || (magic == 3 && u16le(&s, 72) == 2) {
            let name = &s[100..116];
            r.label = String::from_utf8_lossy(&name[..name.iter().position(|c| *c == 0).unwrap_or(16)]).into_owned();
        }
        Ok(r)
    }

    /// Where a block is: in its place, or in the journal.
    fn place(&self, block: u64) -> u64 {
        self.newer.get(&block).copied().unwrap_or(block) * self.bs
    }

    /// Finds the blocks of the transactions that are complete in the journal but perhaps not in their places.
    fn replay(&mut self, s: &[u8]) {
        let (start, size) = (u64::from(u32le(s, 12)), u64::from(u32le(s, 20)));
        // not closed: 2
        let open = u16le(s, 50) != 1;
        let outside = magic(s) == Some(3) && u32le(s, 16) != 0;
        if outside || start == 0 || size < 3 || size > MOST_LOG || start + size >= self.blocks {
            if open || !outside {
                self.log = Log::Lost;
            }
            return;
        }
        let Some(list) = self.transactions(start, size) else {
            self.log = Log::Lost;
            return;
        };
        for (at, len) in list {
            let mut copies = Vec::with_capacity(len as usize);
            let (Some(head), Some(tail)) = (self.block(start + at), self.block(start + (at + len + 1) % size)) else {
                self.log = Log::Lost;
                return;
            };
            let half = self.half();
            for i in 0..len {
                let to = u64::from(if i < half { u32le(&head, 12 + i as usize * 4) } else { u32le(&tail, 8 + (i - half) as usize * 4) });
                // Linux stops here too: only a repair can help
                if to >= self.blocks || (start..=start + size).contains(&to) {
                    self.log = Log::Lost;
                    return;
                }
                copies.push((to, start + (at + 1 + i) % size));
            }
            self.newer.extend(copies);
        }
    }

    /// The number of block numbers in the first block of a transaction. The last block has the others.
    fn half(&self) -> u64 {
        (self.bs - 24) / 4
    }

    fn block(&self, n: u64) -> Option<Vec<u8>> {
        read_bytes(&*self.dev, n * self.bs, self.bs as usize).ok()
    }

    /// The transaction at a place of the journal, when all of it is there: (number, mount, blocks).
    fn transaction(&self, start: u64, size: u64, at: u64) -> Option<(u32, u32, u64)> {
        // the mark first: a full search reads each block of the journal
        let mark = read_bytes(&*self.dev, (start + at + 1) * self.bs - 12, 8).ok()?;
        if mark != b"ReIsErLB" {
            return None;
        }
        let head = self.block(start + at)?;
        let (id, len) = (u32le(&head, 0), u64::from(u32le(&head, 4)));
        if len == 0 || len > size - 2 || len > 2 * self.half() {
            return None;
        }
        let tail = read_bytes(&*self.dev, (start + (at + len + 1) % size) * self.bs, 8).ok()?;
        (u32le(&tail, 0) == id && u64::from(u32le(&tail, 4)) == len).then_some((id, u32le(&head, 8), len))
    }

    /// The transactions to apply, in their order: (place in the journal, blocks). None: the journal cannot be read.
    fn transactions(&self, start: u64, size: u64) -> Option<Vec<(u64, u64)>> {
        let head = self.block(start + size)?;
        let (flushed, next, mount) = (u32le(&head, 0), u64::from(u32le(&head, 4)), u32le(&head, 8));
        let (mut at, mut oldest, mount) = if flushed > 0 && next < size {
            (next, flushed.checked_add(1)?, mount)
        } else {
            // no list of the last change: the oldest transaction of the last mount is the first
            let mut found: Vec<(u32, u32, u64)> = Vec::new();
            let mut at = 0;
            while at < size {
                match self.transaction(start, size, at) {
                    Some((id, mount, len)) => {
                        found.push((mount, id, at));
                        at += len + 2;
                    }
                    None => at += 1,
                }
            }
            let Some(mount) = found.iter().map(|f| f.0).max() else { return Some(Vec::new()) };
            let first = found.iter().filter(|f| f.0 == mount).min_by_key(|f| f.1)?;
            (first.2, first.1, mount)
        };
        let (mut list, mut passed) = (Vec::new(), 0);
        while passed < size {
            let Some((id, m, len)) = self.transaction(start, size, at) else { break };
            if id < oldest || m != mount {
                break;
            }
            list.push((at, len));
            let Some(n) = id.checked_add(1) else { break };
            oldest = n;
            passed += len + 2;
            at = (at + len + 2) % size;
        }
        // a transaction that covers the start of the first one is an old one
        if passed > size {
            list.pop();
        }
        Some(list)
    }

    /// Gives the items of one object, in the order of their offsets. `level` is the level that the node must have, and its keys must be in
    /// the range `low..high`, so a damaged tree has no loop. False: a part is damaged.
    fn scan(&self, block: u64, level: u16, low: Key, high: Option<Key>, object: u64, f: &mut dyn FnMut(Item) -> bool) -> bool {
        if block == 0 || block >= self.blocks {
            return false;
        }
        let at = self.place(block);
        let Ok(b) = self.cache.get(&*self.dev, at, self.bs as usize) else { return false };
        let count = usize::from(u16le(&b, 2));
        if u16le(&b, 0) != level || count == 0 {
            return false;
        }
        let inside = |k: Key| k >= low && high.is_none_or(|h| k < h);
        let mut whole = true;
        if level > 1 {
            if 24 + count * 16 + (count + 1) * 8 > b.len() {
                return false;
            }
            let mut from = low;
            for i in 0..=count {
                let to = if i < count { Some(key(&b, 24 + i * 16)) } else { high };
                if i < count && !to.is_some_and(|k| inside(k) && (k > from || i == 0)) {
                    return false;
                }
                if from.0 <= object && to.is_none_or(|k| k.0 >= object) {
                    whole &= self.scan(u64::from(u32le(&b, 24 + count * 16 + i * 8)), level - 1, from, to, object, f);
                }
                from = to.unwrap_or(from);
            }
            return whole;
        }
        let (mut end, mut last) = (b.len(), None);
        if 24 + count * 24 > end {
            return false;
        }
        for i in 0..count {
            let h = 24 + i * 24;
            let k = key(&b, h);
            let (len, place) = (usize::from(u16le(&b, h + 18)), usize::from(u16le(&b, h + 20)));
            if !inside(k) || last.is_some_and(|l| k <= l) || place < 24 + count * 24 || place + len > end {
                return false;
            }
            if k.0 == object {
                whole &= f(Item { offset: k.1, kind: k.2, count: usize::from(u16le(&b, h + 16)), data: &b[place..place + len], at: at + place as u64 });
            }
            (end, last) = (place, Some(k));
        }
        whole
    }

    fn items(&self, object: u64, f: &mut dyn FnMut(Item) -> bool) -> bool {
        self.scan(self.root, self.top, (0, 0, 0), None, object, f)
    }

    /// Adds the range of one item to a file. `end` is the end of the content before it. False: the item is wrong.
    fn content(&self, i: &Item, e: &mut Entry, end: &mut u64) -> bool {
        let Some(from) = i.offset.checked_sub(1).filter(|o| *o >= *end) else { return false };
        // the tree has no item for this range: Linux reads a hole
        push(&mut e.extents, *end, None, from - *end, false);
        *end = from;
        if i.kind == DIRECT {
            push(&mut e.extents, from, Some(i.at), i.data.len() as u64, false);
            *end = from.saturating_add(i.data.len() as u64);
            return true;
        }
        if from % self.bs != 0 || i.data.len() % 4 != 0 {
            return false;
        }
        for p in i.data.chunks_exact(4) {
            let block = u64::from(u32le(p, 0));
            if block >= self.blocks || e.extents.len() >= MOST_EXTENTS {
                return false;
            }
            push(&mut e.extents, *end, (block != 0).then(|| self.place(block)), self.bs, false);
            *end = end.saturating_add(self.bs);
        }
        true
    }

    /// The names of one item of a folder. False: a name is wrong, so the names after it are missing.
    fn names(i: &Item, hidden: bool, top: bool, out: &mut Vec<(String, Id)>) -> bool {
        let heads = i.count * 16;
        let mut end = i.data.len();
        if heads > end {
            return false;
        }
        for h in i.data[..heads].chunks_exact(16) {
            let at = usize::from(u16le(h, 12));
            if at < heads || at >= end {
                return false;
            }
            let name = &i.data[at..end];
            end = at;
            // a name that is not visible is one that a program is about to remove or to rename
            if u16le(h, 14) & 4 == 0 {
                continue;
            }
            let name = String::from_utf8_lossy(&name[..name.iter().position(|c| *c == 0).unwrap_or(name.len())]).into_owned();
            let hidden = hidden || (top && name == PRIVATE);
            out.push((name, (u64::from(hidden), u64::from(u32le(h, 4)) << 32 | u64::from(u32le(h, 8)))));
        }
        true
    }
}

const ROOT: u64 = 1 << 32 | 2;

/// The first number of an `Id` is 1 in the hidden folder.
impl Folders for Reiserfs {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let mut out = Vec::new();
        let mut many = false;
        let whole = self.items(folder.1, &mut |i| {
            if i.kind != NAMES || many {
                return true;
            }
            many = out.len() > 1 << 22;
            Reiserfs::names(&i, folder.0 != 0, folder.1 == ROOT, &mut out)
        });
        if many {
            return Err(Fail::new("too_large", "A folder has too many files to read."));
        }
        // each folder has at least the names "." and ".."
        if !whole || out.is_empty() {
            self.missed.store(true, Relaxed);
        }
        Ok(out)
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let mut e = Entry { id: id.1, mark: id.0, system: id.0 != 0, ..Default::default() };
        let (mut found, mut end) = (false, 0u64);
        let whole = self.items(id.1, &mut |i| {
            if i.kind == STAT {
                let (d, new) = (i.data, i.data.len() == 44);
                if !new && d.len() != 32 {
                    return false;
                }
                let mode = u16le(d, 0);
                let kind = mode & 0xf000;
                e.attributes = u32::from(mode);
                (e.folder, e.link, e.other) = (kind == 0x4000, kind == 0xa000, !matches!(kind, 0x4000 | 0x8000 | 0xa000));
                e.size = if new { u64le(d, 8).min(1 << 62) } else { u64::from(u32le(d, 8)) };
                let times = if new { 24 } else { 12 };
                (e.accessed, e.modified) = (Some(i64::from(u32le(d, times))), Some(i64::from(u32le(d, times + 4))));
                found = true;
                return true;
            }
            // the stat data has the smallest key, so it is known here
            if !found || e.folder || e.link || e.other || i.kind == NAMES {
                return true;
            }
            i.kind != 15 && self.content(&i, &mut e, &mut end)
        });
        if !found {
            return None;
        }
        if e.folder || e.link || e.other {
            e.size = 0;
        }
        e.valid = e.size;
        e.broken = !whole;
        Some(e)
    }
}

impl FileSystem for Reiserfs {
    fn kind(&self) -> Kind {
        Kind::Reiserfs
    }
    fn layout(&self) -> Layout {
        Layout { cluster_size: self.bs, clusters: self.blocks, first: 0 }
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of ReiserFS."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        tree::walk(self, (0, ROOT), what, false, self.used, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        tree::walk(self, (0, ROOT), Walk::default(), true, self.used, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        if entry.broken {
            return Err(damaged("a part of the file is missing"));
        }
        read_extents(&*self.dev, entry, offset, buf)
    }
    fn clean(&self) -> bool {
        false
    }
    fn note(&self) -> Option<&'static str> {
        if self.log == Log::Lost {
            return Some(LOST_LOG);
        }
        self.missed.load(Relaxed).then_some(tree::MISSED)
    }
    fn label(&self) -> String {
        self.label.clone()
    }
}
