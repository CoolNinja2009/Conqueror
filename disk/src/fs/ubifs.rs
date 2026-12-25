//! UBIFS, as an image of one volume or inside an UBI image (a dump of a flash partition without the spare areas of NAND).
//!
//! An UBI image can have more than one UBIFS volume: then each one is a folder with the name of the volume.
//! The reader applies the journal in memory, as Linux does when it mounts the volume, so the newest changes are in the list.
//! It reads content without compression, with LZO, zlib and zstd, and checks the checksum of each node.
//! It does not read volumes with authentication, encrypted files, extended attributes and the targets of symbolic links.
use std::collections::{BTreeMap, HashMap, HashSet};
use std::io::Read;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::tree::{self, Folders, Id};
use super::*;
use crate::image::packed::crc32;

const MAGIC: u32 = 0x0610_1831;
/// The common header of each node.
const HEAD: usize = 24;
const INO: u8 = 0;
const DATA: u8 = 1;
const DENT: u8 = 2;
const XENT: u8 = 3;
const TRUN: u8 = 4;
const PAD: u8 = 5;
const SUPER: u8 = 6;
const MASTER: u8 = 7;
const REF: u8 = 8;
const INDEX: u8 = 9;
const START: u8 = 10;
const FLAG_ENCRYPTION: u32 = 0x10;
const FLAG_AUTHENTICATION: u32 = 0x20;
const FLAGS_KNOWN: u32 = 0x3e;
const INODE_ENCRYPTED: u32 = 0x40;
const BLOCK: u64 = 4096;
/// The low bits of a key: the number of a block or the hash of a name.
const LOW: u32 = 0x1fff_ffff;
const MOST_NODE: usize = 1 << 20;
const MOST_LEVELS: u16 = 64;
/// Linux makes a journal of 32 MiB at most.
const MOST_JOURNAL: u64 = 256 << 20;
const MOST_BLOCKS: u64 = 1 << 20;
/// The volume of UBI with the names of the volumes.
const NAMES: u32 = 0x7fff_efff;
const MOST_VOLUMES: u32 = 128;
/// The root of a list with more than one volume.
const TOP: Id = (u64::MAX, 0);

const JOURNAL: &str = "The volume was not closed correctly and a part of its journal is damaged. The last changes can be missing.";
const ENCRYPTED: &str = "Some files are encrypted. Conqueror cannot read them.";
const OTHERS: &str = "This UBI image has more volumes that Conqueror cannot read. They are not in the list.";

/// Where the logical blocks of a volume are on the device.
enum Map {
    /// The image of one volume: the blocks are in order.
    Flat,
    Ubi(HashMap<u32, u64>),
}

/// The place of a node: (logical block, offset, length).
type Place = (u32, u32, u32);
/// (inode number, type and block or hash)
type Key = (u32, u32);

struct Index {
    level: u16,
    branches: Vec<(Key, Place)>,
}

/// What the journal changed for one inode.
#[derive(Default)]
struct Change {
    /// The inode and all its content are gone.
    gone: bool,
    inode: Option<Place>,
    blocks: BTreeMap<u32, Place>,
    /// The blocks of the index from this number are gone.
    cut: Option<u32>,
    /// The size that the content of the journal proves. Linux corrects the inode with it after a power cut.
    proven: Option<u64>,
    /// The names of a folder: a new inode number, or None for a removed name.
    names: BTreeMap<Vec<u8>, Option<u64>>,
}

struct Volume {
    dev: Arc<dyn Dev>,
    map: Map,
    name: String,
    leb: u64,
    lebs: u32,
    root: Place,
    changes: HashMap<u32, Change>,
    indexes: Mutex<HashMap<Place, Arc<Index>>>,
    note: Option<&'static str>,
}

struct Ubifs {
    volumes: Vec<Volume>,
    size: u64,
    note: Option<&'static str>,
    missed: AtomicBool,
}

struct Inode {
    size: u64,
    accessed: i64,
    modified: i64,
    mode: u32,
    flags: u32,
}

/// A whole node with a right checksum.
fn check(n: &[u8]) -> bool {
    n.len() >= HEAD && u32le(n, 0) == MAGIC && u32le(n, 16) as usize == n.len() && crc32(!0, &n[8..]) == u32le(n, 4)
}

/// The header of an erase block of UBI: (place of the volume header, place of the data).
fn ec(h: &[u8]) -> Option<(u32, u32)> {
    let (vid, data) = (u32be(h, 16), u32be(h, 20));
    (h.starts_with(b"UBI#") && u8at(h, 4) == 1 && h.len() >= 64 && crc32(!0, &h[..60]) == u32be(h, 60) && vid >= 64 && data >= vid.checked_add(64)? && data <= 1 << 18).then_some((vid, data))
}

/// The first erase block with an UBI header. The blocks before it must be erased.
fn first_ec(dev: &dyn Dev) -> Option<(u32, u32)> {
    for i in 0..32u64 {
        let h = read_bytes(dev, i * (128 << 10), 64).ok()?;
        if h.iter().any(|b| *b != 0xff) {
            return ec(&h);
        }
    }
    None
}

fn flat(dev: &dyn Dev) -> bool {
    read_bytes(dev, 0, 4096).is_ok_and(|s| u32le(&s, 0) == MAGIC && s[20] == SUPER && check(&s))
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    flat(dev) || first_ec(dev).is_some()
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    let size = dev.size();
    if flat(&*dev) {
        let v = Volume::open(dev, Map::Flat, String::new(), u64::MAX)?;
        return Ok(Box::new(Ubifs { note: v.note, volumes: vec![v], size, missed: AtomicBool::new(false) }));
    }
    let (volumes, others) = ubi(dev)?;
    let note = volumes.iter().find_map(|v| v.note).or(others.then_some(OTHERS));
    Ok(Box::new(Ubifs { volumes, size, note, missed: AtomicBool::new(false) }))
}

/// The copies of one logical block: (sequence number, place of the data, if it is a copy, its length and its checksum).
type Copies = Vec<(u64, u64, bool, u32, u32)>;

/// The UBIFS volumes of an UBI image, and if it has other volumes.
fn ubi(dev: Arc<dyn Dev>) -> Result<(Vec<Volume>, bool), Fail> {
    let (vid, data) = first_ec(&*dev).ok_or_else(|| damaged("the first block of UBI is wrong"))?;
    let peb = erase_size(&*dev, (vid, data))?;
    let count = dev.size() / peb;
    if count > MOST_BLOCKS {
        return Err(Fail::new("too_large", "This UBI image has too many blocks to read."));
    }
    let mut found: BTreeMap<u32, HashMap<u32, Copies>> = BTreeMap::new();
    let mut lost = false;
    for i in 0..count {
        let Ok(h) = read_bytes(&*dev, i * peb, 64) else { continue };
        if ec(&h) != Some((vid, data)) {
            // a bad block has no header. Its content was moved to another block.
            continue;
        }
        let Ok(v) = read_bytes(&*dev, i * peb + u64::from(vid), 64) else { continue };
        if !v.starts_with(b"UBI!") {
            continue;
        }
        if v[4] != 1 || crc32(!0, &v[..60]) != u32be(&v, 60) {
            lost = true;
            continue;
        }
        let (volume, block) = (u32be(&v, 8), u32be(&v, 12));
        if volume < MOST_VOLUMES || volume == NAMES {
            found.entry(volume).or_default().entry(block).or_default().push((u64be(&v, 40), i * peb + u64::from(data), v[6] != 0, u32be(&v, 20), u32be(&v, 32)));
        }
    }
    let room = peb - u64::from(data);
    let mut maps: BTreeMap<u32, HashMap<u32, u64>> = BTreeMap::new();
    for (volume, blocks) in found {
        let map = maps.entry(volume).or_default();
        for (block, mut copies) in blocks {
            copies.sort_unstable_by_key(|c| std::cmp::Reverse(c.0));
            // a move to another block can stop in the middle: then the checksum is wrong, and the older block is right
            while copies.len() > 1 && copies[0].2 {
                let (_, at, _, len, sum) = copies[0];
                if u64::from(len) <= room && read_bytes(&*dev, at, len as usize).is_ok_and(|d| crc32(!0, &d) == sum) {
                    break;
                }
                copies.remove(0);
            }
            map.insert(block, copies[0].1);
        }
    }
    let names = maps.remove(&NAMES).unwrap_or_default();
    let name = |volume: u32| {
        [0, 1].iter().find_map(|copy| {
            let r = read_bytes(&*dev, *names.get(copy)? + u64::from(volume) * 172, 172).ok()?;
            let len = usize::from(u16be(&r, 14));
            (crc32(!0, &r[..168]) == u32be(&r, 168) && (1..=127).contains(&len)).then(|| String::from_utf8_lossy(&r[16..16 + len]).into_owned())
        })
    };
    let (mut volumes, mut others, mut fail) = (Vec::new(), false, None);
    for (volume, map) in maps {
        let ours = map.get(&0).is_some_and(|at| read_bytes(&*dev, *at, HEAD).is_ok_and(|h| u32le(&h, 0) == MAGIC && h[20] == SUPER));
        if !ours {
            others = true;
            continue;
        }
        match Volume::open(dev.clone(), Map::Ubi(map), name(volume).unwrap_or_else(|| format!("Volume {volume}")), room) {
            Ok(mut v) => {
                v.note = v.note.or(lost.then_some(tree::MISSED));
                volumes.push(v);
            }
            Err(e) => {
                others = true;
                fail = Some(e);
            }
        }
    }
    if volumes.is_empty() {
        return Err(fail.unwrap_or_else(|| Fail::unsupported("This UBI image has no UBIFS volume.")));
    }
    Ok((volumes, others))
}

/// The distance of the UBI headers: the erase size of the flash.
fn erase_size(dev: &dyn Dev, head: (u32, u32)) -> Result<u64, Fail> {
    let span = dev.size().min(32 << 20);
    let hits = |size: u64| (0..span / size).filter(|i| read_bytes(dev, size * i, 64).is_ok_and(|h| ec(&h) == Some(head))).count();
    // a half of the right size finds the same headers, and the double size finds half of them
    if let Some((_, size)) = (14..=23).map(|shift| 1u64 << shift).filter(|s| u64::from(head.1) < *s).map(|s| (hits(s), s)).max().filter(|h| h.0 > 1) {
        return Ok(size);
    }
    for (page, spare) in [(2048, 64), (2048, 128), (4096, 128), (4096, 224), (4096, 256)] {
        for pages in [64, 128] {
            if hits((page + spare) * pages) > 1 {
                return Err(Fail::unsupported("This dump of UBI also has the spare areas of the flash. Conqueror can only read a dump without them."));
            }
        }
    }
    Err(damaged("the blocks of UBI are not in a regular distance"))
}

impl Volume {
    /// `room`: the most bytes of a logical block.
    fn open(dev: Arc<dyn Dev>, map: Map, name: String, room: u64) -> Result<Volume, Fail> {
        let mut v = Volume { dev, map, name, leb: 4096, lebs: 1, root: (0, 0, 0), changes: HashMap::new(), indexes: Default::default(), note: None };
        let s = v.node((0, 0, 4096), SUPER).map_err(|_| damaged("the superblock of UBIFS is wrong"))?;
        let (flags, unit, leb, lebs, log) = (u32le(&s, 28), u64::from(u32le(&s, 32)), u64::from(u32le(&s, 36)), u32le(&s, 40), u32le(&s, 56));
        if u32le(&s, 80) > 5 && u32le(&s, 124) > 0 || flags & !FLAGS_KNOWN != 0 || s[27] != 0 {
            return Err(Fail::unsupported("This UBIFS volume uses a feature that Conqueror does not know."));
        }
        if flags & FLAG_AUTHENTICATION != 0 {
            return Err(Fail::unsupported("This UBIFS volume uses authentication. Conqueror cannot read it."));
        }
        if !unit.is_power_of_two() || !(8..=1 << 18).contains(&unit) || !(15 << 10..=1 << 24).contains(&leb) || leb % unit != 0 || leb > room || lebs < 7 || lebs > 1 << 24 || log < 1 || log > lebs - 3 {
            return Err(damaged("the superblock of UBIFS is wrong"));
        }
        (v.leb, v.lebs) = (leb, lebs);
        let m = v.master(unit)?;
        v.root = (u32le(&m, 48), u32le(&m, 52), u32le(&m, 56));
        if flags & FLAG_ENCRYPTION != 0 {
            v.note = Some(ENCRYPTED);
        }
        // the first index proves that the master node is right
        v.index(v.root, None)?;
        if !v.journal(u32le(&m, 44), log, u64le(&m, 32), u32le(&m, 40) & 1 != 0)? {
            v.note = Some(JOURNAL);
        }
        Ok(v)
    }

    /// The place of a range of a logical block on the device. None: the block has no content.
    fn place(&self, block: u32, offset: u64, len: u64) -> Option<u64> {
        if block >= self.lebs || offset.checked_add(len)? > self.leb {
            return None;
        }
        let at = match &self.map {
            Map::Flat => u64::from(block) * self.leb,
            Map::Ubi(m) => *m.get(&block)?,
        };
        at.checked_add(offset)?.checked_add(len).filter(|e| *e <= self.dev.size()).map(|e| e - len)
    }

    fn node(&self, (block, offset, len): Place, kind: u8) -> Result<Vec<u8>, Fail> {
        let bad = || damaged("a node of UBIFS is wrong");
        if offset % 8 != 0 || !(HEAD..=MOST_NODE).contains(&(len as usize)) {
            return Err(bad());
        }
        let at = self.place(block, u64::from(offset), u64::from(len)).ok_or_else(bad)?;
        let n = read_bytes(&*self.dev, at, len as usize)?;
        if n[20] == kind && check(&n) { Ok(n) } else { Err(bad()) }
    }

    /// The bytes of a logical block from `offset` to its end or the end of the image. None: the block has no content.
    fn rest(&self, block: u32, offset: u64) -> Result<Option<Vec<u8>>, Fail> {
        let Some(at) = self.place(block, offset, 0) else { return Ok(None) };
        let len = (self.leb - offset).min(self.dev.size() - at);
        Ok(Some(read_bytes(&*self.dev, at, len as usize)?))
    }

    /// The newest master node with a right checksum. Two blocks have a copy of each.
    fn master(&self, unit: u64) -> Result<Vec<u8>, Fail> {
        let mut best: Option<Vec<u8>> = None;
        for block in 1..=2 {
            let Some(data) = self.rest(block, 0)? else { continue };
            for n in data.chunks(512u64.next_multiple_of(unit) as usize).filter_map(|c| c.get(..512)) {
                if u32le(n, 0) == MAGIC && n[20] == MASTER && check(n) && best.as_ref().is_none_or(|b| u64le(n, 8) > u64le(b, 8)) {
                    best = Some(n.to_vec());
                }
            }
        }
        best.ok_or_else(|| damaged("UBIFS has no right master node"))
    }

    fn index(&self, at: Place, level: Option<u16>) -> Result<Arc<Index>, Fail> {
        let have = self.indexes.lock().unwrap_or_else(|p| p.into_inner()).get(&at).cloned();
        let i = match have {
            Some(i) => i,
            None => {
                let n = self.node(at, INDEX)?;
                let (count, level) = (usize::from(u16le(&n, 24)), u16le(&n, 26));
                if count == 0 || n.len() != 28 + count * 20 || level > MOST_LEVELS {
                    return Err(damaged("an index of UBIFS is wrong"));
                }
                let branches: Vec<_> = n[28..].chunks_exact(20).map(|b| ((u32le(b, 12), u32le(b, 16)), (u32le(b, 0), u32le(b, 4), u32le(b, 8)))).collect();
                if branches.windows(2).any(|w| w[0].0 > w[1].0) {
                    return Err(damaged("an index of UBIFS is not in order"));
                }
                let i = Arc::new(Index { level, branches });
                let mut map = self.indexes.lock().unwrap_or_else(|p| p.into_inner());
                if map.len() >= 1 << 14 {
                    map.clear();
                }
                map.insert(at, i.clone());
                i
            }
        };
        if level.is_some_and(|l| l != i.level) {
            return Err(damaged("an index of UBIFS has the wrong level"));
        }
        Ok(i)
    }

    /// Gives the keys from `low` to `high` of the committed index.
    fn range(&self, low: Key, high: Key, f: &mut dyn FnMut(Key, Place) -> Result<(), Fail>) -> Result<(), Fail> {
        let mut stack = vec![(self.root, None)];
        // each index belongs to one place of the tree
        let mut seen = HashSet::new();
        while let Some((at, level)) = stack.pop() {
            if !seen.insert(at) {
                return Err(damaged("the index of UBIFS has a loop"));
            }
            let i = self.index(at, level)?;
            if i.level == 0 {
                let from = i.branches.partition_point(|b| b.0 < low);
                for (key, place) in i.branches[from..].iter().take_while(|b| b.0 <= high) {
                    f(*key, *place)?;
                }
                continue;
            }
            // names with the same hash can be in more than one index, so the ends of the ranges belong to both
            let from = i.branches.partition_point(|b| b.0 < low).saturating_sub(1);
            let to = i.branches.partition_point(|b| b.0 <= high);
            for (_, place) in i.branches.get(from..to).unwrap_or_default().iter().rev() {
                stack.push((*place, Some(i.level - 1)));
            }
        }
        Ok(())
    }

    /// Applies the changes after the last commit. `dirty`: the volume was not closed. False: a part of the journal is damaged.
    fn journal(&mut self, first: u32, log: u32, commit: u64, dirty: bool) -> Result<bool, Fail> {
        if !(3..3 + log).contains(&first) {
            return Err(damaged("the log of UBIFS is at a wrong place"));
        }
        let mut whole = true;
        let mut start = None;
        // the parts of the journal: (block, offset, head)
        let mut buds: Vec<(u32, u32, u32)> = Vec::new();
        for i in 0..log {
            let block = 3 + (first - 3 + i) % log;
            let Some(data) = self.rest(block, 0)? else { break };
            let (nodes, good) = nodes(&data);
            let Some(n) = nodes.first() else { break };
            let since = match start {
                Some(s) => s,
                None if n[20] == START && u64le(n, 24) == commit => u64le(n, 8),
                None => return Err(damaged("the log of UBIFS does not start with the last commit")),
            };
            start = Some(since);
            // the log goes round: an older node is from before the commit
            if u64le(n, 8) < since {
                break;
            }
            whole &= good;
            for n in &nodes {
                match n[20] {
                    REF if n.len() >= 36 => {
                        let bud = (u32le(n, 24), u32le(n, 28), u32le(n, 32));
                        if bud.0 < 3 + log || bud.0 >= self.lebs || u64::from(bud.1) > self.leb || bud.1 % 8 != 0 {
                            return Err(damaged("the log of UBIFS is wrong"));
                        }
                        if !buds.iter().any(|b| b.0 == bud.0) {
                            buds.push(bud);
                        }
                    }
                    START => {}
                    _ => whole = false,
                }
            }
        }
        if start.is_none() {
            return Err(damaged("the log of UBIFS is empty"));
        }
        let mut entries = Vec::new();
        let mut total = 0;
        for (block, offset, head) in buds {
            let Some(data) = self.rest(block, u64::from(offset))? else { continue };
            total += data.len() as u64;
            if total > MOST_JOURNAL {
                return Err(Fail::unsupported("The journal of this UBIFS volume is too large for Conqueror."));
            }
            let (mut list, good) = nodes(&data);
            whole &= good;
            // the last change is not whole when its last node is missing. The head 0 has moved nodes, which are no changes.
            while head != 0 && list.last().is_some_and(|n| n[21] == 1) {
                list.pop();
            }
            for n in list {
                let at = (block, offset + (n.as_ptr() as usize - data.as_ptr() as usize) as u32, n.len() as u32);
                entries.push((u64le(n, 8), at, Event::of(n)));
            }
        }
        entries.sort_by_key(|e| e.0);
        // a file without a name can get one again, so only the last inode node tells if the inode is gone
        let mut last: HashMap<u32, usize> = HashMap::new();
        for (i, e) in entries.iter().enumerate() {
            if let Some(Event::Inode { ino, .. }) = e.2 {
                last.insert(ino, i);
            }
        }
        // the size that the content of each changed file proves
        let mut sizes: HashMap<u32, u64> = HashMap::new();
        for (i, (_, at, event)) in entries.into_iter().enumerate() {
            match event {
                Some(Event::Inode { ino, gone: true }) => {
                    sizes.remove(&ino);
                    if last.get(&ino) == Some(&i) {
                        self.changes.insert(ino, Change { gone: true, ..Default::default() });
                    }
                }
                Some(Event::Inode { ino, gone: false }) => self.changes.entry(ino).or_default().inode = Some(at),
                Some(Event::Data { ino, block, end }) => {
                    self.changes.entry(ino).or_default().blocks.insert(block, at);
                    let s = sizes.entry(ino).or_default();
                    *s = end.max(*s);
                }
                Some(Event::Cut { ino, size }) => {
                    let c = self.changes.entry(ino).or_default();
                    let from = size.div_ceil(BLOCK).min(u64::from(u32::MAX)) as u32;
                    c.blocks.split_off(&from);
                    c.cut = Some(c.cut.map_or(from, |c| c.min(from)));
                    if let Some(s) = sizes.get_mut(&ino) {
                        *s = size;
                    }
                }
                Some(Event::Name { folder, name, ino }) => {
                    self.changes.entry(folder).or_default().names.insert(name, (ino != 0).then_some(ino));
                }
                Some(Event::None) => {}
                None => whole = false,
            }
        }
        if dirty {
            for (ino, size) in sizes {
                self.changes.entry(ino).or_default().proven = Some(size);
            }
        }
        Ok(whole)
    }

    fn inode(&self, ino: u32) -> Result<Option<Inode>, Fail> {
        let change = self.changes.get(&ino);
        if change.is_some_and(|c| c.gone) {
            return Ok(None);
        }
        let mut at = change.and_then(|c| c.inode);
        if at.is_none() {
            self.range((ino, 0), (ino, 0), &mut |_, place| {
                at = Some(place);
                Ok(())
            })?;
        }
        let Some(at) = at else { return Ok(None) };
        let n = self.node(at, INO)?;
        if n.len() < 160 || u32le(&n, 24) != ino {
            return Err(damaged("an inode of UBIFS is wrong"));
        }
        let mut i = Inode { size: u64le(&n, 48), accessed: u64le(&n, 56) as i64, modified: u64le(&n, 72) as i64, mode: u32le(&n, 104), flags: u32le(&n, 108) };
        if i.mode & 0xf000 == 0x8000 {
            i.size = i.size.max(change.and_then(|c| c.proven).unwrap_or(0));
        }
        Ok(Some(i))
    }

    /// The names of a folder. False: some are missing.
    fn names(&self, ino: u32, out: &mut Vec<(String, u64)>) -> bool {
        let change = self.changes.get(&ino);
        let mut good = true;
        let low = u32::from(DENT) << 29;
        let end = self.range((ino, low), (ino, low | LOW), &mut |key, place| {
            let Some((name, target)) = self.node(place, DENT).ok().filter(|n| (u32le(n, 24), u32le(n, 28)) == key).and_then(|n| name(&n)) else {
                good = false;
                return Ok(());
            };
            if out.len() > 1 << 22 {
                return Err(Fail::new("too_large", "A folder has too many files to read."));
            }
            if target != 0 && !change.is_some_and(|c| c.names.contains_key(&name)) {
                out.push((String::from_utf8_lossy(&name).into_owned(), target));
            }
            Ok(())
        });
        for (name, target) in change.iter().flat_map(|c| &c.names) {
            if let Some(target) = target {
                out.push((String::from_utf8_lossy(name).into_owned(), *target));
            }
        }
        good && end.is_ok()
    }

    /// The content of one data node.
    fn content(&self, at: Place, key: Key) -> Result<Vec<u8>, Fail> {
        let n = self.node(at, DATA)?;
        let size = u32le(&n, 40) as usize;
        if n.len() < 48 || (u32le(&n, 24), u32le(&n, 28)) != key || size == 0 || size > BLOCK as usize {
            return Err(damaged("a data node of UBIFS is wrong"));
        }
        let data = &n[48..];
        let out = match u16le(&n, 44) {
            0 => Some(data.to_vec()),
            1 => lzo::decompress(data, size),
            2 => miniz_oxide::inflate::decompress_to_vec_with_limit(data, size).ok(),
            3 => zstd::stream::read::Decoder::with_buffer(data).ok().and_then(|d| {
                let mut out = Vec::new();
                d.single_frame().take(size as u64 + 1).read_to_end(&mut out).ok().map(|_| out)
            }),
            _ => return Err(Fail::unsupported("Conqueror does not know the compression of this file.")),
        };
        out.filter(|o| o.len() == size).ok_or_else(|| damaged("compressed content is wrong"))
    }
}

/// What a node of the journal changes.
enum Event {
    Inode { ino: u32, gone: bool },
    Data { ino: u32, block: u32, end: u64 },
    Cut { ino: u32, size: u64 },
    Name { folder: u32, name: Vec<u8>, ino: u64 },
    /// An extended attribute, or a node that only fills space.
    None,
}
impl Event {
    /// None: the node cannot be in the journal.
    fn of(n: &[u8]) -> Option<Event> {
        let (ino, key) = (u32le(n, 24), u32le(n, 28));
        let kind = u32::from(n[20]);
        match n[20] {
            XENT => Some(Event::None),
            TRUN if n.len() >= 56 => Some(Event::Cut { ino, size: u64le(n, 48) }),
            INO | DATA | DENT if key >> 29 != kind => None,
            INO if n.len() >= 160 => Some(Event::Inode { ino, gone: u32le(n, 92) == 0 }),
            DATA if n.len() >= 48 => Some(Event::Data { ino, block: key & LOW, end: u64::from(key & LOW) * BLOCK + u64::from(u32le(n, 40)).min(BLOCK) }),
            DENT => name(n).map(|(name, target)| Event::Name { folder: ino, name, ino: target }),
            _ => None,
        }
    }
}

/// The name and the inode number of a name node.
fn name(n: &[u8]) -> Option<(Vec<u8>, u64)> {
    let len = usize::from(u16le(n, 50));
    let name = n.get(56..56 + len).filter(|n| !n.is_empty() && n.len() <= 255)?;
    Some((name.to_vec(), u64le(n, 40)))
}

/// The nodes of a part of a logical block, without the ones that only fill space. False: the part does not end with erased flash.
fn nodes(data: &[u8]) -> (Vec<&[u8]>, bool) {
    let mut out = Vec::new();
    let mut at = 0;
    while at + 8 <= data.len() {
        let b = &data[at..];
        let magic = u32le(b, 0);
        if magic == MAGIC {
            let len = u32le(b, 16) as usize;
            let Some(n) = b.get(..len).filter(|n| check(n)) else { return (out, false) };
            if n[20] == PAD {
                // the length of the fill comes after the node, and only both together end at a multiple of 8
                at = at.saturating_add(len).saturating_add(u32le(n, 24) as usize).div_ceil(8).saturating_mul(8);
            } else {
                at += len.next_multiple_of(8);
                out.push(n);
            }
        } else if magic == 0xcece_cece {
            // a gap that is too small for a node
            let gap = b.iter().take(HEAD + 4).take_while(|b| **b == 0xce).count();
            at += gap.next_multiple_of(8);
        } else {
            return (out, b.iter().all(|b| *b == 0xff));
        }
    }
    (out, true)
}

impl Ubifs {
    fn volume(&self, id: u64) -> Option<&Volume> {
        self.volumes.get(usize::try_from(id).ok()?)
    }
    fn root(&self) -> Id {
        if self.volumes.len() == 1 { (0, 1) } else { TOP }
    }
}

impl Folders for Ubifs {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        if folder == TOP {
            let mut names = HashSet::new();
            return Ok((0u64..)
                .zip(&self.volumes)
                .map(|(i, v)| {
                    let mut name = v.name.clone();
                    if !names.insert(name.to_lowercase()) {
                        name = format!("{name} ({})", i + 1);
                    }
                    (name, (i, 1))
                })
                .collect());
        }
        let mut out = Vec::new();
        let good = self.volume(folder.0).is_some_and(|v| match v.inode(folder.1 as u32) {
            // the names of an encrypted folder are encrypted too
            Ok(Some(i)) => i.flags & INODE_ENCRYPTED != 0 || v.names(folder.1 as u32, &mut out),
            _ => false,
        });
        if !good {
            self.missed.store(true, Relaxed);
        }
        Ok(out.into_iter().map(|(name, ino)| (name, (folder.0, ino))).collect())
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let i = self.volume(id.0)?.inode(u32::try_from(id.1).ok()?).ok()??;
        let kind = i.mode & 0xf000;
        let file = kind == 0x8000;
        let size = if file { i.size } else { 0 };
        Some(Entry {
            id: id.1,
            mark: id.0,
            size,
            valid: size,
            modified: Some(i.modified),
            accessed: Some(i.accessed),
            attributes: i.mode,
            folder: kind == 0x4000,
            link: kind == 0xa000,
            other: !matches!(kind, 0x4000 | 0x8000 | 0xa000),
            // the content is in the nodes. No extent tells its place.
            resident: file,
            compressed: file && i.flags & 1 != 0,
            encrypted: i.flags & INODE_ENCRYPTED != 0,
            broken: size > (u64::from(LOW) + 1) * BLOCK,
            ..Default::default()
        })
    }
}

impl FileSystem for Ubifs {
    fn kind(&self) -> Kind {
        Kind::Ubifs
    }
    fn layout(&self) -> Layout {
        Layout { cluster_size: BLOCK, clusters: self.size / BLOCK, first: 0 }
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of UBIFS."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        tree::walk(self, self.root(), what, false, self.size / BLOCK, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        tree::walk(self, self.root(), Walk::default(), true, self.size / BLOCK, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        if entry.encrypted {
            return Err(Fail::unsupported("This file is encrypted. Conqueror cannot read it."));
        }
        if entry.broken {
            return Err(damaged("a part of the file is missing"));
        }
        if offset >= entry.size || buf.is_empty() {
            return Ok(0);
        }
        let v = self.volume(entry.mark).ok_or_else(|| damaged("the volume is not there"))?;
        let ino = entry.id as u32;
        // a part of a large read: the caller asks again for the rest
        let n = (entry.size - offset).min(buf.len() as u64).min(1 << 20);
        let end = offset + n;
        let buf = &mut buf[..n as usize];
        buf.fill(0);
        let data = u32::from(DATA) << 29;
        let (low, high) = ((offset / BLOCK) as u32, ((end - 1) / BLOCK) as u32);
        let mut places = BTreeMap::new();
        let change = v.changes.get(&ino);
        let cut = change.and_then(|c| c.cut).unwrap_or(u32::MAX);
        v.range((ino, data | low), (ino, data | high), &mut |key, place| {
            if key.1 & LOW < cut {
                places.insert(key.1 & LOW, place);
            }
            Ok(())
        })?;
        if let Some(c) = change {
            places.extend(c.blocks.range(low..=high).map(|(b, p)| (*b, *p)));
        }
        for (block, place) in places {
            let part = v.content(place, (ino, data | block))?;
            let start = u64::from(block) * BLOCK;
            let (from, to) = (offset.max(start), end.min(start + part.len() as u64));
            if from < to {
                buf[(from - offset) as usize..(to - offset) as usize].copy_from_slice(&part[(from - start) as usize..(to - start) as usize]);
            }
        }
        Ok(n as usize)
    }
    fn clean(&self) -> bool {
        false
    }
    fn note(&self) -> Option<&'static str> {
        if self.missed.load(Relaxed) { Some(tree::MISSED) } else { self.note }
    }
    fn label(&self) -> String {
        match &self.volumes[..] {
            [v] => v.name.clone(),
            _ => String::new(),
        }
    }
}
