//! NILFS2, the file system of Linux that writes all changes into a log. All numbers on the disk are little-endian.
//!
//! The reader shows the newest checkpoint. It starts at the place in the newer superblock. When the volume was not closed, it follows
//! the logs after that place to the last complete checkpoint, as the system does. It does not read the logs of fsync after the last
//! checkpoint, and it does not show older checkpoints and snapshots.
use std::collections::HashSet;
use std::ops::ControlFlow;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::tree::{self, Folders, Id};
use super::*;
use crate::image::packed::crc32;

const MAGIC: u16 = 0x3434;
const LOG: u32 = 0x1eaf_fa11;
const LOG_SUPER_ROOT: u16 = 4;
const CLOSED: u16 = 1;
const ATIME: u64 = 2;
const ROOT: u64 = 2;
/// The place of the block map in an inode, and its length.
const MAP: usize = 56;
const MAP_LEN: usize = 56;
/// The bytes of a checkpoint before the inode of its inode file.
const CP_HEAD: usize = 64;
const LEVELS: u8 = 14;
const MOST_EXTENTS: usize = 1 << 20;
/// The most bytes of logs that `open` checks.
const MOST_LOGS: u64 = 1 << 30;

const FSYNC: &str = "The system did not close this NILFS2 volume correctly. Files that changed just before can be old, or not in the list.";
const SNAPSHOTS: &str = "Conqueror shows the newest state of this NILFS2 volume. It does not show the older checkpoints and snapshots.";

pub struct Nilfs2 {
    dev: Arc<dyn Dev>,
    layout: Layout,
    bs: u64,
    /// The blocks of all segments.
    blocks: (u64, u64),
    inode_size: u64,
    dat_size: u64,
    first_ino: u64,
    atime: bool,
    dat: Map,
    inodes: Map,
    count: u64,
    label: String,
    unclean: bool,
    snapshots: bool,
    cache: Cache,
    /// The last block of the table of addresses, because the blocks of a file have numbers near each other.
    last: Mutex<Option<(u64, Arc<Vec<u8>>)>>,
    seen: Mutex<HashSet<u64>>,
    missed: AtomicBool,
}

/// The block map of a file: six pointers, or the root of a tree.
#[derive(Clone, Copy)]
struct Map([u8; MAP_LEN]);

struct Super {
    data: Vec<u8>,
    bs: u64,
    per_segment: u64,
    segments: u64,
    first: u64,
    seed: u32,
    cno: u64,
}

/// The superblock when its checksum is right.
fn whole(s: &[u8]) -> bool {
    let n = usize::from(u16le(s, 8));
    if u16le(s, 6) != MAGIC || !(0x100..=s.len()).contains(&n) {
        return false;
    }
    let sum = [&s[..16], &[0; 4], &s[20..n]].iter().fold(u32le(s, 12), |c, p| crc32(c, p));
    sum == u32le(s, 16)
}

/// The valid superblocks, the one to use first. The second one is in the last whole 4096 bytes before the end.
fn supers(dev: &dyn Dev) -> Vec<Vec<u8>> {
    let first = read_bytes(dev, 1024, 1024).ok().filter(|s| u16le(s, 6) == MAGIC);
    // without the first signature, the second superblock can be from before a new format
    let Some(first) = first else { return Vec::new() };
    let second_at = ((dev.size() >> 12).max(1) - 1) << 12;
    let mut list = Vec::new();
    if whole(&first) {
        list.push(first);
    }
    if let Some(s) = read_bytes(dev, second_at, 1024).ok().filter(|s| whole(s)) {
        let block = second_at.checked_shr(u32le(&s, 20).saturating_add(10)).unwrap_or(0);
        // a place in a segment has the data of a file
        if block / u64::from(u32le(&s, 48).max(1)) >= u64le(&s, 24) {
            let newer = list.first().is_none_or(|f: &Vec<u8>| u64le(&s, 56) > u64le(f, 56));
            list.insert(if newer { 0 } else { list.len() }, s);
        }
    }
    list
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    dev.size() >= 1 << 16 && !supers(dev).is_empty()
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    Ok(Box::new(Nilfs2::open(dev)?))
}

impl Super {
    fn new(data: Vec<u8>, size: u64) -> Result<Super, Fail> {
        if u32le(&data, 0) != 2 {
            return Err(Fail::unsupported("Conqueror can read NILFS2 revision 2 only."));
        }
        if u64le(&data, 0x110) != 0 {
            return Err(Fail::unsupported("This NILFS2 volume uses a feature that Conqueror does not know."));
        }
        let log = u32le(&data, 20);
        let bs = 1024u64 << log.min(20);
        let s = Super { bs, per_segment: u64::from(u32le(&data, 48)), segments: u64le(&data, 24), first: u64le(&data, 40), seed: u32le(&data, 12), cno: u64le(&data, 56), data };
        let size_ok = |at: usize, least: u64| (least..=bs).contains(&u64::from(u16le(&s.data, at)));
        if log > 6
            || s.per_segment < 16
            || s.segments == 0
            || s.first == 0
            || s.first >= s.per_segment
            || s.segments.checked_mul(s.per_segment).and_then(|n| n.checked_mul(bs)).is_none_or(|n| n > size)
            || !size_ok(0x90, 128)
            || !size_ok(0x92, 32)
            || !size_ok(0x94, CP_HEAD as u64 + 128)
            || 16 + 3 * u64::from(u16le(&s.data, 0x90)) > bs
            || u32le(&s.data, 0x8c) < 11
        {
            return Err(damaged("the superblock of NILFS2 is wrong"));
        }
        Ok(s)
    }

    fn segment(&self, n: u64) -> (u64, u64) {
        let start = n * self.per_segment;
        (if n == 0 { self.first } else { start }, start + self.per_segment)
    }

    /// The log at a block when it is complete: (count of blocks, flags, block in the next segment).
    fn log(&self, dev: &dyn Dev, at: u64, end: u64, seq: u64, budget: &mut u64) -> Option<(u64, u16, u64)> {
        let head = read_bytes(dev, at * self.bs, self.bs as usize).ok()?;
        let count = u64::from(u32le(&head, 40));
        let (header, summary) = (u64::from(u16le(&head, 12)), u64::from(u32le(&head, 48)));
        if u32le(&head, 8) != LOG || u64le(&head, 16) != seq || count == 0 || count > end - at || header < 56 || header > self.bs || summary < header || summary > count * self.bs {
            return None;
        }
        *budget = budget.checked_sub(count * self.bs)?;
        let mut sum = crc32(self.seed, &head[4..]);
        let (mut from, to) = ((at + 1) * self.bs, (at + count) * self.bs);
        while from < to {
            let part = read_bytes(dev, from, (to - from).min(1 << 20) as usize).ok()?;
            sum = crc32(sum, &part);
            from += part.len() as u64;
        }
        (sum == u32le(&head, 0)).then(|| (count, u16le(&head, 14), u64le(&head, 32)))
    }

    /// The block of the newest super root, its checkpoint number, and if changes come after it.
    fn newest(&self, dev: &dyn Dev, follow: bool) -> Option<(u64, u64, bool)> {
        let mut at = u64le(&self.data, 64);
        let mut seq = u64le(&self.data, 72);
        let mut segment = at / self.per_segment;
        if segment >= self.segments || at < self.segment(segment).0 {
            return None;
        }
        let mut budget = MOST_LOGS;
        let mut end = self.segment(segment).1;
        let (count, flags, next) = self.log(dev, at, end, seq, &mut budget)?;
        if flags & LOG_SUPER_ROOT == 0 {
            return None;
        }
        let mut found = (at + count - 1, self.cno, false);
        if !follow {
            return Some(found);
        }
        let mut next = next / self.per_segment;
        at += count;
        // two segments without a complete log are the end
        let mut empty = 0;
        loop {
            // the last block of a segment has no room for a log
            let log = if at + 1 < end { self.log(dev, at, end, seq, &mut budget) } else { None };
            if let Some((count, flags, after)) = log {
                empty = 0;
                next = after / self.per_segment;
                at += count;
                found = if flags & LOG_SUPER_ROOT != 0 { (at - 1, found.1.checked_add(1)?, false) } else { (found.0, found.1, true) };
                continue;
            }
            empty += 1;
            if empty > 1 || next >= self.segments {
                break;
            }
            segment = next;
            seq = seq.wrapping_add(1);
            (at, end) = self.segment(segment);
        }
        // the budget ended before the logs did
        found.2 |= budget < self.per_segment * self.bs;
        Some(found)
    }
}

impl Map {
    fn new(inode: &[u8]) -> Option<Map> {
        inode.get(MAP..MAP + MAP_LEN)?.try_into().ok().map(Map)
    }
    fn tree(&self) -> bool {
        self.0[0] & 1 != 0
    }
}

/// A node of a block map: (place of the keys, place of the pointers, count). None: the node is wrong.
fn node(b: &[u8], root: bool, level: Option<u8>) -> Option<(usize, usize, usize)> {
    let head = if root { 8 } else { 16 };
    let most = (b.len() - head) / 16;
    let count = usize::from(u16le(b, 2));
    let here = u8at(b, 1);
    let good = (1..LEVELS).contains(&here) && level.is_none_or(|l| l == here) && count <= most && (root || count > 0 && b[0] & 1 == 0);
    let good = good && (1..count).all(|i| u64le(b, head + i * 8 - 8) < u64le(b, head + i * 8));
    good.then_some((head, head + most * 8, count))
}

impl Nilfs2 {
    fn open(dev: Arc<dyn Dev>) -> Result<Nilfs2, Fail> {
        let mut last = damaged("the superblock of NILFS2 is wrong");
        for (n, s) in supers(&*dev).into_iter().enumerate() {
            let closed = u16le(&s, 0x74) & CLOSED != 0;
            // when the first one leads to nothing, the other one is older, so newer logs follow it
            let opened = Super::new(s, dev.size()).and_then(|s| Nilfs2::load(dev.clone(), s, n > 0 || !closed));
            match opened {
                Ok(mut f) => {
                    f.unclean |= n > 0;
                    return Ok(f);
                }
                Err(e) if e.code == "unsupported" => return Err(e),
                Err(e) => last = e,
            }
        }
        Err(last)
    }

    fn load(dev: Arc<dyn Dev>, s: Super, follow: bool) -> Result<Nilfs2, Fail> {
        let bad = |what: &str| damaged(what);
        let (root, cno, more) = s.newest(&*dev, follow).ok_or_else(|| bad("the last log of NILFS2 is wrong"))?;
        let b = read_bytes(&*dev, root * s.bs, s.bs as usize)?;
        let inode_size = usize::from(u16le(&s.data, 0x90));
        let bytes = usize::from(u16le(&b, 4));
        if bytes < 16 + 3 * inode_size || bytes > b.len() || crc32(s.seed, &b[4..bytes]) != u32le(&b, 0) {
            return Err(bad("the super root of NILFS2 is wrong"));
        }
        let map = |b: &[u8], at: usize| b.get(at..).and_then(Map::new).ok_or_else(|| bad("an inode of NILFS2 is wrong"));
        let label = &s.data[0xa8..0xf8];
        let mut f = Nilfs2 {
            layout: Layout { cluster_size: s.bs, clusters: s.segments * s.per_segment, first: 0 },
            bs: s.bs,
            blocks: (s.first, s.segments * s.per_segment),
            inode_size: inode_size as u64,
            dat_size: u64::from(u16le(&s.data, 0x92)),
            first_ino: u64::from(u32le(&s.data, 0x8c)),
            atime: u64le(&s.data, 0x108) & ATIME != 0,
            dat: map(&b, 16)?,
            inodes: map(&b, 16)?,
            count: 0,
            label: String::from_utf8_lossy(&label[..label.iter().position(|c| *c == 0).unwrap_or(label.len())]).into_owned(),
            unclean: more,
            snapshots: false,
            dev,
            cache: Cache::new(),
            last: Default::default(),
            seen: Default::default(),
            missed: AtomicBool::new(false),
        };
        let list = map(&b, 16 + inode_size)?;
        let wrong = || bad("the last checkpoint of NILFS2 is wrong");
        let size = usize::from(u16le(&s.data, 0x94));
        // the header of the list uses the place of the first entry
        let each = s.bs / size as u64;
        let block = f.lookup(&list, cno / each, false).ok().flatten().ok_or_else(wrong)?;
        let b = f.block(block).ok_or_else(wrong)?;
        let c = b.get((cno % each) as usize * size..).ok_or_else(wrong)?;
        // the entry must be in use and know its own number
        if cno == 0 || u32le(c, 0) & 2 != 0 || u64le(c, 24) != cno {
            return Err(wrong());
        }
        f.inodes = map(c, CP_HEAD)?;
        f.count = u64le(c, 48).min(f.blocks.1.saturating_mul(s.bs / 128));
        f.snapshots = f.lookup(&list, 0, false).ok().flatten().and_then(|n| f.block(n)).is_some_and(|b| u64le(&b, 8) > 0);
        Ok(f)
    }

    fn block(&self, n: u64) -> Option<Arc<Vec<u8>>> {
        if !(self.blocks.0..self.blocks.1).contains(&n) {
            return None;
        }
        self.cache.get(&*self.dev, n * self.bs, self.bs as usize).ok()
    }

    /// The block and the place in it of an entry of a file that has groups of entries: a block with the free counts of many groups,
    /// then for each group a bitmap and the entries.
    fn entry_place(&self, n: u64, size: u64) -> (u64, usize) {
        let in_group = self.bs * 8;
        let each = self.bs / size;
        let group_blocks = in_group.div_ceil(each) + 1;
        let groups = self.bs / 4;
        let (group, rest) = (n / in_group, n % in_group);
        let block = (group / groups).saturating_mul(groups * group_blocks + 1).saturating_add(group % groups * group_blocks + 2 + rest / each);
        (block, (rest % each * size) as usize)
    }

    /// The place on the disk of a virtual block. The cleaner moves blocks and changes only this table.
    fn translate(&self, n: u64) -> Option<u64> {
        let (at, place) = self.entry_place(n, self.dat_size);
        let known = self.last.lock().unwrap_or_else(|p| p.into_inner()).as_ref().filter(|l| l.0 == at).map(|l| l.1.clone());
        let b = match known {
            Some(b) => b,
            None => {
                let b = self.block(self.lookup(&self.dat, at, true).ok()??)?;
                *self.last.lock().unwrap_or_else(|p| p.into_inner()) = Some((at, b.clone()));
                b
            }
        };
        let place = u64le(&b, place);
        (self.blocks.0..self.blocks.1).contains(&place).then_some(place)
    }

    /// The place on the disk for a pointer of a map. Only the table of addresses itself has real places.
    fn real(&self, pointer: u64, real: bool) -> Option<u64> {
        if real { Some(pointer).filter(|p| (self.blocks.0..self.blocks.1).contains(p)) } else { self.translate(pointer) }
    }

    /// The place of one block of a file. Ok(None): a hole. Err: the map is wrong.
    fn lookup(&self, map: &Map, key: u64, real: bool) -> Result<Option<u64>, ()> {
        if !map.tree() {
            let p = if key < 6 { u64le(&map.0, 8 + key as usize * 8) } else { 0 };
            return if p == 0 { Ok(None) } else { self.real(p, real).map(Some).ok_or(()) };
        }
        let mut b: Arc<Vec<u8>> = Arc::new(map.0.to_vec());
        let mut level = None;
        loop {
            let (keys, pointers, count) = node(&b, level.is_none(), level).ok_or(())?;
            // the last key that is not larger
            let (mut low, mut high) = (0, count);
            while low < high {
                let mid = (low + high) / 2;
                if u64le(&b, keys + mid * 8) <= key { low = mid + 1 } else { high = mid }
            }
            let Some(n) = low.checked_sub(1) else { return Ok(None) };
            let here = b[1];
            if here == 1 && u64le(&b, keys + n * 8) != key {
                return Ok(None);
            }
            let place = self.real(u64le(&b, pointers + n * 8), real).ok_or(())?;
            if here == 1 {
                return Ok(Some(place));
            }
            b = self.block(place).ok_or(())?;
            level = Some(here - 1);
        }
    }

    /// Gives all pointers below a node in the order of their keys. The keys rise over the whole tree, so a loop ends it.
    fn below(&self, b: &[u8], level: Option<u8>, next: &mut u64, f: &mut dyn FnMut(u64, u64) -> ControlFlow<bool>) -> ControlFlow<bool> {
        let Some((keys, pointers, count)) = node(b, level.is_none(), level) else { return ControlFlow::Break(false) };
        for i in 0..count {
            let (key, p) = (u64le(b, keys + i * 8), u64le(b, pointers + i * 8));
            if b[1] == 1 {
                if key < *next || key == u64::MAX {
                    return ControlFlow::Break(false);
                }
                *next = key + 1;
                f(key, p)?;
                continue;
            }
            let Some(child) = self.translate(p).and_then(|n| self.block(n)) else { return ControlFlow::Break(false) };
            self.below(&child, Some(b[1] - 1), next, f)?;
        }
        ControlFlow::Continue(())
    }

    /// The extents of a file, and if they are complete.
    fn extents(&self, map: &Map, size: u64) -> (Vec<Extent>, bool) {
        let mut out = Vec::new();
        let blocks = size.div_ceil(self.bs);
        let mut add = |key: u64, p: u64| {
            if key >= blocks {
                return ControlFlow::Break(true);
            }
            match self.translate(p) {
                Some(place) if out.len() <= MOST_EXTENTS => push(&mut out, key * self.bs, Some(place * self.bs), self.bs, false),
                _ => return ControlFlow::Break(false),
            }
            ControlFlow::Continue(())
        };
        let end = if map.tree() {
            self.below(&map.0, None, &mut 0, &mut add)
        } else {
            (0..6).map(|n| (n, u64le(&map.0, 8 + n as usize * 8))).filter(|p| p.1 != 0).try_for_each(|(n, p)| add(n, p))
        };
        (out, end != ControlFlow::Break(false))
    }

    fn inode(&self, ino: u64) -> Option<Vec<u8>> {
        if ino != ROOT && ino < self.first_ino {
            return None;
        }
        let (block, at) = self.entry_place(ino, self.inode_size);
        let b = self.block(self.lookup(&self.inodes, block, false).ok()??)?;
        // without a name, the inode is free
        b.get(at..at + self.inode_size as usize).filter(|i| u16le(i, 50) != 0).map(<[u8]>::to_vec)
    }

    /// The names in one block of a folder. False: a part of the block is wrong.
    fn names(&self, b: &[u8], out: &mut Vec<(String, Id)>) -> bool {
        let mut at = 0;
        while at < b.len() {
            let len = match u16le(b, at + 8) {
                // the length of a block of 64 KiB
                0xffff => 1 << 16,
                n => usize::from(n),
            };
            let name = usize::from(u8at(b, at + 10));
            if len < 16 || len % 4 != 0 || len > b.len() - at || len < 12 + name {
                return false;
            }
            let ino = u64le(b, at);
            if ino != 0 && name > 0 {
                out.push((String::from_utf8_lossy(&b[at + 12..at + 12 + name]).into_owned(), (0, ino)));
            }
            at += len;
        }
        true
    }

    fn unseen(&self) {
        self.seen.lock().unwrap_or_else(|p| p.into_inner()).clear();
    }
}

impl Folders for Nilfs2 {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let mut out = Vec::new();
        let miss = || self.missed.store(true, Relaxed);
        let Some(i) = self.inode(folder.1).filter(|i| u16le(i, 48) & 0xf000 == 0x4000) else {
            miss();
            return Ok(out);
        };
        let Some(map) = Map::new(&i) else { return Ok(out) };
        let size = u64le(&i, 8);
        let (extents, whole) = self.extents(&map, size);
        // a folder has no holes
        if !whole || extents.iter().map(|x| x.length).sum::<u64>() < size {
            miss();
        }
        for block in extents.iter().flat_map(|x| (0..x.length / self.bs).map(|n| x.offset.unwrap_or(0) + n * self.bs)) {
            // a block belongs to one folder
            if !self.seen.lock().unwrap_or_else(|p| p.into_inner()).insert(block) {
                miss();
                continue;
            }
            if !read_bytes(&*self.dev, block, self.bs as usize).is_ok_and(|b| self.names(&b, &mut out)) {
                miss();
            }
            if out.len() > 1 << 22 {
                return Err(Fail::new("too_large", "A folder has too many files to read."));
            }
        }
        Ok(out)
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let i = self.inode(id.1)?;
        let mode = u16le(&i, 48);
        let kind = mode & 0xf000;
        if !matches!(kind, 0x1000 | 0x2000 | 0x4000 | 0x6000 | 0x8000 | 0xa000 | 0xc000) {
            return None;
        }
        let mut e = Entry {
            id: id.1,
            mark: id.0,
            modified: Some(u64le(&i, 24) as i64),
            accessed: self.atime.then(|| u64le(&i, 112) as i64),
            attributes: u32::from(mode),
            folder: kind == 0x4000,
            link: kind == 0xa000,
            other: !matches!(kind, 0x4000 | 0x8000 | 0xa000),
            ..Default::default()
        };
        if kind != 0x8000 {
            return Some(e);
        }
        e.size = u64le(&i, 8).min(1 << 62);
        e.valid = e.size;
        let (extents, ok) = self.extents(&Map::new(&i)?, e.size);
        e.extents = extents;
        e.broken = !ok;
        Some(e)
    }
}

impl FileSystem for Nilfs2 {
    fn kind(&self) -> Kind {
        Kind::Nilfs2
    }
    fn layout(&self) -> Layout {
        self.layout
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of NILFS2."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.unseen();
        tree::walk(self, (0, ROOT), what, false, self.count, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.unseen();
        tree::walk(self, (0, ROOT), Walk::default(), true, self.count, tick, visit)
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
            return Some(tree::MISSED);
        }
        if self.unclean {
            return Some(FSYNC);
        }
        self.snapshots.then_some(SNAPSHOTS)
    }
    fn label(&self) -> String {
        self.label.clone()
    }
}
