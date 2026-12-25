//! EROFS, the read-only file system of Android and of container images. All numbers on the disk are little-endian.
//!
//! It reads compact and extended inodes, plain files, files with an inline end, files in chunks and compressed files: LZ4, MicroLZMA,
//! DEFLATE and ZSTD with full and compact indexes, extent records, large clusters, an inline compressed end, fragments in the packed
//! file, and metadata in the metadata box.
//! It does not read data on other devices, and no extended attributes.
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::tree::{self, Folders, Id};
use super::*;

#[path = "erofs_unpack.rs"]
pub(super) mod unpack;
use unpack::{Blocks, End};

const SUPER: u64 = 1024;
const MAGIC: u32 = 0xE0F5_E1E2;
const CHECKSUM: u32 = 1;
const ZERO_PADDING: u32 = 0x1;
const CONFIGS: u32 = 0x2;
const DEVICES: u32 = 0x8;
const FRAGMENTS: u32 = 0x20;
const WIDE: u32 = 0x80;
const METABOX: u32 = 0x100;
const KNOWN: u32 = 0x1ff;
/// The number of an inode with this bit is in the metadata box.
const BOXED: u64 = 1 << 63;

// the layouts of the content
const FLAT: u8 = 0;
const FULL: u8 = 1;
const INLINE: u8 = 2;
const COMPACT: u8 = 3;
const CHUNKS: u8 = 4;

// the flags of a compressed file
const TWO_BYTES: u16 = 0x1;
const EXTENTS: u16 = 0x1;
const LARGE_1: u16 = 0x2;
const LARGE_2: u16 = 0x4;
const INLINE_END: u16 = 0x8;
const INTERLACED: u16 = 0x10;
const FRAGMENT: u16 = 0x20;

// the kinds of an index
const PLAIN: u8 = 0;
const HEAD_1: u8 = 1;
const INSIDE: u8 = 2;
/// The first index after a head has the number of its blocks.
const COUNT: u32 = 1 << 11;

const MOST_PACKED: u64 = 1 << 20;
const MOST_UNPACKED: u64 = 12 << 20;
/// One part of the map of a file: the starts in this number of indexes. So a large file needs no more memory than a small one.
const PART: u64 = 1 << 16;
/// The most pieces of a file with chunks or records, whose table is read as a whole.
const MOST_PIECES: usize = 1 << 19;
/// The most bytes for the names of one folder.
const MOST_NAMES: usize = 48 << 20;

/// The number of an inode and of a part, and its pieces.
type Maps = Vec<((u64, u64), Arc<Vec<Piece>>)>;

pub struct Erofs {
    dev: Arc<dyn Dev>,
    layout: Layout,
    bits: u32,
    bs: u64,
    meta: u64,
    root: u64,
    packed: Option<u64>,
    metabox: Option<u64>,
    padding: bool,
    /// The first block of each other device that is also in this one, and the mask of their numbers.
    devices: Vec<u64>,
    device_mask: u16,
    epoch: i64,
    inodes: u64,
    label: String,
    cache: Cache,
    /// The places of the last files that a read used: `MOST_PIECES` in all.
    maps: Mutex<Maps>,
    unpacked: Blocks<Packed>,
    missed: AtomicBool,
}

struct Inode {
    nid: u64,
    mode: u16,
    size: u64,
    layout: u8,
    /// The first block. None: the file has no blocks.
    start: Option<u64>,
    chunk: u16,
    modified: i64,
    /// The place after the inode and its attributes, in the metadata of the inode.
    end: u64,
}
impl Inode {
    fn boxed(&self) -> bool {
        self.nid & BOXED != 0
    }
}

#[derive(Clone, Copy, PartialEq, Debug)]
enum Method {
    Lz4,
    Lzma,
    Deflate,
    Zstd,
}
fn method(n: u32) -> Result<Method, Fail> {
    Ok(match n {
        0 => Method::Lz4,
        1 => Method::Lzma,
        2 => Method::Deflate,
        3 => Method::Zstd,
        _ => return Err(Fail::unsupported("The file uses a compression that Conqueror does not know.")),
    })
}

#[derive(Clone, Copy, PartialEq, Debug)]
struct Packed {
    boxed: bool,
    at: u64,
    length: u64,
    /// The bytes of the content.
    size: u64,
    method: Method,
    end: End,
}

#[derive(Clone, Copy, Debug)]
enum Place {
    Disk(u64),
    /// In the metadata box.
    Boxed(u64),
    Zeros,
    Packed(Packed),
    /// In the packed file.
    Fragment(u64),
}

/// A range of the content of a file.
#[derive(Clone, Copy, Debug)]
struct Piece {
    at: u64,
    length: u64,
    place: Place,
}

/// The first index of a compressed cluster.
struct Head {
    at: u64,
    /// The number of the index.
    index: u64,
    kind: u8,
    block: u64,
    blocks: Option<u32>,
    /// The next index is inside this cluster.
    followed: bool,
    hole: bool,
    part: bool,
}

fn bad_map() -> Fail {
    damaged("the map of a compressed file is wrong")
}
fn too_large() -> Fail {
    Fail::new("too_large", "The file is too large to read.")
}

/// CRC-32C without the last inversion, as EROFS has it.
fn crc32c(crc: u32, data: &[u8]) -> u32 {
    data.iter().fold(crc, |c, b| (0..8).fold(c ^ u32::from(*b), |c, _| if c & 1 != 0 { c >> 1 ^ 0x82F6_3B78 } else { c >> 1 }))
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    dev.size() >= SUPER + 128 && read_bytes(dev, SUPER, 128).is_ok_and(|s| u32le(&s, 0) == MAGIC && (9..=16).contains(&s[12]))
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    Ok(Box::new(Erofs::open(dev)?))
}

impl Erofs {
    pub fn open(dev: Arc<dyn Dev>) -> Result<Erofs, Fail> {
        let bad = || damaged("the superblock of EROFS is wrong");
        let head = read_bytes(&*dev, SUPER, 128)?;
        let bits = u32::from(head[12]);
        if u32le(&head, 0) != MAGIC || !(9..=16).contains(&bits) {
            return Err(bad());
        }
        let bs = 1u64 << bits;
        let incompat = u32le(&head, 80);
        if incompat & !KNOWN != 0 || head[90] != 0 {
            return Err(Fail::unsupported("This EROFS volume uses a feature that Conqueror does not know."));
        }
        if u32le(&head, 8) & CHECKSUM != 0 {
            // the checksum is for the rest of the block, or for a whole small block
            let length = if bs > SUPER { bs - SUPER } else { bs };
            let block = read_bytes(&*dev, SUPER, length as usize).map_err(|_| bad())?;
            if crc32c(0x5045_B54A, &block[8..]) != u32le(&block, 4) {
                return Err(damaged("the checksum of the superblock is wrong"));
            }
        }
        // the volume tells its methods only with this flag
        if incompat & CONFIGS != 0 && u16le(&head, 84) & !0xf != 0 {
            return Err(Fail::unsupported("This EROFS volume uses a compression that Conqueror does not know."));
        }
        let more = 128 + usize::from(head[13]) * 16;
        let head = if more > 128 { read_bytes(&*dev, SUPER, more).map_err(|_| bad())? } else { head };
        let wide = incompat & WIDE != 0;
        let mut blocks = u64::from(u32le(&head, 36));
        let mut root = u64::from(u16le(&head, 14));
        if wide && u64le(&head, 112) != 0 {
            root = u64le(&head, 112);
            blocks |= u64::from(u16le(&head, 14)) << 32;
        }
        let mut devices = Vec::new();
        let others = if incompat & DEVICES != 0 { u16le(&head, 86) } else { 0 };
        for i in 0..u64::from(others) {
            let slot = read_bytes(&*dev, (u64::from(u16le(&head, 88)) + i) * 128, 128).map_err(|_| bad())?;
            let high = |at: usize| if wide { u64::from(u16le(&slot, at)) << 32 } else { 0 };
            let (count, first) = (u64::from(u32le(&slot, 64)) | high(72), u64::from(u32le(&slot, 68)) | high(74));
            // an image can hold the data of all its devices one after the other
            if count > 0 && (first == 0 || first.checked_add(count).and_then(|n| n.checked_mul(bs)).is_none_or(|n| n > dev.size())) {
                return Err(Fail::unsupported("This EROFS volume has its files on more than one device. Conqueror can read volumes on one device only."));
            }
            devices.push(first);
        }
        let metabox = if incompat & METABOX != 0 { Some(u64le(&head, 128)) } else { None };
        if metabox.is_some_and(|n| more <= 128 || n & BOXED != 0) {
            return Err(bad());
        }
        let name = &head[64..80];
        let f = Erofs {
            layout: Layout { cluster_size: bs, clusters: blocks.min(dev.size() / bs), first: 0 },
            bits,
            bs,
            meta: u64::from(u32le(&head, 40)) * bs,
            root,
            packed: Some(u64le(&head, 96)).filter(|n| incompat & FRAGMENTS != 0 && *n != 0),
            metabox,
            padding: incompat & ZERO_PADDING != 0,
            device_mask: (u32::from(others) + 1).next_power_of_two().wrapping_sub(1) as u16,
            devices,
            epoch: u64le(&head, 24) as i64,
            inodes: u64le(&head, 16).min(1 << 40),
            label: String::from_utf8_lossy(&name[..name.iter().position(|c| *c == 0).unwrap_or(16)]).into_owned(),
            dev,
            cache: Cache::new(),
            maps: Default::default(),
            unpacked: Blocks::new(),
            missed: AtomicBool::new(false),
        };
        if !f.inode(f.root).is_ok_and(|i| i.mode & 0xf000 == 0x4000) {
            return Err(damaged("the top folder can't be read"));
        }
        Ok(f)
    }

    /// Bytes of the metadata: on the device or in the metadata box.
    fn metadata(&self, boxed: bool, at: u64, length: usize) -> Result<Vec<u8>, Fail> {
        if boxed {
            let holder = self.inode(self.metabox.ok_or_else(|| damaged("the metadata box is not there"))?)?;
            let mut out = Vec::new();
            if at.checked_add(length as u64).is_none_or(|end| end > holder.size) {
                return Err(damaged("a place is outside the metadata box"));
            }
            out.resize(length, 0);
            self.read(&holder, at, &mut out)?;
            return Ok(out);
        }
        let inside = (at % self.bs) as usize;
        let block = at - inside as u64;
        if inside + length > self.bs as usize || block.checked_add(self.bs).is_none_or(|end| end > self.dev.size()) {
            return Ok(read_bytes(&*self.dev, at, length)?);
        }
        Ok(self.cache.get(&*self.dev, block, self.bs as usize)?[inside..inside + length].to_vec())
    }

    fn inode(&self, nid: u64) -> Result<Inode, Fail> {
        let bad = || damaged("an inode is wrong");
        let boxed = self.metabox.is_some() && nid & BOXED != 0;
        let at = (if boxed { nid & !BOXED } else { nid }).checked_mul(32).and_then(|n| n.checked_add(if boxed { 0 } else { self.meta })).ok_or_else(bad)?;
        let mut i = self.metadata(boxed, at, 32)?;
        let format = u16le(&i, 0);
        let layout = (format >> 1 & 7) as u8;
        if format & !0x1f != 0 || layout > CHUNKS {
            return Err(Fail::unsupported("The file uses a layout that Conqueror does not know."));
        }
        let long = format & 1 != 0;
        if long {
            i.extend(self.metadata(boxed, at.checked_add(32).ok_or_else(bad)?, 32)?);
        }
        let mode = u16le(&i, 4);
        let kind = mode & 0xf000;
        let low = u64::from(u32le(&i, 16));
        let high = u64::from(u16le(&i, 6)) << 32;
        // a compact inode has the high bits only in the place of a link count that is 1
        let (size, start, mask) = if long {
            (u64le(&i, 8), low | high, (1 << 48) - 1)
        } else if kind != 0x4000 && format & 0x10 != 0 {
            (u64::from(u32le(&i, 8)), low | high, (1 << 48) - 1)
        } else {
            (u64::from(u32le(&i, 8)), low, (1u64 << 32) - 1)
        };
        if size > i64::MAX as u64 || !matches!(kind, 0x1000 | 0x2000 | 0x4000 | 0x6000 | 0x8000 | 0xa000 | 0xc000) {
            return Err(bad());
        }
        let attributes = match u64::from(u16le(&i, 2)) {
            0 => 0,
            n => 12 + (n - 1) * 4,
        };
        Ok(Inode {
            nid,
            mode,
            size,
            layout,
            start: (start & mask != mask).then_some(start),
            chunk: u16le(&i, 16),
            modified: if long { u64le(&i, 32) as i64 } else { self.epoch.saturating_add(i64::from(u32le(&i, 12))) },
            end: at.checked_add(i.len() as u64 + attributes).ok_or_else(bad)?,
        })
    }

    /// A range of the device, after a check that it is there.
    fn disk(&self, at: Option<u64>, length: u64) -> Result<Place, Fail> {
        let at = at.filter(|at| at.checked_add(length).is_some_and(|end| end <= self.dev.size()));
        at.map(Place::Disk).ok_or_else(|| damaged("the content of a file is outside the volume"))
    }
    fn block(&self, n: u64) -> Option<u64> {
        n.checked_mul(self.bs)
    }

    fn pieces(&self, i: &Inode) -> Result<Vec<Piece>, Fail> {
        if i.size == 0 {
            return Ok(Vec::new());
        }
        match i.layout {
            FLAT | INLINE => self.flat(i),
            CHUNKS => self.chunks(i),
            _ => self.compressed(i, 0),
        }
    }

    /// The part of the map with a byte of the file. Only an index has parts.
    fn part(&self, i: &Inode, offset: u64) -> Result<(u64, u64), Fail> {
        if !matches!(i.layout, FULL | COMPACT) {
            return Ok((0, u64::MAX));
        }
        let h = self.metadata(i.boxed(), i.end.next_multiple_of(8), 8)?;
        if h[7] & 0x80 != 0 || i.layout == FULL && u16le(&h, 4) & EXTENTS != 0 {
            return Ok((0, u64::MAX));
        }
        let size = PART << (self.bits + u32::from(h[7] & 15));
        Ok((offset / size, size))
    }

    fn flat(&self, i: &Inode) -> Result<Vec<Piece>, Fail> {
        let mut out = Vec::new();
        let inline = i.layout == INLINE;
        let body = if inline { (i.size - 1) / self.bs * self.bs } else { i.size };
        if body > 0 {
            let place = match i.start {
                None if !inline => Place::Zeros,
                start => self.disk(start.and_then(|b| self.block(b)), body)?,
            };
            out.push(Piece { at: 0, length: body, place });
        }
        if inline {
            out.push(Piece { at: body, length: i.size - body, place: self.inline(i, i.end, i.size - body)? });
        }
        Ok(out)
    }

    /// Bytes next to the inode. They never cross the end of a block.
    fn inline(&self, i: &Inode, at: u64, length: u64) -> Result<Place, Fail> {
        if at % self.bs + length > self.bs {
            return Err(damaged("the inline content of a file is wrong"));
        }
        if i.boxed() { Ok(Place::Boxed(at)) } else { self.disk(Some(at), length) }
    }

    fn chunks(&self, i: &Inode) -> Result<Vec<Piece>, Fail> {
        if i.chunk & !0x7f != 0 {
            return Err(Fail::unsupported("The file uses a layout that Conqueror does not know."));
        }
        let size = self.bs << (i.chunk & 0x1f);
        let count = i.size.div_ceil(size);
        if count > MOST_PIECES as u64 {
            return Err(too_large());
        }
        let indexed = i.chunk & 0x20 != 0;
        let unit = if indexed { 8 } else { 4 };
        let mask = if i.chunk & 0x40 != 0 { (1u64 << 48) - 1 } else { (1 << 32) - 1 };
        let table = self.metadata(i.boxed(), i.end.next_multiple_of(unit as u64), count as usize * unit)?;
        let mut out: Vec<Piece> = Vec::new();
        for (n, e) in table.chunks_exact(unit).enumerate() {
            let at = n as u64 * size;
            let length = size.min(i.size - at);
            let (block, device) = if indexed { ((u64::from(u16le(e, 0)) << 32 | u64::from(u32le(e, 4))) & mask, u16le(e, 2) & self.device_mask) } else { (u64::from(u32le(e, 0)), 0) };
            let hole = if indexed { block == mask } else { block == u64::from(u32::MAX) };
            let first = match device {
                _ if hole => 0,
                0 => 0,
                n => *self.devices.get(usize::from(n) - 1).ok_or_else(|| damaged("the device of a file is wrong"))?,
            };
            let place = if hole { Place::Zeros } else { self.disk(block.checked_add(first).and_then(|b| self.block(b)), length)? };
            if let Some(l) = out.last_mut() {
                let follows = match (l.place, place) {
                    (Place::Disk(a), Place::Disk(b)) => a + l.length == b,
                    (Place::Zeros, Place::Zeros) => true,
                    _ => false,
                };
                if follows {
                    l.length += length;
                    continue;
                }
            }
            out.push(Piece { at, length, place });
        }
        Ok(out)
    }

    /// The pieces that start in one part of the index, or all pieces of a file with records.
    fn compressed(&self, i: &Inode, part: u64) -> Result<Vec<Piece>, Fail> {
        let start = i.end.next_multiple_of(8);
        let h = self.metadata(i.boxed(), start, 8)?;
        if h[7] & 0x80 != 0 {
            return Ok(vec![Piece { at: 0, length: i.size, place: Place::Fragment(u64le(&h, 0) & !(1 << 63)) }]);
        }
        let flags = u16le(&h, 4);
        let bits = self.bits + u32::from(h[7] & 15);
        if i.layout == FULL && flags & EXTENTS != 0 {
            return self.records(i, &h, start + 8, flags, bits);
        }
        let methods = [method(u32::from(h[6] & 15))?, method(u32::from(h[6] >> 4))?];
        let count = i.size.div_ceil(1 << bits);
        let from = part * PART;
        // the last extent of the part ends in the next one, after 12 MiB or less
        let to = count.min(from + PART + (MOST_UNPACKED >> bits) + 2);
        let mut heads: Vec<Head> = Vec::new();
        let after = if i.layout == FULL { self.full_indexes(i, start + 16, flags, bits, from..to, &mut heads)? } else { self.compact_indexes(i, start + 8, flags, bits, from..to, &mut heads)? };
        while heads.last().is_some_and(|h| h.at >= i.size) {
            heads.pop();
        }
        // the first start of the next part tells only the end of the last extent
        let ours = heads.partition_point(|h| h.index < from + PART);
        if part == 0 && heads.first().is_none_or(|h| h.at != 0) || ours == heads.len() && to < count && ours > 0 {
            return Err(bad_map());
        }
        let fragment = flags & FRAGMENT != 0;
        let inline = if !fragment && flags & INLINE_END != 0 { u64::from(u16le(&h, 2)) } else { 0 };
        let mut out = Vec::with_capacity(ours);
        for (n, head) in heads[..ours].iter().enumerate() {
            let last = n + 1 == heads.len();
            let size = heads.get(n + 1).map_or(i.size, |h| h.at) - head.at;
            let large = if head.kind == HEAD_1 { flags & LARGE_1 != 0 } else { flags & LARGE_2 != 0 };
            let boxed = last && inline > 0;
            let (at, length) = if boxed { (after, inline) } else { (self.block(head.block).unwrap_or(u64::MAX), head.blocks.map_or(1, u64::from) * self.bs) };
            if last && fragment {
                let high = if i.layout == FULL && !head.hole { head.block << 32 } else { 0 };
                out.push(Piece { at: head.at, length: size, place: Place::Fragment(u64::from(u32le(&h, 0)) | high) });
                continue;
            }
            if !boxed {
                // a head of more than one index tells its blocks when large clusters are on
                if large && head.blocks.is_none() && head.followed && !head.hole {
                    return Err(bad_map());
                }
                if head.hole || head.blocks == Some(0) {
                    out.push(Piece { at: head.at, length: size, place: Place::Zeros });
                    continue;
                }
            }
            let how = match head.kind {
                PLAIN => None,
                HEAD_1 => Some(methods[0]),
                _ => Some(methods[1]),
            };
            let end = if head.part { End::Prefix } else { End::Whole };
            self.cluster(&mut out, (head.at, size), (boxed.then_some(i), at, length), how, end, flags & INTERLACED != 0 && !boxed)?;
        }
        Ok(out)
    }

    /// Adds one cluster of a compressed file. `from`: the inode when the cluster is next to it, the place and the length.
    fn cluster(&self, out: &mut Vec<Piece>, (at, size): (u64, u64), from: (Option<&Inode>, u64, u64), how: Option<Method>, end: End, interlaced: bool) -> Result<(), Fail> {
        let (inline, place, length) = from;
        if length == 0 || length > MOST_PACKED || size > MOST_UNPACKED || out.len() >= MOST_PIECES {
            return Err(bad_map());
        }
        let source = match inline {
            Some(i) => self.inline(i, place, length)?,
            None => self.disk(Some(place), length)?,
        };
        if let Some(method) = how {
            let boxed = matches!(source, Place::Boxed(_));
            out.push(Piece { at, length: size, place: Place::Packed(Packed { boxed, at: place, length, size, method, end }) });
            return Ok(());
        }
        if size > length {
            return Err(bad_map());
        }
        if !interlaced {
            out.push(Piece { at, length: size, place: source });
            return Ok(());
        }
        if length != self.bs {
            return Err(Fail::unsupported("The file uses a layout that Conqueror does not know."));
        }
        // each byte is at the same place in the block as in the file, so the content can go round the end of the block
        let inside = at % self.bs;
        let first = size.min(self.bs - inside);
        out.push(Piece { at, length: first, place: Place::Disk(place + inside) });
        if size > first {
            out.push(Piece { at: at + first, length: size - first, place: Place::Disk(place) });
        }
        Ok(())
    }

    /// Adds one index. `value`: the offset in the cluster for a head, or the first distance.
    fn index(heads: &mut Vec<Head>, bits: u32, index: u64, (kind, value): (u8, u32), block: u64, (hole, part): (bool, bool)) -> Result<(), Fail> {
        if kind == INSIDE {
            // the start is in the part before
            let Some(head) = heads.last_mut() else { return Ok(()) };
            head.followed |= head.index + 1 == index;
            if value & COUNT != 0 {
                if head.index + 1 != index {
                    return Err(bad_map());
                }
                head.blocks = Some(value & !COUNT);
            }
            return Ok(());
        }
        if u64::from(value) >= 1 << bits {
            return Err(bad_map());
        }
        heads.push(Head { at: (index << bits) + u64::from(value), index, kind, block, blocks: None, followed: false, hole, part });
        Ok(())
    }

    /// Indexes of 8 bytes. The result is the place after them.
    fn full_indexes(&self, i: &Inode, start: u64, flags: u16, bits: u32, range: std::ops::Range<u64>, heads: &mut Vec<Head>) -> Result<u64, Fail> {
        let start = start.checked_add(range.start.saturating_mul(8)).ok_or_else(bad_map)?;
        let table = self.metadata(i.boxed(), start, range.end.saturating_sub(range.start) as usize * 8)?;
        for (n, e) in table.chunks_exact(8).enumerate() {
            let advise = u16le(e, 0);
            let kind = (advise & 3) as u8;
            let value = if kind == INSIDE { u32::from(u16le(e, 4)) } else { u32::from(u16le(e, 2)) };
            // without large clusters this bit is a part of a distance
            if kind == INSIDE && value & COUNT != 0 && flags & (LARGE_1 | LARGE_2) == 0 {
                return Err(bad_map());
            }
            Self::index(heads, bits, range.start + n as u64, (kind, value), u64::from(u32le(e, 4)), (advise & 1 << 14 != 0, advise & 1 << 15 != 0))?;
        }
        Ok(start + table.len() as u64)
    }

    /// Indexes of 4 bytes, and of 2 bytes in the middle. A pack has 2 or 16 of them and the number of a block.
    fn compact_indexes(&self, i: &Inode, start: u64, flags: u16, bits: u32, range: std::ops::Range<u64>, heads: &mut Vec<Head>) -> Result<u64, Fail> {
        let count = range.end;
        let total = i.size.div_ceil(self.bs);
        let first = (32 - start % 32) / 4 & 7;
        let two = if flags & TWO_BYTES != 0 && first < total { (total - first) / 16 * 16 } else { 0 };
        let large = flags & LARGE_1 != 0;
        if bits > 14 || two > 0 && bits > 12 {
            return Err(Fail::unsupported("The file uses a layout that Conqueror does not know."));
        }
        if large != (flags & LARGE_2 != 0) {
            return Err(bad_map());
        }
        let low = bits.max(12);
        // the bytes of all packs that have an index of the file
        let length = |n: u64| {
            let (a, b) = (n.min(first), n.saturating_sub(first).min(two));
            a.next_multiple_of(2) * 4 + b.next_multiple_of(16) * 2 + (n - a - b).next_multiple_of(2) * 4
        };
        // the pack with the first index of the range
        let mut n = if range.start < first {
            0
        } else if range.start < first + two {
            first + (range.start - first) / 16 * 16
        } else {
            first + two + (range.start - first - two) / 2 * 2
        };
        // the packs before are whole
        let start = start.checked_add(length(n)).ok_or_else(bad_map)?;
        let table = self.metadata(i.boxed(), start, length(count).saturating_sub(length(n)) as usize)?;
        let mut at = 0usize;
        while n < count {
            let (entries, size, width) = if n >= first && n < first + two { (16u64, 32usize, 14u32) } else { (2, 8, 16) };
            let pack = table.get(at..at + size).ok_or_else(bad_map)?;
            let base = u64::from(u32le(pack, size - 4));
            // the blocks of the heads before, in this pack
            let (mut before, mut open) = (0u64, false);
            for e in 0..entries.min(count - n) {
                let bit = e as u32 * width;
                let v = u32le(pack, (bit / 8) as usize) >> (bit % 8);
                let (kind, mut value) = ((v >> low & 3) as u8, v & ((1 << low) - 1));
                if kind == INSIDE {
                    if value & COUNT != 0 {
                        if !large {
                            return Err(bad_map());
                        }
                        // the high bits have no meaning when a cluster is larger than 4 KiB
                        value &= 2 * COUNT - 1;
                        before += u64::from(value & !COUNT);
                        open = false;
                    }
                } else {
                    before += u64::from(open);
                    open = true;
                }
                let block = base + before + u64::from(!large);
                if n + e < range.start {
                    continue;
                }
                Self::index(heads, bits, n + e, (kind, value), block, (false, false))?;
            }
            n += entries;
            at += size;
        }
        Ok(start + at as u64)
    }

    /// Records of whole extents (the 48-bit form of a compressed file).
    fn records(&self, i: &Inode, h: &[u8], start: u64, flags: u16, bits: u32) -> Result<Vec<Piece>, Fail> {
        let size = 4usize << (flags >> 1 & 3);
        let mut start = start.next_multiple_of(size as u64);
        let count = if size > 8 { u64::from(u32le(h, 0)) | u64::from(u16le(h, 6)) << 32 } else { i.size.div_ceil(1 << bits) };
        if count > MOST_PIECES as u64 {
            return Err(too_large());
        }
        let mut next = 0;
        if size == 4 {
            next = u64le(&self.metadata(i.boxed(), start, 8)?, 0);
            start += 8;
        }
        let table = self.metadata(i.boxed(), start, count as usize * size)?;
        let first = |n: u64| -> u64 {
            if n >= count {
                return i.size;
            }
            let e = &table[n as usize * size..];
            match size {
                4 | 8 => n << bits,
                16 => u64::from(u32le(e, 12)),
                _ => u64le(e, 12),
            }
        };
        if count == 0 || first(0) != 0 {
            return Err(bad_map());
        }
        let mut out = Vec::with_capacity(count as usize);
        for (n, e) in table.chunks_exact(size).enumerate() {
            let (at, to) = (first(n as u64), first(n as u64 + 1));
            if at >= to || to > i.size {
                return Err(bad_map());
            }
            let word = u32le(e, 0);
            let length = u64::from(word & 0x1f_ffff);
            let place = match size {
                4 => next,
                8 => u64::from(u32le(e, 4)),
                _ => u64le(e, 4),
            };
            next = next.checked_add(length).ok_or_else(bad_map)?;
            if n as u64 + 1 == count && flags & FRAGMENT != 0 {
                let high = if size > 4 { place << 32 } else { 0 };
                out.push(Piece { at, length: to - at, place: Place::Fragment(u64::from(word) | high) });
            } else if length == 0 {
                out.push(Piece { at, length: to - at, place: Place::Zeros });
            } else {
                let how = match word >> 28 {
                    0 => None,
                    n => Some(method(n - 1)?),
                };
                let interlaced = flags & INTERLACED != 0 && (place | length) % self.bs == 0;
                let end = if word & 1 << 27 != 0 { End::Prefix } else { End::Whole };
                self.cluster(&mut out, (at, to - at), (None, place, length), how, end, interlaced)?;
            }
        }
        Ok(out)
    }

    fn unpack(&self, p: &Packed) -> Result<Vec<u8>, Fail> {
        let data = self.metadata(p.boxed, p.at, p.length as usize)?;
        let size = p.size as usize;
        let mut end = p.end;
        // the stream ends at the end of its place. Zeros in the first block fill the space before it
        let skip = if p.method != Method::Lz4 || self.padding {
            let most = data.len().min((self.bs - p.at % self.bs) as usize);
            data[..most].iter().position(|b| *b != 0).ok_or_else(|| damaged("compressed content is wrong"))?
        } else {
            // an old volume has the stream at the start, and does not tell its length
            end = End::Prefix;
            0
        };
        let data = &data[skip..];
        let out = match p.method {
            Method::Lz4 => unpack::lz4(data, size, end),
            Method::Lzma => unpack::microlzma(data, size, end),
            Method::Deflate => unpack::deflate(data, size, end),
            Method::Zstd => unpack::zstd(data, size, end),
        };
        out.filter(|o| o.len() == size).ok_or_else(|| damaged("compressed content is wrong"))
    }

    fn map(&self, i: &Inode, part: u64) -> Result<Arc<Vec<Piece>>, Fail> {
        if let Some(m) = self.maps.lock().unwrap_or_else(|p| p.into_inner()).iter().find(|m| m.0 == (i.nid, part)) {
            return Ok(m.1.clone());
        }
        let made = Arc::new(if part == 0 { self.pieces(i)? } else { self.compressed(i, part)? });
        let mut maps = self.maps.lock().unwrap_or_else(|p| p.into_inner());
        maps.insert(0, ((i.nid, part), made.clone()));
        while maps.len() > 8 || maps.len() > 1 && maps.iter().map(|m| m.1.len()).sum::<usize>() > MOST_PIECES {
            maps.pop();
        }
        Ok(made)
    }

    /// Reads the content of an inode. The result is the number of bytes: 0 at the end.
    fn read(&self, i: &Inode, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        if offset >= i.size || buf.is_empty() {
            return Ok(0);
        }
        let n = (i.size - offset).min(buf.len() as u64) as usize;
        let mut at = offset;
        let end = offset + n as u64;
        let (mut part, size) = self.part(i, offset)?;
        let mut map = self.map(i, part)?;
        if part > 0 && map.first().is_none_or(|p| p.at > offset) {
            // the extent of this byte starts in the part before
            part -= 1;
            map = self.map(i, part)?;
        }
        let mut next = map.partition_point(|p| p.at + p.length <= offset);
        while at < end {
            if next >= map.len() {
                if size == u64::MAX || (part + 1).checked_mul(size).is_none_or(|n| n >= i.size) {
                    break;
                }
                part += 1;
                map = self.map(i, part)?;
                next = 0;
                // no extent is as long as a part
                if map.is_empty() {
                    return Err(bad_map());
                }
            }
            let p = &map[next];
            next += 1;
            let to = end.min(p.at + p.length);
            if p.at > at || to <= at {
                return Err(bad_map());
            }
            let inside = at - p.at;
            let target = &mut buf[(at - offset) as usize..(to - offset) as usize];
            match p.place {
                Place::Zeros => target.fill(0),
                Place::Disk(d) => target.copy_from_slice(&read_bytes(&*self.dev, d + inside, target.len())?),
                Place::Boxed(b) => target.copy_from_slice(&self.metadata(true, b + inside, target.len())?),
                Place::Packed(k) => {
                    let out = self.unpacked.get(k, || self.unpack(&k))?;
                    target.copy_from_slice(&out[inside as usize..inside as usize + target.len()]);
                }
                Place::Fragment(f) => {
                    // these two never have a fragment: it would make a loop
                    let packed = self.packed.filter(|p| *p != i.nid && self.metabox != Some(i.nid));
                    let holder = self.inode(packed.ok_or_else(|| damaged("the file with the ends of files is wrong"))?)?;
                    let from = f.checked_add(inside).ok_or_else(bad_map)?;
                    if self.read(&holder, from, target)? != target.len() {
                        return Err(damaged("a part of the file is missing"));
                    }
                }
            }
            at = to;
        }
        if at < end {
            return Err(damaged("a part of the file is missing"));
        }
        Ok(n)
    }

    /// The names in one block of a folder. False: a part of the block is wrong.
    fn names(b: &[u8], out: &mut Vec<(String, Id)>) -> bool {
        let first = usize::from(u16le(b, 8));
        if first == 0 || first % 12 != 0 || first > b.len() {
            return false;
        }
        for (n, e) in b[..first].chunks_exact(12).enumerate() {
            let from = usize::from(u16le(e, 8));
            let name = if n + 1 < first / 12 {
                b.get(from..usize::from(u16le(b, n * 12 + 20)))
            } else {
                // the last name ends at a zero or at the end of the block
                b.get(from..).map(|s| &s[..s.iter().position(|c| *c == 0).unwrap_or(s.len())])
            };
            let Some(name) = name.filter(|s| from >= first && !s.is_empty() && s.len() <= 255) else { return false };
            out.push((String::from_utf8_lossy(name).into_owned(), (0, u64le(e, 0))));
        }
        true
    }
}

impl Folders for Erofs {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let mut out = Vec::new();
        let miss = || self.missed.store(true, Relaxed);
        let Some(i) = self.inode(folder.1).ok().filter(|i| i.mode & 0xf000 == 0x4000) else {
            miss();
            return Ok(out);
        };
        let mut block = vec![0; self.bs as usize];
        let (mut at, mut wrong, mut bytes) = (0, 0, 0);
        while at < i.size && wrong < 64 {
            let before = out.len();
            let good = self.read(&i, at, &mut block).is_ok_and(|n| Self::names(&block[..n], &mut out));
            if !good {
                miss();
                wrong += 1;
            }
            bytes += out[before..].iter().map(|n| n.0.len() + 48).sum::<usize>();
            if bytes > MOST_NAMES {
                miss();
                break;
            }
            at += self.bs;
        }
        Ok(out)
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let i = self.inode(id.1).ok()?;
        let kind = i.mode & 0xf000;
        let mut e = Entry {
            id: id.1,
            mark: id.0,
            modified: Some(i.modified),
            attributes: u32::from(i.mode),
            folder: kind == 0x4000,
            link: kind == 0xa000,
            other: !matches!(kind, 0x4000 | 0x8000 | 0xa000),
            ..Default::default()
        };
        if kind != 0x8000 {
            return Some(e);
        }
        e.size = i.size;
        e.valid = i.size;
        if matches!(i.layout, FULL | COMPACT) {
            // no extents, as for content in a record: only `read_file` gives this content
            e.compressed = true;
            e.resident = true;
            return Some(e);
        }
        match self.pieces(&i) {
            Ok(pieces) => {
                for p in pieces {
                    match p.place {
                        Place::Disk(d) => push(&mut e.extents, p.at, Some(d), p.length, false),
                        Place::Zeros => push(&mut e.extents, p.at, None, p.length, false),
                        _ => e.resident = true,
                    }
                }
            }
            Err(_) => e.broken = true,
        }
        Some(e)
    }
}

impl FileSystem for Erofs {
    fn kind(&self) -> Kind {
        Kind::Erofs
    }
    fn layout(&self) -> Layout {
        self.layout
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("EROFS has no map of free space."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        tree::walk(self, (0, self.root), what, false, self.inodes, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        tree::walk(self, (0, self.root), Walk::default(), true, self.inodes, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        // zeros in the place of a missing extent would look like the content
        if entry.broken {
            return Err(damaged("a part of the file is missing"));
        }
        if offset >= entry.size {
            return Ok(0);
        }
        self.read(&self.inode(entry.id)?, offset, buf)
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
