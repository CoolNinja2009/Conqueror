//! bcachefs with one device: the superblock and its copies, the btrees with packed keys and checksums, folders, extents with
//! their checksums and compression, inline and shared content, subvolumes, and the state after a crash from the journal.
//!
//! It reads only the versions 0.13 to 1.40. It does not read volumes with more than one device, encrypted volumes, and big-endian
//! volumes. It shows the main subvolume, with the subvolumes and snapshots that have a name in it.
use std::collections::HashMap;
use std::ops::RangeInclusive;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::tree::{self, Folders, Id};
use super::*;

mod btree;
mod extent;
mod journal;
mod pack;
use btree::{Key, Pos, Trees};
use extent::Pack;

/// The places of the first superblock and of the list of all superblocks.
const SUPER: u64 = 4096;
const LIST: u64 = 3584;
const MAGIC: [[u8; 16]; 2] = [
    [0xc6, 0x85, 0x73, 0xf6, 0x66, 0xce, 0x90, 0xa9, 0xd9, 0x6a, 0x60, 0xcf, 0x80, 0x3d, 0xf7, 0xef],
    // bcache has the same number
    [0xc6, 0x85, 0x73, 0xf6, 0x4e, 0x1a, 0x45, 0xca, 0x82, 0x65, 0xf5, 0x7f, 0x48, 0xba, 0x6d, 0x81],
];
/// The versions of the superblock and of the nodes: 0.13 to 1.40. The upper 6 bits are the major version.
const KNOWN: RangeInclusive<u16> = 13..=1064;
const KNOWN_JOURNAL: RangeInclusive<u32> = 13..=1064;
/// The features that have a number up to now.
const FEATURES: u64 = (1 << 24) - 1;
/// Extents replace older ones in the nodes in the new way, and the journal has them before the nodes.
const NEW_OVERWRITE: u64 = 1 << 9;
const EXTENTS_FIRST: u64 = 1 << 12;
const ROOT_FOLDER: u64 = 4096;
const MOST_EXTENTS: usize = 1 << 20;
const MOST_SNAPSHOTS: usize = 1 << 20;

fn has_magic(b: &[u8], at: usize) -> bool {
    b.get(at..at + 16).is_some_and(|m| MAGIC.iter().any(|x| x == m))
}

/// The places of the superblocks in a list, in bytes.
fn places(list: &[u8]) -> Vec<u64> {
    if !has_magic(list, 0) || u8at(list, 16) != 0 || u8at(list, 18) > 61 {
        return Vec::new();
    }
    (0..usize::from(u8at(list, 18))).filter_map(|i| u64le(list, 24 + i * 8).checked_mul(512)).filter(|a| *a >= SUPER).collect()
}

/// The start of a superblock. bcache has no list in it, and a small version.
fn is_super(b: &[u8]) -> bool {
    b.len() >= 752 && has_magic(b, 24) && has_magic(b, 240) && u16le(b, 16) >= 10
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    let start = |at: u64, len: usize| read_bytes(dev, at, len).unwrap_or_default();
    is_super(&start(SUPER, 752)) || places(&start(LIST, 512)).into_iter().take(4).any(|at| is_super(&start(at, 752)))
}

/// Reads the superblock at `at` with its checksum.
fn read_super(dev: &dyn Dev, at: u64) -> Option<Vec<u8>> {
    let head = read_bytes(dev, at, 752).ok()?;
    // the list allows at most 2^16 sectors
    let size = 752 + u64::from(u32le(&head, 124)) * 8;
    if !is_super(&head) || size > 512 << 16 || u64le(&head, 104).checked_mul(512) != Some(at) {
        return None;
    }
    let b = read_bytes(dev, at, size as usize).ok()?;
    let kind = u64le(&b, 144) >> 2 & 63;
    // an encrypted volume has a checksum with a key. `open` refuses it
    match pack::checksum(kind as u8, &b[16..]) {
        Some(sum) if sum == u64le(&b, 0) && u64le(&b, 8) == 0 => Some(b),
        None => Some(b),
        _ => None,
    }
}

fn version(v: u16) -> String {
    format!("{}.{}", v >> 10, v & 1023)
}

/// The fields of the superblock as (type, content with its head of 8 bytes).
fn fields(sb: &[u8]) -> Option<Vec<(u32, &[u8])>> {
    let mut out = Vec::new();
    let mut at = 752;
    while at < sb.len() {
        let len = u32le(sb, at) as usize * 8;
        if len == 0 {
            return None;
        }
        out.push((u32le(sb, at + 4), sb.get(at..at.checked_add(len)?)?));
        at += len;
    }
    Some(out)
}

/// The devices of the volume with their number, their count of buckets and the sectors of a bucket.
fn members(fields: &[(u32, &[u8])], count: u8) -> Option<Vec<(u8, u64, u16)>> {
    let find = |kind: u32| fields.iter().find(|f| f.0 == kind).map(|f| f.1);
    let (list, from, step) = match (find(11), find(1)) {
        (Some(l), _) => (l, 16, usize::from(u16le(l, 8))),
        (None, Some(l)) => (l, 8, 56),
        _ => return None,
    };
    if step < 28 {
        return None;
    }
    let mut out = Vec::new();
    for i in 0..count {
        let m = list.get(from + usize::from(i) * step..)?.get(..28)?;
        // a device that the owner removed
        if m[..16].iter().all(|b| *b == 0) || m[..4] == [0xff; 4] {
            continue;
        }
        out.push((i, u64le(m, 16), u16le(m, 26)));
    }
    Some(out)
}

/// The numbers of the buckets of the journal.
fn journal_buckets(fields: &[(u32, &[u8])]) -> Option<Vec<u64>> {
    let mut out: Vec<u64> = Vec::new();
    for (kind, b) in fields {
        match kind {
            0 => out.extend((8..b.len()).step_by(8).map(|at| u64le(b, at))),
            9 => {
                for at in (8..b.len()).step_by(16) {
                    let (first, count) = (u64le(b, at), u64le(b, at + 8));
                    if count > 1 << 20 {
                        return None;
                    }
                    out.extend(first..first.checked_add(count)?);
                }
            }
            _ => {}
        }
        if out.len() > 1 << 20 {
            return None;
        }
    }
    out.sort_unstable();
    out.dedup();
    Some(out)
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    let mut at = places(&read_bytes(&*dev, LIST, 512).unwrap_or_default());
    let first = read_bytes(&*dev, SUPER, 752).unwrap_or_default();
    if is_super(&first) {
        at.extend(places(&first[240..]));
    }
    at.push(SUPER);
    at.sort_unstable();
    at.dedup();
    let sb = at.into_iter().filter_map(|at| read_super(&*dev, at)).max_by_key(|b| u64le(b, 112)).ok_or_else(|| damaged("no superblock is complete"))?;
    let (flags, features) = (|i: usize| u64le(&sb, 144 + i * 8), u64le(&sb, 208));
    for (i, v) in [u16le(&sb, 16), u16le(&sb, 18), (flags(5) >> 32) as u16].into_iter().enumerate() {
        // a zero in the last one: nothing on the volume needs a special version
        if !KNOWN.contains(&v) && (i, v) != (2, 0) {
            return Err(Fail::unsupported(&format!("This bcachefs volume has the version {}. Conqueror can read the versions {} to {}.", version(v), version(*KNOWN.start()), version(*KNOWN.end()))));
        }
    }
    if flags(0) >> 62 & 1 != 0 {
        return Err(Fail::unsupported("This bcachefs volume comes from a big-endian computer. Conqueror cannot read it."));
    }
    let fields = fields(&sb).ok_or_else(|| damaged("the superblock is wrong"))?;
    let kind = flags(0) >> 2 & 63;
    if flags(1) >> 10 & 15 != 0 || matches!(kind, 3 | 4) || fields.iter().any(|f| f.0 == 2) {
        return Err(Fail::unsupported("This bcachefs volume is encrypted. Conqueror cannot read it."));
    }
    let members = members(&fields, u8at(&sb, 123)).ok_or_else(|| damaged("the list of devices is wrong"))?;
    let device = u8at(&sb, 122);
    if members.len() > 1 {
        return Err(Fail::unsupported(&format!("This bcachefs volume uses {} devices. Conqueror can read a volume on one device only.", members.len())));
    }
    let used = flags(0) & 1 != 0;
    if features & !FEATURES != 0 || u64le(&sb, 216) != 0 || used && features & NEW_OVERWRITE == 0 {
        return Err(Fail::unsupported("This bcachefs volume uses a feature that Conqueror does not know."));
    }
    let (_, buckets, bucket) = *members.first().filter(|m| m.0 == device).ok_or_else(|| damaged("the list of devices is wrong"))?;
    let block = usize::from(u16le(&sb, 120)) * 512;
    let node = (flags(0) >> 12 & 0xffff) as usize * 512;
    let units = u64::from(u32le(&sb, 140));
    // the block has a limit of 64 KiB, and a node has at most 2 MiB
    if !block.is_power_of_two() || block > 1 << 16 || !node.is_power_of_two() || node < block || node > 1 << 21 || bucket == 0 || units == 0 || units > 1_000_000_000 {
        return Err(damaged("the superblock is wrong"));
    }
    let ignored: Vec<(u64, u64)> = fields.iter().filter(|f| f.0 == 8).flat_map(|f| (8..f.1.len()).step_by(16).map(|at| (u64le(f.1, at), u64le(f.1, at + 8)))).collect();
    let id = u64le(&sb, 40);
    let is_clean = flags(0) & 2 != 0;
    let state = if !used {
        Default::default()
    } else if is_clean {
        let field = fields.iter().find(|f| f.0 == 6).ok_or_else(|| damaged("the superblock has no list of trees"))?;
        journal::clean(field.1, ignored, device).ok_or_else(|| damaged("the list of trees is wrong"))?
    } else {
        if features & EXTENTS_FIRST == 0 {
            return Err(Fail::unsupported("This bcachefs volume was not closed correctly, and its journal is too old for Conqueror."));
        }
        let buckets = journal_buckets(&fields).ok_or_else(|| damaged("the list of the journal is wrong"))?;
        journal::replay(&journal::Place { dev: &*dev, device, id, block, bucket: usize::from(bucket) * 512, buckets: &buckets }, ignored)?
    };
    let label = &sb[72..104];
    let mut f = Bcachefs {
        trees: Trees { dev: dev.clone(), device, magic: id, node_size: node, block, roots: state.roots, journal: state.fresh, ignored: state.ignored, cache: Default::default() },
        layout: Layout { cluster_size: block as u64, clusters: buckets.saturating_mul(u64::from(bucket) * 512) / block as u64, first: 0 },
        label: String::from_utf8_lossy(label.split(|b| *b == 0).next().unwrap_or(&[])).trim().to_string(),
        time_base: u64le(&sb, 128) as i64,
        units: (1_000_000_000 / units) as i64,
        used,
        parents: HashMap::new(),
        views: Mutex::default(),
        files: Mutex::default(),
        unpacked: Mutex::default(),
        missed: AtomicBool::new(false),
    };
    if used {
        let mut parents = HashMap::new();
        let whole = f.trees.scan(btree::SNAPSHOTS, Pos::MIN, Pos::MAX, &mut |k, v| {
            if k.kind == SNAPSHOT && v.len() >= 8 {
                if let Ok(id) = u32::try_from(k.pos.offset) {
                    parents.insert(id, u32le(v, 4));
                }
            }
            parents.len() < MOST_SNAPSHOTS
        });
        if !whole || parents.len() >= MOST_SNAPSHOTS {
            return Err(damaged("the list of snapshots is wrong"));
        }
        f.parents = parents;
        let top = f.view(MAIN).ok_or_else(|| damaged("the main subvolume is not there"))?;
        if f.inode((MAIN, top.root)).is_none_or(|i| i.mode & 0xf000 != 0x4000) {
            return Err(damaged("the top folder is not there"));
        }
    }
    Ok(Box::new(f))
}

/// The main subvolume.
const MAIN: u64 = 1;

const WHITEOUT: u8 = 1;
const HASH_WHITEOUT: u8 = 4;
const EXTENT: u8 = 6;
const RESERVATION: u8 = 7;
const INODE: u8 = 8;
const DIRENT: u8 = 10;
const REFLINK_P: u8 = 15;
const REFLINK_V: u8 = 16;
const INLINE: u8 = 17;
const SHARED_INLINE: u8 = 19;
const SUBVOLUME: u8 = 21;
const SNAPSHOT: u8 = 22;
const INODE_V2: u8 = 23;
const INODE_V3: u8 = 29;
const EXTENT_WHITEOUT: u8 = 36;
const INLINE_V2: u8 = 40;
const SHARED_INLINE_V2: u8 = 41;

/// What a subvolume sees: its snapshot and all older ones that it comes from, in rising order.
struct View {
    snapshots: Vec<u32>,
    root: u64,
}
impl View {
    fn sees(&self, snapshot: u32) -> bool {
        self.snapshots.binary_search(&snapshot).is_ok()
    }
}

#[derive(Default)]
struct Inode {
    mode: u32,
    size: u64,
    /// Accessed, changed, modified, created.
    times: [i64; 4],
}

/// A piece of a file, in bytes.
struct Piece {
    at: u64,
    length: u64,
    data: Data,
}
enum Data {
    Zeros,
    Inline(Vec<u8>),
    Plain(u64),
    /// Content with a checksum or with compression: all of it must be read. `skip` is the start of the piece in the content.
    Packed { at: u64, pack: Pack, skip: u64 },
}
#[derive(Default)]
struct File {
    pieces: Vec<Piece>,
    broken: bool,
}

struct Bcachefs {
    trees: Trees,
    layout: Layout,
    label: String,
    time_base: i64,
    /// The units of time in a second.
    units: i64,
    /// False: the volume was made, but no system opened it.
    used: bool,
    parents: HashMap<u32, u32>,
    views: Mutex<HashMap<u64, Option<Arc<View>>>>,
    /// The file that was read last.
    files: Mutex<Option<(Id, Arc<File>)>>,
    /// The packed content that was read last, with its place on the disk.
    unpacked: Mutex<Option<(u64, Pack, Arc<Vec<u8>>)>>,
    missed: AtomicBool,
}

impl Bcachefs {
    fn view(&self, subvolume: u64) -> Option<Arc<View>> {
        if let Some(v) = self.views.lock().unwrap_or_else(|p| p.into_inner()).get(&subvolume) {
            return v.clone();
        }
        let v = self.find_view(subvolume).map(Arc::new);
        let mut views = self.views.lock().unwrap_or_else(|p| p.into_inner());
        if views.len() > 256 {
            views.clear();
        }
        views.insert(subvolume, v.clone());
        v
    }
    fn find_view(&self, subvolume: u64) -> Option<View> {
        let mut found = None;
        self.trees.scan(btree::SUBVOLUMES, Pos::new(0, subvolume, 0), Pos::new(0, subvolume, u32::MAX), &mut |k, v| {
            if k.kind == SUBVOLUME && v.len() >= 16 {
                found = Some((u32le(v, 4), u64le(v, 8)));
            }
            false
        });
        let none = || {
            let mut any = false;
            self.trees.scan(btree::SUBVOLUMES, Pos::MIN, Pos::MAX, &mut |_, _| {
                any = true;
                false
            }) && !any
        };
        let (mut id, root) = match found {
            Some(f) => f,
            // a volume that no system with subvolumes used
            None if subvolume == MAIN && none() => return Some(View { snapshots: vec![u32::MAX], root: ROOT_FOLDER }),
            None => return None,
        };
        let mut snapshots = Vec::new();
        while id != 0 {
            // a parent always has a higher number
            if snapshots.last().is_some_and(|l| *l >= id) {
                return None;
            }
            snapshots.push(id);
            id = *self.parents.get(&id)?;
        }
        (!snapshots.is_empty()).then_some(View { snapshots, root })
    }

    /// Gives the keys of one inode that the view sees. Of the keys at one place, the one of the nearest snapshot counts.
    fn keys(&self, tree: u8, inode: u64, view: &View, from: u64, to: u64, f: &mut dyn FnMut(&Key, &[u8]) -> bool) -> bool {
        let mut last = None;
        self.trees.scan(tree, Pos::new(inode, from, 0), Pos::new(inode, to, u32::MAX), &mut |k, v| {
            if !view.sees(k.pos.snapshot) || last == Some(k.pos.offset) {
                return true;
            }
            last = Some(k.pos.offset);
            matches!(k.kind, WHITEOUT | HASH_WHITEOUT | EXTENT_WHITEOUT) || f(k, v)
        })
    }

    fn inode(&self, id: Id) -> Option<Inode> {
        let view = self.view(id.0)?;
        let mut out = None;
        self.keys(btree::INODES, 0, &view, id.1, id.1, &mut |k, v| {
            out = read_inode(k.kind, v);
            false
        });
        out
    }

    fn file(&self, id: Id) -> Arc<File> {
        if let Some((_, f)) = self.files.lock().unwrap_or_else(|p| p.into_inner()).as_ref().filter(|l| l.0 == id) {
            return f.clone();
        }
        let mut file = File { broken: true, ..Default::default() };
        if let Some(view) = self.view(id.0) {
            let mut good = true;
            good &= self.keys(btree::EXTENTS, id.1, &view, 0, u64::MAX, &mut |k, v| {
                good = self.piece(k, v, &mut file.pieces).is_some() && file.pieces.len() <= MOST_EXTENTS;
                good
            });
            // the pieces are in the order of their ends
            file.broken = !good || file.pieces.windows(2).any(|w| w[0].at + w[0].length > w[1].at);
        }
        let file = Arc::new(file);
        *self.files.lock().unwrap_or_else(|p| p.into_inner()) = Some((id, file.clone()));
        file
    }

    /// Adds the pieces of one extent. None: it is damaged, or this reader does not know it.
    fn piece(&self, k: &Key, v: &[u8], out: &mut Vec<Piece>) -> Option<()> {
        let size = u64::from(k.size);
        let start = k.pos.offset.checked_sub(size).filter(|_| size > 0 && k.pos.offset < 1 << 53)?;
        if k.kind != REFLINK_P {
            out.push(Piece { at: start * 512, length: size * 512, data: self.data(k.kind, v, 0, size)? });
            return Some(());
        }
        let word = u64le(v, 0);
        // the shared extent is lost
        if v.len() < 8 || word >> 56 & 1 != 0 {
            return None;
        }
        let from = word & ((1 << 56) - 1);
        let to = from + size;
        let mut next = from;
        let mut good = true;
        let whole = self.trees.scan(btree::REFLINK, Pos::new(0, from + 1, 0), Pos::new(0, u64::MAX, u32::MAX), &mut |k, v| {
            let Some(first) = k.pos.offset.checked_sub(u64::from(k.size)).filter(|f| *f <= next && k.pos.offset > next) else {
                good = false;
                return false;
            };
            let end = k.pos.offset.min(to);
            let kind = match k.kind {
                REFLINK_V => EXTENT,
                SHARED_INLINE => INLINE,
                SHARED_INLINE_V2 => INLINE_V2,
                _ => 0,
            };
            // the count of the users is before the extent
            match v.get(8..).and_then(|v| self.data(kind, v, next - first, end - next)) {
                Some(data) => out.push(Piece { at: (start + next - from) * 512, length: (end - next) * 512, data }),
                None => good = false,
            }
            next = end;
            good && next < to
        });
        (whole && good && next == to).then_some(())
    }

    /// The content of an extent from the sector `skip` on.
    fn data(&self, kind: u8, v: &[u8], skip: u64, sectors: u64) -> Option<Data> {
        match kind {
            RESERVATION => Some(Data::Zeros),
            INLINE => Some(Data::Inline(v.get((skip as usize * 512).min(v.len())..)?.to_vec())),
            INLINE_V2 => {
                let content = v.get(24..)?;
                if u8at(v, 1) & 1 != 0 || pack::checksum(u8at(v, 0), content)? != u64le(v, 8) || u64le(v, 16) != 0 {
                    return None;
                }
                let from = (u64::from(u32le(v, 4)) + skip).checked_mul(512)?.min(content.len() as u64);
                Some(Data::Inline(content[from as usize..].to_vec()))
            }
            EXTENT => {
                let list = extent::pointers(v)?;
                if list.iter().any(|p| p.unwritten) {
                    return Some(Data::Zeros);
                }
                let p = list.iter().find(|p| p.device == self.trees.device && !p.cached).filter(|_| !extent::poisoned(v))?;
                let Some(pack) = p.pack else {
                    let at = p.at + skip * 512;
                    return (at + sectors * 512 <= self.trees.dev.size()).then_some(Data::Plain(at));
                };
                let from = u64::from(pack.skip) + skip;
                let plain = matches!(pack.method, 0 | 5);
                if from + sectors > u64::from(pack.size) || pack.method > 5 || plain && pack.stored != pack.size || p.at + u64::from(pack.stored) * 512 > self.trees.dev.size() {
                    return None;
                }
                Some(if plain && pack.sum == pack::SUM_NONE { Data::Plain(p.at + from * 512) } else { Data::Packed { at: p.at, pack, skip: from * 512 } })
            }
            _ => None,
        }
    }

    fn packed(&self, at: u64, pack: &Pack) -> Result<Arc<Vec<u8>>, Fail> {
        if let Some((_, _, d)) = self.unpacked.lock().unwrap_or_else(|p| p.into_inner()).as_ref().filter(|u| u.0 == at && u.1 == *pack) {
            return Ok(d.clone());
        }
        let mut data = read_bytes(&*self.trees.dev, at, pack.stored as usize * 512)?;
        let sum = pack::checksum(pack.sum, &data).ok_or_else(|| Fail::unsupported("The file has a checksum that Conqueror does not know."))?;
        if pack.sum != pack::SUM_NONE && (sum, 0) != pack.value {
            return Err(damaged("the checksum of a part of the file is wrong"));
        }
        if !matches!(pack.method, 0 | 5) {
            data = pack::unpack(pack.method, &data, pack.size as usize * 512).ok_or_else(|| damaged("compressed content is wrong"))?;
        }
        let data = Arc::new(data);
        *self.unpacked.lock().unwrap_or_else(|p| p.into_inner()) = Some((at, *pack, data.clone()));
        Ok(data)
    }
}

/// Reads one of the three forms of an inode.
fn read_inode(kind: u8, v: &[u8]) -> Option<Inode> {
    let mut e = Inode::default();
    let (count, from, old) = match kind {
        INODE => (u32le(v, 8) >> 24 & 0x7f, 14, u32le(v, 8) >> 31 == 0),
        INODE_V2 => (u64le(v, 16) as u32 >> 24 & 0x7f, 26, false),
        INODE_V3 => (u64le(v, 16) as u32 >> 24 & 0x7f, (u64le(v, 16) >> 31 & 31) as usize * 8, false),
        _ => return None,
    };
    let mut b = v.get(from..)?;
    match kind {
        INODE => e.mode = u32::from(u16le(v, 12)),
        INODE_V2 => e.mode = u32::from(u16le(v, 24)),
        _ if from < 48 => return None,
        _ => (e.mode, e.size) = ((u64le(v, 16) >> 36) as u16 as u32, u64le(v, 32)),
    }
    let mut take = |wide: bool| -> Option<u64> {
        let (value, len) = if old {
            let (value, len) = pack::old_field(b)?;
            (value as u64, len)
        } else {
            let (value, len) = pack::varint(b)?;
            // a time has 96 bits: the upper part has its own number
            (value, len + if wide { pack::varint(&b[len..])?.1 } else { 0 })
        };
        b = &b[len..];
        Some(value)
    };
    for i in 0..(count as usize).min(5) {
        match e.times.get_mut(i) {
            Some(t) => *t = take(true)? as i64,
            None if kind != INODE_V3 => e.size = take(false)?,
            None => {}
        }
    }
    Some(e)
}

/// The name in a folder entry. Zeros fill the rest of the key.
fn name(v: &[u8]) -> Option<&[u8]> {
    // the name of a folder that ignores the case comes with its own length
    let b = if u8at(v, 8) & 0x80 != 0 { v.get(15..15 + usize::from(u16le(v, 11)))? } else { v.get(9..)? };
    b.split(|c| *c == 0).next()
}

impl Folders for Bcachefs {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        if !self.used {
            return Ok(Vec::new());
        }
        let miss = || self.missed.store(true, Relaxed);
        let Some(view) = self.view(folder.0) else {
            miss();
            return Ok(Vec::new());
        };
        let mut found = Vec::new();
        let mut volumes = Vec::new();
        let whole = self.keys(btree::DIRENTS, folder.1, &view, 0, u64::MAX, &mut |k, v| {
            let Some(name) = name(v).filter(|_| k.kind == DIRENT) else {
                miss();
                return true;
            };
            let name = String::from_utf8_lossy(name).into_owned();
            if u8at(v, 8) & 31 != 16 {
                found.push((name, (folder.0, u64le(v, 0))));
            } else if u64::from(u32le(v, 4)) == folder.0 {
                volumes.push((name, u64::from(u32le(v, 0))));
            } else if u32le(v, 4) == 0 {
                // an old entry without the subvolume that it belongs to
                miss();
            }
            // a snapshot has the entry of a subvolume below it, but not the subvolume
            found.len() + volumes.len() < 1 << 22
        });
        if !whole {
            miss();
        }
        for (name, id) in volumes {
            match self.view(id) {
                Some(v) => found.push((name, (id, v.root))),
                None => miss(),
            }
        }
        Ok(found)
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let i = self.inode(id)?;
        let kind = i.mode & 0xf000;
        let time = |t: i64| Some(t.saturating_add(self.time_base).div_euclid(self.units));
        let mut e = Entry {
            id: id.1,
            mark: id.0,
            accessed: time(i.times[0]),
            modified: time(i.times[2]),
            created: time(i.times[3]),
            attributes: i.mode,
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
        let file = self.file(id);
        e.broken = file.broken;
        for p in &file.pieces {
            match &p.data {
                Data::Inline(_) => e.resident = true,
                Data::Zeros => push(&mut e.extents, p.at, None, p.length, false),
                Data::Plain(at) => push(&mut e.extents, p.at, Some(*at), p.length, false),
                Data::Packed { at, pack, skip } => {
                    let packed = !matches!(pack.method, 0 | 5);
                    e.compressed |= packed;
                    let (at, length) = if packed { (*at, u64::from(pack.stored) * 512) } else { (at + skip, p.length) };
                    push(&mut e.extents, p.at, Some(at), length, false);
                }
            }
        }
        Some(e)
    }
}

impl FileSystem for Bcachefs {
    fn kind(&self) -> Kind {
        Kind::Bcachefs
    }
    fn layout(&self) -> Layout {
        self.layout
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of bcachefs."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        tree::walk(self, (MAIN, self.view(MAIN).map_or(0, |v| v.root)), what, false, 0, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        tree::walk(self, (MAIN, self.view(MAIN).map_or(0, |v| v.root)), Walk::default(), true, 0, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        if offset >= entry.size || buf.is_empty() {
            return Ok(0);
        }
        let file = self.file((entry.mark, entry.id));
        // zeros in the place of a missing extent would look like the content
        if entry.broken || file.broken {
            return Err(damaged("a part of the file is missing"));
        }
        let n = (entry.size - offset).min(buf.len() as u64) as usize;
        buf[..n].fill(0);
        let end = offset + n as u64;
        let first = file.pieces.partition_point(|p| p.at + p.length <= offset);
        for p in file.pieces[first..].iter().take_while(|p| p.at < end) {
            let from = offset.max(p.at);
            let to = end.min(p.at + p.length);
            let (inside, target) = (from - p.at, &mut buf[(from - offset) as usize..(to - offset) as usize]);
            match &p.data {
                Data::Zeros => {}
                // content in the key can be shorter than its range: the rest is zeros
                Data::Inline(d) => {
                    let part = d.get(inside as usize..).unwrap_or(&[]);
                    let n = part.len().min(target.len());
                    target[..n].copy_from_slice(&part[..n]);
                }
                Data::Plain(at) => target.copy_from_slice(&read_bytes(&*self.trees.dev, at + inside, target.len())?),
                Data::Packed { at, pack, skip } => {
                    let d = self.packed(*at, pack)?;
                    let from = (skip + inside) as usize;
                    target.copy_from_slice(d.get(from..from + target.len()).ok_or_else(|| damaged("compressed content is wrong"))?);
                }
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
        (!self.used).then_some("No system opened this bcachefs volume yet, so it has no files.")
    }
    fn label(&self) -> String {
        self.label.clone()
    }
}
