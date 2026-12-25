//! XFS, version 4 and version 5. All numbers on the disk are big-endian.
//!
//! The reader does not read the log. After a crash, the folders can be older than the last changes.
//! The content of a realtime file is on another device, so the reader cannot give it.
use std::collections::{HashMap, HashSet};
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::tree::{self, Folders, Id};
use super::*;

const FTYPE_V4: u32 = 0x200;
const FTYPE: u32 = 0x1;
const BIGTIME_INODE: u64 = 0x8;
const NREXT64: u64 = 0x10;
/// The incompatible features that do not change what this reader reads, or that it knows.
const KNOWN: u32 = 0x1ff;
/// The file offset where the leaf blocks of a folder start. Below it are the names.
const DIR_LEAF: u64 = 1 << 35;
const FORMAT_LOCAL: u8 = 1;
const FORMAT_EXTENTS: u8 = 2;
const FORMAT_BTREE: u8 = 3;
const MOST_EXTENTS: usize = 1 << 20;

pub struct Xfs {
    dev: Arc<dyn Dev>,
    layout: Layout,
    bs: u64,
    dblocks: u64,
    agblocks: u64,
    agcount: u64,
    agblklog: u32,
    inopblog: u32,
    inode_size: u64,
    dir_blocks: u64,
    root: u64,
    icount: u64,
    v5: bool,
    ftype: bool,
    label: String,
    cache: Cache,
    /// The blocks of folders that the walk in work read, so a damaged folder cannot make it read one again and again.
    seen: Mutex<HashSet<u64>>,
    missed: AtomicBool,
}

struct Inode {
    mode: u16,
    format: u8,
    size: u64,
    flags: u16,
    extents: u64,
    modified: Option<i64>,
    accessed: Option<i64>,
    created: Option<i64>,
    /// The data fork.
    fork: Vec<u8>,
}

/// An extent in blocks: (first block of the file, block of the partition, count, not written).
struct Run {
    at: u64,
    block: u64,
    count: u64,
    unwritten: bool,
}

impl Xfs {
    pub fn open(dev: Arc<dyn Dev>) -> Result<Xfs, Fail> {
        let s = read_bytes(&*dev, 0, 512)?;
        let bad = || damaged("the superblock of XFS is wrong");
        let version = u16be(&s, 100) & 0xf;
        let bs = u64::from(u32be(&s, 4));
        if !s.starts_with(b"XFSB") || !bs.is_power_of_two() || !(512..=65536).contains(&bs) {
            return Err(bad());
        }
        if version != 4 && version != 5 {
            return Err(Fail::unsupported("Conqueror can read XFS version 4 and version 5 only."));
        }
        let v5 = version == 5;
        let incompat = if v5 { u32be(&s, 216) } else { 0 };
        if incompat & !KNOWN != 0 {
            return Err(Fail::unsupported("This XFS volume uses a feature that Conqueror does not know."));
        }
        let dblocks = u64be(&s, 8);
        let agblocks = u64::from(u32be(&s, 84));
        let agcount = u64::from(u32be(&s, 88));
        let inode_size = u64::from(u16be(&s, 104));
        let (blocklog, inodelog, inopblog, agblklog, dirblklog) = (u8at(&s, 120), u8at(&s, 122), u8at(&s, 123), u8at(&s, 124), u8at(&s, 192));
        if dblocks == 0
            || dblocks.checked_mul(bs).is_none_or(|n| n > dev.size())
            || agblocks < 16
            || agcount == 0
            || agcount > dblocks
            || agcount.checked_mul(agblocks).is_none_or(|n| n < dblocks || n - agblocks >= dblocks)
            || !(1..=31).contains(&agblklog)
            || (1u64 << agblklog) < agblocks
            || !inode_size.is_power_of_two()
            || !(256..=2048).contains(&inode_size)
            || inode_size > bs
            || blocklog > 16
            || 1u64 << blocklog != bs
            || inodelog > 11
            || 1u64 << inodelog != inode_size
            || u32::from(inopblog) != bs.trailing_zeros().saturating_sub(inode_size.trailing_zeros())
            || dirblklog > 8
            || bs << dirblklog > 65536
        {
            return Err(bad());
        }
        let name = &s[108..120];
        let label = String::from_utf8_lossy(&name[..name.iter().position(|c| *c == 0).unwrap_or(12)]).into_owned();
        Ok(Xfs {
            layout: Layout { cluster_size: bs, clusters: dblocks, first: 0 },
            bs,
            dblocks,
            agblocks,
            agcount,
            agblklog: u32::from(agblklog),
            inopblog: u32::from(inopblog),
            inode_size,
            dir_blocks: 1 << dirblklog,
            root: u64be(&s, 56),
            icount: u64be(&s, 128).min(dblocks * bs / inode_size),
            v5,
            ftype: if v5 { incompat & FTYPE != 0 } else { u16be(&s, 100) & 0x8000 != 0 && u32be(&s, 200) & FTYPE_V4 != 0 },
            label,
            dev,
            cache: Cache::new(),
            seen: Default::default(),
            missed: AtomicBool::new(false),
        })
    }

    /// The block of the partition for a block number of XFS (group number and block in the group).
    fn block(&self, fsb: u64, count: u64) -> Option<u64> {
        let ag = fsb >> self.agblklog;
        let in_ag = fsb & ((1 << self.agblklog) - 1);
        if ag >= self.agcount || in_ag.checked_add(count)? > self.agblocks {
            return None;
        }
        let b = ag * self.agblocks + in_ag;
        (b + count <= self.dblocks).then_some(b)
    }

    fn inode(&self, ino: u64) -> Option<Inode> {
        let block = self.block(ino >> self.inopblog, 1)?;
        let data = self.cache.get(&*self.dev, block * self.bs, self.bs as usize).ok()?;
        let at = ((ino & ((1 << self.inopblog) - 1)) * self.inode_size) as usize;
        let i = data.get(at..at + self.inode_size as usize)?;
        let version = u8at(i, 4);
        if !i.starts_with(b"IN") || !(1..=3).contains(&version) || (version == 3) != self.v5 {
            return None;
        }
        // a version 3 inode knows its own number
        if version == 3 && u64be(i, 152) != ino {
            return None;
        }
        let core = if version == 3 { 176 } else { 100 };
        let flags2 = if version == 3 { u64be(i, 120) } else { 0 };
        let big = flags2 & NREXT64 != 0;
        let forkoff = usize::from(u8at(i, 82)) * 8;
        let room = i.len() - core;
        if forkoff > room {
            return None;
        }
        let fork = i[core..core + if forkoff == 0 { room } else { forkoff }].to_vec();
        let time = |at: usize| {
            if flags2 & BIGTIME_INODE != 0 {
                // nanoseconds from the smallest 32-bit time
                Some((u64be(i, at) / 1_000_000_000) as i64 + i64::from(i32::MIN))
            } else {
                Some(i64::from(u32be(i, at) as i32))
            }
        };
        Some(Inode {
            mode: u16be(i, 2),
            format: u8at(i, 5),
            size: u64be(i, 56),
            flags: u16be(i, 90),
            extents: if big { u64be(i, 24) } else { u64::from(u32be(i, 76)) },
            accessed: time(32),
            modified: time(40),
            created: if version == 3 { time(144) } else { None },
            fork,
        })
    }

    /// Adds the extent records of `data`. False: a record is wrong.
    fn records(&self, data: &[u8], count: usize, out: &mut Vec<Run>) -> bool {
        for r in data.chunks_exact(16).take(count) {
            let (a, b) = (u64be(r, 0), u64be(r, 8));
            let at = (a & (u64::MAX >> 1)) >> 9;
            let fsb = (a & 0x1ff) << 43 | b >> 21;
            let count = b & 0x1f_ffff;
            let in_order = out.last().is_none_or(|l| l.at + l.count <= at);
            match self.block(fsb, count) {
                Some(block) if count > 0 && in_order && out.len() < MOST_EXTENTS => out.push(Run { at, block, count, unwritten: a >> 63 != 0 }),
                _ => return false,
            }
        }
        true
    }

    /// One block of the tree of extents. `level` is the level that the block must have, so the tree has no loop.
    fn node(&self, fsb: u64, level: u16, budget: &mut u64, out: &mut Vec<Run>) -> bool {
        let Some(block) = self.block(fsb, 1) else { return false };
        if *budget == 0 {
            return false;
        }
        *budget -= 1;
        let Ok(data) = self.cache.get(&*self.dev, block * self.bs, self.bs as usize) else { return false };
        let head = if self.v5 { 72 } else { 24 };
        let magic: &[u8] = if self.v5 { b"BMA3" } else { b"BMAP" };
        if !data.starts_with(magic) || u16be(&data, 4) != level {
            return false;
        }
        let count = usize::from(u16be(&data, 6));
        let room = data.len() - head;
        if count == 0 || count > room / 16 {
            return false;
        }
        if level == 0 {
            return self.records(&data[head..], count, out);
        }
        let pointers = head + room / 16 * 8;
        (0..count).all(|i| self.node(u64be(&data, pointers + i * 8), level - 1, budget, out))
    }

    /// The extents of the data fork. False in the second value: a part is missing.
    fn runs(&self, i: &Inode) -> (Vec<Run>, bool) {
        let mut out = Vec::new();
        let ok = match i.format {
            FORMAT_EXTENTS => i.extents <= (i.fork.len() / 16) as u64 && self.records(&i.fork, i.extents as usize, &mut out),
            FORMAT_BTREE => {
                let level = u16be(&i.fork, 0);
                let count = usize::from(u16be(&i.fork, 2));
                let most = i.fork.len().saturating_sub(4) / 16;
                let mut budget = self.dblocks.min(1 << 18);
                (1..=8).contains(&level) && count > 0 && count <= most && (0..count).all(|n| self.node(u64be(&i.fork, 4 + most * 8 + n * 8), level - 1, &mut budget, &mut out))
            }
            _ => false,
        };
        (out, ok)
    }

    /// The names of a small folder, which are inside the inode. False: a name is wrong, so the names after it are missing.
    fn short_names(&self, i: &Inode, out: &mut Vec<(String, Id)>) -> bool {
        let f = &i.fork[..i.fork.len().min(i.size.min(1 << 16) as usize)];
        let count = u8at(f, 0);
        let wide = if u8at(f, 1) > 0 { 8 } else { 4 };
        let mut at = 2 + wide;
        for _ in 0..count {
            let len = usize::from(u8at(f, at));
            let name_at = at + 3;
            let ino_at = name_at + len + usize::from(self.ftype);
            let Some(name) = f.get(name_at..name_at + len).filter(|_| len > 0 && ino_at + wide <= f.len()) else { return false };
            let ino = if wide == 8 { u64be(f, ino_at) & (u64::MAX >> 8) } else { u64::from(u32be(f, ino_at)) };
            out.push((String::from_utf8_lossy(name).into_owned(), (0, ino)));
            at = ino_at + wide;
        }
        true
    }

    /// The names in one block of a folder. False: a part of the block is wrong.
    fn block_names(&self, b: &[u8], out: &mut Vec<(String, Id)>) -> bool {
        let (mut at, mut end) = match b.get(..4) {
            Some(b"XD2D") => (16, b.len()),
            Some(b"XDD3") => (64, b.len()),
            Some(m @ (b"XD2B" | b"XDB3")) => {
                // one block with the names and the leaf entries, which are at its end
                let tail = (u32be(b, b.len() - 8) as usize).saturating_mul(8).saturating_add(8);
                (if m == b"XD2B" { 16 } else { 64 }, b.len().saturating_sub(tail))
            }
            _ => return false,
        };
        end = end.min(b.len());
        while at + 16 <= end {
            if u16be(b, at) == 0xffff {
                let len = usize::from(u16be(b, at + 2));
                if len < 8 || len % 8 != 0 {
                    return false;
                }
                at += len;
                continue;
            }
            let len = usize::from(u8at(b, at + 8));
            let size = (8 + 1 + len + usize::from(self.ftype) + 2).next_multiple_of(8);
            if len == 0 || at + size > end {
                return false;
            }
            out.push((String::from_utf8_lossy(&b[at + 9..at + 9 + len]).into_owned(), (0, u64be(b, at))));
            at += size;
        }
        true
    }
}

impl Folders for Xfs {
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
        if i.format == FORMAT_LOCAL {
            if !self.short_names(&i, &mut out) {
                miss();
            }
            return Ok(out);
        }
        // the blocks of the folder by their place in the file: one block of a folder can be more than one block of the disk
        let mut blocks: HashMap<u64, Vec<(u64, u64)>> = HashMap::new();
        let limit = DIR_LEAF / self.bs;
        let mut budget = 1u64 << 20;
        let (runs, whole) = self.runs(&i);
        if !whole {
            miss();
        }
        for r in runs.iter().filter(|r| !r.unwritten) {
            for n in 0..r.count.min(limit.saturating_sub(r.at)).min(budget) {
                let in_file = r.at + n;
                blocks.entry(in_file / self.dir_blocks).or_default().push((in_file % self.dir_blocks, r.block + n));
                budget -= 1;
            }
        }
        let mut order: Vec<u64> = blocks.keys().copied().collect();
        order.sort_unstable();
        for n in order {
            let parts = &blocks[&n];
            if parts.len() as u64 != self.dir_blocks || !self.seen.lock().unwrap_or_else(|p| p.into_inner()).insert(parts[0].1) {
                miss();
                continue;
            }
            let mut data = Vec::with_capacity((self.dir_blocks * self.bs) as usize);
            for (_, block) in parts {
                let Ok(b) = self.cache.get(&*self.dev, block * self.bs, self.bs as usize) else { break };
                data.extend_from_slice(&b);
            }
            if data.len() as u64 != self.dir_blocks * self.bs || !self.block_names(&data, &mut out) {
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
        let kind = i.mode & 0xf000;
        let mut e = Entry {
            id: id.1,
            mark: id.0,
            created: i.created,
            modified: i.modified,
            accessed: i.accessed,
            attributes: u32::from(i.mode),
            folder: kind == 0x4000,
            link: kind == 0xa000,
            other: !matches!(kind, 0x4000 | 0x8000 | 0xa000),
            ..Default::default()
        };
        if kind != 0x8000 {
            return Some(e);
        }
        e.size = i.size.min(1 << 62);
        e.valid = e.size;
        // a realtime file: its blocks are on the realtime device
        if i.flags & 1 != 0 {
            e.broken = true;
            return Some(e);
        }
        let (runs, ok) = self.runs(&i);
        e.broken = !ok;
        for r in runs {
            push(&mut e.extents, r.at.saturating_mul(self.bs), Some(r.block * self.bs), r.count * self.bs, r.unwritten);
        }
        Some(e)
    }
}

impl FileSystem for Xfs {
    fn kind(&self) -> Kind {
        Kind::Xfs
    }
    fn layout(&self) -> Layout {
        self.layout
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of XFS."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.seen.lock().unwrap_or_else(|p| p.into_inner()).clear();
        tree::walk(self, (0, self.root), what, false, self.icount, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.seen.lock().unwrap_or_else(|p| p.into_inner()).clear();
        tree::walk(self, (0, self.root), Walk::default(), true, self.icount, tick, visit)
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
        self.missed.load(Relaxed).then_some(tree::MISSED)
    }
    fn label(&self) -> String {
        self.label.clone()
    }
}
