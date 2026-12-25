//! F2FS, the file system of Linux for flash memory, with blocks of 4 KiB to 64 KiB. All numbers on the disk are little-endian.
//!
//! The reader uses the newest valid checkpoint. It reads inline files and folders, files with direct and indirect nodes, and files
//! that are compressed with LZO, LZO-RLE, LZ4 or zstd. It does not read the nodes that a program wrote with fsync after the last
//! checkpoint, encrypted content and names, extended attributes, or a volume on more than one device.
use std::collections::{HashMap, HashSet};
use std::ops::ControlFlow;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::tree::{self, Folders, Id};
use super::*;
use crate::image::packed::crc32;

#[path = "f2fs_packed.rs"]
pub mod packed;

const MAGIC: u32 = 0xF2F5_2010;
const SEGMENT: u64 = 512;
const EXTRA_ATTR: u32 = 0x8;
const INODE_CHECKSUM: u32 = 0x20;
const FLEXIBLE_XATTR: u32 = 0x40;
const INODE_CRTIME: u32 = 0x100;
const SB_CHECKSUM: u32 = 0x800;
const COMPRESSION: u32 = 0x2000;
const DEVICE_ALIAS: u32 = 0x8000;
/// Each feature that this reader knows.
const KNOWN: u32 = 0x1_ffff;

const CP_UMOUNT: u32 = 0x1;
const CP_COMPACT: u32 = 0x4;
const CP_ERROR: u32 = 0x8;
const CP_FASTBOOT: u32 = 0x20;
const CP_LARGE_BITMAP: u32 = 0x400;
const CP_DISABLED: u32 = 0x1000;
/// The end of the fixed part of a checkpoint. The bitmaps follow.
const CP_HEAD: usize = 192;

const HAS_INLINE_XATTR: u8 = 0x1;
const HAS_INLINE_DATA: u8 = 0x2;
const HAS_INLINE_NAMES: u8 = 0x4;
const HAS_EXTRA: u8 = 0x20;
const ENCRYPTED: u8 = 0x4;
const COMPRESSED: u32 = 0x4;

/// The place of the block addresses in an inode, and of the number of the node at the end of a block.
const ADDRS: usize = 360;
const FOOTER: usize = 24;
/// The size of a name slot and of an entry of a folder.
const SLOT: usize = 8;
const RECORD: usize = 11;
/// A place for a block that has no content yet, and the mark at the start of a compressed cluster.
const NEW: u32 = u32::MAX;
const CLUSTER: u32 = u32::MAX - 1;
const PACKED_HEAD: usize = 24;
const MOST_EXTENTS: usize = 1 << 20;

const UNCLEAN: &str = "The system did not close this F2FS volume correctly. Files that changed just before can be old, or not in the list.";
const HIDDEN: &str = "Some names are encrypted. Conqueror shows a number in the place of each one.";

pub struct F2fs {
    dev: Arc<dyn Dev>,
    layout: Layout,
    bs: u64,
    main: (u64, u64),
    nat: u64,
    nats: u64,
    nat_bitmap: Vec<u8>,
    /// Entries of the node table that are newer than the table: node -> (inode, block).
    journal: HashMap<u32, (u32, u32)>,
    features: u32,
    seed: u32,
    root: u32,
    inodes: u64,
    label: String,
    unclean: bool,
    cache: Cache,
    seen: Mutex<HashSet<u64>>,
    missed: AtomicBool,
    hidden: AtomicBool,
    /// The last cluster that was unpacked: (inode, first block of the cluster).
    unpacked: Mutex<Option<((u64, u64), Arc<Vec<u8>>)>>,
}

#[derive(Clone, Copy)]
struct Packing {
    method: u8,
    /// The blocks of a cluster.
    blocks: usize,
    checksum: bool,
}

struct Inode {
    node: Arc<Vec<u8>>,
    ino: u32,
    mode: u16,
    advise: u8,
    inline: u8,
    size: u64,
    /// The number of words before the first address, and of addresses in the inode.
    extra: usize,
    addrs: usize,
    /// The bytes for a small file or folder in the inode.
    room: usize,
    packing: Option<Packing>,
    created: Option<i64>,
}

fn sane(s: &[u8]) -> bool {
    u32le(s, 0) == MAGIC && (12..=16).contains(&u32le(s, 16)) && u32le(s, 20) == 9 && u32le(s, 96) == 3 && u32le(s, 100) == 1 && u32le(s, 104) == 2
}

/// Only the first superblock counts here: the second one can be there after a format with another file system.
pub fn looks_like(dev: &dyn Dev) -> bool {
    dev.size() >= 1 << 20 && read_bytes(dev, 1024, 512).is_ok_and(|s| sane(&s))
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    Ok(Box::new(F2fs::open(dev)?))
}

impl F2fs {
    fn open(dev: Arc<dyn Dev>) -> Result<F2fs, Fail> {
        let bad = || damaged("the superblock of F2FS is wrong");
        let whole = |s: &Vec<u8>| sane(s) && (u32le(s, 2180) & SB_CHECKSUM == 0 || u32le(s, 32) == 3068 && crc32(MAGIC, &s[..3068]) == u32le(s, 3068));
        let mut s = read_bytes(&*dev, 1024, 3072)?;
        if !whole(&s) {
            // the copy is in the second block, so its place depends on the size of a block
            s = (12..=16).filter_map(|n| read_bytes(&*dev, (1 << n) + 1024, 3072).ok().filter(|s| u32le(s, 16) == n && whole(s))).next().ok_or_else(bad)?;
        }
        let features = u32le(&s, 2180);
        if features & DEVICE_ALIAS != 0 || u8at(&s, 2201 + 68) != 0 {
            return Err(Fail::unsupported("This F2FS volume is on more than one device. Conqueror can read a volume on one device only."));
        }
        if features & !KNOWN != 0 {
            return Err(Fail::unsupported("This F2FS volume uses a feature that Conqueror does not know."));
        }
        let bs = 1u64 << u32le(&s, 16);
        let blocks = u64le(&s, 36);
        let word = |at: usize| u64::from(u32le(&s, at));
        let (cp, nat, main, payload) = (word(76), word(84), word(92), word(1664));
        let (nat_segments, main_segments) = (word(60), word(68));
        let end = main + main_segments * SEGMENT;
        // a block has a number of 32 bits
        if blocks == 0
            || blocks > 1 << 32
            || blocks.checked_mul(bs).is_none_or(|n| n > dev.size())
            || cp == 0
            || cp + 2 * SEGMENT > nat
            || nat_segments == 0
            || nat + nat_segments * SEGMENT > main
            || main_segments == 0
            || end > blocks
            || payload >= SEGMENT - 8
        {
            return Err(bad());
        }
        let mut best: Option<(u64, u64)> = None;
        for start in [cp, cp + SEGMENT] {
            if let Some(v) = checkpoint(&*dev, start, bs) {
                // the number of a checkpoint can wrap
                if best.is_none_or(|b| v.wrapping_sub(b.0) as i64 > 0) {
                    best = Some((v, start));
                }
            }
        }
        let (_, start) = best.ok_or_else(|| damaged("no checkpoint of F2FS is valid"))?;
        let c = read_bytes(&*dev, start * bs, ((1 + payload) * bs) as usize)?;
        let flags = u32le(&c, 132);
        let bitmap = (nat_segments / 2 * SEGMENT / 8) as usize;
        let sit_bitmap = u32le(&c, 156) as usize;
        let from = if flags & CP_LARGE_BITMAP != 0 {
            CP_HEAD + 4
        } else if payload > 0 {
            CP_HEAD
        } else {
            CP_HEAD.saturating_add(sit_bitmap)
        };
        let nat_bitmap = c.get(from..from.saturating_add(bitmap)).filter(|_| u32le(&c, 160) as usize == bitmap).ok_or_else(|| damaged("the checkpoint of F2FS is wrong"))?.to_vec();

        // the journal is in the summary of the first data log: in a compact form, or at the end of a full block
        let (total, first) = (u64::from(u32le(&c, 136)), u64::from(u32le(&c, 140)));
        let (block, at) = if flags & CP_COMPACT != 0 {
            (first, 0)
        } else {
            (total.saturating_sub(if flags & (CP_UMOUNT | CP_FASTBOOT) != 0 { 7 } else { 4 }), if features & 0x1_0000 != 0 { 3584 } else { bs as usize / 8 * 7 })
        };
        if block <= payload || block >= total {
            return Err(damaged("the checkpoint of F2FS is wrong"));
        }
        let sums = read_bytes(&*dev, (start + block) * bs, bs as usize)?;
        let part = if features & 0x1_0000 != 0 { 4096 } else { bs as usize };
        let count = usize::from(u16le(&sums, at));
        if count > (part - 5 - part / 8 * 7 - 2) / 13 {
            return Err(damaged("the journal of F2FS is wrong"));
        }
        let journal = (0..count).map(|i| at + 2 + i * 13).map(|at| (u32le(&sums, at), (u32le(&sums, at + 5), u32le(&sums, at + 9)))).collect();

        let mut label = utf16(&s[124..1148]);
        label.truncate(label.find('\0').unwrap_or(label.len()));
        Ok(F2fs {
            layout: Layout { cluster_size: bs, clusters: blocks, first: 0 },
            bs,
            main: (main, end),
            nat,
            nats: nat_segments / 2 * SEGMENT,
            nat_bitmap,
            journal,
            features,
            seed: crc32(!0, &s[108..124]),
            root: 3,
            inodes: u64::from(u32le(&c, 148)),
            label,
            unclean: flags & CP_UMOUNT == 0 || flags & (CP_ERROR | CP_DISABLED) != 0,
            dev,
            cache: Cache::new(),
            seen: Default::default(),
            missed: AtomicBool::new(false),
            hidden: AtomicBool::new(false),
            unpacked: Default::default(),
        })
    }

    fn valid(&self, block: u32) -> bool {
        (self.main.0..self.main.1).contains(&u64::from(block))
    }

    /// The inode and the block of a node, from the journal or from the table. Each block of the table has two places, and a bit
    /// of the checkpoint tells which one is in use.
    fn place(&self, nid: u32) -> Option<(u32, u32)> {
        let found = match self.journal.get(&nid) {
            Some(j) => *j,
            None => {
                let each = self.bs / 9;
                let n = u64::from(nid) / each;
                if n >= self.nats {
                    return None;
                }
                let second = u8at(&self.nat_bitmap, (n / 8) as usize) >> (7 - n % 8) & 1 != 0;
                let block = self.nat + n / SEGMENT * 2 * SEGMENT + n % SEGMENT + if second { SEGMENT } else { 0 };
                let b = self.cache.get(&*self.dev, block * self.bs, self.bs as usize).ok()?;
                let at = (u64::from(nid) % each * 9) as usize;
                (u32le(&b, at + 1), u32le(&b, at + 5))
            }
        };
        self.valid(found.1).then_some(found)
    }

    /// A node block that belongs to the inode.
    fn node(&self, nid: u32, ino: u32) -> Option<Arc<Vec<u8>>> {
        let (owner, block) = self.place(nid)?;
        if owner != ino {
            return None;
        }
        let b = self.cache.get(&*self.dev, u64::from(block) * self.bs, self.bs as usize).ok()?;
        let end = b.len() - FOOTER;
        (u32le(&b, end) == nid && u32le(&b, end + 4) == ino).then_some(b)
    }

    fn inode(&self, ino: u32) -> Option<Inode> {
        if ino < 3 {
            return None;
        }
        let n = self.node(ino, ino)?;
        let inline = u8at(&n, 3);
        // with this feature, more fields are in the place of the first addresses
        let extra = if inline & HAS_EXTRA != 0 { usize::from(u16le(&n, ADDRS)) } else { 0 };
        if inline & HAS_EXTRA != 0 && (self.features & EXTRA_ATTR == 0 || !(4..=256).contains(&extra) || extra % 4 != 0) {
            return None;
        }
        if self.features & INODE_CHECKSUM != 0 && extra >= 12 {
            let sum = [&n[n.len() - FOOTER + 4..n.len() - FOOTER + 8], &n[68..72], &n[..ADDRS + 8], &[0; 4], &n[ADDRS + 12..]].iter().fold(self.seed, |c, p| crc32(c, p));
            if sum != u32le(&n, ADDRS + 8) {
                return None;
            }
        }
        let flags = u32le(&n, 80);
        let packing = if self.features & COMPRESSION != 0 && flags & COMPRESSED != 0 && extra >= 36 {
            let log = u8at(&n, ADDRS + 33);
            if !(2..=8).contains(&log) {
                return None;
            }
            Some(Packing { method: u8at(&n, ADDRS + 32), blocks: 1 << log, checksum: u16le(&n, ADDRS + 34) & 1 != 0 })
        } else {
            None
        };
        let xattr = if self.features & FLEXIBLE_XATTR != 0 && extra != 0 {
            usize::from(u16le(&n, ADDRS + 2))
        } else if inline & (HAS_INLINE_XATTR | HAS_INLINE_NAMES) != 0 {
            50
        } else {
            0
        };
        let all = (n.len() - ADDRS - 20 - FOOTER) / 4;
        let addrs = all.checked_sub(extra / 4 + xattr).filter(|n| *n > 1)?;
        Some(Inode {
            ino,
            mode: u16le(&n, 0),
            advise: u8at(&n, 2),
            inline,
            size: u64le(&n, 16),
            extra: extra / 4,
            addrs: packing.map_or(addrs, |p| addrs / p.blocks * p.blocks),
            room: (addrs - 1) * 4,
            packing,
            created: (self.features & INODE_CRTIME != 0 && extra >= 24).then(|| u64le(&n, ADDRS + 12) as i64),
            node: n,
        })
    }

    /// The addresses in one direct node.
    fn node_addrs(&self, i: &Inode) -> u64 {
        let n = (self.bs as usize - FOOTER) / 4;
        i.packing.map_or(n, |p| n / p.blocks * p.blocks) as u64
    }

    /// The blocks below one pointer of a node: `depth` 0 is a direct node.
    fn span(&self, i: &Inode, depth: u32) -> u64 {
        self.node_addrs(i) * ((self.bs - FOOTER as u64) / 4).pow(depth)
    }

    /// The five pointers at the end of an inode, with the depth of the tree below each.
    fn pointers(&self, i: &Inode) -> [(u32, u32); 5] {
        let at = i.node.len() - FOOTER - 20;
        [0, 0, 1, 1, 2].map({
            let mut n = 0;
            move |depth| {
                n += 4;
                (u32le(&i.node, at + n - 4), depth)
            }
        })
    }

    /// Gives each node with addresses of a file: (first block of the file, node, place of its first address, count).
    /// False: a node is missing.
    fn nodes(&self, i: &Inode, blocks: u64, f: &mut dyn FnMut(u64, &[u8], usize, usize) -> ControlFlow<bool>) -> bool {
        if let ControlFlow::Break(ok) = f(0, &i.node, ADDRS + i.extra * 4, i.addrs) {
            return ok;
        }
        let mut at = i.addrs as u64;
        let mut seen = HashSet::new();
        for (nid, depth) in self.pointers(i) {
            if at >= blocks {
                break;
            }
            if let ControlFlow::Break(ok) = self.below(i, nid, depth, &mut at, blocks, &mut seen, f) {
                return ok;
            }
        }
        true
    }

    #[allow(clippy::too_many_arguments)]
    fn below(&self, i: &Inode, nid: u32, depth: u32, at: &mut u64, blocks: u64, seen: &mut HashSet<u32>, f: &mut dyn FnMut(u64, &[u8], usize, usize) -> ControlFlow<bool>) -> ControlFlow<bool> {
        if nid == 0 {
            *at += self.span(i, depth);
            return ControlFlow::Continue(());
        }
        // a node has one place in one file, so a second one is a loop
        let Some(n) = self.node(nid, i.ino).filter(|_| seen.insert(nid)) else { return ControlFlow::Break(false) };
        if depth == 0 {
            let count = self.node_addrs(i);
            f(*at, &n, 0, count as usize)?;
            *at += count;
            return ControlFlow::Continue(());
        }
        for p in 0..(n.len() - FOOTER) / 4 {
            if *at >= blocks {
                break;
            }
            self.below(i, u32le(&n, p * 4), depth - 1, at, blocks, seen, f)?;
        }
        ControlFlow::Continue(())
    }

    /// The addresses of a compressed cluster after its mark. None: the cluster is wrong.
    fn cluster(&self, node: &[u8], at: usize, blocks: usize) -> Option<Vec<u32>> {
        let rest: Vec<u32> = (1..blocks).map(|n| u32le(node, at + n * 4)).collect();
        let used = rest.iter().take_while(|a| !matches!(**a, 0 | NEW)).count();
        let good = used > 0 && rest[..used].iter().all(|a| self.valid(*a)) && rest[used..].iter().all(|a| matches!(*a, 0 | NEW));
        good.then(|| rest[..used].to_vec())
    }

    /// The extents of the content, and if they are complete.
    fn extents(&self, i: &Inode) -> (Vec<Extent>, bool) {
        let mut out = Vec::new();
        let blocks = i.size.div_ceil(self.bs);
        let step = i.packing.map_or(1, |p| p.blocks);
        let ok = self.nodes(i, blocks, &mut |first, node, at, count| {
            for n in (0..count).step_by(step) {
                let here = first + n as u64;
                if here >= blocks {
                    return ControlFlow::Break(true);
                }
                if out.len() > MOST_EXTENTS {
                    return ControlFlow::Break(false);
                }
                let mut add = |block: u64, a: u32| push(&mut out, block * self.bs, Some(u64::from(a) * self.bs), self.bs, false);
                if i.packing.is_some() && u32le(node, at + n * 4) == CLUSTER {
                    let Some(list) = self.cluster(node, at + n * 4, step) else { return ControlFlow::Break(false) };
                    for (m, a) in list.into_iter().enumerate() {
                        add(here + m as u64, a);
                    }
                    continue;
                }
                for m in 0..step {
                    match u32le(node, at + (n + m) * 4) {
                        0 | NEW => {}
                        a if self.valid(a) => add(here + m as u64, a),
                        _ => return ControlFlow::Break(false),
                    }
                }
            }
            ControlFlow::Continue(())
        });
        (out, ok)
    }

    /// The node with the address of a block, and the place of the address. Some(None): a hole.
    fn find(&self, i: &Inode, block: u64) -> Option<Option<(Arc<Vec<u8>>, usize)>> {
        if block < i.addrs as u64 {
            return Some(Some((i.node.clone(), ADDRS + (i.extra + block as usize) * 4)));
        }
        let mut rest = block - i.addrs as u64;
        for (mut nid, mut depth) in self.pointers(i) {
            let span = self.span(i, depth);
            if rest >= span {
                rest -= span;
                continue;
            }
            loop {
                if nid == 0 {
                    return Some(None);
                }
                let n = self.node(nid, i.ino)?;
                if depth == 0 {
                    return Some(Some((n, rest as usize * 4)));
                }
                depth -= 1;
                let span = self.span(i, depth);
                nid = u32le(&n, (rest / span) as usize * 4);
                rest %= span;
            }
        }
        Some(None)
    }

    /// The content of a cluster of a compressed file.
    fn unpack(&self, i: &Inode, p: Packing, first: u64) -> Result<Arc<Vec<u8>>, Fail> {
        let key = (u64::from(i.ino), first);
        if let Some((_, d)) = self.unpacked.lock().unwrap_or_else(|p| p.into_inner()).as_ref().filter(|u| u.0 == key) {
            return Ok(d.clone());
        }
        let wrong = || damaged("compressed content is wrong");
        let size = p.blocks * self.bs as usize;
        let mut out = Vec::new();
        if let Some((node, at)) = self.find(i, first).ok_or_else(|| damaged("a part of the file is missing"))? {
            if u32le(&node, at) == CLUSTER {
                if p.method > packed::LZO_RLE {
                    return Err(Fail::unsupported("Conqueror does not know the compression of this file."));
                }
                let mut data = Vec::new();
                for a in self.cluster(&node, at, p.blocks).ok_or_else(wrong)? {
                    data.extend_from_slice(&read_bytes(&*self.dev, u64::from(a) * self.bs, self.bs as usize)?);
                }
                let part = data.get(PACKED_HEAD..PACKED_HEAD.saturating_add(u32le(&data, 0) as usize)).ok_or_else(wrong)?;
                if p.checksum && crc32(MAGIC, part) != u32le(&data, 4) {
                    return Err(wrong());
                }
                out = packed::unpack(p.method, part, size).ok_or_else(wrong)?;
            } else {
                out.resize(size, 0);
                for (n, to) in out.chunks_mut(self.bs as usize).enumerate() {
                    match u32le(&node, at + n * 4) {
                        0 | NEW => {}
                        a if self.valid(a) => to.copy_from_slice(&read_bytes(&*self.dev, u64::from(a) * self.bs, to.len())?),
                        _ => return Err(wrong()),
                    }
                }
            }
        }
        out.resize(size, 0);
        let out = Arc::new(out);
        *self.unpacked.lock().unwrap_or_else(|p| p.into_inner()) = Some((key, out.clone()));
        Ok(out)
    }

    /// The names in a block of a folder, or in the inode of a small folder. False: a name is wrong.
    fn names(&self, b: &[u8], secret: bool, out: &mut Vec<(String, Id)>) -> bool {
        let count = b.len() * 8 / ((RECORD + SLOT) * 8 + 1);
        let texts = b.len() - count * SLOT;
        let records = texts - count * RECORD;
        let mut n = 0;
        while n < count {
            if u8at(b, n / 8) >> (n % 8) & 1 == 0 {
                n += 1;
                continue;
            }
            let at = records + n * RECORD;
            let (ino, len) = (u32le(b, at + 4), usize::from(u16le(b, at + 8)));
            // an entry without a name: the system skips it
            if len == 0 {
                n += 1;
                continue;
            }
            let from = texts + n * SLOT;
            let Some(name) = b.get(from..from + len).filter(|_| len <= 255) else { return false };
            n += len.div_ceil(SLOT);
            if name == b"." || name == b".." {
                continue;
            }
            let text = if secret {
                self.hidden.store(true, Relaxed);
                format!("encrypted name {ino}")
            } else {
                String::from_utf8_lossy(name).into_owned()
            };
            out.push((text, (0, u64::from(ino))));
        }
        true
    }

    fn unseen(&self) {
        self.seen.lock().unwrap_or_else(|p| p.into_inner()).clear();
    }
}

/// The number of a checkpoint. None: it is not complete. Its first and its last block have the same number and a checksum.
fn checkpoint(dev: &dyn Dev, start: u64, bs: u64) -> Option<u64> {
    let read = |block: u64| {
        let b = read_bytes(dev, block * bs, bs as usize).ok()?;
        let at = u32le(&b, 164) as usize;
        if at < CP_HEAD || at > b.len() - 4 {
            return None;
        }
        // the checksum can be before the bitmaps: the bytes after it count too
        let sum = crc32(crc32(MAGIC, &b[..at]), &b[at + 4..]);
        (sum == u32le(&b, at)).then_some(b)
    };
    let first = read(start)?;
    let total = u64::from(u32le(&first, 136));
    if !(3..=SEGMENT).contains(&total) {
        return None;
    }
    let version = u64le(&first, 0);
    (u64le(&read(start + total - 1)?, 0) == version).then_some(version)
}

impl Folders for F2fs {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let mut out = Vec::new();
        let miss = || self.missed.store(true, Relaxed);
        let Some(i) = u32::try_from(folder.1).ok().and_then(|n| self.inode(n)).filter(|i| i.mode & 0xf000 == 0x4000) else {
            miss();
            return Ok(out);
        };
        let secret = i.advise & ENCRYPTED != 0;
        if i.inline & HAS_INLINE_NAMES != 0 {
            let from = ADDRS + (i.extra + 1) * 4;
            if !self.names(&i.node[from..from + i.room], secret, &mut out) {
                miss();
            }
            return Ok(out);
        }
        let (extents, whole) = self.extents(&i);
        if !whole {
            miss();
        }
        for block in extents.iter().flat_map(|x| (0..x.length / self.bs).map(|n| x.offset.unwrap_or(0) + n * self.bs)) {
            // a block belongs to one folder
            if !self.seen.lock().unwrap_or_else(|p| p.into_inner()).insert(block) {
                miss();
                continue;
            }
            if !read_bytes(&*self.dev, block, self.bs as usize).is_ok_and(|b| self.names(&b, secret, &mut out)) {
                miss();
            }
            if out.len() > 1 << 22 {
                return Err(Fail::new("too_large", "A folder has too many files to read."));
            }
        }
        Ok(out)
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let i = self.inode(u32::try_from(id.1).ok()?)?;
        let kind = i.mode & 0xf000;
        if !matches!(kind, 0x1000 | 0x2000 | 0x4000 | 0x6000 | 0x8000 | 0xa000 | 0xc000) {
            return None;
        }
        let time = |at: usize| Some(u64le(&i.node, at) as i64);
        let mut e = Entry {
            id: id.1,
            mark: id.0,
            created: i.created,
            modified: time(48),
            accessed: time(32),
            attributes: u32::from(i.mode),
            folder: kind == 0x4000,
            link: kind == 0xa000,
            other: !matches!(kind, 0x4000 | 0x8000 | 0xa000),
            encrypted: i.advise & ENCRYPTED != 0,
            ..Default::default()
        };
        if kind != 0x8000 {
            return Some(e);
        }
        e.size = i.size.min(1 << 62);
        e.valid = e.size;
        if i.inline & HAS_INLINE_DATA != 0 {
            e.resident = true;
            e.broken = i.size > i.room as u64;
            return Some(e);
        }
        e.compressed = i.packing.is_some();
        let (extents, ok) = self.extents(&i);
        e.extents = extents;
        // the tree of nodes has an end
        let most = i.addrs as u64 + self.pointers(&i).iter().map(|p| self.span(&i, p.1)).sum::<u64>();
        e.broken = !ok || i.size.div_ceil(self.bs) > most;
        Some(e)
    }
}

impl FileSystem for F2fs {
    fn kind(&self) -> Kind {
        Kind::F2fs
    }
    fn layout(&self) -> Layout {
        self.layout
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of F2FS."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.unseen();
        tree::walk(self, (0, u64::from(self.root)), what, false, self.inodes, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.unseen();
        tree::walk(self, (0, u64::from(self.root)), Walk::default(), true, self.inodes, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        if entry.encrypted {
            return Err(Fail::unsupported("The file is encrypted."));
        }
        // zeros in the place of a missing extent would look like the content
        let missing = || damaged("a part of the file is missing");
        if entry.broken {
            return Err(missing());
        }
        if !entry.resident && !entry.compressed {
            return read_extents(&*self.dev, entry, offset, buf);
        }
        if offset >= entry.size || buf.is_empty() {
            return Ok(0);
        }
        let i = u32::try_from(entry.id).ok().and_then(|n| self.inode(n)).filter(|i| i.size.min(1 << 62) == entry.size).ok_or_else(missing)?;
        let n = (entry.size - offset).min(buf.len() as u64) as usize;
        if entry.resident {
            let from = ADDRS + (i.extra + 1) * 4;
            let part = i.node[from..from + i.room].get(offset as usize..offset as usize + n).filter(|_| i.inline & HAS_INLINE_DATA != 0).ok_or_else(missing)?;
            buf[..n].copy_from_slice(part);
            return Ok(n);
        }
        let p = i.packing.ok_or_else(missing)?;
        let size = p.blocks as u64 * self.bs;
        let mut done = 0;
        while done < n {
            let at = offset + done as u64;
            let data = self.unpack(&i, p, at / size * p.blocks as u64)?;
            let part = &data[(at % size) as usize..];
            let take = part.len().min(n - done);
            buf[done..done + take].copy_from_slice(&part[..take]);
            done += take;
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
        if self.unclean {
            return Some(UNCLEAN);
        }
        self.hidden.load(Relaxed).then_some(HIDDEN)
    }
    fn label(&self) -> String {
        self.label.clone()
    }
}
