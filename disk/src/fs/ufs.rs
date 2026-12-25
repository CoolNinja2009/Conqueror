//! UFS (the Fast File System of BSD): UFS1 and UFS2 in both byte orders, from 4.2BSD, SunOS, Solaris, NeXTSTEP, Mac OS X, FreeBSD, NetBSD
//! and OpenBSD, with folders in the old form (without a type byte) and in the form of 4.4BSD.
//!
//! The reader does not read the log of Solaris or NetBSD or the journal of the soft updates of FreeBSD, and the note tells it when
//! changes can be missing. It refuses HFS of HP-UX and the Solaris volumes above 1 TB (multiterabyte), and the content of snapshots and of files
//! that Solaris compressed. It does not read extended attributes, and it does not check the checksums of FreeBSD.
//! The file system must start at the start of the partition: the reader does not look for the partitions of a BSD disk label or a Solaris label.
use std::collections::HashSet;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::tree::{self, Folders, Id};
use super::*;

/// The places of the superblock, in the order of FreeBSD. A new UFS2 does not remove an old UFS1 superblock.
const PLACES: [u64; 4] = [65536, 8192, 0, 262_144];
const MAGIC1: u32 = 0x01_1954;
const MAGIC2: u32 = 0x1954_0119;
/// UFS2 of NetBSD 10 with extended attributes. The format is the same.
const MAGIC2_EA: u32 = 0x1901_2038;
/// An interrupted `newfs`.
const MAGIC_BAD: u32 = 0x1996_0408;
const MAGIC_MTB: u32 = 0xde_cade;
const MAGIC_HP: [u32; 3] = [0x09_5014, 0x19_5612, 0x0523_1994];
const SUN_OKAY: u32 = 0x7c26_9d38;
const ROOT: u64 = 2;
const DIRECT: u64 = 12;
/// A folder has blocks of 512 bytes, or of 1024 bytes on NeXT and Mac OS X. No name crosses their end.
const FOLDER_BLOCK: usize = 1024;
/// Flags of an inode of BSD, and flags of an inode of Solaris in the same place.
const SNAPSHOT: u32 = 0x20_0000;
const SUN_RESERVED: u32 = 2;
const SUN_COMPRESSED: u32 = 4;
const MOST_EXTENTS: usize = 1 << 20;
const MOST_FOLDER: u64 = 1 << 31;

const UNCLEAN: &str = "This UFS volume is in use, or the last system did not close it correctly. The newest changes can be missing.";
const UNCLEAN_MISSED: &str = "This UFS volume is in use, or the last system did not close it correctly. Some files are not in the list, and the newest changes can be missing.";
const LOG: &str = "The log of this UFS volume can have changes that Conqueror does not read. The newest changes can be missing.";
const LOG_MISSED: &str = "The log of this UFS volume can have changes that Conqueror does not read. Some files are not in the list, and the newest changes can be missing.";

/// The byte order of the volume.
#[derive(Clone, Copy, PartialEq)]
struct Order {
    big: bool,
}
impl Order {
    fn n16(self, b: &[u8], at: usize) -> u16 {
        if self.big { u16be(b, at) } else { u16le(b, at) }
    }
    fn n32(self, b: &[u8], at: usize) -> u32 {
        if self.big { u32be(b, at) } else { u32le(b, at) }
    }
    fn n64(self, b: &[u8], at: usize) -> u64 {
        if self.big { u64be(b, at) } else { u64le(b, at) }
    }
}

#[derive(Clone, Copy, PartialEq)]
enum State {
    Clean,
    Unclean,
    Log,
}

#[derive(Clone)]
struct Super {
    order: Order,
    /// UFS2: 64-bit block numbers, and inodes of 256 bytes.
    two: bool,
    /// Solaris, SunOS or SVR4.
    sun: bool,
    refuse: Option<&'static str>,
    /// Bytes of a block and of a fragment, and the fragments of a block. A block number counts fragments.
    bs: u64,
    fs: u64,
    frag: u64,
    size: u64,
    groups: u64,
    group: u64,
    /// The first fragment of the inodes in a group, and the inodes of a group.
    first_inode: u64,
    inodes: u64,
    shift: u64,
    mask: u64,
    state: State,
    label: String,
}

fn superblock(dev: &dyn Dev, at: u64) -> Option<Super> {
    if dev.size() < at + 8192 {
        return None;
    }
    let s = read_bytes(dev, at, 1536).ok()?;
    let known = |m: u32| [MAGIC1, MAGIC2, MAGIC2_EA, MAGIC_BAD, MAGIC_MTB].contains(&m) || MAGIC_HP.contains(&m);
    let o = [false, true].map(|big| Order { big }).into_iter().find(|o| known(o.n32(&s, 1372)))?;
    let magic = o.n32(&s, 1372);
    let n = |at: usize| u64::from(o.n32(&s, at));
    let two = magic == MAGIC2 || magic == MAGIC2_EA;
    // the copies of the superblock are the same as the first one, except for their place
    let updated = s[211] & 0x80 != 0;
    let place = o.n64(&s, 1000);
    if !match at {
        8192 => !two || place == at,
        65536 if two => place == at || !updated,
        0 => place == at,
        _ => updated && place == at,
    } {
        return None;
    }
    let (bs, fs, frag) = (n(48), n(52), n(56));
    let inode = if two { 256 } else { 128 };
    let per_fragment = fs / inode;
    let (first, group, inodes, groups) = (n(16), n(188), n(184), n(44));
    let size = if two { o.n64(&s, 1080) } else { n(36) };
    let log2 = |v: u64, at: usize| v.is_power_of_two() && n(at) == u64::from(v.trailing_zeros());
    if !(4096..=65536).contains(&bs)
        || !(512..=bs).contains(&fs)
        || !log2(bs, 80)
        || !log2(fs, 84)
        || bs / fs != frag
        || frag > 8
        || n(116) != bs / if two { 8 } else { 4 }
        || n(120) != bs / inode
        || !(n(8) < n(12) && n(12) < first && first < n(20) && n(20) <= group)
        || inodes == 0
        || first + inodes.div_ceil(per_fragment) > n(20)
        || groups == 0
        || size == 0
        || size > 1 << 52
        || (groups - 1) * group >= size
    {
        return None;
    }
    // Solaris and SunOS write the state together with the time. Its place depends on the byte order, and SunOS 4 has it at the start.
    let sun = !two && [if o.big { 1336 } else { 132 }, 0].iter().any(|at| o.n32(&s, *at).wrapping_add(o.n32(&s, 32)) == SUN_OKAY);
    let flags = if two || updated { o.n32(&s, 1312) } else { u32::from(s[211]) };
    let state = match (sun, s[209]) {
        (true, 1 | 2) => State::Clean,
        // the log has nothing that is not on its place
        (true, 0xfd) if n(4) == 1 => State::Clean,
        (true, 0xfd) => State::Log,
        // the last mount was not clean, or the volume needs a check
        (false, 1) if flags & 5 == 0 => State::Clean,
        _ => State::Unclean,
    };
    let label = &s[680..712];
    let label = &label[..label.iter().position(|c| *c == 0).unwrap_or(0)];
    let label = if two || updated { text(label) } else { String::new() };
    Some(Super {
        order: o,
        two,
        sun,
        refuse: match magic {
            MAGIC_BAD => Some("The setup of this UFS volume did not end. Conqueror cannot read it."),
            MAGIC_MTB => Some("This is a Solaris UFS volume of the multiterabyte type. Conqueror cannot read it."),
            m if MAGIC_HP.contains(&m) => Some("This is an HFS volume of HP-UX. Conqueror cannot read it."),
            _ => None,
        },
        bs,
        fs,
        frag,
        size,
        groups,
        group,
        first_inode: first,
        inodes,
        shift: if two { 0 } else { n(24) },
        mask: n(28),
        state,
        label: if label.chars().any(char::is_control) { String::new() } else { label },
    })
}

/// UTF-8, or Latin-1 when it is not UTF-8.
fn text(b: &[u8]) -> String {
    std::str::from_utf8(b).map_or_else(|_| b.iter().map(|c| char::from(*c)).collect(), String::from)
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    PLACES.iter().any(|at| superblock(dev, *at).is_some())
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    let mut fail = damaged("the superblock of UFS is wrong");
    for s in PLACES.iter().filter_map(|at| superblock(&*dev, *at)) {
        // a refusal stays, but an older superblock can still be the right one
        if let Some(text) = s.refuse {
            fail = Fail::unsupported(text);
            continue;
        }
        if s.size.checked_mul(s.fs).is_none_or(|n| n > dev.size()) {
            fail = damaged("the UFS volume is larger than its partition");
            continue;
        }
        let mut f = Ufs { dev: dev.clone(), s, old: false, cache: Cache::new(), seen: Default::default(), missed: AtomicBool::new(false) };
        match f.old_folders() {
            Some(old) => {
                f.old = old;
                return Ok(Box::new(f));
            }
            None => fail = damaged("the first folder of UFS is wrong"),
        }
    }
    Err(fail)
}

pub struct Ufs {
    dev: Arc<dyn Dev>,
    s: Super,
    /// The folders have no type byte. The length of a name has 16 bits.
    old: bool,
    cache: Cache,
    /// The blocks of folders that the walk in work read, so a damaged folder cannot make it read one again and again.
    seen: Mutex<HashSet<u64>>,
    missed: AtomicBool,
}

/// The blocks of one file during the read of its tree.
struct Blocks<'a> {
    /// The next block of the file, and the number of its blocks.
    at: u64,
    count: u64,
    size: u64,
    reserved: bool,
    seen: HashSet<u64>,
    out: &'a mut Vec<Extent>,
}

impl Ufs {
    fn inode(&self, ino: u64) -> Option<Vec<u8>> {
        let s = &self.s;
        let (group, n) = (ino / s.inodes, ino % s.inodes);
        if ino < ROOT || group >= s.groups {
            return None;
        }
        // old volumes turn the start of each group a bit, so the copies of the superblock are not on one disk side
        let start = (group * s.group).checked_add(s.shift * (group & !s.mask & 0xffff_ffff))?;
        let size = if s.two { 256 } else { 128 };
        let in_block = s.bs / size;
        let block = start.checked_add(s.first_inode + n / in_block * s.frag)?;
        let data = self.cache.get(&*self.dev, self.place(block, s.frag)?, s.bs as usize).ok()?;
        let at = (n % in_block * size) as usize;
        let i = data.get(at..at + size as usize)?;
        // the type 0 is a free inode
        (s.order.n16(i, 0) & 0xf000 != 0 && s.order.n16(i, 2) != 0).then(|| i.to_vec())
    }

    /// The place of `count` fragments from `block`.
    fn place(&self, block: u64, count: u64) -> Option<u64> {
        (block > 0 && block.checked_add(count)? <= self.s.size).then(|| block * self.s.fs)
    }

    fn pointer(&self, b: &[u8], at: usize) -> i64 {
        if self.s.two { self.s.order.n64(b, at) as i64 } else { i64::from(self.s.order.n32(b, at) as i32) }
    }

    fn flags(&self, inode: &[u8]) -> u32 {
        self.s.order.n32(inode, if self.s.two { 88 } else { 100 })
    }

    /// Why the reader cannot give the content of a file.
    fn strange(&self, inode: &[u8]) -> Option<&'static str> {
        let flags = self.flags(inode);
        if self.s.sun && flags & SUN_COMPRESSED != 0 {
            Some("Solaris compressed this file. Conqueror cannot read it.")
        } else if !self.s.sun && flags & SNAPSHOT != 0 {
            Some("This file is a snapshot of the volume. Conqueror cannot read it.")
        } else {
            None
        }
    }

    /// The blocks below one block number. `depth` 0: it is a block of the file. False: a part is missing.
    fn tree(&self, pointer: i64, depth: u32, b: &mut Blocks) -> bool {
        let per_block = self.s.bs / if self.s.two { 8 } else { 4 };
        if pointer == 0 {
            b.at += per_block.pow(depth);
            return true;
        }
        if depth == 0 {
            let from = b.at * self.s.bs;
            // the last block of a small file can be a part of a block
            let need = (b.size - from).min(self.s.bs).div_ceil(self.s.fs);
            // Solaris: a negative number is a block that is reserved and not written
            let unwritten = pointer < 0 && b.reserved;
            if pointer < 0 && !unwritten || b.out.len() >= MOST_EXTENTS {
                return false;
            }
            let Some(at) = self.place(pointer.unsigned_abs(), need) else { return false };
            push(b.out, from, Some(at), need * self.s.fs, unwritten);
            b.at += 1;
            return true;
        }
        let Some(at) = u64::try_from(pointer).ok().and_then(|p| self.place(p, self.s.frag)) else { return false };
        if !b.seen.insert(at) {
            return false;
        }
        let Ok(data) = self.cache.get(&*self.dev, at, self.s.bs as usize) else { return false };
        for n in 0..per_block as usize {
            if b.at >= b.count {
                break;
            }
            if !self.tree(self.pointer(&data, n * (self.s.bs / per_block) as usize), depth - 1, b) {
                return false;
            }
        }
        true
    }

    fn size(&self, inode: &[u8]) -> u64 {
        self.s.order.n64(inode, if self.s.two { 16 } else { 8 })
    }

    /// The extents of a file or a folder. False in the second value: a part is missing.
    fn extents(&self, inode: &[u8]) -> (Vec<Extent>, bool) {
        let size = self.size(inode);
        let mut out = Vec::new();
        if size > 1 << 62 {
            return (out, false);
        }
        let mut b = Blocks { at: 0, count: size.div_ceil(self.s.bs), size, reserved: self.s.sun && self.flags(inode) & SUN_RESERVED != 0, seen: HashSet::new(), out: &mut out };
        let (first, wide) = if self.s.two { (112, 8) } else { (40, 4) };
        for n in 0..DIRECT as usize + 3 {
            if b.at >= b.count {
                break;
            }
            let depth = (n as u64).saturating_sub(DIRECT - 1) as u32;
            if !self.tree(self.pointer(inode, first + n * wide), depth, &mut b) {
                return (out, false);
            }
        }
        // the file is too large for three trees of blocks
        let whole = b.at >= b.count;
        (out, whole)
    }

    /// The form of the folders, from the first name of the first folder. None: that folder is wrong.
    fn old_folders(&self) -> Option<bool> {
        let i = self.inode(ROOT).filter(|i| self.s.order.n16(i, 0) & 0xf000 == 0x4000)?;
        let first = self.extents(&i).0.first().and_then(|x| x.offset)?;
        let b = read_bytes(&*self.dev, first, 16).ok()?;
        // with big-endian numbers, the length of a name is in the same byte in both forms
        Some(!self.s.order.big && b[6..10] == [1, 0, b'.', 0])
    }

    /// The names in one block of a folder. False: the records do not end at the end of the block.
    fn records(&self, b: &[u8], out: &mut Vec<(String, Id)>) -> bool {
        let mut at = 0;
        while at < b.len() {
            let r = &b[at..];
            let len = usize::from(self.s.order.n16(r, 4));
            if len < 8 || len % 4 != 0 || len > r.len() {
                return false;
            }
            let ino = u64::from(self.s.order.n32(r, 0));
            let (name, kind) = if self.old { (usize::from(u16le(r, 6)), 0) } else { (usize::from(r[7]), r[6]) };
            // the inode 1 and the type 14 are a mark of a removed name in a layer below
            if ino > 1 && kind != 14 {
                let Some(name) = r[..len].get(8..8 + name).filter(|n| !n.is_empty() && n.len() < 256 && !n.contains(&0)) else { return false };
                out.push((text(name), (0, ino)));
            }
            at += len;
        }
        true
    }
}

impl Folders for Ufs {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let mut out = Vec::new();
        let miss = || self.missed.store(true, Relaxed);
        let Some(i) = self.inode(folder.1).filter(|i| self.s.order.n16(i, 0) & 0xf000 == 0x4000 && self.size(i) <= MOST_FOLDER) else {
            miss();
            return Ok(out);
        };
        let size = self.size(&i);
        let (extents, mut whole) = self.extents(&i);
        let mut end = 0;
        for x in &extents {
            // a folder has no holes
            whole &= x.file_offset == end && !x.unwritten;
            end = x.file_offset + x.length;
            let Some(from) = x.offset.filter(|_| !x.unwritten) else { continue };
            let length = x.length.min(size.saturating_sub(x.file_offset));
            for at in (0..length).step_by(self.s.bs as usize) {
                if !self.seen.lock().unwrap_or_else(|p| p.into_inner()).insert(from + at) {
                    whole = false;
                    continue;
                }
                let Ok(data) = read_bytes(&*self.dev, from + at, (length - at).min(self.s.bs) as usize) else {
                    whole = false;
                    continue;
                };
                for part in data.chunks(FOLDER_BLOCK) {
                    let before = out.len();
                    if self.records(part, &mut out) {
                        continue;
                    }
                    // the block is damaged: its second half can be good
                    out.truncate(before);
                    for half in part.chunks(FOLDER_BLOCK / 2) {
                        whole &= self.records(half, &mut out);
                    }
                }
                if out.len() > 1 << 22 {
                    return Err(Fail::new("too_large", "A folder has too many files to read."));
                }
            }
        }
        if !whole || end < size {
            miss();
        }
        Ok(out)
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let i = self.inode(id.1)?;
        let o = self.s.order;
        let mode = o.n16(&i, 0);
        let kind = mode & 0xf000;
        let time = |old: usize, new: usize| Some(if self.s.two { o.n64(&i, new) as i64 } else { i64::from(o.n32(&i, old) as i32) });
        let mut e = Entry {
            id: id.1,
            mark: id.0,
            accessed: time(16, 32),
            modified: time(24, 40),
            created: if self.s.two { time(0, 56) } else { None },
            attributes: u32::from(mode),
            folder: kind == 0x4000,
            link: kind == 0xa000,
            other: !matches!(kind, 0x4000 | 0x8000 | 0xa000),
            ..Default::default()
        };
        if kind != 0x8000 {
            return Some(e);
        }
        e.size = self.size(&i).min(1 << 62);
        e.valid = e.size;
        if self.strange(&i).is_some() {
            e.compressed = self.s.sun;
            e.broken = true;
            return Some(e);
        }
        let (extents, whole) = self.extents(&i);
        e.extents = extents;
        e.broken = !whole;
        Some(e)
    }
}

impl FileSystem for Ufs {
    fn kind(&self) -> Kind {
        if self.s.two { Kind::Ufs2 } else { Kind::Ufs1 }
    }
    fn layout(&self) -> Layout {
        Layout { cluster_size: self.s.fs, clusters: self.s.size, first: 0 }
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of UFS."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.seen.lock().unwrap_or_else(|p| p.into_inner()).clear();
        tree::walk(self, (0, ROOT), what, false, self.s.groups * self.s.inodes, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.seen.lock().unwrap_or_else(|p| p.into_inner()).clear();
        tree::walk(self, (0, ROOT), Walk::default(), true, self.s.groups * self.s.inodes, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        // zeros in the place of a missing block would look like the content
        if entry.broken {
            return Err(self.inode(entry.id).and_then(|i| self.strange(&i)).map_or_else(|| damaged("a part of the file is missing"), Fail::unsupported));
        }
        read_extents(&*self.dev, entry, offset, buf)
    }
    fn clean(&self) -> bool {
        false
    }
    fn note(&self) -> Option<&'static str> {
        match (self.s.state, self.missed.load(Relaxed)) {
            (State::Clean, missed) => missed.then_some(tree::MISSED),
            (State::Unclean, false) => Some(UNCLEAN),
            (State::Unclean, true) => Some(UNCLEAN_MISSED),
            (State::Log, false) => Some(LOG),
            (State::Log, true) => Some(LOG_MISSED),
        }
    }
    fn label(&self) -> String {
        self.s.label.clone()
    }
}
